module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <fmt/format.h>
/**
 * mesh_cell_apply —— 把 CellMap 的摆放（Placement）投影到 ECS primitive 的 Transform（rlgame）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * `mesh_cell_map` 只答"doc 说了什么"（摆放在哪格、占几格、朝向、缩放），`mesh_cell_session`
 * 只答"哪一步可撤、何时发哪一版"，本模块只答"这份摆放落到 ECS 上长什么样"。它需要
 * entt::registry 与内核 `Transform` / `MeshRef` 组件，但**不需要 VkDevice**；编辑器专属逻辑
 * 住 rlgame，依赖方向只有 `rlgame → rlscene/rlbase`，内核零反向边。接线与 UI 是下一片，
 * 本模块既不读通道槽、也不碰 app/wx/配置/渲染/qa。
 *
 * ## 池子识别：Placement.asset 直接指定，不再猜"数量 == 格数"
 * 内核没有"作者 id"字段，也不给实体挂新组件。本模块扫 `view<MeshRef>`，按 `asset` 分组、
 * 组内按 `objectSlot` 升序；`Placement.asset` 指向的那一组就是它的槽池。构建期只校验被摆放
 * 引用的 asset 都有非空池；容量在 apply 前统一查（摆放会变、池子不变）。识别/归因失败时
 * 错误里带**实际 asset→数量分布**，不静默挑一组。
 *
 * ## 摆放的几何：玩法占格定位置，两组尺寸定视觉
 * footprint 来自 `footprintOf`（yaw 90/270 交换 w/d）；中心 x/z = origin + (格 + 半足迹)*unit，
 * 中心 y = baseY + level*levelHeight + 视觉高度/2（几何 AABB 中心 = 原点 ⟹ 桩底贴该层表面）。
 * `PlacementAssetInfo` 因此带**两组**尺寸：想要的视觉 (width,depth,height) 与 mesh 原生
 * (geomWidth,geomDepth,geomHeight)；矩阵缩放 = 视觉 ÷ 原生（逐轴），中心抬升量 = 视觉。
 * 原生缺省 1.0 = 中心在原点的单位盒（proc_box 先例）⟹ 除 1.0 逐位不变，旧路零特判；
 * 真资产（sidecar `asset.size`）两组同值 ⟹ 缩放恰等于 `placement.scale`。
 * 真实资产 AABB 由调用方填进 PlacementAssetInfo，本模块不查/不生成 mesh。地形仍是场景里的
 * ground 实体，`CellMap.level` 只决定摆放的 y，不会在这里生成地形 mesh。
 *
 * ## `PlacementAssetCatalog` 是装配期传进来的，不是这里猜的
 * 目录（哪些 asset 有登记的盒子）由 `main:assets` 扫 UploadedModels 的 sidecar 建好、
 * emplace 进 registry.ctx()，`main:cell_map` 取它替代硬编码原型表。空目录 = ctx 里没这个类型
 * = 编辑器回落原型表（qa/configs/mesh_cell 那条 proc_box 路径的门关半边）。轴序映射
 * （`asset.size` 的 x/y/z → 本模块的 width/height/depth）只有 `placementInfoFromNativeSize`
 * 一份——两处各写一遍的漂移形态是"高与深互换"，画面上看得出来而没有任何东西会喊。
 *
 * ## 真相源与槽位
 * 真正进 render_list 矩阵表的是 primitive 的 `Transform::absolute`（经 toRelativeModel），
 * 所以写 `absolute = m`、`world = mat4(absolute)`、`local = world`；CullSphere 不改（它按
 * modelMatrix 变换球心并按 worldScale 缩放，再写一份就是两份真相）。一次 apply 先把每个池的
 * **全部槽**停到 y=-50 的地下停靠点（保留装配期尺度），再按 placement id 升序依次取槽 0、1…
 * ——换图/删摆放后槽位可重排，画面仍一致。所有失败都在写任何 Transform 之前判定。
 *
 * 判据 = tests/test_mesh_cell_apply.cppm（M1–M15 变异红线）。
 */
export module mesh_cell_apply;

import rlstd;
import mesh_cell_map;      // CellMap / Placement / footprintOf
import editor_channel;     // ApplyReport（引擎 → 编辑器的应用事实槽）
import scene_context;      // Transform / MeshRef（内核组件，只读组件契约、不写内核代码）

namespace RGL {

/**
 * 一类资产的两组尺寸（米）：`(width,depth,height)` = **想要的视觉尺寸**，
 * `(geomWidth,geomDepth,geomHeight)` = **mesh 自己的原生尺寸**。由调用方从真实资产 AABB 填入，
 * 本模块不查 GPU 资源。
 *
 * ## 为什么需要两组数（单位盒先例的隐含假设）
 * 摆放矩阵要写进 render list 的是「mesh 要缩放多少」。几何是中心在原点的**单位盒**（proc_box
 * 的 ±0.5）时，缩放系数就等于视觉尺寸；几何已经是真 glb（宽 1m / 高 0.8m / 深 8cm 的栅栏）时
 * 再乘一遍视觉尺寸 = 把尺寸**乘两遍**：>1m 的轴被放大、<1m 的轴被压扁（那条栅栏会变成 64cm 高、
 * 6.4mm 厚的薄片）。所以缩放 = 视觉 ÷ 原生，逐轴。
 * 🔴 `geom* = 1.0`（缺省）就是单位盒那条旧路：x/1.0 逐位 = x（本机实测 2×10⁷ 枚随机位型加
 * ±0 / ±inf / 次正规 / 最大正规数全部位形态不变），所以 qa/configs/mesh_cell 的 proc_box 画面
 * **不需要**任何特判就逐位相同。真资产目录里两组同值（`placementInfoFromNativeSize`）
 * ⟹ 缩放 = (W×scale)/W ≈ scale（一般不是逐位，所以闭式用例走 `Approx`）。
 */
export struct PlacementAssetInfo {
	uint32_t asset = 0;              ///< 资产 id（对应 Placement.asset 与 MeshRef.asset）
	double width = 1.0;              ///< 想要的视觉 x 方向尺寸（米，= 摆放盒的宽）
	double depth = 1.0;              ///< 想要的视觉 z 方向尺寸（米，= 摆放盒的深）
	double height = 1.0;             ///< 想要的视觉 y 方向尺寸（米；中心抬升量取它的一半）
	double geomWidth = 1.0;          ///< mesh 原生 x 尺寸（米）；1.0 = 单位盒（proc_box 先例）
	double geomDepth = 1.0;          ///< mesh 原生 z 尺寸（米）；1.0 = 单位盒
	double geomHeight = 1.0;         ///< mesh 原生 y 尺寸（米）；1.0 = 单位盒

	/** 逐字段相等（返回给调用方对账用；浮点按值比，不设容差）。 */
	bool operator==(const PlacementAssetInfo&) const = default;
};

/**
 * 由资产**原生 AABB 尺寸**构造一条可摆放资产：视觉尺寸 = 原生尺寸（scale 因此就是世界尺度
 * 的等比倍数），轴序映射只在这里一份。
 * 🔴 轴序是本函数存在的主要理由：sidecar 的 `asset.size` 是 `[宽x, 高y, 深z]`，而
 * `PlacementAssetInfo` 的字段序是 `width/depth/height`（x/z/y）。两处各写一遍必漂，漂成的样子
 * 是"高与深互换"——画面里房子躺倒或悬空半米，而没有任何东西会喊。判据见
 * tests/test_mesh_cell_apply.cppm 的「placementInfoFromNativeSize 钉轴序」那条（逐字段断言，
 * 三轴取值互不相等，互换任何两轴都红）。
 * @param asset       资产 id（= 该模型唯一 primitive 的 MeshRef.asset）
 * @param sizeMeters  原生尺寸 [x, y, z]（米；= `AssetProfile::Asset::size` 原值）
 * @return 三枚都有限且 > 0 = 条目；否则 nullopt（调用方点名文件拒装配，不进目录）
 */
export std::optional<PlacementAssetInfo> placementInfoFromNativeSize(uint32_t asset,
	const std::array<double, 3>& sizeMeters) {
	for (const double v : sizeMeters)
		if (!std::isfinite(v) || v <= 0.0)
			return std::nullopt;
	// 指定初始化按声明序写（width→depth→height），轴序映射本身 = x→宽、y→高、z→深
	return PlacementAssetInfo{
		.asset = asset,
		.width = sizeMeters[0], .depth = sizeMeters[2], .height = sizeMeters[1],
		.geomWidth = sizeMeters[0], .geomDepth = sizeMeters[2], .geomHeight = sizeMeters[1],
	};
}

/**
 * 装配期从资产 sidecar 建出来的**可摆放资产目录**（rlgame 的类型，两侧经 registry.ctx() 传递：
 * `main:assets` 建并 emplace、`main:cell_map` 取用）。
 * 语义 = 「本场景里哪些资产有登记的盒子」；`entries` 按 asset 升序 = 池绑定与日志的稳定序。
 * 🔴 空目录 = **不建**（ctx 里根本没有这个类型）⟹ 编辑器回落硬编码原型表；这条是
 * qa/configs/mesh_cell 那条 proc_box 路径逐位不变的门关半边（另一半边 = geom=1 除 1 逐位不变）。
 */
export struct PlacementAssetCatalog {
	std::vector<PlacementAssetInfo> entries;  ///< 按 asset 升序
};

/** 一条 placement → primitive 的绑定（选中/高亮要的是 MeshRef.objectSlot，不是数组下标）。 */
export struct PlacementBinding {
	uint32_t id = 0;                 ///< placement id
	entt::entity entity = entt::null; ///< 承载该摆放的 primitive 实体
	uint32_t objectSlot = 0;         ///< 从 MeshRef 读出的场景矩阵表槽号
};

/** 一次构建的资产池快照：组装期只读 registry，apply 期只读本对象。 */
export struct CellMapRuntime {
	/** 一个资产的所有 primitive 槽；slots 按 objectSlot 升序，baseScales 与之一一对应。 */
	struct Pool {
		uint32_t asset = 0;              ///< 资产 id
		std::vector<entt::entity> slots; ///< 该池全部槽（按 MeshRef.objectSlot 升序）
		std::vector<glm::dvec3> baseScales; ///< 装配期尺度（只给闲置槽停靠用）
	};

	std::vector<Pool> pools;      ///< 被摆放引用的池，按 asset 升序
	std::string distribution;     ///< 实际 asset→数量（识别失败时点名，不猜）
};

/**
 * 把世界矩阵写进 primitive 的三份 Transform：`absolute` 是真相源，`world`/`local` 是派生。
 *
 * 🔴 这是"写一个 primitive 的世界矩阵"的**唯一**拼写处（导出而非文件内静态）：摆放投影
 * （本模块 apply 路径）与试玩层（`main:play` 每帧挪主角）必须写同一份三份量，否则其中一条
 * 只更新 `absolute` 就会让渲染读到旧 `world`（`render_list` 读的是 world，绝对层归原点用）。
 * @param rg         场景 registry（取该实体的 Transform 组件；缺组件 = UB，调用方先验）
 * @param primitive  目标 primitive 实体
 * @param m          本帧世界矩阵（绝对层 double）
 */
export void writeTransform(entt::registry& rg, entt::entity primitive, const glm::dmat4& m) {
	auto& tf = rg.get<Transform>(primitive);
	tf.absolute = m;             // 真相源（绝对层 double）
	tf.world = glm::mat4(m);     // 派生：world = mat4(absolute)
	tf.local = tf.world;         // 本 spike 无层级求值，primitive 的 local 无消费者
}

namespace {

/**
 * asset → 实体数的可读分布（失败时点名实际值，不猜）。
 * 🔴 **这条串同时是"池绑定成功"那一行的读数**（`main:cell_map` 的 `绑定 asset=…（…）`），
 * 不只是失败归因 ⟹ 上限必须 ≥ 一个真实场景的资产池数，否则**验收要看的尾部资产被截掉**。
 * 原值 8 是"错误别刷成几 KB"的直觉数，村庄场景实测 10 组（1 地形 + 9 可摆放）正好越界：
 * asset=8、asset=9 两条被刷成 `…（共 10 组）`，端到端没法核对池容量。16 组按实测串长约
 * 280 B（每组 `asset=N:M, ` ≈ 12 B），仍然远远谈不上刷屏；再往上的规模（>16 池）本身就该
 * 换更窄的量具（点名单个 asset），不是把这条继续加长。
 */
std::string formatAssetDistribution(
	const std::map<uint32_t, std::vector<entt::entity>>& byAsset) {
	constexpr size_t kMaxListed = 16;
	std::string out;
	size_t listed = 0;
	for (const auto& [asset, ents] : byAsset) {
		if (listed == kMaxListed) {
			out += fmt::format("…（共 {} 组）", byAsset.size());
			break;
		}
		if (!out.empty())
			out += ", ";
		out += fmt::format("asset={}:{}", asset, ents.size());
		++listed;
	}
	return out.empty() ? "<无 MeshRef 实体>" : out;
}

/** 装配期读槽位尺度：absolute 三列基向量长度；缺 Transform 时用零向量占位，apply 会拦。 */
glm::dvec3 scaleOf(const Transform& tf) {
	return {glm::length(glm::dvec3(tf.absolute[0])),
		glm::length(glm::dvec3(tf.absolute[1])), glm::length(glm::dvec3(tf.absolute[2]))};
}

/** 闲置槽停靠点：网格原点 x/z、y=-50（沿用旧 4×4 投影器的隐藏先例），保留装配期尺度。 */
glm::dmat4 parkedTransform(const CellMap& map, const glm::dvec3& baseScale) {
	const glm::dmat4 moved = glm::translate(glm::dmat4{1.0},
		glm::dvec3{map.originX, -50.0, map.originZ});
	return glm::scale(moved, baseScale);
}

/**
 * 一条摆放的世界矩阵：translate(中心) * rotateY(yaw 弧度) * scale(视觉 ÷ 原生)。
 * 视觉三轴 = 资产尺寸 × placement.scale；**矩阵缩放**逐轴再除以 mesh 原生尺寸（geom），
 * 因为进 render list 的是"这份几何要放大几倍"，而不是"这栋建筑该有多大"。
 * 🔴 geom 缺省 1.0（中心在原点的单位盒，proc_box 先例）⟹ 除 1.0 逐位不变 = 旧路零特判；
 * 真 glb 目录里视觉与原生同值 ⟹ 缩放恰等于 scale。
 * 底在 y=0（几何 AABB 中心 = 原点的导出约定），再抬到 baseY + level*levelHeight + 视觉高度/2
 * 让桩底贴该层表面——**抬升量用视觉高度**，不是缩放系数（两条在 geom≠1 时必须分开）。
 */
glm::dmat4 placementTransform(const CellMap& map, const Placement& p,
	const PlacementAssetInfo& info) {
	const CellRect rect = footprintOf(p);
	const glm::dvec3 visual{info.width * p.scale, info.height * p.scale, info.depth * p.scale};
	const glm::dvec3 center{
		map.originX + (static_cast<double>(rect.x) + rect.width * 0.5) * map.unitMeters,
		map.baseY + static_cast<double>(p.level) * map.levelHeight + visual.y * 0.5,
		map.originZ + (static_cast<double>(rect.z) + rect.depth * 0.5) * map.unitMeters};
	glm::dmat4 m = glm::translate(glm::dmat4{1.0}, center);
	m = glm::rotate(m, glm::radians(static_cast<double>(p.yaw)), glm::dvec3{0.0, 1.0, 0.0});
	const glm::dvec3 geomScale{visual.x / info.geomWidth, visual.y / info.geomHeight,
		visual.z / info.geomDepth};
	return glm::scale(m, geomScale);
}

/** 按 asset 找 info；缺 info 是 apply 期错误，不在构建期拦。 */
const PlacementAssetInfo* infoFor(std::span<const PlacementAssetInfo> assets, uint32_t asset) {
	for (const PlacementAssetInfo& info : assets) {
		if (info.asset == asset)
			return &info;
	}
	return nullptr;
}

/** 按 asset 找池；runtime 只收录被摆放引用的 asset，缺池是防御性分支。 */
const CellMapRuntime::Pool* poolFor(const CellMapRuntime& runtime, uint32_t asset) {
	for (const CellMapRuntime::Pool& pool : runtime.pools) {
		if (pool.asset == asset)
			return &pool;
	}
	return nullptr;
}

/** placement id 升序的下标序列（map.placements 按 id 升序存放，这里显式排以防手改）。 */
std::vector<size_t> placementOrder(const CellMap& map) {
	std::vector<size_t> order(map.placements.size());
	for (size_t i = 0; i < order.size(); ++i)
		order[i] = i;
	std::sort(order.begin(), order.end(), [&map](size_t a, size_t b) {
		return map.placements[a].id < map.placements[b].id;
	});
	return order;
}

/** 失败报告的统一样式：ok=false 且 generation 留 0（本模块不碰发布序号）。 */
ApplyReport rejection(std::string failedDocId, std::string reason) {
	return ApplyReport{.ok = false, .failedDocId = std::move(failedDocId),
		.reason = std::move(reason)};
}

/**
 * 一个池槽的健全性：实体有效、有 Transform（写绝对矩阵的前提）、有 MeshRef（槽号真相源）。
 * 三种失败各自点名，错误串两两不同。只读，不写任何 Transform。
 */
std::optional<ApplyReport> validateSlot(const entt::registry& rg, uint32_t asset,
	size_t index, entt::entity e) {
	const std::string id = fmt::format("asset={}[{}]", asset, index);
	if (!rg.valid(e))
		return rejection(id, fmt::format("池 asset={} 的第 {} 槽实体已失效", asset, index));
	if (!rg.all_of<Transform>(e))
		return rejection(id, fmt::format("池 asset={} 的第 {} 槽实体缺 Transform", asset, index));
	if (!rg.all_of<MeshRef>(e))
		return rejection(id, fmt::format("池 asset={} 的第 {} 槽实体缺 MeshRef", asset, index));
	return std::nullopt;
}

/**
 * 池子自身的健全性：baseScales 与槽一一对应，且每槽都过 validateSlot。
 * 拆出逐槽函数是为了让本函数远离认知复杂度上限，也让"缺哪一类组件"可区分。
 */
std::optional<ApplyReport> validatePools(const entt::registry& rg,
	const CellMapRuntime& runtime) {
	for (const CellMapRuntime::Pool& pool : runtime.pools) {
		if (pool.baseScales.size() != pool.slots.size())
			return rejection(fmt::format("asset={}", pool.asset),
				fmt::format("池 asset={} 的 baseScales 长度 {} != 槽数 {}", pool.asset,
					pool.baseScales.size(), pool.slots.size()));
		for (size_t i = 0; i < pool.slots.size(); ++i) {
			if (const auto failure = validateSlot(rg, pool.asset, i, pool.slots[i]))
				return failure;
		}
	}
	return std::nullopt;
}

/**
 * 绑定所需的校验：摆放的 asset 有池、容量够、池本身健全。apply 与纯查询版共用这一份，
 * 保证两者给出的映射一致；不查 asset info（纯查询版没有 info 参数）。
 */
std::optional<ApplyReport> validateBindingInputs(const entt::registry& rg,
	const CellMap& map, const CellMapRuntime& runtime) {
	std::map<uint32_t, size_t> counts;
	for (const Placement& p : map.placements)
		++counts[p.asset];
	for (const auto& [asset, count] : counts) {
		const CellMapRuntime::Pool* pool = poolFor(runtime, asset);
		if (pool == nullptr)
			return rejection(fmt::format("asset={}", asset),
				fmt::format("摆放引用的 asset={} 在 runtime 中没有池", asset));
		if (count > pool->slots.size())
			return rejection(fmt::format("asset={}", asset),
				fmt::format("asset={} 的摆放数 {} 超过池容量 {}（不截断、不半应用）",
					asset, count, pool->slots.size()));
	}
	return validatePools(rg, runtime);
}

/**
 * 一组尺寸能不能用来算摆放矩阵：非有限或非正 = 不能。视觉三轴与原生三轴**共用**这条判据——
 * 后者是矩阵缩放的**除数**，0 会把 inf 写进 render list（症状 = 资产消失或撑爆剔除球），
 * 与视觉尺寸写 0 的失效形态同族，所以不许只查一半。
 */
bool badDims(double first, double second, double third) {
	return !std::isfinite(first) || !std::isfinite(second) || !std::isfinite(third)
		|| first <= 0.0 || second <= 0.0 || third <= 0.0;
}

/**
 * 一条摆放的 asset info 缺失 / 视觉尺寸非法 / **原生几何尺寸非法** / scale 非法，
 * 四类失败两两可归因（文案刻意不互为子串，见下）。
 */
std::optional<ApplyReport> checkAssetInfo(const Placement& p,
	std::span<const PlacementAssetInfo> assets) {
	const PlacementAssetInfo* info = infoFor(assets, p.asset);
	const std::string id = fmt::format("id={}", p.id);
	if (info == nullptr)
		return rejection(id, fmt::format("placement id={} 的 asset={} 缺 PlacementAssetInfo",
			p.id, p.asset));
	if (badDims(info->width, info->depth, info->height))
		return rejection(id, fmt::format(
			"placement id={} 的 asset={} 尺寸非正或非有限：w={}, d={}, h={}",
			p.id, p.asset, info->width, info->depth, info->height));
	if (badDims(info->geomWidth, info->geomDepth, info->geomHeight))
		return rejection(id, fmt::format(
			"placement id={} 的 asset={} 原生几何尺寸非法（矩阵缩放要除以它）：geomW={}, "
			"geomD={}, geomH={}", p.id, p.asset, info->geomWidth, info->geomDepth,
			info->geomHeight));
	if (!std::isfinite(p.scale) || p.scale <= 0.0)
		return rejection(id, fmt::format("placement id={} 的 scale 非正或非有限：{}",
			p.id, p.scale));
	return std::nullopt;
}

/** apply 前总校验：先查绑定面，再查每条摆放的 info；全部通过 = nullopt。 */
std::optional<ApplyReport> validateApplyInputs(const entt::registry& rg,
	const CellMap& map, const CellMapRuntime& runtime,
	std::span<const PlacementAssetInfo> assets) {
	if (const auto failure = validateBindingInputs(rg, map, runtime))
		return failure;
	for (const Placement& p : map.placements) {
		if (const auto failure = checkAssetInfo(p, assets))
			return failure;
	}
	return std::nullopt;
}

/**
 * 按 placement id 升序算 id→entity→objectSlot 映射；槽号从 MeshRef 读，不猜、不拿下标顶替。
 * 调用前必须通过 validateBindingInputs（这里保留 poolFor 的防御性跳过）。
 */
std::vector<PlacementBinding> collectBindings(const entt::registry& rg, const CellMap& map,
	const CellMapRuntime& runtime) {
	std::map<uint32_t, size_t> cursors;
	std::vector<PlacementBinding> out;
	out.reserve(map.placements.size());
	for (const size_t index : placementOrder(map)) {
		const Placement& p = map.placements[index];
		const CellMapRuntime::Pool* pool = poolFor(runtime, p.asset);
		if (pool == nullptr || cursors[p.asset] >= pool->slots.size())
			continue;
		const entt::entity e = pool->slots[cursors[p.asset]++];
		out.push_back(PlacementBinding{.id = p.id, .entity = e,
			.objectSlot = rg.get<MeshRef>(e).objectSlot});
	}
	return out;
}

} // namespace

/**
 * 从 registry 建一次 CellMap→池子的绑定。按 `asset` 分组，`Placement.asset` 指向哪组就用哪组；
 * 组内按 `objectSlot` 升序（注册序即槽号序）。
 *
 * `assets` 是"本编辑器可能摆放的资产"声明：**即使当前地图一条摆放都没有，也要为它们建池**
 * （否则空图启动后放第一栋建筑会因为"runtime 里没有池"被拒）；地图实际引用的 asset 也一并
 * 收录，让"缺 info"与"缺池"保持两条可区分的错误。任何被收录的 asset 找不到非空池 = Error，
 * 消息带实际分布。
 */
export std::expected<CellMapRuntime, std::string> buildCellMapRuntime(
	entt::registry& rg, const CellMap& map,
	std::span<const PlacementAssetInfo> assets) {
	std::map<uint32_t, std::vector<entt::entity>> byAsset;
	for (auto&& [e, mesh] : rg.view<MeshRef>().each())
		byAsset[mesh.asset].push_back(e);
	const std::string distribution = formatAssetDistribution(byAsset);

	std::set<uint32_t> wanted;
	for (const PlacementAssetInfo& info : assets)
		wanted.insert(info.asset);  // 声明可摆放：空图也要建池，否则首栋摆放被拒
	for (const Placement& p : map.placements)
		wanted.insert(p.asset);
	CellMapRuntime runtime;
	runtime.distribution = distribution;
	for (const uint32_t asset : wanted) {
		const auto found = byAsset.find(asset);
		if (found == byAsset.end() || found->second.empty())
			return std::unexpected(fmt::format(
				"摆放引用的 asset={} 找不到非空池；实际分布 = {}", asset, distribution));
		CellMapRuntime::Pool pool;
		pool.asset = asset;
		pool.slots = found->second;
		std::sort(pool.slots.begin(), pool.slots.end(), [&rg](entt::entity a, entt::entity b) {
			return rg.get<MeshRef>(a).objectSlot < rg.get<MeshRef>(b).objectSlot;
		});
		pool.baseScales.reserve(pool.slots.size());
		for (const entt::entity e : pool.slots) {
			const glm::dvec3 scale = rg.all_of<Transform>(e) ? scaleOf(rg.get<Transform>(e))
				: glm::dvec3{0.0};  // 缺 Transform 由 validatePools 点名，不在构建期半拦
			pool.baseScales.push_back(scale);
		}
		runtime.pools.push_back(std::move(pool));
	}
	return runtime;
}

/**
 * 应用一张 CellMap：每个池的全部槽先停到 y=-50（保留装配期尺度），再按 placement id 升序
 * 把摆放写进槽 0、1…。失败在写任何 Transform 之前判定（见 validateApplyInputs），不留半应用
 * 画面。`bindings` 非空时按 id 升序回填 {id, entity, objectSlot}。
 */
export ApplyReport applyCellMap(entt::registry& rg, const CellMap& map,
	const CellMapRuntime& runtime, std::span<const PlacementAssetInfo> assets,
	std::vector<PlacementBinding>* bindings) {
	if (const auto failure = validateApplyInputs(rg, map, runtime, assets))
		return *failure;
	for (const CellMapRuntime::Pool& pool : runtime.pools) {
		for (size_t i = 0; i < pool.slots.size(); ++i)
			writeTransform(rg, pool.slots[i], parkedTransform(map, pool.baseScales[i]));
	}
	std::map<uint32_t, size_t> cursors;
	for (const size_t index : placementOrder(map)) {
		const Placement& p = map.placements[index];
		const CellMapRuntime::Pool* pool = poolFor(runtime, p.asset);
		const size_t slot = cursors[p.asset]++;
		const entt::entity e = pool->slots[slot];
		writeTransform(rg, e, placementTransform(map, p, *infoFor(assets, p.asset)));
	}
	if (bindings != nullptr)
		*bindings = collectBindings(rg, map, runtime);
	return ApplyReport{.ok = true};
}

/**
 * 不写 registry 的纯查询版：返回与 apply 相同的 id→entity→objectSlot 映射，给拾取/选中用。
 * 只校验容量与池的健全性（不查 asset info），任一摆放缺池/超容量/槽失效都返回 Error。
 */
export std::expected<std::vector<PlacementBinding>, std::string> bindCellMapPlacements(
	const entt::registry& rg, const CellMap& map, const CellMapRuntime& runtime) {
	if (const auto failure = validateBindingInputs(rg, map, runtime))
		return std::unexpected(failure->reason);
	return collectBindings(rg, map, runtime);
}

}  // namespace RGL
