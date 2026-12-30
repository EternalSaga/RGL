module;
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
//
// 常量/公式派生自 FidelityFX SDK v1.1.4（commit c6efa6b）的 FSR3-upscaler
// host 侧常量准备（ffx_fsr3upscaler.cpp 的 fsr3upscalerDispatch / SPD / RCAS / LUT）。
//
// Copyright (C) 2024 Advanced Micro Devices, Inc.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.
export module upscale_params;

import kdxstd;
import upscale_types;

// upscale_params —— 自家上采样（阶段 3 `upscale.fsr_own`）的**常量生产单源**（kdxbase，零设备）。
// 实现体住 `upscale_params:impl`（接口 BMI 瘦身；常量公式/状态机是纯算术，零设备）。
//
// ## 口径（与 vendor 逐位同语义，见 docs/FSR输入契约.md 与阶段 2 manifest）
//  · sharpness 默认 0.2（AMD 样例默认）；`accumulationAddedPerFrame = 1/3`、
//    `minDisocclusionAccumulation = -1/3`（vendor create 期常量）。
//  · `frameTimeDelta` 钳到 `[0,1]` 秒；`preExposure == 0` 回落 1.0；`viewSpaceToMetersFactor <= 0`
//    回落 1.0；`deltaPreExposure` 首帧 = 1.0（上一帧曝光 0 不走比值）。
//  · `resetAccumulation = dispatch.reset || firstExecution`；`frameIndex` 重置为 0，否则 +1；
//    `jitterPhaseCount` 重置或初值 0 时直接取目标，否则逐帧 ±1 渐变。
//  · ping-pong 相位 = `resourceFrameIndex & 1`（每帧末 `(resourceFrameIndex + 1) % 16`）。
//  · 可训练数值参数住 `UpscaleTunables`（与离散/几何常量分组；切片 4 挂梯度/反向）。

namespace Knodax {

/// 默认锐度（单一来源 = `UpscaleTunables.sharpness` 的默认值）。
export inline constexpr float kUpscaleDefaultSharpness = UpscaleTunables{}.sharpness;
/// 每帧累积增量默认值（单一来源 = `UpscaleTunables.accumulationAddedPerFrame`）。
export inline constexpr float kUpscaleAccumulationAddedPerFrame
	= UpscaleTunables{}.accumulationAddedPerFrame;
/// 遮挡最小累积默认值（单一来源 = `UpscaleTunables.minDisocclusionAccumulation`）。
export inline constexpr float kUpscaleMinDisocclusionAccumulation
	= UpscaleTunables{}.minDisocclusionAccumulation;
/// 帧相位队列长度（**离散/几何常量**；vendor `FSR3UPSCALER_MAX_QUEUED_FRAMES`，必须为偶数）。
export inline constexpr uint32_t kUpscaleMaxQueuedFrames = 16u;
/// Lanczos2 LUT 宽度（**离散/几何常量**；vendor `lanczos2LutWidth`）。
export inline constexpr uint32_t kUpscaleLanczosLutWidth = 128u;

/**
 * 跨帧上下文状态（= vendor `FfxFsr3UpscalerContext_Private` 的常量相关字段）。
 *
 * 由 `upscaleCreateContext` 初始化；`upscaleBuildFrame` 原地推进（与 vendor dispatch 同序）。
 */
export struct UpscaleContext {
	bool firstExecution = true;       ///< 首帧（`resetAccumulation` 恒真）
	uint32_t resourceFrameIndex = 0u; ///< 0..15 乒乓相位号
	float previousJitterOffset[2]{0.0f, 0.0f};  ///< 仅 jitter cancellation 用
	float preExposure = 0.0f;         ///< 上一帧曝光（vendor context->preExposure）
	float previousFramePreExposure = 0.0f;  ///< 上上帧曝光
	int32_t maxRenderSize[2]{0, 0};   ///< 上下文 maxRenderSize（常量块用）
	int32_t maxUpscaleSize[2]{0, 0};  ///< 上下文 maxUpscaleSize（常量块用）
	UpscaleTunables tunables{};       ///< 可训练参数组（每帧写入常量块/RCAS）
	UpscaleConstants constants{};     ///< 持久常量块（previous* 字段跨帧携带）
};

/** `upscaleSpdSetup` 的返回值：dispatch 组数 + SPD 次级常量。 */
export struct UpscaleSpdSetupResult {
	UpscalePassDispatch dispatch{};    ///< SPD 两个 pyramid pass 的组数
	UpscaleSpdConstants constants{};   ///< mips / numworkGroups / offset / renderSize
};

/**
 * 相位槽解析单源（= vendor `isOddFrame ? *_2 : *_1` 那组选择）。
 *
 * 节点体构造期建 ping-pong 两套 shader object、以及测试期望值都吃这一份，
 * 不在别处再写一遍 srv/uav 对调规则。
 * @param isOddFrame true = `resourceFrameIndex & 1` 为奇
 * @return 该相位下的 srv/uav 槽位 id（数值 = `UpscaleBinding`；无该角色 = -1）
 */
export UpscaleParitySlots upscaleParitySlots(bool isOddFrame);

/**
 * 判断上下文置换位是否置位。
 * @param flags 上下文 flags 位集
 * @param flag 待查位
 * @return true = 置位
 */
export constexpr bool upscaleHasFlag(uint32_t flags, UpscaleContextFlag flag) {
	return (flags & static_cast<uint32_t>(flag)) != 0u;
}

/**
 * 上下文初始化（= vendor `fsr3upscalerCreate` 的常量侧）。
 * @param maxRender  上下文 maxRenderSize
 * @param maxUpscale 上下文 maxUpscaleSize
 * @param tunables   可训练参数组（默认 = vendor 基线）
 * @return 初始状态（firstExecution=true, resourceFrameIndex=0, 默认系数）
 */
export UpscaleContext upscaleCreateContext(UpscaleExtent maxRender, UpscaleExtent maxUpscale,
	UpscaleTunables tunables = {});

/**
 * 完整 mip 链级数（`floor(log2(max(w,h)))+1`；min 1）。**离散/几何常量规则**。
 * @param width  宽
 * @param height 高
 * @return mip 级数（≥1）
 */
export constexpr uint32_t upscaleFullMipChain(uint32_t width, uint32_t height) {
	uint32_t m = width > height ? width : height;
	if (m == 0u)
		return 1u;
	uint32_t levels = 1u;
	while (m > 1u) {
		m >>= 1u;
		++levels;
	}
	return levels;
}

/**
 * vendor `ffxFsr3UpscalerGetJitterPhaseCount` 同式：`int32(8 * (display/render)^2)`。
 * @param renderWidth  渲染宽
 * @param displayWidth 上屏宽
 * @return 相位个数（int32）
 */
export int32_t upscaleJitterPhaseCount(uint32_t renderWidth, uint32_t displayWidth);

/**
 * vendor `FsrRcasCon` 同式：`rcasConfig[0]=floatBits(exp2(-(-2*sharp+2)))`、
 * `[1]=packHalf2x16(s,s)`、`[2]=[3]=0`。
 * @param sharpness 可训练锐度参数（默认 0.2）
 * @return RCAS 次级常量
 */
export UpscaleRcasConstants upscaleRcasConfig(float sharpness);

/**
 * vendor `ffxSpdSetup`（rect = {0,0,renderW,renderH}）同式。
 * @param renderSize 渲染尺寸（= SPD rect 宽高）
 * @return SPD dispatch 组数与次级常量
 */
export UpscaleSpdSetupResult upscaleSpdSetup(UpscaleExtent renderSize);

/** vendor `lanczos2`（P14 修复后的 `fabsf` 版）。 */
export float upscaleLanczos2(float value);

/**
 * 128×1 r16_snorm Lanczos2 LUT 权重（`int16(roundf(lanczos2(x) * 32767))`）。
 * @return 128 项权重（数据表，不散进 shader 字面量）
 */
export std::array<int16_t, kUpscaleLanczosLutWidth> upscaleLanczos2Lut();

/**
 * 一帧常量生产（= vendor `fsr3upscalerDispatch` 的常量/SPD/RCAS/dispatch 准备段）。
 *
 * 原地推进 `ctx`（previous* / resourceFrameIndex / firstExecution）；返回值当帧有效。
 * @param ctx          跨帧状态（原地推进）
 * @param dispatch     本帧 dispatch 标量输入
 * @param contextFlags 上下文置换位（`UpscaleContextFlag` 位集）
 * @return 当帧常量、次级常量、8 pass 组数与 ping-pong 相位槽
 */
export UpscaleFrame upscaleBuildFrame(UpscaleContext& ctx, const UpscaleDispatchDesc& dispatch,
	uint32_t contextFlags);

}  // namespace Knodax
