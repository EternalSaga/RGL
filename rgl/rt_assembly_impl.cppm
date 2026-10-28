module;
#include <vk_mem_alloc.h>  // VMA C API（VmaRaii 只导出 C++ 包装，usage/flags 宏在这里）
#include <vulkan/vulkan.h>  // VK_FALSE（#define 不随 import 走；rlvk 文件头写明的例外，先例 VmaBuffer）
#include <glm/glm.hpp>  // Impl::tlasWorldBySlot 的成员类型（import 不带的名字要自己 include，先例 render_list）
#include <fmt/format.h>
module rt_assembly:impl;

import rt_assembly;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :core;        // 共享内核（分配路 / createAsEntry / emitBuildBarrier / Impl 定义）
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import VmaRaii;
import vulkan_utils;  // submitCmdBufferAndWait（启动期一次性提交的现成路）
import vk_device;
import vk_resources;
import timing_util;  // steadyNowNs / toMs（汇总行的耗时口径）

// rt_assembly 的 **BLAS 流分区**（实现分区，声明全在主接口）：buildBlas 录制 + submitBuilds 批量
// 提交 + 构造/析构/访问器。共享内核与 Impl 定义在 :core，TLAS 流在 :tlas（拆分预案 → 刀 4 落地）。
namespace RGL {

namespace {

/**
 * 顶点 position 的采样格式。
 *
 * 两种引擎顶点布局（`ModelVertex` 48B / `RGL::Vertex` 24B）的 position 都在偏移 0、都是 `float3`
 * （前者由反射生成物 `model_types_generated` 的逐字段 `static_assert` 保证），所以 BLAS 直吃现有
 * 顶点池、**不需要**为 RT 另建 position-only 副本（`tests/test_rt_assembly.cppm` 的 Q6 读数）。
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
		tri.indexType = vk::IndexType::eUint32;  // 引擎内建几何的索引口径（cubeIndices = uint32）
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
	// 启动期建一次、之后只被 ray query 读 ⟹ fast-trace 而非 fast-build（与夹具同口径）
	info.flags = vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastTrace;
	info.geometryCount = 1;
	info.pGeometries = &geom;
	return info;
}

/**
 * 三角形数：带索引看索引、去索引看顶点（与引擎两侧同口径：`cubeIndices.size() / 3`、gltf 的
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

RtAssembly::RtAssembly(RGL::DeviceContext& device, RGL::Resources& resources)
	: impl(std::make_unique<Impl>(
		Impl{.device = device, .resources = resources, .enabled = device.rtgiEnabled()})) {}

RtAssembly::~RtAssembly() {
	// 🔴 "录了却从未提交"必须出声：这种形态下 count() **看着是对的**，而 GPU 上一枚加速结构都没有
	// ——正是本项目最反感的那种"看起来已完工"。正常路径由装配层调 submitBuilds()，走到这里说明漏了。
	if (impl->cmd && !impl->submitAttempted) {
		if (auto* logger = RLLogger::getInstance())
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
		emitBuildBarrier(cmd, vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
			vk::AccessFlagBits2::eAccelerationStructureReadKHR
				| vk::AccessFlagBits2::eAccelerationStructureWriteKHR);

		self.backingBytes += sizes.accelerationStructureSize;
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

std::expected<void, Error> RtAssembly::submitBuilds() {
	auto& self = *impl;
	if (!self.enabled)
		return {};  // 门关：零调用、零日志（门关态冒烟里"没有 BLAS 汇总行"就是这条的判据）
	self.submitAttempted = true;
	const uint64_t startNs = self.firstBuildNs != 0u ? self.firstBuildNs : steadyNowNs();
	if (self.cmd) {
		try {
			// 最后一条 barrier：AS 内容对后续 shader 可见。放在**全部构建之后**补一条，而不是逐条
			// 构建各带一个 COMPUTE_SHADER dst——录制时并不知道哪一条是最后一条，而一条全局 barrier
			// 覆盖此前所有构建，语义严格更强。
			emitBuildBarrier(*self.cmd, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eAccelerationStructureReadKHR);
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
	}
	if (auto* logger = RLLogger::getInstance()) {
		// 本行是刀 5b 的主要可观测产物：条数 / 显存两笔账 / 整段耗时。耗时口径 = 首次 buildBlas
		// → 本次 wait 结束，含 1591 次尺寸查询与录制，也含那一次 GPU 构建往返（只计 CPU 侧录制时间
		// 会把"构建其实很慢"这件事完全藏起来）。
		logger->info("rtgi: BLAS 装配 {} 条 / AS backing={} B / scratch 峰值={} B（增长 {} 次）"
			"/ 耗时 {:.2f} ms", self.entries.size(), self.backingBytes, self.scratchPeakBytes,
			self.scratchGrowths, toMs(steadyNowNs() - startNs));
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

}  // namespace RGL
