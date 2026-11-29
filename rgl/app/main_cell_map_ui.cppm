module;
#include <entt/entt.hpp>  // registry 引用成员（main 各分区同款 GMF include）
#include <fmt/format.h>
#include <glm/glm.hpp>    // cursorPixel / 足迹中心
/**
 * main:cell_map_ui —— CellMap 编辑器的**交互驱动**（模块 main 的分区实现单元）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * `main:cell_map` 管通道接线（装配期建会话、帧首 takeDoc→apply→takeView），本分区把
 * wx 面板的水平量（工具/旋转/缩放/层/删除/撤销）与视口的鼠标动作翻成 CellMapSession
 * 命令，并把结果发布成 doc/view 快照。它不建窗口、不碰 wx 控件、不写 registry 组件
 * （只读相机，写 CameraFollowTarget），也不 import 待删的 `main:mesh_doc_probe`。
 *
 * ## 与旧驱动的关系
 * 形状照 `main:mesh_doc_ui`（边沿+计数信号+发布三件套），但只认 CellMap 的摆放 id：
 * 拾取 = 相机射线 ∩ y=map.baseY 平面 → snapCorner；选中 = 格上的 placement id；
 * 放置 = 固定 2×3 足迹 + 原型资产 scale（真 AABB 以后从 sidecar 读）。
 * P2b-2c 删掉旧 MeshDoc 编辑器后，本分区与 `main:cell_map_probe` 是仅存的编辑器驱动。
 *
 * ## 相机快照为什么要复制
 * `fillCellCameraSnapshot` 逐字复制旧探针的 `fillCameraSnapshot` 九行。旧探针分区 P2b-2c
 * 要删，若本分区 import 它，删旧时就得先在这里拆依赖；复制后 P2b-2c 直接删旧分区即可，
 * 这里是唯一一份。视图快照的形状（9 行数组逐元素写，C 数组不可赋值）照旧。
 */
export module main:cell_map_ui;

import main;
import rlstd;
import ecs;                  // WindowExtent / RenderExtent / WindowScale
import editor_channel;      // EditorChannel / DocSnapshot / ViewSnapshot
import editor_ui_link;      // EditorUiLink / EditorTool
import input_types;         // InputSnapshot / MouseButton
import camera;              // Camera / cameraView / composeProj / screenRay / CameraFollowTarget
import mesh_cell_map;       // CellMap / Placement / CellCorner / footprintOf / kNoPlacement
import mesh_cell_apply;     // PlacementAssetInfo / PlacementBounds 的视觉尺寸口径
import mesh_cell_session;   // CellMapSession（doc 权威副本 + 命令栈）
import mesh_placement_tool; // cellUnderRay / levelsUnder / fitScale / scaledScale / nextPlacementId
import rllogger;

namespace RGL {

// 模块内部链接（不 export）：被导出的内联成员使用，放匿名 namespace 会触发
// -WTU-local-entity-exposure（先例 = main:mesh_doc_ui 的 brushOf）。
/** 本面板暴露的工具只有 Select/Place；其余枚举值（Raise/Lower/Set）一律按 Select 处理。 */
bool isPlaceTool(EditorTool tool) { return tool == EditorTool::Place; }

/** Camera → ViewSnapshot::camera（九行逐元素写；P2b-2c 后这里是唯一一份）。 */
void fillCellCameraSnapshot(CameraSnapshot& out, const Camera& camera) {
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

/** 原型资产 → 摆放工具的尺寸面（真实 AABB 以后从 sidecar 读，本刀硬编码）。 */
PlacementBounds boundsOf(const PlacementAssetInfo& prototype) {
	return {.width = prototype.width, .depth = prototype.depth, .height = prototype.height};
}

/** 把 0..255 的整数层号夹住再转 uint8（±1 不会回绕到 255/0 之外）。 */
uint8_t clampLevel(int level) {
	return static_cast<uint8_t>(std::clamp(level, 0, 255));
}

/**
 * CellMap 交互驱动：每个帧首（doc drain 内）调一次 `tick`。
 * 生命周期 = 一次 CellMap 编辑器会话；引用成员由 `main:cell_map` 的闭包持有。
 */
export class CellMapUiDriver {
public:
	/**
	 * @param registry 场景 registry（读相机/输入/尺寸，写 CameraFollowTarget）
	 * @param channel  doc/view 通道（发布快照）
	 * @param ui       外壳命令/状态面（原子量）
	 * @param session  CellMap 会话（doc 权威副本 + 命令栈）
	 * @param prototype 原型资产（asset id + 视觉尺寸 2.2×3.2×3.0）
	 * @param initialSelection 初始选中的摆放 id；-1 = 无
	 */
	CellMapUiDriver(entt::registry& registry, EditorChannel& channel, EditorUiLink& ui,
		CellMapSession& session, const PlacementAssetInfo& prototype,
		int64_t initialSelection = -1)
		: registry(registry), channel(channel), ui(ui), session(session), prototype(prototype),
		  lastUndo(ui.undoRequest.load()), lastRedo(ui.redoRequest.load()),
		  lastRotate(ui.rotateRequest.load()), lastScaleUp(ui.scaleUpRequest.load()),
		  lastScaleDown(ui.scaleDownRequest.load()), lastFit(ui.fitRequest.load()),
		  lastLevelUp(ui.levelUpRequest.load()), lastLevelDown(ui.levelDownRequest.load()),
		  lastDelete(ui.deleteRequest.load()), selected(initialSelection) {}

	/** 本帧交互（帧首、eventSystem 之后调用；相机与鼠标快照都是本帧最新值）。 */
	void tick(uint64_t frame);

private:
	/** 鼠标逻辑坐标 → 渲染像素（与旧驱动同口径：WindowScale / RenderExtent / WindowExtent）。 */
	[[nodiscard]] glm::vec2 cursorPixel() const;
	/** 鼠标像素 → 世界射线（一次算 view/proj，建筑拾取与地面格共用同一条射线）。 */
	[[nodiscard]] std::optional<ScreenRay> rayAt(glm::vec2 pixel) const;
	/** 同一条射线打到哪格（未命中 = 空；内部只调 cellUnderRay，不再算 view/proj）。 */
	[[nodiscard]] std::optional<CellCorner> cellAt(const ScreenRay& ray) const;
	/** 像素 → 地面格（placeAt 用；转调 rayAt + cellAt）。 */
	[[nodiscard]] std::optional<CellCorner> cellAt(glm::vec2 pixel) const;
	/** 按 selected id 找摆放（只读；会话 mutate 前有效）。 */
	[[nodiscard]] const Placement* selectedPlacement() const;

	/** 发布一版 doc 并更新状态行/视图。 */
	void publishDoc(const DocSnapshot& snapshot, std::string note);
	/** 发布一版 view（选中 + doc 版本 + 相机）。 */
	void publishView();
	/** 更新外壳可见的会话状态（doc 版本/撤销深度/选中摆放）。 */
	void publishStatus();

	/** 左键按下：Select = 拾取选中；Place = 放一栋；其余工具按 Select。 */
	void handlePress(glm::vec2 pixel);
	/** 选择工具：视觉 OBB 最近命中优先；没命中建筑才回落到地面格 → placement[]。 */
	void selectAt(const std::optional<ScreenRay>& ray, std::optional<CellCorner> cell);
	/**
	 * 放置工具：固定 2×3 足迹，预检通过后经会话 add。
	 * 🔴 这里**只看地面格、不做建筑 OBB 拾取**：放置回答的是"新建筑落在哪一格"，
	 * 看落点而非看已有建筑；点中一栋建筑的立面不应该把它当成空地改写。
	 */
	void placeAt(std::optional<CellCorner> cell);

	/** 处理面板的计数信号（旋转/缩放/适配/层/删除/撤销/重做）。 */
	void handleCommands();
	/** 撤销/重做计数信号。 */
	void handleUndoRedo();
	/** 旋转计数信号。 */
	void handleRotate();
	/** 等比缩放计数信号（两个方向各自记上次值）。 */
	void handleScale();
	/** 适配占格计数信号。 */
	void handleFit();
	/** 层 +1/−1 计数信号。 */
	void handleLevel();
	/** 删除计数信号；成功后清空选中。 */
	void handleDelete();
	/** 等比缩放选中摆放（factor = 1.05/0.95）；无选中/非法/无变化 = 状态行点名，不发布。 */
	void scaleSelected(double factor, const char* label);
	/** 改选中摆放的底面层（delta = ±1，0..255 夹住）。 */
	void levelSelected(int delta, const char* label);
	/** 相机跟随选中摆放（每帧把足迹中心写进 CameraFollowTarget）。 */
	void updateFollow();

	entt::registry& registry;
	EditorChannel& channel;
	EditorUiLink& ui;
	CellMapSession& session;
	const PlacementAssetInfo& prototype;

	uint32_t lastUndo = 0;
	uint32_t lastRedo = 0;
	uint32_t lastRotate = 0;
	uint32_t lastScaleUp = 0;
	uint32_t lastScaleDown = 0;
	uint32_t lastFit = 0;
	uint32_t lastLevelUp = 0;
	uint32_t lastLevelDown = 0;
	uint32_t lastDelete = 0;
	bool leftHeld = false;      ///< 上一帧左键 level（边沿用）
	int64_t selected = -1;      ///< 摆放 id；-1 = 无
	uint64_t viewSeq = 1;       ///< view 发布序号（装配期首版 doc 已用 1）
};

inline glm::vec2 CellMapUiDriver::cursorPixel() const {
	const auto& snapshot = registry.ctx().get<InputSnapshot>();
	const auto& window = registry.ctx().get<WindowExtent>();
	const auto& render = registry.ctx().get<RenderExtent>();
	// 鼠标是前端逻辑点（Wayland 按逻辑点给），先乘 displayScale，再按 render_scale 换算。
	const float uiScale = registry.ctx().get<WindowScale>().value;
	const float sx = window.width > 0 ? static_cast<float>(render.width)
			/ static_cast<float>(window.width) : 1.0f;
	const float sy = window.height > 0 ? static_cast<float>(render.height)
			/ static_cast<float>(window.height) : 1.0f;
	return {snapshot.mousePos.x * uiScale * sx, snapshot.mousePos.y * uiScale * sy};
}

inline std::optional<ScreenRay> CellMapUiDriver::rayAt(glm::vec2 pixel) const {
	const Camera& camera = registry.ctx().get<Camera>();
	const auto& extent = registry.ctx().get<RenderExtent>();
	const glm::mat4 view = cameraView(camera, glm::dvec3{0.0});
	const glm::mat4 proj = composeProj(camera.fov,
		static_cast<float>(extent.width) / static_cast<float>(extent.height),
		camera.nearPlane, camera.farPlane);
	return screenRay(camera.position, view, proj, {extent.width, extent.height}, pixel);
}

inline std::optional<CellCorner> CellMapUiDriver::cellAt(const ScreenRay& ray) const {
	return cellUnderRay(session.doc(), ray.origin, ray.direction, session.doc().baseY);
}

inline std::optional<CellCorner> CellMapUiDriver::cellAt(glm::vec2 pixel) const {
	const std::optional<ScreenRay> ray = rayAt(pixel);
	if (!ray)
		return std::nullopt;
	return cellAt(*ray);
}

inline const Placement* CellMapUiDriver::selectedPlacement() const {
	if (selected < 0)
		return nullptr;
	for (const Placement& p : session.doc().placements)
		if (p.id == static_cast<uint32_t>(selected))
			return &p;
	return nullptr;
}

inline void CellMapUiDriver::publishDoc(const DocSnapshot& snapshot, std::string note) {
	channel.publishDoc(snapshot);
	publishStatus();
	if (!note.empty())
		ui.setStatus(std::move(note));
	publishView();
}

inline void CellMapUiDriver::publishStatus() {
	ui.docGeneration = session.lastGeneration();
	ui.undoDepth = static_cast<uint32_t>(session.undoDepth());
	ui.redoDepth = static_cast<uint32_t>(session.redoDepth());
	ui.selectedPlacement = selected;
}

inline void CellMapUiDriver::publishView() {
	ViewSnapshot view;
	view.generation = ++viewSeq;
	view.docGeneration = session.lastGeneration();
	fillCellCameraSnapshot(view.camera, registry.ctx().get<Camera>());
	if (selected >= 0)
		view.selection = {static_cast<uint64_t>(selected)};
	channel.publishView(std::move(view));
}

inline void CellMapUiDriver::selectAt(const std::optional<ScreenRay>& ray,
	std::optional<CellCorner> cell) {
	// 建筑优先：点中顶部/立面时射线还没到地面，旧口径会选到它后方的格（或邻居）。
	// assets 只有原型一项：当前摆放都用同一资产；真 AABB 从 sidecar 读后这里换成表。
	if (ray) {
		const AssetBounds proto{.asset = prototype.asset, .bounds = boundsOf(prototype)};
		if (const auto hit = pickPlacement(session.doc(), ray->origin, ray->direction,
			std::span<const AssetBounds>{&proto, 1})) {
			selected = static_cast<int64_t>(*hit);
			ui.setStatus(fmt::format("选中摆放 id={}（点中建筑）", *hit));
			publishStatus();
			publishView();
			return;
		}
	}
	// 没点中建筑才回落到地面格：格上有摆放仍可选中（从下方/缝隙点中的兜底）。
	if (!cell) {
		selected = -1;
		ui.setStatus("点到了空处：取消选中");
	} else {
		const uint16_t id = session.doc().placement[session.doc().index(cell->x, cell->z)];
		if (id == kNoPlacement) {
			selected = -1;
			ui.setStatus(fmt::format("格 ({}, {}) 没有摆放：取消选中", cell->x, cell->z));
		} else {
			selected = static_cast<int64_t>(id);
			ui.setStatus(fmt::format("选中摆放 id={}（格 {}, {}）", id, cell->x, cell->z));
		}
	}
	publishStatus();
	publishView();
}

inline void CellMapUiDriver::placeAt(std::optional<CellCorner> cell) {
	if (!cell) {
		ui.setStatus("放置失败：射线没打到地图内的格");
		return;
	}
	const CellMap& map = session.doc();
	const CellRect rect{.x = cell->x, .z = cell->z, .width = 2, .depth = 3};
	const auto levels = levelsUnder(map, rect);
	if (!levels) {
		ui.setStatus(fmt::format("放置失败：2×3 足迹从格 ({}, {}) 越出地图", cell->x, cell->z));
		return;
	}
	const auto scale = fitScale(boundsOf(prototype), rect.width, rect.depth, map.unitMeters);
	if (!scale) {
		ui.setStatus(fmt::format("放置失败：{}", scale.error()));
		return;
	}
	const auto id = nextPlacementId(map);
	if (!id) {
		ui.setStatus(fmt::format("放置失败：id 空间耗尽（{}）", id.error()));
		return;
	}
	Placement candidate{.id = *id, .asset = prototype.asset, .cellX = cell->x,
		.cellZ = cell->z, .width = static_cast<uint16_t>(rect.width),
		.depth = static_cast<uint16_t>(rect.depth),
		.level = levels->highest, .yaw = 0, .scale = *scale};
	if (const auto rejection = checkPlacement(map, candidate); !rejection) {
		ui.setStatus(fmt::format("放置被拒绝：{}", rejection.error()));
		return;
	}
	if (std::optional<DocSnapshot> snapshot = session.addPlacement(candidate)) {
		selected = static_cast<int64_t>(*id);
		publishDoc(*snapshot, fmt::format("放置摆放 id={}（格 {}, {} 2×3，层 {}）",
			*id, cell->x, cell->z, candidate.level));
		return;
	}
	ui.setStatus(fmt::format("放置失败：会话拒绝 id={}（足迹/重叠）", *id));
}

inline void CellMapUiDriver::handlePress(glm::vec2 pixel) {
	const std::optional<ScreenRay> ray = rayAt(pixel);  // view/proj 只算一次
	const std::optional<CellCorner> cell = ray ? cellAt(*ray) : std::nullopt;
	if (isPlaceTool(ui.tool.load()))
		placeAt(cell);
	else
		selectAt(ray, cell);
}

inline void CellMapUiDriver::scaleSelected(double factor, const char* label) {
	const Placement* at = selectedPlacement();
	if (at == nullptr) {
		ui.setStatus(fmt::format("{}：先用“选择”工具选中一个摆放", label));
		return;
	}
	const auto next = scaledScale(at->scale, factor);
	if (!next) {
		ui.setStatus(fmt::format("{}：缩放被拒绝（{}）", label, next.error()));
		return;
	}
	if (std::optional<DocSnapshot> snapshot = session.setPlacementScale(at->id, *next))
		publishDoc(*snapshot, fmt::format("{}：摆放 id={} scale={:.4f}（doc 版本 {}）",
			label, at->id, *next, snapshot->generation));
	else
		ui.setStatus(fmt::format("{}：摆放 id={} 无变化（doc 不变）", label, at->id));
}

inline void CellMapUiDriver::levelSelected(int delta, const char* label) {
	const Placement* at = selectedPlacement();
	if (at == nullptr) {
		ui.setStatus(fmt::format("{}：先用“选择”工具选中一个摆放", label));
		return;
	}
	const uint8_t level = clampLevel(static_cast<int>(at->level) + delta);
	if (std::optional<DocSnapshot> snapshot = session.setPlacementLevel(at->id, level))
		publishDoc(*snapshot, fmt::format("{}：摆放 id={} 层={}（doc 版本 {}）",
			label, at->id, static_cast<int>(level), snapshot->generation));
	else
		ui.setStatus(fmt::format("{}：摆放 id={} 无变化（doc 不变）", label, at->id));
}

inline void CellMapUiDriver::handleRotate() {
	const uint32_t seq = ui.rotateRequest.load();
	if (seq == lastRotate)
		return;
	lastRotate = seq;
	const Placement* at = selectedPlacement();
	if (at == nullptr) {
		ui.setStatus("旋转 90°：先用“选择”工具选中一个摆放");
		return;
	}
	if (std::optional<DocSnapshot> snapshot = session.rotatePlacement(at->id, 1))
		publishDoc(*snapshot, fmt::format("旋转 90°：摆放 id={}（doc 版本 {}）",
			at->id, snapshot->generation));
	else
		ui.setStatus(fmt::format("旋转 90°：摆放 id={} 被拒绝或无变化（doc 不变）", at->id));
}

inline void CellMapUiDriver::handleScale() {
	const uint32_t up = ui.scaleUpRequest.load();
	if (up != lastScaleUp) {
		lastScaleUp = up;
		scaleSelected(1.05, "缩放 +5%");
	}
	const uint32_t down = ui.scaleDownRequest.load();
	if (down != lastScaleDown) {
		lastScaleDown = down;
		scaleSelected(0.95, "缩放 −5%");
	}
}

inline void CellMapUiDriver::handleFit() {
	const uint32_t seq = ui.fitRequest.load();
	if (seq == lastFit)
		return;
	lastFit = seq;
	const Placement* at = selectedPlacement();
	if (at == nullptr) {
		ui.setStatus("适配占格：先用“选择”工具选中一个摆放");
		return;
	}
	if (std::optional<DocSnapshot> snapshot = session.fitPlacement(at->id, boundsOf(prototype)))
		publishDoc(*snapshot, fmt::format("适配占格：摆放 id={}（doc 版本 {}）",
			at->id, snapshot->generation));
	else
		ui.setStatus(fmt::format("适配占格：摆放 id={} 被拒绝或无变化（doc 不变）", at->id));
}

inline void CellMapUiDriver::handleLevel() {
	const uint32_t up = ui.levelUpRequest.load();
	if (up != lastLevelUp) {
		lastLevelUp = up;
		levelSelected(+1, "层 +1");
	}
	const uint32_t down = ui.levelDownRequest.load();
	if (down != lastLevelDown) {
		lastLevelDown = down;
		levelSelected(-1, "层 −1");
	}
}

inline void CellMapUiDriver::handleDelete() {
	const uint32_t seq = ui.deleteRequest.load();
	if (seq == lastDelete)
		return;
	lastDelete = seq;
	const Placement* at = selectedPlacement();
	if (at == nullptr) {
		ui.setStatus("删除：先用“选择”工具选中一个摆放");
		return;
	}
	const uint32_t id = at->id;
	if (std::optional<DocSnapshot> snapshot = session.removePlacement(id)) {
		selected = -1;  // 删除后选中 id 不存在了：必须清空
		publishDoc(*snapshot, fmt::format("删除摆放 id={}（doc 版本 {}）",
			id, snapshot->generation));
		return;
	}
	ui.setStatus(fmt::format("删除：摆放 id={} 不存在（doc 不变）", id));
}

inline void CellMapUiDriver::handleUndoRedo() {
	const uint32_t undo = ui.undoRequest.load();
	if (undo != lastUndo) {
		lastUndo = undo;
		if (std::optional<DocSnapshot> snapshot = session.undo()) {
			if (selectedPlacement() == nullptr)
				selected = -1;  // 撤销后选中 id 已不存在
			publishDoc(*snapshot, fmt::format("撤销 → doc 版本 {}（撤销栈 {} / 重做栈 {}）",
				snapshot->generation, session.undoDepth(), session.redoDepth()));
		} else
			ui.setStatus("撤销栈为空");
	}
	const uint32_t redo = ui.redoRequest.load();
	if (redo != lastRedo) {
		lastRedo = redo;
		if (std::optional<DocSnapshot> snapshot = session.redo()) {
			if (selectedPlacement() == nullptr)
				selected = -1;
			publishDoc(*snapshot, fmt::format("重做 → doc 版本 {}（撤销栈 {} / 重做栈 {}）",
				snapshot->generation, session.undoDepth(), session.redoDepth()));
		} else
			ui.setStatus("重做栈为空");
	}
}

inline void CellMapUiDriver::handleCommands() {
	handleUndoRedo();
	handleRotate();
	handleScale();
	handleFit();
	handleLevel();
	handleDelete();
}

inline void CellMapUiDriver::updateFollow() {
	auto& follow = registry.ctx().get<CameraFollowTarget>();
	const Placement* at = selectedPlacement();
	follow.valid = ui.followSelected.load() && at != nullptr;
	if (!follow.valid)
		return;
	const CellRect rect = footprintOf(*at);
	const CellMap& map = session.doc();
	const double visualHeight = prototype.height * at->scale;
	follow.point = {map.originX + (static_cast<double>(rect.x) + rect.width * 0.5)
			* map.unitMeters,
		map.baseY + static_cast<double>(at->level) * map.levelHeight + 0.5 * visualHeight,
		map.originZ + (static_cast<double>(rect.z) + rect.depth * 0.5) * map.unitMeters};
}

inline void CellMapUiDriver::tick(uint64_t frame) {
	handleCommands();
	const auto& snapshot = registry.ctx().get<InputSnapshot>();
	const bool left = snapshot.mouseButtons[static_cast<size_t>(MouseButton::Left)];
	const bool pressed = left && !leftHeld;
	leftHeld = left;
	if (pressed)
		handlePress(cursorPixel());
	updateFollow();
	publishStatus();
	if (auto* logger = RLLogger::getInstance(); logger != nullptr && frame % 600 == 1)
		logger->debug("cell_map[wx]: 工具={} 选中摆放={} doc gen={} undo={} redo={}",
			static_cast<int>(ui.tool.load()), selected, session.lastGeneration(),
			session.undoDepth(), session.redoDepth());
}

}  // namespace RGL
