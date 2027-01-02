module;
export module render_list_point_shadow;
import kdxglm;

// 点光 EVSSM 的 CPU 帧数据 + draw 发射（I2 Phase 3a）。
//
// ## 为什么是一个独立模块（拆的判据 = 职责边界）
// 本模块只回答两件事：**哪些点光进图集、每面矩阵/参数是什么**（纯选择）与**每面发哪些
// draw**（纯发射）。它不遍历 ECS、不排序透明段、不碰级联阴影几何；调用点（renderListSystem）
// 只搬事实。判据全部是无设备纯函数 ⟹ tests/test_point_shadow_evssm_data.cppm 毫秒级直打，
// 不必起 registry / 设备。
//
// ## 与 GPU 侧的边界（Phase 3a 的射程）
// 本批只做数据与 draw 列表：深度图集渲染器（PointEvssmShadow）、矩派生、采样接线在后续
// worker。这里的 face view-proj 由 point_evssm_layout 的同一份算术生成，后续 GPU 渲染器与
// 测试共用它。
//
// 本模块还承接 `ShadowCandidate` 契约（阴影投影体候选类型；阶段 2b 从 render_list 拆出，
// render_list 以 export import 再导出保持既有调用点零改动），使 render_list ↔ 本模块不再互相 import。
//
// ## 旧档不变
// `point_shadows = "off"/"rt"/"rt_ssp"`：不选灯（块 = emptyPointShadowFaceBlock，映射全 −1）、
// 不发射任何 draw ⟹ 旧档的 scene data 字节与 draw 序列逐位不变。

import kdxstd;
import scene_context;         // Light（ECS 灯组件）
import coordinate_rebase;     // toRelative（全仓唯一「绝对 → 相对」换算入口）
import shadow_config;         // PointShadowMode / PointShadowPolicy / kPointShadowEvssmMaxLights
import scene_forward_types_generated;  // PointShadowFaceBlock + 容量常量（schema 单一真相源）
import point_evssm_layout;     // pointEvssmAtlasLayout / pointEvssmNearPlane / pointEvssmFaceViewProj
import frame_draw_list;       // FrameDrawList / DrawCall / ShadowDrawArgs / emptyPointShadowFaceBlock
import asset_table;           // kInvalidPipelineIndex（MASK 管线缺省哨兵）

namespace Knodax {

/**
 * 阴影投影体候选（★18-B2 抬为可测接缝的契约类型；实体遍历内先攒，循环结束后才定光空间体）。
 *
 * 为何要两段：光空间盒的 Z 下界依赖**全部投影体**的 AABB，而剔除要用这个盒——顺序上必须
 * 先知道盒才能判"谁在盒内"。候选表只存标量，1591 个 primitive 也只有几十 KB。
 * 簇路径三字段（★18-B2）：`meshletPipeline == kInvalidPipelineIndex` = **本图元不切**（逐级都走
 * 旧 mesh 管线）。⚠ 2026-11-01 起**级号不再是判据**：可切就四级都切（含 c0）——级号参与判据
 * 会让同一块表面在两级得到不同答案（有影 / 没影），那就是随相机前后平移的级间硬缝。
 */
export struct ShadowCandidate {
	glm::vec3 center;     // 世界球心
	float radius;         // 世界球半径
	uint32_t objectSlot;  // = MeshRef.objectSlot（push.objectIndex）
	uint32_t pipeline;    // = asset.shadowPipelineIndex（旧 mesh 管线：不可切 / 无簇产物回落用）
	uint32_t groups;      // = asset.groupCount（旧管线的 task 数）
	/** 🔴 **MASK cutout 的旧 mesh 管线**（= asset.shadowMaskPipelineIndex）。非 kInvalid 时
	 *  `emitLegacyShadowDraw` 用它**取代** `pipeline`（同一条 draw、唯一差别 = frag 采 baseColor
	 *  的 alpha 后 discard）。与级号无关：四级同源 ⟹ 同一块材质在每级得到同一个答案。 */
	uint32_t maskPipeline = kInvalidPipelineIndex;
	// ── 簇路径（★18-B2 远级联 LOD）：发射条件四条 → collectShadowCasters ──
	uint32_t meshletPipeline = kInvalidPipelineIndex;  ///< = asset.shadowMeshletPipelineIndex（无效 = 不切）
	/** ★M-1b：真 MDI 条目下标（= asset.shadowMeshletMdiPipelineIndex）。kInvalid = 本帧没有
	 *  MDI 宿主（门关未烘 / 载体未建）⟹ emitShadowCasters 对可切候选继续走逐条簇 draw。 */
	uint32_t meshletMdiPipeline = kInvalidPipelineIndex;
	/** 🔴 **选级簇数**（LOD 表 bySlot[slot].count），**不是** task 数——×2 换算唯一真相源 =
	 *  render_list_impl 的 meshletTaskCount（emitShadowCasters 消费点执行）。 */
	uint32_t meshletGroups = 0;
	uint32_t clusterStart = 0;  ///< 相对 ObjectClusterRange::base 的偏移（原样进 12B push）
	// ── ★18-B2 近级（级联 c0）分立选级：emitShadowCasters 只在 **c0** 读这两个字段 ──
	/** 🔴 **c0 用**的近级选级簇数（由 `MeshletShadowLodTable::Entry::nearCount` 搬运）。
	 *  与上面 `meshletGroups`（= 远级 c1..c3 用）的差别只在**数值可以不同**，口径逐字同：
	 *  存**簇数**而不是 task 数（×2 唯一真相源仍是 `meshletTaskCount`）。
	 *  ⚠ 表里 `nearCount == 0` 是「未填 = 跟随远级」，那层回落**只在 `collectShadowCasters` 做一
	 *  次**（填成远级值）⟹ 走到本结构的候选，凡 `meshletGroups > 0` 必有 `nearMeshletGroups > 0`；
	 *  手搭候选的测试要自己填（否则 c0 发一条 task=0 的空 draw，那是测试的形态错、不是生产漏）。 */
	uint32_t nearMeshletGroups = 0;
	uint32_t nearClusterStart = 0;  ///< c0 用的 clusterStart（同 `clusterStart` 口径）
	// ── N10 P3 阴影代理**钉段**（`ShadowProxyTable` 的搬运，四字段全 0 = 本候选没有钉段）──
	// 🔴 表不存在（门关）= 装配层根本不建 = 这里全 0 = **一条 draw 都不多发**（"存在即生效"，
	// 与上面 meshletPipeline 的 kInvalid 同构）。判据本体不在这里（`pinActive`，kdxbase 纯函数），
	// 本结构只搬**事实**：产物局部半径 + 世界换算，不搬"该不该钉"的结论（结论逐级联变）。
	uint32_t pinnedStart = 0;      ///< 相对 ObjectClusterRange::base（与 clusterStart 同口径）
	uint32_t pinnedCount = 0;      ///< 被钉簇数（0 = 无钉段；≥1 才可能多发一条 c1..c3 的 draw）
	float pinnedRadius = 0.0f;     ///< 被钉簇段的包围球半径（**产物局部单位**，未乘 worldScale）
	float pinnedWorldScale = 0.0f;  ///< 产物局部单位 → 世界米（实体矩阵基向量长度，见 collect 侧）
};


namespace {

/** 亮度权重（Rec. 709）：只用于选灯排序，不是光照公式。 */
constexpr glm::vec3 kLuminanceWeights{0.2126f, 0.7152f, 0.0722f};

/** 单盏候选灯的排序键（权重降序、下标升序；字段是世界/范围的原值副本，选中后直接用）。 */
struct PointLightCandidate {
	double weight = 0.0;
	uint32_t index = 0;      // 场景灯下标（Light::index）
	glm::dvec3 position{0.0};  // 绝对层
	float range = 0.0f;
	float radius = 0.0f;
	int32_t ownerSlot = -1;  // Light::ownerSlot（-1 = 无主；发射段据此排除灯具自身）
};

/** glm 列主序矩阵 → 契约 ObjectMatrix（列直拷，与 scene data 其余矩阵写端同法）。 */
ObjectMatrix objectMatrixOf(const glm::mat4& m) {
	return ObjectMatrix{.c0 = m[0], .c1 = m[1], .c2 = m[2], .c3 = m[3]};
}

/** 契约 ObjectMatrix → glm 列主序矩阵（objectMatrixOf 的逆；逐面视锥提取用）。 */
glm::mat4 mat4OfObjectMatrix(const ObjectMatrix& m) {
	glm::mat4 out;
	out[0] = m.c0;
	out[1] = m.c1;
	out[2] = m.c2;
	out[3] = m.c3;
	return out;
}

/** 未入选槽的 ownerSlot 哨兵数组（全 −1 = 无主；避免聚合初始化默认成 0 = 0 号槽自排）。 */
std::array<int32_t, kPointShadowEvssmMaxLights> emptyOwnerSlots() {
	std::array<int32_t, kPointShadowEvssmMaxLights> slots{};
	slots.fill(-1);
	return slots;
}

/**
 * 过滤并构造一盏候选点光（入选判据 + 权重排序键，纯值）。
 * 过滤：定向光、`dynamicOnly` 下的非 Dynamic 点光、零/负亮度、零/负范围。
 * @param L ECS 灯组件（只读）
 * @param cameraPosition 相机绝对位置（权重距离²分母）
 * @param dynamicOnly true = 只收 `type == 1 && mobility == Dynamic`
 * @param out 入选时写入候选（否则不动）
 * @return true = 入选
 */
bool collectPointLightCandidate(const Light& L, const glm::dvec3& cameraPosition,
	bool dynamicOnly, PointLightCandidate& out) {
	if (L.type == 0u)  // 定向光不进点光图集
		return false;
	if (dynamicOnly && (L.type != 1u || L.mobility != LightMobility::Dynamic))
		return false;  // di.raster：静态点光已走静态八面体图集，不占动态槽也不计溢出
	const glm::vec3 radiance = L.color * L.intensity;
	const float luminance = glm::dot(radiance, kLuminanceWeights);
	if (!(luminance > 0.0f) || !(L.range > 0.0f))
		return false;
	const glm::dvec3 delta = cameraPosition - L.position;
	const double distSq = glm::dot(delta, delta);
	const double weight = static_cast<double>(luminance)
		* static_cast<double>(L.range) * static_cast<double>(L.range)
		/ std::max(distSq, 1e-4);
	out = PointLightCandidate{.weight = weight, .index = L.index, .position = L.position,
		.range = L.range, .radius = L.radius, .ownerSlot = L.ownerSlot};
	return true;
}

}  // namespace

/**
 * 点光 EVSSM 的本帧选择结果：scene data 块 + 槽位账（哪些场景灯进了哪个图集槽）。
 *
 * `lightIndexBySlot` 是发射段与日志用的**同一份账**（slot → 场景灯下标），不另算一遍
 * （算两遍 = 迟早一份忘了排序口径）。
 * `overflowLightCount` = 超出动态阴影预算的候选点光数（判据 D7 可观测溢出计数；
 * 静态点光在 `dynamicOnly` 下严格跳过、不占动态槽也不计溢出）。
 * `ownerSlots` 逐槽记 `Light::ownerSlot`（未入选槽 = −1），发射段据此排除灯具自身几何。
 * `culledFaceDraws` 由 `emitPointFaceShadowCalls` 返回、调用方按需回填（逐面视锥/距离/
 * `ownerSlot` 剔除掉的候选-面数）。
 */
export struct PointEvssmFrameSelection {
	PointShadowFaceBlock block = emptyPointShadowFaceBlock();  ///< binding 74 的线上字节
	uint32_t slotCount = 0;  ///< 入选灯数（0 = 本档不选或没有合格灯）
	std::array<uint32_t, kPointShadowEvssmMaxLights> lightIndexBySlot{};  ///< 槽 → 场景灯下标
	uint32_t overflowLightCount = 0u;  ///< 超动态阴影预算的候选点光数（判据 D7）
	std::array<int32_t, kPointShadowEvssmMaxLights> ownerSlots = emptyOwnerSlots();  ///< 槽 → Light::ownerSlot
	uint32_t culledFaceDraws = 0u;  ///< emit 返回的剔除计数（可选回填）
};

namespace {

/**
 * 单个候选是否通过某面的三项剔除（① ownerSlot 排除灯具自身；② 范围包围球距离粗筛；
 * ③ 逐面视锥剔球）。三条件任一失败 = false（不发 draw）。
 * @param faceFrustum 该面从 block.viewProj 提取的视锥
 * @param lightPosRange 该槽的渲染相对位置 + range（block.lightPositionRange）
 * @param ownerSlot 该槽的 Light::ownerSlot（−1 = 无主）
 * @param cand 阴影投影体候选（中心 = 渲染相对空间）
 * @return true = 通过全部三项，应发 draw
 */
bool shadowCandidatePassesFaceCull(const Frustum& faceFrustum, const glm::vec4& lightPosRange,
	int32_t ownerSlot, const ShadowCandidate& cand) {
	if (ownerSlot >= 0 && cand.objectSlot == static_cast<uint32_t>(ownerSlot))
		return false;  // 剔除 ①：灯具自身（灯罩/灯泡）不挡自己的光
	const glm::vec3 lightPos = glm::vec3(lightPosRange);
	const glm::vec3 diff = cand.center - lightPos;
	const float maxDist = lightPosRange.w + cand.radius;
	if (glm::dot(diff, diff) > maxDist * maxDist)
		return false;  // 剔除 ②：完全在灯照范围（range + 半径）之外
	return sphereInFrustum(faceFrustum, cand.center, cand.radius);  // 剔除 ③：逐面视锥
}

/**
 * 发射一个灯槽（slot）6 个面的阴影 draw 段（face 0..5 主序，候选序保序）。
 * 前置：`out.pointShadowBoundaries` 已 resize 到 49 且 `pointShadowArgs/Calls` 已按总上界
 * reserve（pushData 地址稳定）。写 `boundaries[faceSlot+1]`，不改 slot 之外的段。
 * @param selection 选灯结果（block 面矩阵/灯位与 ownerSlots）
 * @param slot 灯槽号（< slotCount）
 * @param candidates 阴影投影体候选
 * @param out 帧绘制列表（追加 push args / calls / 写 boundaries）
 * @return 本槽 6 面被剔除的候选-面数
 */
uint32_t emitSlotFaceShadowCalls(const PointEvssmFrameSelection& selection, uint32_t slot,
	std::span<const ShadowCandidate> candidates, FrameDrawList& out) {
	const glm::vec4 lightPosRange = selection.block.lightPositionRange[slot];
	const int32_t ownerSlot = selection.ownerSlots[slot];
	uint32_t culled = 0u;
	for (uint32_t face = 0; face < kPointShadowEvssmFaceCount; ++face) {
		const uint32_t faceSlot = slot * kPointShadowEvssmFaceCount + face;
		const Frustum faceFrustum
			= extractFrustum(mat4OfObjectMatrix(selection.block.viewProj[faceSlot]));
		for (const ShadowCandidate& cand : candidates) {
			if (!shadowCandidatePassesFaceCull(faceFrustum, lightPosRange, ownerSlot, cand)) {
				++culled;
				continue;
			}
			const uint32_t pipeline = cand.maskPipeline != kInvalidPipelineIndex
				? cand.maskPipeline : cand.pipeline;
			out.pointShadowArgs.push_back(ShadowDrawArgs{cand.objectSlot, faceSlot});
			const ShadowDrawArgs& args = out.pointShadowArgs.back();
			out.pointShadowCalls.push_back(DrawCall{pipeline,
				std::as_bytes(std::span<const ShadowDrawArgs>{&args, 1}), cand.groups});
		}
		out.pointShadowBoundaries[faceSlot + 1]
			= static_cast<uint32_t>(out.pointShadowCalls.size());
	}
	return culled;
}

}  // namespace

/**
 * 从 ECS 灯列表选点光进 EVSSM 图集并填 face 数据块（纯函数，无 registry / 无设备）。
 *
 * ## 判据（逐条，全部在这里）
 *  · 只收**点光**：`type != 0`（0 = 定向光，主光不进图集）；
 *  · `dynamicOnly == true`（`di.raster` 落图，静态点光已由阶段 2 静态八面体阴影图集覆盖）：
 *    仅收 `type == 1 && mobility == LightMobility::Dynamic`，静态点光严格跳过（不占动态槽、
 *    0 溢出）；`dynamicOnly == false` 保持旧口径（所有点光候选）；
 *  · 正辐亮度：`luminance(color × intensity) > 0`（关掉的灯不占预算）；
 *  · 正范围：`range > 0`（无衰减半径 = 无阴影语义）；
 *  · 权重 = `luminance × range² / max(distSq(相机, 灯), 1e-4)`（近处/亮/大范围的优先；
 *    1e-4 防灯恰好落在相机上时除零）；
 *  · 排序 = 权重降序、**灯下标升序**兜底（同权重的确定性 tiebreak，不依赖 view 迭代序）；
 *  · 取前 `min(policy.evssmMaxLights, 8)`；超预算候选数记进 `overflowLightCount`（判据 D7）；
 *    入选集合**再按下标升序**分配图集槽 0..M−1（槽位稳定：灯下标不变 ⟹ 槽不变，帧间不因
 *    权重抖动换槽）。
 *
 * ## 填充
 *  · 入选灯：`lightPositionRange`（渲染相对位置, range）、`lightParams`（radius, near,
 *    tileBase = slot×6, selected = 1）、`lightAtlas`（faceRes, cols, atlasSize, maxMip）、
 *    每面 `viewProj` 与 `nearRange`；`lightTileBase[场景灯下标]` = tileBase（只对下标 < 32，
 *    其余保持 −1 = 回退 RT 后端）；`ownerSlots[slot]` = `Light::ownerSlot`；
 *  · 未入选槽、未选中的面：保持 `emptyPointShadowFaceBlock` 的零（映射 −1）；
 *  · `off`/`rt`/`rt_ssp`：原样返回零块（旧档不读 = 构造性逐位不变）。
 * @param lights ECS 灯列表（调用点由 `rg.view<Light>()` 收集；顺序无关，函数自己排序）
 * @param cameraPosition 相机位置（**绝对层**，与 Light::position 同域）
 * @param origin 本帧渲染原点（绝对层；toRelative 做唯一的减法）
 * @param mode 点光阴影档位
 * @param policy 点光阴影策略（只用 evssmMaxLights / evssmFaceResolution）
 * @param dynamicOnly true = 只收 Dynamic 点光（`di.raster` 模式；默认 false 兼容旧调用）
 * @return 选择结果（块 + 槽账 + 溢出计数）
 */
export [[nodiscard]] PointEvssmFrameSelection selectPointEvssmLights(std::span<const Light> lights,
	const glm::dvec3& cameraPosition, const glm::dvec3& origin, PointShadowMode mode,
	const PointShadowPolicy& policy, bool dynamicOnly = false) {
	PointEvssmFrameSelection out;
	if (!pointShadowEvssmDataActive(mode))
		return out;
	const uint32_t budget = std::min(policy.evssmMaxLights, kPointShadowEvssmMaxLights);
	std::vector<PointLightCandidate> candidates;
	candidates.reserve(lights.size());
	for (const Light& L : lights) {
		PointLightCandidate cand;
		if (collectPointLightCandidate(L, cameraPosition, dynamicOnly, cand))
			candidates.push_back(cand);
	}
	// 权重降序、下标升序：两键全序 ⟹ 与输入顺序无关（sort 而不是 stable_sort 也确定）。
	std::ranges::sort(candidates, [](const PointLightCandidate& a, const PointLightCandidate& b) {
		if (a.weight != b.weight)
			return a.weight > b.weight;
		return a.index < b.index;
	});
	if (candidates.size() > budget) {
		out.overflowLightCount = static_cast<uint32_t>(candidates.size() - budget);
		candidates.resize(budget);
	}
	// 槽位按下标升序（稳定性）：入选集合与预算无关地重新排序。
	std::ranges::sort(candidates, {}, &PointLightCandidate::index);
	const PointEvssmAtlasLayout atlas
		= pointEvssmAtlasLayout(budget, policy.evssmFaceResolution);
	out.slotCount = static_cast<uint32_t>(candidates.size());
	for (uint32_t slot = 0; slot < out.slotCount; ++slot) {
		const PointLightCandidate& c = candidates[slot];
		const glm::vec3 posRelative = toRelative(c.position, origin);
		const float nearPlane = pointEvssmNearPlane(c.range);
		const float tileBase = static_cast<float>(slot * kPointShadowEvssmFaceCount);
		out.lightIndexBySlot[slot] = c.index;
		out.ownerSlots[slot] = c.ownerSlot;
		out.block.lightPositionRange[slot] = glm::vec4{posRelative, c.range};
		out.block.lightParams[slot]
			= glm::vec4{c.radius, nearPlane, tileBase, 1.0f};  // w = selected
		out.block.lightAtlas[slot] = glm::vec4{
			static_cast<float>(policy.evssmFaceResolution), static_cast<float>(atlas.cols),
			static_cast<float>(atlas.atlasSize), static_cast<float>(atlas.maxMip)};
		// 场景灯下标映射：容量 32（lightTileBase 是 8×vec4 扁平表）；超出的灯保持 −1
		// （= 不在图集 ⟹ 采样端回退 RT 后端，不静默丢灯）。
		if (c.index < kPointShadowEvssmLightIndexCapacity)
			out.block.lightTileBase[c.index >> 2][c.index & 3u] = tileBase;
		for (uint32_t face = 0; face < kPointShadowEvssmFaceCount; ++face) {
			const uint32_t faceSlot = slot * kPointShadowEvssmFaceCount + face;
			out.block.viewProj[faceSlot]
				= objectMatrixOf(pointEvssmFaceViewProj(posRelative, c.range, face));
			out.block.nearRange[faceSlot] = glm::vec4{nearPlane, c.range, 0.0f, 0.0f};
		}
	}
	return out;
}

/**
 * 把选择结果展开成逐 face 的阴影 draw 段（纯函数，无设备；光栅直接光阶段 3 批 3A 逐面剔除）。
 *
 * 形态 = faceSlot 主序（slot 按灯下标升序、face 0..5），face 内 = 候选序（与阴影段同源：
 * 实体迭代序 = 确定性）。每个入选 face 只对通过三条剔除的候选发一条
 * `DrawCall{pipeline, pushData = ShadowDrawArgs{objectSlot, faceSlot}, groupCount = groups}`：
 *  · pipeline = MASK 管线有效时优先 `maskPipeline`（cutout 要采 baseColor 的 alpha），否则
 *    `pipeline`（与旧阴影段同一条判据）；
 *  · 剔除 ①：`ownerSlot >= 0 && cand.objectSlot == ownerSlot` → 跳过灯具自身（灯罩/灯泡）；
 *  · 剔除 ②：包围球距离粗筛 `|cand.center − lightPos|² > (range + cand.radius)²` → 跳过；
 *  · 剔除 ③：逐面视锥剔球 `!sphereInFrustum(faceFrustum, cand.center, cand.radius)` → 跳过。
 *    三条件全过才发 draw（判据 D7；旧 v1 的「6 面各画一遍全部候选」已删）。
 *
 * 边界数组长度恒 = `kPointShadowEvssmFaceCapacity + 1`（49）：未入选 face 的段为空
 * （两界相等）。`selection.slotCount == 0`（off/rt/rt_ssp 或无灯）时三个输出向量全空
 * （旧档零字节）。
 *
 * 🔴 pushData 指向本函数写进 `out.pointShadowArgs` 的字节：先 reserve 精确总数再逐条 push
 * ⟹ 元素地址稳定（span 活到录制结束，同 DrawCall::pushData 生命周期规则）。
 * @param selection 选灯结果（selectPointEvssmLights；block 位置/矩阵与 ownerSlots 被读）
 * @param candidates 阴影投影体候选（collectShadowCasters 的产物，中心 = 渲染相对空间）
 * @param out 帧绘制列表（pointShadowCalls / pointShadowBoundaries / pointShadowArgs 被整体重写）
 * @return 被逐面剔除掉的候选-面数（`culledFaceDraws`；可观测诊断，调用方按需回填）
 */
export uint32_t emitPointFaceShadowCalls(const PointEvssmFrameSelection& selection,
	std::span<const ShadowCandidate> candidates, FrameDrawList& out) {
	out.pointShadowCalls.clear();
	out.pointShadowBoundaries.clear();
	out.pointShadowArgs.clear();
	if (selection.slotCount == 0)
		return 0u;
	const uint32_t faceSlots = selection.slotCount * kPointShadowEvssmFaceCount;
	const size_t total = static_cast<size_t>(faceSlots) * candidates.size();
	out.pointShadowArgs.reserve(total);
	out.pointShadowCalls.reserve(total);
	out.pointShadowBoundaries.resize(kPointShadowEvssmFaceCapacity + 1);
	out.pointShadowBoundaries[0] = 0;
	uint32_t culledFaceDraws = 0u;
	for (uint32_t slot = 0; slot < selection.slotCount; ++slot)
		culledFaceDraws += emitSlotFaceShadowCalls(selection, slot, candidates, out);
	for (uint32_t faceSlot = faceSlots; faceSlot < kPointShadowEvssmFaceCapacity; ++faceSlot)
		out.pointShadowBoundaries[faceSlot + 1]
			= static_cast<uint32_t>(out.pointShadowCalls.size());
	return culledFaceDraws;
}

}  // namespace Knodax
