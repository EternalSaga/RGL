// test_world_unit_scale.cppm —— 世界单位 = 米 的**尺度正锚**（2026-11-17，`docs/world_units_plan.md` §4.5）
//
// ## 为什么存在（这批的"防止再被缩回去"那一半）
//
// 立项动因不是洁癖，是**三处口径互相矛盾而没人发现**：`tMin` 注释写 1mm 实际 10 cm、
// 近平面下限写 5 cm 实际 5 m、`kShadowDepthBiasWorld` 写"米"实际 58.5 cm —— 全靠人肉读
// 注释才发现，而注释本身可以是假的。所以本文件立的判据必须是**数值**不是文字。
//
// ## 为什么住在 rlbase 可测层（不进 `TEST_SUITE("gpu")`）
//
// 分流判据 = 「需不需要一个 VkDevice 才能跑」= **不需要**。
// 运行时 `SceneBounds.radius` 要 GPU + 全量装配（`boundsSystem` 吃 registry），那半边的实测
// 落点是 `docs/world_units_plan.md` §6 的读数表，不在这里。这里量的是**同一件事的因侧**：
// 出厂 sidecar 声明的 `bounds.radius`（loader 世界聚合球，明写不含 entity scale / unitScale）
// 与 `asset.unitScale` 的乘积 —— 它就是运行时半径的闭式解，两者按构造相等。
//
// 🔴 **判据的失效形态设计**：如果有人把 `unitScale` 写回 `0.01`（= 把世界偷偷缩成 1:100 微缩），
//    `116.26 × 0.01 = 1.16` 会**掉出米制区间** [50, 500] ⟹ 本条当场红。
//    这就是"测试红，而不是又靠人肉发现"（plan §4.5 原话）的具体载体。
//    反向也钉：把 `bounds.radius` 改小/改成 1.16 那一类"已经是微缩后的数"同样出区间。
//
// ## 为什么顺手把 `hitdist_meter_scale` 也钉进来（跨文件耦合的机器判据）
//
// `rtgi.denoise.hitdist_meter_scale` 与 `asset.unitScale` 是**同一个事实（这个世界的引擎单位
// 有多长）的两次声明**：世界归一到米之后两者都必须是 1.0，**任一侧单独漂 = 抵消叠两次或没抵消**，
// 画面上只表现出去噪权重分布不对（`h` 大面积饱和或压到次正规），极难归因。
// 这对耦合原本**写不出断言**（一侧是资产元数据、一侧是运行配置，跨文件）—— 本文件就是把它
// 写成断言的那一步：两个出厂文件都读进来，按同一个"引擎单位/真实米"的定义对账。

module;
#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <regex>
#include <string>
#include <string_view>

export module test_world_unit_scale;

import asset_profile;  // loadAssetProfile（出厂 sidecar 的解析入口，与本文件同层）
import rlstd;

namespace RGL {
namespace {

/// 测试从**仓库根**跑（`just test` 的既有事实，同 test_asset_profile 的出厂草稿用例），
/// 所以这些相对路径就是仓库里的位置。文件缺失 = 响亮红（判据不存在不许静默通过）。
[[nodiscard]] std::string readRepoFile(const std::filesystem::path& p)
{
	REQUIRE(std::filesystem::exists(p));
	std::ifstream in(p);
	REQUIRE(in.is_open());
	return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/// 从 lua 文本里抠一枚**数值**键（`key = 1.0,`）。只服务"读一个标量出来对账"，
/// 不是 lua 解析器 —— 抠不到就返回 nullopt，由调用侧 REQUIRE 出声（键被删 = 耦合断了，
/// 那正是要抓的形态之一，不许当成"没写=用默认"糊过去）。
/// 临时 lua sidecar（构造写盘、析构删除）。本仓约定 = **每测试文件自带** helper，
/// 不抽 test_support（`test_asset_profile`/`test_scene_config` 等十几份同款先例）。
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path()
	        / ("rgl_wus_" + std::string(tag) + ".lua")) {  // 前缀与别的文件隔开 = 不互相踩踏
		std::ofstream out(path_);
		REQUIRE(out.is_open());
		out << body;
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	[[nodiscard]] std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

[[nodiscard]] std::optional<double> luaNumber(std::string_view text, std::string_view key)
{
	const std::string pat =
		std::string(R"((?:^|[\s{,]))") + std::string(key) + R"(\s*=\s*(-?[0-9]*\.?[0-9]+))";
	const std::regex re(pat);
	std::smatch m;
	const std::string s(text);
	if (!std::regex_search(s, m, re))
		return {};
	return std::stod(m[1]);
}

}  // namespace

TEST_CASE("尺度正锚①：出厂 sidecar 的 unitScale = 1.0（把世界写回 1:100 微缩 ⟹ 这条红）") {
	const auto r = loadAssetProfile("assets/bistro_exterior.rgl.lua");
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	CHECK((*r)->asset.unitScale == 1.0f);
	// 🔴 逃生口本身还在（plan §2.2 的硬约束：不许删键、不许提成全局常数）。
	//    这条钉的是**能力**不是**取值**：缺省 1.0 由「空表 = 1.0f」那条用例守，
	//    恒等早退由 applyUnitScale 那组守；这里只保证键与语义没被顺手删掉。
	const std::string sidecar = readRepoFile("assets/bistro_exterior.rgl.lua");
	CHECK(sidecar.find("unitScale") != std::string::npos);
	CHECK(sidecar.find("1.0") != std::string::npos);
}

TEST_CASE("尺度正锚②：出厂场景世界半径落在**米制区间** [50, 500]（闭式 = sidecar 两枚之积）") {
	// 运行时 SceneBounds.radius 要 GPU；这里吃它的闭式解 = loader 聚合半径 × unitScale
	// （sidecar `bounds` 明写"不含 entity scale"，entities[].scale 出厂缺省 1.0）。
	const auto r = loadAssetProfile("assets/bistro_exterior.rgl.lua");
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	REQUIRE((*r)->asset.bounds.has_value());
	const double radius = static_cast<double>((*r)->asset.bounds->radius)
	                      * static_cast<double>((*r)->asset.unitScale);

	// 区间下界 50 m：一个"街区级"场景不该比这更小（旧微缩世界的 1.16 会掉到这里面 ⟹ 红）。
	// 区间上界 500 m：超过就该怀疑单位又反了（把米当毫米、或 node scale 没吃到）。
	// 实测依据（plan §1）：glb 顶点包围盒 10860×11526×3193，根节点自带 scale 0.016
	//   ⟹ 节点缩放后 174×184×51，与 Bistro 街区约 200 m 相符；包围球半径 116.26。
	CHECK(radius >= 50.0);
	CHECK(radius <= 500.0);
	// 逐位钉一下"确实归一到了米"这个具体读数，而不是只落在一个宽区间里：
	// 区间判据防"漂 100 倍"，这条防"被人随手改成另一个看着也合理的数"。
	CHECK(radius == doctest::Approx(116.26).epsilon(1e-6));
}

TEST_CASE("尺度耦合：hitdist_meter_scale 与 asset.unitScale 是同一事实，出厂两侧必须同为 1.0") {
	// 为什么这条值得存在：两枚键分属两个文件（资产元数据 / 运行配置），谁单独漂都不会有
	// 编译或启动错误，画面上只表现成去噪权重不对 —— 原本"写不出断言"，这里就是把它写出来。
	const double unitScale = [] {
		const auto r = loadAssetProfile("assets/bistro_exterior.rgl.lua");
		REQUIRE(r.has_value());
		REQUIRE(r->has_value());
		return static_cast<double>((*r)->asset.unitScale);
	}();
	const std::string runtime = readRepoFile("configs/runtime.lua");
	const auto meterScale = luaNumber(runtime, "hitdist_meter_scale");
	// 🔴 键不许被删：删了 = 配置侧回落到 C++ 成员默认，而"默认是什么"这件事在文本里查不到，
	//    本条就退化成恒真。缺键直接红，让删键的人必须正面处理。
	REQUIRE(meterScale.has_value());

	// 定义式对账：s 的语义 = 引擎单位 / 真实米，而 unitScale 的语义 = 资产单位 → 米的修正。
	// 出厂资产已是米制（unitScale = 1）⟹ 世界 1 单位 = 1 米 ⟹ s 必须同为 1。
	CHECK(*meterScale == doctest::Approx(unitScale));
	CHECK(*meterScale == doctest::Approx(1.0));

	// C++ 回落默认与出厂 lua 同数由 test_scene_config 的「出厂 lua == 空配置」守（不重复）。
}

TEST_CASE("尺度红线：不许把 0.01 提成全局常数 / 不许有第二份世界比例真相源") {
	// 逃生口一旦变成全局常数，"别的模型是厘米资产"就没法表达（plan §2.2 明令禁止的形态）。
	// 判法：全仓 .cpp/.cppm 里不许出现一枚叫"世界比例/unit scale"的全局常数（0.01 那种）。
	// 刻意只扫 base/gfx/scene/frame/app 五层源码、只认**命名**形态：注释与 lua 数据档里出现
	// 0.01 是合法的（历史读数、别的资产），所以不做全文 grep —— 全文 grep 会把历史注释
	// 全判成违规，那种判据一周内就会被绕过或删掉。
	// 刻意只扫 rgl/ 下的 .cppm/.cpp、只认**命名声明**形态：注释与 lua 数据档里出现 0.01 是
	// 合法的（历史读数、别的资产的 unitScale），全文 grep 会把历史注释全判成违规——
	// 那种判据一周内就会被绕过或删掉。
	const std::filesystem::path root("rgl");
	REQUIRE(std::filesystem::exists(root));
	int scanned = 0;
	std::string offenders;
	// 命中的是"看起来像全局比例常数"的**声明**（constexpr/const + 名字含 unit/world/scale + 赋 0.01）
	const std::regex badDecl(
		R"(((constexpr|const)[^;\n]*)\b[a-zA-Z_]*(unit|world)[a-zA-Z_]*[sS]cale[a-zA-Z_]*\s*=\s*0\.01f?\s*;)");
	for (const auto& e : std::filesystem::recursive_directory_iterator(root)) {
		if (!e.is_regular_file())
			continue;
		const std::string ext = e.path().extension().string();
		if (ext != ".cppm" && ext != ".cpp")
			continue;
		++scanned;
		const std::string text = readRepoFile(e.path());
		std::smatch m;
		if (std::regex_search(text, m, badDecl))
			offenders += e.path().string() + " [" + m[0].str() + "]\n";
	}
	CHECK(scanned > 100);  // 没扫到东西 = 判据是空的（假绿的一种，必须自己出声）
	CHECK(offenders.empty());
}

TEST_CASE("逃生口可用（验收 5 的最小验证）：同一份 sidecar 只改 unitScale 就回到 1:100 微缩世界") {
	// 这条要证的是**能力**，不是取值：引擎按米制假设之后，单个模型仍能做自己的单位修正，
	// 不改引擎一行代码。刻意不要求截图（任务书口径）—— sidecar 装载 + 两次读数的比值
	// 就已经是"世界尺度由这一枚键决定"的闭环证明。
	// 把出厂 sidecar 原样读进来 → 沙箱里写一份**只把 unitScale 改成 0.01** 的副本。
	// 不手抄文件内容（手抄 = 第二份真相，出厂 sidecar 一改这里就假绿），而是真读真写。
	const std::string factory = readRepoFile("assets/bistro_exterior.rgl.lua");
	REQUIRE(factory.find("unitScale = 1.0") != std::string::npos);
	std::string shrunk = factory;
	const auto pos = shrunk.find("unitScale = 1.0");
	REQUIRE(pos != std::string::npos);
	shrunk.replace(pos, std::string("unitScale = 1.0").size(), "unitScale = 0.01");

	TempLua f("worldunits_escape_hatch", shrunk);
	const auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());  // 副本装载期无错（值域/类型都对，0.01 是合法逃生口档）
	const double escapeRadius = static_cast<double>((*r)->asset.bounds->radius)
	                          * static_cast<double>((*r)->asset.unitScale);

	// 出厂（1.0）那一侧的同一算式：
	const auto r0 = loadAssetProfile("assets/bistro_exterior.rgl.lua");
	REQUIRE(r0.has_value());
	REQUIRE(r0->has_value());
	const double factoryRadius = static_cast<double>((*r0)->asset.bounds->radius)
	                           * static_cast<double>((*r0)->asset.unitScale);

	// 🔴 判据：只改这一枚键 ⟹ 世界尺度回到 1/100（= 立项时那个"1 单位 ≈ 100 m"的微缩世界）。
	//    比值 = 100，但**不能用 1e-9 级精度去钉**：0.01 在二进制里不可精确表示，
	//    `radius(float) × 0.01f` 会舍一次（实测相对差 ~4e-8），这属于 float 的表示误差，
	//    不是"没乘"。容差取 1e-6：仍能抓住任何真实的"没乘/乘错档"（那是 100 倍的差）。
	CHECK(factoryRadius / escapeRadius == doctest::Approx(100.0).epsilon(1e-6));
	// 而且微缩那一侧**掉出米制区间**（= 正锚②为什么能拦住写回 0.01：不是靠巧合，
	// 是因为 1.1626 在物理上就不是一个"街区"的尺寸）。
	CHECK(escapeRadius < 50.0);
	// 逃生口不能顺手污染别的键（同一份文本只动了一处）。
	CHECK((*r)->asset.primCount == (*r0)->asset.primCount);
	CHECK((*r)->materials.size() == (*r0)->materials.size());
	CHECK(*(*r)->pack.mustL0Diag == *(*r0)->pack.mustL0Diag);
}

// 变异红线（本机实测）：`rtgi_probe.comp.slang::kProbeTMin → 0.001` ⟹ 本用例红（FAIL 点名
// file::name）；`ecs_impl.cppm::kNearFloorRadii → 0.05f` ⟹ 红；两处还原 ⟹ 绿。
TEST_CASE("尺度正锚②：自交地板族 = 0.1 m、近平面下限 = 0.043R（写回 1 mm / 5 cm 会红）") {
	// 期望值出处 = **实测**（`docs/world_units_plan.md` §6.3）：1 mm / 5 cm 会让 174 m 场景的
	// GI 自交 + 深度精度掉 100 倍（W 进尾前 dcr 0.0202→0.0048，交付面 0.0182→0.0021）；
	// 恢复 10 cm / 5 m 后逐项回到基线。这不是"风格选择"，是这套渲染器的调参基准。
	// 判据形态 = 源树锚：shader 常量没有 C++ 符号可链，只能读源文本；读不到 = 红（不许静默）。
	struct Site { const char* file; const char* name; };
	const Site sites[] = {
		{"rgl/shaders/rtgi_probe.comp.slang",      "kProbeTMin"},
		{"rgl/shaders/rtgi_probe_grid.comp.slang", "kGridTMin"},
		{"rgl/shaders/rtgi_skynee.comp.slang",     "kNeeTMin"},
		{"rgl/shaders/restir_init.comp.slang",     "kTraceTMin"},
		{"rgl/shaders/restir_resolve.comp.slang",  "kNeeTMin"},
		{"rgl/shaders/restir_resolve.comp.slang",  "kFinalVisTMin"},
		{"rgl/shaders/rtgi_trace.comp.slang",      "kTraceTMin"},
		{"rgl/shaders/ddgi_trace.comp.slang",      "kTraceTMin"},
		{"rgl/shaders/ddgi_relocate.comp.slang",   "kRelocateTMin"},
	};
	for (const auto& s : sites) {
		const std::string text = readRepoFile(s.file);
		const std::regex re(std::string(R"(\b)") + s.name + R"(\s*=\s*([0-9]*\.?[0-9]+))");
		std::smatch m;
		if (!std::regex_search(text, m, re))
			FAIL("源树里找不到 " << s.file << "::" << s.name);
		const double v = std::stod(m[1]);
		// 应为 0.1 m；1 mm 会自交（W 进尾前 dcr −76%、交付面 −88%），实测见 plan §6.3。
		if (v != doctest::Approx(0.1).epsilon(1e-9))
			FAIL(s.file << "::" << s.name << " = " << v << "（应为 0.1 m）");
	}
	// 近平面下限：场景半径比例，bistro 上 = 5 m。写死 5.0 会让小场景 near>far；
	// 写回 0.05 会让深度精度掉 100 倍（实测交付面 dcr −88%）。
	const std::string ecs = readRepoFile("rgl/frame/ecs_impl.cppm");
	CHECK(ecs.find("kNearFloorRadii = 0.043f") != std::string::npos);
}

}  // namespace RGL
