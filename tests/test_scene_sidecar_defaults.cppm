module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>   // 测试直接构造 glm::vec3/dvec3（各库的 GMF include 不导出，须自带）
#include <algorithm>     // std::ranges::*
#include <filesystem>  // 临时 lua 落盘（AGENTS.md GMF 例外清单成员）
#include <fstream>
#include <initializer_list>  // 花括号列表（modules 下不从 import 带进来——kdx-test-discipline §环境坑）
#include <string>

// 场景配置下沉批 1：sidecar `scene` 段的**合并优先级**判据（被测对象 =
// kdx/base/scene_sidecar_defaults.cppm，kdxbase 纯函数；类型侧判据在
// test_asset_profile.cppm，标志位判据在 test_scene_config.cppm）。
//
// 规则只有一句：**全局写了谁赢，全局没写才用 sidecar**，而"写没写"由 SceneConfig 上那
// 六枚 *Overridden 标志回答（解析器置位）。本文件因此**从不**自己读文件、也不比对默认值：
// 出厂 exposure 两边都是 1.0，比对值会得出"没写"的假结论 = 第二条优先级判据。
// environment 是**两个覆盖单元**（来源 / intensity，来源为主单元）⟹ 它的四格各钉一条，
// 见下面「优先级 = 覆盖单元级」那一节（B 方案，裁决 → docs/场景配置下沉_plan.md §2）。
//
// ## 变异红线（每条变异 → 哪条用例红；kdx-test-discipline）
// 1. `sources.empty()` 的早退删掉 → 「门关 = 一条都不改」红（空 sources 时若继续跑，
//    sources[0] 是 UB；这条同时防"恒拒"冒充：非空侧有正向用例）。
// 2. 冲突判据 `size() > 1` 改成 `> 2`（静默取前两个之一）→ 「两个 scene 块 = 启动错误」红；
//    错误消息丢掉任一个文件名 → 「消息点名两个文件」红。
// 3. 反向半边：**一个** scene 块不许报错 → 同一条用例的后半（恒拒的 fail-fast 等于没判据）。
// 4. 来源早退 `if (cfg.environmentOverridden) return;` 删掉（sidecar 恒压过全局）
//    → 格④ 红；写反（`!cfg.environmentOverridden` 才 return）→ 格① 红。
// 4b. 🔴 把强度单元挪到来源早退**之外**（= 退回拆之前的"intensity 也算来源覆盖"，一整块）
//    → 格②（B 的关键格）的 hdr/enabled 两条红：量具写 intensity=0 会把天空整块压掉。
//    4/4b 是同一个 if 的两个方向，各钉一条；只钉 4 = "恒不生效"能过。
// 5. 同上四条各对 light / exposure / ao.strength 重复一次 → 对应块的"全局赢"用例红。
//    🔴 四块**各自一条用例**，不合并成一条大用例：一条用例里四块混着断言，改坏任一块
//    只有第一条断言出声，归因就退回人肉。
// 6. `shBandGain` 被合并改写（"顺手一起搬"）→ 「sh_band_gain 永远取全局」红（正反两半：
//    全局非恒等时保留全局 + 全局恒等时也不许被 sidecar 动——sidecar 根本没有这个键）。
// 7. `environmentOverridden` 只因为 sidecar 有 environment 块就被置真（即 enabled 误开那侧）
//    → 「sidecar 只有 intensity、没有任何天空来源 ⟹ enabled 仍 false」红。
// 8. `lights[0] = cfg.light` 的同步删掉（最贵的一条：症状是"sidecar 的太阳根本没进场景"）
//    → 「sidecar light 同步 lights[0]」红；同步条件放宽到"总是同步"（不看 lightsOverridden）
//    → 「全局写了 lights 时 lights[0] 不动」红。**两条各钉一半**，只钉一条 = 半边判据。
// 9. `hasEnvSource` 判据改成"有 environment 块就 true" → 第 7 条红；改成漏掉 faces 一支
//    → 「只给了 faces」那条红（三源各钉一条正向，防"三条件写成一个"）。
// 10. 块内字段 optional 判据丢掉（sidecar 没写 intensity 也拿 0 去覆盖）
//     → 「块内缺字段 = 不动那枚」红。
//
// ## 为什么这里能直接构造 SceneConfig（不读文件）
// 标志位由解析器置位是 test_scene_config.cppm 的判据；本文件测的是**消费侧**。两侧合起来
// 才覆盖整条链：解析器置位 ⟶ 合并消费。若只测端到端（写两份 lua 跑 loadSceneConfig），
// "标志置错但消费对了"这种组合就分不开归因。

export module test_scene_sidecar_defaults;

import kdxstd;
import scene_sidecar_defaults;
import scene_config;
import scene_context;  // Light（lights[0] 的字段名）
import vkerror;

namespace Knodax {
namespace {

/** Error 的 message 是否含子串（可归因断言）。 */
bool msgHas(const Error& e, std::string_view needle) {
	return e.message.find(std::string(needle)) != std::string::npos;
}

/** 全字段有值的 sidecar scene 块（默认"什么都表态"，各用例再按需掏空某一块）。 */
SceneDefaults fullBlock() {
	SceneDefaults s;
	SceneEnvironmentDefaults env;
	env.hdr = "env/sidecar.hdr";
	env.hdrSize = 512u;
	env.dir = "skybox/sidecar";
	env.faces = std::array<std::string, 6>{"s_px", "s_nx", "s_py", "s_ny", "s_pz", "s_nz"};
	env.intensity = 0.75f;
	s.environment = env;
	SceneLightDefaults sun;
	sun.direction = glm::vec3{0.1f, -1.0f, 0.2f};
	sun.color = glm::vec3{0.2f, 0.3f, 0.4f};
	sun.intensity = 42.0f;
	sun.ambient = glm::vec3{0.01f, 0.02f, 0.03f};
	s.light = sun;
	s.exposure = 3.25f;
	SceneAoDefaults ao;
	ao.strength = 0.875f;
	s.ao = ao;
	return s;
}

/** 一份 sidecar 来源（file 默认给一个可归因的名字，冲突用例换掉）。 */
SceneDefaultsSource sourceOf(SceneDefaults s, std::string_view file = "models/a.kdx.lua") {
	return SceneDefaultsSource{.file = std::string(file), .scene = std::move(s)};
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 门关 / 冲突
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("空 sources = 门关：SceneConfig 逐字段不动（无 sidecar / 无 scene 段 = 现状）") {
	// 变异红线 1。输入用**非默认值**，否则"不动"与"本来就默认"不可分（对空集合的假绿）。
	SceneConfig cfg;
	cfg.exposure = 1.5f;
	cfg.aoStrength = 0.25f;
	cfg.light.intensity = 7.0f;
	cfg.environment.intensity = 0.4f;
	cfg.environment.hdr = "env/global.hdr";
	cfg.environment.enabled = true;
	cfg.lights = {cfg.light};
	SceneConfig before = cfg;
	REQUIRE(applySceneDefaults(cfg, {}).has_value());
	CHECK(cfg.exposure == doctest::Approx(before.exposure));
	CHECK(cfg.aoStrength == doctest::Approx(before.aoStrength));
	CHECK(cfg.light.intensity == doctest::Approx(before.light.intensity));
	CHECK(cfg.environment.intensity == doctest::Approx(before.environment.intensity));
	CHECK(cfg.environment.hdr == before.environment.hdr);
	CHECK(cfg.environment.enabled == before.environment.enabled);
	REQUIRE(cfg.lights.size() == 1);
	CHECK(cfg.lights[0].intensity == doctest::Approx(before.lights[0].intensity));
}

TEST_CASE("两个 sidecar 都带 scene 段 = 启动错误且点名**两个**文件；一个 = 正常（反向半边）") {
	// 变异红线 2/3。
	const std::vector<SceneDefaultsSource> two{
		sourceOf(fullBlock(), "models/a.kdx.lua"),
		sourceOf(fullBlock(), "models/b.kdx.lua"),
	};
	SceneConfig cfg;
	const auto r = applySceneDefaults(cfg, two);
	REQUIRE_FALSE(r.has_value());
	CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
	INFO("msg=" << r.error().message);
	CHECK(msgHas(r.error(), "models/a.kdx.lua"));  // 点名第一个
	CHECK(msgHas(r.error(), "models/b.kdx.lua"));  // 点名第二个（丢掉任一个 = 这里红）
	// 反向半边：单份不报错（恒拒 = 被静音的判据）
	CHECK(applySceneDefaults(cfg, {sourceOf(fullBlock())}).has_value());
	// 三份同样报错（判据不是"恰好两个"）
	std::vector<SceneDefaultsSource> three = two;
	three.push_back(sourceOf(fullBlock(), "models/c.kdx.lua"));
	CHECK_FALSE(applySceneDefaults(cfg, three).has_value());
}

// ═══════════════════════════════════════════════════════════════════════════
// 优先级 格①：全局两块都没写 → sidecar 生效
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("格① 全局四块都没写 ⟹ sidecar 的 environment / light / exposure / ao 全部生效") {
	SceneConfig cfg = defaultSceneConfig();
	CHECK_FALSE(cfg.environmentOverridden);  // 前提守卫：不然这条测的是"覆盖"
	const auto r = applySceneDefaults(cfg, {sourceOf(fullBlock())});
	REQUIRE(r.has_value());
	CHECK(cfg.environment.hdr == "env/sidecar.hdr");
	CHECK(cfg.environment.hdrSize == 512u);
	CHECK(cfg.environment.dir == "skybox/sidecar");
	CHECK(cfg.environment.faces[0] == "s_px");
	CHECK(cfg.environment.faces[5] == "s_nz");
	CHECK(cfg.environment.intensity == doctest::Approx(0.75f));
	CHECK(cfg.environment.enabled);  // 有来源（hdr/dir/faces）才开：见下面那组用例
	CHECK(cfg.light.direction == glm::vec3(0.1f, -1.0f, 0.2f));
	CHECK(cfg.light.color == glm::vec3(0.2f, 0.3f, 0.4f));
	CHECK(cfg.light.intensity == doctest::Approx(42.0f));
	CHECK(cfg.light.ambient == glm::vec3(0.01f, 0.02f, 0.03f));
	CHECK(cfg.exposure == doctest::Approx(3.25f));
	CHECK(cfg.aoStrength == doctest::Approx(0.875f));
}

TEST_CASE("块内缺字段 = 那一枚不动（optional 的语义），在场字段照常生效") {
	// 变异红线 10：丢掉 optional 判据 ⟹ sidecar 没写的字段被 0 覆盖。
	SceneConfig cfg = defaultSceneConfig();
	cfg.environment.intensity = 0.4f;  // 引擎/全局现值（sidecar 不写 intensity ⟹ 必须留着）
	cfg.exposure = 1.5f;
	SceneDefaults s;
	SceneEnvironmentDefaults env;
	env.hdr = "env/sidecar.hdr";
	s.environment = env;  // 只有 hdr：dir/faces/intensity/hdr_size 都不表态
	// 顶层只写 ao，不写 exposure / light
	SceneAoDefaults ao;
	ao.strength = 0.6f;
	s.ao = ao;
	REQUIRE(applySceneDefaults(cfg, {sourceOf(std::move(s))}).has_value());
	CHECK(cfg.environment.hdr == "env/sidecar.hdr");
	CHECK(cfg.environment.intensity == doctest::Approx(0.4f));   // 没表态 ⟹ 不动
	CHECK(cfg.environment.dir.empty());                          // 没表态 ⟹ 不动
	CHECK(cfg.environment.hdrSize == 2048u);                     // 默认值不被 0 覆盖
	CHECK(cfg.exposure == doctest::Approx(1.5f));                // sidecar 无 exposure ⟹ 不动
	CHECK(cfg.aoStrength == doctest::Approx(0.6f));
	CHECK(cfg.light.intensity == doctest::Approx(defaultSceneConfig().light.intensity));
}

// ═══════════════════════════════════════════════════════════════════════════
// 优先级 = 覆盖单元级（四格逐格钉；B 方案，裁决 → docs/场景配置下沉_plan.md §2）
// environment 有两个单元：**来源**（hdr/hdr_size/dir/faces）与 **intensity**，来源为主单元。
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("格②（B 的关键格）全局只写 environment.intensity ⟹ 来源取 sidecar、强度取全局") {
	// 这条就是 imgqa temporal-flicker 的 env-off 臂的形态：写 `environment = { intensity = 0 }`
	// 表达"这一态关掉 IBL + 天穹"，**不该**顺带决定天空用哪张图。
	// 变异红线 4b：把 intensity 塞回来源标志（= 退回拆之前的整块覆盖）⟹ 本用例的 hdr/enabled
	// 两条红（天空被压掉 = 出厂 rtgi 下直接拒启动，实测读数 → plan §7 第 6 条的历史段）。
	SceneConfig cfg = defaultSceneConfig();
	cfg.environment.intensity = 0.0f;              // 全局写了强度（值故意取 0）
	cfg.environmentIntensityOverridden = true;
	REQUIRE_FALSE(cfg.environmentOverridden);      // 前提：没写来源
	REQUIRE(applySceneDefaults(cfg, {sourceOf(fullBlock())}).has_value());
	CHECK(cfg.environment.hdr == "env/sidecar.hdr");     // 来源仍来自 sidecar
	CHECK(cfg.environment.dir == "skybox/sidecar");
	CHECK(cfg.environment.faces[0] == "s_px");
	CHECK(cfg.environment.hdrSize == 512u);              // 来源侧字段全归 sidecar
	CHECK(cfg.environment.enabled);                      // 有来源就开（与强度无关）
	CHECK(cfg.environment.intensity == doctest::Approx(0.0f));  // 强度取全局，sidecar 的 0.75 不掺
}

TEST_CASE("格④ 全局写了来源、没写强度 ⟹ sidecar 的 environment **整块**不参与（含强度）") {
	// 第三格（两个都写）与第四格（只写来源）在实现上是同一条早退：不出现
	// 「全局来源 + sidecar 强度」这种跨来源拼出来的第三种天空（当初否半块合并的理由仍然成立）。
	// 变异红线 4：拆掉这条早退（把强度单元挪到来源判断之外）⟹ 强度那条红。
	SceneConfig cfg = defaultSceneConfig();
	cfg.environment.hdr = "env/global.hdr";
	cfg.environment.intensity = 0.4f;  // 引擎/全局现值（全局没写 intensity，这就是要留着的值）
	cfg.environment.enabled = true;
	cfg.environmentOverridden = true;
	REQUIRE_FALSE(cfg.environmentIntensityOverridden);
	REQUIRE(applySceneDefaults(cfg, {sourceOf(fullBlock())}).has_value());
	CHECK(cfg.environment.hdr == "env/global.hdr");  // 来源一块都没被 sidecar 碰
	CHECK(cfg.environment.dir.empty());
	CHECK(cfg.environment.hdrSize == 2048u);
	CHECK(cfg.environment.intensity == doctest::Approx(0.4f));  // 🔴 sidecar 的 0.75 不渗进来
	// 其余三块不受牵连（来源早退只管 environment，不是一把总闸）
	CHECK(cfg.exposure == doctest::Approx(3.25f));
	CHECK(cfg.aoStrength == doctest::Approx(0.875f));
	CHECK(cfg.light.intensity == doctest::Approx(42.0f));
	// 第三格：两个标志都为真 ⟹ 同一条早退，结果逐字相同（钉"多写一枚强度不改变形态"）
	SceneConfig both = defaultSceneConfig();
	both.environment.hdr = "env/global.hdr";
	both.environment.intensity = 0.4f;
	both.environment.enabled = true;
	both.environmentOverridden = true;
	both.environmentIntensityOverridden = true;
	REQUIRE(applySceneDefaults(both, {sourceOf(fullBlock())}).has_value());
	CHECK(both.environment.intensity == doctest::Approx(0.4f));
	CHECK(both.environment.hdr == "env/global.hdr");
}

TEST_CASE("🔴 只有 sh_band_gain 的全局 environment **不算**覆盖：sidecar 天空照旧生效") {
	// 出厂 configs/scene.lua 就是这个形态（只剩诊断旋钮）。判据在解析器（test_scene_config），
	// 这里钉的是**消费侧**：标志为 false 时 sidecar 的 environment 必须整块进来。
	SceneConfig cfg = defaultSceneConfig();
	cfg.environment.shBandGain = ShBandGain{1.0f, 2.0f, 1.0f};  // 全局旋钮（非恒等）
	CHECK_FALSE(cfg.environmentOverridden);
	REQUIRE(applySceneDefaults(cfg, {sourceOf(fullBlock())}).has_value());
	CHECK(cfg.environment.hdr == "env/sidecar.hdr");
	CHECK(cfg.environment.enabled);
	// 🔴 旋钮本身**不被 sidecar 改写**（sidecar 没有这个键；万一有人"顺手合并"也在这儿红）
	CHECK(cfg.environment.shBandGain.l0 == doctest::Approx(1.0f));
	CHECK(cfg.environment.shBandGain.l1 == doctest::Approx(2.0f));  // 全局值留着
	CHECK(cfg.environment.shBandGain.l2 == doctest::Approx(1.0f));
}

TEST_CASE("sh_band_gain 恒等时也不被 sidecar 动（反向半边：sidecar 根本没这个键）") {
	// 变异红线 6 的另一半：只钉"保留全局非恒等值"会漏掉"恒等值被写坏"（比如合并里
	// 手滑加了 `shBandGain = {}`），两个形态各钉一条。
	SceneConfig cfg = defaultSceneConfig();
	REQUIRE(cfg.environment.shBandGain.isIdentity());
	REQUIRE(applySceneDefaults(cfg, {sourceOf(fullBlock())}).has_value());
	CHECK(cfg.environment.shBandGain.isIdentity());
}

TEST_CASE("全局显式 light / lights 各自压过 sidecar 的 light（两块各一条）") {
	// 变异红线 5（light）。
	SceneConfig cfg = defaultSceneConfig();
	cfg.light.intensity = 3.0f;
	cfg.light.direction = glm::vec3{0.0f, -1.0f, 0.0f};
	cfg.lights = {cfg.light};
	cfg.lightOverridden = true;
	REQUIRE(applySceneDefaults(cfg, {sourceOf(fullBlock())}).has_value());
	CHECK(cfg.light.intensity == doctest::Approx(3.0f));
	CHECK(cfg.exposure == doctest::Approx(3.25f));  // 别的块不受影响
	// lightsOverridden 单独为真也压住 sidecar（"全局既没 light 也没 lights"才允许动）
	SceneConfig cfg2 = defaultSceneConfig();
	cfg2.lightsOverridden = true;
	cfg2.light.intensity = 5.0f;
	cfg2.lights = {cfg2.light};
	REQUIRE(applySceneDefaults(cfg2, {sourceOf(fullBlock())}).has_value());
	CHECK(cfg2.light.intensity == doctest::Approx(5.0f));
	CHECK(cfg2.lights[0].intensity == doctest::Approx(5.0f));
}

TEST_CASE("全局显式 exposure / ao.strength 各自压过 sidecar（两块各一条）") {
	// 变异红线 5（exposure / ao）。
	SceneConfig cfg = defaultSceneConfig();
	cfg.exposure = 2.0f;
	cfg.exposureOverridden = true;
	cfg.aoStrength = 0.1f;
	cfg.aoStrengthOverridden = true;
	REQUIRE(applySceneDefaults(cfg, {sourceOf(fullBlock())}).has_value());
	CHECK(cfg.exposure == doctest::Approx(2.0f));
	CHECK(cfg.aoStrength == doctest::Approx(0.1f));
	// 反向半边：标志为假时同一条 sidecar 就把两枚都改掉（否则"恒不生效"冒充"尊重标志"）
	SceneConfig loose = defaultSceneConfig();
	REQUIRE(applySceneDefaults(loose, {sourceOf(fullBlock())}).has_value());
	CHECK(loose.exposure == doctest::Approx(3.25f));
	CHECK(loose.aoStrength == doctest::Approx(0.875f));
}

// ═══════════════════════════════════════════════════════════════════════════
// 坑①：environment.enabled 是派生量
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("sidecar 的 environment 没有任何天空来源（只有 intensity）⟹ enabled 仍 false") {
	// 变异红线 7/9：把 enabled 判据写成"有块就 true"，本用例红。症状 = main 拿空路径建 cubemap。
	SceneConfig cfg = defaultSceneConfig();
	SceneDefaults s;
	SceneEnvironmentDefaults env;
	env.intensity = 1.5f;
	s.environment = env;
	REQUIRE(applySceneDefaults(cfg, {sourceOf(std::move(s))}).has_value());
	CHECK(cfg.environment.intensity == doctest::Approx(1.5f));  // 值并进来了
	CHECK_FALSE(cfg.environment.enabled);                        // 但没有可加载的天空
}

TEST_CASE("三种来源各能打开 enabled：hdr / dir / faces（三条件各钉一条正向）") {
	// 变异红线 9：hasEnvSource 的三个条件漏任一支 → 对应那条红。
	auto envWith = [](auto&&... setup) {
		SceneDefaults s;
		SceneEnvironmentDefaults env;
		(setup(env), ...);
		s.environment = env;
		return s;
	};
	{  // 只给 hdr
		SceneConfig cfg = defaultSceneConfig();
		REQUIRE(applySceneDefaults(cfg,
			{sourceOf(envWith([](SceneEnvironmentDefaults& e) { e.hdr = "env/x.hdr"; }))})
			.has_value());
		CHECK(cfg.environment.enabled);
	}
	{  // 只给 dir（hdr 缺席 = 回落 faces 路径的合法形态）
		SceneConfig cfg = defaultSceneConfig();
		REQUIRE(applySceneDefaults(cfg,
			{sourceOf(envWith([](SceneEnvironmentDefaults& e) { e.dir = "skybox/y"; }))})
			.has_value());
		CHECK(cfg.environment.enabled);
	}
	{  // 只给 faces（六面名）
		SceneConfig cfg = defaultSceneConfig();
		REQUIRE(applySceneDefaults(cfg,
			{sourceOf(envWith([](SceneEnvironmentDefaults& e) {
				 e.faces = std::array<std::string, 6>{"a", "b", "c", "d", "e", "f"};
			 }))})
			.has_value());
		CHECK(cfg.environment.enabled);
	}
	{  // 显式空串不算来源（"写了但没值"与"没写"在这里同果，且都是关）
		SceneConfig cfg = defaultSceneConfig();
		REQUIRE(applySceneDefaults(cfg,
			{sourceOf(envWith([](SceneEnvironmentDefaults& e) { e.hdr = ""; e.dir = ""; }))})
			.has_value());
		CHECK_FALSE(cfg.environment.enabled);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 坑②：lights[0] 同步（正反两例）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("全局没写 light/lights ⟹ sidecar 的 light 同步进 lights[0]（注册灯读的就是那格）") {
	// 变异红线 8 的删除半边。这是最容易漏的坑：只改 cfg.light ⟹ 场景里仍是解析器默认的
	// `Light{intensity=3}` 那盏灯，而日志与配置都显示"应用了 sidecar light"（配置写了、没人读）。
	// ⚠ **前提守卫的形态**（实测纠正过一次）：回落合成 `[light]` 住在 `parseLights`，
	//   `defaultSceneConfig()` 的 lights 是**空**的 —— 生产路径（loadSceneConfig）必有 1 格，
	//   所以这里照解析器的写法自己铺一格，而不是假定 default 就有（铺错 = 断言跑在
	//   生产里不存在的形态上）。
	SceneConfig cfg = defaultSceneConfig();
	cfg.lights = {cfg.light};          // 解析器的回落形态（判据本体在 test_scene_config 的 lights 组）
	REQUIRE_FALSE(cfg.lightsOverridden);
	REQUIRE_FALSE(cfg.lightOverridden);
	REQUIRE(applySceneDefaults(cfg, {sourceOf(fullBlock())}).has_value());
	REQUIRE(cfg.lights.size() == 1);
	CHECK(cfg.lights[0].intensity == doctest::Approx(42.0f));
	CHECK(cfg.lights[0].direction == glm::vec3(0.1f, -1.0f, 0.2f));
	CHECK(cfg.lights[0].color == glm::vec3(0.2f, 0.3f, 0.4f));
	CHECK(cfg.lights[0].ambient == glm::vec3(0.01f, 0.02f, 0.03f));
	CHECK(cfg.lights[0].index == 0u);   // index 契约：0 = 主光（写 scene data 头单灯）
	CHECK(cfg.lights[0].type == 0u);    // 定向（sidecar 本批不表态灯型）
	// 反向半边：lights 本来是空的（defaultSceneConfig 的形态）⟹ 同步这一句**不该**凭空造一格
	SceneConfig empty = defaultSceneConfig();
	REQUIRE(empty.lights.empty());
	REQUIRE(applySceneDefaults(empty, {sourceOf(fullBlock())}).has_value());
	CHECK(empty.lights.empty());        // 不新增（注册侧的"保证非空"是解析器的职责，不是这里的）
	CHECK(empty.light.intensity == doctest::Approx(42.0f));  // cfg.light 照旧被改写
}

TEST_CASE("全局写了 lights（含多灯）⟹ lights 一格都不许被 sidecar 改") {
	// 变异红线 8 的放宽半边：同步条件若写成"总是同步"或"不看 lightsOverridden"，本用例红。
	SceneConfig cfg = defaultSceneConfig();
	Light main;
	main.intensity = 1.0f;
	main.direction = glm::vec3{0.0f, -1.0f, 0.0f};
	Light point;
	point.index = 1;
	point.type = 1;
	point.intensity = 9.0f;
	point.position = glm::dvec3{1.0, 2.0, 3.0};
	cfg.lights = {main, point};
	cfg.lightsOverridden = true;  // 用户显式写了 lights 数组
	REQUIRE(applySceneDefaults(cfg, {sourceOf(fullBlock())}).has_value());
	REQUIRE(cfg.lights.size() == 2);
	CHECK(cfg.lights[0].intensity == doctest::Approx(1.0f));
	CHECK(cfg.lights[0].direction == glm::vec3(0.0f, -1.0f, 0.0f));
	CHECK(cfg.lights[1].type == 1u);
	CHECK(cfg.lights[1].position == glm::dvec3(1.0, 2.0, 3.0));
	// 而 cfg.light 也没被动（合并条件是「既没 light 也没 lights」）
	CHECK(cfg.light.intensity == doctest::Approx(defaultSceneConfig().light.intensity));
	// 其余块不受这条条件牵连（点光数组留全局 = 下一批，本批 sidecar 没有 lights）
	CHECK(cfg.exposure == doctest::Approx(3.25f));
}

}  // namespace Knodax
