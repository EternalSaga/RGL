module;
// Vulkan C API（dev-only 探针；不链 vendor、不进交付路径）。
#include <vulkan/vulkan.h>

// fsr_own_contract —— 阶段 3 自家输入契约探针（dev-only，不进交付路径；直接吃 GPU）。
//
// 用法：fsr_own_contract [--shader-dir DIR] [--device auto|IDX|SUBSTR] [--out DIR]
//                       [--anchor none|mv-expect-upscale|mv-expect-flip|mv-input-negate|
//                                 jitter-expect-flip|jitter-expect-upscale|
//                                 depth-target-swap|depthfmt-expect-flip|vvl]
//
// 判据（4 条契约，逐条打印 PASS/FAIL，任一不符 rc=1；Vulkan 致命错误 rc=2）：
//   1. 速度场 stored = input × motionVectorScale / renderSize（scale 分子/分母 renderSize/符号）
//   2. jitter 内容位移符号/分母/previous 语义（自家消费路径；无 jitter cancellation，见
//      docs/FSR输入契约.md §3 与 jitter.cppm 头注）
//   3. 深度「最近」方向（R32_FLOAT 颜色分层靶；分界线下方第一行被近值拉成 0.2）
//   4. 真实 D32_SFLOAT 深度格式可喂 + 同分层靶同期望
// 另加 VVL 干净判据：白名单为空，`VVL messages: 0 total, 0 unexpected`。
//
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
// 契约口径来自 docs/FSR输入契约.md 与 vendor `third_party/fsr/smoke/fsr_smoke.cpp` 对照；
// 实现只用自家 SPIR-V 与自家 `upscale_params/tables/types` 单源（不调用 vendor API）。

export module fsr_own_contract;

import kdxstd;
import fsr_own_contract_vk;
import fsr_own_contract_res;
import fsr_own_contract_probes;
import fsr_own_contract_jitter;

namespace Knodax {

struct Args {
	std::string shaderDir = "build/kdx/generated_shaders";
	std::string device = "auto";
	std::string outDir;
	std::string anchor = "none";
};

Args parseArgs(int argc, char** argv)
{
	Args a;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		const auto next = [&](const std::string& flag) -> std::string {
			if (i + 1 >= argc)
				throw std::runtime_error("缺参数值: " + flag);
			return argv[++i];
		};
		if (arg == "--shader-dir")
			a.shaderDir = next(arg);
		else if (arg == "--device")
			a.device = next(arg);
		else if (arg == "--out")
			a.outDir = next(arg);
		else if (arg == "--anchor")
			a.anchor = next(arg);
		else if (arg == "--help" || arg == "-h")
			throw std::runtime_error("__help__");
		else
			throw std::runtime_error("未知参数: " + arg);
	}
	return a;
}

ProbeAnchor parseAnchor(const std::string& s)
{
	if (s == "none" || s.empty()) return ProbeAnchor::none;
	if (s == "vvl") return ProbeAnchor::none;  // 探针照常跑；main 里注入 VVL 异常
	if (s == "mv-expect-upscale") return ProbeAnchor::mvExpectUpscale;
	if (s == "mv-expect-flip") return ProbeAnchor::mvExpectFlip;
	if (s == "mv-input-negate") return ProbeAnchor::mvInputNegate;
	if (s == "jitter-expect-flip") return ProbeAnchor::jitterExpectFlip;
	if (s == "jitter-expect-upscale") return ProbeAnchor::jitterExpectUpscale;
	if (s == "depth-target-swap") return ProbeAnchor::depthTargetSwap;
	if (s == "depthfmt-expect-flip") return ProbeAnchor::depthfmtExpectFlip;
	throw std::runtime_error("未知 --anchor: " + s);
}

int runMain(int argc, char** argv)
{
	const Args args = parseArgs(argc, argv);
	const ProbeAnchor anchor = parseAnchor(args.anchor);
	resetVvl();

	VkCtx c{};
	createDeviceContext(c, args.device, "fsr_own_contract");
	const std::string devName = physicalDeviceName(c);
	const bool validation = c.validation;
	std::cout << "[own-contract] device=" << devName << " validation="
			  << (validation ? "ON" : "OFF") << " shaderDir=" << args.shaderDir << "\n";

	std::vector<std::string> lines;
	std::vector<std::string> errors;
	lines.push_back("device: " + devName);
	lines.push_back(std::string("validation layer: ") + (validation ? "ON" : "OFF"));
	if (!validation) {
		errors.push_back("validation layer 不可用：VVL 判据无法成立");
	}
	const auto absorb = [&](const ProbeOutcome& r) {
		for (const auto& l : r.lines)
			lines.push_back(l);
		for (const auto& e : r.errors)
			errors.push_back(e);
	};
	absorb(runMotionProbe(c, args.shaderDir, anchor));
	absorb(runJitterProbe(c, args.shaderDir, anchor));
	absorb(runDepthProbe(c, args.shaderDir, false, anchor));
	absorb(runDepthProbe(c, args.shaderDir, true, anchor));
	if (args.anchor == "vvl")
		injectValidationError(c);

	destroyDeviceContext(c);
	const int vvlTotalCount = vvlTotal();
	const int vvlUnexpectedCount = vvlUnexpected();
	lines.push_back("VVL messages: " + std::to_string(vvlTotalCount) + " total, "
		+ std::to_string(vvlUnexpectedCount) + " unexpected");
	lines.push_back("known entries: 0（自家路径白名单为空）");
	if (vvlUnexpectedCount != 0)
		errors.push_back("VVL 白名单外报错 " + std::to_string(vvlUnexpectedCount) + " 条");

	for (const auto& l : lines)
		std::cout << "[own-contract] " << l << "\n";
	for (const auto& e : errors)
		std::cerr << "[own-contract] ERROR: " << e << "\n";

	if (!args.outDir.empty()) {
		std::error_code ec;
		std::filesystem::create_directories(std::filesystem::path(args.outDir), ec);
		std::ofstream f(std::filesystem::path(args.outDir) / "result.log");
		for (const auto& l : lines)
			f << l << "\n";
		for (const auto& e : errors)
			f << "ERROR: " << e << "\n";
		f << ((errors.empty()) ? "PASS\n" : "FAIL\n");
	}

	if (!errors.empty()) {
		std::cerr << "[own-contract] FAIL: " << errors.size() << " 条判据不符\n";
		return 1;
	}
	std::cout << "[own-contract] PASS\n";
	return 0;
}

}  // namespace Knodax

int main(int argc, char** argv)
{
	try {
		return Knodax::runMain(argc, argv);
	} catch (const std::exception& e) {
		const std::string msg = e.what();
		if (msg == "__help__") {
			std::cout << "fsr_own_contract [--shader-dir DIR] [--device auto|IDX|SUBSTR] "
						 "[--out DIR] [--anchor NAME]\n";
			return 0;
		}
		std::cerr << "[own-contract] ERROR: " << msg << "\n";
		return 2;
	}
}
