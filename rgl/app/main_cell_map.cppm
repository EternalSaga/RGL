module;
#include <entt/entt.hpp>  // entt 非模块化（main 各分区同款 GMF include）
#include <fmt/format.h>
/**
 * 入口模块 main 的分区接口单元（export module main:cell_map;）——**CellMap 编辑器的
 * 引擎侧接线（P2b-2a 静态模式）**。
 *
 * ## 为什么是一条独立的缝（职责，不是"哪边有空位"）
 * `main:mesh_doc` 消费的是 `MeshDoc` 的"16 格高度 + 道具"语义：认地形靠数量==16、
 * 选中靠 doc id → objectSlot、探针按帧号改高度。CellMap 消费的是另一种 doc：
 * RLE 四列 + 摆放（足迹/朝向/缩放）+ 链接，池子按 `MeshRef.asset` 分组、同组内按
 * objectSlot 升序取槽，地形只决定 y。两者的失效形态完全不同轴：旧通道断在
 * "16 格认不出 / 探针帧号写错"，本通道断在"asset 池认不出 / 摆放写不进 primitive"。
 * 触发点 = 本刀要求在旧路径**逐位不变**的前提下多一条启动模式，任何对旧文件的改写
 * （哪怕只是加一个分支之外的 include）都会把旧路径拖进重新验证；把新路整段放进本分区，
 * 旧文件只留一个三行的显式分支。
 *
 * ## 与旧路径的关系
 * `wireMeshDocDrain`（main:mesh_doc）在 `editorEnabled()` 通过之后检查
 * `configDir()/data/cell_map.lua`：存在 ⟹ 调本分区的 `wireCellMapDrain` 并 return；
 * 不存在 ⟹ 旧 mesh_doc 路径一行不改、逐位不变。两条路共用同一个帧首挂点
 * （`appendConfigReloadHook`）与同一个 `EditorChannel` ctx 契约，所以 P2b-2b 的
 * wx 面板只需认 ctx 里的通道，不关心引擎这头投影的是哪份 doc。
 *
 * ## 静态模式的边界
 * 本刀**不跑** `driveProbe` / `MeshDocUiDriver`，也不发布/消费 view：首版 doc 由
 * `CellMapSession::initialSnapshot()` 发布一次，帧首 takeDoc → parse → apply →
 * publishApplyReport。`takeView()` 仍每帧取走丢弃，防止 P1 遗留的 view 在通道里堆积
 * （P2b-2b 再接选中/相机跟随）。
 *
 * ## 原型资产表是**本刀硬编码**的
 * 真实 AABB 以后从资产 sidecar 读；当前 2.2×3.2×3.0 来自任务书给定的资产原型，
 * asset=1 来自启动日志的实际分布（asset=0:1=ground / asset=1:16=box / asset=2:20=sphere）。
 */
export module main:cell_map;

import main;  // configDir() / wireCellMapDrain 声明（clang 分区单元要显式 import 主接口）
import rlstd;
import ecs;               // appendConfigReloadHook（帧边界组合挂点）
import editor_channel;    // EditorChannel / DocSnapshot / ApplyReport
import editor_ui_link;    // EditorUiLink（失败计数 + 状态行；只在 ctx 里有它时启用）
import lua_config;        // parseLuaConfig（payload = Lua 源码文本）
import mesh_cell_map;     // CellMap 类型（parseCellMap 的返回类型，io 分区不重导出）
import mesh_cell_map_io;  // parseCellMap（CellMap wire format 的唯一裁决）
import mesh_cell_apply;   // PlacementAssetInfo / CellMapRuntime / buildCellMapRuntime / applyCellMap
import mesh_cell_session; // CellMapSession（doc 权威副本 + 发布序号）
import rllogger;

namespace RGL {

namespace {

/** 配置目录下的 CellMap 文档（与旧 `build/rgl/data/mesh_doc.lua` 分开，不共用发布者）。 */
constexpr std::string_view kCellMapPath = "data/cell_map.lua";

/**
 * 本刀硬编码的原型资产表：真实 AABB 以后从资产 sidecar 读。
 * asset=1 = scene.lua 的 16 枚 proc_box；分布由启动日志实测确认，不靠猜。
 */
constexpr PlacementAssetInfo kCellMapAssets[]{
	{.asset = 1, .width = 2.2, .depth = 3.2, .height = 3.0},
};

/** 配置目录（与引擎同一口径，见 main.cppm::configDir）。 */
std::string cellMapConfigPath() {
	return configDir() + "/" + std::string{kCellMapPath};
}

/** 读配置目录下的 doc 源码；读不到 = warn + nullopt（绝不静默回落到 mesh_doc）。 */
std::optional<std::string> readCellMapSource(const std::string& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("cell_map: 读不到 {}（不回落到 mesh_doc）", path);
		return std::nullopt;
	}
	return std::string(std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{});
}

/** Lua 源码 → CellMap；解析两步任一步失败 = warn + nullopt（不发布半份 doc）。 */
std::optional<CellMap> parseCellMapSource(const std::string& source, const std::string& path) {
	auto root = parseLuaConfig(source, path);
	if (!root) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("cell_map: {} 不是合法 Lua（不发布）: {}", path, root.error());
		return std::nullopt;
	}
	auto map = parseCellMap(*root);
	if (!map) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("cell_map: {} 不是合法 doc（不发布）: {}", path,
				map.error().message);
		return std::nullopt;
	}
	return std::move(*map);
}

/** 装配期装载首版 doc：读源码 + 两步解析；失败 warn 并返回（调用方停止接线）。 */
std::optional<CellMap> loadInitialCellMap() {
	const std::string path = cellMapConfigPath();
	auto source = readCellMapSource(path);
	if (!source)
		return std::nullopt;
	return parseCellMapSource(*source, path);
}

/**
 * 一份 take 到的 doc payload → ApplyReport（纯数据变换，不碰通道槽 / registry ctx）。
 * generation 在入口回填，apply 只认内容、不认消息 id；bindings 只用于点名落地的摆放数。
 */
ApplyReport applyCellMapPayload(entt::registry& registry, const DocSnapshot& snapshot,
	const CellMapRuntime& runtime) {
	auto root = parseLuaConfig(snapshot.payload, "cell_map");
	if (!root) {
		ApplyReport report;
		report.generation = snapshot.generation;
		report.reason = fmt::format("doc payload 不是合法 Lua: {}", root.error());
		return report;
	}
	auto map = parseCellMap(*root);
	if (!map) {
		ApplyReport report;
		report.generation = snapshot.generation;
		report.reason = map.error().message;
		return report;
	}
	std::vector<PlacementBinding> bindings;
	ApplyReport report = applyCellMap(registry, *map, runtime, kCellMapAssets, &bindings);
	report.generation = snapshot.generation;
	if (report.ok)  // 失败时保留 applyCellMap 的原始归因，不能用"摆放 N 条"盖掉
		report.reason = fmt::format("摆放 {} 条已落到 primitive transform", bindings.size());
	return report;
}

/**
 * 应用一版 doc 并把事实回给编辑器；**成功才推进** lastAppliedDocGen。
 * 失败时若有 EditorUiLink 则累加失败数 + 写状态行（P2b-2b 面板上线后可见）。
 */
void applyCellMapSnapshot(entt::registry& registry, const DocSnapshot& snapshot,
	const CellMapRuntime& runtime, EditorChannel& channel, uint64_t& lastAppliedDocGen,
	EditorUiLink* ui) {
	ApplyReport report = applyCellMapPayload(registry, snapshot, runtime);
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
		logger->info("cell_map: ApplyReport generation={} ok=true（{}）",
			report.generation, report.reason);
	else
		logger->warn("cell_map: ApplyReport generation={} ok=false failedDocId='{}' reason='{}'",
			report.generation, report.failedDocId, report.reason);
}

/**
 * 帧首 drain 闭包：takeDoc → parse → apply → publishApplyReport；view 取走丢弃。
 * 静态模式没有交互驱动/探针：唯一的一次 doc 来自装配期 session 的首版快照。
 */
std::function<void()> makeCellMapDrain(entt::registry& registry,
	std::shared_ptr<EditorChannel> channel, std::shared_ptr<CellMapRuntime> runtime,
	EditorUiLink* ui) {
	auto lastAppliedDocGen = std::make_shared<uint64_t>(0);
	return [&registry, channel = std::move(channel), runtime = std::move(runtime),
		lastAppliedDocGen, ui] {
		if (const std::optional<DocSnapshot> snapshot = channel->takeDoc())
			applyCellMapSnapshot(registry, *snapshot, *runtime, *channel, *lastAppliedDocGen, ui);
		// 静态版不消费 view：取走丢弃，避免旧数据堆在通道里（P2b-2b 再接选中/跟随）。
		(void)channel->takeView();
	};
}

}  // namespace

/**
 * wireCellMapDrain 定义（契约见 main.cppm 同名声明）。
 * 建通道 → 装载 doc → 建池 → 建会话 → 发布首版 → 追加帧首挂点。
 * 任何一步失败都 warn + return：画面保持 scene.lua 注册态，通道仍留在 ctx 供 P2b-2b 接手。
 */
export void wireCellMapDrain(entt::registry& registry) {
	// 与旧路径同一契约：通道先进 ctx，doc/池/会话失败时编辑器仍可接手并看到空通道。
	auto channel = std::make_shared<EditorChannel>();
	registry.ctx().emplace<std::shared_ptr<EditorChannel>>(channel);
	auto doc = loadInitialCellMap();
	if (!doc)
		return;
	auto runtime = buildCellMapRuntime(registry, *doc, kCellMapAssets);
	if (!runtime) {
		// buildCellMapRuntime 的错误串自带实际 asset→数量分布（点名，不猜）。
		if (auto* logger = RLLogger::getInstance())
			logger->warn("cell_map: 池绑定失败（不发布）: {}", runtime.error());
		return;
	}
	const size_t placementCount = doc->placements.size();
	auto session = CellMapSession::create(std::move(*doc));
	if (!session) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("cell_map: 建会话失败（不发布）: {}", session.error());
		return;
	}
	channel->publishDoc(session->initialSnapshot());
	EditorUiLink* ui = nullptr;
	if (auto* slot = registry.ctx().find<std::shared_ptr<EditorUiLink>>(); slot && *slot)
		ui = slot->get();
	auto cellRuntime = std::make_shared<CellMapRuntime>(std::move(*runtime));
	if (auto* logger = RLLogger::getInstance())
		logger->info("cell_map: 绑定 asset={}（{}），摆放 {} 条已发布（gen {}）",
			kCellMapAssets[0].asset, cellRuntime->distribution, placementCount,
			session->lastGeneration());
	appendConfigReloadHook(registry,
		makeCellMapDrain(registry, channel, std::move(cellRuntime), ui));
}

}  // namespace RGL
