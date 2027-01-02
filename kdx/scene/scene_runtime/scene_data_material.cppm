/**
 * scene_data_material —— per-object **材质扩展表**（ObjectMaterialExt）的布局常量（kdxscene）。
 *
 * 为什么单独一模块（判据 = 职责边界，先例 = scene_data_water）：`scene_data.cppm` 顶在
 * 500 代码行护栏上（加本表前实测恰 500），而本区的「基址 / 容量 / 步长 / 字节数 / 哨兵偏移」
 * 是自包含的几条事实，不碰 `SceneDataService` 的任何私有成员。拆出去 = 主文件只保留
 * 「基址 = 水面区尾按 256 对齐」这一条派生关系与总字节数，本模块承载本区的全部常量。
 *
 * 基址 = 水面参数区末端 1003264 按 `kSceneRegionAlign`（256）取整 → **1003264**（已对齐）。
 * `scene_data.cppm` 里有一条 `static_assert` 把它与
 * `alignUp(kSceneDataWaterOffset + kSceneDataWaterBytes, kSceneRegionAlign)` 相连，
 * 前区任一容量改动都会同时红。
 *
 * 条目语义 / 零扩展约定 → `scene.slang` 的 `ObjectMaterialExt` 注释；读取面 =
 * `scene_tables.slang` binding 54；写端 = `scene_data_writes.cppm::writeObjectMaterialExtRegion`；
 * 哨兵生命周期与其余 per-object 表相同（分配期写一次，见 `writeSceneSentinels`）。
 */
export module scene_data_material;

import kdxstd;
import scene_forward_types_generated;  // ObjectMaterialExt（stride 的唯一来源）

namespace Knodax {

/** 材质扩展表在 scene data buffer 中的字节偏移（256B 对齐）。 */
export inline constexpr uint32_t kSceneDataObjectMaterialExtOffset = 1003264;
/** 条目字节数 = 生成 struct 的 sizeof（shader 侧由反射实查，C++ 侧漂移即编译失败）。 */
export inline constexpr uint32_t kSceneDataObjectMaterialExtStride = sizeof(ObjectMaterialExt);
/** 可用容量与其余 per-object 表相同（都按 objectIndex 索引 ⟹ 容量必须一致）。 */
export inline constexpr uint32_t kSceneDataObjectMaterialExtCapacity = 4096;
/** 区字节数 = (可用容量 + 1 个毒化哨兵) × stride（哨兵加宽的是**区**，不是容量）。 */
export inline constexpr uint32_t kSceneDataObjectMaterialExtBytes =
	(kSceneDataObjectMaterialExtCapacity + 1u) * kSceneDataObjectMaterialExtStride;
/** 哨兵元素字节偏移（= 表基址 + 可用容量 × stride = "下标 4096 那一格"）。 */
export inline constexpr uint32_t kSceneDataObjectMaterialExtSentinelOffset =
	kSceneDataObjectMaterialExtOffset
	+ kSceneDataObjectMaterialExtCapacity * kSceneDataObjectMaterialExtStride;

// stride 是 shader 契约 ObjectMaterialExt 的布局（W-A3a 起 96B：旧 10 字段
// 0/4/8/12/16/32/36/40/44/48 + 光瓣数据面 64/68/72/76/88/92，scalar layout 无 padding）。
// 生成物自带逐字段 offsetof 断言，这里钉的是"区容量口径"。
static_assert(kSceneDataObjectMaterialExtStride == 96,
	"ObjectMaterialExt must stay 96B (16 fields, scalar layout: 0/4/8/12/16/32/36/40/44/48 + 64/68/72/76/88/92)");
static_assert(kSceneDataObjectMaterialExtCapacity == 4096,
	"usable capacity must stay 4096 (the sentinel widens the REGION, never the capacity)");
static_assert(kSceneDataObjectMaterialExtOffset % 256 == 0,
	"material-ext region base must be 256B aligned (subrange descriptor VUID-12351)");
static_assert(kSceneDataObjectMaterialExtSentinelOffset == 1396480,
	"sentinel absolute address drifted (hand-computed: base 1003264 + 4096×96)");

}  // namespace Knodax
