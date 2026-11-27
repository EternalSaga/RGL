module;
#include <entt/entt.hpp>  // ProbeContext 持 registry 引用（main 各分区同款 GMF include）
#include <fmt/format.h>
#include <glm/glm.hpp>    // ProbeStep::pixel / pickCellAt 的 dvec3
/**
 * 入口模块 main 的**接口分区**（export module main:mesh_doc_probe;）——占位编辑器的
 * **临时探针脚本**（第 5/7/9/11/20 帧该做什么）与无头验收日志。
 *
 * ## 为什么从 main:mesh_doc 拆出来（职责边界，不是"那边有空位"）
 * main:mesh_doc 的职责 = 编辑器 doc 通道的**引擎侧接线**：装配期建绑定/发首版、帧首
 * takeDoc→apply→takeView。失效形态是"doc 发布/应用/回报告这条所有权链断掉"，且它必须
 * 长期存在。本分区的职责 = stub 期的**像素序列驱动**：`RGL_EDITOR_PROBE` 选哪段脚本、
 * 每帧把哪个像素翻译成 doc 改动、写哪行验收日志；wx 交互驱动上线后**保留为无头验收路径**。
 * 两者生命周期不同（长期接线 vs 临时脚手架），失效形态也不同（通道断 vs 探针脚本写错帧号）。
 * 触发点 = main:mesh_doc 加放置探针后实测 495/500 代码行，贴 500 红线。
 *
 * ## 依赖方向
 * 只 import game/rlgame 的编辑器模块 + camera（与渲染器同源的拾取换算），不 import 内核的
 * 注册/渲染分区；`main:mesh_doc` 显式 import 本分区拿到 `ProbeContext` / `driveProbe`。
 * `fillCameraSnapshot` 也放这里：它只服务占位视图快照（prepareStubDoc 与 pick 共用一份）。
 */
export module main:mesh_doc_probe;

import main;
import rlstd;
import ecs;                  // RenderExtent（拾取用的 viewport 尺寸，帧 ctx 里取）
import editor_channel;       // DocSnapshot / ViewSnapshot / EditorChannel
import mesh_doc;              // MeshDoc
import mesh_editor_session;  // MeshEditorSession / BrushMode（笔画 / undo / 推箱）
import mesh_grid_rules;      // GridDir / planPush / gridBlockName（推箱原因可归因）
import mesh_doc_pick;        // pickMeshDoc（本地拾取）
import mesh_doc_stroke;      // MeshDocStroke（一笔拖动的路径）
import camera;               // cameraView / composeProj / screenRay（与渲染器同源）
import rllogger;

namespace RGL {

/** 占位探针的脚本步（正式编辑器由 UI/脚本产生命令；这里只为无头验收出图）。 */
export enum class ProbeAction : uint8_t {
	SetHeight,
	Undo,
	Pick,
	StrokePress,
	StrokeMove,
	StrokeRelease,
	PlaceProp,  ///< 在某格直接放一枚道具（不经像素；推箱脚本用来布置箱子）
	PushProp,   ///< 把某格的道具沿 dir 推一格（规则拒绝 = 只记日志、不发布）
};

/** 一步占位编辑：第 frame 帧执行 action（cell/height 只在 SetHeight/PlaceProp/PushProp 时有意义；
 *  pixel 只在 Pick / 笔画三步时有意义，单位 = 渲染像素、左上原点；
 *  笔画的 height 只在 StrokePress 时有意义 = 笔刷高度；dir 只在 PushProp 时有意义）。 */
export struct ProbeStep {
	uint64_t frame = 0;      ///< 第几帧执行（从 1 起，= 帧首 poll 的调用序号）
	ProbeAction action = ProbeAction::SetHeight;
	uint32_t cell = 0;       ///< SetHeight / PlaceProp / PushProp 的格子
	uint32_t height = 0;     ///< SetHeight 的目标高度 / StrokePress 的笔刷高度
	GridDir dir = GridDir::East;  ///< PushProp 的推动方向
	glm::vec2 pixel{0.0f, 0.0f};  ///< Pick / 笔画的像素坐标（像素中心约定见 camera::screenRay）
};

/** 一段命名脚本（含执行进度与独立的 view 发布序号），由环境变量 `RGL_EDITOR_PROBE` 选。 */
export struct Probe {
	std::string_view name = "none";
	std::vector<ProbeStep> steps;
	size_t next = 0;
	uint64_t viewSeq = 1;  ///< view 的发布序号（与 doc 序号独立；选中每次发布 +1）
	uint32_t brushHeight = 0;  ///< 本笔的笔刷高度（StrokePress 时从 step.height 取）
	bool place = false;       ///< 本笔的笔刷工具 = 放置道具（true）/ 设高度（false）
	size_t placedProps = 0;   ///< 本笔真实放下的道具数（doc.props 逐批增量，松手日志点名）
};

/**
 * 简单探针（单步改动 / 拾取）：raise、raise-undo、pick-a、pick-b。
 * 返回 nullopt = 名字不属于这一组（由下一个分组继续认）。
 */
std::optional<Probe> simpleProbe(std::string_view name) {
	if (name == "raise")
		return Probe{.name = "raise", .steps = {{.frame = 5, .action = ProbeAction::SetHeight,
			.cell = 5, .height = 5}}};
	if (name == "raise-undo")
		return Probe{.name = "raise-undo", .steps = {
			{.frame = 5, .action = ProbeAction::SetHeight, .cell = 5, .height = 5},
			{.frame = 20, .action = ProbeAction::Undo}}};
	// 两个像素取自基线截图上的两根不同柱子（左前高柱 / 右后高柱）。
	if (name == "pick-a")
		return Probe{.name = "pick-a", .steps = {{.frame = 5, .action = ProbeAction::Pick,
			.pixel = {440.0f, 350.0f}}}};
	if (name == "pick-b")
		return Probe{.name = "pick-b", .steps = {{.frame = 5, .action = ProbeAction::Pick,
			.pixel = {985.0f, 250.0f}}}};
	return std::nullopt;
}

/** 笔画脚本：paint / place / place-click 及其 undo 变体。返回 nullopt = 不属于这一组。 */
std::optional<Probe> strokeProbe(std::string_view name) {
	// 拖动一笔：落笔 → 两次拖动（其中一次跨两格，逼出补线）→ 松手。
	const std::vector<ProbeStep> paintSteps{
		{.frame = 5, .action = ProbeAction::StrokePress, .height = 5, .pixel = {438.0f, 259.0f}},
		{.frame = 7, .action = ProbeAction::StrokeMove, .pixel = {915.0f, 358.0f}},
		{.frame = 9, .action = ProbeAction::StrokeMove, .pixel = {1161.0f, 259.0f}},
		{.frame = 11, .action = ProbeAction::StrokeRelease}};
	if (name == "paint")
		return Probe{.name = "paint", .steps = paintSteps};
	if (name == "paint-undo") {
		std::vector<ProbeStep> steps = paintSteps;
		steps.push_back({.frame = 20, .action = ProbeAction::Undo});
		return Probe{.name = "paint-undo", .steps = std::move(steps)};
	}
	if (name == "place")
		return Probe{.name = "place", .steps = paintSteps, .place = true};
	if (name == "place-undo") {
		std::vector<ProbeStep> steps = paintSteps;
		steps.push_back({.frame = 20, .action = ProbeAction::Undo});
		return Probe{.name = "place-undo", .steps = std::move(steps), .place = true};
	}
	// 单击 = 落笔 + 松手，中间不移动：专门钉住"落笔格必须当场应用"。
	const std::vector<ProbeStep> clickSteps{
		{.frame = 5, .action = ProbeAction::StrokePress, .height = 5, .pixel = {438.0f, 259.0f}},
		{.frame = 9, .action = ProbeAction::StrokeRelease}};
	if (name == "place-click")
		return Probe{.name = "place-click", .steps = clickSteps, .place = true};
	if (name == "place-click-undo") {
		std::vector<ProbeStep> steps = clickSteps;
		steps.push_back({.frame = 20, .action = ProbeAction::Undo});
		return Probe{.name = "place-click-undo", .steps = std::move(steps), .place = true};
	}
	return std::nullopt;
}

/** 推箱脚本：push / push-placed / push-undo / push-blocked。返回 nullopt = 不属于这一组。 */
std::optional<Probe> pushProbe(std::string_view name) {
	// cell 8/9/10 原本是 2/3/1 三层；把 8 与 10 抬到 3 ⟹ 三格同层。
	// 第 7 帧在 9 放箱子，第 8 帧往东推一格到 10——箱子目标格空、同层、正交。
	const std::vector<ProbeStep> pushSteps{
		{.frame = 5, .action = ProbeAction::SetHeight, .cell = 8, .height = 3},
		{.frame = 6, .action = ProbeAction::SetHeight, .cell = 10, .height = 3},
		{.frame = 7, .action = ProbeAction::PlaceProp, .cell = 9},
		{.frame = 8, .action = ProbeAction::PushProp, .cell = 9, .dir = GridDir::East}};
	if (name == "push")
		return Probe{.name = "push", .steps = pushSteps};
	if (name == "push-placed") {
		// 只做前 3 步（抬平 + 放箱子），不推：作为 push 的对照图，
		// 两张图之差应只落在箱子从 9 移到 10 这一处（不是整排柱子重画）。
		std::vector<ProbeStep> steps(pushSteps.begin(), pushSteps.begin() + 3);
		return Probe{.name = "push-placed", .steps = std::move(steps)};
	}
	if (name == "push-undo") {
		// 四次撤销按逆序退回：推箱、放置、抬 10、抬 8 ⟹ 应与基线逐字节相同。
		std::vector<ProbeStep> steps = pushSteps;
		for (uint64_t frame = 20; frame <= 23; ++frame)
			steps.push_back({.frame = frame, .action = ProbeAction::Undo});
		return Probe{.name = "push-undo", .steps = std::move(steps)};
	}
	if (name == "push-blocked") {
		// 9 和 10 各放一枚箱子：再推 9 往东 ⟹ 目标格已有箱子，规则拒绝（不连推）。
		std::vector<ProbeStep> steps{
			{.frame = 5, .action = ProbeAction::SetHeight, .cell = 8, .height = 3},
			{.frame = 6, .action = ProbeAction::SetHeight, .cell = 10, .height = 3},
			{.frame = 7, .action = ProbeAction::PlaceProp, .cell = 9},
			{.frame = 8, .action = ProbeAction::PlaceProp, .cell = 10},
			{.frame = 9, .action = ProbeAction::PushProp, .cell = 9, .dir = GridDir::East}};
		return Probe{.name = "push-blocked", .steps = std::move(steps)};
	}
	return std::nullopt;
}

/**
 * 读 `RGL_EDITOR_PROBE`：
 *   · 未设 / "none" → 不编辑（基线图，等价于手工改 Lua 重跑）；
 *   · "raise"        → 第 5 帧把 doc id=5 从 4 抬到 5（出「改过」的图）；
 *   · "raise-undo"   → 第 5 帧抬高、第 20 帧撤销（出「撤销回来」的图，应与基线逐像素同）；
 *   · "pick-a"/"pick-b" → 第 5 帧在固定像素上做**本地拾取**，把命中的 doc id 作为选中发布。
 *     两个像素落在画面上不同的柱子（左前 / 右后），用来证明选中随像素变、不是常量；
 *   · "paint"        → 第 5 帧在 (438,259) 落笔（doc id=12），第 7 帧拖到 (915,358)（id=6，
 *     中间补出 id=9），第 9 帧拖到 (1161,259)（id=3），第 11 帧松手：四格抬高到 5，
 *     **整笔只占一条撤销步**；
 *   · "paint-undo"   → 同上一笔，第 20 帧撤销一次（整笔退回，应与基线逐像素同）；
 *   · "place"        → 与 paint 同一组像素/帧号，但笔刷工具 = Place：四个格各放一枚道具，
 *     整笔仍是一条撤销步；"place-undo" 在第 20 帧撤销一次（应与基线逐字节同）；
 *   · "place-click"  → **只落笔 + 松手**（第 5 帧 (438,259)、第 9 帧松手，不移动）：
 *     只有落笔格 cell 12 被放一枚道具。这条是单击场景的阳性判据——没有它，"落笔格只住在
 *     `touched` 里、moveTo 不再带出来"的桥接 bug 会漏网（画面 0 枚球、日志却说 1 枚）；
 *     "place-click-undo" 在第 20 帧撤销一次（应与基线逐字节同）。
 *   · "push"          → 第 5/6 帧把 cell 8/10 抬到 3（与 9 同层）、第 7 帧在 9 放箱子、
 *     第 8 帧往东推到 10（规则：正交、同层、目标格空）；
 *     "push-placed" 只做前 3 步（不推）作为对照图，"push-undo" 第 20–23 帧连撤 4 次
 *     （应与基线逐字节同），"push-blocked" 在 9/10 各放一枚再推 9（目标格已占，拒绝）。
 *     三个像素由「格子顶面中心投影」反算并对拍过拾取（见 docs 里那一刀的读数）：
 *     屏幕上是一条近乎水平的拖动，映射到格子上是 (3,0)→(2,1)→(1,2)→(0,3) 的对角线——
 *     两帧之间跨两格，正好逼出"补线"这条行为。
 * 为什么用环境变量而不是配置键：这是**占位编辑器**的临时脚本，不属于 doc、也不属于场景配置；
 * 正式编辑器的命令来自 UI，届时整段删掉。未知值 = warn + 不编辑（不静默跑默认脚本）。
 * @return 按环境选出的脚本（无脚本 = 空 steps）
 */
export Probe probeFromEnv() {
	const char* raw = std::getenv("RGL_EDITOR_PROBE");
	if (raw == nullptr || *raw == '\0' || std::string_view{raw} == "none")
		return {};
	const std::string_view name{raw};
	if (std::optional<Probe> probe = simpleProbe(name))
		return std::move(*probe);
	if (std::optional<Probe> probe = strokeProbe(name))
		return std::move(*probe);
	if (std::optional<Probe> probe = pushProbe(name))
		return std::move(*probe);
	if (auto* logger = RLLogger::getInstance())
		logger->warn("editor: 未知的 RGL_EDITOR_PROBE='{}'（只认 none/raise/raise-undo/pick-a/pick-b/"
			"paint/paint-undo/place/place-undo/place-click/place-click-undo/push/push-placed/"
			"push-undo/push-blocked），按不编辑跑",
			std::string{name});
	return {};
}

/** Camera → ViewSnapshot::camera（编辑器视图状态的发布形态；数组逐元素写，C 数组不可赋值）。 */
export void fillCameraSnapshot(CameraSnapshot& out, const Camera& camera) {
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
 * 本地拾取 = 像素 → 射线（`camera::screenRay`）→ 最近的 doc 格子。
 *
 * 相机/投影与渲染器同源：`cameraView` + `composeProj` 就是渲染器那两个函数。spike 场景
 * 贴近原点，故 view 用绝对层（origin=0）；大坐标地图应像渲染器一样传减过 `RenderOrigin`
 * 的相对 view（`screenRay` 的起点仍是绝对层 double，方向不受平移影响）。
 */
export std::optional<MeshDocHit> pickCellAt(entt::registry& rg, const Camera& camera,
	const MeshDoc& doc, glm::vec2 pixel) {
	const auto& extent = rg.ctx().get<RenderExtent>();
	const glm::mat4 view = cameraView(camera, glm::dvec3{0.0});
	const glm::mat4 proj = composeProj(camera.fov,
		static_cast<float>(extent.width) / static_cast<float>(extent.height),
		camera.nearPlane, camera.farPlane);
	const std::optional<ScreenRay> ray = screenRay(camera.position, view, proj,
		{extent.width, extent.height}, pixel);
	if (!ray)
		return std::nullopt;
	return pickMeshDoc(doc, *ray);
}

/** 探针执行一步所需的全部引用（只在一次 `driveProbe` 调用内有效）。 */
export struct ProbeContext {
	Probe& probe;
	MeshEditorSession& session;
	MeshDocStroke& stroke;
	EditorChannel& channel;
	entt::registry& registry;
	const Camera& camera;
	uint64_t frame = 0;
};

/** 把一组格子写成简短列表（日志用；超过 8 格截断，避免一笔拖动刷出一屏 id）。 */
std::string formatCells(std::span<const uint32_t> cells) {
	constexpr size_t kMaxListed = 8;
	std::string out;
	for (size_t i = 0; i < cells.size() && i < kMaxListed; ++i) {
		if (i != 0)
			out += ", ";
		out += fmt::format("{}", cells[i]);
	}
	if (cells.size() > kMaxListed)
		out += fmt::format("…（共 {} 格）", cells.size());
	return out.empty() ? "<空>" : out;
}

/** 拾取 + 发布 view：命中 = 选中该格，未命中 = 显式清空（点空地就是取消选中）。 */
void publishPickedView(ProbeContext& ctx, glm::vec2 pixel) {
	ViewSnapshot snapshot;
	const uint64_t viewGeneration = ++ctx.probe.viewSeq;
	snapshot.generation = viewGeneration;
	snapshot.docGeneration = ctx.session.lastGeneration();
	fillCameraSnapshot(snapshot.camera, ctx.camera);
	const std::optional<MeshDocHit> hit =
		pickCellAt(ctx.registry, ctx.camera, ctx.session.doc(), pixel);
	if (hit)
		snapshot.selection = {hit->cell};
	ctx.channel.publishView(std::move(snapshot));
	if (auto* logger = RLLogger::getInstance()) {
		if (hit)
			logger->info("editor[{}]: 第 {} 帧 pick 像素 ({}, {}) → doc id={}（t={:.3f} m，view gen {}）",
				ctx.probe.name, ctx.frame, pixel.x, pixel.y, hit->cell, hit->t, viewGeneration);
		else
			logger->info("editor[{}]: 第 {} 帧 pick 像素 ({}, {}) → 未命中（清空选中，view gen {}）",
				ctx.probe.name, ctx.frame, pixel.x, pixel.y, viewGeneration);
	}
}

/** 执行一步 doc 变更（setHeight / undo）并发布；无效果 = warn + 不发布。
 *  @return 是否真的产出了一版快照 */
bool publishDocMutation(ProbeContext& ctx, const ProbeStep& step) {
	std::optional<DocSnapshot> snapshot;
	if (step.action == ProbeAction::SetHeight)
		snapshot = ctx.session.setHeight(step.cell, step.height);
	else
		snapshot = ctx.session.undo();
	auto* logger = RLLogger::getInstance();
	if (!snapshot) {
		if (logger)
			logger->warn("editor[{}]: 第 {} 帧 {} 无效果（越界/无变化/栈空），未发布",
				ctx.probe.name, ctx.frame,
				step.action == ProbeAction::SetHeight ? "setHeight" : "undo");
		return false;
	}
	const uint64_t dropped = ctx.channel.publishDoc(std::move(*snapshot));
	if (logger == nullptr)
		return true;
	if (step.action == ProbeAction::SetHeight)
		logger->info("editor[{}]: 第 {} 帧 setHeight cell={} → {}（gen {}，undo {} / redo {}）{}",
			ctx.probe.name, ctx.frame, step.cell, step.height, ctx.session.lastGeneration(),
			ctx.session.undoDepth(), ctx.session.redoDepth(),
			dropped == 0 ? "" : "；引擎未取走的上一版被覆盖（允许）");
	else
		logger->info("editor[{}]: 第 {} 帧 undo → gen {}（undo {} / redo {}）{}",
			ctx.probe.name, ctx.frame, ctx.session.lastGeneration(), ctx.session.undoDepth(),
			ctx.session.redoDepth(),
			dropped == 0 ? "" : "；引擎未取走的上一版被覆盖（允许）");
	return true;
}

/**
 * 落笔格**当场应用**并发布。`MeshDocStroke::moveTo` 每次开头都 `fresh.clear()`，落笔格只住在
 * `touched` 里、永远不会出现在任何一批 `strokeTo` 中；桥接层不补这一步就会「单击无效 + 拖动漏
 * 起点」。道具计数取 `doc.props` 的真实增量，不按路径格数累加（占用格可能没真的放下）。
 * @return 是否真的产出了一版快照（落笔格无变化 = false，不发布、不计数）
 */
bool applyPressedCell(ProbeContext& ctx, uint32_t cell, glm::vec2 pixel) {
	const size_t propsBefore = ctx.session.doc().props.size();
	const BrushMode mode = ctx.probe.place ? BrushMode::Place : BrushMode::Set;
	const std::optional<DocSnapshot> snapshot = ctx.session.strokeTo(
		std::span<const uint32_t>{&cell, 1}, mode, ctx.probe.brushHeight);
	if (!snapshot)
		return false;
	const uint64_t dropped = ctx.channel.publishDoc(std::move(*snapshot));
	if (mode == BrushMode::Place)
		ctx.probe.placedProps += ctx.session.doc().props.size() - propsBefore;
	if (auto* logger = RLLogger::getInstance()) {
		const std::string brush = ctx.probe.place
			? "Place（放置道具）" : fmt::format("Set（高度 {}）", ctx.probe.brushHeight);
		logger->info("editor[{}]: 第 {} 帧落笔像素 ({}, {}) → doc id={}，笔刷工具 {}，落笔格已应用"
			"（gen {}，累计碰 {} 格）{}",
			ctx.probe.name, ctx.frame, pixel.x, pixel.y, cell, brush,
			ctx.session.lastGeneration(), ctx.stroke.cells().size(),
			dropped == 0 ? "" : "；引擎未取走的上一版被覆盖（允许）");
	}
	return true;
}

/** 笔画落笔：像素 → 格子；未命中 = warn 且不起笔（点在空处不是"从空格起笔"）。
 *  起笔后**当场**把落笔格应用掉（见 `applyPressedCell`），单击也是一格编辑；随后 move/松手
 *  只负责其余格与整笔入栈。 */
bool strokePress(ProbeContext& ctx, const ProbeStep& step) {
	auto* logger = RLLogger::getInstance();
	const std::optional<MeshDocHit> hit =
		pickCellAt(ctx.registry, ctx.camera, ctx.session.doc(), step.pixel);
	if (!hit) {
		if (logger)
			logger->warn("editor[{}]: 第 {} 帧落笔像素 ({}, {}) 未命中任何格子，笔画未开始",
				ctx.probe.name, ctx.frame, step.pixel.x, step.pixel.y);
		return false;
	}
	ctx.probe.brushHeight = step.height;
	if (!ctx.stroke.press(hit->cell)) {
		if (logger)
			logger->warn("editor[{}]: 第 {} 帧落笔时上一笔还没松手（漏了 StrokeRelease），忽略本次落笔",
				ctx.probe.name, ctx.frame);
		return false;
	}
	ctx.session.beginStroke();
	ctx.probe.placedProps = 0;  // 一笔用具名脚本跑；显式归零，避免同脚本两笔时累加
	if (!applyPressedCell(ctx, static_cast<uint32_t>(hit->cell), step.pixel) && logger)
		logger->info("editor[{}]: 第 {} 帧落笔像素 ({}, {}) → doc id={}：落笔格无变化（不发布）",
			ctx.probe.name, ctx.frame, step.pixel.x, step.pixel.y, hit->cell);
	return true;
}

/** 发布后那一行日志（place/paint 两用）；抽出以压 strokeMove 的认知复杂度。
 *  @param placed 本批 doc.props 的真实增量（占用格没放下时不算） */
void logStrokeMovePublished(const ProbeContext& ctx, uint64_t cell,
	std::span<const uint32_t> fresh, uint64_t dropped, size_t placed) {
	auto* logger = RLLogger::getInstance();
	if (logger == nullptr)
		return;
	const std::string action = ctx.probe.place
		? fmt::format("放置道具（新增 {} 格）", placed)
		: fmt::format("设为 {}", ctx.probe.brushHeight);
	logger->info("editor[{}]: 第 {} 帧拖到 doc id={} → 新增格 [{}] {}（gen {}，累计碰 {} 格）{}",
		ctx.probe.name, ctx.frame, cell, formatCells(fresh), action,
		ctx.session.lastGeneration(), ctx.stroke.cells().size(),
		dropped == 0 ? "" : "；引擎未取走的上一版被覆盖（允许）");
}

/** 笔画拖动：像素 → 格子 → 补线 → 会话改 doc 并发布一版；同格/全是已碰过的格 = 不发布。 */
bool strokeMove(ProbeContext& ctx, const ProbeStep& step) {
	auto* logger = RLLogger::getInstance();
	if (!ctx.stroke.active()) {
		if (logger)
			logger->warn("editor[{}]: 第 {} 帧拖动像素 ({}, {}) 时没有落笔，忽略",
				ctx.probe.name, ctx.frame, step.pixel.x, step.pixel.y);
		return false;
	}
	const std::optional<MeshDocHit> hit =
		pickCellAt(ctx.registry, ctx.camera, ctx.session.doc(), step.pixel);
	if (!hit) {
		ctx.stroke.miss();
		if (logger)
			logger->info("editor[{}]: 第 {} 帧拖到 ({}, {}) 未命中格子 → 路径断开（已碰过的格保留）",
				ctx.probe.name, ctx.frame, step.pixel.x, step.pixel.y);
		return false;
	}
	const std::span<const uint32_t> fresh = ctx.stroke.moveTo(hit->cell);
	if (fresh.empty()) {
		if (logger)
			logger->info("editor[{}]: 第 {} 帧拖到 doc id={}：本段没有新格（同格 / 全是已碰过的格）",
				ctx.probe.name, ctx.frame, hit->cell);
		return false;
	}
	const size_t propsBefore = ctx.session.doc().props.size();
	const BrushMode mode = ctx.probe.place ? BrushMode::Place : BrushMode::Set;
	const std::optional<DocSnapshot> snapshot =
		ctx.session.strokeTo(fresh, mode, ctx.probe.brushHeight);
	if (!snapshot) {
		if (logger)
			logger->warn("editor[{}]: 第 {} 帧拖到 doc id={}：会话拒绝（未开始笔画）",
				ctx.probe.name, ctx.frame, hit->cell);
		return false;
	}
	const uint64_t dropped = ctx.channel.publishDoc(std::move(*snapshot));
	const size_t placed = ctx.session.doc().props.size() - propsBefore;
	if (mode == BrushMode::Place)
		ctx.probe.placedProps += placed;
	logStrokeMovePublished(ctx, hit->cell, fresh, dropped, placed);
	return true;
}

/** 松手：整笔压成一条撤销步（不发布——最后一次 strokeTo 已经把内容发出去了）。 */
bool strokeRelease(ProbeContext& ctx) {
	auto* logger = RLLogger::getInstance();
	if (!ctx.stroke.active()) {
		if (logger)
			logger->warn("editor[{}]: 第 {} 帧松手时没有进行中的笔画，忽略",
				ctx.probe.name, ctx.frame);
		return false;
	}
	const size_t touched = ctx.stroke.release();
	const bool committed = ctx.session.endStroke();
	if (logger) {
		const std::string summary = ctx.probe.place
			? fmt::format("这一笔放了 {} 个道具", ctx.probe.placedProps)
			: fmt::format("本笔碰 {} 格", touched);
		logger->info("editor[{}]: 第 {} 帧松手：{}，{}（undo {} / redo {}）",
			ctx.probe.name, ctx.frame, summary,
			committed ? "已压成 1 条撤销步" : "无实际改动（不记命令）",
			ctx.session.undoDepth(), ctx.session.redoDepth());
	}
	return committed;
}

/**
 * 直接在某格放一枚道具（不经像素）：推箱脚本要先布置箱子，而像素→格子那一段已经由
 * place-click 单独钉过。走的是同一条 `beginStroke → strokeTo → endStroke` 路径，
 * 所以它同样是一条可撤销命令、同样领一个发布序号。
 * @return 是否真的产出了一版快照（格越界 / 已占用 = false）
 */
bool placePropAt(ProbeContext& ctx, uint32_t cell) {
	auto* logger = RLLogger::getInstance();
	if (cell >= ctx.session.doc().heights.size()) {
		if (logger)
			logger->warn("editor[{}]: 第 {} 帧直接放置 cell={} 越界，忽略", ctx.probe.name,
				ctx.frame, cell);
		return false;
	}
	ctx.session.beginStroke();
	const std::optional<DocSnapshot> snapshot = ctx.session.strokeTo(
		std::span<const uint32_t>{&cell, 1}, BrushMode::Place, 0);
	const bool committed = ctx.session.endStroke();
	if (!snapshot) {
		if (logger)
			logger->info("editor[{}]: 第 {} 帧直接放置 cell={}：该格已有道具（无变化，不发布）",
				ctx.probe.name, ctx.frame, cell);
		return false;
	}
	const uint64_t dropped = ctx.channel.publishDoc(std::move(*snapshot));
	if (logger)
		logger->info("editor[{}]: 第 {} 帧直接放置道具 cell={}（gen {}，{}，undo {} / redo {}）{}",
			ctx.probe.name, ctx.frame, cell, ctx.session.lastGeneration(),
			committed ? "已压成 1 条撤销步" : "未入栈", ctx.session.undoDepth(),
			ctx.session.redoDepth(), dropped == 0 ? "" : "；引擎未取走的上一版被覆盖（允许）");
	return true;
}

/**
 * 推箱一步：先问 `planPush`（规则唯一来源）为什么能/不能推，再由会话改 doc 并发布。
 * 规则拒绝 = 只打日志、不改 doc、不发布；这样"推不动"和"忘了发布"在日志里分得开。
 * @return 是否真的产出了一版快照
 */
bool pushPropStep(ProbeContext& ctx, const ProbeStep& step) {
	auto* logger = RLLogger::getInstance();
	const std::expected<GridPush, GridBlock> plan =
		planPush(ctx.session.doc(), step.cell, step.dir);
	if (!plan) {
		if (logger)
			logger->warn("editor[{}]: 第 {} 帧推箱 cell={} 被规则拒绝：{}（不改 doc、不发布）",
				ctx.probe.name, ctx.frame, step.cell, gridBlockName(plan.error()));
		return false;
	}
	const std::optional<DocSnapshot> snapshot = ctx.session.pushProp(step.cell, step.dir);
	if (!snapshot) {
		if (logger)
			logger->warn("editor[{}]: 第 {} 帧推箱 cell={} 计划通过但会话拒绝，未发布",
				ctx.probe.name, ctx.frame, step.cell);
		return false;
	}
	const uint64_t dropped = ctx.channel.publishDoc(std::move(*snapshot));
	if (logger)
		logger->info("editor[{}]: 第 {} 帧推箱 cell={} → {}（gen {}，undo {} / redo {}）{}",
			ctx.probe.name, ctx.frame, plan->from, plan->to, ctx.session.lastGeneration(),
			ctx.session.undoDepth(), ctx.session.redoDepth(),
			dropped == 0 ? "" : "；引擎未取走的上一版被覆盖（允许）");
	return true;
}

/**
 * 执行一步：Pick 发 view；SetHeight/Undo/笔画/放道具/推箱发 doc。日志收在各分支里，
 * `driveProbe` 只负责调度。
 * @return 本步是否真的产出了一次发布（或落笔成功）
 */
bool runProbeStep(ProbeContext& ctx, const ProbeStep& step) {
	switch (step.action) {
		case ProbeAction::Pick:
			publishPickedView(ctx, step.pixel);
			return true;
		case ProbeAction::StrokePress:
			return strokePress(ctx, step);
		case ProbeAction::StrokeMove:
			return strokeMove(ctx, step);
		case ProbeAction::StrokeRelease:
			return strokeRelease(ctx);
		case ProbeAction::PlaceProp:
			return placePropAt(ctx, step.cell);
		case ProbeAction::PushProp:
			return pushPropStep(ctx, step);
		case ProbeAction::SetHeight:
		case ProbeAction::Undo:
			return publishDocMutation(ctx, step);
	}
	return false;  // 穷尽枚举（不写 default：新增动作必须在这里补分支，否则编不过）
}

/**
 * 占位探针：按帧号执行脚本步（每次 mutate 成功就发布一版新序号的快照）。
 * 正式编辑器由 UI 产生命令（`main:mesh_doc_ui`）；本函数保留的理由是**无头验收**：
 * 不点鼠标也能把「落笔 → 拖动 → 松手 → 一次撤销全退回」「像素 → 拾取 → 选中」跑成可看的读数。
 * @param ctx 一次 drain 内的探针上下文（含脚本进度）
 * @param frame 当前帧号（从 1 起）
 */
export void driveProbe(ProbeContext& ctx, uint64_t frame) {
	ctx.frame = frame;
	while (ctx.probe.next < ctx.probe.steps.size()
		&& ctx.probe.steps[ctx.probe.next].frame <= frame) {
		const ProbeStep step = ctx.probe.steps[ctx.probe.next++];
		(void)runProbeStep(ctx, step);
	}
}

}  // namespace RGL
