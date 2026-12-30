module;
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
//
// 资源表/pass 绑定表/clear 动作表派生自 FidelityFX SDK v1.1.4（commit c6efa6b）的
// FSR3-upscaler internalSurfaceDesc、pipeline 绑定表与 dispatch 的 clear/discard 调度。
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
export module upscale_tables;

import kdxstd;
import upscale_types;
import upscale_params;
import pass_vocabulary;  // 8 条 pass 的 state 名单源

// upscale_tables —— 自家上采样（阶段 3 `upscale.fsr_own`）的**静态数据表唯一来源**
// （kdxbase，零设备）：23 个资源描述（19 内部 + 4 共享）、8 个 pass 的绑定表、15 条
// clear/discard/reset 动作表、ping-pong 绑定解析。
//
// ## 为什么数据表独立于计算（判据 = 输入输出类型）
// `upscale_params` 吐数值常量（每帧变）；本模块吐**不随帧变化的契约表**（资源格式/尺寸规则/
// mip/usage/flags、pass 的 srv/uav 角色与序、动作类与清值）。两张表的失效形态不同轴：
// 常量错 = golden 位模式红；表错 = A0 结构面对拍红（resources/actions/passes/pingPong）。
//
// ## A0 对拍口径
//  · 资源表顺序 = manifest `resources` 数组序（内部按 identifierId 升序，再接 shared 按名升序）。
//  · pass 绑定序 = manifest `passes[i].srv/uav` 的 slot 序；绑定值 = `UpscaleBinding` 数值。
//  · 动作表顺序 = manifest `actions` 数组序（6 类共 15 条）。
//  · 清值：`clearReconstructedDepth` 的深度反转换值由 `upscaleReconstructedDepthClear` 给。
//
// ## 绑定表排列口径（2026-12-30 用户裁决：自家 fp32 + 解析闭式）
// 默认绑定表 = vendor **非 LUT** 排列（phase 3 对拍基准 =
// `build/fsr_oracle_fp32` 的 fp32 非 LUT 参考表）：`accumulate_sharpen` srv 7 项，不含
// `LANCZOS_LUT`（vendor 只在 `useLut=true` 的 32/64 排列下多绑这一枚查表）。
// `lanczosLut` 资源本身仍留在资源表里（vendor 无条件创建它；A0 结构面对账要它）；
// LUT 排列的绑定表变体留待将来接回 LUT 路径时再补。

namespace Knodax {

namespace {

// ── pass 绑定表（slot 序 = 数组序；数值 = manifest `resourceId`）─────────────────────
constexpr std::array<UpscaleBinding, 3> kPrepareInputsSrv{
	UpscaleBinding::inputMotionVectors, UpscaleBinding::inputDepth, UpscaleBinding::inputColor};
constexpr std::array<UpscaleBinding, 5> kPrepareInputsUav{
	UpscaleBinding::dilatedMotionVectors, UpscaleBinding::dilatedDepth,
	UpscaleBinding::reconstructedPrevNearestDepth, UpscaleBinding::farthestDepth,
	UpscaleBinding::currentLuma};
constexpr std::array<UpscaleBinding, 2> kLumaPyramidSrv{
	UpscaleBinding::currentLuma, UpscaleBinding::farthestDepth};
constexpr std::array<UpscaleBinding, 4> kLumaPyramidUav{UpscaleBinding::spdAtomicCount,
	UpscaleBinding::frameInfo, UpscaleBinding::spdMipsLevel5,
	UpscaleBinding::farthestDepthMip1};
constexpr std::array<UpscaleBinding, 4> kShadingChangePyramidSrv{UpscaleBinding::currentLuma,
	UpscaleBinding::previousLuma, UpscaleBinding::dilatedMotionVectors,
	UpscaleBinding::inputExposure};
constexpr std::array<UpscaleBinding, 7> kShadingChangePyramidUav{UpscaleBinding::spdAtomicCount,
	UpscaleBinding::spdMipsLevel0, UpscaleBinding::spdMipsLevel1, UpscaleBinding::spdMipsLevel2,
	UpscaleBinding::spdMipsLevel3, UpscaleBinding::spdMipsLevel4, UpscaleBinding::spdMipsLevel5};
constexpr std::array<UpscaleBinding, 1> kShadingChangeSrv{UpscaleBinding::spdMipsLevel0};
constexpr std::array<UpscaleBinding, 1> kShadingChangeUav{UpscaleBinding::shadingChange};
constexpr std::array<UpscaleBinding, 9> kPrepareReactivitySrv{
	UpscaleBinding::reconstructedPrevNearestDepth, UpscaleBinding::dilatedMotionVectors,
	UpscaleBinding::dilatedDepth, UpscaleBinding::inputReactiveMask,
	UpscaleBinding::inputTransparencyAndCompositionMask, UpscaleBinding::accumulation,
	UpscaleBinding::shadingChange, UpscaleBinding::currentLuma, UpscaleBinding::inputExposure};
constexpr std::array<UpscaleBinding, 3> kPrepareReactivityUav{
	UpscaleBinding::dilatedReactiveMasks, UpscaleBinding::newLocks,
	UpscaleBinding::accumulation};
constexpr std::array<UpscaleBinding, 5> kLumaInstabilitySrv{UpscaleBinding::inputExposure,
	UpscaleBinding::dilatedReactiveMasks, UpscaleBinding::dilatedMotionVectors,
	UpscaleBinding::lumaHistory, UpscaleBinding::currentLuma};
constexpr std::array<UpscaleBinding, 2> kLumaInstabilityUav{
	UpscaleBinding::lumaHistory, UpscaleBinding::lumaInstability};
// 非 LUT 排列：7 项（无 LANCZOS_LUT；与 fp32 非 LUT 参考表 accumulate_sharpen.srv 逐槽同序）。
constexpr std::array<UpscaleBinding, 7> kAccumulateSharpenSrv{UpscaleBinding::inputExposure,
	UpscaleBinding::dilatedReactiveMasks, UpscaleBinding::dilatedMotionVectors,
	UpscaleBinding::internalUpscaledColor, UpscaleBinding::farthestDepthMip1,
	UpscaleBinding::lumaInstability, UpscaleBinding::inputColor};
constexpr std::array<UpscaleBinding, 2> kAccumulateSharpenUav{
	UpscaleBinding::internalUpscaledColor, UpscaleBinding::newLocks};
constexpr std::array<UpscaleBinding, 2> kRcasSrv{
	UpscaleBinding::inputExposure, UpscaleBinding::rcasInput};
constexpr std::array<UpscaleBinding, 1> kRcasUav{UpscaleBinding::upscaledOutput};

constexpr std::array<UpscalePassSpec, kUpscalePassCount> kPassSpecs{{
	{.pass = UpscalePass::prepareInputs, .ordinal = 0u, .passEnum = 0u, .threadGroupX = 8u,
		.threadGroupY = 8u, .threadGroupZ = 1u, .srv = kPrepareInputsSrv, .uav = kPrepareInputsUav,
		.stateName = kUpscalePrepareInputsState,
		.shaderFile = "upscale_prepare_inputs.comp.slang"},
	// SPD 两个 pyramid pass 的 local_size = 256×1×1（vendor luma_pyramid_pass /
	// shading_change_pyramid_pass 的 THREAD_GROUP_WIDTH=256、HEIGHT=1；dispatch 组数按
	// 64 像素 tile 网格另算，见 upscaleSpdSetup —— 两者不是同一个量）。
	{.pass = UpscalePass::lumaPyramid, .ordinal = 1u, .passEnum = 1u, .threadGroupX = 256u,
		.threadGroupY = 1u, .threadGroupZ = 1u, .srv = kLumaPyramidSrv, .uav = kLumaPyramidUav,
		.stateName = kUpscaleLumaPyramidState,
		.shaderFile = "upscale_luma_pyramid.comp.slang"},
	{.pass = UpscalePass::shadingChangePyramid, .ordinal = 2u, .passEnum = 2u,
		.threadGroupX = 256u, .threadGroupY = 1u, .threadGroupZ = 1u,
		.srv = kShadingChangePyramidSrv, .uav = kShadingChangePyramidUav,
		.stateName = kUpscaleShadingChangePyramidState,
		.shaderFile = "upscale_shading_change_pyramid.comp.slang"},
	{.pass = UpscalePass::shadingChange, .ordinal = 3u, .passEnum = 3u, .threadGroupX = 8u,
		.threadGroupY = 8u, .threadGroupZ = 1u, .srv = kShadingChangeSrv, .uav = kShadingChangeUav,
		.stateName = kUpscaleShadingChangeState,
		.shaderFile = "upscale_shading_change.comp.slang"},
	{.pass = UpscalePass::prepareReactivity, .ordinal = 4u, .passEnum = 4u, .threadGroupX = 8u,
		.threadGroupY = 8u, .threadGroupZ = 1u, .srv = kPrepareReactivitySrv,
		.uav = kPrepareReactivityUav, .stateName = kUpscalePrepareReactivityState,
		.shaderFile = "upscale_prepare_reactivity.comp.slang"},
	{.pass = UpscalePass::lumaInstability, .ordinal = 5u, .passEnum = 5u, .threadGroupX = 8u,
		.threadGroupY = 8u, .threadGroupZ = 1u, .srv = kLumaInstabilitySrv,
		.uav = kLumaInstabilityUav, .stateName = kUpscaleLumaInstabilityState,
		.shaderFile = "upscale_luma_instability.comp.slang"},
	{.pass = UpscalePass::accumulateSharpen, .ordinal = 6u, .passEnum = 7u, .threadGroupX = 8u,
		.threadGroupY = 8u, .threadGroupZ = 1u, .srv = kAccumulateSharpenSrv,
		.uav = kAccumulateSharpenUav, .stateName = kUpscaleAccumulateSharpenState,
		.shaderFile = "upscale_accumulate_sharpen.comp.slang"},
	// RCAS local_size = 64×1×1（vendor rcas_pass THREAD_GROUP_WIDTH=64、HEIGHT=1；它的
	// 2×2 quad 重映射把 64 线程铺到 16×16 组网格上，故 dispatch 仍按 16 除）。
	{.pass = UpscalePass::rcas, .ordinal = 7u, .passEnum = 8u, .threadGroupX = 64u,
		.threadGroupY = 1u, .threadGroupZ = 1u, .srv = kRcasSrv, .uav = kRcasUav,
		.stateName = kUpscaleRcasState, .shaderFile = "upscale_rcas.comp.slang"},
}};

// ── 资源表（manifest `resources` 数组序）───────────────────────────────────────────
constexpr uint32_t kUav = static_cast<uint32_t>(UpscaleResourceUsage::uav);
constexpr uint32_t kRtUav = static_cast<uint32_t>(UpscaleResourceUsage::renderTarget)
	| kUav;
constexpr uint32_t kUavDcc = kUav | static_cast<uint32_t>(UpscaleResourceUsage::dccRenderTarget);
constexpr uint32_t kRtUavDcc = kRtUav
	| static_cast<uint32_t>(UpscaleResourceUsage::dccRenderTarget);

constexpr std::array<UpscaleResourceSpec, 23> kResourceSpecs{{
	// 内部 19 个（按 identifierId 升序）
	{.binding = UpscaleBinding::newLocks, .extentRule = UpscaleExtentRule::maxUpscale,
		.formatTag = "r8_unorm", .surfaceFormat = UpscaleSurfaceFormat::r8Unorm,
		.usageBits = kUav, .flagsBits = 1u, .aliasable = true},
	{.binding = UpscaleBinding::lanczosLut, .extentRule = UpscaleExtentRule::fixed,
		.fixedWidth = kUpscaleLanczosLutWidth, .fixedHeight = 1u, .formatTag = "r16_snorm",
		.surfaceFormat = UpscaleSurfaceFormat::r16Snorm, .usageBits = 0u},
	{.binding = UpscaleBinding::spdAtomicCount, .extentRule = UpscaleExtentRule::fixed,
		.fixedWidth = 1u, .fixedHeight = 1u, .formatTag = "r32_uint",
		.surfaceFormat = UpscaleSurfaceFormat::r32Uint, .usageBits = kUav},
	{.binding = UpscaleBinding::accumulation1, .extentRule = UpscaleExtentRule::maxRender,
		.formatTag = "r8_unorm", .surfaceFormat = UpscaleSurfaceFormat::r8Unorm,
		.usageBits = kRtUav, .history = true},
	{.binding = UpscaleBinding::accumulation2, .extentRule = UpscaleExtentRule::maxRender,
		.formatTag = "r8_unorm", .surfaceFormat = UpscaleSurfaceFormat::r8Unorm,
		.usageBits = kRtUav, .history = true},
	{.binding = UpscaleBinding::internalUpscaledColor1,
		.extentRule = UpscaleExtentRule::maxUpscale, .formatTag = "rgba16_sfloat",
		.surfaceFormat = UpscaleSurfaceFormat::rgba16Sfloat, .usageBits = kRtUavDcc,
		.history = true},
	{.binding = UpscaleBinding::internalUpscaledColor2,
		.extentRule = UpscaleExtentRule::maxUpscale, .formatTag = "rgba16_sfloat",
		.surfaceFormat = UpscaleSurfaceFormat::rgba16Sfloat, .usageBits = kRtUavDcc,
		.history = true},
	{.binding = UpscaleBinding::defaultReactivityMask, .extentRule = UpscaleExtentRule::fixed,
		.fixedWidth = 1u, .fixedHeight = 1u, .formatTag = "r8_unorm",
		.surfaceFormat = UpscaleSurfaceFormat::r8Unorm, .usageBits = 0u},
	{.binding = UpscaleBinding::dilatedReactiveMasks, .extentRule = UpscaleExtentRule::maxRender,
		.formatTag = "rgba8_unorm", .surfaceFormat = UpscaleSurfaceFormat::rgba8Unorm,
		.usageBits = kUavDcc, .flagsBits = 1u, .aliasable = true},
	{.binding = UpscaleBinding::spdMips, .extentRule = UpscaleExtentRule::maxRenderHalf,
		.formatTag = "rg16_sfloat", .surfaceFormat = UpscaleSurfaceFormat::rg16Sfloat,
		.mipCount = 0u, .usageBits = kUav, .flagsBits = 1u, .aliasable = true},
	{.binding = UpscaleBinding::defaultExposure, .extentRule = UpscaleExtentRule::fixed,
		.fixedWidth = 1u, .fixedHeight = 1u, .formatTag = "rg32_sfloat",
		.surfaceFormat = UpscaleSurfaceFormat::rg32Sfloat, .usageBits = 0u},
	{.binding = UpscaleBinding::frameInfo, .extentRule = UpscaleExtentRule::fixed,
		.fixedWidth = 1u, .fixedHeight = 1u, .formatTag = "rgba32_sfloat",
		.surfaceFormat = UpscaleSurfaceFormat::rgba32Sfloat, .usageBits = kUav},
	{.binding = UpscaleBinding::lumaHistory1, .extentRule = UpscaleExtentRule::maxRender,
		.formatTag = "rgba16_sfloat", .surfaceFormat = UpscaleSurfaceFormat::rgba16Sfloat,
		.usageBits = kRtUav, .history = true},
	{.binding = UpscaleBinding::lumaHistory2, .extentRule = UpscaleExtentRule::maxRender,
		.formatTag = "rgba16_sfloat", .surfaceFormat = UpscaleSurfaceFormat::rgba16Sfloat,
		.usageBits = kRtUav, .history = true},
	{.binding = UpscaleBinding::luma1, .extentRule = UpscaleExtentRule::maxRender,
		.formatTag = "r16_sfloat", .surfaceFormat = UpscaleSurfaceFormat::r16Sfloat,
		.usageBits = kRtUav, .history = true},
	{.binding = UpscaleBinding::luma2, .extentRule = UpscaleExtentRule::maxRender,
		.formatTag = "r16_sfloat", .surfaceFormat = UpscaleSurfaceFormat::r16Sfloat,
		.usageBits = kRtUav, .history = true},
	{.binding = UpscaleBinding::shadingChange, .extentRule = UpscaleExtentRule::maxRenderHalf,
		.formatTag = "r8_unorm", .surfaceFormat = UpscaleSurfaceFormat::r8Unorm,
		.usageBits = kUavDcc, .flagsBits = 1u, .aliasable = true},
	{.binding = UpscaleBinding::farthestDepthMip1,
		.extentRule = UpscaleExtentRule::maxRenderHalf, .formatTag = "r16_sfloat",
		.surfaceFormat = UpscaleSurfaceFormat::r16Sfloat, .usageBits = kUav, .flagsBits = 1u,
		.aliasable = true},
	{.binding = UpscaleBinding::intermediateFp16x1,
		.extentRule = UpscaleExtentRule::maxRender, .formatTag = "r16_sfloat",
		.surfaceFormat = UpscaleSurfaceFormat::r16Sfloat, .usageBits = kUavDcc,
		.flagsBits = 1u, .aliasable = true},
	// 共享 4 个（按 manifest shared.* 名升序）
	{.binding = UpscaleBinding::dilatedDepth, .extentRule = UpscaleExtentRule::maxRender,
		.formatTag = "r32_sfloat", .surfaceFormat = UpscaleSurfaceFormat::r32Sfloat,
		.usageBits = 0u, .shared = true},
	{.binding = UpscaleBinding::dilatedMotionVectors,
		.extentRule = UpscaleExtentRule::maxRender, .formatTag = "rg16_sfloat",
		.surfaceFormat = UpscaleSurfaceFormat::rg16Sfloat, .usageBits = 0u, .shared = true},
	{.binding = UpscaleBinding::reconstructedPrevNearestDepth,
		.extentRule = UpscaleExtentRule::maxRender, .formatTag = "r32_uint",
		.surfaceFormat = UpscaleSurfaceFormat::r32Uint, .usageBits = 0u, .shared = true},
	{.binding = UpscaleBinding::upscaledOutput, .extentRule = UpscaleExtentRule::maxUpscale,
		.formatTag = "rgba16_sfloat", .surfaceFormat = UpscaleSurfaceFormat::rgba16Sfloat,
		.usageBits = 0u, .shared = true},
}};

// ── clear/discard/reset 动作表（manifest `actions` 数组序，6 类 15 条）─────────────────
constexpr std::array<UpscaleActionSpec, 15> kActionSpecs{{
	{.actionClass = UpscaleActionClass::firstExecutionClear,
		.target = UpscaleBinding::accumulation1},
	{.actionClass = UpscaleActionClass::firstExecutionClear,
		.target = UpscaleBinding::accumulation2},
	{.actionClass = UpscaleActionClass::firstExecutionClear, .target = UpscaleBinding::luma1},
	{.actionClass = UpscaleActionClass::firstExecutionClear, .target = UpscaleBinding::luma2},
	{.actionClass = UpscaleActionClass::resetClear, .target = UpscaleBinding::accumulation},
	{.actionClass = UpscaleActionClass::resetClear, .target = UpscaleBinding::spdMips},
	{.actionClass = UpscaleActionClass::resetClear, .target = UpscaleBinding::frameInfo,
		.clearValue = {-1.0f, 1.0f, 0.0f, 0.0f}},
	{.actionClass = UpscaleActionClass::clearReconstructedDepth,
		.target = UpscaleBinding::reconstructedPrevNearestDepth,
		.clearValue = {1.0f, 1.0f, 1.0f, 1.0f}},
	{.actionClass = UpscaleActionClass::clearSpdAtomic,
		.target = UpscaleBinding::spdAtomicCount},
	{.actionClass = UpscaleActionClass::discardAliasable,
		.target = UpscaleBinding::intermediateFp16x1, .discarded = true},
	{.actionClass = UpscaleActionClass::discardAliasable, .target = UpscaleBinding::shadingChange,
		.discarded = true},
	{.actionClass = UpscaleActionClass::discardAliasable, .target = UpscaleBinding::newLocks,
		.discarded = true},
	{.actionClass = UpscaleActionClass::discardAliasable,
		.target = UpscaleBinding::farthestDepthMip1, .discarded = true},
	{.actionClass = UpscaleActionClass::discardAliasable,
		.target = UpscaleBinding::dilatedReactiveMasks, .discarded = true},
	{.actionClass = UpscaleActionClass::clearSpdMips, .target = UpscaleBinding::spdMips},
}};

}  // namespace

/** @return 资源表（顺序 = manifest `resources`；23 项：19 内部 + 4 共享）。 */
export std::span<const UpscaleResourceSpec> upscaleResourceSpecs();

/** @return 8 个 pass 的绑定表（顺序 = ordinal；slot = 下标）。 */
export std::span<const UpscalePassSpec> upscalePassSpecs();

/** @return 15 条 clear/discard/reset 动作表（顺序 = manifest `actions`）。 */
export std::span<const UpscaleActionSpec> upscaleActionSpecs();

/**
 * 按 extent 规则解析一个资源的 {width, height}。
 * @param spec      资源表条目
 * @param maxRender 上下文 maxRenderSize（内部半分辨率按整数除 2）
 * @param maxUpscale 上下文 maxUpscaleSize
 * @return 解析后 extent
 */
export UpscaleExtent upscaleResolveResourceExtent(const UpscaleResourceSpec& spec,
	UpscaleExtent maxRender, UpscaleExtent maxUpscale);

/**
 * 按资源表条目解析 mip 数（`mipCount == 0` = 完整 mip 链）。
 * @param spec   资源表条目
 * @param extent 已解析 extent
 * @return mip 数（≥1）
 */
export uint32_t upscaleResolveResourceMipCount(const UpscaleResourceSpec& spec,
	UpscaleExtent extent);

/**
 * 逻辑绑定按相位解析到物理资源（`UpscaleBinding` 数值）。
 *
 * 别名规则与 vendor 逐位同语义：`accumulation`/`internalUpscaledColor`/`lumaHistory`/
 * `currentLuma`/`previousLuma` 按 `UpscaleParitySlots` 的 srv/uav 选；`rcasInput` = uav 侧的
 * `internalUpscaledColor`；`farthestDepth`/`lumaInstability` = `intermediateFp16x1`；
 * `spdMipsLevel*` = `spdMips`。
 * @param binding 逻辑绑定
 * @param isSrv   true = 取 SRV 侧；false = 取 UAV 侧
 * @param parity  当帧相位槽
 * @return 物理资源 id（`UpscaleBinding` 数值；无该角色 = -1）
 */
export int32_t upscaleResolveBindingId(UpscaleBinding binding, bool isSrv,
	const UpscaleParitySlots& parity);

/**
 * `clearReconstructedDepth` 的清值（深度反转换：inverted ? 0 : 1）。
 * @param depthInverted 上下文是否 inverted 深度
 * @return 清值（四通道同值）
 */
export float upscaleReconstructedDepthClear(bool depthInverted);

/** @return 资源表（顺序 = manifest `resources`）。 */
std::span<const UpscaleResourceSpec> upscaleResourceSpecs() {
	return kResourceSpecs;
}

/** @return 8 个 pass 的绑定表。 */
std::span<const UpscalePassSpec> upscalePassSpecs() {
	return kPassSpecs;
}

/** @return 15 条 clear/discard/reset 动作表。 */
std::span<const UpscaleActionSpec> upscaleActionSpecs() {
	return kActionSpecs;
}

/** @return 按 extent 规则解析的 {width, height}。 */
UpscaleExtent upscaleResolveResourceExtent(const UpscaleResourceSpec& spec,
	UpscaleExtent maxRender, UpscaleExtent maxUpscale) {
	switch (spec.extentRule) {
		case UpscaleExtentRule::maxRender: return maxRender;
		case UpscaleExtentRule::maxRenderHalf:
			return UpscaleExtent{maxRender.width / 2u, maxRender.height / 2u};
		case UpscaleExtentRule::maxUpscale: return maxUpscale;
		case UpscaleExtentRule::fixed:
			return UpscaleExtent{spec.fixedWidth, spec.fixedHeight};
	}
	return {};
}

/** @return 解析后 mip 数（`mipCount==0` = 完整 mip 链）。 */
uint32_t upscaleResolveResourceMipCount(const UpscaleResourceSpec& spec, UpscaleExtent extent) {
	if (spec.mipCount != 0u)
		return spec.mipCount;
	return upscaleFullMipChain(extent.width, extent.height);
}

/** @return 逻辑绑定按相位解析到的物理资源 id。 */
int32_t upscaleResolveBindingId(UpscaleBinding binding, bool isSrv,
	const UpscaleParitySlots& parity) {
	switch (binding) {
		case UpscaleBinding::accumulation:
			return isSrv ? parity.accumulationSrv : parity.accumulationUav;
		case UpscaleBinding::internalUpscaledColor:
			return isSrv ? parity.internalUpscaledSrv : parity.internalUpscaledUav;
		case UpscaleBinding::lumaHistory:
			return isSrv ? parity.lumaHistorySrv : parity.lumaHistoryUav;
		case UpscaleBinding::currentLuma:
			return isSrv ? parity.currentLumaSrv : parity.currentLumaUav;
		case UpscaleBinding::previousLuma:
			return isSrv ? parity.previousLumaSrv : parity.previousLumaUav;
		case UpscaleBinding::rcasInput: return parity.internalUpscaledUav;
		case UpscaleBinding::farthestDepth:
		case UpscaleBinding::lumaInstability:
			return static_cast<int32_t>(UpscaleBinding::intermediateFp16x1);
		case UpscaleBinding::spdMipsLevel0:
		case UpscaleBinding::spdMipsLevel1:
		case UpscaleBinding::spdMipsLevel2:
		case UpscaleBinding::spdMipsLevel3:
		case UpscaleBinding::spdMipsLevel4:
		case UpscaleBinding::spdMipsLevel5:
			return static_cast<int32_t>(UpscaleBinding::spdMips);
		default: return static_cast<int32_t>(binding);
	}
}

/** @return `clearReconstructedDepth` 的清值（inverted ? 0 : 1）。 */
float upscaleReconstructedDepthClear(bool depthInverted) {
	return depthInverted ? 0.0f : 1.0f;
}

}  // namespace Knodax
