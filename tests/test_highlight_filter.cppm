module;
#include <doctest/doctest.h>
#include <array>
#include <cstdint>
#include <entt/entt.hpp>  // entt 非模块化（引擎侧同款 GMF include）
#include <span>
#include <vector>
/**
 * test_highlight_filter —— 高亮选择的两条纯判据（kdxscene）：
 * ① `highlightMatches`（哪个 draw 亮）② `collectHighlightSlots`（哪些槽属于选中实体）。
 *
 * ## 为什么这两条要单独测
 * 高亮 pass 在设备上，截图只能回答"亮没亮"，回答不了"亮的集合对不对"：按材质过滤的旧
 * 实现同样会亮（亮一片），截图上是**更大的一块**，看起来更像"功能正常"。两条判据抽成
 * 纯函数之后，「空集合 = 一个都不亮」「多槽集合 = 每槽都亮、邻槽不亮」「选中根 = 子树全亮」
 * 能直接断言，不依赖设备、也不依赖渲染帧。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1 去掉 `!slots.empty()` 判断 → 空集合那条**不会红**（binary_search 空区间本来就 false）
 *     ⟹ 本文件对 M1 不承载判据，保留该判断只为语义自明。
 *  M2 用 `slots.front() == objectSlot` 顶掉二分 → 「多槽中间项」那条红。
 *  M3 判据写成 `!slots.empty()`（有选中就全亮）→ 「未命中槽」那条红
 *     （这正好是旧的按材质过滤在单格场景里的失效形态）。
 *  M4 `collectHighlightSlots` 只比 `e == selected`、不上溯 Relationship → 「选根亮子树」红。
 *  M5 去掉 `std::ranges::sort` → 「升序」那条红（乱序的集合会让 binary_search 漏命中）。
 *
 * ## 期望值出处
 * 槽集合由测试直接给定（升序是 highlightMatches 的前置契约，由 collectHighlightSlots 保证）；
 * 父子关系用真实的 Relationship 组件构造，不抄 render_list 的任何常量。
 */
export module test_highlight_filter;

import kdxstd;
import frame_draw_list;  // highlightMatches（唯一实现）
import render_list;      // collectHighlightSlots（选中实体 → 槽集合）
import scene_context;    // MeshRef / Relationship

namespace Knodax {
namespace {

TEST_CASE("highlightMatches：空集合 = 无选中 = 一个都不亮（阳性锚点）") {
	constexpr std::array<uint32_t, 0> none{};
	CHECK_FALSE(highlightMatches(std::span<const uint32_t>{none}, 0u));
	CHECK_FALSE(highlightMatches(std::span<const uint32_t>{none}, 17u));
}

TEST_CASE("highlightMatches：多槽集合每个都命中，集合外的槽不亮") {
	constexpr std::array<uint32_t, 3> slots{2u, 5u, 9u};  // 升序 = 契约
	const auto span = std::span<const uint32_t>{slots};
	CHECK(highlightMatches(span, 2u));   // 首项
	CHECK(highlightMatches(span, 5u));   // 中间项（front()==slot 的变异在这里红）
	CHECK(highlightMatches(span, 9u));   // 末项
	CHECK_FALSE(highlightMatches(span, 0u));
	CHECK_FALSE(highlightMatches(span, 6u));  // 相邻但不在集合里
	CHECK_FALSE(highlightMatches(span, 100u));
}

/** 建一个带 MeshRef 的实体（槽号 = slot）；parent 非 null 时挂 Relationship。 */
entt::entity addPrim(entt::registry& rg, uint32_t slot, entt::entity parent) {
	const entt::entity e = rg.create();
	rg.emplace<MeshRef>(e, MeshRef{.asset = 1u, .objectSlot = slot});
	if (parent != static_cast<entt::entity>(entt::null))
		rg.emplace<Relationship>(e, Relationship{.parent = parent});
	return e;
}

TEST_CASE("collectHighlightSlots：选根亮整棵子树，选枝只亮那一枝，空选中 = 空集合") {
	entt::registry rg;
	const entt::entity root = rg.create();  // 根无 MeshRef（模型根）
	const entt::entity branch = rg.create();
	rg.emplace<Relationship>(branch, Relationship{.parent = root});
	// 🔴 创建序 = 槽号升序：EnTT view 逆创建序迭代 ⟹ 不排序时集合是降序（M5 才红）。
	const entt::entity near = addPrim(rg, 5u, root);     // 深度 1 → 根
	const entt::entity deep = addPrim(rg, 9u, branch);   // 深度 2 → 根
	const entt::entity other = addPrim(rg, 7u, static_cast<entt::entity>(entt::null));  // 不相干
	(void)deep; (void)near; (void)other;

	std::vector<uint32_t> slots;
	collectHighlightSlots(rg, root, slots);
	REQUIRE(slots.size() == 2u);
	CHECK(slots[0] == 5u);  // 升序
	CHECK(slots[1] == 9u);  // 深层后代也收进来（只比 e==selected 的变异在这里红）

	collectHighlightSlots(rg, branch, slots);
	REQUIRE(slots.size() == 1u);
	CHECK(slots[0] == 9u);  // 只亮那一枝，兄弟节点（槽 5）不亮

	collectHighlightSlots(rg, other, slots);
	REQUIRE(slots.size() == 1u);
	CHECK(slots[0] == 7u);

	collectHighlightSlots(rg, static_cast<entt::entity>(entt::null), slots);
	CHECK(slots.empty());
}

TEST_CASE("collectHighlightSlots：选中摆放根时，同场景根下的地形子树一个槽都不进集合") {
	entt::registry rg;
	// 地形与摆放共用场景根：错的判据（“与选中共享祖先”）会在这里把地形也收进来。
	const entt::entity sceneRoot = rg.create();
	const entt::entity terrainRoot = rg.create();
	rg.emplace<Relationship>(terrainRoot, Relationship{.parent = sceneRoot});
	const entt::entity terrainMid = rg.create();
	rg.emplace<Relationship>(terrainMid, Relationship{.parent = terrainRoot});
	const entt::entity terrainDeep = addPrim(rg, 100u, terrainMid);
	const entt::entity terrainNear = addPrim(rg, 101u, terrainRoot);
	(void)terrainDeep; (void)terrainNear;
	// 摆放 = 资产组实例根 + 两个成员图元（apply 的绑定实体就是 root）。
	const entt::entity placementRoot = rg.create();
	rg.emplace<Relationship>(placementRoot, Relationship{.parent = sceneRoot});
	const entt::entity body = addPrim(rg, 7u, placementRoot);
	const entt::entity roof = addPrim(rg, 8u, placementRoot);
	(void)body; (void)roof;

	std::vector<uint32_t> slots;
	collectHighlightSlots(rg, placementRoot, slots);
	REQUIRE(slots.size() == 2u);
	CHECK(slots[0] == 7u);
	CHECK(slots[1] == 8u);
	CHECK(std::ranges::find(slots, 100u) == slots.end());  // 地形深层图元不进
	CHECK(std::ranges::find(slots, 101u) == slots.end());  // 地形近层图元也不进

	// 阳性对照：同一夹具里选地形根，地形两枚都亮（证明上面的“不进集合”不是恒空）。
	collectHighlightSlots(rg, terrainRoot, slots);
	REQUIRE(slots.size() == 2u);
	CHECK(slots[0] == 100u);
	CHECK(slots[1] == 101u);
}

}  // namespace

}  // namespace Knodax
