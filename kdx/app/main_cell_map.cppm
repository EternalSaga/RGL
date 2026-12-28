module;
#include <entt/entt.hpp>  // entt 非模块化（main 各分区同款 GMF include）
#include <fmt/format.h>
#include <filesystem>     // data/scripts 下 .lua 列表（面板下拉）
#include <glm/glm.hpp>    // 场景实体原始矩阵分解（面板列表）
#include <glm/gtc/constants.hpp>  // glm::pi（朝向反算）
/**
 * 入口模块 main 的分区接口单元（export module main:cell_map;）——**CellMap 编辑器的
 * 唯一引擎侧接线**；旧 4×4 编辑器已随 P2b-2c 删除。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * 本分区消费 `CellMap` 的 RLE 四列 + 摆放（足迹/朝向/缩放）+ 链接：池子按 `MeshRef.asset`
 * 分组、同组内按 objectSlot 升序取槽，地形只决定 y。失效形态是"asset 池认不出 /
 * 摆放写不进 primitive / view 选中映射不到 objectSlot"，与窗口外壳（main:wx）、
 * 面板控件（editor_cell_panel，game/editor）、交互驱动（main:cell_map_ui）、无头脚本（main:cell_map_probe）
 * 各自独立。接线独占本分区，分两段（同一个会话的两个消费者）：
 *   · `wireCellMapStartup`（场景实体注册之后、RT 装配之前）：建通道 → 装载首版 doc → 建池 →
 *     建会话 → 发布首版 → **就地应用首版**（TLAS / RTGI 烘焙 / RTAO / RT 阴影必须看到摆放后的
 *     Transform 与基础风格环境，画质提升计划 A1）；
 *   · `wireCellMapDrain`（帧边界装配段）：试玩接线 → 追加帧首 drain（之后的交互更新）。
 *
 * ## 模式边界
 * 两段由通用子系统生命周期挂点接（声明 `cellmap` 才会分发，见 main:subsystems）：
 * 第一段 `wireCellMapStartup` 由 `wireSubsystemsBeforeRtgi` 在实体注册之后、RT 装配之前调用；
 * 第二段 `wireCellMapDrain` 由 `wireSubsystemsFrameBoundary` 在帧边界装配段调用
 * （排在文件热重载之后）。
 * 子系统已声明 ⟹ 文档缺失/读取/解析失败是**启动期响亮错误**（抛 `std::runtime_error`
 * 点名路径/原因；换场预检 `precheckCellMapDoc` 返回错误串），不再按文件存在与否静默回落
 * 纯 scene.lua 场景（隐式文档判据已删除）。未声明 cellmap = 本分区一行都不执行。
 * wx 面板只认 ctx 里的 `EditorChannel`，不关心是哪形态。
 *
 * ## 首版 doc 的两条来源（P2 起地形归 doc；旧式 terrain_source 仅作导入/迁移输入）
 * `parseCellMapSource` 先把 Lua 源码按 `CellMapParseLimits` 解析成根表，再由 `parseCellMapDoc`
 * 分一次流：根表带旧式 `terrain_source` ⟹ `importTerrainDoc`（读同目录 sidecar → 解析 →
 * 与 doc 合并成自包含整图 + `terrain_mesh`/`terrain_mesh_hash` provenance → mesh 全文件 SHA1
 * 对账，mesh 按 **CWD** 相对解析；sidecar 只作导入输入，运行期不再依赖它）；不带 ⟹
 * `parseCellMap` 直接读自包含 doc（含地形列/links/provenance）。两条路失败都返回错误串
 * （启动期抛 / 换场预检拒），**不回落**（回落到"当普通 doc 解析"会发布一张合法的全零整图）。
 * 帧首 drain 载荷是
 * `toLuaSource` 的规范化自包含整图（无 terrain_source），统一走 `parseCellMapLua`；
 * 保存（编辑器 Ctrl+S/按钮）也写同一份自包含规范化 doc，因此写侧与读侧是同一格式。
 *
 * ## 三种驱动形态（P2b-2b）
 * ctx 有 `EditorUiLink` ⟹ `CellMapUiDriver`（wx 面板 + 鼠标）；否则 `KDX_EDITOR_PROBE`
 * 认得四段脚本 ⟹ `CellMapProbe`（无头验收）；两者都没有 = 静态模式，首版 doc 发布一次，
 * takeView 取走丢弃。三种形态共用同一个帧首 drain：driver/probe 先产出 doc/view，再
 * takeDoc → parse → apply → publishApplyReport，最后按 docGeneration 裁决 view。
 *
 * ## 资产表：优先用装配期目录，没有才回落硬编码原型
 * 摆放盒的尺寸有两个来源，**优先级只有一个拼写处**（`placementCatalog()`）：
 * ① registry.ctx() 里的 `PlacementAssetCatalog`（`main:placement_catalog` 扫 sidecar `asset.size`
 *    建的，见 `buildPlacementCatalogFromSidecars`，ctx 里是 `shared_ptr<const PlacementAssetCatalog>`）；
 *    ② 回落表 `kCellMapAssets`（包成同一形态的进程内静态目录）（原型 2.2×3.2×3.0，
 *    asset=1 = scene.lua 的 16 枚 proc_box，分布由启动日志实测确认）。
 * 出厂与 qa/configs/mesh_cell 里没有任何 `asset.size` 登记 ⟹ 目录不存在 ⟹ 走 ② ⟹ 画面逐位不变；
 * 村庄资产那类真 glb 一旦带 sidecar 进场景，就走 ①（多资产、各自尺寸）。
 */
export module main:cell_map;

import main;              // configDir / publishSessionPaths 声明
import scene_config;      // SceneConfig（cellMapPath 来源）
import :cell_map_ui;      // CellMapUiDriver（wx 面板/鼠标 → 会话命令）
import :cell_map_probe;   // cellProbeFromEnv / driveCellProbe / CellProbeContext（无头验收）
import :play;             // P3-play：wirePlay（试玩层接线，装配期四件事，无玩法）
import :cell_style;        // P5：基础风格 doc → SceneEnv/Light/SceneVisibilityPolicy + 隐藏槽位投影适配层
import :mode;             // ModeHost（外壳模式命令 → 当前模式；有协议才创建）
import play_script;        // P3-play：PlayProbeInput / PlayRequest / PlayScript（kdxgame 的宿主侧类型）
import kdxstd;
import ecs;               // appendConfigReloadHook（帧边界组合挂点）
import editor_channel;    // EditorChannel / DocSnapshot / ApplyReport / ViewSnapshot
import editor_ui_link;    // EditorUiLink（引擎内部 gizmo/状态面；只在 ctx 里有它时启用）
import editor_protocol;   // EditorProtocol（wx 协议：资产表/观测/命令；面板的唯一控制面）
import lua_config;        // parseLuaConfig（payload = Lua 源码文本）
import camera;            // Camera（探针的视角回显）
import :cell_map_camera;  // CellMap 相机输入控制权（CameraControlHook 注册分区）
import scene_context;     // SelectedObject（view 选中 → objectSlot 的唯一落点）
import mesh_cell_map;     // CellMap 类型（parseCellMap 的返回类型，io 分区不重导出）
import mesh_cell_map_io;  // parseCellMap（CellMap wire format 的唯一裁决）+ readTerrainSource（分流判据）
import mesh_terrain_io;   // P3-minimal：terrain sidecar 解析 + doc 合并 + mesh_hash 对账
import mesh_cell_apply;   // PlacementAssetInfo / CellMapRuntime / buildCellMapRuntime / applyCellMap
import mesh_cell_session; // CellMapSession（doc 权威副本 + 发布序号）
import kdxlogger;

namespace Knodax {

namespace {

/** 配置目录下的 CellMap 文档缺省路径（单场景旧行为；场景档 `cell_map` 可覆盖）。 */
constexpr std::string_view kCellMapPath = "data/cell_map.lua";

/**
 * 本分区的**回落**原型资产表：装配期没有资产目录（ctx 里没有 `PlacementAssetCatalog` = 没有
 * 任何 sidecar 登记 `asset.size`）时用它，asset=1 = scene.lua 的 16 枚 proc_box；尺寸
 * 2.2×3.2×3.0 是任务书给定的原型值，几何是单位盒 ⟹ `geom*` 留默认 1.0（除 1 逐位不变）。
 * 🔴 有目录时本表**一条都不读**（目录优先，见 `placementCatalog()`）；保留它是为了让
 * proc_* 预设场景（合成模型没有路径、也就没有 sidecar）继续可编辑 = 出厂锚逐位不变的半边。
 */
constexpr PlacementAssetInfo kCellMapAssets[]{
	{.asset = 1, .name = "proto", .width = 2.2, .depth = 3.2, .height = 3.0},
};

/**
 * 摆放用的资产目录 = ctx 里的装配期目录，没有就回落上面那张原型表。**优先级只在这一处拼写**：
 * 建池 / 帧首 apply / 交互驱动 / 探针四处都从这里取，免得"哪条路吃了目录、哪条没吃"
 * 变成第三种失效形态。
 * 🔴 返回 shared_ptr 而不是 span，是为了让**跨帧**持有变成类型层面的事实：entt 的 ctx 是
 * `dense_map`（元素内联存储，运行中再 emplace 别的类型——比如 `applyViewSelection` 塞
 * `SelectedObject`——会让桶搬家）。指向 `entries` 的 span 虽然实际不会失效（vector 的移动
 * 只搬堆缓冲），但那要读 entt 容器实现才推得出来，而它一旦不成立就是跨帧悬空读——
 * 这种押注不该存在。闭包与驱动各自持一份 shared_ptr，数据的生命周期因此由持有者说清。
 * 回落那份是函数内静态（装配期单线程构造一次；条目非空 = 消费侧 `entries[0]` 可用的前提）。
 */
std::shared_ptr<const PlacementAssetCatalog> placementCatalog(entt::registry& registry) {
	static const std::shared_ptr<const PlacementAssetCatalog> kFallback =
		std::make_shared<const PlacementAssetCatalog>(PlacementAssetCatalog{
			.entries = std::vector<PlacementAssetInfo>(
				kCellMapAssets, kCellMapAssets + std::extent_v<decltype(kCellMapAssets)>)});
	if (const auto* slot = registry.ctx().find<std::shared_ptr<const PlacementAssetCatalog>>();
		slot != nullptr && *slot != nullptr && !(*slot)->entries.empty())
		return *slot;
	return kFallback;
}

/** 目录里的 asset id 串（启动日志用；回落态就是 "1"，与旧日志逐字相同）。 */
std::string assetIdList(std::span<const PlacementAssetInfo> assets) {
	std::string ids;
	for (const PlacementAssetInfo& info : assets)
		ids += fmt::format("{}{}", ids.empty() ? "" : ",", info.asset);
	return ids;
}

/** doc 完整路径 = 配置目录 + 场景档给的相对路径。 */
std::string cellMapConfigPath(std::string_view relativePath) {
	return configDir() + "/" + std::string{relativePath};
}

/** 唯一一份文档存在性检查（只在 cell_map 子系统内部用：声明了子系统就必须有可读 doc）。 */
bool cellMapDocPresent(std::string_view relativePath) {
	std::ifstream marker(cellMapConfigPath(relativePath));
	return static_cast<bool>(marker);
}

/**
 * terrain sidecar 的路径 = `<配置目录>/<doc 所在目录>/<doc 的 terrain_source 原值>`
 *（sidecar 跟着 doc 走）。🔴 与 `mesh` 键的口径**不同**：sidecar 按配置目录解析，
 * mesh 按 CWD（= `build/kdx/`）解析，与 scene.lua 的模型路径同口径。
 */
std::string terrainSidecarPath(std::string_view docRelativePath, std::string_view fileName) {
	const size_t slash = docRelativePath.find_last_of('/');
	const std::string directory = slash == std::string_view::npos
		? std::string{} : std::string{docRelativePath.substr(0, slash + 1)};
	return configDir() + "/" + directory + std::string{fileName};
}

/** 装配期 warn（terrain 导入路径专用）。 */
void warnTerrain(std::string_view message) {
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("cell_map: {}", message);
}

/** 读配置目录下的 doc 源码；读不到 = warn + 错误串（声明了 cellmap 就是启动失败）。 */
std::expected<std::string, std::string> readCellMapSource(const std::string& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("cell_map: 读不到 {}（cellmap 子系统已声明，需提供可读文档）", path);
		return std::unexpected(fmt::format("读不到文档 {}", path));
	}
	return std::string(std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{});
}

/**
 * terrain 导入链（P3-minimal 起，P2 起作为旧式 doc 的迁移入口）：doc 根表 + sidecar 两份文件
 * → 自包含整图。读 sidecar（配置目录/data/<name>）→ parseTerrainSidecar → mergeTerrainDoc
 * （表头对账 + doc 摆放叠加 + provenance 写回）→ verifyTerrainMeshHash（mesh 键**原值**，
 * CWD 相对 = `build/kdx/`）。
 * 任一步失败 = warn + nullopt：**不发布、不回落**。"回落到当普通 doc 解析"的结果是一张合法的
 * 全零整图（doc 里没有列），画面上是「地形没了但编辑器照常开」，比响亮失败难查一个量级。
 * 成功打一行读数（来源文件 / 格数 / links 条数 / 哈希核对）——排查"导入到哪一步"只看这一行。
 */
std::expected<CellMap, std::string> importTerrainDoc(const LuaTable& docRoot,
	std::string_view fileName, std::string_view docRelativePath) {
	const std::string sidecarPath = terrainSidecarPath(docRelativePath, fileName);
	const auto source = readCellMapSource(sidecarPath);
	if (!source)
		return std::unexpected(source.error());
	auto sidecarRoot = parseLuaConfig(*source, sidecarPath);
	if (!sidecarRoot) {
		const std::string error = fmt::format("terrain sidecar {} 不是合法 Lua: {}",
			sidecarPath, sidecarRoot.error());
		warnTerrain(error + "（不发布）");
		return std::unexpected(error);
	}
	auto sidecar = parseTerrainSidecar(*sidecarRoot);
	if (!sidecar) {
		const std::string error = fmt::format("terrain sidecar {} 不是合法 terrain sidecar: {}",
			sidecarPath, sidecar.error().message);
		warnTerrain(error + "（不发布）");
		return std::unexpected(error);
	}
	auto merged = mergeTerrainDoc(docRoot, *sidecar);
	if (!merged) {
		const std::string error = fmt::format("doc 与 {} 合并失败: {}", sidecarPath,
			merged.error().message);
		warnTerrain(error + "（不发布）");
		return std::unexpected(error);
	}
	if (auto hash = verifyTerrainMeshHash(sidecar->mesh, sidecar->meshHash); !hash) {
		const std::string error = fmt::format("{} 的 mesh 对账失败: {}", sidecarPath,
			hash.error().message);
		warnTerrain(error + "（不发布）");
		return std::unexpected(error);
	}
	if (auto* logger = KDXLogger::getInstance())
		logger->info("cell_map: terrain 导入 {} ⟹ {}×{} = {} 格，links {} 条，摆放 {} 条，"
			"mesh='{}' 哈希核对 ok（sha1={}）",
			sidecarPath, merged->width, merged->height, merged->cellCount(),
			merged->links.size(), merged->placements.size(), sidecar->mesh, sidecar->meshHash);
	return std::move(*merged);
}

/**
 * 已装载的 doc 根表 → 整图 CellMap 的**分流点**（普通 doc 与 terrain doc 唯一分岔的这一处）。
 * 判据 = `terrain_source` 键在不在；读取与"非空串"校验住在 `mesh_cell_map_io::readTerrainSource`
 * （与 `parseCellMap` 的拒同一份实现）。键在场但值脏（非串/空串）⟹ 条件不成立、交回普通路径，
 * 由 `parseCellMap` 去点那条错：错误串的措辞只许有一处。
 */
std::expected<CellMap, std::string> parseCellMapDoc(const LuaTable& root,
	const std::string& path, std::string_view docRelativePath) {
	if (auto fileName = readTerrainSource(root); fileName && fileName->has_value())
		return importTerrainDoc(root, **fileName, docRelativePath);
	auto map = parseCellMap(root);
	if (!map) {
		const std::string error = fmt::format("{} 不是合法 doc: {}", path, map.error().message);
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("cell_map: {}（不发布）", error);
		return std::unexpected(error);
	}
	return std::move(*map);
}

/** Lua 源码 → CellMap；解析两步任一步失败 = warn + 错误串（不发布半份 doc）。 */
std::expected<CellMap, std::string> parseCellMapSource(const std::string& source,
	const std::string& path, std::string_view docRelativePath) {
	auto root = parseCellMapLuaRoot(source, path);
	if (!root) {
		const std::string error = fmt::format("{} 解析失败: {}", path, root.error().message);
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("cell_map: {}（不发布）", error);
		return std::unexpected(error);
	}
	return parseCellMapDoc(*root, path, docRelativePath);
}

/** 按相对路径装载首版 doc：读源码 + 两步解析；失败返回错误串（调用方大声失败）。 */
std::expected<CellMap, std::string> loadInitialCellMapAt(std::string_view relativePath) {
	const std::string path = cellMapConfigPath(relativePath);
	auto source = readCellMapSource(path);
	if (!source)
		return std::unexpected(source.error());
	return parseCellMapSource(*source, path, relativePath);
}


/**
 * 一份 take 到的 doc payload → ApplyReport（纯数据变换，不碰通道槽 / registry ctx）。
 * generation 在入口回填，apply 只认内容、不认消息 id；bindings 只用于点名落地的摆放数。
 */
ApplyReport applyCellMapPayload(entt::registry& registry, const DocSnapshot& snapshot,
	const CellMapRuntime& runtime, std::shared_ptr<const PlacementAssetCatalog> catalog,
	std::vector<PlacementBinding>& bindings, bool* styleNeedsReload = nullptr) {
	if (styleNeedsReload != nullptr)
		*styleNeedsReload = false;
	auto map = parseCellMapLua(snapshot.payload, "cell_map");
	if (!map) {
		ApplyReport report;
		report.generation = snapshot.generation;
		report.reason = map.error().message;
		return report;
	}
	std::vector<PlacementBinding> fresh;
	const CellMapApplyResult result =
		applyCellMap(registry, *map, runtime, catalog->entries, &fresh);
	ApplyReport report;
	report.generation = snapshot.generation;
	report.ok = result.ok;
	report.failedDocId = result.failedItemId;
	report.reason = result.reason;
	if (report.ok) {  // 失败时保留原始归因，不能用"摆放 N 条"盖掉；绑定也不换
		bindings = std::move(fresh);
		report.reason = fmt::format("摆放 {} 条已落到 primitive transform", bindings.size());
		// P5：基础风格与摆放同一份 doc 单向下游投影（doc 进、运行期状态出）。
		const CellStyleApplyResult style = applyCellMapStyle(registry, *map);
		if (!style.detail.empty())
			report.reason += "；风格：" + style.detail;
		if (styleNeedsReload != nullptr)
			*styleNeedsReload = style.needsReload && style.ok;
	}
	return report;
}

/** 应用失败/风格待重载的状态行与协议观测（applyCellMapSnapshot 抽出，降认知复杂度）。 */
void reportApplyFailure(const ApplyReport& report, EditorUiLink* ui, EditorProtocol* protocol) {
	const std::string text = fmt::format("ApplyReport 失败 generation={}: {}",
		report.generation, report.reason);
	if (ui != nullptr)
		ui->setStatus(text);
	if (protocol != nullptr)
		protocol->noteRejection(EditorRejection{.code = "apply.failed",
			.detail = text, .sequence = report.generation});
}

/** 基础风格环境来源未生效（待重载/重载失败）：写状态行 + 协议观测，不悄悄无效。 */
void noteStyleNeedsReload(EditorUiLink* ui, EditorProtocol* protocol) {
	const std::string text =
		"基础风格：环境来源切换未生效（需要重载或重载失败；详见 ApplyReport 原因，已保留旧环境）";
	if (ui != nullptr)
		ui->setStatus(text);
	if (protocol != nullptr)
		protocol->noteStatus(text);
}

/**
 * 应用一版 doc 并把事实回给编辑器；**成功才推进** lastAppliedDocGen。
 * 失败时写状态行并记进协议观测（wx 面板看得到“为什么没生效”），不只留在 EditorUiLink。
 */
void applyCellMapSnapshot(entt::registry& registry, const DocSnapshot& snapshot,
	const CellMapRuntime& runtime, std::shared_ptr<const PlacementAssetCatalog> catalog,
	EditorChannel& channel, uint64_t& lastAppliedDocGen,
	EditorUiLink* ui, EditorProtocol* protocol, std::vector<PlacementBinding>& bindings) {
	bool styleNeedsReload = false;
	ApplyReport report = applyCellMapPayload(registry, snapshot, runtime, std::move(catalog),
		bindings, &styleNeedsReload);
	report.generation = snapshot.generation;
	channel.publishApplyReport(report);
	if (report.ok) {
		lastAppliedDocGen = snapshot.generation;
		if (styleNeedsReload)
			noteStyleNeedsReload(ui, protocol);
	} else {
		reportApplyFailure(report, ui, protocol);
	}
	auto* logger = KDXLogger::getInstance();
	if (logger == nullptr)
		return;
	if (report.ok)
		logger->info("cell_map: ApplyReport generation={} ok=true（{}）",
			report.generation, report.reason);
	else
		logger->warn("cell_map: ApplyReport generation={} ok=false failedDocId='{}' reason='{}'",
			report.generation, report.failedDocId, report.reason);
}

/** 按摆放 id 找 apply 期留存的绑定；找不到 = nullptr（外部清空选中）。 */
const PlacementBinding* findBinding(uint64_t id, const std::vector<PlacementBinding>& bindings) {
	if (id > std::numeric_limits<uint32_t>::max())
		return nullptr;
	for (const PlacementBinding& binding : bindings)
		if (binding.id == static_cast<uint32_t>(id))
			return &binding;
	return nullptr;
}

/** 把一条绑定（或空）写进 SelectedObject；同值不重写，给 QA 点选留窗口。 */
void writeSelection(entt::registry& registry, const PlacementBinding* found, uint64_t id) {
	auto& sel = registry.ctx().get<SelectedObject>();
	if (found == nullptr) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("cell_map: view 选中摆放 id={} 在 bindings 中不存在（清空选中）", id);
		sel = SelectedObject{};
		return;
	}
	if (sel.objectSlot == found->objectSlot && sel.entity != static_cast<entt::entity>(entt::null))
		return;
	sel.objectSlot = found->objectSlot;
	sel.entity = found->entity;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("cell_map: view 选中摆放 id={} → objectSlot={}（entity {}）",
			id, sel.objectSlot, static_cast<uint32_t>(sel.entity));
}

/**
 * 视图快照的选中集 → SelectedObject ctx：编辑器说「选中摆放 id」，引擎按 apply 时留存的
 * bindings 换算成 {entity, objectSlot}（id 是真相，槽号只读 MeshRef）。
 * 空 selection = 明确取消；找不到 id = warn + 清空（不许把上一次的选中留在画面上）。
 */
void applyViewSelection(entt::registry& registry, const ViewSnapshot& view,
	const std::vector<PlacementBinding>& bindings) {
	if (!registry.ctx().contains<SelectedObject>())
		registry.ctx().insert_or_assign<SelectedObject>(SelectedObject{});
	auto& sel = registry.ctx().get<SelectedObject>();
	if (view.selection.empty()) {
		if (sel.entity != static_cast<entt::entity>(entt::null)) {
			sel = SelectedObject{};
			if (auto* logger = KDXLogger::getInstance())
				logger->info("cell_map: view 清空选中（selection 为空）");
		}
		return;
	}
	const uint64_t id = view.selection.front();
	writeSelection(registry, findBinding(id, bindings), id);
}

/**
 * 跨阶段（启动期首版应用 → 帧首 drain）共享的 CellMap 会话状态。
 *
 * 为什么需要它：首版 doc 必须在 RT 装配**之前**应用（TLAS / RTGI 烘焙 / RTAO / RT 阴影都在
 * 启动期一次性消费 Transform 与基础风格环境），而交互式更新仍住在帧首 drain（晚于整个后端
 * 装配）。两段是同一个会话的两个消费者，「已应用到第几版」、绑定表、待落地 view 这些事实
 * 必须跨阶段可见。存 shared_ptr 于 registry.ctx：registry 每场景一个（换场即重建），
 * ctx 与 drain 闭包各持一份 ⟹ 不随 ctx 的 dense_map 搬家。
 */
struct CellMapDrainState {
	std::shared_ptr<EditorChannel> channel;
	std::shared_ptr<CellMapSession> session;
	std::shared_ptr<CellMapRuntime> runtime;
	std::shared_ptr<Camera> camera;
	std::shared_ptr<const PlacementAssetCatalog> catalog;
	std::shared_ptr<ModeHost> modeHost;  ///< 只有编辑器外壳（协议在场）才非空
	std::string docRelativePath = std::string{kCellMapPath};  ///< 本场景 doc 相对路径（场景档来源）
	CellProbeKind probeKind = CellProbeKind::None;
	uint64_t frame = 0;              ///< 帧首 drain 的帧号（从 1 起）
	uint64_t lastAppliedDocGen = 0;  ///< 成功应用过的最大 doc 发布序号
	std::optional<ViewSnapshot> pendingView;  ///< 等对应 doc 应用完再落地的 view
	std::vector<PlacementBinding> bindings;   ///< 最近一次成功 apply 的 id→entity→slot 映射
};

/**
 * 帧首 drain 闭包：driver/probe → takeDoc → parse → apply → publishApplyReport；
 * 再按 docGeneration 裁决 takeView 的适用性（晚到的 view 留到下一帧）。
 * 首版 doc 已由 `wireCellMapStartup` 就地应用（本闭包第一帧不会重复应用：lastAppliedDocGen
 * 已推进）；这里只接**之后的**交互更新。静态模式无 driver/probe：view 取走丢弃。
 * 🔴 捕获顺序 = 析构逆序：probeCtx / driver 都持 state 内对象的引用，必须排在 state **之后**
 * 捕获（逆序析构 = 先毁引用者、再毁被引用者）。
 */
std::function<void()> makeCellMapDrain(entt::registry& registry,
	std::shared_ptr<CellMapDrainState> state, EditorUiLink* ui, EditorProtocol* protocol) {
	// 交互驱动要同时有内部状态面（gizmo/叠加层）、wx 协议与模式宿主；缺一即走探针/静态路径。
	const bool interactive = ui != nullptr && protocol != nullptr && state->modeHost != nullptr;
	const bool probing = !interactive && state->probeKind != CellProbeKind::None
		&& state->probeKind != CellProbeKind::Unknown;
	// 探针上下文必须跨帧存活：选中 id / view 序号是脚本自己的状态（每帧新建 = 后续步骤
	// 找不到刚放下的建筑，cell-edit 会静默只跑第一步）。prototype = 目录首条目；留 nullptr =
	// 探针文件自己的 kProbePrototype 回落（两处都只许有一个"回落"的样子，见该分区注释）。
	// play = 试玩输入替身（P3-play 的两段 cell-play-* 脚本要写它）；没接 play 层 = 空 shared_ptr，
	// 脚本自己点名一次。**持 shared_ptr**：ctx 是 dense_map，跨帧裸指针会在下次 emplace 时搬家。
	std::shared_ptr<PlayProbeInput> playInput;
	if (const auto* slot = registry.ctx().find<std::shared_ptr<PlayProbeInput>>();
		slot != nullptr)
		playInput = *slot;
	auto probeCtx = std::make_shared<CellProbeContext>(CellProbeContext{
		.session = *state->session, .channel = *state->channel, .camera = *state->camera,
		.prototype = &state->catalog->entries[0], .play = std::move(playInput)});
	// 交互驱动的资产表 = 整张目录（拾取按每条摆放自己的 asset 查尺寸）；Place 工具用的
	// 原型取首条目，由驱动内部定。
	auto driver = interactive ? std::make_shared<CellMapUiDriver>(
		registry, *state->channel, *ui, *protocol, *state->modeHost, *state->session,
		state->catalog, state->runtime, cellMapConfigPath(state->docRelativePath)) : nullptr;
	return [&registry, state, driver, probeCtx, ui, protocol, probing] {
		++state->frame;
		// 外壳模式命令先于本帧编辑命令：切到试玩后，同帧稍后的编辑命令会被模式门拒绝。
		if (state->modeHost && protocol)
			state->modeHost->tick(registry, *protocol);
		if (driver) {
			driver->tick(state->frame);
		} else if (probing) {
			probeCtx->frame = state->frame;
			driveCellProbe(*probeCtx, state->probeKind, state->frame);
		}
		if (const std::optional<DocSnapshot> snapshot = state->channel->takeDoc())
			applyCellMapSnapshot(registry, *snapshot, *state->runtime, state->catalog,
				*state->channel, state->lastAppliedDocGen, ui, protocol, state->bindings);
		if (auto view = state->channel->takeView())
			state->pendingView = std::move(*view);
		if (state->pendingView && state->pendingView->docGeneration <= state->lastAppliedDocGen) {
			applyViewSelection(registry, *state->pendingView, state->bindings);
			state->pendingView.reset();
		}
	};
}

}  // namespace

/**
 * CellMap 文档的装载前预检（由 main:subsystems 的 `precheckSubsystemsScene` 在 cellmap 声明时调用）：
 * 复用首版 doc 的同一条解析链，不发布、不建池。文档缺失/解析失败 = 返回含路径与原因的可读错误串。
 */
export std::optional<std::string> precheckCellMapDoc(std::string_view relativePath) {
	const std::string path = cellMapConfigPath(relativePath);
	if (!cellMapDocPresent(relativePath))
		return fmt::format("cell_map 文档 '{}' 不存在（路径 {}；cellmap 子系统已声明）", relativePath,
			path);
	if (auto loaded = loadInitialCellMapAt(relativePath); !loaded)
		return fmt::format("cell_map 文档 '{}' 解析失败（路径 {}）: {}", relativePath, path,
			loaded.error());
	return std::nullopt;
}

/**
 * 资产表发布一次（面板下拉 + 放置池容量预检的唯一来源）。
 * 容量 = runtime 里对应池的槽数；目录条目没有池 = 0（防御性：正常接线在建 runtime
 * 时已拒绝缺池）。列表顺序 = 目录序（asset 升序），与池绑定日志同序可逐条对账。
 */
void publishAssetList(EditorProtocol& protocol, std::span<const PlacementAssetInfo> catalog,
	const std::vector<CellMapRuntime::Pool>& pools) {
	std::vector<EditorAssetEntry> entries;
	entries.reserve(catalog.size());
	for (const PlacementAssetInfo& info : catalog) {
		uint32_t capacity = 0;
		for (const CellMapRuntime::Pool& pool : pools)
			if (pool.asset == info.asset) {
				capacity = static_cast<uint32_t>(pool.slots.size());
				break;
			}
		entries.push_back(EditorAssetEntry{.asset = info.asset,
			.label = info.name.empty() ? fmt::format("asset {}", info.asset) : info.name,
			.widthM = info.width, .depthM = info.depth, .heightM = info.height,
			.poolCapacity = capacity});
	}
	protocol.publishAssets(std::move(entries));
}

/**
 * 扫描配置目录 `data/scripts/` 下的 .lua → 协议观测（面板脚本下拉/新建用）。
 * 相对路径形如 `data/scripts/chest.lua`（与 Placement.script 的路径规则一致）。
 */
void publishAvailableScripts(EditorProtocol& protocol) {
	namespace fs = std::filesystem;
	const std::string scriptsDir = configDir() + "/data/scripts";
	std::vector<std::string> names;
	std::error_code ec;
	if (fs::is_directory(scriptsDir, ec)) {
		for (const auto& entry : fs::directory_iterator(scriptsDir, ec)) {
			if (!entry.is_regular_file(ec))
				continue;
			if (entry.path().extension() != ".lua")
				continue;
			names.push_back("data/scripts/" + entry.path().filename().string());
		}
	}
	std::ranges::sort(names);
	protocol.publishScripts(std::move(names), scriptsDir);
}

/** 把池槽的装配期原始矩阵分解成面板列表条目。 */
EditorSceneEntityEntry sceneEntityEntryOf(uint32_t asset, size_t slot, std::string name,
	const glm::dmat4& m) {
	const glm::dvec3 col0{m[0]};
	const glm::dvec3 col1{m[1]};
	const glm::dvec3 col2{m[2]};
	EditorSceneEntityEntry entry;
	entry.asset = asset;
	entry.slot = static_cast<uint32_t>(slot);
	entry.label = fmt::format("{} #{}", std::move(name), slot);
	entry.position = {m[3][0], m[3][1], m[3][2]};
	entry.yawDeg = std::atan2(-col0.z, col0.x) * 180.0 / glm::pi<double>();
	if (entry.yawDeg < 0.0)
		entry.yawDeg += 360.0;
	entry.scale = {glm::length(col0), glm::length(col1), glm::length(col2)};
	return entry;
}

/** 按池 asset 查目录展示名（缺 = "asset N"）。 */
std::string catalogLabel(const PlacementAssetCatalog& catalog, uint32_t asset) {
	for (const PlacementAssetInfo& candidate : catalog.entries)
		if (candidate.asset == asset)
			return candidate.name.empty() ? fmt::format("asset {}", asset) : candidate.name;
	return fmt::format("asset {}", asset);
}

/**
 * 发布可转换场景实体目录（装配期池槽原始位姿）：面板列表/「转为 Placement」用。
 * 只列有 baseTransforms 的池槽（旧手工夹具/无原始位姿的池跳过）。
 */
void publishSceneEntityCatalog(EditorProtocol& protocol, const CellMapRuntime& runtime,
	const PlacementAssetCatalog& catalog) {
	std::vector<EditorSceneEntityEntry> entries;
	for (const CellMapRuntime::Pool& pool : runtime.pools) {
		if (pool.baseTransforms.size() != pool.slots.size())
			continue;
		const std::string name = catalogLabel(catalog, pool.asset);
		for (size_t i = 0; i < pool.slots.size(); ++i)
			entries.push_back(sceneEntityEntryOf(pool.asset, i, name, pool.baseTransforms[i]));
	}
	protocol.publishSceneEntities(std::move(entries));
}

/** 从 registry ctx 取 EditorProtocol（无外壳 = nullptr；面板/驱动都不创建）。 */
EditorProtocol* findEditorProtocol(entt::registry& registry) {
	if (auto* slot = registry.ctx().find<std::shared_ptr<EditorProtocol>>(); slot && *slot)
		return slot->get();
	return nullptr;
}

/** 从 registry ctx 取 EditorUiLink（无外壳 = nullptr，走探针/静态路径）。 */
EditorUiLink* findUiLink(entt::registry& registry) {
	if (auto* slot = registry.ctx().find<std::shared_ptr<EditorUiLink>>(); slot && *slot)
		return slot->get();
	return nullptr;
}

/** 启动期点名当前驱动形态（面板 / 无头脚本 / 静态），排障时先分清是哪条路。 */
void logCellMapMode(bool interactive, CellProbeKind probeKind) {
	auto* logger = KDXLogger::getInstance();
	if (logger == nullptr)
		return;
	if (interactive)
		logger->info("cell_map: CellMap 面板/驱动已接上（选择/放置/旋转/缩放/适配/层/删除/撤销）");
	else if (probeKind != CellProbeKind::None && probeKind != CellProbeKind::Unknown)
		logger->info("cell_map: 无头脚本 = {}（P2b-2b 验收；wx 驱动停用）",
			cellProbeName(probeKind));
	else
		logger->info("cell_map: 静态模式（无面板、无探针；view 取走丢弃）");
}

/**
 * wireCellMapStartup 定义（由 main:subsystems 的 `wireSubsystemsBeforeRtgi` 在 cellmap
 * 声明时调用）。建通道 → 预检/装载 doc → 建池 → 建会话 → 发布首版 → **就地应用首版** → 状态入 ctx。
 * 子系统已声明 ⟹ doc 缺失/读取/解析失败 = 抛 std::runtime_error（点名路径/原因）；代入位池 /
 * 会话 / 首版序列化失败同样抛出，不再静默回落 scene.lua 场景。
 */
export void wireCellMapStartup(entt::registry& registry, const SceneConfig& scene) {
	EditorProtocol* protocol = findEditorProtocol(registry);
	// 项目/场景/资产目录：外壳的「打开目录」按钮用。
	if (protocol != nullptr)
		publishSessionPaths(*protocol);
	const std::string docRelativePath = scene.cellMapPath.empty()
		? std::string{kCellMapPath} : scene.cellMapPath;
	const std::string docPath = cellMapConfigPath(docRelativePath);
	if (!cellMapDocPresent(docRelativePath))
		throw std::runtime_error(fmt::format(
			"cell_map: cellmap 子系统已声明，但文档 '{}' 不存在（路径 {}）",
			docRelativePath, docPath));
	// 通道先入 ctx：后续步骤若失败，异常展开前外壳仍可看到通道状态。
	auto channel = std::make_shared<EditorChannel>();
	registry.ctx().emplace<std::shared_ptr<EditorChannel>>(channel);
	auto doc = loadInitialCellMapAt(docRelativePath);
	if (!doc)
		throw std::runtime_error(fmt::format(
			"cell_map: 文档 '{}' 加载/解析失败（路径 {}）: {}", docRelativePath, docPath,
			doc.error()));
	// 一次解析、四处共用（建池 / 帧首 apply / 驱动 / 探针）：同一个 drain 里出现两种资产表
	// 就是"摆放落到池上但驱动按另一套尺寸拾取"那种难查的错位。
	const auto catalog = placementCatalog(registry);
	auto runtime = buildCellMapRuntime(registry, *doc, catalog->entries);
	if (!runtime) {
		// buildCellMapRuntime 的错误串自带实际 asset→数量分布（点名，不猜）。
		throw std::runtime_error(fmt::format(
			"cell_map: 文档 '{}' 池绑定失败（路径 {}）: {}", docRelativePath, docPath,
			runtime.error()));
	}
	const size_t placementCount = doc->placements.size();
	auto sessionOpt = CellMapSession::create(std::move(*doc));
	if (!sessionOpt)
		throw std::runtime_error(fmt::format(
			"cell_map: 文档 '{}' 建会话失败（路径 {}）: {}", docRelativePath, docPath,
			sessionOpt.error()));
	auto session = std::make_shared<CellMapSession>(std::move(*sessionOpt));
	auto firstSnapshot = session->initialSnapshot();
	if (!firstSnapshot)
		throw std::runtime_error(fmt::format(
			"cell_map: 文档 '{}' 首版序列化失败（路径 {}）", docRelativePath, docPath));
	channel->publishDoc(std::move(*firstSnapshot));  // 首版仍只发一次
	EditorUiLink* ui = findUiLink(registry);
	auto state = std::make_shared<CellMapDrainState>();
	state->channel = channel;
	state->session = std::move(session);
	state->runtime = std::make_shared<CellMapRuntime>(std::move(*runtime));
	state->camera = std::make_shared<Camera>(registry.ctx().get<Camera>());  // 探针视角回显
	state->catalog = catalog;
	state->docRelativePath = docRelativePath;
	state->probeKind = cellProbeFromEnv();
	// 模式宿主：只有编辑器外壳（有协议）才存在。无外壳路径不建它，行为与之前逐位相同。
	// 放进 ctx 供 CellMap 驱动与 main:play 的帧槽查询；shared_ptr = 跨帧持有不随 ctx 桶搬家。
	if (protocol != nullptr) {
		state->modeHost = std::make_shared<ModeHost>();
		registry.ctx().emplace<std::shared_ptr<ModeHost>>(state->modeHost);
		protocol->publishMode(state->modeHost->mode());  // 初始模式也经整快照观测发布一版
	}
	if (protocol != nullptr) {  // 面板/驱动要的资产表：建好 runtime 才有池容量，只发布一次
		publishAssetList(*protocol, catalog->entries, state->runtime->pools);
		publishAvailableScripts(*protocol);
		publishSceneEntityCatalog(*protocol, *state->runtime, *catalog);
	}
	// asset= 那一段是 asset id 列表（回落态恒 "1"，与旧日志逐字相同；目录态是 "1,7,9" 这种），
	// 括号里是 MeshRef 实测分布 —— 两侧对上才说明"目录里的每个 asset 都真建了池"。
	if (auto* logger = KDXLogger::getInstance())
		logger->info("cell_map: 绑定 asset={}（{}），摆放 {} 条已发布（gen {}）",
			assetIdList(catalog->entries), state->runtime->distribution, placementCount,
			state->session->lastGeneration());
	logCellMapMode(ui != nullptr && protocol != nullptr, state->probeKind);
	// 🔴 首版 doc **就地应用**（不是等帧首 drain）：RT 装配在启动期一次性消费 Transform 与
	// 基础风格环境，晚一步它们看到的就是摆放前的场景（画质提升计划 A1 的根因）。
	// 同一份快照只消费一次：takeDoc 取走之后帧首 drain 不会重复应用（lastAppliedDocGen 已推进）。
	if (auto snapshot = channel->takeDoc())
		applyCellMapSnapshot(registry, *snapshot, *state->runtime, state->catalog, *channel,
			state->lastAppliedDocGen, ui, protocol, state->bindings);
	registry.ctx().emplace<std::shared_ptr<CellMapDrainState>>(std::move(state));
	// 相机输入控制权归 CellMap 编辑器 owner（注册 CameraControlHook；判据与过渡口径 → :cell_map_camera）。
	wireCellMapCameraHook(registry);
}

/**
 * wireCellMapDrain 定义（由 main:subsystems 的 `wireSubsystemsFrameBoundary` 在 cellmap
 * 声明时调用，排在文件热重载之后）。
 * 启动期状态（`wireCellMapStartup` 已建好并应用过首版）→ 试玩接线 → 追加帧首 drain。
 * 没有状态 = 启动期失败（已抛出）或未声明 cellmap：一行不接。
 */
export void wireCellMapDrain(entt::registry& registry) {
	auto* slot = registry.ctx().find<std::shared_ptr<CellMapDrainState>>();
	if (slot == nullptr || *slot == nullptr)
		return;
	const std::shared_ptr<CellMapDrainState> state = *slot;
	EditorUiLink* ui = findUiLink(registry);
	EditorProtocol* protocol = findEditorProtocol(registry);
	// P3-play 试玩层接线，位置在 `makeCellMapDrain` 被调用**之前**（它是 appendConfigReloadHook
	// 的实参，所以本行必须排在下面那条之前）：drain 闭包构造时要把 ctx 里的 `PlayProbeInput`
	// 交给探针上下文，晚一步接上就会让 cell-play-* 两段脚本空跑。
	// 门关 = ctx 里没有 `PlayRequest`（即 scene.lua 没有 play 块，判据在 main:assets 那一步）
	// ⟹ wirePlay 第一行就返回，老配置一个 ctx 键、一枚组件、一个帧槽、一台 Lua VM 都不加。
	wireEntityScripts(registry, state->session->doc(), state->bindings, *state->runtime,
		state->catalog);
	wirePlay(registry, state->session->doc(), *state->runtime, state->catalog);
	appendConfigReloadHook(registry, makeCellMapDrain(registry, state, ui, protocol));
}

}  // namespace Knodax
