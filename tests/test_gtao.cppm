module;
/**
 * test_gtao —— GTAO 接入 `ao` 单生产者槽（docs/ssgi_gtao_plan.md §7 步骤 2，批 2A）的
 * 纯 CPU 判据：纯数学层闭式真值 + `planGtao` 图形状 + `ao` 槽互斥解析 + `ao_producer` 配置。
 *
 * ## 被测面
 *   ① `gtaoIntegrateArc` 闭式真值（平坦 = 1、全遮蔽 = 0、90° 半遮蔽 = 0.5、倾斜法线 = cos(n)、
 *      左右对称、随遮蔽角单调递减）；
 *   ② `gtaoFalloff` 边界（0→1、>=radius→0、单调递减）与 `gtaoSliceDirection` 单位长度；
 *   ③ `planGtao` 形状（先 `planHiZ` 再 `planGtao`：gtao_raw 半分辨率 storage 附件、pass 顺序
 *      geometry → hi_z → gtao_trace → gtao_upsample → light、ao 附件不变、可编译）、幂等、
 *      缺 hi_z / 缺 ao 锚点 / 缺 gbuffer_normal 的结构化拒绝；
 *   ④ `ao` 槽互斥（ao_producer=gtao 拉起 ao.gtao + hi_z、不启 ao.rtao；默认 ray 仍 ao.rtao）；
 *   ⑤ `RuntimeConfig` 解析 ao_producer = "gtao" / "ray" / 非法值报错。
 *
 * ## 期望值出处（不抄被测码）
 *   - 闭式积分真值 = 论文公式在特值点的解析结果（平坦/全遮蔽/半遮蔽/cos(n)）；
 *   - pass 顺序 = 内建 deferred 图基线（geometry, ao, light, transparent, tonemap）经两条 plan
 *     后的拓扑推导；
 *   - 配置解析 = configs/runtime.lua 的键语义。
 *
 * ## 🔴 变异红线声明（哪个变异让我红）
 *   1. `gtaoIntegrateArc` 系数错（0.25 丢了 / 2*h-n 写成 h-n）→ 平坦=1 / 半遮蔽=0.5 /
 *      倾斜=cos(n) 三条阳性锚点红。
 *   2. `gtaoFalloff` 去掉 `dist>=radius→0` 分支或改成线性 → 边界/中间值（0.5→0.75）红。
 *   3. `planGtao` 漏发 gtao_raw / extentScale 不是 0.5 / storageImage 没置 → 附件断言红；
 *      漏发 gtao_trace 或插错锚点（不锚 ao pass）→ pass 顺序断言红；漏 replacePassIdentity →
 *      state=ao 仍在 / gtao_upsample 不在的断言红；漏追加 gtao_raw 或 gbuffer_normal 输入 →
 *      输入断言红。
 *   4. 幂等判据删掉 → 二次 plan 返回非空 ops 红；缺锚点/缺附件判据删掉 → 拒绝用例红。
 *   5. catalog 的 ao 意图槽挪掉 gtao 档 / alternatives 漏 ao.gtao / builtinIntent 不按
 *      aoProducer 映射或不拉起 hi_z → 互斥解析用例红。
 *   6. RuntimeConfig 把非法值静默回落 ray → 非法值报错用例红；getter/键名接错 → 解析值红。
 *   7. 双源锚：改任一函数签名/闭式表达式（shader 或 gtao_math）→ 双源锚用例红；
 *      math_ops.json 的 GTAO 条目丢 nonDiff/adjointEntry 空/mirror 字段或误登
 *      gtaoSliceDirection → 生成物结构断言红（不替代 checker 的文本对账）。
 */
#include <doctest/doctest.h>
#include <initializer_list>
#include <string>
#include <string_view>

export module test_gtao;

import kdxstd;
import file_io;
import gtao_math;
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
	: path_(std::filesystem::temp_directory_path() / ("kdx_gtao_" + std::string(tag) + ".lua")) {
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

/** 全部能力可用（本文件只验图形态，不测能力门；ao.gtao 本身无能力门）。 */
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

/** 读仓库相对路径文本（机制同 test_math_view_catalog::readFile）。 */
bool readRepoFile(const std::string& rel, std::string& out) {
	const std::filesystem::path root
		= std::filesystem::path(KDX_SHADER_SRC_DIR).parent_path().parent_path();
	if (auto text = file_io::readText(root / rel)) {
		out = std::move(*text);
		return true;
	}
	return false;
}

/** math_ops.json 里某个 op 对象的文本片段（从 `"name": "<name>"` 到下一个 name 前）。 */
std::string mathOpEntrySlice(const std::string& json, const std::string& name) {
	const std::string needle = "\"name\": \"" + name + "\"";
	const size_t at = json.find(needle);
	if (at == std::string::npos)
		return {};
	const size_t next = json.find("\"name\": \"", at + needle.size());
	return json.substr(at, next == std::string::npos ? std::string::npos : next - at);
}

}  // namespace

TEST_CASE("gtao: gtaoIntegrateArc 闭式真值阳性锚点（平坦=1 / 全遮蔽=0 / 半遮蔽=0.5）") {
	constexpr float halfPi = 1.57079632679489661923f;
	// 平坦面：法线正对视角（n=0）、无遮挡地平线（h1=-π/2, h2=+π/2）⟹ 可见度积分 = 1。
	CHECK(gtaoIntegrateArc(-halfPi, halfPi, 0.0f) == doctest::Approx(1.0f).epsilon(1e-5));
	// 全遮蔽：地平线收到 0（n=0,h1=h2=0）⟹ 0。
	CHECK(std::abs(gtaoIntegrateArc(0.0f, 0.0f, 0.0f)) < 1e-6f);
	// 90° 半遮蔽（n=0,h1=0,h2=π/2）⟹ 0.5。
	CHECK(gtaoIntegrateArc(0.0f, halfPi, 0.0f) == doctest::Approx(0.5f).epsilon(1e-5));
	// 倾斜法线的平坦面（全地平线）：闭式化简 = cos(n)。
	for (float n : {-0.7f, -0.2f, 0.3f, 0.9f}) {
		INFO("n=" << n);
		CHECK(gtaoIntegrateArc(-halfPi, halfPi, n)
			== doctest::Approx(std::cos(n)).epsilon(1e-4));
	}
	// 左右对称（n=0 时交换两侧遮蔽角大小，积分不变）。
	const float a = gtaoIntegrateArc(-0.4f, 1.2f, 0.0f);
	const float b = gtaoIntegrateArc(-1.2f, 0.4f, 0.0f);
	CHECK(a == doctest::Approx(b).epsilon(1e-6));
	CHECK(a > 0.0f);
	// 随遮蔽角单调递减：两侧地平线从 ±π/2 收到 0，积分必须严格递减到 0。
	// （单侧收到 0 时积分为 0.5 = 90° 半遮蔽，不是 0；两侧同时收到 0 才是全遮蔽。）
	float prev = gtaoIntegrateArc(-halfPi, halfPi, 0.0f);
	for (int i = 1; i <= 6; ++i) {
		const float h = halfPi * (1.0f - static_cast<float>(i) / 6.0f);
		const float cur = gtaoIntegrateArc(-h, h, 0.0f);
		INFO("h=" << h);
		CHECK(cur < prev);
		prev = cur;
	}
	CHECK(std::abs(prev) < 1e-5f);
}

TEST_CASE("gtao: gtaoFalloff 边界（0→1、>=radius→0、单调递减）与切片方向单位长度") {
	CHECK(gtaoFalloff(0.0f, 1.0f) == 1.0f);
	CHECK(gtaoFalloff(-0.5f, 1.0f) == 1.0f);
	CHECK(gtaoFalloff(1.0f, 1.0f) == 0.0f);
	CHECK(gtaoFalloff(2.0f, 1.0f) == 0.0f);
	// 平方衰减中点 = 1 - 0.5^2 = 0.75。
	CHECK(gtaoFalloff(0.5f, 1.0f) == doctest::Approx(0.75f));
	// radius <= 0：dist>0 一律 0（不除零），dist==0 仍 1。
	CHECK(gtaoFalloff(0.0f, 0.0f) == 1.0f);
	CHECK(gtaoFalloff(1.0f, 0.0f) == 0.0f);
	CHECK(gtaoFalloff(1.0f, -2.0f) == 0.0f);
	// 单调递减 + 落在 [0,1]。
	float prev = gtaoFalloff(0.0f, 2.0f);
	for (int i = 1; i <= 8; ++i) {
		const float d = 0.25f * static_cast<float>(i);
		const float cur = gtaoFalloff(d, 2.0f);
		INFO("dist=" << d);
		CHECK(cur <= prev);
		CHECK(cur >= 0.0f);
		CHECK(cur <= 1.0f);
		prev = cur;
	}

	// 切片方向：单位长度、等角分布、angleOffset 旋转、sliceCount=0 退化。
	for (uint32_t slice = 0; slice < 3; ++slice) {
		const auto d = gtaoSliceDirection(slice, 3u, 0.0f);
		INFO("slice=" << slice);
		CHECK(d[0] * d[0] + d[1] * d[1] == doctest::Approx(1.0f).epsilon(1e-5));
	}
	const auto first = gtaoSliceDirection(0u, 1u, 0.0f);
	// (0+0.5)/1 * π = π/2 → (0, 1)。
	CHECK(std::abs(first[0]) < 1e-6f);
	CHECK(first[1] == doctest::Approx(1.0f).epsilon(1e-5));
	const auto rotated = gtaoSliceDirection(0u, 1u, 1.5707963f);
	CHECK(rotated[0] == doctest::Approx(-1.0f).epsilon(1e-4));
	CHECK(std::abs(rotated[1]) < 1e-5f);
	const auto degenerate = gtaoSliceDirection(0u, 0u, 0.3f);
	CHECK(degenerate[0] == 1.0f);
	CHECK(degenerate[1] == 0.0f);
}

TEST_CASE("gtao: CPU↔shader 双源纯数学锚 + math_ops.json nonDiff 结构（语义侧锚，不替代 checker）") {
	std::string shaderSrc;
	std::string cpuSrc;
	REQUIRE_MESSAGE(readRepoFile("kdx/shaders/gtao_trace.comp.slang", shaderSrc),
		"读不到 gtao_trace.comp.slang");
	REQUIRE_MESSAGE(readRepoFile("kdx/base/render_math/gtao_math.cppm", cpuSrc),
		"读不到 gtao_math.cppm");
	// 双份同式：每条纯数学函数在 shader 与 CPU 镜像各恰好出现一次（signature 锚）。
	const auto onceIn = [](const std::string& text, const std::string& needle) {
		size_t count = 0;
		for (size_t pos = text.find(needle); pos != std::string::npos;
			pos = text.find(needle, pos + 1))
			++count;
		return count;
	};
	const std::string kArcSig = "float gtaoIntegrateArc(float h1, float h2, float n)";
	const std::string kFallSig = "float gtaoFalloff(float dist, float radius)";
	CHECK(onceIn(shaderSrc, kArcSig) == 1u);
	CHECK(onceIn(shaderSrc, kFallSig) == 1u);
	CHECK(onceIn(cpuSrc, kArcSig + " {") == 1u);
	CHECK(onceIn(cpuSrc, kFallSig + " {") == 1u);

	// 生成物结构：两条 nonDiff 双源 op，带成对 mirror 字段（CPU 镜像 kdx/base/render_math/gtao_math.cppm）；
	// CPU-only 的 gtaoSliceDirection 不登记。
	std::string json;
	REQUIRE_MESSAGE(readRepoFile("kdx/generated/math_ops.json", json),
		"读不到 kdx/generated/math_ops.json");
	for (const std::string& opName : {std::string{"gtaoIntegrateArc"}, std::string{"gtaoFalloff"}}) {
		const std::string slice = mathOpEntrySlice(json, opName);
		INFO("op=" << opName);
		REQUIRE_FALSE(slice.empty());
		CHECK(slice.find("\"passState\": \"gtao_trace\"") != std::string::npos);
		CHECK(slice.find("\"diff\": \"nonDiff\"") != std::string::npos);
		CHECK(slice.find("\"adjointEntry\": \"\"") != std::string::npos);
		CHECK(slice.find("\"mirrorModule\": \"kdx/base/render_math/gtao_math.cppm\"") != std::string::npos);
		CHECK(slice.find("\"differentiable\": false") != std::string::npos);
	}
	CHECK(mathOpEntrySlice(json, "gtaoSliceDirection").empty());
	// 双源锚在源码侧必须真有同式函数体（不只是签名）：镜像与 shader 两侧都含同一闭式表达式。
	CHECK(shaderSrc.find("-cos(2.0 * h1 - n) + cos(n)") != std::string::npos);
	CHECK(cpuSrc.find("-std::cos(2.0f * h1 - n) + std::cos(n)") != std::string::npos);
}

TEST_CASE("planGtao 形状：先 planHiZ 再 planGtao → gtao_raw 半分辨率附件 + 顺序 geometry→hi_z→gtao_trace→gtao_upsample→light") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	const RgAttachmentDesc aoBefore = *attachmentNamed(desc, kAoName);
	// 先落 hi_z（GTAO 的前置）：planGtao 锚 hi_z 附件存在。
	const RgFeaturePlan hiZPlan = planHiZ(desc, RgPlanInput{});
	REQUIRE_FALSE(hiZPlan.refusal.refused());
	REQUIRE_FALSE(applyFeaturePlan(desc, hiZPlan).refused());
	REQUIRE(attachmentNamed(desc, kHiZName) != nullptr);

	const RgFeaturePlan plan = planGtao(desc, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	REQUIRE(plan.ops.size() == 5u);
	REQUIRE_FALSE(applyFeaturePlan(desc, plan).refused());

	// ① gtao_raw：offscreen / r8_unorm / 半分辨率 / storageImage。
	const RgAttachmentDesc* raw = attachmentNamed(desc, kGtaoRawName);
	REQUIRE(raw != nullptr);
	CHECK(raw->kind == RgAttachmentKind::offscreen);
	CHECK(raw->format == std::string{kAoFormat});
	CHECK(raw->format == "r8_unorm");
	CHECK(raw->extentScale == doctest::Approx(kGtaoScale));
	CHECK(raw->extentScale == doctest::Approx(0.5f));
	CHECK(raw->storageImage);

	// ② pass 顺序：geometry → hi_z → gtao_trace → gtao_upsample → light。
	const size_t geometryAt = passIndex(desc, "geometry");
	const size_t hiZAt = passIndex(desc, kHiZPassName);
	const size_t traceAt = passIndex(desc, kGtaoTracePassName);
	const size_t upsampleAt = passIndex(desc, kGtaoUpsamplePassName);
	const size_t lightAt = passIndex(desc, "light");
	REQUIRE(geometryAt < desc.passes.size());
	REQUIRE(hiZAt < desc.passes.size());
	REQUIRE(traceAt < desc.passes.size());
	REQUIRE(upsampleAt < desc.passes.size());
	REQUIRE(lightAt < desc.passes.size());
	CHECK(geometryAt < hiZAt);
	CHECK(hiZAt < traceAt);
	CHECK(traceAt < upsampleAt);
	CHECK(upsampleAt < lightAt);
	CHECK(upsampleAt + 1u == lightAt);

	// ③ 出口附件仍是同一张 ao，形状逐字段不变；state=ao 的 pass 已不在，gtao_upsample 在。
	const RgAttachmentDesc* aoAfter = attachmentNamed(desc, kAoName);
	REQUIRE(aoAfter != nullptr);
	CHECK(aoAfter->name == aoBefore.name);
	CHECK(aoAfter->kind == aoBefore.kind);
	CHECK(aoAfter->format == aoBefore.format);
	CHECK(aoAfter->storageImage == aoBefore.storageImage);
	const bool anyAoState = std::ranges::any_of(desc.passes,
		[](const RgPassDesc& p) { return p.state == kAoState; });
	CHECK_FALSE(anyAoState);
	const RgPassDesc* upsample = passNamed(desc, kGtaoUpsamplePassName);
	REQUIRE(upsample != nullptr);
	CHECK(upsample->state == kGtaoUpsampleState);
	CHECK(upsample->kind == RgPassKind::drawLight);
	REQUIRE(upsample->outputs.size() == 1u);
	CHECK(upsample->outputs[0].attachment == std::string{kAoName});
	CHECK(upsample->outputs[0].usage == RgUsage::colorWrite);

	// ④ gtao_trace：compute / 8×8×1 / imageExtent(sizeFrom=gtao_raw) / 三条输入 / 写 gtao_raw。
	const RgPassDesc* trace = passNamed(desc, kGtaoTracePassName);
	REQUIRE(trace != nullptr);
	CHECK(trace->kind == RgPassKind::compute);
	CHECK(trace->state == kGtaoTraceState);
	CHECK(trace->compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});
	CHECK(trace->compute.dispatch == RgComputeDispatch::imageExtent);
	CHECK(trace->compute.sizeFrom == std::string{kGtaoRawName});
	CHECK(hasSampleRead(*trace, kDepthName));
	CHECK(hasSampleRead(*trace, kHiZName));
	CHECK(hasSampleRead(*trace, kGBufferNormalName));
	REQUIRE(trace->outputs.size() == 1u);
	CHECK(trace->outputs[0].attachment == std::string{kGtaoRawName});
	CHECK(trace->outputs[0].usage == RgUsage::storageImageWrite);
	CHECK(trace->outputs[0].loadOp == RgLoadOp::clear);
	CHECK(trace->outputs[0].storeOp == RgStoreOp::store);

	// ⑤ gtao_upsample 追加了 gtao_raw 与 gbuffer_normal 的 sampleRead（原有 depth 仍在）。
	CHECK(hasSampleRead(*upsample, kGtaoRawName));
	CHECK(hasSampleRead(*upsample, kGBufferNormalName));
	CHECK(hasSampleRead(*upsample, kDepthName));

	// ⑥ 整图编译通过（图产物自洽：gtao_raw 的 storage→sampled 布局链、hi_z 采样边都推得出来）。
	const auto compiled = compileRenderGraph(desc);
	REQUIRE_MESSAGE(compiled.has_value(), "GTAO 图编译失败");
}

TEST_CASE("planGtao 幂等：同一份 desc 二次调用返回空 ops 且不再改图") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	REQUIRE_FALSE(applyFeaturePlan(desc, planHiZ(desc, RgPlanInput{})).refused());
	REQUIRE_FALSE(applyFeaturePlan(desc, planGtao(desc, RgPlanInput{})).refused());
	const size_t passesBefore = desc.passes.size();
	const size_t attachmentsBefore = desc.attachments.size();
	const RgFeaturePlan second = planGtao(desc, RgPlanInput{});
	CHECK_FALSE(second.refusal.refused());
	CHECK(second.ops.empty());
	REQUIRE_FALSE(applyFeaturePlan(desc, second).refused());
	CHECK(desc.passes.size() == passesBefore);
	CHECK(desc.attachments.size() == attachmentsBefore);
}

TEST_CASE("planGtao 拒绝面：缺 ao 锚点 = missingAnchor；缺 hi_z / gbuffer_normal = missingRole") {
	// ① 缺 state=ao 的 pass。
	RgGraphDesc noAo;
	noAo.attachments.push_back(RgAttachmentDesc{.name = std::string{kHiZName},
		.kind = RgAttachmentKind::offscreen, .format = std::string{kHiZFormat}});
	noAo.attachments.push_back(RgAttachmentDesc{.name = std::string{kGBufferNormalName},
		.kind = RgAttachmentKind::offscreen, .format = "rg16_snorm"});
	const RgFeaturePlan noAoPlan = planGtao(noAo, RgPlanInput{});
	CHECK(noAoPlan.refusal.code == RgRefusalCode::missingAnchor);
	CHECK(noAoPlan.refusal.feature == "ao.gtao");
	CHECK(noAoPlan.refusal.anchor == kAoState);
	CHECK(noAoPlan.ops.empty());

	// ② 缺 hi_z（有 ao 与 gbuffer_normal，但没先落 hi_z）。
	RgGraphDesc noHiZ = deferredRenderGraphDesc();
	const RgFeaturePlan noHiZPlan = planGtao(noHiZ, RgPlanInput{});
	CHECK(noHiZPlan.refusal.code == RgRefusalCode::missingRole);
	CHECK(noHiZPlan.refusal.feature == "ao.gtao");
	CHECK(noHiZPlan.refusal.anchor == kHiZName);
	CHECK(noHiZPlan.ops.empty());

	// ③ 缺 gbuffer_normal（有 ao + hi_z，但没有法线通道）。
	RgGraphDesc noNormal = deferredRenderGraphDesc();
	noNormal.attachments.push_back(hiZAttachmentDesc());
	std::erase_if(noNormal.attachments, [](const RgAttachmentDesc& a) {
		return a.name == kGBufferNormalName;
	});
	REQUIRE(attachmentNamed(noNormal, kHiZName) != nullptr);
	REQUIRE(attachmentNamed(noNormal, kGBufferNormalName) == nullptr);
	const RgFeaturePlan noNormalPlan = planGtao(noNormal, RgPlanInput{});
	CHECK(noNormalPlan.refusal.code == RgRefusalCode::missingRole);
	CHECK(noNormalPlan.refusal.feature == "ao.gtao");
	CHECK(noNormalPlan.refusal.anchor == kGBufferNormalName);
	CHECK(noNormalPlan.ops.empty());
}

TEST_CASE("ao 槽互斥：ao_producer=gtao 拉起 ao.gtao + hi_z、不启 ao.rtao；默认 ray 仍 ao.rtao") {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgCapability capability = allCapabilities();

	// 默认（未经配置改）= ray → ao.rtao；hi_z 不因 AO 被拉起。
	// 注：默认 di 槽选 `di.raster`（阶段 1 批 1B-1「Tiled 剔除」也依赖 hi_z、会按需拉起它）⟹
	// 要证「AO 自己不会拉 hi_z」，这里把 di 槽显式选成 `di.restir` 隔离开。
	{
		RuntimeConfig runtime = baseRuntime();
		runtime.diProducer = "restir";
		CHECK(runtime.aoProducer == "ray");
		const RgGraphState state = builtinIntent(runtime, ShadowConfig{});
		const RgResolutionReport report = resolve(state, catalog, capability);
		const auto* resolution = report.find("ao");
		REQUIRE(resolution != nullptr);
		CHECK(resolution->status == RgResolutionStatus::resolved);
		CHECK(resolution->implementation == "ao.rtao");
		CHECK(containsId(report.activeFeatures, "ao.rtao"));
		CHECK_FALSE(containsId(report.activeFeatures, "ao.gtao"));
		CHECK_FALSE(containsId(report.activeFeatures, "hi_z"));
		const auto hiZ = std::ranges::find_if(state.orthogonal,
			[](const RgFeatureState& f) { return f.id == "hi_z"; });
		REQUIRE(hiZ != state.orthogonal.end());
		CHECK_FALSE(hiZ->enabled);
	}

	// ao_producer = gtao（hiZ 显式 false）→ 意图档 gtao → ao.gtao 生效、hi_z 自动启用、ao.rtao 不生效。
	{
		RuntimeConfig runtime = baseRuntime();
		runtime.aoProducer = "gtao";
		runtime.hiZ = false;
		const RgGraphState state = builtinIntent(runtime, ShadowConfig{});
		const auto choice = std::ranges::find_if(state.intent,
			[](const RgIntentSlotState& s) { return s.slot == "ao"; });
		REQUIRE(choice != state.intent.end());
		CHECK(choice->choice == "gtao");
		const auto hiZ = std::ranges::find_if(state.orthogonal,
			[](const RgFeatureState& f) { return f.id == "hi_z"; });
		REQUIRE(hiZ != state.orthogonal.end());
		CHECK(hiZ->enabled);

		const RgResolutionReport report = resolve(state, catalog, capability);
		const auto* resolution = report.find("ao");
		REQUIRE(resolution != nullptr);
		CHECK(resolution->status == RgResolutionStatus::resolved);
		CHECK(resolution->implementation == "ao.gtao");
		CHECK(containsId(report.activeFeatures, "ao.gtao"));
		CHECK(containsId(report.activeFeatures, "hi_z"));
		CHECK_FALSE(containsId(report.activeFeatures, "ao.rtao"));

		// compileFeatures 拓扑序：hi_z 先落、ao.gtao 后落；产物含 GTAO 两段 pass。
		const RgGraphDesc base = deferredRenderGraphDesc();
		const RgFeatureCompileResult compiled = compileFeatures(base, catalog, state, capability);
		REQUIRE_MESSAGE(!compiled.refusal.refused(), compiled.refusal.message);
		const auto hiZAt = std::ranges::find(compiled.applied, "hi_z");
		const auto gtaoAt = std::ranges::find(compiled.applied, "ao.gtao");
		REQUIRE(hiZAt != compiled.applied.end());
		REQUIRE(gtaoAt != compiled.applied.end());
		CHECK(hiZAt < gtaoAt);
		CHECK(passIndex(compiled.desc, kGtaoTracePassName) < compiled.desc.passes.size());
		CHECK(passIndex(compiled.desc, kGtaoUpsamplePassName) < compiled.desc.passes.size());
	}
}

TEST_CASE("runtime_config：ao_producer 解析 gtao / ray / 缺键默认 / 非法值报错") {
	{
		TempLua f("gtao", "return { ao_producer = \"gtao\" }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->aoProducer == "gtao");
	}
	{
		TempLua f("ray", "return { ao_producer = \"ray\" }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->aoProducer == "ray");
	}
	{
		TempLua f("default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->aoProducer == "ray");
	}
	{
		TempLua f("bad", "return { ao_producer = \"ssao\" }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("ao_producer") != std::string::npos);
		CHECK(r.error().message.find("ssao") != std::string::npos);
	}
}

}  // namespace Knodax
