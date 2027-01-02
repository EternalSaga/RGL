module;
#include <vk_mem_alloc.h>  // VMA C API（VmaRaii 只导出 C++ 包装，usage/flags 宏在这里）
#include <vulkan/vulkan.h>  // VK_FALSE（#define 不随 import 走；kdxvk 文件头写明的例外，先例 VmaBuffer）
module rt_assembly:impl;
import kdxglm;
import kdxfmt;

import rt_assembly;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :core;        // 共享内核（分配路 / createAsEntry / emitBuildBarrier / Impl 定义）
import :compact;     // 启动期静态 BLAS compaction（查压缩尺寸 / 建新 AS / 批量 copy / 换地址表）
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import offgraph_sync;  // RgSyncUsage（emitBuildBarrier 的 dst 原子；import 不传递，本分区要自己写）
import VmaRaii;
import vulkan_utils;  // submitCmdBufferAndWait（启动期一次性提交的现成路）
import vk_device;
import vk_resources;
import timing_util;  // steadyNowNs / toMs（汇总行的耗时口径）

// rt_assembly 的 **BLAS 流分区**（实现分区，声明全在主接口）：buildBlas 录制 + submitBuilds 批量
// 提交 + 构造/析构/访问器。共享内核与 Impl 定义在 :core，TLAS 流在 :tlas（拆分预案 → 刀 4 落地）。
namespace Knodax {

namespace {

/**
 * 顶点 position 的采样格式。
 *
 * 引擎顶点布局只有 `ModelVertex`（48B）：position 在偏移 0、是 `float3`（反射生成物
 * `model_types_generated` 的逐字段 `static_assert` 保证），所以 BLAS 直吃现有顶点池、
 * **不需要**为 RT 另建 position-only 副本（`tests/test_rt_assembly.cppm` 的 Q6 读数）。
 */
constexpr vk::Format kPositionFormat = vk::Format::eR32G32B32Sfloat;

/**
 * 三角形几何描述。去索引与带索引走**同一个函数**（`tests/test_rt_assembly.cppm` 刀 4 的结论：两种
 * 形态除几何描述外必须逐字共用，否则不一致会被归因到别处）。
 *
 * @param input 几何输入（`indexAddress == 0` = 去索引展开）
 * @return 可直接进 `pGeometries` 的几何描述
 */
vk::AccelerationStructureGeometryKHR makeTrianglesGeometry(const BlasInput& input) {
	vk::AccelerationStructureGeometryKHR geom{};  // sType 由 hpp 的默认成员初值带（不手抄）
	geom.geometryType = vk::GeometryTypeKHR::eTriangles;
	geom.flags = vk::GeometryFlagBitsKHR::eOpaque;
	auto& tri = geom.geometry.triangles;
	tri.vertexFormat = kPositionFormat;
	tri.vertexData.deviceAddress = input.vertexAddress;
	tri.vertexStride = input.vertexStride;
	tri.maxVertex = input.vertexCount - 1u;
	tri.transformData.deviceAddress = 0;  // 无 per-geometry 变换（实例变换是批 2 TLAS 的事）
	if (input.indexAddress != 0u) {
		tri.indexType = vk::IndexType::eUint32;  // 通用索引几何口径（uint32 元素）
		tri.indexData.deviceAddress = input.indexAddress;
	} else {
		// 去索引：indexType **必须**显式写 eNoneKHR。hpp 的默认成员初值是 eUint16，留默认 = 声明了
		// 一个假的索引类型而 indexData 是 0（夹具的 C1 变异实测过"索引类型错"有多静默：坏 BLAS 与
		// 好 BLAS 的 as/scratch 逐字节相同、VVL 零 error）。
		tri.indexType = vk::IndexType::eNoneKHR;
	}
	return geom;
}

/**
 * BLAS 构建信息骨架。
 *
 * `dstAccelerationStructure` 与 `scratchData` 留空：`getAccelerationStructureBuildSizesKHR` 先于
 * 分配跑，而它不读这两个字段。
 * @param geom 上面拼好的几何描述（本函数只存指针，调用方保证其存活期覆盖本次构建）
 * @return 构建信息
 */
vk::AccelerationStructureBuildGeometryInfoKHR makeBuildInfo(
	const vk::AccelerationStructureGeometryKHR& geom) {
	vk::AccelerationStructureBuildGeometryInfoKHR info{};
	info.type = vk::AccelerationStructureTypeKHR::eBottomLevel;
	info.mode = vk::BuildAccelerationStructureModeKHR::eBuild;
	// 启动期建一次、之后只被 ray query 读 ⟹ fast-trace 而非 fast-build（与夹具同口径）。
	// eAllowCompaction：静态 BLAS 构建完立刻查压缩尺寸并换新（submitBuilds 里做）；
	// 不设这一位时 vkCmdCopyAccelerationStructureKHR(mode=eCompact) 非法。
	info.flags = vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastTrace
		| vk::BuildAccelerationStructureFlagBitsKHR::eAllowCompaction
		| vk::BuildAccelerationStructureFlagBitsKHR::eAllowDataAccess;
	info.geometryCount = 1;
	info.pGeometries = &geom;
	return info;
}

/**
 * 三角形数：带索引看索引、去索引看顶点（输入自带两条计数，不按对方反推；gltf 侧口径 =
 * `triangleCount = vertices.size() / 3`）。
 * @param input 几何输入
 * @return primitive 数（同时是 `getBuildSizes` 的 maxPrimitiveCount 与构建 range 的 primitiveCount）
 */
uint32_t primitiveCountOf(const BlasInput& input) {
	return (input.indexAddress != 0u ? input.indexCount : input.vertexCount) / 3u;
}

/**
 * 输入自检：三角形非零 + 两条地址对齐。
 *
 * 对齐两条（`VUID-vkCmdBuildAccelerationStructuresKHR-pInfos-03711` / `-03712`）：`vertexData` 按
 * `vertexFormat` 的分量大小（本处 float = 4B）、`indexData` 按索引元素宽度（uint32 = 4B）对齐。
 * 引擎侧 `vertexOffset` 是 48B 顶点的累加偏移、索引 buffer 是独占分配，正常都满足——这里显式查，
 * 是因为"驱动给了一个对齐地址"不是断言，而**读半字节正是元素宽度这类错的物理形态**。
 *
 * @param input 待校验的几何输入
 * @return Error = 本次输入不该往下录（消息里带资产身份）
 */
std::expected<void, Error> validateGeometry(const BlasInput& input) {
	if (primitiveCountOf(input) == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 资产 {} 无三角形（顶点 {} / 索引 {}），不建 BLAS", input.label,
				input.vertexCount, input.indexCount)});
	if ((input.vertexAddress % kGeometryAddressAlignment) != 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 资产 {} 顶点地址 {:#x} 不是 {} 的倍数", input.label,
				input.vertexAddress, kGeometryAddressAlignment)});
	if (input.indexAddress != 0u && (input.indexAddress % kGeometryAddressAlignment) != 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 资产 {} 索引地址 {:#x} 不是 {} 的倍数", input.label,
				input.indexAddress, kGeometryAddressAlignment)});
	return {};
}

}  // namespace（BLAS 流私有 helper：只 buildBlas 用，留匿名 namespace = TU 内部链接）

RtAssembly::RtAssembly(Knodax::DeviceContext& device, Knodax::Resources& resources)
	: impl(std::make_unique<Impl>(
		Impl{.device = device, .resources = resources, .enabled = device.rtgiEnabled()})) {}

RtAssembly::~RtAssembly() {
	// 🔴 "录了却从未提交"必须出声：这种形态下 count() **看着是对的**，而 GPU 上一枚加速结构都没有
	// ——正是本项目最反感的那种"看起来已完工"。正常路径由装配层调 submitBuilds()，走到这里说明漏了。
	if (impl->cmd && !impl->submitAttempted) {
		if (auto* logger = KDXLogger::getInstance())
			logger->error("rtgi: 录制了 {} 条 BLAS 构建却从未提交（漏调 submitBuilds？）"
				"—— GPU 上这些加速结构并不存在", impl->entries.size());
	}
	// 销毁本身交给成员析构：entries 先毁（AS 先于 backing，见 BlasEntry 的声明顺序），再毁 scratch
	// 与退役列表，最后毁命令缓冲。全部先于 DeviceContext / Resources（allocator）析构。
}

std::expected<void, Error> RtAssembly::buildBlas(const BlasInput& input) {
	auto& self = *impl;
	// 门关 = 设备没启 accelerationStructure 特性，任何 AS 入口都是未定义行为。这里出声而不是静默
	// 返回成功：静默的"成功"会让调用方以为门开着、真的建出了东西。
	if (!self.enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable,
			fmt::format("rtgi: 门关态调用 buildBlas（资产 {}）——设备未启用 accelerationStructure",
				input.label)});
	if (self.firstBuildNs == 0u)
		self.firstBuildNs = steadyNowNs();
	if (auto valid = validateGeometry(input); !valid)
		return std::unexpected(std::move(valid).error());
	if (auto shared = self.tryShareStaticBlas(input); !shared)
		return std::unexpected(std::move(shared).error());
	else if (*shared)
		return {};  // 同内容几何复用已有 BLAS（不重复分配/录制/压缩）

	try {
		// 🔴 geom 必须是**具名局部量**：info 存的是它的地址（pGeometries），写成
		// makeBuildInfo(makeTrianglesGeometry(input)) 会让那个临时量在全表达式结束时就没了，
		// 录进去的是一条指向已回收栈帧的指针——编译照过、VVL 也不一定报。
		const auto geom = makeTrianglesGeometry(input);
		auto info = makeBuildInfo(geom);
		const uint32_t primitiveCount = primitiveCountOf(input);
		const auto sizes = self.device.getDevice().getAccelerationStructureBuildSizesKHR(
			vk::AccelerationStructureBuildTypeKHR::eDevice, info, primitiveCount);
		// 阳性锚点：构建器报 0 尺寸 = 后面全是"建了个空东西却看着能用"
		if (sizes.accelerationStructureSize == 0u || sizes.buildScratchSize == 0u)
			return std::unexpected(Error{ErrorCode::VulkanError,
				fmt::format("rtgi: 资产 {} 的构建尺寸报 0（as={} scratch={}）", input.label,
					sizes.accelerationStructureSize, sizes.buildScratchSize)});

		if (auto ready = self.ensureScratch(sizes.buildScratchSize, input.label); !ready)
			return std::unexpected(std::move(ready).error());
		auto entry = createAsEntry<BlasEntry>(self.device.getDevice(), self.resources,
			sizes.accelerationStructureSize, vk::AccelerationStructureTypeKHR::eBottomLevel,
			"rt_assembly/blas_backing", input.label);
		if (!entry)
			return std::unexpected(std::move(entry).error());
		// 登记逐资产设备地址（TLAS 实例引用的就是它）。句柄一存在就可查，不必等提交。
		if (auto recorded = self.recordBlasAddress(input.assetId, *entry); !recorded)
			return std::unexpected(std::move(recorded).error());
		// compaction 需要的元数据：assetId 回写地址表、bytes = 压缩前后比较基准；
		// 其余字段只进启动期 BLAS 对账日志。
		entry->assetId = input.assetId;
		entry->bytes = sizes.accelerationStructureSize;
		entry->buildBytes = sizes.accelerationStructureSize;
		entry->geometryHash = input.geometryHash;
		entry->triangleCount = primitiveCount;
		entry->vertexCount = input.vertexCount;
		entry->indexed = input.indexAddress != 0u;

		info.dstAccelerationStructure = entry->acceleration;
		info.scratchData.deviceAddress = self.scratchAddress;
		vk::AccelerationStructureBuildRangeInfoKHR range{};
		range.primitiveCount = primitiveCount;
		std::array<vk::AccelerationStructureBuildRangeInfoKHR const*, 1> ranges{&range};

		auto& cmd = self.ensureCmd();
		cmd.buildAccelerationStructuresKHR(info, ranges);
		// scratch 复用的写-写保护（`accelstructures.adoc` [[acceleration-structure-scratch]]：scratch
		// 访问须用 AS_BUILD 阶段 + READ|WRITE 同步）。dst 缺 WRITE 就是放过一次 scratch 竞争，而它
		// 只在"下一次构建读到上一次的中间数据"时表现为随机坏 AS——VVL 报不出来。
		emitBuildBarrier(cmd, RgSyncUsage::asBuildReadWrite);

		self.backingBytes += sizes.accelerationStructureSize;
		if (input.geometryHash != 0u)
			self.blasEntryByHash[input.geometryHash] = static_cast<uint32_t>(self.entries.size());
		self.entries.push_back(std::move(*entry));
		return {};
	} catch (const vk::SystemError& e) {
		// raii 入口（尺寸查询 / 句柄创建）失败抛异常，而本函数的契约是"不抛、返回可归因 Error"。
		// 资产身份必须拼进消息——否则只剩一条 "Result eErrorInitializationFailed"，1591 个资产里
		// 哪一个炸的无从知道。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 资产 {} 构建 BLAS 抛异常：{}", input.label, e.what())});
	}
}

/**
 * 骨骼动画 C1：给一个蒙皮实例建动态 BLAS（只录制；提交沿用 `submitBuilds()`）。
 * 拆的位置 = `:impl` 的 BLAS 流（构建 + 提交），与 `:tlas` 的逐帧 refit 流分开：两者的失效
 * 形态不同（启动期"建不出来"vs 帧循环"refit 没录"），与既有的 buildBlas / buildTlas 同缝。
 */
std::expected<void, Error> RtAssembly::buildDynamicBlas(uint32_t objectSlot,
	const BlasInput& input) {
	auto& self = *impl;
	if (!self.enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable, fmt::format(
			"rtgi: 门关态调用 buildDynamicBlas（slot {}）——设备未启用 accelerationStructure",
			objectSlot)});
	const vk::DeviceSize positionBytes = vk::DeviceSize{12} * input.vertexCount;
	if (input.bindPositions.size() != input.vertexCount || input.vertexCount == 0u ||
		input.vertexAddress != 0u || input.indexAddress != 0u || input.vertexStride != 12u)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 动态 BLAS slot {} 输入自相矛盾（顶点 {} / 绑定位置 {} / addr {:#x} / "
			"index {:#x} / stride {}）——position buffer 由本类持有，外界地址必须 0、步长 12",
			objectSlot, input.vertexCount, input.bindPositions.size(), input.vertexAddress,
			input.indexAddress, input.vertexStride)});
	if (self.dynamicBlasBySlot.size() <= objectSlot)
		self.dynamicBlasBySlot.resize(static_cast<size_t>(objectSlot) + 1u);
	if (self.dynamicBlasBySlot[objectSlot])
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 动态 BLAS slot {} 重复登记（已有帧槽 0 地址 {:#x}）", objectSlot,
			self.dynamicBlasBySlot[objectSlot]->addresses[0])});

	auto entry = DynamicBlasEntry{};
	entry.vertexCount = input.vertexCount;
	try {
		if (auto ring = self.initDynamicPositionRing(objectSlot, entry, input); !ring)
			return std::unexpected(std::move(ring).error());
		// 🔴 指定初始化（债-118：位置式让同类型字段换序静默不红）。几何顶点地址 = 帧槽 0
		// 的 ring buffer 基址（不是调用方给的 0）；循环里逐槽改成那块 buffer 的地址。
		const BlasInput seed{
			.vertexAddress = entry.positionAddresses[0],
			.vertexCount = input.vertexCount,
			.vertexStride = 12u,
			.indexAddress = 0u,
			.indexCount = 0u,
			.assetId = input.assetId,
			.label = input.label,
			.bindPositions = input.bindPositions,
		};
		auto geom = makeTrianglesGeometry(seed);
		auto info = makeBuildInfo(geom);
		// 🔴 eAllowUpdate 不可省：逐帧 `mode=eUpdate` 要求**上一次构建**带这一位
		// （VUID-vkCmdBuildAccelerationStructuresKHR-mode-00161）。
		// 动态 BLAS 不参与启动期 compaction ⟹ 显式重写 flags（不继承 makeBuildInfo 的 eAllowCompaction）。
		info.flags = vk::BuildAccelerationStructureFlagBitsKHR::eAllowUpdate
			| vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastTrace
			| vk::BuildAccelerationStructureFlagBitsKHR::eAllowDataAccess;
		const uint32_t primitiveCount = primitiveCountOf(seed);
		// 尺寸只查一次：两枚只差顶点 buffer 地址（stride / count / index 全同）⟹ 尺寸相同。
		const auto sizes = self.device.getDevice().getAccelerationStructureBuildSizesKHR(
			vk::AccelerationStructureBuildTypeKHR::eDevice, info, primitiveCount);
		if (sizes.accelerationStructureSize == 0u || sizes.updateScratchSize == 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 动态 BLAS slot {} 构建尺寸报 0（as={} updateScratch={}）",
				objectSlot, sizes.accelerationStructureSize, sizes.updateScratchSize)});
		if (auto ready = self.ensureScratch(sizes.buildScratchSize, input.label); !ready)
			return std::unexpected(std::move(ready).error());
		auto& cmd = self.ensureCmd();
		vk::AccelerationStructureBuildRangeInfoKHR range{};
		range.primitiveCount = primitiveCount;
		std::array<vk::AccelerationStructureBuildRangeInfoKHR const*, 1> ranges{&range};
		// C2a：每帧槽一枚独立 BLAS。启动期两枚都按各自 position buffer 建好；逐帧只 update
		// 当前帧槽那枚，上一帧 TLAS 引用的另一枚不会被本帧原地改写（跨帧 in-flight 写读竞争）。
		for (uint32_t frameSlot = 0; frameSlot < kTlasFrameSlots; ++frameSlot) {
			auto as = createAsEntry<BlasEntry>(self.device.getDevice(), self.resources,
				sizes.accelerationStructureSize, vk::AccelerationStructureTypeKHR::eBottomLevel,
				"rt_assembly/dynamic_blas_backing", input.label);
			if (!as)
				return std::unexpected(std::move(as).error());
			vk::AccelerationStructureDeviceAddressInfoKHR addrInfo{};
			addrInfo.accelerationStructure = as->acceleration;
			const uint64_t address = self.device.getDevice().getAccelerationStructureAddressKHR(addrInfo);
			if (address == 0u)
				return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
					"rtgi: 动态 BLAS slot {} 帧槽 {} 地址为 0", objectSlot, frameSlot)});
			// 🔴 改的是**同一个 geom**：build 调用在录制期就拷贝了 pGeometries 的内容，
			// 下一次调用前改地址不影响已录的那条命令（与"句柄不可换"那条红线无关）。
			geom.geometry.triangles.vertexData.deviceAddress = entry.positionAddresses[frameSlot];
			info.dstAccelerationStructure = as->acceleration;
			info.scratchData.deviceAddress = self.scratchAddress;
			cmd.buildAccelerationStructuresKHR(info, ranges);
			emitBuildBarrier(cmd, RgSyncUsage::asBuildReadWrite);
			entry.addresses[frameSlot] = address;
			entry.blas[frameSlot].emplace(std::move(*as));
			self.dynamicBackingBytes += sizes.accelerationStructureSize;
		}
		entry.updateScratchBytes = sizes.updateScratchSize;
		self.dynamicPositionBytes += positionBytes * kTlasFrameSlots;
		++self.dynamicBlasBuilt;
		self.dynamicBlasBySlot[objectSlot] = std::move(entry);
		return {};
	} catch (const vk::SystemError& e) {
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 动态 BLAS slot {} 构建抛异常：{}", objectSlot, e.what())});
	}
}

std::expected<void, Error> RtAssembly::submitBuilds() {
	auto& self = *impl;
	if (!self.enabled)
		return {};  // 门关：零调用、零日志（门关态冒烟里"没有 BLAS 汇总行"就是这条的判据）
	self.submitAttempted = true;
	const uint64_t startNs = self.firstBuildNs != 0u ? self.firstBuildNs : steadyNowNs();
	std::optional<vk::raii::QueryPool> compactQueryPool;
	if (self.cmd) {
		try {
			// compaction 的压缩尺寸查询：必须在全部静态 BLAS 构建命令之后、本次 submit 之前录。
			if (!self.entries.empty()) {
				vk::QueryPoolCreateInfo queryInfo{};
				queryInfo.queryType = vk::QueryType::eAccelerationStructureCompactedSizeKHR;
				queryInfo.queryCount = static_cast<uint32_t>(self.entries.size());
				compactQueryPool.emplace(self.device.getDevice(), queryInfo);
				recordCompactedSizeQuery(*self.cmd, self.entries, *compactQueryPool);
			}
			// 最后一条 barrier：AS 内容对后续 shader 可见。放在**全部构建之后**补一条，而不是逐条
			// 构建各带一个 COMPUTE_SHADER dst——录制时并不知道哪一条是最后一条，而一条全局 barrier
			// 覆盖此前所有构建，语义严格更强。
			emitBuildBarrier(*self.cmd, RgSyncUsage::computeReadAs);
			self.cmd->end();
		} catch (const vk::SystemError& e) {
			return std::unexpected(Error{ErrorCode::VulkanError,
				fmt::format("rtgi: BLAS 命令收尾失败：{}", e.what())});
		}
		if (auto submitted = submitCmdBufferAndWait(self.device.getDevice(), *self.cmd,
			self.device.getGraphicsQueue(), "rtgi", "blas_batch"); !submitted)
			return std::unexpected(std::move(submitted).error());
		self.cmd.reset();  // 交回命令池（池本体属 DeviceContext，不归本类）
		// 退役的旧 scratch 到这里才可以释放：wait 已返回、命令缓冲已交回池，再没有任何东西引用它们。
		// 留到 ~RtAssembly 也能对，但那是把"增长过程中借的几百 KB ~ 几 MB"一路挂到进程结束
		// （本机实测 5 块合计 16.76 MiB，其中峰值之外的那几块纯属白占）。
		self.retiredScratch.clear();
		// 压缩必须在 BLAS 构建 wait 之后（查询结果还需读回、copy 依赖构建已完成）。
		if (compactQueryPool) {
			if (auto compacted = compactStaticBlas(self.device, self.resources, self.entries,
				self.blasAddresses, self.backingBytes, *compactQueryPool); !compacted)
				return std::unexpected(std::move(compacted).error());
		}
		self.syncSharedBlasAddresses();
	}
	if (auto* logger = KDXLogger::getInstance()) {
		// 本行是刀 5b 的主要可观测产物：条数 / 显存两笔账 / 整段耗时。耗时口径 = 首次 buildBlas
		// → 本次 wait 结束，含 1591 次尺寸查询与录制，也含那一次 GPU 构建往返（只计 CPU 侧录制时间
		// 会把"构建其实很慢"这件事完全藏起来）。
		logger->info("rtgi: BLAS 装配 {} 枚（共享复用 {} 条资产）/ AS backing={} B / "
			"scratch 峰值={} B（增长 {} 次）/ 耗时 {:.2f} ms", self.entries.size(),
			self.sharedBlasCount, self.backingBytes, self.scratchPeakBytes,
			self.scratchGrowths, toMs(steadyNowNs() - startNs));
		// C1 汇总也是"启动出声"的判据，抽成 lambda 让 submitBuilds 不撞 15 认知复杂度红线。
		[&] {
			if (self.dynamicBlasBuilt == 0u)
				return;
			std::array<uint64_t, kTlasFrameSlots> slots{};
			for (const auto& entry : self.dynamicBlasBySlot)
				if (entry) { slots = entry->addresses; break; }
			// C2a 读数：两枚地址分开打（轮换选择可复核），不再只打"首地址"。
			logger->info("rtgi: 动态 BLAS {} 枚 / AS backing={} B / position ring={} B"
				" / addr0={:#x} addr1={:#x}（每帧槽一枚，每帧只 update 当前槽；TLAS 按帧槽取地址）",
				self.dynamicBlasBuilt, self.dynamicBackingBytes, self.dynamicPositionBytes,
				slots[0], slots[1]);
		}();
	}
	return {};
}

uint32_t RtAssembly::count() const {
	return static_cast<uint32_t>(impl->entries.size());
}

const std::vector<uint64_t>& RtAssembly::blasDeviceAddresses() const {
	return impl->blasAddresses;
}

const std::vector<glm::mat4>& RtAssembly::tlasWorldMatrices() const {
	return impl->tlasWorldBySlot;
}

}  // namespace Knodax
