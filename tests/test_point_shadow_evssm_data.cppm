module;
/**
 * test_point_shadow_evssm_data —— I2 Phase 3a：点光 EVSSM 的 CPU 数据与 draw 发射。
 *
 * ## 钉什么
 * (a) **图集布局数学**（pointEvssmAtlasLayout）：cols = ceil(sqrt(6·maxLights)) 的整数闭式、
 *     atlasSize = cols×faceRes、mip 级数 = min(8, floor(log2(faceRes))+1)、maxMip = 级数−1；
 *     含 maxLights = 0 / faceRes = 0 的退化输入（不 UB、不出负数）。
 * (b) **近平面夹取**：0.01×range 夹到 [0.02, 0.25]（三个区间各一例）。
 * (c) **面矩阵约定**：+Z 面（face 4）看向 +Z，灯原点处 (0,0,5) 落在裁剪中心且 w=5；+X 面
 *     对同一点的 w=0（面外边界），−Z 面 w<0（背面）——面序 0 +X/1 −X/2 +Y/3 −Y/4 +Z/5 −Z
 *     与极点 up 约定的机器判据。近平面确实进了投影（近处点被裁 vs 远处点不被裁）。
 * (d) **选灯**：只收点光、正亮度、正范围；权重降序 + 下标升序 tiebreak；预算截断；
 *     槽位按下标升序稳定分配。
 * (e) **块填充**：灯位置是渲染相对空间（toRelative 减法）、lightTileBase 默认全 −1、
 *     只有下标 < 32 的入选灯被写 tileBase、lightParams 的 tileBase/selected、lightAtlas 四元。
 * (f) **旧档零块**：off/rt/rt_ssp → 与 emptyPointShadowFaceBlock 相同（映射 −1、selected 0），
 *     emit 后三个 draw 向量全空。
 * (g) **逐 face draw 段**：49 项边界、faceSlot 主序、每 face = 候选序、push 字节 =
 *     {objectSlot, faceSlot} 且由 pointShadowArgs 持有、groupCount = groups、
 *     MASK 管线优先（几何刻意放在两灯中点、半径 1.0：保守球测试下对两灯的 6 面均可见，
 *     逐面视锥/距离/ownerSlot 剔除本体在 tests/test_di_dynamic_shadow.cppm 单独钉）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   ① lightTileBase 默认值从 −1 改成 0 → (f)/(e) 红（未入选灯被当进图集）；
 *   ② 槽位按权重序分配（不重排下标）→ (d) 的 lightIndexBySlot 红；
 *   ③ 权重漏 range² 或除错 distSq → (d) 的预算 1 两臂红；
 *   ④ 面序/up 约定写反 → (c) 的中心/符号断言红；
 *   ⑤ push 字节指向临时量（不 reserve/不持有）→ (g) 的逐条对账（值）或 ASAN（生命周期）；
 *   ⑥ off/rt/rt_ssp 也选灯 → (f) 红；
 *   ⑦ 逐面剔除把可见候选误剔（阈值/矩阵转换错）→ (g) 的 24 条与 culled=0 红。
 */
#include <doctest/doctest.h>

export module test_point_shadow_evssm_data;
import kdxglm;

import kdxstd;
import point_evssm_layout;  // pointEvssmAtlasLayout / pointEvssmNearPlane / pointEvssmFaceViewProj
import render_list_point_shadow;  // selectPointEvssmLights / emitPointFaceShadowCalls
import frame_draw_list;    // FrameDrawList / emptyPointShadowFaceBlock / ShadowDrawArgs
import shadow_config;      // PointShadowMode / PointShadowPolicy / kPointShadowEvssmMaxLights
import scene_forward_types_generated;  // PointShadowFaceBlock + 容量常量
import scene_context;      // Light
import render_list;        // ShadowCandidate
import asset_table;        // kInvalidPipelineIndex

namespace Knodax {
namespace {

Light pointLight(uint32_t index, glm::dvec3 pos, float range, glm::vec3 color = {1.0f, 1.0f, 1.0f},
	float intensity = 1.0f, float radius = 0.5f) {
	Light L;
	L.index = index;
	L.type = 1;
	L.position = pos;
	L.range = range;
	L.color = color;
	L.intensity = intensity;
	L.radius = radius;
	L.direction = glm::vec3{0.0f, -1.0f, 0.0f};
	return L;
}

ShadowCandidate candidate(uint32_t objectSlot, uint32_t pipeline, uint32_t groups,
	uint32_t maskPipeline = kInvalidPipelineIndex) {
	ShadowCandidate c{};
	c.objectSlot = objectSlot;
	c.pipeline = pipeline;
	c.groups = groups;
	c.maskPipeline = maskPipeline;
	return c;
}

bool zeroExceptTileBase(const PointShadowFaceBlock& b) {
	if (b.lightParams[0] != glm::vec4(0.0f) || b.lightAtlas[0] != glm::vec4(0.0f)
		|| b.lightPositionRange[0] != glm::vec4(0.0f) || b.nearRange[0] != glm::vec4(0.0f))
		return false;
	for (const glm::vec4& v : b.lightTileBase)
		if (v != glm::vec4(-1.0f))
			return false;
	const ObjectMatrix zero{
		.c0 = glm::vec4(0.0f), .c1 = glm::vec4(0.0f),
		.c2 = glm::vec4(0.0f), .c3 = glm::vec4(0.0f)};
	for (const ObjectMatrix& m : b.viewProj)
		if (m.c0 != zero.c0 || m.c1 != zero.c1 || m.c2 != zero.c2 || m.c3 != zero.c3)
			return false;
	return true;
}

}  // namespace

TEST_CASE("点光 EVSSM 图集布局：整数闭式 / mip 上限 / 退化输入") {
	const PointEvssmAtlasLayout a8 = pointEvssmAtlasLayout(8, 256);
	CHECK(a8.cols == 7u);        // ceil(sqrt(48)) = 7
	CHECK(a8.atlasSize == 1792u);
	CHECK(a8.mipLevels == 8u);   // min(8, 8+1)
	CHECK(a8.maxMip == 7u);
	const PointEvssmAtlasLayout a4 = pointEvssmAtlasLayout(4, 256);
	CHECK(a4.cols == 5u);        // ceil(sqrt(24)) = 5
	CHECK(a4.atlasSize == 1280u);
	const PointEvssmAtlasLayout a1 = pointEvssmAtlasLayout(1, 256);
	CHECK(a1.cols == 3u);        // ceil(sqrt(6)) = 3
	const PointEvssmAtlasLayout a64 = pointEvssmAtlasLayout(8, 64);
	CHECK(a64.mipLevels == 7u);  // floor(log2 64)+1 = 7（不到 8 级上限）
	CHECK(a64.maxMip == 6u);
	const PointEvssmAtlasLayout a1024 = pointEvssmAtlasLayout(8, 1024);
	CHECK(a1024.mipLevels == 8u);  // 11 级被 8 级上限截断
	CHECK(a1024.maxMip == 7u);
	// 退化输入：0 灯 / 0 面边都不 UB、不出负数。
	const PointEvssmAtlasLayout none = pointEvssmAtlasLayout(0, 256);
	CHECK(none.cols == 0u);
	CHECK(none.atlasSize == 0u);
	const PointEvssmAtlasLayout zeroRes = pointEvssmAtlasLayout(8, 0);
	CHECK(zeroRes.mipLevels == 0u);
	CHECK(zeroRes.maxMip == 0u);
	// 边长恰好填满网格时不多一列（48 面 = ceil(sqrt(48)) = 7 列；36 面 = 6 列整）。
	CHECK(pointEvssmAtlasLayout(6, 128).cols == 6u);
}

TEST_CASE("点光 EVSSM 近平面：0.01×range 夹到 [0.02, 0.25]") {
	CHECK(pointEvssmNearPlane(1.0f) == doctest::Approx(0.02f));   // 下界
	CHECK(pointEvssmNearPlane(10.0f) == doctest::Approx(0.1f));   // 中间
	CHECK(pointEvssmNearPlane(100.0f) == doctest::Approx(0.25f)); // 上界
	CHECK(pointEvssmNearPlane(2.0f) == doctest::Approx(0.02f));   // 0.02 恰好等于下界
}

TEST_CASE("点光 EVSSM 面矩阵约定：+X/−X/+Y/−Y/+Z/−Z 与 up 不共线") {
	// 灯在原点、range 10：近 0.1。
	// +Z 面（face 4）：点 (0,0,5) 在正前方 ⟹ 裁剪中心、w=5（透视 w = 前向距离）。
	const glm::vec4 inFront = pointEvssmFaceViewProj(glm::vec3(0.0f), 10.0f, 4)
		* glm::vec4(0.0f, 0.0f, 5.0f, 1.0f);
	CHECK(inFront.w == doctest::Approx(5.0f));
	CHECK(inFront.x / inFront.w == doctest::Approx(0.0f));
	CHECK(inFront.y / inFront.w == doctest::Approx(0.0f));
	CHECK(inFront.z / inFront.w > 0.0f);   // 0..1 深度（GLM_FORCE_DEPTH_ZERO_TO_ONE）
	CHECK(inFront.z / inFront.w < 1.0f);
	// +X 面（face 0）对同一点：点恰在侧面 90°，w = 0（面边界，不是正面）。
	CHECK((pointEvssmFaceViewProj(glm::vec3(0.0f), 10.0f, 0) * glm::vec4(0.0f, 0.0f, 5.0f, 1.0f)).w
		== doctest::Approx(0.0f));
	// −Z 面（face 5）：同一点在背后 ⟹ w < 0。
	CHECK((pointEvssmFaceViewProj(glm::vec3(0.0f), 10.0f, 5) * glm::vec4(0.0f, 0.0f, 5.0f, 1.0f)).w
		< 0.0f);
	// +X 面（face 0）：点在 (5,0,0) 时是正面中心。
	const glm::vec4 alongX = pointEvssmFaceViewProj(glm::vec3(0.0f), 10.0f, 0)
		* glm::vec4(5.0f, 0.0f, 0.0f, 1.0f);
	CHECK(alongX.w == doctest::Approx(5.0f));
	CHECK(alongX.x / alongX.w == doctest::Approx(0.0f));
	// +Y 面（face 2）：forward +Y、up −Z（极点不共线），点 (0,5,0) 是中心。
	const glm::vec4 alongY = pointEvssmFaceViewProj(glm::vec3(0.0f), 10.0f, 2)
		* glm::vec4(0.0f, 5.0f, 0.0f, 1.0f);
	CHECK(alongY.w == doctest::Approx(5.0f));
	CHECK(alongY.x / alongY.w == doctest::Approx(0.0f));
	CHECK(alongY.y / alongY.w == doctest::Approx(0.0f));
	// 灯位置真的进矩阵：灯在 (1,2,3)，+Z 面看 (1,2,8) 仍是中心。
	const glm::vec4 moved = pointEvssmFaceViewProj(glm::vec3(1.0f, 2.0f, 3.0f), 10.0f, 4)
		* glm::vec4(1.0f, 2.0f, 8.0f, 1.0f);
	CHECK(moved.w == doctest::Approx(5.0f));
	CHECK(moved.x / moved.w == doctest::Approx(0.0f));
	CHECK(moved.y / moved.w == doctest::Approx(0.0f));
}

TEST_CASE("点光 EVSSM 选灯：类型/亮度/范围过滤 + 权重排序 + 下标 tiebreak + 预算") {
	const glm::dvec3 cam{0.0};
	const glm::dvec3 origin{0.0};
	std::vector<Light> lights{
		pointLight(0, {10.0, 0.0, 0.0}, 10.0f),          // 权重 1·100/100 = 1
		pointLight(1, {1.0, 0.0, 0.0}, 10.0f),           // 权重 1·100/1 = 100（最高）
		pointLight(2, {1.0, 0.0, 0.0}, 10.0f),           // 与 1 同权重，下标更大
		pointLight(3, {1.0, 0.0, 0.0}, 10.0f, {0.0f, 0.0f, 0.0f}),  // 零亮度：剔
		pointLight(4, {1.0, 0.0, 0.0}, 0.0f),            // 零范围：剔
	};
	Light sun = pointLight(5, {0.0, 0.0, 0.0}, 10.0f);
	sun.type = 0;  // 定向光：剔
	lights.push_back(sun);
	PointShadowPolicy policy;
	policy.evssmMaxLights = 8;
	const PointEvssmFrameSelection all
		= selectPointEvssmLights(lights, cam, origin, PointShadowMode::evssm, policy);
	REQUIRE(all.slotCount == 3u);  // 0 / 1 / 2
	// 槽位按下标升序（稳定性），与权重序无关。
	CHECK(all.lightIndexBySlot[0] == 0u);
	CHECK(all.lightIndexBySlot[1] == 1u);
	CHECK(all.lightIndexBySlot[2] == 2u);
	// 同权重 (1, 2) 的 tiebreak = 下标升序：预算 1 时选 1（不是 2、也不是更近的重复）。
	policy.evssmMaxLights = 1;
	const PointEvssmFrameSelection top
		= selectPointEvssmLights(lights, cam, origin, PointShadowMode::evssm, policy);
	REQUIRE(top.slotCount == 1u);
	CHECK(top.lightIndexBySlot[0] == 1u);
	// range² 在权重里：距离相同，range 10 的胜过 range 1 的。
	std::vector<Light> byRange{pointLight(7, {5.0, 0.0, 0.0}, 1.0f),
		pointLight(6, {5.0, 0.0, 0.0}, 10.0f)};
	policy.evssmMaxLights = 1;
	CHECK(selectPointEvssmLights(byRange, cam, origin, PointShadowMode::evssm, policy)
			.lightIndexBySlot[0] == 6u);
}

TEST_CASE("点光 EVSSM 块填充：相对位置 / tileBase / 图集四元 / 未入选槽") {
	PointShadowPolicy policy;
	policy.evssmMaxLights = 4;
	policy.evssmFaceResolution = 256;
	const std::vector<Light> lights{pointLight(0, {103.0, 0.0, 0.0}, 10.0f),
		pointLight(1, {1.0, 0.0, 0.0}, 10.0f)};
	const glm::dvec3 origin{100.0, 0.0, 0.0};
	const PointEvssmFrameSelection sel = selectPointEvssmLights(
		lights, glm::dvec3{0.0}, origin, PointShadowMode::hybrid, policy);
	REQUIRE(sel.slotCount == 2u);
	// 位置是渲染相对空间（toRelative 的 double 域减法后收窄）：103 − 100 = 3。
	CHECK(sel.block.lightPositionRange[0].x == doctest::Approx(3.0f));
	CHECK(sel.block.lightPositionRange[0].w == doctest::Approx(10.0f));
	CHECK(sel.block.lightParams[0].z == doctest::Approx(0.0f));  // slot 0 → tileBase 0
	CHECK(sel.block.lightParams[1].z == doctest::Approx(6.0f));  // slot 1 → tileBase 6
	CHECK(sel.block.lightParams[0].w == doctest::Approx(1.0f));  // selected
	CHECK(sel.block.lightParams[0].y == doctest::Approx(0.1f));  // near
	// 图集四元（预算 4 ⟹ cols 5、atlas 1280、mip 8/7）。
	CHECK(sel.block.lightAtlas[0] == glm::vec4(256.0f, 5.0f, 1280.0f, 7.0f));
	// 映射：入选下标 0/1 写 tileBase，其余保持 −1。
	CHECK(sel.block.lightTileBase[0][0] == doctest::Approx(0.0f));
	CHECK(sel.block.lightTileBase[0][1] == doctest::Approx(6.0f));
	CHECK(sel.block.lightTileBase[0][2] == doctest::Approx(-1.0f));
	// 未入选灯槽全零（lightParams.w = 0），且每面 nearRange 只在入选面有值。
	CHECK(sel.block.lightParams[2] == glm::vec4(0.0f));
	CHECK(sel.block.lightAtlas[2] == glm::vec4(0.0f));
	CHECK(sel.block.nearRange[0].x == doctest::Approx(0.1f));
	CHECK(sel.block.nearRange[0].y == doctest::Approx(10.0f));
	CHECK(sel.block.nearRange[12] == glm::vec4(0.0f));  // slot 2 的首面未选
	// 面矩阵不是零矩阵（第 0 面确实被写了）。
	const ObjectMatrix& m0 = sel.block.viewProj[0];
	CHECK((m0.c0 != glm::vec4(0.0f) || m0.c1 != glm::vec4(0.0f)
		|| m0.c2 != glm::vec4(0.0f) || m0.c3 != glm::vec4(0.0f)));
}

TEST_CASE("点光 EVSSM：off/rt/rt_ssp 零块零 draw（旧档构造性不变）") {
	// face 数据/管线只对 evssm/hybrid 生效（rt_ssp 是 RT 后端）；两处消费者共用这条谓词。
	CHECK_FALSE(pointShadowEvssmDataActive(PointShadowMode::off));
	CHECK_FALSE(pointShadowEvssmDataActive(PointShadowMode::rt));
	CHECK_FALSE(pointShadowEvssmDataActive(PointShadowMode::rtSsp));
	CHECK(pointShadowEvssmDataActive(PointShadowMode::evssm));
	CHECK(pointShadowEvssmDataActive(PointShadowMode::hybrid));
	const std::vector<Light> lights{pointLight(0, {1.0f, 0.0f, 0.0f}, 10.0f)};
	const std::vector<ShadowCandidate> cands{candidate(0, 10, 3)};
	for (const PointShadowMode mode : {PointShadowMode::off, PointShadowMode::rt,
			 PointShadowMode::rtSsp}) {
		INFO("mode = ", static_cast<int>(mode));
		const PointEvssmFrameSelection sel = selectPointEvssmLights(
			lights, glm::dvec3{0.0}, glm::dvec3{0.0}, mode, PointShadowPolicy{});
		CHECK(sel.slotCount == 0u);
		CHECK(zeroExceptTileBase(sel.block));
		FrameDrawList list;
		emitPointFaceShadowCalls(sel, cands, list);
		CHECK(list.pointShadowCalls.empty());
		CHECK(list.pointShadowBoundaries.empty());
		CHECK(list.pointShadowArgs.empty());
	}
}

TEST_CASE("点光 EVSSM draw 发射：49 边界 / faceSlot 主序 / push 持有 / MASK 优先") {
	PointShadowPolicy policy;
	policy.evssmMaxLights = 2;
	const std::vector<Light> lights{pointLight(0, {1.0f, 0.0f, 0.0f}, 10.0f),
		pointLight(1, {2.0f, 0.0f, 0.0f}, 10.0f)};
	const PointEvssmFrameSelection sel = selectPointEvssmLights(
		lights, glm::dvec3{0.0}, glm::dvec3{0.0}, PointShadowMode::evssm, policy);
	REQUIRE(sel.slotCount == 2u);
	ShadowCandidate c0 = candidate(7, 100, 3);   // 无 MASK → 用 pipeline
	ShadowCandidate c1 = candidate(9, 101, 5, 200);  // MASK 有效 → 用 maskPipeline
	// 两灯中点、半径 1.0：保守球测试对两灯 6 面均可见（不触发逐面剔除）。
	c0.center = glm::vec3{1.5f, 0.0f, 0.0f};
	c0.radius = 1.0f;
	c1.center = glm::vec3{1.5f, 0.0f, 0.0f};
	c1.radius = 1.0f;
	const std::vector<ShadowCandidate> cands{c0, c1};
	FrameDrawList list;
	CHECK(emitPointFaceShadowCalls(sel, cands, list) == 0u);
	// 2 灯 × 6 面 × 2 候选 = 24 条；边界 49 项。
	REQUIRE(list.pointShadowCalls.size() == 24u);
	REQUIRE(list.pointShadowBoundaries.size() == kPointShadowEvssmFaceCapacity + 1u);
	CHECK(list.pointShadowBoundaries[0] == 0u);
	CHECK(list.pointShadowBoundaries[1] == 2u);
	CHECK(list.pointShadowBoundaries[6] == 12u);
	CHECK(list.pointShadowBoundaries[12] == 24u);
	CHECK(list.pointShadowBoundaries[13] == 24u);  // 未选 face = 空段
	CHECK(list.pointShadowBoundaries[48] == 24u);
	// 第 0 面：两条 draw 的 pipeline / groupCount / push 字节。
	CHECK(list.pointShadowCalls[0].pipeline == 100u);
	CHECK(list.pointShadowCalls[0].groupCount == 3u);
	const auto args0 = reinterpret_cast<const ShadowDrawArgs*>(
		list.pointShadowCalls[0].pushData.data());
	REQUIRE(list.pointShadowCalls[0].pushData.size() == sizeof(ShadowDrawArgs));
	CHECK(args0->objectIndex == 7u);
	CHECK(args0->cascadeIndex == 0u);
	// 第 1 面（faceSlot 1）的第一条仍对应 slot 0 的第二个候选 → 下标 1。
	const auto args1 = reinterpret_cast<const ShadowDrawArgs*>(
		list.pointShadowCalls[1].pushData.data());
	CHECK(args1->objectIndex == 9u);
	CHECK(args1->cascadeIndex == 0u);
	CHECK(list.pointShadowCalls[1].pipeline == 200u);  // MASK 优先
	// faceSlot 1 的第二条（下标 2）= candidate 0 的 face 1。
	const auto args2 = reinterpret_cast<const ShadowDrawArgs*>(
		list.pointShadowCalls[2].pushData.data());
	CHECK(args2->objectIndex == 7u);
	CHECK(args2->cascadeIndex == 1u);
	// 第 2 灯首面（faceSlot 6，下标 12）→ cascadeIndex 6。
	const auto args12 = reinterpret_cast<const ShadowDrawArgs*>(
		list.pointShadowCalls[12].pushData.data());
	CHECK(args12->cascadeIndex == 6u);
	// 每一条 pushData 都指向持有的存储（不是临时量）：逐条值对账。
	for (size_t i = 0; i < list.pointShadowCalls.size(); ++i) {
		const auto* a = reinterpret_cast<const ShadowDrawArgs*>(
			list.pointShadowCalls[i].pushData.data());
		CHECK(a == &list.pointShadowArgs[i]);
		CHECK(a->objectIndex == cands[i % 2u].objectSlot);
		CHECK(a->cascadeIndex == static_cast<uint32_t>(i / 2u));
	}
	// 再跑一次同一选择（清空重填）：尺寸不变、不累积。
	emitPointFaceShadowCalls(sel, cands, list);
	CHECK(list.pointShadowCalls.size() == 24u);
	CHECK(list.pointShadowArgs.size() == 24u);
}

}  // namespace Knodax
