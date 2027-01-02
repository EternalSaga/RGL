module;
#include <doctest/doctest.h>
#include <array>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

/**
 * test_graph_extensions —— 中性图扩展注册面（Stage 2，债-242）的纯值验收。
 *
 * ## 被测契约
 *  · 显式注册/固定注册序/重复 id 响亮失败/测试清空隔离；
 *  · 扩展回调真的被目录构造、意图种子、plan 脚本收集、命名能力位、plan 兜底消费；
 *  · 无全局构造自注册：未注册时目录/意图/能力里看不到扩展项。
 *
 * ## 变异红线
 *  M1 删目录 addImplementations 调用 → fake.feature 不在 builtinFeatureCatalog；
 *  M2 删 seedIntent 调用 → builtinIntent 后 backprop/feature 不出现；
 *  M3 删 capabilityAvailable/apply → hasExtension("fakeCap") 假；
 *  M4 重复注册不抛 → 用例红；清空不清 → 隔离断言红；
 *  M5 扩展 planFunction 被无条件接管其它 featureId 或焦点丢失 → fallback/null 断言红。
 */
export module test_graph_extensions;

import kdxstd;
import file_io;
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;
import lua_graph_plan;
import lua_roles_generated;
import runtime_config;
import shadow_config;

namespace Knodax {
namespace {

/** 扩展私有上下文：记录资源登记回调收到的尺寸（验证 context 透传）。 */
struct FakeContext {
	std::array<uint32_t, 2> output{};
	std::array<uint32_t, 2> render{};
};

FakeContext* fakeContextOf(const void* context) {
	return static_cast<FakeContext*>(const_cast<void*>(context));
}

void addFakeImplementations(RgFeatureCatalog& catalog, const void*) {
	catalog.implementations.push_back(RgImplementationDesc{.id = "fake.feature",
		.requiresExtensionCapabilities = {"fakeCap"}, .providesPasses = {"fake_pass"}});
}

void addFakeSchemas(RgFeatureCatalog& catalog, const void*) {
	catalog.nodeParams.push_back(RgNodeParamSchema{.node = "fake.feature", .slot = "",
		.params = {RgParamDesc{.name = "gain", .type = RgParamType::floating,
			.defaultValue = 1.5, .effect = RgParamEffect::hot}}});
}

void seedFakeIntent(RgGraphState& state, const void*) {
	state.backprop = true;
	state.orthogonal.push_back(RgFeatureState{.id = "fake.feature", .enabled = true});
}

std::vector<RgGraphExtensionPlanScript> fakePlanScripts(const void*,
	const RuntimeConfig& runtime) {
	if (runtime.aa != AaMode::fsr)
		return {};
	return {RgGraphExtensionPlanScript{.featureId = "fake.feature", .scriptFile = "fake_plan.lua"}};
}

void registerFakeResources(const void* context, std::array<uint32_t, 2> outputExtent,
	std::array<uint32_t, 2> renderExtent) {
	auto* ctx = fakeContextOf(context);
	ctx->output = outputExtent;
	ctx->render = renderExtent;
}

bool fakeCapabilityAvailable(const void* context) {
	return fakeContextOf(context) != nullptr;
}

RgFeaturePlanFn fakePlanFallback(std::string_view featureId, const void*) {
	if (featureId != "fake.feature")
		return {};
	return [](const RgGraphDesc&, const RgPlanInput&) {
		RgFeaturePlan plan;
		plan.refusal = RgRefusal{.code = RgRefusalCode::legacyNotPlanned,
			.feature = "fake.feature", .anchor = "plan", .message = "fake provider missing"};
		return plan;
	};
}

constexpr std::array<std::string_view, 1> kFakeExtensionNames{{"fake_name"}};
constexpr std::array<std::string_view, 1> kFakeExtensionStates{{"fake_state"}};
constexpr std::array<std::string_view, 1> kFakeExtensionFeatures{{"fake.feature"}};

RgGraphExtensionVocabulary fakeVocabulary(const void*) {
	return RgGraphExtensionVocabulary{
		.names = kFakeExtensionNames,
		.computePassStates = kFakeExtensionStates,
		.featureIds = kFakeExtensionFeatures,
	};
}

RgGraphExtensionDesc makeFakeExtension(std::shared_ptr<FakeContext> context) {
	std::shared_ptr<const void> erased = context;
	return RgGraphExtensionDesc{
		.id = "fake.ext",
		.context = std::move(erased),
		.addImplementations = &addFakeImplementations,
		.addNodeParamSchemas = &addFakeSchemas,
		.seedIntent = &seedFakeIntent,
		.planScripts = &fakePlanScripts,
		.registerResources = &registerFakeResources,
		.vocabulary = &fakeVocabulary,
		.capabilityKey = "fakeCap",
		.capabilityAvailable = &fakeCapabilityAvailable,
		.planFunction = &fakePlanFallback,
	};
}

/** 生命周期回调测试上下文：记录事件顺序、可按需在回调里抛异常。 */
struct LifecycleContext {
	std::string id;
	std::vector<std::string>* events = nullptr;
	bool throwOnRegister = false;
	bool throwOnUnregister = false;
};

void lifecycleOnRegister(const void* context) {
	const auto* ctx = static_cast<const LifecycleContext*>(context);
	if (ctx->events != nullptr)
		ctx->events->push_back("reg:" + ctx->id);
	if (ctx->throwOnRegister)
		throw std::runtime_error("lifecycle register failure");
}

void lifecycleOnUnregister(const void* context) {
	const auto* ctx = static_cast<const LifecycleContext*>(context);
	if (ctx->events != nullptr)
		ctx->events->push_back("unreg:" + ctx->id);
	if (ctx->throwOnUnregister)
		throw std::runtime_error("lifecycle unregister failure");
}

RgGraphExtensionDesc makeLifecycleExtension(std::shared_ptr<LifecycleContext> context) {
	std::shared_ptr<const void> erased = context;
	return RgGraphExtensionDesc{
		.id = context->id,
		.context = std::move(erased),
		.onRegister = &lifecycleOnRegister,
		.onUnregister = &lifecycleOnUnregister,
	};
}

/** 临时 Lua 档（测试扩展词表 prelude；析构删除）。 */
class TempLuaFile {
  public:
	TempLuaFile(std::string_view tag, std::string_view body)
		: path_(std::filesystem::temp_directory_path()
			/ ("kdx_graph_ext_" + std::string{tag} + ".lua")) {
		REQUIRE_MESSAGE(file_io::writeText(path_, body), "write temp lua failed");
	}
	TempLuaFile(const TempLuaFile&) = delete;
	TempLuaFile& operator=(const TempLuaFile&) = delete;
	~TempLuaFile() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/** 每个用例前清空注册表，析构再清一次，避免测试间污染。 */
struct ExtensionCleanup {
	ExtensionCleanup() { clearGraphExtensionsForTests(); }
	~ExtensionCleanup() { clearGraphExtensionsForTests(); }
};

}  // namespace

TEST_CASE("图扩展：显式注册驱动目录/意图/能力/plan 脚本/资源/兜底，且重复 id 响亮失败") {
	ExtensionCleanup cleanup;
	CHECK(graphExtensions().empty());
	CHECK(builtinFeatureCatalog().implementation("fake.feature") == nullptr);
	CHECK_FALSE(isRegisteredComputePassState("fake_state"));
	CHECK(isRegisteredComputePassState("water"));
	CHECK(graphExtensionComputePassStates().empty());

	auto context = std::make_shared<FakeContext>();
	registerGraphExtension(makeFakeExtension(context));
	REQUIRE(graphExtensions().size() == 1u);
	CHECK(graphExtensions()[0].id == "fake.ext");
	CHECK_THROWS_AS(registerGraphExtension(makeFakeExtension(context)), std::runtime_error);

	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgImplementationDesc* impl = catalog.implementation("fake.feature");
	REQUIRE(impl != nullptr);
	CHECK(std::ranges::find(impl->requiresExtensionCapabilities, std::string{"fakeCap"})
		!= impl->requiresExtensionCapabilities.end());
	const RgNodeParamSchema* schema = catalog.nodeParamSchema("fake.feature");
	REQUIRE(schema != nullptr);
	REQUIRE(schema->params.size() == 1u);
	CHECK(schema->params[0].name == "gain");

	const RuntimeConfig runtime;
	const ShadowConfig shadow;
	const RgGraphState state = builtinIntent(runtime, shadow);
	CHECK(state.backprop);
	const auto feature = std::ranges::find_if(state.orthogonal,
		[](const RgFeatureState& f) { return f.id == "fake.feature"; });
	REQUIRE(feature != state.orthogonal.end());
	CHECK(feature->enabled);

	CHECK(graphExtensionPlanScripts(runtime).empty());
	RuntimeConfig fsr = runtime;
	fsr.aa = AaMode::fsr;
	const auto scripts = graphExtensionPlanScripts(fsr);
	REQUIRE(scripts.size() == 1u);
	CHECK(scripts[0].featureId == "fake.feature");
	CHECK(scripts[0].scriptFile == "fake_plan.lua");

	RgCapability capability;
	CHECK_FALSE(capability.hasExtension("fakeCap"));
	applyGraphExtensionCapabilities(capability);
	CHECK(capability.hasExtension("fakeCap"));

	// 扩展 plan 兜底：仅 own id 命中；其它 id 不接管（返回空 = 静态表/调用方继续判）。
	const RgFeaturePlanFn fallback = featurePlanFunction("fake.feature");
	REQUIRE(static_cast<bool>(fallback));
	const RgFeaturePlan plan = fallback(RgGraphDesc{}, RgPlanInput{});
	CHECK(plan.refusal.code == RgRefusalCode::legacyNotPlanned);
	CHECK(plan.refusal.feature == "fake.feature");
	CHECK_FALSE(featurePlanFunction("not.fake"));

	// 扩展词表：执行器 compute state 校验与 Lua prelude 补充面按注册序可见。
	CHECK(isRegisteredComputePassState("fake_state"));
	CHECK(isRegisteredComputePassState("water"));
	CHECK_FALSE(isRegisteredComputePassState("bogus_state"));
	const auto extStates = graphExtensionComputePassStates();
	REQUIRE(extStates.size() == 1u);
	CHECK(extStates[0] == "fake_state");
	const auto extNames = graphExtensionVocabularyNames();
	REQUIRE(extNames.size() == 1u);
	CHECK(extNames[0] == "fake_name");
	const auto extFeatures = graphExtensionVocabularyFeatureIds();
	REQUIRE(extFeatures.size() == 1u);
	CHECK(extFeatures[0] == "fake.feature");

	// 资源回调经 context 原样透传尺寸（app 的 compileEarlyGraph 走同一 descriptor 字段）。
	const RgGraphExtensionDesc& desc = graphExtensions()[0];
	REQUIRE(desc.registerResources != nullptr);
	desc.registerResources(desc.context.get(), {320u, 180u}, {240u, 135u});
	CHECK(context->output == std::array<uint32_t, 2>{320u, 180u});
	CHECK(context->render == std::array<uint32_t, 2>{240u, 135u});

	clearGraphExtensionsForTests();
	CHECK(graphExtensions().empty());
	CHECK(builtinFeatureCatalog().implementation("fake.feature") == nullptr);
	CHECK_FALSE(builtinIntent(runtime, shadow).backprop);
	CHECK_FALSE(isRegisteredComputePassState("fake_state"));
	CHECK(graphExtensionComputePassStates().empty());
}

TEST_CASE("图扩展：Lua prelude 运行期追加扩展词表（name/state/feature）；未注册时缺席") {
	ExtensionCleanup cleanup;
	TempLuaFile script{"vocab", R"lua(--!role plan render
local function plan()
  local g = graph_new()
  if rg.name.fake_name ~= "fake_name"
      or rg.state.fake_state ~= "fake_state"
      or rg.feature.fake_feature ~= "fake.feature" then
    g:refuse(rg.refusal.invalidEdit, "prelude missing extension vocabulary")
  end
end
return { plan = plan }
)lua"};
	// 未注册：词表缺席，脚本明确拒绝（不是静默通过）。
	{
		LuaGraphPlanHost host;
		std::string error;
		REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
		const RgFeaturePlan plan = host.evaluate(RgGraphDesc{}, RgPlanInput{}, error);
		REQUIRE_MESSAGE(error.empty(), error);
		CHECK(plan.refusal.code == RgRefusalCode::invalidEdit);
	}
	// 注册后：prelude 从扩展词表追加三段，脚本不再拒绝。
	auto context = std::make_shared<FakeContext>();
	registerGraphExtension(makeFakeExtension(context));
	{
		LuaGraphPlanHost host;
		std::string error;
		REQUIRE_MESSAGE(host.load(script.pathStr(), kLuaRolePlanRender, error), error);
		const RgFeaturePlan plan = host.evaluate(RgGraphDesc{}, RgPlanInput{}, error);
		REQUIRE_MESSAGE(error.empty(), error);
		CHECK_FALSE(plan.refusal.refused());
	}
	clearGraphExtensionsForTests();
}

TEST_CASE("图扩展：固定注册序（脚本收集按注册序 flatten）") {
	ExtensionCleanup cleanup;
	auto context = std::make_shared<FakeContext>();
	registerGraphExtension(makeFakeExtension(context));
	RgGraphExtensionDesc second = makeFakeExtension(context);
	second.id = "fake.ext2";
	second.planScripts = nullptr;
	registerGraphExtension(std::move(second));
	REQUIRE(graphExtensions().size() == 2u);
	CHECK(graphExtensions()[0].id == "fake.ext");
	CHECK(graphExtensions()[1].id == "fake.ext2");
	RuntimeConfig fsr;
	fsr.aa = AaMode::fsr;
	const auto scripts = graphExtensionPlanScripts(fsr);
	REQUIRE(scripts.size() == 1u);
	CHECK(scripts[0].featureId == "fake.feature");
}

TEST_CASE("图扩展：onRegister/onUnregister 生命周期（逆序清理 + onRegister 抛异常回滚无残留）") {
	ExtensionCleanup cleanup;
	std::vector<std::string> events;

	// 正锚：注册序调 onRegister；清理逆序调 onUnregister（单个异常不阻断清理）。
	auto first = std::make_shared<LifecycleContext>();
	first->id = "a";
	first->events = &events;
	auto second = std::make_shared<LifecycleContext>();
	second->id = "b";
	second->events = &events;
	registerGraphExtension(makeLifecycleExtension(first));
	registerGraphExtension(makeLifecycleExtension(second));
	CHECK(events == std::vector<std::string>{"reg:a", "reg:b"});
	REQUIRE(graphExtensions().size() == 2u);
	second->throwOnUnregister = true;
	CHECK_NOTHROW(clearGraphExtensionsForTests());
	CHECK(events == std::vector<std::string>{"reg:a", "reg:b", "unreg:b", "unreg:a"});
	CHECK(graphExtensions().empty());

	// 反锚：onRegister 抛异常 → 本轮登记回滚（不残留条目），剩余扩展的 state 词表重建无残留。
	events.clear();
	auto good = std::make_shared<LifecycleContext>();
	good->id = "good";
	good->events = &events;
	RgGraphExtensionDesc goodDesc = makeLifecycleExtension(good);
	goodDesc.vocabulary = &fakeVocabulary;
	registerGraphExtension(std::move(goodDesc));
	REQUIRE(graphExtensions().size() == 1u);
	CHECK(isRegisteredComputePassState("fake_state"));
	events.clear();

	auto bad = std::make_shared<LifecycleContext>();
	bad->id = "bad";
	bad->events = &events;
	bad->throwOnRegister = true;
	RgGraphExtensionDesc badDesc = makeLifecycleExtension(bad);
	badDesc.vocabulary = &fakeVocabulary;
	CHECK_THROWS_AS(registerGraphExtension(std::move(badDesc)), std::runtime_error);
	CHECK(events == std::vector<std::string>{"reg:bad"});
	REQUIRE(graphExtensions().size() == 1u);
	CHECK(graphExtensions()[0].id == "good");
	CHECK(isRegisteredComputePassState("fake_state"));
	CHECK_NOTHROW(clearGraphExtensionsForTests());
	CHECK(graphExtensions().empty());
	CHECK_FALSE(isRegisteredComputePassState("fake_state"));
	CHECK(events == std::vector<std::string>{"reg:bad", "unreg:good"});
}

}  // namespace Knodax
