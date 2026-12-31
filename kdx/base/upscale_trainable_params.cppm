module;
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
//
// upscale_trainable_params —— 阶段 3B-1 可训练参数缓冲的**主机打包 / 字节数 / 比较**
// （kdxbase，零设备）。
//
// ## 为什么是一条独立缝（判据 = 输入输出类型，不是文件余量）
//
// `upscale_params` 负责 vendor 常量/状态机（输入 `UpscaleDispatchDesc` + 上下文，输出
// `UpscaleFrame`）；`upscale_types` 是纯值类型层（零函数体）。本模块只回答「主机怎么把
// `UpscaleTunables` / 已构建的 `UpscaleFrame` 映射成 GPU 实际消费的
// `UpscaleTrainableParams` 缓冲元素，以及缓冲字节数 / 逐位比较」。它吃生成契约
// `upscale_trainable_params_types_generated`（C++ struct 与 shader 同一份 scalar layout），
// 被运行期（唯一交付/配置写者）与 dev-only oracle 夹具共用；失效形态 = 打包值/字节数错
// （画面与 `fsr.tunables` 脱钩或越界写），与常量公式错不同轴。
//
// ## 单一来源口径
//
//  · 默认值仍只引用 `UpscaleTunables` / `FsrTuning`（本模块不另抄数）；
//  · `sharpness` 不把 `exp2` 搬进 shader：`upscaleTrainableParamsFromTunables` 调
//    `upscaleRcasConfig(t.sharpness)`（与 `upscaleBuildFrame` 同一函数、同一次 exp2），
//    反向走链式法则留在主机；
//  · 缓冲里是 **GPU 实际消费值**：`upscaleTrainableParamsFromFrame` 直接取
//    `UpscaleFrame::constants` 的 5 旋钮 + `UpscaleFrame::rcas.rcasConfig`（与 push 旧值
//    逐位恒等，前向逐位不变）；
//  · `enableSharpening` 是宿主硬门（RCAS dispatch 组数 0/1），不进缓冲。

export module upscale_trainable_params;

import kdxstd;
import upscale_types;  // UpscaleTunables / UpscaleRcasConstants
import upscale_params; // UpscaleFrame / upscaleRcasConfig
export import upscale_trainable_params_types_generated;  // UpscaleTrainableParams（反射生成物）

namespace Knodax {

/**
 * @return 参数缓冲字节数（唯一真相源 = 反射生成物 `sizeof(UpscaleTrainableParams)`；
 *         `registerBufferAttachment` 与 GPU 分配同吃这一份，不手抄 36）
 */
export inline constexpr uint64_t upscaleTrainableParamsBytes() {
	return static_cast<uint64_t>(sizeof(UpscaleTrainableParams));
}

/**
 * `UpscaleTunables` → GPU 参数缓冲元素（与 `upscaleBuildFrame` 的常量/RCAS 生产逐位恒等）。
 * `sharpness` 经主机 `upscaleRcasConfig`（exp2 单源）进 `rcasConfig[0..3]`。
 * @param t 可训练参数组（含 sharpness）
 * @return 参数缓冲元素（5 旋钮 + rcasConfig）
 */
export inline UpscaleTrainableParams upscaleTrainableParamsFromTunables(const UpscaleTunables& t) {
	UpscaleTrainableParams p{};
	p.velocityFactor = t.velocityFactor;
	p.reactivenessScale = t.reactivenessScale;
	p.shadingChangeScale = t.shadingChangeScale;
	p.accumulationAddedPerFrame = t.accumulationAddedPerFrame;
	p.minDisocclusionAccumulation = t.minDisocclusionAccumulation;
	const UpscaleRcasConstants rcas = upscaleRcasConfig(t.sharpness);
	for (size_t i = 0; i < p.rcasConfig.size(); ++i)
		p.rcasConfig[i] = rcas.rcasConfig[i];
	return p;
}

/**
 * 已构建 `UpscaleFrame` → GPU 参数缓冲元素（取 GPU 实际消费的常量快照/RCAS，不另算）。
 * @param f 一帧常量生产结果
 * @return 参数缓冲元素（5 旋钮 + rcasConfig）
 */
export inline UpscaleTrainableParams upscaleTrainableParamsFromFrame(const UpscaleFrame& f) {
	UpscaleTrainableParams p{};
	p.velocityFactor = f.constants.velocityFactor;
	p.reactivenessScale = f.constants.reactivenessScale;
	p.shadingChangeScale = f.constants.shadingChangeScale;
	p.accumulationAddedPerFrame = f.constants.accumulationAddedPerFrame;
	p.minDisocclusionAccumulation = f.constants.minDisocclusionAccumulation;
	for (size_t i = 0; i < p.rcasConfig.size(); ++i)
		p.rcasConfig[i] = f.rcas.rcasConfig[i];
	return p;
}

/**
 * 逐位比较两个参数缓冲元素（热重载写者判脏用；-0/+0 不等 = 位模式变了就重写）。
 * @param a 元素 A
 * @param b 元素 B
 * @return true = 全部字段位模式相同
 */
export inline bool upscaleTrainableParamsEqual(const UpscaleTrainableParams& a,
	const UpscaleTrainableParams& b) {
	const auto fb = [](float v) { return std::bit_cast<uint32_t>(v); };
	return fb(a.velocityFactor) == fb(b.velocityFactor)
		&& fb(a.reactivenessScale) == fb(b.reactivenessScale)
		&& fb(a.shadingChangeScale) == fb(b.shadingChangeScale)
		&& fb(a.accumulationAddedPerFrame) == fb(b.accumulationAddedPerFrame)
		&& fb(a.minDisocclusionAccumulation) == fb(b.minDisocclusionAccumulation)
		&& a.rcasConfig == b.rcasConfig;
}

}  // namespace Knodax
