module;
#include <doctest/doctest.h>
#include <array>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

/**
 * test_training_graph —— 阶段 3B-2a dev-only 训练图特性（`upscale.train`）的验收
 * （纯 CPU，零设备：真 LuaPlanProvider + 真 assembleGraph/compileRenderGraph）。
 *
 * ## 被测
 *  · catalog 双闸：`upscale.train` requiresFeatures={aa.fsr}、
 *    requiresCapabilities={fsrUpscaler, upscaleTraining}、after={aa.fsr}、provides 9 pass/17 附件；
 *  · 生产 Lua plan（`upscale_train_plan.lua`）形状：只追加 loss+反向段、不复制前向 8 pass；
 *    顺序 = upscale_rcas → training_gt_upload → training_loss → training_loss_reduce →
 *    training_rcas_adjoint → training_accum_adjoint → training_accum_lr_adjoint →
 *    training_instability_adjoint → training_reactivity_adjoint →
 *    training_dparams_reduce → tonemap；
 *  · pass7 adjoint 的链头色输入从图事实（forward edge）解析（不硬编码 ao_applied）；
 *  · 图发 GT 宿主上传 buffer 的 hostWrite→computeRead 屏障（锚点 training_gt_upload）；
 *  · 交付 `aa=fsr` 图（训练子系统未声明/模式关）零训练节点/附件；
 *  · 双闸拒绝：训练激活而能力缺 → capabilityMissing；训练激活而 aa != fsr → missingFeature；
 *  · 静态回退：无 Lua provider 时 `upscale.train` 返回结构化 legacyNotPlanned（不静默跳过）；
 *  · 阶段 3B-2b-3 反向完备性（`trainingCompletenessMismatch` 纯值校验 + 与参数注册表
 *    `upscaleBackwardCompletenessSpecs()` 对账）：参数缓冲读者集合（前向 3 pass / 反向 3
 *    adjoint，pass1–4 常数停边与 luma_instability/非参数反向 pass 不读）、训练反向 pass
 *    输出 ⊆ training_* 附件、K=1 history detach（7 枚 history 只有 sampleRead、无训练写者）、
 *    可微输出全有消费路径（非终端训练输出须有读者）+ 首期 6 参数 adjoint→partial→reduce
 *    可达性；
 *  · 反锚：删掉 loss pass 或 rcas adjoint pass 的插入后图不再满足形状判据；加 pass1–4
 *    参数边、给训练 pass 加 history 写边、删 adjoint pass/漏 dmask 边均被完备性判据判红。
 *
 * ## 变异红线
 *  M1 从 catalog 删 requiresCapabilities/requiresFeatures → 双闸拒绝用例红；
 *  M2 plan 复制前向 8 pass → 顺序/计数用例红；
 *  M3 plan 不插 insertion / 删 loss pass → shape 判据红（anti-anchor 用例自证敏感）；
 *  M4 去掉 planTrainingGtBufferBarrier 注入 → buffer barrier 用例红；
 *  M5 训练激活时仍让交付图含训练节点 → 交付图零训练用例红；
 *  M6 前 4 pass 加参数缓冲边 / 训练 pass 写 history / 删 adjoint pass / 漏 dmask 边 →
 *     完备性判据（`trainingCompletenessMismatch`）必红（反锚 11–15 实测）；
 *  M7 注册表 forwardPasses/adjointPasses 并集与图事实不符 → 对账判据红。
 */
export module test_training_graph;

import kdxstd;
import file_io;
import kdxvk;
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;
import render_graph_assembly;
import lua_plan_provider;
import runtime_config;
import shadow_config;
import pass_vocabulary;
import upscale_param_registry;

namespace Knodax {
namespace {

std::string planPath(std::string_view file) {
#ifdef KDX_MODULE_SRC_DIR
	return std::string{KDX_MODULE_SRC_DIR} + "/data/plans/" + std::string{file};
#else
	return "kdx/data/plans/" + std::string{file};
#endif
}

/** 临时 Lua 脚本（析构删除）。 */
class TempLuaFile {
  public:
	TempLuaFile(std::string_view tag, std::string_view body)
		: path_(std::filesystem::temp_directory_path()
			/ ("kdx_training_graph_" + std::string{tag} + ".lua")) {
		REQUIRE_MESSAGE(file_io::writeText(path_, body), "写临时训练 plan 失败");
	}
	TempLuaFile(const TempLuaFile&) = delete;
	TempLuaFile& operator=(const TempLuaFile&) = delete;
	~TempLuaFile() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string path() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

RuntimeConfig legalBaseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
	return runtime;
}

std::shared_ptr<LuaPlanProvider> loadTrainingProvider() {
	auto provider = std::make_shared<LuaPlanProvider>();
	std::string error;
	REQUIRE_MESSAGE(provider->load("aa.fsr", planPath("upscale_own_plan.lua"), error), error);
	REQUIRE_MESSAGE(provider->load("upscale.train", planPath("upscale_train_plan.lua"), error),
		error);
	return provider;
}

RgGraphAssemblyContext makeContext(const RuntimeConfig& runtime, const RgCapability& capability,
	std::shared_ptr<const RgPlanProvider> provider) {
	return RgGraphAssemblyContext{.baseDesc = deferredRenderGraphDesc(),
		.catalog = builtinFeatureCatalog(), .capability = capability, .runtime = runtime,
		.shadow = ShadowConfig{}, .diagnosticsPicking = false,
		.diagnosticsMaterialDebug = false, .planProvider = std::move(provider)};
}

const RgPassDesc* findPass(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& pass : desc.passes)
		if (pass.name == name)
			return &pass;
	return nullptr;
}

const RgAttachmentDesc* findAttachment(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& att : desc.attachments)
		if (att.name == name)
			return &att;
	return nullptr;
}

size_t passIndex(const RgGraphDesc& desc, std::string_view name) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].name == name)
			return i;
	return desc.passes.size();
}

bool contains(const std::vector<std::string>& values, std::string_view needle) {
	return std::ranges::any_of(values,
		[&](const std::string& s) { return s == needle; });
}

bool hasInput(const RgPassDesc& pass, std::string_view name, RgUsage usage) {
	return std::ranges::any_of(pass.inputs, [&](const RgPassAttachment& in) {
		return in.attachment == name && in.usage == usage;
	});
}

bool hasOutput(const RgPassDesc& pass, std::string_view name, RgUsage usage) {
	return std::ranges::any_of(pass.outputs, [&](const RgPassAttachment& out) {
		return out.attachment == name && out.usage == usage;
	});
}

RgPassDesc* findPassMut(RgGraphDesc& desc, std::string_view name) {
	for (auto& pass : desc.passes)
		if (pass.name == name)
			return &pass;
	return nullptr;
}

/** 训练 loss+反向段 9 条 pass（顺序 = 图序契约）。 */
const std::array<std::string_view, 9> kTrainingPassNames{kTrainingGtUploadPassName,
	kTrainingLossPassName, kTrainingLossReducePassName, kTrainingRcasAdjointPassName,
	kTrainingAccumAdjointPassName, kTrainingAccumLrAdjointPassName,
	kTrainingInstabilityAdjointPassName, kTrainingReactivityAdjointPassName,
	kTrainingDparamsReducePassName};

/** K=1 history detach 的 7 枚状态/history 资源（训练反向 pass 只能 sampleRead、不得写）。 */
const std::array<std::string_view, 7> kDetachedHistoryNames{kUpscaleInternalUpscaled1Name,
	kUpscaleInternalUpscaled2Name, kUpscaleLumaHistory1Name, kUpscaleLumaHistory2Name,
	kUpscaleAccumulation1Name, kUpscaleAccumulation2Name, kUpscaleNewLocksName};

bool isTrainingPassName(std::string_view name) {
	return std::ranges::find(kTrainingPassNames, name) != kTrainingPassNames.end();
}

bool readsParamBuffer(const RgPassDesc& pass) {
	return hasInput(pass, kUpscaleParamBufferName, RgUsage::storageRead);
}

/** 去重收集（保持首次出现序）。 */
void appendUnique(std::vector<std::string_view>& dst, std::string_view name) {
	if (!name.empty() && std::ranges::find(dst, name) == dst.end()) dst.push_back(name);
}

/** 两个无重复名单是否同集合。 */
bool sameNameSet(std::vector<std::string_view> a, std::vector<std::string_view> b) {
	if (a.size() != b.size()) return false;
	for (std::string_view x : a)
		if (std::ranges::find(b, x) == b.end()) return false;
	return true;
}

/** 训练 loss 段形状不变量（阳性/反锚共用；返回第一条原因，空 = 合格）。 */
std::string trainingShapeMismatch(const RgGraphDesc& desc) {
	for (std::string_view name : {kTrainingGtUploadPassName, kTrainingLossPassName,
		     kTrainingLossReducePassName, kTrainingRcasAdjointPassName,
		     kTrainingAccumAdjointPassName, kTrainingAccumLrAdjointPassName,
		     kTrainingInstabilityAdjointPassName, kTrainingReactivityAdjointPassName,
		     kTrainingDparamsReducePassName}) {
		if (findPass(desc, name) == nullptr)
			return "缺 pass " + std::string{name};
	}
	const size_t rcas = passIndex(desc, kUpscaleRcasState);
	const size_t upload = passIndex(desc, kTrainingGtUploadPassName);
	const size_t loss = passIndex(desc, kTrainingLossPassName);
	const size_t reduce = passIndex(desc, kTrainingLossReducePassName);
	const size_t adjoint = passIndex(desc, kTrainingRcasAdjointPassName);
	const size_t accumAdjoint = passIndex(desc, kTrainingAccumAdjointPassName);
	const size_t accumLr = passIndex(desc, kTrainingAccumLrAdjointPassName);
	const size_t instability = passIndex(desc, kTrainingInstabilityAdjointPassName);
	const size_t reactivity = passIndex(desc, kTrainingReactivityAdjointPassName);
	const size_t dparamsReduce = passIndex(desc, kTrainingDparamsReducePassName);
	const size_t tonemap = passIndex(desc, kTonemapState);
	if (!(rcas < upload && upload < loss && loss < reduce && reduce < adjoint
			&& adjoint < accumAdjoint && accumAdjoint < accumLr && accumLr < instability
			&& instability < reactivity && reactivity < dparamsReduce
			&& dparamsReduce < tonemap))
		return "训练 9 pass 必须按 upload→loss→reduce→rcasAdjoint→accumAdjoint→"
			"accumLrAdjoint→instabilityAdjoint→reactivityAdjoint→dparamsReduce 紧跟 "
			"upscale_rcas、排在 tonemap 之前";
	for (std::string_view name : {kTrainingGtName, kTrainingDlossName,
		     kTrainingLossPartialName, kTrainingLossReadoutName, kTrainingRcasDinputName,
		     kTrainingDparamsPartialName, kTrainingAccumPartialName,
		     kTrainingAccumDmaskLocalName, kTrainingAccumDlumaLocalName,
		     kTrainingAccumDmaskName, kTrainingAccumDlumaName,
		     kTrainingReactivityPartialName, kTrainingInstabilityDmaskName,
		     kTrainingDparamsReadoutName,
		     kTrainingGtBufferName, kTrainingLossScalarBufferName,
		     kTrainingDparamsBufferName})
		if (findAttachment(desc, name) == nullptr)
			return "缺附件 " + std::string{name};
	const RgPassDesc& u = *findPass(desc, kTrainingGtUploadPassName);
	if (!hasInput(u, kTrainingGtBufferName, RgUsage::storageRead)
		|| !hasOutput(u, kTrainingGtName, RgUsage::storageImageWrite))
		return "training_gt_upload 读写边与契约不符";
	const RgPassDesc& l = *findPass(desc, kTrainingLossPassName);
	if (!hasInput(l, kUpscaleOutName, RgUsage::sampleRead)
		|| !hasInput(l, kTrainingGtName, RgUsage::sampleRead)
		|| !hasOutput(l, kTrainingDlossName, RgUsage::storageImageWrite)
		|| !hasOutput(l, kTrainingLossPartialName, RgUsage::storageImageWrite))
		return "training_loss 读写边与契约不符";
	const RgPassDesc& r = *findPass(desc, kTrainingLossReducePassName);
	if (!hasInput(r, kTrainingLossPartialName, RgUsage::sampleRead)
		|| !hasOutput(r, kTrainingLossReadoutName, RgUsage::storageImageWrite)
		|| !hasOutput(r, kTrainingLossScalarBufferName, RgUsage::storageWrite))
		return "training_loss_reduce 读写边与契约不符";
	if (r.compute.dispatch != RgComputeDispatch::bodyOwned)
		return "training_loss_reduce 必须是 bodyOwned（1×1 固定顺序二段归约）";
	const RgPassDesc& j = *findPass(desc, kTrainingRcasAdjointPassName);
	if (!hasInput(j, kTrainingDlossName, RgUsage::sampleRead)
		|| !hasInput(j, kUpscaleInternalUpscaled1Name, RgUsage::sampleRead)
		|| !hasInput(j, kUpscaleInternalUpscaled2Name, RgUsage::sampleRead)
		|| !hasInput(j, kUpscaleParamBufferName, RgUsage::storageRead)
		|| !hasOutput(j, kTrainingRcasDinputName, RgUsage::storageImageWrite)
		|| !hasOutput(j, kTrainingDparamsPartialName, RgUsage::storageImageWrite))
		return "training_rcas_adjoint 读写边与契约不符";
	if (j.compute.dispatch != RgComputeDispatch::imageExtent
		|| j.compute.sizeFrom != std::string{kTrainingRcasDinputName})
		return "training_rcas_adjoint 必须以 training_rcas_dinput 为 sizeFrom 锚";
	// 阶段 3B-2b-2b：pass7 adjoint 只读 seed + 前向 pass7 输入，写 velocity 块部分和。
	const RgPassDesc& aj = *findPass(desc, kTrainingAccumAdjointPassName);
	if (!hasInput(aj, kTrainingRcasDinputName, RgUsage::sampleRead)
		|| !hasInput(aj, kUpscaleDilatedReactiveMasksName, RgUsage::sampleRead)
		|| !hasInput(aj, kUpscaleDilatedMotionVectorsName, RgUsage::sampleRead)
		|| !hasInput(aj, kUpscaleFarthestDepthMip1Name, RgUsage::sampleRead)
		|| !hasInput(aj, kUpscaleIntermediateFp16x1Name, RgUsage::sampleRead)
		|| !hasInput(aj, kUpscaleInternalUpscaled1Name, RgUsage::sampleRead)
		|| !hasInput(aj, kUpscaleInternalUpscaled2Name, RgUsage::sampleRead)
		|| !hasInput(aj, kUpscaleParamBufferName, RgUsage::storageRead)
		|| !hasOutput(aj, kTrainingAccumPartialName, RgUsage::storageImageWrite)
		|| !hasOutput(aj, kTrainingAccumDmaskLocalName, RgUsage::storageImageWrite)
		|| !hasOutput(aj, kTrainingAccumDlumaLocalName, RgUsage::storageImageWrite))
		return "training_accum_adjoint 读写边与契约不符";
	if (aj.compute.dispatch != RgComputeDispatch::imageExtent
		|| aj.compute.sizeFrom != std::string{kTrainingAccumPartialName})
		return "training_accum_adjoint 必须以 training_accum_partial 为 sizeFrom 锚";
	// 阶段 3B-2b-2c：HR 局部梯度 → LR gather 转置。
	const RgPassDesc& lr = *findPass(desc, kTrainingAccumLrAdjointPassName);
	if (!hasInput(lr, kTrainingAccumDmaskLocalName, RgUsage::sampleRead)
		|| !hasInput(lr, kTrainingAccumDlumaLocalName, RgUsage::sampleRead)
		|| !hasOutput(lr, kTrainingAccumDmaskName, RgUsage::storageImageWrite)
		|| !hasOutput(lr, kTrainingAccumDlumaName, RgUsage::storageImageWrite))
		return "training_accum_lr_adjoint 读写边与契约不符";
	if (lr.compute.dispatch != RgComputeDispatch::imageExtent
		|| lr.compute.sizeFrom != std::string{kTrainingAccumDmaskName})
		return "training_accum_lr_adjoint 必须以 training_accum_dmask 为 sizeFrom 锚";
	// 阶段 3B-2b-2d：pass6 图内 adjoint（消费 training_accum_dluma，产 mask 邻接贡献）。
	const RgPassDesc& inst = *findPass(desc, kTrainingInstabilityAdjointPassName);
	if (!hasInput(inst, kTrainingAccumDlumaName, RgUsage::sampleRead)
		|| !hasInput(inst, kUpscaleDilatedReactiveMasksName, RgUsage::sampleRead)
		|| !hasInput(inst, kUpscaleDilatedMotionVectorsName, RgUsage::sampleRead)
		|| !hasInput(inst, kUpscaleLumaHistory1Name, RgUsage::sampleRead)
		|| !hasInput(inst, kUpscaleLumaHistory2Name, RgUsage::sampleRead)
		|| !hasInput(inst, kUpscaleLuma1Name, RgUsage::sampleRead)
		|| !hasInput(inst, kUpscaleLuma2Name, RgUsage::sampleRead)
		|| !hasOutput(inst, kTrainingInstabilityDmaskName, RgUsage::storageImageWrite))
		return "training_instability_adjoint 读写边与契约不符";
	if (hasInput(inst, kUpscaleParamBufferName, RgUsage::storageRead))
		return "training_instability_adjoint 不消费可训练参数，不应画参数缓冲边";
	if (inst.compute.dispatch != RgComputeDispatch::imageExtent
		|| inst.compute.sizeFrom != std::string{kTrainingInstabilityDmaskName})
		return "training_instability_adjoint 必须以 training_instability_dmask 为 sizeFrom 锚";
	// 阶段 3B-2b-2c/2d：pass5 4 旋钮梯度重放（seed = pass7 + pass6 mask 邻接贡献）。
	const RgPassDesc& ra = *findPass(desc, kTrainingReactivityAdjointPassName);
	if (!hasInput(ra, kTrainingAccumDmaskName, RgUsage::sampleRead)
		|| !hasInput(ra, kTrainingInstabilityDmaskName, RgUsage::sampleRead)
		|| !hasInput(ra, kUpscaleReconstructedPrevNearestDepthName, RgUsage::sampleRead)
		|| !hasInput(ra, kUpscaleDilatedMotionVectorsName, RgUsage::sampleRead)
		|| !hasInput(ra, kUpscaleDilatedDepthName, RgUsage::sampleRead)
		|| !hasInput(ra, kUpscaleShadingChangeName, RgUsage::sampleRead)
		|| !hasInput(ra, kUpscaleAccumulation1Name, RgUsage::sampleRead)
		|| !hasInput(ra, kUpscaleAccumulation2Name, RgUsage::sampleRead)
		|| !hasInput(ra, kUpscaleParamBufferName, RgUsage::storageRead)
		|| !hasOutput(ra, kTrainingReactivityPartialName, RgUsage::storageImageWrite))
		return "training_reactivity_adjoint 读写边与契约不符";
	if (ra.compute.dispatch != RgComputeDispatch::imageExtent
		|| ra.compute.sizeFrom != std::string{kTrainingReactivityPartialName})
		return "training_reactivity_adjoint 必须以 training_reactivity_partial 为 sizeFrom 锚";
	const RgPassDesc& dp = *findPass(desc, kTrainingDparamsReducePassName);
	if (!hasInput(dp, kTrainingDparamsPartialName, RgUsage::sampleRead)
		|| !hasInput(dp, kTrainingAccumPartialName, RgUsage::sampleRead)
		|| !hasInput(dp, kTrainingReactivityPartialName, RgUsage::sampleRead)
		|| !hasOutput(dp, kTrainingDparamsReadoutName, RgUsage::storageImageWrite)
		|| !hasOutput(dp, kTrainingDparamsBufferName, RgUsage::storageWrite))
		return "training_dparams_reduce 读写边与契约不符";
	if (dp.compute.dispatch != RgComputeDispatch::bodyOwned)
		return "training_dparams_reduce 必须是 bodyOwned（1×1 固定顺序归约）";
	// 不复制前向：8 pass 每个只出现一次。
	for (std::string_view state : {"upscale_prepare_inputs", "upscale_luma_pyramid",
		     "upscale_shading_change_pyramid", "upscale_shading_change",
		     "upscale_prepare_reactivity", "upscale_luma_instability",
		     "upscale_accumulate_sharpen", "upscale_rcas"}) {
		size_t count = 0;
		for (const auto& p : desc.passes)
			count += p.name == state ? 1u : 0u;
		if (count != 1u)
			return "前向 pass " + std::string{state} + " 出现了 " + std::to_string(count) + " 次";
	}
	return {};
}

/**
 * 阶段 3B-2b-3 反向完备性判据（纯值，接图 desc；返回第一条原因，空 = 合格）。
 *
 * 与 `upscale_param_registry` 的反向完备性声明表对账；与 `trainingShapeMismatch` 分函数
 * （职责边界：前者 = 逐 pass 读写边形状，本函数 = 跨 pass 完备性/声明对账/history detach）。
 * 反锚可传变异 `RgGraphDesc` 副本（无需重新装配）或变异 Lua plan（真生产路径）。
 */
std::string trainingCompletenessMismatch(const RgGraphDesc& desc) {
	// 1) 参数缓冲读者集合：前向恰 3 个消费 pass、反向恰 3 个直接写参数梯度的 adjoint。
	const std::array<std::string_view, 3> kForwardReaders{kUpscalePrepareReactivityState,
		kUpscaleAccumulateSharpenState, kUpscaleRcasState};
	const std::array<std::string_view, 3> kAdjointReaders{kTrainingRcasAdjointState,
		kTrainingAccumAdjointState, kTrainingReactivityAdjointState};
	for (const auto& pass : desc.passes) {
		const std::string_view name{pass.name};
		const bool allowed
			= std::ranges::find(kForwardReaders, name) != kForwardReaders.end()
			|| std::ranges::find(kAdjointReaders, name) != kAdjointReaders.end();
		if (readsParamBuffer(pass) && !allowed)
			return "pass 不该读 upscale_param_buffer: " + pass.name;
	}
	for (std::string_view name : kForwardReaders) {
		const RgPassDesc* p = findPass(desc, name);
		if (p == nullptr) return "缺前向参数消费 pass " + std::string{name};
		if (!readsParamBuffer(*p))
			return "前向参数消费 pass 缺 storageRead 边: " + std::string{name};
	}
	for (std::string_view name : kAdjointReaders) {
		const RgPassDesc* p = findPass(desc, name);
		if (p == nullptr) return "缺反向参数 adjoint pass " + std::string{name};
		if (!readsParamBuffer(*p))
			return "反向参数 adjoint pass 缺 storageRead 边: " + std::string{name};
	}
	// 2) pass1–4 常数停边 + luma_instability/6 条非参数训练 pass 不得画参数缓冲边。
	for (std::string_view name : {kUpscalePrepareInputsState, kUpscaleLumaPyramidState,
		     kUpscaleShadingChangePyramidState, kUpscaleShadingChangeState,
		     kUpscaleLumaInstabilityState, kTrainingGtUploadPassName, kTrainingLossPassName,
		     kTrainingLossReducePassName, kTrainingAccumLrAdjointPassName,
		     kTrainingInstabilityAdjointPassName, kTrainingDparamsReducePassName}) {
		const RgPassDesc* p = findPass(desc, name);
		if (p == nullptr) return "缺前向/训练 pass " + std::string{name};
		for (const auto& in : p->inputs)
			if (in.attachment == kUpscaleParamBufferName)
				return "常数停边被破坏（读参数缓冲）: " + std::string{name};
		for (const auto& out : p->outputs)
			if (out.attachment == kUpscaleParamBufferName)
				return "参数缓冲被非预期 pass 写: " + std::string{name};
	}
	// 与注册表声明表对账：首期参数 forwardPasses/adjointPasses 并集 == 图读者集合。
	{
		std::vector<std::string_view> declForward;
		std::vector<std::string_view> declAdjoint;
		for (const auto& b : upscaleBackwardCompletenessSpecs()) {
			for (std::string_view n : b.forwardPasses) appendUnique(declForward, n);
			for (std::string_view n : b.adjointPasses) appendUnique(declAdjoint, n);
		}
		if (!sameNameSet(declForward,
				{std::string_view{kUpscalePrepareReactivityState},
					std::string_view{kUpscaleAccumulateSharpenState},
					std::string_view{kUpscaleRcasState}}))
			return "注册表 forwardPasses 并集 != 图前向参数消费 pass 集合";
		if (!sameNameSet(declAdjoint,
				{std::string_view{kTrainingRcasAdjointState},
					std::string_view{kTrainingAccumAdjointState},
					std::string_view{kTrainingReactivityAdjointState}}))
			return "注册表 adjointPasses 并集 != 图反向参数 adjoint pass 集合";
	}
	// 3) K=1 history detach：7 枚 history/状态资源只被前向写、训练 pass 只 sampleRead
	//    （无输出写/storageImageReadWrite），且这些资源确有前向写者（否则断言空真）。
	for (std::string_view h : kDetachedHistoryNames) {
		if (findAttachment(desc, h) == nullptr)
			return "训练图缺 detach history 资源: " + std::string{h};
		bool forwardWriter = false;
		for (const auto& pass : desc.passes) {
			if (isTrainingPassName(pass.name)) continue;
			for (const auto& out : pass.outputs)
				if (out.attachment == h) forwardWriter = true;
		}
		if (!forwardWriter)
			return "detach history 资源缺前向写者（判定前提不成立）: " + std::string{h};
		for (const auto& pass : desc.passes) {
			if (!isTrainingPassName(pass.name)) continue;
			for (const auto& out : pass.outputs)
				if (out.attachment == h)
					return "训练 pass 写 history（K=1 detach 被破坏）: " + pass.name
						+ " -> " + std::string{h};
			for (const auto& in : pass.inputs)
				if (in.attachment == h && in.usage != RgUsage::sampleRead)
					return "训练 pass 对 history 的引用不是 sampleRead: " + pass.name
						+ " -> " + std::string{h};
		}
	}
	// 4) 训练反向 pass 输出必须是 training_* 附件（不得落非训练附件）。
	for (std::string_view name : kTrainingPassNames) {
		const RgPassDesc* p = findPass(desc, name);
		if (p == nullptr) return "缺训练 pass " + std::string{name};
		for (const auto& out : p->outputs)
			if (out.attachment.rfind("training_", 0) != 0)
				return "训练 pass 输出写到非 training_* 附件: " + std::string{name}
					+ " -> " + out.attachment;
	}
	// 4b) 可微输出全有消费路径：非终端训练输出（终端 = 4 枚 host 读回）必须有读者。
	const std::array<std::string_view, 4> kTerminalTraining{kTrainingDparamsBufferName,
		kTrainingDparamsReadoutName, kTrainingLossScalarBufferName, kTrainingLossReadoutName};
	for (const auto& pass : desc.passes) {
		if (!isTrainingPassName(pass.name)) continue;
		for (const auto& out : pass.outputs) {
			if (std::ranges::find(kTerminalTraining, std::string_view{out.attachment})
				!= kTerminalTraining.end())
				continue;
			bool hasReader = false;
			for (const auto& other : desc.passes)
				for (const auto& in : other.inputs)
					if (in.attachment == out.attachment) hasReader = true;
			if (!hasReader)
				return "训练输出无读者（缺 adjoint 消费路径）: " + pass.name + " -> "
					+ out.attachment;
		}
	}
	// 5) 显式链对账：upscale_out→loss；internal_upscaled→rcas seed/accum replay；
	//    dluma→pass6 adjoint；accum+instability dmask 合流进 pass5 adjoint；
	//    三块 partial → dparams_reduce → dParams buffer + 3×1 镜像。
	const RgPassDesc* loss = findPass(desc, kTrainingLossPassName);
	if (loss == nullptr || !hasInput(*loss, kUpscaleOutName, RgUsage::sampleRead))
		return "pass8 upscale_out 缺 loss 消费边";
	const RgPassDesc* rcasAdj = findPass(desc, kTrainingRcasAdjointState);
	if (rcasAdj == nullptr
		|| !hasInput(*rcasAdj, kUpscaleInternalUpscaled1Name, RgUsage::sampleRead)
		|| !hasInput(*rcasAdj, kUpscaleInternalUpscaled2Name, RgUsage::sampleRead))
		return "pass7 internal_upscaled 缺 rcas adjoint seed 消费边";
	const RgPassDesc* accumAdj = findPass(desc, kTrainingAccumAdjointPassName);
	if (accumAdj == nullptr
		|| !hasInput(*accumAdj, kUpscaleInternalUpscaled1Name, RgUsage::sampleRead)
		|| !hasInput(*accumAdj, kUpscaleInternalUpscaled2Name, RgUsage::sampleRead))
		return "pass7 internal_upscaled 缺 accum adjoint replay 消费边";
	const RgPassDesc* instAdj = findPass(desc, kTrainingInstabilityAdjointState);
	if (instAdj == nullptr || !hasInput(*instAdj, kTrainingAccumDlumaName, RgUsage::sampleRead))
		return "pass7 dluma 缺 pass6 adjoint 消费边";
	const RgPassDesc* reactAdj = findPass(desc, kTrainingReactivityAdjointState);
	if (reactAdj == nullptr || !hasInput(*reactAdj, kTrainingAccumDmaskName, RgUsage::sampleRead)
		|| !hasInput(*reactAdj, kTrainingInstabilityDmaskName, RgUsage::sampleRead))
		return "pass5 adjoint seed 缺 pass7/pass6 dmask 合流边";
	const RgPassDesc* dpReduce = findPass(desc, kTrainingDparamsReducePassName);
	if (dpReduce == nullptr
		|| !hasInput(*dpReduce, kTrainingDparamsPartialName, RgUsage::sampleRead)
		|| !hasInput(*dpReduce, kTrainingAccumPartialName, RgUsage::sampleRead)
		|| !hasInput(*dpReduce, kTrainingReactivityPartialName, RgUsage::sampleRead)
		|| !hasOutput(*dpReduce, kTrainingDparamsBufferName, RgUsage::storageWrite)
		|| !hasOutput(*dpReduce, kTrainingDparamsReadoutName, RgUsage::storageImageWrite))
		return "dParams 三段 partial 归约/dParams+readout 写出不完整";
	// 6) dParams 9 字段来源可达：三块 partial 各有唯一 adjoint 生产者且都被 reduce 读
	//    （velocity = rcas + accum；4 旋钮 = reactivity；rcasConfigGrad[0..3] = rcas）。
	const std::array<std::string_view, 3> kPartialNames{kTrainingDparamsPartialName,
		kTrainingAccumPartialName, kTrainingReactivityPartialName};
	const std::array<std::string_view, 3> kPartialProducers{kTrainingRcasAdjointState,
		kTrainingAccumAdjointPassName, kTrainingReactivityAdjointState};
	for (std::size_t i = 0; i < kPartialNames.size(); ++i) {
		const RgPassDesc* p = findPass(desc, kPartialProducers[i]);
		if (p == nullptr
			|| !hasOutput(*p, kPartialNames[i], RgUsage::storageImageWrite))
			return "dParams partial 缺生产者: " + std::string{kPartialNames[i]};
	}
	// 7) 首期 6 参数 → dParams 字段可达性：每个声明 adjoint 必须产出一块被
	//    training_dparams_reduce 读的 partial；gradFieldIndex 在 readout 语义槽 0..5。
	for (const auto& b : upscaleBackwardCompletenessSpecs()) {
		std::size_t adjCount = 0;
		for (std::string_view adjName : b.adjointPasses) {
			if (adjName.empty()) continue;
			++adjCount;
			const RgPassDesc* adj = findPass(desc, adjName);
			if (adj == nullptr)
				return "声明表 adjoint pass 不在图里: " + std::string{adjName};
			bool feedsReduce = false;
			for (const auto& out : adj->outputs)
				if (hasInput(*dpReduce, out.attachment, RgUsage::sampleRead))
					feedsReduce = true;
			if (!feedsReduce)
				return "首期参数 adjoint 未产出 dparams_reduce 读的 partial: "
					+ std::string{b.name};
		}
		if (adjCount == 0) return "首期参数缺 adjoint pass 声明: " + std::string{b.name};
		if (b.gradFieldIndex >= 6u)
			return "首期参数 gradFieldIndex 越界（readout 语义槽 0..5）: " + std::string{b.name};
	}
	return {};
}

std::string productionPlanText() {
	auto text = file_io::readText(planPath("upscale_train_plan.lua"));
	REQUIRE_MESSAGE(text.has_value(), "读不到训练 plan 脚本");
	return *text;
}

std::string replaceOnce(std::string text, std::string_view old, std::string_view replacement) {
	const size_t at = text.find(old);
	REQUIRE_MESSAGE(at != std::string::npos,
		"变异锚点不在训练 plan 里：" << std::string{old});
	text.replace(at, old.size(), replacement);
	return text;
}

}  // namespace

TEST_CASE("阶段 3B-2a：catalog 双闸 + provides + 静态回退不静默跳过") {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgImplementationDesc* impl = catalog.implementation("upscale.train");
	REQUIRE(impl != nullptr);
	CHECK(std::ranges::find(impl->requiresFeatures, std::string{"aa.fsr"})
		!= impl->requiresFeatures.end());
	CHECK(std::ranges::find(impl->requiresCapabilities, RgCapabilityKey::fsrUpscaler)
		!= impl->requiresCapabilities.end());
	CHECK(std::ranges::find(impl->requiresCapabilities, RgCapabilityKey::upscaleTraining)
		!= impl->requiresCapabilities.end());
	CHECK(std::ranges::find(impl->after, std::string{"aa.fsr"}) != impl->after.end());
	CHECK(impl->providesPasses.size() == 9u);
	CHECK(impl->providesAttachments.size() == 17u);
	for (std::string_view pass : {kTrainingGtUploadPassName, kTrainingLossPassName,
		     kTrainingLossReducePassName, kTrainingRcasAdjointPassName,
		     kTrainingAccumAdjointPassName, kTrainingAccumLrAdjointPassName,
		     kTrainingInstabilityAdjointPassName, kTrainingReactivityAdjointPassName,
		     kTrainingDparamsReducePassName})
		CHECK(std::ranges::find(impl->providesPasses, std::string{pass})
			!= impl->providesPasses.end());

	// 无 Lua provider 时静态表给出**结构化拒绝**（legacyNotPlanned），不是空指针静默跳过。
	const RgFeaturePlanFn fallback = featurePlanFunction("upscale.train");
	REQUIRE(static_cast<bool>(fallback));
	const RgFeaturePlan plan = fallback(deferredRenderGraphDesc(), RgPlanInput{});
	CHECK(plan.refusal.code == RgRefusalCode::legacyNotPlanned);
	CHECK(plan.ops.empty());
}

TEST_CASE("阶段 3B-2a：生产 Lua plan 落图形状（只追加 loss 段、顺序/边/屏障/附件规格）") {
	// 图编译校验 buffer 附件名已注册（尺寸来源 = 输出分辨率）。
	registerTrainingGraphAttachments(vk::Extent2D{320u, 180u});
	auto provider = loadTrainingProvider();
	RuntimeConfig runtime = legalBaseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.velocityField = true;
	const RgCapability capability = allCapabilities();
	const RgGraphAssemblyContext context = makeContext(runtime, capability, provider);
	const RgGraphState state
		= builtinIntent(runtime, ShadowConfig{}, false, false, false, /*trainingActive=*/true);
	auto assembled = assembleGraph(context, state, false, {});
	REQUIRE_MESSAGE(assembled.has_value(), assembled.error().message);
	const RgGraphAssemblyResult& a = *assembled;
	CHECK(contains(a.applied, "aa.fsr"));
	CHECK(contains(a.applied, "upscale.train"));
	CHECK(a.trainingDecorated);
	const std::string mismatch = trainingShapeMismatch(a.desc);
	CHECK_MESSAGE(mismatch.empty(), mismatch);
	// 阶段 3B-2b-3 反向完备性判据（与参数注册表声明表对账）：现图必绿。
	const std::string incomplete = trainingCompletenessMismatch(a.desc);
	CHECK_MESSAGE(incomplete.empty(), incomplete);

	// 首期参数前向消费 pass = {prepare_reactivity, accumulate_sharpen, rcas}；pass1–4 与
	// luma_instability 无参数缓冲读边（图事实直接钉一遍，与注册表 forwardPasses 对账）。
	for (std::string_view name : {kUpscalePrepareInputsState, kUpscaleLumaPyramidState,
		     kUpscaleShadingChangePyramidState, kUpscaleShadingChangeState,
		     kUpscaleLumaInstabilityState}) {
		const RgPassDesc* p = findPass(a.desc, name);
		REQUIRE_MESSAGE(p != nullptr, "缺前向 pass " << name);
		CHECK_FALSE(readsParamBuffer(*p));
	}
	for (std::string_view name : {kUpscalePrepareReactivityState,
		     kUpscaleAccumulateSharpenState, kUpscaleRcasState}) {
		const RgPassDesc* p = findPass(a.desc, name);
		REQUIRE_MESSAGE(p != nullptr, "缺前向消费 pass " << name);
		CHECK(readsParamBuffer(*p));
	}

	// 链头色输入来自图事实（forward edge，不硬编码 ao_applied）：pass7 adjoint 必须连到
	// 与 graphFsrInputs 同一个色输入附件（缺则结构化拒绝）。
	const RgFsrInputs fsrInputs = graphFsrInputs(a.graph.attachments);
	REQUIRE(fsrInputs.color.has_value());
	const std::string chainColor
		= a.graph.attachments[static_cast<size_t>(fsrInputs.color->slot)].name;
	const RgPassDesc& accumPass = *findPass(a.desc, kTrainingAccumAdjointPassName);
	CHECK(hasInput(accumPass, chainColor, RgUsage::sampleRead));
	CHECK(chainColor != "training_dloss");

	// 图属附件规格逐字段与共享工厂一致（plan 与节点体 ensure 同一个单源）。
	const auto wantImages = trainingImageAttachmentDescs();
	REQUIRE(wantImages.size() == 14u);
	for (const RgAttachmentDesc& want : wantImages) {
		const RgAttachmentDesc* got = findAttachment(a.desc, want.name);
		REQUIRE_MESSAGE(got != nullptr, "缺训练图像附件 " << want.name);
		CHECK(got->kind == want.kind);
		CHECK(got->format == want.format);
		CHECK(got->extent == want.extent);
		CHECK(got->extentScale == want.extentScale);
		CHECK(got->extentBase == want.extentBase);
		CHECK(got->storageImage == want.storageImage);
	}
	const RgAttachmentDesc* gtBuffer = findAttachment(a.desc, kTrainingGtBufferName);
	REQUIRE(gtBuffer != nullptr);
	CHECK(gtBuffer->kind == RgAttachmentKind::buffer);
	CHECK(gtBuffer->resident);
	const RgAttachmentDesc* scalar = findAttachment(a.desc, kTrainingLossScalarBufferName);
	REQUIRE(scalar != nullptr);
	CHECK(scalar->kind == RgAttachmentKind::buffer);
	CHECK_FALSE(scalar->resident);
	const RgAttachmentDesc* dparams = findAttachment(a.desc, kTrainingDparamsBufferName);
	REQUIRE(dparams != nullptr);
	CHECK(dparams->kind == RgAttachmentKind::buffer);
	CHECK_FALSE(dparams->resident);

	// 图发 hostWrite→computeRead buffer 屏障，锚点 = training_gt_upload。
	const RgPassPlan* uploadPlan = nullptr;
	for (const auto& p : a.graph.passes)
		if (p.name == std::string{kTrainingGtUploadPassName})
			uploadPlan = &p;
	REQUIRE(uploadPlan != nullptr);
	REQUIRE(uploadPlan->bufferBarriers.size() == 1u);
	CHECK(uploadPlan->bufferBarriers[0].buffer == std::string{kTrainingGtBufferName});
	CHECK(a.graph.warnings.empty());
}

TEST_CASE("阶段 3B-2a：交付 aa=fsr 图（trainingActive=false）零训练节点/资源") {
	registerTrainingGraphAttachments(vk::Extent2D{320u, 180u});
	auto provider = loadTrainingProvider();
	RuntimeConfig runtime = legalBaseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.velocityField = true;
	const RgCapability capability = allCapabilities();
	const RgGraphAssemblyContext context = makeContext(runtime, capability, provider);
	// 训练子系统未声明/模式关 ⟹ builtinIntent 默认 trainingActive=false（即使能力位被置真）。
	const RgGraphState state = builtinIntent(runtime, ShadowConfig{});
	auto assembled = assembleGraph(context, state, false, {});
	REQUIRE_MESSAGE(assembled.has_value(), assembled.error().message);
	CHECK(contains(assembled->applied, "aa.fsr"));
	CHECK_FALSE(contains(assembled->applied, "upscale.train"));
	CHECK_FALSE(assembled->trainingDecorated);
	const std::string mismatch = trainingShapeMismatch(assembled->desc);
	CHECK_FALSE(mismatch.empty());  // 形状判据必须对交付图判「不合格」（反锚）
	// 反向完备性判据同样必须对交付图判「不合格」（缺全部训练 adjoint pass）。
	CHECK_FALSE(trainingCompletenessMismatch(assembled->desc).empty());
	for (const auto& pass : assembled->desc.passes) {
		CHECK(pass.name.find("training") == std::string::npos);
		CHECK(pass.name.find("loss") == std::string::npos);
	}
	for (const auto& att : assembled->desc.attachments) {
		CHECK(att.name.find("training") == std::string::npos);
		CHECK(att.name.find("loss") == std::string::npos);
	}
}

TEST_CASE("阶段 3B-2a 双闸：训练能力缺 → capabilityMissing；aa != fsr → missingFeature") {
	registerTrainingGraphAttachments(vk::Extent2D{320u, 180u});
	auto provider = loadTrainingProvider();
	RuntimeConfig runtime = legalBaseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.velocityField = true;
	const RgGraphState state
		= builtinIntent(runtime, ShadowConfig{}, false, false, false, /*trainingActive=*/true);

	// 闸 1：训练模式激活但没有 upscaleTraining 能力（子系统未声明/未激活）→ 结构化拒绝。
	{
		RgCapability capability = allCapabilities();
		capability.set(RgCapabilityKey::upscaleTraining, false);
		const RgGraphAssemblyContext context = makeContext(runtime, capability, provider);
		auto assembled = assembleGraph(context, state, false, {});
		REQUIRE_FALSE(assembled.has_value());
		CHECK(assembled.error().code == RgRefusalCode::capabilityMissing);
		CHECK(assembled.error().feature == "upscale.train");
	}
	// 闸 2：能力在场但 aa != fsr（前向前置不满足）→ missingFeature 拒绝。
	{
		RuntimeConfig noFsr = runtime;
		noFsr.aa = AaMode::off;
		noFsr.velocityField = false;
		const RgGraphAssemblyContext context
			= makeContext(noFsr, allCapabilities(), provider);
		const RgGraphState badState
			= builtinIntent(noFsr, ShadowConfig{}, false, false, false, true);
		auto assembled = assembleGraph(context, badState, false, {});
		REQUIRE_FALSE(assembled.has_value());
		CHECK_MESSAGE(assembled.error().code == RgRefusalCode::missingFeature,
			"code=" << refusalCodeName(assembled.error().code)
				<< " msg=" << assembled.error().message);
		CHECK(assembled.error().feature == "upscale.train");
	}
}

TEST_CASE("阶段 3B-2a 反锚：训练 plan 删掉 loss pass 插入后图不再满足形状判据") {
	registerTrainingGraphAttachments(vk::Extent2D{320u, 180u});
	auto provider = loadTrainingProvider();
	RuntimeConfig runtime = legalBaseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.velocityField = true;
	const RgCapability capability = allCapabilities();
	const RgGraphState state
		= builtinIntent(runtime, ShadowConfig{}, false, false, false, true);

	// 阳性锚：未变异脚本必须满足形状判据（否则下面反锚红得没有意义）。
	{
		const auto context = makeContext(runtime, capability, provider);
		auto assembled = assembleGraph(context, state, false, {});
		REQUIRE_MESSAGE(assembled.has_value(), assembled.error().message);
		CHECK(trainingShapeMismatch(assembled->desc).empty());
	}

	const std::string source = productionPlanText();
	const std::string mutated = replaceOnce(source,
		"    loss:output(rg.name.training_dloss, rg.usage.storageImageWrite,\n"
		"        rg.load.load, rg.store.store)\n"
		"    loss:output(rg.name.training_loss_partial, rg.usage.storageImageWrite,\n"
		"        rg.load.load, rg.store.store)\n"
		"    g:insert_before(loss, rg.name.tonemap)",
		"    loss:output(rg.name.training_dloss, rg.usage.storageImageWrite,\n"
		"        rg.load.load, rg.store.store)\n"
		"    loss:output(rg.name.training_loss_partial, rg.usage.storageImageWrite,\n"
		"        rg.load.load, rg.store.store)");
	TempLuaFile script{"mut_delete_loss", mutated};
	auto mutatedProvider = std::make_shared<LuaPlanProvider>();
	std::string error;
	REQUIRE_MESSAGE(mutatedProvider->load("aa.fsr", planPath("upscale_own_plan.lua"), error),
		error);
	REQUIRE_MESSAGE(mutatedProvider->load("upscale.train", script.path(), error), error);
	const auto context = makeContext(runtime, capability, mutatedProvider);
	auto assembled = assembleGraph(context, state, false, {});
	// 删掉 loss 节点后 reduce 的输入没有写者 ⟹ 图编译在装配层就响亮拒绝（读先于写）。
	// 反向锚：哪怕后续把编译放宽，形状判据也仍要求 training_loss 在场。
	if (assembled.has_value()) {
		const std::string mismatch = trainingShapeMismatch(assembled->desc);
		CHECK_FALSE(mismatch.empty());
		CHECK(mismatch.find("training_loss") != std::string::npos);
	} else {
		CHECK(assembled.error().code == RgRefusalCode::compileFailed);
		CHECK(assembled.error().message.find("training_loss_partial")
			!= std::string::npos);
	}

	// 反锚 2：删掉 training_rcas_adjoint 的插入（读 dloss/写 partial 断了）→ 形状/编译必须红。
	const std::string mutatedAdjoint = replaceOnce(source,
		"    g:insert_before(adjoint, rg.name.tonemap)\n\n",
		"\n");
	TempLuaFile script2{"mut_delete_adjoint", mutatedAdjoint};
	auto mutatedProvider2 = std::make_shared<LuaPlanProvider>();
	std::string error2;
	REQUIRE_MESSAGE(mutatedProvider2->load("aa.fsr", planPath("upscale_own_plan.lua"), error2),
		error2);
	REQUIRE_MESSAGE(mutatedProvider2->load("upscale.train", script2.path(), error2), error2);
	const auto context2 = makeContext(runtime, capability, mutatedProvider2);
	auto assembled2 = assembleGraph(context2, state, false, {});
	if (assembled2.has_value()) {
		const std::string mismatch2 = trainingShapeMismatch(assembled2->desc);
		CHECK_FALSE(mismatch2.empty());
		CHECK(mismatch2.find("training_rcas_adjoint") != std::string::npos);
	} else {
		CHECK(assembled2.error().code == RgRefusalCode::compileFailed);
		const std::string& msg2 = assembled2.error().message;
		// 删 rcas adjoint 同时断了它写 training_dparams_partial 与 training_rcas_dinput；
		// 图编译按读先于写报出其中之一（哪个先扫到取决于 pass 遍历序）。
		const bool namesBrokenInput
			= msg2.find("training_dparams_partial") != std::string::npos
			|| msg2.find("training_rcas_dinput") != std::string::npos;
		CHECK(namesBrokenInput);
	}

	// 反锚 3：删掉 training_accum_adjoint 的插入（seed 消费/accum partial 写者断了）→
	// 形状/编译必须红。
	const std::string mutatedAccum = replaceOnce(source,
		"    g:insert_before(accumAdjoint, rg.name.tonemap)\n\n",
		"\n");
	TempLuaFile script3{"mut_delete_accum_adjoint", mutatedAccum};
	auto mutatedProvider3 = std::make_shared<LuaPlanProvider>();
	std::string error3;
	REQUIRE_MESSAGE(mutatedProvider3->load("aa.fsr", planPath("upscale_own_plan.lua"), error3),
		error3);
	REQUIRE_MESSAGE(mutatedProvider3->load("upscale.train", script3.path(), error3), error3);
	const auto context3 = makeContext(runtime, capability, mutatedProvider3);
	auto assembled3 = assembleGraph(context3, state, false, {});
	if (assembled3.has_value()) {
		const std::string mismatch3 = trainingShapeMismatch(assembled3->desc);
		CHECK_FALSE(mismatch3.empty());
		CHECK(mismatch3.find("training_accum_adjoint") != std::string::npos);
	} else {
		CHECK(assembled3.error().code == RgRefusalCode::compileFailed);
		const std::string& msg3 = assembled3.error().message;
		CHECK((msg3.find("training_accum_partial") != std::string::npos
			|| msg3.find("training_accum_dmask_local") != std::string::npos));
	}

	// 反锚 4：删掉 training_accum_lr_adjoint 的插入（dmask 写者断了）→ 形状/编译红。
	const std::string mutatedLr = replaceOnce(source,
		"    g:insert_before(accumLr, rg.name.tonemap)\n\n", "\n");
	TempLuaFile script4{"mut_delete_accum_lr", mutatedLr};
	auto mutatedProvider4 = std::make_shared<LuaPlanProvider>();
	std::string error4;
	REQUIRE_MESSAGE(mutatedProvider4->load("aa.fsr", planPath("upscale_own_plan.lua"), error4),
		error4);
	REQUIRE_MESSAGE(mutatedProvider4->load("upscale.train", script4.path(), error4), error4);
	const auto context4 = makeContext(runtime, capability, mutatedProvider4);
	auto assembled4 = assembleGraph(context4, state, false, {});
	if (assembled4.has_value()) {
		const std::string mismatch4 = trainingShapeMismatch(assembled4->desc);
		CHECK_FALSE(mismatch4.empty());
		CHECK(mismatch4.find("training_accum_lr_adjoint") != std::string::npos);
	} else {
		CHECK(assembled4.error().code == RgRefusalCode::compileFailed);
		const std::string& msg4 = assembled4.error().message;
		// 删 accum LR 转置同时断了 training_accum_dmask（reactivity 读）与
		// training_accum_dluma（instability adjoint 读）；图编译按读先于写报出其中之一。
		CHECK((msg4.find("training_accum_dmask") != std::string::npos
			|| msg4.find("training_accum_dluma") != std::string::npos));
	}

	// 反锚 5：删掉 training_reactivity_adjoint 的插入（reactivity partial 写者断了）→
	// 形状/编译红。
	const std::string mutatedReact = replaceOnce(source,
		"    g:insert_before(reactivityAdjoint, rg.name.tonemap)\n\n", "\n");
	TempLuaFile script5{"mut_delete_reactivity_adjoint", mutatedReact};
	auto mutatedProvider5 = std::make_shared<LuaPlanProvider>();
	std::string error5;
	REQUIRE_MESSAGE(mutatedProvider5->load("aa.fsr", planPath("upscale_own_plan.lua"), error5),
		error5);
	REQUIRE_MESSAGE(mutatedProvider5->load("upscale.train", script5.path(), error5), error5);
	const auto context5 = makeContext(runtime, capability, mutatedProvider5);
	auto assembled5 = assembleGraph(context5, state, false, {});
	if (assembled5.has_value()) {
		const std::string mismatch5 = trainingShapeMismatch(assembled5->desc);
		CHECK_FALSE(mismatch5.empty());
		CHECK(mismatch5.find("training_reactivity_adjoint") != std::string::npos);
	} else {
		CHECK(assembled5.error().code == RgRefusalCode::compileFailed);
		CHECK(assembled5.error().message.find("training_reactivity_partial")
			!= std::string::npos);
	}

	// 反锚 6：漏 training_reactivity_partial 附件（plan 不建图属附件）→ 形状/编译红。
	const std::string mutatedNoPartial = replaceOnce(source,
		"    add_image(rg.name.training_reactivity_partial, {renderBase = true})\n", "");
	TempLuaFile script6{"mut_missing_reactivity_partial", mutatedNoPartial};
	auto mutatedProvider6 = std::make_shared<LuaPlanProvider>();
	std::string error6;
	REQUIRE_MESSAGE(mutatedProvider6->load("aa.fsr", planPath("upscale_own_plan.lua"), error6),
		error6);
	REQUIRE_MESSAGE(mutatedProvider6->load("upscale.train", script6.path(), error6), error6);
	const auto context6 = makeContext(runtime, capability, mutatedProvider6);
	auto assembled6 = assembleGraph(context6, state, false, {});
	if (assembled6.has_value()) {
		const std::string mismatch6 = trainingShapeMismatch(assembled6->desc);
		CHECK_FALSE(mismatch6.empty());
		CHECK(mismatch6.find("training_reactivity_partial") != std::string::npos);
	} else {
		const RgRefusalCode code6 = assembled6.error().code;
		CHECK_MESSAGE((code6 == RgRefusalCode::compileFailed
						  || code6 == RgRefusalCode::invalidEdit),
			"code=" << refusalCodeName(code6) << " msg=" << assembled6.error().message);
		CHECK_MESSAGE(assembled6.error().message.find("training_reactivity_partial")
				!= std::string::npos,
			assembled6.error().message);
	}

	// 反锚 7：前向链头色输入缺失（nil）→ 结构化 missingRole 拒绝（pass7 adjoint 要 replay
	// 链头色采样；不硬编码 ao_applied 的同一道门）。
	const std::string mutatedNoColor = replaceOnce(source,
		"local colorInput = g:color_input(rg.state.upscale_prepare_inputs)",
		"local colorInput = nil");
	TempLuaFile script7{"mut_missing_color_input", mutatedNoColor};
	auto mutatedProvider7 = std::make_shared<LuaPlanProvider>();
	std::string error7;
	REQUIRE_MESSAGE(mutatedProvider7->load("aa.fsr", planPath("upscale_own_plan.lua"), error7),
		error7);
	REQUIRE_MESSAGE(mutatedProvider7->load("upscale.train", script7.path(), error7), error7);
	const auto context7 = makeContext(runtime, capability, mutatedProvider7);
	auto assembled7 = assembleGraph(context7, state, false, {});
	REQUIRE_FALSE(assembled7.has_value());
	CHECK(assembled7.error().code == RgRefusalCode::missingRole);
	CHECK(assembled7.error().message.find("链头色输入") != std::string::npos);

	// 反锚 8：删掉 training_instability_adjoint 的插入（pass6 mask 邻接贡献写者断了）→
	// 形状/编译必须红。
	const std::string mutatedInst = replaceOnce(source,
		"    g:insert_before(instabilityAdjoint, rg.name.tonemap)\n\n", "\n");
	TempLuaFile script8{"mut_delete_instability_adjoint", mutatedInst};
	auto mutatedProvider8 = std::make_shared<LuaPlanProvider>();
	std::string error8;
	REQUIRE_MESSAGE(mutatedProvider8->load("aa.fsr", planPath("upscale_own_plan.lua"), error8),
		error8);
	REQUIRE_MESSAGE(mutatedProvider8->load("upscale.train", script8.path(), error8), error8);
	const auto context8 = makeContext(runtime, capability, mutatedProvider8);
	auto assembled8 = assembleGraph(context8, state, false, {});
	if (assembled8.has_value()) {
		const std::string mismatch8 = trainingShapeMismatch(assembled8->desc);
		CHECK_FALSE(mismatch8.empty());
		CHECK(mismatch8.find("training_instability_adjoint") != std::string::npos);
	} else {
		CHECK(assembled8.error().code == RgRefusalCode::compileFailed);
		CHECK(assembled8.error().message.find("training_instability_dmask")
			!= std::string::npos);
	}

	// 反锚 9：漏 training_instability_dmask 附件（plan 不建图属附件）→ 形状/编译红。
	const std::string mutatedNoInstDmask = replaceOnce(source,
		"    add_image(rg.name.training_instability_dmask, {renderBase = true})\n", "");
	TempLuaFile script9{"mut_missing_instability_dmask", mutatedNoInstDmask};
	auto mutatedProvider9 = std::make_shared<LuaPlanProvider>();
	std::string error9;
	REQUIRE_MESSAGE(mutatedProvider9->load("aa.fsr", planPath("upscale_own_plan.lua"), error9),
		error9);
	REQUIRE_MESSAGE(mutatedProvider9->load("upscale.train", script9.path(), error9), error9);
	const auto context9 = makeContext(runtime, capability, mutatedProvider9);
	auto assembled9 = assembleGraph(context9, state, false, {});
	if (assembled9.has_value()) {
		const std::string mismatch9 = trainingShapeMismatch(assembled9->desc);
		CHECK_FALSE(mismatch9.empty());
		CHECK(mismatch9.find("training_instability_dmask") != std::string::npos);
	} else {
		const RgRefusalCode code9 = assembled9.error().code;
		CHECK_MESSAGE((code9 == RgRefusalCode::compileFailed
						  || code9 == RgRefusalCode::invalidEdit),
			"code=" << refusalCodeName(code9) << " msg=" << assembled9.error().message);
		CHECK_MESSAGE(assembled9.error().message.find("training_instability_dmask")
				!= std::string::npos,
			assembled9.error().message);
	}

	// 反锚 10：删掉 training_reactivity_adjoint 对 training_instability_dmask 的输入边
	// （pass6 mask 邻接贡献不进 pass5 seed）→ 形状判据必须红。
	const std::string mutatedNoInstEdge = replaceOnce(source,
		"    reactivityAdjoint:input(rg.name.training_instability_dmask, rg.usage.sampleRead)\n",
		"");
	TempLuaFile script10{"mut_missing_instability_edge", mutatedNoInstEdge};
	auto mutatedProvider10 = std::make_shared<LuaPlanProvider>();
	std::string error10;
	REQUIRE_MESSAGE(mutatedProvider10->load("aa.fsr", planPath("upscale_own_plan.lua"), error10),
		error10);
	REQUIRE_MESSAGE(mutatedProvider10->load("upscale.train", script10.path(), error10),
		error10);
	const auto context10 = makeContext(runtime, capability, mutatedProvider10);
	auto assembled10 = assembleGraph(context10, state, false, {});
	REQUIRE(assembled10.has_value());
	const std::string mismatch10 = trainingShapeMismatch(assembled10->desc);
	CHECK_FALSE(mismatch10.empty());
	CHECK(mismatch10.find("training_reactivity_adjoint") != std::string::npos);

	// ── 阶段 3B-2b-3 反向完备性反锚 11–17（纯值 desc 变异 + 真生产 Lua 变异）────────
	RgGraphDesc baseDesc;
	{
		const auto context = makeContext(runtime, capability, provider);
		auto assembled = assembleGraph(context, state, false, {});
		REQUIRE_MESSAGE(assembled.has_value(), assembled.error().message);
		const std::string baseIssue = trainingCompletenessMismatch(assembled->desc);
		REQUIRE_MESSAGE(baseIssue.empty(), baseIssue);
		baseDesc = assembled->desc;
	}

	// 反锚 11（纯值）：前向 pass1 加参数缓冲读边 → 常数停边/读者集合红。
	{
		RgGraphDesc mutated = baseDesc;
		RgPassDesc* prep = findPassMut(mutated, kUpscalePrepareInputsState);
		REQUIRE(prep != nullptr);
		prep->inputs.push_back(
			RgPassAttachment{std::string{kUpscaleParamBufferName}, RgUsage::storageRead});
		const std::string m = trainingCompletenessMismatch(mutated);
		CHECK_FALSE(m.empty());
		CHECK((m.find(kUpscaleParamBufferName) != std::string::npos
			|| m.find(kUpscalePrepareInputsState) != std::string::npos));
	}

	// 反锚 12（真生产 Lua 路径）：前向 pass4 shading_change 加参数缓冲读边 → 判据红。
	{
		auto forwardText = file_io::readText(planPath("upscale_own_plan.lua"));
		REQUIRE_MESSAGE(forwardText.has_value(), "读不到前向 plan 脚本");
		const std::string mutatedForward = replaceOnce(*forwardText,
			"    p = new_pass(rg.state.upscale_shading_change, 8, 8, 1)\n"
			"    uav(p, rg.name.upscale_shading_change)\n"
			"    srv(p, rg.name.upscale_spd_mips)\n",
			"    p = new_pass(rg.state.upscale_shading_change, 8, 8, 1)\n"
			"    uav(p, rg.name.upscale_shading_change)\n"
			"    srv(p, rg.name.upscale_spd_mips)\n"
			"    p:input(rg.name.upscale_param_buffer, rg.usage.storageRead)\n");
		TempLuaFile forwardScript{"mut_forward_param_edge", mutatedForward};
		auto mutatedProvider = std::make_shared<LuaPlanProvider>();
		std::string error;
		REQUIRE_MESSAGE(mutatedProvider->load("aa.fsr", forwardScript.path(), error), error);
		REQUIRE_MESSAGE(mutatedProvider->load("upscale.train",
			planPath("upscale_train_plan.lua"), error), error);
		const auto context = makeContext(runtime, capability, mutatedProvider);
		auto assembled = assembleGraph(context, state, false, {});
		REQUIRE_MESSAGE(assembled.has_value(), assembled.error().message);
		const std::string m = trainingCompletenessMismatch(assembled->desc);
		CHECK_FALSE(m.empty());
		CHECK((m.find(kUpscaleParamBufferName) != std::string::npos
			|| m.find(kUpscaleShadingChangeState) != std::string::npos));
	}

	// 反锚 13（纯值）：训练 pass 加 history 输出写边 → history detach 判据红。
	{
		RgGraphDesc mutated = baseDesc;
		RgPassDesc* accum = findPassMut(mutated, kTrainingAccumAdjointPassName);
		REQUIRE(accum != nullptr);
		accum->outputs.push_back(
			RgPassAttachment{std::string{kUpscaleNewLocksName}, RgUsage::storageImageWrite});
		const std::string m = trainingCompletenessMismatch(mutated);
		CHECK_FALSE(m.empty());
		CHECK(m.find("history") != std::string::npos);
		CHECK(m.find(kUpscaleNewLocksName) != std::string::npos);
	}

	// 反锚 14（纯值）：训练 pass 对 history 的引用改成 storageImageReadWrite → 判据红。
	{
		RgGraphDesc mutated = baseDesc;
		RgPassDesc* accum = findPassMut(mutated, kTrainingAccumAdjointPassName);
		REQUIRE(accum != nullptr);
		bool hit = false;
		for (auto& in : accum->inputs) {
			if (in.attachment == kUpscaleInternalUpscaled1Name) {
				in.usage = RgUsage::storageImageReadWrite;
				hit = true;
			}
		}
		REQUIRE(hit);
		const std::string m = trainingCompletenessMismatch(mutated);
		CHECK_FALSE(m.empty());
		CHECK(m.find("sampleRead") != std::string::npos);
	}

	// 反锚 15（真生产 Lua 路径）：训练 pass 加 history 输出写边 → 判据红。
	{
		const std::string mutatedHist = replaceOnce(source,
			"    g:insert_before(accumAdjoint, rg.name.tonemap)",
			"    accumAdjoint:output(rg.name.upscale_new_locks, rg.usage.storageImageWrite,\n"
			"        rg.load.load, rg.store.store)\n"
			"    g:insert_before(accumAdjoint, rg.name.tonemap)");
		TempLuaFile script11{"mut_history_write_edge", mutatedHist};
		auto mutatedProvider = std::make_shared<LuaPlanProvider>();
		std::string error;
		REQUIRE_MESSAGE(mutatedProvider->load("aa.fsr", planPath("upscale_own_plan.lua"), error),
			error);
		REQUIRE_MESSAGE(mutatedProvider->load("upscale.train", script11.path(), error), error);
		const auto context = makeContext(runtime, capability, mutatedProvider);
		auto assembled = assembleGraph(context, state, false, {});
		REQUIRE_MESSAGE(assembled.has_value(), assembled.error().message);
		const std::string m = trainingCompletenessMismatch(assembled->desc);
		CHECK_FALSE(m.empty());
		CHECK(m.find("history") != std::string::npos);
		CHECK(m.find(kUpscaleNewLocksName) != std::string::npos);
	}

	// 反锚 16（纯值）：删 training_rcas_adjoint → 完备性判据红（缺 adjoint pass）。
	{
		RgGraphDesc mutated = baseDesc;
		const auto it = std::ranges::find_if(mutated.passes, [](const RgPassDesc& p) {
			return p.name == kTrainingRcasAdjointState;
		});
		REQUIRE(it != mutated.passes.end());
		mutated.passes.erase(it);
		const std::string m = trainingCompletenessMismatch(mutated);
		CHECK_FALSE(m.empty());
		CHECK(m.find(kTrainingRcasAdjointState) != std::string::npos);
	}

	// 反锚 17（纯值）：删 pass5 adjoint 的 instability_dmask 输入边（seed 合流缺一半）→ 红。
	{
		RgGraphDesc mutated = baseDesc;
		RgPassDesc* ra = findPassMut(mutated, kTrainingReactivityAdjointState);
		REQUIRE(ra != nullptr);
		const std::size_t before = ra->inputs.size();
		std::erase_if(ra->inputs, [](const RgPassAttachment& in) {
			return in.attachment == kTrainingInstabilityDmaskName;
		});
		REQUIRE(ra->inputs.size() + 1u == before);
		const std::string m = trainingCompletenessMismatch(mutated);
		CHECK_FALSE(m.empty());
		CHECK((m.find("seed") != std::string::npos
			|| m.find("training_instability_dmask") != std::string::npos));
	}
}

}  // namespace Knodax
