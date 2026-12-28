module;
#include <entt/entt.hpp>  // 启动流 helper 签名含 entt::registry（auditShadowLod 的逐资产视图）

// 入口模块 main 的分区实现单元（module main:shadow_lod;）——★18-B2 阴影簇路径**选级表**的装配半区。
//
// ## 为什么这是一条缝（判据 = 数据流与输入面，不是「哪个文件有空位」）
// main:meshlet_tables 的两张表吃的输入面不同、生命周期阶段也不同：
//   · 区间表 ClusterRangeTable = 「产物 → 一实例一区间」，与 D 无关，只跑一遍逐产物扫描；
//   · 选级表 MeshletShadowLodTable = 「产物 × 选级 D → 一实例**两套**区间」（远级 c1..c3 一套、
//     近级 c0 一套），近/远不同档时逐产物要扫**两遍**、成本表要打**两张**、落表要多一套反查表。
// 也就是说本半区的额外复杂度全部来自「同一份产物按不同 D 重复扫」这一件事，与区间表的
// 「scanClusterRanges + 身份对账」失效形态无一条重合。拆前实测 main:meshlet_tables 441/500 代码行，
// 近级分立这一步还会把它顶到 500 以上（先例 = 同目录 main_shadow_proxy.cppm 的拆出理由）。
//
// 🔴 **不**拆走的是「落表那个 MeshRef 循环」：调用方（main:meshlet_tables::wireClusterRangeTable）
// 的循环里同一次同时落两张表，一致性（LOD 的 start 是相对区间表 base 的偏移）由**构造**成立，
// 而不是两处各算再对账。本单元只暴露「扫描 / 落一个槽 / 对账生效」三个入口，循环留在调用方。
//
// 职责边界：
//   main:meshlet_tables = 簇区间表（ClusterRangeTable）+ 落表循环 + 设备发射规格闸门 + 剔除项表；
//   本单元 = 阴影选级表（MeshletShadowLodTable）的逐模型扫描 / 成本表日志 / 逐资产对账 / 生效；
//   main:shadow_proxy = 阴影代理钉段表（ShadowProxyTable）+ texel 门读数表。
module main:shadow_lod;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxlogger;
import scene_context;  // MeshRef / MaterialRef（auditShadowLod 的逐资产视图）
import meshlet_asset;  // MeshletAsset（scanMeshletLod 的只读产物视图）
import meshlet_ranges;  // MeshletRangeScan（🔴 与区间表**同一份**扫描，由调用方传进来）
import meshlet_lod;  // scanMeshletLod / MeshletLodScan / MeshletShadowLodTable
import meshlet_cull_types_generated;  // kSlotsPerCluster（×2 口径的规格常量，反射生成）
import asset_table;    // AssetTable（auditShadowLod 读 shadowPipelineIndex / shadowMeshletPipelineIndex / doubleSided）
import runtime_config;  // RuntimeConfig（meshletShadowLod / meshletShadowLodNear / meshletShadowLodFallback）

namespace Knodax {
namespace {

/**
 * 配置枚举 → 选级模块枚举（★18-B2；映射住在装配层的**唯一一处**——配置层不 import
 * meshlet_lod 的契约 → MeshletLodFallbackMode 注释；显式 switch，加第三档编译期即点名）。
 */
MeshletLodFallback toLodFallback(MeshletLodFallbackMode mode) {
	switch (mode) {
	case MeshletLodFallbackMode::l0:
		return MeshletLodFallback::l0;
	case MeshletLodFallbackMode::deepest:
		break;
	}
	return MeshletLodFallback::deepest;
}

/**
 * 两级 D（★18-B2 近级分立）：远级 c1..c3 与近级 c0 各一枚。
 *
 * 「-1 = 继承」只在这里落一次（`fromConfig`），往下每个消费者看到的都是两个**具体档**。
 * 同档 ⟹ 只扫一遍、只打一张成本表、表里两套字段同值 ⟹ 与只有 `start/count` 的时代逐位同。
 */
struct ShadowLodLevels {
	uint32_t far = 0;   ///< `meshlet.shadow_lod`（级联 c1..c3）
	uint32_t near = 0;  ///< `meshlet.shadow_lod_near`（级联 c0；缺省时 == far）
	/** 分立 = 需要第二遍扫描 + 第二张成本表 + 半切护栏。 */
	bool split() const { return near != far; }
	/** 有效近级 D：配置 ≥ 0 用它，否则（含 -1 与其余负数）继承远级。 */
	static ShadowLodLevels fromConfig(const RuntimeConfig& cfg) {
		const uint32_t far = static_cast<uint32_t>(cfg.meshletShadowLod);
		return ShadowLodLevels{far,
			cfg.meshletShadowLodNear >= 0 ? static_cast<uint32_t>(cfg.meshletShadowLodNear) : far};
	}
};

/**
 * 把 §18.2 成本表打成常驻日志（★18-B2；§18.6 判据 6：一次性读数变启动输出，真产物锚
 * D=5 deepest = 2,566 簇 / 144,448 三角 / 5.100%）。独立成函数只为把嵌套层级从
 * 逐模型扫描里挪出去（认知复杂度红线），不做缓存、不产生副作用。
 * @param levelD 本表自己的档（"← 当前生效"那一行按它标）
 * @param label  表头档位标签：分立时 `"far"` / `"near(c0)"` 两张表（两行头都含「阴影 LOD 成本表」，
 *          grep 得到）；同档时 `"far=near(c0)"` 且**只打一张** = 与改前同样的日志形状
 */
void reportShadowLodCostTable(const std::string& file, const MeshletLodScan& scan,
	uint32_t levelD, const RuntimeConfig& cfg, std::string_view label) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	logger->info("meshlet: 阴影 LOD 成本表（★18-B2，§18.2 常驻机器版）**档={}** ← {} D={} fallback={} "
				 "maxLevelInProduct={} l0Clusters={} l0Triangles={}",
		label, file, levelD,
		cfg.meshletShadowLodFallback == MeshletLodFallbackMode::l0 ? "l0" : "deepest",
		scan.maxLevelInProduct, scan.l0Clusters, scan.l0Triangles);
	for (const auto& row : scan.costTable) {
		const double pct = scan.l0Triangles != 0
		                       ? 100.0 * static_cast<double>(row.triangles)
		                             / static_cast<double>(scan.l0Triangles)
		                       : 0.0;
		logger->info("meshlet:   D={} clusters={} triangles={} 占L0={:.3f}%{}", row.level,
			row.clusters, row.triangles, pct, row.level == levelD ? "  ← 当前生效" : "");
	}
}

/**
 * 单个模型的远级扫描 + 近级扫描（★18-B2；失败 = 已打 WARNING 并返回 false，调用方整表不建）。
 *
 * 近级两条路径（判据 = `levels.split()`）：
 *  · **同档** = 不扫第二遍（省启动时间），近级反查条目直接指回远级 perPrim；
 *  · **分立** = 同一份 (asset, ranges) 输入换 levelD 再扫一遍（五条产物不变量随之重跑 = 近级
 *    那份也有结构护栏），并另打一张成本表。
 */
bool scanShadowLodOneModel(const UploadedModel& um, const MeshletAsset& product,
	const MeshletRangeScan& ranges, ShadowLodLevels levels, MeshletLodFallback fallback,
	const RuntimeConfig& cfg, ShadowLodScans& out) {
	auto* logger = KDXLogger::getInstance();
	auto far = scanMeshletLod(product, ranges, levels.far, fallback);
	if (!far) {
		if (logger)
			logger->warn("meshlet: 阴影 LOD 选级扫描失败 {}：{} —— 阴影 LOD 停用（c1..c3 保持旧路径）",
				um.file, far.error());
		return false;
	}
	const auto [stored, inserted] = out.byFile.emplace(um.file, std::move(*far));
	(void)inserted;  // 每个 file 只出现一次（assets.models 已按 file 去重）
	for (size_t p = 0; p < stored->second.perPrim.size(); ++p)
		out.lodOfAsset.emplace(um.assetIds[p], &stored->second.perPrim[p]);
	out.drawnClusters += stored->second.drawnClusters;
	out.l0Clusters += stored->second.l0Clusters;
	out.l0Triangles += stored->second.l0Triangles;
	out.fallbackPrims += stored->second.fallbackPrimCount;
	reportShadowLodCostTable(um.file, stored->second, levels.far, cfg,
		levels.split() ? "far" : "far=near(c0)");
	if (!levels.split()) {
		// 同档：近级复用远级结果。**画两遍就计两遍** —— 与实例视图 sumClusters += count+nearCount
		// 同一条口径，只算一侧 ⟹ Σ簇数对账（判据 6）会假红。
		out.drawnClusters += stored->second.drawnClusters;
		for (size_t p = 0; p < stored->second.perPrim.size(); ++p)
			out.nearLodOfAsset.emplace(um.assetIds[p], &stored->second.perPrim[p]);
		return true;
	}
	auto near = scanMeshletLod(product, ranges, levels.near, fallback);
	if (!near) {
		if (logger)
			logger->warn("meshlet: 阴影 LOD **近级**选级扫描失败 {}：{} —— 阴影 LOD 停用（近/远同生共死："
						 "只留一半 = 半切，c0 会静默回落远级而日志上读不出来）",
				um.file, near.error());
		return false;
	}
	const auto [nearStored, nearInserted] = out.nearByFile.emplace(um.file, std::move(*near));
	(void)nearInserted;  // 同上，每个 file 只出现一次
	for (size_t p = 0; p < nearStored->second.perPrim.size(); ++p)
		out.nearLodOfAsset.emplace(um.assetIds[p], &nearStored->second.perPrim[p]);
	out.drawnClusters += nearStored->second.drawnClusters;
	reportShadowLodCostTable(um.file, nearStored->second, levels.near, cfg, "near(c0)");
	return true;
}

/** 阴影 LOD 逐资产对账的四个计数（口径 → auditShadowLod）。 */
struct ShadowLodCoverage {
	uint32_t gated = 0;        ///< 会切的（旧路径出阴影 draw 且四条判据全满足）
	uint32_t doubleSided = 0;  ///< 因 doubleSided 不切的（产物无背面副本，§16.2）
	uint32_t noProduct = 0;    ///< 因无簇产物不切的（shadowMeshletPipelineIndex = kInvalid）
	/// 🔴 有 shadowMeshletPipelineIndex 却 count == 0 / 表缺位 / 槽越界 = 烘焙侧与表侧分家
	uint32_t mismatch = 0;
};

/**
 * 阴影 LOD 的**逐资产对账**（★18-B2 步骤④，形态 = auditMeshletSwitch：把「半切」挡在生效
 * 之前，而不是靠人读日志）。对账范围只含「旧路径真的会出阴影 draw」的图元——守卫取
 * collectShadowCasters 的前两条（shadowPipelineIndex 有效 + 非 blend）。第四个计数非 0 =
 * 烘焙侧（bakeShadowMeshletEntries 按产物逐 prim 写回）与表侧（scanMeshletLod）分家 ⟹
 * 那几条 draw 静默走旧管线，画面可能逐位不变而「LOD 生效」的结论是假的。
 * 🔴 doubleSided 判据与 collectShadowCasters / makeOpaqueCall / auditMeshletSwitch **同一条、
 * 四处必须同步改**（§16.2：产物里没有 loader 复制的背面副本）。
 * ⚠ 判据只看**远级** `count`（那才是「这张表有没有这个槽」的口径）；近级那一半的分家是另一件事，
 * 由 guardShadowLodHalfSplit 出声（不停用：c0 回落远级 = 本键缺省的已验证形态，画面不会错）。
 */
ShadowLodCoverage auditShadowLod(entt::registry& registry, const AssetTable& assets,
	const MeshletShadowLodTable* table) {
	ShadowLodCoverage cov;
	registry.view<MeshRef, MaterialRef>().each([&](const MeshRef& meshRef,
		const MaterialRef& matRef) {
		const auto& asset = assets.get(meshRef.asset);
		const auto& mat = assets.getMaterial(matRef.material);
		if (asset.shadowPipelineIndex == kInvalidPipelineIndex || mat.isTransparent())
			return;  // 旧路径本就不出阴影 draw（同 collectShadowCasters 守卫，算进 mismatch = 误杀）
		if (asset.shadowMeshletPipelineIndex == kInvalidPipelineIndex) {
			++cov.noProduct;
			return;  // 无簇产物 / 本档关 / 多产物回落 = 不切
		}
		if (mat.doubleSided) {
			++cov.doubleSided;
			return;  // 🔴 正确性闸门（与 collectShadowCasters 同一条判据）
		}
		const bool switchable = table != nullptr && meshRef.objectSlot < table->bySlot.size()
		                        && table->bySlot[meshRef.objectSlot].count > 0;
		if (switchable)
			++cov.gated;
		else
			++cov.mismatch;
	});
	return cov;
}

/**
 * 近级半切护栏（★18-B2 装配期）：分立档下落表出现「远级 count>0 而近级 nearCount==0」= 半切。
 *
 * 为什么不停用整张表（上面 auditShadowLod 的 mismatch 那条是停用）：这种形态下 c0 走**远级**区间，
 * 而那正是「本键缺省」时的已验证行为 ⟹ 画面不会错，错的只是「把近级单独调细」这件事没生效
 * = 一次静默空开关，出声即可（与「键配了没人读」那一族同级）。但**很多槽**都这样 = 近级 fill
 * 整段写漏了，所以消息里同时给半切槽数与可切槽数。
 */
void guardShadowLodHalfSplit(const ShadowLodFill& fill, ShadowLodLevels levels,
	const RuntimeConfig& cfg) {
	if (fill.nearHoles == 0 || !levels.split())
		return;  // 同档时近级指针**就是**远级那份（同一个 perPrim），两条字段由构造相等
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("meshlet: 阴影 LOD 近级**半切** —— {}/{} 个可切槽远级有簇而近级簇数 = 0"
					 "（shadow_lod={} shadow_lod_near={}）：这些槽的 c0 按「未填 = 跟随远级」回落远级"
					 "区间，画面仍是已验证形态，但**近级分立没生效**。槽数很多 = fillShadowLodSlot / "
					 "近级扫描写漏了，别把它读成「这台机器不需要细近级」",
			fill.nearHoles, fill.filled, cfg.meshletShadowLod, cfg.meshletShadowLodNear);
}

/**
 * 生效后的三条常驻输出（★18-B2；§18.6 判据 6 把一次性读数变成启动日志）。独立成函数只为把
 * 嵌套层级从 activateShadowLodTable 挪出去（认知复杂度红线 = 15），**不产生任何判定**：
 * 走到这里表已经 emplace 完了，本函数只负责「读日志的人能不能判断这一档到底生效了什么」。
 */
void logShadowLodActivation(const ShadowLodCoverage& cov, const ShadowLodFill& fill,
	const ShadowLodScans& scans, const RuntimeConfig& cfg, uint64_t sumTasks, uint64_t maxTasks,
	uint32_t maxGroupsX) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	const int32_t nearD = cfg.meshletShadowLodNear >= 0 ? cfg.meshletShadowLodNear
	                                                   : cfg.meshletShadowLod;
	logger->info("meshlet: 阴影远级联 LOD 生效（★18-B2，消费者 = shadow_meshlet.mesh.slang，选级偏移走 "
				 "push，零 scene data 变更）—— 四级同源（可切即切，**含 c0**）：每 object 画 "
				 "min(D, 自身最深级) 连续子区间；D_far(c1..c3)={} D_near(c0)={}{}；可切图元 {} "
				 "doubleSided 不切 {} 无簇产物 {}（blend 图元不投影，不计入）",
		cfg.meshletShadowLod, nearD,
		nearD == cfg.meshletShadowLod ? "（同档 = 继承 shadow_lod）" : "（**分立**）",
		cov.gated, cov.doubleSided, cov.noProduct);
	logger->info("meshlet: 阴影 LOD 启动对账 —— Σ簇数(实例视图, 远+近)={} Σ簇数(扫描视图, 远+近)={} "
				 "Σtask={}（= {} × 实例视图，×2 唯一真相源 = meshletTaskCount）；单 draw 最大簇数={}"
				 "（远/近取严）最大task={} vs maxMeshWorkGroupCount.x={}；l0Clusters={} l0Triangles={} "
				 "（锚 27487 / 2832120）；回落 prims={}（远级 D 超自身最深级）",
		fill.sumClusters, scans.drawnClusters, sumTasks, kSlotsPerCluster, fill.maxClusters,
		maxTasks, maxGroupsX, scans.l0Clusters, scans.l0Triangles, scans.fallbackPrims);
	if (cov.gated == 0)
		logger->warn("meshlet: 阴影 LOD 生效但**零图元可切**（可切槽全部撞上 doubleSided？）—— 本档与门关"
					 "逐位相同，阳性对照必须另外跑");
}

}  // namespace

/**
 * 定义（接口声明与「为什么这两步之间还留着调用方的落表循环」→ main.cppm）。
 * 近级分立时逐模型多扫一遍（`scanMeshletLod` 的五条产物不变量随之重跑）+ 多打一张成本表。
 */
bool wireShadowLodScans(const UploadedAssets& assets, const MeshletAssetStore& meshlets,
	const std::map<std::string, MeshletRangeScan>& scans, const RuntimeConfig& cfg,
	ShadowLodScans& out) {
	const ShadowLodLevels levels = ShadowLodLevels::fromConfig(cfg);
	const MeshletLodFallback fallback = toLodFallback(cfg.meshletShadowLodFallback);
	for (const auto& um : assets.models) {
		auto product = meshlets.byFile.find(um.file);
		if (product == meshlets.byFile.end())
			continue;  // 该模型旁没有簇产物（区间扫描同样跳过，不重复出声）
		auto range = scans.find(um.file);
		if (range == scans.end())
			continue;  // 该模型在区间扫描阶段已回落（scanOneModel 已打过 WARNING）
		if (!scanShadowLodOneModel(um, product->second, range->second, levels, fallback, cfg, out))
			return false;  // 已出声
	}
	return true;
}

/**
 * 定义（接口声明 → main.cppm）。一次同时落远级与近级两套区间 + 三个聚合量。
 */
void fillShadowLodSlot(const ShadowLodScans& scans, uint32_t assetId, uint32_t objectSlot,
	MeshletShadowLodTable& table, ShadowLodFill& fill) {
	auto lod = scans.lodOfAsset.find(assetId);
	if (lod == scans.lodOfAsset.end())
		return;  // 该资产无选级条目（无产物 / 扫描回落）= 全 0 条目 = 不切（合法形态，不是错误）
	// 近级反查与远级**同生共死**（scanShadowLodOneModel 两档都保证这点）；真缺位时取远级条目
	// = 「同档」的写法（比让 c0 发一条空 draw 好），而缺位本身会被下面的半切探针数出来。
	auto near = scans.nearLodOfAsset.find(assetId);
	const MeshletLodPrimRange* nearPrim = near == scans.nearLodOfAsset.end() ? lod->second : near->second;
	auto& e = table.bySlot[objectSlot];
	e = MeshletShadowLodTable::Entry{
		.start = lod->second->start,
		.count = lod->second->count,
		.nearStart = nearPrim->start,
		.nearCount = nearPrim->count,
	};
	fill.sumClusters += e.count + e.nearCount;
	fill.maxClusters = std::max(fill.maxClusters, std::max(e.count, e.nearCount));
	if (e.count > 0)
		++fill.filled;
	// 🔴 半切探针：远级有簇、近级没有（近级扫描或映射写漏）⟹ 采集侧的「未填 = 跟随远级」会把
	// c0 静默拉回远级 D，而生效 INFO 上的 D_near 读起来像生效了。出声交 guardShadowLodHalfSplit。
	if (e.count > 0 && e.nearCount == 0)
		++fill.nearHoles;
}

/**
 * 定义（接口声明与「任一步不过 = 不 emplace」的理由 → main.cppm）。
 * @param maxGroupsX 设备 `maxMeshWorkGroupCount[0]`（由调用方从 `MeshletDeviceFit` 取；
 *        🔴 本单元因此**不认识设备**，只吃一个读数 = 规格查询不重复、也不漏进这条缝下面）
 */
void activateShadowLodTable(entt::registry& registry, MeshletShadowLodTable&& table,
	const ShadowLodScans& scans, const ShadowLodFill& fill, const AssetTable& assetTable,
	const RuntimeConfig& cfg, uint32_t maxGroupsX) {
	auto* logger = KDXLogger::getInstance();
	const auto cov = auditShadowLod(registry, assetTable, &table);
	if (cov.mismatch != 0) {
		if (logger)
			logger->warn("meshlet: 阴影 LOD 停用 —— {}/{} 个阴影图元有阴影簇管线条目却选级簇数 = 0（选级表缺位 "
						 "/ 槽越界）：切了会退化成「半切」（那几条 draw 静默走旧管线），画面可能逐位不变而结论是"
						 "假的 —— 本跑保持旧阴影路径",
				cov.mismatch, cov.gated + cov.mismatch);
		return;
	}
	// Σtask == 2 × Σ簇数 的机器对账（§18.6 判据 6）：实例视图（落表循环）vs 扫描视图（逐模型
	// 合计）。🔴 两侧同口径 = **远级 + 近级**都算进去（★18-B2；只算一侧 ⟹ 另一侧的字段落漏
	// 会变成两边同时少一份、对账恒真的假绿）。×2 取反射规格常量（与 meshletTaskCount 同源）。
	const uint64_t sumTasks = static_cast<uint64_t>(kSlotsPerCluster) * fill.sumClusters;
	if (fill.sumClusters != scans.drawnClusters && logger)
		logger->warn("meshlet: 阴影 LOD Σ簇数对账不符 —— 实例视图(远+近) {} vs 扫描视图(远+近) {}"
					 "（Σtask = {} = {} × 实例视图）"
					 "—— 落表循环与扫描分家（漏落 / 重落；场景若有 multi-instance，差值属预期，先核实例数）",
			fill.sumClusters, scans.drawnClusters, sumTasks, kSlotsPerCluster);
	// 单 draw task 上限（§18.6 判据 6：per-object 最大 task < 派发上限）。超了 = **停用**而不是
	// 降级：drawMeshTasksEXT 的 X 越 maxMeshWorkGroupCount.x 不是「少画」，是无效调用/UB。
	const uint64_t maxTasks = static_cast<uint64_t>(kSlotsPerCluster) * fill.maxClusters;
	if (maxTasks > maxGroupsX) {
		if (logger)
			logger->warn("meshlet: 阴影 LOD 停用 —— 单 draw 最大簇数 {} × {} = task {} 超设备派发上限 "
						 "maxMeshWorkGroupCount.x = {} —— 本跑保持旧阴影路径",
				fill.maxClusters, kSlotsPerCluster, maxTasks, maxGroupsX);
		return;
	}
	if (fill.filled == 0) {
		// 门开了、产物也在，却零槽可切 = 本档与门关逐位相同（静默空开关是本项目反复踩的形态）。
		if (logger)
			logger->warn("meshlet: 阴影 LOD 生效但**零槽可切**（选级表全零）—— 本档与门关逐位相同，"
						 "阳性对照必须另外跑");
		return;
	}
	registry.ctx().emplace<MeshletShadowLodTable>(std::move(table));
	// ★18-B2 近级分立半切护栏（判据与「为什么只出声不停用」→ guardShadowLodHalfSplit）
	guardShadowLodHalfSplit(fill, ShadowLodLevels::fromConfig(cfg), cfg);
	logShadowLodActivation(cov, fill, scans, cfg, sumTasks, maxTasks, maxGroupsX);
}

}  // namespace Knodax
