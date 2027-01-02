module;
/**
 * test_upscale_own_graph —— 阶段 3 小步 C：自家上采样（`upscale.fsr_own`）8 pass 图内骨架
 * 的**离线验收**（纯 CPU，零设备）。
 *
 * ## 被测契约（四组）
 *
 *  1. `planUpscaleOwn` 落图：23 个图属附件（22 枚表驱动 + `upscale_out`）逐项规格（格式/
 *     extent/extentBase/extentScale/mip/history/reserved/storageImage/描述符链）、8 条
 *     bodyOwned compute pass 的**顺序/name=state/workgroup/读写边**、tonemap redirect；
 *     整图 `compileRenderGraph` 通过且零警告；
 *  2. 编译产物的关键 barrier：history 帧首 src=AllCommands/MemoryWrite（含 readwrite 的
 *     accumulation/luma_history 首次使用）、ping-pong 连续写/读转换、accumulate→rcas
 *     （eGeneral→SRO，srcAccess 含 ShaderWrite）、SPD write→write→sampleRead；
 *  3. Shader 契约（生成物 vs `upscale_tables`）：8 个 `upscale_*.comp.slang` 的 binding 数量
 *     与表 srv+uav 条数一致、槽位号 = srv 序在前/uav 序在后、名字逐槽钉死、方向
 *     （SRV 只读 / UAV 可写）；8 个 push struct 尺寸 = 契约值且 ≤128B（Vulkan 最小保证）；
 *  4. 拒绝面与反向锚：幂等、与 vendor `upscale` 互斥（`orderConflict`）、缺 tonemap/depth/
 *     velocity/色输入；变异「readwrite 加进 inputs」「漏写附件」「删 history 写者」各自红。
 *
 * ## 变异红线声明（哪个变异让我红）
 *
 *   M1. 8 pass 顺序/名字/workgroup 改一处 → 组 1 顺序/wg 断言红（workgroup 来自
 *       `upscalePassSpecs`，改表 → test_upscale_params 与本组同时红）。
 *   M2. 附件格式/extentBase/extentScale/mip/history 改一处（或 plan 不按表派生）→ 组 1
 *       附件表逐项断言红。
 *   M3. ping-pong 不再声明 storageImageReadWrite（或 reader 不覆盖两相位）→ 组 1 边断言
 *       + 组 2 barrier 断言红。
 *   M4. 删 history 写者 → 组 4「删 history 写者」反向锚红（compile 报
 *       "history attachment ... is never written"）。
 *   M5. shader 少声明/错号/错方向一枚 binding → 组 3 逐槽断言红（或 `just reflect` 后表变）。
 *   M6. push struct 超 128B 或字段改序 → 生成物 static_assert / 组 3 sizeof 断言红。
 *   M7. planUpscaleOwn 混进 vendor 节点或两实现互斥失效 → 组 4 orderConflict 断言红。
 */
#include <doctest/doctest.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

export module test_upscale_own_graph;

import kdxstd;
import kdxvk;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;
import pass_vocabulary;
import upscale_types;
import upscale_tables;
import compute_bindings_generated;
import compute_push_types_generated;
import vkerror;

namespace Knodax {
namespace {

/** 测试基准图：内建 deferred 图 + velocity（与阶段 1 planUpscale 的测试前置同形）。 */
RgGraphDesc baseWithVelocity() {
	RgGraphDesc desc = deferredRenderGraphDesc();
	const RgFeaturePlanFn fn = featurePlanFunction("velocity");
	REQUIRE_MESSAGE(static_cast<bool>(fn), "静态表里没有 velocity plan");
	const RgRefusal applied = applyFeaturePlan(desc, fn(desc, RgPlanInput{}));
	REQUIRE_MESSAGE(!applied.refused(), applied.message);
	return desc;
}

/** 编译失败时返回错误消息（成功 = 空串）。 */
std::string errOf(const std::expected<CompiledRenderGraph, Error>& g) {
	return g.has_value() ? std::string{} : g.error().message;
}

RgPassDesc* findPassDesc(RgGraphDesc& desc, std::string_view name) {
	for (auto& p : desc.passes)
		if (p.name == name)
			return &p;
	return nullptr;
}

const RgPassPlan* findPassPlan(const CompiledRenderGraph& g, std::string_view name) {
	for (const auto& p : g.passes)
		if (p.name == name)
			return &p;
	return nullptr;
}

const RgAttachmentDesc* findAttDesc(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& a : desc.attachments)
		if (a.name == name)
			return &a;
	return nullptr;
}

const RgCompiledAttachment* findAtt(const CompiledRenderGraph& g, std::string_view name) {
	for (const auto& a : g.attachments)
		if (a.name == name)
			return &a;
	return nullptr;
}

RgAttachmentSlot slotOf(const CompiledRenderGraph& g, std::string_view name) {
	for (size_t i = 0; i < g.attachments.size(); ++i)
		if (g.attachments[i].name == name)
			return static_cast<RgAttachmentSlot>(i);
	return kRgNoAttachment;
}

const RgBarrierPlan* barrierAt(const RgPassPlan& p, RgAttachmentSlot slot) {
	for (const auto& b : p.barriers)
		if (b.attachment == slot)
			return &b;
	return nullptr;
}

/// 一条附件引用（测试侧独立期望值；不抄 plan 的 helper）。
struct EdgeExpect {
	std::string_view attachment;
	RgUsage usage;
};

/// pass 的 input/output 边集合是否与期望逐条一致（数量 + 每条出现；order 也逐位比）。
void checkEdges(std::span<const RgPassAttachment> got, std::span<const EdgeExpect> want,
	const char* what) {
	REQUIRE_MESSAGE(got.size() == want.size(),
		what << " 边数 got=" << got.size() << " want=" << want.size());
	for (size_t i = 0; i < want.size(); ++i) {
		CHECK_MESSAGE(got[i].attachment == want[i].attachment,
			what << "[" << i << "] attachment got=" << got[i].attachment
			     << " want=" << want[i].attachment);
		CHECK_MESSAGE(got[i].usage == want[i].usage,
			what << "[" << i << "] usage got=" << rgUsageName(got[i].usage));
		CHECK_MESSAGE(got[i].storeOp == RgStoreOp::store, what << "[" << i << "] storeOp");
	}
}

constexpr auto kAllStage
	= vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader;
constexpr auto kRwAccess
	= vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;

struct AttExpect {
	std::string_view name;
	std::string_view format;
	RgAttachmentExtentBase base;
	float scale;
	std::array<uint32_t, 2> extent;
	uint32_t mips;
	bool history;
	bool storageImage;
	bool reserved;
	std::size_t descriptorCount;
};

/// 23 个附件（顺序 = 落图序：19 内部 + 3 中间共享 + upscale_out）独立期望表。
constexpr std::array<AttExpect, 23> kAttExpects{{
	{kUpscaleNewLocksName, "r8_unorm", RgAttachmentExtentBase::swapchain, 0.0f, {0u, 0u},
		1u, false, true, false, 0u},
	{kUpscaleLanczosLutName, "r16_snorm", RgAttachmentExtentBase::render, 0.0f, {128u, 1u},
		1u, false, false, true, 0u},
	{kUpscaleSpdAtomicName, "r32_uint", RgAttachmentExtentBase::render, 0.0f, {1u, 1u},
		1u, false, true, false, 0u},
	{kUpscaleAccumulation1Name, "r8_unorm", RgAttachmentExtentBase::render, 0.0f,
		{0u, 0u}, 1u, true, true, false, 0u},
	{kUpscaleAccumulation2Name, "r8_unorm", RgAttachmentExtentBase::render, 0.0f,
		{0u, 0u}, 1u, true, true, false, 0u},
	{kUpscaleInternalUpscaled1Name, "rgba16_sfloat", RgAttachmentExtentBase::swapchain, 0.0f,
		{0u, 0u}, 1u, true, true, false, 0u},
	{kUpscaleInternalUpscaled2Name, "rgba16_sfloat", RgAttachmentExtentBase::swapchain, 0.0f,
		{0u, 0u}, 1u, true, true, false, 0u},
	{kUpscaleDefaultReactivityMaskName, "r8_unorm", RgAttachmentExtentBase::render, 0.0f,
		{1u, 1u}, 1u, false, false, true, 0u},
	{kUpscaleDilatedReactiveMasksName, "rgba8_unorm", RgAttachmentExtentBase::render, 0.0f,
		{0u, 0u}, 1u, false, true, false, 0u},
	{kUpscaleSpdMipsName, "rg16_sfloat", RgAttachmentExtentBase::render, 0.5f, {0u, 0u},
		8u, false, false, false, 9u},
	{kUpscaleDefaultExposureName, "rg32_sfloat", RgAttachmentExtentBase::render, 0.0f,
		{1u, 1u}, 1u, false, false, true, 0u},
	{kUpscaleFrameInfoName, "rgba32_sfloat", RgAttachmentExtentBase::render, 0.0f,
		{1u, 1u}, 1u, false, true, false, 0u},
	{kUpscaleLumaHistory1Name, "rgba16_sfloat", RgAttachmentExtentBase::render, 0.0f,
		{0u, 0u}, 1u, true, true, false, 0u},
	{kUpscaleLumaHistory2Name, "rgba16_sfloat", RgAttachmentExtentBase::render, 0.0f,
		{0u, 0u}, 1u, true, true, false, 0u},
	{kUpscaleLuma1Name, "r16_sfloat", RgAttachmentExtentBase::render, 0.0f, {0u, 0u},
		1u, true, true, false, 0u},
	{kUpscaleLuma2Name, "r16_sfloat", RgAttachmentExtentBase::render, 0.0f, {0u, 0u},
		1u, true, true, false, 0u},
	{kUpscaleShadingChangeName, "r8_unorm", RgAttachmentExtentBase::render, 0.5f, {0u, 0u},
		1u, false, true, false, 0u},
	{kUpscaleFarthestDepthMip1Name, "r16_sfloat", RgAttachmentExtentBase::render, 0.5f,
		{0u, 0u}, 1u, false, true, false, 0u},
	{kUpscaleIntermediateFp16x1Name, "r16_sfloat", RgAttachmentExtentBase::render, 0.0f,
		{0u, 0u}, 1u, false, true, false, 0u},
	{kUpscaleDilatedDepthName, "r32_sfloat", RgAttachmentExtentBase::render, 0.0f,
		{0u, 0u}, 1u, false, true, false, 0u},
	{kUpscaleDilatedMotionVectorsName, "rg16_sfloat", RgAttachmentExtentBase::render, 0.0f,
		{0u, 0u}, 1u, false, true, false, 0u},
	{kUpscaleReconstructedPrevNearestDepthName, "r32_uint", RgAttachmentExtentBase::render,
		0.0f, {0u, 0u}, 1u, false, true, false, 0u},
	{kUpscaleOutName, "rgba16_sfloat", RgAttachmentExtentBase::swapchain, 0.0f, {0u, 0u},
		1u, false, true, false, 0u},
}};

/// 8 pass 名称/顺序/shader 文件名（vendor 调度序）。
constexpr std::array<std::string_view, 8> kPassNames{{
	kUpscalePrepareInputsState, kUpscaleLumaPyramidState,
	kUpscaleShadingChangePyramidState, kUpscaleShadingChangeState,
	kUpscalePrepareReactivityState, kUpscaleLumaInstabilityState,
	kUpscaleAccumulateSharpenState, kUpscaleRcasState}};

/// 8 pass 的 [numthreads]（与 shader 源和表一致）。
constexpr std::array<std::array<uint32_t, 3>, 8> kPassWorkgroups{{
	{8u, 8u, 1u}, {256u, 1u, 1u}, {256u, 1u, 1u}, {8u, 8u, 1u},
	{8u, 8u, 1u}, {8u, 8u, 1u}, {8u, 8u, 1u}, {64u, 1u, 1u}}};

/// 8 个 shader 文件名（= compute_bindings_generated 的键）。
constexpr std::array<std::string_view, 8> kShaderFiles{{
	"upscale_prepare_inputs.comp.slang",
	"upscale_luma_pyramid.comp.slang",
	"upscale_shading_change_pyramid.comp.slang",
	"upscale_shading_change.comp.slang",
	"upscale_prepare_reactivity.comp.slang",
	"upscale_luma_instability.comp.slang",
	"upscale_accumulate_sharpen.comp.slang",
	"upscale_rcas.comp.slang"}};

/// 8 个 pass 的 srv/uav binding 变量名（槽位序 = upscale_tables 表序）。
const std::array<std::vector<std::string_view>, 8> kBindingNames{{
	{"g_inputMotionVectors", "g_inputDepth", "g_inputColor", "g_dilatedMotionVectors",
		"g_dilatedDepth", "g_reconstructedPrevNearestDepth", "g_farthestDepth",
		"g_currentLumaUav"},
	{"g_currentLuma", "g_farthestDepth", "g_spdAtomicCount", "g_frameInfo", "g_spdMip5",
		"g_farthestDepthMip1"},
	{"g_currentLuma", "g_previousLuma", "g_dilatedMotionVectors", "g_inputExposure",
		"g_spdAtomicCount", "g_spdMip0", "g_spdMip1", "g_spdMip2", "g_spdMip3",
		"g_spdMip4", "g_spdMip5"},
	{"g_spdMips", "g_shadingChange"},
	{"g_reconstructedPrevNearestDepth", "g_dilatedMotionVectors", "g_dilatedDepth",
		"g_inputReactiveMask", "g_inputTransparencyAndCompositionMask",
		"g_accumulationSrv", "g_shadingChange", "g_currentLuma", "g_inputExposure",
		"g_dilatedReactiveMasks", "g_newLocks", "g_accumulationUav"},
	{"g_inputExposure", "g_dilatedReactiveMasks", "g_dilatedMotionVectors",
		"g_lumaHistorySrv", "g_currentLuma", "g_lumaHistoryUav", "g_lumaInstability"},
	{"g_inputExposure", "g_dilatedReactiveMasks", "g_dilatedMotionVectors",
		"g_internalUpscaledSrv", "g_farthestDepthMip1", "g_lumaInstability",
		"g_inputColor", "g_internalUpscaledUav", "g_newLocks"},
	{"g_inputExposure", "g_rcasInput", "g_upscaledOutput"},
}};

/// 8 个 pass 的 SamplerState 绑定名（4 个线性采样 pass 各一枚；其余空）。
constexpr std::array<std::string_view, 8> kSamplerNames{{
	"", "", "", "g_linearClampSampler", "g_linearClampSampler", "g_linearClampSampler",
	"g_linearClampSampler", ""}};

/// 某 pass 是否以 storageRead 读参数缓冲（阶段 3B-1：仅 3 个消费 pass 有该边）。
bool hasStorageRead(const RgPassDesc& p, std::string_view attachment) {
	return std::ranges::any_of(p.inputs, [&](const RgPassAttachment& in) {
		return in.attachment == attachment && in.usage == RgUsage::storageRead;
	});
}

}  // namespace

TEST_CASE("自家 upscale plan：附件表 23 图 + 参数缓冲 1 buffer 规格逐项 + 8 pass 顺序/边 + 编译零警告") {
	RgGraphDesc d = baseWithVelocity();
	const size_t baseAttachmentCount = d.attachments.size();
	const RgFeaturePlan plan = planUpscaleOwn(d, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	// 23 图附件 + 1 参数缓冲 appendAttachment + 8 insertPassBefore + 1 redirectInput = 33 ops。
	REQUIRE(plan.ops.size() == 33u);
	REQUIRE_FALSE(applyFeaturePlan(d, plan).refused());

	// 8 pass 紧贴 tonemap 之前、顺序 = vendor 调度序、kind/state/workgroup 逐项。
	size_t tonemapIdx = d.passes.size();
	for (size_t i = 0; i < d.passes.size(); ++i)
		if (d.passes[i].name == kTonemapState)
			tonemapIdx = i;
	REQUIRE(tonemapIdx >= 8u);
	for (size_t i = 0; i < 8u; ++i) {
		const size_t idx = tonemapIdx - 8u + i;
		const RgPassDesc& p = d.passes[idx];
		INFO("pass[" << i << "] = " << p.name);
		CHECK(p.name == std::string{kPassNames[i]});
		CHECK(p.state == std::string{kPassNames[i]});
		CHECK(p.kind == RgPassKind::compute);
		CHECK(p.compute.dispatch == RgComputeDispatch::bodyOwned);
		CHECK(p.compute.sizeFrom.empty());
		CHECK(p.compute.workgroup == kPassWorkgroups[i]);
		CHECK(p.inputs.size() + p.outputs.size() > 0u);
	}

	// 23 图附件 + 1 参数缓冲：逐项对比落图 desc 字段与期望表（base 图本身也带附件）。
	REQUIRE(d.attachments.size() == baseAttachmentCount + 24u);
	for (const auto& want : kAttExpects) {
		const auto* a = findAttDesc(d, want.name);
		REQUIRE_MESSAGE(a != nullptr, "缺附件：" << want.name);
		INFO("attachment " << want.name);
		CHECK(a->kind == RgAttachmentKind::offscreen);
		CHECK(a->format == std::string{want.format});
		CHECK(a->extentBase == want.base);
		CHECK(a->extentScale == want.scale);
		CHECK(a->extent == want.extent);
		CHECK(a->mipLevels == want.mips);
		CHECK(a->history == want.history);
		CHECK(a->storageImage == want.storageImage);
		CHECK(a->reserved == want.reserved);
		CHECK(a->descriptors.size() == want.descriptorCount);
	}
	// 阶段 3B-1：参数缓冲 = buffer 档 resident（尺寸由 owner 注册表供给，不在附件规格里）。
	{
		const auto* params = findAttDesc(d, kUpscaleParamBufferName);
		REQUIRE(params != nullptr);
		CHECK(params->kind == RgAttachmentKind::buffer);
		CHECK(params->format == "inherit");
		CHECK(params->resident);
		CHECK_FALSE(params->storageImage);
		CHECK(params->descriptors.empty());
		CHECK(d.attachments.back().name == kUpscaleParamBufferName);
	}
	// SPD_MIPS 描述符链：8 枚 per-mip STORAGE(General) + 1 枚全 mip SAMPLED(SRO)。
	{
		const auto* spd = findAttDesc(d, kUpscaleSpdMipsName);
		REQUIRE(spd != nullptr);
		REQUIRE(spd->descriptors.size() == 9u);
		for (uint32_t mip = 0; mip < 8u; ++mip) {
			CHECK(spd->descriptors[mip].mipLevel == mip);
			CHECK(spd->descriptors[mip].mipCount == 1u);
			CHECK(spd->descriptors[mip].type == vk::DescriptorType::eStorageImage);
			CHECK(spd->descriptors[mip].layout == vk::ImageLayout::eGeneral);
		}
		CHECK(spd->descriptors[8].mipLevel == 0u);
		CHECK(spd->descriptors[8].mipCount == 8u);
		CHECK(spd->descriptors[8].type == vk::DescriptorType::eSampledImage);
		CHECK(spd->descriptors[8].layout == vk::ImageLayout::eShaderReadOnlyOptimal);
	}

	// 8 pass 的读写边（按 upscale_tables 表序展开的 union 期望）。
	const auto& p0 = *findPassDesc(d, kUpscalePrepareInputsState);
	checkEdges(p0.inputs,
		std::array<EdgeExpect, 3>{{{kSceneHdrName, RgUsage::sampleRead},
			{kVelocityName, RgUsage::sampleRead}, {kDepthName, RgUsage::sampleRead}}},
		"prepare_inputs.inputs");
	checkEdges(p0.outputs,
		std::array<EdgeExpect, 6>{{{kUpscaleDilatedMotionVectorsName, RgUsage::storageImageWrite},
			{kUpscaleDilatedDepthName, RgUsage::storageImageWrite},
			{kUpscaleReconstructedPrevNearestDepthName, RgUsage::storageImageWrite},
			{kUpscaleIntermediateFp16x1Name, RgUsage::storageImageWrite},
			{kUpscaleLuma1Name, RgUsage::storageImageWrite},
			{kUpscaleLuma2Name, RgUsage::storageImageWrite}}},
		"prepare_inputs.outputs");
	const auto& p1 = *findPassDesc(d, kUpscaleLumaPyramidState);
	checkEdges(p1.inputs,
		std::array<EdgeExpect, 3>{{{kUpscaleLuma1Name, RgUsage::sampleRead},
			{kUpscaleLuma2Name, RgUsage::sampleRead},
			{kUpscaleIntermediateFp16x1Name, RgUsage::sampleRead}}},
		"luma_pyramid.inputs");
	checkEdges(p1.outputs,
		std::array<EdgeExpect, 4>{{{kUpscaleSpdAtomicName, RgUsage::storageImageWrite},
			{kUpscaleFrameInfoName, RgUsage::storageImageWrite},
			{kUpscaleSpdMipsName, RgUsage::storageImageWrite},
			{kUpscaleFarthestDepthMip1Name, RgUsage::storageImageWrite}}},
		"luma_pyramid.outputs");
	const auto& p4 = *findPassDesc(d, kUpscalePrepareReactivityState);
	checkEdges(p4.outputs,
		std::array<EdgeExpect, 4>{{{kUpscaleDilatedReactiveMasksName, RgUsage::storageImageWrite},
			{kUpscaleNewLocksName, RgUsage::storageImageWrite},
			{kUpscaleAccumulation1Name, RgUsage::storageImageReadWrite},
			{kUpscaleAccumulation2Name, RgUsage::storageImageReadWrite}}},
		"prepare_reactivity.outputs");
	const auto& p5 = *findPassDesc(d, kUpscaleLumaInstabilityState);
	checkEdges(p5.outputs,
		std::array<EdgeExpect, 3>{{{kUpscaleLumaHistory1Name, RgUsage::storageImageReadWrite},
			{kUpscaleLumaHistory2Name, RgUsage::storageImageReadWrite},
			{kUpscaleIntermediateFp16x1Name, RgUsage::storageImageWrite}}},
		"luma_instability.outputs");
	const auto& p6 = *findPassDesc(d, kUpscaleAccumulateSharpenState);
	checkEdges(p6.outputs,
		std::array<EdgeExpect, 3>{{{kUpscaleInternalUpscaled1Name, RgUsage::storageImageReadWrite},
			{kUpscaleInternalUpscaled2Name, RgUsage::storageImageReadWrite},
			{kUpscaleNewLocksName, RgUsage::storageImageWrite}}},
		"accumulate_sharpen.outputs");
	const auto& p7 = *findPassDesc(d, kUpscaleRcasState);
	checkEdges(p7.inputs,
		std::array<EdgeExpect, 3>{{{kUpscaleInternalUpscaled1Name, RgUsage::sampleRead},
			{kUpscaleInternalUpscaled2Name, RgUsage::sampleRead},
			{kUpscaleParamBufferName, RgUsage::storageRead}}},
		"rcas.inputs");
	// 阶段 3B-1：参数缓冲 storageRead 边只在 3 个消费 pass（prepare_reactivity /
	// accumulate_sharpen / rcas），其余 pass 不得挂边（绑定面/图边同源）。
	CHECK(hasStorageRead(p4, kUpscaleParamBufferName));
	CHECK(hasStorageRead(p6, kUpscaleParamBufferName));
	CHECK(hasStorageRead(p7, kUpscaleParamBufferName));
	for (size_t i = 0; i < 8u; ++i) {
		if (i == 4u || i == 6u || i == 7u)
			continue;
		const auto& p = *findPassDesc(d, kPassNames[i]);
		CHECK_FALSE(hasStorageRead(p, kUpscaleParamBufferName));
	}
	checkEdges(p7.outputs,
		std::array<EdgeExpect, 1>{{{kUpscaleOutName, RgUsage::storageImageWrite}}},
		"rcas.outputs");
	// tonemap 色输入已 redirect 到 upscale_out（无旧 scene_hdr 输入）。
	const auto& tone = *findPassDesc(d, kTonemapState);
	bool readsUpscaleOut = false, readsSceneHdr = false;
	for (const auto& in : tone.inputs) {
		if (in.attachment == kUpscaleOutName && in.usage == RgUsage::sampleRead)
			readsUpscaleOut = true;
		if (in.attachment == kSceneHdrName)
			readsSceneHdr = true;
	}
	CHECK(readsUpscaleOut);
	CHECK_FALSE(readsSceneHdr);

	// 整图编译通过、零 never-used 警告（3 枚 reserved 附件不报）。
	const auto compiled = compileRenderGraph(d);
	REQUIRE_MESSAGE(compiled.has_value(), errOf(compiled));
	CHECK(compiled->warnings.empty());
	for (size_t i = 0; i < 23u; ++i) {
		const auto& want = kAttExpects[i];
		const auto* ca = findAtt(*compiled, want.name);
		REQUIRE_MESSAGE(ca != nullptr, "编译产物缺附件：" << want.name);
		CHECK(ca->format == std::string{want.format});
		CHECK(ca->mipLevels == want.mips);
		CHECK(ca->history == want.history);
		CHECK(ca->reserved == (want.reserved && findAttDesc(d, want.name)->reserved));
		CHECK(ca->storageImage == want.storageImage);
	}
	const auto* compiledParams = findAtt(*compiled, kUpscaleParamBufferName);
	REQUIRE(compiledParams != nullptr);
	CHECK(compiledParams->kind == RgAttachmentKind::buffer);
	CHECK(compiledParams->format == "inherit");
	CHECK(compiledParams->resident);
}

TEST_CASE("编译产物 barrier：history 帧首提档 / ping-pong readwrite / accumulate→rcas / SPD 写读") {
	RgGraphDesc d = baseWithVelocity();
	const RgFeaturePlan plan = planUpscaleOwn(d, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	REQUIRE_FALSE(applyFeaturePlan(d, plan).refused());
	const auto g = compileRenderGraph(d);
	REQUIRE_MESSAGE(g.has_value(), errOf(g));

	const auto* prep = findPassPlan(*g, kUpscalePrepareInputsState);
	const auto* luma = findPassPlan(*g, kUpscaleLumaPyramidState);
	const auto* scPyr = findPassPlan(*g, kUpscaleShadingChangePyramidState);
	const auto* sc = findPassPlan(*g, kUpscaleShadingChangeState);
	const auto* react = findPassPlan(*g, kUpscalePrepareReactivityState);
	const auto* instab = findPassPlan(*g, kUpscaleLumaInstabilityState);
	const auto* rcas = findPassPlan(*g, kUpscaleRcasState);
	const auto* tone = findPassPlan(*g, kTonemapState);
	REQUIRE(prep != nullptr);
	REQUIRE(luma != nullptr);
	REQUIRE(scPyr != nullptr);
	REQUIRE(sc != nullptr);
	REQUIRE(react != nullptr);
	REQUIRE(instab != nullptr);
	REQUIRE(rcas != nullptr);
	REQUIRE(tone != nullptr);

	// ① history 帧首：prepare_inputs 首次写 luma_1（history=true，非 readwrite）→
	//    src 提 AllCommands/MemoryWrite；dst = storageImageWrite（General/ShaderWrite）。
	{
		const auto slot = slotOf(*g, kUpscaleLuma1Name);
		const auto* b = barrierAt(*prep, slot);
		REQUIRE(b != nullptr);
		CHECK(b->newLayout == vk::ImageLayout::eGeneral);
		CHECK(b->srcStage == vk::PipelineStageFlagBits2::eAllCommands);
		CHECK(b->srcAccess == vk::AccessFlagBits2::eMemoryWrite);
		CHECK(b->dstStage == kAllStage);
		CHECK(b->dstAccess == vk::AccessFlagBits2::eShaderWrite);
		CHECK_FALSE(b->oldLayoutDiscard);
	}
	// ② ping-pong readwrite 首用（prepare_reactivity 对 accumulation_1/2 history）：
	//    General + ShaderRead|Write；history 帧首 src 提档。
	for (std::string_view name : {kUpscaleAccumulation1Name, kUpscaleAccumulation2Name}) {
		const auto slot = slotOf(*g, name);
		const auto* b = barrierAt(*react, slot);
		REQUIRE_MESSAGE(b != nullptr, "readwrite 首用 barrier 缺失：" << name);
		CHECK(b->newLayout == vk::ImageLayout::eGeneral);
		CHECK(b->srcStage == vk::PipelineStageFlagBits2::eAllCommands);
		CHECK(b->srcAccess == vk::AccessFlagBits2::eMemoryWrite);
		CHECK(b->dstStage == kAllStage);
		CHECK(b->dstAccess == kRwAccess);
		CHECK_FALSE(b->oldLayoutDiscard);
	}
	// ③ luma_history 两枚同理（luma_instability 首用 readwrite）。
	for (std::string_view name : {kUpscaleLumaHistory1Name, kUpscaleLumaHistory2Name}) {
		const auto slot = slotOf(*g, name);
		const auto* b = barrierAt(*instab, slot);
		REQUIRE_MESSAGE(b != nullptr, "lumaHistory readwrite barrier 缺失：" << name);
		CHECK(b->newLayout == vk::ImageLayout::eGeneral);
		CHECK(b->srcStage == vk::PipelineStageFlagBits2::eAllCommands);
		CHECK(b->srcAccess == vk::AccessFlagBits2::eMemoryWrite);
		CHECK(b->dstAccess == kRwAccess);
	}
	// ④ accumulate→rcas：读 write 后的 internalUpscaled 两相位（eGeneral→SRO，src 含写位）。
	for (std::string_view name :
		{kUpscaleInternalUpscaled1Name, kUpscaleInternalUpscaled2Name}) {
		const auto slot = slotOf(*g, name);
		const auto* b = barrierAt(*rcas, slot);
		REQUIRE_MESSAGE(b != nullptr, "accumulate→rcas barrier 缺失：" << name);
		CHECK(b->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
		CHECK(b->srcStage == kAllStage);
		CHECK(b->srcAccess == kRwAccess);
		CHECK(b->dstStage == kAllStage);
		CHECK(b->dstAccess == vk::AccessFlagBits2::eShaderRead);
	}
	// ⑤ SPD_MIPS：luma_pyramid 写下 mip5 → shading_change_pyramid 再写（write→write barrier）
	//    → shading_change 采样读（write→read barrier，SRO）。
	{
		const auto slot = slotOf(*g, kUpscaleSpdMipsName);
		const auto* bWrite = barrierAt(*scPyr, slot);
		REQUIRE_MESSAGE(bWrite != nullptr, "spdMips write→write barrier 缺失");
		CHECK(bWrite->newLayout == vk::ImageLayout::eGeneral);
		CHECK(bWrite->srcStage == kAllStage);
		CHECK(bWrite->srcAccess == vk::AccessFlagBits2::eShaderWrite);
		CHECK(bWrite->dstAccess == vk::AccessFlagBits2::eShaderWrite);
		CHECK_FALSE(bWrite->oldLayoutDiscard);
		const auto* bRead = barrierAt(*sc, slot);
		REQUIRE_MESSAGE(bRead != nullptr, "spdMips write→read barrier 缺失");
		CHECK(bRead->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
		CHECK(bRead->srcAccess == vk::AccessFlagBits2::eShaderWrite);
		CHECK(bRead->dstAccess == vk::AccessFlagBits2::eShaderRead);
	}
	// ⑥ rcas 写 upscale_out → tonemap sampleRead：src 含 ShaderWrite，新布局 SRO。
	{
		const auto slot = slotOf(*g, kUpscaleOutName);
		const auto* b = barrierAt(*tone, slot);
		REQUIRE_MESSAGE(b != nullptr, "upscale_out→tonemap barrier 缺失");
		CHECK(b->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
		CHECK(b->srcStage == kAllStage);
		CHECK(b->srcAccess == vk::AccessFlagBits2::eShaderWrite);
		CHECK(b->dstStage == kAllStage);
		CHECK(b->dstAccess == vk::AccessFlagBits2::eShaderRead);
	}
}

TEST_CASE("shader 契约：8 枚 shader 的 binding 槽位/号/方向 + 7 枚 push struct 尺寸 ≤128B + 参数缓冲 binding") {
	const auto passSpecs = upscalePassSpecs();
	REQUIRE(passSpecs.size() == 8u);
	for (size_t i = 0; i < 8u; ++i) {
		INFO("shader[" << i << "] = " << kShaderFiles[i]);
		const auto rows = computeBindings(kShaderFiles[i]);
		const auto& names = kBindingNames[i];
		const size_t srvCount = passSpecs[i].srv.size();
		const size_t uavCount = passSpecs[i].uav.size();
		const size_t resourceCount = srvCount + uavCount;
		const bool hasSampler = !kSamplerNames[i].empty();
		const bool usesParams
			= upscalePassReadsTrainableParams(passSpecs[i].pass);
		const size_t extra = (hasSampler ? 1u : 0u) + (usesParams ? 1u : 0u);
		REQUIRE_MESSAGE(rows.size() == resourceCount + extra,
			"binding 表条数 got=" << rows.size() << " want=" << resourceCount + extra);
		for (size_t j = 0; j < resourceCount; ++j) {
			INFO("binding[" << j << "] = " << rows[j].name << " @ " << rows[j].binding);
			CHECK(rows[j].name == names[j]);
			CHECK(rows[j].binding == static_cast<uint32_t>(j));  // SRV 序在前、UAV 序在后
			if (j < srvCount) {
				CHECK(rows[j].readable);
				CHECK_FALSE(rows[j].writable);  // Texture2D 只读
			} else {
				CHECK(rows[j].writable);  // RWTexture2D
			}
		}
		size_t tail = resourceCount;
		if (hasSampler) {
			const auto& s = rows[tail++];
			INFO("sampler binding = " << s.name << " @ " << s.binding);
			CHECK(s.name == kSamplerNames[i]);
			CHECK(s.binding == static_cast<uint32_t>(resourceCount));
			CHECK_FALSE(s.readable);
			CHECK_FALSE(s.writable);
		}
		if (usesParams) {
			const auto& p = rows[tail++];
			INFO("param buffer binding = " << p.name << " @ " << p.binding);
			CHECK(p.name == kUpscaleTrainableParamsBindingName);
			CHECK(p.binding == static_cast<uint32_t>(resourceCount + (hasSampler ? 1u : 0u)));
			CHECK(p.readable);
			CHECK_FALSE(p.writable);
		}
		CHECK(tail == rows.size());
	}
	// 7 个 push struct 尺寸 = 契约值（阶段 3B-1：rcas 无 push；生成物自带 offsetof/sizeof
	// static_assert；本测试再把 128B 最小 push constant 保证写成编译期与运行期判据）。
	static_assert(sizeof(UpscalePrepareInputsPush) == 36u);
	static_assert(sizeof(UpscaleLumaPyramidPush) == 36u);
	static_assert(sizeof(UpscaleShadingChangePyramidPush) == 60u);
	static_assert(sizeof(UpscaleShadingChangePush) == 16u);
	static_assert(sizeof(UpscalePrepareReactivityPush) == 60u);
	static_assert(sizeof(UpscaleLumaInstabilityPush) == 64u);
	static_assert(sizeof(UpscaleAccumulateSharpenPush) == 96u);
	static_assert(sizeof(UpscalePrepareInputsPush) <= 128u);
	static_assert(sizeof(UpscaleLumaPyramidPush) <= 128u);
	static_assert(sizeof(UpscaleShadingChangePyramidPush) <= 128u);
	static_assert(sizeof(UpscaleShadingChangePush) <= 128u);
	static_assert(sizeof(UpscalePrepareReactivityPush) <= 128u);
	static_assert(sizeof(UpscaleLumaInstabilityPush) <= 128u);
	static_assert(sizeof(UpscaleAccumulateSharpenPush) <= 128u);
	CHECK(sizeof(UpscaleAccumulateSharpenPush) == 96u);
	CHECK(offsetof(UpscaleAccumulateSharpenPush, renderSize) == 0u);
	CHECK(offsetof(UpscaleAccumulateSharpenPush, jitterOffset) == 56u);
	CHECK(offsetof(UpscaleAccumulateSharpenPush, frameIndex) == 88u);
	CHECK(offsetof(UpscaleAccumulateSharpenPush, jitterPhaseCount) == 92u);
	CHECK(offsetof(UpscalePrepareReactivityPush, upscaleSize) == 16u);
	CHECK(offsetof(UpscalePrepareReactivityPush, viewSpaceToMetersFactor) == 56u);
}

TEST_CASE("幂等 + 互斥/缺锚拒绝面 + 反向锚（readwrite 进 inputs / 漏写附件 / 删 history 写者）") {
	// 幂等：落图后再调 = 空 ops。
	{
		RgGraphDesc d = baseWithVelocity();
		const RgFeaturePlan plan = planUpscaleOwn(d, RgPlanInput{});
		REQUIRE_FALSE(plan.refusal.refused());
		REQUIRE_FALSE(applyFeaturePlan(d, plan).refused());
		const RgFeaturePlan again = planUpscaleOwn(d, RgPlanInput{});
		CHECK_FALSE(again.refusal.refused());
		CHECK(again.ops.empty());
	}
	// 与 vendor 黑盒互斥：先落 planUpscale（vendor 节点/upscale_out）再调自家 → orderConflict。
	{
		RgGraphDesc d = baseWithVelocity();
		const RgFeaturePlan vendor = planUpscale(d, RgPlanInput{});
		REQUIRE_FALSE(vendor.refusal.refused());
		REQUIRE_FALSE(applyFeaturePlan(d, vendor).refused());
		const RgFeaturePlan own = planUpscaleOwn(d, RgPlanInput{});
		CHECK(own.refusal.code == RgRefusalCode::orderConflict);
		CHECK(own.ops.empty());
	}
	// 缺 tonemap → missingAnchor。
	{
		RgGraphDesc d = baseWithVelocity();
		std::erase_if(d.passes, [](const RgPassDesc& p) { return p.name == kTonemapState; });
		const RgFeaturePlan own = planUpscaleOwn(d, RgPlanInput{});
		CHECK(own.refusal.code == RgRefusalCode::missingAnchor);
	}
	// 缺 tonemap 色输入 → missingRole。
	{
		RgGraphDesc d = baseWithVelocity();
		if (auto* tone = findPassDesc(d, kTonemapState))
			tone->inputs.clear();
		const RgFeaturePlan own = planUpscaleOwn(d, RgPlanInput{});
		CHECK(own.refusal.code == RgRefusalCode::missingRole);
	}
	// 缺 depth → missingRole；缺 velocity（不先跑 velocity plan）→ missingRole。
	{
		RgGraphDesc d = baseWithVelocity();
		std::erase_if(d.attachments, [](const RgAttachmentDesc& a) { return a.name == kDepthName; });
		const RgFeaturePlan own = planUpscaleOwn(d, RgPlanInput{});
		CHECK(own.refusal.code == RgRefusalCode::missingRole);
	}
	{
		const RgGraphDesc d = deferredRenderGraphDesc();
		const RgFeaturePlan own = planUpscaleOwn(d, RgPlanInput{});
		CHECK(own.refusal.code == RgRefusalCode::missingRole);
	}

	// 反向锚 1：把 readwrite 的 accumulation_1 再加进 inputs（同一附件第二次引用/输入白名单）
	// → compileRenderGraph 拒绝，且正例（未变异图）可编译 = 判据不是图本身编不过。
	{
		RgGraphDesc d = baseWithVelocity();
		const RgFeaturePlan plan = planUpscaleOwn(d, RgPlanInput{});
		REQUIRE_FALSE(plan.refusal.refused());
		REQUIRE_FALSE(applyFeaturePlan(d, plan).refused());
		REQUIRE(compileRenderGraph(d).has_value());
		auto* react = findPassDesc(d, kUpscalePrepareReactivityState);
		REQUIRE(react != nullptr);
		react->inputs.push_back(RgPassAttachment{.attachment = std::string{kUpscaleAccumulation1Name},
			.usage = RgUsage::storageImageReadWrite});
		const auto bad = compileRenderGraph(d);
		REQUIRE_FALSE(bad.has_value());
		// 输入白名单不放开 storageImageReadWrite（消息列出允许的四档，含 sampleRead）。
		CHECK(bad.error().message.find("must be sampleRead") != std::string::npos);
		CHECK(bad.error().message.find(kUpscaleAccumulation1Name) != std::string::npos);
	}
	// 反向锚 2：漏写一个附件（删掉 plan 里 appendAttachment(upscale_luma_1)）→ 落图后
	// compile 拒绝「references unknown attachment 'upscale_luma_1'」。
	{
		RgGraphDesc d = baseWithVelocity();
		RgFeaturePlan plan = planUpscaleOwn(d, RgPlanInput{});
		REQUIRE_FALSE(plan.refusal.refused());
		std::erase_if(plan.ops, [](const RgEditOp& op) {
			return op.kind == RgEditOpKind::appendAttachment
				&& op.attachment.name == kUpscaleLuma1Name;
		});
		REQUIRE_FALSE(applyFeaturePlan(d, plan).refused());
		const auto bad = compileRenderGraph(d);
		REQUIRE_FALSE(bad.has_value());
		CHECK(bad.error().message.find("unknown attachment") != std::string::npos);
		CHECK(bad.error().message.find(kUpscaleLuma1Name) != std::string::npos);
	}
	// 反向锚 3：删 history 写者（把 prepare_inputs 对 luma_1 的写边删掉；luma_1 仍被
	// luma_pyramid 读，history 豁免读前置）→ compile 拒绝「history attachment ... is never
	// written by any pass」。
	{
		RgGraphDesc d = baseWithVelocity();
		const RgFeaturePlan plan = planUpscaleOwn(d, RgPlanInput{});
		REQUIRE_FALSE(plan.refusal.refused());
		REQUIRE_FALSE(applyFeaturePlan(d, plan).refused());
		auto* prep = findPassDesc(d, kUpscalePrepareInputsState);
		REQUIRE(prep != nullptr);
		std::erase_if(prep->outputs, [](const RgPassAttachment& a) {
			return a.attachment == kUpscaleLuma1Name;
		});
		const auto bad = compileRenderGraph(d);
		REQUIRE_FALSE(bad.has_value());
		CHECK(bad.error().message.find("history attachment") != std::string::npos);
		CHECK(bad.error().message.find(kUpscaleLuma1Name) != std::string::npos);
	}
}

TEST_CASE("现役 planUpscale 不被本步破坏：仍产出 3 op 的 vendor 黑盒节点图") {
	RgGraphDesc d = baseWithVelocity();
	const RgFeaturePlan plan = planUpscale(d, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	CHECK(plan.ops.size() == 3u);
	CHECK(plan.ops[0].kind == RgEditOpKind::appendAttachment);
	CHECK(plan.ops[0].attachment.name == std::string{kUpscaleOutName});
	CHECK(plan.ops[1].kind == RgEditOpKind::insertPassBefore);
	CHECK(plan.ops[1].pass.name == std::string{kUpscalePassName});
	CHECK(plan.ops[1].pass.state == std::string{kUpscaleState});
	REQUIRE_FALSE(applyFeaturePlan(d, plan).refused());
	CHECK(compileRenderGraph(d).has_value());
}

}  // namespace Knodax
