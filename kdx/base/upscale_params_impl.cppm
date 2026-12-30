module;
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
// 派生自 FidelityFX SDK v1.1.4（commit c6efa6b）FSR3-upscaler host 侧常量准备；
// 版权与许可声明见 upscale_params.cppm 文件头（同源文件组）。
export module upscale_params:impl;

import kdxstd;
import upscale_params;
import upscale_types;

// upscale_params 的实现分区（`upscale_params:impl`）：vendor 常量公式 + 跨帧状态机 +
// SPD/RCAS/LUT 算术。接口 BMI 只留类型/声明（`upscaleBuildFrame` 拆成小 helper 守函数
// 复杂度/行数红线；接口侧不承载函数体）。

namespace Knodax {
namespace {

/** float 位模式（golden 位对拍/半精度打包用）。 */
uint32_t upscaleFloatBits(float v) {
	return std::bit_cast<uint32_t>(v);
}

/**  IEEE float32 → binary16（就近偶数；对齐 vendor `ffxF32ToF16` 的工作点表）。 */
uint16_t upscaleFloatToHalf(float f) {
	const uint32_t x = upscaleFloatBits(f);
	const uint32_t sign = (x >> 16u) & 0x8000u;
	int32_t exp = static_cast<int32_t>((x >> 23u) & 0xFFu) - 127 + 15;
	uint32_t man = x & 0x7FFFFFu;
	if (exp <= 0) {
		if (exp < -10)
			return static_cast<uint16_t>(sign);
		man |= 0x800000u;
		const int shift = 14 - exp;
		uint32_t m = man >> shift;
		if ((man >> (shift - 1)) & 1u)
			++m;
		return static_cast<uint16_t>(sign | m);
	}
	if (exp >= 31)
		return static_cast<uint16_t>(sign | 0x7C00u);
	uint32_t m = man >> 13u;
	if (man & 0x1000u)
		++m;
	if (m == 0x400u) {
		m = 0;
		++exp;
	}
	if (exp >= 31)
		return static_cast<uint16_t>(sign | 0x7C00u);
	return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10u) | m);
}

/**  vendor `setupDeviceDepthToViewSpaceDepthParams` 同序同式。 */
void setupDeviceDepthToViewSpaceDepth(UpscaleConstants& c, const UpscaleDispatchDesc& d,
	bool bInverted, bool bInfinite) {
	float fMin = std::min(d.cameraNear, d.cameraFar);
	float fMax = std::max(d.cameraNear, d.cameraFar);
	if (bInverted) {
		const float tmp = fMin;
		fMin = fMax;
		fMax = tmp;
	}
	const float fQ = fMax / (fMin - fMax);
	const float dConst = -1.0f;
	const float eps = std::numeric_limits<float>::epsilon();
	const float matrixElemC[2][2] = {
		{fQ, -1.0f - eps},
		{fQ, 0.0f + eps},
	};
	const float matrixElemE[2][2] = {
		{fQ * fMin, -fMin - eps},
		{fQ * fMin, fMax},
	};
	const int invIdx = bInverted ? 1 : 0;
	const int infIdx = bInfinite ? 1 : 0;
	c.deviceToViewDepth[0] = dConst * matrixElemC[invIdx][infIdx];
	c.deviceToViewDepth[1] = matrixElemE[invIdx][infIdx];
	const float aspect = static_cast<float>(d.renderSize.width)
		/ static_cast<float>(d.renderSize.height);
	const float cotHalfFovY = std::cos(0.5f * d.cameraFovAngleVertical)
		/ std::sin(0.5f * d.cameraFovAngleVertical);
	const float a = cotHalfFovY / aspect;
	const float b = cotHalfFovY;
	c.deviceToViewDepth[2] = 1.0f / a;
	c.deviceToViewDepth[3] = 1.0f / b;
}

/**  填 ping-pong 相位槽（`resourceFrameIndex & 1` 选 srv/uav，逐位同 vendor）。 */
UpscaleParitySlots resolveParity(bool isOddFrame) {
	UpscaleParitySlots p{};
	const auto pick = [isOddFrame](UpscaleBinding evenRes, UpscaleBinding oddRes) {
		return static_cast<int32_t>(isOddFrame ? oddRes : evenRes);
	};
	p.accumulationSrv = pick(UpscaleBinding::accumulation1, UpscaleBinding::accumulation2);
	p.accumulationUav = pick(UpscaleBinding::accumulation2, UpscaleBinding::accumulation1);
	p.internalUpscaledSrv
		= pick(UpscaleBinding::internalUpscaledColor1, UpscaleBinding::internalUpscaledColor2);
	p.internalUpscaledUav
		= pick(UpscaleBinding::internalUpscaledColor2, UpscaleBinding::internalUpscaledColor1);
	p.lumaHistorySrv = pick(UpscaleBinding::lumaHistory1, UpscaleBinding::lumaHistory2);
	p.lumaHistoryUav = pick(UpscaleBinding::lumaHistory2, UpscaleBinding::lumaHistory1);
	p.currentLumaSrv = pick(UpscaleBinding::luma1, UpscaleBinding::luma2);
	p.currentLumaUav = p.currentLumaSrv;
	p.previousLumaSrv = pick(UpscaleBinding::luma2, UpscaleBinding::luma1);
	p.previousLumaUav = -1;
	p.intermediateFp16x1Srv = static_cast<int32_t>(UpscaleBinding::intermediateFp16x1);
	p.intermediateFp16x1Uav = static_cast<int32_t>(UpscaleBinding::intermediateFp16x1);
	return p;
}

/**  可训练参数组 → 常量块（单一来源；离散常量不在此）。 */
void applyTunablesToConstants(UpscaleConstants& c, const UpscaleTunables& t) {
	c.velocityFactor = t.velocityFactor;
	c.reactivenessScale = t.reactivenessScale;
	c.shadingChangeScale = t.shadingChangeScale;
	c.accumulationAddedPerFrame = t.accumulationAddedPerFrame;
	c.minDisocclusionAccumulation = t.minDisocclusionAccumulation;
}

/**  逐帧位移/尺寸/相机/深度常量（previous* 前移 + 本帧更新）。 */
void updateGeometryConstants(UpscaleContext& ctx, UpscaleConstants& c,
	const UpscaleDispatchDesc& d, bool bInverted, bool bInfinite) {
	c.previousFrameJitterOffset[0] = c.jitterOffset[0];
	c.previousFrameJitterOffset[1] = c.jitterOffset[1];
	c.jitterOffset[0] = d.jitterOffset[0];
	c.jitterOffset[1] = d.jitterOffset[1];
	c.previousFrameRenderSize[0] = c.renderSize[0];
	c.previousFrameRenderSize[1] = c.renderSize[1];
	c.renderSize[0] = static_cast<int32_t>(d.renderSize.width);
	c.renderSize[1] = static_cast<int32_t>(d.renderSize.height);
	c.maxRenderSize[0] = ctx.maxRenderSize[0];
	c.maxRenderSize[1] = ctx.maxRenderSize[1];
	c.maxUpscaleSize[0] = ctx.maxUpscaleSize[0];
	c.maxUpscaleSize[1] = ctx.maxUpscaleSize[1];
	const float aspectRatio
		= static_cast<float>(d.renderSize.width) / static_cast<float>(d.renderSize.height);
	const float cameraAngleHorizontal
		= std::atan(std::tan(d.cameraFovAngleVertical / 2.0f) * aspectRatio) * 2.0f;
	c.tanHalfFOV = std::tan(cameraAngleHorizontal * 0.5f);
	c.viewSpaceToMetersFactor
		= (d.viewSpaceToMetersFactor > 0.0f) ? d.viewSpaceToMetersFactor : 1.0f;
	setupDeviceDepthToViewSpaceDepth(c, d, bInverted, bInfinite);
	c.previousFrameUpscaleSize[0] = c.upscaleSize[0];
	c.previousFrameUpscaleSize[1] = c.upscaleSize[1];
	if (d.upscaleSize.width == 0u && d.upscaleSize.height == 0u) {
		c.upscaleSize[0] = ctx.maxUpscaleSize[0];
		c.upscaleSize[1] = ctx.maxUpscaleSize[1];
	} else {
		c.upscaleSize[0] = static_cast<int32_t>(d.upscaleSize.width);
		c.upscaleSize[1] = static_cast<int32_t>(d.upscaleSize.height);
	}
	c.downscaleFactor[0] = static_cast<float>(c.renderSize[0])
		/ static_cast<float>(c.upscaleSize[0]);
	c.downscaleFactor[1] = static_cast<float>(c.renderSize[1])
		/ static_cast<float>(c.upscaleSize[1]);
}

/**  曝光/速度场缩放/抖动抵消/相位计数/时间/帧号常量更新。 */
void updateTemporalConstants(UpscaleContext& ctx, UpscaleConstants& c,
	const UpscaleDispatchDesc& d, bool resetAccumulation, bool bDisplayMv, bool bJitterCancel) {
	c.deltaPreExposure = 1.0f;
	ctx.previousFramePreExposure = ctx.preExposure;
	ctx.preExposure = (d.preExposure != 0.0f) ? d.preExposure : 1.0f;
	if (ctx.previousFramePreExposure > 0.0f)
		c.deltaPreExposure = ctx.preExposure / ctx.previousFramePreExposure;
	const int32_t targetW = bDisplayMv ? c.upscaleSize[0] : c.renderSize[0];
	const int32_t targetH = bDisplayMv ? c.upscaleSize[1] : c.renderSize[1];
	c.motionVectorScale[0] = d.motionVectorScale[0] / static_cast<float>(targetW);
	c.motionVectorScale[1] = d.motionVectorScale[1] / static_cast<float>(targetH);
	if (bJitterCancel) {
		c.motionVectorJitterCancellation[0]
			= (ctx.previousJitterOffset[0] - c.jitterOffset[0]) / static_cast<float>(targetW);
		c.motionVectorJitterCancellation[1]
			= (ctx.previousJitterOffset[1] - c.jitterOffset[1]) / static_cast<float>(targetH);
		ctx.previousJitterOffset[0] = c.jitterOffset[0];
		ctx.previousJitterOffset[1] = c.jitterOffset[1];
	}
	const int32_t phaseTarget
		= upscaleJitterPhaseCount(d.renderSize.width, static_cast<uint32_t>(c.upscaleSize[0]));
	if (resetAccumulation || c.jitterPhaseCount == 0.0f) {
		c.jitterPhaseCount = static_cast<float>(phaseTarget);
	} else {
		const int32_t phaseDelta = static_cast<int32_t>(
			static_cast<float>(phaseTarget) - c.jitterPhaseCount);
		if (phaseDelta > 0)
			c.jitterPhaseCount += 1.0f;
		else if (phaseDelta < 0)
			c.jitterPhaseCount -= 1.0f;
	}
	c.deltaTime = std::max(0.0f, std::min(1.0f, d.frameTimeDelta / 1000.0f));
	if (resetAccumulation)
		c.frameIndex = 0.0f;
	else
		c.frameIndex += 1.0f;
}

/**  8 个 pass 的 dispatch 组数 + SPD/RCAS 次级常量。 */
void buildPassDispatches(UpscaleFrame& out, const UpscaleDispatchDesc& d) {
	const UpscaleConstants& c = out.constants;
	const int32_t threadGroup = 8;
	const int32_t srcX = (c.renderSize[0] + (threadGroup - 1)) / threadGroup;
	const int32_t srcY = (c.renderSize[1] + (threadGroup - 1)) / threadGroup;
	const int32_t dstX = (c.upscaleSize[0] + (threadGroup - 1)) / threadGroup;
	const int32_t dstY = (c.upscaleSize[1] + (threadGroup - 1)) / threadGroup;
	const int32_t shadingX = (static_cast<int32_t>(c.renderSize[0] * 0.5f) + (threadGroup - 1))
		/ threadGroup;
	const int32_t shadingY = (static_cast<int32_t>(c.renderSize[1] * 0.5f) + (threadGroup - 1))
		/ threadGroup;
	const UpscaleSpdSetupResult spd = upscaleSpdSetup(d.renderSize);
	out.spd = spd.constants;
	out.spd.renderSize[0] = d.renderSize.width;
	out.spd.renderSize[1] = d.renderSize.height;
	out.rcas = upscaleRcasConfig(out.tunables.sharpness);
	const auto dims = [](int32_t x, int32_t y) {
		return UpscalePassDispatch{static_cast<uint32_t>(x), static_cast<uint32_t>(y), 1u};
	};
	out.dispatch[static_cast<uint32_t>(UpscalePass::prepareInputs)] = dims(srcX, srcY);
	out.dispatch[static_cast<uint32_t>(UpscalePass::lumaPyramid)]
		= dims(static_cast<int32_t>(spd.dispatch.x), static_cast<int32_t>(spd.dispatch.y));
	out.dispatch[static_cast<uint32_t>(UpscalePass::shadingChangePyramid)]
		= dims(static_cast<int32_t>(spd.dispatch.x), static_cast<int32_t>(spd.dispatch.y));
	out.dispatch[static_cast<uint32_t>(UpscalePass::shadingChange)] = dims(shadingX, shadingY);
	out.dispatch[static_cast<uint32_t>(UpscalePass::prepareReactivity)] = dims(srcX, srcY);
	out.dispatch[static_cast<uint32_t>(UpscalePass::lumaInstability)] = dims(srcX, srcY);
	out.dispatch[static_cast<uint32_t>(UpscalePass::accumulateSharpen)] = dims(dstX, dstY);
	const int32_t rcasX = (c.upscaleSize[0] + 15) / 16;
	const int32_t rcasY = (c.upscaleSize[1] + 15) / 16;
	out.dispatch[static_cast<uint32_t>(UpscalePass::rcas)]
		= out.tunables.enableSharpening ? dims(rcasX, rcasY) : UpscalePassDispatch{0u, 0u, 0u};
}

}  // namespace

/** 相位槽解析单源（声明与契约见接口）。 */
UpscaleParitySlots upscaleParitySlots(bool isOddFrame) {
	return resolveParity(isOddFrame);
}

UpscaleContext upscaleCreateContext(UpscaleExtent maxRender, UpscaleExtent maxUpscale,
	UpscaleTunables tunables) {
	UpscaleContext ctx{};
	ctx.firstExecution = true;
	ctx.resourceFrameIndex = 0u;
	ctx.maxRenderSize[0] = static_cast<int32_t>(maxRender.width);
	ctx.maxRenderSize[1] = static_cast<int32_t>(maxRender.height);
	ctx.maxUpscaleSize[0] = static_cast<int32_t>(maxUpscale.width);
	ctx.maxUpscaleSize[1] = static_cast<int32_t>(maxUpscale.height);
	ctx.tunables = tunables;
	ctx.constants.maxUpscaleSize[0] = ctx.maxUpscaleSize[0];
	ctx.constants.maxUpscaleSize[1] = ctx.maxUpscaleSize[1];
	applyTunablesToConstants(ctx.constants, tunables);
	return ctx;
}

int32_t upscaleJitterPhaseCount(uint32_t renderWidth, uint32_t displayWidth) {
	const float basePhaseCount = 8.0f;
	const float ratio = static_cast<float>(displayWidth) / static_cast<float>(renderWidth);
	const float scaled = std::pow(ratio, 2.0f);
	return static_cast<int32_t>(basePhaseCount * scaled);
}

UpscaleRcasConstants upscaleRcasConfig(float sharpness) {
	const float remapped = (-2.0f * sharpness) + 2.0f;
	const float s = std::exp2(-remapped);
	UpscaleRcasConstants out{};
	out.rcasConfig[0] = upscaleFloatBits(s);
	const uint16_t h = upscaleFloatToHalf(s);
	out.rcasConfig[1] = static_cast<uint32_t>(h) | (static_cast<uint32_t>(h) << 16u);
	out.rcasConfig[2] = 0u;
	out.rcasConfig[3] = 0u;
	return out;
}

UpscaleSpdSetupResult upscaleSpdSetup(UpscaleExtent renderSize) {
	UpscaleSpdSetupResult out{};
	const uint32_t left = 0u;
	const uint32_t top = 0u;
	const uint32_t width = renderSize.width;
	const uint32_t height = renderSize.height;
	const uint32_t endIndexX = width > 0u ? (left + width - 1u) / 64u : 0u;
	const uint32_t endIndexY = height > 0u ? (top + height - 1u) / 64u : 0u;
	const uint32_t offsetX = left / 64u;
	const uint32_t offsetY = top / 64u;
	const uint32_t dgx = endIndexX + 1u - offsetX;
	const uint32_t dgy = endIndexY + 1u - offsetY;
	out.dispatch.x = dgx;
	out.dispatch.y = dgy;
	out.dispatch.z = 1u;
	out.constants.workGroupOffset[0] = offsetX;
	out.constants.workGroupOffset[1] = offsetY;
	out.constants.numworkGroups = dgx * dgy;
	const uint32_t resolution = std::max(width, height);
	const float lg = std::floor(std::log2(static_cast<float>(resolution)));
	out.constants.mips = static_cast<uint32_t>(std::min(lg, 12.0f));
	out.constants.renderSize[0] = width;
	out.constants.renderSize[1] = height;
	return out;
}

float upscaleLanczos2(float value) {
	constexpr float kPi = 3.14159f;
	constexpr float kEpsilon = 1e-06f;
	if (std::fabs(value) < kEpsilon)
		return 1.0f;
	const float a = kPi * value;
	const float b = 0.5f * kPi * value;
	return (std::sin(a) / a) * (std::sin(b) / b);
}

std::array<int16_t, kUpscaleLanczosLutWidth> upscaleLanczos2Lut() {
	std::array<int16_t, kUpscaleLanczosLutWidth> weights{};
	for (uint32_t i = 0; i < kUpscaleLanczosLutWidth; ++i) {
		const float x = 2.0f * static_cast<float>(i)
			/ static_cast<float>(kUpscaleLanczosLutWidth - 1u);
		weights[i] = static_cast<int16_t>(std::round(upscaleLanczos2(x) * 32767.0f));
	}
	return weights;
}

UpscaleFrame upscaleBuildFrame(UpscaleContext& ctx, const UpscaleDispatchDesc& d,
	uint32_t contextFlags) {
	const bool bInverted = upscaleHasFlag(contextFlags, UpscaleContextFlag::depthInverted);
	const bool bInfinite = upscaleHasFlag(contextFlags, UpscaleContextFlag::depthInfinite);
	const bool bDisplayMv
		= upscaleHasFlag(contextFlags, UpscaleContextFlag::displayResolutionMotionVectors);
	const bool bJitterCancel
		= upscaleHasFlag(contextFlags, UpscaleContextFlag::motionVectorJitterCancellation);
	const bool resetAccumulation = d.reset || ctx.firstExecution;
	ctx.firstExecution = false;

	UpscaleFrame out{};
	const uint32_t frameSlot = ctx.resourceFrameIndex;
	const bool isOdd = (frameSlot & 1u) != 0u;
	out.resourceFrameIndex = frameSlot;
	out.isOddFrame = isOdd;
	out.resetAccumulation = resetAccumulation;
	out.parity = resolveParity(isOdd);
	out.tunables = ctx.tunables;
	UpscaleConstants& c = ctx.constants;
	applyTunablesToConstants(c, ctx.tunables);
	updateGeometryConstants(ctx, c, d, bInverted, bInfinite);
	updateTemporalConstants(ctx, c, d, resetAccumulation, bDisplayMv, bJitterCancel);
	out.constants = c;
	buildPassDispatches(out, d);
	ctx.resourceFrameIndex = (ctx.resourceFrameIndex + 1u) % kUpscaleMaxQueuedFrames;
	return out;
}

}  // namespace Knodax
