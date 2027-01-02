module;
#include <chrono>
#include <cstdio>
#include <cstdlib>

// train.cppm —— 阶段 4 切片 4 dev-only **离线序列训练循环 + 首次自动调参闭环**
// （`fsr_own_oracle --train`）。
//
// ## 它回答的问题
//
// 在不接生产渲染图 / 不接 host 主循环 / 不改交付 `runtime.lua` 的前提下，用真 GPU 在
// `gt-dynamic-seq-v1` 序列上看「按窗口 TBPTT 反传 → 窗口末 host 优化器一步 → 6 语义
// 参数更新 → 候选 Lua 表」这条闭环能不能真跑、能不能降 train loss、留出验证是否隔离、
// 两跑/续跑是否确定。
//
// ## 缝 = 职责边界
//
//   · 执行器（前向 8 pass / loss / 反向链 / K 槽状态缓存）住 `fsr_own_oracle_tbptt`
//     的 `TbpttSession`（本模块只调 `runTbpttSessionWindow`，不复制 Vulkan 锅炉/绑定）；
//   · 数据划分/窗口抽样/留出隔离/优化器编排/日志/checkpoint/候选文本落盘住本模块；
//   · 优化器更新公式/域 clamp/Adam 状态/候选文本**唯一实现** = kdxbase `upscale_optimizer`
//     （本模块不写第二份更新式；只做 6 维梯度聚合/裁剪与窗口末一步调用）。
//
// ## 窗口/数据口径
//
//   · 数据根 `--data-root` 下放各序列目录（`manifest.json` + 帧），划分列表
//     `--split <gt-split-v1>` 由 `training_split::loadTrainingSplitList` 严格解析（重叠/
//     重复/未知键拒）；训练只读 train 序列，验证只读 validation 序列；
//     split 项指向缺失/非法序列或数据根存在未登记序列目录 = fail-fast；
//   · 窗口参数：K=`--window`（默认 2；支持 K=1 dev 对照、K=4）、burn-in B=`--burnin`
//     （默认 0；>0 只推前向不计 loss/反向）、步长 `--stride`（默认 K）、起点
//     `--start-frame`（每序列段基址，默认 0）。序列内合法窗口基址 s 满足
//     `s + B + K <= frameCount`（越界不产生窗口；序列/整体无窗口 = fail-fast）；
//     窗口独立片段：段首 reset，跨窗不携带前向 history（与切片 3b 候选 1 口径一致；
//     需要更早历史时用 B≥1 burn-in）；
//   · 窗口 loss = Σ_{t∈窗口} L_t（`loss="l2_temporal"`：空间 L2 + 时域 L1 warp，
//     λ_T=`--temporal-weight` 默认 0.05）；**无时域项不允许正式训练**：`--loss l2` 或
//     λ_T=0 直接拒绝，只有显式 `--allow-nonformal-loss`（dev diagnostic）才放行且结果
//     JSON `formal=false`；
//   · 训练调度：固定顺序 = train 列表序 → 序列内窗口升序；`--steps`（>0）为总优化器
//     步数目标（跨续跑累计，优先于 `--epochs`，上限 100000），`--steps 0` 用
//     `--epochs`（默认 1）遍；窗口末一步复用 `upscaleOptimizerStep`（SGD/Adam）并回写
//     参数组供下一窗口前向使用；
//   · 梯度：窗口内 dParams 按帧升序累加（执行器内）；6 语义梯度 L2 范数可配裁剪
//     `--grad-clip`（0=关），日志记录裁剪前/后范数与缩放因子；`--min-grad-norm` >0 时
//     裁剪后范数低于阈值提前停（`stopped_reason="grad_norm"`）；
//   · 验证/训练全量评估：固定窗口列表、固定顺序、`computeGradients=false`（只前向 + loss，
//     不更新任何参数/优化器状态、不用于 early-stop 选择）；每 epoch 末与结束后报读数；
//   · checkpoint（`--checkpoint-out`/`--checkpoint-in`）：行式纯文本
//     `knodax-training-checkpoint v1`：optimizer / learning_rate / step_count /
//     adam_beta1_pow / adam_beta2_pow / adam_m(6) / adam_v(6) / config 字段 / 6 个语义参数；
//     数值用 `%.17g` 最短往返，续跑从 `step_count` 推出窗口游标（`epoch=step/W`,
//     `W`=train 窗口数），`--steps` 为总目标 ⟹ 单跑与分段续跑 final 参数/候选/checkpoint
//     逐字节一致；config 不匹配（window/burnin/stride/start/loss/λ/optimizer/lr）fail-fast；
//   · 候选 Lua 表：唯一实现 `upscaleTrainingCandidateText`，经 `file_io::writeTextAtomic`
//     写 `--candidate-out`（拒绝文件名 runtime.lua；不落 git / 不自动回灌）；
//   · dev-only 序列导出 `--eval-dump <dir>`：对每个 validation 序列做**连续前向**（帧 0
//     reset、后续帧携带 history；不是每窗 reset 的窗口片段），逐帧写
//     `<dir>/<seqKey>/frame_%04u.bin`（KDXRAW01 rgba16_sfloat 输出分辨率 = `imgqa
//     seq-metrics --pred` 口径；单源 `runTbpttSessionSequenceDump`）。用最终（`--eval-only`
//     时 = 载入的 `--checkpoint-in`/`--init-param`）参数；不跑 loss/反向、不写参数/候选/
//     checkpoint（除既有出口）；帧 SHA 进结果 JSON + `run_sha`（两跑确定性覆盖导出）；
//     拒绝路径文件名 runtime.lua；
//   · 耗时/显存：会话 GPU 资源只分配一次，窗口循环复用；结果报告总耗时与实测分配总和
//     （`tbpttSessionMemoryJson`，不含驱动内部开销/每帧临时 descriptor 池）。
//
// This file is part of the Knodax upscaler contract (dev-only training fixture; 不进入交付库).

export module fsr_own_oracle_train;

import kdxstd;
import file_io;
import vkerror;
import upscale_types;  // 含 export import 的 upscale_optimizer_contract（TrainingOptimizerKind）
import upscale_trainable_params;
import upscale_param_registry;
import upscale_optimizer;
import training_dataset;
import training_split;
import fsr_own_oracle_common;
import fsr_own_oracle_tbptt;

namespace Knodax {
namespace {

constexpr uint64_t kMaxTrainSteps = 100000u;

[[noreturn]] void fail(std::string msg)
{
	throw std::runtime_error("fsr_own_train: " + std::move(msg));
}

std::string parseValue(int argc, char** argv, int& i, const std::string& flag)
{
	if (i + 1 >= argc)
		fail("缺参数值: " + flag);
	return argv[++i];
}

std::string fmtDouble(double v)
{
	char buf[64];
	std::snprintf(buf, sizeof(buf), "%.17g", v);
	return std::string(buf);
}

std::string fmtFloat(float v)
{
	return fmtDouble(static_cast<double>(v));
}

std::string jf(float v)
{
	return fmtFloat(v);
}

std::string jd(double v)
{
	return fmtDouble(v);
}

[[nodiscard]] bool parseFiniteDouble(std::string_view text, double& out)
{
	const std::string s{text};
	if (s.empty())
		return false;
	char* end = nullptr;
	const double v = std::strtod(s.c_str(), &end);
	if (end == nullptr || *end != '\0' || !std::isfinite(v))
		return false;
	out = v;
	return true;
}

[[nodiscard]] bool parseFiniteFloat(std::string_view text, float& out)
{
	double v = 0.0;
	if (!parseFiniteDouble(text, v))
		return false;
	out = static_cast<float>(v);
	return std::isfinite(out);
}

[[nodiscard]] bool parseU32(std::string_view text, uint32_t& out)
{
	const std::string s{text};
	if (s.empty() || s[0] == '-')
		return false;
	char* end = nullptr;
	const unsigned long long v = std::strtoull(s.c_str(), &end, 10);
	if (end == nullptr || *end != '\0' || v > 0xFFFFFFFFull)
		return false;
	out = static_cast<uint32_t>(v);
	return true;
}

[[nodiscard]] std::vector<std::string> splitWs(std::string_view line)
{
	std::vector<std::string> out;
	size_t i = 0;
	while (i < line.size()) {
		while (i < line.size() && (line[i] == ' ' || line[i] == '\t'))
			++i;
		const size_t start = i;
		while (i < line.size() && line[i] != ' ' && line[i] != '\t')
			++i;
		if (i > start)
			out.emplace_back(line.substr(start, i - start));
	}
	return out;
}

struct TrainArgs {
	std::string dataRoot;
	std::string splitPath;
	std::string outJson = "build/training_sequence/result.json";
	std::string candidateOut;
	std::string checkpointOut;
	std::string checkpointIn;
	std::string evalDump;
	std::string shaderDir = "build/kdx/generated_shaders";
	std::string seedSpv = "build/tbptt_shaders/tbptt_seed_add.comp.spv";
	std::string optimizer = "sgd";
	std::string loss = "l2_temporal";
	std::string ablate = "none";
	uint32_t device = 0;
	uint32_t window = 2;
	uint32_t burnin = 0;
	uint32_t stride = 0;
	uint32_t startFrame = 0;
	uint32_t epochs = 1;
	uint64_t steps = 0;
	float lr = 0.0f;
	float temporalWeight = 0.05f;
	bool temporalWeightSet = false;
	float gradClip = 0.0f;
	float minGradNorm = 0.0f;
	bool allowNonformal = false;
	bool verifyReplay = false;
	bool diagnostics = false;
	bool evalOnly = false;
	std::vector<std::pair<std::string, float>> initParams;
};

TrainArgs parseArgs(int argc, char** argv)
{
	TrainArgs a;
	auto needU32 = [&](const std::string& v, const std::string& flag) -> uint32_t {
		uint32_t out = 0;
		if (!parseU32(v, out))
			fail(flag + " 需非负整数: " + v);
		return out;
	};
	auto needFloat = [&](const std::string& v, const std::string& flag) -> float {
		float out = 0.0f;
		if (!parseFiniteFloat(v, out))
			fail(flag + " 需有限数: " + v);
		return out;
	};
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		if (arg == "--train")
			continue;
		else if (arg == "--data-root")
			a.dataRoot = parseValue(argc, argv, i, arg);
		else if (arg == "--split")
			a.splitPath = parseValue(argc, argv, i, arg);
		else if (arg == "--out")
			a.outJson = parseValue(argc, argv, i, arg);
		else if (arg == "--candidate-out")
			a.candidateOut = parseValue(argc, argv, i, arg);
		else if (arg == "--checkpoint-out")
			a.checkpointOut = parseValue(argc, argv, i, arg);
		else if (arg == "--checkpoint-in")
			a.checkpointIn = parseValue(argc, argv, i, arg);
		else if (arg == "--eval-dump")
			a.evalDump = parseValue(argc, argv, i, arg);
		else if (arg == "--shader-dir")
			a.shaderDir = parseValue(argc, argv, i, arg);
		else if (arg == "--seed-spv")
			a.seedSpv = parseValue(argc, argv, i, arg);
		else if (arg == "--optimizer")
			a.optimizer = parseValue(argc, argv, i, arg);
		else if (arg == "--loss")
			a.loss = parseValue(argc, argv, i, arg);
		else if (arg == "--ablate")
			a.ablate = parseValue(argc, argv, i, arg);
		else if (arg == "--device")
			a.device = needU32(parseValue(argc, argv, i, arg), arg);
		else if (arg == "--window")
			a.window = needU32(parseValue(argc, argv, i, arg), arg);
		else if (arg == "--burnin")
			a.burnin = needU32(parseValue(argc, argv, i, arg), arg);
		else if (arg == "--stride")
			a.stride = needU32(parseValue(argc, argv, i, arg), arg);
		else if (arg == "--start-frame")
			a.startFrame = needU32(parseValue(argc, argv, i, arg), arg);
		else if (arg == "--epochs")
			a.epochs = needU32(parseValue(argc, argv, i, arg), arg);
		else if (arg == "--steps")
			a.steps = needU32(parseValue(argc, argv, i, arg), arg);
		else if (arg == "--lr")
			a.lr = needFloat(parseValue(argc, argv, i, arg), arg);
		else if (arg == "--temporal-weight") {
			a.temporalWeight = needFloat(parseValue(argc, argv, i, arg), arg);
			a.temporalWeightSet = true;
		} else if (arg == "--grad-clip")
			a.gradClip = needFloat(parseValue(argc, argv, i, arg), arg);
		else if (arg == "--min-grad-norm")
			a.minGradNorm = needFloat(parseValue(argc, argv, i, arg), arg);
		else if (arg == "--allow-nonformal-loss")
			a.allowNonformal = true;
		else if (arg == "--verify-replay")
			a.verifyReplay = true;
		else if (arg == "--diagnostics")
			a.diagnostics = true;
		else if (arg == "--eval-only")
			a.evalOnly = true;
		else if (arg == "--init-param") {
			const std::string kv = parseValue(argc, argv, i, arg);
			const size_t eq = kv.find('=');
			if (eq == std::string::npos || eq == 0 || eq + 1 >= kv.size())
				fail("--init-param 需 key=value: " + kv);
			float v = 0.0f;
			if (!parseFiniteFloat(kv.substr(eq + 1), v))
				fail("--init-param 值非有限: " + kv);
			a.initParams.emplace_back(kv.substr(0, eq), v);
		} else {
			fail("未知参数: " + arg);
		}
	}
	if (a.dataRoot.empty())
		fail("缺 --data-root");
	if (a.splitPath.empty())
		fail("缺 --split");
	if (a.candidateOut.empty())
		fail("缺 --candidate-out");
	if (a.window < 1u || a.window > 16u)
		fail("--window 必须 ∈ [1, 16]");
	if (a.burnin > 16u)
		fail("--burnin 必须 ∈ [0, 16]");
	if (a.stride == 0u)
		a.stride = a.window;
	if (a.epochs < 1u || a.epochs > 1000u)
		fail("--epochs 必须 ∈ [1, 1000]");
	if (a.steps > kMaxTrainSteps)
		fail("--steps 上限 " + std::to_string(kMaxTrainSteps));
	if (a.evalOnly && a.steps != 0u)
		fail("--eval-only 不接受非零 --steps");
	if (a.optimizer != "sgd" && a.optimizer != "adam")
		fail("--optimizer 只接受 sgd|adam: " + a.optimizer);
	if (!(a.lr > 0.0f) || !std::isfinite(a.lr) || a.lr > 1.0e6f)
		fail("--lr 必须有限且 ∈ (0, 1e6]");
	if (!(a.gradClip >= 0.0f) || a.gradClip > 1.0e6f)
		fail("--grad-clip 必须 ∈ [0, 1e6]");
	if (!(a.minGradNorm >= 0.0f) || a.minGradNorm > 1.0e6f)
		fail("--min-grad-norm 必须 ∈ [0, 1e6]");
	if (a.loss != "l2_temporal" && a.loss != "l2")
		fail("--loss 只接受 l2_temporal|l2: " + a.loss);
	if (!std::isfinite(a.temporalWeight) || a.temporalWeight < 0.0f
		|| a.temporalWeight > 1.0e6f)
		fail("--temporal-weight 必须有限且 ∈ [0, 1e6]");
	if (!tbpttAblateKnown(a.ablate))
		fail("未知 --ablate: " + a.ablate);
	const std::filesystem::path candPath{a.candidateOut};
	if (candPath.filename() == "runtime.lua")
		fail("--candidate-out 不得写 runtime.lua（禁止改交付配置/默认）");
	if (!a.evalDump.empty()
		&& std::filesystem::path{a.evalDump}.filename() == "runtime.lua")
		fail("--eval-dump 不得写 runtime.lua（禁止改交付配置/默认）");
	if (!a.checkpointIn.empty() && !a.initParams.empty())
		fail("--checkpoint-in 与 --init-param 不能同时指定");
	return a;
}

/** 正式 loss 红线：无时域项只有显式 dev diagnostic 才放行且标记 formal=false。 */
struct LossDecision {
	bool formal = true;
	float effectiveLambda = 0.05f;
	std::string reason;
};

LossDecision decideLoss(const TrainArgs& args)
{
	LossDecision d;
	if (args.loss == "l2") {
		if (args.temporalWeightSet && args.temporalWeight != 0.0f)
			fail("--loss l2 与 --temporal-weight 非零矛盾");
		if (!args.allowNonformal)
			fail("正式训练禁止 loss=l2（无时域项）；仅 --allow-nonformal-loss dev diagnostic 可跑");
		d.formal = false;
		d.effectiveLambda = 0.0f;
		d.reason = "loss=l2 (explicit dev diagnostic; not formal result)";
	} else if (args.temporalWeight == 0.0f) {
		if (!args.allowNonformal)
			fail("正式训练禁止 temporalWeight=0（无时域项）；仅 --allow-nonformal-loss dev diagnostic 可跑");
		d.formal = false;
		d.effectiveLambda = 0.0f;
		d.reason = "temporalWeight=0 (explicit dev diagnostic; not formal result)";
	} else {
		d.effectiveLambda = args.temporalWeight;
	}
	return d;
}

UpscaleTunables tunablesFromInitParams(const TrainArgs& args)
{
	UpscaleTunables tunables{};
	UpscaleOptimizerParamValues values = upscaleSemanticTunableArray(tunables);
	for (const auto& [key, value] : args.initParams) {
		const UpscaleParamSpec* spec = findUpscaleParam(key);
		if (spec == nullptr || !spec->firstPhaseTrainable)
			fail("--init-param 参数不在首期 6 语义参数: " + key);
		if (!upscaleParamInDomain(*spec, static_cast<double>(value)))
			fail("--init-param 值越出注册表域: " + key + "=" + fmtFloat(value));
		bool found = false;
		for (uint32_t i = 0; i < kUpscaleOptimizerParamCount; ++i) {
			if (kUpscaleOptimizerParamNames[i] == key) {
				values[i] = value;
				found = true;
				break;
			}
		}
		if (!found)
			fail("--init-param 键未在优化器固定序: " + key);
	}
	upscaleApplySemanticTunables(tunables, values);
	return tunables;
}

struct SeqInfo {
	std::string key;
	std::filesystem::path dir;
	uint32_t frameCount = 0;
};

struct WindowRef {
	uint32_t seqIdx = 0;
	uint32_t baseFrame = 0;
};

SeqInfo loadSeqInfo(const std::filesystem::path& dataRoot, const std::string& key)
{
	SeqInfo info;
	info.key = key;
	info.dir = dataRoot / key;
	std::error_code ec;
	if (!std::filesystem::is_directory(info.dir, ec))
		fail("split 项未知/不存在目录: '" + key + "'（" + info.dir.string() + "）");
	if (!file_io::readable(info.dir / "manifest.json"))
		fail("split 项缺可读 manifest.json: '" + key + "'");
	auto count = trainingDatasetFrameCount(info.dir.string());
	if (!count)
		fail("读取序列 '" + key + "' manifest 失败: " + count.error().describe());
	if (*count == 0u)
		fail("序列 '" + key + "' frames 为空");
	info.frameCount = *count;
	return info;
}

void checkNoUnlistedSequences(const std::filesystem::path& dataRoot,
	const TrainingSplitList& split)
{
	std::error_code ec;
	if (!std::filesystem::is_directory(dataRoot, ec))
		fail("--data-root 不存在或不是目录: " + dataRoot.string());
	for (const auto& entry : std::filesystem::directory_iterator(dataRoot, ec)) {
		if (!entry.is_directory())
			continue;
		std::error_code ec2;
		if (!std::filesystem::is_regular_file(entry.path() / "manifest.json", ec2))
			continue;
		const std::string key = trainingSplitNormalize(entry.path().filename().string());
		if (!trainingSplitContains(split, key))
			fail("数据根存在未在 split 登记的序列 '" + key + "'（未知/隔离 fail-fast）");
	}
	if (ec)
		fail("枚举 --data-root 失败: " + dataRoot.string());
}

std::vector<SeqInfo> loadSplitRole(const std::filesystem::path& dataRoot,
	const std::vector<std::string>& items, TrainingSplitRole role, const char* roleName,
	const TrainingSplitList& split)
{
	std::vector<SeqInfo> out;
	out.reserve(items.size());
	for (const auto& key : items) {
		if (trainingSplitRole(split, key) != role)
			fail(std::string("split 项角色不符（") + roleName + "）: '" + key + "'");
		out.push_back(loadSeqInfo(dataRoot, key));
	}
	return out;
}

std::vector<WindowRef> enumerateWindows(const std::vector<SeqInfo>& seqs,
	uint32_t startFrame, uint32_t stride, uint32_t burnin, uint32_t window)
{
	std::vector<WindowRef> out;
	for (uint32_t si = 0; si < seqs.size(); ++si) {
		const uint64_t need = static_cast<uint64_t>(burnin) + window;
		for (uint64_t base = startFrame; base + need <= seqs[si].frameCount; base += stride) {
			if (base > 0xFFFFFFFFull)
				fail("窗口基址超出 uint32");
			out.push_back(WindowRef{si, static_cast<uint32_t>(base)});
			if (out.size() > kMaxTrainSteps * 4u)
				fail("窗口数量异常过多");
		}
	}
	return out;
}

struct FrameDims {
	uint32_t rw = 0;
	uint32_t rh = 0;
	uint32_t ow = 0;
	uint32_t oh = 0;
};

FrameDims checkSequenceDims(const std::vector<SeqInfo>& seqs)
{
	if (seqs.empty())
		fail("序列列表为空");
	FrameDims dims;
	bool have = false;
	for (const auto& seq : seqs) {
		auto gt = loadTrainingGtFrame(seq.dir.string(), 0);
		if (!gt)
			fail("加载序列 '" + seq.key + "' 首帧 GT 失败: " + gt.error().describe());
		auto in = loadTrainingInputFrame(seq.dir.string(), 0);
		if (!in)
			fail("加载序列 '" + seq.key + "' 首帧输入失败: " + in.error().describe());
		if (in->color.width == 0u || in->depth.width != in->color.width
			|| in->velocity.width != in->color.width
			|| in->color.height == 0u || in->depth.height != in->color.height
			|| in->velocity.height != in->color.height)
			fail("序列 '" + seq.key + "' 首帧输入四件套尺寸不一致");
		if (!have) {
			dims = FrameDims{in->color.width, in->color.height, gt->width, gt->height};
			have = true;
		} else if (in->color.width != dims.rw || in->color.height != dims.rh
			|| gt->width != dims.ow || gt->height != dims.oh) {
			fail("序列 '" + seq.key + "' 分辨率与会话不一致: render "
				+ std::to_string(in->color.width) + "x" + std::to_string(in->color.height)
				+ " GT " + std::to_string(gt->width) + "x" + std::to_string(gt->height)
				+ " vs " + std::to_string(dims.rw) + "x" + std::to_string(dims.rh)
				+ " / " + std::to_string(dims.ow) + "x" + std::to_string(dims.oh));
		}
	}
	return dims;
}

/** checkpoint 解析后的状态（只含文本里实际存的字段）。 */
struct CheckpointData {
	TrainingOptimizerKind kind = TrainingOptimizerKind::sgd;
	float learningRate = 0.0f;
	uint32_t stepCount = 0;
	double beta1Pow = 1.0;
	double beta2Pow = 1.0;
	std::array<double, 6> m{};
	std::array<double, 6> v{};
	UpscaleOptimizerParamValues params{};
	uint32_t window = 0;
	uint32_t burnin = 0;
	uint32_t stride = 0;
	uint32_t startFrame = 0;
	uint32_t trainWindows = 0;
	float temporalWeight = 0.0f;
	std::string loss;
	std::string optimizer;
};

std::string checkpointText(const TrainArgs& args, const LossDecision& loss,
	const UpscaleOptimizerState& opt, const UpscaleTunables& tunables, uint32_t trainWindows)
{
	const UpscaleOptimizerParamValues vals = upscaleSemanticTunableArray(tunables);
	std::string s;
	s += "knodax-training-checkpoint v1\n";
	s += "optimizer " + std::string{trainingOptimizerKindName(opt.kind)} + "\n";
	s += "learning_rate " + fmtFloat(opt.learningRate) + "\n";
	s += "step_count " + std::to_string(opt.stepCount) + "\n";
	s += "adam_beta1_pow " + fmtDouble(opt.adamBeta1Pow) + "\n";
	s += "adam_beta2_pow " + fmtDouble(opt.adamBeta2Pow) + "\n";
	s += "adam_m";
	for (double x : opt.adamM)
		s += " " + fmtDouble(x);
	s += "\n";
	s += "adam_v";
	for (double x : opt.adamV)
		s += " " + fmtDouble(x);
	s += "\n";
	s += "config " + args.loss + " " + std::to_string(args.window) + " "
		+ std::to_string(args.burnin) + " " + std::to_string(args.stride) + " "
		+ std::to_string(args.startFrame) + " " + fmtFloat(args.temporalWeight) + " "
		+ std::to_string(trainWindows) + "\n";
	for (uint32_t i = 0; i < kUpscaleOptimizerParamCount; ++i)
		s += "param " + std::string{kUpscaleOptimizerParamNames[i]} + " " + fmtFloat(vals[i])
			+ "\n";
	(void)loss;
	return s;
}

CheckpointData loadCheckpoint(const std::string& path)
{
	auto text = file_io::readText(std::filesystem::path(path));
	if (!text)
		fail("读不到 checkpoint: " + path);
	std::vector<std::string> lines;
	{
		std::string cur;
		for (char ch : *text) {
			if (ch == '\n') {
				if (!cur.empty() && cur.back() == '\r')
					cur.pop_back();
				lines.push_back(cur);
				cur.clear();
			} else {
				cur.push_back(ch);
			}
		}
		if (!cur.empty())
			lines.push_back(cur);
	}
	if (lines.empty() || lines[0] != "knodax-training-checkpoint v1")
		fail("checkpoint 头不符（需 knodax-training-checkpoint v1）: " + path);
	CheckpointData d;
	bool haveOptimizer = false, haveLr = false, haveSteps = false, haveB1 = false,
		 haveB2 = false, haveM = false, haveV = false, haveConfig = false;
	std::array<bool, 6> haveParam{};
	for (size_t li = 1; li < lines.size(); ++li) {
		if (lines[li].empty())
			continue;
		const auto tok = splitWs(lines[li]);
		if (tok.empty())
			continue;
		const std::string& key = tok[0];
		const auto need = [&](size_t n) {
			if (tok.size() != n + 1)
				fail("checkpoint 行参数数量不符（行 " + std::to_string(li + 1) + "）");
		};
		if (key == "optimizer") {
			need(1);
			if (tok[1] != "sgd" && tok[1] != "adam")
				fail("checkpoint optimizer 非法: " + tok[1]);
			d.optimizer = tok[1];
			d.kind = tok[1] == "sgd" ? TrainingOptimizerKind::sgd
									 : TrainingOptimizerKind::adam;
			haveOptimizer = true;
		} else if (key == "learning_rate") {
			need(1);
			if (!parseFiniteFloat(tok[1], d.learningRate) || !(d.learningRate > 0.0f))
				fail("checkpoint learning_rate 非法");
			haveLr = true;
		} else if (key == "step_count") {
			need(1);
			if (!parseU32(tok[1], d.stepCount))
				fail("checkpoint step_count 非法");
			haveSteps = true;
		} else if (key == "adam_beta1_pow") {
			need(1);
			if (!parseFiniteDouble(tok[1], d.beta1Pow))
				fail("checkpoint adam_beta1_pow 非法");
			haveB1 = true;
		} else if (key == "adam_beta2_pow") {
			need(1);
			if (!parseFiniteDouble(tok[1], d.beta2Pow))
				fail("checkpoint adam_beta2_pow 非法");
			haveB2 = true;
		} else if (key == "adam_m" || key == "adam_v") {
			need(6);
			auto& arr = key == "adam_m" ? d.m : d.v;
			for (size_t i = 0; i < 6; ++i)
				if (!parseFiniteDouble(tok[1 + i], arr[i]))
					fail("checkpoint " + key + " 非法");
			(key == "adam_m" ? haveM : haveV) = true;
		} else if (key == "config") {
			need(7);
			if (!parseU32(tok[2], d.window) || !parseU32(tok[3], d.burnin)
				|| !parseU32(tok[4], d.stride) || !parseU32(tok[5], d.startFrame)
				|| !parseFiniteFloat(tok[6], d.temporalWeight)
				|| !parseU32(tok[7], d.trainWindows))
				fail("checkpoint config 字段非法");
			d.loss = tok[1];
			haveConfig = true;
		} else if (key == "param") {
			need(2);
			bool matched = false;
			for (uint32_t i = 0; i < kUpscaleOptimizerParamCount; ++i) {
				if (kUpscaleOptimizerParamNames[i] == tok[1]) {
					if (!parseFiniteFloat(tok[2], d.params[i]))
						fail("checkpoint param 值非法: " + tok[1]);
					haveParam[i] = true;
					matched = true;
					break;
				}
			}
			if (!matched)
				fail("checkpoint 未知 param: " + tok[1]);
		} else {
			fail("checkpoint 未知键: " + key);
		}
	}
	if (!haveOptimizer || !haveLr || !haveSteps || !haveB1 || !haveB2 || !haveM || !haveV
		|| !haveConfig)
		fail("checkpoint 缺必需键: " + path);
	for (uint32_t i = 0; i < kUpscaleOptimizerParamCount; ++i)
		if (!haveParam[i])
			fail("checkpoint 缺 param: " + std::string{kUpscaleOptimizerParamNames[i]});
	for (uint32_t i = 0; i < kUpscaleOptimizerParamCount; ++i) {
		const UpscaleParamSpec* spec = findUpscaleParam(kUpscaleOptimizerParamNames[i]);
		if (spec == nullptr || !upscaleParamInDomain(*spec, static_cast<double>(d.params[i])))
			fail("checkpoint 参数越出注册表域: "
				+ std::string{kUpscaleOptimizerParamNames[i]});
	}
	return d;
}

struct EvalWindowReadout {
	uint32_t sequenceIndex = 0;
	std::string sequenceKey;
	uint32_t baseFrame = 0;
	double windowLoss = 0.0;
	std::vector<float> frameLosses;
	std::vector<bool> temporalActive;
	std::vector<float> nValid;
};

struct EvalSetReadout {
	std::string label;
	uint64_t step = 0;
	uint32_t epoch = 0;
	std::string reason;
	double totalWindowLoss = 0.0;
	double meanWindowLoss = 0.0;
	double meanFrameLoss = 0.0;
	std::vector<EvalWindowReadout> windows;
};

EvalSetReadout evaluateWindowSet(TbpttSession& session, const std::vector<SeqInfo>& seqs,
	const std::vector<WindowRef>& windows, const UpscaleTunables& tunables, float lambda,
	uint64_t step, uint32_t epoch, std::string reason, const std::string& label)
{
	EvalSetReadout out;
	out.label = label;
	out.step = step;
	out.epoch = epoch;
	out.reason = std::move(reason);
	double totalFrameLoss = 0.0;
	uint64_t totalFrames = 0;
	for (const WindowRef& wr : windows) {
		const SeqInfo& seq = seqs[wr.seqIdx];
		TbpttWindowRequest req;
		req.dataset = seq.dir.string();
		req.baseFrame = wr.baseFrame;
		req.lambda = lambda;
		req.tunables = tunables;
		req.computeGradients = false;
		const TbpttWindowResult res = runTbpttSessionWindow(session, req);
		EvalWindowReadout r;
		r.sequenceIndex = wr.seqIdx;
		r.sequenceKey = seq.key;
		r.baseFrame = wr.baseFrame;
		r.windowLoss = res.lossWindow;
		for (const auto& fr : res.frames) {
			r.frameLosses.push_back(fr.loss);
			r.temporalActive.push_back(fr.temporalActive);
			r.nValid.push_back(fr.nValid);
			totalFrameLoss += static_cast<double>(fr.loss);
		}
		totalFrames += res.frames.size();
		out.totalWindowLoss += r.windowLoss;
		out.windows.push_back(std::move(r));
	}
	if (!windows.empty()) {
		out.meanWindowLoss = out.totalWindowLoss / static_cast<double>(windows.size());
		out.meanFrameLoss = totalFrames > 0u
			? totalFrameLoss / static_cast<double>(totalFrames) : 0.0;
	}
	return out;
}

/** `--eval-dump` 对一个 validation 序列的连续前向导出读数（`--train` 产物）。 */
struct EvalDumpSeq {
	std::string key;
	std::string dir;
	std::vector<TbpttSequenceDumpFrame> frames;
};

struct StepRecord {
	uint64_t index = 0;
	uint32_t stepAfter = 0;
	uint32_t epoch = 0;
	std::string sequenceKey;
	uint32_t baseFrame = 0;
	TbpttWindowResult result;
	std::array<float, 6> semanticGrads{};
	double gradNormPre = 0.0;
	bool gradClipped = false;
	double gradScale = 1.0;
	double gradNormPost = 0.0;
	UpscaleOptimizerParamValues paramsBefore{};
	UpscaleOptimizerParamValues paramsAfter{};
	float lr = 0.0f;
};

double l2Norm6(const std::array<float, 6>& v)
{
	double sum = 0.0;
	for (float x : v)
		sum += static_cast<double>(x) * static_cast<double>(x);
	return std::sqrt(sum);
}

std::array<float, 6> semanticArray(const UpscaleTrainableParamSemanticGrads& g)
{
	return {g.velocityFactor, g.reactivenessScale, g.shadingChangeScale,
		g.accumulationAddedPerFrame, g.minDisocclusionAccumulation, g.sharpness};
}

void addBytes(std::vector<uint8_t>& out, const void* data, size_t n)
{
	const auto* p = static_cast<const uint8_t*>(data);
	out.insert(out.end(), p, p + n);
}
void digestFloat(std::vector<uint8_t>& out, float v)
{
	const uint32_t u = std::bit_cast<uint32_t>(v);
	addBytes(out, &u, sizeof(u));
}
void digestDouble(std::vector<uint8_t>& out, double v)
{
	const uint64_t u = std::bit_cast<uint64_t>(v);
	addBytes(out, &u, sizeof(u));
}
void digestString(std::vector<uint8_t>& out, const std::string& s)
{
	const uint32_t n = static_cast<uint32_t>(s.size());
	addBytes(out, &n, sizeof(n));
	addBytes(out, s.data(), s.size());
}
void digestParams(std::vector<uint8_t>& out, const UpscaleOptimizerParamValues& p)
{
	for (float x : p)
		digestFloat(out, x);
}

std::string appendParamsJson(const UpscaleOptimizerParamValues& p)
{
	std::string s = "{";
	for (uint32_t i = 0; i < kUpscaleOptimizerParamCount; ++i) {
		if (i)
			s += ", ";
		s += "\"" + std::string{kUpscaleOptimizerParamNames[i]} + "\": " + jf(p[i]);
	}
	s += "}";
	return s;
}

std::string appendParamsArrayJson(const std::array<float, 6>& p)
{
	std::string s = "[";
	for (size_t i = 0; i < p.size(); ++i) {
		if (i)
			s += ", ";
		s += jf(p[i]);
	}
	s += "]";
	return s;
}

std::string appendEvalJson(const EvalSetReadout& e)
{
	std::string s = "{";
	s += "\"label\": " + ownJsonStr(e.label) + ", ";
	s += "\"step\": " + std::to_string(e.step) + ", ";
	s += "\"epoch\": " + std::to_string(e.epoch) + ", ";
	s += "\"reason\": " + ownJsonStr(e.reason) + ", ";
	s += "\"count\": " + std::to_string(e.windows.size()) + ", ";
	s += "\"total_window_loss\": " + jd(e.totalWindowLoss) + ", ";
	s += "\"mean_window_loss\": " + jd(e.meanWindowLoss) + ", ";
	s += "\"mean_frame_loss\": " + jd(e.meanFrameLoss) + ", ";
	s += "\"windows\": [";
	for (size_t i = 0; i < e.windows.size(); ++i) {
		const auto& w = e.windows[i];
		if (i)
			s += ", ";
		s += "{\"sequence\": " + ownJsonStr(w.sequenceKey) + ", \"base_frame\": "
			+ std::to_string(w.baseFrame) + ", \"window_loss\": " + jd(w.windowLoss)
			+ ", \"frame_losses\": [";
		for (size_t j = 0; j < w.frameLosses.size(); ++j) {
			if (j)
				s += ", ";
			s += jf(w.frameLosses[j]);
		}
		s += "], \"temporal_active\": [";
		for (size_t j = 0; j < w.temporalActive.size(); ++j) {
			if (j)
				s += ", ";
			s += w.temporalActive[j] ? "true" : "false";
		}
		s += "], \"n_valid\": [";
		for (size_t j = 0; j < w.nValid.size(); ++j) {
			if (j)
				s += ", ";
			s += jf(w.nValid[j]);
		}
		s += "]}";
	}
	s += "]}";
	return s;
}

void ensureParentDir(const std::filesystem::path& path)
{
	if (path.parent_path().empty())
		return;
	std::error_code ec;
	std::filesystem::create_directories(path.parent_path(), ec);
}

}  // namespace

int runTrainMain(int argc, char** argv)
{
	const auto tStart = std::chrono::steady_clock::now();
	const TrainArgs args = parseArgs(argc, argv);
	const LossDecision loss = decideLoss(args);

	const auto splitOpt = loadTrainingSplitList(args.splitPath);
	if (!splitOpt)
		fail("加载 gt-split-v1 失败: " + splitOpt.error().describe());
	const TrainingSplitList& split = *splitOpt;
	const std::filesystem::path dataRoot{args.dataRoot};
	checkNoUnlistedSequences(dataRoot, split);
	const auto trainSeqs
		= loadSplitRole(dataRoot, split.train, TrainingSplitRole::kTrain, "train", split);
	const auto valSeqs = loadSplitRole(dataRoot, split.validation,
		TrainingSplitRole::kValidation, "validation", split);
	if (trainSeqs.empty() || valSeqs.empty())
		fail("split train/validation 不得为空");
	const FrameDims dims = checkSequenceDims(trainSeqs);
	const FrameDims valDims = checkSequenceDims(valSeqs);
	if (valDims.rw != dims.rw || valDims.rh != dims.rh || valDims.ow != dims.ow
		|| valDims.oh != dims.oh)
		fail("validation 序列分辨率与 train 不一致（会话分辨率单一）");

	const auto trainWindows
		= enumerateWindows(trainSeqs, args.startFrame, args.stride, args.burnin, args.window);
	const auto valWindows
		= enumerateWindows(valSeqs, args.startFrame, args.stride, args.burnin, args.window);
	if (trainWindows.empty())
		fail("train 序列在 window=" + std::to_string(args.window) + " burnin="
			+ std::to_string(args.burnin) + " stride=" + std::to_string(args.stride)
			+ " start=" + std::to_string(args.startFrame) + " 下没有合法窗口");
	if (valWindows.empty())
		fail("validation 序列没有合法窗口（无法报留出读数）");

	UpscaleTunables tunables = tunablesFromInitParams(args);
	UpscaleOptimizerState opt{};
	opt.kind = args.optimizer == "sgd" ? TrainingOptimizerKind::sgd
									   : TrainingOptimizerKind::adam;
	opt.learningRate = args.lr;
	uint32_t loadedStepCount = 0;
	UpscaleOptimizerParamValues initialParams = upscaleSemanticTunableArray(tunables);
	bool resumed = false;
	if (!args.checkpointIn.empty()) {
		const CheckpointData ck = loadCheckpoint(args.checkpointIn);
		if (ck.optimizer != args.optimizer)
			fail("checkpoint optimizer=" + ck.optimizer + " ≠ CLI --optimizer="
				+ args.optimizer);
		if (std::bit_cast<uint32_t>(ck.learningRate)
			!= std::bit_cast<uint32_t>(args.lr))
			fail("checkpoint learning_rate=" + fmtFloat(ck.learningRate)
				+ " ≠ CLI --lr=" + fmtFloat(args.lr));
		if (ck.loss != args.loss || std::bit_cast<uint32_t>(ck.temporalWeight)
				!= std::bit_cast<uint32_t>(args.temporalWeight))
			fail("checkpoint loss/temporal_weight 与当前配置不一致");
		if (ck.window != args.window || ck.burnin != args.burnin
			|| ck.stride != args.stride || ck.startFrame != args.startFrame
			|| ck.trainWindows != trainWindows.size())
			fail("checkpoint 窗口配置与当前配置不一致");
		opt.kind = ck.kind;
		opt.learningRate = ck.learningRate;
		opt.stepCount = ck.stepCount;
		opt.adamBeta1Pow = ck.beta1Pow;
		opt.adamBeta2Pow = ck.beta2Pow;
		opt.adamM = ck.m;
		opt.adamV = ck.v;
		upscaleApplySemanticTunables(tunables, ck.params);
		initialParams = ck.params;
		loadedStepCount = ck.stepCount;
		resumed = true;
	}

	const uint64_t W = trainWindows.size();
	uint64_t totalSteps = 0;
	if (args.evalOnly)
		totalSteps = opt.stepCount;
	else if (args.steps > 0)
		totalSteps = args.steps;
	else
		totalSteps = static_cast<uint64_t>(args.epochs) * W;
	if (totalSteps > kMaxTrainSteps)
		fail("总步数 " + std::to_string(totalSteps) + " 超过上限 "
			+ std::to_string(kMaxTrainSteps));
	if (opt.stepCount > totalSteps)
		fail("checkpoint step_count " + std::to_string(opt.stepCount)
			+ " > 目标总步数 " + std::to_string(totalSteps));
	opt.maxSteps = static_cast<uint32_t>(totalSteps);

	TbpttSessionConfig scfg;
	scfg.device = args.device;
	scfg.shaderDir = args.shaderDir;
	scfg.seedSpv = args.seedSpv;
	scfg.ablate = args.ablate;
	scfg.window = args.window;
	scfg.burnin = args.burnin;
	scfg.renderW = dims.rw;
	scfg.renderH = dims.rh;
	scfg.upscaleW = dims.ow;
	scfg.upscaleH = dims.oh;
	scfg.diagnostics = args.diagnostics;
	scfg.verifyReplay = args.verifyReplay;
	auto session = createTbpttSession(scfg);

	std::vector<EvalSetReadout> trainEvals;
	std::vector<EvalSetReadout> validations;
	std::vector<StepRecord> steps;
	double trainStepMs = 0.0;
	double evalMs = 0.0;
	std::string stoppedReason = "target_steps";

	// 初始读数（当前参数，无梯度评估）：固定 train 全量 + validation 全量。
	{
		const auto t0 = std::chrono::steady_clock::now();
		trainEvals.push_back(evaluateWindowSet(*session, trainSeqs, trainWindows, tunables,
			loss.effectiveLambda, opt.stepCount, static_cast<uint32_t>(opt.stepCount / W),
			"initial", "train_full"));
		validations.push_back(evaluateWindowSet(*session, valSeqs, valWindows, tunables,
			loss.effectiveLambda, opt.stepCount, static_cast<uint32_t>(opt.stepCount / W),
			"initial", "validation"));
		evalMs += std::chrono::duration<double, std::milli>(
			std::chrono::steady_clock::now() - t0).count();
	}

	while (!args.evalOnly && opt.stepCount < totalSteps) {
		if (upscaleOptimizerExhausted(opt)) {
			stoppedReason = "exhausted";
			break;
		}
		const uint64_t k = opt.stepCount;
		const uint32_t wi = static_cast<uint32_t>(k % W);
		const uint32_t epoch = static_cast<uint32_t>(k / W);
		const WindowRef& wr = trainWindows[wi];
		const SeqInfo& seq = trainSeqs[wr.seqIdx];
		const auto tStep0 = std::chrono::steady_clock::now();
		TbpttWindowRequest req;
		req.dataset = seq.dir.string();
		req.baseFrame = wr.baseFrame;
		req.lambda = loss.effectiveLambda;
		req.tunables = tunables;
		req.computeGradients = true;
		TbpttWindowResult res = runTbpttSessionWindow(*session, req);
		trainStepMs += std::chrono::duration<double, std::milli>(
			std::chrono::steady_clock::now() - tStep0).count();

		StepRecord rec;
		rec.index = k;
		rec.epoch = epoch;
		rec.sequenceKey = seq.key;
		rec.baseFrame = wr.baseFrame;
		rec.semanticGrads = semanticArray(res.semantic);
		rec.gradNormPre = l2Norm6(rec.semanticGrads);
		std::array<float, 6> usedGrads = rec.semanticGrads;
		if (args.gradClip > 0.0f && rec.gradNormPre > static_cast<double>(args.gradClip)) {
			rec.gradClipped = true;
			rec.gradScale = static_cast<double>(args.gradClip) / rec.gradNormPre;
			for (size_t i = 0; i < 6; ++i)
				usedGrads[i] = static_cast<float>(static_cast<double>(rec.semanticGrads[i])
					* rec.gradScale);
		}
		rec.gradNormPost = l2Norm6(usedGrads);
		rec.paramsBefore = upscaleSemanticTunableArray(tunables);
		rec.lr = opt.learningRate;
		UpscaleOptimizerParamValues gradValues{};
		for (size_t i = 0; i < 6; ++i)
			gradValues[i] = usedGrads[i];
		if (!upscaleOptimizerStep(opt, gradValues, tunables))
			fail("优化器步进失败（state 未激活/exhausted）");
		rec.stepAfter = opt.stepCount;
		rec.paramsAfter = upscaleSemanticTunableArray(tunables);
		rec.result = std::move(res);
		steps.push_back(std::move(rec));

		const bool endOfEpoch = (opt.stepCount % W) == 0u;
		const bool finalStep = opt.stepCount >= totalSteps;
		bool stopNow = false;
		if (args.minGradNorm > 0.0f
			&& steps.back().gradNormPost < static_cast<double>(args.minGradNorm)) {
			stoppedReason = "grad_norm";
			stopNow = true;
		}
		if (endOfEpoch || finalStep || stopNow) {
			const auto t0 = std::chrono::steady_clock::now();
			validations.push_back(evaluateWindowSet(*session, valSeqs, valWindows, tunables,
				loss.effectiveLambda, opt.stepCount,
				static_cast<uint32_t>(opt.stepCount / W),
				finalStep ? "final" : (stopNow ? "early_stop" : "epoch_end"),
				"validation"));
			evalMs += std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - t0).count();
		}
		if (stopNow)
			break;
	}

	// 结束读数（无梯度评估）：train 全量 + 缺的 validation。
	if (!args.evalOnly) {
		const auto t0 = std::chrono::steady_clock::now();
		trainEvals.push_back(evaluateWindowSet(*session, trainSeqs, trainWindows, tunables,
			loss.effectiveLambda, opt.stepCount, static_cast<uint32_t>(opt.stepCount / W),
			"final", "train_full"));
		if (validations.empty() || validations.back().step != opt.stepCount)
			validations.push_back(evaluateWindowSet(*session, valSeqs, valWindows, tunables,
				loss.effectiveLambda, opt.stepCount,
				static_cast<uint32_t>(opt.stepCount / W), "final", "validation"));
		evalMs += std::chrono::duration<double, std::milli>(
			std::chrono::steady_clock::now() - t0).count();
	}

	const UpscaleOptimizerParamValues finalParams = upscaleSemanticTunableArray(tunables);

	// 候选 Lua 表（唯一实现 = kdxbase upscaleTrainingCandidateText；原子写盘）。
	if (args.candidateOut.empty())
		fail("缺 --candidate-out");
	ensureParentDir(args.candidateOut);
	const std::string candidateText = upscaleTrainingCandidateText(tunables, opt);
	if (!file_io::writeTextAtomic(std::filesystem::path(args.candidateOut), candidateText))
		fail("写候选参数文件失败: " + args.candidateOut);

	if (!args.checkpointOut.empty()) {
		ensureParentDir(args.checkpointOut);
		const std::string ck = checkpointText(args, loss, opt, tunables,
			static_cast<uint32_t>(trainWindows.size()));
		if (!file_io::writeTextAtomic(std::filesystem::path(args.checkpointOut), ck))
			fail("写 checkpoint 失败: " + args.checkpointOut);
	}

	// dev-only 序列导出：按最终（或 --eval-only 载入的）参数把 validation 序列连续前向逐帧
	// 导出为 `imgqa seq-metrics --pred` 口径（`<dir>/<seqKey>/frame_%04u.bin`，KDXRAW01
	// rgba16_sfloat 输出分辨率）；不跑 loss/反向、不改参数/优化器/候选。
	std::vector<EvalDumpSeq> evalDumps;
	if (!args.evalDump.empty()) {
		if (valSeqs.empty())
			fail("--eval-dump 需至少一个 validation 序列");
		for (const auto& seq : valSeqs) {
			const std::filesystem::path seqDir
				= std::filesystem::path(args.evalDump) / seq.key;
			TbpttSequenceDumpResult dump = runTbpttSessionSequenceDump(
				*session, seq.dir.string(), tunables, seqDir.string());
			EvalDumpSeq rec;
			rec.key = seq.key;
			rec.dir = seqDir.string();
			rec.frames = std::move(dump.entries);
			evalDumps.push_back(std::move(rec));
		}
	}

	// 确定性数字摘要（排除耗时/路径/memory 等环境字段）。
	std::vector<uint8_t> digest;
	digestParams(digest, initialParams);
	digestParams(digest, finalParams);
	digestString(digest, stoppedReason);
	digestFloat(digest, opt.learningRate);
	for (const auto& rec : steps) {
		digestDouble(digest, static_cast<double>(rec.index));
		digestDouble(digest, static_cast<double>(rec.stepAfter));
		digestDouble(digest, static_cast<double>(rec.epoch));
		digestString(digest, rec.sequenceKey);
		digestDouble(digest, static_cast<double>(rec.baseFrame));
		digestDouble(digest, rec.result.lossWindow);
		for (const auto& fr : rec.result.frames) {
			digestFloat(digest, fr.loss);
			digestFloat(digest, fr.sumSq);
			digestFloat(digest, fr.normalizer);
			digestFloat(digest, fr.nValid);
			digestFloat(digest, fr.temporalMean);
			for (float g : fr.grads)
				digestFloat(digest, g);
		}
		for (float g : rec.semanticGrads)
			digestFloat(digest, g);
		digestDouble(digest, rec.gradNormPre);
		digestFloat(digest, rec.gradClipped ? 1.0f : 0.0f);
		digestDouble(digest, rec.gradScale);
		digestDouble(digest, rec.gradNormPost);
		digestParams(digest, rec.paramsBefore);
		digestParams(digest, rec.paramsAfter);
	}
	for (const auto& ev : trainEvals) {
		digestString(digest, ev.reason);
		digestDouble(digest, static_cast<double>(ev.step));
		digestDouble(digest, ev.totalWindowLoss);
		for (const auto& w : ev.windows) {
			digestString(digest, w.sequenceKey);
			digestDouble(digest, static_cast<double>(w.baseFrame));
			digestDouble(digest, w.windowLoss);
			for (float l : w.frameLosses)
				digestFloat(digest, l);
		}
	}
	for (const auto& ev : validations) {
		digestString(digest, ev.reason);
		digestDouble(digest, static_cast<double>(ev.step));
		digestDouble(digest, ev.totalWindowLoss);
		for (const auto& w : ev.windows) {
			digestString(digest, w.sequenceKey);
			digestDouble(digest, static_cast<double>(w.baseFrame));
			digestDouble(digest, w.windowLoss);
			for (float l : w.frameLosses)
				digestFloat(digest, l);
		}
	}
	for (const auto& ed : evalDumps) {
		digestString(digest, ed.key);
		digestDouble(digest, static_cast<double>(ed.frames.size()));
		for (const auto& f : ed.frames) {
			digestDouble(digest, static_cast<double>(f.idx));
			digestString(digest, f.sha256);
		}
	}
	const std::string runSha = ownSha256Hex(digest);

	// epoch 汇总（按步记录聚合，不额外跑 GPU）。
	std::vector<std::string> epochSummary;
	{
		std::map<uint32_t, std::pair<uint64_t, double>> agg;
		for (const auto& rec : steps) {
			auto& slot = agg[rec.epoch];
			slot.first += 1u;
			slot.second += rec.result.lossWindow;
		}
		for (const auto& [epoch, stat] : agg) {
			const double meanWindow = stat.first ? stat.second / stat.first : 0.0;
			epochSummary.push_back("{\"epoch\": " + std::to_string(epoch)
				+ ", \"steps\": " + std::to_string(stat.first)
				+ ", \"mean_window_loss\": " + jd(meanWindow) + "}");
		}
	}

	const auto tEnd = std::chrono::steady_clock::now();
	const double totalMs = std::chrono::duration<double, std::milli>(tEnd - tStart).count();

	std::string js = "{\n";
	js += "  \"schema\": \"training-sequence-train-v1\",\n";
	js += "  \"mode\": \"train\",\n";
	js += "  \"formal\": " + std::string(loss.formal ? "true" : "false") + ",\n";
	js += "  \"loss\": " + ownJsonStr(args.loss) + ",\n";
	js += "  \"temporal_weight\": " + jf(args.temporalWeight) + ",\n";
	js += "  \"effective_lambda\": " + jf(loss.effectiveLambda) + ",\n";
	js += "  \"nonformal_reason\": " + ownJsonStr(loss.reason) + ",\n";
	js += "  \"dev_control_k1\": "
		+ std::string(args.window == 1u && args.burnin == 0u ? "true" : "false") + ",\n";
	js += "  \"optimizer\": " + ownJsonStr(args.optimizer) + ",\n";
	js += "  \"learning_rate\": " + jf(opt.learningRate) + ",\n";
	js += "  \"grad_clip\": " + jf(args.gradClip) + ",\n";
	js += "  \"min_grad_norm\": " + jf(args.minGradNorm) + ",\n";
	js += "  \"ablate\": " + ownJsonStr(args.ablate) + ",\n";
	js += "  \"window\": " + std::to_string(args.window) + ",\n";
	js += "  \"burnin\": " + std::to_string(args.burnin) + ",\n";
	js += "  \"stride\": " + std::to_string(args.stride) + ",\n";
	js += "  \"start_frame\": " + std::to_string(args.startFrame) + ",\n";
	js += "  \"epochs\": " + std::to_string(args.epochs) + ",\n";
	js += "  \"steps_target\": " + std::to_string(totalSteps) + ",\n";
	js += "  \"eval_only\": " + std::string(args.evalOnly ? "true" : "false") + ",\n";
	js += "  \"resumed\": " + std::string(resumed ? "true" : "false") + ",\n";
	js += "  \"loaded_step_count\": " + std::to_string(loadedStepCount) + ",\n";
	js += "  \"device\": " + std::to_string(args.device) + ",\n";
	js += "  \"render\": [" + std::to_string(dims.rw) + ", " + std::to_string(dims.rh)
		+ "],\n";
	js += "  \"upscale\": [" + std::to_string(dims.ow) + ", " + std::to_string(dims.oh)
		+ "],\n";
	js += "  \"split\": " + ownJsonStr(args.splitPath) + ",\n";
	js += "  \"data_root\": " + ownJsonStr(args.dataRoot) + ",\n";
	js += "  \"train_sequences\": [";
	for (size_t i = 0; i < trainSeqs.size(); ++i) {
		if (i)
			js += ", ";
		js += ownJsonStr(trainSeqs[i].key);
	}
	js += "],\n";
	js += "  \"validation_sequences\": [";
	for (size_t i = 0; i < valSeqs.size(); ++i) {
		if (i)
			js += ", ";
		js += ownJsonStr(valSeqs[i].key);
	}
	js += "],\n";
	js += "  \"train_windows\": " + std::to_string(trainWindows.size()) + ",\n";
	js += "  \"validation_windows\": " + std::to_string(valWindows.size()) + ",\n";
	js += "  \"train_window_list\": [";
	for (size_t i = 0; i < trainWindows.size(); ++i) {
		if (i)
			js += ", ";
		js += "{\"sequence\": " + ownJsonStr(trainSeqs[trainWindows[i].seqIdx].key)
			+ ", \"base_frame\": " + std::to_string(trainWindows[i].baseFrame) + "}";
	}
	js += "],\n";
	js += "  \"validation_window_list\": [";
	for (size_t i = 0; i < valWindows.size(); ++i) {
		if (i)
			js += ", ";
		js += "{\"sequence\": " + ownJsonStr(valSeqs[valWindows[i].seqIdx].key)
			+ ", \"base_frame\": " + std::to_string(valWindows[i].baseFrame) + "}";
	}
	js += "],\n";
	js += "  \"initial_params\": " + appendParamsJson(initialParams) + ",\n";
	js += "  \"final_params\": " + appendParamsJson(finalParams) + ",\n";
	js += "  \"step_count\": " + std::to_string(opt.stepCount) + ",\n";
	js += "  \"stopped_reason\": " + ownJsonStr(stoppedReason) + ",\n";
	js += "  \"steps\": [\n";
	for (size_t i = 0; i < steps.size(); ++i) {
		const auto& rec = steps[i];
		js += "    {\"index\": " + std::to_string(rec.index)
			+ ", \"step_after\": " + std::to_string(rec.stepAfter)
			+ ", \"epoch\": " + std::to_string(rec.epoch)
			+ ", \"sequence\": " + ownJsonStr(rec.sequenceKey)
			+ ", \"base_frame\": " + std::to_string(rec.baseFrame)
			+ ", \"window_loss\": " + jd(rec.result.lossWindow)
			+ ", \"frame_losses\": [";
		for (size_t j = 0; j < rec.result.frames.size(); ++j) {
			if (j)
				js += ", ";
			js += jf(rec.result.frames[j].loss);
		}
		js += "], \"temporal_active\": [";
		for (size_t j = 0; j < rec.result.frames.size(); ++j) {
			if (j)
				js += ", ";
			js += rec.result.frames[j].temporalActive ? "true" : "false";
		}
		js += "], \"n_valid\": [";
		for (size_t j = 0; j < rec.result.frames.size(); ++j) {
			if (j)
				js += ", ";
			js += jf(rec.result.frames[j].nValid);
		}
		js += "], \"replay_match\": [";
		for (size_t j = 0; j < rec.result.frames.size(); ++j) {
			if (j)
				js += ", ";
			js += rec.result.frames[j].replayMatch ? "true" : "false";
		}
		js += "], \"semantic_grads\": " + appendParamsArrayJson(rec.semanticGrads)
			+ ", \"grad_norm_pre\": " + jd(rec.gradNormPre)
			+ ", \"grad_clip_threshold\": " + jf(args.gradClip)
			+ ", \"grad_clipped\": " + std::string(rec.gradClipped ? "true" : "false")
			+ ", \"grad_scale\": " + jd(rec.gradScale)
			+ ", \"grad_norm_post\": " + jd(rec.gradNormPost)
			+ ", \"lr\": " + jf(rec.lr)
			+ ", \"params_before\": " + appendParamsJson(rec.paramsBefore)
			+ ", \"params_after\": " + appendParamsJson(rec.paramsAfter)
			+ ", \"result_sha\": " + ownJsonStr(rec.result.resultSha) + "}";
		if (i + 1 < steps.size())
			js += ",";
		js += "\n";
	}
	js += "  ],\n";
	js += "  \"epoch_summary\": [";
	for (size_t i = 0; i < epochSummary.size(); ++i) {
		if (i)
			js += ", ";
		js += epochSummary[i];
	}
	js += "],\n";
	js += "  \"train_evals\": [";
	{
		// trainEvals 每次含全量窗口明细；保留 windows 列表以便隔离核对。
		for (size_t i = 0; i < trainEvals.size(); ++i) {
			if (i)
				js += ", ";
			js += appendEvalJson(trainEvals[i]);
		}
	}
	js += "],\n";
	js += "  \"validation\": [";
	for (size_t i = 0; i < validations.size(); ++i) {
		if (i)
			js += ", ";
		js += appendEvalJson(validations[i]);
	}
	js += "],\n";
	js += "  \"eval_dump\": {\"enabled\": "
		+ std::string(args.evalDump.empty() ? "false" : "true")
		+ ", \"dir\": " + ownJsonStr(args.evalDump) + ", \"sequences\": [";
	for (size_t i = 0; i < evalDumps.size(); ++i) {
		const auto& ed = evalDumps[i];
		if (i)
			js += ", ";
		js += "{\"sequence\": " + ownJsonStr(ed.key) + ", \"dir\": " + ownJsonStr(ed.dir)
			+ ", \"frames\": [";
		for (size_t j = 0; j < ed.frames.size(); ++j) {
			const auto& f = ed.frames[j];
			if (j)
				js += ", ";
			js += "{\"idx\": " + std::to_string(f.idx) + ", \"file\": " + ownJsonStr(f.file)
				+ ", \"sha256\": " + ownJsonStr(f.sha256) + "}";
		}
		js += "]}";
	}
	js += "]},\n";
	js += "  \"candidate_path\": " + ownJsonStr(args.candidateOut) + ",\n";
	js += "  \"checkpoint_in\": " + ownJsonStr(args.checkpointIn) + ",\n";
	js += "  \"checkpoint_out\": " + ownJsonStr(args.checkpointOut) + ",\n";
	js += "  \"timing\": {\"total_ms\": " + jd(totalMs) + ", \"train_step_ms\": "
		+ jd(trainStepMs) + ", \"eval_ms\": " + jd(evalMs) + "},\n";
	js += "  \"memory\": " + tbpttSessionMemoryJson(*session) + ",\n";
	js += "  \"run_sha\": " + ownJsonStr(runSha) + ",\n";
	js += "  \"vvl\": " + tbpttSessionVvlJson(*session) + "\n";
	js += "}\n";

	ensureParentDir(args.outJson);
	if (!file_io::writeTextAtomic(std::filesystem::path(args.outJson), js))
		fail("写结果 JSON 失败: " + args.outJson);
	std::cerr << "[fsr_own_train] K=" << args.window << " B=" << args.burnin
			  << " opt=" << args.optimizer << " lr=" << fmtFloat(args.lr)
			  << " steps=" << steps.size() << " final_loss="
			  << jd(trainEvals.empty() ? 0.0 : trainEvals.back().meanWindowLoss)
			  << " val_loss="
			  << jd(validations.empty() ? 0.0 : validations.back().meanWindowLoss)
			  << " formal=" << (loss.formal ? "true" : "false") << " out=" << args.outJson
			  << "\n";
	return 0;
}

export int runTrainCli(int argc, char** argv)
{
	try {
		return runTrainMain(argc, argv);
	} catch (const std::exception& e) {
		std::cerr << "[fsr_own_train] ERROR: " << e.what() << "\n";
		return 2;
	}
}

}  // namespace Knodax
