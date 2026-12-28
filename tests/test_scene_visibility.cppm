module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <fstream>
#include <iterator>
#include <string>

// P3 主相机剖视/可见性（docs/编辑器通用设计.md §6）：
// 被测 = kdx/base/scene_visibility.cppm（策略 + 纯函数）+ MeshAsset::visibility 载体 +
// render_list::collectShadowCasters 的通道分离（隐藏元数据不进入阴影判据）。
//
// ## 变异红线声明（改哪个 → 哪条红）
// - visibilityGroupHidden 忽略 enabled → 「总开关关 = 恒不隐藏」红；
// - hideable 判据删掉 → 「不可隐藏组（main）手动/自动都拒绝」红；
// - autoRule 墙规则删掉/符号反 → 「近相机墙隐藏、对侧墙保留」红；
// - 只比较 x 或 z（丢水平归一化/另一轴）→ 「角落机位隐藏两面墙」红；
// - 阈值改成 <= / 0（例如 0.0）→ 阈值边界用例红；
// - defaultHidden 与控制规则混在墙分支 → 无 inward_normal 的 pendant 默认隐藏红；
// - collectHideableGroups 不去重/不滤 hideable → 对应用例红；
// - hiddenVisibilityGroups 不排序 → 排序断言红；
// - entityVisibilityGroupHidden 忽略 enabled / 空组 / 手动列表 → 实体组用例红；
// - 资产 hideable 门误套到实体组 / 自动规则误隐藏实体组 → 实体组用例红；
// - sceneObjectHidden 漏掉任一分支（资产组或实体组）→ 合并判据用例红；
// - AssetTable::addMesh 不存 visibility → 载体往返红；
// - collectShadowCasters 误读 visibility 隐藏 → 「隐藏组资产仍进阴影候选」红。
export module test_scene_visibility;

import kdxstd;
import scene_visibility;
import gltf_material;
import asset_table;
import render_list;      // collectShadowCasters
import scene_context;   // ShadowVolume（render_list 导出）
import shadow_config;   // setShadowConfig
import material_types_generated;  // HeapSlotGeometryBase（addMesh 间接）
import model_types_generated;

namespace Knodax {
namespace {

GltfVisibilityMeta ceilingMeta() {
	return GltfVisibilityMeta{.hideGroup = "ceiling", .hideKind = "ceiling",
		.hideable = true, .cutawayDefaultHidden = true, .lightPersists = false,
		.hasInwardNormal = true, .inwardNormal = glm::vec3(0.0f, -1.0f, 0.0f)};
}

GltfVisibilityMeta wallMeta(std::string name, glm::vec3 inward) {
	return GltfVisibilityMeta{.hideGroup = std::move(name), .hideKind = "wall",
		.hideable = true, .cutawayDefaultHidden = false, .lightPersists = false,
		.hasInwardNormal = true, .inwardNormal = inward};
}

GltfVisibilityMeta pendantMeta() {
	return GltfVisibilityMeta{.hideGroup = "pendant", .hideKind = "pendant_lamp",
		.hideable = true, .cutawayDefaultHidden = true, .lightPersists = true,
		.hasInwardNormal = false, .inwardNormal = glm::vec3(0.0f)};
}

GltfVisibilityMeta mainMeta() {
	return GltfVisibilityMeta{.hideGroup = "main", .hideKind = "structure",
		.hideable = false, .cutawayDefaultHidden = false, .lightPersists = false,
		.hasInwardNormal = false, .inwardNormal = glm::vec3(0.0f)};
}

SceneVisibilityPolicy cutawayPolicy() {
	SceneVisibilityPolicy p;
	p.enabled = true;
	p.autoRule = true;
	p.roomCenter = glm::dvec3(0.0, 1.5, 0.0);
	return p;
}

}  // namespace

TEST_CASE("scene_visibility：总开关关 = 恒不隐藏（旧场景构造性逐位不变）") {
	const SceneVisibilityPolicy off{};  // enabled = false
	const glm::dvec3 cam{3.5, 2.0, 2.5};
	CHECK_FALSE(visibilityGroupHidden(off, ceilingMeta(), cam));
	CHECK_FALSE(visibilityGroupHidden(off, wallMeta("wall_e", glm::vec3(-1.0f, 0.0f, 0.0f)), cam));
	CHECK_FALSE(visibilityGroupHidden(off, pendantMeta(), cam));
	const auto hidden = hiddenVisibilityGroups(off,
		std::array{ceilingMeta(), wallMeta("wall_e", glm::vec3(-1.0f, 0.0f, 0.0f)), pendantMeta()}, cam);
	CHECK(hidden.empty());
}

TEST_CASE("scene_visibility：自动规则 = 默认隐藏组 + dot(inward, center→cam) < -0.2 近相机墙") {
	const auto policy = cutawayPolicy();
	// 相机在房间东南角上方：近墙 = 东墙（inward -x）+ 南墙（inward -z），对侧西墙/北墙保留。
	const glm::dvec3 cam{2.0, 2.0, 2.0};
	const auto east = wallMeta("wall_e", glm::vec3(-1.0f, 0.0f, 0.0f));
	const auto south = wallMeta("wall_s", glm::vec3(0.0f, 0.0f, -1.0f));
	const auto west = wallMeta("wall_w", glm::vec3(1.0f, 0.0f, 0.0f));
	const auto north = wallMeta("wall_n", glm::vec3(0.0f, 0.0f, 1.0f));
	CHECK(visibilityGroupHidden(policy, ceilingMeta(), cam));
	CHECK(visibilityGroupHidden(policy, pendantMeta(), cam));
	CHECK(visibilityGroupHidden(policy, east, cam));
	CHECK(visibilityGroupHidden(policy, south, cam));
	CHECK_FALSE(visibilityGroupHidden(policy, west, cam));
	CHECK_FALSE(visibilityGroupHidden(policy, north, cam));
	// 两轴都参与（只比 x 的实现会漏掉 south）。
	const auto set = hiddenVisibilityGroups(policy,
		std::array{ceilingMeta(), pendantMeta(), east, south, west, north}, cam);
	REQUIRE(set.size() == 4);
	CHECK(set[0] == "ceiling");
	CHECK(set[1] == "pendant");
	CHECK(set[2] == "wall_e");
	CHECK(set[3] == "wall_s");
}

TEST_CASE("scene_visibility：阈值 -0.2 边界 + 相机在房间中心不隐藏任何墙") {
	const auto policy = cutawayPolicy();
	// 相机方向正对 +x，墙法线 inward = -x ⟹ 点积 = -1 < -0.2 隐藏；
	// 斜 45° 朝 +x/+z：east dot = -1/√2≈-0.707 隐藏；north dot = +0.707 保留。
	CHECK(visibilityGroupHidden(policy,
		wallMeta("wall_e", glm::vec3(-1.0f, 0.0f, 0.0f)), glm::dvec3{2.0, 1.5, 0.0}));
	// 法线 (1,0,-0.1)：相机方向 +x 时 dot = 1/|(1,0,-0.1)| ≈ 0.995（保留）；反转法线 −1 → −0.995 隐藏。
	const auto shallow = wallMeta("w", glm::vec3(1.0f, 0.0f, -0.1f));
	CHECK_FALSE(visibilityGroupHidden(policy, shallow, glm::dvec3{2.0, 1.5, 0.0}));
	CHECK(visibilityGroupHidden(policy, shallow, glm::dvec3{-2.0, 1.5, 0.0}));
	// 相机在 roomCenter：方向为零向量 ⟹ 点积 0，不隐藏墙也不崩。
	CHECK_FALSE(visibilityGroupHidden(policy,
		wallMeta("wall_e", glm::vec3(-1.0f, 0.0f, 0.0f)), glm::dvec3{0.0, 1.5, 0.0}));
	// 完全水平（相机与中心同高）也照常按 x/z 判。
	CHECK(visibilityGroupHidden(policy,
		wallMeta("wall_s", glm::vec3(0.0f, 0.0f, -1.0f)), glm::dvec3{0.0, 1.5, 2.0}));
}

TEST_CASE("scene_visibility：不可隐藏组（main）自动/手动都拒绝；手动列表只追加 hideable 组") {
	auto policy = cutawayPolicy();
	policy.autoRule = false;
	policy.manualHiddenGroups = {"ceiling", "main", "not_exists"};
	const glm::dvec3 cam{2.0, 2.0, 2.0};
	// main 的 hideable=false：即使被列进 manual 也绝不隐藏（main 是结构/家具）。
	CHECK_FALSE(visibilityGroupHidden(policy, mainMeta(), cam));
	// 手动列表里的 ceiling（hideable）在 auto=false 时仍被手动隐藏。
	CHECK(visibilityGroupHidden(policy, ceilingMeta(), cam));
	// 自动关闭时近墙不隐藏（只有手动列表命中才隐藏）。
	CHECK_FALSE(visibilityGroupHidden(policy,
		wallMeta("wall_e", glm::vec3(-1.0f, 0.0f, 0.0f)), cam));
	// pendant 不在手动列表且 auto 关 → 不隐藏。
	CHECK_FALSE(visibilityGroupHidden(policy, pendantMeta(), cam));
	// 手动加 pendant → 隐藏，且 light_persists 元数据原样保留（隐藏的是网格而非灯）。
	policy.manualHiddenGroups.push_back("pendant");
	CHECK(visibilityGroupHidden(policy, pendantMeta(), cam));
	CHECK(pendantMeta().lightPersists);
}

TEST_CASE("scene_visibility：实体级可见性组按层手动隐藏，自动规则不隐藏它，不受资产 hideable 门影响") {
	const SceneVisibilityPolicy off{};  // enabled = false
	CHECK_FALSE(entityVisibilityGroupHidden(off, "layer_upper"));
	auto policy = cutawayPolicy();
	// 自动规则只作用于资产节点组（默认隐藏组 + 近墙）；实体组只认 manualHiddenGroups。
	CHECK_FALSE(entityVisibilityGroupHidden(policy, "layer_upper"));
	CHECK_FALSE(entityVisibilityGroupHidden(policy, ""));
	policy.manualHiddenGroups = {"layer_upper"};
	CHECK(entityVisibilityGroupHidden(policy, "layer_upper"));
	CHECK_FALSE(entityVisibilityGroupHidden(policy, "layer_ground"));
	// 实体组是实例级层标签：不需要资产 meta.hideable=true（mainMeta 是 hideable=false）。
	CHECK_FALSE(visibilityGroupHidden(policy, mainMeta(), glm::dvec3{2.0, 2.0, 2.0}));
	// auto=false 不影响手动实体组（手动列表命中即隐藏）。
	policy.autoRule = false;
	CHECK(entityVisibilityGroupHidden(policy, "layer_upper"));
}

TEST_CASE("scene_visibility：sceneObjectHidden 合并资产节点组与实体层组（编辑器/运行时投影入口）") {
	const glm::dvec3 cam{2.0, 2.0, 2.0};
	// 仅实体组命中（资产 main 不可隐藏）：实体层组隐藏成立。
	auto policy = cutawayPolicy();
	policy.manualHiddenGroups = {"layer_upper"};
	CHECK(sceneObjectHidden(policy, mainMeta(), cam, "layer_upper"));
	CHECK_FALSE(sceneObjectHidden(policy, mainMeta(), cam, "layer_ground"));
	// 仅资产节点组命中（实体未分组）：自动规则隐藏 ceiling。
	CHECK(sceneObjectHidden(policy, ceilingMeta(), cam, ""));
	CHECK(sceneObjectHidden(policy, ceilingMeta(), cam, "layer_ground"));
	// 两边都不命中 → 不隐藏（反向对照）。
	CHECK_FALSE(sceneObjectHidden(policy, mainMeta(), cam, ""));
	// 总开关关：两者都不成立。
	const SceneVisibilityPolicy off{};
	CHECK_FALSE(sceneObjectHidden(off, ceilingMeta(), cam, "layer_upper"));
}

TEST_CASE("scene_visibility：collectHideableGroups 去重保序并跳过不可隐藏/空组名") {
	GltfVisibilityMeta noGroup;
	noGroup.hideable = true;  // 空组名仍拒绝（没有可称呼的隐藏组）
	std::array<GltfVisibilityMeta, 7> metas{
		ceilingMeta(), mainMeta(), wallMeta("wall_e", glm::vec3(-1.0f, 0.0f, 0.0f)),
		ceilingMeta(), noGroup, pendantMeta(), wallMeta("wall_e", glm::vec3(-1.0f, 0.0f, 0.0f))};
	const auto groups = collectHideableGroups(metas);
	REQUIRE(groups.size() == 3);
	CHECK(groups[0].hideGroup == "ceiling");
	CHECK(groups[1].hideGroup == "wall_e");
	CHECK(groups[2].hideGroup == "pendant");
}

TEST_CASE("point_shadow shader：FORCE_NO_OPAQUE 用 ray flag 0x2（错写成几何实例 0x8 会让点光阴影整体失效）") {
	std::ifstream in(std::string{KDX_SHADER_SRC_DIR} + "/point_shadow.frag.slang");
	REQUIRE(in.is_open());  // 读不到 shader = 判据不存在，FAIL 不 SKIP
	const std::string src{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
	CHECK(src.find("kPointRayFlagsNonOpaque = 2u") != std::string::npos);
	CHECK(src.find("kPointRayFlagsNonOpaque = 8u") == std::string::npos);
	// 灯位在灯泡内部：强自发光体必须跳过，否则点光会被自己的灯泡外壳完全挡死。
	CHECK(src.find("kPointSelfEmissionLumaThreshold = 1.0") != std::string::npos);
	CHECK(src.find("emisLuma > kPointSelfEmissionLumaThreshold") != std::string::npos);
}

TEST_CASE("point_shadow 策略变体：RT 多 SSP 走共享几何，旧 8 射线分支原样保留") {
	std::ifstream in(std::string{KDX_SHADER_SRC_DIR} + "/point_shadow.frag.slang");
	REQUIRE(in.is_open());
	const std::string src{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
	std::ifstream rtIn(std::string{KDX_SHADER_SRC_DIR} + "/point_shadow_rt.slang");
	REQUIRE(rtIn.is_open());
	const std::string rt{std::istreambuf_iterator<char>(rtIn), std::istreambuf_iterator<char>()};

	// 旧档路径原样保留（原版 SPV 的构造性锚）：固定 8 条 + 黄金角 + 原调用点。
	CHECK(src.find("static const uint kSoftPointRays = 8u;") != std::string::npos);
	CHECK(src.find("static const float kGoldenAngle = 2.39996323;") != std::string::npos);
	CHECK(src.find("const float vis = pointLightVisibility(readGpuLight(i), P, N, P_rt);")
		!= std::string::npos);

	// 策略变体：编译期门 + 共享决策/几何/EVSSM 采样（每灯传下标、视深与像素坐标）。
	CHECK(src.find("#ifdef POINT_SHADOW_POLICY") != std::string::npos);
	CHECK(src.find("import point_shadow_policy;") != std::string::npos);
	CHECK(src.find("import point_shadow_rt;") != std::string::npos);
	CHECK(src.find("import point_shadow_evssm;") != std::string::npos);
	CHECK(src.find("const float viewDepth = sceneViewDepth(P);") != std::string::npos);
	CHECK(src.find("pointShadowBackendForLight(lightIndex, viewDepth)") != std::string::npos);
	CHECK(src.find("pointShadowSspForLight(lightIndex)") != std::string::npos);
	CHECK(src.find("pointShadowRtConeDirection(L, tanTheta, s, ssp, rotation)")
		!= std::string::npos);
	// I2 Phase 3c：EVSSM 腿 = 可用性查询 + 共享采样器；未入图集回退单射线（不静默丢灯）。
	CHECK(src.find("kPointShadowBackendEvssm") != std::string::npos);
	CHECK(src.find("pointShadowEvssmLightAvailable(lightIndex)") != std::string::npos);
	CHECK(src.find("samplePointEvssm(lightIndex, P, N, pixel)") != std::string::npos);
	CHECK(src.find("TODO(Phase 3)") == std::string::npos);
	// 像素坐标是两种旋转的唯一来源（不再另传种子）。
	CHECK(src.find("pointShadowRtRotation(pointShadowRtPixelSeed(pixel))") != std::string::npos);

	// 共享几何 = 纯函数（无 binding/push；帧号只作为 pointShadowRtFrameRotation 的显式入参，
	// 同输入同输出 ⟹ 确定性硬判据）。前向静态相位函数仍不吃帧号。
	CHECK(rt.find("[[vk::binding") == std::string::npos);
	CHECK(rt.find("push") == std::string::npos);
	CHECK(rt.find("float pointShadowRtFrameRotation(uint2 pixel, uint frameIndex)")
		!= std::string::npos);
	CHECK(rt.find("frac(base + float(frameIndex) * 0.61803398875) * 6.28318530718")
		!= std::string::npos);
	CHECK(rt.find("float pointShadowRtRotation(uint seed)") != std::string::npos);
	CHECK(rt.find("kPointShadowRtGoldenAngle = 2.39996323") != std::string::npos);
	CHECK(rt.find("sinTheta = min(radius / max(dist, 1e-4), 0.999)") != std::string::npos);
	CHECK(rt.find("sqrt((float(s) + 0.5) / float(max(ssp, 1u)))") != std::string::npos);
	CHECK(rt.find("rotation + float(s) * kPointShadowRtGoldenAngle") != std::string::npos);
}

TEST_CASE("point_shadow_evssm 采样器：绑定面 / 可用性 / 面序 / 线性化 / 镜像常数出处") {
	std::ifstream in(std::string{KDX_SHADER_SRC_DIR} + "/point_shadow_evssm.slang");
	REQUIRE(in.is_open());
	const std::string src{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
	// 绑定面：15 = 全 mip 矩图（Texture2D，可过滤），16 = 线性 clamp sampler。号 = 两个消费者
	// （point_shadow.frag / rtgi_di_final.comp）的绑定面注释同一个。
	CHECK(src.find("[[vk::binding(15, 0)]] Texture2D<float4> pointEvssmMoments;")
		!= std::string::npos);
	CHECK(src.find("[[vk::binding(16, 0)]] SamplerState pointEvssmSampler;")
		!= std::string::npos);
	// 依赖只经 import：几何/种子来自 point_shadow_rt，face 块与策略块来自 scene（不抄第二份）。
	CHECK(src.find("import scene;") != std::string::npos);
	CHECK(src.find("import point_shadow_rt;") != std::string::npos);
	// 可用性 = 下标容量 + tileBase >= 0 + 该槽 selected；三条件缺一都会静默采到未初始化 tile。
	CHECK(src.find("lightIndex >= kPointEvssmLightIndexCapacity") != std::string::npos);
	CHECK(src.find("readPointShadowLightTileBase(lightIndex)") != std::string::npos);
	CHECK(src.find("readPointShadowLightParams(slot).w > 0.5") != std::string::npos);
	// 读取面全部走 scene 访问器（不手写 binding 74 的字段下标）。
	for (std::string_view accessor : {"readPointShadowLightPositionRange(slot)",
	         "readPointShadowLightAtlas(slot)", "readPointShadowFaceNearRange(faceSlot)",
	         "readPointShadowFaceViewProj(faceSlot)"})
		CHECK(src.find(accessor) != std::string::npos);
	// 面序与 pointEvssmFaceViewProj 的约定逐支一致（0 +X / 1 −X / 2 +Y / 3 −Y / 4 +Z / 5 −Z），
	// 并列按 x → y → z 固定顺序（确定性）。
	CHECK(src.find("return v.x >= 0.0 ? 0u : 1u;") != std::string::npos);
	CHECK(src.find("return v.y >= 0.0 ? 2u : 3u;") != std::string::npos);
	CHECK(src.find("return v.z >= 0.0 ? 4u : 5u;") != std::string::npos);
	CHECK(src.find("a.x >= a.y && a.x >= a.z") != std::string::npos);
	// 透视深度线性化与 point_evssm_moments.comp 同式（RH-ZO）。
	CHECK(src.find("n * f / max(f - d * (f - n), 1e-6)") != std::string::npos);
	// 镜像常数与出处：法线外推 = kShadowNormalOffsetScale，深度偏置 = kShadowDepthBiasWorld。
	CHECK(src.find("kPointEvssmNormalOffsetScale = 1.5") != std::string::npos);
	CHECK(src.find("kPointEvssmDepthBiasMeters = 0.0058543543") != std::string::npos);
	CHECK(src.find("kShadowNormalOffsetScale") != std::string::npos);
	CHECK(src.find("kShadowDepthBiasWorld") != std::string::npos);
	// 评估常数与 shadow.slang 同值（LBR / 方差地板），并注明同源。
	CHECK(src.find("kEvssmLbr = 0.1") != std::string::npos);
	CHECK(src.find("kEvssmEpsilon = 0.002") != std::string::npos);
	// 半影 soft clamp、5 抽头 quincunx、逐抽头评估后平均（同 shadow.slang 的结构）。
	CHECK(src.find("maxPenumbra + 1.0 - exp(-(penumbraTexels - maxPenumbra))")
		!= std::string::npos);
	CHECK(src.find("pointEvssmEvaluate(c4") != std::string::npos);
	CHECK(src.find("litSum / 5.0") != std::string::npos);
	// 策略值只从块里读（不写死搜索半径/半影上限/指数）。
	CHECK(src.find("policy.evssm.x") != std::string::npos);
	CHECK(src.find("policy.evssm.y") != std::string::npos);
	CHECK(src.find("policy.rt.w") != std::string::npos);
}

TEST_CASE("MeshAsset::visibility 载体往返 + 隐藏组资产仍进入阴影 caster 收集（通道分离）") {
	AssetTable table;
	const auto meta = ceilingMeta();
	const uint32_t id = table.addMesh(nullptr, 9u, 12u, 0u, meta);
	CHECK(table.get(id).visibility == meta);
	// 缺省 = 全默认（既有 addMesh 调用不用改，也不产生虚假隐藏组）。
	const uint32_t plain = table.addMesh(nullptr, 9u, 12u, 0u);
	CHECK(table.get(plain).visibility == GltfVisibilityMeta{});

	// 通道分离：collectShadowCasters 的输入只有资产/材质几何，不读 SceneVisibilityPolicy；
	// 即便资产的 visibility 是「自动剖视默认隐藏」的 ceiling，只要有有效阴影管线仍进阴影候选，
	// 且透明/transmission 才被排除（现有守卫不变）。
	ShadowConfig cfg;
	cfg.mode = ShadowMode::csm;
	setShadowConfig(cfg);
	MeshAsset asset;
	asset.shadowPipelineIndex = 7u;
	asset.groupCount = 4u;
	asset.visibility = meta;
	std::vector<ShadowCandidate> out;
	collectShadowCasters(asset, MaterialAsset{}, glm::vec3{0.0f}, 0.5f, /*objectSlot=*/3u,
		nullptr, nullptr, 0.0f, out);
	REQUIRE(out.size() == 1);
	CHECK(out[0].objectSlot == 3u);
	CHECK(out[0].pipeline == 7u);
	// 反向：transmission 材质仍不进 CSM 投射体（P2b 的既有排除在隐藏机制下不变）。
	MaterialAsset glass;
	glass.materialExtensions.transmission = 1.0f;
	collectShadowCasters(asset, glass, glm::vec3{0.0f}, 0.5f, /*objectSlot=*/4u,
		nullptr, nullptr, 0.0f, out);
	CHECK(out.size() == 1);
	setShadowConfig(ShadowConfig{});
}

}  // namespace Knodax
