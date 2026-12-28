module;
export module render_mode;

import kdxstd;
import material_lobes;               // SurfaceModel（GPU/派生侧的既有枚举）
import scene_forward_types_generated;  // MaterialClass（反射生成 enum，case 值真相源 = schema）

/**
 * render_mode —— **唯一数值渲染模式通道**（材质渲染模式匹配的唯一真相源）。
 *
 * ## 这条缝为什么单独成模块
 *
 * `RenderMode` 同时被资产装载（sidecar `render_mode`）、管线路由（`resolvePipelineSpecName` /
 * `material_wiring`）、材质类别派生（`MaterialClass`）与光瓣派生（`SurfaceModel`）消费。
 * 它不依赖 Vulkan/ECS，也不该把 `material_lobes` 的算术卷进来；放在 kdxbase 独立模块后，
 * 访问路径只认数值枚举，不再有按 `style`/材质名/`surface_model` 字符串猜测的分支。
 *
 * ## 字符串只留给人和 GUI
 *
 * `renderModeName` / `renderModeFromName` 是**唯一显示名映射**：只用于 GUI/日志/数据档边界
 * 转换。`RenderMode` 本身是固定数值 anchor（`enum class` 的序数值），渲染路由查表按数值走。
 * 不按名字猜模式、不做大小写不敏感/子串匹配。
 *
 * ## 映射是派生投影，不是第二套分类
 *
 * `MaterialClass`（shader/兼容视图）与 `SurfaceModel`（GPU `ObjectMaterialExt.surfaceModel` /
 * MaterialLobes 派生）都从同一个 `RenderMode` 派生；不允许再从名字/标签字符串各算一份。
 */
namespace Knodax {

/**
 * 渲染模式数值通道。值固定为 anchor（改值 = 契约变更，测试与数据档同步）。
 *
 * 前五项与 `SurfaceModel` 数值锚点同值（OpaquePbr=0 / TransmissivePbr=1 / Vegetation=2 /
 * UnlitEmissive=3 / WaterBody=4），便于日志与旧数据对照；Light 与 `proc_*` 变体是新通道
 * 独立覆盖项（不进 SurfaceModel，只投影到既有 MaterialClass 或 OpaquePbr）。
 */
export enum class RenderMode : uint32_t {
	OpaquePbr = 0,        ///< 标准不透明 PBR（默认回落）
	TransmissivePbr = 1,  ///< 标准透射（玻璃 / 灯罩）
	Vegetation = 2,       ///< 植被（强制电介质；环境镜面归零）
	UnlitEmissive = 3,    ///< unlit（无光照，只出自发光）
	WaterBody = 4,        ///< 水面（独立 pass，不参与 SSGI/GTAO 分账）
	Light = 5,            ///< 灯/光源类（MaterialClass::Light 的光照类别）
	// ── 程序化材质管线变体（configs/material_wiring.lua 的 proc_* SPV 路由）──
	ProcBrick = 6,
	ProcWood = 7,
	ProcStone = 8,
	ProcRock = 9,
	ProcGrass = 10,
	ProcThatch = 11,
	ProcLeather = 12,
	ProcMetal = 13,
	ProcLeaf = 14,
	ProcPaint = 15,
	ProcTile = 16,
	ProcWater = 17,
	ProcWaterweed = 18,
};

/** 全部 `RenderMode` 的完整清单（枚举值 → 名称的唯一遍历面，不手抄第二份名单）。 */
export inline constexpr std::array<RenderMode, 19> kRenderModes{
	RenderMode::OpaquePbr, RenderMode::TransmissivePbr, RenderMode::Vegetation,
	RenderMode::UnlitEmissive, RenderMode::WaterBody, RenderMode::Light,
	RenderMode::ProcBrick, RenderMode::ProcWood, RenderMode::ProcStone, RenderMode::ProcRock,
	RenderMode::ProcGrass, RenderMode::ProcThatch, RenderMode::ProcLeather, RenderMode::ProcMetal,
	RenderMode::ProcLeaf, RenderMode::ProcPaint, RenderMode::ProcTile, RenderMode::ProcWater,
	RenderMode::ProcWaterweed};

/**
 * `RenderMode` → canonical 显示名（snake_case）。
 * 🔴 唯一字符串映射：GUI/日志/数据档边界转换都消费本函数，不许在别处再写表。
 * 渲染路由/分类**不得**反向解析后字符串比较——直接按枚举数值查表。
 */
export [[nodiscard]] inline std::string_view renderModeName(RenderMode mode) {
	switch (mode) {
	case RenderMode::OpaquePbr: return "opaque_pbr";
	case RenderMode::TransmissivePbr: return "transmissive_pbr";
	case RenderMode::Vegetation: return "vegetation";
	case RenderMode::UnlitEmissive: return "unlit_emissive";
	case RenderMode::WaterBody: return "water_body";
	case RenderMode::Light: return "light";
	case RenderMode::ProcBrick: return "proc_brick";
	case RenderMode::ProcWood: return "proc_wood";
	case RenderMode::ProcStone: return "proc_stone";
	case RenderMode::ProcRock: return "proc_rock";
	case RenderMode::ProcGrass: return "proc_grass";
	case RenderMode::ProcThatch: return "proc_thatch";
	case RenderMode::ProcLeather: return "proc_leather";
	case RenderMode::ProcMetal: return "proc_metal";
	case RenderMode::ProcLeaf: return "proc_leaf";
	case RenderMode::ProcPaint: return "proc_paint";
	case RenderMode::ProcTile: return "proc_tile";
	case RenderMode::ProcWater: return "proc_water";
	case RenderMode::ProcWaterweed: return "proc_waterweed";
	}
	return {};
}

/**
 * canonical 显示名 → `RenderMode`（**大小写敏感精确匹配**，只用于数据档/GUI 边界转换）。
 * 未知名/空串 = nullopt；错误口径由调用方决定。
 */
export [[nodiscard]] inline std::optional<RenderMode> renderModeFromName(std::string_view name) {
	for (const RenderMode m : kRenderModes)
		if (renderModeName(m) == name)
			return m;
	return std::nullopt;
}

/** canonical 名的可读列表（`/` 分隔；错误消息用，由 kRenderModes + renderModeName 生成）。 */
export [[nodiscard]] inline std::string renderModeList() {
	std::string out;
	for (const RenderMode m : kRenderModes) {
		if (!out.empty())
			out += '/';
		out += renderModeName(m);
	}
	return out;
}

/**
 * 数值合法域判据：`raw` 必须是 `kRenderModes` 中某个枚举的序数值。
 * 用于资产 sidecar / 配置边界的严格值域校验（未知值拒绝，不回落）。
 */
export [[nodiscard]] inline bool isRenderModeValue(uint32_t raw) {
	for (const RenderMode m : kRenderModes)
		if (static_cast<uint32_t>(m) == raw)
			return true;
	return false;
}

/**
 * 唯一解析点（CPU 装载/资产边界一次）：显式数值覆盖优先；否则按物理/资产事实回落：
 *   1. `unlit`（KHR_materials_unlit）→ `UnlitEmissive`；
 *   2. `saturate(transmission) > 0` → `TransmissivePbr`；
 *   3. 其余 → `OpaquePbr`。
 * `Vegetation` / `Light` / `WaterBody` / `proc_*` 属特殊策略或管线变体，必须由显式数值
 * `render_mode` 声明，不能从材质名/style/surface_model 字符串猜。
 * @param unlit         KHR_materials_unlit 事实位
 * @param transmission  材质扩展 transmission 作者值
 * @param explicitMode  资产显式声明的 RenderMode（nullopt = 未声明）
 */
export [[nodiscard]] inline RenderMode resolveRenderMode(bool unlit, float transmission,
	std::optional<RenderMode> explicitMode = std::nullopt) {
	if (explicitMode)
		return *explicitMode;
	if (unlit)
		return RenderMode::UnlitEmissive;
	if (transmission > 0.0f)
		return RenderMode::TransmissivePbr;
	return RenderMode::OpaquePbr;
}

/**
 * `RenderMode` → `MaterialClass`（派生投影；shader/兼容视图的既有 enum）。
 * 程序化植物三件套归 Vegetation（光照侧 forcesDielectric），其余 proc_* 归 Pbr。
 */
export [[nodiscard]] inline MaterialClass materialClassOf(RenderMode mode) {
	switch (mode) {
	case RenderMode::OpaquePbr:
	case RenderMode::TransmissivePbr:
	case RenderMode::WaterBody:
	case RenderMode::ProcBrick:
	case RenderMode::ProcWood:
	case RenderMode::ProcStone:
	case RenderMode::ProcRock:
	case RenderMode::ProcThatch:
	case RenderMode::ProcLeather:
	case RenderMode::ProcMetal:
	case RenderMode::ProcPaint:
	case RenderMode::ProcTile:
	case RenderMode::ProcWater:
		return MaterialClass::Pbr;
	case RenderMode::Vegetation:
	case RenderMode::ProcGrass:
	case RenderMode::ProcLeaf:
	case RenderMode::ProcWaterweed:
		return MaterialClass::Vegetation;
	case RenderMode::UnlitEmissive:
		return MaterialClass::Unlit;
	case RenderMode::Light:
		return MaterialClass::Light;
	}
	return MaterialClass::Pbr;
}

/**
 * `RenderMode` → `SurfaceModel`（派生投影；GPU `ObjectMaterialExt.surfaceModel` /
 * MaterialLobes 派生的既有数值 tag）。
 * - 前五项与 SurfaceModel 一一对应；Light 是光照类别、不是 unlit 表面 → OpaquePbr；
 * - proc_* 植物三件套 → Vegetation；其余 proc_* → OpaquePbr。
 */
export [[nodiscard]] inline SurfaceModel surfaceModelOf(RenderMode mode) {
	switch (mode) {
	case RenderMode::OpaquePbr:
	case RenderMode::Light:
	case RenderMode::ProcBrick:
	case RenderMode::ProcWood:
	case RenderMode::ProcStone:
	case RenderMode::ProcRock:
	case RenderMode::ProcThatch:
	case RenderMode::ProcLeather:
	case RenderMode::ProcMetal:
	case RenderMode::ProcPaint:
	case RenderMode::ProcTile:
	case RenderMode::ProcWater:
		return SurfaceModel::OpaquePbr;
	case RenderMode::TransmissivePbr:
		return SurfaceModel::TransmissivePbr;
	case RenderMode::Vegetation:
	case RenderMode::ProcGrass:
	case RenderMode::ProcLeaf:
	case RenderMode::ProcWaterweed:
		return SurfaceModel::Vegetation;
	case RenderMode::UnlitEmissive:
		return SurfaceModel::UnlitEmissive;
	case RenderMode::WaterBody:
		return SurfaceModel::WaterBody;
	}
	return SurfaceModel::OpaquePbr;
}

/**
 * 兼容命名：`resolveSurfaceModel(RenderMode)` 只做 `surfaceModelOf` 的派生投影，
 * 不再读 `MaterialClass`/字符串来源（旧 `legacyClass` 回落已随 RenderMode 通道删除）。
 */
export [[nodiscard]] inline SurfaceModel resolveSurfaceModel(RenderMode mode) {
	return surfaceModelOf(mode);
}

}  // namespace Knodax
