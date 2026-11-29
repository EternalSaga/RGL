module;
#include <entt/entt.hpp>  // entt 非模块化（main 各分区同款 GMF include）
#include <fmt/format.h>
#include <glm/glm.hpp>   // 占位拾取探针的像素坐标（ProbeStep::pixel）
/**
 * 入口模块 main 的分区实现单元（module main:mesh_doc;）——**编辑器 doc 通道的引擎侧接线**。
 *
 * ## 为什么从 main:wiring 拆出来（职责边界，不是"那边没余量"）
 * main:wiring 的职责 = 「诊断/文件热重载挂点装配」：读 configs/ 下的文件监视链，失效形态
 * 是"改了文件没人回调"。本单元消费 `EditorChannel` 的槽（编辑器线程写、引擎线程取），
 * 失效形态是"doc 发布/应用/回报告这条所有权链断掉"，与文件监视不同轴。触发点 =
 * main:wiring 加本逻辑后 483 行贴 500，且两函数认知 17/19 > 15。
 *
 * ## 为什么探针另住一个分区（职责边界，不是"这边有空位"）
 * 本分区只做**长期存在**的 doc 通道接线（装配期建绑定/发首版、帧首 takeDoc→apply→takeView）。
 * `RGL_EDITOR_PROBE` 的像素序列脚本是 stub 期的**临时脚手架**，wx 编辑器上线后保留为**无头验收路径**（与交互驱动互斥）；
 * 它住在 `main:mesh_doc_probe`（接口分区），失效形态是"探针帧号写错"，与本分区的"通道断掉"
 * 完全不同轴。触发点 = 加放置探针后本文件实测 495/500 代码行，贴 500 红线。
 *
 * ## 边界：内核只长出通用能力，不长编辑器语义
 * 本单元消费 game/rlgame 的编辑器模块；`SceneEntityDesc`、实体注册路一行没动，也没有
 * 给内核加 authoring id / SelectedObject 之外的新组件。16 格身份由 game 侧
 * `buildMeshDocRuntime` 从 `MeshRef.asset` 分组 + `objectSlot` 升序一次性建好，绑定在本
 * 闭包里持有。
 * 选中这条链同理：内核只有通用的「按 objectSlot 集合高亮」（render_list/FrameDrawList/
 * 执行器），"编辑器选中了哪个 doc 格子"留在本单元：doc id → 绑定实体 → 写 SelectedObject。
 * 拖动笔画也一样：路径（补线/去重/断笔）在 game 的 `mesh_doc_stroke`，命令栈与发布序号在
 * `mesh_editor_session`；本单元只做「像素 → 格子 → 会话 → 发布」这条接线。
 *
 * ## 调用序
 * `wireHotReload` **末尾**调本单元（在所有文件热重载之后）：doc 通道不是文件热重载，
 * 门关也必须接线，否则画面退回 scene.lua 写死。门开时排在文件热重载之后（链尾），
 * 门关时自己 emplace 一份——两条路径都只有一条 poll 链。
 */
module main:mesh_doc;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式；wireCellMapDrain 的声明也从这里来
// 不 import :cell_map：该接口分区会带进 main::configDir，与本文件匿名 namespace 的
// configDir() 同名冲突；wireCellMapDrain 已在 main.cppm 导出，import main 足够。
import :mesh_doc_probe;  // 占位探针脚本（无头验收路径；与 wx 交互驱动互斥，保留）
import :mesh_doc_ui;     // wx 外壳的交互驱动（工具/笔画/拾取/推箱/撤销）
import rlstd;
import ecs;               // appendConfigReloadHook（帧边界组合挂点）
import editor_channel;    // game：EditorChannel / DocSnapshot / ApplyReport
import editor_ui_link;    // game：wx 外壳命令/状态面（本单元只在 ctx 里有它时启用交互驱动）
import mesh_doc;          // game：parseMeshDoc（doc 格式的唯一裁决）
import mesh_doc_apply;    // game：buildMeshDocRuntime / applyMeshDoc / objectSlotForDocId
import mesh_editor_session;  // game：doc 权威副本 + 命令栈（setHeight/笔画/undo/redo）
import mesh_doc_stroke;   // game：一笔拖动的路径（补线 + 去重 + 拖出网格断笔）
import camera;            // 相机姿态 + cameraView / composeProj / screenRay（与渲染器同源）
import camera_config;     // loadCameraConfig（占位编辑器的初始相机 = 同一份 camera.lua）
import lua_config;        // parseLuaConfig（payload = Lua 源码文本）
import scene_context;     // SelectedObject（内核 ctx；选中身份的唯一落点）
import rllogger;

namespace RGL {

namespace {

constexpr std::string_view kMeshDocPath = "data/mesh_doc.lua";

/** 占位发布者的数据面：读 CWD 相对 data/mesh_doc.lua 的源码文本；读不到 = warn + nullopt。 */
std::optional<std::string> readStubDocSource() {
	std::ifstream in(std::string{kMeshDocPath}, std::ios::binary);
	if (!in) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("mesh_doc: 占位发布者读不到 {}（画面保持 scene.lua 注册态）", kMeshDocPath);
		return std::nullopt;
	}
	return std::string(std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{});
}

/** 配置目录（与引擎同一口径：`RGL_CONFIG_DIR` 优先，否则 CWD 的 `configs/`）。 */
std::string configDir() {
	if (const char* env = std::getenv("RGL_CONFIG_DIR"); env != nullptr && *env != '\0')
		return env;
	return "configs";
}

/**
 * 编辑器接线开关 = **配置目录里有 `editor.lua`**（`qa/configs/mesh_grid` 有；出厂 `configs/`
 * 没有）。为什么用文件存在性而不是配置键：给内核解析器加一个编辑器专用键就是污染，而这里
 * 只需要一个「这个场景由编辑器驱动」的声明。文件内容本刀不解析（正式编辑器上线后放相机/
 * 视口/探针等编辑器自己的配置）。
 * 🔴 这条门是**必需**的：没有它，出厂场景（上千个各不相同的 asset）也会跑一遍 doc 绑定，
 * 必然认不出 16 格，在每次 smoke/门禁日志里刷一条巨长的警告。
 */
bool editorEnabled() {
	std::ifstream marker(configDir() + "/editor.lua");
	return static_cast<bool>(marker);
}

/**
 * 新编辑器（CellMap）的 doc 是否在配置目录里。helper 住在匿名 namespace 内，
 * 使本文件的 configDir() 在此处遮蔽 main 接口导出的同名函数；RGL 作用域直接调用会有歧义。
 */
bool hasCellMapDoc() {
	std::ifstream marker(configDir() + "/data/cell_map.lua");
	return static_cast<bool>(marker);
}

/** 占位发布者选中的格子（row1,col1 = 高度 4，机位可见）：用来验证「编辑器选 doc id
 *  → 引擎按 objectSlot 高亮」这条链，正式编辑器随点击改这个 id。 */
constexpr uint64_t kStubSelectedDocId = 5;

/**
 * 占位编辑器：doc 权威副本 + 命令栈 + 第一版快照。正式发布者 = wx 编辑器线程。
 * 绑定认不出来 = 点名实际 asset 分布并放弃接线（绝不退回改内核）。
 */
struct StubEditor {
	MeshDocRuntime runtime;
	MeshEditorSession session;
	MeshDocStroke stroke;  ///< 一笔拖动的路径（宽度取自 doc；正式编辑器同样持有这份状态）
	Camera camera;  ///< 占位编辑器自己的相机（初始值来自同一份 camera.lua；之后归编辑器）
};

/** 读 + 严格解析首版 doc；任何一步失败 = warn 并返回 nullopt（不发布半份 doc）。 */
std::optional<MeshDoc> loadInitialDoc() {
	const std::optional<std::string> source = readStubDocSource();
	if (!source)
		return std::nullopt;
	auto loaded = parseLuaConfig(*source, kMeshDocPath);
	if (!loaded) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("mesh_doc: {} 解析失败（不发布）: {}", kMeshDocPath, loaded.error());
		return std::nullopt;
	}
	auto doc = parseMeshDoc(*loaded);
	if (!doc) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("mesh_doc: {} 不是合法 doc（不发布）: {}", kMeshDocPath,
				doc.error().message);
		return std::nullopt;
	}
	return std::move(*doc);
}

/** 占位编辑器的相机：读**同一份** camera.lua（编辑器视图状态归编辑器自己，不从渲染内核的
 *  ctx 借；正式外壳用自己的相机状态替换这里）。解析失败 = warn + 默认相机（拾取会偏移）。 */
Camera loadEditorCamera() {
	auto config = loadCameraConfig(configDir() + "/camera.lua");
	if (config.has_value())
		return config->camera;
	if (auto* logger = RLLogger::getInstance())
		logger->warn("editor: camera.lua 解析失败，用默认相机（拾取会偏移）: {}",
			config.error().message);
	return Camera{};
}

/** 装配期一次性：校验 doc → 建 16 格绑定 → 建会话 → 发布第一版 + 占位视图。 */
std::optional<StubEditor> prepareStubDoc(entt::registry& registry, EditorChannel& channel) {
	auto doc = loadInitialDoc();
	if (!doc)
		return std::nullopt;
	auto runtime = buildMeshDocRuntime(registry, *doc);
	if (!runtime) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("mesh_doc: 16 格绑定失败（不发布）: {}", runtime.error());
		return std::nullopt;
	}
	auto session = MeshEditorSession::create(std::move(*doc));
	if (!session) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("mesh_doc: 建编辑会话失败（不发布）: {}", session.error());
		return std::nullopt;
	}
	channel.publishDoc(session->initialSnapshot());
	const Camera camera = loadEditorCamera();
	const uint32_t docWidth = session->doc().width;
	// 占位视图（正式发布者 = 编辑器线程，随点击/相机变化发新序号）：选中一格 +
	// 它所依据的 doc 序号。引擎只在 docGeneration <= 已应用 doc 序号时才采用。
	ViewSnapshot view;
	view.generation = 1;
	view.docGeneration = 1;
	view.selection = {kStubSelectedDocId};
	fillCameraSnapshot(view.camera, camera);
	channel.publishView(std::move(view));
	if (auto* logger = RLLogger::getInstance())
		logger->info("mesh_doc: 绑定 asset={}（{}），doc {}×{} 已发布（gen {}），view 选中 doc id={}",
			runtime->asset, runtime->distribution, session->doc().width, session->doc().height,
			session->lastGeneration(), kStubSelectedDocId);
	return StubEditor{.runtime = std::move(*runtime), .session = std::move(*session),
		.stroke = MeshDocStroke{docWidth}, .camera = camera};
}

/**
 * 一份 take 到的 doc payload → ApplyReport（纯数据变换，不碰通道槽 / registry ctx）。
 * generation 在入口回填，apply 只认内容、不认消息 id。
 */
ApplyReport applyDocPayload(entt::registry& registry, const DocSnapshot& snapshot,
	const MeshDocRuntime& runtime) {
	ApplyReport report;
	report.generation = snapshot.generation;
	auto loaded = parseLuaConfig(snapshot.payload, "mesh_doc");
	if (!loaded) {
		report.reason = fmt::format("doc payload 不是合法 Lua: {}", loaded.error());
		return report;
	}
	auto doc = parseMeshDoc(*loaded);
	if (!doc) {
		report.reason = doc.error().message;
		return report;
	}
	return applyMeshDoc(registry, *doc, runtime);
}

/**
 * 视图快照的选中集 → SelectedObject ctx：编辑器说「选中 doc id」，引擎把它换算成
 * objectSlot（`objectSlotForDocId`）再交给 render_list 展开成高亮槽集合。
 *
 * v1 单选：只取 selection.front()（通道的选中集是有序 vector，多选高亮留给后续刀）。
 * 空选中 = 明确取消（写 null），不会把上一次的选中留在画面上。
 * 选中无变化时不重写 ctx（避免每帧无意义写入，也留出 QA 点选在两次发布之间生效的窗口）。
 */
void applyViewSelection(entt::registry& rg, const ViewSnapshot& view,
	const MeshDocRuntime& runtime) {
	if (!rg.ctx().contains<SelectedObject>())
		rg.ctx().insert_or_assign<SelectedObject>(SelectedObject{});
	auto& sel = rg.ctx().get<SelectedObject>();
	if (view.selection.empty()) {
		if (sel.entity != static_cast<entt::entity>(entt::null)) {
			sel = SelectedObject{};
			if (auto* logger = RLLogger::getInstance())
				logger->info("mesh_doc: view 清空选中（doc 侧 selection 为空）");
		}
		return;
	}
	const uint64_t id = view.selection.front();
	auto slot = objectSlotForDocId(rg, runtime, id);
	if (!slot) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("mesh_doc: view 选中失败 —— {}", slot.error());
		return;
	}
	if (sel.objectSlot == *slot && sel.entity != static_cast<entt::entity>(entt::null))
		return;
	sel.objectSlot = *slot;
	sel.entity = runtime.cells[static_cast<size_t>(id)];
	if (auto* logger = RLLogger::getInstance())
		logger->info("mesh_doc: view 选中 doc id={} → objectSlot={}（entity {}）",
			id, *slot, static_cast<uint32_t>(sel.entity));
}

/**
 * 应用一版 doc 并把事实回给编辑器；**成功才推进** lastAppliedDocGen（view 适用性据此裁决，
 * 应用失败时一份依据它的 view 不该生效）。日志与判定收在这里，帧闭包只剩调度。
 */
void applyDocSnapshot(entt::registry& registry, const DocSnapshot& snapshot,
	const MeshDocRuntime& runtime, EditorChannel& channel, uint64_t& lastAppliedDocGen,
	EditorUiLink* ui) {
	ApplyReport report = applyDocPayload(registry, snapshot, runtime);
	report.generation = snapshot.generation;
	channel.publishApplyReport(report);
	if (report.ok)
		lastAppliedDocGen = snapshot.generation;
	else if (ui != nullptr) {
		++ui->applyFailures;
		ui->setStatus(fmt::format("ApplyReport 失败 generation={}: {}",
			report.generation, report.reason));
	}
	auto* logger = RLLogger::getInstance();
	if (logger == nullptr)
		return;
	if (report.ok)
		logger->info("mesh_doc: ApplyReport generation={} ok=true（{}）",
			report.generation, report.reason.empty() ? "doc 已落到 primitive transform" : report.reason);
	else
		logger->warn("mesh_doc: ApplyReport generation={} ok=false failedDocId='{}' reason='{}'",
			report.generation, report.failedDocId, report.reason);
}

/** 帧首 drain 闭包：交互驱动/探针 → takeDoc → applyDocSnapshot；再按 doc 序号裁决 takeView
 *  的适用性（view.docGeneration <= 已应用的 doc 序号才生效，晚到的 view 留下帧用）。
 *
 *  两种驱动**互斥**：wx 外壳在 ctx 里放了 EditorUiLink ⟹ 用交互驱动（面板命令 + 鼠标）；
 *  否则跑 RGL_EDITOR_PROBE 的无头探针脚本（现有验收路径逐位不变）。 */
std::function<void()> makeMeshDocDrain(entt::registry& registry,
	std::shared_ptr<EditorChannel> channel, StubEditor editor) {
	auto session = std::make_shared<MeshEditorSession>(std::move(editor.session));
	auto runtime = std::make_shared<MeshDocRuntime>(std::move(editor.runtime));
	auto stroke = std::make_shared<MeshDocStroke>(std::move(editor.stroke));
	auto camera = std::make_shared<Camera>(std::move(editor.camera));
	auto probe = std::make_shared<Probe>(probeFromEnv());
	auto frame = std::make_shared<uint64_t>(0);
	auto lastAppliedDocGen = std::make_shared<uint64_t>(0);
	auto pendingView = std::make_shared<std::optional<ViewSnapshot>>();
	EditorUiLink* ui = nullptr;
	if (auto* slot = registry.ctx().find<std::shared_ptr<EditorUiLink>>(); slot && *slot)
		ui = slot->get();
	// 初始选中沿用占位首版 view 的那一格（面板与视口高亮从第一帧就一致）。
	auto driver = ui ? std::make_shared<MeshDocUiDriver>(registry, *channel, *ui, *session,
		*stroke, static_cast<int64_t>(kStubSelectedDocId)) : nullptr;
	if (auto* logger = RLLogger::getInstance()) {
		if (driver)
			logger->info("editor: wx 交互驱动已接上（工具/笔画/拾取/推箱/撤销；探针脚本停用）");
		else
			logger->info("editor: 占位脚本 = {}（{} 步），相机 ({:.2f}, {:.2f}, {:.2f})",
				probe->name, probe->steps.size(), camera->position.x, camera->position.y,
				camera->position.z);
	}
	return [&registry, channel = std::move(channel), session, runtime, stroke, camera, probe,
		frame, lastAppliedDocGen, pendingView, driver, ui] {
		++*frame;
		if (driver) {
			driver->tick(*frame);
		} else {
			ProbeContext ctx{.probe = *probe, .session = *session, .stroke = *stroke,
				.channel = *channel, .registry = registry, .camera = *camera, .frame = *frame};
			driveProbe(ctx, *frame);
		}
		if (const std::optional<DocSnapshot> snapshot = channel->takeDoc())
			applyDocSnapshot(registry, *snapshot, *runtime, *channel, *lastAppliedDocGen, ui);
		if (auto view = channel->takeView())
			*pendingView = std::move(*view);
		if (*pendingView && (*pendingView)->docGeneration <= *lastAppliedDocGen) {
			applyViewSelection(registry, **pendingView, *runtime);
			pendingView->reset();
		}
	};
}

}  // namespace

/**
 * wireMeshDocDrain 定义（契约见 main.cppm 同名声明）。建通道 → 占位会话/绑定/首版 →
 * 经 `appendConfigReloadHook` 追加进组合链（无 hook 则 emplace）。闭包捕获 registry 引用
 * （与 hook 同生命周期）+ 会话/绑定（只在装配期建一次，本刀不做动态增删）。
 */
void wireMeshDocDrain(entt::registry& registry) {
	if (!editorEnabled()) {
		if (auto* logger = RLLogger::getInstance())
			logger->debug("editor: 未启用（配置目录无 editor.lua，画面走 scene.lua 注册态）");
		return;
	}
	// 新编辑器：配置目录里有 data/cell_map.lua ⟹ 走 CellMap 投影；否则旧 mesh_doc 路径原样。
	if (hasCellMapDoc()) {
		wireCellMapDrain(registry);
		return;
	}
	auto channel = std::make_shared<EditorChannel>();
	registry.ctx().emplace<std::shared_ptr<EditorChannel>>(channel);
	std::optional<StubEditor> editor = prepareStubDoc(registry, *channel);
	if (!editor)
		return;  // 无 doc / 认不出网格：画面保持注册态，通道仍在 ctx 供后续编辑器接手
	std::function<void()> drain = makeMeshDocDrain(registry, channel, std::move(*editor));
	appendConfigReloadHook(registry, std::move(drain));
}

}  // namespace RGL
