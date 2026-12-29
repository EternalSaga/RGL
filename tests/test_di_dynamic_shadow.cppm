module;
/**
 * test_di_dynamic_shadow —— 《光栅直接光计划》阶段 3 批 3A（动态点光阴影槽与逐面视锥剔除）。
 *
 * ## 钉什么
 *   (a) `dynamicOnly` 隔离：混合 3 静态 + 2 动态点光、预算恰 2 → 只选 2 动态、静态不占槽
 *       也不计溢出（`overflowLightCount == 0`）；默认 `dynamicOnly=false` 仍选全部候选（兼容）。
 *   (b) 超预算溢出计数：5 盏动态点光、预算 2 → 选权重最高 2 盏（槽按下标升序），溢出 = 3。
 *   (c) 逐面视锥剔除：灯在原点、range 10，6 个轴向距离 5 半径 0.5 的物体 → 每面只发本方向
 *       那 1 个（总 draw = 6 而非 36），face→object 映射与 49 项边界逐项核对。
 *   (d) 距离包围球剔除：`range + radius` 外的物体（轴向 12.0，以及 (8,8,0) 对角 11.31——
 *       后者在 +X/+Y 面视锥内，能单独钉住距离判据本身而非被 far 平面代劳）→ 全剔；
 *       同表内在范围内的物体仍正常发射（反向半边：剔除不是"always 0"）。
 *   (e) `ownerSlot` 排除：灯位处灯罩 `objectSlot == ownerSlot` 6 面全排除，同位置另一物体
 *       （`objectSlot != ownerSlot`）6 面保留；把 ownerSlot 改回 −1 时两物体都发（反向半边）。
 *   (f) 判据 D7 shader 契约：`point_shadow.frag.slang` 的 evssm 分支仅 `hybrid` 显式混合模式
 *       回退 `tracePointVisibility`，纯 `evssm` 模式返回 `1.0`、不隐式触发 RT 射线；以及
 *       `diRaster` 图事实生产/消费接线在源树在场。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   M1 删 `dynamicOnly` 的 mobility/type 过滤、或把它套到 `dynamicOnly=false` → (a) 的
 *      槽数/下标/溢出三处红；
 *   M2 溢出计数漏写、或在 `resize(budget)` 之后用截断后的 size 算 → (b) 的 3 红；
 *   M3 逐面剔除漏掉 `sphereInFrustum`、或面切片/矩阵转换写错 → (c) 的 6 draw 与逐面映射红；
 *   M4 逐面剔除漏掉距离粗筛 → (d) 的 (8,8,0) 对角物体在 +X/+Y 面发射 → draw 数红；
 *   M5 逐面剔除漏掉 `ownerSlot` 判据、或 `ownerSlots` 未从 Light 填充 → (e) 的 6→12 红；
 *   M6 `point_shadow.frag` 纯 evssm 仍无条件 `tracePointVisibility` → (f) 的 hybrid 条件/
 *      顺序断言红；`diRaster` 图事实未接线 → (f) 的源树断言红。
 */
#include <array>
#include <cstddef>
#include <doctest/doctest.h>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

export module test_di_dynamic_shadow;
import kdxglm;

import kdxstd;
import render_list_point_shadow;  // selectPointEvssmLights / emitPointFaceShadowCalls
import frame_draw_list;           // FrameDrawList / ShadowDrawArgs
import shadow_config;             // PointShadowMode / PointShadowPolicy / kPointShadowEvssmMaxLights
import scene_forward_types_generated;  // kPointShadowEvssmFaceCapacity
import scene_context;             // Light / LightMobility
import render_list;               // ShadowCandidate
import asset_table;               // kInvalidPipelineIndex

namespace Knodax {
namespace {

Light pointLight(uint32_t index, glm::dvec3 pos, float range,
	LightMobility mobility = LightMobility::Static, int32_t ownerSlot = -1) {
	Light L;
	L.index = index;
	L.type = 1u;
	L.position = pos;
	L.range = range;
	L.color = glm::vec3{1.0f, 1.0f, 1.0f};
	L.intensity = 1.0f;
	L.radius = 0.5f;
	L.mobility = mobility;
	L.ownerSlot = ownerSlot;
	return L;
}

ShadowCandidate candidate(uint32_t objectSlot, glm::vec3 center, float radius) {
	ShadowCandidate c{};
	c.objectSlot = objectSlot;
	c.center = center;
	c.radius = radius;
	c.pipeline = 100u;
	c.groups = 1u;
	c.maskPipeline = kInvalidPipelineIndex;
	return c;
}

uint32_t drawObjectIndex(const FrameDrawList& list, size_t i) {
	REQUIRE(i < list.pointShadowCalls.size());
	const auto* args = reinterpret_cast<const ShadowDrawArgs*>(
		list.pointShadowCalls[i].pushData.data());
	REQUIRE(list.pointShadowCalls[i].pushData.size() == sizeof(ShadowDrawArgs));
	return args->objectIndex;
}

uint32_t drawFaceSlot(const FrameDrawList& list, size_t i) {
	REQUIRE(i < list.pointShadowCalls.size());
	const auto* args = reinterpret_cast<const ShadowDrawArgs*>(
		list.pointShadowCalls[i].pushData.data());
	REQUIRE(list.pointShadowCalls[i].pushData.size() == sizeof(ShadowDrawArgs));
	return args->cascadeIndex;
}

uint32_t segmentSize(const FrameDrawList& list, uint32_t faceSlot) {
	REQUIRE(list.pointShadowBoundaries.size() == kPointShadowEvssmFaceCapacity + 1u);
	return list.pointShadowBoundaries[faceSlot + 1u] - list.pointShadowBoundaries[faceSlot];
}

std::string readShader(const char* file) {
	std::ifstream in(std::string(KDX_SHADER_SRC_DIR) + "/" + file);
	if (!in.is_open())
		return {};
	std::ostringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

std::string readKdxFile(const char* rel) {
	std::ifstream in(std::string(KDX_SHADER_SRC_DIR) + "/../" + rel);
	if (!in.is_open())
		return {};
	std::ostringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

size_t countOf(const std::string& haystack, std::string_view needle) {
	size_t n = 0u;
	size_t pos = 0u;
	while ((pos = haystack.find(needle, pos)) != std::string::npos) {
		++n;
		pos += needle.size();
	}
	return n;
}

}  // namespace

TEST_CASE("动态点光阴影槽：dynamicOnly 只收 Dynamic 点光、静态不占槽不计溢出") {
	PointShadowPolicy policy;
	policy.evssmMaxLights = 2;
	const glm::dvec3 cam{0.0};
	const glm::dvec3 origin{0.0};
	const std::vector<Light> lights{
		pointLight(10, {0.5, 0.0, 0.0}, 10.0f, LightMobility::Static),
		pointLight(11, {1.0, 0.0, 0.0}, 10.0f, LightMobility::Static),
		pointLight(12, {1.5, 0.0, 0.0}, 10.0f, LightMobility::Static),
		pointLight(21, {1.0, 0.0, 0.0}, 10.0f, LightMobility::Dynamic, /*ownerSlot=*/5),
		pointLight(22, {2.0, 0.0, 0.0}, 10.0f, LightMobility::Dynamic, /*ownerSlot=*/7),
	};
	const PointEvssmFrameSelection onlyDynamic = selectPointEvssmLights(
		lights, cam, origin, PointShadowMode::evssm, policy, /*dynamicOnly=*/true);
	REQUIRE(onlyDynamic.slotCount == 2u);
	CHECK(onlyDynamic.lightIndexBySlot[0] == 21u);
	CHECK(onlyDynamic.lightIndexBySlot[1] == 22u);
	CHECK(onlyDynamic.ownerSlots[0] == 5);
	CHECK(onlyDynamic.ownerSlots[1] == 7);
	CHECK(onlyDynamic.ownerSlots[2] == -1);  // 未入选槽哨兵
	CHECK(onlyDynamic.overflowLightCount == 0u);  // 静态被跳过，不制造溢出
	// 静态灯不在动态槽账里：lightTileBase 仍 −1（未入选灯映射）。
	CHECK(onlyDynamic.block.lightTileBase[10 >> 2][10 & 3u] == -1.0f);
	// 默认 dynamicOnly=false 兼容旧口径：同一输入 5 候选、预算 2 → 选 2、溢出 3。
	const PointEvssmFrameSelection legacy = selectPointEvssmLights(
		lights, cam, origin, PointShadowMode::evssm, policy);
	REQUIRE(legacy.slotCount == 2u);
	CHECK(legacy.overflowLightCount == 3u);
}

TEST_CASE("动态点光阴影槽：超预算溢出计数 = 候选数 − 预算，选权重最高臂") {
	PointShadowPolicy policy;
	policy.evssmMaxLights = 2;
	const glm::dvec3 cam{0.0};
	const glm::dvec3 origin{0.0};
	// 同 range/亮度：权重 ∝ 1/dist² ⟹ 最近两盏（x=1 的 index 10、x=2 的 index 3）胜出。
	const std::vector<Light> lights{
		pointLight(10, {1.0, 0.0, 0.0}, 10.0f, LightMobility::Dynamic),
		pointLight(3, {2.0, 0.0, 0.0}, 10.0f, LightMobility::Dynamic),
		pointLight(7, {3.0, 0.0, 0.0}, 10.0f, LightMobility::Dynamic),
		pointLight(1, {4.0, 0.0, 0.0}, 10.0f, LightMobility::Dynamic),
		pointLight(5, {5.0, 0.0, 0.0}, 10.0f, LightMobility::Dynamic),
	};
	const PointEvssmFrameSelection sel = selectPointEvssmLights(
		lights, cam, origin, PointShadowMode::evssm, policy, /*dynamicOnly=*/true);
	REQUIRE(sel.slotCount == 2u);
	// 槽位按下标升序（与权重序无关的稳定性）。
	CHECK(sel.lightIndexBySlot[0] == 3u);
	CHECK(sel.lightIndexBySlot[1] == 10u);
	CHECK(sel.overflowLightCount == 3u);
}

TEST_CASE("动态点光逐面视锥剔除：6 轴向物体每面只发本方向那 1 个（总 draw = 6）") {
	PointShadowPolicy policy;
	policy.evssmMaxLights = 1;
	const std::vector<Light> lights{
		pointLight(0, {0.0, 0.0, 0.0}, 10.0f, LightMobility::Dynamic)};
	const PointEvssmFrameSelection sel = selectPointEvssmLights(
		lights, glm::dvec3{0.0}, glm::dvec3{0.0}, PointShadowMode::evssm, policy,
		/*dynamicOnly=*/true);
	REQUIRE(sel.slotCount == 1u);
	const std::vector<ShadowCandidate> cands{
		candidate(100, {5.0f, 0.0f, 0.0f}, 0.5f),   // +X
		candidate(101, {-5.0f, 0.0f, 0.0f}, 0.5f),  // −X
		candidate(102, {0.0f, 5.0f, 0.0f}, 0.5f),   // +Y
		candidate(103, {0.0f, -5.0f, 0.0f}, 0.5f),  // −Y
		candidate(104, {0.0f, 0.0f, 5.0f}, 0.5f),   // +Z
		candidate(105, {0.0f, 0.0f, -5.0f}, 0.5f),  // −Z
	};
	FrameDrawList list;
	CHECK(emitPointFaceShadowCalls(sel, cands, list) == 30u);  // 36 检查 − 6 保留
	REQUIRE(list.pointShadowCalls.size() == 6u);  // 不是 36
	REQUIRE(list.pointShadowBoundaries.size() == kPointShadowEvssmFaceCapacity + 1u);
	CHECK(list.pointShadowBoundaries[0] == 0u);
	CHECK(list.pointShadowBoundaries[6] == 6u);
	CHECK(list.pointShadowBoundaries[48] == 6u);  // 未选 face 段为空但边界延续总数
	const std::array<uint32_t, 6> expectedByFace{100u, 101u, 102u, 103u, 104u, 105u};
	for (uint32_t faceSlot = 0; faceSlot < 6u; ++faceSlot) {
		INFO("faceSlot = ", faceSlot);
		CHECK(segmentSize(list, faceSlot) == 1u);
		const size_t idx = list.pointShadowBoundaries[faceSlot];
		CHECK(drawObjectIndex(list, idx) == expectedByFace[faceSlot]);
		CHECK(drawFaceSlot(list, idx) == faceSlot);
	}
	for (uint32_t faceSlot = 6u; faceSlot < kPointShadowEvssmFaceCapacity; ++faceSlot)
		CHECK(segmentSize(list, faceSlot) == 0u);
}

TEST_CASE("动态点光距离包围球剔除：range + radius 之外全剔、范围内保留") {
	PointShadowPolicy policy;
	policy.evssmMaxLights = 1;
	const std::vector<Light> lights{
		pointLight(0, {0.0, 0.0, 0.0}, 10.0f, LightMobility::Dynamic)};
	const PointEvssmFrameSelection sel = selectPointEvssmLights(
		lights, glm::dvec3{0.0}, glm::dvec3{0.0}, PointShadowMode::evssm, policy,
		/*dynamicOnly=*/true);
	REQUIRE(sel.slotCount == 1u);
	// (8,8,0) 距灯 11.31 > 10.5：落在 +X/+Y 面 45° 边界视锥内，只有距离粗筛能剔掉它
	//（去掉距离判据时它会在这两面各发一条 —— 变异红线 M4 的牙齿）。
	const std::vector<ShadowCandidate> farCands{
		candidate(200, {12.0f, 0.0f, 0.0f}, 0.5f),  // 轴向 12.0 > 10.5
		candidate(201, {8.0f, 8.0f, 0.0f}, 0.5f),   // 对角 11.31 > 10.5
	};
	FrameDrawList list;
	CHECK(emitPointFaceShadowCalls(sel, farCands, list) == 12u);
	CHECK(list.pointShadowCalls.empty());
	CHECK(list.pointShadowBoundaries.size() == kPointShadowEvssmFaceCapacity + 1u);
	for (uint32_t faceSlot = 0; faceSlot < kPointShadowEvssmFaceCapacity; ++faceSlot)
		CHECK(segmentSize(list, faceSlot) == 0u);
	// 反向半边：同表加一个范围内的物体（+X 轴 5.0）→ 只在 +X 面发一条。
	const std::vector<ShadowCandidate> mixed{
		farCands[0], farCands[1], candidate(202, {5.0f, 0.0f, 0.0f}, 0.5f)};
	CHECK(emitPointFaceShadowCalls(sel, mixed, list) == 17u);  // 18 检查 − 1 保留
	REQUIRE(list.pointShadowCalls.size() == 1u);
	CHECK(segmentSize(list, 0u) == 1u);
	CHECK(drawObjectIndex(list, 0u) == 202u);
	CHECK(drawFaceSlot(list, 0u) == 0u);
}

TEST_CASE("动态点光 ownerSlot 排除：灯具自身 6 面全跳、同位置他物保留、无主时两物都发") {
	PointShadowPolicy policy;
	policy.evssmMaxLights = 1;
	const std::vector<Light> lights{
		pointLight(0, {0.0, 0.0, 0.0}, 10.0f, LightMobility::Dynamic, /*ownerSlot=*/42)};
	const PointEvssmFrameSelection sel = selectPointEvssmLights(
		lights, glm::dvec3{0.0}, glm::dvec3{0.0}, PointShadowMode::evssm, policy,
		/*dynamicOnly=*/true);
	REQUIRE(sel.slotCount == 1u);
	CHECK(sel.ownerSlots[0] == 42);
	const std::vector<ShadowCandidate> cands{
		candidate(42, {0.0f, 0.0f, 0.0f}, 0.5f),  // 灯罩 = ownerSlot
		candidate(43, {0.0f, 0.0f, 0.0f}, 0.5f),  // 同位置另一物体
	};
	FrameDrawList list;
	CHECK(emitPointFaceShadowCalls(sel, cands, list) == 6u);  // owner 在 6 面全被剔
	REQUIRE(list.pointShadowCalls.size() == 6u);
	for (uint32_t faceSlot = 0; faceSlot < 6u; ++faceSlot) {
		INFO("faceSlot = ", faceSlot);
		CHECK(segmentSize(list, faceSlot) == 1u);
		CHECK(drawObjectIndex(list, list.pointShadowBoundaries[faceSlot]) == 43u);
	}
	// 反向半边：ownerSlot 改回 −1（无主）→ 两物体都保留 = 12 条、0 剔除。
	PointEvssmFrameSelection noOwner = sel;
	noOwner.ownerSlots[0] = -1;
	CHECK(emitPointFaceShadowCalls(noOwner, cands, list) == 0u);
	CHECK(list.pointShadowCalls.size() == 12u);
}

TEST_CASE("判据 D7：纯 evssm 不回退 RT 射线 + diRaster 图事实接线在场") {
	const std::string pointShadow = readShader("point_shadow.frag.slang");
	REQUIRE_MESSAGE(!pointShadow.empty(), "读不到 point_shadow.frag.slang");
	const auto armAt = pointShadow.find("if (backend == kPointShadowBackendEvssm)");
	REQUIRE(armAt != std::string::npos);
	const auto armEnd = pointShadow.find("const float radius", armAt);
	REQUIRE(armEnd != std::string::npos);
	const std::string arm = pointShadow.substr(armAt, armEnd - armAt);
	// 恰好一次可用性查询 + 一次采样器；回退射线只在 hybrid 条件之后出现，纯 evssm 落到 1.0。
	CHECK(countOf(arm, "pointShadowEvssmLightAvailable(lightIndex)") == 1u);
	CHECK(countOf(arm, "samplePointEvssm(lightIndex, P, N, pixel)") == 1u);
	CHECK(countOf(arm, "tracePointVisibility(") == 1u);
	const auto hybridAt
		= arm.find("if (pointShadowPolicyMode() == kPointShadowPolicyModeHybrid)");
	REQUIRE(hybridAt != std::string::npos);
	const auto traceAt = arm.find("tracePointVisibility(");
	const auto oneAt = arm.find("return 1.0;", hybridAt);
	REQUIRE(traceAt != std::string::npos);
	REQUIRE(oneAt != std::string::npos);
	CHECK(arm.find("pointShadowEvssmLightAvailable(lightIndex)") < hybridAt);
	CHECK(hybridAt < traceAt);
	CHECK(traceAt < oneAt);
	// diRaster 图事实：字段存在 + 装配层从图事实写入 + render_list 消费为 dynamicOnly。
	const std::string ctx = readKdxFile("base/scene_context.cppm");
	const std::string world = readKdxFile("app/main_scene_world.cppm");
	const std::string impl = readKdxFile("scene/render_list_impl.cppm");
	REQUIRE_MESSAGE(!ctx.empty(), "读不到 base/scene_context.cppm");
	REQUIRE_MESSAGE(!world.empty(), "读不到 app/main_scene_world.cppm");
	REQUIRE_MESSAGE(!impl.empty(), "读不到 scene/render_list_impl.cppm");
	CHECK(ctx.find("bool diRaster = false;") != std::string::npos);
	CHECK(world.find(".diRaster = graph.diRasterDecorated") != std::string::npos);
	CHECK(impl.find("rg.ctx().get<RtgiGridTuning>().diRaster") != std::string::npos);
	CHECK(impl.find("shadowConfig().pointShadowPolicy, dynamicOnly)") != std::string::npos);
}

}  // namespace Knodax
