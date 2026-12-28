module;
// GMF 只放第三方头（STL 走 import kdxstd）。entt 进 GMF 的理由 = 本模块的**输入形态**就是
// registry 视图；先例 = render_list.cppm 的同一行 include。
export module rtgi_tlas_instances;
import kdxentt;
import kdxglm;

import kdxstd;
import scene_context;  // MeshRef / Transform / NextObjectSlot
import rtgi_tlas_desc;  // TlasInstanceDesc（纯值；本模块零 kdxvk）

/**
 * rtgi_tlas_instances —— 「场景里有哪些 TLAS 实例」的**唯一**那份遍历（kdxscene）
 *
 * ## 这条缝是什么
 * 同一件事有**两个调用点**，而它们必须给出同一个答案：
 *  - **启动期**：`main:rtgi_boot::buildSceneTlas` 拿它建那枚 TLAS；
 *  - **逐帧**：`render_list:impl::mirrorObjectTables` 拿它填 `FrameDrawList::rtgiTlasInstances`，
 *    最终喂给 `RtAssembly::updateTlasInstances`（门 `rtgi.dynamic_tlas`）。
 * 两份遍历各写一遍的失效形态不是"重复代码"，而是**两边可以不一样**：漏掉一个守卫、多一条过滤、
 * 忘了复合 spin……而 TLAS 与光栅的对账（决定 B）判的恰好是"两边是否一致"——用两份实现去验
 * 一致性，那条判据就退化成同义反复。
 *
 * ## 为什么单独成模块，而不是住在 render_list.cppm
 * 两个理由都是硬的：① `render_list:impl` 实测 459/500 代码行，再塞一个跨模块接缝函数就是
 * 把结构问题藏起来；② 更重要的判据是**职责**——`render_list` 生产的是**光栅**那份（
 * `view<Transform, MeshRef, MaterialRef, CullSphere>` 加两条守卫：画得出来的才进表），
 * 本模块生产的是**射线**那份（`view<MeshRef, Transform>`：射线打得到 ≠ 画得出来，无管线条目 /
 * 0 三角形的实体照样进 TLAS）。两条视图**刻意不同**，把它们放进同一个模块，下一个人就会
 * 顺手共用其中一条——那正是"光栅画着而射线打不到"这类静默分叉的入口。两者的差集不是静默的：
 * 首帧对账的 `光栅未写=` 计数把它读出来（读数进 INFO 行）。
 *
 * ## 空间契约（🔴 本模块只复合 spin，**不减任何原点**）
 * 产出的 `world` 是**绝对空间**的 `spin × Transform::absolute`。减 RT 原点只发生在
 * `placeTlasInstances` 那一处（全仓唯一那条减法在 `coordinate_rebase::toRelative`）。
 * 生产侧若先减一次，就出现第二种"相对化"次序（先减后收窄 / 先收窄后减只差一次舍入，
 * 而对账判据看不到那个差）。
 */

namespace Knodax {

/**
 * 扫 `view<MeshRef, Transform>` 产 TLAS 实例描述。
 *
 * @param rg   场景 registry（读 MeshRef / Transform / NextObjectSlot）
 * @param spin 本帧 spin 矩阵；🔴 **nullptr = 不复合**，`world` 逐字取 `tf.absolute`
 *        （启动期那条路走这一档：与"本刀之前"的 buildSceneTlas 逐位相同，不多算一次乘法——
 *        `dmat4(单位阵) × absolute` 在 IEEE 下**不保证**逐位返回自身，`−0.0` 会被加法洗成 `+0.0`）
 * @return 实例描述（顺序 = entt 视图序；`placeTlasInstances` 不认输入序，按 objectSlot 落位）
 */
export inline std::vector<TlasInstanceDesc> collectTlasInstances(entt::registry& rg,
	const glm::mat4* spin, std::span<const uint8_t> transmissiveBySlot = {}) {
	std::vector<TlasInstanceDesc> instances;
	// 稠密 0..M-1（NextObjectSlot 单调领取）⟹ 上界就是它，省掉一次 realloc（原 buildSceneTlas 同口径）。
	instances.reserve(rg.ctx().get<NextObjectSlot>().next);
	// 🔴 自发光灯具实例标记的**唯一落点**（SSOT）：`Light::ownerSlot` 指向的 MeshRef 槽在 TLAS 里
	// 带 `kTlasMaskEmissiveFixture`，其余带 `kTlasMaskNormal`。DI 可见性射线用 0xFD 掩码在 TLAS
	// 硬件遍历层跳过灯具自身实例。无 Light 存储 / 无 ownerSlot ≥ 0 时表为空（不加任何标记、零行为变化）。
	std::vector<uint8_t> fixtureSlots;
	if (static_cast<const entt::registry&>(rg).storage<Light>() != nullptr)
		rg.view<Light>().each([&](const Light& light) {
			if (light.ownerSlot < 0)
				return;
			const auto slot = static_cast<uint32_t>(light.ownerSlot);
			if (slot >= fixtureSlots.size())
				fixtureSlots.resize(static_cast<size_t>(slot) + 1u, 0u);
			fixtureSlots[slot] = 1u;
		});
	rg.view<MeshRef, Transform>().each([&](const MeshRef& meshRef, const Transform& tf) {
		// 指定初始化（债-118：位置式聚合初始化让"同类型换序 / 字段改名 / 漏项"三件事全部
		// 静默不红——objectSlot 与 assetId 同为 uint32_t，换序不报错也不响，只会把 BLAS 挂错实例）
		const bool isFixture = meshRef.objectSlot < fixtureSlots.size()
			&& fixtureSlots[meshRef.objectSlot] != 0u;
		const bool isTransmissive = !isFixture && meshRef.objectSlot < transmissiveBySlot.size()
			&& transmissiveBySlot[meshRef.objectSlot] != 0u;
		const uint8_t mask = isFixture ? kTlasMaskEmissiveFixture
			: (isTransmissive ? kTlasMaskTransmissive : kTlasMaskNormal);
		instances.push_back(TlasInstanceDesc{
			.objectSlot = meshRef.objectSlot,
			.assetId = meshRef.asset,
			// 复合在 double 域做（与光栅那份 `toRelativeModel` 同一个顺序：先转、减原点留给下游），
			// 于是"TLAS 与光栅是否一致"这件事判的是真事实，而不是两份不同精度的实现之差。
			.world = spin ? glm::dmat4(*spin) * tf.absolute : tf.absolute,
			.instanceMask = mask,
		});
	});
	return instances;
}

}  // namespace Knodax
