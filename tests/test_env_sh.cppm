module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>  // vec3 / normalize（面序契约用例的入出参形态）
#include <cmath>        // std::pow / std::sqrt / std::acos（double 闭式期望；宏与自由函数不经 BMI 保证传递，GMF 自带）

/**
 * test_env_sh —— 债-141 工作包 1 判据（被测模块 = rgl/env_sh.cppm，rlbase）
 *
 * 被测 = srgbByteToLinearTable / projectFacesSH9 / projectRadianceSH9 / cubeFaceDir
 * 四个导出函数（shBasis 留模块内部，本测试用闭式 √(1/4π) 写期望，不抄它的字面量）。
 * 债-141（docs/还债总账.md 债-141 行）的两条口径在这里第一次变成机器判据：
 *  ① sRGB 口径同源 —— 用例 4（旗标语义）+ 用例 1（查表 = 闭式 EOTF）；
 *  ② faces 与 HDR 两路同尺度 —— 用例 3（常数场两路 sh[0] 相对差 ≤ 1e-3）。
 * 🔴 删除本文件或 env_sh.cppm = 把债-141 的判据网退回「只剩启动期 Σw 护栏 + 有人读到」的状态。
 *
 * ## 期望值出处（独立于被测实现，逐条不抄被测码的算式）
 *  - sRGB EOTF 分段闭式 = sRGB 标准定义（IEC 61966-2-1），测试内 double 独立计算；
 *    锚点 table[188] = 0.502886458（闭式值，python 复核；即「线性 0.5 ≈ sRGB 字节 188」
 *    的著名定点。任务书写的 0.528 与闭式不符，按闭式入账——断言独立于实现，出处冲突时
 *    以闭式为准，裁决记录见交付报告）；
 *  - Y00 = √(1/4π)（SH 常数基定义）、Σw = 4π（全立体角 = 球面立体角定义）
 *    ⟹ 常数场 sh[0] = (b/255)·4π·√(1/4π) = (b/255)·√(4π)；
 *  - 容差里的离散化误差 = midpoint 法则对 ∫dΩ 的求和误差，python 闭式算得：
 *    faces 6 面 Σw 相对误差 size=64 → 6.0e-5、size=128 → 1.5e-5；eq 256×128 → 2.5e-5；
 *    两路之差（用例 3 的信号地板对照）→ 1.0e-5；
 *  - 高阶项上界 1e-4·|sh[0]|：常数场下 Σw·Y_lm(l≥1) 在完整八面体对称点集上**恰为零**
 *    （对称配对逐点相消，闭式），残余只有 float32 累加噪声（numpy f32 复算最大 2.2e-6，
 *    容差留 45 倍余量）；
 *  - 面序 = Vulkan 立方体贴图层序 (+X,−X,+Y,−Y,+Z,−Z)（configs/scene.lua:120 注释钉的
 *    素材面顺序 + texture_pool 的 loadEnvCubeMapFiles 文档）。
 *
 * ## 变异红线（哪条变异形态让哪条用例红；2026-10-27 逐条实测，读数见交付报告）
 *  - LUT 指数 2.4 → 2.2                    → 用例 1 红（逐项对拍 + 188 锚点）、用例 4 红（比值漂）
 *  - solidAngleScale 删掉（乘 1.0f）        → Σw=4π 护栏 throw ⟹ 用例 2/3/4 的 REQUIRE_NOTHROW 红
 *    （faces 侧本应放大 ~size²/4 = 4096 倍，但护栏先炸——「红」的读数是 throw 而不是容差破，
 *    任务书点名的用例 3 在内）
 *  - srgb 旗标恒 false（channel 忽略旗标）  → 用例 4 红（比值 = 1 ≠ 闭式 0.3250）
 *  - srgb 旗标恒 true（反向弱化形态）       → 用例 4 的反向半边红（shLin 也被乘 EOTF，闭式尺度破）
 *  - 面表 case 2/3 互换（+Y↔−Y）           → 用例 5 红。⚠ 作用域如实报：常数场对 ±Y 对称，
 *    用例 2/3 对面序**不敏感**，面序契约只有用例 5 守；面内 (s,t) 朝向约定不在本文件判据
 *    范围（那是设备级重投影行为，守它的是出厂截图锚）。
 *  - Y00 常数 0.282095f → 0.28f            → 用例 2 红（相对差 7.5e-3 ≫ 容差 5e-4）
 *  - 通道错位一族（主 agent 质检补，2026-10-27）：用例 1–5 全用 R=G=B 常数场，对
 *    「idx+0↔+2（R/B 互换）」「G 抄 R」「alpha 误入投影」**结构性失明**（常数场下这些
 *    变异逐位不可见）⟹ 用例 6 用 R-only 场 + alpha 双臂补上：R/B 互换 ⟹ .x/.z 对调红；
 *    G 抄 R ⟹ .y 非零红；alpha 参与 ⟹ 两臂不再逐位相同。实测读数见交付记录。
 */
export module test_env_sh;

import rlstd;
import test_support;
import env_sh;
import image_codec;  // DecodedImageF（等距柱状投影的输入形态，被测函数入参）

using RGL::cubeFaceDir;
using RGL::DecodedImageF;
using RGL::projectFacesSH9;
using RGL::projectRadianceSH9;
using RGL::SkySample;
using RGL::skyStratifiedSamples;
using RGL::srgbByteToLinearTable;
using RGL::testing::expectNear;

namespace {

/** sRGB EOTF 闭式分段定义（IEC 61966-2-1，double 计算；期望值出处，不抄被测码）。 */
double eotfClosed(double c) {
	return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

/** 常数场闭式尺度：sh[0] = c·4π·√(1/(4π)) = c·√(4π)（c = 线性通道值；SH 常数基定义）。 */
double constFieldSh00(double c) {
	const double fourPi = 4.0 * std::acos(-1.0);
	return c * std::sqrt(fourPi);
}

/** 6 面 RGBA8 常数字节面缓冲（每面 size²×4B，RGB=b、A=255；持有生命周期供 ptrs 用）。 */
struct FaceBuffers {
	std::array<std::vector<uint8_t>, 6> faces;
	std::array<const uint8_t*, 6> ptrs() const {
		std::array<const uint8_t*, 6> p;
		for (uint32_t f = 0; f < 6; ++f) p[f] = faces[f].data();
		return p;
	}
};

FaceBuffers makeConstFaces(uint32_t size, uint8_t byte) {
	FaceBuffers fb;
	for (auto& face : fb.faces) {
		face.assign(static_cast<size_t>(size) * size * 4, 0);
		for (size_t i = 0; i < static_cast<size_t>(size) * size; ++i) {
			face[i * 4 + 0] = byte;
			face[i * 4 + 1] = byte;
			face[i * 4 + 2] = byte;
			face[i * 4 + 3] = 255;
		}
	}
	return fb;
}

/** 常数值等距柱状 float RGB 图（与 faces 的线性通道值同量，走 projectRadianceSH9）。 */
DecodedImageF makeConstEquirect(uint32_t w, uint32_t h, float v) {
	DecodedImageF img;
	img.width = w;
	img.height = h;
	img.rgb.assign(static_cast<size_t>(w) * h * 3, v);
	return img;
}

}  // namespace

TEST_SUITE("env_sh") {

TEST_CASE("用例 1：srgbByteToLinearTable 逐项对上闭式 EOTF（256/256）+ 三枚阳性锚点") {
	// 阳性锚点：两端点是闭式定点（0→0、255→1 必须**逐位**恰），188 = 0.502886458（闭式值，
	// 「线性 0.5 ≈ 字节 188」的定点）。变异「指数 2.4→2.2」下 188 锚点漂出 1e-5 ⟹ 红。
	std::array<float, 256> table;
	REQUIRE_NOTHROW(table = srgbByteToLinearTable());
	CHECK(table[0] == 0.0f);
	CHECK(table[255] == 1.0f);
	expectNear(table[188], 0.502886458, 1e-5);
	// 逐项：闭式分段（double），相对容差 1e-5 = float pow 的几 ULP 噪声（~1e-7）放大百倍；
	// 变异指数 2.4→2.2 在 b=188 处相对差 ~1.1e-1，远超容差。
	for (int i = 0; i < 256; ++i) {
		const double c = static_cast<double>(i) / 255.0;
		INFO("i = " << i);
		expectNear(table[static_cast<size_t>(i)], eotfClosed(c), 1e-5, 1e-9);  // absTol 兜 i=0（期望 0）
	}
}

TEST_CASE("用例 2：常数 faces（字节 b，线性）⟹ sh[0] = (b/255)·√(4π)，高阶项是纯浮点噪声") {
	// 期望出处 = 闭式：常数场 sh[0] = c·Σw·Y00，Σw = 4π（全立体角）、Y00 = √(1/4π)（SH 常数基）。
	// 容差 5e-4：midpoint 离散化 6.0e-5（size=64，python 闭式算得）+ float32 累加噪声 ~1e-5，
	// 留 ~8 倍余量；而「改 Y00 字面量」的变异差 7.5e-3、「删尺度」的变异差 4096 倍，都在界外。
	const uint32_t size = 64;
	const uint8_t b = 100;
	const auto fb = makeConstFaces(size, b);
	std::array<glm::vec4, 9> sh{};
	REQUIRE_NOTHROW(sh = projectFacesSH9(fb.ptrs(), size, false));  // 合法输入不许炸 = Σw 护栏的反向用例
	const double expect0 = constFieldSh00(static_cast<double>(b) / 255.0);
	for (int ch = 0; ch < 3; ++ch) {
		INFO("ch = " << ch);
		expectNear(static_cast<double>(sh[0][ch]), expect0, 5e-4);
	}
	// 高阶项：常数场下 Σw·Y_lm(l≥1) 由对称性**恰为零**（闭式），残余只有 float32 累加噪声
	// （numpy f32 复算最大 2.2e-6·|sh[0]|）。容差 1e-4 = 45 倍余量；「面内容错位」类变异
	// （常数场换成方向性内容时的错位投影）在这条界外——它守的是「投影对常数场必须各向同性」。
	for (int i = 1; i < 9; ++i)
		for (int ch = 0; ch < 3; ++ch) {
			INFO("i = " << i << " ch = " << ch);
			CHECK(std::abs(sh[i][ch]) <= 1e-4 * std::abs(sh[0][ch]));
		}
	// 阳性守卫：sh[0] 确实非零且到闭式量级（防「全零实现」同时满足容差与高阶上界 ⟹ 假绿）。
	CHECK(std::abs(sh[0][0]) > 0.5 * expect0);
}

TEST_CASE("用例 3：faces 与等距柱状同尺度（债-141 ②）—— 同值常数场两路 sh[0] 相对差 ≤ 1e-3") {
	// 判据本体：两条上传路径的权重和必须同为 4π，否则「有 HDR 素材」与「回落 faces」两种
	// 场景的漫反射 IBL 尺度分家——债-141 的原缺陷正是 faces 漏乘 (2/size)²（512² 下 6.5e4 倍，
	// 出厂全白而判据全绿）。期望：两路都 = c·√(4π)；差只来自 midpoint 离散化
	// （eq 256×128: 2.5e-5、faces 128: 1.5e-5，python 闭式算得）⟹ 容差 1e-3 = 信号地板的百倍。
	// 🔴 REQUIRE_NOTHROW 是判据的一部分：删 solidAngleScale 的变异读数 = Σw 护栏 throw（红），
	// 而不是容差破——护栏先于求和判据出声，这条把「护栏不许被顺手删」也钉住了。
	const uint32_t size = 128;
	const uint8_t b = 100;
	const float c = static_cast<float>(static_cast<double>(b) / 255.0);
	const auto fb = makeConstFaces(size, b);
	const DecodedImageF eq = makeConstEquirect(2 * size, size, c);  // W=2H（等距柱状标准比例）
	std::array<glm::vec4, 9> shFaces{}, shEq{};
	REQUIRE_NOTHROW(shFaces = projectFacesSH9(fb.ptrs(), size, false));
	REQUIRE_NOTHROW(shEq = projectRadianceSH9(eq));
	for (int ch = 0; ch < 3; ++ch) {
		INFO("ch = " << ch);
		expectNear(static_cast<double>(shFaces[0][ch]), static_cast<double>(shEq[0][ch]), 1e-3);
	}
	// 阳性守卫：两路各自也到闭式尺度（防「两路同时塌零」被相对差判成「同尺度」）。
	const double expect0 = constFieldSh00(static_cast<double>(b) / 255.0);
	CHECK(std::abs(shFaces[0][0]) > 0.5 * expect0);
	CHECK(std::abs(shEq[0][0]) > 0.5 * expect0);
}

TEST_CASE("用例 4：srgb 旗标语义（债-141 ①）—— 同字节 srgb=true/false 的 sh[0] 比值 = 闭式 EOTF(c)/c") {
	// 旗标是「CPU 侧解码跟实际上传格式走」口径的唯一执行点（调用点按 viewCreate.format ==
	// eR8G8B8A8Srgb 决定，texture_pool loadEnvCubeMapFiles，2026-10-21 两处口径同源修复）。
	// 期望出处：sh 对通道值线性 ⟹ 比值 = 通道值之比 = EOTF(c)/c（闭式 EOTF，double）。
	// c = 100/255 ⟹ 期望 0.324966；容差 1e-4（float pow + 累加噪声 ~1e-6，百倍余量）。
	const uint32_t size = 64;
	const uint8_t b = 100;
	const auto fb = makeConstFaces(size, b);
	std::array<glm::vec4, 9> shSrgb{}, shLin{};
	REQUIRE_NOTHROW(shSrgb = projectFacesSH9(fb.ptrs(), size, true));
	REQUIRE_NOTHROW(shLin = projectFacesSH9(fb.ptrs(), size, false));
	const double c = static_cast<double>(b) / 255.0;
	const double expectRatio = eotfClosed(c) / c;
	// 前提守卫：旗标确有区分力（闭式比值远离 1；若哪天 EOTF 被改成恒等，这条先红，
	// 而不是用例被无声掏空——「比值==1」与「比值==期望」在 expectRatio≈1 时不可分）。
	REQUIRE(expectRatio < 0.9);
	for (int ch = 0; ch < 3; ++ch) {
		INFO("ch = " << ch);
		expectNear(static_cast<double>(shSrgb[0][ch]) / static_cast<double>(shLin[0][ch]),
		    expectRatio, 1e-4);
	}
	// 反向半边（对称判据各钉一半，防「旗标恒 true」被比值判绿）：线性路**不受旗标影响**，
	// 必须恰在闭式尺度 (b/255)·√(4π) 上；旗标恒 true 时 shLin 也被乘 EOTF ⟹ 这条红。
	expectNear(static_cast<double>(shLin[0][0]), constFieldSh00(c), 5e-4);
}

TEST_CASE("用例 5：面序契约 —— cubeFaceDir(0..5, 像素中心) 主轴 = Vulkan 层序 (+X,−X,+Y,−Y,+Z,−Z)") {
	// 期望出处 = Vulkan/D3D/GL 立方体贴图标准面序：configs/scene.lua:120 注释钉的素材面顺序
	// （faces 按 Vulkan 层序 0-5 排列）+ loadEnvCubeMapFiles 文档。面序错位 = 六面内容互调，
	// 出厂 HDR 路看不见（重投影自洽）、faces 回落路常数场也看不见（各向同性）——只有这条守。
	// 闭式几何：size=64 的像素中心 s=t=2·32.5/64−1=0.015625 ⟹ 主轴分量 = 1/√(1+2·0.015625²)
	// ≈ 0.99976、偏轴 ≤ 0.0157 ⟹ 阈值 0.99 / 0.02 都在几何界内，变异「case 2/3 互换」的
	// 主轴符号翻转差 2.0，远在界外。
	const uint32_t size = 64;
	const uint32_t mid = size / 2;
	constexpr int axis[6] = {0, 0, 1, 1, 2, 2};             // face → 主轴（+X,−X,+Y,−Y,+Z,−Z）
	constexpr float sign[6] = {1.0f, -1.0f, 1.0f, -1.0f, 1.0f, -1.0f};
	for (uint32_t face = 0; face < 6; ++face) {
		glm::vec3 d{};
		REQUIRE_NOTHROW(d = glm::normalize(cubeFaceDir(face, mid, mid, size)));
		INFO("face = " << face);
		for (int a = 0; a < 3; ++a) {
			if (a == axis[face])
				CHECK(d[a] * sign[face] > 0.99);  // 主轴：符号对且占优
			else
				CHECK(std::abs(d[a]) < 0.02);     // 偏轴：只允许像素中心偏移量级
		}
	}
}

TEST_CASE("用例 6：通道映射 —— R-only 场 ⟹ sh[0] 只有 .x 非零；alpha 双臂逐位相同") {
	// 为什么必须有这条（主 agent 质检补，2026-10-27）：用例 1–5 的测试图全是 R=G=B 常数场，
	// 「R/B 互换」「G 抄 R」「alpha 误入」这类**通道错位**变异在常数场上逐位不可见 ⟹ 判据对
	// 一族真实回归（上传格式 RGBA↔BGRA、索引手误）结构性失明。本条把通道身份钉进判据。
	// 期望出处 = 闭式：投影对通道值线性、R-only 场的 .x 分量退化为用例 2 的常数场（c=1）
	// ⟹ sh[0] = (√(4π), 0, 0)，高阶项由对称性恰零（同用例 2 的论证）。
	const uint32_t size = 64;
	const auto fillROnly = [&](FaceBuffers& fb, uint8_t alpha) {
		for (auto& face : fb.faces) {
			face.assign(static_cast<size_t>(size) * size * 4, 0);
			for (size_t i = 0; i < static_cast<size_t>(size) * size; ++i) {
				face[i * 4 + 0] = 255;  // R = 1.0（线性路，旗标 false）
				face[i * 4 + 1] = 0;
				face[i * 4 + 2] = 0;
				face[i * 4 + 3] = alpha;  // 两臂只差这里
			}
		}
	};
	FaceBuffers fbOpaque{}, fbClear{};
	fillROnly(fbOpaque, 255);
	fillROnly(fbClear, 0);
	std::array<glm::vec4, 9> shA{}, shB{};
	REQUIRE_NOTHROW(shA = projectFacesSH9(fbOpaque.ptrs(), size, false));
	REQUIRE_NOTHROW(shB = projectFacesSH9(fbClear.ptrs(), size, false));
	// R 通道到闭式尺度（c = 255/255 = 1）；G/B 必须恰零（容差 = 用例 2 同源：累加噪声级）
	const double expectR = constFieldSh00(1.0);
	expectNear(static_cast<double>(shA[0].x), expectR, 5e-4);
	CHECK(std::abs(shA[0].y) <= 1e-4 * expectR);  // G 抄 R ⟹ 这里非零 ⟹ 红
	CHECK(std::abs(shA[0].z) <= 1e-4 * expectR);  // R/B 互换 ⟹ .x/.z 对调，这里红
	// alpha 不参与投影：两臂只差 alpha，SH 必须**逐位**相同（alpha 误入 ⟹ 分叉 ⟹ 红）
	for (int i = 0; i < 9; ++i)
		CHECK(shA[i] == shB[i]);
}

// ─── 天空方向的确定性分层逆 CDF 采样（GT 一期机制，§5d 裁决）─────────────────────

namespace {

/// 采样对解析 SH 的相对容差。**按实测余量定，不是拍的**（1024 条视线、像素级 CDF）：
/// 平滑场实测 c0 0.002%、c1 0.034%、高阶最差 0.15% of c0；太阳型尖峰 c0 0.004%。
/// 取 0.5% = 最差reads的 3.3 倍余量。它要抓的是**口径错**（pdf 与积分分家那种，Python 侧
/// 实测 2.6% 起步且主对照完全看不见），不是去卡浮点求积噪声。
/// ⚠ 分箱版（cell=8）在同一张尖峰图上实测 15.1%——**那才是这个阈值真正要拦的量级**。
constexpr double kSkySampleTol = 5e-3;

/** 采样表 → SH9：c_l = Σ contrib·Y_l(dir)（采样器已把 1/R 与 1/pdf 折进 contrib）。 */
std::array<glm::vec3, 9> shFromSkySamples(const std::vector<RGL::SkySample>& s) {
	std::array<glm::vec3, 9> acc{};
	for (const auto& x : s) {
		const std::array<float, 9> y = RGL::shBasis(x.dir);
		for (int i = 0; i < 9; ++i)
			acc[i] += x.contrib * y[i];
	}
	return acc;
}

/** 纯方向线性场 L(dir) = base + k·dir.y（解析 SH 只有 c0 与 c[1]（y 项）非零）。 */
DecodedImageF makeLinearEquirect(uint32_t w, uint32_t h, float base, float k) {
	DecodedImageF img;
	img.width = w;
	img.height = h;
	img.rgb.resize(static_cast<size_t>(w) * h * 3);
	const float kPi = 3.14159265358979323846f;
	for (uint32_t y = 0; y < h; ++y) {
		const float lat = (0.5f - (static_cast<float>(y) + 0.5f) / static_cast<float>(h)) * kPi;
		const float val = base + k * std::sin(lat);
		for (uint32_t x = 0; x < w; ++x) {
			const size_t o = (static_cast<size_t>(y) * w + x) * 3;
			img.rgb[o] = img.rgb[o + 1] = img.rgb[o + 2] = val;
		}
	}
	return img;
}

/** 太阳型尖峰：常数底 + **一枚**像素级亮斑（真实 env 的形态：面积占 5.3e-6、能量占大头）。 */
DecodedImageF makeSunSpikeEquirect(uint32_t w, uint32_t h, float base, float peak) {
	DecodedImageF img = makeConstEquirect(w, h, base);
	const size_t o = (static_cast<size_t>(h / 3) * w + w / 2) * 3;
	img.rgb[o] = img.rgb[o + 1] = img.rgb[o + 2] = peak;
	return img;
}

/** 等距柱状最近像素取值（仅测试用：给"均匀采样"对照臂算 L）。 */
glm::vec3 equirectLookup(const DecodedImageF& img, glm::vec3 dir) {
	const float kPi = 3.14159265358979323846f;
	const float u = (std::atan2(dir.x, -dir.z) + kPi) / (2.0f * kPi);
	const float v = 0.5f - std::asin(std::clamp(dir.y, -1.0f, 1.0f)) / kPi;
	const uint32_t x = std::min(static_cast<uint32_t>(u * static_cast<float>(img.width)),
		img.width - 1);
	const uint32_t y = std::min(static_cast<uint32_t>(v * static_cast<float>(img.height)),
		img.height - 1);
	const size_t o = (static_cast<size_t>(y) * img.width + x) * 3;
	return {img.rgb[o], img.rgb[o + 1], img.rgb[o + 2]};
}

/** 均匀方向采样的 c0（黄金角球面序列）——**对照臂**，用来把 §5c 那条实测变成机器断言。 */
double uniformC0(const DecodedImageF& img, uint32_t count) {
	const double kPi = 3.14159265358979323846;
	const double kGolden = 2.399963229728653;
	double acc = 0.0;
	for (uint32_t i = 0; i < count; ++i) {
		const double y = 1.0 - 2.0 * (static_cast<double>(i) + 0.5) / static_cast<double>(count);
		const double r = std::sqrt(std::max(0.0, 1.0 - y * y));
		const double phi = static_cast<double>(i) * kGolden;
		const glm::vec3 dir{static_cast<float>(r * std::cos(phi)), static_cast<float>(y),
			static_cast<float>(-r * std::sin(phi))};
		const glm::vec3 L = equirectLookup(img, dir);
		acc += static_cast<double>(L.x) * 0.282095;
	}
	return acc * 4.0 * kPi / static_cast<double>(count);
}

}  // namespace

TEST_CASE("用例 7：常数 env ⟹ 采样零方差——c0 精确 = 4π·v·Y0，高阶项是纯浮点噪声") {
	const DecodedImageF img = makeConstEquirect(256, 128, 0.7f);
	const auto s = skyStratifiedSamples(img, 1024);
	REQUIRE(s.size() == 1024);
	const auto c = shFromSkySamples(s);
	const double kPi = 3.14159265358979323846;
	const double expect0 = 4.0 * kPi * 0.7 * 0.282095;
	expectNear(static_cast<double>(c[0].x), expect0, expect0 * 1e-4);
	expectNear(static_cast<double>(c[0].y), expect0, expect0 * 1e-4);
	expectNear(static_cast<double>(c[0].z), expect0, expect0 * 1e-4);
	// 🔴 零方差性质**只对 l=0 成立**（本用例第一版把 l>0 也要求"精确抵消"，那是错的：
	// 零方差要求 L·Y_l/pdf 是常数，而 pdf ∝ L ⟹ 只有 Y_l 为常数（l=0）时才成立）。
	// l>0 的被积函数 L·Y_l 不是常数 ⟹ 有限 R 条样本只剩**求积残差**：实测 ≤0.7% of c0。
	// 阈值取 2%：它要抓的是"pdf 与积分口径分家"那种量级错误（Python 侧实测 2.6% 起步、
	// 且当时主对照完全看不见），不是去卡浮点求积噪声。
	for (int i = 1; i < 9; ++i) {
		CHECK(std::abs(c[i].x) <= static_cast<float>(expect0 * 2e-2));
		CHECK(std::abs(c[i].y) <= static_cast<float>(expect0 * 2e-2));
	}
}

TEST_CASE("用例 8：平滑方向场 ⟹ 分层逆 CDF 与解析 SH（projectRadianceSH9）一致") {
	const DecodedImageF img = makeLinearEquirect(256, 128, 1.0f, 0.5f);
	const auto s = skyStratifiedSamples(img, 1024);
	REQUIRE(!s.empty());
	const auto got = shFromSkySamples(s);
	const auto ref = projectRadianceSH9(img);
	// 线性场只有 c0 与 c[1]（y 项）非零；两者都必须对上（相对象限 = c0）
	for (int i = 0; i < 9; ++i) {
		const double e = static_cast<double>(ref[i].x);
		const bool mustMatch = (i == 0 || i == 1);
		INFO("系数 " << i << " 解析 " << e << " 采样 " << static_cast<double>(got[i].x));
		const double err = std::abs(static_cast<double>(got[i].x) - e);
		INFO("系数 " << i << " 解析 " << e << " 采样 " << static_cast<double>(got[i].x) << " 误差 " << err);
		if (mustMatch)
			CHECK(err <= std::abs(e) * kSkySampleTol);
		else
			CHECK(err <= std::abs(static_cast<double>(ref[0].x)) * kSkySampleTol);
	}
}

TEST_CASE("用例 9：太阳型尖峰 ⟹ 分层逆 CDF 仍拿回解析 SH，而均匀采样必败（§5c 的机器版）") {
	const DecodedImageF img = makeSunSpikeEquirect(256, 128, 0.01f, 50000.0f);
	const auto s = skyStratifiedSamples(img, 1024);
	REQUIRE(!s.empty());
	const auto got = shFromSkySamples(s);
	const auto ref = projectRadianceSH9(img);
	// 尖峰占能量绝对多数 ⟹ c0 必须跟住（容差 5%，与 §5d 外推的 1024 射线量级一致）
	{
		const double err = std::abs(static_cast<double>(got[0].x) - static_cast<double>(ref[0].x));
		INFO("尖峰场 c0 解析 " << static_cast<double>(ref[0].x) << " 采样 "
			<< static_cast<double>(got[0].x) << " 相对误差 " << err / std::abs(static_cast<double>(ref[0].x)));
		CHECK(err <= std::abs(static_cast<double>(ref[0].x)) * kSkySampleTol);
	}
	// 🔴 对照臂：同一张图、同样 1024 条**均匀方向**射线 —— 它几乎必然一条都打不中那枚像素，
	//    于是 c0 只剩底的贡献。这条把"为什么必须上重要性采样"钉成断言，而不是留在文档里。
	const double uni = uniformC0(img, 1024);
	const double relErr = std::abs(uni - static_cast<double>(ref[0].x)) / std::abs(static_cast<double>(ref[0].x));
	INFO("均匀采样 c0 = " << uni << " 解析 = " << static_cast<double>(ref[0].x) << " 相对误差 " << relErr);
	CHECK(relErr > 0.5);
}

TEST_CASE("用例 10：非法输入与 A_tot=0 的射程——空表 = 调用方必须显式跳过天空项") {
	const DecodedImageF ok = makeConstEquirect(256, 128, 1.0f);
	CHECK(skyStratifiedSamples(ok, 0).empty());                                   // count = 0
	CHECK(skyStratifiedSamples(makeConstEquirect(256, 128, 0.0f), 16).empty());   // 纯黑夜景（A_tot=0）
	CHECK(skyStratifiedSamples(DecodedImageF{}, 16).empty());                     // 空图
	// 正向对照：同一张合法图必须真的给出 count 条（否则上面三条"空表"可能全是同一个 bug）
	CHECK(skyStratifiedSamples(ok, 16).size() == 16);
}

}  // TEST_SUITE
