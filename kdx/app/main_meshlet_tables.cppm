module;
#include <entt/entt.hpp>
#include <fmt/format.h>

// 入口模块 main 的分区实现单元（module main:meshlet_tables;）——簇化轴装配层的**建表**半区。
// 为什么从 main:meshlets 拆出（★18-B2）：阴影远级联 LOD 的选级表必须与簇区间表**同一份扫描、
// 同一个 MeshRef 落表循环**建出（LOD start 是相对区间表 base 的偏移，一致性是构造出来的，
// 不是两处各算再对账），而 main_meshlets.cppm 已在 500 行代码红线。职责边界：
//   本单元 = ★1-a1i 簇区间表（ClusterRangeTable）+ 那个落表循环本身 + ★1-a2-i 剔除项表
//            + 设备发射规格核对（两条簇路径共用的闸门）；
//   main:shadow_lod = ★18-B2 阴影选级表（MeshletShadowLodTable）的逐模型扫描 / 成本表日志 /
//            逐资产对账 / 生效（★18-B2 近级分立这一步自本单元拆出：近/远两档 D 让选级表要
//            逐产物扫两遍、成本表打两张、落表多一套反查表，而区间表那半区一行都不改；
//            拆后实测本单元 223/500 代码行，判据 → main_shadow_lod.cppm 文件头）；
//   main:shadow_proxy = N10 P2 阴影代理钉段表（ShadowProxyTable）+ texel 门读数表；
//   main:meshlets = 簇 buffer 描述符 / 管线条目烘焙 / switch 原位取代 / cull 生效。
// 🔴 落表循环**不留给 main:shadow_lod**（那边只暴露「扫描 / 落一个槽 / 对账生效」三个入口）：
// 循环在这里 ⟹ 两张表由同一次 MeshRef 遍历、同一份 scans 派生，一致性由构造成立。
module main:meshlet_tables;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxlogger;
import kdxvk;      // vk::raii::PhysicalDevice / MeshShaderPropertiesEXT（设备发射规格查询）
import vk_device;     // DeviceContext（只读物理设备属性）
import scene_context;  // MeshRef（asset / objectSlot）+ NextObjectSlot（实例矩阵槽计数）
import meshlet_asset;  // MeshletAsset（只读视图：prims 身份字段）
import meshlet_ranges;  // scanClusterRanges / MeshletRangeScan / ClusterRangeTable / MeshletCullItemTable
import meshlet_lod;  // MeshletShadowLodTable（★18-B2；扫描/对账本体在 main:shadow_lod）
import meshlet_cull_types_generated;  // kSlotsPerCluster / kTaskTris / kMeshletMax*（规格常量，反射生成）
import meshlet_hand;  // traverseClusterHandedness（★0.5-c 真产物统计锚：UV 手性 CPU 参考）
import scene_forward_types_generated;  // ObjectClusterRange（scene data 表条目，反射生成）
import asset_table;    // AssetTable（转交给 activateShadowLodTable 的入参；逐资产对账本体在 main:shadow_lod）
import runtime_config;  // RuntimeConfig（meshletShadowLod / meshletShadowLodFallback / meshletCull）
import meshlet_cull_service;  // MeshletCullService（★1-a2-i 剔除项就地上传）
import gltf_loader;    // GltfModel/GltfPrimitive（逐 primitive 风格派生 + 身份对账）

namespace Knodax {
namespace {

/**
 * 扫描期三个**统计锚**的合计（★1-a1i 判据 5：装配日志里的这三个数必须与
 * `docs/mdi_plan.md` §10.1 的真产物实测一致 = 1591 / 61518 / 27487）。
 * 它们是「扫描实现与真产物结构对得上」的唯一常驻证据——合成小产物只验逻辑，验不出真形态。
 */
struct RangeTotals {
	uint64_t primRanges = 0;    ///< Σ 逐 prim 区间条数（= Σ primCount）
	uint64_t clusters = 0;      ///< Σ 全表簇数（= Σ clusterCount）
	uint64_t l0Clusters = 0;    ///< Σ L0 簇数（= Σ 逐 prim L0 前缀长度）
};

/**
 * 产物 prim 表与模型 primitive 的**身份对账**（顺序漂移的探测器）。
 *
 * 两侧都是 tinygltf 的 glb material 下标：写侧 `glb_source.cpp` 取 `prim.material`
 * （无材质 = 0xFFFFFFFF），读侧 `gltf_loader` 取 `GltfPrimitive::materialIndex`
 * （无材质 = -1），且**两侧都是 `meshes[].primitives[]` 展平序**（写侧注释明写
 * 「枚举序 = meshes[].primitives[] 展平，不是节点序」）。区间表按 prim 下标索引，
 * 一旦两侧枚举序分家，画出来的就是「A 的簇配 B 的材质」——**图像静默错、不报错**。
 * 数数（primCount == primitive 数）挡不住「同数不同序」，这条能。
 * @return nullopt = 对得上；有值 = 可直接打进 WARNING 的不符描述
 */
std::optional<std::string> primIdentityMismatch(const MeshletAsset& product,
                                                const UploadedModel& model) {
	for (size_t p = 0; p < product.prims.size(); ++p) {
		const uint32_t packed = product.prims[p].material;
		const int32_t loaded = model.model->primitives[p].materialIndex;
		const uint32_t expected = loaded < 0 ? 0xFFFFFFFFu : static_cast<uint32_t>(loaded);
		if (packed != expected)
			return fmt::format("prim {} 的 material 身份不符（产物 {} vs 模型 {}）—— "
			                   "产物与模型的 primitive 枚举序分家",
				p, packed, loaded);
	}
	return std::nullopt;
}

/**
 * 单模型的簇区间扫描 + 两道对账（任何一道不过 → WARNING 出声 + 返回 nullopt 回落）。
 *
 * 三种失败形态各有**不同**的 WARNING（读日志即可归因）：① 四条产物不变量被违反（错误串来自
 * `scanClusterRanges`，自带 `invariant N` 前缀）；② prim 数与模型 primitive 数不符；
 * ③ prim 的 material 身份对不上（同数不同序）。
 * @param um 已上传模型（`assetIds` 与 prim 下标对齐、`model->primitives` 是身份对账的另一侧）
 * @param product 该模型路径旁的簇产物（★0-b2 已加载并校验过字节流）
 * @return 逐 prim 区间 + 统计锚；失败 = nullopt（本函数已打过 WARNING，调用点不再出声）
 */
std::optional<MeshletRangeScan> scanOneModel(const UploadedModel& um,
                                             const MeshletAsset& product) {
	auto* logger = KDXLogger::getInstance();
	auto scanned = scanClusterRanges(product);
	if (!scanned) {
		if (logger)
			logger->warn("meshlet: 簇区间扫描失败 {}：{} —— 该模型回落现行路径（不写簇区间表）",
				um.file, scanned.error());
		return std::nullopt;
	}
	if (scanned->perPrim.size() != um.assetIds.size()) {
		if (logger)
			logger->warn("meshlet: 簇区间表与模型 primitive 数不符 {}：产物 {} prim vs 模型 "
			             "{} primitive —— 回落现行路径",
				um.file, scanned->perPrim.size(), um.assetIds.size());
		return std::nullopt;
	}
	if (auto mismatch = primIdentityMismatch(product, um); mismatch) {
		if (logger)
			logger->warn("meshlet: {} —— 回落现行路径", mismatch.value());
		return std::nullopt;
	}
	return std::move(*scanned);
}

/**
 * 真产物统计锚（★0.5-c 判据 4）：UV 手性 CPU 参考对全表跑 L0，INFO 一条。
 *
 * 两个数**互为探测器**：
 * · `total == header.l0TriangleCount` —— 遍历恰好覆盖 L0、不重不漏（寻址口径 + L0 判据对）；
 * · `negative` 对账 packer 在**源 glb** 上独立量的逐三角读数（bistro = 2,322,319 / 82.00%）——
 *   两个同时对上 = 「寻址 + UV 忠实（池内 uv 是源字节拷贝）+ 公式与 loader 同式」三者同时成立。
 * 任一不符打 WARNING 不出声 = 静默放过；本路径是诊断（门开才走），失败不影响现行渲染。
 */
void reportHandAnchor(const MeshletAsset& product) {
	auto* logger = KDXLogger::getInstance();
	auto hand = traverseClusterHandedness(product, 0, product.header.clusterCount,
		MeshletHandFilter::kL0Only, false);
	if (!hand) {
		if (logger)
			logger->warn("meshlet: UV 手性 CPU 参考遍历失败：{} —— 不影响现行路径", hand.error());
		return;
	}
	if (hand->total != product.header.l0TriangleCount) {
		if (logger)
			logger->warn("meshlet: UV 手性遍历未恰好覆盖 L0：total={} vs header.l0TriangleCount={} "
			             "—— 不重不漏判据失效",
				hand->total, product.header.l0TriangleCount);
		return;
	}
	const double pct = hand->total != 0
	                       ? 100.0 * static_cast<double>(hand->negative) /
	                             static_cast<double>(hand->total)
	                       : 0.0;
	if (logger)
		logger->info("meshlet: UV 手性 CPU 参考（L0）total={} negative={} ({:.2f}% negative) "
		             "l0TriangleCount={}",
			hand->total, hand->negative, pct, product.header.l0TriangleCount);
}

/**
 * 逐模型扫簇区间，收「mesh 资产 id → 区间」查表 + 三个统计锚（口径与回落策略 → scanOneModel）。
 *
 * @param scans 稳定存储（std::map 节点不搬家 ⟹ 区间指针在装配后仍然有效）
 * @param rangeOfAsset 输出：mesh 资产 id → 该 prim 的区间（下一步按 MeshRef 落到 objectSlot）
 * @param totals 输出：三个统计锚的合计（只累加**通过**的模型）
 */
void scanModelRanges(const UploadedAssets& assets, const MeshletAssetStore& meshlets,
                     std::map<std::string, MeshletRangeScan>& scans,
                     std::unordered_map<uint32_t, const MeshletPrimRange*>& rangeOfAsset,
                     RangeTotals& totals) {
	auto* logger = KDXLogger::getInstance();
	for (const auto& um : assets.models) {
		auto product = meshlets.byFile.find(um.file);
		if (product == meshlets.byFile.end())
			continue;  // 该模型旁没有簇产物（门开但缺产物 = 加载期已打过 INFO，此处不重复）
		auto scanned = scanOneModel(um, product->second);
		if (!scanned)
			continue;
		const auto [stored, inserted] = scans.emplace(um.file, std::move(*scanned));
		(void)inserted;  // 每个 file 只出现一次（assets.models 已按 file 去重）
		for (size_t p = 0; p < stored->second.perPrim.size(); ++p)
			rangeOfAsset.emplace(um.assetIds[p], &stored->second.perPrim[p]);
		totals.primRanges += stored->second.perPrim.size();
		totals.clusters += stored->second.totalClusters;
		totals.l0Clusters += stored->second.totalL0Clusters;
		if (logger)
			logger->info("meshlet: 簇区间扫描 {} ← prims={} clusters={} l0Clusters={}",
				um.file, stored->second.perPrim.size(), stored->second.totalClusters,
				stored->second.totalL0Clusters);
		reportHandAnchor(product->second);  // ★0.5-c 统计锚（total/negative 判据 → 函数注释）
	}
}

/** ★18-B2 阴影 LOD 前置三步的产出（判据 → wireShadowLodPrelude）。 */
struct ShadowLodPrelude {
	bool alive = false;       ///< 这张表还活不活（门关 / 设备规格不够 / 扫描失败 = 只关这一张）
	uint32_t maxGroupsX = 0;  ///< 设备 `maxMeshWorkGroupCount[0]`（交给 main:shadow_lod 对账的读数）
};

/**
 * 阴影 LOD 前置三步（★18-B2 步骤①②③：门关早退 → 设备发射规格闸门 → 同一份 scans 逐模型选级，
 * 近/远两档 D 时逐模型扫两遍）。
 *
 * 独立成函数的唯一理由 = 把一层嵌套从 `wireClusterRangeTable` 里挪出去（认知复杂度红线 15，
 * 实测内联形态 16；先例 = 同文件 `warnIfMeshletDeviceUnfit` 那条注释写的同款处置）。
 * 🔴 不产生新判据：三道早退与拆前逐条同形；`alive` 为假只关 LOD 这一张表，ClusterRangeTable
 * 照建（β-1 自己的设备闸门在 wireMeshletSwitch，两条路径互不连坐）。
 * `maxGroupsX` 在这里取一次、当**读数**交给对账 ⟹ `main:shadow_lod` 那半区不认识设备，
 * 也就不必把 kdxvk / vk_device 拖进那条缝下面。
 */
ShadowLodPrelude wireShadowLodPrelude(const UploadedAssets& assets, const MeshletAssetStore& meshlets,
	const std::map<std::string, MeshletRangeScan>& scans, const RuntimeConfig& cfg,
	const DeviceContext& device, ShadowLodScans& lodScans) {
	ShadowLodPrelude out;
	if (cfg.meshletShadowLod < 0)
		return out;  // 步骤①门关 = 零 ctx 零日志（近级键 meshlet.shadow_lod_near 在这道门外无消费者）
	const auto fit = checkMeshletDeviceFit(device.getPhysicalDevice());
	out.maxGroupsX = fit.maxMeshWorkGroupCountX;
	if (!fit.ok) {
		warnIfMeshletDeviceUnfit(device);  // 出声只在这一处（它自带完整规格读数）
		return out;
	}
	out.alive = wireShadowLodScans(assets, meshlets, scans, cfg, lodScans);  // 失败已出声
	return out;
}

}  // namespace

// 🔴 `MeshletDeviceFit` 的**定义在 main.cppm**（跨分区共享：main:meshlets 的 switch 闸门与
// 本文件的阴影 LOD 闸门都读它的字段）——本文件只定义下面两个函数，勿在此重复定义结构体。

/**
 * 查询设备是否吃得下簇路径的**发射规格**（★1-a2-i；★18-B2 抬出匿名 namespace =
 * switch 与阴影 LOD 两条装配路径共用，声明 → main.cppm）。
 *
 * ## 为什么必须有这条（schema 与 source_check 都管不到的那一半）
 * `kMeshletMaxOutputVertices = 256` 是**本机实测下限的钉值**，不是设备保证。此前引擎
 * **从不运行期查询** `maxMeshOutputVertices`（全仓只出现在注释里），而 `kTaskTris = 85` 是
 * 硬编码、CPU 侧 task 数也按它算 ⟹ 换台 `maxMeshOutputVertices < 255` 的机器，mesh shader
 * 就是**越界写顶点输出**：不报错、不触发 VVL，只画垃圾或崩。`meshlet_spec_checks` 只能验
 * 「schema 与 shader 数值自洽 + 关系成立」，验不了「这台设备到底给多少」。
 *
 * ## 判据（三条，全部取反射生成的规格常量）
 * 去索引发射（§13.2 路 C）下每任务发射 `3 × kTaskTris` 个顶点、`kTaskTris` 个三角形，
 * 且 `[numthreads(kMeshletMaxWorkGroupInvocations)]` 要 ≤ `maxMeshWorkGroupInvocations`
 * （★M-3T-b 起该规格常量 = 128 = 三机最小值，NVIDIA 的硬上限；本机 256 也照样放行）。
 *
 * @param physicalDevice 待查询的物理设备（只读属性，不碰 device 创建）
 * @return 是否可用 + 上限值（供调用方出声与 LOD task 上限对账）
 */
MeshletDeviceFit checkMeshletDeviceFit(const vk::raii::PhysicalDevice& physicalDevice) {
	const auto props = physicalDevice.getProperties2<vk::PhysicalDeviceProperties2,
		vk::PhysicalDeviceMeshShaderPropertiesEXT>();
	const auto& mesh = props.get<vk::PhysicalDeviceMeshShaderPropertiesEXT>();
	MeshletDeviceFit fit;
	// 直接取属性值：vulkan.hpp 的包装里这三个字段是 **uint32_t**（C 结构 `VkPhysicalDevice...`
	// 里是 int32_t，C++ 包装已归一）⟹ 无需负值钳位，写钳位反而会因类型推导冲突编不过
	fit.maxOutputVertices = mesh.maxMeshOutputVertices;
	fit.maxOutputPrimitives = mesh.maxMeshOutputPrimitives;
	fit.maxWorkGroupInvocations = mesh.maxMeshWorkGroupInvocations;
	fit.maxMeshWorkGroupCountX = mesh.maxMeshWorkGroupCount[0];
	// 🔴 顶点判据是 **3×**：去索引下每个三角形发射它自己的 3 个私有顶点
	fit.ok = 3u * kTaskTris <= fit.maxOutputVertices
		&& kTaskTris <= fit.maxOutputPrimitives
		&& kMeshletMaxWorkGroupInvocations <= fit.maxWorkGroupInvocations;
	return fit;
}

/**
 * 规格不够就 warn 并返回 false（`wireMeshletSwitch` 与 ★18-B2 阴影 LOD 共用的闸门体；
 * 抽出来是为了让调用方保持早返回的扁平形态——内联进来会让它的认知复杂度越过 metrics 红线）。
 *
 * 停用而不是降级：不是「少画一块」，是回到一条已验证可用的路径。静默按不成立的规格发射
 * 是本项目最不能接受的失效形态（不报错、不触发 VVL，只在画面上留下解释不了的垃圾）。
 *
 * @param device 设备上下文（只读物理设备属性）
 * @return 设备吃得下 = true；false = 调用方必须停用簇路径、保持旧路径
 */
bool warnIfMeshletDeviceUnfit(const DeviceContext& device) {
	const auto fit = checkMeshletDeviceFit(device.getPhysicalDevice());
	if (fit.ok)
		return true;
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("meshlet: 簇路径停用（switch 与阴影 LOD 共用本闸门）—— 设备发射规格不够（maxMeshOutputVertices={} "
					 "需 ≥ 3×kTaskTris={}；maxMeshOutputPrimitives={} 需 ≥ {}；"
					 "maxMeshWorkGroupInvocations={} 需 ≥ {}）：去索引发射会越界写顶点输出，"
					 "本跑保持旧路径",
			fit.maxOutputVertices, 3u * kTaskTris, fit.maxOutputPrimitives, kTaskTris,
			fit.maxWorkGroupInvocations, kMeshletMaxWorkGroupInvocations);
	return false;
}

/**
 * 接口声明与完整口径 → main.cppm `wireClusterRangeTable`。本定义做六步：
 * 门早退 → 逐模型扫描（scanModelRanges）→ ★18-B2 阴影 LOD 前置（设备规格闸门 + 同一份扫描
 * 逐模型选级）→ 按 `MeshRef{asset → objectSlot}` **同一个循环**落两张表
 * （`ClusterRangeTable` + 局部的 `MeshletShadowLodTable`）→ ★1-a2-i 剔除项表 → LOD 对账生效
 * → N10 P2 阴影代理钉段表（独立档，共用同一份 scans）。
 *
 * 落表按 **mesh 资产 id** 反查（不是「注册序 + prim 序」）：同文件多实例各占一个 objectSlot、
 * 共享同一份区间，资产 id 反查天然实例无关，也不依赖 registerScene 的分配序。
 * 🔴 两张表同一个 MeshRef 循环、同一份扫描派生（LOD 的 start 是相对区间表 base 的偏移，
 * 一致性是构造出来的，不是两处各算再对账）；LOD 表**对账通过才 emplace**（存在即生效）。
 */
void wireClusterRangeTable(entt::registry& registry, const UploadedAssets& assets,
                           const MeshletAssetStore& meshlets, bool meshletAssets, bool meshletCull,
                           MeshletCullService* cullService, const AssetTable& assetTable,
                           const RuntimeConfig& cfg, const DeviceContext& device) {
	if (!meshletAssets)
		return;  // 门关 = 一行都不走（逐位不变构造性成立；表不建 ⟹ scene data 该区全 0）。
		         // 「shadow_lod ≥ 0 而 assets 关」的孤立组合自债-106 起由 gate_lint 启动期申报
		         // （meshlet.shadow_lod 规则）——原就近 warnIfShadowLodOrphaned 的判据是纯配置
		         // 组合，同一根因不许多处各喊一条（影子真相源），故随迁移删除。
	std::map<std::string, MeshletRangeScan> scans;
	std::unordered_map<uint32_t, const MeshletPrimRange*> rangeOfAsset;
	RangeTotals totals;
	scanModelRanges(assets, meshlets, scans, rangeOfAsset, totals);
	if (rangeOfAsset.empty())
		return;  // 没有任何模型通过扫描/对账：ctx 不建条目 ⟹ 执行器把该区写成全 0

	// ★18-B2 阴影远级联 LOD 前置（步骤①门关 = 零 ctx 零日志；步骤②设备发射规格——理由同
	// β-1：去索引发射会越界写顶点输出；步骤③同一份扫描逐模型选级 + 成本表常驻日志）。
	// lodAlive 为假只关 LOD 这一张表，ClusterRangeTable 照建（β-1 自己的设备闸门在
	// wireMeshletSwitch，两条路径互不连坐）。
	ShadowLodScans lodScans;
	const ShadowLodPrelude lod = wireShadowLodPrelude(assets, meshlets, scans, cfg, device, lodScans);
	const bool lodAlive = lod.alive;  // 只关 LOD 这一张表，ClusterRangeTable 照建（判据 → prelude）

	const uint32_t slotCount = registry.ctx().get<NextObjectSlot>().next;
	auto& table = registry.ctx().emplace<ClusterRangeTable>();
	table.bySlot.resize(slotCount);  // value-init = 全 0（无簇产物的实例留 count=0 条目）
	// 🔴 LOD 表先留**局部**，逐资产对账通过才 emplace（「存在即生效」→ MeshletShadowLodTable
	// 注释）；与区间表同一个落表循环、同一条 asset 反查路径。
	MeshletShadowLodTable lodTable;
	if (lodAlive)
		lodTable.bySlot.resize(slotCount);
	uint32_t filled = 0;
	ShadowLodFill lodFill;
	registry.view<MeshRef>().each([&](const MeshRef& meshRef) {
		auto hit = rangeOfAsset.find(meshRef.asset);
		if (hit == rangeOfAsset.end() || meshRef.objectSlot >= table.bySlot.size())
			return;
		table.bySlot[meshRef.objectSlot] = ObjectClusterRange{
			.base = hit->second->base,
			.count = hit->second->count,
			.l0Count = hit->second->l0Count,
			.cullBase = 0,  // ★1-a2-i：门开时由 buildClusterCullItems 就地改写，门关恒 0
		};
		++filled;
		if (lodAlive)
			fillShadowLodSlot(lodScans, meshRef.asset, meshRef.objectSlot, lodTable, lodFill);
	});
	// ★1-a2-i 逐簇剔除：建剔除项表 + 就地写 cullBase。门 `meshlet.cull` 关 = **根本不调**，
	// 于是 scene data 该区与 β-1 逐位同（cullBase 保持 0，mesh shader 也不读标志）——
	// 门关逐位不变的构造性保证，不靠"读了但结果一样"。
	if (meshletCull) {
		auto& items = registry.ctx().emplace<MeshletCullItemTable>();
		items = buildClusterCullItems(table);
		// 就地上传给 GPU 侧（cullBase 与 items 同生共死，见 main.cppm 声明）。服务缺位 =
		// 多产物回落（`wireMeshletBindings` 没建服务）⟹ 没有簇管线条目、mesh shader 根本不跑，
		// 表白扫但无害；出声是为了让「配置说开了而实际没跑」在日志里看得见。
		if (cullService)
			cullService->uploadItems(items.items);
		else if (auto* logger = KDXLogger::getInstance())
			logger->warn("meshlet: meshlet.cull 开但剔除服务未装配（多产物回落 / 无产物）—— "
						 "逐簇剔除不运行，本跑只有 CPU 侧实例级剔除");
		if (auto* logger = KDXLogger::getInstance())
			logger->info("meshlet: 逐簇剔除项表已装配（★1-a2-i，消费者 = meshlet_cull.comp.slang）"
						 "—— cullItems={}（应 == l0Clusters={}）",
					items.items.size(), totals.l0Clusters);
	}
	if (auto* logger = KDXLogger::getInstance())
		logger->info("meshlet: ObjectClusterRange 表已装配（scene data 尾区 @724224，消费者 = "
					 "meshlet.mesh.slang）—— prims={} clusters={} l0Clusters={} / objectSlot 填充 {}/{}",
			totals.primRanges, totals.clusters, totals.l0Clusters, filled, slotCount);
	// ★18-B2 步骤④⑤：逐资产对账 → Σtask 机器对账 → 单 draw task 上限 → emplace + INFO
	//（任一不过 = 不 emplace = 阴影全走旧路径，与门关逐位相同。对账与日志本体 → main:shadow_lod）
	if (lodAlive)
		activateShadowLodTable(registry, std::move(lodTable), lodScans, lodFill, assetTable, cfg,
			lod.maxGroupsX);
	// N10 P2 步骤⑥：阴影代理钉段表（独立档 `meshlet.shadow_proxy`，🔴 本批零消费者）。
	// 门关 = 连表都不建；门开也只建表 + 打日志（接消费点 = P3）⟹ 门开态截图 == 出厂态，
	// 那张截图就是「P2 真的没接画面」的自证。与 LOD 表共用**同一份** scans（不重扫 = 不造
	// 第二个真相源；invariant 1 的对照面必须就是区间表实际吃的那份）。
	if (cfg.meshletShadowProxy)
		wireShadowProxyTable(registry, assets, meshlets, scans);
}

}  // namespace Knodax
