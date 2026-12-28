module;
#include <glm/glm.hpp>  // PhysicsShape::halfExtents 是 glm::vec3（GMF include，照 procedural_presets 惯例）
/**
 * physics_presets —— 程序化预设 → **碰撞形状**（kdxbase，零设备、零 Jolt）。
 *
 * ## 这条缝是什么
 *
 * 同一份数据档（`kdx/data/presets/procedural_presets.lua`）的两个出口按**产物类型**分家：
 * - `procedural_presets` = 预设 → **渲染几何 + 外观**（`GltfModel`）；
 * - 本模块 = 预设 → **碰撞形状**（`PhysicsShape`）。
 *
 * 两者仍消费**同一个**加载值 `procPresets()`，所以"画面里有箱子、物理里箱子是另一个尺寸"
 * 这类分叉的前提（两份数字）依旧不存在——搬家没有造出第二个真相源，只是把访问路径按归主
 * 分开摆。判据 = `tests/test_procedural_presets.cppm`（两半各自钉）。
 *
 * ## 为什么必须离开 procedural_presets
 *
 * 那份模块是**渲染**侧预设清单，它 `import physics_types` 的唯一理由就是这个函数
 * （docs/物理模块化_plan.md §1.1「预设生成知道物理」）。物理可选化（第 3 段 `KDX_PHYSICS=OFF`）
 * 要的是"渲染闭包里看不见 physics*"，而这条边留在渲染模块里就永远切不掉。搬完后
 * 依赖方向变成单向：`physics_presets` → `procedural_preset_data`（预设清单自己不再认识物理）。
 *
 * ## 命名（与计划拟名的偏离）
 *
 * 计划里拟名 `procedural_presets_physics`；这里叫 `physics_presets`，理由 = 后面那条机器判据
 * 「渲染闭包无 physics*」按**模块名前缀**识别最省事（同 `physics_types` / `physics_scene_types`
 * 一族）。记录 → docs/物理模块化_plan.md §8。
 */
export module physics_presets;

import kdxstd;
import physics_types;               // PhysicsShape / PhysicsShapeKind（本模块的产物）
import procedural_preset_data;      // procPresets() / procPresetTypeMaybe() / ProcShapeKind

namespace Knodax {

/**
 * 程序化预设 → **碰撞形状**（`entities[].physics.shape` 缺省时的 auto 推算）。
 *
 * 为什么必须从**同一份数据档**推算而不是在物理侧再写一遍半轴：碰撞体和渲染几何是
 * "同一个物体的两个面"，两边各抄一份数字 = 迟早一个动一个不动（画面有箱子、物理里
 * 是个更小/更大的箱子，而两者都不报错）。本函数只读 `procPresets()`，不碰模型合成。
 *
 * @param type `SceneEntityDesc::type`（仅 `proc_*`；非预设 = nullopt）
 * @param scale entity 的均匀实例缩放（半轴/半径按它放大；与 `rootTransformOf` 同口径）
 * @return 碰撞形状；nullopt = 不是程序化预设
 */
export inline std::optional<PhysicsShape> physicsShapeOfPreset(std::string_view type, float scale) {
	if (!procPresetTypeMaybe(type))
		return {};
	const auto& table = procPresets();
	for (const auto& p : table.presets) {
		if (p.type != type)
			continue;
		PhysicsShape shape;
		switch (p.shape) {
			case ProcShapeKind::box:
				shape.kind = PhysicsShapeKind::box;
				shape.halfExtents = glm::vec3(p.halfExtent * scale);
				return shape;
			case ProcShapeKind::box3:
				shape.kind = PhysicsShapeKind::box;
				shape.halfExtents = glm::vec3(p.halfWidth, p.halfHeight, p.halfThickness) * scale;
				return shape;
			case ProcShapeKind::uvSphere:
				shape.kind = PhysicsShapeKind::sphere;
				shape.radius = p.radius * scale;
				return shape;
		}
	}
	return {};
}

}  // namespace Knodax
