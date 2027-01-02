/**
 * vfx_preview —— 编辑器 VFX 预览的纯值控制器（kdxgame，零设备、零 ECS）。
 *
 * ## 这条缝是什么
 * 格子编辑器用「两个格子」触发粒子特效预览：锚点从 `CellMap` 的格心与表面高度换算
 * （与试玩 `cell_center` 同一套 `mesh_play_rules` 算术），预览实例由 `VfxRuntime::play`
 * 起一份独立实例。它只碰 `VfxRuntime` 与只读 `CellMap`——不写 doc、不进撤销栈、
 * 不改玩法状态；编辑器层（`editor_protocol`）只持 `effectId`/格号等值，不 import 渲染器。
 *
 * ## 独立预览实例
 * `VfxPreviewSession` 持一份可选句柄：再次 `play` 先停旧实例；`stop`/换场/退场/Stop 时
 * 停当前实例并清空。坏 id/坏 sidecar 的错误串由 `VfxRuntime::play` 原样带回（点名 id 与
 * `data/vfx/<id>.kdx.lua` 路径），越界格点名坐标与图尺寸——不静默。
 *
 * 判据 = tests/test_vfx_preview.cppm。
 */
export module vfx_preview;

import kdxstd;
import mesh_cell_map;   // CellMap（只读）
import mesh_play_rules;  // cellInBounds / levelAt / levelSurfaceY / cellCenterWorld
import vfx_runtime;    // VfxRuntime / VfxAnchors

namespace Knodax {

namespace {

constexpr double kPi = 3.14159265358979323846;

}  // namespace

/**
 * 把 caster/target 格换算成预览锚点（绝对层：格心 x/z + 该层表面 y）。
 * caster yaw 指向 target 的水平方向（同格 = 0）；target yaw = 0。
 * @param map     格子地图（只读）
 * @param casterX caster 格 x
 * @param casterZ caster 格 z
 * @param targetX target 格 x
 * @param targetZ target 格 z
 * @return 锚点；越界 = 点名格坐标与图尺寸的错误串
 */
export std::expected<VfxAnchors, std::string> vfxPreviewAnchorsAtCells(const CellMap& map,
	int casterX, int casterZ, int targetX, int targetZ) {
	if (!cellInBounds(map, casterX, casterZ))
		return std::unexpected("vfx preview: caster cell (" + std::to_string(casterX) + ","
			+ std::to_string(casterZ) + ") out of bounds (" + std::to_string(map.width) + "x"
			+ std::to_string(map.height) + ")");
	if (!cellInBounds(map, targetX, targetZ))
		return std::unexpected("vfx preview: target cell (" + std::to_string(targetX) + ","
			+ std::to_string(targetZ) + ") out of bounds (" + std::to_string(map.width) + "x"
			+ std::to_string(map.height) + ")");
	double casterWorldX = 0.0;
	double casterWorldZ = 0.0;
	double targetWorldX = 0.0;
	double targetWorldZ = 0.0;
	cellCenterWorld(map, casterX, casterZ, casterWorldX, casterWorldZ);
	cellCenterWorld(map, targetX, targetZ, targetWorldX, targetWorldZ);
	VfxAnchors anchors;
	anchors.caster.position = {casterWorldX,
		levelSurfaceY(map, levelAt(map, casterX, casterZ)), casterWorldZ};
	anchors.target.position = {targetWorldX,
		levelSurfaceY(map, levelAt(map, targetX, targetZ)), targetWorldZ};
	const double dx = targetWorldX - casterWorldX;
	const double dz = targetWorldZ - casterWorldZ;
	if (dx * dx + dz * dz > 1e-18)
		anchors.caster.yawDeg = std::atan2(dx, dz) * 180.0 / kPi;
	return anchors;
}

/**
 * 编辑器独立预览实例的句柄槽（不写 doc / 玩法状态）。
 *
 * 线程模型：引擎线程单线程（与 VfxRuntime 同规）。
 */
export class VfxPreviewSession {
  public:
	/**
	 * 起/替换预览实例：先停旧预览，再按两格锚点播 `effectId`。
	 * 新播放失败时旧预览已停、句柄保持空（错误串原样返回，点名 id/路径或坏格）。
	 * @param runtime  时间轴运行时
	 * @param map      格子地图（只读）
	 * @param effectId 效果 id
	 * @param casterX/casterZ/targetX/targetZ 锚点格
	 * @return 成功；失败 = 可读错误串
	 */
	[[nodiscard]] std::expected<void, std::string> play(VfxRuntime& runtime, const CellMap& map,
		std::string_view effectId, int casterX, int casterZ, int targetX, int targetZ) {
		stop(&runtime);
		if (effectId.empty())
			return std::unexpected("vfx preview: effect id is empty");
		auto anchors = vfxPreviewAnchorsAtCells(map, casterX, casterZ, targetX, targetZ);
		if (!anchors)
			return std::unexpected(anchors.error());
		auto played = runtime.play(effectId, *anchors);
		if (!played)
			return std::unexpected(played.error());
		currentHandle = *played;
		currentEffectId = std::string{effectId};
		return {};
	}

	/**
	 * 停当前预览实例并清空句柄/效果 id（无活动预览 = no-op）。
	 * @param runtime 运行时（null = 只清本槽句柄，不触碰运行时；退场 ctx 已拆时用）
	 */
	void stop(VfxRuntime* runtime) {
		if (currentHandle && runtime != nullptr)
			(void)runtime->stop(*currentHandle);
		currentHandle.reset();
		currentEffectId.clear();
	}

	/** @return 是否有活动预览实例 */
	[[nodiscard]] bool active() const { return currentHandle.has_value(); }
	/** @return 当前预览句柄（无 = 0） */
	[[nodiscard]] uint64_t handle() const { return currentHandle.value_or(0); }
	/** @return 当前预览的效果 id（无 = 空） */
	[[nodiscard]] std::string_view effectId() const { return currentEffectId; }

  private:
	std::optional<uint64_t> currentHandle;
	std::string currentEffectId;
};

}  // namespace Knodax
