// plugin_taa_jitter.cpp —— 变异插件（一个 TU，编成 libkdx_mutation_taa.so；宿主经 Boost.DLL 加载）。
//
// 两套被测实现放在同一个 .so 里，宿主同一批断言各跑一遍 → 输出是一张 direct/mirror 矩阵：
//  · **direct** = `import taa_jitter;` 后调模块里那份（kdx/base/render_math/taa_jitter.cppm 编出来的
//    函数体，经 kdxbase 进本 so）。改它 = 改模块源 = 要重编 BMI + .o + 本 so。
//  · **mirror** = 下面 `// === MIRROR BEGIN/END ===` 之间插件自带的抄本。改它 = 只重编本 TU。
// 之所以两套并存：变异测试真正想知道的是「哪条断言能红」，而「红」的代价取决于变异落在
// 哪一侧。矩阵把这件事变成读数，而不是文档里的一句话。
//  · 变异脚本只在 MIRROR 段内替换镜像锚点（mutate.py:mirror_span），所以"镜像变异绝不可能
//    红在 direct 列"是**结构**保证，不靠人小心。
//
// 编译（见 CMakeLists.txt）：插件 target 只链 kdxbase（被测模块所在层）+ glm 头，
// **不**重编测试二进制、**不**碰引擎可执行。
// import 必须在任何声明之前（C++20 [module.import]/4），所以 include 一律排在 import 之后。
// glm 在这里**自己 include**（而不是指望 import taa_jitter 把它带进来）：taa_jitter 的
// GMF 里的 <glm/glm.hpp> 属于全局模块、不随 import 可见——主树 tests/test_taa_jitter.cppm
// 用的是同一个套路（自己 GMF 里 include）。GLM 宏清单由 kdxbase 的 PUBLIC 定义传下来
// （顶层 KDX_GLM_DEFINES），不在这里重列。
import kdxstd;
import taa_jitter;

#include <glm/glm.hpp>

#include "mut_iface.hpp"
#include "mut_sig_generated.h"  // 构建期由 mut_sig.py 生成 → 定义 MUT_SIG_STRING

#ifndef MUT_SIG_STRING
#define MUT_SIG_STRING "unset"  // 只有绕开 CMake 手编插件时才会走到这里（README「手动路径」）
#endif

namespace {

// ─────────────────────────── direct：转调模块那份 ───────────────────────────
float direct_halton_f(uint32_t index, uint32_t base) {
	return Knodax::haltonSequence(index, base);
}
double direct_halton_d(uint32_t index, uint32_t base) {
	return Knodax::haltonDouble(index, base);
}
uint32_t direct_fsr_phase(uint32_t render_w, uint32_t upscale_w) {
	return Knodax::fsrJitterPhaseCount(render_w, upscale_w);
}
int direct_jumps(const float pp[3], const float cp[3], const float pf[3], const float cf[3],
	float radius) {
	glm::vec3 prev_pos{pp[0], pp[1], pp[2]};
	glm::vec3 cur_pos{cp[0], cp[1], cp[2]};
	glm::vec3 prev_fwd{pf[0], pf[1], pf[2]};
	glm::vec3 cur_fwd{cf[0], cf[1], cf[2]};
	return Knodax::cameraJumps(prev_pos, cur_pos, prev_fwd, cur_fwd, radius) ? 1 : 0;
}

// ─────────────────────────── mirror：插件自带抄本 ───────────────────────────
// === MIRROR BEGIN ===   （变异脚本只在这一段里替换）
float mirror_halton_f(uint32_t index, uint32_t base) {
	float result = 0.0f;
	float factor = 1.0f / static_cast<float>(base);
	for (uint32_t i = index; i > 0u; i /= base) {
		result += factor * static_cast<float>(i % base);
		factor /= static_cast<float>(base);
	}
	return result;
}

double mirror_halton_d(uint32_t index, uint32_t base) {
	double result = 0.0;
	double factor = 1.0 / static_cast<double>(base);
	for (uint32_t i = index; i > 0u; i /= base) {
		result += factor * static_cast<double>(i % base);
		factor /= static_cast<double>(base);
	}
	return result;
}

uint32_t mirror_fsr_phase(uint32_t render_w, uint32_t upscale_w) {
	if (render_w == 0u)
		return 16u;  // = kTaaJitterPeriod
	const float n = static_cast<float>(upscale_w) / static_cast<float>(render_w);
	return static_cast<uint32_t>(8.0f * std::pow(n, 2.0f));
}

int mirror_jumps(const float pp[3], const float cp[3], const float pf[3], const float cf[3],
	float radius) {
	auto len = [](const float a[3], const float b[3]) {
		const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
		return std::sqrt(dx * dx + dy * dy + dz * dz);
	};
	if (radius > 0.0f) {
		const float move = len(cp, pp);
		if (move > 0.25f * radius)
			return 1;
	}
	auto dot = [](const float a[3], const float b[3]) {
		return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
	};
	auto norm = [&dot](const float a[3]) { return std::sqrt(dot(a, a)); };
	const float a = norm(pf), b = norm(cf);
	if (a <= 0.0f || b <= 0.0f)
		return 1;
	float cosang = dot(pf, cf) / (a * b);
	if (cosang > 1.0f)
		cosang = 1.0f;
	if (cosang < -1.0f)
		cosang = -1.0f;
	return cosang < 0.70710678f ? 1 : 0;
}
// === MIRROR END ===

const char* the_sig() {
	return MUT_SIG_STRING;
}

constexpr MutDescV1 kDirect{MUT_ABI_VERSION, "direct", direct_halton_f, direct_halton_d,
	direct_fsr_phase, direct_jumps, the_sig};
constexpr MutDescV1 kMirror{MUT_ABI_VERSION, "mirror", mirror_halton_f, mirror_halton_d,
	mirror_fsr_phase, mirror_jumps, the_sig};

}  // namespace

extern "C" const MutDescV1* mut_desc_direct(void) {
	return &kDirect;
}
extern "C" const MutDescV1* mut_desc_mirror(void) {
	return &kMirror;
}
