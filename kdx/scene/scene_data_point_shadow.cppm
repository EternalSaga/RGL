/**
 * scene_data_point_shadow —— 点光阴影策略区（`PointShadowPolicyBlock`）的布局常量（kdxscene）。
 *
 * 为什么单独一模块（判据 = 职责边界，先例 = scene_data_water / scene_data_material /
 * scene_data_transmission）：`scene_data.cppm` 顶在 500 代码行护栏上，而本区的「基址 /
 * 字节数 / 契约 sizeof」是自包含的几条事实，不碰 `SceneDataService` 的任何私有成员。
 * 拆出去后主文件只保留「基址 = 透射参数区尾按 256 对齐」这一条派生关系与总字节数。
 *
 * ## 这区装什么（I2 Phase 1b / 3a）
 * `PointShadowPolicyBlock`（scene.slang，binding 73）= 点光阴影策略的 GPU 字节形态
 * （近/远后端、分层度量与阈值、SSP、EVSSM 预算、per-light 覆盖）。策略归编辑器/配置
 * 所有（docs/I2_混合阴影_plan.md §3.1/§3.4），引擎只提供后端原语 + 契约 + 默认 preset。
 * 生产端 = `frame_draw_list::pointShadowPolicyBlockOf`（配置 → 线上编码，唯一编码点）；
 * 决策函数 = `point_shadow_policy.slang`；旧档 `off`/`rt` 写全零块（构造性逐位不变）。
 *
 * 紧随其后的 `PointShadowFaceBlock`（binding 74）= 点光 EVSSM 的固定容量 CPU→GPU 数据
 * （面 view-proj、灯参数、图集布局、tile 映射）。生产端 =
 * `render_list_point_shadow::selectPointEvssmLights`；旧档与 `rt_ssp` 写零块（映射全 −1）。
 *
 * 区基址 = 透射参数区末端 1396752 按 `kSceneRegionAlign`（256）取整 → **1396992**
 * （策略区），face 区 = 策略区尾 1397184 取整 → **1397248**。
 * `scene_data.cppm` 里两条 `static_assert` 把它们与前区相连，并派生 `kSceneDataBytes`。
 */
export module scene_data_point_shadow;

import kdxstd;
import scene_forward_types_generated;  // PointShadowPolicyBlock（区字节数的唯一来源）

namespace Knodax {

/** 点光阴影策略区在 scene data buffer 中的字节偏移（256B 对齐）。 */
export inline constexpr uint32_t kSceneDataPointShadowPolicyOffset = 1396992;
/** 区字节数 = 生成 struct 的 sizeof（C++ 侧漂移即编译失败）。 */
export inline constexpr uint32_t kSceneDataPointShadowPolicyBytes = sizeof(PointShadowPolicyBlock);

static_assert(kSceneDataPointShadowPolicyBytes == 192,
	"PointShadowPolicyBlock must stay 192B (12×vec4: 4 scalar vec4 + overrides[8])");
static_assert(kSceneDataPointShadowPolicyOffset % 256 == 0,
	"point shadow policy region base must be 256B aligned (subrange descriptor VUID-12350)");

/**
 * 点光 EVSSM face 数据区（I2 Phase 3a）的基址 = 策略区尾 1397184 按 256 取整 → **1397248**。
 * `scene_data.cppm` 里有一条 static_assert 把它与策略区尾的 alignUp 相连。
 */
export inline constexpr uint32_t kSceneDataPointShadowFaceOffset = 1397248;
/** 区字节数 = `PointShadowFaceBlock` 的 sizeof（4352B = 3072 + 768 + 4×128）。 */
export inline constexpr uint32_t kSceneDataPointShadowFaceBytes = sizeof(PointShadowFaceBlock);

static_assert(kSceneDataPointShadowFaceBytes == 4352,
	"PointShadowFaceBlock must stay 4352B (48 face matrices + 48 nearRange + 4×8 light vec4)");
static_assert(kSceneDataPointShadowFaceOffset
		== (kSceneDataPointShadowPolicyOffset + kSceneDataPointShadowPolicyBytes + 255u) / 256u * 256u,
	"point shadow face region base must stay the policy tail aligned to 256");
static_assert(kSceneDataPointShadowFaceOffset % 256 == 0,
	"point shadow face region base must be 256B aligned (subrange descriptor VUID-12350)");

}  // namespace Knodax
