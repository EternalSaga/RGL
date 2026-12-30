module;
// Vulkan C API（dev-only 探针；不链 vendor、不进交付路径）。
#include <vulkan/vulkan.h>

// fsr_own_contract_jitter —— 自家输入契约探针的 **jitter 符号/分母契约**（dev-only）。
//
// ## 与 vendor 探针的映射（口径差异必须明说）
//
// vendor `fsr_smoke` 的 jitter 判据走 `ENABLE_MOTION_VECTORS_JITTER_CANCELLATION`（在
// prepare_inputs 的 `dilatedMotionVectors` 上回读 `-(prev-cur)/targetSize`）。**自家现役
// 排列 = 基空间速度场、明确不开 jitter cancellation**（docs/FSR输入契约.md §3 成对红线；
// 阶段 3 scope cut），因此本探针改测自家实际消费 jitter 的那条同口径路径：
//   · `upscale_luma_instability.comp.slang` 当前帧采样 `uv + jitterOffset/renderSize`；
//   · 上一帧历史采样 `uv + previousFrameJitterOffset/previousFrameRenderSize`；
//   · 输出 `lumaHistory`（rgba16_sfloat）：通道 0 = 当前帧采样值、通道 1 = 上帧采样值。
// 靶 = 高精度（r16_sfloat）横/纵向线性 ramp；期望 = ramp 在「像素中心 + jitter」处的解析
// 值。符号取反或分母错成 upscaleSize（2×）都会使期望偏离 > 2e-3（实测判定容差 2e-3）。
//
// 同样验证 previous 语义 = 上一帧传入的 jitter（两帧序列：frame0 传 prev，frame1 传 cur）。

export module fsr_own_contract_jitter;

import kdxstd;
import upscale_types;
import upscale_params;
import upscale_tables;
import compute_push_types_generated;
import fsr_own_contract_vk;
import fsr_own_contract_res;
import fsr_own_contract_num;
import fsr_own_contract_probes;

namespace Knodax {

UpscaleLumaInstabilityPush pushLumaInstability(const UpscaleFrame& f)
{
	const auto& k = f.constants;
	return {.renderSize = {k.renderSize[0], k.renderSize[1]},
		.previousFrameRenderSize = {k.previousFrameRenderSize[0],
			k.previousFrameRenderSize[1]},
		.maxRenderSize = {k.maxRenderSize[0], k.maxRenderSize[1]},
		.deviceToViewDepth = {k.deviceToViewDepth[0], k.deviceToViewDepth[1],
			k.deviceToViewDepth[2], k.deviceToViewDepth[3]},
		.jitterOffset = {k.jitterOffset[0], k.jitterOffset[1]},
		.previousFrameJitterOffset = {k.previousFrameJitterOffset[0],
			k.previousFrameJitterOffset[1]},
		.deltaPreExposure = k.deltaPreExposure,
		.viewSpaceToMetersFactor = k.viewSpaceToMetersFactor};
}

constexpr VkImageUsageFlags kSampled = VK_IMAGE_USAGE_SAMPLED_BIT
	| VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kStorage = VK_IMAGE_USAGE_STORAGE_BIT | kSampled;

struct JitterCase {
	bool axisY;
	float prev;
	float cur;
};

/** 单条 jitter case：上传 ramp → 建两帧快照 → dispatch → 回读/断言。 */
void runOneJitterCase(VkCtx& c, const PassGpu& pg, const JitterCase& cs, uint32_t RW, uint32_t RH,
	uint32_t UW, uint32_t UH, ProbeAnchor anchor, Image& currentLuma, Image& histSrv,
	Image& histUav, ProbeOutcome& out)
{
	const uint32_t contextFlags = static_cast<uint32_t>(UpscaleContextFlag::highDynamicRange);
	const uint32_t dim = cs.axisY ? RH : RW;
	std::vector<uint8_t> curBytes;
	curBytes.reserve(size_t(RW) * RH * 2);
	std::vector<uint8_t> histBytes;
	histBytes.reserve(size_t(RW) * RH * 8);
	for (uint32_t y = 0; y < RH; ++y)
		for (uint32_t x = 0; x < RW; ++x) {
			const float t = cs.axisY ? float(y) : float(x);
			const float value = (t + 0.5f) / float(dim);
			appendHalf(curBytes, value);
			for (int ch = 0; ch < 4; ++ch)
				appendHalf(histBytes, value);
		}
	uploadImage(c, currentLuma, curBytes);
	uploadImage(c, histSrv, histBytes);

	const float prevAxis = cs.prev;
	const float curAxis = cs.cur;
	UpscaleContext ctx = upscaleCreateContext(UpscaleExtent{RW, RH}, UpscaleExtent{UW, UH},
		UpscaleTunables{});
	UpscaleDispatchDesc d0 = baseDispatch(RW, RH, UW, UH);
	d0.jitterOffset[0] = cs.axisY ? 0.0f : prevAxis;
	d0.jitterOffset[1] = cs.axisY ? prevAxis : 0.0f;
	(void)upscaleBuildFrame(ctx, d0, contextFlags);
	UpscaleDispatchDesc d1 = baseDispatch(RW, RH, UW, UH);
	d1.reset = false;
	d1.jitterOffset[0] = cs.axisY ? 0.0f : curAxis;
	d1.jitterOffset[1] = cs.axisY ? curAxis : 0.0f;
	const UpscaleFrame f = upscaleBuildFrame(ctx, d1, contextFlags);
	const UpscaleLumaInstabilityPush push = pushLumaInstability(f);
	const UpscalePassDispatch groups
		= f.dispatch[static_cast<size_t>(UpscalePass::lumaInstability)];
	dispatchOnce(c, pg, &push, static_cast<uint32_t>(sizeof(push)), groups.x, groups.y,
		groups.z);

	const std::vector<uint8_t> px = readBackImage(c, histUav);
	const uint32_t cx = RW / 2;
	const uint32_t cy = RH / 2;
	const size_t base = (size_t(cy) * RW + cx) * 4;
	const uint16_t* h = reinterpret_cast<const uint16_t*>(px.data());
	const float gotCur = halfToFloat(h[base + 0]);
	const float gotPrev = halfToFloat(h[base + 1]);
	const float centerCoord = cs.axisY ? float(cy) : float(cx);
	const float denom = anchor == ProbeAnchor::jitterExpectUpscale
		? float(dim * 2) : float(dim);
	const float expPrev = anchor == ProbeAnchor::jitterExpectFlip ? -prevAxis : prevAxis;
	const float expCur = anchor == ProbeAnchor::jitterExpectFlip ? -curAxis : curAxis;
	const float wantCur = (centerCoord + expCur * float(dim) / denom + 0.5f) / float(dim);
	const float wantPrev = (centerCoord + expPrev * float(dim) / denom + 0.5f) / float(dim);
	const bool okCur = std::fabs(gotCur - wantCur) < 2e-3f;
	const bool okPrev = std::fabs(gotPrev - wantPrev) < 2e-3f;
	out.lines.push_back("probe jitter: axis=" + std::string(cs.axisY ? "y" : "x") + " prev=("
		+ fmt6(cs.axisY ? 0.0f : prevAxis) + ", " + fmt6(cs.axisY ? prevAxis : 0.0f)
		+ ") cur=(" + fmt6(cs.axisY ? 0.0f : curAxis) + ", "
		+ fmt6(cs.axisY ? curAxis : 0.0f) + ") -> current=" + fmt6(gotCur) + " expect "
		+ fmt6(wantCur) + ", previous=" + fmt6(gotPrev) + " expect " + fmt6(wantPrev) + " "
		+ ((okCur && okPrev) ? "OK" : "**FAIL**"));
	if (!okCur || !okPrev) {
		out.ok = false;
		out.errors.push_back("probe jitter 不符（单条）");
	}
}

/** 契约 ④（映射口径）：jitter 内容位移符号/分母/previous 语义（5 条子判据）。 */
export ProbeOutcome runJitterProbe(VkCtx& c, const std::string& shaderDir, ProbeAnchor anchor)
{
	ProbeOutcome out;
	const uint32_t RW = 16, RH = 8, UW = 32, UH = 16;
	ImageArena arena(c);
	Image& exposure = arena.add(1, 1, VK_FORMAT_R32G32_SFLOAT, kSampled,
		VK_IMAGE_ASPECT_COLOR_BIT, 8);
	Image& masks = arena.add(RW, RH, VK_FORMAT_R8G8B8A8_UNORM, kSampled,
		VK_IMAGE_ASPECT_COLOR_BIT, 4);
	Image& dilatedMv = arena.add(RW, RH, VK_FORMAT_R16G16_SFLOAT, kSampled,
		VK_IMAGE_ASPECT_COLOR_BIT, 4);
	Image& histSrv = arena.add(RW, RH, VK_FORMAT_R16G16B16A16_SFLOAT, kSampled,
		VK_IMAGE_ASPECT_COLOR_BIT, 8);
	Image& currentLuma = arena.add(RW, RH, VK_FORMAT_R16_SFLOAT, kSampled,
		VK_IMAGE_ASPECT_COLOR_BIT, 2);
	Image& histUav = arena.add(RW, RH, VK_FORMAT_R16G16B16A16_SFLOAT, kStorage,
		VK_IMAGE_ASPECT_COLOR_BIT, 8);
	Image& instab = arena.add(RW, RH, VK_FORMAT_R16_SFLOAT, kStorage,
		VK_IMAGE_ASPECT_COLOR_BIT, 2);
	const VkSampler sampler = createLinearClampSampler(c);

	// 绑定序 = upscale_luma_instability.comp.slang：0..4 srv / 5..6 uav / 7 sampler。
	const std::vector<DescriptorBinding> bindings = {
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, arena.view(exposure), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, arena.view(masks), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, arena.view(dilatedMv), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, arena.view(histSrv), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, arena.view(currentLuma), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, arena.view(histUav), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, arena.view(instab), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_SAMPLER, VK_NULL_HANDLE, sampler},
	};
	PipelineScope pipe(c);
	buildPipeline(c, pipe.pg, shaderDir + "/upscale_luma_instability.comp.spv", bindings,
		static_cast<uint32_t>(sizeof(UpscaleLumaInstabilityPush)));

	std::vector<uint8_t> expBytes;
	appendF32(expBytes, 1.0f);
	appendF32(expBytes, 0.0f);
	uploadImage(c, exposure, expBytes);
	const std::vector<uint8_t> mvZero(size_t(RW) * RH * 4, 0u);
	uploadImage(c, dilatedMv, mvZero);
	std::vector<uint8_t> maskBytes;
	maskBytes.reserve(size_t(RW) * RH * 4);
	for (uint32_t i = 0; i < RW * RH; ++i) {
		maskBytes.push_back(0u);
		maskBytes.push_back(0u);
		maskBytes.push_back(0u);
		maskBytes.push_back(255u);  // accumulation=1.0 > 0.9 → 走 luma 比较分支
	}
	uploadImage(c, masks, maskBytes);

	const JitterCase cases[] = {
		{false, 0.0f, 0.5f},
		{false, 0.0f, -0.5f},
		{false, 0.5f, -0.5f},
		{true, 0.0f, 0.5f},
		{true, 0.0f, -0.5f},
	};
	for (const auto& cs : cases)
		runOneJitterCase(c, pipe.pg, cs, RW, RH, UW, UH, anchor, currentLuma, histSrv, histUav,
			out);
	vkDestroySampler(c.device, sampler, nullptr);
	return out;
}

}  // namespace Knodax
