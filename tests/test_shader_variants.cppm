module;
#include <doctest/doctest.h>
#include <cstdint>
#include <string>
#include <vector>

/**
 * test_shader_variants —— shader 变体的**产物面**判据（编译期泛型特化 vs `#if`）
 *
 * 被测 = 两个已换成泛型特化的变体族（`kdx/shaders/meshlet.mesh.slang` 的
 * `IMeshletVariant`、`kdx/shaders/transparent.frag.slang` 的 `ITransparentShading`），
 * 判据落在 `just build` 的产物上（`KDX_ENGINE_SHADER_DIR`），**不碰设备** ⟹ `just test` 里跑。
 *
 * ## 为什么要有这一组（源码改了、产物没换形态，是本刀唯一的失效形态）
 *
 * 换成泛型之后，"原版逐位不变"的保证从「门关预处理后 token 流一字不差」变成「交付态特化的
 * 实现体全是恒等函数」。这两件事**在源码层看不出区别**：`TransparentUnlit::shade` 里多抄一段
 * 光照代码，源码照样编过、类型照样对、`just build` 照样绿，而 unlit 的编译单元里就多了 4 个
 * 偏导算子所在的整段（skill `kdx-shader-style` §3 要防的那件事）。
 *
 * 所以这里用当年那条判据的机器形态：**产物体差**。unlit 臂 483 words vs 交付臂 13507 words
 * （2026-11-22 实测，28×）——"光照段没进去"是量出来的，不是注释里声称的。
 *
 * ## 第二条：`if (编译期布尔)` 不许进产物
 *
 * Slang **不折叠**这种 if（2026-11-22 实测：照样发 `OpBranchConditional %false`，并把被赋值
 * 的局部升成函数级变量）。变体的差异因此只能住在各变体的实现体里；一旦有人"图省事"写成
 * `if (V.someFlag) ...`，交付产物里就会多一条恒假分支 —— 用 `OpConstantFalse` 的出现与否钉住。
 *
 * ## 🔴 变异红线声明（哪个变异让我红，2026-11-22 实测）
 *  · unlit 目标改特化 `TransparentLit`（= unlit 不再是 stub）→ ① 的比值用例红（483→13507，
 *    比值 1 不满足 "> 5"）。
 *  · 把 `TransparentUnlit::shade` 改成先走运行时 `if` 再返回 → ① 的绝对上限用例红
 *    （words 从 483 涨到 1.3 万级）。
 *  · 交付态实现体里塞一个 `if (编译期常量)`（例：`MeshletDelivery::clipPosition` 里加
 *    `if (1 > 2)`）→ ② 红（产物里出现 `OpConstantFalse`）。
 *  · 删掉某个 `kdx_shader_specialize` 产物 → REQUIRE 红（文件不在 = FAIL 不 SKIP）。
 */

export module test_shader_variants;

import kdxstd;
import file_io;

namespace {

/** 读一枚 SPV 产物（整读成 word 流）。空 = 文件不在/读不出，调用处必须 FAIL。 */
std::vector<uint32_t> readSpvWords(const std::string& path) {
	std::error_code ec;
	const auto bytes = std::filesystem::file_size(path, ec);
	if (ec || bytes % sizeof(uint32_t) != 0)
		return {};
	std::vector<uint32_t> words(bytes / sizeof(uint32_t));
	Knodax::file_io::Reader in{path};
	if (!in.readExact(std::as_writable_bytes(std::span{words})))
		return {};
	return words;
}

/// 产物里是否出现某 opcode 的指令（坏字流 = 返回 true：宁可红，也不把"读崩了"读成"没出现"）。
bool containsOpcode(const std::vector<uint32_t>& spv, uint16_t opcode) {
	if (spv.size() < 5 || spv[0] != 0x07230203u)
		return true;
	std::size_t i = 5;  // 头 = magic / version / generator / bound / schema
	while (i < spv.size()) {
		const auto wc = static_cast<std::size_t>(spv[i] >> 16);
		if (wc == 0 || i + wc > spv.size())
			return true;
		if (static_cast<uint16_t>(spv[i] & 0xFFFFu) == opcode)
			return true;
		i += wc;
	}
	return false;
}

/// SPIR-V `OpConstantFalse` 的 opcode（SPIR-V 1.6 核心表：42）。
constexpr uint16_t kOpConstantFalse = 42;

}  // namespace

TEST_CASE("shader 变体 · unlit 臂必须是 stub（体差判据，不是注释声称）") {
	const std::string dir = KDX_ENGINE_SHADER_DIR;
	const auto lit = readSpvWords(dir + "/transparent.frag.spv");
	const auto unlit = readSpvWords(dir + "/transparent_unlit.frag.spv");
	// 缺产物 = FAIL 不 SKIP：「跳过」会被读成「产物对过账」。
	REQUIRE_MESSAGE(!lit.empty(), "缺产物 transparent.frag.spv（先 just build）");
	REQUIRE_MESSAGE(!unlit.empty(), "缺产物 transparent_unlit.frag.spv（先 just build）");

	// ① 比值：光照段（含 4 个偏导算子）不许进 unlit 的编译单元。实测 483 vs 13507 = 28×，
	//    留 5× 余量：只要 unlit 臂被并回运行时分支，这条立刻红。
	CHECK_MESSAGE(unlit.size() * 5 < lit.size(),
	              "unlit 臂 = " << unlit.size() << " words，交付臂 = " << lit.size()
	                            << " words —— 光照段跑进 unlit 的编译单元了"
	                               "（早退必须在偏导算子之前，见 transparent.frag 的接口注释）");

	// ② 绝对上限：交付臂换一代 slang 会小幅漂，但 unlit 的 stub 形态是量级差。
	CHECK_MESSAGE(unlit.size() < 800,
	              "unlit 臂 = " << unlit.size() << " words（实测基线 483，上限 800）——"
	                               "变体的差异必须住在实现体里，不能是运行时分支");
}

TEST_CASE("shader 变体 · 交付态特化不许留下 `if (编译期布尔)` 的假分支") {
	const std::string dir = KDX_ENGINE_SHADER_DIR;
	// meshlet 的两枚臂：交付态与 tint 档都由「实现体恒等/写常数」表达，产物里不该有恒假常量。
	for (const char* name : {"/meshlet.mesh.spv", "/meshlet.mesh_MESHLET_TINT.spv"}) {
		const auto spv = readSpvWords(dir + name);
		REQUIRE_MESSAGE(!spv.empty(), "缺产物 " << name << "（先 just build）");
		CHECK_MESSAGE(!containsOpcode(spv, kOpConstantFalse),
		              name << " 的产物里出现了 OpConstantFalse —— "
		                      "变体差异被写成了 `if (编译期布尔)`，而 Slang **不折叠**它"
		                      "（2026-11-22 实测）。差异要住进各变体的实现体");
	}
}