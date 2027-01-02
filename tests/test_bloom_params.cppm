module;
/**
 * test_bloom_params —— HDR bloom（G1）的纯 CPU 判据：调参解析 + plan 落图 + 后处理同链。
 *
 * 被测两半：
 *  ① `readBloomBlock`（runtime_config_impl）：runtime.lua 的 `bloom` 嵌套块 → BloomTuning；
 *     默认值唯一真相源 = BloomTuning 成员初始化器。
 *  ② `planBloom`（render_graph_feature_compiler:plans_bloom）：append 四张附件 + tonemap 前
 *     按序插四段 compute + redirect。链序由目录 `bloom.after` 承担；本文件按链序应用各 plan
 *     后核对图事实（bloom 读链头、water 读它之前的链头、tonemap 读 bloom_out）。
 *
 * 变异红线（哪条让我红）：
 *  - BloomTuning 任一默认值被改 → ①「出厂默认」红（断言字面量，不写 BloomTuning{} 对照自己）；
 *  - readBloomBlock 漏读/键名接错 → ①「逐键命中」红（探针值互不相同且都 ≠ 默认）；
 *  - 配置层给 knee/intensity 加 clamp/拒绝 → ①「消融档」红（0 是合法关档）；
 *  - plan 漏发附件/pass、四段次序错、sizeFrom 指错、storageImage 漏标、tonemap redirect 漏发 →
 *    ② 的图事实 CHECK 红；
 *  - bloom 硬写 scene_hdr（不读链头）→ 「bloom 读 water_out / taa_out」两条红；
 *  - 删掉缺 tonemap / 色输入的形状拒绝 → 对应拒绝码用例红。
 */
#include <doctest/doctest.h>
#include <string>
#include <string_view>
#include <vector>  // std::erase_if(vector)（GMF 例外：模块环境下不靠传递 include）
export module test_bloom_params;

import kdxstd;
import file_io;
import runtime_config;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;
import pass_vocabulary;

namespace Knodax {
namespace {

/** 临时 lua 配置（构造写盘、析构删除）。tag 全局唯一 = 文件名互不踩踏。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("kdx_bloom_" + std::string(tag) + ".lua")) {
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

/** 在 desc 里找附件（找不到 = nullptr）。 */
const RgAttachmentDesc* findAttachment(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& attachment : desc.attachments)
		if (attachment.name == name)
			return &attachment;
	return nullptr;
}

/** 在 desc 里找 pass（找不到 = nullptr）。 */
const RgPassDesc* findPass(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& pass : desc.passes)
		if (pass.name == name)
			return &pass;
	return nullptr;
}

/** 某 pass 的下标（不在图里 = npos）。 */
size_t passIndex(const RgGraphDesc& desc, std::string_view name) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].name == name)
			return i;
	return std::string_view::npos;
}

/** 某 pass 有没有读某附件的 sampleRead 边。 */
bool hasSampleRead(const RgPassDesc& pass, std::string_view attachment) {
	for (const auto& input : pass.inputs)
		if (input.attachment == attachment && input.usage == RgUsage::sampleRead)
			return true;
	return false;
}

/** 某 pass 有没有写某附件的 storageImageWrite 边。 */
bool hasStorageWrite(const RgPassDesc& pass, std::string_view attachment) {
	for (const auto& output : pass.outputs)
		if (output.attachment == attachment && output.usage == RgUsage::storageImageWrite)
			return true;
	return false;
}

/** 把某特性的 C++ plan 落到图上（测试夹具；plan 函数来自生产静态表）。 */
void adoptCppPlan(RgGraphDesc& desc, const RgPlanInput& input, std::string_view feature) {
	const RgFeaturePlanFn fn = featurePlanFunction(feature);
	REQUIRE_MESSAGE(static_cast<bool>(fn), "静态表里没有 plan：" << feature);
	const RgRefusal applied = applyFeaturePlan(desc, fn(desc, input));
	REQUIRE_MESSAGE(!applied.refused(), applied.message);
}

}  // namespace

TEST_CASE("bloom 调参：BloomTuning 默认值 = 出厂档（成员初始化器是唯一真相源）") {
	// 变异红线：任一默认被改 → 本用例红（断言字面量，不拿 BloomTuning{} 和自己比）。
	const BloomTuning def{};
	CHECK_FALSE(def.enabled);  // 创建期门默认关 = 图里没有 bloom pass（结构性旁路）
	CHECK(def.threshold == 1.0f);
	CHECK(def.knee == 0.5f);
	CHECK(def.intensity == 0.25f);
	CHECK(def.radiusPx == 12.0f);
	// RuntimeConfig 真的带上了它（不是只声明一个孤立类型）。
	const RuntimeConfig runtime{};
	CHECK_FALSE(runtime.bloom.enabled);
}

TEST_CASE("runtime_config：bloom 块——缺块回落默认、逐键命中、消融档可写出、无扁平键双读") {
	// 判据来源 = 实读 runtime_config_impl::readBloomBlock / readFloatKey。
	//
	// 变异红线声明：
	//   ① readBloomBlock 漏读某枚键 → 该键的"显式命中"红（探针值 ≠ 默认）。
	//   ② 键名打错 → 回落默认，探针值读不到，红。
	//   ③ 配置层给 knee / intensity / threshold 加 clamp/拒绝 → 消融档用例红（0 是合法档）。
	//   ④ 出厂默认值被改 → 「缺块回落」红。
	{  // 缺块 = 出厂默认（enabled=false = 图里没有 bloom pass）
		TempLua f("default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK_FALSE(r->bloom.enabled);
		CHECK(r->bloom.threshold == 1.0f);
		CHECK(r->bloom.knee == 0.5f);
		CHECK(r->bloom.intensity == 0.25f);
		CHECK(r->bloom.radiusPx == 12.0f);
	}
	{  // 五枚键逐个命中（探针值互不相同、且都不等于默认值）
		TempLua f("full", R"lua(return { bloom = {
			enabled = true, threshold = 2.5, knee = 0.25, intensity = 0.75, radius_px = 20.0,
		} })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->bloom.enabled);
		CHECK(r->bloom.threshold == 2.5f);
		CHECK(r->bloom.knee == 0.25f);
		CHECK(r->bloom.intensity == 0.75f);
		CHECK(r->bloom.radiusPx == 20.0f);
	}
	{  // 只写两枚 = 其余保默认（块内逐键可选）
		TempLua f("half", "return { bloom = { enabled = true, intensity = 0.5 } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->bloom.enabled);
		CHECK(r->bloom.intensity == 0.5f);
		CHECK(r->bloom.threshold == 1.0f);
		CHECK(r->bloom.radiusPx == 12.0f);
	}
	{  // 🔴 消融档必须写得出来：knee=0（硬阈值）/ intensity=0（精确旁路）/ threshold=0（全过）
		TempLua f("ablate", R"lua(return { bloom = {
			enabled = true, threshold = 0.0, knee = 0.0, intensity = 0.0,
		} })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->bloom.threshold == 0.0f);
		CHECK(r->bloom.knee == 0.0f);
		CHECK(r->bloom.intensity == 0.0f);
		CHECK(r->bloom.radiusPx == 12.0f);  // 消融只关这三枚，其余保默认
	}
	{  // 没有扁平键双读：顶层 bloom_threshold 必须什么都不发生
		TempLua f("flat", "return { bloom_threshold = 9.0, bloom_enabled = true }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->bloom.threshold == 1.0f);
		CHECK_FALSE(r->bloom.enabled);
	}
	{  // 键轨迹：五枚键无条件记录（覆盖率护栏输入），与键表同名
		TempLua f("trace", "return {}\n");
		RuntimeKeyTrace trace;
		auto r = loadRuntimeConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		const auto known = runtimeConfigKnownKeys();
		for (const char* key : {"bloom.enabled", "bloom.threshold", "bloom.knee",
			"bloom.intensity", "bloom.radius_px"}) {
			CHECK(std::ranges::find(trace.read, std::string_view{key}) != trace.read.end());
			CHECK(std::ranges::find(known, std::string_view{key}) != known.end());
		}
	}
}

TEST_CASE("bloom：planBloom 落图（四附件 + 四段 compute 按序 + tonemap redirect）") {
	const RgGraphDesc base = deferredRenderGraphDesc();
	const RgPlanInput input{};
	const RgFeaturePlan plan = planBloom(base, input);
	CHECK_FALSE(plan.refusal.refused());

	RgGraphDesc desc = base;
	const RgRefusal applied = applyFeaturePlan(desc, plan);
	REQUIRE_MESSAGE(!applied.refused(), applied.message);

	// 四张附件：全部 offscreen、rgba16_sfloat、storageImage；前三张 1/4，bloom_out 全分辨率。
	const std::array<std::pair<std::string_view, float>, 4> want{{
		{kBloomPrefilteredName, kBloomScale}, {kBloomBlurHName, kBloomScale},
		{kBloomBlurVName, kBloomScale}, {kBloomOutName, 0.0f}}};
	for (const auto& [name, scale] : want) {
		INFO(name);
		const auto* att = findAttachment(desc, name);
		REQUIRE(att != nullptr);
		CHECK(att->kind == RgAttachmentKind::offscreen);
		CHECK(att->format == std::string{kBloomFormat});
		CHECK(att->storageImage);
		CHECK(att->extentScale == scale);
	}

	// 四段 pass：compute、state = 名词表、workgroup 8×8×1、sizeFrom = 自己的输出、
	// 输出 storageImageWrite；插在 tonemap 之前且按链序。
	const std::array<std::pair<std::string_view, std::string_view>, 4> chain{{
		{kBloomPrefilterState, kBloomPrefilteredName},
		{kBloomBlurHState, kBloomBlurHName},
		{kBloomBlurVState, kBloomBlurVName},
		{kBloomApplyState, kBloomOutName}}};
	size_t prev = 0;
	for (size_t i = 0; i < chain.size(); ++i) {
		const auto& [state, output] = chain[i];
		INFO(state);
		const auto* pass = findPass(desc, state);
		REQUIRE(pass != nullptr);
		CHECK(pass->kind == RgPassKind::compute);
		CHECK(pass->state == std::string{state});
		CHECK(isComputePassState(state));
		CHECK(pass->compute.dispatch == RgComputeDispatch::imageExtent);
		CHECK(pass->compute.sizeFrom == std::string{output});
		CHECK(pass->compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});
		CHECK(hasStorageWrite(*pass, output));
		const size_t at = passIndex(desc, state);
		CHECK(at > prev);  // 链序：prefilter < blur_h < blur_v < apply
		prev = at;
	}
	CHECK(prev < passIndex(desc, "tonemap"));

	// 段间读写边：每段读上一段的输出（prefilter 读旧链头）。
	const auto* prefilter = findPass(desc, kBloomPrefilterState);
	const auto* blurH = findPass(desc, kBloomBlurHState);
	const auto* blurV = findPass(desc, kBloomBlurVState);
	const auto* apply = findPass(desc, kBloomApplyState);
	REQUIRE(prefilter != nullptr);
	REQUIRE(blurH != nullptr);
	REQUIRE(blurV != nullptr);
	REQUIRE(apply != nullptr);
	CHECK(hasSampleRead(*prefilter, kSceneHdrName));  // 无后处理时链头 = scene_hdr
	CHECK(hasSampleRead(*blurH, kBloomPrefilteredName));
	CHECK(hasSampleRead(*blurV, kBloomBlurHName));
	CHECK(hasSampleRead(*apply, kSceneHdrName));      // apply 也读成片（相加的基色）
	CHECK(hasSampleRead(*apply, kBloomBlurVName));

	// tonemap 的色输入 redirect 到 bloom_out（替换，不是追加）。
	const auto* tonemap = findPass(desc, "tonemap");
	REQUIRE(tonemap != nullptr);
	CHECK(hasSampleRead(*tonemap, kBloomOutName));
	CHECK_FALSE(hasSampleRead(*tonemap, kSceneHdrName));

	// 图本身能编译（四段 storageImageWrite / sampleRead 组合合法）。
	CHECK(compileRenderGraph(desc).has_value());
}

TEST_CASE("bloom：planBloom 幂等（第二次 = 空 ops）") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	const RgPlanInput input{};
	const RgRefusal first = applyFeaturePlan(desc, planBloom(desc, input));
	REQUIRE_MESSAGE(!first.refused(), first.message);
	const RgFeaturePlan again = planBloom(desc, input);
	CHECK_FALSE(again.refusal.refused());
	CHECK(again.ops.empty());
}

TEST_CASE("bloom：featurePlanFunction(\"bloom\") 走静态表") {
	const RgFeaturePlanFn fn = featurePlanFunction("bloom");
	REQUIRE(static_cast<bool>(fn));
	CHECK_FALSE(fn(deferredRenderGraphDesc(), RgPlanInput{}).refusal.refused());
}

TEST_CASE("bloom：缺 tonemap / 色输入仍是结构化拒绝") {
	const RgGraphDesc base = deferredRenderGraphDesc();
	const RgPlanInput input{};
	{  // 缺 tonemap = missingAnchor
		RgGraphDesc desc = base;
		std::erase_if(desc.passes, [](const RgPassDesc& p) { return p.name == "tonemap"; });
		const RgFeaturePlan plan = planBloom(desc, input);
		CHECK(plan.refusal.code == RgRefusalCode::missingAnchor);
		CHECK(plan.ops.empty());
	}
	{  // tonemap 没有 sampleRead 色输入 = missingRole
		RgGraphDesc desc = base;
		for (RgPassDesc& pass : desc.passes) {
			if (pass.name != "tonemap")
				continue;
			std::erase_if(pass.inputs, [](const RgPassAttachment& in) {
				return in.usage == RgUsage::sampleRead;
			});
		}
		const RgFeaturePlan plan = planBloom(desc, input);
		CHECK(plan.refusal.code == RgRefusalCode::missingRole);
		CHECK(plan.ops.empty());
	}
}

TEST_CASE("bloom + water：tonemap 读 bloom_out，bloom 读 water_out，water 仍读链头") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	const std::vector<std::string> features{"water", "bloom"};
	const RgPlanInput input{.activeFeatures = features};
	// 次序 = 目录拓扑序（water 先于 bloom）。water 的生产 owner 是 Lua provider（静态表里没有
	// 它），本测试直接用 C++ oracle `planWater`（与 test_water_params 同形）。
	const RgRefusal waterApplied = applyFeaturePlan(desc, planWater(desc, input));
	REQUIRE_MESSAGE(!waterApplied.refused(), waterApplied.message);
	adoptCppPlan(desc, input, "bloom");

	const auto* water = findPass(desc, "water");
	const auto* prefilter = findPass(desc, kBloomPrefilterState);
	const auto* apply = findPass(desc, kBloomApplyState);
	const auto* tonemap = findPass(desc, "tonemap");
	REQUIRE(water != nullptr);
	REQUIRE(prefilter != nullptr);
	REQUIRE(apply != nullptr);
	REQUIRE(tonemap != nullptr);
	// water 读它覆盖前的链头（无 TAA/SSR/AO 时 = scene_hdr），bloom 读 water 的输出。
	CHECK(hasSampleRead(*water, kSceneHdrName));
	CHECK(hasSampleRead(*prefilter, kWaterOutName));
	CHECK(hasSampleRead(*apply, kWaterOutName));
	// tonemap 读 bloom_out（最后一段），water_out 不再是 tonemap 的输入。
	CHECK(hasSampleRead(*tonemap, kBloomOutName));
	CHECK_FALSE(hasSampleRead(*tonemap, kWaterOutName));
	// 链序：water → prefilter → blur_v → apply。
	const std::array<size_t, 4> chainOrder{passIndex(desc, "water"),
		passIndex(desc, kBloomPrefilterState), passIndex(desc, kBloomBlurVState),
		passIndex(desc, kBloomApplyState)};
	for (size_t i = 1; i < chainOrder.size(); ++i)
		CHECK(chainOrder[i - 1] < chainOrder[i]);
	CHECK(compileRenderGraph(desc).has_value());
}

TEST_CASE("bloom + TAA / SSR：bloom 读它们之后的链头，不硬写 scene_hdr") {
	struct Row {
		const char* feature;     ///< 同开的特性 id（进 activeFeatures）
		const char* planId;      ///< 要落图的 C++ plan
		std::string_view expectedInput;  ///< bloom 第一段应读的链头附件
	};
	const Row rows[] = {
		{"aa.taa", "aa.taa", kTaaOutName},
		{"ssr", "ssr", kSsrAppliedName},
	};
	for (const Row& row : rows) {
		INFO("bloom + " << row.feature);
		RgGraphDesc desc = deferredRenderGraphDesc();
		const std::vector<std::string> features{"bloom", row.feature};
		const RgPlanInput input{.activeFeatures = features};
		adoptCppPlan(desc, input, row.planId);
		adoptCppPlan(desc, input, "bloom");
		const auto* prefilter = findPass(desc, kBloomPrefilterState);
		const auto* apply = findPass(desc, kBloomApplyState);
		REQUIRE(prefilter != nullptr);
		REQUIRE(apply != nullptr);
		CHECK(hasSampleRead(*prefilter, row.expectedInput));
		CHECK(hasSampleRead(*apply, row.expectedInput));
		CHECK_FALSE(hasSampleRead(*prefilter, kSceneHdrName));
		CHECK(compileRenderGraph(desc).has_value());
	}
}

TEST_CASE("bloom：默认关时图里没有 bloom pass/附件（结构性旁路）") {
	// 出厂 base 图：bloom 特性默认不进生效集 ⟹ planBloom 不被调 ⟹ 四张附件/四条 pass 都不存在。
	// 这是「出厂日景截图与红线锚逐位不变」的结构性一半（另一半 = 门关不建节点体）。
	const RgGraphDesc base = deferredRenderGraphDesc();
	for (const std::string_view name : {kBloomPrefilteredName, kBloomBlurHName, kBloomBlurVName,
		kBloomOutName})
		CHECK(findAttachment(base, name) == nullptr);
	for (const std::string_view state : {kBloomPrefilterState, kBloomBlurHState, kBloomBlurVState,
		kBloomApplyState})
		CHECK(findPass(base, state) == nullptr);
	CHECK(findPass(base, "tonemap") != nullptr);
}

}  // namespace Knodax
