module;
#include <glm/glm.hpp>
export module scene_visibility;

import rlstd;
import gltf_material;  // GltfVisibilityMeta（P3：glb node extras 的中性可见性元数据）

namespace RGL {

/**
 * 主相机剖视/隐藏策略（P3，纯值层 · rlbase）。
 *
 * 语义归属：这是**渲染器认识的中性策略值**——只谈「哪些可见性组从主相机隐藏」，不认识
 * CellMap / CellMapStyle / 编辑器协议。app 适配层负责把 CellMapStyle.cutaway 等作者数据单向
 * 投影成本结构；render_list / 编辑器预览 / 游戏试玩共享同一份 `scene_visibility` 纯函数。
 *
 * 规则（与资产侧 scene_layout.cutaway_hidden_groups 同式）：
 *   - `enabled=false` ⟹ 任何组都不隐藏（所有旧场景的行为，构造性逐位不变）。
 *   - `manualHiddenGroups` 是**追加**的手动隐藏组名列表（只对 meta.hideable 的组生效）；
 *     要单独用手动列表而不跑自动规则，把 `autoRule` 设 false。
 *   - `autoRule=true` 时：
 *       ① meta.cutawayDefaultHidden 的 hideable 组（ceiling / pendant 等）默认隐藏；
 *       ② meta.hideKind == "wall" 且带 inwardNormal 的组，按
 *          dot(inward_normal_xz, normalize(roomCenter→camera)_xz) < -0.2 隐藏朝相机的近墙。
 *   - 不满足 meta.hideable 的组（如 main 结构/家具）永远不被隐藏（自动与手动都拒绝）。
 *   - roomCenter 的 y 不参与判定；默认 (0,0,0) 与 two_story 资产 sidecar 的 room_center 默认一致。
 *     场景层可显式给出房间水平中心（P5 app 适配层按地图原点/建筑包围盒填写）。
 */
export struct SceneVisibilityPolicy {
	bool enabled = false;                  ///< 剖视/主相机隐藏总开关（缺省关）
	bool autoRule = false;                 ///< 自动规则（默认隐藏组 + 近相机墙）开关
	std::vector<std::string> manualHiddenGroups; ///< 手动追加隐藏组（仅 hideable 组生效）
	glm::dvec3 roomCenter{0.0};            ///< 房间水平中心（只看 x/z；y 忽略；绝对世界系 double）
	/** 值语义比较（面板/缓存/单测用）。 */
	bool operator==(const SceneVisibilityPolicy&) const = default;
};

/**
 * 单个可见性组是否被当前策略从**主相机**隐藏（纯函数，唯一规则实现）。
 *
 * 隐藏只作用于主相机 opaque/transparent 绘制与 GPU cull 主相机序列；阴影 caster 收集、
 * TLAS 实例、GI/点光阴影的消费面都不读取本判据（通道分离是结构性的：调用点只在 render_list
 * 主相机路径）。隐藏组里的 `light_persists` 几何只隐藏网格，不会删除灯实体——灯数据不在
 * 本函数的射程内。
 * @param policy 隐藏策略（enabled=false ⟹ 恒 false）
 * @param meta   资产节点的可见性元数据（glb extras）
 * @param cameraWorld 主相机世界位置（绝对层）
 * @return true = 该组的几何从主相机隐藏
 */
export [[nodiscard]] bool visibilityGroupHidden(const SceneVisibilityPolicy& policy,
	const GltfVisibilityMeta& meta, const glm::dvec3& cameraWorld) {
	if (!policy.enabled || !meta.hideable || meta.hideGroup.empty())
		return false;
	if (std::ranges::find(policy.manualHiddenGroups, meta.hideGroup)
		!= std::end(policy.manualHiddenGroups))
		return true;
	if (!policy.autoRule)
		return false;
	if (meta.cutawayDefaultHidden)
		return true;
	if (meta.hideKind != "wall" || !meta.hasInwardNormal)
		return false;
	// 水平方向：roomCenter → camera（与资产侧 cutaway_hidden_groups 同式；dx/dz 为 0 时
	// 分母按 1、点积为 0，不隐藏任何墙）。相机在绝对层 double，减法在 double 域做。
	const double dx = cameraWorld.x - policy.roomCenter.x;
	const double dz = cameraWorld.z - policy.roomCenter.z;
	const double len = std::sqrt(dx * dx + dz * dz);
	const double denom = len > 0.0 ? len : 1.0;
	return (static_cast<double>(meta.inwardNormal.x) * dx
		+ static_cast<double>(meta.inwardNormal.z) * dz) / denom < -0.2;
}

/**
 * 收集一组资产元数据里所有可隐藏组（编辑器面板/自动剖视预览用；只返回 hideable 且组名非空
 * 的条目，同名组按首次出现保留）。
 * @param metas 资产可见性元数据序列
 * @return 去重后的可隐藏组元数据（保持输入首次出现序）
 */
export [[nodiscard]] std::vector<GltfVisibilityMeta> collectHideableGroups(
	std::span<const GltfVisibilityMeta> metas) {
	std::vector<GltfVisibilityMeta> out;
	for (const auto& m : metas) {
		if (!m.hideable || m.hideGroup.empty())
			continue;
		const bool seen = std::ranges::any_of(out,
			[&](const GltfVisibilityMeta& x) { return x.hideGroup == m.hideGroup; });
		if (!seen)
			out.push_back(m);
	}
	return out;
}

/**
 * 按策略 + 相机求隐藏组集合（编辑器预览/面板/测试共用；与逐实体 `visibilityGroupHidden`
 * 同一份规则）。返回值按组名升序去重。
 * @param policy 隐藏策略
 * @param metas  场景内可见性组元数据（可含不可隐藏组，会被跳过）
 * @param cameraWorld 主相机世界位置
 * @return 隐藏组名集合（排序去重；enabled=false 或没有命中 = 空）
 */
export [[nodiscard]] std::vector<std::string> hiddenVisibilityGroups(
	const SceneVisibilityPolicy& policy, std::span<const GltfVisibilityMeta> metas,
	const glm::dvec3& cameraWorld) {
	std::vector<std::string> out;
	if (!policy.enabled)
		return out;
	for (const auto& meta : collectHideableGroups(metas))
		if (visibilityGroupHidden(policy, meta, cameraWorld)
			&& std::ranges::find(out, meta.hideGroup) == std::end(out))
			out.push_back(meta.hideGroup);
	std::ranges::sort(out);
	return out;
}

}  // namespace RGL
