// mut_iface.hpp —— 插件与宿主之间的**稳定 C ABI**（POD + 函数指针，无 STL / 无 glm / 无模块类型）。
//
// 为什么边界只放 POD：跨 dlopen 边界传 C++ 类型 = 把两侧 BMI/stdlib 版本绑死（本项目
// 用 C++20 modules，mangling 里带模块名）。变异工装要的是「宿主一次编好、插件随便换」，
// 所以接口面只留 int/float/double/指针；被测函数签名里出现的 glm::vec2/vec3 一律在插件
// 内部转成 float[3]，不进 ABI。
//
// abi_version + sig 两条是防「假绿」的：
//  · abi_version 不等 → 宿主立刻拒载（结构体换序不会被读成"值怪怪的"）。
//  · sig = 构建时由构建系统算出的源文件内容哈希，烧进 .so；宿主比对期望值 →
//    「改了源码但忘了重编插件」不会表现成套件全绿，而是直接硬失败。
//    （skill rgl-test-discipline 的「陈旧二进制」三变体之一，这里机制化掉。）
//    算法的唯一实现 = 同目录 mut_sig.py（CMake 与 mutate.py 都调它，不留第二份）。
//
// 🔴 描述符里的函数指针**必须全部非空**：宿主取到空指针会当场硬失败（退出码 6），
// 而不是跳过该断言 —— 「一条都没跑」如果算通过，这套件就退化成一枚恒绿的仪器。
#pragma once

#include <cstdint>

#define MUT_ABI_VERSION 1u

/// 宿主与插件之间唯一的跨 dlopen 数据结构：两列被测实现（direct / mirror）的入口表。
struct MutDescV1 {
	uint32_t abi_version;  ///< 必须 == MUT_ABI_VERSION
	const char* tag;       ///< "direct"（被测 = 模块里那份）/ "mirror"（被测 = 插件内抄本）

	float (*halton_f)(uint32_t index, uint32_t base);
	double (*halton_d)(uint32_t index, uint32_t base);
	uint32_t (*fsr_phase)(uint32_t render_w, uint32_t upscale_w);
	int (*jumps)(const float prev_pos[3], const float cur_pos[3], const float prev_fwd[3],
		const float cur_fwd[3], float radius);

	const char* (*sig)(void);  ///< 构建签名（构建时由 mut_sig.py 生成的 mut_sig_generated.h）
};

/// 两列的取回入口。插件必须两个都导出（缺一个 = 宿主拒载，退出码 5）。
extern "C" const MutDescV1* mut_desc_direct(void);
/// mirror 列 = 插件自带抄本，改它只需重编插件这一个 TU。
extern "C" const MutDescV1* mut_desc_mirror(void);
