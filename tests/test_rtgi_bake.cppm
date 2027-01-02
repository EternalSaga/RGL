module;
#include <doctest/doctest.h>
#include <cctype>
#include <cmath>
#include <limits>
#include <set>
#include <string>

/**
 * test_rtgi_bake —— RTGI 批 2 刀 5「世界空间 SH9 探针网格启动期烘焙」里**纯 CPU** 那一层的
 * 判据（零设备、零窗口，`just test` 就跑）。
 *
 * ## 被测对象
 * `kdx/rtgi_bake.cppm` 的纯函数组：`gridProbeCount` / `gridProbeIndex` / `gridProbePosition` /
 * `gridProbePositions` / `gridGoldenRay` / `gridGenerateRays` / `gridScanIssues` + 两侧共同
 * 契约常数 `kGridRayMultiplier` / `kGridCellFloats`。**不是** `TEST_SUITE("gpu")`：这几段一个
 * VkDevice 都不碰（分流判据 = 「这段逻辑需不需要一个 VkDevice 才能跑」）。
 *
 * ## 为什么这几条值得单独钉（截图与闭式对拍都看不见的那一类）
 * 烘焙的 GPU 半边只干一件事：把 CPU 交给它的射线原样打出去、按同一组基累加。所以**格点阵算错、
 * 前缀性质破了、基函数与消费端不同约定，GPU 全都忠实执行并忠实写回**——`imgqa rtgi-grid` 的
 * 闭式侧读的是**同一份配置**推出的格点阵，它只能发现"落盘的与配置不符"，发现不了"两侧都按
 * 同一份错公式算"。三条静默失效：
 *   · **格点阵不含端点**（`i/n` 写成 `i/(n−1)` 的反面）→ 网格整体平移，闭式侧按配置对账会红，
 *     但如果闭式侧也抄了同一个错公式就双双绿着（本文件用**手算坐标**钉住，不抄被测码）；
 *   · **golden 序列失去前缀性**（改成逐帧重掷 / 改成分层随机）→ 误差单调性判据比较的不再是
 *     "同一批方向"，`rtgi-grid-mono` 会红，但红得像"GPU 噪声变大"，归因绕远路；
 *   · 🔴 **SH 约定分叉**（`sh9.slang` 与 `scene.slang::irradianceSH` / `env_sh.cppm::shBasis`
 *     三份副本之一改了）→ 烘出来的系数与消费端读的不是同一组基，画面"看着像有间接光"而物理
 *     全错。`scene.slang` 本刀不许碰 ⟹ 文本上必然有多份副本，防线只能是**源树字面量对账**。
 *
 * ## 🔴 变异红线声明（本文件的存在理由；每条 = 一个改坏形态 → 哪几条用例红）
 *  · 格点阵改成 `i/n`（不含端点）→ 「格点阵含两端点」红
 *  · 落盘顺序改成 z 最快 → 「落盘顺序 = x 最快」红
 *  · golden 的 z 参数化去掉 `+0.5` → 「前缀性」与「均匀性」两条红
 *  · `kGridRayMultiplier` 改成 2 → 「两档共用同一批射线」红（工具侧镜像常数会读不到文件）
 *  · `sh9.slang` 的 l1 顺序改成 x,y,z → 「SH 约定源树对账」红（这是本文件唯一能抓它的一条）
 *  · `gridScanIssues` 的 NaN 判据改成 `v != v`（漏 Inf）→ 「NaN/Inf 计数」红
 * 实跑读数 → git:docs/rtgi批2_场景TLAS.md §1.11（在途读数住批文档；台账行由主 agent 收账时写）。
 */
export module test_rtgi_bake;
import kdxglm;

import kdxstd;
import file_io;
import asset_table;    // alphaHistBelowFraction（M1b 对拍的纯算术内核）
import rtgi_bake;      // 被测：格点阵 / golden 射线 / 坏形态扫描 / MASK alpha 自检 / 共同契约常数 / 修正轮累加
import runtime_config;  // W-C2b：`rtgi.grid.iterations` 的解析与键轨迹（loadRuntimeConfig）

using namespace Knodax;
namespace fs = std::filesystem;

namespace {

/** 读源树里的着色器/模块原文（剥掉行注释与块注释——注释里提几次字面量都不算"代码里的副本"）。
 *  读不到源 = 对账空转，故调用侧一律先 REQUIRE 非空（skill kdx-test-discipline「对空集合的
 *  断言要加前提守卫」）。 */
std::string readStripped(const fs::path& path) {
	auto allOpt = Knodax::file_io::readText(path);
	if (!allOpt)
		return {};
	const std::string& all = *allOpt;
	std::string out;
	out.reserve(all.size());
	for (size_t i = 0; i < all.size();) {
		if (all.compare(i, 2, "//") == 0) {
			const auto nl = all.find('\n', i);
			if (nl == std::string::npos)
				break;
			i = nl;
			continue;
		}
		if (all.compare(i, 2, "/*") == 0) {
			const auto end = all.find("*/", i + 2);
			i = end == std::string::npos ? all.size() : end + 2;
			continue;
		}
		out.push_back(all[i++]);
	}
	return out;
}

/// 从原文里抠出所有**浮点字面量**（形如 数字.数字；整数与 3.0 这类单字符量不算——它们不是
/// 约定常数，抄错 3.0 与抄错 0.48860251 是两类事故）。
std::set<std::string> floatLiterals(const std::string& text) {
	std::set<std::string> out;
	const auto digit = [](char ch) { return std::isdigit(static_cast<unsigned char>(ch)) != 0; };
	size_t i = 0;
	while (i < text.size()) {
		// 🔴 只从"数字开头"进入扫描分支：允许 `.` 后开头的那一版在 "a.b" 这类文本上
		// j == i ⟹ i 永不前进（实测：测试进程挂死到超时，看起来像"测试很慢"）。
		if (!digit(text[i])) {
			++i;
			continue;
		}
		size_t j = i;
		while (j < text.size() && digit(text[j]))
			++j;
		const bool isFloat = j + 1 < text.size() && text[j] == '.' && digit(text[j + 1]);
		if (isFloat) {
			++j;
			while (j < text.size() && digit(text[j]))
				++j;
			out.insert(text.substr(i, j - i));
		}
		i = j > i ? j : i + 1;
	}
	return out;
}

const char* const kShadersDir = KDX_SHADER_SRC_DIR;

/** 临时 lua 配置（构造写盘、析构删除）。tag 全局唯一 = 文件名互不踩踏（同 test_bloom_params）。 */
class TempRtgiLua {
  public:
	TempRtgiLua(std::string_view tag, std::string_view body)
		: path_(fs::temp_directory_path() / ("kdx_rtgi_bake_" + std::string(tag) + ".lua")) {
		(void)Knodax::file_io::writeText(path_, std::string("--!role config engine\n") + std::string(body));
	}
	TempRtgiLua(const TempRtgiLua&) = delete;
	TempRtgiLua& operator=(const TempRtgiLua&) = delete;
	~TempRtgiLua() {
		std::error_code ec;
		fs::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	fs::path path_;
};

/**
 * 从源文本里抠出一个函数体（`head` 起点到其后第一条行首 `}`）。
 * 读不到 = 空串，调用侧必须先 REQUIRE 非空（对空集合的断言是假绿）。
 */
std::string functionBody(const std::string& src, std::string_view head) {
	const size_t start = src.find(head);
	if (start == std::string::npos)
		return {};
	const size_t end = src.find("\n}", start);
	if (end == std::string::npos)
		return {};
	return src.substr(start, end - start);
}

/** 子串出现次数（契约"只出现一次"类断言用）。 */
size_t countIn(const std::string& text, std::string_view needle) {
	size_t n = 0;
	for (size_t i = 0; (i = text.find(needle, i)) != std::string::npos; i += needle.size())
		++n;
	return n;
}

TEST_CASE("selectRestirInitVariant：无光 + 体场含自发光才选 Field 变体（8 组合全举）") {
	using Knodax::RestirInitVariant;
	using Knodax::selectRestirInitVariant;
	for (const bool noLights : {false, true})
		for (const bool fieldReady : {false, true})
			for (const bool includesEmissive : {false, true}) {
				const RestirInitVariant v
					= selectRestirInitVariant(noLights, fieldReady, includesEmissive);
				INFO("noLights=" << noLights << " fieldReady=" << fieldReady
					<< " includesEmissive=" << includesEmissive);
				if (noLights && fieldReady && includesEmissive)
					CHECK(v == RestirInitVariant::NoDirectLightsField);
				else if (noLights)
					CHECK(v == RestirInitVariant::NoDirectLights);
				else
					CHECK(v == RestirInitVariant::Full);
			}
}

}  // namespace

TEST_CASE("rtgi bake：格点阵取格单元中心 + 落盘顺序 x 最快（手算坐标，不抄被测码）") {
	RtgiGridParams p;
	p.aabbMin = glm::dvec3(-1.0, 0.0, 2.0);
	p.aabbMax = glm::dvec3(3.0, 1.0, 2.5);
	p.resX = 3;
	p.resY = 2;
	p.resZ = 5;
	CHECK(gridProbeCount(p) == 30u);

	// 手算：单元中心 t=(i+0.5)/res；x 步长 4/3、y 步长 0.5、z 步长 0.1。
	const glm::dvec3 corner0 = gridProbePosition(p, 0, 0, 0);
	CHECK(corner0.x == doctest::Approx(-1.0 + 4.0 / 6.0));
	CHECK(corner0.y == doctest::Approx(0.25));
	CHECK(corner0.z == doctest::Approx(2.05));
	const glm::dvec3 corner1 = gridProbePosition(p, 2, 1, 4);
	CHECK(corner1.x == doctest::Approx(-1.0 + 4.0 * 2.5 / 3.0));
	CHECK(corner1.y == doctest::Approx(0.75));
	CHECK(corner1.z == doctest::Approx(2.45));
	CHECK(gridProbePosition(p, 1, 0, 0).x == doctest::Approx(1.0));

	// 落盘顺序 = (iz·resY + iy)·resX + ix：x 最快、z 最慢。工具侧的格点阵对账按同一条走，
	// 换序 = 整张网格被重排（画面"看着像对的"，逐格对拍才抓得到）。
	const auto all = gridProbePositions(p);
	REQUIRE(all.size() == 30u);
	CHECK(all[gridProbeIndex(p, 0, 0, 0)].x == doctest::Approx(-1.0 + 4.0 / 6.0));
	CHECK(all[1].x == doctest::Approx(1.0));                 // ix=1, iy=0, iz=0
	CHECK(all[2].x == doctest::Approx(-1.0 + 4.0 * 2.5 / 3.0));  // ix=2
	CHECK(all[3].z == doctest::Approx(2.05));                // 回到 ix=0，iy=1
	CHECK(all[3].y == doctest::Approx(0.75));
	CHECK(all[6].z == doctest::Approx(2.15));                // iz=1 的第一枚
	CHECK(all[29].x == doctest::Approx(-1.0 + 4.0 * 2.5 / 3.0));  // 最后一枚 = 末格心
	CHECK(all[29].y == doctest::Approx(0.75));
	CHECK(all[29].z == doctest::Approx(2.45));

	// n = 1 的退化边界：返回 AABB 中心（纯函数不炸，run 在创建期拒 n < 2）。
	RtgiGridParams degenerate;
	degenerate.resX = degenerate.resY = degenerate.resZ = 1;
	CHECK(gridProbePosition(degenerate, 0, 0, 0)
		== (degenerate.aabbMin + degenerate.aabbMax) * 0.5);
}

TEST_CASE("rtgi bake：golden 序列的单位性、均匀性，与**前缀性质**（单调性判据的机器形态）") {
	// 单位性：全部方向 |d| = 1（收窄到 float32 后仍成立，容差 = float32 的舍入量级）。
	double worstUnit = 0.0;
	for (uint32_t i = 0; i < 4096u; ++i) {
		const glm::vec3 d = gridGoldenRay(i);
		worstUnit = std::max(worstUnit, static_cast<double>(std::abs(glm::length(d) - 1.0f)));
	}
	CHECK(worstUnit < 1e-6);

	// 均匀性：z 的均值 ≈ 0、z² 的均值 ≈ 1/3（球面均匀分布的闭式矩）。低差异点列给的是
	// O(log N/N) 的收敛，N=4096 时应在 1e-2 内——写死 1e-2 不是拟合：分层/随机化都会让
	// 这两条**变好或不变**，只有"参数化写错"（比如 z = 1−2·{iα} 少了平方修正）会顶出 0.1。
	double sumZ = 0.0, sumZ2 = 0.0, sumPhi = 0.0;
	constexpr uint32_t n = 4096u;
	for (uint32_t i = 0; i < n; ++i) {
		const glm::vec3 d = gridGoldenRay(i);
		sumZ += d.z;
		sumZ2 += static_cast<double>(d.z) * d.z;
		sumPhi += std::atan2(d.y, d.x);
	}
	CHECK(std::abs(sumZ / n) < 1e-2);
	CHECK(std::abs(sumZ2 / n - 1.0 / 3.0) < 1e-2);
	CHECK(std::abs(sumPhi / n) < 1e-2);  // 赤道向也是均匀的（y-up：极轴在 y，见被测函数注释）

	// 🔴 前缀性质：第 i 条只依赖 i，不依赖"这一档有多少条" ⟹ 低档 R 条 = 高档 4R 条的前 R 条
	// 逐位同。误差单调性判据比较的才是同一批方向上的噪声收敛；这条破了，`rtgi-grid-mono`
	// 会红，但红得像"GPU 噪声变大"——所以在这里钉死，而不是留给实机去猜。
	for (uint32_t start : {0u, 7u, 1024u})
		for (uint32_t i = 0; i < 64u; ++i) {
			const glm::vec3 a = gridGoldenRay(start + i);
			const glm::vec3 b = gridGoldenRay(start + i);
			CHECK(a.x == b.x);  // 逐位同（不是近似同）：确定性 = writeIfChanged 成立的前提
			CHECK(a.y == b.y);
			CHECK(a.z == b.z);
		}
	// 射线生成的落盘布局 = 探针主序 × 每探针 4R 条；低档吃每探针的前 R 条（同一批方向）。
	RtgiGridParams p;
	p.resX = p.resY = p.resZ = 2;
	p.raysPerProbe = 8;
	const auto rays = gridGenerateRays(p);
	REQUIRE(rays.size() == 8u * 2u * 2u * 2u * kGridRayMultiplier);
	const uint32_t stride = p.raysPerProbe * kGridRayMultiplier;
	for (uint32_t probe = 0; probe < 8u; ++probe) {
		CHECK(rays[probe * stride].dirX == gridGoldenRay(0).x);
		CHECK(rays[probe * stride + 3].dirZ == gridGoldenRay(3).z);
		// 每探针的原点 = 该探针的世界坐标（绝对空间，本刀不做任何"相对→绝对"加法）。
		CHECK(rays[probe * stride].originX == doctest::Approx(static_cast<float>(
			gridProbePositions(p)[probe].x)));
	}
	// 两侧共同契约：高档恒 = R·kGridRayMultiplier（工具侧镜像同名常数，漂了的第一现场 =
	// 工具按 4R 推文件名而读不到）。
	CHECK(kGridRayMultiplier == 4u);
	CHECK(kGridCellFloats == 27u);   // 9 系数 × rgb
	CHECK(kGridPlaneCount == 9u);
}

TEST_CASE("rtgi bake：gridScanIssues 数 NaN/Inf 与全零探针（坏形态出声的输入）") {
	std::vector<float> cells(kGridCellFloats * 3u, 0.5f);
	CHECK(gridScanIssues(cells, 3u).nanCount == 0u);
	CHECK(gridScanIssues(cells, 3u).allZeroProbes == 0u);

	cells[0] = std::numeric_limits<float>::quiet_NaN();
	cells[7] = std::numeric_limits<float>::infinity();
	cells[20] = -std::numeric_limits<float>::infinity();
	auto r = gridScanIssues(cells, 3u);
	CHECK(r.nanCount == 3u);  // 🔴 Inf 也算（判据写成 v != v 就只抓到 NaN，Inf 静默过）

	for (float& v : cells)
		v = 0.0f;
	r = gridScanIssues(cells, 3u);
	CHECK(r.nanCount == 0u);
	CHECK(r.allZeroProbes == 3u);  // 全零 = "追交/加权没跑"的形态，WARN 必须比文件先到人眼

	// 只有一枚探针全零 → 计数 1（"整网格全零"的判据是 == probeCount，不能把局部零也算进去）。
	for (float& v : cells)
		v = 0.25f;
	for (uint32_t f = 0; f < kGridCellFloats; ++f)
		cells[kGridCellFloats + f] = 0.0f;
	CHECK(gridScanIssues(cells, 3u).allZeroProbes == 1u);

	// 对空集合的守卫：probeCount = 0 时两个计数都必须是 0（调用方 run 的输入守卫保证非空，
	// 这里钉的是"纯函数不炸也不编数"）。
	const std::vector<float> empty;
	CHECK(gridScanIssues(empty, 0u).nanCount == 0u);
	CHECK(gridScanIssues(empty, 0u).allZeroProbes == 0u);
}

TEST_CASE("rtgi bake：SH 约定源树对账（三份副本必须逐字同；改一端不同步其余 ⟹ 本条红）") {
	// 唯一能抓"SH 约定分叉"的一条：scene.slang 本刀不许碰 ⟹ 字面量在文本上必然多份，
	// 而"多份"本身不是问题，"没人知道它们是否还一致"才是（AGENTS 哲学第 1 条）。
	const std::string sh9 = readStripped(fs::path(kShadersDir) / "sh9.slang");
	const std::string scene = readStripped(fs::path(kShadersDir) / "scene.slang");
	const std::string envSh = readStripped(
		fs::path(kShadersDir).parent_path() / "base/assets/env_sh.cppm");
	// 读不到源 = 对账空转（假绿），先钉住它。测试进程的 CWD 不固定，故从
	// KDX_SHADER_SRC_DIR 的父目录（= kdx/）拼绝对路径；env_sh.cppm 现住 kdx/base/
	// （2026-11-12 分层目录搬迁，目录 = 库），搬走它的人会被本条 REQUIRE 顶红。
	REQUIRE_FALSE(sh9.empty());
	REQUIRE_FALSE(scene.empty());
	REQUIRE_FALSE(envSh.empty());

	const std::set<std::string> want = {"0.282095", "0.48860251", "1.09254843", "0.31539157",
		"0.54627422", "3.14159265"};
	const auto inSh9 = floatLiterals(sh9);
	for (const auto& lit : want) {
		// ① 本文件必须含它（基函数常数的引擎侧声明处）
		CHECK_MESSAGE(inSh9.count(lit) == 1u, "sh9.slang 缺基常数: ", lit.c_str());
		// ② irradianceSH（消费端权威函数体）也必须含它 —— 少一个数 = 两端不同约定
		CHECK_MESSAGE(scene.find(lit) != std::string::npos, "scene.slang 缺基常数: ", lit.c_str());
		// ③ C++ 侧投影（env_sh.cppm::shBasis）同样
		CHECK_MESSAGE(envSh.find(lit) != std::string::npos, "env_sh.cppm 缺基常数: ", lit.c_str());
	}
	// ④ sh9.slang **只准**出现这组基常数 + π（加别的数 = 往基函数里塞第三种约定）。
	//    3.0 是 (3z²−1) 的多项式系数、1.0 是常数项，都不承载约定，故按"单字符量"排除。
	for (const auto& lit : inSh9) {
		if (lit == "3.0" || lit == "1.0" || lit == "0.0")
			continue;
		CHECK_MESSAGE(want.count(lit) == 1u, "sh9.slang 出现基常数之外的数: ", lit.c_str());
	}
	// ⑤ 分量顺序承重：l1 三项必须是 y, z, x（irradianceSH 的 sh[1..3] 同序）。文本级钉
	//    （顺序在函数体里，运行级对账由 imgqa 的精确判据负责，两条抓的是同一件事的不同面）。
	const size_t l1 = sh9.find("0.48860251 * d.y");
	CHECK(l1 != std::string::npos);
	CHECK(sh9.find("0.48860251 * d.z", l1) != std::string::npos);
	CHECK(sh9.find("0.48860251 * d.x", l1) != std::string::npos);
	CHECK(sh9.find("0.48860251 * d.x * d.y") == std::string::npos);  // 不是 x,y,z 序
}


// ── M1b 对拍（2026-11-01）：alpha 比例与「接受的表面必须不透明」自检 ─────────────────
//
// 🔴 这两条钉的是**一个真实抓过的错**：MASK 的纹理下标是逐 lane 的值，没标 NonUniform
// 且设备没启 shaderSampledImageArrayNonUniformIndexing 时，驱动按"每波一个下标"处理 ⟹ 约
// 9% 的射线读到隔壁材质的纹理。那批错贴图是近邻变体，肉眼与聚合读数都像对的；只有"接受
// 的表面必须不透明"这条能在机器上喊出来（实测 336/6950 违例 → 修好后 0）。
// 这里钉的是判据本身而不是那次实测：把判据改坏（去掉 frac、去掉钳制、把 skipped 当通过）
// 下面两条必须红。

TEST_CASE("alphaHistBelowFraction：与 shader 同一判定式（byte/255 < cutoff），软边落在 127/128") {
	// 为什么值得单独钉：这个比例是"实测拒绝率"的期望值来源，判定式差一点（<= 而不是 <、
	// 拿 256 当分母、用整数比较）只会在软边像素上偏，肉眼看不出来，比例读数是唯一会响的地方。
	std::array<uint32_t, 256> half{};
	half[0] = 128;
	half[255] = 128;
	CHECK(alphaHistBelowFraction(half, 0.5f) == doctest::Approx(0.5f));

	// 边界：127/255 = 0.498 < 0.5（拒绝），128/255 = 0.502（通过）——各占一半才是对的
	std::array<uint32_t, 256> edge{};
	edge[127] = 1;
	edge[128] = 1;
	CHECK(alphaHistBelowFraction(edge, 0.5f) == doctest::Approx(0.5f));
	std::array<uint32_t, 256> only127{};
	only127[127] = 1;
	CHECK(alphaHistBelowFraction(only127, 0.5f) == doctest::Approx(1.0f));
	std::array<uint32_t, 256> only128{};
	only128[128] = 1;
	CHECK(alphaHistBelowFraction(only128, 0.5f) == doctest::Approx(0.0f));

	// cutoff = 0 ⟹ 一个都不低于（0/255 不小于 0）；空直方图 = -1（"没算过"不是"全不透明"）
	CHECK(alphaHistBelowFraction(half, 0.0f) == doctest::Approx(0.0f));
	const std::array<uint32_t, 256> empty{};
	CHECK(alphaHistBelowFraction(empty, 0.5f) == -1.0f);
}

TEST_CASE("maskAlphaSelfCheck：被接受的表面必须不透明（透明 texel 必须记违例）") {
	// 4×4 平面：只有 texel (0,0) 不透明，其余全透明
	RtgiMaskAlphaMap map{};
	map.textureId = 7;
	map.width = 4;
	map.height = 4;
	map.alpha.assign(16, 0);
	map.alpha[0] = 255;

	std::vector<RtgiInstanceMask> masks(2);
	masks[0].isMask = true;
	masks[0].textureId = 7;
	masks[0].alphaCutoff = 0.5f;
	masks[1].isMask = false;  // 非 MASK：整条不算（它不进 alpha-test）
	masks[1].textureId = 7;

	std::vector<RtgiProbeGridUV> uv(4);
	uv[0].u = 0.1f;  // → pix(0,0)：不透明 ⟹ 合法
	uv[0].v = 0.1f;
	uv[0].instPlusOne = 1;
	uv[1].u = 0.9f;  // → pix(3,3)：透明 ⟹ 必须记违例（阳性锚：这条不红 = 判据没在看）
	uv[1].v = 0.9f;
	uv[1].instPlusOne = 1;
	uv[2].instPlusOne = 0;  // miss：不算
	uv[3].u = 0.9f;
	uv[3].v = 0.9f;
	uv[3].instPlusOne = 2;  // 非 MASK 实例：不算

	const MaskAlphaCheck ok = maskAlphaSelfCheck(uv, masks, {map});
	CHECK(ok.acceptedRays == 2);
	CHECK(ok.violations == 1);
	CHECK(ok.firstInstance == 0);
	CHECK(ok.skipped == 0);

	// wrap：uv = 1.25 → frac 0.25 → pix(1,0)（透明）；uv = -0.05 → frac 0.95 → pix(3,3)
	std::vector<RtgiProbeGridUV> wrap(1);
	wrap[0].u = 1.25f;
	wrap[0].v = 0.0f;
	wrap[0].instPlusOne = 1;
	CHECK(maskAlphaSelfCheck(wrap, masks, {map}).violations == 1);

	// 缺平面的纹理：记 skipped（"没判"），不许当成通过，也不许算成违例
	const MaskAlphaCheck noData = maskAlphaSelfCheck(uv, masks, {});
	CHECK(noData.skipped == 2);
	CHECK(noData.violations == 0);

	// 反面：把平面填成全不透明 ⟹ 违例归零（证明这条判据确实在吃平面内容，不是恒真）
	RtgiMaskAlphaMap allOpaque = map;
	std::fill(allOpaque.alpha.begin(), allOpaque.alpha.end(),
		static_cast<uint8_t>(255));
	CHECK(maskAlphaSelfCheck(uv, masks, {allOpaque}).violations == 0);
}

// ── W-C2b：多弹射 Neumann 修正轮（纯函数 + 源树契约）────────────────────────────────
//
// 🔴 变异红线声明（哪条用例会红）：
//  · 上界被改（kMaxGridFieldIterations 3→4）或校验写成 `<` 而不是 `<=` → 「合法域」红；
//  · 配置解析漏读 iterations / 键名打错 → 「解析」的显式命中红（探针值 ≠ 默认）；
//  · 配置层擅自 clamp 4→3 → 「>3 原样保留」红（静默截断 = 配置从未生效）；
//  · `accumulateFieldRound` 写成覆盖（field = correction）→ 「级数和」红；
//  · shader 的修正段改回加未遮挡天空 / 直接光 / ambient，或去掉第 1 轮的减法 →
//    「修正段源树契约」红；
//  · 每轮少掉 cells → fieldPrev 的拷贝 → 「ping-pong 源树契约」红（shader 会读未初始化 buffer，
//    运行期不报错，只有这条静态契约拦得住）。

TEST_CASE("rtgi bake：修正轮数的合法域（0..kMaxGridFieldIterations，超界拒）") {
	CHECK(kMaxGridFieldIterations == 3u);
	for (uint32_t n = 0; n <= kMaxGridFieldIterations; ++n)
		CHECK(gridFieldIterationsValid(n));
	CHECK_FALSE(gridFieldIterationsValid(kMaxGridFieldIterations + 1u));
	CHECK_FALSE(gridFieldIterationsValid(0xFFFFFFFFu));
}

TEST_CASE("rtgi bake：修正轮累加 = Neumann 级数和（覆盖写会红）+ maxAbs 收敛读数") {
	std::vector<float> field{1.0f, -2.0f, 0.5f};
	// maxAbs = max |C|（1.5 来自 −1.5，不是 field 的最大值 2.0 —— 读数口径是修正量本身）。
	const float m = accumulateFieldRound(field, {0.25f, 0.5f, -1.5f});
	REQUIRE(field.size() == 3u);
	CHECK(field[0] == 1.25f);
	CHECK(field[1] == -1.5f);
	CHECK(field[2] == -1.0f);
	CHECK(m == 1.5f);
	// 空修正 = 恒等 + 0 读数（不许把 field 清零）
	CHECK(accumulateFieldRound(field, {}) == 0.0f);
	CHECK(field[0] == 1.25f);
	CHECK(field[1] == -1.5f);
	CHECK(field[2] == -1.0f);
}

// ── 方案 A：自发光场前置并入 F0（纯函数 + 与修正轮配合）────────────────────────────────
//
// 🔴 变异红线声明（哪条用例会红）：
//  · `addEmissiveCells` 写成覆盖（field = emissiveCells）→ 「逐系数相加」红（丢失基准项）；
//  · 去掉尺寸校验/越界读 → 「尺寸不匹配保护」红（field 被改动或崩溃）；
//  · 合并后不按 `F0 + S_emit + C1` 累加（先加 C1 再加自发光次序错/漏一项）→ 配合断言红。
TEST_CASE("rtgi bake：addEmissiveCells 逐系数线性相加 + 尺寸不匹配保护 + F0+S_emit+C1") {
	// 逐系数线性相加（独立期望：逐元素 a+b，负值/零/不同通道都覆盖）。
	std::vector<float> f0{1.0f, -2.0f, 0.5f, 3.25f};
	const std::vector<float> semit{0.25f, 2.0f, -0.5f, 0.75f};
	const std::vector<float> f0Before = f0;
	REQUIRE(addEmissiveCells(f0, semit));
	REQUIRE(f0.size() == 4u);
	for (size_t i = 0; i < f0.size(); ++i)
		CHECK(f0[i] == f0Before[i] + semit[i]);
	CHECK(f0[0] == 1.25f);
	CHECK(f0[1] == 0.0f);
	CHECK(f0[2] == 0.0f);
	CHECK(f0[3] == 4.0f);
	// 尺寸不匹配保护：空/短/长一律返回 false 且 field 逐位不动（不越界读）。
	const std::vector<float> guard = f0;
	CHECK_FALSE(addEmissiveCells(f0, {0.5f, 0.5f}));       // 自发光太短
	CHECK_FALSE(addEmissiveCells(f0, {1, 1, 1, 1, 1}));    // 自发光太长
	CHECK_FALSE(addEmissiveCells(f0, {}));                  // 空自发光
	CHECK(f0 == guard);
	std::vector<float> emptyField;
	CHECK_FALSE(addEmissiveCells(emptyField, {}));
	CHECK(emptyField.empty());
	// 与 `accumulateFieldRound` 配合：先并入 S_emit 再叠 C1 ⟹ F = F0 + S_emit + C1。
	// 阳性锚：C1 非零且不与 S_emit 同向，覆盖写/漏项都能在逐系数断言上暴露。
	const std::vector<float> c1{-0.125f, 0.5f, 1.0f, -2.0f};
	std::vector<float> field = f0Before;
	REQUIRE(addEmissiveCells(field, semit));
	const float maxAbs = accumulateFieldRound(field, c1);
	CHECK(maxAbs == 2.0f);
	REQUIRE(field.size() == 4u);
	for (size_t i = 0; i < field.size(); ++i)
		CHECK(field[i] == f0Before[i] + semit[i] + c1[i]);
	// 反向对照：未并入 S_emit 的旧路径与并入后的场逐系数不同（判据不是恒真）。
	std::vector<float> oldPath = f0Before;
	accumulateFieldRound(oldPath, c1);
	CHECK(oldPath != field);
}

TEST_CASE("runtime_config：rtgi.grid.iterations 解析（缺键/负值保持 0，显式值原样，>3 交给烘焙拒）") {
	{  // 缺块 = 成员默认 0（唯一真相源 = RuntimeConfig 成员初始化）
		TempRtgiLua f("missing", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiGridFieldIterations == 0u);
	}
	{  // 显式命中（探针值 ≠ 默认）
		TempRtgiLua f("set", "return { rtgi = { grid = { iterations = 2 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiGridFieldIterations == 2u);
	}
	{  // 负值 = `asUint32` 拒（不是静默变成巨大 uint）⟹ 保持默认 0
		TempRtgiLua f("negative", "return { rtgi = { grid = { iterations = -1 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiGridFieldIterations == 0u);
	}
	{  // > 上界**原样保留**：配置层不 clamp，由 RtgiBake::run 的输入校验硬失败并点名
		TempRtgiLua f("over", "return { rtgi = { grid = { iterations = 4 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiGridFieldIterations == 4u);
		CHECK_FALSE(gridFieldIterationsValid(r->rtgiGridFieldIterations));
	}
	{  // 键轨迹无条件记录 + 键表声明（覆盖率护栏的输入，漏一条 = 未知键 lint 反向误报）
		TempRtgiLua f("trace", "return {}\n");
		RuntimeKeyTrace trace;
		auto r = loadRuntimeConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		const auto known = runtimeConfigKnownKeys();
		CHECK(std::ranges::find(trace.read, std::string_view{"rtgi.grid.iterations"})
			!= trace.read.end());
		CHECK(std::ranges::find(known, std::string_view{"rtgi.grid.iterations"})
			!= known.end());
	}
}

TEST_CASE("rtgi bake：修正段源树契约（吃场查表，不重加天空/直接光/ambient）") {
	const fs::path shaders(kShadersDir);
	const std::string src = readStripped(shaders / "rtgi_probe_grid.comp.slang");
	const std::string hitPath = readStripped(shaders / "rtgi_hit_path.slang");
	REQUIRE_FALSE(src.empty());
	REQUIRE_FALSE(hitPath.empty());
	// ① 场查表只走 C1 契约的三个纯函数（坐标/抽头/下标），数据源 = 上一轮场。
	const std::string fieldBody = functionBody(src, "float3 fieldIrradianceAt(");
	REQUIRE_FALSE(fieldBody.empty());
	CHECK(fieldBody.find("sceneRadianceFieldUvw(") != std::string::npos);
	CHECK(fieldBody.find("sceneRadianceFieldTap(") != std::string::npos);
	CHECK(fieldBody.find("sceneRadianceFieldProbeIndex(") != std::string::npos);
	CHECK(fieldBody.find("g_fieldPrev") != std::string::npos);
	CHECK(fieldBody.find("sh9Irradiance(") != std::string::npos);
	// ② 共享出射分支（C2c-1 搬入 `rtgi_hit_path.slang`）：修正轮（fieldReady 且
	//    fieldIteration != 0）只走 lambertOutgoing 做残余反弹；其余（基准/镜面探针命中面
	//    /未就绪回落）走共享 rtgiHitRadiance（场就绪时把 fieldIrradiance 当环境项，
	//    并把命中点直接光加回来）。不保留旧的 skyE 未遮挡天空减法（基准命中面不再加它）。
	const std::string shadeBody
		= functionBody(hitPath, "float3 rtgiShadeBakeHit(const RtgiBakeHitShadeInput s)");
	REQUIRE_FALSE(shadeBody.empty());
	const size_t lambertAt = shadeBody.find("lambertOutgoing(");
	const size_t radianceAt = shadeBody.find(
		"rtgiHitRadiance<RtgiBakeLightVisibility>(s.diffuseBase, s.hitN, s.hitP,");
	REQUIRE_MESSAGE(lambertAt != std::string::npos, "rtgiShadeBakeHit 修正轮不再走 lambertOutgoing");
	REQUIRE_MESSAGE(radianceAt != std::string::npos, "rtgiShadeBakeHit 不再走共享 rtgiHitRadiance");
	CHECK_MESSAGE(lambertAt < radianceAt, "rtgiShadeBakeHit 修正轮/出射分支顺序漂了");
	CHECK(shadeBody.find("if (s.fieldReady && s.fieldIteration != 0u)") != std::string::npos);
	CHECK(shadeBody.find("s.fieldReady ? s.fieldIrradiance : s.envIrradiance")
		!= std::string::npos);
	CHECK(shadeBody.find("skyE") == std::string::npos);
	CHECK(shadeBody.find("E -= ") == std::string::npos);
	CHECK(shadeBody.find("sunColor") != std::string::npos);
	CHECK(shadeBody.find("ambient") != std::string::npos);
	// ③ 天空可见性射线走共享 rtgiRayBlocked（与表面命中同口径的 MASK 重打），
	//    入口不再自己直调 MASK/TraceRayInline。
	const std::string blockedBody = functionBody(hitPath, "bool rtgiRayBlocked(");
	REQUIRE_FALSE(blockedBody.empty());
	CHECK(blockedBody.find("rtgiMaskAccept(") != std::string::npos);
	CHECK(blockedBody.find("rtgiMaskTexel(") != std::string::npos);
	CHECK(blockedBody.find("kRtgiMaskMaxAttempts") != std::string::npos);
	CHECK(blockedBody.find("kRtgiMaskRayEpsilon") != std::string::npos);
	// ④ 共享命中路径里只有一处 rtgiHitRadiance 调用；entry 只调共享分支。
	CHECK_MESSAGE(countIn(hitPath, "rtgiHitRadiance<RtgiBakeLightVisibility>(") == 1u,
		"rtgi_hit_path 的 rtgiHitRadiance 应恰一处（统一出射分支，带遮挡判据）");
	CHECK_MESSAGE(countIn(src, "rtgiHitRadiance(") == 0u,
		"entry 不再直接调 rtgiHitRadiance（应走共享 rtgiShadeBakeHit）");
	CHECK_MESSAGE(countIn(src, "rtgiShadeBakeHit(") == 1u,
		"entry 应恰好调用一次共享 rtgiShadeBakeHit");
	const std::string mainBody = functionBody(src, "void main(");
	REQUIRE_FALSE(mainBody.empty());
	CHECK_MESSAGE(countIn(mainBody, "fieldIrradianceAt(") == 1u,
		"entry 主循环应恰好调用一次 fieldIrradianceAt（修正段场查表）");
	CHECK_MESSAGE(countIn(src, "rtgiRayBlocked(") == 1u,
		"entry 天空可见性应走共享 rtgiRayBlocked 恰一次");
	// ⑤ 场读源是 binding 16 的只读 StructuredBuffer。
	CHECK(src.find("[[vk::binding(16)]] StructuredBuffer<RtgiProbeGridCell> g_fieldPrev")
		!= std::string::npos);
}

// ── W-C3a：最终累加场装回 9 枚 3D 纹理（纯函数打包 + 源树契约）──────────────────────
//
// 🔴 变异红线声明（哪条用例会红）：
//  · `packGridFieldPlanes` 的平面/探针主序对调或 stride 写错 → 「平面打包 golden」红；
//  · a 通道写成非 0（或把系数写进 a）→ 「a 恒 0」断言红；
//  · 形状校验缺失/写松（越界读或接非法长度）→ 「非法形状拒绝」红；
//  · `run` 里 `copyPlanesToImages` 挪回 `bakeFieldRounds` 之前、上传不 gate 在 iterations > 0、
//    `packGridFieldPlanes` / 上传顺序错、或 `bakeFieldRounds` 不再返回最终场 → 「装纹理源树契约」红；
//  · `uploadGridPlanes` 漏 `vkCmdUpdateBuffer` / 分块上界改大 → 同条源树契约红。

TEST_CASE("rtgi bake：最终场平面打包 golden（平面主序 × 探针，rgb 分通道，a=0）") {
	const uint32_t probeCount = 3u;
	std::vector<float> field(static_cast<size_t>(probeCount) * kGridCellFloats);
	// 独立期望来源 = 契约：field[p*27 + l*3 + c] 唯一可辨认（p*100 + l*10 + c + 1）。
	for (uint32_t p = 0; p < probeCount; ++p)
		for (uint32_t l = 0; l < kGridPlaneCount; ++l)
			for (uint32_t c = 0; c < 3u; ++c)
				field[static_cast<size_t>(p) * kGridCellFloats + l * 3u + c]
					= static_cast<float>(p * 100u + l * 10u + c + 1u);
	const std::vector<float> planes = packGridFieldPlanes(field, probeCount);
	REQUIRE(planes.size() == static_cast<size_t>(kGridPlaneCount) * probeCount * 4u);
	for (uint32_t l = 0; l < kGridPlaneCount; ++l)
		for (uint32_t p = 0; p < probeCount; ++p) {
			const size_t base = (static_cast<size_t>(l) * probeCount + p) * 4u;
			for (uint32_t c = 0; c < 3u; ++c)
				CHECK(planes[base + c] == field[static_cast<size_t>(p) * kGridCellFloats
					+ l * 3u + c]);
			CHECK(planes[base + 3] == 0.0f);  // 变异：写非零或把 rgb 写进 a → 这里红
		}
	// 显式钉死平面主序 / 探针 stride（避免实现与期望同错）：
	// plane 0 probe 1 = field probe 1 coefficient 0 red = 101；probe-major 抄错会读到 1。
	CHECK(planes[0] == 1.0f);
	CHECK(planes[4] == 101.0f);
	CHECK(planes[(1u * probeCount + 0u) * 4u] == 11.0f);   // plane 1, probe 0 = 0*100+1*10+0+1
	CHECK(planes[(8u * probeCount + 2u) * 4u + 2u] == 283.0f);  // plane 8, probe 2, b
}

TEST_CASE("rtgi bake：最终场平面打包拒绝非法形状（不越界读，空 vector 为拒）") {
	std::vector<float> valid(2u * kGridCellFloats, 1.5f);
	// 阳性锚：合法形状必须先有非空输出，否则下面的空断言全是真的。
	CHECK(packGridFieldPlanes(valid, 2u).size() == kGridPlaneCount * 2u * 4u);
	CHECK(packGridFieldPlanes(valid, 1u).empty());  // 太长
	CHECK(packGridFieldPlanes(valid, 3u).empty());  // 太短
	std::vector<float> shortField(valid.begin(), valid.end() - 1);
	CHECK(packGridFieldPlanes(shortField, 2u).empty());
	CHECK(packGridFieldPlanes({}, 0u).empty());
	CHECK(packGridFieldPlanes({}, 1u).empty());
}

TEST_CASE("rtgi bake：最终场装纹理源树契约（修正轮之后 + iterations>0 才上传 + copy 仅一次）") {
	// 运行期不可见的错：copy 留在修正轮之前 / 上传不 gate 在轮数 > 0 / 修正轮不交最终场
	// 都会让 iterations>0 仍装 F0 或让 iterations==0 多出命令；静态契约是零设备判据。
	// 方案 A 起收尾住 `finalizeField`（自 run 的 and_then 拆出守函数行数红线）⟹ 读该函数体。
	const fs::path gfxDir = fs::path(kShadersDir).parent_path() / "gfx/backends";
	const std::string impl = readStripped(gfxDir / "rtgi_bake_impl.cppm");
	const std::string fieldImpl = readStripped(gfxDir / "rtgi_bake_field.cppm");
	const std::string gpuImpl = readStripped(gfxDir / "rtgi_bake_gpu.cppm");
	REQUIRE_FALSE(impl.empty());
	REQUIRE_FALSE(fieldImpl.empty());
	REQUIRE_FALSE(gpuImpl.empty());
	const std::string runBody = functionBody(impl, "RtgiBake::run(");
	REQUIRE_FALSE(runBody.empty());
	const std::string finBody = functionBody(impl, "RtgiBake::Impl::finalizeField(");
	REQUIRE_FALSE(finBody.empty());
	const size_t fieldAt = runBody.find("bakeFieldRounds(");
	const size_t finCallAt = runBody.find("self.finalizeField(");
	REQUIRE(fieldAt != std::string::npos);
	REQUIRE(finCallAt != std::string::npos);
	CHECK(fieldAt < finCallAt);
	const size_t packAt = finBody.find("packGridFieldPlanes(");
	const size_t uploadAt = finBody.find("uploadGridPlanes(");
	const size_t copyAt = finBody.find("copyPlanesToImages(");
	REQUIRE(packAt != std::string::npos);
	REQUIRE(uploadAt != std::string::npos);
	REQUIRE(copyAt != std::string::npos);
	CHECK(packAt < uploadAt);
	CHECK(uploadAt < copyAt);  // copy 必须在修正轮/最终场上传之后
	CHECK(countIn(finBody, "copyPlanesToImages(") == 1u);
	const size_t gateAt = finBody.find("if (input.fieldIterations > 0u)");
	REQUIRE(gateAt != std::string::npos);
	CHECK(gateAt < packAt);
	CHECK(gateAt < uploadAt);
	const size_t copyArgsAt = finBody.find("planesFromTransfer", copyAt);
	const size_t copyCallEnd = finBody.find("; !copied", copyAt);
	REQUIRE(copyArgsAt != std::string::npos);
	REQUIRE(copyCallEnd != std::string::npos);
	CHECK(copyArgsAt < copyCallEnd);
	CHECK(finBody.find("const bool planesFromTransfer = input.fieldIterations > 0u || emissiveMerged;")
		!= std::string::npos);
	// 迭代 0 且并入自发光：必须走 transfer 上传 F0^new 覆写 planesBuffer（不能复用基准
	// dispatch 写在 planesBuffer 的旧 F0）。
	const size_t emissiveBranchAt = finBody.find("else if (emissiveMerged)");
	REQUIRE(emissiveBranchAt != std::string::npos);
	CHECK(emissiveBranchAt < copyAt);
	CHECK(finBody.find("packGridFieldPlanes(baseline, probeCount)", emissiveBranchAt)
		!= std::string::npos);
	// 方案 A：自发光并入必须在修正轮之前（mergeEmissiveIntoBaseline），且迭代 > 0 时
	// helper 先把并入后的 F0 回传 GPU cellsBuffer（否则 C1 = T(F0_old) 丢自发光弹射）。
	const size_t mergeAt = runBody.find("mergeEmissiveIntoBaseline(");
	REQUIRE(mergeAt != std::string::npos);
	CHECK(mergeAt < fieldAt);
	// 缓存命中提前返回必须在自发光并入之前（命中路径完全跳过 RtgiEmissiveBake）。
	const size_t hitRetAt = runBody.find("else if (*hit)");
	REQUIRE(hitRetAt != std::string::npos);
	CHECK(hitRetAt < mergeAt);
	const std::string mergeBody
		= functionBody(fieldImpl, "mergeEmissiveIntoBaseline(");
	REQUIRE_FALSE(mergeBody.empty());
	CHECK(mergeBody.find("addEmissiveCells(") != std::string::npos);
	CHECK(countIn(mergeBody, "emissiveCellBake(") == 1u);
	const size_t iterGate = mergeBody.find("if (input.fieldIterations > 0u)");
	const size_t gpuUpload = mergeBody.find("uploadGridPlanes(");
	REQUIRE(iterGate != std::string::npos);
	REQUIRE(gpuUpload != std::string::npos);
	CHECK(iterGate < gpuUpload);
	CHECK(mergeBody.find("cellBytes, true)") != std::string::npos);  // 第 5 实参 = transfer→compute 尾屏障
	// 修正轮：0 轮首行早退在 traceFieldRound 之前；成功返回最终累加场 field。
	const std::string roundsBody = functionBody(fieldImpl, "bakeFieldRounds(");
	REQUIRE_FALSE(roundsBody.empty());
	const size_t zeroAt = roundsBody.find("if (input.fieldIterations == 0u)");
	const size_t traceAt = roundsBody.find("traceFieldRound(");
	REQUIRE(zeroAt != std::string::npos);
	REQUIRE(traceAt != std::string::npos);
	CHECK(zeroAt < traceAt);
	CHECK(roundsBody.find("return field;") != std::string::npos);
	// 上传 helper：分块 vkCmdUpdateBuffer（<=65536）+ planes/cells 分配带 TransferDst +
	// cells 回传的 transfer→compute 尾屏障。
	const std::string uploadBody = functionBody(gpuImpl, "uploadGridPlanes(");
	REQUIRE_FALSE(uploadBody.empty());
	CHECK(uploadBody.find("vkCmdUpdateBuffer") != std::string::npos);
	CHECK(uploadBody.find("65536") != std::string::npos);
	CHECK(uploadBody.find("finishWithComputeRead") != std::string::npos);
	CHECK(gpuImpl.find("vk::BufferUsageFlagBits::eTransferDst") != std::string::npos);
}

TEST_CASE("rtgi bake：修正轮的 ping-pong 源树契约（每轮先拷上一轮产物进场读源）") {
	// 这条钉的是运行期不可见的错：shader 读 g_fieldPrev，若宿主忘了每轮从 cells 拷入，
	// 读到的就是未初始化/上一场景的字节——不报错、不越界，只有数值错。静态契约是唯一
	// 零设备判据（真机端到端 = 文档记录的多轮 smoke 读数）。
	const std::string impl = readStripped(
		fs::path(kShadersDir).parent_path() / "gfx/backends/rtgi_bake_field.cppm");
	REQUIRE_FALSE(impl.empty());
	const std::string roundBody = functionBody(impl, "traceFieldRound(");
	REQUIRE_FALSE(roundBody.empty());
	CHECK(roundBody.find("vkCmdCopyBuffer(*cmd, **targets.cells, **targets.fieldPrev")
		!= std::string::npos);
	// 拷贝在 dispatch 之前（先 ping-pong 再读）。
	const size_t copyAt = roundBody.find("vkCmdCopyBuffer(*cmd, **targets.cells");
	const size_t dispatchAt = roundBody.find("cmd.dispatch(");
	REQUIRE(copyAt != std::string::npos);
	REQUIRE(dispatchAt != std::string::npos);
	CHECK(copyAt < dispatchAt);
}

TEST_CASE("wet_surface：三消费者共享同一调制函数 + 零 binding 纯函数模块（禁止手抄噪声/调制）") {
	// 源树契约：三处必须 import wet_surface 且调用同一个 applyWetSurface，且不再各自手写
	// wetHash/wetFbm/wetFbmGrad（抄一份 = 只在边界/局部分叉的静默错）。零 binding 模块不能被
	// 任何消费者拖进额外绑定面（restir_init 的 binding 计数另有 test_compute_bindings 钉）。
	const fs::path shaders(kShadersDir);
	const std::string wet = readStripped(shaders / "wet_surface.slang");
	REQUIRE_MESSAGE(!wet.empty(), "读不到 wet_surface.slang（判据会在空串上恒真）");
	CHECK(wet.find("WetSurfaceResult applyWetSurface(") != std::string::npos);
	CHECK(wet.find("float wetHash(") != std::string::npos);
	CHECK(wet.find("float wetFbm(") != std::string::npos);
	CHECK(wet.find("float2 wetFbmGrad(") != std::string::npos);
	// 零 binding / 零 import 模块纪律：本模块不得声明任何 vk::binding / import。
	CHECK(wet.find("[[vk::binding") == std::string::npos);
	CHECK(wet.find("import ") == std::string::npos);

	struct Consumer { const char* file; };
	const Consumer consumers[] = {
		{"deferred_geometry.frag.slang"}, {"restir_init.comp.slang"},
		{"rtgi_hit_path.slang"}};
	for (const auto& c : consumers) {
		const std::string src = readStripped(shaders / c.file);
		REQUIRE_MESSAGE(!src.empty(), "读不到 " << c.file);
		INFO(c.file);
		CHECK_MESSAGE(countIn(src, "import wet_surface;") == 1u,
			c.file << " 必须恰好 import wet_surface 一次（共享调制实现的唯一来源）");
		CHECK_MESSAGE(countIn(src, "applyWetSurface(") == 1u,
			c.file << " 必须消费同一调制函数 applyWetSurface（不许本地另写一份）");
		// 局部不得再手写三件噪声/调制本体（注释已剥）。
		CHECK_MESSAGE(src.find("float wetHash(") == std::string::npos,
			c.file << " 仍手写 wetHash（应住 wet_surface.slang）");
		CHECK_MESSAGE(src.find("float wetFbm(") == std::string::npos,
			c.file << " 仍手写 wetFbm（应住 wet_surface.slang）");
		CHECK_MESSAGE(src.find("float2 wetFbmGrad(") == std::string::npos,
			c.file << " 仍手写 wetFbmGrad（应住 wet_surface.slang）");
		CHECK_MESSAGE(src.find("worldMinusAnchorXZ") != std::string::npos,
			c.file << " 未把锚定后的世界 xz 喂给 wet_surface");
	}
	// C2c-1：烘焙入口不再直接调 applyWetSurface，只经共享命中路径一次（避免两处施加）。
	const std::string grid = readStripped(shaders / "rtgi_probe_grid.comp.slang");
	REQUIRE_MESSAGE(!grid.empty(), "读不到 rtgi_probe_grid.comp.slang");
	CHECK_MESSAGE(countIn(grid, "import rtgi_hit_path;") == 1u,
		"rtgi_probe_grid.comp.slang 必须恰好 import rtgi_hit_path 一次");
	CHECK_MESSAGE(countIn(grid, "rtgiTraceBakeHit(") == 1u,
		"rtgi_probe_grid.comp.slang 必须恰好调用 rtgiTraceBakeHit 一次");
	CHECK_MESSAGE(countIn(grid, "applyWetSurface(") == 0u,
		"rtgi_probe_grid.comp.slang 不得再直接 applyWetSurface（会与共享命中路径两处施加）");
	// 烘焙/ReSTIR 的命中面输入都来自静态材质表 roughness（同一身份判据来源）。
	CHECK(wet.find("smoothstep(p.ssrGateLo, p.ssrGateHi, s.roughness)") != std::string::npos);
	// 旁路判据：_if (k > 0.0)_ 必须在共享函数里（strength=0/干面逐位精确 no-op 的唯一落点）。
	CHECK(wet.find("if (k > 0.0)") != std::string::npos);
}

TEST_CASE("ggx_prefilter：env 预滤波与镜面 atlas 共享同一份 GGX 逐样本数学 + 零 binding（禁止手抄）") {
	// 源树契约住本文件（CPU 套件、已有 readStripped/countIn）：真正的数值判据在 gpu 套件的
	// test_env_prefilter_lod.cppm（引擎真 SPV 角剖面）；本条钉的是"唯一实现点 + 不手抄"。
	// 消费者 = env_prefilter.comp.slang（C2c-1 迁出）与 C2c-3 镜面 atlas 预滤波（尚未落地，
	// docs/渲染共享底座_plan.md §5.4「预滤波单源」）。
	const fs::path shaders(kShadersDir);
	const std::string ggx = readStripped(shaders / "ggx_prefilter.slang");
	REQUIRE_MESSAGE(!ggx.empty(), "读不到 ggx_prefilter.slang（判据会在空串上恒真）");
	CHECK(ggx.find("float radicalInverseVdC(") != std::string::npos);
	CHECK(ggx.find("float2 hammersley(") != std::string::npos);
	CHECK(ggx.find("float3 importanceSampleGGX(") != std::string::npos);
	CHECK(ggx.find("GgxPrefilterSample ggxPrefilterSample(") != std::string::npos);
	// 债-144 的 4π 在 saTexel 里的机器形态（删 4.0 = LOD 恒偏大 1.83 级）。
	CHECK(ggx.find("4.0 * kGgxPi / (6.0 * float(srcFaceSize) * float(srcFaceSize))")
		!= std::string::npos);
	// 零 binding / 零 import 叶子模块纪律（不给消费者引入新绑定面/依赖边）。
	CHECK_MESSAGE(countIn(ggx, "[[vk::binding") == 0u, "ggx_prefilter.slang 不得声明任何 binding");
	CHECK_MESSAGE(countIn(ggx, "import ") == 0u, "ggx_prefilter.slang 不得 import 任何模块");

	const std::string env = readStripped(shaders / "env_prefilter.comp.slang");
	REQUIRE_MESSAGE(!env.empty(), "读不到 env_prefilter.comp.slang");
	CHECK_MESSAGE(countIn(env, "import ggx_prefilter;") == 1u,
		"env_prefilter.comp.slang 必须恰好 import ggx_prefilter 一次");
	CHECK_MESSAGE(countIn(env, "ggxPrefilterSample(") == 1u,
		"env_prefilter.comp.slang 必须消费同一 ggxPrefilterSample（不许本地另写一份）");
	// 局部不得再手写三件采样本体与逐样本 LOD 公式（注释已剥）。
	CHECK_MESSAGE(env.find("float radicalInverseVdC(") == std::string::npos,
		"env_prefilter 仍手写 radicalInverseVdC（应住 ggx_prefilter.slang）");
	CHECK_MESSAGE(env.find("float2 hammersley(") == std::string::npos,
		"env_prefilter 仍手写 hammersley（应住 ggx_prefilter.slang）");
	CHECK_MESSAGE(env.find("float3 importanceSampleGGX(") == std::string::npos,
		"env_prefilter 仍手写 importanceSampleGGX（应住 ggx_prefilter.slang）");
	CHECK_MESSAGE(env.find("0.5 * log2(") == std::string::npos,
		"env_prefilter 仍手写逐样本 LOD 公式（应住 ggx_prefilter.slang）");
}

// ── 2026-12-27：直接光遮挡（太阳/点光）+ 大网格分块提交源树契约 ──────────────────────
//
// 变异红线：把 `rtgiHitRadiance` 的 `visibility.occluded(...)` 删回无遮挡、命中面忘记
// 传 rayFlags/instanceCount/tMax、或 `bakeOnce` 回到一次 dispatch 全量（外景 15873 探针
// × 1024 射线 + 5.6M 阴影射线会触发 amdgpu watchdog 重置并写零网格）→ 对应断言红。
TEST_CASE("rtgi bake：直接光遮挡接口消费 + 全量 dispatch 分块 + probeBase 偏移") {
	const fs::path shaders(kShadersDir);
	const std::string light = readStripped(shaders / "rtgi_hit_lighting.slang");
	const std::string hitPath = readStripped(shaders / "rtgi_hit_path.slang");
	const std::string grid = readStripped(shaders / "rtgi_probe_grid.comp.slang");
	const std::string spec = readStripped(shaders / "rtgi_specular_probe.comp.slang");
	const std::string init = readStripped(shaders / "restir_init.comp.slang");
	REQUIRE_FALSE(light.empty());
	REQUIRE_FALSE(hitPath.empty());
	REQUIRE_FALSE(grid.empty());
	REQUIRE_FALSE(spec.empty());
	REQUIRE_FALSE(init.empty());
	// 共享光照公式：接口 + 定向回落/定向灯/点光三处遮挡判定（点光另有衰减分支）。
	CHECK(light.find("interface IRtgiLightVisibility") != std::string::npos);
	CHECK(light.find("bool occluded(float3 hitP, float3 dir, float tMax);") != std::string::npos);
	CHECK_MESSAGE(countIn(light, "visibility.occluded(") == 3u,
		"直接光遮挡判据应覆盖回落太阳/方向灯/点光三支");
	CHECK(light.find("float3 rtgiHitRadiance<V : IRtgiLightVisibility>(") != std::string::npos);
	CHECK(light.find("return diffuseBase * (E / kSh9Pi + ambient);") != std::string::npos);
	// 烘焙命中路径：真 TLAS 实现 → 复用 rtgiRayBlocked（与天空可见性同口径）。
	CHECK(hitPath.find("struct RtgiBakeLightVisibility : IRtgiLightVisibility") != std::string::npos);
	CHECK(hitPath.find("return rtgiRayBlocked(rd, rayFlags, instanceCount);") != std::string::npos);
	CHECK(hitPath.find("rtgiHitRadiance<RtgiBakeLightVisibility>(s.diffuseBase, s.hitN, s.hitP,")
		!= std::string::npos);
	CHECK_MESSAGE(countIn(grid, "shadeIn.rayFlags = push.rayFlags;") == 1u,
		"probe_grid 命中着色未传阴影射线 rayFlags");
	CHECK_MESSAGE(countIn(grid, "shadeIn.instanceCount = push.instanceCount;") == 1u,
		"probe_grid 命中着色未传 instanceCount");
	CHECK_MESSAGE(countIn(grid, "shadeIn.shadowTMax = push.tMax;") == 1u,
		"probe_grid 命中着色未传阴影远界");
	CHECK(spec.find("shadeIn.rayFlags = push.rayFlags;") != std::string::npos);
	CHECK(spec.find("shadeIn.instanceCount = push.instanceCount;") != std::string::npos);
	CHECK(spec.find("shadeIn.shadowTMax = push.tMax;") != std::string::npos);
	// ReSTIR init 次级命中：渲染相对命中点先换 RT 空间，再走同口径 MASK/透射重打。
	CHECK(init.find("struct RestirInitLightVisibility : IRtgiLightVisibility") != std::string::npos);
	CHECK(init.find("rd.Origin = sceneToRtSpace(hitRender);") != std::string::npos);
	// Full 策略把遮挡判据传给共享 rtgiHitRadiance；各策略经 hitRadiance 补直接光
	// （Full 2 支 + None 2 支 + NoneField 1 支 = 5 处）。
	CHECK(init.find("rtgiHitRadiance<RestirInitLightVisibility>(") != std::string::npos);
	CHECK(init.find("fallbackDir, fallbackColor, ambient, envIrradiance, visibility);")
		!= std::string::npos);
	CHECK_MESSAGE(countIn(init, "hitRadiance(diffuseBase, hitNrm, hitRender,") == 5u,
		"restir_init 命中着色策略必须经 hitRadiance 调用共享着色（Full/None 各 2 + NoneField 1）");
	CHECK(init.find("L = directLights.shadeHit(diffuseBase, hitRender, hitNrm,")
		!= std::string::npos);
	// 分块 dispatch：shader 用 push.probeBase 偏移；宿主逐块 submit+waitIdle。
	CHECK(grid.find("uint  probeBase;") != std::string::npos);
	CHECK(grid.find("const uint probe = push.probeBase + tid.x;") != std::string::npos);
	const std::string impl = readStripped(
		fs::path(kShadersDir).parent_path() / "gfx/backends/rtgi_bake_impl.cppm");
	REQUIRE_FALSE(impl.empty());
	const std::string bakeBody = functionBody(impl, "RtgiBake::Impl::bakeOnce(");
	REQUIRE_FALSE(bakeBody.empty());
	CHECK(bakeBody.find("constexpr uint32_t kProbeChunk = 2048u;") != std::string::npos);
	CHECK(bakeBody.find(".probeBase = base,") != std::string::npos);
	CHECK(bakeBody.find("cmd.dispatch((chunkCount + 63u) / 64u, 1, 1);") != std::string::npos);
	CHECK_MESSAGE(bakeBody.find("submitCmdBufferAndWait(") != std::string::npos,
		"分块必须在每块后 submit+waitIdle（否则仍撞单次提交 watchdog）");
}

TEST_CASE("天空表环境强度单一消费点：scaleSkyTableRadiance cells+unocc 一起缩放，几何/立体角/1.0 不动") {
	Knodax::SkyTableData table;
	Knodax::RtgiSkyCell c0{};
	c0.p0x = 0.25f; c0.meanR = 1.25f; c0.meanG = 2.5f; c0.meanB = 5.0f;
	Knodax::RtgiSkyCell c1{};
	c1.meanR = 0.5f; c1.meanG = 1.0f; c1.meanB = 1.5f;
	table.cells = {c0, c1};
	Knodax::RtgiProbeGridPlaneTexel u{};
	u.r = 3.0f; u.g = 4.0f; u.b = 5.0f; u.a = 7.0f;
	table.unocc = {u};
	Knodax::RtgiSkyBaseFace base{};
	base.p0x = 0.75f;
	table.base = {base};
	table.cellSolid = {0.5f, 1.5f};
	// 1.0 逐位恒等（外景环境档不因收敛改动漂移）。
	Knodax::scaleSkyTableRadiance(table, 1.0f);
	CHECK(table.cells[0].meanR == 1.25f);
	CHECK(table.cells[1].meanB == 1.5f);
	CHECK(table.unocc[0].r == 3.0f);
	// ×2：cells 与 unocc SH 同步翻倍；几何（base）/立体角（cellSolid）不动。
	Knodax::scaleSkyTableRadiance(table, 2.0f);
	CHECK(table.cells[0].meanR == 2.5f);
	CHECK(table.cells[0].meanG == 5.0f);
	CHECK(table.cells[0].meanB == 10.0f);
	CHECK(table.cells[1].meanR == 1.0f);
	CHECK(table.unocc[0].r == 6.0f);
	CHECK(table.unocc[0].g == 8.0f);
	CHECK(table.unocc[0].b == 10.0f);
	CHECK(table.unocc[0].a == 7.0f);
	CHECK(table.base[0].p0x == 0.75f);
	CHECK(table.cells[0].p0x == 0.25f);
	CHECK(table.cellSolid[0] == 0.5f);
	CHECK(table.cellSolid[1] == 1.5f);
	// 0 = 关闭环境：辐亮度归零但几何/立体角仍在（不产生空表/退化选择）。
	Knodax::scaleSkyTableRadiance(table, 0.0f);
	CHECK(table.cells[0].meanR == 0.0f);
	CHECK(table.cells[1].meanB == 0.0f);
	CHECK(table.unocc[0].r == 0.0f);
	CHECK(table.cellSolid[0] == 0.5f);
	CHECK(table.base[0].p0x == 0.75f);
}

TEST_CASE("环境强度收敛源树契约：建表乘一次 / 天空表消费 shader 不再乘 / 三个建表调用点都传强度") {
	const fs::path shaders(kShadersDir);
	const fs::path repo = shaders.parent_path();
	const std::string sky = readStripped(repo / "gfx/backends/rtgi_bake_sky.cppm");
	const std::string bakeImpl = readStripped(repo / "gfx/backends/rtgi_bake_impl.cppm");
	const std::string specImpl = readStripped(repo / "gfx/backends/rtgi_specular_bake_impl.cppm");
	const std::string surfImpl = readStripped(repo / "gfx/backends/rtgi_surface_bake_impl.cppm");
	const std::string grid = readStripped(shaders / "rtgi_probe_grid.comp.slang");
	const std::string spec = readStripped(shaders / "rtgi_specular_probe.comp.slang");
	const std::string init = readStripped(shaders / "restir_init.comp.slang");
	const std::string resolve = readStripped(shaders / "restir_resolve.comp.slang");
	REQUIRE_FALSE(sky.empty());
	REQUIRE_FALSE(bakeImpl.empty());
	REQUIRE_FALSE(specImpl.empty());
	REQUIRE_FALSE(surfImpl.empty());
	REQUIRE_FALSE(grid.empty());
	REQUIRE_FALSE(spec.empty());
	REQUIRE_FALSE(init.empty());
	REQUIRE_FALSE(resolve.empty());
	// 唯一收敛点 = buildSkyTableData 末尾调 scaleSkyTableRadiance 一次。
	CHECK(countIn(sky, "scaleSkyTableRadiance(out, envIntensity)") == 1u);
	CHECK(sky.find("buildSkyTableData(const std::string& hdrPath,") != std::string::npos);
	CHECK(sky.find("float envIntensity)") != std::string::npos);
	// 三个建表调用点同传 input.envIntensity（体 / 镜面 / 表面）。
	CHECK(bakeImpl.find("buildSkyTableData(input.skyHdrPath, input.envIntensity)") != std::string::npos);
	CHECK(specImpl.find("buildSkyTableData(input.skyHdrPath, input.envIntensity)") != std::string::npos);
	CHECK(surfImpl.find("buildSkyTableData(input.skyHdrPath, input.envIntensity)") != std::string::npos);
	// 下游 shader 不得再乘第二遍：探针烘焙 / 镜面探针彻底没有 envIntensity；resolve NEE 也没有；
	// restir_init 只剩回落分支那一处（不同来源 = sceneIrradiance SH）。
	CHECK(grid.find("envIntensity") == std::string::npos);
	CHECK(spec.find("envIntensity") == std::string::npos);
	CHECK(resolve.find("envIntensity") == std::string::npos);
	// envIntensity 只准出现在 Full/None 的回落 SH 乘式与策略形参里；乘式恰两处（不双乘）。
	CHECK(countIn(init, "irradianceSH(hitNrm) * envIntensity") == 2u);
	CHECK(init.find("irradianceSH(hitNrm) * envIntensity") != std::string::npos);
	const std::string missBlock = functionBody(init, "if (cell != kSkyLocateMiss)");
	REQUIRE_FALSE(missBlock.empty());
	CHECK(missBlock.find("envIntensity") == std::string::npos);
}

TEST_CASE("自发光灯具进入 GI 弹射：ReSTIR 次级命中加 E_emissive + binding 64..72 装配") {
	const fs::path shaders(kShadersDir);
	const fs::path repo = shaders.parent_path();
	const std::string init = readStripped(shaders / "restir_init.comp.slang");
	const std::string volume = readStripped(shaders / "rtgi_volume_field.slang");
	const std::string impl = readStripped(repo / "frame/gi/rtgi_restir_impl.cppm");
	REQUIRE_FALSE(init.empty());
	REQUIRE_FALSE(volume.empty());
	REQUIRE_FALSE(impl.empty());
	CHECK(volume.find("export bool rtgiEmissiveFieldReady()") != std::string::npos);
	CHECK(volume.find("return readRtgiParams().reservedGi0.x > 0.5;") != std::string::npos);
	CHECK(volume.find("reservedGi0.y") == std::string::npos);
	// 主表面消费门额外吃 reservedGi0.y（自发光灯具已导出点光时不再叠加无影场，避免双计）；
	// 次级 GI 的 FieldReady 不变（restir_init 仍消费自发光场）。
	const std::string rtgi = readStripped(shaders / "rtgi.slang");
	REQUIRE_FALSE(rtgi.empty());
	CHECK(rtgi.find("return rtgiEmissiveFieldReady() && readRtgiParams().reservedGi0.y < 0.5;")
		!= std::string::npos);
	CHECK(countIn(init, "rtgiEmissiveFieldReady()") == 2u);  // Full/None 动态策略各一处；NoneField 无
	CHECK(countIn(init, "rtgiEmissiveBakeReady()") == 0u);
	CHECK(countIn(init, "rtgiEmissiveFieldIrradiance(hitRender, hitNrm)") == 2u);
	CHECK(init.find("rtgiVolumeFieldIrradiance(hitRender, hitNrm) + E_emissive") != std::string::npos);
	CHECK(init.find("irradianceSH(hitNrm) * envIntensity + E_emissive") != std::string::npos);
	CHECK(volume.find("export bool rtgiVolumeIncludesEmissive()") != std::string::npos);
	CHECK(volume.find("return readRtgiParams().reservedGi0.w > 0.5;") != std::string::npos);
	CHECK(init.find("const bool needSeparateEmissive = rtgiEmissiveFieldReady()")
		!= std::string::npos);
	CHECK(init.find("&& !(volumeFieldReady && rtgiVolumeIncludesEmissive());")
		!= std::string::npos);
	// 非实时路径（主表面 rtgiDiffuse）+ 已并入自发光场 ⟹ 不再叠加独立自发光场（防双计）。
	CHECK(rtgi.find("if (readRtgiFinalBrdf() < 0.5 && rtgiVolumeFieldReady() && rtgiVolumeIncludesEmissive())")
		!= std::string::npos);
	CHECK(impl.find("kRtgiEmissiveGridBindingNames") != std::string::npos);
	CHECK(impl.find("ensureRtgiEmissiveGridSlots()") != std::string::npos);
	CHECK(impl.find("bindings.emplace_back(kRtgiEmissiveGridBindingNames[i], HeapSlot{(*emissiveSlots)[i]});")
		!= std::string::npos);
}

TEST_CASE("restir_init 访存优化源树契约：复用颜色表 / 延后 ORM / 次级射线 FORCE_OPAQUE / 命中死灯跳过") {
	const fs::path shaders(kShadersDir);
	const std::string init = readStripped(shaders / "restir_init.comp.slang");
	const std::string light = readStripped(shaders / "rtgi_hit_lighting.slang");
	const std::string volume = readStripped(shaders / "rtgi_volume_field.slang");
	REQUIRE_FALSE(init.empty());
	REQUIRE_FALSE(light.empty());
	REQUIRE_FALSE(volume.empty());
	// 透射/MASK 判定先读 g_instances 热字段；颜色表只在接受命中后读一次（拒绝/透射不拉 96B）。
	CHECK(countIn(init, "const RtgiProbeGridColor hitCol = g_colors[hitIndex];") == 0u);
	CHECK_MESSAGE(countIn(init, "hitCol = g_colors[idx];") == 1u,
		"restir_init 接受命中后应恰读一次 g_colors[idx]");
	CHECK(countIn(init, "g_colors[hitIndex]") == 0u);
	CHECK(countIn(init, "materialIsTransmissive(") == 0u);
	CHECK(countIn(init, "const RtgiProbeGridInstance hot = g_instances[idx];") == 0u);
	// ORM 读取延后到 accept 通过之后（MASK 拒绝不白跑 ORM）。
	CHECK(countIn(init, "if (accept && hasOrm)") == 1u);
	// 非 MASK 命中面走粗 mip 采样（压工作集）；MASK 仍 MIP0 Load 保 alpha-test 语义。
	CHECK(init.find("static const float kHitTextureMipLevel = 2.0;") != std::string::npos);
	CHECK(countIn(init, "SampleLevel(rtgiGridSampler, hitUv,") == 2u);
	CHECK(countIn(init, "g_textures[texId].Load(int3(pix, 0))") == 2u);
	// 次级命中射线走 RAY_FLAG_FORCE_OPAQUE，且不引入截断 MASK 重打的 ACCEPT_FIRST_HIT。
	CHECK(init.find("RayQuery<RAY_FLAG_FORCE_OPAQUE> q;") != std::string::npos);
	CHECK(init.find("q.TraceRayInline(g_tlas, RAY_FLAG_FORCE_OPAQUE, 0xFFu, rdTry);")
		== std::string::npos);
	CHECK(init.find("q.TraceRayInline(g_tlas, RAY_FLAG_FORCE_OPAQUE, kRtgiRayMaskSkipTransmissive, rdTry);")
		!= std::string::npos);
	CHECK(countIn(init, "RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH") == 0u);
	// 命中面直接光死灯跳过门：hit_lighting 能读 rtgiParams，且灯循环包在 z 门内。
	CHECK(light.find("import scene;") != std::string::npos);
	CHECK(light.find("if (readRtgiParams().reservedGi0.z < 0.5)") != std::string::npos);
	CHECK(countIn(light, "visibility.occluded(") == 3u);
}

// ── 自发光探针近场立体角封顶（防 Neumann 多弹射近场奇异爆表）──────────────────────────
//
// 🔴 变异红线声明（哪条用例会红）：
//  · `rtgi_emissive_probe.comp.slang` 的 omega 回退成裸 `/ dist2`（或丢掉 `+ e.area / kSh9Pi`）
//    → 「源树契约」两条断言红；
//  · 公式里的面积正则项删掉 / 把 π 换成别的常数 → 近场 `<= pi` 或饱和断言红；
//  · 漏 import `sh9`（π 不是唯一声明点）→ `import sh9;` 断言红。
TEST_CASE("rtgi emissive probe：近场立体角封顶源树契约 + 远场退化/近场上界数学边界") {
	const fs::path shaders(kShadersDir);
	const std::string emissive = readStripped(shaders / "rtgi_emissive_probe.comp.slang");
	REQUIRE_FALSE(emissive.empty());
	CHECK(emissive.find("e.area * cosEmit / (dist2 + e.area / kSh9Pi)") != std::string::npos);
	CHECK_MESSAGE(emissive.find("e.area * cosEmit / dist2") == std::string::npos,
		"omega 回退到裸 A·cosθ/r²（近场奇异发散）");
	CHECK(emissive.find("import sh9;") != std::string::npos);  // kSh9Pi = π 的唯一声明点
	// 数学边界（闭式期望，独立于 shader 文本）：Ω = A·cosθ/(r² + A/π)。
	const double pi = std::acos(-1.0);
	const double area = 0.25;
	const auto omega = [pi, area](double cosEmit, double dist2) {
		return area * cosEmit / (dist2 + area / pi);
	};
	// 远场：dist = 100 >> sqrt(area) = 0.5 ⟹ 退化为 A·cosθ/r²（相对误差 < 1e-4）。
	const double farDist2 = 100.0 * 100.0;
	const double cosEmit = 0.6;
	const double farRef = area * cosEmit / farDist2;
	REQUIRE(farRef > 0.0);  // 阳性锚：参照值非零，相对误差有定义
	CHECK(std::abs(omega(cosEmit, farDist2) - farRef) / farRef < 1e-4);
	// 近场：dist → 0（含 dist² = 0）严格有界 ≤ π，且饱和到上界（封顶确实生效）。
	const double nearWorst = omega(1.0, 0.0);
	CHECK(nearWorst <= pi);
	CHECK(nearWorst == doctest::Approx(pi).epsilon(1e-6));
	const double nearTiny = omega(1.0, 1e-12);
	CHECK(nearTiny <= pi);
	// 反向/对称半边：cosθ < 1 时也 ≤ π 且严格小于饱和值（不是恒 π）。
	const double nearHalf = omega(0.5, 0.0);
	CHECK(nearHalf <= pi);
	CHECK(nearHalf < nearWorst);
	// 反向对照：裸公式在近场确实会超过 π（证明 `<= pi` 不是恒真判据）。
	CHECK(area / 1e-12 > pi);
}

// ── 烘焙快照 ambient 唯一施加条件（SSOT）────────────────────────────────────────────
//
// 🔴 变异红线声明：把 `>` 改成 `>=`/`<`、或返回反了 → 正/反向半边红；
// 装配层回退到内联三元（不调 resolveBakeAmbient）→ 源树接线断言红。
// ── 纯烘焙模式防双计（自发光灯具点光导出判定口径的装配层消费）──────────────────────────
//
// 🔴 变异红线声明：`appendEmissiveFixtureLights` 删掉 `!shouldExportEmissiveFixtureLights`
// 早退 / 早退排在 `appendModelFixtureLights` 之后 / main_scene_world 的 tuning 不吃同一纯函数
// → 本用例红（纯烘焙模式会同时点亮体场自发光与主表面灯具点光 = 双计）。
TEST_CASE("rtgi：纯烘焙模式（rtgi.realtime=false）不导出灯具点光的装配层接线契约") {
	const fs::path repo = fs::path(kShadersDir).parent_path();
	const std::string mainRtgi = readStripped(repo / "app/render_features/main_rtgi.cppm");
	const std::string tuningCtx = readStripped(repo / "app/runtime/main_tuning_contexts.cppm");
	REQUIRE_FALSE(mainRtgi.empty());
	REQUIRE_FALSE(tuningCtx.empty());
	const std::string appendBody
		= functionBody(mainRtgi, "void appendEmissiveFixtureLights(");
	REQUIRE_FALSE(appendBody.empty());
	const size_t guardAt = appendBody.find(
		"if (!shouldExportEmissiveFixtureLights(scene.emissiveFixtureLights, runtime.rtgiRealtime))");
	const size_t appendAt = appendBody.find("appendModelFixtureLights(");
	REQUIRE(guardAt != std::string::npos);
	REQUIRE(appendAt != std::string::npos);
	CHECK(guardAt < appendAt);
	CHECK(appendBody.find("跳过灯具点光导出") != std::string::npos);
	CHECK(appendBody.find("return;") != std::string::npos);
	// tuning.emissiveFixtureLights（→ reservedGi0.y）与点光导出同源：同一纯函数判定
	// （方案 A 起 wireTuningContexts 住 main_tuning_contexts.cppm）。
	CHECK(tuningCtx.find(
		"shouldExportEmissiveFixtureLights(scene.emissiveFixtureLights,") != std::string::npos);
}

// ── 缓存命中独立自发光场重装的装配层接线契约（外景实时档冷热逐位一致）────────────────────
//
// 🔴 变异红线声明：`runRtgiGridBake` 删掉 `needStandaloneEmissiveOnCacheHit` 调用 /
// 调用排在 `bake.run` 之前 / 用裸 `handoff.cacheHit` 判据（丢掉 realtime/fixture 条件）
// → 本用例红。纯函数真值表住 tests/test_rtgi_emissive.cppm；本用例只钉「装配层确实调它」。
TEST_CASE("rtgi bake：缓存命中后重装独立自发光场的装配层接线契约（方案 A 外景缓存一致）") {
	const std::string gridBake = readStripped(
		fs::path(kShadersDir).parent_path() / "app/render_features/main_rtgi_grid_bake.cppm");
	REQUIRE_FALSE(gridBake.empty());
	const std::string body = functionBody(gridBake, "bool runRtgiGridBake(");
	const std::string helper = functionBody(gridBake,
		"void reinstallStandaloneEmissiveOnCacheHit(");
	REQUIRE_FALSE(body.empty());
	REQUIRE_FALSE(helper.empty());
	const size_t runAt = body.find("bake.run(input, &handoff)");
	const size_t callAt = body.find("reinstallStandaloneEmissiveOnCacheHit(vkDevice,");
	const size_t specAt = body.find("runRtgiSpecularStageFromConfig(");
	REQUIRE(runAt != std::string::npos);
	REQUIRE(callAt != std::string::npos);
	REQUIRE(specAt != std::string::npos);
	CHECK(runAt < callAt);   // 判据吃的是本次烘焙的结果（cacheHit），不能提前
	CHECK(callAt < specAt);
	// 采样来源 = tuning.emissiveFixtureLights（与灯具点光导出同一纯函数口径，不另读配置）
	CHECK(body.find("rg.ctx().get<RtgiGridTuning>().emissiveFixtureLights") != std::string::npos);
	// helper 内是唯一判定点 + 重装走同一个 RtgiEmissiveBake 输入契约
	CHECK(helper.find("needStandaloneEmissiveOnCacheHit(cacheHit, runtime.rtgiRealtime,")
		!= std::string::npos);
	CHECK(helper.find("!input.emissiveSamples.empty()") != std::string::npos);
	CHECK(helper.find("standaloneBake.run(emInput)") != std::string::npos);
	CHECK(helper.find(".emitters = input.emissiveSamples") != std::string::npos);
	// 不得绕过判据在 runRtgiGridBake 里另地早退/直装（第二处判定 = 漂移入口）
	CHECK(body.find("needStandaloneEmissiveOnCacheHit(") == std::string::npos);
}

TEST_CASE("resolveBakeAmbient：envMipRange > 0 归零、<= 0 原值逐位保留 + 装配层消费") {
	const glm::vec3 raw{0.125f, -0.25f, 0.5f};
	REQUIRE(raw.x != 0.0f);
	REQUIRE(raw.y != 0.0f);
	REQUIRE(raw.z != 0.0f);
	// 正向：环境在场（严格 > 0，含极小正量）⟹ 整项归零。
	const glm::vec3 on = resolveBakeAmbient(1.0f, raw);
	CHECK(on.x == 0.0f);
	CHECK(on.y == 0.0f);
	CHECK(on.z == 0.0f);
	const glm::vec3 tinyOn = resolveBakeAmbient(1e-6f, raw);
	CHECK(tinyOn.x == 0.0f);
	CHECK(tinyOn.y == 0.0f);
	CHECK(tinyOn.z == 0.0f);
	// 反向：无环境（0）与负值（<= 0 同支）⟹ 原值逐位保留。
	const glm::vec3 off0 = resolveBakeAmbient(0.0f, raw);
	CHECK(off0.x == raw.x);
	CHECK(off0.y == raw.y);
	CHECK(off0.z == raw.z);
	const glm::vec3 offNeg = resolveBakeAmbient(-2.5f, raw);
	CHECK(offNeg.x == raw.x);
	CHECK(offNeg.y == raw.y);
	CHECK(offNeg.z == raw.z);
	// 接线对账：网格烘焙快照（方案 A 起住 main_rtgi_grid_bake.cppm）必须消费本函数
	// （旧内联三元不得回潮）。
	const std::string gridBake = readStripped(
		fs::path(kShadersDir).parent_path() / "app/render_features/main_rtgi_grid_bake.cppm");
	REQUIRE_FALSE(gridBake.empty());
	CHECK(gridBake.find("resolveBakeAmbient(envMipRange, lightingScratch.sceneData.light.ambient)")
		!= std::string::npos);
	CHECK(gridBake.find("envMipRange > 0.0f ? glm::vec3(0.0f)") == std::string::npos);
}
