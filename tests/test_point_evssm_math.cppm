module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>  // vec4（与 shader 矩组同形；GMF 自带）
#include <cmath>     // std::exp/std::log（自由函数不经 BMI 传递，GMF 自带）
#include <algorithm> // std::clamp/std::max
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

// point_evssm_moments.comp.slang 的**源树契约** + 深度线性化/矩编码的 **C++ 镜像**（I2 Phase 3b）。
//
// ## 为什么两层都要
//
// 公式住在 shader 里，`just test` 不跑 GPU ⟹ 只做 C++ 镜像的话，shader 被改坏（例如有人
// 把透视逆变换写成方向光的 `exp(c(2d−1))`）本文件照样全绿。所以：
//  ① 源树契约读 `point_evssm_moments.comp.slang` 的文本，钉住三件事的存在：
//     透视逆变换式、`exp(c·(2t−1))` 且 c 来自 push、没有 5.5 字面量；
//  ② C++ 镜像按同一式子算端点/单调/往返/退化，钉住**数学语义**（源树文本钉不住算错）。
// 两层合起来才覆盖"公式对且真的写在 shader 里"。变异红线：
//   · 把 zLinear 改成 zLinear = n + d·(f−n)（线性深度）→ ① 红（式不在）+ ② 的往返红；
//   · 把 t 归一化删掉（直接 z = exp(c(2·zLinear−1))）→ ② 的端点（d=1 ⟹ t=1）红；
//   · 把 exponent 换回 5.5 字面量 → ① 的"无 5.5"与"读 push.exponent"两条一起红；
//   · moments 少 −1/z 或 1/z² → ② 的 far 矩身份红。
//
// ## 期望值出处
//
// · 透视逆变换 = Vulkan RH-ZO 投影的解析逆（near 平面 d=0 → z=n，far 平面 d=1 → z=f）；
// · 矩编码 = Filament computeDepthMomentsVSM（z = e^{c(2t−1)}，(z, z², −1/z, 1/z²)）；
// · c 的 fp16 上界 = vk_resources::kEvssmExponent（唯一权威源，本文件不写第二个数）。

export module test_point_evssm_math;

import kdxstd;
import vk_resources;      // kEvssmExponent
import point_evssm_layout; // pointEvssmAtlasLayout（mip 链段数）
import frame_draw_list;   // pointShadowEvssmDataActive（构造门）
import shadow_config;     // PointShadowMode

namespace Knodax {
namespace {

constexpr float kC = kEvssmExponent;

/// 读 shader 源（`KDX_SHADER_SRC_DIR` 由 tests/CMakeLists.txt 注入）。
std::string readShader(const char* file) {
	std::ifstream in(std::string(KDX_SHADER_SRC_DIR) + "/" + file);
	if (!in.is_open())
		return {};
	std::ostringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

/// 子串包含（源树契约用；不复用被测机制）。
bool contains(const std::string& haystack, std::string_view needle) {
	return haystack.find(needle) != std::string::npos;
}

/// shader 的透视深度线性化（与 point_evssm_moments.comp.slang 逐式同形）：
/// d 是 Vulkan RH-ZO 深度，返回归一化线性距离 t ∈ [n/f, 1]。
float linearT(float d, float n, float f) {
	float t = 1.0f;
	if (f > n && n > 0.0f && d < 1.0f) {
		const float zLinear = n * f / (f - d * (f - n));
		t = std::clamp(zLinear / f, 0.0f, 1.0f);
	}
	return t;
}

/// shader 的矩编码（c 由调用方给 = push.exponent）。
glm::vec4 encodeMoments(float t, float c) {
	const float z = std::exp(c * (t * 2.0f - 1.0f));
	return {z, z * z, -1.0f / z, 1.0f / (z * z)};
}

}  // namespace

TEST_CASE("点光矩 shader 源树契约：透视逆变换 / push 指数 / far 矩 / 无 5.5 字面量") {
	const std::string src = readShader("point_evssm_moments.comp.slang");
	INFO("路径 = KDX_SHADER_SRC_DIR/point_evssm_moments.comp.slang");
	REQUIRE_MESSAGE(!src.empty(), "读不到 point_evssm_moments.comp.slang（KDX_SHADER_SRC_DIR 漂了？）");
	// ① 透视逆变换（RH-ZO）：写成子串而不是"含 n 与 f"——后者对线性深度也成立。
	CHECK(contains(src, "n * f / (f - d * (f - n))"));
	// ② 指数重映射且 c 来自 push（不是常量）。
	CHECK(contains(src, "exp(c * (t * 2.0 - 1.0))"));
	CHECK(contains(src, "const float c = max(push.exponent"));
	// ③ 无 5.5 字面量：指数只有一个来源（host 策略），shader 写死 = 双源。
	CHECK_FALSE(contains(src, "5.5"));
	// ④ far 矩：tile 超界显式写最大矩（不依赖深度图恰好被清过）。
	CHECK(contains(src, "tile >= push.tileCount"));
	CHECK(contains(src, "farMoments"));
	// ⑤ near/range 来自 binding 74 的 nearRange（与 CPU 投影同源），不是自算的常量。
	CHECK(contains(src, "readPointShadowFaceNearRange(tile)"));
	// ⑥ 深度只读、矩只写：binding 类型就是权限声明（反射据此填方向）。
	CHECK(contains(src, "Texture2D<float> pointEvssmDepth"));
	CHECK(contains(src, "RWTexture2D<float4> pointEvssmMomentsMip0"));
}

TEST_CASE("透视线性化：端点 / 单调 / 与解析逆式往返（n=0.25, f=10）") {
	constexpr float n = 0.25f;
	constexpr float f = 10.0f;
	// far 平面 d=1 → t=1（空 texel = 最大矩的机制入口）；near 平面 d=0 → t=n/f。
	CHECK(linearT(1.0f, n, f) == doctest::Approx(1.0f));
	CHECK(linearT(0.0f, n, f) == doctest::Approx(n / f));
	// d 增大（更远）⟹ t 单调增。
	float prev = -1.0f;
	for (int i = 0; i <= 64; ++i) {
		const float t = linearT(static_cast<float>(i) / 64.0f, n, f);
		CHECK(t >= prev);
		prev = t;
	}
	// 往返：t → d 的解析逆，再线性化回来逐点相等（逆式抄错就红）。
	for (float d : {0.0f, 0.1f, 0.37f, 0.5f, 0.73f, 0.99f}) {
		const float t = linearT(d, n, f);
		const float zLinear = t * f;
		const float back = (f - n * f / zLinear) / (f - n);
		CHECK(back == doctest::Approx(d).epsilon(1e-5));
	}
	// 退化：far <= near / near <= 0 / d NaN 一律 far（t=1），不产生除零或 NaN。
	CHECK(linearT(0.5f, 1.0f, 1.0f) == 1.0f);
	CHECK(linearT(0.5f, 0.0f, 10.0f) == 1.0f);
	const float nan = std::nanf("");
	CHECK(linearT(nan, n, f) == 1.0f);
}

TEST_CASE("矩编码：far 面身份 / fp16 上界 / 与 kEvssmExponent 同源") {
	// t=1 的矩 = far 面最大矩 (e^c, e^2c, −e^−c, e^−2c)；空 texel 全亮就靠它。
	const glm::vec4 far = encodeMoments(1.0f, kC);
	CHECK(far.x == doctest::Approx(std::exp(kC)));
	CHECK(far.y == doctest::Approx(std::exp(2.0f * kC)));
	CHECK(far.z == doctest::Approx(-std::exp(-kC)));
	CHECK(far.w == doctest::Approx(std::exp(-2.0f * kC)));
	// fp16 有限域：最大矩的 .y 与 1/z² 都不溢出（c 上调越过 ln(65504)/2 就红）。
	CHECK(far.y <= 65504.0f);
	CHECK(far.w <= 65504.0f);
	// t=0.5 → z = e^0 = 1：矩是中点单位元，也是"指数忘了乘 2 或忘了 −1"时最先变形的一格。
	const glm::vec4 mid = encodeMoments(0.5f, kC);
	CHECK(mid.x == doctest::Approx(1.0f));
	CHECK(mid.y == doctest::Approx(1.0f));
	CHECK(mid.z == doctest::Approx(-1.0f));
	// 单调：t 越大 z 越大（编码可逆的前提）。
	CHECK(encodeMoments(0.8f, kC).x > encodeMoments(0.2f, kC).x);
}

TEST_CASE("mip 链段数与构造门：downsample 级数 = mipLevels−1，每级 tile 仍 >= 1") {
	// PointEvssmShadow 的循环 `level = 1..mipLevels−1` 的圈数来源；faceRes 是 2 的幂
	// （配置层 [64,1024] 校验）⟹ 每级 dstTile = faceRes>>level 在最后一级仍 >= 8。
	for (uint32_t faceRes : {64u, 128u, 256u, 512u, 1024u}) {
		const PointEvssmAtlasLayout layout = pointEvssmAtlasLayout(4, faceRes);
		CHECK(layout.mipLevels >= 1u);
		for (uint32_t level = 1; level < layout.mipLevels; ++level)
			CHECK((faceRes >> level) >= 1u);
	}
	// 构造门 = 档位谓词：off/rt/rt_ssp 不建对象（零命令），evssm/hybrid 才建。
	// 判据本体住在 frame_draw_list（与选灯/管线克隆同吃一条），此处只钉"门就是它"。
	CHECK_FALSE(pointShadowEvssmDataActive(PointShadowMode::off));
	CHECK_FALSE(pointShadowEvssmDataActive(PointShadowMode::rt));
	CHECK_FALSE(pointShadowEvssmDataActive(PointShadowMode::rtSsp));
	CHECK(pointShadowEvssmDataActive(PointShadowMode::evssm));
	CHECK(pointShadowEvssmDataActive(PointShadowMode::hybrid));
}

}  // namespace Knodax
