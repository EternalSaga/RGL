/**
 * scene_data_writes —— scene data staging 的**写端接缝**（kdxscene，无 VkDevice ⟹ 可单测）。
 *
 * ## 为什么从 `scene_data.cppm` 拆出（判据 = 职责边界，不是文件余量）
 * `scene_data` 主模块回答两件事：「字节布局是什么」（各区基址/容量常量 + 静态断言）与
 * 「GPU 载体怎么建」（`SceneDataService` 的槽/描述符）。本模块回答第三件、且只回答它：
 * **每帧怎么把这些字节写进 staging**。三者的失效形态互不同轴——
 *   · 布局漂移 → 编译期 static_assert 红 / 读端按旧步长索引；
 *   · 服务/描述符错 → VUID-12350/12351、VVL 启动期报错；
 *   · **写端错 → 有效段越界踩哨兵、门关时留残值、容量越界静默截断**（没有任何 VVL，
 *     画面渐进式坏掉）。最后这条正好是 tests/test_scene_sentinel、tests/test_meshlet_ranges
 *     直接打的那批函数，拆出来后它们 import 本模块即可。
 * 触发点 = 室内场景 P2a 要在主文件追加材质扩展表，而主文件实测恰 500 代码行（护栏默认值），
 * 按职责把写端整族搬出，而不是压行数。
 *
 * ## 写端纪律（所有表共同的前提，逐条都有测试）
 *   · 毒化哨兵元素只在分配期由 `writeSceneSentinels` 写一次；每帧写者**永不碰**它
 *     （清零段止于哨兵之前——写成区宽 = 每帧拆一次护栏）；
 *   · 空 span = 整区清 0（构造性门关，不依赖 VMA 映射内存初值）；
 *   · 超容量返回 false，调用方抛并点名（**不静默截断**）。
 *
 * ## 与主模块的关系（单向，无环）
 * 本模块 `import scene_data;` 取布局常量与哨兵字；`scene_data` **不** import 本模块。
 * 消费者 = `vk_renderer:scene_staging`（每帧写）与 tests/（逐字节断言）。
 * 搬移是纯结构搬运：函数体与断言逐字未改，只多一枚 `writeObjectMaterialExtRegion`
 * 与哨兵窗口里的一行。
 */
module;
#include <glm/glm.hpp>  // 关节调色板元素类型 glm::mat4（import 不带的名字自己 include）

export module scene_data_writes;

import kdxstd;
import scene_data;  // 各区基址/容量/哨兵偏移 + kSceneSentinelWord（布局唯一真相源）
import scene_forward_types_generated;  // ObjectClusterRange / ObjectSkin / ObjectMaterialExt

namespace Knodax {

/**
 * 把各 per-object 表尾的**毒化哨兵元素**写进 staging（批 T0，§9.9 替代护栏本体）。
 *
 * 调用点**只有一个**：`Renderer::createSceneStaging` 分配每个 staging ring slot 之后各调一次。
 * 之后 `writeSceneStaging` 每帧只写各区的有效段（矩阵/MVP/材质三表 memcpy 长度 = 实际条目数，
 * 其余表经 writeTableRegion / writeClusterRangeRegion 的清零段止于哨兵之前），**永不碰**这些
 * 字节；每帧的 `kSceneDataBytes` 全量 `vkCmdCopyBuffer` 把毒值原样带进 device buffer ⟹
 * "分配时写一次"就一直在。
 *
 * 判据（有牙）：把任一 read 的下标临时 +capacity（正好读进哨兵）→ 两档锚点 sha 必变；
 * 还原回锚。这条排掉"哨兵其实没被毒化 / 位置不对 / 每帧被覆盖"三种护栏失效。
 *
 * @param staging 整块 scene data staging（大小须 ≥ `kSceneDataBytes`）
 */
export inline void writeSceneSentinels(std::span<std::byte> staging) {
	const auto fill = [&](uint32_t offset, uint32_t bytes) {
		for (uint32_t i = 0; i < bytes; i += sizeof(uint32_t)) {
			const uint32_t word = kSceneSentinelWord;
			std::memcpy(staging.data() + offset + i, &word, sizeof(word));
		}
	};
	fill(kSceneDataObjectMatrixSentinelOffset, kSceneMatrixStride);
	fill(kSceneDataMvpTableSentinelOffset, kSceneMatrixStride);
	fill(kSceneDataDrawTableSentinelOffset, kSceneDrawStride);
	fill(kSceneDataClusterRangeSentinelOffset, kSceneDataClusterRangeStride);
	// B1a：两张新表复用同一份毒值机制（不另写第二份 fill），同样的"分配期写一次、每帧全量拷贝
	// 带进 device buffer、writeSceneStaging 永不覆盖"生命周期。
	fill(kSceneDataObjectSkinSentinelOffset, kSceneDataObjectSkinStride);
	fill(kSceneDataJointPaletteSentinelOffset, kSceneDataJointPaletteStride);
	// P2a：材质扩展表（per-object，stride = sizeof(ObjectMaterialExt)，W-A3a 起 96B）。
	fill(kSceneDataObjectMaterialExtSentinelOffset, kSceneDataObjectMaterialExtStride);
}

/**
 * 把 per-object 簇区间表写进 staging 的 ★1-a1i 尾区（**可测接缝**：本函数不需要 VkDevice，
 * 故「门关 = 整区全 0」与「有效段之外清零」两条能在 `just test` 里逐字节验）。
 *
 * 先清尾再写有效段 = 「门 `meshlet.assets` 关（表空）⟹ 整区全 0」是**构造性**成立，不依赖
 * staging 映射内存的初值（VMA 不保证新分配内存为 0，未初始化字节会静默变成一条假区间）。
 *
 * @param staging 整块 scene data staging（大小须 ≥ `kSceneDataBytes`，调用方 =
 *                `Renderer::writeSceneStaging`，尺寸由 `SceneDataService::ensure` 保证）
 * @param ranges  按 objectSlot 索引的表（空 = 门关）
 * @return false = 表超出容量（调用方报错；**不静默截断**——截断的失效形态是「排在容量之外
 *         的实例没有区间」= 静默少画一块，与 `objectDraws` 的容量契约同纪律）
 */
export [[nodiscard]] inline bool writeClusterRangeRegion(
	std::span<std::byte> staging, std::span<const ObjectClusterRange> ranges) {
	if (ranges.size() > kSceneDataClusterRangeCapacity)
		return false;
	const size_t usedBytes = ranges.size() * sizeof(ObjectClusterRange);
	auto* tail = staging.data() + kSceneDataClusterRangeOffset;
	if (usedBytes > 0)
		std::memcpy(tail, ranges.data(), usedBytes);
	// 🔴 清零段**止于哨兵之前**（批 T0）：写成 `kSceneDataClusterRangeBytes - usedBytes` 会把
	// 表尾那个毒化哨兵元素一起抹成 0 = 每帧拆一次护栏（§9.9 的"写一次就一直在"前提正是
	// "没人每帧覆盖它"）。tests/test_scene_sentinel 的「写侧不覆盖哨兵」用例钉死这条。
	std::memset(tail + usedBytes, 0,
		static_cast<size_t>(kSceneDataClusterRangeCapacity) * sizeof(ObjectClusterRange)
			- usedBytes);
	return true;
}

/**
 * 通用 per-object 表写端（ObjectSkin / 关节调色板 / 材质扩展共用）。
 * 与 writeClusterRangeRegion 同形：先写有效段、清零段止于哨兵之前，故"空 span = 整区全 0"
 * 构造性成立（不依赖 VMA 新分配内存的初值），且每帧都**不碰**分配期写一次的毒化哨兵。
 * @return false = 条目数超容量（调用方抛并点名，不静默截断——同 objectDraws 契约）
 */
template <typename T>
[[nodiscard]] inline bool writeTableRegion(std::span<std::byte> staging, uint32_t offset,
	uint32_t capacity, std::span<const T> entries) {
	if (entries.size() > capacity)
		return false;
	const size_t usedBytes = entries.size() * sizeof(T);
	std::byte* tail = staging.data() + offset;
	if (usedBytes > 0)
		std::memcpy(tail, entries.data(), usedBytes);
	std::memset(tail + usedBytes, 0, static_cast<size_t>(capacity) * sizeof(T) - usedBytes);
	return true;
}

/** ObjectSkin 表（按 objectSlot 索引；jointCount 由 B1b 的 animationSystem 经 paletteOffset 填）。 */
export [[nodiscard]] inline bool writeObjectSkinRegion(std::span<std::byte> staging,
	std::span<const ObjectSkin> skins) {
	return writeTableRegion(staging, kSceneDataObjectSkinOffset,
		kSceneDataObjectSkinCapacity, skins);
}

/** 关节调色板区（mat4 列主序；门关 span 空 = 整区全 0，B1b 门开时写绑定姿态）。 */
export [[nodiscard]] inline bool writeJointPaletteRegion(std::span<std::byte> staging,
	std::span<const glm::mat4> palettes) {
	return writeTableRegion(staging, kSceneDataJointPaletteOffset,
		kSceneDataJointPaletteCapacity, palettes);
}

/**
 * P2a：per-object 材质扩展表（按 objectIndex 索引；空 span = 整区全 0 = 无扩展的老场景路径，
 * shader 侧 `tangentNormalYSign()` 把 0 归标准 +1、`hasShadingExt()` 为假）。
 * @return false = 条目数超容量（调用方抛并点名，同其余表契约）
 */
export [[nodiscard]] inline bool writeObjectMaterialExtRegion(std::span<std::byte> staging,
	std::span<const ObjectMaterialExt> exts) {
	return writeTableRegion(staging, kSceneDataObjectMaterialExtOffset,
		kSceneDataObjectMaterialExtCapacity, exts);
}

}  // namespace Knodax
