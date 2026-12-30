module;
// Vulkan C API（dev-only 探针；不链 vendor、不进交付路径）。
#include <vulkan/vulkan.h>

// fsr_own_contract_probes —— 自家输入契约探针的 **prepare_inputs 三条契约**（dev-only）：
//
//   ① 速度场：stored = input × params.motionVectorScale / renderSize（scale 是分子、分母 =
//      renderSize、无隐藏取负；口径 → docs/FSR输入契约.md §1）。靶与 vendor `fsr_smoke`
//      同形：喂像素单位 MV + 回读自家 dilatedMotionVectors（rg16_sfloat）。
//   ② 深度「最近」方向：上半 0.2 近 / 下半 1.0 远的分层靶，回读自家 dilatedDepth；非
//      inverted 时 9 邻域取最小 ⟹ 分界线下方第一行被近值拉成 0.2（口径 → 同文 §2）。
//   ③ 真实深度格式：同一分层靶搬到 `VK_FORMAT_D32_SFLOAT`（真实渲染器深度格式），期望值
//      与 ② 完全相同（口径 → 同文 §2；自家 shader 用 Texture2D<float> fetched read）。
//
// 数值常量/期望来自公开契约与靶本身，不从 shader/实现反推；push 常量由自家
// `upscale_params::upscaleBuildFrame` 单源产出（不照抄 vendor API/常量）。

export module fsr_own_contract_probes;

import kdxstd;
import upscale_types;
import upscale_params;
import upscale_tables;
import compute_push_types_generated;
import fsr_own_contract_vk;
import fsr_own_contract_res;
import fsr_own_contract_num;

namespace Knodax {

/** 反向锚模式（script 用：故意改期望/靶，验证对应判据不是空断言）。 */
export enum class ProbeAnchor : uint8_t {
	none = 0,
	mvExpectUpscale,   ///< 期望分母错用 upscaleSize → mv 探针必 FAIL
	mvExpectFlip,      ///< 期望符号取反 → mv 探针必 FAIL
	mvInputNegate,     ///< 靶输入取反、期望不变 → mv 探针必 FAIL
	jitterExpectFlip,  ///< 期望 jitter 符号取反 → jitter 探针必 FAIL
	jitterExpectUpscale,  ///< 期望 jitter 分母错用 upscaleSize → jitter 探针必 FAIL
	depthTargetSwap,   ///< 深度分层靶上下对调 → depth / depthFmt 探针必 FAIL
	depthfmtExpectFlip,  ///< 只翻转 probe 4 期望 → depth 过、depthFmt 必 FAIL
};

export struct ProbeOutcome {
	bool ok = true;
	std::vector<std::string> lines;
	std::vector<std::string> errors;
};

UpscalePrepareInputsPush pushPrepareInputs(const UpscaleFrame& f)
{
	const auto& k = f.constants;
	return {.renderSize = {k.renderSize[0], k.renderSize[1]},
		.deviceToViewDepth = {k.deviceToViewDepth[0], k.deviceToViewDepth[1],
			k.deviceToViewDepth[2], k.deviceToViewDepth[3]},
		.motionVectorScale = {k.motionVectorScale[0], k.motionVectorScale[1]},
		.viewSpaceToMetersFactor = k.viewSpaceToMetersFactor};
}

export UpscaleDispatchDesc baseDispatch(uint32_t renderW, uint32_t renderH, uint32_t upscaleW,
	uint32_t upscaleH)
{
	UpscaleDispatchDesc d{};
	d.frameTimeDelta = 16.6f;
	d.preExposure = 1.0f;
	d.cameraNear = 0.1f;
	d.cameraFar = 1000.0f;
	d.cameraFovAngleVertical = 1.0f;
	d.viewSpaceToMetersFactor = 0.0f;
	d.renderSize = UpscaleExtent{renderW, renderH};
	d.upscaleSize = UpscaleExtent{upscaleW, upscaleH};
	d.reset = true;
	return d;
}

constexpr VkImageUsageFlags kSampled = VK_IMAGE_USAGE_SAMPLED_BIT
	| VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kStorage = VK_IMAGE_USAGE_STORAGE_BIT | kSampled;
constexpr uint32_t kContextFlags = static_cast<uint32_t>(UpscaleContextFlag::highDynamicRange);

struct MotionCase {
	float inX, inY;
	float scaleX, scaleY;
};

/** 契约 ①：速度场 scale/分母/符号（3 条判据）。 */
export ProbeOutcome runMotionProbe(VkCtx& c, const std::string& shaderDir, ProbeAnchor anchor)
{
	ProbeOutcome out;
	const uint32_t RW = 640, RH = 360, UW = 1280, UH = 720;
	ImageArena arena(c);
	Image& motion = arena.add(RW, RH, VK_FORMAT_R16G16_SFLOAT, kSampled,
		VK_IMAGE_ASPECT_COLOR_BIT, 4);
	Image& depth = arena.add(RW, RH, VK_FORMAT_R32_SFLOAT, kSampled, VK_IMAGE_ASPECT_COLOR_BIT, 4);
	Image& color = arena.add(RW, RH, VK_FORMAT_R16G16B16A16_SFLOAT, kSampled,
		VK_IMAGE_ASPECT_COLOR_BIT, 8);
	Image& dilatedMv = arena.add(RW, RH, VK_FORMAT_R16G16_SFLOAT, kStorage,
		VK_IMAGE_ASPECT_COLOR_BIT, 4);
	Image& dilatedDepth = arena.add(RW, RH, VK_FORMAT_R32_SFLOAT, kStorage,
		VK_IMAGE_ASPECT_COLOR_BIT, 4);
	Image& reconDepth = arena.add(RW, RH, VK_FORMAT_R32_UINT, kStorage,
		VK_IMAGE_ASPECT_COLOR_BIT, 4);
	Image& farthestDepth = arena.add(RW, RH, VK_FORMAT_R16_SFLOAT, kStorage,
		VK_IMAGE_ASPECT_COLOR_BIT, 2);
	Image& currentLuma = arena.add(RW, RH, VK_FORMAT_R16_SFLOAT, kStorage,
		VK_IMAGE_ASPECT_COLOR_BIT, 2);

	const std::vector<DescriptorBinding> bindings = {
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, arena.view(motion), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, arena.view(depth), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, arena.view(color), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, arena.view(dilatedMv), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, arena.view(dilatedDepth), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, arena.view(reconDepth), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, arena.view(farthestDepth), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, arena.view(currentLuma), VK_NULL_HANDLE},
	};
	PipelineScope pipe(c);
	buildPipeline(c, pipe.pg, shaderDir + "/upscale_prepare_inputs.comp.spv", bindings,
		static_cast<uint32_t>(sizeof(UpscalePrepareInputsPush)));

	std::vector<uint8_t> depthBytes;
	depthBytes.reserve(size_t(RW) * RH * 4);
	for (uint32_t i = 0; i < RW * RH; ++i)
		appendF32(depthBytes, 0.5f);
	uploadImage(c, depth, depthBytes);
	const std::vector<uint8_t> colorBytes(size_t(RW) * RH * 8, 0u);
	uploadImage(c, color, colorBytes);

	// 期望 = 契约式 input × scale / renderSize（分母若错成 upscaleSize 会差 2 倍）。
	const MotionCase cases[] = {
		{8.0f, 0.0f, 1.0f, 1.0f},
		{-8.0f, 0.0f, 1.0f, 1.0f},
		{8.0f, 4.0f, 2.0f, 0.5f},
	};
	for (const auto& cs : cases) {
		const float actualInX = anchor == ProbeAnchor::mvInputNegate ? -cs.inX : cs.inX;
		const float actualInY = anchor == ProbeAnchor::mvInputNegate ? -cs.inY : cs.inY;
		std::vector<uint8_t> mvBytes;
		mvBytes.reserve(size_t(RW) * RH * 4);
		for (uint32_t i = 0; i < RW * RH; ++i) {
			appendHalf(mvBytes, actualInX);
			appendHalf(mvBytes, actualInY);
		}
		uploadImage(c, motion, mvBytes);
		clearImageToUint(c, reconDepth, 0x3f800000u);  // 标准深度清 1.0f（位模式）

		UpscaleContext ctx = upscaleCreateContext(UpscaleExtent{RW, RH}, UpscaleExtent{UW, UH},
			UpscaleTunables{});
		UpscaleDispatchDesc d = baseDispatch(RW, RH, UW, UH);
		d.motionVectorScale[0] = cs.scaleX;
		d.motionVectorScale[1] = cs.scaleY;
		const UpscaleFrame f = upscaleBuildFrame(ctx, d, kContextFlags);
		const UpscalePrepareInputsPush push = pushPrepareInputs(f);
		const UpscalePassDispatch groups
			= f.dispatch[static_cast<size_t>(UpscalePass::prepareInputs)];
		dispatchOnce(c, pipe.pg, &push, static_cast<uint32_t>(sizeof(push)), groups.x, groups.y,
			groups.z);

		const std::vector<uint8_t> px = readBackImage(c, dilatedMv);
		const size_t center = size_t(dilatedMv.h / 2) * dilatedMv.w + dilatedMv.w / 2;
		const uint16_t* h = reinterpret_cast<const uint16_t*>(px.data());
		const float gotX = halfToFloat(h[center * 2 + 0]);
		const float gotY = halfToFloat(h[center * 2 + 1]);
		const float denomX = anchor == ProbeAnchor::mvExpectUpscale ? float(UW) : float(RW);
		const float denomY = anchor == ProbeAnchor::mvExpectUpscale ? float(UH) : float(RH);
		float wantX = cs.inX * cs.scaleX / denomX;
		float wantY = cs.inY * cs.scaleY / denomY;
		if (anchor == ProbeAnchor::mvExpectFlip)
			wantX = -wantX;
		const bool okX = std::fabs(gotX - wantX) < 1e-3f;
		const bool okY = std::fabs(gotY - wantY) < 1e-3f;
		out.lines.push_back("probe mv: input (" + fmt6(cs.inX) + ", " + fmt6(cs.inY)
			+ ") scale (" + fmt6(cs.scaleX) + ", " + fmt6(cs.scaleY) + ") -> dilatedMV ("
			+ fmt6(gotX) + ", " + fmt6(gotY) + "), expect (" + fmt6(wantX) + ", " + fmt6(wantY)
			+ ") " + ((okX && okY) ? "OK" : "**FAIL**"));
		if (!okX || !okY) {
			out.ok = false;
			out.errors.push_back("probe mv 不符（单条）");
		}
	}
	return out;
}

/** 契约 ②/③：深度最近方向（R32 颜色）与真实 D32_SFLOAT 格式。 */
export ProbeOutcome runDepthProbe(VkCtx& c, const std::string& shaderDir, bool realDepthFormat,
	ProbeAnchor anchor)
{
	ProbeOutcome out;
	const uint32_t RW = 640, RH = 360, UW = 1280, UH = 720;
	ImageArena arena(c);
	Image& depth = realDepthFormat
		? arena.add(RW, RH, VK_FORMAT_D32_SFLOAT,
			VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | kSampled,
			VK_IMAGE_ASPECT_DEPTH_BIT, 4)
		: arena.add(RW, RH, VK_FORMAT_R32_SFLOAT, kSampled, VK_IMAGE_ASPECT_COLOR_BIT, 4);
	Image& motion = arena.add(RW, RH, VK_FORMAT_R16G16_SFLOAT, kSampled,
		VK_IMAGE_ASPECT_COLOR_BIT, 4);
	Image& color = arena.add(RW, RH, VK_FORMAT_R16G16B16A16_SFLOAT, kSampled,
		VK_IMAGE_ASPECT_COLOR_BIT, 8);
	Image& dilatedMv = arena.add(RW, RH, VK_FORMAT_R16G16_SFLOAT, kStorage,
		VK_IMAGE_ASPECT_COLOR_BIT, 4);
	Image& dilatedDepth = arena.add(RW, RH, VK_FORMAT_R32_SFLOAT, kStorage,
		VK_IMAGE_ASPECT_COLOR_BIT, 4);
	Image& reconDepth = arena.add(RW, RH, VK_FORMAT_R32_UINT, kStorage,
		VK_IMAGE_ASPECT_COLOR_BIT, 4);
	Image& farthestDepth = arena.add(RW, RH, VK_FORMAT_R16_SFLOAT, kStorage,
		VK_IMAGE_ASPECT_COLOR_BIT, 2);
	Image& currentLuma = arena.add(RW, RH, VK_FORMAT_R16_SFLOAT, kStorage,
		VK_IMAGE_ASPECT_COLOR_BIT, 2);

	const std::vector<DescriptorBinding> bindings = {
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, arena.view(motion), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, arena.view(depth), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, arena.view(color), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, arena.view(dilatedMv), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, arena.view(dilatedDepth), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, arena.view(reconDepth), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, arena.view(farthestDepth), VK_NULL_HANDLE},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, arena.view(currentLuma), VK_NULL_HANDLE},
	};
	PipelineScope pipe(c);
	buildPipeline(c, pipe.pg, shaderDir + "/upscale_prepare_inputs.comp.spv", bindings,
		static_cast<uint32_t>(sizeof(UpscalePrepareInputsPush)));

	const bool swap = anchor == ProbeAnchor::depthTargetSwap;
	const float topValue = swap ? 1.0f : 0.2f;
	const float bottomValue = swap ? 0.2f : 1.0f;
	const uint32_t half = RH / 2;
	std::vector<uint8_t> depthBytes;
	depthBytes.reserve(size_t(RW) * RH * 4);
	for (uint32_t y = 0; y < RH; ++y)
		for (uint32_t x = 0; x < RW; ++x)
			appendF32(depthBytes, y < half ? topValue : bottomValue);
	uploadImage(c, depth, depthBytes);
	const std::vector<uint8_t> zeroBytes(size_t(RW) * RH * 4, 0u);
	uploadImage(c, motion, zeroBytes);
	const std::vector<uint8_t> colorBytes(size_t(RW) * RH * 8, 0u);
	uploadImage(c, color, colorBytes);
	clearImageToUint(c, reconDepth, 0x3f800000u);

	UpscaleContext ctx = upscaleCreateContext(UpscaleExtent{RW, RH}, UpscaleExtent{UW, UH},
		UpscaleTunables{});
	const UpscaleDispatchDesc d = baseDispatch(RW, RH, UW, UH);
	const UpscaleFrame f = upscaleBuildFrame(ctx, d, kContextFlags);
	const UpscalePrepareInputsPush push = pushPrepareInputs(f);
	const UpscalePassDispatch groups = f.dispatch[static_cast<size_t>(UpscalePass::prepareInputs)];
	dispatchOnce(c, pipe.pg, &push, static_cast<uint32_t>(sizeof(push)), groups.x, groups.y,
		groups.z);

	const std::vector<uint8_t> px = readBackImage(c, dilatedDepth);
	const float* vals = reinterpret_cast<const float*>(px.data());
	const auto at = [&](uint32_t row) {
		return vals[size_t(row) * dilatedDepth.w + dilatedDepth.w / 2];
	};
	const bool flip = realDepthFormat && anchor == ProbeAnchor::depthfmtExpectFlip;
	const float wantNear = flip ? 1.0f : 0.2f;
	const float wantFar = flip ? 0.2f : 1.0f;
	const float wantBoundary = flip ? 1.0f : 0.2f;
	struct RowCase {
		const char* what;
		uint32_t row;
		float want;
	};
	const RowCase rows[] = {
		{"近区内部", half - 8, wantNear},
		{"远区内部", half + 8, wantFar},
		{"分界线下方第一行", half, wantBoundary},
		{"分界线上方最后一行", half - 1, wantBoundary},
	};
	const std::string prefix
		= realDepthFormat ? "probe depthFmt(D32_SFLOAT): " : "probe depth: ";
	for (const auto& rc : rows) {
		const float got = at(rc.row);
		const bool ok = std::fabs(got - rc.want) < 1e-3f;
		out.lines.push_back(prefix + std::string(rc.what) + " row=" + std::to_string(rc.row)
			+ " -> " + fmt6(got) + ", expect " + fmt6(rc.want) + " "
			+ (ok ? "OK" : "**FAIL**"));
		if (!ok) {
			out.ok = false;
			out.errors.push_back(prefix + "单条不符");
		}
	}
	return out;
}

}  // namespace Knodax
