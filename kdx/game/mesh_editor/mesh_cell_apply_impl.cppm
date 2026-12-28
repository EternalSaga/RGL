module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <fmt/format.h>
/**
 * mesh_cell_apply 的**实现单元**（`module mesh_cell_apply:impl;`）——把 CellMap 摆放投影到
 * ECS 的全过程：池发现/分组、容量与健全性校验、组矩阵写入、绑定回填。
 *
 * ## 这条缝的判据（职责 + 输入输出类型，不是"哪个文件有空位"）
 * 接口单元答「摆放投影的数据长什么样、对外承诺什么」：PlacementAssetInfo / Catalog /
 * Binding / CellMapRuntime 四个类型、两枚纯函数（placementInfoFromNativeSize 的轴序映射、
 * writeTransform 的三份量拼写）、以及五个入口的契约声明。本单元答「registry 怎么被读、槽怎么被
 * 选、矩阵怎么写回去」：输入是 entt::registry + CellMap，输出是 CellMapApplyResult / bindings，
 * 失效形态是"池认错 / 容量漏查 / 写错实体"。
 * 拆的硬触发 = 加资产组支持后接口实测 464/500 代码行（tools/checks/main.py --only style），
 * 下一刀必撞红线；先例 = asset_profile:impl（同一种"类型与契约在接口 / 执行在实现"的形态）。
 *
 * ## 资产组的求值链（本单元最反直觉的一段）
 * 现行 ECS **无层级求值**：render_list 逐 MeshRef 实体读自己的 Transform.absolute，父实体
 * 的 Transform 不会传给子节点（main_scene::findSinglePrimitive 的注释是同一条事实）。
 * 所以"一条摆放 = 一个实例"不能只写 root：
 *  - root 写摆放矩阵（绑定/高亮/面板的锚），
 *  - 每个图元写 `摆放矩阵 × 装配期相对矩阵`（相对 = root⁻¹ × member，构建期读一次），
 *  - 停靠（park）同理，整组一起走。
 * 这样既保住每个部件的偏移，又不会把同一份全矩阵写给每个图元（那会把部件全叠到一点）。
 *
 * ## 可见性
 * 接口声明、本单元定义（定义上不带 export）——同 asset_profile:impl 的形态。
 */
module mesh_cell_apply:impl;

import mesh_cell_apply;  // 接口单元（类型与契约）；分区 impl 不隐式 import 主接口
import kdxstd;
import mesh_cell_map;
import scene_context;

namespace Knodax {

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

/**
 * Relationship 链上溯到场景根（parent = null / 无 Relationship = 自己就是根）。
 * 深度上限的理由与 `render_list::kMaxParentDepth` 同一条：Relationship 是手写组件、
 * 没有环检测，坏数据宁可归错根，也不许让构建期挂死。
 */
entt::entity rootOf(const entt::registry& rg, entt::entity e) {
	constexpr uint32_t kMaxParentDepth = 32;
	entt::entity cur = e;
	for (uint32_t depth = 0; depth < kMaxParentDepth; ++depth) {
		const auto* rel = rg.try_get<Relationship>(cur);
		if (rel == nullptr || rel->parent == static_cast<entt::entity>(entt::null))
			return cur;
		cur = rel->parent;
	}
	return cur;
}

/** 一个组实例：root + 该 root 子树里的全部 MeshRef 图元（按 objectSlot 升序）。 */
struct GroupInstance {
	entt::entity root = entt::null;
	std::vector<entt::entity> members;
};

/**
 * 收出某个资产组的**全部实例**（一个 root = 一条可摆放实例），按首成员槽号升序。
 * 成员关系来自 `primAssets`（装配层按模型真实图元序填）+ registry 的 Relationship 结构，
 * **不靠文件序/图元序猜**。同一模型摆多份 = 多个 root，各算一个实例。
 * @param byRoot root → 该 root 子树的 MeshRef 实体（buildCellMapRuntime 一次建好）
 * @param primAssets 该组全部图元物理 asset id
 */
std::vector<GroupInstance> groupInstancesOf(const entt::registry& rg,
	const std::map<entt::entity, std::vector<entt::entity>>& byRoot,
	std::span<const uint32_t> primAssets) {
	std::set<entt::entity> roots;
	for (const auto& [root, members] : byRoot)
		for (const entt::entity e : members)
			if (std::ranges::find(primAssets, rg.get<MeshRef>(e).asset) != primAssets.end())
				roots.insert(root);
	std::vector<GroupInstance> out;
	out.reserve(roots.size());
	for (const entt::entity root : roots) {
		GroupInstance inst{.root = root, .members = byRoot.at(root)};
		std::ranges::sort(inst.members, [&rg](entt::entity a, entt::entity b) {
			return rg.get<MeshRef>(a).objectSlot < rg.get<MeshRef>(b).objectSlot;
		});
		out.push_back(std::move(inst));
	}
	std::ranges::sort(out, [&rg](const GroupInstance& a, const GroupInstance& b) {
		return rg.get<MeshRef>(a.members.front()).objectSlot
			< rg.get<MeshRef>(b.members.front()).objectSlot;
	});
	return out;
}

/**
 * 把一个资产组的实例收进池：一条摆放占一个实例（root）。
 * 成员相对矩阵 = root.absolute⁻¹ × member.absolute（构建期读一次）：
 * apply 时写 `摆放矩阵 × 相对`，每个图元保住自己的部件偏移，且一条摆放只写一份组矩阵。
 */
void fillGroupPool(const entt::registry& rg, CellMapRuntime::Pool& pool,
	const std::vector<GroupInstance>& instances) {
	pool.members.reserve(instances.size());
	for (const GroupInstance& inst : instances) {
		const bool rootHasTf = rg.all_of<Transform>(inst.root);
		const glm::dmat4 rootAbs = rootHasTf ? rg.get<Transform>(inst.root).absolute
			: glm::dmat4{1.0};  // 缺 Transform 由 validatePools 点名，不在构建期半拦
		pool.slots.push_back(inst.root);
		pool.baseScales.push_back(rootHasTf ? scaleOf(rg.get<Transform>(inst.root))
			: glm::dvec3{0.0});
		pool.baseTransforms.push_back(rootHasTf ? rg.get<Transform>(inst.root).absolute
			: glm::dmat4{1.0});
		std::vector<CellMapRuntime::GroupMember> members;
		members.reserve(inst.members.size());
		for (const entt::entity e : inst.members) {
			const glm::dmat4 childAbs = rg.all_of<Transform>(e)
				? rg.get<Transform>(e).absolute : glm::dmat4{1.0};
			members.push_back(CellMapRuntime::GroupMember{.entity = e,
				.relativeToRoot = glm::inverse(rootAbs) * childAbs,
				.objectSlot = rg.get<MeshRef>(e).objectSlot});
		}
		pool.members.push_back(std::move(members));
	}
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

/** 失败报告的统一样式：ok=false，点名的对象串交给编辑器适配层。 */
CellMapApplyResult rejection(std::string failedItemId, std::string reason) {
	return CellMapApplyResult{.ok = false, .failedItemId = std::move(failedItemId),
		.reason = std::move(reason)};
}

/**
 * 一个池槽的健全性：实体有效、有 Transform（写绝对矩阵的前提）、有 MeshRef（槽号真相源）。
 * 三种失败各自点名，错误串两两不同。只读，不写任何 Transform。
 */
std::optional<CellMapApplyResult> validateSlot(const entt::registry& rg, uint32_t asset,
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
 * 一个组实例的健全性：root 有效且有 Transform；每个成员有效且带 Transform + MeshRef。
 * 与 validateSlot 分开的理由 = 判据不同轴：单图元槽本身就是图元（槽号从它读），组实例的
 * root 只是落位锚（没有 MeshRef），成员才是图元。两类失败串各自点名到槽/成员。
 */
std::optional<CellMapApplyResult> validateGroupInstance(const entt::registry& rg, uint32_t asset,
	size_t index, entt::entity root,
	const std::vector<CellMapRuntime::GroupMember>& members) {
	const std::string id = fmt::format("asset={}[{}]", asset, index);
	if (!rg.valid(root))
		return rejection(id, fmt::format("组 asset={} 的第 {} 实例 root 已失效", asset, index));
	if (!rg.all_of<Transform>(root))
		return rejection(id, fmt::format("组 asset={} 的第 {} 实例 root 缺 Transform", asset, index));
	if (members.empty())
		return rejection(id, fmt::format("组 asset={} 的第 {} 实例没有任何图元成员", asset, index));
	for (size_t m = 0; m < members.size(); ++m) {
		const entt::entity e = members[m].entity;
		if (!rg.valid(e))
			return rejection(id, fmt::format(
				"组 asset={} 的第 {} 实例第 {} 个图元实体已失效", asset, index, m));
		if (!rg.all_of<Transform>(e))
			return rejection(id, fmt::format(
				"组 asset={} 的第 {} 实例第 {} 个图元缺 Transform", asset, index, m));
		if (!rg.all_of<MeshRef>(e))
			return rejection(id, fmt::format(
				"组 asset={} 的第 {} 实例第 {} 个图元缺 MeshRef", asset, index, m));
	}
	return std::nullopt;
}

/**
 * 池子自身的健全性：baseScales / members 与槽一一对应，且每槽都过自己的健全性判据
 * （单图元 = validateSlot，组实例 = validateGroupInstance）。
 * 拆出逐槽函数是为了让本函数远离认知复杂度上限，也让"缺哪一类组件"可区分。
 */
/** 池的平行数组长度是否与槽数一致（baseScales/members/baseTransforms）。 */
std::optional<CellMapApplyResult> validatePoolShapes(const CellMapRuntime::Pool& pool) {
	auto mismatch = [&](std::string_view field, size_t actual) {
		return rejection(fmt::format("asset={}", pool.asset),
			fmt::format("池 asset={} 的 {} 长度 {} != 槽数 {}", pool.asset, field, actual,
				pool.slots.size()));
	};
	if (pool.baseScales.size() != pool.slots.size())
		return mismatch("baseScales", pool.baseScales.size());
	if (pool.members.size() != pool.slots.size())
		return mismatch("members", pool.members.size());
	if (!pool.baseTransforms.empty() && pool.baseTransforms.size() != pool.slots.size())
		return mismatch("baseTransforms", pool.baseTransforms.size());
	return std::nullopt;
}

/** 池子自身的健全性：形状对账 + 每槽过自己的健全性判据。 */
std::optional<CellMapApplyResult> validatePools(const entt::registry& rg,
	const CellMapRuntime& runtime) {
	for (const CellMapRuntime::Pool& pool : runtime.pools) {
		if (const auto shape = validatePoolShapes(pool))
			return shape;
		for (size_t i = 0; i < pool.slots.size(); ++i) {
			const auto failure = pool.members[i].empty()
				? validateSlot(rg, pool.asset, i, pool.slots[i])
				: validateGroupInstance(rg, pool.asset, i, pool.slots[i], pool.members[i]);
			if (failure)
				return failure;
		}
	}
	return std::nullopt;
}

/**
 * 绑定所需的校验：摆放的 asset 有池、容量够、池本身健全。apply 与纯查询版共用这一份，
 * 保证两者给出的映射一致；不查 asset info（纯查询版没有 info 参数）。
 */
std::optional<CellMapApplyResult> validateBindingInputs(const entt::registry& rg,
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
std::optional<CellMapApplyResult> checkAssetInfo(const Placement& p,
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
std::optional<CellMapApplyResult> validateApplyInputs(const entt::registry& rg,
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
 * 一个池槽整体落位：root 吃摆放矩阵，成员吃 `矩阵 × 相对`（单图元槽 members 为空 ⟹
 * 只写 primitive 自己，逐位同旧路）。组模式下每个图元各写一遍**全矩阵**是错的（部件全叠到
 * 一点），只写 root 也是错的（现行 ECS 无层级求值，root Transform 不传给子节点）。
 */
void writeSlot(entt::registry& rg, const CellMapRuntime::Pool& pool, size_t index,
	const glm::dmat4& m) {
	writeTransform(rg, pool.slots[index], m);
	for (const CellMapRuntime::GroupMember& member : pool.members[index])
		writeTransform(rg, member.entity, m * member.relativeToRoot);
}

/**
 * 一个池槽绑定回填用的 objectSlot：单图元 = 它自己的 MeshRef；组实例 = root 没有 MeshRef，
 * 取首成员（成员已按槽号升序 ⟹ 首成员 = 最小槽，稳定可复现）。
 * 高亮过滤按**实体子树**展开（render_list::collectHighlightSlots），不按这枚槽号，
 * 所以它只是读数/点选窗口，不承担"组内全部图元"的正确性。
 */
uint32_t bindingSlotOf(const entt::registry& rg, const CellMapRuntime::Pool& pool,
	size_t index) {
	const entt::entity e = pool.slots[index];
	if (const auto* mesh = rg.try_get<MeshRef>(e))
		return mesh->objectSlot;
	return pool.members[index].empty() ? 0u : pool.members[index].front().objectSlot;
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
		const size_t slot = cursors[p.asset]++;
		out.push_back(PlacementBinding{.id = p.id, .entity = pool->slots[slot],
			.objectSlot = bindingSlotOf(rg, *pool, slot)});
	}
	return out;
}

} // namespace
/** placementEntryForModel 定义（判据全文与设计理由 → 接口声明处的 Doxygen 块）。 */
std::expected<PlacementAssetInfo, std::string> placementEntryForModel(
	const PlacementModelShape& shape, std::string_view file) {
	if (shape.primAssets.empty())
		return std::unexpected(fmt::format(
			"资产 {} 的目录条目没有任何图元 asset id（空模型？）", file));
	if (shape.primAssets.size() > 1 && !shape.groupId)
		return std::unexpected(fmt::format(
			"资产 {} 是多图元模型（{} 个图元），但 sidecar 没有登记 asset.groupId —— "
			"CellMap 摆放盒按资产组摆放，分不清组就会只落一个部件、其余停在装配期位姿。"
			"修法：在该模型的 sidecar asset 段登记唯一的 groupId（字符串），或把模型拆成"
			"单图元资产。", file, shape.primAssets.size()));
	auto entry = placementInfoFromNativeSize(shape.asset, shape.nativeSize);
	if (!entry)
		return std::unexpected(fmt::format(
			"资产 {} 的 sidecar asset.size 不是可用的盒子尺寸（三枚都须有限且 > 0）", file));
	entry->name = shape.name;
	entry->groupId = shape.groupId.value_or(shape.fallbackGroupId);
	entry->primAssets = shape.primAssets;
	return *entry;
}

/** validateGroupIds 定义（唯一性口径 → 接口声明处的 Doxygen 块）。 */
std::expected<void, std::string> validateGroupIds(
	std::span<const PlacementAssetInfo> entries) {
	for (size_t i = 0; i < entries.size(); ++i)
		for (size_t j = i + 1; j < entries.size(); ++j)
			if (!entries[i].groupId.empty() && entries[i].groupId == entries[j].groupId)
				return std::unexpected(fmt::format(
					"资产目录 groupId 重复：'{}' 同时登记给 asset={}（{}）与 asset={}（{}）"
					"—— 组标志必须唯一，否则摆放分不清该动哪一个",
					entries[i].groupId, entries[i].asset, entries[i].name,
					entries[j].asset, entries[j].name));
	return {};
}

/**
 * 单图元池：slots = 该物理 asset 的全部 MeshRef 实体（按 objectSlot 升序）。
 * 失败消息同时点名逻辑 id 与物理图元 id（多图元场景里两者不再相等，只报一个无法归因）。
 */
std::expected<void, std::string> fillSinglePool(const entt::registry& rg,
	const std::map<uint32_t, std::vector<entt::entity>>& byAsset, CellMapRuntime::Pool& pool,
	uint32_t physical, const std::string& distribution) {
	const auto found = byAsset.find(physical);
	if (found == byAsset.end() || found->second.empty())
		return std::unexpected(fmt::format(
			"摆放引用的 asset={} 找不到非空池（物理图元 {}）；实际分布 = {}",
			pool.asset, physical, distribution));
	pool.slots = found->second;
	std::sort(pool.slots.begin(), pool.slots.end(), [&rg](entt::entity a, entt::entity b) {
		return rg.get<MeshRef>(a).objectSlot < rg.get<MeshRef>(b).objectSlot;
	});
	pool.baseScales.reserve(pool.slots.size());
	pool.baseTransforms.reserve(pool.slots.size());
	for (const entt::entity e : pool.slots) {
		const bool hasTf = rg.all_of<Transform>(e);
		const glm::dvec3 scale = hasTf ? scaleOf(rg.get<Transform>(e))
			: glm::dvec3{0.0};  // 缺 Transform 由 validatePools 点名，不在构建期半拦
		pool.baseScales.push_back(scale);
		pool.baseTransforms.push_back(hasTf ? rg.get<Transform>(e).absolute : glm::dmat4{1.0});
	}
	pool.members.resize(pool.slots.size());  // 空成员 = 单图元旧路
	return {};
}

/**
 * 资产组池：一条摆放占一个实例（root），容量 = 实例数（不是一个文件里的图元数）。
 * 成员按 root 子树收，不按图元顺序猜（分组显式来自 sidecar groupId + Relationship 结构）。
 */
std::expected<void, std::string> fillGroupPoolFromRegistry(const entt::registry& rg,
	const std::map<entt::entity, std::vector<entt::entity>>& byRoot,
	CellMapRuntime::Pool& pool, std::span<const uint32_t> primAssets,
	const std::string& distribution) {
	const std::vector<GroupInstance> instances = groupInstancesOf(rg, byRoot, primAssets);
	if (instances.empty())
		return std::unexpected(fmt::format(
			"摆放引用的资产组 asset={} 找不到非空实例池；实际分布 = {}",
			pool.asset, distribution));
	// 实例 = root 子树，成员数必须与目录登记的图元数一致：少了 = Relationship 缺失/图元没挂进
	// root（症状是整组只动一部分，静默）；多了 = 有别的实体寄生在同一 root 下。都拒。
	for (const GroupInstance& inst : instances)
		if (inst.members.size() != primAssets.size())
			return std::unexpected(fmt::format(
				"资产组 asset={} 的实例 root={} 收了 {} 个图元成员，与目录登记的 {} 个不符"
				"（检查 Relationship 父子链）", pool.asset,
				static_cast<uint32_t>(inst.root), inst.members.size(), primAssets.size()));
	fillGroupPool(rg, pool, instances);
	return {};
}

/**
 * 从 registry 建一次 CellMap→池子的绑定。按逻辑 `asset` 分组，`Placement.asset` 指向哪组就用哪组。
 *
 * `assets` 是"本编辑器可能摆放的资产"声明：**即使当前地图一条摆放都没有，也要为它们建池**
 * （否则空图启动后放第一栋建筑会因为"runtime 里没有池"被拒）；地图实际引用的 asset 也一并
 * 收录，让"缺 info"与"缺池"保持两条可区分的错误。任何被收录的 asset 找不到非空池 = Error，
 * 消息带实际分布。
 *
 * 两种池形态由目录条目的成员数决定（`primAssets`）：一枚 = 老的单图元池（槽 = primitive 实体，
 * 组内按 objectSlot 升序）；多枚 = **资产组实例池**（槽 = 实例 root，一条摆放占一个实例，
 * 容量按实例数）。成员关系来自目录的显式成员表 + Relationship 结构，不靠图元顺序猜。
 */
std::expected<CellMapRuntime, std::string> buildCellMapRuntime(
	entt::registry& rg, const CellMap& map,
	std::span<const PlacementAssetInfo> assets) {
	// 两张索引一次建好：按物理 asset（单图元/组锚点）与按场景根（组实例成员）。
	std::map<uint32_t, std::vector<entt::entity>> byAsset;
	std::map<entt::entity, std::vector<entt::entity>> byRoot;
	for (auto&& [e, mesh] : rg.view<MeshRef>().each()) {
		byAsset[mesh.asset].push_back(e);
		byRoot[rootOf(rg, e)].push_back(e);
	}
	const std::string distribution = formatAssetDistribution(byAsset);

	std::set<uint32_t> wanted;
	for (const PlacementAssetInfo& info : assets)
		wanted.insert(info.asset);  // 声明可摆放：空图也要建池，否则首栋摆放被拒
	for (const Placement& p : map.placements)
		wanted.insert(p.asset);
	CellMapRuntime runtime;
	runtime.distribution = distribution;
	for (const uint32_t asset : wanted) {
		const PlacementAssetInfo* info = infoFor(assets, asset);
		// 目录条目自述成员（多图元 = 全部图元 id）；老形态（无目录/回落原型表/旧测试夹具）
		// 只有一个成员 = asset 自己就是 MeshRef.asset。
		const std::vector<uint32_t> primAssets =
			(info != nullptr && !info->primAssets.empty()) ? info->primAssets
				: std::vector<uint32_t>{asset};
		CellMapRuntime::Pool pool;
		pool.asset = asset;
		const auto failure = primAssets.size() == 1
			? fillSinglePool(rg, byAsset, pool, primAssets.front(), distribution)
			: fillGroupPoolFromRegistry(rg, byRoot, pool, primAssets, distribution);
		if (!failure)
			return std::unexpected(failure.error());
		runtime.pools.push_back(std::move(pool));
	}
	return runtime;
}

/**
 * 应用一张 CellMap：每个池的全部槽先停到 y=-50（保留装配期尺度），再按 placement id 升序
 * 把摆放写进槽 0、1…。失败在写任何 Transform 之前判定（见 validateApplyInputs），不留半应用
 * 画面。`bindings` 非空时按 id 升序回填 {id, entity, objectSlot}。
 */
CellMapApplyResult applyCellMap(entt::registry& rg, const CellMap& map,
	const CellMapRuntime& runtime, std::span<const PlacementAssetInfo> assets,
	std::vector<PlacementBinding>* bindings) {
	if (const auto failure = validateApplyInputs(rg, map, runtime, assets))
		return *failure;
	// 只对「doc 里至少有一条 placement 的 asset」做 park→bind；没有任何 placement 的 asset
	// 恢复到装配期原始位姿（未转换的场景实体照常可见；撤销转换后回到原姿）。旧手工夹具没有
	// baseTransforms = 保持现状不碰（兼容旧单测）。
	std::set<uint32_t> referenced;
	for (const Placement& p : map.placements)
		referenced.insert(p.asset);
	for (const CellMapRuntime::Pool& pool : runtime.pools) {
		if (!referenced.contains(pool.asset)) {
			if (pool.baseTransforms.empty())
				continue;
			for (size_t i = 0; i < pool.slots.size(); ++i)
				writeSlot(rg, pool, i, pool.baseTransforms[i]);
			continue;
		}
		for (size_t i = 0; i < pool.slots.size(); ++i)
			writeSlot(rg, pool, i, parkedTransform(map, pool.baseScales[i]));
	}
	std::map<uint32_t, size_t> cursors;
	for (const size_t index : placementOrder(map)) {
		const Placement& p = map.placements[index];
		const CellMapRuntime::Pool* pool = poolFor(runtime, p.asset);
		const size_t slot = cursors[p.asset]++;
		writeSlot(rg, *pool, slot, placementTransform(map, p, *infoFor(assets, p.asset)));
	}
	if (bindings != nullptr)
		*bindings = collectBindings(rg, map, runtime);
	return CellMapApplyResult{.ok = true};
}

/**
 * 不写 registry 的纯查询版：返回与 apply 相同的 id→entity→objectSlot 映射，给拾取/选中用。
 * 只校验容量与池的健全性（不查 asset info），任一摆放缺池/超容量/槽失效都返回 Error。
 */
std::expected<std::vector<PlacementBinding>, std::string> bindCellMapPlacements(
	const entt::registry& rg, const CellMap& map, const CellMapRuntime& runtime) {
	if (const auto failure = validateBindingInputs(rg, map, runtime))
		return std::unexpected(failure->reason);
	return collectBindings(rg, map, runtime);
}

}  // namespace Knodax
