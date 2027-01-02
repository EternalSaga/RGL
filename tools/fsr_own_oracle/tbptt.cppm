module;
#include <vulkan/vulkan.h>
#include <cstdio>
#include <cstdlib>

// tbptt.cppm —— 阶段 4 切片 3b dev-only **离线 TBPTT 执行器**（`fsr_own_oracle_tbptt`）。
//
// ## 它回答的问题
//
// 在不改生产渲染图/不接 host 主循环的前提下，用真 GPU 跑「真实 FSR forward 8 pass +
// l2_temporal loss/反向链」的 K 帧窗口，验证候选 1（唯一跨帧梯度边 = temporal loss 的
// prev_out warp 边；其余 history 边 detach）的数学与 K 槽状态缓存合同：
//
//   · 窗口 loss = Σ_{t∈窗口} L_t（空间 L2 + 时域 L1 warp，λ_T 同现网）；
//   · 每帧 loss 产生 dL_t/dout_t（`training_temporal_dloss`）与 dL_t/dprev_out_{t-1}
//     （切片 3a 三 pass `training_prev_out_*`）；
//   · 反向 seed_t = dL_t/dout_t + dL_{t+1}/dprev_out_t（固定顺序由 `tbptt_seed_add` 做）；
//   · 反向链 = 现网 rcas→accum→accum_lr→instability→reactivity→dparams_reduce；
//     窗口内 dParams 按帧序累加（不接优化器/不更新参数）；窗口首帧的 prev_out dgrad 丢弃
//     （窗口边界 detach，不越窗）；burn-in 帧只推前向不算 loss/反向；
//   · **K 槽状态缓存**（见下）：按窗口帧保存前向历史状态快照 + 输出快照；反向时从快照
//     恢复、重放该帧 8 pass 前向得到反向所需激活/中间附件；loss/dloss/dgrad 在反向时按
//     缓存输出 + 数据集输入重算（不另存 2 枚 RGBA32/帧）；`training_prev_out` 历史语义由
//     每帧 out 快照槽承担。
//
// ## K 槽状态缓存合同（后续生产图「按需状态缓存」草案）
//
//   · 快照面（9 枚/帧，前向 history 状态，恢复后必须与原始前向逐位一致）：
//     `internal_upscaled_1/2`、`luma_history_1/2`、`accumulation_1/2`、`luma_1/2`、
//     `new_locks`（`new_locks` 在帧末被 pass7 清零但按契约仍入槽，防未来 pass 改语义）。
//   · 输出槽（1 枚/帧，rgba16 输出分辨率）：`out_slot[i]` = 帧 i 的 upscale_out 快照，
//     承担 `training_prev_out` 的 history 语义（帧 i 的时域项读 `out_slot[i-1]`；
//     `burn_in>0` 时首窗口帧读 burn-in 末帧的 out 快照）。
//   · 重放：反向处理帧 i 前，把 state slot i 拷回 RunState 历史图 → 重放该帧 8 pass →
//     得到 `training_*_adjoint` 读取的前向激活/中间附件（rcasInput / historyInternal /
//     lumaHistorySrv / currentLuma / accumulationSrv / 各类 mask/color）；`--verify-replay`
//     回读比对重放 out 与原 out 快照逐字节相等（状态缓存错槽/未恢复必红）。
//   · 快照-恢复语义：只恢复帧 i 处理前的 history 状态；帧内其它中间图由重放 8 pass 覆盖
//     （清值动作复用 `upscaleClearOpsForPass` + 帧 `firstExecution/resetAccumulation`）。
//   · 另见 memory 段：报每帧/窗口显存（实测 `VkMemoryRequirements.allocationSize` 求和；
//     state slot 9 图 + out slot 1 图；与「若存 dloss/dgrad 每帧再 +32 B/像素」对照见文档）。
//
// ## 反锚（`--ablate`）
//
//   none（正锚）/ no-dgrad（K=1 detach 冒充 K=2）/ sign-flip（dgrad 符号反）/
//   self-frame（dgrad 挂到 t 自身）/ next-frame（dgrad 挂到 t+1）/ leak-prewindow
//   （窗口边界不 detach，burn-in 帧多跑一次反向链并累加）。
//
// ## 边界
//
// 只住 tools（dev-only），不 import 渲染图/命令录制/生产 host；SPV 与生产/训练 shader
// 同源（`build/kdx/generated_shaders`），dev seed_add 由夹具用同 #COMMON flags 编 SPV。

export module fsr_own_oracle_tbptt;

import kdxstd;
import file_io;
import kdxglm;
import vkerror;
import upscale_types;
import upscale_params;
import upscale_tables;
import upscale_actions;
import upscale_trainable_params;
import training_compute_push_types_generated;
import training_compute_bindings_generated;
import training_dataset;
import fsr_own_oracle_common;
import fsr_own_oracle_gpu;
import fsr_own_oracle_forward;
import fsr_own_oracle_tbptt_gpu;

namespace Knodax {

/** 单帧窗口结果（`--tbptt` JSON 与 `--train` 读数共用）。 */
export struct TbpttFrameResult {
	float loss = 0.0f;            ///< 本帧 L_t（空间 + 时域）
	float sumSq = 0.0f;           ///< 空间 L2 分子
	float normalizer = 0.0f;      ///< 空间 L2 分母（3WH）
	float nValid = 0.0f;          ///< 时域有效像素数 N_valid
	float temporalMean = 0.0f;    ///< 时域 L1 均值（按 λ 反推）
	float dgradAbsSum = 0.0f;     ///< prev_out dgrad 绝对和（diagnostics/dump 时）
	float dgradMaxAbs = 0.0f;     ///< prev_out dgrad 最大绝对
	bool hasDgradStat = false;    ///< 是否算了 dgrad 统计
	bool replayChecked = false;   ///< 是否核对过状态缓存重放
	bool replayMatch = false;     ///< 重放 out 与原快照逐位一致
	bool temporalActive = false;  ///< 本帧时域项是否激活（窗口内 seq != 0）
	std::array<float, 12> grads{};  ///< 本帧累加的 12 槽 GPU 参数梯度
};

/** 一个 TBPTT 窗口执行结果（前向 + loss + 反向/无梯度评估）。 */
export struct TbpttWindowResult {
	double lossWindow = 0.0;                       ///< Σ_{t∈窗口} L_t
	std::array<float, 12> gradsSum{};              ///< 窗口内按帧序累加的 12 槽梯度
	UpscaleTrainableParamSemanticGrads semantic{}; ///< 6 语义梯度（sharpness 已链式）
	std::array<float, 6> semanticArray{};          ///< 同上，固定序数组
	std::vector<TbpttFrameResult> frames;          ///< 窗口帧结果（按窗口序）
	std::string resultSha;                         ///< 既有 `--tbptt` 口径数字摘要
	bool hasBurninMeta = false;                    ///< 是否捕到 burn-in 末帧元数据
};

/** 训练/诊断会话语义配置（固定窗口/分辨率/消融；每窗口请求只换数据与参数）。 */
export struct TbpttSessionConfig {
	uint32_t device = 0;                         ///< Vulkan 设备序号
	std::string shaderDir = "build/kdx/generated_shaders";
	std::string seedSpv = "build/tbptt_shaders/tbptt_seed_add.comp.spv";
	std::string ablate = "none";                 ///< 反锚名（同 `--tbptt --ablate`）
	std::string fixedPrevOutPath;                ///< 可选固定 prev_out（RAW）
	std::string dumpDir;                         ///< 可选 dump 目录（空 = 不 dump）
	uint32_t window = 2;                         ///< 窗口帧数 K
	uint32_t burnin = 0;                         ///< burn-in 帧数 B
	uint32_t renderW = 0;                        ///< LR render 宽
	uint32_t renderH = 0;                        ///< LR render 高
	uint32_t upscaleW = 0;                       ///< 输出宽
	uint32_t upscaleH = 0;                       ///< 输出高
	bool diagnostics = false;                    ///< 是否回读 dgrad 统计
	bool verifyReplay = false;                   ///< 是否核对状态缓存重放
};

/** 一次窗口执行的请求（`baseFrame` = burn-in 起点；窗口帧 = base+burn-in .. base+burn-in+K-1）。 */
export struct TbpttWindowRequest {
	std::string dataset;                         ///< `gt-dynamic-seq-v1` 数据集目录
	uint32_t baseFrame = 0;                      ///< burn-in 起点帧下标
	float lambda = 0.05f;                        ///< λ_T
	UpscaleTunables tunables{};                  ///< 本窗口参数组（固定 6 语义标量）
	bool computeGradients = true;                ///< false = 仅前向+loss（验证/评估用）
};

/** 连续前向导出的单帧条目（`--train --eval-dump` 的 dev-only 产物）。 */
export struct TbpttSequenceDumpFrame {
	uint32_t idx = 0;      ///< 数据集帧下标（manifest frames 下标）
	std::string file;      ///< 输出文件名（`frame_%04u.bin`，单源 = imgqa seq-metrics pred 口径）
	std::string sha256;    ///< 整份 KDXRAW01 文件 SHA256（两跑确定性对拍用）
};

/** 连续前向导出整序列的结果。 */
export struct TbpttSequenceDumpResult {
	uint32_t frames = 0;
	std::vector<TbpttSequenceDumpFrame> entries;
};

/** 可复用 TBPTT 会话（设备/资源/状态槽/训练管线只建一次；窗口循环复用）。 */
export class TbpttSession {
public:
	TbpttSession();
	~TbpttSession();
	TbpttSession(const TbpttSession&) = delete;
	TbpttSession& operator=(const TbpttSession&) = delete;
	void* impl_ = nullptr;
};

/** 建会话（设备 + 全部前向/训练资源 + 状态槽 K + 管线，只分配一次）。 */
export std::unique_ptr<TbpttSession> createTbpttSession(const TbpttSessionConfig& cfg);

/** 在会话上跑一个窗口（加载数据集帧 → 前向 → loss → 可选反向链）。 */
export TbpttWindowResult runTbpttSessionWindow(TbpttSession& session,
	const TbpttWindowRequest& req);

/**
 * 连续前向整序列并逐帧导出 `upscale_out`（dev-only `--train --eval-dump` 的唯一出口）。
 *
 * 口径：帧 0 reset、后续帧携带 history（与交付单帧静态图连续执行同一前向，非每窗 reset
 * 的窗口片段）；每调用先清回干净初态；每帧输出 = 该帧 8 pass 前向的 `upscaledOutput`
 * 回读，写成 `frame_%04u.bin`（KDXRAW01 `rgba16_sfloat`，输出分辨率；文件名/容器单源 =
 * `tools/imgqa/seq_metrics_io.cpp` 的 pred 口径）。不跑 loss/反向/状态缓存。
 * manifest/输入帧/尺寸不符/写盘失败 = 抛异常（调用方 fail-fast）。
 */
export TbpttSequenceDumpResult runTbpttSessionSequenceDump(TbpttSession& session,
	const std::string& dataset, const UpscaleTunables& tunables, const std::string& dumpDir);

/** 会话显存分配读数 JSON（与 `--tbptt` 的 memory 段同口径）。 */
export std::string tbpttSessionMemoryJson(const TbpttSession& session);

/** 会话 VVL 计数/validation 开关 JSON（`{"validation":..,"errors":..,"warnings":..}`）。 */
export std::string tbpttSessionVvlJson(const TbpttSession& session);

/** 反锚名是否合法（`--tbptt`/`--train` 共用同一清单）。 */
export bool tbpttAblateKnown(std::string_view ablate);

namespace {

constexpr uint32_t kTrainingImageCount = 19u;
enum TrainingImageIndex : uint32_t {
	trGt = 0, trDloss, trLossPartial, trLossReadout, trRcasDinput, trDparamsPartial,
	trDparamsReadout, trAccumPartial, trAccumDmaskLocal, trAccumDlumaLocal, trAccumDmask,
	trAccumDluma, trReactivityPartial, trInstabilityDmask, trPrevOut, trPrevGt,
	trVelocity, trTemporalDiff, trPrevOutDgrad
};

struct TrainingImgSpec {
	const char* name;
	const char* format;
	bool upscaleExtent;
	uint32_t fixedW;
	uint32_t fixedH;
};

constexpr std::array<TrainingImgSpec, kTrainingImageCount> kTrainingImgs{{
	{"training_gt", "rgba32_sfloat", true, 0, 0},
	{"training_dloss", "rgba32_sfloat", true, 0, 0},
	{"training_loss_partial", "rgba32_sfloat", true, 0, 0},
	{"training_loss_readout", "rgba32_sfloat", false, 1, 1},
	{"training_rcas_dinput", "rgba32_sfloat", true, 0, 0},
	{"training_dparams_partial", "rgba32_sfloat", true, 0, 0},
	{"training_dparams_readout", "rgba32_sfloat", false, 3, 1},
	{"training_accum_partial", "rgba32_sfloat", true, 0, 0},
	{"training_accum_dmask_local", "rgba32_sfloat", true, 0, 0},
	{"training_accum_dluma_local", "r32_sfloat", true, 0, 0},
	{"training_accum_dmask", "rgba32_sfloat", false, 0, 0},
	{"training_accum_dluma", "r32_sfloat", false, 0, 0},
	{"training_reactivity_partial", "rgba32_sfloat", false, 0, 0},
	{"training_instability_dmask", "rgba32_sfloat", false, 0, 0},
	{"training_prev_out", "rgba16_sfloat", true, 0, 0},
	{"training_prev_gt", "rgba32_sfloat", true, 0, 0},
	{"training_velocity", "rgba32_sfloat", false, 0, 0},
	{"training_temporal_diff", "rgba32_sfloat", true, 0, 0},
	{"training_prev_out_dgrad", "rgba32_sfloat", true, 0, 0},
}};

constexpr uint32_t kStateSlotCount = 9u;
const char* kStateSlotNames[kStateSlotCount] = {
	"internal_upscaled_1", "internal_upscaled_2", "luma_history_1", "luma_history_2",
	"accumulation_1", "accumulation_2", "luma_1", "luma_2", "new_locks"};

UpscaleBinding stateSlotBinding(uint32_t i)
{
	switch (i) {
	case 0: return UpscaleBinding::internalUpscaledColor1;
	case 1: return UpscaleBinding::internalUpscaledColor2;
	case 2: return UpscaleBinding::lumaHistory1;
	case 3: return UpscaleBinding::lumaHistory2;
	case 4: return UpscaleBinding::accumulation1;
	case 5: return UpscaleBinding::accumulation2;
	case 6: return UpscaleBinding::luma1;
	case 7: return UpscaleBinding::luma2;
	default: return UpscaleBinding::newLocks;
	}
}

struct TbpttSeedAddPush {
	uint32_t width;
	uint32_t height;
	float scaleA;
	float scaleB;
};
static_assert(sizeof(TbpttSeedAddPush) == 16, "TbpttSeedAddPush 必须 16B");

struct TbpttArgs {
	std::string dataset;
	std::string shaderDir = "build/kdx/generated_shaders";
	std::string seedSpv = "build/tbptt_shaders/tbptt_seed_add.comp.spv";
	std::string outJson = "build/training_fixture_tbptt/result.json";
	std::string dumpDir;
	std::string ablate = "none";
	std::string fixedPrevOutPath;
	uint32_t window = 2;
	uint32_t burnin = 0;
	float lambda = 0.05f;
	float sharpness = 0.2f;
	uint32_t device = 0;
	bool diagnostics = false;
	bool verifyReplay = false;
	uint32_t memoryProbeW = 0;
	uint32_t memoryProbeH = 0;
};

struct MemStats {
	uint64_t forwardImages = 0;
	uint64_t forwardBuffers = 0;
	uint64_t trainingImages = 0;
	uint64_t trainingBuffers = 0;
	uint64_t stateSlots = 0;
	uint64_t outSlots = 0;
	uint64_t scratchImages = 0;
	uint64_t dgradCache = 0;
	uint64_t fixedPrevOut = 0;
	uint64_t total() const
	{
		return forwardImages + forwardBuffers + trainingImages + trainingBuffers + stateSlots
			+ outSlots + scratchImages + dgradCache + fixedPrevOut;
	}
};

struct FrameMeta {
	UpscaleFrame frame{};
	bool firstExec = false;
	bool temporalActive = false;
	uint32_t seqIndex = 0;
};

struct FrameResult {
	float loss = 0.0f;
	float sumSq = 0.0f;
	float normalizer = 0.0f;
	float nValid = 0.0f;
	float temporalMean = 0.0f;
	float dgradAbsSum = 0.0f;
	float dgradMaxAbs = 0.0f;
	bool hasDgradStat = false;
	bool replayChecked = false;
	bool replayMatch = false;
	bool temporalActive = false;
	std::array<float, 12> grads{};
};

struct Tbptt {
	TbpttArgs args;
	VkCtx c;
	TbpttGpu g;
	RunState s;
	uint32_t renderW = 0;
	uint32_t renderH = 0;
	uint32_t upscaleW = 0;
	uint32_t upscaleH = 0;
	std::array<Image, kTrainingImageCount> tr{};
	HostBuffer hbGt{};
	HostBuffer hbPrevGt{};
	HostBuffer hbVelocity{};
	HostBuffer hbLossScalar{};
	HostBuffer hbDparams{};
	HostBuffer hbAccum{};
	Image seedImg{};
	Image pendingDgrad{};
	Image zeroImg{};
	Image fixedPrevOut{};
	Image burninOut{};
	std::vector<std::array<Image, kStateSlotCount>> stateSlots;
	std::vector<Image> outSlots;
	std::vector<Image> dgradCache;
	std::vector<FrameMeta> windowMeta;
	FrameMeta burninMeta{};
	bool hasBurninMeta = false;
	MemStats mem;
};

[[noreturn]] void fail(std::string msg)
{
	throw std::runtime_error("fsr_own_tbptt: " + std::move(msg));
}

std::string parseValue(int argc, char** argv, int& i, const std::string& flag)
{
	if (i + 1 >= argc)
		fail("缺参数值: " + flag);
	return argv[++i];
}

TbpttArgs parseArgs(int argc, char** argv)
{
	TbpttArgs a;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		if (arg == "--tbptt") continue;
		else if (arg == "--dataset") a.dataset = parseValue(argc, argv, i, arg);
		else if (arg == "--shader-dir") a.shaderDir = parseValue(argc, argv, i, arg);
		else if (arg == "--seed-spv") a.seedSpv = parseValue(argc, argv, i, arg);
		else if (arg == "--out") a.outJson = parseValue(argc, argv, i, arg);
		else if (arg == "--dump-dir") a.dumpDir = parseValue(argc, argv, i, arg);
		else if (arg == "--ablate") a.ablate = parseValue(argc, argv, i, arg);
		else if (arg == "--fixed-prev-out") a.fixedPrevOutPath = parseValue(argc, argv, i, arg);
		else if (arg == "--window") a.window = static_cast<uint32_t>(std::stoul(parseValue(argc, argv, i, arg)));
		else if (arg == "--burnin") a.burnin = static_cast<uint32_t>(std::stoul(parseValue(argc, argv, i, arg)));
		else if (arg == "--lambda") a.lambda = std::strtof(parseValue(argc, argv, i, arg).c_str(), nullptr);
		else if (arg == "--sharpness") a.sharpness = std::strtof(parseValue(argc, argv, i, arg).c_str(), nullptr);
		else if (arg == "--device") a.device = static_cast<uint32_t>(std::stoul(parseValue(argc, argv, i, arg)));
		else if (arg == "--diagnostics") a.diagnostics = true;
		else if (arg == "--verify-replay") a.verifyReplay = true;
		else if (arg == "--memory-probe") {
			const std::string v = parseValue(argc, argv, i, arg);
			const auto x = v.find('x');
			if (x == std::string::npos) fail("--memory-probe 需 WxH");
			a.memoryProbeW = static_cast<uint32_t>(std::stoul(v.substr(0, x)));
			a.memoryProbeH = static_cast<uint32_t>(std::stoul(v.substr(x + 1)));
		} else {
			fail("未知参数: " + arg);
		}
	}
	if (a.window == 0u) fail("--window 必须 ≥ 1");
	if (a.memoryProbeW == 0u && a.dataset.empty()) fail("缺 --dataset（或 --memory-probe WxH）");
	return a;
}

std::string jf(float v)
{
	char buf[64];
	std::snprintf(buf, sizeof(buf), "%.17g", static_cast<double>(v));
	return std::string(buf);
}
std::string jd(double v)
{
	char buf[64];
	std::snprintf(buf, sizeof(buf), "%.17g", v);
	return std::string(buf);
}

template <class T>
void copyPixels(HostBuffer& hb, const std::vector<T>& pixels, const char* what)
{
	const size_t bytes = pixels.size() * sizeof(T);
	if (bytes != static_cast<size_t>(hb.size))
		fail(std::string{what} + " 字节数不等: " + std::to_string(bytes) + " vs "
			+ std::to_string(hb.size));
	std::memcpy(hb.mapped, pixels.data(), bytes);
}

std::vector<uint8_t> packInputColor(const TrainingInputImage& img)
{
	if (img.channels != 4u)
		fail("color 输入通道数不是 4");
	std::vector<uint8_t> out(static_cast<size_t>(img.width) * img.height * 8);
	const size_t px = static_cast<size_t>(img.width) * img.height;
	for (size_t i = 0; i < px; ++i) {
		for (int ch = 0; ch < 4; ++ch) {
			const uint16_t h = ownFloatToHalf(img.pixels[i * 4 + ch]);
			out[i * 8 + ch * 2] = static_cast<uint8_t>(h & 0xffu);
			out[i * 8 + ch * 2 + 1] = static_cast<uint8_t>(h >> 8);
		}
	}
	return out;
}
std::vector<uint8_t> packInputDepth(const TrainingInputImage& img)
{
	if (img.channels != 1u)
		fail("depth 输入通道数不是 1");
	std::vector<uint8_t> out(static_cast<size_t>(img.width) * img.height * 4);
	std::memcpy(out.data(), img.pixels.data(), out.size());
	return out;
}
std::vector<uint8_t> packInputMotion(const TrainingInputImage& img)
{
	if (img.channels != 4u)
		fail("velocity 输入通道数不是 4");
	std::vector<uint8_t> out(static_cast<size_t>(img.width) * img.height * 4);
	const size_t px = static_cast<size_t>(img.width) * img.height;
	for (size_t i = 0; i < px; ++i) {
		for (int ch = 0; ch < 2; ++ch) {
			const uint16_t h = ownFloatToHalf(img.pixels[i * 4 + ch]);
			out[i * 4 + ch * 2] = static_cast<uint8_t>(h & 0xffu);
			out[i * 4 + ch * 2 + 1] = static_cast<uint8_t>(h >> 8);
		}
	}
	return out;
}

void trackImage(Tbptt& t, Image& im)
{
	t.g.track(im);
}
void trackBuffer(Tbptt& t, HostBuffer& hb)
{
	t.g.track(hb);
}

void makeTrainingImage(Tbptt& t, Image& out, uint32_t w, uint32_t h, const char* format)
{
	createImage(*t.g.c, out, w, h, vkFormatOfTag(format), 1);
	out.tag = format;
	out.bpp = ownFormatBpp(format);
	trackImage(t, out);
}

void makeDeviceCopyImage(Tbptt& t, Image& out, const Image& like, uint64_t& memBucket)
{
	createImage(*t.g.c, out, like.w, like.h, like.fmt, 1);
	out.tag = like.tag;
	out.bpp = like.bpp;
	trackImage(t, out);
	memBucket += out.memBytes;
}

HostBuffer makeTrackedHostBuffer(Tbptt& t, VkDeviceSize bytes, VkBufferUsageFlags usage)
{
	// 不在返回局部上登记（返回后指针悬空）：字段地址由 registerStateBuffers 统一登记。
	return createHostBuffer(*t.g.c, bytes, usage);
}

void initTrainingGpuPipes(Tbptt& t)
{
	VkCtx& c = *t.g.c;
	VkDescriptorPoolSize sizes[4] = {
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8192u},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4096u},
		{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096u},
		{VK_DESCRIPTOR_TYPE_SAMPLER, 2048u}};
	VkDescriptorPoolCreateInfo dpci{};
	dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	dpci.maxSets = 1024u;
	dpci.poolSizeCount = 4u;
	dpci.pPoolSizes = sizes;
	checkVk(vkCreateDescriptorPool(c.device, &dpci, nullptr, &t.g.pool),
		"vkCreateDescriptorPool(tbptt)");
	const auto addGen = [&](const char* key, const char* file, uint32_t pushSize) {
		std::string spv = t.args.shaderDir + "/" + file;
		const std::string suffix = ".slang";
		if (spv.size() > suffix.size() && spv.substr(spv.size() - suffix.size()) == suffix)
			spv = spv.substr(0, spv.size() - suffix.size()) + ".spv";
		t.g.addPipe(key, spv, pushSize, bindRowsFromGenerated(file));
	};
	addGen("upload", "training_gt_upload.comp.slang", sizeof(TrainingGtUploadPush));
	addGen("loss_temporal", "training_loss_temporal.comp.slang",
		sizeof(TrainingLossTemporalPush));
	addGen("loss_reduce", "training_loss_reduce.comp.slang", sizeof(TrainingLossReducePush));
	addGen("temporal_dloss", "training_temporal_dloss.comp.slang",
		sizeof(TrainingTemporalDlossPush));
	addGen("rcas_adjoint", "training_rcas_adjoint.comp.slang", sizeof(TrainingRcasAdjointPush));
	addGen("accum_adjoint", "training_accum_adjoint.comp.slang",
		sizeof(TrainingAccumAdjointPush));
	addGen("accum_lr_adjoint", "training_accum_lr_adjoint.comp.slang",
		sizeof(TrainingAccumLrAdjointPush));
	addGen("instability_adjoint", "training_instability_adjoint.comp.slang",
		sizeof(TrainingInstabilityAdjointPush));
	addGen("reactivity_adjoint", "training_reactivity_adjoint.comp.slang",
		sizeof(TrainingReactivityAdjointPush));
	addGen("dparams_reduce", "training_dparams_reduce.comp.slang",
		sizeof(TrainingDparamsReducePush));
	addGen("prev_out_clear", "training_temporal_prev_out_clear.comp.slang",
		sizeof(TrainingTemporalPrevOutClearPush));
	addGen("prev_out_adjoint", "training_temporal_prev_out_adjoint.comp.slang",
		sizeof(TrainingTemporalPrevOutAdjointPush));
	addGen("prev_out_finalize", "training_temporal_prev_out_finalize.comp.slang",
		sizeof(TrainingTemporalPrevOutFinalizePush));
	std::vector<BindRow> seedRows;
	seedRows.push_back(makeBindRow("g_a", 0, true, false));
	seedRows.push_back(makeBindRow("g_b", 1, true, false));
	seedRows.push_back(makeBindRow("g_out", 2, false, true));
	t.g.addPipe("seed_add", t.args.seedSpv, sizeof(TbpttSeedAddPush), std::move(seedRows));
}

void initTrainingImages(Tbptt& t)
{
	for (uint32_t i = 0; i < kTrainingImageCount; ++i) {
		const auto& spec = kTrainingImgs[i];
		uint32_t w = spec.upscaleExtent ? t.upscaleW : t.renderW;
		uint32_t h = spec.upscaleExtent ? t.upscaleH : t.renderH;
		if (spec.fixedW != 0u) {
			w = spec.fixedW;
			h = spec.fixedH;
		}
		makeTrainingImage(t, t.tr[i], w, h, spec.format);
		t.mem.trainingImages += t.tr[i].memBytes;
	}
}

void initTrainingBuffers(Tbptt& t)
{
	const VkDeviceSize upBytes = VkDeviceSize(t.upscaleW) * t.upscaleH * 16u;
	const VkDeviceSize renderBytes = VkDeviceSize(t.renderW) * t.renderH * 16u;
	t.hbGt = makeTrackedHostBuffer(t, upBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
	t.hbPrevGt = makeTrackedHostBuffer(t, upBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
	t.hbVelocity = makeTrackedHostBuffer(t, renderBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
	t.hbLossScalar
		= makeTrackedHostBuffer(t, 16u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
	t.hbDparams = makeTrackedHostBuffer(t, static_cast<VkDeviceSize>(upscaleTrainableParamGradsBytes()),
		VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
	t.hbAccum = makeTrackedHostBuffer(t, VkDeviceSize(t.upscaleW) * t.upscaleH * 24u,
		VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
	for (const HostBuffer* hb : {&t.hbGt, &t.hbPrevGt, &t.hbVelocity, &t.hbLossScalar,
			 &t.hbDparams, &t.hbAccum})
		t.mem.trainingBuffers += hb->memBytes;
}

void initStateCache(Tbptt& t)
{
	const uint32_t k = t.args.window;
	t.stateSlots.resize(k);
	for (uint32_t i = 0; i < k; ++i) {
		for (uint32_t s = 0; s < kStateSlotCount; ++s) {
			const int32_t rid = static_cast<int32_t>(stateSlotBinding(s));
			const Image& src = t.s.images[static_cast<size_t>(rid)];
			makeDeviceCopyImage(t, t.stateSlots[i][s], src, t.mem.stateSlots);
		}
	}
	t.outSlots.resize(k);
	const Image& outRef = t.s.images[static_cast<size_t>(UpscaleBinding::upscaledOutput)];
	for (uint32_t i = 0; i < k; ++i)
		makeDeviceCopyImage(t, t.outSlots[i], outRef, t.mem.outSlots);
	if (t.args.burnin > 0u)
		makeDeviceCopyImage(t, t.burninOut, outRef, t.mem.outSlots);
	if (!t.args.fixedPrevOutPath.empty())
		makeDeviceCopyImage(t, t.fixedPrevOut, outRef, t.mem.fixedPrevOut);
}

void initScratchImages(Tbptt& t)
{
	const Image& dlossLike = t.tr[trDloss];
	makeDeviceCopyImage(t, t.seedImg, dlossLike, t.mem.scratchImages);
	makeDeviceCopyImage(t, t.pendingDgrad, dlossLike, t.mem.scratchImages);
	makeDeviceCopyImage(t, t.zeroImg, dlossLike, t.mem.scratchImages);
}

void destroyTbptt(Tbptt& t)
{
	if (t.g.c != nullptr)
		destroyTbpttGpu(t.g);
	const auto destroyImg = [&](Image& im) {
		if (im.image != VK_NULL_HANDLE) destroyImage(t.c, im);
	};
	for (auto& im : t.tr) destroyImg(im);
	destroyImg(t.seedImg);
	destroyImg(t.pendingDgrad);
	destroyImg(t.zeroImg);
	destroyImg(t.fixedPrevOut);
	destroyImg(t.burninOut);
	for (auto& slot : t.stateSlots)
		for (auto& im : slot)
			destroyImg(im);
	for (auto& im : t.outSlots) destroyImg(im);
	for (auto& im : t.dgradCache) destroyImg(im);
	destroyRunState(t.c, t.s);
	destroyHostBuffer(t.c, t.hbGt);
	destroyHostBuffer(t.c, t.hbPrevGt);
	destroyHostBuffer(t.c, t.hbVelocity);
	destroyHostBuffer(t.c, t.hbLossScalar);
	destroyHostBuffer(t.c, t.hbDparams);
	destroyHostBuffer(t.c, t.hbAccum);
}

UpscaleDispatchDesc makeTbpttDispatch(uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh,
	bool reset)
{
	UpscaleDispatchDesc d{};
	d.jitterOffset[0] = 0.25f;
	d.jitterOffset[1] = -0.25f;
	d.motionVectorScale[0] = 1.0f;
	d.motionVectorScale[1] = 1.0f;
	d.frameTimeDelta = 16.6f;
	d.preExposure = 1.0f;
	d.cameraNear = 0.1f;
	d.cameraFar = 1000.0f;
	d.cameraFovAngleVertical = 1.0f;
	d.viewSpaceToMetersFactor = 0.0f;
	d.renderSize = UpscaleExtent{rw, rh};
	d.upscaleSize = UpscaleExtent{ow, oh};
	d.flags = 0u;
	d.reset = reset;
	return d;
}

void barrierSubmit(Tbptt& t)
{
	submitOne(t.c, [&](VkCommandBuffer cb) { t.g.barrierAll(cb); });
}

void writeTrainableParams(Tbptt& t, const UpscaleFrame& frame)
{
	const UpscaleTrainableParams params = upscaleTrainableParamsFromFrame(frame);
	std::memcpy(t.s.trainableParams.mapped, &params,
		static_cast<size_t>(upscaleTrainableParamsBytes()));
}

void uploadForwardInputs(Tbptt& t, const TrainingInputFrame& in)
{
	const auto colorBytes = packInputColor(in.color);
	const auto depthBytes = packInputDepth(in.depth);
	const auto motionBytes = packInputMotion(in.velocity);
	uploadImage(t.c, t.s.colorImg, colorBytes);
	uploadImage(t.c, t.s.depthImg, depthBytes);
	uploadImage(t.c, t.s.motionImg, motionBytes);
}

void runForward8(Tbptt& t, const UpscaleFrame& frame, bool firstExec)
{
	FrameGpu fg = buildFrameGpu(t.s, frame, t.args.shaderDir);
	try {
		for (size_t p = 0; p < kUpscalePassCount; ++p) {
			const UpscalePass pass = static_cast<UpscalePass>(p);
			const auto ops = upscaleClearOpsForPass(pass, frame.parity, firstExec,
				frame.resetAccumulation, false);
			issueClears(t.s, ops);
			dispatchOnePass(t.s, fg.passes[p], pass, frame, frame.dispatch[p]);
		}
	} catch (...) {
		destroyFrameGpu(t.c, fg);
		throw;
	}
	destroyFrameGpu(t.c, fg);
}

void uploadGtImage(Tbptt& t, HostBuffer& src, Image& dst)
{
	BindList binds;
	binds.buffer("g_gtBuffer", src).image("g_gtImage", dst);
	const TrainingGtUploadPush push{.width = dst.w, .height = dst.h};
	t.g.dispatch(t.g.pipe("upload"), binds, &push, (dst.w + 7u) / 8u, (dst.h + 7u) / 8u, 1u);
}

TrainingAccumAdjointPush makeAccumAdjointPush(const UpscaleFrame& f, uint32_t w, uint32_t h)
{
	const auto& c = f.constants;
	return {.width = w, .height = h, .renderSize = {c.renderSize[0], c.renderSize[1]},
		.upscaleSize = {c.upscaleSize[0], c.upscaleSize[1]},
		.previousFrameUpscaleSize = {c.previousFrameUpscaleSize[0],
			c.previousFrameUpscaleSize[1]},
		.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
		.downscaleFactor = {c.downscaleFactor[0], c.downscaleFactor[1]},
		.deltaPreExposure = c.deltaPreExposure, .frameIndex = c.frameIndex,
		.jitterPhaseCount = c.jitterPhaseCount};
}
TrainingAccumLrAdjointPush makeAccumLrPush(const UpscaleFrame& f, uint32_t w, uint32_t h)
{
	const auto& c = f.constants;
	return {.width = w, .height = h, .renderSize = {c.renderSize[0], c.renderSize[1]},
		.upscaleSize = {c.upscaleSize[0], c.upscaleSize[1]},
		.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]}};
}
TrainingInstabilityAdjointPush makeInstabilityPush(const UpscaleFrame& f, uint32_t w, uint32_t h)
{
	const auto& c = f.constants;
	return {.width = w, .height = h, .renderSize = {c.renderSize[0], c.renderSize[1]},
		.previousFrameRenderSize = {c.previousFrameRenderSize[0], c.previousFrameRenderSize[1]},
		.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
		.previousFrameJitterOffset = {c.previousFrameJitterOffset[0],
			c.previousFrameJitterOffset[1]},
		.deltaPreExposure = c.deltaPreExposure};
}
TrainingReactivityAdjointPush makeReactivityPush(const UpscaleFrame& f, uint32_t w, uint32_t h)
{
	const auto& c = f.constants;
	return {.width = w, .height = h, .renderSize = {c.renderSize[0], c.renderSize[1]},
		.previousFrameRenderSize = {c.previousFrameRenderSize[0], c.previousFrameRenderSize[1]},
		.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
		.deviceToViewDepth = {c.deviceToViewDepth[0], c.deviceToViewDepth[1],
			c.deviceToViewDepth[2], c.deviceToViewDepth[3]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
		.viewSpaceToMetersFactor = c.viewSpaceToMetersFactor};
}

std::array<float, 4> runLossReduce(Tbptt& t, const FrameMeta& fm)
{
	BindList binds;
	binds.image("g_lossPartial", t.tr[trLossPartial])
		.buffer("g_lossScalar", t.hbLossScalar)
		.image("g_lossReadout", t.tr[trLossReadout]);
	const TrainingLossReducePush push{.width = t.upscaleW, .height = t.upscaleH,
		.temporalActive = fm.temporalActive ? 1u : 0u, .temporalWeight = t.args.lambda};
	t.g.dispatch(t.g.pipe("loss_reduce"), binds, &push, 1u, 1u, 1u);
	const auto bytes = readBackMip(t.c, t.tr[trLossReadout], 0);
	if (bytes.size() != 16u)
		fail("training_loss_readout 字节数 != 16");
	std::array<float, 4> ro{};
	std::memcpy(ro.data(), bytes.data(), 16);
	return ro;
}

void runDgradPasses(Tbptt& t, const FrameMeta& fm, Image& dgradDest)
{
	BindList clearBinds;
	clearBinds.buffer("g_accum", t.hbAccum);
	const TrainingTemporalPrevOutClearPush clearPush{.width = t.upscaleW,
		.height = t.upscaleH};
	t.g.dispatch(t.g.pipe("prev_out_clear"), clearBinds, &clearPush, (t.upscaleW + 15u) / 16u,
		(t.upscaleH + 15u) / 16u, 1u);

	BindList adjBinds;
	adjBinds.image("g_temporalDiff", t.tr[trTemporalDiff])
		.image("g_velocity", t.tr[trVelocity])
		.image("g_lossReadout", t.tr[trLossReadout])
		.buffer("g_accum", t.hbAccum);
	const TrainingTemporalPrevOutAdjointPush adjPush{.width = t.upscaleW,
		.height = t.upscaleH, .velocityWidth = t.renderW, .velocityHeight = t.renderH,
		.temporalActive = fm.temporalActive ? 1u : 0u, .temporalWeight = t.args.lambda};
	t.g.dispatch(t.g.pipe("prev_out_adjoint"), adjBinds, &adjPush,
		(t.upscaleW + 15u) / 16u, (t.upscaleH + 15u) / 16u, 1u);

	BindList finBinds;
	finBinds.buffer("g_accum", t.hbAccum)
		.image("g_lossReadout", t.tr[trLossReadout])
		.image("g_dgrad", dgradDest);
	const TrainingTemporalPrevOutFinalizePush finPush{.width = t.upscaleW,
		.height = t.upscaleH, .temporalActive = fm.temporalActive ? 1u : 0u,
		.temporalWeight = t.args.lambda};
	t.g.dispatch(t.g.pipe("prev_out_finalize"), finBinds, &finPush, (t.upscaleW + 15u) / 16u,
		(t.upscaleH + 15u) / 16u, 1u);
}

struct LossRunOut {
	std::array<float, 4> readout{};
};

/** 上传当前/上一帧 GT 与 velocity 到训练图（loss 与 dloss 共用）。 */
void uploadLossInputs(Tbptt& t, const TrainingGtImage& gt, const TrainingGtImage& prevGt,
	const TrainingInputFrame& in)
{
	copyPixels(t.hbGt, gt.pixels, "training_gt_buffer");
	copyPixels(t.hbPrevGt, prevGt.pixels, "training_prev_gt_buffer");
	copyPixels(t.hbVelocity, in.velocity.pixels, "training_velocity_buffer");
	uploadGtImage(t, t.hbGt, t.tr[trGt]);
	uploadGtImage(t, t.hbPrevGt, t.tr[trPrevGt]);
	uploadGtImage(t, t.hbVelocity, t.tr[trVelocity]);
}

/** 帧 fm 的 loss 计算（loss_temporal + loss_reduce；不产 dloss/dgrad）。 */
LossRunOut runLossOnly(Tbptt& t, const FrameMeta& fm, const Image& prevOutImg,
	const TrainingGtImage& gt, const TrainingGtImage& prevGt, const TrainingInputFrame& in)
{
	LossRunOut out;
	uploadLossInputs(t, gt, prevGt, in);
	{
		BindList binds;
		binds.image("g_upscaleOut", t.outSlots[fm.seqIndex - t.args.burnin])
			.image("g_gtImg", t.tr[trGt])
			.image("g_prevOut", prevOutImg)
			.image("g_prevGt", t.tr[trPrevGt])
			.image("g_velocity", t.tr[trVelocity])
			.image("g_lossPartial", t.tr[trLossPartial])
			.image("g_temporalDiff", t.tr[trTemporalDiff]);
		const TrainingLossTemporalPush push{.width = t.upscaleW, .height = t.upscaleH,
			.velocityWidth = t.renderW, .velocityHeight = t.renderH,
			.temporalActive = fm.temporalActive ? 1u : 0u};
		t.g.dispatch(t.g.pipe("loss_temporal"), binds, &push, (t.upscaleW + 15u) / 16u,
			(t.upscaleH + 15u) / 16u, 1u);
	}
	out.readout = runLossReduce(t, fm);
	return out;
}

/** 跑帧 fm 的 loss + dloss + prev-out dgrad；seed 组合另做（调用方决定 dgrad 目标图）。 */
LossRunOut runLossAndDgrad(Tbptt& t, const FrameMeta& fm, const Image& prevOutImg,
	const TrainingGtImage& gt, const TrainingGtImage& prevGt, const TrainingInputFrame& in,
	Image& dgradDest)
{
	LossRunOut out;
	uploadLossInputs(t, gt, prevGt, in);
	{
		BindList binds;
		binds.image("g_upscaleOut", t.outSlots[fm.seqIndex - t.args.burnin])
			.image("g_gtImg", t.tr[trGt])
			.image("g_prevOut", prevOutImg)
			.image("g_prevGt", t.tr[trPrevGt])
			.image("g_velocity", t.tr[trVelocity])
			.image("g_lossPartial", t.tr[trLossPartial])
			.image("g_temporalDiff", t.tr[trTemporalDiff]);
		const TrainingLossTemporalPush push{.width = t.upscaleW, .height = t.upscaleH,
			.velocityWidth = t.renderW, .velocityHeight = t.renderH,
			.temporalActive = fm.temporalActive ? 1u : 0u};
		t.g.dispatch(t.g.pipe("loss_temporal"), binds, &push, (t.upscaleW + 15u) / 16u,
			(t.upscaleH + 15u) / 16u, 1u);
	}
	out.readout = runLossReduce(t, fm);
	{
		BindList binds;
		binds.image("g_upscaleOut", t.outSlots[fm.seqIndex - t.args.burnin])
			.image("g_gtImg", t.tr[trGt])
			.image("g_temporalDiff", t.tr[trTemporalDiff])
			.image("g_lossReadout", t.tr[trLossReadout])
			.image("g_dloss", t.tr[trDloss]);
		const TrainingTemporalDlossPush push{.width = t.upscaleW, .height = t.upscaleH,
			.temporalActive = fm.temporalActive ? 1u : 0u, .temporalWeight = t.args.lambda};
		t.g.dispatch(t.g.pipe("temporal_dloss"), binds, &push, (t.upscaleW + 15u) / 16u,
			(t.upscaleH + 15u) / 16u, 1u);
	}
	runDgradPasses(t, fm, dgradDest);
	return out;
}

void runSeedAdd(Tbptt& t, const Image& a, const Image& b, float scaleA, float scaleB)
{
	BindList binds;
	binds.image("g_a", a).image("g_b", b).image("g_out", t.seedImg);
	const TbpttSeedAddPush push{.width = t.upscaleW, .height = t.upscaleH,
		.scaleA = scaleA, .scaleB = scaleB};
	t.g.dispatch(t.g.pipe("seed_add"), binds, &push, (t.upscaleW + 15u) / 16u,
		(t.upscaleH + 15u) / 16u, 1u);
}

void restoreStateSlot(Tbptt& t, uint32_t slot)
{
	for (uint32_t s = 0; s < kStateSlotCount; ++s) {
		const int32_t rid = static_cast<int32_t>(stateSlotBinding(s));
		t.g.copyImage(t.s.images[static_cast<size_t>(rid)], t.stateSlots[slot][s]);
	}
}

std::array<float, 12> runReverseChain(Tbptt& t, const FrameMeta& fm, const Image& seed)
{
	uint32_t mipDummy = 0;
	Image* rcasInput = resolveFixtureImage(t.s, UpscaleBinding::internalUpscaledColor, false,
		fm.frame.parity, mipDummy);
	Image* historyInternal = resolveFixtureImage(t.s, UpscaleBinding::internalUpscaledColor,
		true, fm.frame.parity, mipDummy);
	Image* lumaHistorySrv = resolveFixtureImage(t.s, UpscaleBinding::lumaHistory, true,
		fm.frame.parity, mipDummy);
	Image* currentLuma = resolveFixtureImage(t.s, UpscaleBinding::currentLuma, true,
		fm.frame.parity, mipDummy);
	Image* accumulationSrv = resolveFixtureImage(t.s, UpscaleBinding::accumulation, true,
		fm.frame.parity, mipDummy);
	Image& defaultExposure = t.s.images[static_cast<size_t>(UpscaleBinding::defaultExposure)];
	Image& defaultReactive
		= t.s.images[static_cast<size_t>(UpscaleBinding::defaultReactivityMask)];
	Image& dilatedReactive
		= t.s.images[static_cast<size_t>(UpscaleBinding::dilatedReactiveMasks)];
	Image& dilatedMotion
		= t.s.images[static_cast<size_t>(UpscaleBinding::dilatedMotionVectors)];
	Image& farthestDepthMip1
		= t.s.images[static_cast<size_t>(UpscaleBinding::farthestDepthMip1)];
	Image& lumaInstabilityImg
		= t.s.images[static_cast<size_t>(UpscaleBinding::intermediateFp16x1)];
	Image& reconPrevDepth
		= t.s.images[static_cast<size_t>(UpscaleBinding::reconstructedPrevNearestDepth)];
	Image& dilatedDepth = t.s.images[static_cast<size_t>(UpscaleBinding::dilatedDepth)];
	Image& shadingChange = t.s.images[static_cast<size_t>(UpscaleBinding::shadingChange)];

	{
		BindList binds;
		binds.image("g_inputExposure", defaultExposure)
			.image("g_rcasInput", *rcasInput)
			.image("g_dloss", seed)
			.image("g_dAdjoint", t.tr[trRcasDinput])
			.image("g_dparamsPartial", t.tr[trDparamsPartial])
			.buffer("g_trainableParams", t.s.trainableParams);
		const TrainingRcasAdjointPush push{.width = t.upscaleW, .height = t.upscaleH};
		t.g.dispatch(t.g.pipe("rcas_adjoint"), binds, &push, (t.upscaleW + 15u) / 16u,
			(t.upscaleH + 15u) / 16u, 1u);
	}
	{
		BindList binds;
		binds.image("g_inputExposure", defaultExposure)
			.image("g_dilatedReactiveMasks", dilatedReactive)
			.image("g_dilatedMotionVectors", dilatedMotion)
			.image("g_historyInternal", *historyInternal)
			.image("g_farthestDepthMip1", farthestDepthMip1)
			.image("g_lumaInstability", lumaInstabilityImg)
			.image("g_inputColor", t.s.colorImg)
			.image("g_dseed", t.tr[trRcasDinput])
			.image("g_accumPartial", t.tr[trAccumPartial])
			.sampler("g_linearClampSampler", t.s.linearSampler)
			.buffer("g_trainableParams", t.s.trainableParams)
			.image("g_dmaskLocal", t.tr[trAccumDmaskLocal])
			.image("g_dlumaLocal", t.tr[trAccumDlumaLocal]);
		const auto push = makeAccumAdjointPush(fm.frame, t.upscaleW, t.upscaleH);
		t.g.dispatch(t.g.pipe("accum_adjoint"), binds, &push, (t.upscaleW + 15u) / 16u,
			(t.upscaleH + 15u) / 16u, 1u);
	}
	{
		BindList binds;
		binds.image("g_dmaskLocal", t.tr[trAccumDmaskLocal])
			.image("g_dlumaLocal", t.tr[trAccumDlumaLocal])
			.image("g_dmask", t.tr[trAccumDmask])
			.image("g_dluma", t.tr[trAccumDluma]);
		const auto push = makeAccumLrPush(fm.frame, t.renderW, t.renderH);
		t.g.dispatch(t.g.pipe("accum_lr_adjoint"), binds, &push, (t.renderW + 7u) / 8u,
			(t.renderH + 7u) / 8u, 1u);
	}
	{
		BindList binds;
		binds.image("g_inputExposure", defaultExposure)
			.image("g_dilatedReactiveMasks", dilatedReactive)
			.image("g_dilatedMotionVectors", dilatedMotion)
			.image("g_lumaHistorySrv", *lumaHistorySrv)
			.image("g_currentLuma", *currentLuma)
			.image("g_dseed", t.tr[trAccumDluma])
			.image("g_dmask", t.tr[trInstabilityDmask])
			.sampler("g_linearClampSampler", t.s.linearSampler);
		const auto push = makeInstabilityPush(fm.frame, t.renderW, t.renderH);
		t.g.dispatch(t.g.pipe("instability_adjoint"), binds, &push, (t.renderW + 7u) / 8u,
			(t.renderH + 7u) / 8u, 1u);
	}
	{
		BindList binds;
		binds.image("g_accumDmask", t.tr[trAccumDmask])
			.image("g_inputReactiveMask", defaultReactive)
			.image("g_reconstructedPrevNearestDepth", reconPrevDepth)
			.image("g_dilatedMotionVectors", dilatedMotion)
			.image("g_dilatedDepth", dilatedDepth)
			.image("g_shadingChange", shadingChange)
			.image("g_accumulationSrv", *accumulationSrv)
			.image("g_reactivityPartial", t.tr[trReactivityPartial])
			.sampler("g_linearClampSampler", t.s.linearSampler)
			.buffer("g_trainableParams", t.s.trainableParams)
			.image("g_instabilityDmask", t.tr[trInstabilityDmask]);
		const auto push = makeReactivityPush(fm.frame, t.renderW, t.renderH);
		t.g.dispatch(t.g.pipe("reactivity_adjoint"), binds, &push, (t.renderW + 15u) / 16u,
			(t.renderH + 15u) / 16u, 1u);
	}
	{
		BindList binds;
		binds.image("g_dparamsPartial", t.tr[trDparamsPartial])
			.buffer("g_dparams", t.hbDparams)
			.image("g_dparamsReadout", t.tr[trDparamsReadout])
			.image("g_accumPartial", t.tr[trAccumPartial])
			.image("g_reactivityPartial", t.tr[trReactivityPartial]);
		const TrainingDparamsReducePush push{.width = t.upscaleW, .height = t.upscaleH,
			.renderWidth = t.renderW, .renderHeight = t.renderH};
		t.g.dispatch(t.g.pipe("dparams_reduce"), binds, &push, 1u, 1u, 1u);
	}
	const auto bytes = readBackMip(t.c, t.tr[trDparamsReadout], 0);
	if (bytes.size() != 48u)
		fail("training_dparams_readout 字节数 != 48");
	std::array<float, 12> readout{};
	std::memcpy(readout.data(), bytes.data(), 48);
	const auto fromReadout = upscaleTrainableParamGradsFromReadout(readout);
	UpscaleTrainableParamGrads fromBuffer{};
	if (t.hbDparams.size < sizeof(fromBuffer))
		fail("training_dparams buffer 太小");
	std::memcpy(&fromBuffer, t.hbDparams.mapped, sizeof(fromBuffer));
	if (!upscaleTrainableParamGradsEqual(fromReadout, fromBuffer))
		fail("training_dparams buffer 与 readout 镜像不一致");
	return readout;
}

void computeDgradStats(Tbptt& t, FrameResult& res, const Image& img, uint32_t frameIdx,
	bool dump)
{
	if (!t.args.diagnostics && !dump)
		return;
	auto bytes = readBackMip(t.c, img, 0);
	const size_t n = static_cast<size_t>(img.w) * img.h * 4;
	if (bytes.size() != n * 4u)
		fail("dgrad 回读字节数不符");
	double absSum = 0.0;
	float maxAbs = 0.0f;
	const auto* f = reinterpret_cast<const float*>(bytes.data());
	for (size_t i = 0; i < n; ++i) {
		const float v = f[i];
		if (!std::isfinite(v))
			fail("dgrad 回读出现非有限值");
		absSum += std::fabs(static_cast<double>(v));
		maxAbs = std::max(maxAbs, std::fabs(v));
	}
	res.dgradAbsSum = static_cast<float>(absSum);
	res.dgradMaxAbs = maxAbs;
	res.hasDgradStat = true;
	if (dump && !t.args.dumpDir.empty()) {
		const auto raw = encodeOwnRaw(img.w, img.h, "rgba32_sfloat", 16, bytes.data(),
			bytes.size());
		(void)file_io::writeBytes(std::filesystem::path(t.args.dumpDir)
				/ ("dgrad_" + std::to_string(frameIdx) + ".bin"),
			raw);
	}
}

void dumpOutFrame(Tbptt& t, uint32_t frameIdx, const Image& img, const char* prefix)
{
	if (t.args.dumpDir.empty())
		return;
	const auto bytes = readBackMip(t.c, img, 0);
	const auto raw = encodeOwnRaw(img.w, img.h, "rgba16_sfloat", 8, bytes.data(), bytes.size());
	(void)file_io::writeBytes(std::filesystem::path(t.args.dumpDir)
			/ (std::string{prefix} + "_" + std::to_string(frameIdx) + ".bin"),
		raw);
}

bool verifyReplayOut(Tbptt& t, const Image& outSlot)
{
	const auto a = readBackMip(t.c, t.s.images[static_cast<size_t>(UpscaleBinding::upscaledOutput)], 0);
	const auto b = readBackMip(t.c, outSlot, 0);
	return a == b;
}

std::array<float, 12> sumGrads(const std::vector<FrameResult>& results)
{
	std::array<float, 12> sum{};
	for (const auto& r : results)
		for (size_t j = 0; j < 12; ++j)
			sum[j] += r.grads[j];
	return sum;
}

UpscaleTrainableParams paramsForFrame(const FrameMeta& fm)
{
	return upscaleTrainableParamsFromFrame(fm.frame);
}

void addDigest(std::vector<uint8_t>& out, float v)
{
	const uint32_t u = std::bit_cast<uint32_t>(v);
	for (int i = 0; i < 4; ++i)
		out.push_back(static_cast<uint8_t>((u >> (8 * i)) & 0xffu));
}

void registerStateBuffers(Tbptt& t)
{
	for (auto& im : t.tr) trackImage(t, im);
	trackBuffer(t, t.hbGt);
	trackBuffer(t, t.hbPrevGt);
	trackBuffer(t, t.hbVelocity);
	trackBuffer(t, t.hbLossScalar);
	trackBuffer(t, t.hbDparams);
	trackBuffer(t, t.hbAccum);
	trackBuffer(t, t.s.trainableParams);
	for (auto& im : t.s.images) trackImage(t, im);
	trackImage(t, t.s.colorImg);
	trackImage(t, t.s.depthImg);
	trackImage(t, t.s.motionImg);
	for (auto& slot : t.stateSlots)
		for (auto& im : slot) trackImage(t, im);
	for (auto& im : t.outSlots) trackImage(t, im);
	trackImage(t, t.burninOut);
	trackImage(t, t.fixedPrevOut);
	trackImage(t, t.seedImg);
	trackImage(t, t.pendingDgrad);
	trackImage(t, t.zeroImg);
}

void setupTbpttBase(Tbptt& t, uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh)
{
	t.s.c = &t.c;
	t.renderW = rw;
	t.renderH = rh;
	t.upscaleW = ow;
	t.upscaleH = oh;
	initRunStateImages(t.s, rw, rh, ow, oh);
	initRunStateInputs(t.s, rw, rh);
	t.s.linearSampler = createVendorLinearClampSampler(t.c);
	t.s.trainableParams = createHostBuffer(t.c, static_cast<VkDeviceSize>(upscaleTrainableParamsBytes()),
		VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
	for (const auto& im : t.s.images) t.mem.forwardImages += im.memBytes;
	t.mem.forwardImages += t.s.colorImg.memBytes + t.s.depthImg.memBytes
		+ t.s.motionImg.memBytes;
	t.mem.forwardBuffers += t.s.trainableParams.memBytes;
	initTrainingImages(t);
	initTrainingBuffers(t);
	initStateCache(t);
	initScratchImages(t);
	registerStateBuffers(t);
}

std::string memoryJson(const Tbptt& t)
{
	std::string s = "{";
	s += "\"render\": [" + std::to_string(t.renderW) + ", " + std::to_string(t.renderH) + "], ";
	s += "\"upscale\": [" + std::to_string(t.upscaleW) + ", " + std::to_string(t.upscaleH)
		+ "], ";
	s += "\"window\": " + std::to_string(t.args.window) + ", ";
	s += "\"burnin\": " + std::to_string(t.args.burnin) + ", ";
	s += "\"stateSlotCountPerFrame\": " + std::to_string(kStateSlotCount) + ", ";
	uint64_t statePerFrame = 0;
	if (!t.stateSlots.empty())
		for (const auto& im : t.stateSlots[0]) statePerFrame += im.memBytes;
	uint64_t outPerFrame = t.outSlots.empty() ? 0 : t.outSlots[0].memBytes;
	s += "\"stateSlotNames\": [";
	for (uint32_t i = 0; i < kStateSlotCount; ++i) {
		if (i) s += ", ";
		s += ownJsonStr(kStateSlotNames[i]);
	}
	s += "], ";
	s += "\"stateSlotPerFrameBytes\": " + std::to_string(statePerFrame) + ", ";
	s += "\"outSlotPerFrameBytes\": " + std::to_string(outPerFrame) + ", ";
	s += "\"perFrameCacheBytes\": " + std::to_string(statePerFrame + outPerFrame) + ", ";
	s += "\"stateSlotsTotalBytes\": " + std::to_string(t.mem.stateSlots) + ", ";
	s += "\"outSlotsTotalBytes\": " + std::to_string(t.mem.outSlots) + ", ";
	s += "\"windowCacheBytes\": "
		+ std::to_string(t.mem.stateSlots + t.mem.outSlots) + ", ";
	s += "\"forwardImagesBytes\": " + std::to_string(t.mem.forwardImages) + ", ";
	s += "\"forwardBuffersBytes\": " + std::to_string(t.mem.forwardBuffers) + ", ";
	s += "\"trainingImagesBytes\": " + std::to_string(t.mem.trainingImages) + ", ";
	s += "\"trainingBuffersBytes\": " + std::to_string(t.mem.trainingBuffers) + ", ";
	s += "\"scratchImagesBytes\": " + std::to_string(t.mem.scratchImages) + ", ";
	s += "\"dgradCacheBytes\": " + std::to_string(t.mem.dgradCache) + ", ";
	s += "\"fixedPrevOutBytes\": " + std::to_string(t.mem.fixedPrevOut) + ", ";
	s += "\"totalAllocatedBytes\": " + std::to_string(t.mem.total()) + ", ";
	s += "\"assumption\": "
		+ ownJsonStr("按实际 VkImage/VkBuffer VkMemoryRequirements.allocationSize 求和；"
					 "render_scale=1.0（render 网格 = 输出网格，与既有训练夹具口径一致）；"
					 "state slot = internal_upscaled_1/2 + luma_history_1/2 + accumulation_1/2 "
					 "+ luma_1/2 + new_locks（9 图/帧）；out slot = 1 枚 rgba16 输出分辨率快照；"
					 "不含驱动内部开销/描述符堆；若把 dloss+dgrad 也按帧缓存则每帧再 +32 B/输出像素")
		+ "}";
	return s;
}

bool isKnownAblateName(std::string_view ablate)
{
	return ablate == "none" || ablate == "no-dgrad" || ablate == "sign-flip"
		|| ablate == "self-frame" || ablate == "next-frame"
		|| ablate == "leak-prewindow" || ablate == "wrong-state-slot"
		|| ablate == "no-restore" || ablate == "half-dloss";
}

/** 会话建好后固定下来的资源（设备 + 前向/训练资源 + 状态槽 + 训练管线）。 */
void setupTbpttRun(Tbptt& t, const TbpttSessionConfig& cfg)
{
	if (!isKnownAblateName(cfg.ablate))
		fail("未知 --ablate: " + cfg.ablate);
	if (cfg.window == 0u)
		fail("window 必须 ≥ 1");
	if (cfg.renderW == 0u || cfg.renderH == 0u || cfg.upscaleW == 0u || cfg.upscaleH == 0u)
		fail("render/upscale 尺寸必须非零");
	t.args.shaderDir = cfg.shaderDir;
	t.args.seedSpv = cfg.seedSpv;
	t.args.ablate = cfg.ablate;
	t.args.fixedPrevOutPath = cfg.fixedPrevOutPath;
	t.args.dumpDir = cfg.dumpDir;
	t.args.window = cfg.window;
	t.args.burnin = cfg.burnin;
	t.args.diagnostics = cfg.diagnostics;
	t.args.verifyReplay = cfg.verifyReplay;
	t.g.c = &t.c;
	createDeviceContext(t.c, cfg.device);
	t.g.c = &t.c;
	setupTbpttBase(t, cfg.renderW, cfg.renderH, cfg.upscaleW, cfg.upscaleH);
	clearAllResources(t.s);
	initTrainingGpuPipes(t);
	if (!cfg.dumpDir.empty()) {
		std::error_code ec;
		std::filesystem::create_directories(cfg.dumpDir, ec);
	}
	if (!cfg.fixedPrevOutPath.empty()) {
		auto bytes = file_io::readBytes(std::filesystem::path(cfg.fixedPrevOutPath));
		if (!bytes)
			fail("读不到 --fixed-prev-out: " + cfg.fixedPrevOutPath);
		const auto raw = parseOwnRaw(bytes->data(), bytes->size(), cfg.fixedPrevOutPath);
		if (raw.format != "rgba16_sfloat" || raw.width != t.upscaleW
			|| raw.height != t.upscaleH)
			fail("--fixed-prev-out 必须 rgba16_sfloat 且 = 输出分辨率");
		uploadImage(t.c, t.fixedPrevOut, raw.payload);
	}
}

/** 从 `--tbptt` 参数造会话配置（同源，避免会话/CLI 两套字段默认）。 */
TbpttSessionConfig sessionConfigFromArgs(const TbpttArgs& args, uint32_t rw, uint32_t rh,
	uint32_t ow, uint32_t oh)
{
	TbpttSessionConfig cfg;
	cfg.device = args.device;
	cfg.shaderDir = args.shaderDir;
	cfg.seedSpv = args.seedSpv;
	cfg.ablate = args.ablate;
	cfg.fixedPrevOutPath = args.fixedPrevOutPath;
	cfg.dumpDir = args.dumpDir;
	cfg.window = args.window;
	cfg.burnin = args.burnin;
	cfg.renderW = rw;
	cfg.renderH = rh;
	cfg.upscaleW = ow;
	cfg.upscaleH = oh;
	cfg.diagnostics = args.diagnostics;
	cfg.verifyReplay = args.verifyReplay;
	return cfg;
}

/** 计算窗口结果汇总（loss、梯度、语义梯度、既有 digest 口径）。 */
void finalizeWindowResult(TbpttWindowResult& out, const std::vector<FrameResult>& results,
	const std::array<float, 12>& totalGrads, const UpscaleTrainableParams& params)
{
	out.lossWindow = 0.0;
	out.gradsSum = totalGrads;
	out.frames.clear();
	out.frames.resize(results.size());
	for (size_t i = 0; i < results.size(); ++i) {
		const auto& r = results[i];
		out.lossWindow += static_cast<double>(r.loss);
		auto& fr = out.frames[i];
		fr.loss = r.loss;
		fr.sumSq = r.sumSq;
		fr.normalizer = r.normalizer;
		fr.nValid = r.nValid;
		fr.temporalMean = r.temporalMean;
		fr.dgradAbsSum = r.dgradAbsSum;
		fr.dgradMaxAbs = r.dgradMaxAbs;
		fr.hasDgradStat = r.hasDgradStat;
		fr.replayChecked = r.replayChecked;
		fr.replayMatch = r.replayMatch;
		fr.temporalActive = r.temporalActive;
		fr.grads = r.grads;
	}
	const auto gradsElement = upscaleTrainableParamGradsFromReadout(totalGrads);
	out.semantic = upscaleTrainableParamSemanticGrads(gradsElement, params);
	out.semanticArray = {out.semantic.velocityFactor, out.semantic.reactivenessScale,
		out.semantic.shadingChangeScale, out.semantic.accumulationAddedPerFrame,
		out.semantic.minDisocclusionAccumulation, out.semantic.sharpness};
	std::vector<uint8_t> digest;
	for (const auto& r : results) {
		addDigest(digest, r.loss);
		addDigest(digest, r.sumSq);
		addDigest(digest, r.normalizer);
		addDigest(digest, r.nValid);
		for (float g : r.grads) addDigest(digest, g);
	}
	for (float g : totalGrads) addDigest(digest, g);
	addDigest(digest, out.semantic.sharpness);
	out.resultSha = ownSha256Hex(digest);
}

/** 跑一个窗口：加载数据 → 前向（段首 reset）→ loss/[反向链] → 结果。 */
TbpttWindowResult runBpttWindowCore(Tbptt& t, const TbpttWindowRequest& req)
{
	if (req.dataset.empty())
		fail("窗口请求缺 dataset");
	t.args.lambda = req.lambda;
	const uint32_t totalFrames = t.args.burnin + t.args.window;
	auto gtWindow = loadTrainingGtWindow(req.dataset, req.baseFrame, totalFrames);
	if (!gtWindow)
		fail("加载 GT 窗口失败（dataset=" + req.dataset + " baseFrame="
			+ std::to_string(req.baseFrame) + " count=" + std::to_string(totalFrames)
			+ "）: " + gtWindow.error().describe());
	std::vector<TrainingInputFrame> inputs(totalFrames);
	for (uint32_t i = 0; i < totalFrames; ++i) {
		auto in = loadTrainingInputFrame(req.dataset, req.baseFrame + i);
		if (!in)
			fail("加载输入帧 " + std::to_string(req.baseFrame + i) + " 失败: "
				+ in.error().describe());
		inputs[i] = std::move(*in);
	}
	const auto& gt0 = (*gtWindow)[0];
	const auto& in0 = inputs[0];
	if (in0.color.width == 0u || in0.depth.width != in0.color.width
		|| in0.velocity.width != in0.color.width || in0.color.height == 0u
		|| in0.depth.height != in0.color.height
		|| in0.velocity.height != in0.color.height)
		fail("输入帧四件套尺寸不一致");
	if (in0.color.width != t.renderW || in0.color.height != t.renderH)
		fail("输入帧尺寸与会话不一致: " + std::to_string(in0.color.width) + "x"
			+ std::to_string(in0.color.height) + " vs " + std::to_string(t.renderW) + "x"
			+ std::to_string(t.renderH));
	if (gt0.width != t.upscaleW || gt0.height != t.upscaleH)
		fail("GT 尺寸与会话不一致: " + std::to_string(gt0.width) + "x"
			+ std::to_string(gt0.height) + " vs " + std::to_string(t.upscaleW) + "x"
			+ std::to_string(t.upscaleH));
	for (uint32_t i = 1; i < totalFrames; ++i) {
		if (inputs[i].color.width != in0.color.width
			|| inputs[i].color.height != in0.color.height)
			fail("输入帧尺寸不一致");
		if ((*gtWindow)[i].width != gt0.width || (*gtWindow)[i].height != gt0.height)
			fail("GT 窗口帧尺寸不一致");
	}

	const uint32_t rw = t.renderW;
	const uint32_t rh = t.renderH;
	const uint32_t ow = t.upscaleW;
	const uint32_t oh = t.upscaleH;
	// 每窗口独立片段：复用到干净初态（同一次会话多窗口/验证交错也逐位可复现）。
	// 训练描述符池按窗口重置：dispatch 逐次 queueWaitIdle ⟹ 无在飞引用；否则长训练
	// （>~20 步）会把 1024-set 池耗尽（实测 `--steps 32` vkAllocateDescriptorSets 失败）。
	t.g.resetPool();
	clearAllResources(t.s);
	t.windowMeta.assign(t.args.window, FrameMeta{});
	t.hasBurninMeta = false;
	UpscaleContext ctx = upscaleCreateContext(UpscaleExtent{rw, rh}, UpscaleExtent{ow, oh},
		req.tunables);
	const uint32_t contextFlags = static_cast<uint32_t>(UpscaleContextFlag::highDynamicRange)
		| static_cast<uint32_t>(UpscaleContextFlag::debugChecking);
	const Image& upscaleOut = t.s.images[static_cast<size_t>(UpscaleBinding::upscaledOutput)];

	for (uint32_t seq = 0; seq < totalFrames; ++seq) {
		const bool firstExec = ctx.firstExecution;
		const auto d = makeTbpttDispatch(rw, rh, ow, oh, seq == 0u);
		const UpscaleFrame frame = upscaleBuildFrame(ctx, d, contextFlags);
		const bool isWindow = seq >= t.args.burnin;
		const uint32_t wi = isWindow ? seq - t.args.burnin : 0u;
		if (isWindow) {
			t.windowMeta[wi].frame = frame;
			t.windowMeta[wi].firstExec = firstExec;
			t.windowMeta[wi].temporalActive = seq != 0u;
			t.windowMeta[wi].seqIndex = seq;
			for (uint32_t st = 0; st < kStateSlotCount; ++st) {
				const int32_t rid = static_cast<int32_t>(stateSlotBinding(st));
				t.g.copyImage(t.stateSlots[wi][st], t.s.images[static_cast<size_t>(rid)]);
			}
		} else if (seq == t.args.burnin - 1u) {
			t.burninMeta.frame = frame;
			t.burninMeta.firstExec = firstExec;
			t.burninMeta.seqIndex = seq;
			t.hasBurninMeta = true;
		}
		writeTrainableParams(t, frame);
		barrierSubmit(t);
		uploadForwardInputs(t, inputs[seq]);
		runForward8(t, frame, firstExec);
		if (isWindow) {
			t.g.copyImage(t.outSlots[wi], upscaleOut);
		} else if (seq == t.args.burnin - 1u) {
			t.g.copyImage(t.burninOut, upscaleOut);
		}
	}
	if (!t.args.dumpDir.empty()) {
		for (uint32_t wi = 0; wi < t.args.window; ++wi)
			dumpOutFrame(t, wi, t.outSlots[wi], "out");
		if (t.args.burnin > 0u)
			dumpOutFrame(t, t.args.burnin - 1u, t.burninOut, "burnin_out");
	}

	std::vector<FrameResult> results(t.args.window);
	std::array<float, 12> totalGrads{};
	if (req.computeGradients) {
		const bool nextFrameAblate = t.args.ablate == "next-frame";
		if (nextFrameAblate) {
			if (t.dgradCache.size() != t.args.window) {
				for (auto& im : t.dgradCache) {
					if (im.image != VK_NULL_HANDLE) destroyImage(t.c, im);
					im = Image{};
				}
				t.dgradCache.clear();
				t.dgradCache.resize(t.args.window);
				for (uint32_t i = 0; i < t.args.window; ++i)
					makeDeviceCopyImage(t, t.dgradCache[i], t.tr[trPrevOutDgrad],
						t.mem.dgradCache);
				registerStateBuffers(t);
			}
			for (uint32_t i = 0; i < t.args.window; ++i) {
				const FrameMeta& fm = t.windowMeta[i];
				const uint32_t seq = fm.seqIndex;
				const Image& prevOut = (i > 0u) ? t.outSlots[i - 1u]
					: (t.args.burnin > 0u ? t.burninOut : t.outSlots[0]);
				const auto unused = runLossAndDgrad(t, fm, prevOut, (*gtWindow)[seq],
					(*gtWindow)[seq > 0u ? seq - 1u : seq], inputs[seq], t.dgradCache[i]);
				(void)unused;
			}
		}
		const VkClearColorValue zeroCv{};
		t.g.clearImage(t.zeroImg, zeroCv);
		for (int64_t ii = static_cast<int64_t>(t.args.window) - 1; ii >= 0; --ii) {
			const uint32_t i = static_cast<uint32_t>(ii);
			const FrameMeta& fm = t.windowMeta[i];
			const uint32_t seq = fm.seqIndex;
			const Image& prevOut = (i > 0u) ? t.outSlots[i - 1u]
				: (t.args.burnin > 0u ? t.burninOut : t.outSlots[0]);
			const Image* lossPrevOut = &prevOut;
			if (i == 0u && !t.args.fixedPrevOutPath.empty())
				lossPrevOut = &t.fixedPrevOut;
			const TrainingGtImage& prevGtImg = (*gtWindow)[seq > 0u ? seq - 1u : seq];
			const auto lr = runLossAndDgrad(t, fm, *lossPrevOut, (*gtWindow)[seq], prevGtImg,
				inputs[seq], t.tr[trPrevOutDgrad]);
			FrameResult& res = results[i];
			res.temporalActive = fm.temporalActive;
			res.loss = lr.readout[0];
			res.sumSq = lr.readout[1];
			res.normalizer = lr.readout[2];
			res.nValid = lr.readout[3];
			const float spatial = (res.normalizer != 0.0f) ? (res.sumSq / res.normalizer) : 0.0f;
			res.temporalMean = (fm.temporalActive && t.args.lambda != 0.0f)
				? (res.loss - spatial) / t.args.lambda : 0.0f;
			computeDgradStats(t, res, t.tr[trPrevOutDgrad], i,
				t.args.diagnostics || !t.args.dumpDir.empty());

			const Image* bImg = &t.zeroImg;
			float scaleA = 1.0f;
			float scaleB = 0.0f;
			if (t.args.ablate == "none" || t.args.ablate == "leak-prewindow"
				|| t.args.ablate == "wrong-state-slot" || t.args.ablate == "no-restore"
				|| t.args.ablate == "half-dloss") {
				if (t.args.ablate == "half-dloss")
					scaleA = 0.5f;
				if (i + 1 < static_cast<int64_t>(t.args.window)) {
					bImg = &t.pendingDgrad;
					scaleB = 1.0f;
				}
			} else if (t.args.ablate == "no-dgrad") {
				scaleB = 0.0f;
			} else if (t.args.ablate == "sign-flip") {
				if (i + 1 < static_cast<int64_t>(t.args.window)) {
					bImg = &t.pendingDgrad;
					scaleB = -1.0f;
				}
			} else if (t.args.ablate == "self-frame") {
				bImg = &t.tr[trPrevOutDgrad];
				scaleB = 1.0f;
			} else if (t.args.ablate == "next-frame") {
				if (i >= 1u) {
					bImg = &t.dgradCache[i - 1u];
					scaleB = 1.0f;
				}
			}
			runSeedAdd(t, t.tr[trDloss], *bImg, scaleA, scaleB);

			if (t.args.ablate == "wrong-state-slot") {
				restoreStateSlot(t, (i + 1u) % t.args.window);
			} else if (t.args.ablate != "no-restore") {
				restoreStateSlot(t, i);
			}
			uploadForwardInputs(t, inputs[seq]);
			runForward8(t, fm.frame, fm.firstExec);
			if (t.args.verifyReplay) {
				res.replayChecked = true;
				res.replayMatch = verifyReplayOut(t, t.outSlots[i]);
			}
			res.grads = runReverseChain(t, fm, t.seedImg);
			if (t.args.ablate != "next-frame")
				t.g.copyImage(t.pendingDgrad, t.tr[trPrevOutDgrad]);
			if (!t.args.dumpDir.empty()) {
				const auto sbytes = readBackMip(t.c, t.seedImg, 0);
				const auto raw = encodeOwnRaw(ow, oh, "rgba32_sfloat", 16, sbytes.data(),
					sbytes.size());
				(void)file_io::writeBytes(std::filesystem::path(t.args.dumpDir)
						/ ("seed_" + std::to_string(i) + ".bin"),
					raw);
			}
		}
		totalGrads = sumGrads(results);
		if (t.args.ablate == "leak-prewindow") {
			if (t.args.burnin != 1u || !t.hasBurninMeta)
				fail("leak-prewindow 反锚仅支持 --burnin 1");
			const VkClearColorValue z{};
			for (uint32_t st = 0; st < kStateSlotCount; ++st) {
				const int32_t rid = static_cast<int32_t>(stateSlotBinding(st));
				t.g.clearImage(t.s.images[static_cast<size_t>(rid)], z);
			}
			uploadForwardInputs(t, inputs[0]);
			runForward8(t, t.burninMeta.frame, t.burninMeta.firstExec);
			const auto leak = runReverseChain(t, t.burninMeta, t.pendingDgrad);
			for (size_t j = 0; j < 12; ++j) totalGrads[j] += leak[j];
		}
	} else {
		// 验证/评估：只走前向 + loss（不产 dloss/dgrad、不跑反向链）。
		for (uint32_t i = 0; i < t.args.window; ++i) {
			const FrameMeta& fm = t.windowMeta[i];
			const uint32_t seq = fm.seqIndex;
			const Image& prevOut = (i > 0u) ? t.outSlots[i - 1u]
				: (t.args.burnin > 0u ? t.burninOut : t.outSlots[0]);
			const Image* lossPrevOut = &prevOut;
			if (i == 0u && !t.args.fixedPrevOutPath.empty())
				lossPrevOut = &t.fixedPrevOut;
			const TrainingGtImage& prevGtImg = (*gtWindow)[seq > 0u ? seq - 1u : seq];
			const auto lr = runLossOnly(t, fm, *lossPrevOut, (*gtWindow)[seq], prevGtImg,
				inputs[seq]);
			FrameResult& res = results[i];
			res.temporalActive = fm.temporalActive;
			res.loss = lr.readout[0];
			res.sumSq = lr.readout[1];
			res.normalizer = lr.readout[2];
			res.nValid = lr.readout[3];
			const float spatial = (res.normalizer != 0.0f) ? (res.sumSq / res.normalizer) : 0.0f;
			res.temporalMean = (fm.temporalActive && t.args.lambda != 0.0f)
				? (res.loss - spatial) / t.args.lambda : 0.0f;
		}
	}

	const UpscaleTrainableParams params = paramsForFrame(t.windowMeta[0]);
	TbpttWindowResult out;
	out.hasBurninMeta = t.hasBurninMeta;
	finalizeWindowResult(out, results, totalGrads, params);
	return out;
}

/** 连续前向整序列导出（帧 0 reset、后续帧携带 history；每调用清回干净初态）。 */
TbpttSequenceDumpResult runSequenceDumpCore(Tbptt& t, const std::string& dataset,
	const UpscaleTunables& tunables, const std::string& dumpDir)
{
	if (dataset.empty())
		fail("序列导出缺 dataset");
	if (dumpDir.empty())
		fail("序列导出缺 dumpDir");
	auto count = trainingDatasetFrameCount(dataset);
	if (!count)
		fail("序列导出读取 manifest 失败（" + dataset + "）: " + count.error().describe());
	const uint32_t n = *count;
	if (n == 0u)
		fail("序列导出帧数为 0: " + dataset);
	std::error_code ec;
	const auto dir = std::filesystem::path(dumpDir);
	std::filesystem::create_directories(dir, ec);
	if (!std::filesystem::is_directory(dir, ec))
		fail("序列导出目录建不出来: " + dumpDir);
	// 每调用独立片段：清回干净初态（同一会话多次导出互不污染）；训练池同样按调用重置。
	t.g.resetPool();
	clearAllResources(t.s);
	UpscaleContext ctx = upscaleCreateContext(UpscaleExtent{t.renderW, t.renderH},
		UpscaleExtent{t.upscaleW, t.upscaleH}, tunables);
	const uint32_t contextFlags = static_cast<uint32_t>(UpscaleContextFlag::highDynamicRange)
		| static_cast<uint32_t>(UpscaleContextFlag::debugChecking);
	const Image& upscaleOut = t.s.images[static_cast<size_t>(UpscaleBinding::upscaledOutput)];
	TbpttSequenceDumpResult out;
	out.frames = n;
	out.entries.reserve(n);
	for (uint32_t seq = 0; seq < n; ++seq) {
		auto in = loadTrainingInputFrame(dataset, seq);
		if (!in)
			fail("序列导出入帧 " + std::to_string(seq) + " 失败: " + in.error().describe());
		if (in->color.width != t.renderW || in->color.height != t.renderH
			|| in->depth.width != in->color.width || in->depth.height != in->color.height
			|| in->velocity.width != in->color.width
			|| in->velocity.height != in->color.height)
			fail("序列导出入帧四件套尺寸与会话不一致（帧 " + std::to_string(seq) + "）");
		const bool firstExec = ctx.firstExecution;
		const auto d = makeTbpttDispatch(t.renderW, t.renderH, t.upscaleW, t.upscaleH, seq == 0u);
		const UpscaleFrame frame = upscaleBuildFrame(ctx, d, contextFlags);
		writeTrainableParams(t, frame);
		barrierSubmit(t);
		uploadForwardInputs(t, *in);
		runForward8(t, frame, firstExec);
		const auto bytes = readBackMip(t.c, upscaleOut, 0);
		const auto raw = encodeOwnRaw(t.upscaleW, t.upscaleH, "rgba16_sfloat", 8,
			bytes.data(), bytes.size());
		char name[64];
		std::snprintf(name, sizeof name, "frame_%04u.bin", seq);
		if (!file_io::writeBytes(dir / name, raw))
			fail("写序列导出帧失败: " + (dir / name).string());
		TbpttSequenceDumpFrame e;
		e.idx = seq;
		e.file = name;
		e.sha256 = ownSha256Hex(raw);
		out.entries.push_back(std::move(e));
	}
	return out;
}

int runMemoryProbe(const TbpttArgs& args)
{
	Tbptt t;
	t.args = args;
	t.g.c = &t.c;
	createDeviceContext(t.c, args.device);
	t.g.c = &t.c;
	// 与既有训练夹具同口径：render_scale = 1.0（render 网格 == 输出网格）。
	if (args.memoryProbeW == 0u || args.memoryProbeH == 0u)
		fail("--memory-probe 尺寸过小");
	setupTbpttBase(t, args.memoryProbeW, args.memoryProbeH, args.memoryProbeW,
		args.memoryProbeH);
	const std::string json = "{\"mode\": \"tbptt_memory_probe\", \"memory\": " + memoryJson(t)
		+ "}\n";
	const auto path = std::filesystem::path(args.outJson);
	std::error_code ec;
	std::filesystem::create_directories(path.parent_path(), ec);
	if (!file_io::writeText(path, json))
		fail("写 memory probe JSON 失败: " + path.string());
	std::cerr << "[fsr_own_tbptt] memory-probe " << t.upscaleW << "x" << t.upscaleH
			  << " K=" << args.window << " total=" << t.mem.total() << " B\n";
	destroyTbptt(t);
	destroyDeviceContext(t.c);
	return 0;
}

int runTbpttReal(const TbpttArgs& args)
{
	if (!isKnownAblateName(args.ablate))
		fail("未知 --ablate: " + args.ablate);
	// 先从数据集首帧定尺寸（加载/校验失败在建设备之前 fail-fast，与旧行为同序）。
	auto gt0 = loadTrainingGtFrame(args.dataset, 0);
	if (!gt0)
		fail("加载 GT 首帧失败: " + gt0.error().describe());
	auto in0 = loadTrainingInputFrame(args.dataset, 0);
	if (!in0)
		fail("加载输入首帧失败: " + in0.error().describe());
	const uint32_t rw = in0->color.width;
	const uint32_t rh = in0->color.height;
	const uint32_t ow = gt0->width;
	const uint32_t oh = gt0->height;

	Tbptt t;
	const TbpttSessionConfig cfg = sessionConfigFromArgs(args, rw, rh, ow, oh);
	setupTbpttRun(t, cfg);
	UpscaleTunables tunables{};
	tunables.sharpness = args.sharpness;
	TbpttWindowRequest req;
	req.dataset = args.dataset;
	req.baseFrame = 0u;
	req.lambda = args.lambda;
	req.tunables = tunables;
	req.computeGradients = true;
	const TbpttWindowResult out = runBpttWindowCore(t, req);
	const double lossWindow = out.lossWindow;
	const auto& totalGrads = out.gradsSum;
	const auto& semantic = out.semantic;
	const std::string& resultSha = out.resultSha;

	std::string js = "{\n";
	js += "  \"mode\": \"tbptt\",\n";
	js += "  \"device\": " + std::to_string(args.device) + ",\n";
	js += "  \"dataset\": " + ownJsonStr(args.dataset) + ",\n";
	js += "  \"window\": " + std::to_string(args.window) + ",\n";
	js += "  \"burnin\": " + std::to_string(args.burnin) + ",\n";
	js += "  \"lambda\": " + jf(args.lambda) + ",\n";
	js += "  \"sharpness\": " + jf(args.sharpness) + ",\n";
	js += "  \"ablate\": " + ownJsonStr(args.ablate) + ",\n";
	js += "  \"render\": [" + std::to_string(rw) + ", " + std::to_string(rh) + "],\n";
	js += "  \"upscale\": [" + std::to_string(ow) + ", " + std::to_string(oh) + "],\n";
	js += "  \"loss_window\": " + jd(lossWindow) + ",\n";
	js += "  \"grads_sum\": [";
	for (size_t j = 0; j < 12; ++j) {
		if (j) js += ", ";
		js += jf(totalGrads[j]);
	}
	js += "],\n";
	js += "  \"semantic\": {\"velocity_factor\": " + jf(semantic.velocityFactor)
		+ ", \"reactiveness_scale\": " + jf(semantic.reactivenessScale)
		+ ", \"shading_change_scale\": " + jf(semantic.shadingChangeScale)
		+ ", \"accumulation_added_per_frame\": " + jf(semantic.accumulationAddedPerFrame)
		+ ", \"min_disocclusion_accumulation\": " + jf(semantic.minDisocclusionAccumulation)
		+ ", \"sharpness\": " + jf(semantic.sharpness) + "},\n";
	js += "  \"result_sha\": " + ownJsonStr(resultSha) + ",\n";
	js += "  \"frames\": [\n";
	for (uint32_t i = 0; i < args.window; ++i) {
		const auto& r = out.frames[i];
		js += "    {\"index\": " + std::to_string(i)
			+ ", \"temporal_active\": " + (r.temporalActive ? "true" : "false")
			+ ", \"loss\": " + jf(r.loss) + ", \"spatial\": "
			+ jf(r.normalizer != 0.0f ? r.sumSq / r.normalizer : 0.0f)
			+ ", \"n_valid\": " + jf(r.nValid) + ", \"temporal_mean\": "
			+ jf(r.temporalMean) + ", \"dgrad_abs_sum\": " + jf(r.dgradAbsSum)
			+ ", \"dgrad_max_abs\": " + jf(r.dgradMaxAbs)
			+ ", \"replay_checked\": " + (r.replayChecked ? "true" : "false")
			+ ", \"replay_match\": " + (r.replayMatch ? "true" : "false")
			+ ", \"grads\": [";
		for (size_t j = 0; j < 12; ++j) {
			if (j) js += ", ";
			js += jf(r.grads[j]);
		}
		js += "]}";
		if (i + 1 < args.window) js += ",";
		js += "\n";
	}
	js += "  ],\n";
	js += "  \"memory\": " + memoryJson(t) + ",\n";
	js += "  \"vvl\": {\"validation\": " + (t.c.validation ? std::string("true") : std::string("false"))
		+ ", \"errors\": " + std::to_string(oracleVvlErrors())
		+ ", \"warnings\": " + std::to_string(oracleVvlWarnings()) + "}\n";
	js += "}\n";

	const auto outPath = std::filesystem::path(args.outJson);
	std::error_code ec;
	if (!outPath.parent_path().empty())
		std::filesystem::create_directories(outPath.parent_path(), ec);
	if (!file_io::writeText(outPath, js))
		fail("写结果 JSON 失败: " + outPath.string());
	std::cerr << "[fsr_own_tbptt] K=" << args.window << " burnin=" << args.burnin
			  << " loss_window=" << jd(lossWindow) << " sharpness_grad="
			  << jf(semantic.sharpness) << " ablate=" << args.ablate << " out="
			  << args.outJson << "\n";
	destroyTbptt(t);
	destroyDeviceContext(t.c);
	return 0;
}
}  // namespace

namespace {
struct TbpttSessionImpl {
	Tbptt t;
};
}  // namespace

TbpttSession::TbpttSession() : impl_(new TbpttSessionImpl()) {}

TbpttSession::~TbpttSession()
{
	auto* impl = static_cast<TbpttSessionImpl*>(impl_);
	if (impl == nullptr)
		return;
	if (impl->t.c.device != VK_NULL_HANDLE) {
		destroyTbptt(impl->t);
		destroyDeviceContext(impl->t.c);
	}
	delete impl;
}

bool tbpttAblateKnown(std::string_view ablate)
{
	return isKnownAblateName(ablate);
}

std::unique_ptr<TbpttSession> createTbpttSession(const TbpttSessionConfig& cfg)
{
	auto session = std::make_unique<TbpttSession>();
	setupTbpttRun(static_cast<TbpttSessionImpl*>(session->impl_)->t, cfg);
	return session;
}

TbpttWindowResult runTbpttSessionWindow(TbpttSession& session, const TbpttWindowRequest& req)
{
	return runBpttWindowCore(static_cast<TbpttSessionImpl*>(session.impl_)->t, req);
}

TbpttSequenceDumpResult runTbpttSessionSequenceDump(TbpttSession& session,
	const std::string& dataset, const UpscaleTunables& tunables, const std::string& dumpDir)
{
	return runSequenceDumpCore(static_cast<TbpttSessionImpl*>(session.impl_)->t, dataset,
		tunables, dumpDir);
}

std::string tbpttSessionMemoryJson(const TbpttSession& session)
{
	return memoryJson(static_cast<TbpttSessionImpl*>(session.impl_)->t);
}

std::string tbpttSessionVvlJson(const TbpttSession& session)
{
	const Tbptt& t = static_cast<TbpttSessionImpl*>(session.impl_)->t;
	return std::string("{\"validation\": ") + (t.c.validation ? "true" : "false")
		+ ", \"errors\": " + std::to_string(oracleVvlErrors())
		+ ", \"warnings\": " + std::to_string(oracleVvlWarnings()) + "}";
}

export int runTbpttMain(int argc, char** argv)
{
	try {
		const TbpttArgs args = parseArgs(argc, argv);
		if (args.memoryProbeW != 0u)
			return runMemoryProbe(args);
		return runTbpttReal(args);
	} catch (const std::exception& e) {
		std::cerr << "[fsr_own_tbptt] ERROR: " << e.what() << "\n";
		return 2;
	}
}

}  // namespace Knodax
