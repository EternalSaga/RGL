/**
 * scene_data_water —— 水面 v0 参数区的**布局常量**（kdxscene）。
 *
 * 为什么单独一模块：`scene_data.cppm` 已顶 500 代码行护栏（加水面区前 493），而水面区的
 * 「基址/字节数/契约尺寸」是**自包含**的三条事实，不需要 `SceneDataService` 的任何私有成员。
 * 拆出去 = 让 `scene_data.cppm` 只保留「与关节调色板尾的连接断言」这一条派生关系，同时
 * 不把水面常量塞进生成物或第二个服务类。
 *
 * 基址 = 关节调色板区末端 1003584 按 `kSceneRegionAlign`（256）取整 → 1003776。
 * 这是**文档化的常量**；`scene_data.cppm` 里有一条 `static_assert` 把它与
 * `alignUp(kSceneDataJointPaletteOffset + kSceneDataJointPaletteBytes, kSceneRegionAlign)`
 * 相连，改关节调色板容量会同时红。
 *
 * 字段布局/语义 → `scene.slang` 的 `WaterParamsBlock` 注释；默认值唯一真相源 =
 * `WaterTuning`（kdxbase）；消费者 = `water.comp.slang`（binding 53）。
 */
export module scene_data_water;

import kdxstd;
import scene_forward_types_generated;  // WaterParamsBlock（sizeof 的唯一来源）

namespace Knodax {

/** 水面参数区在 scene data buffer 中的字节偏移（256B 对齐）。 */
export inline constexpr uint32_t kSceneDataWaterOffset = 1003008;
/** 水面参数区字节数 = 契约 struct 的 sizeof（P1-E2 起 16×vec4 = 256B，恰好填满
 *  kSceneRegionAlign 的 256B 对齐间隙 ⟹ 后续区基址不动）。 */
export inline constexpr uint32_t kSceneDataWaterBytes = sizeof(WaterParamsBlock);
static_assert(kSceneDataWaterBytes == 256,
	"WaterParamsBlock must stay 16×vec4 = 256B (binding 53 subrange, one 256B alignment gap)");

}  // namespace Knodax
