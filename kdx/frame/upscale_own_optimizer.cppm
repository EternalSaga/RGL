module;
// 本分区无 GMF 头：STL/Vulkan 类型经 kdxstd/kdxvk 与 :core 传递（不引 fmt 以守 import 闭包预算）。
module upscale_own:optimizer;

import upscale_own;  // 分区实现单元必须显式 import 主接口
import :core;        // UpscaleOwnRuntime
import kdxstd;
import file_io;                  // 候选参数文件唯一合法写出口（writeTextAtomic）
import upscale_types;            // UpscaleOptimizerState / UpscaleTunables
import upscale_optimizer;        // 纯策略步进 + 候选文本
import runtime_config;           // TrainingOptimizerKind

// upscale_own:optimizer —— 阶段 3B-2b-4 dev-only host 优化器**帧边界编排**（kdxframe）。
//
// ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
//
// `:record` 管逐帧常量/相位/清值/dispatch；本分区管「等 GPU → 失效梯度映射 → 读 36B
// `training_dparams` → 语义梯度 → host 一步 → 写候选文件」这条 host 读写侧链路，失效形态
// 与录制不同轴（读回/同步/落盘错 vs 画面错/VVL）。纯数学步进住 kdxbase 的
// `upscale_optimizer`（零设备可单测），本分区只做设备等待 + 映射读写 + 文件落盘编排；
// 参数缓冲写入仍复用 `:setup` 的 `syncTrainableParams` 单源（不造第二份写入公式）。
//
// ## 门关 = 零等待/零分配/零文件 IO
//
// `rt.optimizer` 为空（默认/交付/训练 optimizer=none）时 `buildFrameIfNeeded` 不调用本分区，
// 交付路径逐位不变。首帧（`havePendingGradient == false`）只置标记不步进（此时
// `training_dparams` 还是初始化 0，尚无前序完成帧的梯度）；`steps` 达上限后早退。

namespace Knodax {

/** 帧边界 host 优化器一步（契约见 `:core` 声明）。 */
void upscaleOwnOptimizerStep(UpscaleOwnRuntime& rt) {
	if (!upscaleOwnOptimizerOwnsParams(rt))
		return;
	UpscaleOptimizerState& state = *rt.optimizer;
	if (upscaleOptimizerExhausted(state))
		return;  // 达步数上限：参数保持、不再读梯度/改缓冲/写候选文件
	if (!state.havePendingGradient) {
		state.havePendingGradient = true;  // 本帧训练段跑完后才有可用梯度
		return;
	}
	rt.device->getDevice().waitIdle();  // 上一帧 GPU 完成（含 training_dparams_reduce 写）
	UpscaleOptimizerParamValues gradient{};
	if (!upscaleOwnReadSemanticGrads(rt, gradient))
		throw std::runtime_error(
			"upscale_own: training_dparams 读回失败（梯度源未挂接/失效/字节数/语义换算）");
	if (!upscaleOptimizerStep(state, gradient, rt.tunables))
		return;
	if (!file_io::writeTextAtomic(state.candidatePath,
			upscaleTrainingCandidateText(rt.tunables, state)))
		throw std::runtime_error(
			"upscale_own: 候选参数文件写入失败: " + state.candidatePath);
}

}  // namespace Knodax
