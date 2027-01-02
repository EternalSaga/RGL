module;
/**
 * test_ssgi —— SSGI 接入 `gi` 单生产者槽（docs/ssgi_gtao_plan.md §7 步骤 3，批 3A）的纯 CPU
 * 判据：纯数学层 + `planSsgi` 图形状 + 与 `planSsr` 的次序 + `gi` 槽互斥 + `gi_producer` 配置。
 *
 * ## 被测面
 *   ① `ssgiCosineHemisphere` 归一化 / `z >= 0` / 边界（u1=0 → 法向轴、u1=1 → 切平面）；
 *   ② `ssgiThicknessHit` 边界与反向（过近/过远/负厚度拒收）；
 *   ③ `ssgiMaxRayDistance` 尺度缩放比例不变性（场景半径×10 ⇒ 距离×10）与下限/空场景；
 *   ④ `planSsgi` 形状（先 `planHiZ` 再 `planSsgi`：`ssgi_raw` 半分辨率 storage 附件、pass 顺序
 *      `light < ssgi_trace < ssgi_apply < transparent`、可编译）、幂等、缺 `light` / `hi_z` /
 *      G-buffer 契约的结构化拒绝；
 *   ⑤ 与 `planSsr` 联用的次序自证（两种落图顺序都得到
 *      `light < ssgi_trace < ssgi_apply < ssr_trace < transparent`）；
 *   ⑥ `gi` 槽互斥（`gi_producer="ssgi"` 启 `gi.ssgi` + 自动拉起 `hi_z`，不启
 *      `gi.realtime`/`gi.baked`；`gi_producer="auto"` 保持原行为）；
 *   ⑦ `RuntimeConfig` 解析 `gi_producer` = auto/baked/realtime/ssgi / 缺键默认 / 非法值报错。
 *
 * ## 期望值出处（不抄被测码）
 *   - 半球归一化 / 厚度带 / 最大距离 = 闭式数学契约（ssgi_math 文件头）；
 *   - pass 顺序 = 内建 deferred 图基线（geometry→ao→light→transparent→tonemap）经 plan 推导；
 *   - 配置解析 = configs/runtime.lua 的键语义。
 *
 * ## 🔴 变异红线声明（哪个变异让我红）
 *   1. `ssgiCosineHemisphere` 丢了 `sqrt(1−u1)` 或把 phi 写错（如只乘 π）→ 归一化 / u1=0 边界红。
 *   2. `ssgiThicknessHit` 去掉上界或把 `>=` 写成 `>` → 边界/过远用例红；负厚度放过 → 负厚度红。
 *   3. `ssgiMaxRayDistance` 去掉下限 0.5 / 去掉 sceneRadius<=0 守卫 / 比例写死 → 对应断言红。
 *   4. `planSsgi` 漏发 `ssgi_raw` / extentScale 不是 0.5 / storageImage 没置 → 附件断言红；
 *      漏发/插错 `ssgi_trace`/`ssgi_apply`（不锚 light / 不锚 ssgi_trace）→ 顺序断言红；
 *      漏输入/漏输出引用 → 输入输出断言红；幂等判据删掉 → 二次 plan 非空 ops 红。
 *   5. 缺 `light` / `hi_z` / G-buffer 契约判据删掉 → 三条拒绝用例红。
 *   6. catalog 的 gi 意图槽挪掉 ssgi 档 / alternatives 漏 `gi.ssgi` / builtinIntent 不按
 *      giProducer 映射 / 不自动拉起 hi_z → gi 槽互斥用例红。
 *   7. RuntimeConfig 把非法值静默回落 auto → 非法值报错用例红；键名接错 → 解析值红。
 *   8. 双源锚：改 ssgi_trace 的任一函数签名/关键表达式或 ssgi_math.cppm 镜像 →
 *      双源锚用例红；math_ops.json 的 4 条 trace 条目丢 nonDiff/adjointEntry 空/mirror
 *      字段/反射签名或误登 CPU-only ssgiThickness → 生成物结构断言红（不替代 checker）。
 */
#include <doctest/doctest.h>
#include <initializer_list>
#include <string>
#include <string_view>

export module test_ssgi;

import kdxstd;
import kdxxjson;
import file_io;
import ssgi_math;
import runtime_config;
import shadow_config;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;
import pass_vocabulary;

namespace Knodax {
namespace {

/** 临时 lua 配置（构造写盘、析构删除；tag 全局唯一）。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("kdx_ssgi_" + std::string(tag) + ".lua")) {
		(void)Knodax::file_io::writeText(path_, std::string("--!role config engine\n") + std::string(body));
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/** 关掉与 RTGI 非法组合的默认门（基线 runtime，同其余图测试夹具）。 */
RuntimeConfig baseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
	return runtime;
}

/** 全部能力可用（本文件只验图形态/槽解析，不测能力门；gi.ssgi 无能力门）。 */
RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/** 未编译图里按名找 pass 下标（找不到 = passes.size()）。 */
size_t passIndex(const RgGraphDesc& desc, std::string_view name) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].name == name)
			return i;
	return desc.passes.size();
}

/** 未编译图里按名找 pass（找不到 = nullptr）。 */
const RgPassDesc* passNamed(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& pass : desc.passes)
		if (pass.name == name)
			return &pass;
	return nullptr;
}

/** 未编译图里按名找附件（找不到 = nullptr）。 */
const RgAttachmentDesc* attachmentNamed(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& attachment : desc.attachments)
		if (attachment.name == name)
			return &attachment;
	return nullptr;
}

/** 某 pass 是否有该附件的 sampleRead 输入。 */
bool hasSampleRead(const RgPassDesc& pass, std::string_view attachment) {
	for (const auto& input : pass.inputs)
		if (input.attachment == attachment && input.usage == RgUsage::sampleRead)
			return true;
	return false;
}

/** 状态向量里是否含某 id（activeFeatures / applied）。 */
bool containsId(const std::vector<std::string>& ids, std::string_view id) {
	return std::ranges::any_of(ids, [&](const std::string& s) { return s == id; });
}

/** 读仓库相对路径文本（机制同 test_gtao::readRepoFile）。 */
bool readRepoFile(const std::string& rel, std::string& out) {
	const std::filesystem::path root
		= std::filesystem::path(KDX_SHADER_SRC_DIR).parent_path().parent_path();
	if (auto text = file_io::readText(root / rel)) {
		out = std::move(*text);
		return true;
	}
	return false;
}

/** needle 在文本里出现次数（语义侧双源锚用）。 */
size_t countOccurrences(const std::string& text, const std::string& needle) {
	size_t count = 0;
	for (size_t pos = text.find(needle); pos != std::string::npos;
		pos = text.find(needle, pos + 1))
		++count;
	return count;
}

/** velocity 的 plan 输入：gi.ssgi 生效时 velocity 要提前到 light 之前（供 ssgi_temporal 读）。 */
RgPlanInput ssgiActiveInput() {
	static const std::vector<std::string> kActive{"gi.ssgi"};
	return RgPlanInput{.activeFeatures = kActive};
}

/** 落 SSGI 的两个前置：hi_z + velocity（planSsgi 缺任一即 missingRole）。 */
void applySsgiPrerequisites(RgGraphDesc& desc) {
	REQUIRE_FALSE(applyFeaturePlan(desc, planHiZ(desc, RgPlanInput{})).refused());
	const auto velocityPlan = featurePlanFunction("velocity");
	REQUIRE(velocityPlan != nullptr);
	REQUIRE_FALSE(applyFeaturePlan(desc, velocityPlan(desc, ssgiActiveInput())).refused());
	REQUIRE(attachmentNamed(desc, kVelocityName) != nullptr);
}

}  // namespace

TEST_CASE("ssgi: ssgiCosineHemisphere 归一化与 z >= 0（u1 边界 = 法向轴/切平面）") {
	for (float u1 : {0.0f, 0.1f, 0.25f, 0.5f, 0.9f, 1.0f}) {
		for (float u2 : {0.0f, 0.2f, 0.5f, 0.75f, 1.0f}) {
			INFO("u1=" << u1 << " u2=" << u2);
			const auto d = ssgiCosineHemisphere(u1, u2);
			const float len2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
			CHECK(len2 == doctest::Approx(1.0f).epsilon(1e-5));
			CHECK(d[2] >= 0.0f);
		}
	}
	// 边界 u1 = 0：z = 1、xy = 0（法向轴）。
	{
		const auto d = ssgiCosineHemisphere(0.0f, 0.3f);
		CHECK(std::abs(d[0]) < 1e-5f);
		CHECK(std::abs(d[1]) < 1e-5f);
		CHECK(d[2] == doctest::Approx(1.0f).epsilon(1e-5));
	}
	// 边界 u1 = 1：z = 0（切平面）。
	{
		const auto d = ssgiCosineHemisphere(1.0f, 0.3f);
		CHECK(d[2] == doctest::Approx(0.0f).epsilon(1e-5));
		CHECK(d[0] * d[0] + d[1] * d[1] == doctest::Approx(1.0f).epsilon(1e-5));
	}
	// 越界输入按 saturate 夹住（z 仍 >= 0 且单位长度）。
	for (float u1 : {-1.0f, 2.0f}) {
		const auto d = ssgiCosineHemisphere(u1, 0.4f);
		INFO("u1=" << u1);
		CHECK(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]
			== doctest::Approx(1.0f).epsilon(1e-5));
		CHECK(d[2] >= 0.0f);
	}
}

TEST_CASE("ssgi: ssgiThicknessHit 边界与反向（过近/过远/负厚度拒收）") {
	constexpr float scene = 10.0f;
	constexpr float thickness = 0.5f;
	// 区间 [scene, scene + thickness] 两端闭（边界命中）。
	CHECK(ssgiThicknessHit(scene, scene, thickness));
	CHECK(ssgiThicknessHit(scene + thickness, scene, thickness));
	CHECK(ssgiThicknessHit(scene + 0.25f, scene, thickness));
	// 过近（射线在表面前方）拒收。
	CHECK_FALSE(ssgiThicknessHit(scene - 0.001f, scene, thickness));
	// 过远（穿到表面后方超出厚度容差）拒收。
	CHECK_FALSE(ssgiThicknessHit(scene + thickness + 0.001f, scene, thickness));
	// 负厚度：区间为空 → 连等值也拒收（反向半边：`thickness < 0` 不能放行）。
	CHECK_FALSE(ssgiThicknessHit(scene, scene, -0.5f));
	CHECK_FALSE(ssgiThicknessHit(scene + 0.1f, scene, -0.5f));
	// 厚度 0：只命中恰好等值（边界探针）。
	CHECK(ssgiThicknessHit(scene, scene, 0.0f));
	CHECK_FALSE(ssgiThicknessHit(scene + 0.001f, scene, 0.0f));
}

TEST_CASE("ssgi: ssgiThickness 绝对下限兜住室内家具、外景按半径比例放大") {
	// 小场景/空场景：比例项低于下限，落到 0.30m 绝对下限。
	CHECK(ssgiThickness(0.0f) == doctest::Approx(kSsgiMinThickness));
	CHECK(ssgiThickness(10.0f) == doctest::Approx(kSsgiMinThickness));
	CHECK(ssgiThickness(17.74f) == doctest::Approx(kSsgiMinThickness));  // 室内
	// 大场景：比例项超过下限（外景 bistro r≈117 → 0.585m）。
	CHECK(ssgiThickness(100.0f) == doctest::Approx(0.5f).epsilon(1e-5));
	CHECK(ssgiThickness(117.0f) == doctest::Approx(0.585f).epsilon(1e-5));
	// 大半径仍保持比例缩放（口径与 maxDist 同族）。
	const float small = ssgiThickness(200.0f);
	const float large = ssgiThickness(2000.0f);
	CHECK(small == doctest::Approx(1.0f).epsilon(1e-5));
	CHECK(large / small == doctest::Approx(10.0f).epsilon(1e-5));
	// 常量镜像锚：改 shader 不改这里 = 单测红。
	CHECK(kSsgiThicknessRadii == doctest::Approx(0.005f));
	CHECK(kSsgiMinThickness == doctest::Approx(0.30f));
}

TEST_CASE("ssgi: ssgiMaxRayDistance 尺度缩放比例不变性与下限/空场景守卫") {
	// 空场景 / 负半径 → 0（不追射线）。
	CHECK(ssgiMaxRayDistance(0.0f) == 0.0f);
	CHECK(ssgiMaxRayDistance(-3.0f) == 0.0f);
	// 下限 0.5：小场景半径（bistro r≈1.16 → 0.0928 < 0.5）落到 0.5。
	CHECK(ssgiMaxRayDistance(1.16f) == doctest::Approx(0.5f));
	CHECK(ssgiMaxRayDistance(0.5f) == doctest::Approx(0.5f));
	// 大场景 = 半径 × kSsgiMaxDistRadii。
	CHECK(ssgiMaxRayDistance(100.0f) == doctest::Approx(8.0f).epsilon(1e-5));
	CHECK(ssgiMaxRayDistance(1000.0f) == doctest::Approx(80.0f).epsilon(1e-5));
	// 尺度缩放比例不变性：半径 ×10 ⟹ 最大距离 ×10（同一条世界比例，与绝对尺度无关）。
	const float small = ssgiMaxRayDistance(50.0f);
	const float large = ssgiMaxRayDistance(500.0f);
	REQUIRE(small > 0.0f);
	CHECK(large / small == doctest::Approx(10.0f).epsilon(1e-5));
	CHECK(kSsgiMaxDistRadii == doctest::Approx(0.08f));
}

TEST_CASE("ssgi: CPU↔shader 双源 trace 纯数学锚 + math_ops.json nonDiff 结构（语义侧锚，不替代 checker）") {
	std::string traceSrc;
	std::string cpuSrc;
	REQUIRE_MESSAGE(readRepoFile("kdx/shaders/ssgi_trace.comp.slang", traceSrc),
		"读不到 ssgi_trace.comp.slang");
	REQUIRE_MESSAGE(readRepoFile("kdx/base/render_math/ssgi_math.cppm", cpuSrc),
		"读不到 ssgi_math.cppm");

	// ① 双份同式：4 条 trace 纯数学函数在 shader 与 CPU 镜像各恰好出现一次。
	const std::pair<std::string, std::string> signatures[] = {
		{"float3 ssgiCosineHemisphere(float u1, float u2)",
			"std::array<float, 3> ssgiCosineHemisphere(float u1, float u2) {"},
		{"bool ssgiThicknessHit(float rayViewZ, float sceneViewZ, float thickness)",
			"bool ssgiThicknessHit(float rayViewZ, float sceneViewZ, float thickness) {"},
		{"float ssgiMaxRayDistance(float sceneRadius)",
			"float ssgiMaxRayDistance(float sceneRadius) {"},
		{"float ssgiTemporalAzimuthOffset(uint frameIndex)",
			"float ssgiTemporalAzimuthOffset(uint32_t frameIndex) {"},
	};
	for (const auto& [shaderSig, cpuSig] : signatures) {
		INFO("shaderSig=" << shaderSig);
		CHECK(countOccurrences(traceSrc, shaderSig) == 1u);
		CHECK(countOccurrences(cpuSrc, cpuSig) == 1u);
	}

	// ② 关键表达式逐式镜像（两侧各恰好 1 次）。
	const std::pair<std::string, std::string> expressions[] = {
		{"2.0 * brdfPi() * u2", "2.0f * kSsgiPi * u2"},
		{"return rayViewZ >= sceneViewZ && rayViewZ <= sceneViewZ + thickness;",
			"return rayViewZ >= sceneViewZ && rayViewZ <= sceneViewZ + thickness;"},
		{"return max(sceneRadius * kSsgiMaxDistRadii, kSsgiMinMaxDist);",
			"const float scaled = sceneRadius * kSsgiMaxDistRadii;"},
		{"const uint phase = frameIndex % 16u;",
			"return frameIndex % kSsgiTemporalPhaseCount;"},
		{"0.61803398875", "0.61803398875f"},
		{"return (t - floor(t)) * 2.0 * brdfPi();",
			"return (t - std::floor(t)) * 2.0f * kSsgiPi;"},
	};
	for (const auto& [shaderExpr, cpuExpr] : expressions) {
		INFO("shaderExpr=" << shaderExpr);
		CHECK(countOccurrences(traceSrc, shaderExpr) == 1u);
		CHECK(countOccurrences(cpuSrc, cpuExpr) == 1u);
	}

	// ③ 生成物结构：4 条 nonDiff 双源 op（passState ssgi_trace，CPU 镜像 kdx/base/render_math/ssgi_math.cppm）。
	std::string jsonText;
	REQUIRE_MESSAGE(readRepoFile("kdx/generated/math_ops.json", jsonText),
		"读不到 kdx/generated/math_ops.json");
	const nlohmann::json json = nlohmann::json::parse(jsonText);
	REQUIRE(json.contains("ops"));
	const auto& ops = json.at("ops");
	const auto findOp = [&](std::string_view name) -> const nlohmann::json* {
		for (const auto& op : ops)
			if (op.value("name", "") == name)
				return &op;
		return nullptr;
	};
	struct TraceOpExpect {
		std::string name;
		std::string mirrorAnchor;
		std::string returnType;
		std::vector<std::pair<std::string, std::string>> params;
	};
	const std::vector<TraceOpExpect> expectedOps = {
		{"ssgiCosineHemisphere",
			"std::array<float, 3> ssgiCosineHemisphere(float u1, float u2) {", "glm::vec3",
			{{"u1", "float"}, {"u2", "float"}}},
		{"ssgiThicknessHit",
			"bool ssgiThicknessHit(float rayViewZ, float sceneViewZ, float thickness) {", "bool",
			{{"rayViewZ", "float"}, {"sceneViewZ", "float"}, {"thickness", "float"}}},
		{"ssgiMaxRayDistance",
			"float ssgiMaxRayDistance(float sceneRadius) {", "float",
			{{"sceneRadius", "float"}}},
		{"ssgiTemporalAzimuthOffset",
			"float ssgiTemporalAzimuthOffset(uint32_t frameIndex) {", "float",
			{{"frameIndex", "uint32_t"}}},
	};
	for (const auto& op : expectedOps) {
		INFO("op=" << op.name);
		const nlohmann::json* found = findOp(op.name);
		REQUIRE(found != nullptr);
		CHECK(found->at("passState") == "ssgi_trace");
		CHECK(found->at("sourceModule") == "kdx/shaders/ssgi_trace.comp.slang");
		CHECK(found->at("diff") == "nonDiff");
		CHECK(found->at("adjointEntry") == "");
		CHECK(found->at("mirrorModule") == "kdx/base/render_math/ssgi_math.cppm");
		CHECK(found->at("mirrorAnchor") == op.mirrorAnchor);
		CHECK(found->at("returnType") == op.returnType);
		CHECK(found->at("differentiable") == false);
		const auto& params = found->at("params");
		REQUIRE(params.size() == op.params.size());
		for (size_t pi = 0; pi < op.params.size(); ++pi) {
			CHECK(params.at(pi).at("name") == op.params[pi].first);
			CHECK(params.at(pi).at("type") == op.params[pi].second);
			CHECK(params.at(pi).at("out") == false);
			CHECK(params.at(pi).at("inOut") == false);
		}
	}

	// ④ CPU-only / shader-only 残留不登记（不硬凑）。
	CHECK(findOp("ssgiThickness") == nullptr);
	for (const char* shaderOnly : {"ssgiHashU32", "ssgiRaySeed", "ssgiOrthonormalBasis",
			"ssgiFallbackRadiance", "ssgiMarchHiZ"})
		CHECK(findOp(shaderOnly) == nullptr);
}

TEST_CASE("planSsgi 形状：先 planHiZ+velocity 再 planSsgi → ssgi_raw + 5 附件 + 四段链 + 两条 commit") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	applySsgiPrerequisites(desc);

	const RgFeaturePlan plan = planSsgi(desc, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	REQUIRE(plan.ops.size() == 12u);
	REQUIRE_FALSE(applyFeaturePlan(desc, plan).refused());

	// ① ssgi_raw：offscreen / rgba16_sfloat / 半分辨率 / storageImage。
	const RgAttachmentDesc* raw = attachmentNamed(desc, kSsgiRawName);
	REQUIRE(raw != nullptr);
	CHECK(raw->kind == RgAttachmentKind::offscreen);
	CHECK(raw->format == std::string{kSsgiRawFormat});
	CHECK(raw->format == "rgba16_sfloat");
	CHECK(raw->extentScale == doctest::Approx(kSsgiScale));
	CHECK(raw->extentScale == doctest::Approx(0.5f));
	CHECK(raw->storageImage);

	// ①′ 5 张阶段 4 附件：三张 storage 双槽 + 两张 history 单槽（storageImage=false）。
	const std::pair<std::string_view, bool> stage4[] = {
		{kSsgiTempName, false}, {kSsgiHistName, true}, {kSsgiGuideName, false},
		{kSsgiGuideHistName, true}, {kSsgiFilteredName, false}};
	for (const auto& [name, isHistory] : stage4) {
		const RgAttachmentDesc* att = attachmentNamed(desc, name);
		REQUIRE_MESSAGE(att != nullptr, "缺附件 " << name);
		CHECK(att->kind == RgAttachmentKind::offscreen);
		CHECK(att->format == std::string{kSsgiRawFormat});
		CHECK(att->extentScale == doctest::Approx(kSsgiScale));
		CHECK(att->history == isHistory);
		CHECK(att->storageImage == !isHistory);
	}

	// ② pass 顺序：light → ssgi_trace → ssgi_temporal → ssgi_spatial → ssgi_apply → transparent。
	const size_t lightAt = passIndex(desc, "light");
	const size_t traceAt = passIndex(desc, kSsgiTracePassName);
	const size_t temporalAt = passIndex(desc, kSsgiTemporalPassName);
	const size_t spatialAt = passIndex(desc, kSsgiSpatialPassName);
	const size_t applyAt = passIndex(desc, kSsgiApplyPassName);
	const size_t transparentAt = passIndex(desc, "transparent");
	REQUIRE(lightAt < desc.passes.size());
	REQUIRE(traceAt < desc.passes.size());
	REQUIRE(temporalAt < desc.passes.size());
	REQUIRE(spatialAt < desc.passes.size());
	REQUIRE(applyAt < desc.passes.size());
	REQUIRE(transparentAt < desc.passes.size());
	CHECK(lightAt < traceAt);
	CHECK(traceAt < temporalAt);
	CHECK(temporalAt < spatialAt);
	CHECK(spatialAt < applyAt);
	CHECK(applyAt < transparentAt);
	CHECK(traceAt == lightAt + 1u);
	CHECK(temporalAt == traceAt + 1u);
	CHECK(spatialAt == temporalAt + 1u);
	CHECK(applyAt == spatialAt + 1u);

	// ③ ssgi_trace：compute / 8×8×1 / imageExtent(sizeFrom=ssgi_raw) / 四入一出。
	const RgPassDesc* trace = passNamed(desc, kSsgiTracePassName);
	REQUIRE(trace != nullptr);
	CHECK(trace->kind == RgPassKind::compute);
	CHECK(trace->state == kSsgiTraceState);
	CHECK(trace->compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});
	CHECK(trace->compute.dispatch == RgComputeDispatch::imageExtent);
	CHECK(trace->compute.sizeFrom == std::string{kSsgiRawName});
	CHECK(hasSampleRead(*trace, kSceneHdrName));
	CHECK(hasSampleRead(*trace, kDepthName));
	CHECK(hasSampleRead(*trace, kHiZName));
	CHECK(hasSampleRead(*trace, kGBufferNormalName));
	REQUIRE(trace->outputs.size() == 1u);
	CHECK(trace->outputs[0].attachment == std::string{kSsgiRawName});
	CHECK(trace->outputs[0].usage == RgUsage::storageImageWrite);
	CHECK(trace->outputs[0].loadOp == RgLoadOp::clear);
	CHECK(trace->outputs[0].storeOp == RgStoreOp::store);

	// ③′ ssgi_temporal：compute / 6 入 2 出 / 读 velocity 与两张历史。
	const RgPassDesc* temporal = passNamed(desc, kSsgiTemporalPassName);
	REQUIRE(temporal != nullptr);
	CHECK(temporal->kind == RgPassKind::compute);
	CHECK(temporal->state == kSsgiTemporalState);
	CHECK(temporal->compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});
	CHECK(temporal->compute.dispatch == RgComputeDispatch::imageExtent);
	CHECK(temporal->compute.sizeFrom == std::string{kSsgiTempName});
	for (const auto name : {kSsgiRawName, kDepthName, kGBufferNormalName, kVelocityName,
	         kSsgiHistName, kSsgiGuideHistName})
		CHECK(hasSampleRead(*temporal, name));
	REQUIRE(temporal->outputs.size() == 2u);
	CHECK(temporal->outputs[0].attachment == std::string{kSsgiTempName});
	CHECK(temporal->outputs[0].usage == RgUsage::storageImageWrite);
	CHECK(temporal->outputs[1].attachment == std::string{kSsgiGuideName});
	CHECK(temporal->outputs[1].usage == RgUsage::storageImageWrite);

	// ③″ ssgi_spatial：compute / 2 入 1 出。
	const RgPassDesc* spatial = passNamed(desc, kSsgiSpatialPassName);
	REQUIRE(spatial != nullptr);
	CHECK(spatial->kind == RgPassKind::compute);
	CHECK(spatial->state == kSsgiSpatialState);
	CHECK(spatial->compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});
	CHECK(spatial->compute.dispatch == RgComputeDispatch::imageExtent);
	CHECK(spatial->compute.sizeFrom == std::string{kSsgiFilteredName});
	CHECK(hasSampleRead(*spatial, kSsgiTempName));
	CHECK(hasSampleRead(*spatial, kSsgiGuideName));
	REQUIRE(spatial->outputs.size() == 1u);
	CHECK(spatial->outputs[0].attachment == std::string{kSsgiFilteredName});
	CHECK(spatial->outputs[0].usage == RgUsage::storageImageWrite);

	// ④ ssgi_apply：drawLight / state=ssgi_apply / 八条输入（读 ssgi_filtered 不再读 raw）/ 写 scene_hdr。
	const RgPassDesc* apply = passNamed(desc, kSsgiApplyPassName);
	REQUIRE(apply != nullptr);
	CHECK(apply->kind == RgPassKind::drawLight);
	CHECK(apply->state == kSsgiApplyState);
	CHECK(hasSampleRead(*apply, kSsgiFilteredName));
	CHECK_FALSE(hasSampleRead(*apply, kSsgiRawName));
	CHECK(hasSampleRead(*apply, kDepthName));
	CHECK(hasSampleRead(*apply, kAoName));
	CHECK(hasSampleRead(*apply, kGBufferAlbedoName));
	CHECK(hasSampleRead(*apply, kGBufferNormalName));
	CHECK(hasSampleRead(*apply, kGBufferPositionName));
	CHECK(hasSampleRead(*apply, kGBufferMetalRoughName));
	CHECK(hasSampleRead(*apply, kGBufferEmissiveName));
	REQUIRE(apply->outputs.size() == 1u);
	CHECK(apply->outputs[0].attachment == std::string{kSceneHdrName});
	CHECK(apply->outputs[0].usage == RgUsage::colorWrite);
	CHECK(apply->outputs[0].loadOp == RgLoadOp::load);
	CHECK(apply->outputs[0].storeOp == RgStoreOp::store);

	// ④′ 帧末两条 history commit（blit：ssgi_temp→ssgi_hist、ssgi_guide→ssgi_guide_hist）。
	const RgPassDesc* commit = passNamed(desc, kSsgiCommitPassName);
	REQUIRE(commit != nullptr);
	CHECK(commit->kind == RgPassKind::blit);
	REQUIRE(commit->inputs.size() == 1u);
	REQUIRE(commit->outputs.size() == 1u);
	CHECK(commit->inputs[0].attachment == std::string{kSsgiTempName});
	CHECK(commit->inputs[0].usage == RgUsage::transferRead);
	CHECK(commit->outputs[0].attachment == std::string{kSsgiHistName});
	CHECK(commit->outputs[0].usage == RgUsage::transferWrite);
	const RgPassDesc* guideCommit = passNamed(desc, kSsgiGuideCommitPassName);
	REQUIRE(guideCommit != nullptr);
	CHECK(guideCommit->kind == RgPassKind::blit);
	REQUIRE(guideCommit->inputs.size() == 1u);
	REQUIRE(guideCommit->outputs.size() == 1u);
	CHECK(guideCommit->inputs[0].attachment == std::string{kSsgiGuideName});
	CHECK(guideCommit->outputs[0].attachment == std::string{kSsgiGuideHistName});

	// ⑤ 整图编译通过（storage/采样/history commit 链与 scene_hdr 读写链自洽）。
	const auto compiled = compileRenderGraph(desc);
	REQUIRE_MESSAGE(compiled.has_value(), "SSGI 图编译失败");
}

TEST_CASE("planSsgi + planSsr 次序自证：两种落图顺序都得到 light < ssgi_* < ssr_trace < transparent") {
	const auto ssrPlan = featurePlanFunction("ssr");
	REQUIRE(ssrPlan != nullptr);
	const auto checkOrder = [](const RgGraphDesc& desc) {
		const size_t lightAt = passIndex(desc, "light");
		const size_t traceAt = passIndex(desc, kSsgiTracePassName);
		const size_t temporalAt = passIndex(desc, kSsgiTemporalPassName);
		const size_t spatialAt = passIndex(desc, kSsgiSpatialPassName);
		const size_t applyAt = passIndex(desc, kSsgiApplyPassName);
		const size_t ssrTraceAt = passIndex(desc, kSsrTracePassName);
		const size_t transparentAt = passIndex(desc, "transparent");
		REQUIRE(lightAt < desc.passes.size());
		REQUIRE(traceAt < desc.passes.size());
		REQUIRE(temporalAt < desc.passes.size());
		REQUIRE(spatialAt < desc.passes.size());
		REQUIRE(applyAt < desc.passes.size());
		REQUIRE(ssrTraceAt < desc.passes.size());
		REQUIRE(transparentAt < desc.passes.size());
		CHECK(lightAt < traceAt);
		CHECK(traceAt < temporalAt);
		CHECK(temporalAt < spatialAt);
		CHECK(spatialAt < applyAt);
		CHECK(applyAt < ssrTraceAt);
		CHECK(ssrTraceAt < transparentAt);
	};

	// 顺序 A：先 planSsgi 后 planSsr。
	{
		RgGraphDesc desc = deferredRenderGraphDesc();
		applySsgiPrerequisites(desc);
		REQUIRE_FALSE(applyFeaturePlan(desc, planSsgi(desc, RgPlanInput{})).refused());
		REQUIRE_FALSE(applyFeaturePlan(desc, ssrPlan(desc, RgPlanInput{})).refused());
		checkOrder(desc);
	}
	// 顺序 B：先 planSsr 后 planSsgi。
	{
		RgGraphDesc desc = deferredRenderGraphDesc();
		applySsgiPrerequisites(desc);
		REQUIRE_FALSE(applyFeaturePlan(desc, ssrPlan(desc, RgPlanInput{})).refused());
		REQUIRE_FALSE(applyFeaturePlan(desc, planSsgi(desc, RgPlanInput{})).refused());
		checkOrder(desc);
	}
}

TEST_CASE("planSsgi 幂等：同一份 desc 二次调用返回空 ops 且不再改图") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	applySsgiPrerequisites(desc);
	REQUIRE_FALSE(applyFeaturePlan(desc, planSsgi(desc, RgPlanInput{})).refused());
	const size_t passesBefore = desc.passes.size();
	const size_t attachmentsBefore = desc.attachments.size();
	const RgFeaturePlan second = planSsgi(desc, RgPlanInput{});
	CHECK_FALSE(second.refusal.refused());
	CHECK(second.ops.empty());
	REQUIRE_FALSE(applyFeaturePlan(desc, second).refused());
	CHECK(desc.passes.size() == passesBefore);
	CHECK(desc.attachments.size() == attachmentsBefore);
}

TEST_CASE("planSsgi 拒绝面：缺 light = missingAnchor；缺 hi_z / velocity / G-buffer 契约不齐 = missingRole") {
	// ① 缺 deferred light 锚点。
	{
		const RgFeaturePlan p = planSsgi(RgGraphDesc{}, RgPlanInput{});
		CHECK(p.refusal.code == RgRefusalCode::missingAnchor);
		CHECK(p.refusal.feature == "gi.ssgi");
		CHECK(p.refusal.anchor == kDeferredLightState);
		CHECK(p.ops.empty());
	}
	// ② 缺 hi_z（deferred 图有 light 与 G-buffer，但没先落 hi_z）。
	{
		RgGraphDesc desc = deferredRenderGraphDesc();
		const RgFeaturePlan p = planSsgi(desc, RgPlanInput{});
		CHECK(p.refusal.code == RgRefusalCode::missingRole);
		CHECK(p.refusal.feature == "gi.ssgi");
		CHECK(p.refusal.anchor == kHiZName);
		CHECK(p.ops.empty());
	}
	// ③ 缺 velocity（有 light + hi_z，但没有速度场）。
	{
		RgGraphDesc desc = deferredRenderGraphDesc();
		REQUIRE_FALSE(applyFeaturePlan(desc, planHiZ(desc, RgPlanInput{})).refused());
		REQUIRE(attachmentNamed(desc, kVelocityName) == nullptr);
		const RgFeaturePlan p = planSsgi(desc, RgPlanInput{});
		CHECK(p.refusal.code == RgRefusalCode::missingRole);
		CHECK(p.refusal.feature == "gi.ssgi");
		CHECK(p.refusal.anchor == kVelocityName);
		CHECK(p.ops.empty());
	}
	// ④ 缺 G-buffer 契约（有 light + hi_z + velocity，但少一条 G-buffer 通道）。
	{
		RgGraphDesc desc = deferredRenderGraphDesc();
		applySsgiPrerequisites(desc);
		std::erase_if(desc.attachments, [](const RgAttachmentDesc& a) {
			return a.name == kGBufferNormalName;
		});
		REQUIRE(attachmentNamed(desc, kHiZName) != nullptr);
		REQUIRE(attachmentNamed(desc, kVelocityName) != nullptr);
		REQUIRE(attachmentNamed(desc, kGBufferNormalName) == nullptr);
		const RgFeaturePlan p = planSsgi(desc, RgPlanInput{});
		CHECK(p.refusal.code == RgRefusalCode::missingRole);
		CHECK(p.refusal.feature == "gi.ssgi");
		CHECK(p.refusal.anchor == "gbuffer");
		CHECK(p.ops.empty());
	}
}

TEST_CASE("gi 槽互斥：gi_producer=ssgi 启 gi.ssgi + hi_z、不启 gi.realtime/gi.baked；auto 保持原行为") {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgCapability capability = allCapabilities();

	// 默认（gi_producer = "auto"、rtgi.realtime = false）→ gi.baked；不启 gi.ssgi、hi_z 不因 GI 被拉起。
	// 注：默认 di 槽选 `di.raster`（阶段 1 批 1B-1「Tiled 剔除」也依赖 hi_z、会按需拉起它）⟹
	// 要证「GI 自己不会拉 hi_z」，这里把 di 槽显式选成 `di.restir` 隔离开。
	{
		RuntimeConfig runtime = baseRuntime();
		runtime.diProducer = "restir";
		CHECK(runtime.giProducer == "auto");
		const RgGraphState state = builtinIntent(runtime, ShadowConfig{});
		const auto choice = std::ranges::find_if(state.intent,
			[](const RgIntentSlotState& s) { return s.slot == "gi"; });
		REQUIRE(choice != state.intent.end());
		CHECK(choice->choice == "baked");
		const RgResolutionReport report = resolve(state, catalog, capability);
		const auto* resolution = report.find("gi");
		REQUIRE(resolution != nullptr);
		CHECK(resolution->status == RgResolutionStatus::resolved);
		CHECK(resolution->implementation == "gi.baked");
		CHECK(containsId(report.activeFeatures, "gi.baked"));
		CHECK_FALSE(containsId(report.activeFeatures, "gi.ssgi"));
		CHECK_FALSE(containsId(report.activeFeatures, "gi.realtime"));
		CHECK_FALSE(containsId(report.activeFeatures, "hi_z"));
	}

	// auto + rtgi.realtime = true → gi.realtime（既有行为不变）。
	{
		RuntimeConfig runtime = baseRuntime();
		runtime.rtgiRealtime = true;
		const RgGraphState state = builtinIntent(runtime, ShadowConfig{});
		const auto choice = std::ranges::find_if(state.intent,
			[](const RgIntentSlotState& s) { return s.slot == "gi"; });
		REQUIRE(choice != state.intent.end());
		CHECK(choice->choice == "realtime");
		const RgResolutionReport report = resolve(state, catalog, capability);
		const auto* resolution = report.find("gi");
		REQUIRE(resolution != nullptr);
		CHECK(resolution->implementation == "gi.realtime");
		CHECK(containsId(report.activeFeatures, "gi.realtime"));
		CHECK_FALSE(containsId(report.activeFeatures, "gi.ssgi"));
	}

	// gi_producer = "ssgi"（hiZ 显式 false）→ 意图 ssgi → gi.ssgi 生效、hi_z 自动启用、
	// gi.realtime / gi.baked 不生效；compileFeatures 拓扑序 hi_z 先于 gi.ssgi 且产物含两段 SSGI pass。
	{
		RuntimeConfig runtime = baseRuntime();
		runtime.giProducer = "ssgi";
		runtime.hiZ = false;
		runtime.rtgiRealtime = false;
		const RgGraphState state = builtinIntent(runtime, ShadowConfig{});
		const auto choice = std::ranges::find_if(state.intent,
			[](const RgIntentSlotState& s) { return s.slot == "gi"; });
		REQUIRE(choice != state.intent.end());
		CHECK(choice->choice == "ssgi");
		const auto hiZ = std::ranges::find_if(state.orthogonal,
			[](const RgFeatureState& f) { return f.id == "hi_z"; });
		REQUIRE(hiZ != state.orthogonal.end());
		CHECK(hiZ->enabled);

		const RgResolutionReport report = resolve(state, catalog, capability);
		const auto* resolution = report.find("gi");
		REQUIRE(resolution != nullptr);
		CHECK(resolution->status == RgResolutionStatus::resolved);
		CHECK(resolution->implementation == "gi.ssgi");
		CHECK(containsId(report.activeFeatures, "gi.ssgi"));
		CHECK(containsId(report.activeFeatures, "hi_z"));
		CHECK(containsId(report.activeFeatures, "velocity"));
		CHECK_FALSE(containsId(report.activeFeatures, "gi.realtime"));
		CHECK_FALSE(containsId(report.activeFeatures, "gi.baked"));

		const RgGraphDesc base = deferredRenderGraphDesc();
		const RgFeatureCompileResult compiled = compileFeatures(base, catalog, state, capability);
		REQUIRE_MESSAGE(!compiled.refusal.refused(), compiled.refusal.message);
		const auto hiZAt = std::ranges::find(compiled.applied, "hi_z");
		const auto velocityAt = std::ranges::find(compiled.applied, "velocity");
		const auto ssgiAt = std::ranges::find(compiled.applied, "gi.ssgi");
		REQUIRE(hiZAt != compiled.applied.end());
		REQUIRE(velocityAt != compiled.applied.end());
		REQUIRE(ssgiAt != compiled.applied.end());
		CHECK(hiZAt < ssgiAt);
		CHECK(velocityAt < ssgiAt);
		CHECK(std::ranges::find(compiled.applied, "gi.realtime") == compiled.applied.end());
		CHECK(passIndex(compiled.desc, kSsgiTracePassName) < compiled.desc.passes.size());
		CHECK(passIndex(compiled.desc, kSsgiTemporalPassName) < compiled.desc.passes.size());
		CHECK(passIndex(compiled.desc, kSsgiSpatialPassName) < compiled.desc.passes.size());
		CHECK(passIndex(compiled.desc, kSsgiApplyPassName) < compiled.desc.passes.size());
		CHECK(attachmentNamed(compiled.desc, kSsgiRawName) != nullptr);
		CHECK(attachmentNamed(compiled.desc, kSsgiFilteredName) != nullptr);
		const auto compiledGraph = compileRenderGraph(compiled.desc);
		REQUIRE_MESSAGE(compiledGraph.has_value(), "gi_producer=ssgi 落图后整图编译失败");
	}
}

TEST_CASE("runtime_config：gi_producer 解析 auto/baked/realtime/ssgi / 缺键默认 / 非法值报错") {
	{
		TempLua f("ssgi", "return { gi_producer = \"ssgi\" }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->giProducer == "ssgi");
	}
	{
		TempLua f("baked", "return { gi_producer = \"baked\" }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->giProducer == "baked");
	}
	{
		TempLua f("realtime", "return { gi_producer = \"realtime\" }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->giProducer == "realtime");
	}
	{
		TempLua f("auto", "return { gi_producer = \"auto\" }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->giProducer == "auto");
	}
	{
		TempLua f("default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->giProducer == "auto");
	}
	{
		TempLua f("bad", "return { gi_producer = \"gtao\" }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("gi_producer") != std::string::npos);
		CHECK(r.error().message.find("gtao") != std::string::npos);
	}
}

}  // namespace Knodax
