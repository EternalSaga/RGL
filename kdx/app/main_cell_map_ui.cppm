module;
#include <entt/entt.hpp>  // registry 引用成员（main 各分区同款 GMF include）
#include <fmt/format.h>
#include <glm/glm.hpp>    // cursorPixel / 足迹中心
/**
 * main:cell_map_ui —— CellMap 编辑器的**交互驱动**（模块 main 的分区实现单元）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * `main:cell_map` 管通道接线（装配期建会话、帧首 takeDoc→apply→takeView），本分区把
 * wx 协议（`EditorProtocol` 的状态意图 / 命令 FIFO）与视口的鼠标动作翻成 CellMapSession
 * 命令，并把结果发布成 doc/view 快照与协议观测。它不建窗口、不碰 wx 控件、不写 registry 组件
 * （只读相机，写 CameraFollowTarget）。旧 4×4 编辑器已随 P2b-2c 删除，本分区是
 * 唯一的交互驱动。
 *
 * ## 口径
 * 左键边沿 + 协议命令（面板 FIFO / 动作层快捷键边沿）→ 会话命令；选中 = 视觉 OBB 最近命中，未命中即取消选中
 *（不再按地面格兜底：点空地就一定是"没选中"，不会因为射线穿到建筑后方的格而换选中），
 * 且拾取按**每条摆放自己的 asset** 查尺寸（资产表 = 装配期目录或接线侧的回落原型表，
 * 目录外 asset 的摆放因此不可点选——靠目录完整性，而不是兜底猜尺寸）；
 * 三向箭头的屏幕命中优先于普通拾取：按下压在箭头上时由驱动认领，同帧不走 selectAt。
 * 放置 = planPlacement（自动足迹 + fitScale + 层 + id），预检池满/重叠后经会话 add；
 * 选择工具按住左键在建筑上拖动 = 移动摆放（松手一次性提交一条 Modify，移动与层变化同一
 * 步撤销），单击不动 = 只选中。
 * 与无头验收脚本 `main:cell_map_probe` 互斥：ctx 有 EditorUiLink + EditorProtocol 就走这里，
 * 否则走探针。
 *
 * ## 相机快照为什么在本文件
 * `fillCellCameraSnapshot` 的九行在这里**唯一一份**（旧 4×4 探针的同类函数已随
 * P2b-2c 删除）。视图快照的形状（9 行数组逐元素写，C 数组不可赋值）照旧。
 */
export module main:cell_map_ui;

import main;
import kdxstd;
import ecs;                  // RenderExtent
import editor_channel;      // EditorChannel / DocSnapshot / ViewSnapshot
import editor_ui_link;      // EditorUiLink（gizmo/叠加层/状态行的引擎内部面）
import editor_protocol;    // EditorProtocol（意图 / 命令 / 观测：wx 的唯一控制面）
import control_dispatch;   // ControlDispatcher / ControlRequest（面板请求的准入裁决）
import :mode;              // ModeHost（当前模式 + 与外壳命令共用的 dispatcher）
import mesh_cell_support;   // 目录查表 + Gizmo 几何/拖动状态机/辅助线（kdxgame 无状态支撑面；相机视图由本驱动传入）
import input_types;         // InputSnapshot / InputActions / MouseButton
import camera;              // Camera / cameraView / composeProj / screenRay / CameraFollowTarget
import mesh_cell_map;       // CellMap / Placement / CellCorner / footprintOf
import mesh_cell_apply;     // PlacementAssetInfo / PlacementBounds 的视觉尺寸口径
import mesh_cell_edit;      // CellMapCommand / PlacementEdit（拖拽落位的一条 Modify）
import mesh_cell_session;   // CellMapSession（doc 权威副本 + 命令栈）
import mesh_cell_convert;   // planAssetConversion / PlacementConversionPreview
import mesh_placement_tool; // cellUnderRay / drag* / draggedPlacement / planPlacement / placementCount
import vfx_preview;         // VfxPreviewSession（编辑器独立预览句柄：不写 doc）
import vfx_runtime;         // VfxRuntime（经 registry ctx 取；停预览实例）
import kdxlogger;

namespace Knodax {

/** Camera → ViewSnapshot::camera（九行逐元素写；这里是唯一一份）。 */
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

/**
 * CellMap 交互驱动：每个帧首（doc drain 内）调一次 `tick`。
 * 生命周期 = 一次 CellMap 编辑器会话；引用成员由 `main:cell_map` 的闭包持有。
 */
export class CellMapUiDriver {
public:
	/**
	 * @param registry 场景 registry（读相机/输入/尺寸，写 CameraFollowTarget）
	 * @param channel  doc/view 通道（发布快照）
	 * @param ui       引擎内部状态面（gizmo/叠加层/状态行；wx 面板不再读写它）
	 * @param protocol wx ↔ 内核协议（状态意图 / 命令 FIFO / 观测）
	 * @param modeHost 模式宿主（当前模式 + 准入裁决器；外壳命令在 drain 里先于本驱动执行）
	 * @param session  CellMap 会话（doc 权威副本 + 命令栈）
	 * @param catalog  可摆放资产目录（装配期 sidecar 建的，或接线侧包成同一形态的回落原型表）。
	 *                 整张表用于建筑拾取（每条摆放按自己的 asset 查尺寸）与放置（面板选中的
	 *                 asset 在这里查尺寸；查不到 / 没有资产表时回落**首条目**）。恒非空由
	 *                 `placementCatalog()` 保证（ctx 目录只在非空时建；回落那份恒 1 条）。
	 *                 持 shared_ptr = 本驱动自己钉住数据，不依赖 registry ctx 的容器语义
	 *                 （跨帧持有的既有教训 → main:cell_map）。
	 * @param savePath 保存目标（配置目录的 data/cell_map.lua；空 = 保存不可用）
	 * @param initialSelection 初始选中的摆放 id；-1 = 无
	 */
	CellMapUiDriver(entt::registry& registry, EditorChannel& channel, EditorUiLink& ui,
		EditorProtocol& protocol, ModeHost& modeHost, CellMapSession& session,
		std::shared_ptr<const PlacementAssetCatalog> catalog,
		std::shared_ptr<const CellMapRuntime> runtime, std::string savePath = {},
		int64_t initialSelection = -1);
	/** 退场：停掉编辑器独立 VFX 预览实例（不写 doc）。 */
	~CellMapUiDriver() { clearVfxPreview(); }

	/** 本帧交互（帧首、eventSystem 之后调用；相机与鼠标快照都是本帧最新值）。 */
	void tick(uint64_t frame);

private:
	/** 指针渲染像素（入口已统一换算，见 input_types::logicalToRenderPixel）。 */
	[[nodiscard]] glm::vec2 cursorPixel() const;
	/** 当前相机 + 渲染尺寸 → 本帧投影视图（传给 kdxgame 支撑面）。 */
	[[nodiscard]] CellMapView cellView() const;
	/** 放置工具的**回落**原型 = 目录首条目（恒非空，判据在构造函数注释与接线侧）。
	 * 🔴 只有两条路读它：资产表为空（外壳还没发布）或意图里的 asset 不在目录里。
	 * 正常路径按选中条目查（`findAssetInfo`）。适配占格 / 相机跟随的对象是**已选中的那条
	 * 摆放**，尺寸必须按它自己的 asset 查（`infoForAsset`）——多资产目录里拿原型算这两件事
	 * = 错的 scale、错的跟随高度，而且没有任何东西会喊。
	 * ⚠ 这些交互路径没有自动化判据（wx 路径不在无头探针/截图锚里）——纯算术部分已搬到
	 * `mesh_placement_tool` 并由单测钉住；驱动自身的状态机口径以注释为准。
	 */
	[[nodiscard]] const PlacementAssetInfo& prototype() const { return catalog->entries.front(); }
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
	/** 更新引擎内部镜像（选中 + gizmo 几何）；wx 面由 publishObservation 负责。 */
	void publishStatus();
	/** 发布本帧完整观测快照（每帧最多一次）。 */
	void publishObservation();

	/** 左键按下：Select = 拾取选中并进入待拖拽；Place = 放一栋；其余工具按 Select。 */
	void handlePress(glm::vec2 pixel);
	/** 本帧鼠标边沿：箭头认领 → 普通按下 → 箭头拖动/普通拖拽推进 → 松手；再更新悬停。 */
	void handleMouseEdges();
	/**
	 * 试玩模式下挂起编辑器交互：清拖拽/gizmo 临时态与辅助线，并把左键电平同步到当前值
	 * （不同步的话回到编辑器的那一帧会凭旧电平伪造一次按下/松开边沿）。
	 */
	void suspendEditorInteraction();
	/** 按下沿：箭头优先认领，否则走普通拾取/放置。 */
	void pressAt(glm::vec2 pixel);
	/** 箭头拖动按住/松手：推进目标，松手提交一次。 */
	void holdGizmo(glm::vec2 pixel, bool left, bool released);
	/** 选择工具：视觉 OBB 最近命中；未命中 = 取消选中（不按地面格兜底）。 */
	void selectAt(const std::optional<ScreenRay>& ray);

	/** 拖拽状态：在摆放上按下 → pending；光标格离开原格 → active；松手一次性落位。 */
	struct DragState {
		bool pending = false;      ///< 已按下摆放，等待拖动/松手
		bool active = false;       ///< 目标格与当前格不同（松手才提交）
		bool targetValid = false;  ///< 最近一次目标格有效（光标在图内且不为负）
		uint32_t id = 0;           ///< 被拖的摆放 id
		CellCorner anchor{};       ///< 锚点偏移（按下格 − 足迹最小角，已夹紧）
		CellCorner target{};       ///< 最近一次目标最小角
	};
	/** 按住左键期间：光标格 → 目标最小角，更新状态行与拖动辅助线（不发布 doc）。 */
	void updateDrag(glm::vec2 pixel);
	/** 左键松开：拖拽中且目标合法才提交一条 Modify（移动 + 层变化一步撤销）。 */
	void finishDrag();
	/**
	 * 放置工具：按意图选中资产（无资产表 = 原型）的自动足迹放置，池满/越界/重叠预检后经会话 add。
	 * 🔴 这里**只看地面格、不做建筑 OBB 拾取**：放置回答的是"新建筑落在哪一格"，
	 * 看落点而非看已有建筑；点中一栋建筑的立面不应该把它当成空地改写。
	 */
	void placeAt(std::optional<CellCorner> cell);

	/** 把协议状态意图经 dispatcher 准入后应用到本地镜像（工具/资产/跟随）。 */
	void applyIntents();
	/** 单个意图字段的准入；被拒时写拒绝账。
	 * @param field 意图字段
	 * @return true = 准入通过
	 */
	bool admitIntent(EditorIntentField field);
	/** 协议命令 FIFO + 动作层 editor.undo/redo 边沿，全部走 executeCommand。 */
	void handleCommands();
	/** 一条命令的 dispatcher 准入 + 执行；准入被拒或执行失败都写观测拒绝原因（不静默）。
	 * @param command 命令（sequence 进归因）
	 * @param request 该命令的请求形状（面板 WxPanel / 快捷键 Sdl3Viewport）
	 * @param label 来源标签（面板 / 快捷键）
	 */
	void executeCommand(const EditorCommand& command, const ControlRequest& request,
		std::string_view label);
	/** 真正执行一条已准入命令（穷尽 switch）。
	 * @param command 完整命令（SetStyle 需读 style 载荷）
	 * @return 执行结果（只有 doc 真变了才 applied）
	 */
	CommandOutcome runCommand(const EditorCommand& command);
	/** 记一条拒绝：状态行 + 协议观测。
	 * @param decision dispatcher 的拒绝裁决
	 * @param label 来源标签
	 * @param sequence 相关命令序号（0 = 非命令）
	 */
	void noteRefusal(const ControlDecision& decision, std::string_view label, uint64_t sequence);

	/** 执行一次会话撤销并发布。
	 * @return 执行结果
	 */
	CommandOutcome applyUndo();
	/** 执行一次会话重做并发布。
	 * @return 执行结果
	 */
	CommandOutcome applyRedo();
	/** P4：发布一次基础风格编辑后的 doc/snapshot（与摆放编辑同一条发布路径）。
	 * @param snapshot 新快照
	 * @return applied
	 */
	CommandOutcome publishStyle(const DocSnapshot& snapshot);
	/** 规范化 doc 原子保存到 savePath（失败不改保存点；成功刷新未保存标记）。
	 * @return 执行结果
	 */
	CommandOutcome saveDocument();
	/** 当前 doc 已有 placement 的 asset id（升序去重；场景实体列表标记已转换）。 */
	[[nodiscard]] std::vector<uint32_t> convertedAssets() const;
	/** 旋转选中摆放 90°。
	 * @return 执行结果（无选中/被拒 = applied false + 原因）
	 */
	CommandOutcome rotateSelected();
	/** 适配选中摆放占格。
	 * @return 执行结果
	 */
	CommandOutcome fitSelected();
	/** 删除选中摆放。
	 * @return 执行结果
	 */
	CommandOutcome deleteSelected();
	/** 等比缩放选中摆放（factor = 1.05/0.95）；无选中/非法/无变化 = applied false + 原因。
	 * @param factor 缩放倍率
	 * @param label 状态行前缀
	 * @return 执行结果
	 */
	CommandOutcome scaleSelected(double factor, const char* label);
	/** 改选中摆放的底面层（delta = ±1，0..255 夹住）。
	 * @param delta 层变化
	 * @param label 状态行前缀
	 * @return 执行结果
	 */
	CommandOutcome levelSelected(int delta, const char* label);
	/** 设置/清除摆放脚本绑定（SetPlacementScript 命令体）。 */
	CommandOutcome commandSetPlacementScript(const EditorCommand& command);
	/** 新增/修改/删除 portal（AddPortal/UpdatePortal/RemovePortal 命令体）。 */
	CommandOutcome commandPortal(const EditorCommand& command);
	/** 新增/删除层间连接（AddLink/RemoveLink 命令体）。 */
	CommandOutcome commandLink(const EditorCommand& command);
	/** 设置/清除 doc 摄像机覆盖（SetCamera 命令体）。 */
	CommandOutcome commandSetCamera(const EditorCommand& command);
	/** 场景实体 → Placement 转换（ConvertSceneAsset 命令体）。 */
	CommandOutcome commandConvertSceneAsset(const EditorCommand& command);
	/** 转换计划落成批量命令并提交（commandConvertSceneAsset 的后半段）。 */
	CommandOutcome commitConvertedAsset(const EditorCommand& command,
		const PlacementAssetInfo& info, const CellMapRuntime::Pool& pool);
	/** 编辑器 VFX 预览起播（PreviewVfx 命令体；独立预览实例，不写 doc）。 */
	CommandOutcome commandPreviewVfx(const EditorCommand& command);
	/** 停止编辑器 VFX 预览（StopVfxPreview 命令体）。 */
	CommandOutcome commandStopVfxPreview();
	/** 退场/试玩/换场时清预览实例（ctx runtime 不在 = 只清句柄槽）。 */
	void clearVfxPreview();

	entt::registry& registry;
	EditorChannel& channel;
	EditorUiLink& ui;
	EditorProtocol& protocol;
	ModeHost& modeHost;          ///< 模式事实（栈顶 + dispatcher 的当前模式）
	CellMapSession& session;
	std::shared_ptr<const PlacementAssetCatalog> catalog;  ///< 目录或回落表（首条目 = Place 原型）
	std::shared_ptr<const CellMapRuntime> runtime;  ///< 装配期池快照（场景实体原始位姿/转换用）
	std::string savePath;                                  ///< 配置目录 data/cell_map.lua
	std::vector<AssetBounds> pickTable;                    ///< 拾取视图（构造期算一次）
	ControlDispatcher& control;  ///< = modeHost.dispatcher()（同一枚裁决器，不复制模式状态）

	EditorTool currentTool = EditorTool::Select;  ///< 意图镜像（ui.tool 是给叠加层的同一份）
	uint32_t placeAsset = 0;                      ///< 放置资产（稳定 id；0 = 未选）
	bool followSelected = false;                  ///< 相机跟随选中
	CellGizmoDragState gizmoDrag;  ///< 三向箭头拖动（命中/目标/提交都在驱动侧，叠加层只画）
	bool leftHeld = false;      ///< 上一帧左键 level（边沿用）
	DragState drag;             ///< 选择工具的拖拽状态（按下 → 拖动 → 松手落位）
	int64_t selected = -1;      ///< 摆放 id；-1 = 无
	VfxPreviewSession vfxPreview;  ///< 编辑器独立 VFX 预览句柄（不写 doc/不存档）
	uint64_t viewSeq = 1;       ///< view 发布序号（装配期首版 doc 已用 1）
};

/** @return 处置的机器码（拒绝账用，不解析自由文本） */

/** @return 处置的可读名（状态行用） */

inline CellMapUiDriver::CellMapUiDriver(entt::registry& registry, EditorChannel& channel,
	EditorUiLink& ui, EditorProtocol& protocol, ModeHost& modeHost, CellMapSession& session,
	std::shared_ptr<const PlacementAssetCatalog> catalog,
	std::shared_ptr<const CellMapRuntime> runtime, std::string savePath,
	int64_t initialSelection)
	: registry(registry), channel(channel), ui(ui), protocol(protocol), modeHost(modeHost),
	  session(session), catalog(std::move(catalog)), runtime(std::move(runtime)),
	  savePath(std::move(savePath)),
	  pickTable(pickTableOf(this->catalog->entries)), control(modeHost.dispatcher()),
	  selected(initialSelection) {
	const EditorIntents intents = protocol.intents();
	currentTool = intents.tool;
	placeAsset = intents.placeAsset;
	followSelected = intents.followSelected;
	ui.tool = currentTool;  // 叠加层/支撑面读的内部镜像（wx 不写）
}

inline glm::vec2 CellMapUiDriver::cursorPixel() const {
	// 入口（eventSystem）已用共享换算把逻辑点折算成渲染像素——这里不再乘任何 scale。
	return registry.ctx().get<InputSnapshot>().pointer.pixel;
}

inline CellMapView CellMapUiDriver::cellView() const {
	const auto& extent = registry.ctx().get<RenderExtent>();
	return makeCellMapView(registry.ctx().get<Camera>(), extent.width, extent.height);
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

inline void CellMapUiDriver::clearVfxPreview() {
	if (!vfxPreview.active())
		return;
	VfxRuntime* runtime = nullptr;
	if (const auto* slot = registry.ctx().find<std::shared_ptr<VfxRuntime>>();
		slot != nullptr && *slot != nullptr)
		runtime = slot->get();
	vfxPreview.stop(runtime);
}

inline void CellMapUiDriver::publishDoc(const DocSnapshot& snapshot, std::string note) {
	channel.publishDoc(snapshot);
	publishStatus();
	if (!note.empty())
		ui.setStatus(std::move(note));
	publishView();
}

inline void CellMapUiDriver::publishStatus() {
	// 只写引擎内部镜像（gizmo 命中读它）；面向 wx 的字段由 publishObservation 一次发布。
	ui.selectedPlacement = selected;
	publishCellGizmoGeometry(cellView(), session, *catalog, selected, ui);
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

inline void CellMapUiDriver::selectAt(const std::optional<ScreenRay>& ray) {
	// 只认视觉 OBB：点中顶部/立面时射线还没到地面，旧口径会选到它后方的格（或邻居）。
	// 拾取表 = 整张资产表：每条摆放按**自己的** asset 查尺寸（目录里多类资产时，
	// 拿原型尺寸去拾取别的资产会把盒子画歪一格）；表里没有该 asset = pickPlacement
	// 自己跳过那条（既有语义 = 不猜尺寸；代价是目录外 asset 的摆放点不中，靠目录完整性）。
	const std::optional<uint32_t> hit = ray
		? pickPlacement(session.doc(), ray->origin, ray->direction, pickTable) : std::nullopt;
	if (hit) {
		selected = static_cast<int64_t>(*hit);
		ui.setStatus(fmt::format("选中摆放 id={}（点中建筑）", *hit));
	} else {
		selected = -1;
		ui.setStatus("没点中建筑：取消选中");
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
	// 资产下拉的条目（引擎装配期发布）：空表 = 还没接上，按原型走、不预检池。
	const std::vector<EditorAssetEntry> assetList = protocol.assets();
	const EditorAssetEntry* entry = nullptr;
	for (const EditorAssetEntry& candidate : assetList)  // 按稳定 asset id 查，不用列表下标
		if (candidate.asset == placeAsset) {
			entry = &candidate;
			break;
		}
	const PlacementAssetInfo* info = entry != nullptr
		? findAssetInfo(*catalog, entry->asset) : &prototype();
	std::string note;
	if (info == nullptr) {  // 下拉里的 asset 不在目录：点名回落，不静默换尺寸
		note = fmt::format("资产 {} 不在目录，回落原型 asset={}；",
			entry->asset, prototype().asset);
		info = &prototype();
	}
	if (entry != nullptr
		&& placementCount(map, entry->asset) >= entry->poolCapacity) {
		// 池满预检：apply 会整批拒绝，这里先点名是哪类资产、满到什么程度。
		ui.setStatus(fmt::format("放置失败：资产 {} 池已放满（{}/{}）",
			entry->label.empty() ? std::to_string(entry->asset) : entry->label,
			placementCount(map, entry->asset), entry->poolCapacity));
		return;
	}
	const auto plan = planPlacement(map, info->asset, *cell, boundsOf(*info));
	if (!plan) {
		ui.setStatus(fmt::format("放置失败：{}{}", note, plan.error()));
		return;
	}
	if (const auto rejection = checkPlacement(map, plan->placement); !rejection) {
		ui.setStatus(fmt::format("放置被拒绝：{}{}", note, rejection.error()));
		return;
	}
	if (std::optional<DocSnapshot> snapshot = session.addPlacement(plan->placement)) {
		selected = static_cast<int64_t>(plan->placement.id);
		publishDoc(*snapshot, fmt::format(
			"放置摆放 id={}（格 {}, {} {}×{}，层 {}，资产 {}）",
			plan->placement.id, cell->x, cell->z, plan->rect.width, plan->rect.depth,
			plan->placement.level,
			info->name.empty() ? std::to_string(info->asset) : info->name));
		return;
	}
	ui.setStatus(fmt::format("放置失败：会话拒绝 id={}（足迹/重叠）", plan->placement.id));
}

inline void CellMapUiDriver::handlePress(glm::vec2 pixel) {
	const std::optional<ScreenRay> ray = rayAt(pixel);  // view/proj 只算一次
	const std::optional<CellCorner> cell = ray ? cellAt(*ray) : std::nullopt;
	drag = DragState{};  // 新按下：上一次没松手的拖拽状态作废
	ui.setDragGuide({});  // 上一次拖动的辅助线也不留
	if (isPlaceTool(currentTool)) {
		placeAt(cell);  // 放置不拖拽：按下即放
		return;
	}
	selectAt(ray);
	if (const Placement* at = selectedPlacement()) {  // 命中摆放：进入待拖拽
		const CellRect rect = footprintOf(*at);
		drag = {.pending = true, .id = at->id,
			.anchor = dragAnchorOffset(rect, cell),  // 空按下格 = 中心，越界 = 夹紧
			.target = {.x = rect.x, .z = rect.z}};
	}
}

inline void CellMapUiDriver::updateDrag(glm::vec2 pixel) {
	const Placement* at = selectedPlacement();
	if (at == nullptr) {  // 拖拽期间选中项消失（撤销/删除）：放弃，不提交
		drag = DragState{};
		ui.setDragGuide({});
		return;
	}
	const std::optional<CellCorner> cell = cellAt(pixel);
	const std::optional<CellCorner> target = cell
		? dragTargetMin(*cell, drag.anchor) : std::nullopt;
	drag.targetValid = target.has_value();
	const CellRect current = footprintOf(*at);
	drag.active = target && (target->x != current.x || target->z != current.z);
	if (!target) {
		ui.setDragGuide({});
		ui.setStatus(fmt::format(
			"移动摆放 id={}：光标不在可落格上（拖出地图/负格），松手取消", drag.id));
		return;
	}
	drag.target = *target;
	// 拖动辅助线：在目标足迹所在层的平面上画格线与轮廓（层取地形最高层 = 松手落层口径）。
	const CellRect targetRect{.x = target->x, .z = target->z,
		.width = current.width, .depth = current.depth};
	const auto levels = levelsUnder(session.doc(), targetRect);
	const bool inMap = target->x + current.width <= session.doc().width
		&& target->z + current.depth <= session.doc().height;
	CellGizmoDragState guide{};
	guide.targetX = static_cast<int32_t>(target->x);
	guide.targetZ = static_cast<int32_t>(target->z);
	guide.targetLevel = levels ? static_cast<int32_t>(levels->highest)
		: static_cast<int32_t>(at->level);
	guide.targetValid = inMap;
	publishCellDragGuide(cellView(), session, *at, guide, ui);
	if (!drag.active)
		return;  // 还在原格：只保留按下时的选中状态行，不刷屏
	ui.setStatus(fmt::format("移动摆放 id={} → 格 ({}, {})，松手落位",
		drag.id, target->x, target->z));
}

inline void CellMapUiDriver::finishDrag() {
	const DragState state = drag;
	drag = DragState{};
	ui.setDragGuide({});
	if (!state.pending || !state.active || !state.targetValid)
		return;  // 单击不动 / 拖出地图：按下时的选中保留
	const Placement* at = selectedPlacement();
	if (at == nullptr)
		return;
	const Placement before = *at;  // apply 会改 doc：先把 before 拷出来
	const auto after = draggedPlacement(session.doc(), before, state.target);
	if (!after) {
		ui.setStatus(fmt::format("移动摆放 id={} 被拒绝：{}", before.id, after.error()));
		return;
	}
	// 预检排除自身：checkPlacement 的 ignoreId 就是 Modify 的 before.id，
	// 不排除的话移动后的自己与自己重叠，永远被拒。
	if (const auto rejection = checkPlacement(session.doc(), *after, before.id);
		!rejection) {
		ui.setStatus(fmt::format("移动摆放 id={} 被拒绝：{}", before.id, rejection.error()));
		return;
	}
	CellMapCommand cmd{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Modify, .before = before, .after = *after}}};
	// 一条 Modify 同时带格与层 = 一步撤销；level 没变也一样（命令层只认 before/after）。
	if (std::optional<DocSnapshot> snapshot = session.apply(std::move(cmd)))
		publishDoc(*snapshot, fmt::format("移动摆放 id={} → 格 ({}, {})，层 {}（doc 版本 {}）",
			after->id, after->cellX, after->cellZ, static_cast<int>(after->level),
			snapshot->generation));
	else
		ui.setStatus(fmt::format("移动摆放 id={}：无变化（doc 不变）", before.id));
}

inline void CellMapUiDriver::pressAt(glm::vec2 pixel) {
	// 箭头命中优先于普通左键路径：按下压在箭头上就由它认领，同帧不走 selectAt
	//（否则普通拾取会先改选中，箭头的拖动目标随即失去对象）。
	if (beginCellGizmoDrag(gizmoDrag, ui, selectedPlacement(), pixel))
		drag = DragState{};  // 普通拖拽让位：同一帧只走一条落位路径
	else
		handlePress(pixel);
}

inline void CellMapUiDriver::holdGizmo(glm::vec2 pixel, bool left, bool released) {
	if (left)
		updateCellGizmoDrag(gizmoDrag, cellView(), session, ui, pixel);
	if (!released)
		return;
	const CellGizmoCommitOutcome outcome = finishCellGizmoDrag(gizmoDrag, session, ui, selected);
	if (outcome.publish)
		publishDoc(outcome.snapshot, outcome.status);
}

inline void CellMapUiDriver::handleMouseEdges() {
	const auto& snapshot = registry.ctx().get<InputSnapshot>();
	const bool left = snapshot.mouseButtons[static_cast<size_t>(MouseButton::Left)];
	const bool pressed = left && !leftHeld;
	const bool released = !left && leftHeld;
	leftHeld = left;
	const glm::vec2 pixel = cursorPixel();
	if (pressed)
		pressAt(pixel);
	else if (gizmoDrag.active)
		holdGizmo(pixel, left, released);
	else if (drag.pending && left)
		updateDrag(pixel);  // 按住期间只更新状态行与辅助线，不发布 doc
	else if (released)
		finishDrag();  // 松手一次性落位（拖出地图再回来也不补线）
	if (!gizmoDrag.active)
		updateCellGizmoHover(ui, pixel);
}

inline void CellMapUiDriver::tick(uint64_t frame) {
	// 帧边界：清上一帧的占用/合并键（同一通道跨帧重新准入；命令 FIFO 仍逐条走 dispatcher）。
	control.beginFrame();
	const bool editing = modeHost.editorInteractionAllowed();
	if (editing)
		applyIntents();  // 状态意图 → dispatcher 准入 → 本地镜像（同帧切工具再点鼠标，读到的是新工具）
	// 状态意图是 LWW 当前值、不是队列：试玩下不消费（面板控件已禁用），回到编辑器后按最新值生效。
	// 命令**两种模式都 drain**：试玩下 dispatcher 的模式门逐条拒绝并写观测，
	// 不能留在 FIFO 里等回到编辑器后偷偷执行。
	handleCommands(); // 协议命令 FIFO + 动作层快捷键（同一执行路径）
	if (editing) {
		handleMouseEdges();
		updateCellCameraFollow(registry.ctx().get<CameraFollowTarget>(), session, *catalog,
			selected, followSelected);
		publishStatus();  // 引擎内部镜像（gizmo 几何等）；试玩下不发布 = 箭头层隐藏
	} else {
		suspendEditorInteraction();  // 试玩：鼠标/gizmo/跟随整段停用，不留半截拖动状态
	}
	publishObservation(); // 协议观测：每帧最多一次完整快照
	if (auto* logger = KDXLogger::getInstance(); logger != nullptr && frame % 600 == 1)
		logger->debug("cell_map[wx]: 工具={} 选中摆放={} doc gen={} undo={} redo={}",
			static_cast<int>(currentTool), selected, session.lastGeneration(),
			session.undoDepth(), session.redoDepth());
}

}  // namespace Knodax
