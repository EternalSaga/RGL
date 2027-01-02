module;
/**
 * 入口模块 main 的分区接口单元（export module main:placement_catalog;）——**资产 sidecar →
 * CellMap 摆放目录**这一族：把已上传模型的 `asset.size` / `asset.groupId` 翻成
 * `PlacementAssetInfo` 条目，emplace 进 registry.ctx()，并打一行启动读数。
 * 导出面只有 `buildPlacementCatalogFromSidecars`。⚠ 阶段 3a 删除了全仓无调用点的
 * `wireSubsystemsAfterAssets` 挂点：本函数当前**无接线**（本体与测试保留，留待后续单独
 * 接线并做 A/B 画面锚）；主路径不 import 本分区。
 *
 * ## 为什么从 main:assets 拆出来（判据 = 职责，不是行数）
 * main:assets 答「scene.lua 里的东西怎么进 GPU，以及按材质/光源烘哪些管线条目」；本单元答
 * 「哪些资产能被摆进网格盒、它们的盒子多大、各自属于哪个显式资产组」。输入同为
 * UploadedAssets，但产物只有 CellMap 编辑器消费（一个 ctx 类型 + 一行日志），与上传/烘焙
 * 的失效形态（VVL 崩溃、条目错配）完全不在一个轴上。
 * 触发点 = 加资产组支持后 main_assets 实测 468/500 代码行（tools/checks/main.py --only style），
 * 按 AGENTS 的护栏纪律先拆再改，不压行数。先例 = main:assets 当初从 main:scene 拆出。
 *
 * ## 为什么 asset id 是**逻辑 id（模型首现序）**
 * cell_map 的 `Placement.asset` 从村庄第一天起就是「scene.lua 首次出现序」（地形也占号），
 * 而多图元模型一个文件占多枚 AssetTable id（每图元一枚）。两者在多图元场景里不再相等：
 * 继续拿第一枚物理 id 当目录 id，摆放会落到别的模型上（村庄预览实测）。所以目录条目按
 * UploadedAssets::models 下标登记，成员表 primAssets 负责映射回物理图元；
 * 单图元场景两者恰好相等 ⟹ 旧配置与旧日志逐位不变。
 */
export module main:placement_catalog;
import kdxentt;
import kdxfmt;
import :contract_assets;

import kdxstd;
import mesh_cell_apply;  // PlacementAssetInfo / placementEntryForModel / validateGroupIds
import kdxlogger;

namespace Knodax {

namespace {

/**
 * 模型文件路径 → 资产短名：取文件名、去 `.glb`、有 `village_fantasy_` 前缀才去。
 * 例：`models/village_fantasy_house_small.glb` → `house_small`。
 * 🔴 目录前缀一律不进标签（面板下拉里 `models/` 只是噪声）；前缀只在存在时去，
 * 别的命名（`village_house_small.glb`）原样保留，不猜作者意图。
 */
std::string assetLabelOf(std::string_view file) {
	const size_t slash = file.find_last_of("/\\");
	std::string label{file.substr(slash == std::string_view::npos ? 0 : slash + 1)};
	constexpr std::string_view kExtension = ".glb";
	if (label.ends_with(kExtension))
		label.resize(label.size() - kExtension.size());
	constexpr std::string_view kPrefix = "village_fantasy_";
	if (label.starts_with(kPrefix))
		label.erase(0, kPrefix.size());
	return label;
}

/**
 * 模型文件路径 → 组标志回落值（与 sidecar 显式 `groupId` 同形：文件名基名，不含目录）。
 * `models/village_fantasy_gatehouse.glb` → `village_fantasy_gatehouse`。
 * 只在 sidecar 没登记 groupId 时用（单图元向后兼容；多图元在目录层就被拒，见下）。
 */
std::string groupFallbackOf(std::string_view file) {
	return std::filesystem::path{std::string(file)}.stem().string();
}

/**
 * 一个已上传模型 → 一条摆放盒目录条目。**没登记 `asset.size` = nullopt**（门关，不是错误：
 * proc_* 预设与所有旧 sidecar 都走这里）；登记了却用不了 = **抛**并点名文件。
 *
 * 放行判据本体住在 `mesh_cell_apply::placementEntryForModel`（kdxgame，可单测）：
 *  - 🔴 **多图元而没有 `groupId`** ⟹ 拒启动。一个 glTF 文件的图元属于同一个可摆放对象，
 *    但这只能由 DCC 导出时显式登记；没登记就进目录 = 池按图元裂开、摆放只落一个部件，
 *    其余停在装配期位姿（静默错位比拒启动难查一个量级）。不许按文件序/图元序猜。
 *  - 尺寸不可用 ⟹ 拒启动（值域已由 asset_profile 解析侧过一遍，这里兜手填）。
 *
 * `logicalAsset` = 模型在场景里的首现序（`UploadedAssets::models` 下标）：cell_map 的
 * `Placement.asset` 一直是这个口径（地形也占号），而多图元模型一个文件占多枚物理 asset id
 * ——目录条目按逻辑 id 登记，成员表（`primAssets`）负责映射回 registry。单图元场景两者相等。
 * @note 抽成独立函数 = 认知复杂度红线；组装处的 groupId 唯一性断言在目录函数里。
 */
std::optional<PlacementAssetInfo> placementEntryOf(const UploadedModel& um,
	uint32_t logicalAsset) {
	if (!um.profile || !um.profile->asset.size)
		return std::nullopt;
	auto entry = placementEntryForModel(PlacementModelShape{
		.asset = logicalAsset,
		.primAssets = um.assetIds,
		.nativeSize = *um.profile->asset.size,
		.name = assetLabelOf(um.file),
		.groupId = um.profile->asset.groupId,
		.fallbackGroupId = groupFallbackOf(um.file),
	}, um.file);
	if (!entry)
		throw std::runtime_error(entry.error());
	return *entry;
}

/** 目录的启动读数：逐条 `asset=宽×高×深`。抽出来的理由同上一条（只出声、不参与判定）。 */
void logPlacementCatalog(const std::vector<PlacementAssetInfo>& entries) {
	auto* logger = KDXLogger::getInstance();
	if (logger == nullptr)
		return;
	std::string ids;
	for (const PlacementAssetInfo& info : entries)
		ids += fmt::format("{}{}={:.3g}×{:.3g}×{:.3g}", ids.empty() ? "" : ", ", info.asset,
			info.width, info.height, info.depth);
	logger->info("cell_map: 资产目录 {} 条（asset=宽×高×深，米，来自 sidecar asset.size）：{}",
		entries.size(), ids);
}

}  // namespace

/**
 * buildPlacementCatalogFromSidecars 定义。⚠ 当前无接线（阶段 3a 删除了全仓无调用点的
 * `wireSubsystemsAfterAssets` 挂点；留待后续单独接线并做 A/B 画面锚）；未来接线时序契约 =
 * uploadModelAssets 之后、实体注册与子系统首版应用之前。
 *
 * ## 为什么这是一条独立的缝（不并进 applySceneDefaultsFromSidecars）
 * 那个函数答「这份资产在场时**场景**默认长什么样」，产物在装配期改写 SceneConfig；
 * 本函数答「这份资产**能不能被摆进网格盒**」，产物是一条只给 CellMap 编辑器看的目录。
 * 输入同一份 UploadedAssets，输出类型与消费者完全不同轴——并进去等于让一次调用同时管两件事。
 *
 * ## 门关（出厂逐位不变的半边）
 * 没有任何 sidecar 登记 `asset.size` ⟹ entries 为空 ⟹ **不 emplace**（ctx 里查不到这个类型）
 * ⟹ `main:cell_map` 原样用它自己的硬编码原型表。qa/configs/mesh_cell 的场景全是 proc_* 预设
 * （合成模型没有路径、也就没有 sidecar）⟹ 恒走这条回落路（另一半边 = geom 缺省 1.0 除 1 不变）。
 */
export void buildPlacementCatalogFromSidecars(const UploadedAssets& assets,
	entt::registry& registry) {
	std::vector<PlacementAssetInfo> entries;
	for (size_t i = 0; i < assets.models.size(); ++i)
		if (const auto entry = placementEntryOf(assets.models[i], static_cast<uint32_t>(i)))
			entries.push_back(*entry);
	if (entries.empty())
		return;  // 门关：ctx 里不建这个类型，编辑器回落原型表
	std::ranges::sort(entries, [](const PlacementAssetInfo& a, const PlacementAssetInfo& b) {
		return a.asset < b.asset;  // 目录序 = asset 升序（日志与池绑定同序，读数可逐条对账）
	});
	// 🔴 组标志必须唯一：两个模型同 groupId ⟹ 摆放/高亮/日志都分不清该动哪一个。
	// 判据本体在 mesh_cell_apply（可单测），这里只负责把失败翻成拒启动。
	if (auto unique = validateGroupIds(entries); !unique)
		throw std::runtime_error(unique.error());
	// 🔴 ctx 里放的是 `shared_ptr<const …>`，不是值本身。两条理由：
	// ① 消费侧（`main:cell_map` 的帧首 drain 闭包、交互驱动）要**跨帧**指着这张表，而 entt 的
	//    ctx 是 dense_map（元素内联、再 emplace 别的类型时会搬家）——放值就等于让消费侧押注
	//    "vector 的移动只搬堆缓冲"这种没人会去复核的语义。同文件 `EditorChannel` /
	//    `EditorUiLink` 的既有形态就是 shared_ptr 进 ctx，照它做。
	// ② const 让"装配期一次写入、之后只读"这条约束由类型兜住（改它 = 编译错，不是注释）。
	// 🔴 读数**从 ctx 里那份 catalog 打**，不从 `entries` 打：本函数原先是先
	// `std::move(entries)` 进 ctx、再 `logPlacementCatalog(entries)`，读的是**已搬空的**vector
	// ⟹ 村庄那轮端到端实测这一行恒打「资产目录 0 条（）」，而同一进程的池绑定行明明列着
	// asset=1..9（历史 P3-village 读数见 git 提交记录）。目录建没建成功只有这一行
	// 能证明，读数说谎比没有读数更坏（会被读成"sidecar 一行都没生效"）。先建 shared_ptr、
	// 后出声 = 日志与 ctx 是同一份对象，结构上不可能再不一致。
	auto catalog = std::make_shared<const PlacementAssetCatalog>(
		PlacementAssetCatalog{.entries = std::move(entries)});
	registry.ctx().emplace<std::shared_ptr<const PlacementAssetCatalog>>(catalog);
	logPlacementCatalog(catalog->entries);
}

}  // namespace Knodax
