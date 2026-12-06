module;
#include <entt/entt.hpp>  // ProbeContext 只借 registry 引用取相机（与旧探针同款 GMF include）
#include <fmt/format.h>
#include <glm/glm.hpp>
/**
 * main:cell_map_probe —— CellMap 编辑器的**无头验收脚本**（module main:cell_map_probe;）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * `main:cell_map_ui` 把鼠标/面板命令翻成会话编辑；本分区只做「`RGL_EDITOR_PROBE` 选哪段
 * 脚本、第几帧放/旋转/缩放/改层/撤销/删除、每步发什么 doc/view 快照、写哪行验收日志」。
 * 旧 4×4 的像素探针已随 P2b-2c 删除，本分区是唯一的无头验收脚本：
 * 不 import 旧 Probe/ProbeStep/driveProbe，也不共享它们的帧号口径。
 *
 * ## 四个脚本（与旧探针同名空间不冲突：值不同且旧路不读这里）
 *  cell-place / cell-edit / cell-undo / cell-delete，动作都直接走 CellMapSession，
 *  不经过像素拾取（拾取由 `main:cell_map_ui` + cellUnderRay 的用例单独钉）。
 *  未知值 = warn + 不跑（拼错 env 不许变成静默全量跑）。
 *
 * ## 撤销/删除为什么要清空 view 选中
 * 基线截图是静态模式（无 view 选中）。撤销/删除把 doc 内容退回基线后若仍发布选中 id=3，
 * 引擎会把一个已不存在的摆放 id 映射到 objectSlot 并高亮，截图就不再逐字节相同。
 * 所以这两条脚本在退回帧显式发布空 selection。
 */
export module main:cell_map_probe;

import main;
import rlstd;
import editor_channel;      // EditorChannel / DocSnapshot / ViewSnapshot
import mesh_cell_map;       // CellMap / Placement / kNoPlacement
import mesh_cell_apply;     // PlacementAssetInfo（原型尺寸口径）
import mesh_cell_session;   // CellMapSession（doc 权威副本 + 命令栈）
import mesh_placement_tool; // levelsUnder / fitScale / scaledScale / nextPlacementId
import camera;              // Camera（view 快照要回显相机姿态）
import rllogger;

namespace RGL {

namespace {

/**
 * **回落**原型资产：与 main_cell_map.cppm 的 `kCellMapAssets[0]` 同值。
 * 只在 `CellProbeContext::prototype == nullptr`（装配期没有资产目录 = 没有任何 sidecar 登记
 * `asset.size`）时被用到；有目录 ⟹ 用目录首条目，本常量一条都不读。
 * 两侧都保留各自的回落常量是刻意的：探针脚本的尺寸口径不依赖接线分区，接线侧也不依赖探针。
 */
constexpr PlacementAssetInfo kProbePrototype{
	.asset = 1, .width = 2.2, .depth = 3.2, .height = 3.0};

/** 脚本放置的固定足迹（任务书给定；与交互驱动的 Place 工具同口径）。 */
constexpr uint16_t kProbeFootprintW = 2;
constexpr uint16_t kProbeFootprintD = 3;
constexpr uint32_t kProbeCellX = 1;
constexpr uint32_t kProbeCellZ = 1;

}  // namespace

/** `RGL_EDITOR_PROBE` 的四段脚本；None = 没设/none，Unknown = 拼错（warn 后不跑）。 */
export enum class CellProbeKind : uint8_t { None, Place, Edit, Undo, Delete, Unknown };

/** 读 env；未知值在这里 warn（调用方按 Unknown 不跑），不静默回落默认脚本。 */
export CellProbeKind cellProbeFromEnv() {
	const char* raw = std::getenv("RGL_EDITOR_PROBE");
	if (raw == nullptr || *raw == '\0' || std::string_view{raw} == "none")
		return CellProbeKind::None;
	const std::string_view name{raw};
	if (name == "cell-place") return CellProbeKind::Place;
	if (name == "cell-edit") return CellProbeKind::Edit;
	if (name == "cell-undo") return CellProbeKind::Undo;
	if (name == "cell-delete") return CellProbeKind::Delete;
	if (auto* logger = RLLogger::getInstance())
		logger->warn("cell_map_probe: 未知的 RGL_EDITOR_PROBE='{}'（只认 cell-place/"
			"cell-edit/cell-undo/cell-delete），按不跑处理", std::string{name});
	return CellProbeKind::Unknown;
}

/** 脚本名（启动日志点名用；Unknown/None 也有可读名字）。 */
export std::string_view cellProbeName(CellProbeKind kind) {
	switch (kind) {
		case CellProbeKind::None: return "none";
		case CellProbeKind::Place: return "cell-place";
		case CellProbeKind::Edit: return "cell-edit";
		case CellProbeKind::Undo: return "cell-undo";
		case CellProbeKind::Delete: return "cell-delete";
		case CellProbeKind::Unknown: return "<unknown>";
	}
	return "<invalid>";  // 穷尽枚举不写 default：新增脚本必须在这里补分支
}

/** Camera → ViewSnapshot::camera（与 main:cell_map_ui 同形状；探针不依赖 driver）。 */
void fillProbeCamera(CameraSnapshot& out, const Camera& camera) {
	out.eye[0] = camera.position.x;
	out.eye[1] = camera.position.y;
	out.eye[2] = camera.position.z;
	out.target[0] = camera.target.x;
	out.target[1] = camera.target.y;
	out.target[2] = camera.target.z;
	out.up[0] = camera.up.x;
	out.up[1] = camera.up.y;
	out.up[2] = camera.up.z;
	out.fovY = camera.fov;
}

/**
 * 一次探针会话的可变状态（生命周期 = 一次 drain 闭包）。
 * 🔴 `prototype` = 放置用的资产（asset id + 视觉尺寸）。nullptr = 没有装配期资产目录，
 * 用本分区的 `kProbePrototype` 回落；非空 = `main:cell_map` 给的**目录首条目**。
 * 回落常量刻意留在本文件（它一直是探针脚本自己的口径来源），目录侧只传事实不改常量。
 */
export struct CellProbeContext {
	CellMapSession& session;   ///< doc 权威副本 + 命令栈
	EditorChannel& channel;    ///< doc/view 发布通道
	const Camera& camera;      ///< 视角回显（只读）
	const PlacementAssetInfo* prototype = nullptr;  ///< nullptr = 回落 kProbePrototype
	uint64_t frame = 0;        ///< 当前帧号（从 1 起）
	uint64_t viewSeq = 1;      ///< view 独立发布序号
	int64_t selected = -1;     ///< 脚本放下的摆放 id；-1 = 无选中
};

/** 发布一版 view（选中可为空；docGeneration 取会话当前序号）。 */
void publishProbeView(CellProbeContext& ctx, bool withSelection) {
	ViewSnapshot view;
	view.generation = ++ctx.viewSeq;
	view.docGeneration = ctx.session.lastGeneration();
	fillProbeCamera(view.camera, ctx.camera);
	if (withSelection && ctx.selected >= 0)
		view.selection = {static_cast<uint64_t>(ctx.selected)};
	ctx.channel.publishView(std::move(view));
}

/** doc 变更 + view 发布 + 一行可归因日志；失败 = warn 且不发布（不制造假版本）。 */
bool publishMutation(CellProbeContext& ctx, std::optional<DocSnapshot> snapshot,
	std::string_view what) {
	auto* logger = RLLogger::getInstance();
	if (!snapshot) {
		if (logger)
			logger->warn("cell_map_probe: 第 {} 帧 {} 无效果（拒绝/无变化/栈空），未发布",
				ctx.frame, what);
		return false;
	}
	ctx.channel.publishDoc(std::move(*snapshot));
	if (logger) {
		logger->info("cell_map_probe: {}（gen {}，undo {} / redo {}）", what,
			ctx.session.lastGeneration(), ctx.session.undoDepth(), ctx.session.redoDepth());
	}
	return true;
}

/** 第 3 帧：在 (1,1) 放一条 2×3 建筑；所有预检走与交互驱动同一组纯函数。 */
bool place(CellProbeContext& ctx) {
	// 原型 = 装配期目录首条目；ctx 没有目录（nullptr）才用本文件的回落常量。
	// 没有目录时这条就是原样（同值同 asset），出厂 mesh_cell 场景的三张锚因此逐字节不变。
	const PlacementAssetInfo& proto = ctx.prototype != nullptr ? *ctx.prototype : kProbePrototype;
	const CellMap& map = ctx.session.doc();
	const CellRect rect{.x = kProbeCellX, .z = kProbeCellZ,
		.width = kProbeFootprintW, .depth = kProbeFootprintD};
	const auto levels = levelsUnder(map, rect);
	const auto scale = fitScale(PlacementBounds{.width = proto.width,
		.depth = proto.depth, .height = proto.height},
		rect.width, rect.depth, map.unitMeters);
	const auto id = nextPlacementId(map);
	if (!levels || !scale || !id) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("cell_map_probe: 第 {} 帧放置预检失败（层/适配/id），未发布", ctx.frame);
		return false;
	}
	Placement candidate{.id = *id, .asset = proto.asset,
		.cellX = rect.x, .cellZ = rect.z, .width = kProbeFootprintW, .depth = kProbeFootprintD,
		.level = levels->highest, .yaw = 0, .scale = *scale};
	if (const auto rejection = checkPlacement(map, candidate); !rejection) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("cell_map_probe: 第 {} 帧放置被拒：{}", ctx.frame, rejection.error());
		return false;
	}
	// 日志要求 "cell_map_probe: place id=N"：单独一行，脚本名无关。
	if (!publishMutation(ctx, ctx.session.addPlacement(candidate),
		fmt::format("place id={}", *id)))
		return false;
	ctx.selected = static_cast<int64_t>(*id);
	publishProbeView(ctx, true);
	return true;
}

/** 在选中的摆放上做一步单字段编辑（旋转/缩放/层），发布 doc + 带选中的 view。 */
bool editSelected(CellProbeContext& ctx, std::string_view what,
	std::function<std::optional<DocSnapshot>(uint32_t)> op) {
	for (const Placement& p : ctx.session.doc().placements)
		if (p.id == static_cast<uint32_t>(ctx.selected)) {
			const bool ok = publishMutation(ctx, op(p.id), what);
			publishProbeView(ctx, ok);
			return ok;
		}
	if (auto* logger = RLLogger::getInstance())
		logger->warn("cell_map_probe: 第 {} 帧 {} 时选中 id={} 已不存在", ctx.frame,
			what, ctx.selected);
	return false;
}

/** 撤销/删除：退回基线后清空选中，发布 doc + 空选中的 view。 */
bool revertToBaseline(CellProbeContext& ctx, std::string_view what, bool undo) {
	const bool ok = publishMutation(ctx, undo ? ctx.session.undo()
		: ctx.session.removePlacement(static_cast<uint32_t>(ctx.selected)), what);
	ctx.selected = -1;  // 基线没有这栋建筑：不能让已消失的 id 继续高亮
	publishProbeView(ctx, false);
	return ok;
}

/**
 * 按帧号驱动四段脚本。cell-edit 的第 5/7/9 帧依次旋转、缩放、改层；
 * cell-undo / cell-delete 的第 5 帧退回基线。`frame` 从 1 起，与旧探针口径一致。
 */
export void driveCellProbe(CellProbeContext& ctx, CellProbeKind kind, uint64_t frame) {
	ctx.frame = frame;
	if (kind == CellProbeKind::None || kind == CellProbeKind::Unknown)
		return;
	if (frame == 3) {
		(void)place(ctx);
		return;
	}
	if (frame == 5) {
		switch (kind) {
			case CellProbeKind::Edit:
				(void)editSelected(ctx, "rotate90", [&ctx](uint32_t id) {
					return ctx.session.rotatePlacement(id, 1);
				});
				break;
			case CellProbeKind::Undo: (void)revertToBaseline(ctx, "undo", true); break;
			case CellProbeKind::Delete: (void)revertToBaseline(ctx, "delete", false); break;
			case CellProbeKind::Place:
			case CellProbeKind::None:
			case CellProbeKind::Unknown: break;
		}
		return;
	}
	if (kind != CellProbeKind::Edit)
		return;
	if (frame == 7) {
		(void)editSelected(ctx, "scale1.05", [&ctx](uint32_t id) {
			for (const Placement& p : ctx.session.doc().placements)
				if (p.id == id) {
					const auto next = scaledScale(p.scale, 1.05);
					if (next)
						return ctx.session.setPlacementScale(id, *next);
					return std::optional<DocSnapshot>{};
				}
			return std::optional<DocSnapshot>{};
		});
		return;
	}
	if (frame == 9) {
		(void)editSelected(ctx, "level+1", [&ctx](uint32_t id) {
			for (const Placement& p : ctx.session.doc().placements)
				if (p.id == id)
					return ctx.session.setPlacementLevel(id,
						static_cast<uint8_t>(std::min<int>(255,
							static_cast<int>(p.level) + 1)));
			return std::optional<DocSnapshot>{};
		});
	}
}

}  // namespace RGL
