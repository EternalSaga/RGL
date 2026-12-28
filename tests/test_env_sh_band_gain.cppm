module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <array>
#include <cstring>  // std::memcpy（逐位比较：把 9×vec4 当字节序列看）
#include <filesystem>
#include <fstream>
#include <initializer_list>  // 范围 for 的花括号列表（modules 下不从 import 带进来）
#include <string>
#include <string_view>  // checkBitwise 的标签形参（modules 下不靠传递 include）
#include <vector>

/**
 * test_env_sh_band_gain —— 债-175 验收线量具的**引擎侧旋钮**判据（零设备、零窗口，`just test` 跑）。
 *
 * ## 被测对象
 * `kdx/env_sh.cppm` 的三带增益纯函数组：`ShBandGain` / `bandGainOf` / `applyShBandGain`，
 * 外加「接线只在一处」这条**射程**判据（源树对账）。
 *
 * ## 为什么这几条值得单独钉
 * 这个旋钮的用途是给「出射漫反射辐照度差百分之几画面开始可辨」量出验收线（债-175）。
 * 量具读的是**像素差**，而像素差对旋钮内部的错法几乎不敏感 —— 三种最可能的做坏形态
 * 全都表现为"跑通了、出图了、数也变了"，只有单测能红：
 *   · **带→索引写错**（l1 带覆盖成 1..2 或 0..2）→ 三带敏感度量的是三个不同的东西，
 *     最后取来当线的那一档**归因到错的带**；
 *   · **恒等档不恒等**（默认值被改 / 早退分支被换成"总是乘一下"而乘的不是 1.0）→
 *     出厂画面被静默改动，而三枚截图锚是逐位判据、只覆盖出厂态，**扫档表里没人知道**；
 *   · **增益漏到漫反射以外那一路**（镜面立方图 / 天空盒）→ 图像变化归因不到漫反射，
 *     这条线就白量了（换 env 图会同时改天空盒与镜面路，同一个混淆）。
 *
 * 🔴 **逐位**比较而不是近似比较：本旋钮的默认档契约是「一个 bit 都不动」，
 * 用 `Approx` 就等于把契约写成"差不多不动"（本项目登记的半吊子形态）。
 * 期望值的出处 = 数学事实「乘 2 的幂在 IEEE754 下是精确的指数平移」，测试里用**加法**
 * 实现（`x + x` 而不是 `x * 2.0f`），不抄被测码的算子。
 *
 * ## 🔴 变异红线声明（本文件的存在理由；每条 = 一个改坏形态 → 哪几条用例红）
 *  · `bandGainOf` 的 `l < 4` 改成 `l < 3`（l1 带只覆盖 1..2）→ 「l1 带」与「九格全钉」两条红
 *  · `bandGainOf` 的 `l < 1` 改成 `l < 2`（l0 带吃掉下标 1）→ 「l0 带」「l1 带」「九格全钉」三条红
 *  · 恒等早退分支被去掉（删 `if (g.isIdentity()) return {sh, false};`）→ 「恒等档」红
 *    （applied 翻成 true；**注意**：光看 9 个系数看不出这条变异——乘 1.0f 逐位不变，
 *    所以 applied 这半条判据不是装饰，它是该分支唯一的可观测面）
 *  · `ShBandGain` 的某枚默认值 1.0f 改成 1.02f → 「恒等档」红 + 三枚出厂截图锚红
 *  · 增益漏到镜面路（在 `kdx/texture_pool.cppm` 的重投影里也乘一次）→ 「接线唯一」源树对账红
 *  · 增益写进 shader（改 `scene.slang::irradianceSH` 求值端）→ 「不碰 shader」那条对账红
 *  · 增益退回**装载期**（把 `applyShBandGain` 从 render_list_impl 的每帧拷贝处挪回
 *    `Environment::setIrradianceSH`）→ 「接线唯一」红（唯一调用点变成 environment.cppm）。
 *    🔴 这条是本次重构新增的：旋钮的价值在于**可热重载**（扫一档 0.29s 而不是重开进程
 *    12.8s），而装载期生效在像素上与每帧生效完全同形，只有源树对账能分开两者。
 *  · 热重载回调里删掉 `env.shBandGain = ...`（旋钮变成只能启动期读一次）→ 「接线唯一」里
 *    钉回调体内赋值的那条红（计数范围**收在回调体里**、且数的是 `shBandGain =` 而不是
 *    `shBandGain`——早先那版数全文件出现次数，实测删掉赋值后还剩 4 次日志引用照样绿）
 *  · 删掉注入档那条 warn（保留赋值）→ 「接线唯一」里数 `->warn(` 的那条红（回调体里
 *    本来有两条 warn：解析失败保留旧值 + 注入档声明；只剩前者 = 接没接上看不出来，
 *    而"这一档看不出变化"与"旋钮根本没接上"在像素上完全同形）
 *  · 增益字段搬出 `SceneEnv`（挪进某个服务类）→ 「接线唯一」里钉 scene_context 的那条红
 *  · 配置键名写错（解析器读成 sh_band_gains）→ tests/test_scene_config.cppm 的往返用例红
 * 实跑读数与扫档表 → `docs/rtgi_gt_参考路径追踪.md` §5j；债账 → `docs/还债总账.md` 债-175。
 */
export module test_env_sh_band_gain;

import kdxstd;
import env_sh;

using Knodax::applyShBandGain;
using Knodax::bandGainOf;
using Knodax::ShBandGain;

namespace {

/** 哨兵：被测动作**绝不可能**产出它（源表里没有这个值，且增益只有 1/2/4/8 四档）。
 *  它存在的唯一理由 = 给「先铺垃圾再断言不是垃圾」那类锚点当垃圾，见 skill kdx-test-discipline。 */
constexpr float kSentinel = 12345.678f;

/** 九个互不相同、含正负与不同量级的系数（.w 恒 0 = 引擎侧的真实形态：projectRadianceSH9 只填 xyz）。 */
std::array<glm::vec4, 9> ladder() {
	std::array<glm::vec4, 9> a{};
	for (int i = 0; i < 9; ++i) {
		const float s = (i % 2) != 0 ? -1.0f : 1.0f;
		a[i] = glm::vec4{s * (0.5f + static_cast<float>(i)), s * (1.25f + 2.0f * static_cast<float>(i)),
			s * (0.0625f * static_cast<float>(i + 1)), 0.0f};
	}
	return a;
}

/** 整表铺满哨兵（"输出缓冲区里还留着上一次的垃圾"这个前提得由测试自己造出来）。 */
std::array<glm::vec4, 9> poisoned() {
	std::array<glm::vec4, 9> a{};
	for (auto& v : a)
		v = glm::vec4{kSentinel, kSentinel, kSentinel, kSentinel};
	return a;
}

/** 把 9×vec4 当**字节序列**看（float 的 `==` 会把 +0.0/-0.0 与两个 NaN 读成相等，逐位判据不吃这个亏）。 */
using Bytes = std::array<unsigned char, sizeof(glm::vec4) * 9>;
Bytes raw(const std::array<glm::vec4, 9>& sh) {
	Bytes out{};
	std::memcpy(out.data(), sh.data(), out.size());
	return out;
}

/** 逐位断言：`got` 的第 i 项与 `want` 的第 i 项字节相同（不同就点名下标，归因不必再猜）。 */
void checkBitwise(const std::array<glm::vec4, 9>& got, const std::array<glm::vec4, 9>& want,
	std::string_view what) {
	for (int i = 0; i < 9; ++i) {
		const std::string label = std::string(what) + " 下标 " + std::to_string(i);
		INFO(label);  // 🔴 先落成局部量：INFO 直接把 `a + " 字面量" + b` 展开进 MessageBuilder
		              // 会解析成 `(builder << a) + " 字面量"`（<< 与 + 的优先级），编不过
		CHECK(std::memcmp(&got[i], &want[i], sizeof(glm::vec4)) == 0);
	}
}

/** 逐位断言：第 i 项**变了**（与入参字节不同）。恒等/映射类判据的阳性半边。 */
bool differsAt(const std::array<glm::vec4, 9>& got, const std::array<glm::vec4, 9>& src, int i) {
	return std::memcmp(&got[i], &src[i], sizeof(glm::vec4)) != 0;
}

/** 精确倍率的**独立**实现：乘 2 的幂 = 指数平移，用加法算与用乘法算逐位相同（源值均为正规数）。 */
constexpr float doubled(float v) { return v + v; }
constexpr float quadrupled(float v) { return doubled(v) + doubled(v); }
constexpr float octupled(float v) { return quadrupled(v) + quadrupled(v); }

/**
 * 期望表：src 的 [lo,hi] 闭区间按 scale 缩放、**其余逐位保留**（.w 恒保留 = 0）。
 * 🔴 期望值的出处 = 「哪一些下标属于这一带 × 该带乘这个倍率」这条被钉的契约本身，
 * 缩放本体用上面的加法实现，不抄被测码的 `*`。
 */
std::array<glm::vec4, 9> expectBand(const std::array<glm::vec4, 9>& src, int lo, int hi,
	float (*scale)(float)) {
	std::array<glm::vec4, 9> out = src;
	for (int i = lo; i <= hi; ++i)
		out[i] = glm::vec4{scale(src[i].x), scale(src[i].y), scale(src[i].z), src[i].w};
	return out;
}

/** 三带各给一个倍率的期望表（九格全钉那条用例用）。 */
std::array<glm::vec4, 9> expectThreeBands(const std::array<glm::vec4, 9>& src,
	float (*s0)(float), float (*s1)(float), float (*s2)(float)) {
	auto out = expectBand(src, 0, 0, s0);
	out = expectBand(out, 1, 3, s1);
	return expectBand(out, 4, 8, s2);
}

// ── 源树对账的读文件 + 剥注释（判据本体，见「接线唯一」用例）───────────────────

namespace fs = std::filesystem;

/** 读源文件原文并剥掉行注释/块注释（注释里提几次名字都不算"代码里的调用点"）。 */
std::string readStripped(const fs::path& path) {
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in.good())
		return {};
	const size_t size = static_cast<size_t>(in.tellg());
	in.seekg(0, std::ios::beg);
	std::string all(size, '\0');
	in.read(all.data(), static_cast<long>(size));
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

size_t countOf(const std::string& text, std::string_view needle) {
	size_t n = 0;
	for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1))
		++n;
	return n;
}

/**
 * 取 `[from, to)` 之间的片段（`from` 找不到 → 空串；`to` 找不到 → 取到文件尾）。
 * 用途：把计数范围**收进某一个回调体内**——"整个文件里出现过这个名字"是弱判据
 * （赋值被删、只剩日志里还提着的形态它抓不到），而"重载回调里有赋值"才是要钉的事。
 */
std::string slice(const std::string& text, std::string_view from, std::string_view to) {
	const size_t begin = text.find(from);
	if (begin == std::string::npos)
		return {};
	const size_t end = text.find(to, begin + from.size());
	return end == std::string::npos ? text.substr(begin) : text.substr(begin, end - begin);
}

}  // namespace

TEST_SUITE("env_sh_band_gain") {

TEST_CASE("恒等档：默认 {1,1,1} 时 9 个系数逐位不变，且 applied = false（早退，一次乘法都没做）") {
	const auto src = ladder();
	// 阳性锚点：先往输出缓冲区铺满"被测动作绝不可能产出"的垃圾，**铺完立刻回读自证**，
	// 再跑被测动作 —— 否则"锚点没铺上"与"代码是对的"这两种情况在断言里长得一模一样。
	auto out = poisoned();
	REQUIRE(raw(out) == raw(poisoned()));

	const auto r = applyShBandGain(src, ShBandGain{});
	CHECK_FALSE(r.applied);  // 🔴 恒等档必须**说自己没动过**：调用点据此决定打不打 warn
	out = r.sh;
	CHECK(raw(out) == raw(src));  // 逐位（不是 Approx）：默认档的契约是"一个 bit 都不动"
}

TEST_CASE("l0 带：只有下标 0 变（= 精确 2 倍），其余 8 项逐位不变") {
	const auto src = ladder();
	const auto r = applyShBandGain(src, ShBandGain{2.0f, 1.0f, 1.0f});
	CHECK(r.applied);
	CHECK(differsAt(r.sh, src, 0));
	checkBitwise(r.sh, expectBand(src, 0, 0, doubled), "l0=2");
	for (int i = 1; i < 9; ++i)
		CHECK_FALSE(differsAt(r.sh, src, i));
	// .w 是留白位（projectRadianceSH9 恒填 0），乘完还得是 0：scene data 尾区按 16B stride 排布，
	// 留白位被污染 = 辐照度区与相邻区的边界判据失效。
	CHECK(std::memcmp(&r.sh[0].w, &src[0].w, sizeof(float)) == 0);
}

TEST_CASE("l1 带：只有下标 1..3 变（🔴 带边界 = 1..3，不是 1..2 也不是 0..3）") {
	const auto src = ladder();
	const auto r = applyShBandGain(src, ShBandGain{1.0f, 2.0f, 1.0f});
	CHECK(r.applied);
	for (int i : {1, 2, 3})
		CHECK(differsAt(r.sh, src, i));
	checkBitwise(r.sh, expectBand(src, 1, 3, doubled), "l1=2");
	// 反向半边：下标 0（l0 带）与 4..8（l2 带）一个 bit 不许动
	CHECK_FALSE(differsAt(r.sh, src, 0));
	for (int i = 4; i < 9; ++i)
		CHECK_FALSE(differsAt(r.sh, src, i));
}

TEST_CASE("l2 带（反向用例）：l2=2 时 l0/l1 四项逐位不动，只有 4..8 变") {
	const auto src = ladder();
	const auto r = applyShBandGain(src, ShBandGain{1.0f, 1.0f, 2.0f});
	CHECK(r.applied);
	for (int i = 0; i < 4; ++i)
		CHECK_FALSE(differsAt(r.sh, src, i));
	for (int i : {4, 5, 6, 7, 8})
		CHECK(differsAt(r.sh, src, i));
	checkBitwise(r.sh, expectBand(src, 4, 8, doubled), "l2=2");
}

TEST_CASE("九格全钉：增益 {2,4,8} 时每个下标乘的恰是它所属那一带（识别每一格属于哪一带）") {
	// 三条单带用例各自只钉"哪几格变"，两两之间仍可能同时错而互相掩盖（例如下标 1 与 4 对调：
	// l1 用例里 1 变了、l2 用例里 4 变了，两条都绿）。三带取**三个不同倍率**一次钉死全表。
	const auto src = ladder();
	const auto r = applyShBandGain(src, ShBandGain{2.0f, 4.0f, 8.0f});
	CHECK(r.applied);
	checkBitwise(r.sh, expectThreeBands(src, doubled, quadrupled, octupled), "{2,4,8}");
	// bandGainOf 是带→索引映射的唯一声明点，逐下标钉一遍（与上面互为交叉核对，不是冗余：
	// 上面钉"结果"，这里钉"声明"，改边界时两处必须一起改）。
	for (int i = 0; i < 9; ++i) {
		const ShBandGain g{2.0f, 4.0f, 8.0f};
		INFO("l = ", i);
		CHECK(bandGainOf(g, i) == (i < 1 ? 2.0f : (i < 4 ? 4.0f : 8.0f)));
	}
}

TEST_CASE("isIdentity 用 == 而不是容差：与 1.0 差 1e-6 的增益是注入档，不许被读成恒等") {
	CHECK(ShBandGain{}.isIdentity());
	CHECK_FALSE(ShBandGain{1.000001f, 1.0f, 1.0f}.isIdentity());
	CHECK_FALSE(ShBandGain{1.0f, 1.0f, 0.999999f}.isIdentity());
	// 反向半边：三枚里只有一枚非恒等 ⟹ 整档是注入档（早退必须是**三枚全 1**）
	const auto src = ladder();
	CHECK_FALSE(applyShBandGain(src, ShBandGain{1.0f, 1.0f, 1.0f}).applied);
	CHECK(applyShBandGain(src, ShBandGain{1.0f, 1.0f, 1.000001f}).applied);
	// 而那一档确实只动 l2 带（"非恒等才乘"乘的是**该带**，不是全表）
	const auto r = applyShBandGain(src, ShBandGain{1.0f, 1.0f, 1.000001f});
	for (int i = 0; i < 4; ++i)
		CHECK_FALSE(differsAt(r.sh, src, i));
}

TEST_CASE("接线唯一（源树对账）：增益只作用在漫反射 SH 那一个写点，镜面文件与 shader 零命中") {
	// 🔴 这条是"射程"判据：旋钮若漏到镜面立方图 / 天空盒那一路，图像变化就归因不到漫反射，
	// 量出来的线整个作废。那两条路是**设备路径**（packHalf2x16 上传），`just test` 里跑不到
	// ⟹ 只能钉源码结构（先例 = tests/test_rtgi_bake.cppm 的 SH 约定源树对账）。
	const fs::path dir = KDX_MODULE_SRC_DIR;
	// 先自证读得到、且剥注释真的在剥（否则"零命中"会因为"根本没读到文件"而假绿）
	const std::string envSh = readStripped(dir / "base/env_sh.cppm");
	REQUIRE(envSh.size() > 4000u);
	CHECK(envSh.find("applyShBandGain") != std::string::npos);  // 代码里的定义在
	CHECK(envSh.find("受控偏差注入") == std::string::npos);      // 注释里的名字已被剥掉

	// 逐文件数**调用点**：定义在 env_sh.cppm，唯一调用点在 render_list_impl.cppm 的每帧拷贝处，
	// 其余 .cppm 必须 0 次（含 texture_pool.cppm —— 镜面立方图重投影就住在那个文件里）。
	// 🔴 **必须递归**：2026-11-12 引擎四库把模块按层搬进 kdx/{base,gfx,scene,frame,app}/，
	// 只扫 kdx/ 根目录会静默少扫大半棵树，而本判据要的正是"其余文件 0 次"——少扫 = 恒真。
	std::vector<std::string> callers;
	size_t defs = 0;
	for (const auto& e : fs::recursive_directory_iterator(dir)) {
		if (!e.is_regular_file() || e.path().extension() != ".cppm")
			continue;
		const size_t n = countOf(readStripped(e.path()), "applyShBandGain(");
		if (n == 0)
			continue;
		const std::string name = e.path().filename().string();
		if (name == "env_sh.cppm")
			defs += n;
		else
			callers.push_back(name + " x" + std::to_string(n));
	}
	CHECK(defs == 1u);  // 定义一份（两份 = 两个真相源）
	REQUIRE(callers.size() == 1u);
	CHECK(callers[0] == "render_list_impl.cppm x1");

	// 🔴 增益必须作用在**每帧路径**上，不能退回装载期——否则它不可热重载，扫一档要重开一次
	// 进程（实测 12.8s/档 vs 0.29s/档）。这条把"为什么在这儿"从注释升级成判据：谁把它挪回
	// `Environment::setIrradianceSH`（装载期），上面那条 `callers[0]` 就会指到 environment.cppm
	// 而红。剩下两段（配置 → ctx、ctx → 每帧）由下面三条分别钉住，缺一段都红。
	const std::string wiring = readStripped(dir / "app/main_wiring.cppm");
	REQUIRE(wiring.size() > 2000u);  // 先自证读到了文件，否则"零命中"会因为没读到而假绿

	// ① 归属地 = SceneEnv ctx（与 exposure/aoStrength/intensity 同一个热重载落点），且只有一份
	const std::string ctx = readStripped(dir / "base/scene_context.cppm");
	REQUIRE(ctx.size() > 2000u);
	CHECK(countOf(ctx, "ShBandGain shBandGain") == 1u);

	// ② 热重载回调**必须真的写这个字段**。🔴 计数范围收在 scene.lua 那个 watch 回调体内：
	// 早先写成"整个 main_wiring 里 shBandGain 出现 ≥2 次"是弱判据——实测该文件里有 6 处，
	// 其中 4 处在日志参数里，把赋值整行删掉它照样绿（本文件评审时抓到，见 §变异）。
	constexpr std::string_view kSceneWatch = "watch(sourceDir / \"scene.lua\"";
	const std::string reload = slice(wiring, kSceneWatch, "watch(sourceDir /");
	REQUIRE(reload.size() > 200u);  // 自证真的截到了回调体（截空 = 下面全是假绿）
	CHECK(countOf(reload, "shBandGain =") == 1u);  // 恰好一次赋值（两次 = 后一次覆盖前一次）

	// ③ 注入档必须**出声**，且是"解析失败 warn"之外的那一条：量具靠它把"这一档看不出画面
	// 变化"与"旋钮根本没接上"分开（两者在像素上完全同形）。回调体里现有两条 warn =
	// 解析失败保留旧值 + 注入档声明；只留前者 = 接没接上看不出来。
	CHECK(countOf(reload, "->warn(") >= 2u);

	// 镜面那条路所在的文件里，连"增益"这个名字都不许出现（拿不到类型 = 乘不进去）
	for (const auto* token : {"ShBandGain", "shBandGain", "bandGainOf"}) {
		INFO("texture_pool.cppm 里的 ", token);
		CHECK(countOf(readStripped(dir / "texture_pool.cppm"), token) == 0u);
	}
	// 🔴 不碰 shader：求值端 scene.slang::irradianceSH 是**共用**的，动它 = 动交付图其他消费者
	std::vector<std::string> shaderHits;
	for (const auto& e : fs::directory_iterator(KDX_SHADER_SRC_DIR)) {
		if (!e.is_regular_file() || e.path().extension() != ".slang")
			continue;
		if (countOf(readStripped(e.path()), "bandGain") > 0)
			shaderHits.push_back(e.path().filename().string());
	}
	CHECK(shaderHits.empty());
}

}  // TEST_SUITE
