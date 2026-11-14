// host.cpp —— 变异工装的宿主（**一次编好，之后每轮变异都不再碰它**）。
//
// 用 Boost.DLL 加载插件（rtld_now | rtld_local，与 script_spike 的 Boost.DLL 版同一条
// 配方），取 `MutDescV1` 描述符，把同一批断言分别跑在 direct / mirror 两份实现上。
//
// 断言的期望值出处（独立于被测实现，skill rgl-test-discipline「断言独立于实现」）：
//  · A1 base=3 的 float **位型** = 主链 `tests/test_taa_jitter.cppm` ④ 那张表，
//    那边写明出处是「numpy float32 独立复算」；这里当外部锚点用，不是抄实现。
//  · A2 逐项 = Halton 定义式「base 进制位反写」手算值。
//  · A3 两份精度的关系 = **整数位反写有理式** num/den（全程整数、最后一次除法）。
//  · A4 = FSR vendor **公开头文件**的档位表（1.5x→18 / 1.7x→23 / 2.0x→32 / 3.0x→72 / 1:1→8）。
//  · A5 = 除零护栏的**反向用例**（render_w=0 必须回落 16，而不是崩/inf）。
//  · A6 = 跳切判据：连续/跳切各两条 + 阈值两侧各一条（0.2r 不跳 / 0.3r 跳）。
//
// 退出码：
//  · 正常路径 = 红的断言条数（0 = 全绿，最多 12 = 6 条 × 2 列）；
//  · 硬失败一律用 **200–206**（与"红条数 0..12"不可能撞车；也不落在 128–192 = shell 表示
//    "被信号杀死"的区间， crash 不会被读成某个硬失败码）：
//      200 构建签名不符（跑了旧 .so）· 201 每列执行的断言条数 != kAssertionsPerColumn
//          （"0 例也算绿"的机制化封堵：doctest 的 `-tc` 打空是同一类假绿，这里变成退出码）
//      202 用法错 · 203 ABI 版本不符 · 204 两列构建签名不一致 · 205 加载/取符号失败
//      206 描述符里有空函数指针
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>

#include <boost/dll.hpp>

#include "mut_iface.hpp"

namespace {

int g_fail = 0;
int g_ran = 0;
const char* g_col = "";

/// 每列应当执行的断言条数（A1..A6）。改了断言集就改这个数——它的作用是：**删一条断言
/// 忘了同步常量 → 当场硬失败**，而不是安静地少测一条（少测一条正是"663 passed 与
/// 680 passed 一样绿"的那个形态）。
constexpr int kAssertionsPerColumn = 6;

void check(bool ok, std::string_view id, std::string_view detail) {
	++g_ran;
	std::printf("  [%s] %-34s %s%s%s\n", ok ? "GREEN" : "RED  ", std::string(id).c_str(),
		g_col, ok ? "" : "  << ", ok ? "" : std::string(detail).c_str());
	if (!ok)
		++g_fail;
}

// A3 用的独立判据：整数位反写有理式（不抄被测实现的浮点累加循环）。
double halton_exact_rational(uint32_t index, uint32_t base) {
	uint64_t num = 0, den = 1;
	for (uint32_t v = index; v > 0u; v /= base) {
		num = num * base + (v % base);
		den *= base;
	}
	return static_cast<double>(num) / static_cast<double>(den);
}

// A1 锚点：base=3 在 float 精度下的位型，i = 1..16（出处见文件头）。
constexpr std::array<uint32_t, 16> kBase3FloatBits = {
	0x3eaaaaab, 0x3f2aaaab, 0x3de38e39, 0x3ee38e39, 0x3f471c72, 0x3e638e39, 0x3f0e38e4,
	0x3f638e39, 0x3d17b426, 0x3ebda130, 0x3f3425ed, 0x3e17b426, 0x3ef684be, 0x3f5097b4,
	0x3e84bda1, 0x3f17b426,
};

/// A1 位型锚点（周期内逐项）。
void a1_bits(const MutDescV1& d) {
	int bad = 0;
	for (uint32_t i = 1; i <= 16u; ++i)
		if (std::bit_cast<uint32_t>(d.halton_f(i, 3u)) != kBase3FloatBits[i - 1])
			++bad;
	char buf[192];
	std::snprintf(buf, sizeof buf, "%d/16 项位型不符（首项 i=3 得 0x%08x 期望 0x%08x）", bad,
		std::bit_cast<uint32_t>(d.halton_f(3u, 3u)), kBase3FloatBits[2]);
	check(bad == 0, "A1_halton_bits_base3_period", buf);
}

/// A2 定义式手算值。
void a2_definition(const MutDescV1& d) {
	const bool ok = d.halton_f(1u, 2u) == 0.5f && d.halton_f(2u, 2u) == 0.25f
		&& d.halton_f(3u, 2u) == 0.75f && d.halton_f(5u, 2u) == 0.625f
		&& std::abs(d.halton_f(4u, 3u) - 4.0 / 9.0) < 1e-6 && d.halton_f(0u, 2u) == 0.0f;
	char buf[192];
	std::snprintf(buf, sizeof buf, "halton(5,2)=%g halton(4,3)=%.8g halton(0,2)=%g",
		d.halton_f(5u, 2u), d.halton_f(4u, 3u), d.halton_f(0u, 2u));
	check(ok, "A2_halton_definition", buf);
}

/// A3 与整数有理式 / 两份精度关系（1024×2 对拍）。
void a3_precision(const MutDescV1& d) {
	double worst_d = 0.0, worst_rel = 0.0;
	int bit2_bad = 0;
	for (uint32_t i = 1; i <= 1024u; ++i) {
		for (const uint32_t base : {2u, 3u}) {
			const double ex = halton_exact_rational(i, base);
			worst_d = std::max(worst_d, std::abs(d.halton_d(i, base) - ex));
			const float f = d.halton_f(i, base);
			if (base == 2u && static_cast<double>(f) != d.halton_d(i, base))
				++bit2_bad;
			worst_rel = std::max(worst_rel, std::abs(static_cast<double>(f) - d.halton_d(i, base)));
		}
	}
	char buf[192];
	std::snprintf(buf, sizeof buf, "double对有理式最大偏差=%.3g base2逐位不等=%d float/double最大差=%.3g",
		worst_d, bit2_bad, worst_rel);
	check(worst_d < 1e-15 && bit2_bad == 0 && worst_rel < std::numeric_limits<float>::epsilon(),
		"A3_precision_relation", buf);
}

/// A4 vendor 公开档位表。
void a4_fsr_table(const MutDescV1& d) {
	const bool tab = d.fsr_phase(960u, 1440u) == 18u && d.fsr_phase(1000u, 1700u) == 23u
		&& d.fsr_phase(640u, 1280u) == 32u && d.fsr_phase(512u, 1536u) == 72u
		&& d.fsr_phase(1280u, 1280u) == 8u;
	char buf[192];
	std::snprintf(buf, sizeof buf, "1.5x=%u 1.7x=%u 2.0x=%u 3.0x=%u 1:1=%u", d.fsr_phase(960u, 1440u),
		d.fsr_phase(1000u, 1700u), d.fsr_phase(640u, 1280u), d.fsr_phase(512u, 1536u),
		d.fsr_phase(1280u, 1280u));
	check(tab, "A4_fsr_vendor_table", buf);
}

/// A5 除零护栏（反向用例）。
void a5_zero_guard(const MutDescV1& d) {
	const uint32_t fb = d.fsr_phase(0u, 1280u);
	char buf[192];
	std::snprintf(buf, sizeof buf, "render_w=0 返回 %u（期望回落 16）", fb);
	check(fb == 16u, "A5_fsr_zero_guard", buf);
}

/// A6 跳切判据：连续 / 跳切 / 阈值两侧。
void a6_camera_jumps(const MutDescV1& d) {
	const float pos[3] = {1.0f, 2.0f, 3.0f};
	const float fwd[3] = {0.0f, 0.0f, -1.0f};
	const float far[3] = {41.0f, 2.0f, 3.0f};      // +40 = 1.0·radius
	const float near02[3] = {9.0f, 2.0f, 3.0f};    // +8  = 0.2·radius
	const float near03[3] = {13.0f, 2.0f, 3.0f};   // +12 = 0.3·radius
	const float side[3] = {1.0f, 2.0f, 4.0f};      // 新朝向 +z（与 -z 夹 180°）
	const float tilt[3] = {0.08f, 0.0f, -1.0f};    // ≈4.6°
	const float r = 40.0f;
	const int j_small_move = d.jumps(pos, pos, fwd, tilt, r);
	const int j_big_move = d.jumps(pos, far, fwd, fwd, r);
	const int j_02 = d.jumps(pos, near02, fwd, fwd, r);
	const int j_03 = d.jumps(pos, near03, fwd, fwd, r);
	const int j_turn = d.jumps(pos, pos, fwd, side, r);
	const int j_neg_radius = d.jumps(pos, pos, fwd, fwd, -1.0f);
	const int j_guard_off = d.jumps(pos, far, fwd, fwd, 0.0f);  // radius≤0 ⇒ 位移判据不适用
	const float z[3] = {0.0f, 0.0f, 0.0f};
	const int j_degenerate = d.jumps(pos, pos, fwd, z, r);
	char buf[256];
	std::snprintf(buf, sizeof buf, "tilt=%d 1.0r=%d 0.2r=%d 0.3r=%d 180deg=%d r=0时位移=%d radius<0=%d 零朝向=%d",
		j_small_move, j_big_move, j_02, j_03, j_turn, j_guard_off, j_neg_radius, j_degenerate);
	const bool ok = j_small_move == 0 && j_big_move == 1 && j_02 == 0 && j_03 == 1
		&& j_turn == 1 && j_guard_off == 0 && j_neg_radius == 0 && j_degenerate == 1;
	check(ok, "A6_camera_jumps", buf);
}

/// 取回描述符后先核对函数指针非空；返回第一个空槽的名字（nullptr = 全都在）。
const char* first_null_slot(const MutDescV1& d) {
	if (d.halton_f == nullptr)
		return "halton_f";
	if (d.halton_d == nullptr)
		return "halton_d";
	if (d.fsr_phase == nullptr)
		return "fsr_phase";
	if (d.jumps == nullptr)
		return "jumps";
	if (d.sig == nullptr)
		return "sig";
	return nullptr;
}

/// 一列 = 六条断言。返回**执行条数 ≠ 应有条数**时的错误码（0 = 正常）。
int run_suite(const MutDescV1& d) {
	std::printf("== 断言集（被测列 = %s）==\n", d.tag);
	g_ran = 0;
	a1_bits(d);
	a2_definition(d);
	a3_precision(d);
	a4_fsr_table(d);
	a5_zero_guard(d);
	a6_camera_jumps(d);
	if (g_ran != kAssertionsPerColumn) {
		std::printf("硬失败：列 %s 实际执行 %d 条断言，期望 %d 条 ⟹ 断言集被改窄/未执行"
			"（少测 = 假绿，不作红/绿读数）\n", d.tag, g_ran, kAssertionsPerColumn);
		return 201;
	}
	return 0;
}

}  // namespace

int main(int argc, char** argv) {
	if (argc < 2) {
		std::printf("用法: %s <插件.so> [期望构建签名]\n", argv[0]);
		return 202;
	}
	const std::string path = argv[1];
	const std::string want_sig = argc > 2 ? argv[2] : std::string{};
	try {
		boost::dll::shared_library lib(path,
			boost::dll::load_mode::rtld_now | boost::dll::load_mode::rtld_local);
		// 注意取的是**函数类型** `const MutDescV1*(void)`，不是函数指针类型：
		// boost::dll::get<T>() 对指针类型会按「数据符号」解读地址（把函数体首字节当指针
		// 调用 → 立刻段错误）。这与 script_spike 里 lib.get<int()>("...") 的写法一致。
		auto get_direct = lib.get<const MutDescV1*(void)>("mut_desc_direct");
		auto get_mirror = lib.get<const MutDescV1*(void)>("mut_desc_mirror");
		const MutDescV1& direct = *get_direct();
		const MutDescV1& mirror = *get_mirror();
		if (direct.abi_version != MUT_ABI_VERSION || mirror.abi_version != MUT_ABI_VERSION) {
			std::printf("ABI 版本不符: direct=%u mirror=%u 期望 %u\n", direct.abi_version,
				mirror.abi_version, MUT_ABI_VERSION);
			return 203;
		}
		if (const char* slot = first_null_slot(direct); slot != nullptr) {
			std::printf("硬失败：direct 描述符的函数指针 %s 为空 ⟹ 插件没接上被测实现\n", slot);
			return 206;
		}
		if (const char* slot = first_null_slot(mirror); slot != nullptr) {
			std::printf("硬失败：mirror 描述符的函数指针 %s 为空 ⟹ 插件没接上被测实现\n", slot);
			return 206;
		}
		const std::string got_sig = direct.sig();
		if (got_sig != mirror.sig()) {
			std::printf("direct/mirror 构建签名不一致：%s vs %s\n", got_sig.c_str(), mirror.sig());
			return 204;
		}
		if (want_sig.empty()) {
			std::printf("⚠ 未传期望签名 ⟹ 本次**没有**「跑了旧 .so」的保护（mutate.py 会传）\n");
		} else if (got_sig != want_sig) {
			std::printf("硬失败：插件构建签名 %s != 期望 %s ⟹ 加载的是**旧 .so**（源码改过没重编）\n",
				got_sig.c_str(), want_sig.c_str());
			return 200;
		}
		std::printf("插件 %s  sig=%s\n", path.c_str(), got_sig.c_str());
		g_col = "[direct]";
		if (const int hard = run_suite(direct); hard != 0)
			return hard;
		const int direct_fail = g_fail;
		g_fail = 0;
		g_col = "[mirror ]";
		if (const int hard = run_suite(mirror); hard != 0)
			return hard;
		const int mirror_fail = g_fail;
		std::printf("红条数：direct=%d mirror=%d\n", direct_fail, mirror_fail);
		return direct_fail + mirror_fail;
	} catch (const std::exception& e) {
		std::printf("加载失败: %s\n", e.what());
		return 205;
	}
}
