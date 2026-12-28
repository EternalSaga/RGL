module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <filesystem>     // writeIfChanged 判据：临时目录、mtime、残留文件清点
#include <random>         // 临时目录名去重（同机并发跑测试不互踩）
#include <initializer_list>

/**
 * test_rtgi_probe —— RTGI 批 2 刀 4「启动期 ray query 命中探针」里**纯 CPU** 那一层的判据
 * （零设备、零窗口，`just test` 就跑）。
 *
 * ## 被测对象
 * `kdx/rtgi_probe.cppm` 的纯函数组：`probeRayBasis` / `probeRayAt` / `probePlaneDistance` /
 * `analyzeProbeHits` / `probeInstanceColor` / `probeDistanceGray` + 探针网格常数。
 * **不是** `TEST_SUITE("gpu")`：这几段一个 VkDevice 都不碰（分流判据 = 「这段逻辑需不需要一个
 * VkDevice 才能跑」）。设备侧那半（真追 TLAS）的判据 = 门开态引擎冒烟（`just smoke --config-base
 * qa/configs/proc_scene` 的 `rtgi: probe` 汇总行 + VVL errors=0 + 两张
 * PPM 目检），不在这里做。
 *
 * ## 为什么这几条值得单独钉（截图与冒烟都看不见的那一类）
 * 探针的 GPU 半边只干一件事：把 CPU 交给它的射线原样打出去。所以**射线错了、编码错了、统计错了，
 * GPU 全都会忠实地执行并忠实地写回**——门开冒烟的汇总行照样"有命中"，PPM 照样"看着像一张图"。
 * 三条静默失效各有物理后果：
 *   · **ndcY 没走翻转口径**（写成 `y/H*2−1`）→ 整张探针图上下镜像，中心像素从"朝下 27°"变"朝上"，
 *     闭式距离判据整个失去意义（同 `izb_create.comp.slang` 记的"上下镜像"事故同族）；
 *   · **planeDistance 符号错**（`eyeY/dirY`）→ 期望值变负数 → 对拍恒不符，而 WARN 若绑在它身上
 *     要么恒响要么恒哑；
 *   · **instanceIndex 调色板撞色** → PPM 目检把两个实例读成一个，"9 枚 objectSlot 都被认出来"
 *     这条免费强判据当场失效。
 * ⟹ 这些只能在这里钉（期望值全部闭式手算，出处见各用例注释；不抄被测码、不抄 schema、不抄生成物）。
 *
 * ## 🔴 变异红线声明（本文件的存在理由；每条 = 一个改坏形态 → 哪几条用例红）
 * 方法学照 skill `kdx-test-discipline`：备份/还原用不带 mtime 的 copy、显式
 * `cmake --build build --target kdx_tests`（tests/ 是 EXCLUDE_FROM_ALL，`just build` 不编它）、
 * 核对**构建自身**的返回码（clang 前端崩则重试，RC≠0 一律不读测试输出）、每条还原后重跑全量基线
 * 断言全绿、变异保留变量使用。
 *
 * ### 🔴 变异实测记录（2026-10-28 实跑，**11/11 全部被捕获**；harness =
 *  `/tmp/opencode/mutate_rtgi_probe.py`，逐条明细 = `/tmp/opencode/mutate_rtgi_probe.log`，
 *  汇总 = `/tmp/opencode/mutate_run.out`。"红 N" = doctest 报的失败断言数（`assertions:` 那行）。
 *  每条变异还原后重跑 `just test` 全量基线**逐条 RC=0**（922 用例 / 23 万断言）。
 *  ⚠ 表里的 `:NNN` 是**那次实测**的行号（本文件自身也算进去了），本文件任何增删都会让它们漂移
 *  ⟹ 复现某条变异时**认断言文本，不认行号**。）
 *
 * | # | 变异（改坏 `kdx/rtgi_probe.cppm`）| 红 | 红在哪（本文件行号 + 断言）|
 * |---|---|---|---|
 * | M1 | ndcY 去翻转（`ndcY = (y+0.5)/h*2−1`）| 5 | :157 四角 dir.y（4 条）+ :172 非 1 宽高比那条 |
 * | M2 | ndcX 取反 | 6 | :156 四角 dir.x（4 条）+ :171 非 1 宽高比 + :179 中心列符号 |
 * | M3 | tanHalfX 忘乘 aspect（系数写成恒 1）| 1 | :127 `b1a.tanHalfX` 期望 2 实得 1（aspect=2 那条） |
 * | M4 | probePlaneDistance 符号错（`eyeY/dirY`）| 5 | :184 正向半 REQUIRE（FATAL，本用例后续不跑）+ :272/:273/:276/:277 合成场景 planeMatch 与中心闭式 |
 * | M5 | dirY 方向守卫删（条件改恒假）| 1 | :205 `CHECK_FALSE(probePlaneDistance(3.0, -1e-9f))` |
 * | M6 | basis 的 right 叉积倒序（`cross(worldUp, forward)`）| 5 | :114/:118（identity 的 right/up）+ :136/:139/:140（45° 俯角） |
 * | M7 | 调色板撞色（palette[3] 改成 palette[0]）| 1 | :215 前 9 色两两互异 |
 * | M8 | 距离灰度反向（近=白）| 51 | :231/:232/:233 端点三条 + :238 单调循环 48 条 |
 * | M9 | dominant 同计数取**大**下标（`>` 改 `>=`）| 2 | :270 与 :289 的 `topIndex`（都 0→1） |
 * | M10 | outOfRange 判据弱化（`>=` 改 `>`）| 1 | :282 `s2.outOfRange` 期望 2 实得 1（`idx == instanceCount` 漏计） |
 * | M11 | planeMatch 容差放大到 0.5（改 `kProbePlaneMatchTol`）| 2 | :272/:273 planeMatches 2→3（超容差那条被误计） |
 *
 * ⚠ **两条"是变异教出来的"课**（都不是先想清楚再写的，是跑出来的）：
 *   · **M5 首跑整条套件全绿**——上一版反向半只测了 `dirY = +1e-9`，而那种情况后面那条 `t <= 0`
 *     顺带就拦住了 ⟹ "删掉方向守卫"当时**没有任何一条断言看得见**。真缺口是 `dirY` 为**极小
 *     负数**：`t = −3/−1e-9 = 3e9` 是个合法正数，闭式距离给出**公里级**假值，而中心像素判据读的
 *     就是它。:205/:206 那两条（一拒一受）就是这么补进来的——没有这次变异它们不会存在。
 *   · **M3 用"直接删掉 aspect"跑不出结论**：`aspect` 成了未用形参 ⟹ `-Wunused-parameter` +
 *     `-Werror` 先让**构建**红，量到的是编译器不是判据。改成"系数恒 1"（`* (1 + aspect*0)`）
 *     语义等价而形参仍被使用，才拿到上面那条读数。
 *
 * ⚠ M4/M5 是**一正一反成对**（skill 教训："扣掉已知量"类判据单独一条必假）：正向半钉"该出数时
 * 数是对的"，反向半钉"不该出数时真不出数"——只留任何一半，把函数改成恒 0 / 恒 nullopt 的假实现
 * 都能骗过阳性锚点。
 */
export module test_rtgi_probe;

import kdxstd;
import rtgi_probe;  // 被测：probeRayBasis / probeRayAt / probePlaneDistance / analyzeProbeHits / 编码对

/** 容差比较。本构建的 doctest::Approx **没有** `margin` 成员（只有 epsilon），
 *  而这里要的正是**绝对**容差（方向向量分量、t 都是 O(1) 量级），故直接手写比较。 */
bool near(double actual, double expected, double tol) {
    const double d = actual - expected;
    return (d < 0.0 ? -d : d) <= tol;
}

namespace {

/** 手工搭一份射线基（跳过 probeRayBasis 直接喂 probeRayAt，让"像素→方向"单独可判）。 */
Knodax::ProbeRayBasis identityBasis(float tanHalfX, float tanHalfY) {
	Knodax::ProbeRayBasis b{};
	b.forward = glm::vec3(0.0f, 0.0f, -1.0f);
	b.right = glm::vec3(1.0f, 0.0f, 0.0f);
	b.up = glm::vec3(0.0f, 1.0f, 0.0f);
	b.tanHalfX = tanHalfX;
	b.tanHalfY = tanHalfY;
	return b;
}

/** 闭式手算：normalize(-0.5, ±0.5, -1) 的分量（1/(2·√1.5) 与 1/√1.5，出处 = 勾股，不来自被测码）。 */
constexpr float kInv2Sqrt15 = 0.4082482904638630f;  // 0.5/√1.5
constexpr float kInvSqrt15 = 0.8164965809277260f;   // 1.0/√1.5

/** 闭式手算：proc_scene 相机（camera.lua position (2.6,3,3.4) → target (0,0.9,0.3)，fov 45°）
 *  中心像素射线打到 y=0 平面的距离 = 3.0·|d|/2.1，|d| = √(2.6²+2.1²+3.1²) = √20.78。
 *  = 3.0 × 4.5585086…/2.1 = 6.5121660…（手算，出处 = camera.lua 的两个点，不是引擎输出）。 */
constexpr float kProcCenterPlaneT = 6.5121660f;

}  // namespace

TEST_CASE("rtgi probe：probeRayBasis 两个闭式姿态 + 退化早退") {
	using Knodax::probeRayBasis;
	// ① identity：eye (0,0,3) → target (0,0,0)，fov 90°，aspect 1
	//    forward=(0,0,-1)、right=cross(f,(0,1,0))=(1,0,0)、up=(0,1,0)、tanHalf 都 = tan45° = 1。
	const auto b1 = probeRayBasis(glm::dvec3(0.0, 0.0, 3.0), glm::dvec3(0.0, 0.0, 0.0),
		1.5707963267948966f /* π/2 */, 1.0f);
	CHECK(near(b1.forward.x, 0.0f, 1e-5f));
	CHECK(near(b1.forward.y, 0.0f, 1e-5f));
	CHECK(near(b1.forward.z, -1.0f, 1e-5f));
	CHECK(near(b1.right.x, 1.0f, 1e-5f));
	CHECK(near(b1.right.y, 0.0f, 1e-5f));
	CHECK(near(b1.right.z, 0.0f, 1e-5f));
	CHECK(near(b1.up.x, 0.0f, 1e-5f));
	CHECK(near(b1.up.y, 1.0f, 1e-5f));
	CHECK(near(b1.up.z, 0.0f, 1e-5f));
	CHECK(near(b1.tanHalfY, 1.0f, 1e-5f));
	CHECK(near(b1.tanHalfX, 1.0f, 1e-5f));  // aspect=1 时 thx=thy（M3 靠下一条钉）
	// aspect≠1 钉带（M3 = "tanHalfX 忘乘 aspect" 只在 aspect≠1 时可见，上面那条对它恒盲）：
	// 同一 identity 姿态换 aspect=2 ⟹ tanHalfX = 2·tanHalfY = 2。
	const auto b1a = probeRayBasis(glm::dvec3(0.0, 0.0, 3.0), glm::dvec3(0.0, 0.0, 0.0),
		1.5707963267948966f /* π/2 */, 2.0f);
	CHECK(near(b1a.tanHalfY, 1.0f, 1e-5f));
	CHECK(near(b1a.tanHalfX, 2.0f, 1e-5f));
	// ② 45° 俯角：eye (0,3,3) → target (0,0,0)。forward=(0,-√2/2,-√2/2)、right=(1,0,0)、
	//    up=cross(right,forward)=(0,√2/2,-√2/2)。全部勾股闭式。
	const float s = 0.7071067811865475f;
	const auto b2 = probeRayBasis(glm::dvec3(0.0, 3.0, 3.0), glm::dvec3(0.0, 0.0, 0.0),
		1.5707963267948966f /* π/2 */, 1.0f);
	CHECK(near(b2.forward.x, 0.0f, 1e-5f));
	CHECK(near(b2.forward.y, -s, 1e-5f));
	CHECK(near(b2.forward.z, -s, 1e-5f));
	CHECK(near(b2.right.x, 1.0f, 1e-5f));  // M6：叉积倒序 ⟹ 本行反号红
	CHECK(near(b2.right.y, 0.0f, 1e-5f));
	CHECK(near(b2.right.z, 0.0f, 1e-5f));
	CHECK(near(b2.up.y, s, 1e-5f));
	CHECK(near(b2.up.z, -s, 1e-5f));
	// ③ 退化：eye == target（长度 0）⟹ 早退返回默认基（forward=(0,0,-1)），不出 NaN。
	const auto b3 = probeRayBasis(glm::dvec3(1.0), glm::dvec3(1.0), 0.7f, 1.6f);
	CHECK(near(b3.forward.z, -1.0f, 1e-5f));
	CHECK(near(b3.tanHalfY, 0.0f, 1e-5f));  // 默认基的切线未填 = 0
}

TEST_CASE("rtgi probe：probeRayAt 四角射线逐分量闭式（y 翻转口径 + 非 1 宽高比各钉一处）") {
	// 2×2 网格、identity 基、tanHalf 都 1：四角 ndc = ±0.5，dir = normalize(f + r·±0.5 + u·±0.5)
	//   = normalize(±0.5, ±0.5, −1)，|·| = √1.5。闭式分量：±0.40824829 / ±0.40824829 / −0.81649658。
	const auto basis = identityBasis(1.0f, 1.0f);
	const glm::dvec3 eye(0.0, 0.0, 3.0);
	const auto checkDir = [](const Knodax::RtgiProbeRay& r, float wx, float wy) {
		CHECK(near(r.originX, 0.0f, 1e-5f));
		CHECK(near(r.originY, 0.0f, 1e-5f));
		CHECK(near(r.originZ, 3.0f, 1e-5f));
		CHECK(near(r.dirX, wx * kInv2Sqrt15, 1e-5f));
		CHECK(near(r.dirY, wy * kInv2Sqrt15, 1e-5f));
		CHECK(near(r.dirZ, -kInvSqrt15, 1e-5f));
	};
	// framebuffer 行 0 = 顶 = ndc.y +1（引擎负 viewport 口径）：(0,0) 的 ndcY=+0.5。
	// M1（去 y 翻转）⟹ (0,0) 的 dir.y 变 −0.408 红；M2（ndcX 取反）⟹ dir.x 变 +0.408 红。
	checkDir(Knodax::probeRayAt(basis, eye, 0, 0, 2, 2), -1.0f, +1.0f);
	checkDir(Knodax::probeRayAt(basis, eye, 1, 0, 2, 2), +1.0f, +1.0f);
	checkDir(Knodax::probeRayAt(basis, eye, 0, 1, 2, 2), -1.0f, -1.0f);
	checkDir(Knodax::probeRayAt(basis, eye, 1, 1, 2, 2), +1.0f, -1.0f);
	// 非 1 宽高比单独钉（M3 = tanHalfX 忘乘 aspect 只在这条红，aspect=1 的上面全盲）：
	// tanHalfX=2、tanHalfY=1，pixel(1,0)：ndc=(0.5,0.5) → dir = normalize(0+2·0.5, 0+1·0.5, −1)
	//   = normalize(1, 0.5, −1)，|·| = 1.5（√2.25 精确）⟹ (2/3, 1/3, −2/3)。
	const auto basis2 = identityBasis(2.0f, 1.0f);
	const auto r = Knodax::probeRayAt(basis2, eye, 1, 0, 2, 2);
	CHECK(near(r.dirX, 2.0f / 3.0f, 1e-5f));
	CHECK(near(r.dirY, 1.0f / 3.0f, 1e-5f));
	CHECK(near(r.dirZ, -2.0f / 3.0f, 1e-5f));
	// 中心行钉带：奇数高 225 的中心行 y=112 的 ndcY **恰为 0**（(112.5/225)·2 = 1）——闭式判据
	// 的"中心像素 dir ≈ forward"前提依赖这一格。identity 基下 forward.y=0、up 项系数=0 ⟹ dir.y 恰 0。
	const auto rc = Knodax::probeRayAt(identityBasis(0.7f, 0.4f), eye,
		Knodax::kProbeCenterX, Knodax::kProbeCenterY, Knodax::kProbeWidth, Knodax::kProbeHeight);
	CHECK(near(rc.dirY, 0.0f, 1e-6f));  // 中心行 ndcY 恰 0（改网格常数这条先红）
	CHECK(rc.dirX > 0.0f);  // 中心列 ndcX = 1/width > 0（略偏右），符号钉住口径
}

TEST_CASE("rtgi probe：probePlaneDistance 闭式距离（一正一反成对）") {
	// 正向半：eye y=3、dirY=-0.5 → t = 3/0.5 = 6（勾股闭式）。
	REQUIRE(Knodax::probePlaneDistance(3.0, -0.5f).has_value());
	CHECK(near(static_cast<double>(*Knodax::probePlaneDistance(3.0, -0.5f)), 6.0, 1e-5));
	// 中心像素整链闭式：proc_scene 相机（camera.lua 的两个绝对点）→ basis → 中心射线 → 平面距离
	// = 6.5121660…（手算，出处 = camera.lua，不是引擎输出）。
	const auto b = Knodax::probeRayBasis(glm::dvec3(2.6, 3.0, 3.4), glm::dvec3(0.0, 0.9, 0.3),
		0.7853981633974483f /* 45° 竖向 fov（camera.lua fovDegrees）*/,
		static_cast<float>(Knodax::kProbeWidth) / Knodax::kProbeHeight);
	const auto center = Knodax::probeRayAt(b, glm::dvec3(2.6, 3.0, 3.4),
		Knodax::kProbeCenterX, Knodax::kProbeCenterY, Knodax::kProbeWidth, Knodax::kProbeHeight);
	REQUIRE(Knodax::probePlaneDistance(3.0, center.dirY).has_value());
	CHECK(near(static_cast<double>(*Knodax::probePlaneDistance(3.0, center.dirY)),
		static_cast<double>(kProcCenterPlaneT), 1e-3));
	// 反向半（M4/M5 的成对判据）：朝上 / 水平 / 地下 三种都不该出正距离。
	CHECK_FALSE(Knodax::probePlaneDistance(3.0, 0.5f).has_value());   // 朝上 = 永远碰不到 y=0
	CHECK_FALSE(Knodax::probePlaneDistance(3.0, 0.0f).has_value());   // 水平 = 平行平面
	CHECK_FALSE(Knodax::probePlaneDistance(-1.0, -0.5f).has_value()); // 地下朝下 = 平面在反方向
	CHECK_FALSE(Knodax::probePlaneDistance(3.0, 1e-9f).has_value());  // 近平行守卫
	// 🔴 近平行守卫**单独钉**（变异实测逼出来的缺口，2026-10-28 M5 首跑）：`dirY` 是极小
	// **负**数时，后面那条 `t <= 0` 反向半**抓不住**它——t = −3/−1e-9 = 3e9 是个合法正数，于是
	// "朝地面但几乎平行"的射线会给出**公里级**的假闭式距离，而中心像素判据读的就是它。
	// 上一版只测了 `+1e-9`（被 t≤0 顺带拦住），所以"删掉方向守卫"这个变异整条套件全绿。
	CHECK_FALSE(Knodax::probePlaneDistance(3.0, -1e-9f).has_value());  // 朝下但近平行 → 拒
	CHECK(Knodax::probePlaneDistance(3.0, -1e-3f).has_value());        // 稍陡就该出数（守卫不是一刀切）
}

TEST_CASE("rtgi probe：instanceIndex 调色板前 9 色两两互异（免费强判据的载体），miss=黑，取模回绕") {
	// proc_scene 恰好 9 个 objectSlot ⟹ 前 9 色互异才能一眼数出"打了几个不同实例"。
	std::vector<std::array<uint8_t, 3>> seen;
	for (uint32_t i = 0; i < 9u; ++i) {
		const auto c = Knodax::probeInstanceColor(i, true);
		for (const auto& s : seen)
			CHECK(s != c);  // M7：调色板撞色 ⟹ 本循环红
		seen.push_back(c);
	}
	// miss = 纯黑，且黑不在调色板里（"没打中"与"打中黑实例"不可混）。
	const auto miss = Knodax::probeInstanceColor(0u, false);
	CHECK(miss == std::array<uint8_t, 3>{0, 0, 0});
	for (uint32_t i = 0; i < 12u; ++i) {
		const auto c = Knodax::probeInstanceColor(i, true);
		CHECK(c != std::array<uint8_t, 3>{0, 0, 0});
	}
	// 取模回绕确定性（bistro 1591 枚实例时颜色复用，但复用必须是确定的）：i 与 i+12 同色。
	for (uint32_t i = 0; i < 12u; ++i)
		CHECK(Knodax::probeInstanceColor(i, true) == Knodax::probeInstanceColor(i + 12u, true));
}

TEST_CASE("rtgi probe：距离灰度单调（近黑远白）+ miss 白 + 窗口饱和") {
	CHECK(Knodax::probeDistanceGray(0.0f, true) == 0);
	CHECK(Knodax::probeDistanceGray(12.0f, true) == 255);
	CHECK(Knodax::probeDistanceGray(100.0f, true) == 255);  // 窗口外饱和
	CHECK(Knodax::probeDistanceGray(0.0f, false) == 255);   // miss 白
	uint8_t prev = 0;
	for (float t = 0.0f; t <= 12.0f; t += 0.25f) {
		const uint8_t g = Knodax::probeDistanceGray(t, true);
		CHECK(g >= prev);  // 单调不减（M8：反向映射 ⟹ 本行红）
		prev = g;
	}
	// 中心像素量级的读数落点（目检可读性锚：6.5m 应在中灰附近，不该贴边）
	const uint8_t mid = Knodax::probeDistanceGray(6.5f, true);
	CHECK(mid > 100u);
	CHECK(mid < 180u);
}

TEST_CASE("rtgi probe：analyzeProbeHits 合成场景（直方图/dominant/越界/planeMatch/中心全读数）") {
	// 5 像素合成（eye y=3）：
	//  p0 命中 idx0 t=6.00（planeT=6.00，|Δ|=0 ≤ 0.05 → planeMatch）
	//  p1 命中 idx1 t=2.00（planeT=6.00 → 不符）
	//  p2 miss（dirY 朝上，平面不适用）
	//  p3 命中 idx0 t=6.02（|Δ|=0.02 ≤ 0.05 → planeMatch）
	//  p4 命中 idx1 t=6.10（|Δ|=0.10 > 0.05 → **不**符；M11 容差放大 ⟹ 这条被误计、planeMatches 红）
	std::vector<Knodax::RtgiProbeRay> rays = {
		{0, 3, 0, 0, -0.5f, -0.5f}, {0, 3, 0, 0, -0.5f, -0.5f}, {0, 3, 0, 0, 0.5f, -0.5f},
		{0, 3, 0, 0, -0.5f, -0.5f}, {0, 3, 0, 0, -0.5f, -0.5f},
	};
	std::vector<Knodax::RtgiProbeHit> hits = {
		{6.00f, 1u, 0u, 11u}, {2.00f, 1u, 1u, 22u}, {-1.0f, 0u, 0xFFFFFFFFu, 0xFFFFFFFFu},
		{6.02f, 1u, 0u, 33u}, {6.10f, 1u, 1u, 44u},
	};
	const auto s = Knodax::analyzeProbeHits(hits, rays, /*centerIdx=*/0, 3.0, /*instanceCount=*/2);
	CHECK(s.total == 5u);
	CHECK(s.hits == 4u);  // p0/p1/p3/p4 命中，只有 p2 是 miss
	CHECK(s.misses == 1u);
	CHECK(s.outOfRange == 0u);
	CHECK(s.histogram.size() == 2u);
	CHECK(s.histogram.at(0u) == 2u);
	CHECK(s.histogram.at(1u) == 2u);  // p1 与 p4 都是 idx1
	CHECK(s.topIndex == 0u);   // 2 > 1，idx0 占优
	CHECK(s.topCount == 2u);
	CHECK(s.planeMatches == 2u);
	CHECK(s.planeMatchDistinct == 1u);  // 相符的全是 idx0（"距离自洽 ⟹ 画的是同一层地面"）
	CHECK(s.centerInstance == 0u);
	CHECK(near(s.centerMeasured, 6.00f, 1e-5f));
	CHECK(s.centerExpectedValid);
	CHECK(near(s.centerExpected, 6.0f, 1e-5f));  // -3/-0.5
	CHECK(s.centerNearPlane);  // 命中点 y = 3 + 6·(-0.5) = 0

	// 越界判据（M10：`>=` 弱化到 `>` ⟹ idx==instanceCount 的越界漏计红）：
	const auto s2 = Knodax::analyzeProbeHits(hits, rays, 0, 3.0, /*instanceCount=*/1);
	CHECK(s2.outOfRange == 2u);  // p1/p4 的 idx1 ≥ 1
	// dominant 同计数取**最小**下标（M9：`>` 改 `>=` ⟹ 同计数时后见的 idx1 顶掉 idx0 红）：
	std::vector<Knodax::RtgiProbeHit> tie = {
		{1.0f, 1u, 1u, 0u}, {1.0f, 1u, 0u, 0u},
	};
	std::vector<Knodax::RtgiProbeRay> tieRays(2, rays[0]);
	const auto s3 = Knodax::analyzeProbeHits(tie, tieRays, 0, 3.0, 2);
	CHECK(s3.topIndex == 0u);
	CHECK(s3.topCount == 1u);
	// 全 miss：hits=0、直方图空、topIndex 哨兵（WARN 的"全空"判据读的就是 hits==0）。
	std::vector<Knodax::RtgiProbeHit> allMiss(3, hits[2]);
	std::vector<Knodax::RtgiProbeRay> up(3, rays[2]);
	const auto s4 = Knodax::analyzeProbeHits(allMiss, up, 0, 3.0, 2);
	CHECK(s4.hits == 0u);
	CHECK(s4.histogram.empty());
	CHECK(s4.topIndex == 0xFFFFFFFFu);
	CHECK_FALSE(s4.centerExpectedValid);  // 朝上射线：闭式不适用
	// 中心越界防御：centerIdx ≥ total 时不读不崩（中心字段保持哨兵）。
	const auto s5 = Knodax::analyzeProbeHits(hits, rays, 99u, 3.0, 2);
	CHECK(s5.centerInstance == 0xFFFFFFFFu);
	CHECK(s5.hits == 4u);  // 其余统计不受影响
}

TEST_CASE("rtgi probe：writeIfChanged 内容变了才换文件（一正一反成对 + 四种边界）") {
	// 🔴 成对的必要性是刀 3 的变异实测教出来的：**"相同就跳过"这类判据单独一条必假**——
	// 一个"永远跳过、什么都不写"的假实现能骗过"第二次不重写"那条，只有"内容变了必须重刷"
	// 这半拦得住。两条都在本用例里，缺一不算交付。
	namespace fs = std::filesystem;
	std::error_code ec;
	std::random_device rd;
	const auto dir = fs::temp_directory_path(ec)
		/ ("kdx_wic_" + std::to_string(rd()) + "_" + std::to_string(rd()));
	REQUIRE(fs::create_directories(dir, ec));
	INFO(dir.string().c_str());

	const auto bytesOf = [](std::initializer_list<int> vs) {
		std::vector<std::byte> out;
		for (const int v : vs)
			out.push_back(static_cast<std::byte>(v));
		return out;
	};
	const auto readBack = [&](const fs::path& f) {
		return Knodax::readFileBytes(f.string().c_str());
	};
	const auto mtimeOf = [&] { return fs::last_write_time(dir / "blob.bin", ec); };
	bool changed = false;
	const auto first = bytesOf({ 1, 2, 3 });

	// ① 目标不存在 → 必须写。🔴 把"没有可比对象"读成"相同"会让首次运行静默不产出，
	//    而判据读图 / 对拍会没东西可读。
	const auto blob = dir / "blob.bin";
	CHECK_FALSE(readBack(blob).has_value());  // 不存在 = nullopt（区别于下面的"存在但为空"）
	REQUIRE(Knodax::writeIfChanged(blob.string().c_str(), first, changed));
	CHECK(changed);
	REQUIRE(readBack(blob).has_value());
	CHECK(readBack(blob)->size() == 3u);
	const auto t1 = mtimeOf();

	// ② 反半之一：**同内容再写 → 不重写、mtime 逐位不动**。这是本轮唯一能机器验证
	//    "确实没碰磁盘"的读数——光比内容比不出来，内容本来就相同。
	REQUIRE(Knodax::writeIfChanged(blob.string().c_str(), bytesOf({ 1, 2, 3 }), changed));
	CHECK_FALSE(changed);
	CHECK(mtimeOf() == t1);

	// ③ 反半之二：**内容变了必须重刷**（"永远跳过"的假实现在 ② 上全绿，只有这条拦得住）。
	REQUIRE(Knodax::writeIfChanged(blob.string().c_str(), bytesOf({ 9, 9 }), changed));
	CHECK(changed);
	// 用**内容**证"确实重刷了"（比 mtime 不等可靠：后者依赖时钟粒度）。
	REQUIRE(readBack(blob).has_value());
	CHECK(readBack(blob)->size() == 2u);

	// ④ 长度相同、内容不同 → 也必须重刷。只比长度会静默漏掉"同尺寸改内容"，
	//    而**换机位时 rays/hits 的字节数不变、内容全变**，正好落在这一档。
	REQUIRE(Knodax::writeIfChanged(blob.string().c_str(), bytesOf({ 1, 1 }), changed));
	CHECK(changed);
	REQUIRE(readBack(blob).has_value());
	CHECK((*readBack(blob))[0] == std::byte{ 1 });
	CHECK((*readBack(blob))[1] == std::byte{ 1 });

	// ⑤ "存在但为空" ≠ "不存在"：空文件是上次写崩的现场，必须当成"要重刷"。
	const auto empty = dir / "empty.bin";
	{
		auto* f = std::fopen(empty.string().c_str(), "wb");
		REQUIRE(f != nullptr);
		std::fclose(f);
	}
	REQUIRE(readBack(empty).has_value());      // 存在
	CHECK(readBack(empty)->empty());           // 但为空（与 ① 的 nullopt 区分开）
	REQUIRE(Knodax::writeIfChanged(empty.string().c_str(), first, changed));
	CHECK(changed);
	CHECK(readBack(empty)->size() == 3u);

	// ⑥ 写空内容：首次要产出空文件，第二次判"相同"跳过（别让空数组走出一条特殊路径）。
	const auto zero = dir / "zero.bin";
	REQUIRE(Knodax::writeIfChanged(zero.string().c_str(), {}, changed));
	CHECK(changed);
	REQUIRE(readBack(zero).has_value());
	REQUIRE(Knodax::writeIfChanged(zero.string().c_str(), {}, changed));
	CHECK_FALSE(changed);

	// ⑦ 🔴 不留垃圾：任何一次调用之后都不能有 `.tmp` 残留。半写文件被下次读到 = 静默错，
	//    而本函数存在的意义恰恰是"读者永远看到完整版本"。
	for (const auto& e : fs::directory_iterator(dir, ec))
		CHECK(e.path().extension() != ".tmp");

	fs::remove_all(dir, ec);
}
