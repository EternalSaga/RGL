module;
#include <fmt/format.h>  // 抛错消息（与 rtgi_restir:impl 同一条：接口侧不碰 fmt）
#include <vk_mem_alloc.h>  // VMA 分配类型 + vmaFlushAllocation（VmaRaii 不导出 C 层，各单元同款自含）
export module rtgi_restir_offsets;

/**
 * rtgi_restir_offsets —— ReSTIR GI spatial 的**邻居偏移表**：图案定义（纯 CPU）+ 它的
 * 唯一一枚自有 GPU 资源（host-visible buffer + descriptor heap 槽）。
 *
 * ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
 *
 * `rtgi_restir` 那份文件头原本写着「资源全部是**借来的槽号**，本模块零自有 GPU 资源」，
 * 而接进规格 §2.7 的邻居图案之后这句话不再成立：本段多了一枚**自己拥有**的 buffer。它与该模块
 * 其余四条 pass 节点体在三个维度上都不是一回事：
 *  ① **所有权方向**：其余四条只读别人发的槽号（烘焙的 traceSlots / RT 缓存的图 / 装配层的
 *    采样槽），析构各只毁一枚 shader object；本单元**创建并持有** GPU 资源，析构就是
 *    `vmaDestroyBuffer`。把"借"和"有"混在一个文件头里，那条红线就只能对一半读者说话。
 *  ② **生命周期阶段**：本单元的全部工作在构造期一次做完（生成 → memcpy → 写描述符），
 *    之后逐帧只读；节点体是"每帧 record 一次"的执行体。两者的失效形态也不同轴——
 *    本单元错 = 图案/布局/地址错（邻居全是垃圾但画面照动），节点体错 = 合并代数错。
 *  ③ **要不要设备**：`makeRestirNeighborOffsets` 是**纯函数**，按 AGENTS「引擎四库分层」
 *    那条唯一判据（这段逻辑需不需要一个 VkDevice 才能跑）它今天就能在 `just test` 里跑；
 *    而 `createRestirNeighborOffsetTable` 必须吃 device + resources。两者放一起时，
 *    判据的"哪一半可测"必须靠注释说；拆开之后靠 import 面说。
 * ⟹ 一条边界同时管着"图案是什么"与"它怎么到 GPU"，而这两半的读者不同（前者是算法对账，
 *   后者是资源装配），所以它们住同一个**新**模块而不是搬进某个有余量的旧模块。
 *
 * ## 与规格的对应（§2.7）
 *
 * 图案 = 本仓自己的二维低差异圆盘序列：Halton(base 2, 3) 的前 8192 项经同心映射
 * （Shirley–Chiu）落到单位圆盘，直接存 `float2`、**不做任何整数量化**，半径上界精确为 1.0。
 * 项数 8192 = 2 的幂，取表掩码 = `8191`（`idx = (startIdx + i) & 8191`）。完整定义与
 * 性质（半径上界 / 不重复 / 均值）逐字写在下面 `makeRestirNeighborOffsets` 的文件头。
 * 容器 = 反射契约类型 `RestirNeighborOffset`（8B = float2）。
 *
 * ⚠ **这张表被吃的方式两条 pass 不一样**（口径 → 规格 §2.7）：GI spatial 从 2026-11-13 起
 * **只吃半径**（`r_i = |table[idx]|`，方向由 `restir_spatial.comp.slang` 的扇区分层现算，
 * 表项的极角一次都不吃）；DI spatial 仍吃**完整二维偏移**。把 GI 那侧改回"二维值直接当偏移"
 * 不会崩、也不报错——它只是把 shader 里的分层**静默抵消**（随机方向 + 随机方向仍是随机方向），
 * 判据 = `tests/test_restir_gi.cppm` 的「spatial 邻居选取」用例（旧写法回来就大面积红）。
 * 另：默认半径 32 下有 **13/8192** 项截断后是 (0,0)（圆心附近本来就有项，不是配错），
 * 所以吃这张表的 pass 都得处理"邻居 = 本像素"这一格（GI 的处置 = 跳过，见规格 §3.3）。
 */

import kdxstd;
import kdxvk;
import VmaRaii;             // VmaBuffer / VmaAllocatorRAII
import vk_device;           // DeviceContext
import vk_resources;        // Resources（allocator + descriptor heap + allocSlot）
// 元素契约的生成物（RestirNeighborOffset，8B）。布局主人 = shaders/restir_gi_offsets.slang，
// 本模块只消费生成物，不定义布局（AGENTS 项目哲学第 2 条：人不算偏移）。
export import restir_gi_offsets_types_generated;

namespace Knodax {

namespace {

/** 装配失败统一构造（消息前缀点名词，逐字同 `rtgi_restir:impl` 的 `refuseRtgiRestir` 形态）。 */
[[noreturn]] void refuseRtgiOffsets(std::string message) {
	throw std::runtime_error(fmt::format("rtgi restir: {}", std::move(message)));
}

/**
 * Halton 序列的**标准 radical inverse**：把 `index` 在 `base` 进制下的小数位倒过来。
 *
 * 写成显式循环而不是查表/递推：`count` 参数化之后（测试跑小表验前缀）序列必须只依赖
 * `index` 本身 ⟹ 小表必是大表的前缀。float 逐位累加，与 `makeRestirNeighborOffsets`
 * 文件头里的公式逐字同式。
 */
float radicalInverse(uint32_t base, uint32_t index) {
	const float baseF = static_cast<float>(base);
	float inv = 1.0f / baseF;
	float result = 0.0f;
	while (index != 0u) {
		result += static_cast<float>(index % base) * inv;
		index /= base;
		inv /= baseF;
	}
	return result;
}

/** 单位圆盘内的一点（只在生成器内部流转；落到表里时写进反射契约类型）。 */
struct DiscPoint {
	float x = 0.0f;
	float y = 0.0f;
};

/**
 * **同心映射（Shirley–Chiu）**：把单位方形点 `(u, v) ∈ [0,1)²` 映到单位圆盘。
 *
 * 公式逐字同 `makeRestirNeighborOffsets` 的文件头（规格 §2.7）：把方形切成四块三角形，
 * 每块按面积均匀地缠到圆盘上 ⟹ 圆盘上的点按**面积**均匀分布，而不是像 `r = sqrt(u)` 那种
 * 极坐标映射在半径方向留下可分辨的环。`(a, b) = (0, 0)` 时两支都会除零，单独返回圆心。
 *
 * 半径上界由构造本身保证：`r = max(|a|, |b|) ≤ 1`，乘 `(cosθ, sinθ)` 模长恒等于 `|r|`。
 */
DiscPoint concentricDisc(float u, float v) {
	constexpr float kPi = 3.14159265358979323846f;
	constexpr float kQuarterPi = kPi / 4.0f;
	const float a = 2.0f * u - 1.0f;
	const float b = 2.0f * v - 1.0f;
	if (a == 0.0f && b == 0.0f)
		return {};
	float r = 0.0f;
	float theta = 0.0f;
	if (std::abs(a) > std::abs(b)) {
		r = a;
		theta = kQuarterPi * (b / a);
	} else {
		r = b;
		theta = kPi / 2.0f - kQuarterPi * (a / b);
	}
	return {.x = r * std::cos(theta), .y = r * std::sin(theta)};
}

}  // namespace

// ── 图案（纯 CPU，无设备）─────────────────────────────────────────────────────────────────

/**
 * 邻居偏移表的项数 = 8192（规格 §2.7：2 的幂，序号掩码 = 8191）。
 * 🔴 shader 侧 `restir_spatial.comp.slang::kNeighborOffsetMask` 必须是本值 − 1（两份真相由
 * `tests/test_restir_gi.cppm` 的源树对账钉住：两边各与字面量 8191 比一次）。
 */
export inline constexpr uint32_t kRestirNeighborOffsetCount = 8192u;

/** 环形取表掩码（= 项数 − 1；项数是 2 的幂，所以"取模"写成"与掩码"）。 */
export inline constexpr uint32_t kRestirNeighborOffsetMask = kRestirNeighborOffsetCount - 1u;

/**
 * 生成邻居偏移表（**纯函数，无设备**）：Halton(base 2, 3) → 同心映射 → 单位圆盘。
 *
 * ## 构造（完整定义，规格 §2.7 与本函数逐字同式）
 *
 * 取 Halton 序列前 `count` 项、索引从 1 起（跳过第 0 项 = 原点），第 `i` 项：
 *
 * ```
 * u = radicalInverse(2, i);  v = radicalInverse(3, i)      // 标准 radical inverse
 * a = 2u − 1;  b = 2v − 1
 * if (a == 0 && b == 0):  (x, y) = (0, 0)
 * else if (|a| > |b|):    r = a;  θ = (π/4)·(b/a)
 * else:                   r = b;  θ = π/2 − (π/4)·(a/b)
 * (x, y) = (r·cosθ, r·sinθ)                                // 同心映射（Shirley–Chiu）
 * ```
 *
 * 性质（机器判据全在 `tests/test_restir_gi.cppm`）：
 *  - 半径上界**精确为 1.0**：映射把单位方形映进单位圆盘，`|(x,y)| = |r| ≤ 1`；Halton 点
 *    永远取不到方角，所以严格小于 1（实测最大半径 0.9998984）。
 *  - 8192 项**互不重复**（序列无重复点，映射是双射除原点外 ✓）；均值 ≈ 0（对称性）。
 *  - 分量**不经过任何整数量化**：直接是 float2，表里存的就是映射算出的值。
 *
 * 🔴 这是**本仓自己的构造**，不再继承任何外部实现的量化口径：表项直接就是单位圆盘坐标，
 *   像素尺度只由 `neighborRadius`（spatial 的 push 字段）给，两者相乘不夹带别处的常数对或整数量化。
 *   （早先那版带整数量化的图案已整段删除，不进本仓的历史叙述。）
 *
 * @param count 项数（默认 = `kRestirNeighborOffsetCount`；参数化只为让测试能跑小表验序列前缀，
 *              **产品路径只有一个调用点、用默认值**）
 * @return 恰好 `count` 项（第 i 项只依赖 i ⟹ 小表必是大表的前缀）
 */
export [[nodiscard]] std::vector<RestirNeighborOffset> makeRestirNeighborOffsets(
	uint32_t count = kRestirNeighborOffsetCount) {
	std::vector<RestirNeighborOffset> offsets;
	offsets.reserve(count);
	// 索引从 1 起：Halton 的第 0 项 radical inverse 全 0，映射给 (0,0) —— 那是一个
	// "邻居 = 本像素自己"的退化项，跳过（与规格 §2.7 同一条）。
	for (uint32_t index = 1u; offsets.size() < count; ++index) {
		const DiscPoint p = concentricDisc(radicalInverse(2u, index), radicalInverse(3u, index));
		// 🔴 **指定初始化**（AGENTS 项目哲学第 2 条末尾那条红线：跨侧布局的 struct 一律指定
		// 初始化）。位置聚合初始化在这里编得过、跑得对，但生成物一旦改字段名或换序，
		// 它就把 x 写进 y —— 而 R4 只比 sizeof，不比"哪个分量进了哪个字段"。
		offsets.push_back({.offsetX = p.x, .offsetY = p.y});
	}
	return offsets;
}

// ── 自有资源（要设备）─────────────────────────────────────────────────────────────────────

/**
 * 邻居偏移表的**持有者**：buffer + 它在 descriptor heap 里的槽号。
 *
 * 🔴 两样**必须同生同死**，所以做成一个 struct 而不是两个成员：描述符里存的是
 * `VkDeviceAddress`（不是描述符对象），buffer 一析构那个地址就悬空，而**没有任何一层会报错**
 * （VVL 只在 descriptor 写入时校验非零，不校验存活）。合成一个类型之后，"只留了槽号、
 * buffer 成了局部量"这一格在类型上不可表示。
 * 消费者 = `RtgiRestirSpatial`（它必须是本类型的成员，且声明早于 shader object）。
 */
export struct RestirNeighborOffsetTable {
	/** host-visible + BDA 的表本体（8192 × 8B = 64 KiB，构造期写一次、之后只读）。 */
	VmaBuffer buffer;
	/** 它在 descriptor heap 里的槽号（`g_neighborOffsets` 烘的就是它）。 */
	uint32_t slot = 0u;
};

/**
 * 建 spatial 的邻居偏移表：buffer（host-visible + BDA）→ memcpy → 领堆槽 → 写描述符，一次做完。
 *
 * 🔴 四步**必须是一个函数**：分四处写就可能只漏一步，而"buffer 建了但描述符没写"这一格的
 * 现场是描述符指向堆槽初值（地址 0 或上一张图的地址）—— 不崩、VVL 只在写入时校验非零，
 * 画面只是"邻居全是垃圾"。返回持有者而不是往调用方成员上写，也是为了让"两样一起到手"成为类型。
 *
 * 逐字照 `gpu_cull_impl.cppm::createCullBuffers` 的候选表那一段（同一套 usage / 同一套映射），
 * 只多一次 `vmaFlushAllocation`（理由在 `meshlet_geometry_impl` 第 3 条：映射内存不保证
 * host-coherent，coherent 上这次调用是 VMA 内部提前返回，代价为零）。
 *
 * @throw std::runtime_error 四步任一步失败（消息点名是哪一步）
 */
export [[nodiscard]] RestirNeighborOffsetTable createRestirNeighborOffsetTable(
	DeviceContext& device, Resources& resources) {
	const auto offsets = makeRestirNeighborOffsets();
	const vk::DeviceSize bytes = offsets.size() * sizeof(RestirNeighborOffset);

	vk::BufferCreateInfo bi{};
	bi.size = bytes;
	// eStorageBuffer = shader 侧的 `StructuredBuffer<RestirNeighborOffset>`；eShaderDeviceAddress
	// = 描述符要存 BDA（普通 createBuffer 不查地址，getDeviceAddress() 恒 0 —— gpu_cull 首跑
	// VVL 实录：写描述符 address is zero）。
	bi.usage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	bi.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo ai{};
	ai.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	ai.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
		| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo adata{};
	auto created = resources.getAllocator().createBufferWithAddress(device.getDevice(), bi, ai,
		&adata, "restir.spatialOffsets");
	if (!created)
		refuseRtgiOffsets(fmt::format("邻居偏移表 buffer 创建失败：{}", created.error().describe()));
	auto* mapped = static_cast<RestirNeighborOffset*>(created->getMappedData());
	if (mapped == nullptr)
		refuseRtgiOffsets(fmt::format(
			"邻居偏移表 buffer 没有常驻映射（pMappedData = 0，MAPPED_BIT 没生效？bytes = {}）",
			bytes));
	std::memcpy(mapped, offsets.data(), static_cast<size_t>(bytes));
	vmaFlushAllocation(created->allocatorBlock->handle, created->allocation, 0, bytes);

	auto slotResult = resources.allocSlot(Knodax::SlotSegment::Runtime, "restir.spatialOffsets");
	if (!slotResult)
		refuseRtgiOffsets(fmt::format("邻居偏移表堆槽分配失败：{}", slotResult.error().describe()));
	const uint32_t slot = *slotResult;

	const vk::DeviceAddressRangeEXT range{created->getDeviceAddress(), bytes};
	vk::ResourceDescriptorInfoEXT desc{};
	desc.type = vk::DescriptorType::eStorageBuffer;
	desc.data.pAddressRange = &range;
	const auto addr = resources.getDescriptorHeap().getSlotCpuAddress(slot);
	if (!addr)
		refuseRtgiOffsets(fmt::format("邻居偏移表堆槽 {} 取 CPU 地址失败：{}", slot,
			addr.error().describe()));
	const vk::HostAddressRangeEXT dst{*addr, resources.getDescriptorHeap().getDescriptorSize()};
	device.getDevice().writeResourceDescriptorsEXT(
		std::array<vk::ResourceDescriptorInfoEXT, 1>{desc},
		std::array<vk::HostAddressRangeEXT, 1>{dst});
	// 🔴 地址为 0 = `createBufferWithAddress` 没查到地址（usage 缺 eShaderDeviceAddress 那一格）。
	// 写进描述符不报错，第一次 dispatch 才以"邻居全是未初始化"的形态露出来 —— 在这里出声。
	if (range.address == 0)
		refuseRtgiOffsets("邻居偏移表 buffer 的设备地址为 0（BDA 没查到）");
	return {.buffer = std::move(*created), .slot = slot};
}

/**
 * spatial 邻居样本数的**上界** = 8。判点在 `checkRestirSpatialPatternOrThrow`。
 *
 * 为什么是 8：`restir_spatial.comp.slang` 里那个"两轮必须对同一批邻居求值"的缓存位掩码
 * 只有 8 位可用（`cached |= 1u << i`，i 从 0 起，`uint` 的低 8 位）。超过它，第二轮会
 * **静默漏加** `piSum`（归一化偏小、画面整体偏亮，不报错、不 NaN）。
 * ⚠ 8 **不是**"旧的 8/1 档还能配回来"的意思：旧那张整数 3×3 表已被换掉，半径 1 在归一化
 *   表上会把全部偏移截成 0（见 `kRestirNeighborOffsetMaxRadius` 那条）。
 * 🔴 shader 侧**不写**这个上界（写进去就是第二个真相源；shader 拿什么跑什么才是对的）。
 */
export inline constexpr uint32_t kRestirSpatialSamplesMax = 8u;

/**
 * 表的最大半径的**闭式上界** = 1.0。
 *
 * 推导：同心映射给 `r = max(|a|, |b|) ≤ 1`，`(x, y) = r·(cosθ, sinθ)` ⟹
 * `sqrt(x²+y²) = |r| ≤ 1`。实测本表的最大半径是 **0.9998984**（Halton 点永远取不到方角，
 * 所以严格小于 1）。
 *
 * 🔴 它的意义是：**半径 ≤ 1/0.9998984 ≈ 1.0001 时，`int2(offset × radius)` 把 8192 项
 *   全部截成 (0,0)** ⟹ 每个"邻居"都是本像素自己 ⟹ 同一条 reservoir 被 `Combine` 多次
 *   ⟹ `M` 与 `weightSum` 一起双计（有偏、不报错）。默认档（32）下最大偏移是 31 个半分辨率
 *   像素；判据在 `tests/test_restir_gi.cppm`（把"半径 1 全退化"钉成断言，免得下一个人以为
 *   `radius = 1` 就是旧的 3×3 档）。
 */
export inline constexpr float kRestirNeighborOffsetMaxRadiusBound = 1.0f;

/**
 * 邻居图案两枚参数的**合法域判点**（纯函数，无设备 ⟹ `just test` 直接测）。
 *
 * ## 为什么单独一个函数（而不是写在构造函数体里）
 *
 * 同一条判据此前住在 `RtgiRestirInit::candidates` 与 `RtgiRestirTemporal::historyWindow` 的
 * 构造函数体里，结果是**那两条今天没有任何机器测试**（构造它们要一整个 DeviceContext +
 * RT 缓存 + 烘焙）。把判据抽成纯函数之后，"越界必须拒而不是钳"这件事第一次有了能跑的断言，
 * 而构造函数只是它的调用点（判据仍然只有一份）。
 *
 * @throw std::runtime_error samples 不在 `1..kRestirSpatialSamplesMax`，或 radius 不
 *        `> 0 且有限`
 *        （**含 NaN**：写成 `radius <= 0` 会放 NaN 过去，而 NaN 半径让
 *        `int2(offset * NaN)` 给出未定义的邻居下标）
 */
export void checkRestirSpatialPatternOrThrow(uint32_t samples, float radius) {
	// 越界拒启动而**不钳制**：钳制 = 静默换档，比笔误更坏（逐字同 `RtgiRestirInit` 的
	// candidates 与 `RtgiRestirTemporal` 的 historyWindow 那两条裁决）。
	if (samples < 1u || samples > kRestirSpatialSamplesMax)
		refuseRtgiOffsets(fmt::format(
			"rtgi.restir_spatial_samples = {} 越界（合法域 1..{}）。上界 {} = shader 里那个"
			"`cached` 位掩码只有 {} 位（`1u << i`），超过它第二轮会**静默漏加** `piSum`"
			"（归一化偏小、画面整体偏亮，不报错）。0 = 一条邻居都不看，本段退化成透传，"
			"而图里那条 pass 照跑、日志照报 spatial 开。拒启动而不钳制：钳制 = 静默换档",
			samples, kRestirSpatialSamplesMax, kRestirSpatialSamplesMax, kRestirSpatialSamplesMax));
	// `!(radius > 0)` 而不是 `radius <= 0`：后者放 NaN 过去（NaN 的任何比较都是 false），
	// 而 NaN 半径会让 `int2(offset * NaN)` 给出未定义的邻居下标。
	// 🔴 同时拒**非有限**值（±inf）：`inf > 0` 为真，而 inf 半径同样让邻居下标未定义。
	//   ⚠ 这里**不**引入幅度上界 —— "半径多大算合法"没有标准答案，加一个数就是凭空多一档，
	//   而 `isfinite` 是精确判据（有限/非有限），不是阈值。
	if (!(radius > 0.0f) || !std::isfinite(radius))
		refuseRtgiOffsets(fmt::format(
			"rtgi.restir_spatial_radius = {} 非法（必须 > 0 且有限）。半径 0 = 每个邻居都落回本像素自己"
			" ⟹ 同一条 reservoir 被 `Combine` {} 次 ⟹ `M` 与 `weightSum` 一起双计，有偏且不报错。"
			"标准默认 32.0（实际最大偏移 = 32 × 0.9998984 ≈ 31 个半分辨率像素）。"
			"⚠ 本判据**只**拒 0 与非有限值，不拒「小而不为零」的半径：radius ∈ (0, 1.0001] 同样"
			"会让全部 8192 项偏移向零截断成 (0,0)（表的最大半径 0.9998984），退化形态与半径 0 一样。"
			"没有把下界抬到那里，是因为抬下界要选一个数（多大算「够大」没有标准答案 = 凭空多一档），"
			"而标准只规定默认 32。要跑旧的整数 3×3 档请接回那张表，不是调本键。",
			radius, samples));
}

}  // namespace Knodax
