module;
/**
 * test_di_contract —— 《光栅直接光计划》阶段 0 批 0A 的纯 CPU 判据：
 * `LightMobility::Static / Dynamic` 单一来源 + `di` 单生产者语义槽（di.raster vs di.restir）。
 *
 * ## 被测面
 *   ① `LightMobility`：默认值 Static、scene.lua lights / 场景档显式 "static"/"dynamic" 解析、
 *      非法值 fail-fast（scene.lua 抛、场景档结构化 Error）、配 orbit/step 自动 Dynamic；
 *   ② `writeGpuLight`（经 `fillLightData`）：`GpuLight.position.w` = 0.0 / 1.0（Static/Dynamic），
 *      VFX 闪光灯显式为 Dynamic；GpuLight 仍 64B；
 *   ③ `di` 语义槽：`di.raster` vs `di.restir` 互斥（默认选 di.raster；di_producer="restir" 选
 *      di.restir；di_producer="raster" 覆盖 rtgiDi=true）；与 `gi`（baked/realtime/ssgi）和
 *      `ao`（ray/gtao）三槽正交任意组合均可正常解析；
 *   ④ `di_producer` 配置解析（auto/raster/restir、缺键默认、非法值 fail-fast）与
 *      `effectiveDiRestir()` 真值表全覆盖。
 *
 * ## 期望值出处（不抄被测码）
 *   - 移动性默认/自动派生/GPU 编码 = docs/raster_di_plan.md §2.2 与 §5 阶段 0 的契约；
 *   - di 槽互斥与三种 producer 组合 = docs/raster_di_plan.md §2.2 / §5 阶段 0；
 *   - effectiveDiRestir 真值表 = 声明处公式的穷举（6 行）。
 *
 * ## 🔴 变异红线声明（哪个变异让我红）
 *   M1 `Light` 默认 mobility 改成 Dynamic / 删 `parseLightMobility` 显式解析 / 删非法值分支 /
 *      删 orbit|step 自动派生 → 对应用例红；
 *   M2 `writeGpuLight` 把 position.w 写死 0.0 / 把 Dynamic 写成 0 / VfxFlashLight 不置 Dynamic
 *      → GPU 编码用例红；
 *   M3 catalog 删 di 槽的某个 choice / builtinIntent 的 diProducer 映射写反 / di.raster 不挂
 *      di 组 → 互斥与正交组合用例红；
 *   M4 `applyDiProducerKey` 漏读或把非法值静默回落 auto / 键表漏 `di_producer` → 解析用例红；
 *   M5 `effectiveDiRestir()` 任一半写错（例如漏 `diProducer=="raster"` 覆盖）→ 真值表对应行红。
 */
#include <doctest/doctest.h>
#include <cmath>
#include <initializer_list>
#include <string>
#include <string_view>

export module test_di_contract;

import kdxstd;
import file_io;
import kdxentt;
import kdxglm;
import scene_context;
import scene_config;
import scene_config_profile;
import vkerror;
import render_list;
import frame_draw_list;
import lights_types_generated;
import runtime_config;
import shadow_config;
import render_graph_features;

namespace Knodax {
namespace {

/** 临时 lua 配置档（构造写盘、析构删除；tag 全局唯一）。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body,
		std::string_view role = "config engine")
	: path_(std::filesystem::temp_directory_path()
			/ ("kdx_di_contract_" + std::string(tag) + ".lua")) {
		(void)Knodax::file_io::writeText(path_,
			std::string("--!role ") + std::string(role) + "\n" + std::string(body));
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

/** 合法基线：关掉默认开着但未开 realtime 的非正交门（同其余图测试夹具）。 */
RuntimeConfig baseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
	return runtime;
}

RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/** 语义槽选中的 choice（缺槽 = 空串）。 */
std::string slotChoice(const RgGraphState& state, std::string_view slot) {
	for (const RgIntentSlotState& entry : state.intent)
		if (entry.slot == slot)
			return entry.choice;
	return {};
}

bool hasId(const std::vector<std::string>& ids, std::string_view id) {
	return std::ranges::any_of(ids, [&](const std::string& s) { return s == id; });
}

/** 解析 di 槽并按期望验互斥（di.raster / di.restir 恰好一个在生效集）。 */
void checkDiSelection(const RuntimeConfig& runtime, std::string_view wantChoice,
	std::string_view wantImpl) {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgGraphState state = builtinIntent(runtime, ShadowConfig{});
	CHECK(slotChoice(state, "di") == wantChoice);
	const RgResolutionReport report = resolve(state, catalog, allCapabilities());
	const RgResolution* resolution = report.find("di");
	REQUIRE(resolution != nullptr);
	CHECK(resolution->status == RgResolutionStatus::resolved);
	CHECK(resolution->implementation == wantImpl);
	CHECK_FALSE(report.selectionRefusal.refused());
	const bool restir = wantImpl == "di.restir";
	CHECK(hasId(report.activeFeatures, wantImpl));
	CHECK_FALSE(hasId(report.activeFeatures, restir ? "di.raster" : "di.restir"));
}

}  // namespace

// ── ① LightMobility 解析：默认 / 显式 / 自动派生 / 非法值 ─────────────────────────
TEST_CASE("LightMobility：默认 Static + scene.lua 显式/自动/非法 fail-fast") {
	CHECK(Light{}.mobility == LightMobility::Static);
	CHECK(tryParseLightMobility("static") == LightMobility::Static);
	CHECK(tryParseLightMobility("dynamic") == LightMobility::Dynamic);
	CHECK_FALSE(tryParseLightMobility("Static").has_value());
	CHECK_FALSE(tryParseLightMobility("moving").has_value());

	TempLua ok("scene_ok", R"lua(
return {
  lights = {
    { type = 1, mobility = "dynamic" },
    { type = 1, mobility = "static", orbit = { radius = 1.0, degrees_per_frame = 2.0 } },
    { type = 1, orbit = { radius = 1.0, degrees_per_frame = 2.0 } },
    { type = 1, step = { frame = 3, position = { 1, 2, 3 } } },
    { type = 1 },
  },
}
)lua");
	auto cfg = loadSceneConfig(ok.pathStr());
	REQUIRE(cfg.has_value());
	REQUIRE(cfg->lights.size() == 5);
	CHECK(cfg->lights[0].mobility == LightMobility::Dynamic);
	CHECK(cfg->lights[1].mobility == LightMobility::Static);  // 显式优先于 orbit 自动派生
	CHECK(cfg->lights[2].mobility == LightMobility::Dynamic);
	CHECK(cfg->lights[3].mobility == LightMobility::Dynamic);
	CHECK(cfg->lights[4].mobility == LightMobility::Static);

	// 非法字符串 / 非字符串值 = fail-fast 抛异常（不静默回落 Static）。
	TempLua bad("scene_bad", R"lua(return { lights = { { type = 1, mobility = "moving" } } })lua");
	CHECK_THROWS_AS((void)loadSceneConfig(bad.pathStr()), std::runtime_error);
	TempLua badType("scene_bad_type", R"lua(return { lights = { { type = 1, mobility = 1 } } })lua");
	CHECK_THROWS_AS((void)loadSceneConfig(badType.pathStr()), std::runtime_error);
}

TEST_CASE("LightMobility：场景档 profile 显式/自动/非法（结构化 Error 点名 mobility）") {
	TempLua ok("profile_ok", R"lua(
return {
  entities = { { type = "proc_ground" } },
  lights = {
    { type = 1 },
    { type = 1, mobility = "dynamic" },
    { type = 1, mobility = "static", orbit = { radius = 1.0, degrees_per_frame = 2.0 } },
    { type = 1, orbit = { radius = 1.0, degrees_per_frame = 2.0 } },
    { type = 1, step = { frame = 3, position = { 1, 2, 3 } } },
  },
}
)lua", "config scene");
	auto profile = loadSceneProfile(ok.pathStr());
	REQUIRE(profile.has_value());
	REQUIRE(profile->pointLights.size() == 5);
	CHECK(profile->pointLights[0].mobility == LightMobility::Static);
	CHECK(profile->pointLights[1].mobility == LightMobility::Dynamic);
	CHECK(profile->pointLights[2].mobility == LightMobility::Static);  // 显式覆盖 orbit
	CHECK(profile->pointLights[3].mobility == LightMobility::Dynamic);
	CHECK(profile->pointLights[4].mobility == LightMobility::Dynamic);

	TempLua bad("profile_bad", R"lua(
return {
  entities = { { type = "proc_ground" } },
  lights = { { type = 1, mobility = "moving" } },
}
)lua", "config scene");
	auto rejected = loadSceneProfile(bad.pathStr());
	REQUIRE_FALSE(rejected.has_value());
	CHECK(rejected.error().message.find("lights[1].mobility") != std::string::npos);
}

// ── ② GPU 编码：position.w = mobility（0 vs 1）+ VFX 闪光 Dynamic ────────────────
TEST_CASE("fillLightData/writeGpuLight：position.w 编码 Static=0 / Dynamic=1；VFX 闪光为 Dynamic") {
	constexpr glm::dvec3 kOrigin{10.0, 0.0, 20.0};
	entt::registry rg;
	Light staticLight;
	staticLight.index = 0;
	staticLight.type = 1;
	staticLight.position = {11.0, 2.0, 21.0};
	staticLight.range = 8.0f;
	staticLight.mobility = LightMobility::Static;
	Light dynamicLight = staticLight;
	dynamicLight.index = 1;
	dynamicLight.position = {12.0, 3.0, 22.0};
	dynamicLight.mobility = LightMobility::Dynamic;
	rg.emplace<Light>(rg.create(), staticLight);
	rg.emplace<Light>(rg.create(), dynamicLight);
	VfxFlashLights flashes;
	VfxFlashLight flash;
	flash.position = {13.0, 4.0, 23.0};
	flash.color = {1.0f, 1.0f, 1.0f};
	flash.intensity = 4.0f;
	flash.range = 6.0f;
	flash.duration = 1.0f;
	flash.remaining = 1.0f;
	flashes.lights.push_back(flash);
	rg.ctx().emplace<VfxFlashLights>(flashes);

	FrameDrawList list;
	fillLightData(rg, glm::dvec3{0.0}, kOrigin, list);
	REQUIRE(list.sceneData.lightArray.size() == 3);
	CHECK(sizeof(GpuLight) == 64u);
	CHECK(list.sceneData.lightArray[0].position.w == 0.0f);
	CHECK(list.sceneData.lightArray[1].position.w == 1.0f);
	// VFX 闪光追加在场景灯之后，固定 Dynamic（position.w = 1）。
	CHECK(list.sceneData.lightArray[2].position.w == 1.0f);
	// 相对原点只影响 xyz，不改 .w。
	CHECK(list.sceneData.lightArray[0].position.x == doctest::Approx(1.0f));
	CHECK(list.sceneData.lightArray[1].position.x == doctest::Approx(2.0f));
	CHECK(list.sceneData.lightArray[2].position.x == doctest::Approx(3.0f));
}

// ── ③ di 单生产者槽：互斥选路 + 与 gi/ao 正交 ───────────────────────────────────
TEST_CASE("di 槽互斥：默认 di.raster，di_producer 选路与 rtgiDi 覆盖") {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgIntentSlot* slot = catalog.intentSlot("di");
	REQUIRE(slot != nullptr);
	CHECK(slot->implementationSlot == "di");
	CHECK(slot->defaultChoice == "raster");
	REQUIRE(catalog.implementation("di.raster") != nullptr);
	CHECK(catalog.implementation("di.raster")->implementationSlot == "di");
	REQUIRE(catalog.implementation("di.restir") != nullptr);
	CHECK(catalog.implementation("di.restir")->implementationSlot == "di");

	{  // auto + rtgiDi=false → di.raster
		RuntimeConfig runtime = baseRuntime();
		CHECK_FALSE(runtime.rtgiDi);
		checkDiSelection(runtime, "raster", "di.raster");
	}
	{  // auto + rtgiDi=true → di.restir
		RuntimeConfig runtime = baseRuntime();
		runtime.rtgiDi = true;
		checkDiSelection(runtime, "restir", "di.restir");
	}
	{  // 显式 restir（rtgiDi=false）→ di.restir
		RuntimeConfig runtime = baseRuntime();
		runtime.diProducer = "restir";
		checkDiSelection(runtime, "restir", "di.restir");
	}
	{  // 显式 raster 覆盖 rtgiDi=true → di.raster（干净关闭 ReSTIR DI）
		RuntimeConfig runtime = baseRuntime();
		runtime.diProducer = "raster";
		runtime.rtgiDi = true;
		checkDiSelection(runtime, "raster", "di.raster");
	}
}

TEST_CASE("di × gi × ao 三槽正交：任意组合均可正常解析") {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgCapability capability = allCapabilities();
	struct Row {
		const char* giProducer;
		const char* giImpl;
	};
	constexpr Row kGiRows[] = {
		{"baked", "gi.baked"},
		{"realtime", "gi.realtime"},
		{"ssgi", "gi.ssgi"},
	};
	for (const Row& giRow : kGiRows)
		for (const char* aoProducer : {"ray", "gtao"})
			for (const char* diProducer : {"raster", "restir"}) {
				RuntimeConfig runtime = baseRuntime();
				runtime.giProducer = giRow.giProducer;
				runtime.aoProducer = aoProducer;
				runtime.diProducer = diProducer;
				const RgGraphState state = builtinIntent(runtime, ShadowConfig{});
				const RgResolutionReport report = resolve(state, catalog, capability);
				INFO("gi=" << giRow.giProducer << " ao=" << aoProducer
					<< " di=" << diProducer);
				CHECK_FALSE(report.selectionRefusal.refused());
				const RgResolution* gi = report.find("gi");
				const RgResolution* ao = report.find("ao");
				const RgResolution* di = report.find("di");
				REQUIRE(gi != nullptr);
				REQUIRE(ao != nullptr);
				REQUIRE(di != nullptr);
				CHECK(gi->implementation == giRow.giImpl);
				CHECK(ao->implementation
					== (std::string_view{aoProducer} == "gtao" ? "ao.gtao" : "ao.rtao"));
				CHECK(di->implementation
					== (std::string_view{diProducer} == "restir" ? "di.restir" : "di.raster"));
				CHECK(hasId(report.activeFeatures, giRow.giImpl));
				CHECK(hasId(report.activeFeatures,
					std::string_view{aoProducer} == "gtao" ? "ao.gtao" : "ao.rtao"));
				CHECK(hasId(report.activeFeatures,
					std::string_view{diProducer} == "restir" ? "di.restir" : "di.raster"));
			}
}

// ── ④ di_producer 配置解析 + effectiveDiRestir 真值表 ─────────────────────────
TEST_CASE("runtime_config：di_producer 解析 auto/raster/restir / 缺键默认 / 非法值 fail-fast") {
	CHECK(RuntimeConfig{}.diProducer == "auto");
	CHECK_FALSE(RuntimeConfig{}.effectiveDiRestir());
	{
		const auto known = runtimeConfigKnownKeys();
		CHECK(std::ranges::find(known, "di_producer") != known.end());
	}
	struct Row {
		const char* luaValue;
		const char* expect;
	};
	constexpr Row kRows[] = {
		{"auto", "auto"},
		{"raster", "raster"},
		{"restir", "restir"},
	};
	for (const Row& row : kRows) {
		TempLua f(std::string{"v_"} + row.expect,
			std::string{"return { di_producer = \""} + row.luaValue + "\" }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->diProducer == row.expect);
	}
	{
		TempLua f("missing", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->diProducer == "auto");
	}
	for (const char* bad : {"gtao", "ray", ""}) {
		TempLua f("bad", std::string{"return { di_producer = \""} + bad + "\" }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("di_producer") != std::string::npos);
	}
}

TEST_CASE("effectiveDiRestir 真值表：auto/raster/restir × rtgiDi") {
	struct Row {
		const char* diProducer;
		bool rtgiDi;
		bool expect;
	};
	constexpr Row kRows[] = {
		{"auto", false, false},
		{"auto", true, true},
		{"raster", false, false},
		{"raster", true, false},  // raster 显式覆盖 rtgiDi=true
		{"restir", false, true},
		{"restir", true, true},
	};
	for (const Row& row : kRows) {
		RuntimeConfig runtime;
		runtime.diProducer = row.diProducer;
		runtime.rtgiDi = row.rtgiDi;
		INFO("diProducer=" << row.diProducer << " rtgiDi=" << row.rtgiDi);
		CHECK(runtime.effectiveDiRestir() == row.expect);
	}
}

}  // namespace Knodax
