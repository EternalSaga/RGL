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
 * ## 摆放的几何：玩法占格定位置，资产尺寸×scale 定视觉
 * footprint 来自 `footprintOf`（yaw 90/270 交换 w/d）；中心 x/z = origin + (格 + 半足迹)*unit，
 * 中心 y = baseY + level*levelHeight + 视觉高度/2（单位盒 ±0.5 ⟹ 桩底贴该层表面）。
 * 视觉 = `PlacementAssetInfo` 的 (width,depth,height) × placement.scale，**等比**，不改 footprint；
 * 真实资产 AABB 由调用方填进 PlacementAssetInfo，本模块不查/不生成 mesh。地形仍是场景里的
 * ground 实体，`CellMap.level` 只决定摆放的 y，不会在这里生成地形 mesh。
 *
 * ## 真相源与槽位
 * 真正进 render_list 矩阵表的是 primitive 的 `Transform::absolute`（经 toRelativeModel），
 * 所以写 `absolute = m`、`world = mat4(absolute)`、`local = world`；CullSphere 不改（它按
 * modelMatrix 变换球心并按 worldScale 缩放，再写一份就是两份真相）。一次 apply 先把每个池的
 * **全部槽**停到 y=-50 的地下停靠点（保留装配期尺度），再按 placement id 升序依次取槽 0、1…
 * ——换图/删摆放后槽位可重排，画面仍一致。所有失败都在写任何 Transform 之前判定。
 *
 * 判据 = tests/test_mesh_cell_apply.cppm（M1–M10 变异红线）。
 */
export module mesh_cell_apply;

import rlstd;
import mesh_cell_map;      // CellMap / Placement / footprintOf
import editor_channel;     // ApplyReport（引擎 → 编辑器的应用事实槽）
import scene_context;      // Transform / MeshRef（内核组件，只读组件契约、不写内核代码）

namespace RGL {

/** 一类资产的视觉真实尺寸（米）；由调用方从真实资产 AABB 填入，本模块不查 GPU 资源。 */
export struct PlacementAssetInfo {
	uint32_t asset = 0;              ///< 资产 id（对应 Placement.asset 与 MeshRef.asset）
	double width = 1.0;              ///< 资产局部 x 方向真实尺寸（米）
	double depth = 1.0;              ///< 资产局部 z 方向真实尺寸（米）
	double height = 1.0;             ///< 资产局部 y 方向真实尺寸（米）

	/** 逐字段相等（返回给调用方对账用；浮点按值比，不设容差）。 */
	bool operator==(const PlacementAssetInfo&) const = default;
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

namespace {

/** asset → 实体数的可读分布（失败时点名实际值，不猜）。最多列 8 组，避免错误被刷成几 KB。 */
std::string formatAssetDistribution(
	const std::map<uint32_t, std::vector<entt::entity>>& byAsset) {
	constexpr size_t kMaxListed = 8;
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

/** 把世界矩阵写进 primitive 的三份 Transform：absolute 是真相源，world/local 是派生。 */
void writeTransform(entt::registry& rg, entt::entity primitive, const glm::dmat4& m) {
	auto& tf = rg.get<Transform>(primitive);
	tf.absolute = m;             // 真相源（绝对层 double）
	tf.world = glm::mat4(m);     // 派生：world = mat4(absolute)
	tf.local = tf.world;         // 本 spike 无层级求值，primitive 的 local 无消费者
}

/** 闲置槽停靠点：网格原点 x/z、y=-50（沿用 mesh_doc_apply 的隐藏先例），保留装配期尺度。 */
glm::dmat4 parkedTransform(const CellMap& map, const glm::dvec3& baseScale) {
	const glm::dmat4 moved = glm::translate(glm::dmat4{1.0},
		glm::dvec3{map.originX, -50.0, map.originZ});
	return glm::scale(moved, baseScale);
}

/**
 * 一条摆放的世界矩阵：translate(中心) * rotateY(yaw 弧度) * scale(视觉)。
 * 视觉三轴 = 资产尺寸 × placement.scale；单位盒 ±0.5 ⟹ 底在 y=0，
 * 再抬到 baseY + level*levelHeight + 视觉高度/2 让桩底贴该层表面。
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
	return glm::scale(m, visual);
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

/** 一条摆放的 asset info 缺失/非有限/非正，逐条点名且两两不同。 */
std::optional<ApplyReport> checkAssetInfo(const Placement& p,
	std::span<const PlacementAssetInfo> assets) {
	const PlacementAssetInfo* info = infoFor(assets, p.asset);
	const std::string id = fmt::format("id={}", p.id);
	if (info == nullptr)
		return rejection(id, fmt::format("placement id={} 的 asset={} 缺 PlacementAssetInfo",
			p.id, p.asset));
	if (!std::isfinite(info->width) || !std::isfinite(info->depth)
		|| !std::isfinite(info->height) || info->width <= 0.0
		|| info->depth <= 0.0 || info->height <= 0.0)
		return rejection(id, fmt::format(
			"placement id={} 的 asset={} 尺寸非正或非有限：w={}, d={}, h={}",
			p.id, p.asset, info->width, info->depth, info->height));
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
