module;
/**
 * test_di_tile —— 光栅直接光 Tiled 光源剔除（docs/raster_di_plan.md 阶段 1 批 1B-1）的
 * 纯 CPU 判据：纯数学层 + `planDiRaster` 图形状。
 *
 * ## 被测面
 *   ① `diTileGridExtent` / `diTileBufferWordCount`：1280×720 整除、1920×1080 NPOT、
 *      0 尺寸（空网格、至少 header 4 字）、小尺寸边界；
 *   ② `diBuildTileFrustum`：centerDir 归一化、4 个侧面法线单位长 / 与中心同向 /
 *      两条边角射线都落在平面上；反转角序（顺时针 vs 逆时针）法线自动定向一致；
 *   ③ `diSphereIntersectsTileFrustum`：正例（视锥内、边界相切、包含相机、天空远平面）、
 *      反例（左/右/上/下外、相机背后超出半径、超过 farDist+range、零/负半径）；
 *   ④ `planDiRaster`：附件 `di_tile_lights`（buffer）、pass 顺序
 *      `hi_z < di_tile_cull < light < transparent`、compute/state/输入输出、
 *      light 与 transparent 均读 `di_tile_lights`、**light 额外读 `hi_z` sampleRead
 *      （阶段 3 批 3B Top-2 点光接触阴影；transparent 不读 = D8）**、幂等、
 *      缺 `light`/缺 `hi_z` 拒绝。
 *
 * ## 期望值出处（不抄被测码）
 *   - 网格/字数/视锥/6 不等式 = `kdx/base/render_math/di_tile_math.cppm` 文件头与
 *     `kdx/shaders/di_tile_cull.comp.slang` 同式的闭式数学契约；
 *   - 1280×720：`80×45` tile、`4 + 80·45·64 = 230404` 字（手算）；
 *   - 1920×1080：`120×68` tile、`4 + 120·68·64 = 522244` 字（手算 NPOT）；
 *   - 侧面法线闭式（正方形角点）：`(0,±1,±1)/√2` 与 `(±1,0,1)/√2`（手算）；
 *   - pass 顺序 = 内建 deferred 图基线经 `planHiZ` + `planDiRaster` 推导。
 *
 * ## 🔴 变异红线声明（哪个变异让我红）
 *   1. `diTileGridExtent` 的 `(dim+15)/16` 写成 `dim/16`（丢尾格）→ 1920×1080 NPOT 用例红；
 *      0 尺寸不加守卫 → 空网格/header-only 用例红。
 *   2. `diTileBufferWordCount` 漏 `kDiTileHeaderWords` → 230404/522244 与 0 尺寸用例红。
 *   3. `diBuildTileFrustum` 忘掉 `dot(n, centerDir) < 0` 取反 → 反转角序一致性用例红
 *      （法线朝外、内侧点判定全错）。
 *   4. `diSphereIntersectsTileFrustum` 删 `range <= 0` 守卫 → 零/负半径反向用例红；
 *      漏任一个侧面不等式或近/远平面 → 左/右/上/下/背后/超远用例对应红。
 *   5. `planDiRaster` 漏发 `di_tile_lights` / 漏插 `di_tile_cull` / 插错锚点 → 附件与顺序
 *      断言红；漏给 light 或 transparent 追加 storageRead → 消费者读边断言红；
 *      漏给 light 追加 `hi_z` sampleRead 或误加给 transparent → 读边断言红；
 *      幂等判据删掉 → 二次 plan 非空 ops 红；缺 light/hi_z 判据删掉 → 拒绝用例红。
 */
#include <array>
#include <cmath>
#include <doctest/doctest.h>
#include <initializer_list>
#include <string>
#include <string_view>

export module test_di_tile;

import kdxglm;
import kdxstd;
import di_tile_math;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;
import pass_vocabulary;

namespace Knodax {
namespace {

/** 未编译图里按名找 pass（找不到 = nullptr）。 */
const RgPassDesc* passNamed(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& pass : desc.passes)
		if (pass.name == name)
			return &pass;
	return nullptr;
}

/** 未编译图里按名找 pass 下标（找不到 = passes.size()）。 */
size_t passIndex(const RgGraphDesc& desc, std::string_view name) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].name == name)
			return i;
	return desc.passes.size();
}

/** 未编译图里按名找附件（找不到 = nullptr）。 */
const RgAttachmentDesc* attachmentNamed(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& attachment : desc.attachments)
		if (attachment.name == name)
			return &attachment;
	return nullptr;
}

/** 某 pass 是否有指定附件 + usage 的输入边。 */
bool hasInputUsage(const RgPassDesc& pass, std::string_view attachment, RgUsage usage) {
	for (const auto& input : pass.inputs)
		if (input.attachment == attachment && input.usage == usage)
			return true;
	return false;
}

/** 某 pass 是否有指定附件 + usage 的输出边。 */
bool hasOutputUsage(const RgPassDesc& pass, std::string_view attachment, RgUsage usage) {
	for (const auto& output : pass.outputs)
		if (output.attachment == attachment && output.usage == usage)
			return true;
	return false;
}

/** 单位方向（避免各测试各写一份 normalize）。 */
glm::vec3 unit(float x, float y, float z) {
	return glm::normalize(glm::vec3(x, y, z));
}

/** 标准测试角点：相机看 +Z 的正方形 tile，按 (r00, r10, r11, r01) 顺序。 */
std::array<glm::vec3, 4> squareCorners() {
	return {unit(-1.0f, -1.0f, 1.0f), unit(1.0f, -1.0f, 1.0f), unit(1.0f, 1.0f, 1.0f),
		unit(-1.0f, 1.0f, 1.0f)};
}

}  // namespace

TEST_CASE("di_tile: tile 网格与 buffer 字数（1280×720 整除 / 1920×1080 NPOT / 0 尺寸）") {
	CHECK(kDiTileSize == 16u);
	CHECK(kDiTileHeaderWords == 4u);
	CHECK(kDiTileMaxLights == 63u);
	CHECK(kDiTileStride == 64u);
	CHECK(kDiTileStride == 1u + kDiTileMaxLights);

	// 1280×720：80×45 tile、header 4 + 80·45·64 = 230404 字（手算）。
	{
		const DiTileGrid g = diTileGridExtent(1280u, 720u);
		CHECK(g.tilesX == 80u);
		CHECK(g.tilesY == 45u);
		CHECK(diTileBufferWordCount(1280u, 720u) == 230404u);
		CHECK(diTileBufferWordCount(1280u, 720u) == 4u + 80u * 45u * 64u);
	}
	// 1920×1080 NPOT：120×68 tile、header 4 + 120·68·64 = 522244 字（手算）。
	{
		const DiTileGrid g = diTileGridExtent(1920u, 1080u);
		CHECK(g.tilesX == 120u);
		CHECK(g.tilesY == 68u);
		CHECK(diTileBufferWordCount(1920u, 1080u) == 522244u);
		CHECK(diTileBufferWordCount(1920u, 1080u) == 4u + 120u * 68u * 64u);
	}
	// 0 尺寸：空网格；字数至少 header（4）。
	for (const auto& [w, h] : {std::pair{0u, 720u}, std::pair{1280u, 0u}, std::pair{0u, 0u}}) {
		INFO("w=" << w << " h=" << h);
		const DiTileGrid g = diTileGridExtent(w, h);
		CHECK(g.tilesX == 0u);
		CHECK(g.tilesY == 0u);
		CHECK(diTileBufferWordCount(w, h) == kDiTileHeaderWords);
	}
	// 小尺寸边界：1×1 与 16×16 都是 1×1；17×1 是 2×1；15×31 是 1×2。
	CHECK(diTileGridExtent(1u, 1u).tilesX == 1u);
	CHECK(diTileGridExtent(1u, 1u).tilesY == 1u);
	CHECK(diTileBufferWordCount(1u, 1u) == kDiTileHeaderWords + kDiTileStride);
	CHECK(diTileGridExtent(16u, 16u).tilesX == 1u);
	CHECK(diTileGridExtent(16u, 16u).tilesY == 1u);
	CHECK(diTileGridExtent(17u, 1u).tilesX == 2u);
	CHECK(diTileGridExtent(17u, 1u).tilesY == 1u);
	CHECK(diTileBufferWordCount(17u, 1u) == kDiTileHeaderWords + 2u * kDiTileStride);
	CHECK(diTileGridExtent(15u, 31u).tilesX == 1u);
	CHECK(diTileGridExtent(15u, 31u).tilesY == 2u);
}

TEST_CASE("di_tile: diBuildTileFrustum 中心方向/侧面法线闭式与角序无关性") {
	const auto corners = squareCorners();
	const DiTileFrustum f = diBuildTileFrustum(corners, 10.0f);
	CHECK(f.centerDir.x == doctest::Approx(0.0f).epsilon(1e-6));
	CHECK(f.centerDir.y == doctest::Approx(0.0f).epsilon(1e-6));
	CHECK(f.centerDir.z == doctest::Approx(1.0f).epsilon(1e-6));
	CHECK(f.farDist == 10.0f);
	for (const auto& plane : f.planes) {
		// 每条法线单位长、与中心同向（自动定向规则）。
		CHECK(glm::length(plane) == doctest::Approx(1.0f).epsilon(1e-6));
		CHECK(glm::dot(plane, f.centerDir) > 0.0f);
	}
	// 每条平面过原点且同时包含对应两条角射线（dot ≈ 0）。
	for (size_t k = 0; k < 4u; ++k) {
		INFO("k=" << k);
		CHECK(glm::dot(corners[k], f.planes[k]) == doctest::Approx(0.0f).epsilon(1e-6));
		CHECK(glm::dot(corners[(k + 1u) % 4u], f.planes[k])
			== doctest::Approx(0.0f).epsilon(1e-6));
	}
	// 闭式法线：平面 0 = (0,1,1)/√2、平面 1 = (-1,0,1)/√2...
	const float inv = 1.0f / std::sqrt(2.0f);
	CHECK(f.planes[0].x == doctest::Approx(0.0f).epsilon(1e-6));
	CHECK(f.planes[0].y == doctest::Approx(inv).epsilon(1e-6));
	CHECK(f.planes[0].z == doctest::Approx(inv).epsilon(1e-6));

	// 反转角序（顺时针/逆时针互换）：自动定向后十字不等式结果一致。
	const std::array<glm::vec3, 4> reversed{corners[0], corners[3], corners[2], corners[1]};
	const DiTileFrustum r = diBuildTileFrustum(reversed, 10.0f);
	for (const auto& plane : r.planes)
		CHECK(glm::dot(plane, r.centerDir) >= 0.0f);
	CHECK(r.centerDir.x == doctest::Approx(f.centerDir.x).epsilon(1e-6));
	CHECK(r.centerDir.y == doctest::Approx(f.centerDir.y).epsilon(1e-6));
	CHECK(r.centerDir.z == doctest::Approx(f.centerDir.z).epsilon(1e-6));
	const std::array<glm::vec3, 5> probes{
		glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(3.0f, 0.0f, 1.0f),
		glm::vec3(-3.0f, 0.0f, 1.0f), glm::vec3(0.0f, 3.0f, 1.0f),
		glm::vec3(0.0f, 0.0f, 10.5f)};
	for (const auto& p : probes)
		CHECK(diSphereIntersectsTileFrustum(f, p, 0.5f)
			== diSphereIntersectsTileFrustum(r, p, 0.5f));
}

TEST_CASE("di_tile: diSphereIntersectsTileFrustum 正例/反例与边界相切") {
	const DiTileFrustum f = diBuildTileFrustum(squareCorners(), 10.0f);
	const float range = 0.5f;
	// 正例：视锥内部。
	CHECK(diSphereIntersectsTileFrustum(f, glm::vec3(0.0f, 0.0f, 5.0f), range));
	// 正例：球包含相机（原点在视锥上，range > 0 必相交）。
	CHECK(diSphereIntersectsTileFrustum(f, glm::vec3(0.0f, 0.0f, 0.0f), range));
	// 正例：远平面边界相切（along == farDist + range）。
	CHECK(diSphereIntersectsTileFrustum(f, glm::vec3(0.0f, 0.0f, 10.5f), range));
	CHECK_FALSE(diSphereIntersectsTileFrustum(f, glm::vec3(0.0f, 0.0f, 10.51f), range));
	// 正例：侧面边界相切（dot(p, plane0) == -range，其余面通过；边界本身用微小内点锚，
	// 避免浮点舍入把「恰等」判到 -range 外侧）。
	{
		const float tangentY = -(1.0f + range * std::sqrt(2.0f));
		const glm::vec3 tangent(0.0f, tangentY, 1.0f);
		CHECK(glm::dot(tangent, f.planes[0]) == doctest::Approx(-range).epsilon(1e-5));
		CHECK(diSphereIntersectsTileFrustum(
			f, glm::vec3(0.0f, tangentY + 0.001f, 1.0f), range));
		CHECK_FALSE(diSphereIntersectsTileFrustum(
			f, glm::vec3(0.0f, tangentY - 0.001f, 1.0f), range));
	}
	// 正例：天空远平面（1e30）下任何前方远点都在内。
	{
		const DiTileFrustum sky = diBuildTileFrustum(squareCorners(), 1.0e30f);
		CHECK(diSphereIntersectsTileFrustum(sky, glm::vec3(0.0f, 0.0f, 1.0e6f), range));
	}
	// 反例：视锥左 / 右 / 上 / 下外。
	CHECK_FALSE(diSphereIntersectsTileFrustum(f, glm::vec3(3.0f, 0.0f, 1.0f), range));
	CHECK_FALSE(diSphereIntersectsTileFrustum(f, glm::vec3(-3.0f, 0.0f, 1.0f), range));
	CHECK_FALSE(diSphereIntersectsTileFrustum(f, glm::vec3(0.0f, 3.0f, 1.0f), range));
	CHECK_FALSE(diSphereIntersectsTileFrustum(f, glm::vec3(0.0f, -3.0f, 1.0f), range));
	// 反例：相机背后且超出半径。
	CHECK_FALSE(diSphereIntersectsTileFrustum(f, glm::vec3(0.0f, 0.0f, -2.0f), 1.0f));
	CHECK(diSphereIntersectsTileFrustum(f, glm::vec3(0.0f, 0.0f, -1.0f), 1.0f));
	// 反例：零 / 负半径（退化灯不参与）。
	CHECK_FALSE(diSphereIntersectsTileFrustum(f, glm::vec3(0.0f, 0.0f, 5.0f), 0.0f));
	CHECK_FALSE(diSphereIntersectsTileFrustum(f, glm::vec3(0.0f, 0.0f, 5.0f), -2.0f));
}

TEST_CASE("planDiRaster 形状：hi_z < di_tile_cull < light < transparent + 两消费者读 di_tile_lights") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	REQUIRE_FALSE(applyFeaturePlan(desc, planHiZ(desc, RgPlanInput{})).refused());
	REQUIRE(attachmentNamed(desc, kHiZName) != nullptr);

	const RgFeaturePlan plan = planDiRaster(desc, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	// append 附件 + 插 pass + light/transparent 两条 di_tile_lights 读边 + light 的 hi_z 读边
	REQUIRE(plan.ops.size() == 5u);
	REQUIRE_FALSE(applyFeaturePlan(desc, plan).refused());

	// ① di_tile_lights：buffer 附件。
	const RgAttachmentDesc* buf = attachmentNamed(desc, kDiTileBufferResourceName);
	REQUIRE(buf != nullptr);
	CHECK(buf->kind == RgAttachmentKind::buffer);
	CHECK(kDiTileBufferResourceName == "di_tile_lights");

	// ② pass 顺序：hi_z < di_tile_cull < light < transparent。
	const size_t hiZAt = passIndex(desc, kHiZPassName);
	const size_t cullAt = passIndex(desc, kDiTileCullPassName);
	const size_t lightAt = passIndex(desc, "light");
	const size_t transparentAt = passIndex(desc, "transparent");
	REQUIRE(hiZAt < desc.passes.size());
	REQUIRE(cullAt < desc.passes.size());
	REQUIRE(lightAt < desc.passes.size());
	REQUIRE(transparentAt < desc.passes.size());
	CHECK(hiZAt < cullAt);
	CHECK(cullAt < lightAt);
	CHECK(lightAt < transparentAt);

	// ③ di_tile_cull：compute / state = kDiTileCullState / bodyOwned /
	//    入 = hi_z sampleRead、出 = di_tile_lights storageWrite。
	const RgPassDesc* cull = passNamed(desc, kDiTileCullPassName);
	REQUIRE(cull != nullptr);
	CHECK(cull->kind == RgPassKind::compute);
	CHECK(cull->state == kDiTileCullState);
	CHECK(cull->state == "di_tile_cull");
	CHECK(cull->compute.dispatch == RgComputeDispatch::bodyOwned);
	CHECK(cull->compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});
	CHECK(hasInputUsage(*cull, kHiZName, RgUsage::sampleRead));
	REQUIRE(cull->outputs.size() == 1u);
	CHECK(cull->outputs[0].attachment == std::string{kDiTileBufferResourceName});
	CHECK(cull->outputs[0].usage == RgUsage::storageWrite);
	CHECK(hasOutputUsage(*cull, kDiTileBufferResourceName, RgUsage::storageWrite));

	// ④ light 与 transparent 都申报读 di_tile_lights（storageRead）。
	const RgPassDesc* light = passNamed(desc, "light");
	REQUIRE(light != nullptr);
	CHECK(hasInputUsage(*light, kDiTileBufferResourceName, RgUsage::storageRead));
	const RgPassDesc* transparent = passNamed(desc, "transparent");
	REQUIRE(transparent != nullptr);
	CHECK(hasInputUsage(*transparent, kDiTileBufferResourceName, RgUsage::storageRead));
	// ④b 阶段 3 批 3B：不透明 light 额外读共享 hi_z（sampleRead，Top-2 点光接触阴影 mip0）；
	// 透明段严格不读（D8：零屏幕空间自遮挡）。
	CHECK(hasInputUsage(*light, kHiZName, RgUsage::sampleRead));
	CHECK_FALSE(hasInputUsage(*transparent, kHiZName, RgUsage::sampleRead));

	// ⑤ 整图编译通过（buffer 生产/消费边自洽）。
	const auto compiled = compileRenderGraph(desc);
	REQUIRE_MESSAGE(compiled.has_value(), "di.raster 图编译失败");
}

TEST_CASE("planDiRaster 幂等：二次调用返回空 ops 且不再改图") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	REQUIRE_FALSE(applyFeaturePlan(desc, planHiZ(desc, RgPlanInput{})).refused());
	REQUIRE_FALSE(applyFeaturePlan(desc, planDiRaster(desc, RgPlanInput{})).refused());
	const size_t passesBefore = desc.passes.size();
	const size_t attachmentsBefore = desc.attachments.size();
	const RgFeaturePlan second = planDiRaster(desc, RgPlanInput{});
	CHECK_FALSE(second.refusal.refused());
	CHECK(second.ops.empty());
	REQUIRE_FALSE(applyFeaturePlan(desc, second).refused());
	CHECK(desc.passes.size() == passesBefore);
	CHECK(desc.attachments.size() == attachmentsBefore);
}

TEST_CASE("planDiRaster 拒绝面：缺 light = missingAnchor；缺 hi_z = missingRole") {
	// ① 缺 deferred light 锚点。
	{
		const RgFeaturePlan p = planDiRaster(RgGraphDesc{}, RgPlanInput{});
		CHECK(p.refusal.code == RgRefusalCode::missingAnchor);
		CHECK(p.refusal.feature == "di.raster");
		CHECK(p.refusal.anchor == kDeferredLightState);
		CHECK(p.ops.empty());
	}
	// ② 缺 hi_z（deferred 图有 light，但没先落 hi_z）。
	{
		RgGraphDesc desc = deferredRenderGraphDesc();
		REQUIRE(attachmentNamed(desc, kHiZName) == nullptr);
		const RgFeaturePlan p = planDiRaster(desc, RgPlanInput{});
		CHECK(p.refusal.code == RgRefusalCode::missingRole);
		CHECK(p.refusal.feature == "di.raster");
		CHECK(p.refusal.anchor == kHiZName);
		CHECK(p.ops.empty());
	}
}

}  // namespace Knodax
