module;
#include <fmt/format.h>
#include <glm/glm.hpp>
/**
 * mesh_cell_support —— CellMap 编辑器驱动与叠加层的**无状态支撑面**（rleditor）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * CellMap 的逐帧交互驱动（main:cell_map_ui）和叠加层构建（mesh_cell_overlay）都需要、
 * 但不该由任何一方私有的计算都在这里：
 *   1. 目录查表（资产尺寸、拾取表、选中项尺寸回落、层夹紧）——输入是目录+id，输出是值；
 *   2. 三向箭头几何与相机跟随点计算——输入是相机视图+会话+选中摆放，输出是 `EditorUiLink`
 *      的屏幕坐标量与 `CameraFollowTarget` 的跟随点；
 *   3. 三向箭头拖动状态机——命中、目标格/层推进、松手提交。状态实例住在驱动里，本分区只
 *      按参数推进它；箭头拖动和普通拾取是两套独立输入（一套点箭头、一套点建筑），分开成组
 *      才能各自说清失效形态；
 *   4. 拖动辅助线发布——把格线与目标足迹轮廓投影成屏幕端点，叠加层只照着画。
 * 四类的共性是"一次调用算完、不在本分区留跨帧状态"；跨帧进度（上次计数、拖拽状态、
 * 发布时机）仍全在驱动里，所以两边失效形态不同轴（算错一格/算错终点 vs tick 顺序错）。
 *
 * 本模块零 ECS/零设备：需要相机/渲染尺寸时由 app 侧从 registry 取出后传 `CellMapView`，
 * 不 import ecs；零 ImGui：叠加层只由 `mesh_cell_overlay` 产出中性图元。
 *
 * ## Gizmo 提交口径（与普通拖拽落位同源）
 * 预检用 `checkPlacement(map, after, before.id)` 排除自身，提交是一条
 * `PlacementEdit::Modify`（格与层同一条 = 一步撤销）；X/Z 箭头只改目标格、Y 箭头只改目标层，
 * 不像普通拖拽那样落位时按地形重算层高——箭头轴的含义就是"只动这一轴"。
 */
export module mesh_cell_support;

import rlstd;
import editor_channel;    // DocSnapshot（提交结果）
import editor_ui_link;    // EditorUiLink / EditorGizmoAxis
import camera;            // Camera / cameraView / composeProj / CameraFollowTarget
import mesh_cell_map;     // CellMap / Placement / footprintOf / checkPlacement
import mesh_cell_apply;   // PlacementAssetInfo / PlacementAssetCatalog / PlacementBounds 口径入参
import mesh_cell_edit;    // CellMapCommand / PlacementEdit
import mesh_cell_session; // CellMapSession
import mesh_placement_tool;  // PlacementBounds / AssetBounds

namespace RGL {

/** 面板只暴露 Select/Place；EditorTool 也只剩这两个值（旧高度笔刷已删除）。 */
export bool isPlaceTool(EditorTool tool) { return tool == EditorTool::Place; }

/** 一条资产的尺寸面（视觉三轴）；摆放工具与拾取表都从这里取，字段序只在这一处拼写。 */
export PlacementBounds boundsOf(const PlacementAssetInfo& info) {
	return {.width = info.width, .depth = info.depth, .height = info.height};
}

/** 整张资产表 → 拾取用的 `asset → 尺寸` 表（pickPlacement 按每条摆放自己的 asset 查）。 */
export std::vector<AssetBounds> pickTableOf(std::span<const PlacementAssetInfo> assets) {
	std::vector<AssetBounds> table;
	table.reserve(assets.size());
	for (const PlacementAssetInfo& info : assets)
		table.push_back(AssetBounds{.asset = info.asset, .bounds = boundsOf(info)});
	return table;
}

/** 按 asset 查目录条目；查不到 = nullptr（是回落还是跳过由调用方决定，不在这里静默）。 */
export const PlacementAssetInfo* findAssetInfo(const PlacementAssetCatalog& catalog,
	uint32_t asset) {
	for (const PlacementAssetInfo& info : catalog.entries)
		if (info.asset == asset)
			return &info;
	return nullptr;
}

/**
 * **已选中**的摆放该按哪条资产算尺寸 = 按它自己的 `asset` 查目录。
 * 同一个"按 asset 查"在几处结论不同，别合并（这也是为什么这里回落、拾取那边跳过）：
 *   · 放置工具查的是下拉**选中的资产**，查不到才回落 `prototype()` 并在状态行点名；
 *   · 建筑拾取要的是"这条摆放占多大"，查不到**只能跳过**——拿首条目尺寸去量第二类资产
 *     会命中错的建筑（见 `pickTableOf` 与 `pickPlacement`）；
 *   · 本函数服务的是**已经选中**的摆放（适配占格 / 相机跟随），而选中项来自 **doc**
 *     （`selectedPlacement` 扫 `session.doc().placements`），不是来自 apply 的结果。
 *     doc 里完全可能有目录没登记的 asset：那种摆放引擎侧会被 apply **整批拒绝**并点名
 *     （`ApplyReport` 的"缺 PlacementAssetInfo"，实测读数见
 *     docs/网格编辑器_语义与进度.md 的 P2c-1 节），但编辑器这边照旧可看可改，所以这里
 *     必须还能算出一个尺寸 —— 按已定口径回落首条目（= 原型尺寸）。两处不同处理不是随手：
 *     拾取拿错尺寸会**选中错的建筑**（错的对象比错的数字难查），而这里最差是"尺寸不对"，
 *     面板撤销一次就退回来；apply 那边也已经点名过这条摆放没登记，不再重复喊。
 * 目录非空由 `placementCatalog()` 保证（ctx 目录只在非空时建；回落那份恒 1 条）。
 */
export const PlacementAssetInfo& infoForAsset(const PlacementAssetCatalog& catalog,
	uint32_t asset) {
	if (const PlacementAssetInfo* found = findAssetInfo(catalog, asset))
		return *found;
	return catalog.entries.front();  // 回落：理由见上一段注释
}

/** 把 0..255 的整数层号夹住再转 uint8（±1 不会回绕到 255/0 之外）。 */
export uint8_t clampLevel(int level) {
	return static_cast<uint8_t>(std::clamp(level, 0, 255));
}

/** 箭头屏幕长度（像素；与世界一格对应的投影再归一化，不随距离缩放）。 */
export inline constexpr float kCellGizmoArrowLengthPx = 64.0f;

/**
 * 本帧的相机投影视图（app 从 registry 取出相机/渲染尺寸后构造）。
 * `valid=false` = 尺寸退化或投影不可用，依赖屏幕坐标的调用方应关闭对应绘制/命中门。
 */
export struct CellMapView {
	glm::mat4 viewProj{1.0f};  ///< view × proj（未抖，与本地拾取同一份相机口径）
	glm::vec2 extentPx{0.0f};  ///< 渲染像素宽高
	bool valid = false;        ///< 是否可用
};

/**
 * 从相机与渲染尺寸构造本帧投影视图（与拾取射线同口径：view 用原点 0、proj 吃渲染宽高比）。
 * @param camera 场景相机
 * @param width 渲染像素宽
 * @param height 渲染像素高
 * @return 投影视图；宽高为 0 = invalid
 */
export CellMapView makeCellMapView(const Camera& camera, uint32_t width, uint32_t height) {
	if (width == 0 || height == 0)
		return CellMapView{};
	CellMapView view;
	view.viewProj = composeProj(camera.fov,
			static_cast<float>(width) / static_cast<float>(height),
			camera.nearPlane, camera.farPlane)
		* cameraView(camera, glm::dvec3{0.0});
	view.extentPx = glm::vec2{static_cast<float>(width), static_cast<float>(height)};
	view.valid = true;
	return view;
}

namespace {

/** 按 id 查摆放（只读；调用方保证查到的指针在下次 mutate 前有效）。 */
const Placement* placementById(const CellMapSession& session, int64_t id) {
	if (id < 0)
		return nullptr;
	for (const Placement& p : session.doc().placements)
		if (p.id == static_cast<uint32_t>(id))
			return &p;
	return nullptr;
}

/** 世界点 → 帧缓冲像素（与拾取射线同口径：view 用原点 0、proj 吃渲染宽高比）。 */
std::optional<glm::vec2> projectToPixel(const glm::mat4& viewProj, const glm::dvec3& world,
	const glm::vec2& extentPx) {
	const glm::vec4 clip = viewProj * glm::vec4{static_cast<float>(world.x),
		static_cast<float>(world.y), static_cast<float>(world.z), 1.0f};
	if (!(clip.w > 0.0f) || !std::isfinite(clip.x) || !std::isfinite(clip.y))
		return std::nullopt;
	const float ndcX = clip.x / clip.w;
	const float ndcY = clip.y / clip.w;
	const glm::vec2 px{(ndcX * 0.5f + 0.5f) * extentPx.x, (0.5f - ndcY * 0.5f) * extentPx.y};
	if (!std::isfinite(px.x) || !std::isfinite(px.y))
		return std::nullopt;
	return px;
}

/** 标记本帧无可用箭头（无选中 / 投影失败）：选中格层量保留现状，只关绘制门。 */
void invalidateGizmo(EditorUiLink& ui) { ui.gizmoValid = false; }

/** 格线窗口 → 屏幕线段（一条线两端都投影成功才收；失败 = 本帧不画这条）。 */
template <class Project>
void appendGridLines(EditorDragGuide& guide, const CellMap& map, CellRect window,
	const Project& project) {
	const double minX = map.originX + static_cast<double>(window.x) * map.unitMeters;
	const double maxX = map.originX
		+ static_cast<double>(window.x + window.width) * map.unitMeters;
	const double minZ = map.originZ + static_cast<double>(window.z) * map.unitMeters;
	const double maxZ = map.originZ
		+ static_cast<double>(window.z + window.depth) * map.unitMeters;
	for (uint32_t i = 0; i <= window.width; ++i) {
		const double x = map.originX + static_cast<double>(window.x + i) * map.unitMeters;
		const auto a = project(x, minZ);
		const auto b = project(x, maxZ);
		if (a && b)
			guide.lines.push_back(EditorGuideLine{.x0 = a->x, .y0 = a->y, .x1 = b->x,
				.y1 = b->y, .kind = EditorGuideLineKind::Grid});
	}
	for (uint32_t i = 0; i <= window.depth; ++i) {
		const double z = map.originZ + static_cast<double>(window.z + i) * map.unitMeters;
		const auto a = project(minX, z);
		const auto b = project(maxX, z);
		if (a && b)
			guide.lines.push_back(EditorGuideLine{.x0 = a->x, .y0 = a->y, .x1 = b->x,
				.y1 = b->y, .kind = EditorGuideLineKind::Grid});
	}
}

/** 目标足迹四边 → 亮色轮廓（一条边两端都投影成功才收）。 */
template <class Project>
void appendFootprintOutline(EditorDragGuide& guide, const CellMap& map, CellRect foot,
	int32_t cellX, int32_t cellZ, const Project& project) {
	const double x0 = map.originX + static_cast<double>(cellX) * map.unitMeters;
	const double x1 = map.originX
		+ static_cast<double>(static_cast<uint32_t>(cellX) + foot.width) * map.unitMeters;
	const double z0 = map.originZ + static_cast<double>(cellZ) * map.unitMeters;
	const double z1 = map.originZ
		+ static_cast<double>(static_cast<uint32_t>(cellZ) + foot.depth) * map.unitMeters;
	const double cornerX[4] = {x0, x1, x1, x0};
	const double cornerZ[4] = {z0, z0, z1, z1};
	for (size_t i = 0; i < 4; ++i) {
		const size_t next = (i + 1) % 4;
		const auto a = project(cornerX[i], cornerZ[i]);
		const auto b = project(cornerX[next], cornerZ[next]);
		if (a && b)
			guide.lines.push_back(EditorGuideLine{.x0 = a->x, .y0 = a->y, .x1 = b->x,
				.y1 = b->y, .kind = EditorGuideLineKind::TargetOutline});
	}
}

/** 当前轴的步数小字（零步不标）；位置 = 对应箭头尖旁一点。 */
void appendStepLabel(EditorDragGuide& guide, const EditorUiLink& ui, int32_t steps,
	EditorGizmoAxis axis) {
	if (steps == 0 || axis == EditorGizmoAxis::None)
		return;
	glm::vec2 tip{0.0f};
	switch (axis) {
		case EditorGizmoAxis::CellX:
			tip = {ui.gizmoXEndX.load(), ui.gizmoXEndY.load()};
			break;
		case EditorGizmoAxis::CellZ:
			tip = {ui.gizmoZEndX.load(), ui.gizmoZEndY.load()};
			break;
		case EditorGizmoAxis::Level:
			tip = {ui.gizmoYEndX.load(), ui.gizmoYEndY.load()};
			break;
		case EditorGizmoAxis::None:
			break;
	}
	const char axisChar = axis == EditorGizmoAxis::CellX ? 'x'
		: axis == EditorGizmoAxis::CellZ ? 'z' : 'y';
	const int32_t magnitude = steps < 0 ? -steps : steps;
	guide.labels.push_back(EditorGuideText{.x = tip.x + 8.0f, .y = tip.y - 8.0f,
		.text = fmt::format("{}{}{}", axisChar, steps > 0 ? "+" : "-", magnitude)});
}

}  // namespace

/**
 * 发布本帧的选中摆放格/层与屏幕空间箭头几何（驱动 `publishStatus` 每帧调一次）。
 * 原点 = 选中摆放世界中心（足迹中心 + 视觉高度一半，与相机跟随同口径）；三枚终点 =
 * 原点 + 对应世界轴投影方向归一化 × `kCellGizmoArrowLengthPx`（一格/一层在屏幕上
 * 无论远近都是同一像素长，拖拽阈值才能稳定）。投影方向近零的轴终点与原点重合（不画）。
 * @param view 本帧相机投影视图
 * @param session CellMap 会话（只读 doc）
 * @param catalog 可摆放资产目录（选中项按自己的 asset 查视觉高度）
 * @param selectedId 当前选中摆放 id；-1 = 无选中
 * @param ui 命令/状态面（引擎侧量写在这里）
 */
export void publishCellGizmoGeometry(const CellMapView& view, const CellMapSession& session,
	const PlacementAssetCatalog& catalog, int64_t selectedId, EditorUiLink& ui) {
	const Placement* at = placementById(session, selectedId);
	if (at == nullptr) {
		ui.selectedCellX = -1;
		ui.selectedCellZ = -1;
		ui.selectedLevel = 0;
		invalidateGizmo(ui);
		return;
	}
	ui.selectedCellX = static_cast<int32_t>(at->cellX);
	ui.selectedCellZ = static_cast<int32_t>(at->cellZ);
	ui.selectedLevel = static_cast<int32_t>(at->level);
	if (!view.valid) {
		invalidateGizmo(ui);
		return;
	}
	const glm::mat4& viewProj = view.viewProj;
	const glm::vec2 extentPx = view.extentPx;
	const CellMap& map = session.doc();
	const CellRect rect = footprintOf(*at);
	const double visualHeight = infoForAsset(catalog, at->asset).height * at->scale;
	const glm::dvec3 center{
		map.originX + (static_cast<double>(rect.x) + rect.width * 0.5) * map.unitMeters,
		map.baseY + static_cast<double>(at->level) * map.levelHeight + visualHeight * 0.5,
		map.originZ + (static_cast<double>(rect.z) + rect.depth * 0.5) * map.unitMeters};
	const std::optional<glm::vec2> origin = projectToPixel(viewProj, center, extentPx);
	if (!origin) {
		invalidateGizmo(ui);
		return;
	}
	const auto axisEnd = [&viewProj, &extentPx, &origin](const glm::dvec3& endWorld) {
		const std::optional<glm::vec2> endPx = projectToPixel(viewProj, endWorld, extentPx);
		if (!endPx)
			return *origin;
		const glm::vec2 delta = *endPx - *origin;
		const float length = glm::length(delta);
		if (!(length >= 1.0f) || !std::isfinite(length))
			return *origin;
		return *origin + delta / length * kCellGizmoArrowLengthPx;
	};
	const glm::vec2 xEnd = axisEnd(center + glm::dvec3{map.unitMeters, 0.0, 0.0});
	const glm::vec2 zEnd = axisEnd(center + glm::dvec3{0.0, 0.0, map.unitMeters});
	const glm::vec2 yEnd = axisEnd(center + glm::dvec3{0.0, map.levelHeight, 0.0});
	ui.gizmoOriginX = origin->x;
	ui.gizmoOriginY = origin->y;
	ui.gizmoXEndX = xEnd.x;
	ui.gizmoXEndY = xEnd.y;
	ui.gizmoZEndX = zEnd.x;
	ui.gizmoZEndY = zEnd.y;
	ui.gizmoYEndX = yEnd.x;
	ui.gizmoYEndY = yEnd.y;
	ui.gizmoValid = true;
}

/**
 * 相机跟随槽：选中摆放存在且外壳勾了跟随时，把足迹中心与视觉高度一半写成跟随点
 *（与 OBB 中心、箭头原点同一公式）；否则只关 valid。每帧调用，无跨帧状态。
 * @param follow 相机跟随目标槽（registry context）
 * @param session CellMap 会话（只读 doc）
 * @param catalog 资产目录（按选中项自己的 asset 查视觉高度）
 * @param selectedId 当前选中摆放 id；-1 = 无
 * @param followSelected 外壳是否勾选跟随
 */
export void updateCellCameraFollow(CameraFollowTarget& follow, const CellMapSession& session,
	const PlacementAssetCatalog& catalog, int64_t selectedId, bool followSelected) {
	const Placement* at = placementById(session, selectedId);
	follow.valid = followSelected && at != nullptr;
	if (!follow.valid)
		return;
	const CellRect rect = footprintOf(*at);
	const CellMap& map = session.doc();
	// 跟随高度 = 选中项**自己那条资产**的视觉高度 × 它的 scale（中心抬升量的口径与
	// `placementTransform` 一致 → mesh_cell_apply）。原先固定用首条目：多资产目录里选中
	// 第二类建筑时相机停在错的高度上（画面里 = 钻地或悬空，日志没有任何异常）。
	const double visualHeight = infoForAsset(catalog, at->asset).height * at->scale;
	follow.point = {map.originX + (static_cast<double>(rect.x) + rect.width * 0.5)
			* map.unitMeters,
		map.baseY + static_cast<double>(at->level) * map.levelHeight + 0.5 * visualHeight,
		map.originZ + (static_cast<double>(rect.z) + rect.depth * 0.5) * map.unitMeters};
}

/** 三向箭头的屏幕端点（与 EditorUiLink 发布量同口径；命中与辅助线共用一次读取）。 */
export struct CellGizmoScreenAxes {
	GizmoArrowScreen arrows[3]{};  ///< 有效箭头（按 X、Z、Y 的固定次序紧凑存放）
	EditorGizmoAxis axes[3] = {EditorGizmoAxis::CellX, EditorGizmoAxis::CellZ,
		EditorGizmoAxis::Level};  ///< 与 arrows 平行的轴名
	int count = 0;  ///< 有效箭头数（退化轴被剔掉）
};

/** 读驱动发布的箭头几何（退化轴终点与原点重合，在这里剔掉，不参与命中也不画）。 */
export CellGizmoScreenAxes readCellGizmoAxes(const EditorUiLink& ui) {
	CellGizmoScreenAxes out;
	if (!ui.gizmoValid.load())
		return out;
	const ScreenPoint origin{ui.gizmoOriginX.load(), ui.gizmoOriginY.load()};
	struct Spec {
		EditorGizmoAxis axis;
		std::atomic<float> EditorUiLink::*endX;
		std::atomic<float> EditorUiLink::*endY;
	};
	constexpr Spec kSpecs[] = {
		{EditorGizmoAxis::CellX, &EditorUiLink::gizmoXEndX, &EditorUiLink::gizmoXEndY},
		{EditorGizmoAxis::CellZ, &EditorUiLink::gizmoZEndX, &EditorUiLink::gizmoZEndY},
		{EditorGizmoAxis::Level, &EditorUiLink::gizmoYEndX, &EditorUiLink::gizmoYEndY},
	};
	for (const Spec& spec : kSpecs) {
		const ScreenPoint end{(ui.*spec.endX).load(), (ui.*spec.endY).load()};
		const float dx = end.x - origin.x;
		const float dy = end.y - origin.y;
		const float length = std::sqrt(dx * dx + dy * dy);
		if (!(length >= 1.0f) || !std::isfinite(length))
			continue;  // 退化轴（投影方向近零）：这一帧不画也不认领
		out.arrows[out.count] = GizmoArrowScreen{.origin = origin, .end = end};
		out.axes[out.count] = spec.axis;
		++out.count;
	}
	return out;
}

/**
 * 三向箭头拖动状态（驱动持有实例；命中、目标推进、提交都在驱动侧，叠加层只画）。
 * 字段全部是按下时的冻结量 + 每帧重算的目标量：更新只读 start* 与光标，不累积误差。
 */
export struct CellGizmoDragState {
	bool active = false;  ///< 已认领一次箭头拖动
	EditorGizmoAxis axis = EditorGizmoAxis::None;  ///< 拖的是哪根箭头
	uint32_t id = 0;  ///< 被拖摆放 id
	CellCorner startCell{};  ///< 按下时足迹最小角
	uint8_t startLevel = 0;  ///< 按下时层
	glm::vec2 startMouse{0.0f};  ///< 按下时的光标像素
	glm::vec2 direction{0.0f};  ///< 箭头在屏幕上的单位方向
	float stepPx = 0.0f;  ///< 箭头屏幕长度（一格/一层对应的像素）
	int32_t steps = 0;  ///< 沿箭头方向的整步数（负 = 反向）
	int32_t targetX = 0;  ///< 目标足迹最小角 x（可为负 = 非法，不提交）
	int32_t targetZ = 0;  ///< 目标足迹最小角 z
	int32_t targetLevel = 0;  ///< 目标层（0..255）
	bool targetValid = false;  ///< 目标足迹在图内（层另由提交处验）
};

/**
 * 发布拖动辅助线：在被拖摆放所在层的平面上画格线窗口，目标足迹画亮色轮廓，
 * 当前轴有非零步数时在箭头尖旁放一枚步数小字（如 x+2）。
 * 只读相机视图/会话/箭头端点，输出整块写进 `EditorUiLink`（叠加层照画，不自己算投影）。
 * @param view 本帧相机投影视图
 * @param session CellMap 会话（只读 doc 的尺寸/原点/单位/层高）
 * @param dragged 被拖的摆放（取足迹宽深与当前层）
 * @param target 本帧目标（格/层/步数/轴；targetValid=false 时不画目标轮廓）
 * @param ui 命令/状态面（写拖动辅助线表）
 */
export void publishCellDragGuide(const CellMapView& view, const CellMapSession& session,
	const Placement& dragged, const CellGizmoDragState& target, EditorUiLink& ui) {
	if (!view.valid) {
		ui.setDragGuide({});
		return;
	}
	const glm::mat4& viewProj = view.viewProj;
	const glm::vec2 extentPx = view.extentPx;
	const CellMap& map = session.doc();
	const CellRect foot = footprintOf(dragged);
	const int32_t maxX = static_cast<int32_t>(map.width > 0 ? map.width - 1 : 0);
	const int32_t maxZ = static_cast<int32_t>(map.height > 0 ? map.height - 1 : 0);
	const CellRect window = dragGuideWindow(map,
		CellCorner{.x = static_cast<uint32_t>(std::clamp(target.targetX, 0, maxX)),
			.z = static_cast<uint32_t>(std::clamp(target.targetZ, 0, maxZ))});
	const int32_t level = std::clamp(target.targetLevel, 0, 255);
	const double planeY = map.baseY + static_cast<double>(level) * map.levelHeight;
	const auto project = [&viewProj, &extentPx, planeY](double worldX, double worldZ) {
		return projectToPixel(viewProj, glm::dvec3{worldX, planeY, worldZ}, extentPx);
	};
	EditorDragGuide guide;
	appendGridLines(guide, map, window, project);
	if (target.targetValid)
		appendFootprintOutline(guide, map, foot, target.targetX, target.targetZ, project);
	appendStepLabel(guide, ui, target.steps, target.axis);
	ui.setDragGuide(std::move(guide));
}

/**
 * 左键按下时尝试认领箭头：只在选择工具、箭头可用、且光标命中某根箭头时成功。
 * 成功 = 冻结起点并点亮 `gizmoActive`/`gizmoAxis`/`gizmoHoverAxis`；调用方据此跳过普通拾取。
 * 调试窗口抓着鼠标（pointerCaptured）时不认领：那一击属于窗口。
 * @param state 驱动持有的拖动状态（本函数整体重置）
 * @param ui 命令/状态面（读箭头几何与工具；写认领标志）
 * @param at 当前选中的摆放；nullptr = 没有可拖对象
 * @param pixel 光标像素
 * @return true = 已认领，本帧左键不再走普通拾取/拖拽
 */
export bool beginCellGizmoDrag(CellGizmoDragState& state, EditorUiLink& ui,
	const Placement* at, glm::vec2 pixel) {
	state = CellGizmoDragState{};
	if (at == nullptr || isPlaceTool(ui.tool.load()) || ui.pointerCaptured.load())
		return false;
	const CellGizmoScreenAxes axes = readCellGizmoAxes(ui);
	if (axes.count == 0)
		return false;
	const int hit = gizmoHitArrow(ScreenPoint{.x = pixel.x, .y = pixel.y},
		std::span<const GizmoArrowScreen>{axes.arrows, static_cast<size_t>(axes.count)});
	if (hit < 0)
		return false;
	const GizmoArrowScreen& arrow = axes.arrows[hit];
	const float dx = arrow.end.x - arrow.origin.x;
	const float dy = arrow.end.y - arrow.origin.y;
	const float length = std::sqrt(dx * dx + dy * dy);
	state = CellGizmoDragState{
		.active = true,
		.axis = axes.axes[hit],
		.id = at->id,
		.startCell = {.x = at->cellX, .z = at->cellZ},
		.startLevel = at->level,
		.startMouse = pixel,
		.direction = {dx / length, dy / length},
		.stepPx = length,
		.targetX = static_cast<int32_t>(at->cellX),
		.targetZ = static_cast<int32_t>(at->cellZ),
		.targetLevel = static_cast<int32_t>(at->level),
		.targetValid = true,
	};
	ui.gizmoActive = true;
	ui.gizmoAxis = state.axis;
	ui.gizmoHoverAxis = state.axis;
	return true;
}

/**
 * 按住期间推进目标：光标沿箭头方向的位移整成步数，X/Z 改目标格、Y 改目标层（0..255 夹紧），
 * 并把辅助线发布给叠加层。摆放中途消失（撤销/删除）= 取消本次拖动，不提交。
 * @param state 拖动状态（更新目标量；取消时清回默认）
 * @param view 本帧相机投影视图（辅助线投影用）
 * @param session CellMap 会话（只读）
 * @param ui 命令/状态面（写轴/悬停/辅助线）
 * @param pixel 光标像素
 */
export void updateCellGizmoDrag(CellGizmoDragState& state, const CellMapView& view,
	const CellMapSession& session, EditorUiLink& ui, glm::vec2 pixel) {
	if (!state.active)
		return;
	const Placement* at = placementById(session, static_cast<int64_t>(state.id));
	if (at == nullptr) {
		state = CellGizmoDragState{};
		ui.gizmoActive = false;
		ui.gizmoAxis = EditorGizmoAxis::None;
		ui.setDragGuide({});
		return;
	}
	const float projected = (pixel.x - state.startMouse.x) * state.direction.x
		+ (pixel.y - state.startMouse.y) * state.direction.y;
	state.steps = gizmoStepsFromProjection(projected, state.stepPx);
	state.targetX = static_cast<int32_t>(state.startCell.x);
	state.targetZ = static_cast<int32_t>(state.startCell.z);
	state.targetLevel = static_cast<int32_t>(state.startLevel);
	switch (state.axis) {
		case EditorGizmoAxis::CellX:
			state.targetX += state.steps;
			break;
		case EditorGizmoAxis::CellZ:
			state.targetZ += state.steps;
			break;
		case EditorGizmoAxis::Level:
			state.targetLevel = std::clamp(state.targetLevel + state.steps, 0, 255);
			break;
		case EditorGizmoAxis::None:
			break;
	}
	const CellRect rect = footprintOf(*at);
	state.targetValid = state.targetX >= 0 && state.targetZ >= 0
		&& static_cast<uint64_t>(state.targetX) + rect.width <= session.doc().width
		&& static_cast<uint64_t>(state.targetZ) + rect.depth <= session.doc().height;
	ui.gizmoAxis = state.axis;
	ui.gizmoHoverAxis = state.axis;
	publishCellDragGuide(view, session, *at, state, ui);
}

/** 一次箭头拖动松手的提交结果（驱动据此发布 doc 或清选中；拒绝行已由提交函数写进状态行）。 */
export struct CellGizmoCommitOutcome {
	bool publish = false;        ///< 已提交一条 Modify，驱动应 publishDoc
	bool clearSelection = false; ///< 选中摆放已不存在，驱动应清 selected
	DocSnapshot snapshot;        ///< publish=true 时的新 doc 快照
	std::string status;          ///< publish=true 时发布用的状态行
};

/**
 * 提交一次箭头拖动：先验三件事——拖起时的摆放仍是当前选中、目标格/层在值域内、
 * `checkPlacement` 排除自身通过——任一不过 = 状态行点名拒绝、doc 不变、一步都不入栈。
 * 通过则提交一条 `PlacementEdit::Modify`（格与层同一条 = 一步撤销）。
 * @param session CellMap 会话（权威副本 + 命令栈）
 * @param ui 命令/状态面（拒绝时写状态行）
 * @param selectedId 驱动当前的选中摆放 id
 * @param gizmoPlacementId 拖起时的摆放 id（与 selectedId 不一致 = 已取消）
 * @param targetX 目标足迹最小角 x
 * @param targetZ 目标足迹最小角 z
 * @param targetLevel 目标层
 * @return 提交结果；无变化 = 全空结果（不发布、不刷新状态行）
 */
export CellGizmoCommitOutcome commitCellGizmoMove(CellMapSession& session, EditorUiLink& ui,
	int64_t selectedId, int64_t gizmoPlacementId, int32_t targetX, int32_t targetZ,
	int32_t targetLevel) {
	CellGizmoCommitOutcome outcome;
	if (gizmoPlacementId < 0 || gizmoPlacementId != selectedId) {
		ui.setStatus("Gizmo 落位已取消：拖起时的摆放不可用或选中已变化（doc 不变）");
		return outcome;
	}
	const Placement* at = placementById(session, selectedId);
	if (at == nullptr) {
		outcome.clearSelection = true;
		ui.setStatus("Gizmo 落位已取消：选中摆放已不存在（doc 不变）");
		return outcome;
	}
	const Placement before = *at;  // apply 会改 doc：先把 before 拷出来
	if (targetX < 0 || targetZ < 0 || targetLevel < 0 || targetLevel > 255) {
		ui.setStatus(fmt::format(
			"Gizmo 移动摆放 id={} 被拒绝：目标格或层无效（格 {}, {}，层 {}）",
			before.id, targetX, targetZ, targetLevel));
		return outcome;
	}
	Placement after = before;
	after.cellX = static_cast<uint32_t>(targetX);
	after.cellZ = static_cast<uint32_t>(targetZ);
	after.level = clampLevel(targetLevel);
	if (after == before)
		return outcome;  // 拖了又拖回原格：不入栈、不发布、不刷状态行
	const CellMap& map = session.doc();
	if (const auto rejection = checkPlacement(map, after, before.id); !rejection) {
		ui.setStatus(fmt::format("Gizmo 移动摆放 id={} 被拒绝：{}",
			before.id, rejection.error()));
		return outcome;
	}
	CellMapCommand cmd{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Modify, .before = before, .after = after}}};
	if (std::optional<DocSnapshot> snapshot = session.apply(std::move(cmd))) {
		outcome.publish = true;
		outcome.snapshot = std::move(*snapshot);
		outcome.status = fmt::format(
			"Gizmo 移动摆放 id={} → 格 ({}, {})，层 {}（doc 版本 {}，一步撤销）",
			after.id, after.cellX, after.cellZ, static_cast<int>(after.level),
			outcome.snapshot.generation);
		return outcome;
	}
	ui.setStatus(fmt::format(
		"Gizmo 移动摆放 id={}：会话拒绝或无变化（doc 不变）", before.id));
	return outcome;
}

/**
 * 松手：先清认领与辅助线，再按最后的目标提交。目标越界则只写状态行、不提交。
 * @param state 拖动状态（清回默认）
 * @param session CellMap 会话
 * @param ui 命令/状态面
 * @param selected 驱动选中 id（提交发现摆放已不存在时清成 -1）
 * @return 提交结果；驱动 publish=true 时发布 doc
 */
export CellGizmoCommitOutcome finishCellGizmoDrag(CellGizmoDragState& state,
	CellMapSession& session, EditorUiLink& ui, int64_t& selected) {
	if (!state.active)
		return CellGizmoCommitOutcome{};
	const CellGizmoDragState done = state;
	state = CellGizmoDragState{};
	ui.gizmoActive = false;
	ui.gizmoAxis = EditorGizmoAxis::None;
	ui.setDragGuide({});
	if (!done.targetValid) {
		ui.setStatus("Gizmo 落位已取消：目标格或层无效（doc 不变）");
		return CellGizmoCommitOutcome{};
	}
	CellGizmoCommitOutcome outcome = commitCellGizmoMove(session, ui, selected,
		static_cast<int64_t>(done.id), done.targetX, done.targetZ, done.targetLevel);
	if (outcome.clearSelection)
		selected = -1;
	return outcome;
}

/**
 * 空闲时的悬停：光标压在哪根箭头上就写哪根，叠加层据此提亮。
 * 放置工具 / 没有选中 / 箭头不可用时一律写 None（不留下上一帧的悬停）。
 * @param ui 命令/状态面（写 gizmoHoverAxis）
 * @param pixel 光标像素
 */
export void updateCellGizmoHover(EditorUiLink& ui, glm::vec2 pixel) {
	if (isPlaceTool(ui.tool.load()) || !ui.gizmoValid.load()
		|| ui.selectedPlacement.load() < 0) {
		ui.gizmoHoverAxis = EditorGizmoAxis::None;
		return;
	}
	const CellGizmoScreenAxes axes = readCellGizmoAxes(ui);
	const int hit = axes.count == 0 ? -1 : gizmoHitArrow(
		ScreenPoint{.x = pixel.x, .y = pixel.y},
		std::span<const GizmoArrowScreen>{axes.arrows, static_cast<size_t>(axes.count)});
	ui.gizmoHoverAxis = hit < 0 ? EditorGizmoAxis::None : axes.axes[hit];
}

}  // namespace RGL
