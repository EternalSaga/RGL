module;
#include <doctest/doctest.h>
#include <array>
#include <cstddef>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

/**
 * test_training_graph —— 阶段 3B-2a dev-only 训练图特性（`upscale.train`）的验收
 * （纯 CPU，零设备：真 LuaPlanProvider + 真 assembleGraph/compileRenderGraph）。
 *
 * ## 被测
 *  · catalog 双闸：`upscale.train` requiresFeatures={aa.fsr}、
 *    requiresCapabilities={fsrUpscaler, upscaleTraining}、after={aa.fsr}、provides 16 pass/25 附件
 *    （l2 = 9/17，l2_temporal = 16/25 的并集超集）；
 *  · 生产 Lua plan（`upscale_train_plan.lua`）双形态（`loss` 参数缺省 l2）：
 *    - l2 = 既有 9 pass/17 附件顺序（upscale_rcas → training_gt_upload → training_loss →
 *      training_loss_reduce → rcas/accum/accumLr/instability/reactivity adjoint →
 *      dparams_reduce → tonemap）；时域附件/pass 一律不在图里（零挂载）；
 *    - l2_temporal = 追加训练段末尾：training_prev_gt_upload / training_velocity_upload
 *      （插在 gt_upload 后）→ loss 读 prev-out/prev-gt/velocity 写 partial + temporal_diff →
 *      reduce → training_temporal_dloss 写 dloss → 切片 3a 转置三 pass
 *      （training_temporal_prev_out_clear → training_temporal_prev_out_adjoint →
 *      training_temporal_prev_out_finalize，产 training_prev_out_dgrad）→ 反向段 →
 *      dparams_reduce → tonemap → 帧末 training_prev_out_commit blit（history 写）；
 *  · 切片 3a 反锚：dgrad 只被 finalize 写、**无任何 K=1 消费者**（接进 rcas/adjoint/dparams
 *    必红）；l2 形态出现新 pass/附件必红；clear→adjoint→finalize 的 buffer 屏障缺失必红；
 *  · pass7 adjoint 的链头色输入从图事实（forward edge）解析（不硬编码 ao_applied）；
 *  · 图发 GT / prev GT / velocity 宿主上传 buffer 的 hostWrite→computeRead 屏障；
 *  · prev-out history：desc.history=true、只被 training_loss 读 / 只被帧末 commit 写、
 *    **无训练 adjoint 边**（K=1 detach）；prev GT/velocity 仅 training_loss 读；
 *  · 交付 `aa=fsr` 图（训练子系统未声明/模式关）零训练节点/附件；
 *  · 双闸拒绝：训练激活而能力缺 → capabilityMissing；训练激活而 aa != fsr → missingFeature；
 *  · 静态回退：无 Lua provider 时 `upscale.train` 返回结构化 legacyNotPlanned（不静默跳过）；
 *  · 阶段 3B-2b-3/阶段 4 切片 2 反向完备性（`trainingCompletenessMismatch` 纯值校验 + 与
 *    参数注册表 `upscaleBackwardCompletenessSpecs()` 对账）：参数缓冲读者集合、训练输出
 *    ⊆ training_*、K=1 history detach、可微输出全有消费路径 + 首期 6 参数可达性；temporal
 *    形态追加：prev-out/prev-gt/velocity/temporal_diff 唯一读写者集合、prev-out 无 adjoint
 *    反向消费/写者、l2 形态零时域槽/读边；
 *  · 反锚：删掉 loss pass / rcas adjoint pass 插入后形状判据红；加 pass1–4 参数边、给训练
 *    pass 加 history 写边、删 adjoint pass / 漏 dmask 边、给 prev-out 建反向消费边、给
 *    prev GT/velocity 加非 loss 读者、在 l2 形态给 loss 画新槽读边均被完备性判据判红。
 *
 * ## 变异红线
 *  M1 从 catalog 删 requiresCapabilities/requiresFeatures → 双闸拒绝用例红；
 *  M2 plan 复制前向 8 pass → 顺序/计数用例红；
 *  M3 plan 不插 insertion / 删 loss pass → shape 判据红（anti-anchor 用例自证敏感）；
 *  M4 去掉 planTrainingGtBufferBarrier 注入 → buffer barrier 用例红（l2 1 条 / temporal 3 条）；
 *  M5 训练激活时仍让交付图含训练节点 → 交付图零训练用例红；
 *  M6 前 4 pass 加参数缓冲边 / 训练 pass 写 history / 删 adjoint pass / 漏 dmask 边 →
 *     完备性判据（`trainingCompletenessMismatch`）必红（反锚 11–15 实测）；
 *  M7 注册表 forwardPasses/adjointPasses 并集与图事实不符 → 对账判据红；
 *  M8（阶段 4 切片 2/3a）plan 忽略 loss 参数恒落 l2 形态 → temporal 形态用例红；l2 形态含
 *     时域附件/读边 → `trainingTemporalAbsentMismatch` 红；给 prev-out 建 adjoint 消费/写边
 *     或给 prev GT/velocity 加非 loss 读者 → temporal 完备性判据红；给 dgrad 接 K=1 消费者
 *     （rcas adjoint / dparams reduce）或给它加非 finalize 写者 → 切片 3a 完备性判据红。
 */
export module test_training_graph;

import kdxstd;
import file_io;
import kdxvk;
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;
import render_graph_assembly;
import render_graph_editor_service;  // rgActiveGraphHash / rgAttachmentTableHash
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
	return RgGraphAssemblyContext{.basePlanProvider = std::make_shared<LuaBasePlanProvider>(),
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

/** 训练基础 loss+反向段 9 条 pass（顺序 = 图序契约）。 */
const std::array<std::string_view, 9> kTrainingPassNames{kTrainingGtUploadPassName,
	kTrainingLossPassName, kTrainingLossReducePassName, kTrainingRcasAdjointPassName,
	kTrainingAccumAdjointPassName, kTrainingAccumLrAdjointPassName,
	kTrainingInstabilityAdjointPassName, kTrainingReactivityAdjointPassName,
	kTrainingDparamsReducePassName};

/** 阶段 4 切片 2/3a：l2_temporal 形态追加的 7 条 pass（6 compute + 帧末 blit commit）。 */
const std::array<std::string_view, 7> kTemporalTrainingPassNames{
	kTrainingPrevGtUploadPassName, kTrainingVelocityUploadPassName,
	kTrainingTemporalDlossPassName, kTrainingTemporalPrevOutClearPassName,
	kTrainingTemporalPrevOutAdjointPassName, kTrainingTemporalPrevOutFinalizePassName,
	kTrainingPrevOutCommitPassName};

/** 阶段 4 切片 2/3a：l2_temporal 形态追加的 8 枚附件（5 image + 3 buffer）。 */
const std::array<std::string_view, 8> kTemporalTrainingAttachmentNames{kTrainingPrevOutName,
	kTrainingPrevGtName, kTrainingVelocityName, kTrainingTemporalDiffName,
	kTrainingPrevOutDgradName, kTrainingPrevGtBufferName, kTrainingVelocityBufferName,
	kTrainingPrevOutDgradAccumName};

/** K=1 history detach 的 7 枚状态/history 资源（训练反向 pass 只能 sampleRead、不得写）。 */
const std::array<std::string_view, 7> kDetachedHistoryNames{kUpscaleInternalUpscaled1Name,
	kUpscaleInternalUpscaled2Name, kUpscaleLumaHistory1Name, kUpscaleLumaHistory2Name,
	kUpscaleAccumulation1Name, kUpscaleAccumulation2Name, kUpscaleNewLocksName};

bool isTrainingPassName(std::string_view name) {
	return std::ranges::find(kTrainingPassNames, name) != kTrainingPassNames.end()
		|| std::ranges::find(kTemporalTrainingPassNames, name)
			!= kTemporalTrainingPassNames.end();
}

/** 阶段 4 切片 2：l2 形态必须完全不含时域槽/读边（零挂载）。返回第一条原因，空 = 合格。 */
std::string trainingTemporalAbsentMismatch(const RgGraphDesc& desc) {
	for (std::string_view name : kTemporalTrainingPassNames)
		if (findPass(desc, name) != nullptr)
			return "l2 形态不该出现时域 pass: " + std::string{name};
	for (std::string_view name : kTemporalTrainingAttachmentNames)
		if (findAttachment(desc, name) != nullptr)
			return "l2 形态不该出现时域附件: " + std::string{name};
	const RgPassDesc* loss = findPass(desc, kTrainingLossPassName);
	if (loss == nullptr)
		return "缺 training_loss pass";
	for (std::string_view name : {kTrainingPrevOutName, kTrainingPrevGtName,
		     kTrainingVelocityName, kTrainingTemporalDiffName, kTrainingPrevOutDgradName})
		if (hasInput(*loss, name, RgUsage::sampleRead)
			|| hasInput(*loss, name, RgUsage::storageRead))
			return "l2 形态 training_loss 不该读时域槽: " + std::string{name};
	for (std::string_view name : {kTrainingTemporalPrevOutClearPassName,
		     kTrainingTemporalPrevOutAdjointPassName, kTrainingTemporalPrevOutFinalizePassName})
		if (findPass(desc, name) != nullptr)
			return "l2 形态不该出现切片 3a 转置 pass: " + std::string{name};
	return {};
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
std::string trainingShapeMismatch(const RgGraphDesc& desc, bool temporal = false) {
	for (std::string_view name : kTrainingPassNames) {
		if (findPass(desc, name) == nullptr)
			return "缺 pass " + std::string{name};
	}
	if (temporal) {
		for (std::string_view name : kTemporalTrainingPassNames)
			if (findPass(desc, name) == nullptr)
				return "缺时域 pass " + std::string{name};
	} else if (const std::string absent = trainingTemporalAbsentMismatch(desc); !absent.empty()) {
		return absent;
	}
	const size_t rcas = passIndex(desc, kUpscaleRcasState);
	const size_t upload = passIndex(desc, kTrainingGtUploadPassName);
	const size_t prevGtUpload = passIndex(desc, kTrainingPrevGtUploadPassName);
	const size_t velocityUpload = passIndex(desc, kTrainingVelocityUploadPassName);
	const size_t loss = passIndex(desc, kTrainingLossPassName);
	const size_t reduce = passIndex(desc, kTrainingLossReducePassName);
	const size_t temporalDloss = passIndex(desc, kTrainingTemporalDlossPassName);
	const size_t prevClear = passIndex(desc, kTrainingTemporalPrevOutClearPassName);
	const size_t prevAdjoint = passIndex(desc, kTrainingTemporalPrevOutAdjointPassName);
	const size_t prevFinalize = passIndex(desc, kTrainingTemporalPrevOutFinalizePassName);
	const size_t adjoint = passIndex(desc, kTrainingRcasAdjointPassName);
	const size_t accumAdjoint = passIndex(desc, kTrainingAccumAdjointPassName);
	const size_t accumLr = passIndex(desc, kTrainingAccumLrAdjointPassName);
	const size_t instability = passIndex(desc, kTrainingInstabilityAdjointPassName);
	const size_t reactivity = passIndex(desc, kTrainingReactivityAdjointPassName);
	const size_t dparamsReduce = passIndex(desc, kTrainingDparamsReducePassName);
	const size_t tonemap = passIndex(desc, kTonemapState);
	const size_t commit = passIndex(desc, kTrainingPrevOutCommitPassName);
	const bool baseOrder = rcas < upload && upload < loss && loss < reduce && reduce < adjoint
		&& adjoint < accumAdjoint && accumAdjoint < accumLr && accumLr < instability
		&& instability < reactivity && reactivity < dparamsReduce && dparamsReduce < tonemap;
	const bool temporalOrder = temporal
		? (upload < prevGtUpload && prevGtUpload < velocityUpload && velocityUpload < loss
			  && reduce < temporalDloss && temporalDloss < prevClear && prevClear < prevAdjoint
			  && prevAdjoint < prevFinalize && prevFinalize < adjoint && tonemap < commit)
		: true;
	if (!baseOrder || !temporalOrder)
		return "训练 pass 顺序不符（9 pass 顺序 + l2_temporal 追加顺序/帧末 commit 契约）";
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
	if (temporal) {
		for (std::string_view name : kTemporalTrainingAttachmentNames)
			if (findAttachment(desc, name) == nullptr)
				return "缺时域附件 " + std::string{name};
	}
	const RgPassDesc& u = *findPass(desc, kTrainingGtUploadPassName);
	if (!hasInput(u, kTrainingGtBufferName, RgUsage::storageRead)
		|| !hasOutput(u, kTrainingGtName, RgUsage::storageImageWrite))
		return "training_gt_upload 读写边与契约不符";
	if (temporal) {
		const RgPassDesc& pu = *findPass(desc, kTrainingPrevGtUploadPassName);
		if (!hasInput(pu, kTrainingPrevGtBufferName, RgUsage::storageRead)
			|| !hasOutput(pu, kTrainingPrevGtName, RgUsage::storageImageWrite)
			|| pu.compute.dispatch != RgComputeDispatch::imageExtent
			|| pu.compute.sizeFrom != std::string{kTrainingPrevGtName})
			return "training_prev_gt_upload 读写边与契约不符";
		const RgPassDesc& vu = *findPass(desc, kTrainingVelocityUploadPassName);
		if (!hasInput(vu, kTrainingVelocityBufferName, RgUsage::storageRead)
			|| !hasOutput(vu, kTrainingVelocityName, RgUsage::storageImageWrite)
			|| vu.compute.dispatch != RgComputeDispatch::imageExtent
			|| vu.compute.sizeFrom != std::string{kTrainingVelocityName})
			return "training_velocity_upload 读写边与契约不符";
		const RgAttachmentDesc* prevOut = findAttachment(desc, kTrainingPrevOutName);
		if (prevOut == nullptr || !prevOut->history)
			return "training_prev_out 必须是 history=true 的跨帧附件";
		const RgPassDesc& c = *findPass(desc, kTrainingPrevOutCommitPassName);
		if (!hasInput(c, kUpscaleOutName, RgUsage::transferRead)
			|| !hasOutput(c, kTrainingPrevOutName, RgUsage::transferWrite))
			return "training_prev_out_commit 读写边与契约不符（upscale_out→prev_out blit）";
	}
	const RgPassDesc& l = *findPass(desc, kTrainingLossPassName);
	if (temporal) {
		if (!hasInput(l, kUpscaleOutName, RgUsage::sampleRead)
			|| !hasInput(l, kTrainingGtName, RgUsage::sampleRead)
			|| !hasInput(l, kTrainingPrevOutName, RgUsage::sampleRead)
			|| !hasInput(l, kTrainingPrevGtName, RgUsage::sampleRead)
			|| !hasInput(l, kTrainingVelocityName, RgUsage::sampleRead)
			|| !hasOutput(l, kTrainingLossPartialName, RgUsage::storageImageWrite)
			|| !hasOutput(l, kTrainingTemporalDiffName, RgUsage::storageImageWrite)
			|| hasOutput(l, kTrainingDlossName, RgUsage::storageImageWrite))
			return "training_loss（l2_temporal）读写边与契约不符";
		const RgPassDesc& td = *findPass(desc, kTrainingTemporalDlossPassName);
		if (!hasInput(td, kUpscaleOutName, RgUsage::sampleRead)
			|| !hasInput(td, kTrainingGtName, RgUsage::sampleRead)
			|| !hasInput(td, kTrainingTemporalDiffName, RgUsage::sampleRead)
			|| !hasInput(td, kTrainingLossReadoutName, RgUsage::sampleRead)
			|| !hasOutput(td, kTrainingDlossName, RgUsage::storageImageWrite)
			|| td.compute.dispatch != RgComputeDispatch::imageExtent
			|| td.compute.sizeFrom != std::string{kTrainingDlossName})
			return "training_temporal_dloss 读写边与契约不符";
		const RgPassDesc& pc = *findPass(desc, kTrainingTemporalPrevOutClearPassName);
		if (!hasOutput(pc, kTrainingPrevOutDgradAccumName, RgUsage::storageWrite)
			|| pc.compute.dispatch != RgComputeDispatch::bodyOwned)
			return "training_temporal_prev_out_clear 读写边/档位与契约不符";
		const RgPassDesc& pa = *findPass(desc, kTrainingTemporalPrevOutAdjointPassName);
		if (!hasInput(pa, kTrainingTemporalDiffName, RgUsage::sampleRead)
			|| !hasInput(pa, kTrainingVelocityName, RgUsage::sampleRead)
			|| !hasInput(pa, kTrainingLossReadoutName, RgUsage::sampleRead)
			|| !hasOutput(pa, kTrainingPrevOutDgradAccumName, RgUsage::storageWrite)
			|| pa.compute.dispatch != RgComputeDispatch::bodyOwned)
			return "training_temporal_prev_out_adjoint 读写边/档位与契约不符";
		const RgPassDesc& pf = *findPass(desc, kTrainingTemporalPrevOutFinalizePassName);
		if (!hasInput(pf, kTrainingPrevOutDgradAccumName, RgUsage::storageRead)
			|| !hasInput(pf, kTrainingLossReadoutName, RgUsage::sampleRead)
			|| !hasOutput(pf, kTrainingPrevOutDgradName, RgUsage::storageImageWrite)
			|| pf.compute.dispatch != RgComputeDispatch::imageExtent
			|| pf.compute.sizeFrom != std::string{kTrainingPrevOutDgradName})
			return "training_temporal_prev_out_finalize 读写边/档位与契约不符";
	} else if (!hasInput(l, kUpscaleOutName, RgUsage::sampleRead)
		|| !hasInput(l, kTrainingGtName, RgUsage::sampleRead)
		|| !hasOutput(l, kTrainingDlossName, RgUsage::storageImageWrite)
		|| !hasOutput(l, kTrainingLossPartialName, RgUsage::storageImageWrite)) {
		return "training_loss 读写边与契约不符";
	}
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
std::string trainingCompletenessMismatch(const RgGraphDesc& desc, bool temporal = false) {
	if (!temporal) {
		if (const std::string absent = trainingTemporalAbsentMismatch(desc); !absent.empty())
			return absent;
	}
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
	if (temporal) {
		for (std::string_view name : kTemporalTrainingPassNames) {
			const RgPassDesc* p = findPass(desc, name);
			if (p == nullptr) return "缺时域训练 pass " + std::string{name};
			for (const auto& out : p->outputs)
				if (out.attachment.rfind("training_", 0) != 0)
					return "时域训练 pass 输出写到非 training_* 附件: " + std::string{name}
						+ " -> " + out.attachment;
			for (const auto& in : p->inputs)
				if (in.attachment == kUpscaleParamBufferName)
					return "时域训练 pass 不该读参数缓冲: " + std::string{name};
		}
	}
	// 4b) 可微输出全有消费路径：非终端训练输出（终端 = 5 枚 host 读回 / K>1 历史 seed）
	// 必须有读者。切片 3a 的 `training_prev_out_dgrad` 是**K=1 终端**（无图内消费者、
	// 不进 dParams；K=2 replay 才接它）⟹ 在终端名单里，不是漏接 adjoint。
	const std::array<std::string_view, 5> kTerminalTraining{kTrainingDparamsBufferName,
		kTrainingDparamsReadoutName, kTrainingLossScalarBufferName, kTrainingLossReadoutName,
		kTrainingPrevOutDgradName};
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
	if (!temporal)
		return {};
	// 8) 阶段 4 切片 2：l2_temporal 时域槽/边完备性 + K=1 prev-out detach 硬判据。
	const RgAttachmentDesc* prevOutDesc = findAttachment(desc, kTrainingPrevOutName);
	if (prevOutDesc == nullptr || !prevOutDesc->history)
		return "training_prev_out 必须是 history=true 的跨帧附件";
	const auto assertRefs = [&](std::string_view attachment,
		std::initializer_list<std::string_view> writers,
		std::initializer_list<std::string_view> readers) -> std::string {
		const auto contains = [](std::initializer_list<std::string_view> list,
								  std::string_view value) {
			return std::ranges::find(list, value) != list.end();
		};
		for (const auto& pass : desc.passes) {
			for (const auto& out : pass.outputs)
				if (out.attachment == attachment && !contains(writers, pass.name))
					return "时域槽 '" + std::string{attachment} + "' 出现非预期写者: "
						+ pass.name;
			for (const auto& in : pass.inputs)
				if (in.attachment == attachment && !contains(readers, pass.name))
					return "时域槽 '" + std::string{attachment} + "' 出现非预期读者: "
						+ pass.name;
		}
		return {};
	};
	// 切片 3a：`training_temporal_diff` 与 `training_velocity` 多一个转置 adjoint 读者
	// （读 diff 取 sign、读 velocity 复算 tap）；prev-out/prev GT 仍只 loss 读、唯一写者。
	if (const std::string m = assertRefs(kTrainingPrevOutName,
			{kTrainingPrevOutCommitPassName}, {kTrainingLossPassName});
		!m.empty())
		return m;
	if (const std::string m = assertRefs(kTrainingPrevGtName,
			{kTrainingPrevGtUploadPassName}, {kTrainingLossPassName});
		!m.empty())
		return m;
	if (const std::string m = assertRefs(kTrainingVelocityName,
			{kTrainingVelocityUploadPassName},
			{kTrainingLossPassName, kTrainingTemporalPrevOutAdjointPassName});
		!m.empty())
		return m;
	if (const std::string m = assertRefs(kTrainingTemporalDiffName,
			{kTrainingLossPassName},
			{kTrainingTemporalDlossPassName, kTrainingTemporalPrevOutAdjointPassName});
		!m.empty())
		return m;
	const RgPassDesc* tdloss = findPass(desc, kTrainingTemporalDlossPassName);
	if (tdloss == nullptr || !hasOutput(*tdloss, kTrainingDlossName, RgUsage::storageImageWrite))
		return "training_temporal_dloss 缺 dloss 写边（l2_temporal 的 dloss 唯一生产者）";
	if (const RgPassDesc* tloss = findPass(desc, kTrainingLossPassName);
		tloss == nullptr || hasOutput(*tloss, kTrainingDlossName, RgUsage::storageImageWrite))
		return "l2_temporal 下 training_loss 不该直接写 " + std::string{kTrainingDlossName}
			+ "（dloss 由 temporal_dloss 写）";
	if (tdloss == nullptr
		|| !hasInput(*tdloss, kTrainingLossReadoutName, RgUsage::sampleRead)
		|| !hasInput(*tdloss, kTrainingTemporalDiffName, RgUsage::sampleRead))
		return "training_temporal_dloss 缺 N_valid/diff 输入边";
	// 切片 3a：dgrad 只能由 finalize 写、**K=1 下不得有任何读者**（接进 rcas/adjoint/
	// dparams 等 K=1 反向链 = 破坏「仅产 K>1 历史 seed」契约 → 红）；accum 写者只能是
	// clear + adjoint、读者只能是 finalize（多写/多读 = 旁路漏进 K=1 链或屏障无锚点）。
	for (const auto& pass : desc.passes) {
		for (const auto& out : pass.outputs)
			if (out.attachment == kTrainingPrevOutDgradName
				&& pass.name != kTrainingTemporalPrevOutFinalizePassName)
				return "training_prev_out_dgrad 出现非预期写者: " + pass.name;
		for (const auto& in : pass.inputs)
			if (in.attachment == kTrainingPrevOutDgradName)
				return "training_prev_out_dgrad 在 K=1 下不该有消费者（仅 K>1 历史 seed）: "
					+ pass.name;
		for (const auto& out : pass.outputs)
			if (out.attachment == kTrainingPrevOutDgradAccumName
				&& pass.name != kTrainingTemporalPrevOutClearPassName
				&& pass.name != kTrainingTemporalPrevOutAdjointPassName)
				return "training_prev_out_dgrad_accum 非预期写者: " + pass.name;
		for (const auto& in : pass.inputs)
			if (in.attachment == kTrainingPrevOutDgradAccumName
				&& pass.name != kTrainingTemporalPrevOutFinalizePassName)
				return "training_prev_out_dgrad_accum 非预期读者: " + pass.name;
	}
	const RgPassDesc* pClear = findPass(desc, kTrainingTemporalPrevOutClearPassName);
	const RgPassDesc* pAdjoint = findPass(desc, kTrainingTemporalPrevOutAdjointPassName);
	const RgPassDesc* pFinalize = findPass(desc, kTrainingTemporalPrevOutFinalizePassName);
	if (pClear == nullptr || !hasOutput(*pClear, kTrainingPrevOutDgradAccumName,
							 RgUsage::storageWrite))
		return "training_temporal_prev_out_clear 缺 accum storageWrite 边";
	if (pAdjoint == nullptr || !hasOutput(*pAdjoint, kTrainingPrevOutDgradAccumName,
								 RgUsage::storageWrite))
		return "training_temporal_prev_out_adjoint 缺 accum storageWrite 边";
	if (pFinalize == nullptr
		|| !hasInput(*pFinalize, kTrainingPrevOutDgradAccumName, RgUsage::storageRead)
		|| !hasOutput(*pFinalize, kTrainingPrevOutDgradName, RgUsage::storageImageWrite))
		return "training_temporal_prev_out_finalize 缺 accum 读 / dgrad 写边";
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
	CHECK(impl->providesPasses.size() == 16u);
	CHECK(impl->providesAttachments.size() == 25u);
	for (std::string_view pass : {kTrainingGtUploadPassName, kTrainingLossPassName,
		     kTrainingLossReducePassName, kTrainingRcasAdjointPassName,
		     kTrainingAccumAdjointPassName, kTrainingAccumLrAdjointPassName,
		     kTrainingInstabilityAdjointPassName, kTrainingReactivityAdjointPassName,
		     kTrainingDparamsReducePassName})
		CHECK(std::ranges::find(impl->providesPasses, std::string{pass})
			!= impl->providesPasses.end());
	// 阶段 4 切片 2：l2_temporal 追加 4 pass / 6 附件也已申报（并集超集）。
	for (std::string_view pass : kTemporalTrainingPassNames)
		CHECK(std::ranges::find(impl->providesPasses, std::string{pass})
			!= impl->providesPasses.end());
	for (std::string_view att : kTemporalTrainingAttachmentNames)
		CHECK(std::ranges::find(impl->providesAttachments, std::string{att})
			!= impl->providesAttachments.end());

	// 无 Lua provider 时静态表给出**结构化拒绝**（legacyNotPlanned），不是空指针静默跳过。
	const RgFeaturePlanFn fallback = featurePlanFunction("upscale.train");
	REQUIRE(static_cast<bool>(fallback));
	const RgFeaturePlan plan = fallback(deferredRenderGraphDesc(), RgPlanInput{});
	CHECK(plan.refusal.code == RgRefusalCode::legacyNotPlanned);
	CHECK(plan.ops.empty());
}

TEST_CASE("阶段 3B-2a：生产 Lua plan 落图形状（只追加 loss 段、顺序/边/屏障/附件规格）") {
	// 图编译校验 buffer 附件名已注册（尺寸来源 = 输出分辨率）。
	registerTrainingGraphAttachments(vk::Extent2D{320u, 180u}, vk::Extent2D{320u, 180u});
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
	const std::string mismatch = trainingShapeMismatch(a.desc, false);
	CHECK_MESSAGE(mismatch.empty(), mismatch);
	// 阶段 3B-2b-3 反向完备性判据（与参数注册表声明表对账）：现图必绿。
	const std::string incomplete = trainingCompletenessMismatch(a.desc, false);
	CHECK_MESSAGE(incomplete.empty(), incomplete);
	// 阶段 4 切片 2：l2 形态零时域挂载（无时域 pass/附件/读边）。
	CHECK(trainingTemporalAbsentMismatch(a.desc).empty());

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

TEST_CASE("阶段 4 切片 2/3a：l2_temporal 落图形状（16 pass/25 附件、时域+转置边、history prev-out、屏障）") {
	registerTrainingGraphAttachments(vk::Extent2D{320u, 180u}, vk::Extent2D{240u, 135u});
	auto provider = loadTrainingProvider();
	RuntimeConfig runtime = legalBaseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.velocityField = true;
	const RgCapability capability = allCapabilities();
	const RgGraphAssemblyContext context = makeContext(runtime, capability, provider);
	const RgGraphState state = builtinIntent(runtime, ShadowConfig{}, false, false, false,
		/*trainingActive=*/true, /*trainingTemporalLoss=*/true);
	auto assembled = assembleGraph(context, state, false, {});
	REQUIRE_MESSAGE(assembled.has_value(), assembled.error().message);
	const RgGraphAssemblyResult& a = *assembled;
	CHECK(contains(a.applied, "aa.fsr"));
	CHECK(contains(a.applied, "upscale.train"));
	CHECK(a.trainingDecorated);
	CHECK(trainingShapeMismatch(a.desc, true).empty());
	CHECK(trainingCompletenessMismatch(a.desc, true).empty());
	// 计数：16 pass / 25 附件（14 基础图 + 5 时域图 + 3 基础 buffer + 3 时域 buffer）。
	size_t trainingPassCount = 0;
	for (const auto& p : a.desc.passes)
		trainingPassCount += isTrainingPassName(p.name) ? 1u : 0u;
	CHECK(trainingPassCount == 16u);
	// 末尾追加不动既有槽号：dgrad/accum 紧跟在既有训练附件之后（全局槽号由其它特性占位
	// 决定，不写死绝对下标；判据 = 严格大于所有既有训练附件）。
	const auto indexOfAttachment = [&](std::string_view name) -> size_t {
		for (size_t i = 0; i < a.desc.attachments.size(); ++i)
			if (a.desc.attachments[i].name == name)
				return i;
		return a.desc.attachments.size();
	};
	const size_t dgradIndex = indexOfAttachment(kTrainingPrevOutDgradName);
	const size_t accumIndex = indexOfAttachment(kTrainingPrevOutDgradAccumName);
	CHECK(accumIndex == dgradIndex + 1);
	for (std::string_view name : {kTrainingPrevOutName, kTrainingPrevGtName,
		     kTrainingVelocityName, kTrainingTemporalDiffName, kTrainingPrevGtBufferName,
		     kTrainingVelocityBufferName})
		CHECK(indexOfAttachment(name) < dgradIndex);
	for (std::string_view name : kTemporalTrainingPassNames)
		REQUIRE_MESSAGE(findPass(a.desc, name) != nullptr, "缺时域 pass " << name);
	for (std::string_view name : kTemporalTrainingAttachmentNames)
		REQUIRE_MESSAGE(findAttachment(a.desc, name) != nullptr, "缺时域附件 " << name);
	// 图属图像附件规格与共享工厂（temporal=true）逐字段一致。
	const auto wantImages = trainingImageAttachmentDescs(true);
	REQUIRE(wantImages.size() == 19u);
	for (const RgAttachmentDesc& want : wantImages) {
		const RgAttachmentDesc* got = findAttachment(a.desc, want.name);
		REQUIRE_MESSAGE(got != nullptr, "缺训练图像附件 " << want.name);
		CHECK(got->kind == want.kind);
		CHECK(got->format == want.format);
		CHECK(got->extent == want.extent);
		CHECK(got->extentScale == want.extentScale);
		CHECK(got->extentBase == want.extentBase);
		CHECK(got->storageImage == want.storageImage);
		CHECK(got->history == want.history);
	}
	// prev-out 是 history（rgba16_sfloat、无 storage），由帧末 commit blit 写。
	const RgAttachmentDesc* prevOut = findAttachment(a.desc, kTrainingPrevOutName);
	REQUIRE(prevOut != nullptr);
	CHECK(prevOut->history);
	CHECK(prevOut->format == "rgba16_sfloat");
	CHECK_FALSE(prevOut->storageImage);
	// 三枚上传缓冲各自被对应 upload pass 的 storageRead 读（图发 hostWrite→computeRead 屏障）。
	const std::array<std::pair<std::string_view, std::string_view>, 3> uploadPairs{{
		{kTrainingGtUploadPassName, kTrainingGtBufferName},
		{kTrainingPrevGtUploadPassName, kTrainingPrevGtBufferName},
		{kTrainingVelocityUploadPassName, kTrainingVelocityBufferName},
	}};
	for (const auto& [passName, bufferName] : uploadPairs) {
		const RgPassPlan* plan = nullptr;
		for (const auto& p : a.graph.passes)
			if (p.name == std::string{passName}) plan = &p;
		REQUIRE_MESSAGE(plan != nullptr, "缺 pass 计划 " << passName);
		REQUIRE(plan->bufferBarriers.size() == 1u);
		CHECK(plan->bufferBarriers[0].buffer == std::string{bufferName});
	}
	// 时域上传附件规格：prev_gt / velocity 为 storage image；temporal_diff 为图属中间。
	for (std::string_view name : {kTrainingPrevGtName, kTrainingVelocityName,
		     kTrainingTemporalDiffName, kTrainingPrevOutDgradName}) {
		const RgAttachmentDesc* att = findAttachment(a.desc, name);
		REQUIRE(att != nullptr);
		CHECK(att->storageImage);
	}
	CHECK(findAttachment(a.desc, kTrainingVelocityName)->extentBase
		== RgAttachmentExtentBase::render);
	CHECK(findAttachment(a.desc, kTrainingPrevOutDgradName)->format == "rgba32_sfloat");
	CHECK(findAttachment(a.desc, kTrainingPrevOutDgradName)->extentBase
		== RgAttachmentExtentBase::swapchain);
	CHECK(findAttachment(a.desc, kTrainingPrevOutDgradAccumName)->kind
		== RgAttachmentKind::buffer);
	CHECK_FALSE(findAttachment(a.desc, kTrainingPrevOutDgradAccumName)->resident);
	// P3b-BUF 图计划同步白名单与契约常量同源（名字漂 = 对账豁免错配）。
	CHECK(isGraphPlanSyncedBuffer(std::string{kTrainingPrevOutDgradAccumName}));
	CHECK_FALSE(isGraphPlanSyncedBuffer(std::string{kTrainingGtBufferName}));
	// 切片 3a 的 accum 三段外部 buffer 屏障（clear 前跨帧 WAR → adjoint 前 WAW → finalize 前 RAW）。
	const std::array<std::pair<std::string_view, std::string_view>, 3> accumPasses{{
		{kTrainingTemporalPrevOutClearPassName, kTrainingPrevOutDgradAccumName},
		{kTrainingTemporalPrevOutAdjointPassName, kTrainingPrevOutDgradAccumName},
		{kTrainingTemporalPrevOutFinalizePassName, kTrainingPrevOutDgradAccumName},
	}};
	for (const auto& [passName, bufferName] : accumPasses) {
		const RgPassPlan* plan = nullptr;
		for (const auto& p : a.graph.passes)
			if (p.name == std::string{passName}) plan = &p;
		REQUIRE_MESSAGE(plan != nullptr, "缺 pass 计划 " << passName);
		REQUIRE(plan->bufferBarriers.size() == 1u);
		CHECK(plan->bufferBarriers[0].buffer == std::string{bufferName});
	}
	CHECK(a.graph.warnings.empty());
}

TEST_CASE("阶段 3B-2a：交付 aa=fsr 图（trainingActive=false）零训练节点/资源") {
	registerTrainingGraphAttachments(vk::Extent2D{320u, 180u}, vk::Extent2D{320u, 180u});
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
	registerTrainingGraphAttachments(vk::Extent2D{320u, 180u}, vk::Extent2D{320u, 180u});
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
	registerTrainingGraphAttachments(vk::Extent2D{320u, 180u}, vk::Extent2D{320u, 180u});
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
		"        loss:output(rg.name.training_dloss, rg.usage.storageImageWrite,\n"
		"            rg.load.load, rg.store.store)\n"
		"        loss:output(rg.name.training_loss_partial, rg.usage.storageImageWrite,\n"
		"            rg.load.load, rg.store.store)\n"
		"    end\n"
		"    g:insert_before(loss, rg.name.tonemap)",
		"        loss:output(rg.name.training_dloss, rg.usage.storageImageWrite,\n"
		"            rg.load.load, rg.store.store)\n"
		"        loss:output(rg.name.training_loss_partial, rg.usage.storageImageWrite,\n"
		"            rg.load.load, rg.store.store)\n"
		"    end");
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

	// ── 阶段 4 切片 2 反锚 18–23（时域槽/prev-out detach/l2 零挂载）──────────────────
	RgGraphDesc temporalBase;
	{
		const RgGraphAssemblyContext temporalContext = makeContext(runtime, capability, provider);
		const RgGraphState temporalState = builtinIntent(runtime, ShadowConfig{}, false, false,
			false, /*trainingActive=*/true, /*trainingTemporalLoss=*/true);
		auto assembled = assembleGraph(temporalContext, temporalState, false, {});
		REQUIRE(assembled.has_value());
		temporalBase = assembled->desc;
		CHECK(trainingShapeMismatch(temporalBase, true).empty());
		CHECK(trainingCompletenessMismatch(temporalBase, true).empty());
	}
	// 反锚 18（纯值）：给 prev-out 建反向消费边（rcas adjoint 读 prev-out）→ detach 判据红。
	{
		RgGraphDesc mutated = temporalBase;
		findPassMut(mutated, kTrainingRcasAdjointState)
			->inputs.push_back(
				RgPassAttachment{std::string{kTrainingPrevOutName}, RgUsage::sampleRead});
		const std::string m = trainingCompletenessMismatch(mutated, true);
		CHECK_FALSE(m.empty());
		CHECK(m.find(kTrainingPrevOutName) != std::string::npos);
	}
	// 反锚 19（纯值）：给 prev-out 建训练 adjoint 写者 → detach 判据红。
	{
		RgGraphDesc mutated = temporalBase;
		findPassMut(mutated, kTrainingAccumAdjointPassName)
			->outputs.push_back(
				RgPassAttachment{std::string{kTrainingPrevOutName}, RgUsage::storageImageWrite});
		const std::string m = trainingCompletenessMismatch(mutated, true);
		CHECK_FALSE(m.empty());
		CHECK((m.find(kTrainingPrevOutName) != std::string::npos
			|| m.find("写者") != std::string::npos));
	}
	// 反锚 20（纯值）：prev GT 被 loss 之外的 pass 读 → 判据红。
	{
		RgGraphDesc mutated = temporalBase;
		findPassMut(mutated, kTrainingRcasAdjointState)
			->inputs.push_back(
				RgPassAttachment{std::string{kTrainingPrevGtName}, RgUsage::sampleRead});
		const std::string m = trainingCompletenessMismatch(mutated, true);
		CHECK_FALSE(m.empty());
		CHECK(m.find(kTrainingPrevGtName) != std::string::npos);
	}
	// 反锚 21（纯值）：velocity 被 loss 之外的 pass 读 → 判据红。
	{
		RgGraphDesc mutated = temporalBase;
		findPassMut(mutated, kTrainingTemporalDlossPassName)
			->inputs.push_back(
				RgPassAttachment{std::string{kTrainingVelocityName}, RgUsage::sampleRead});
		const std::string m = trainingCompletenessMismatch(mutated, true);
		CHECK_FALSE(m.empty());
		CHECK(m.find(kTrainingVelocityName) != std::string::npos);
	}
	// 反锚 22（纯值）：l2 形态给 loss 画时域新槽读边 → 零挂载判据红。
	{
		RgGraphDesc mutated = baseDesc;
		findPassMut(mutated, kTrainingLossPassName)
			->inputs.push_back(
				RgPassAttachment{std::string{kTrainingPrevOutName}, RgUsage::sampleRead});
		CHECK_FALSE(trainingShapeMismatch(mutated, false).empty());
		CHECK_FALSE(trainingCompletenessMismatch(mutated, false).empty());
		CHECK_FALSE(trainingTemporalAbsentMismatch(mutated).empty());
	}
	// 反锚 23（纯值）：时域形态把 dloss 写回 training_loss（唯一生产者破坏）→ 判据红。
	{
		RgGraphDesc mutated = temporalBase;
		findPassMut(mutated, kTrainingLossPassName)
			->outputs.push_back(
				RgPassAttachment{std::string{kTrainingDlossName}, RgUsage::storageImageWrite});
		const std::string m = trainingCompletenessMismatch(mutated, true);
		CHECK_FALSE(m.empty());
		CHECK(m.find(kTrainingDlossName) != std::string::npos);
	}

	// ── 阶段 4 切片 3a 反锚 24–28（dgrad 仅 K>1 历史 seed：K=1 无消费者 / 不写 dParams）────
	// 反锚 24（纯值）：给 dgrad 接 K=1 反向链消费者（rcas adjoint 读）→ 完备性判据红。
	{
		RgGraphDesc mutated = temporalBase;
		findPassMut(mutated, kTrainingRcasAdjointState)
			->inputs.push_back(
				RgPassAttachment{std::string{kTrainingPrevOutDgradName}, RgUsage::sampleRead});
		const std::string m = trainingCompletenessMismatch(mutated, true);
		CHECK_FALSE(m.empty());
		CHECK(m.find(kTrainingPrevOutDgradName) != std::string::npos);
	}
	// 反锚 25（纯值）：把 dgrad 接进 dParams 归约链（dparams_reduce 读）→ 判据红。
	{
		RgGraphDesc mutated = temporalBase;
		findPassMut(mutated, kTrainingDparamsReducePassName)
			->inputs.push_back(
				RgPassAttachment{std::string{kTrainingPrevOutDgradName}, RgUsage::sampleRead});
		const std::string m = trainingCompletenessMismatch(mutated, true);
		CHECK_FALSE(m.empty());
		CHECK(m.find(kTrainingPrevOutDgradName) != std::string::npos);
	}
	// 反锚 26（纯值）：给 dgrad 加非 finalize 写者 → 判据红（唯一写者破坏）。
	{
		RgGraphDesc mutated = temporalBase;
		findPassMut(mutated, kTrainingTemporalPrevOutClearPassName)
			->outputs.push_back(RgPassAttachment{
				std::string{kTrainingPrevOutDgradName}, RgUsage::storageImageWrite});
		const std::string m = trainingCompletenessMismatch(mutated, true);
		CHECK_FALSE(m.empty());
		CHECK(m.find(kTrainingPrevOutDgradName) != std::string::npos);
	}
	// 反锚 27（纯值）：l2 形态出现切片 3a 新 pass / 新附件 → 零挂载判据红。
	{
		RgGraphDesc mutated = baseDesc;
		mutated.passes.push_back(RgPassDesc{.name = std::string{kTrainingTemporalPrevOutAdjointPassName}});
		CHECK_FALSE(trainingTemporalAbsentMismatch(mutated).empty());
		CHECK_FALSE(trainingShapeMismatch(mutated, false).empty());
		CHECK_FALSE(trainingCompletenessMismatch(mutated, false).empty());
		RgGraphDesc mutatedAtt = baseDesc;
		mutatedAtt.attachments.push_back(
			RgAttachmentDesc{.name = std::string{kTrainingPrevOutDgradName}});
		CHECK_FALSE(trainingTemporalAbsentMismatch(mutatedAtt).empty());
	}
	// 反锚 28（纯值）：删掉 finalize 的 accum 读边 / 改 clear 档位 → 形状判据红。
	{
		RgGraphDesc mutated = temporalBase;
		RgPassDesc* pf = findPassMut(mutated, kTrainingTemporalPrevOutFinalizePassName);
		REQUIRE(pf != nullptr);
		std::erase_if(pf->inputs, [](const RgPassAttachment& in) {
			return in.attachment == kTrainingPrevOutDgradAccumName;
		});
		CHECK_FALSE(trainingShapeMismatch(mutated, true).empty());
		CHECK_FALSE(trainingCompletenessMismatch(mutated, true).empty());
	}
	// 反锚 29（纯值）：跳过图外 buffer 屏障注入直接编译 → 装配账本必须拒（图计划同步白名单
	// 的牙：声明有同步而无 RgBufferBarrierPlan = 拒，不是静默放过）。
	{
		auto compiledNoBarriers = compileRenderGraph(temporalBase);
		REQUIRE_MESSAGE(compiledNoBarriers.has_value(),
			(compiledNoBarriers ? "" : compiledNoBarriers.error().message).c_str());
		const auto ledger = buildBarrierLedger(*compiledNoBarriers, temporalBase, {});
		REQUIRE_FALSE(ledger.has_value());
		CHECK(ledger.error().message.find(kTrainingPrevOutDgradAccumName)
			!= std::string::npos);
	}
}

TEST_CASE("阶段 3 P3 双轨：rcas_recipe 参数走 MathRecipe materializer 与手写臂图哈希逐位一致") {
	registerTrainingGraphAttachments(vk::Extent2D{320u, 180u}, vk::Extent2D{320u, 180u});
	auto provider = loadTrainingProvider();
	RuntimeConfig runtime = legalBaseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.velocityField = true;
	const RgCapability capability = allCapabilities();
	const RgGraphAssemblyContext context = makeContext(runtime, capability, provider);

	// nodeParams schema：新增 rcas_recipe boolean，缺省 false；类型校验接受 boolean。
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgNodeParamSchema* schema = catalog.nodeParamSchema("upscale.train");
	REQUIRE(schema != nullptr);
	bool hasRecipeParam = false;
	for (const RgParamDesc& param : schema->params)
		if (param.name == "rcas_recipe") {
			hasRecipeParam = true;
			CHECK(param.type == RgParamType::boolean);
			CHECK_FALSE(param.defaultBoolean);
			CHECK(param.effect == RgParamEffect::graph);
		}
	CHECK(hasRecipeParam);
	const RgParamValue recipeOn{.name = "rcas_recipe", .boolean = true};
	CHECK_FALSE(validateNodeParam(catalog, "upscale.train", "rcas_recipe", recipeOn).refused());

	const RgGraphState defaultState = builtinIntent(runtime, ShadowConfig{}, false, false,
		false, /*trainingActive=*/true);
	// 默认（rcas_recipe 未写）= 手写参考臂。
	{
		auto assembled = assembleGraph(context, defaultState, false, {});
		REQUIRE_MESSAGE(assembled.has_value(), assembled.error().message);
		CHECK(assembled->desc.passes.size() > 0u);
	}
	RgGraphState recipeState = defaultState;
	bool foundFeature = false;
	for (RgFeatureState& feature : recipeState.orthogonal) {
		if (feature.id == "upscale.train") {
			foundFeature = true;
			feature.params.push_back(recipeOn);
		}
	}
	REQUIRE(foundFeature);

	auto assembledHand = assembleGraph(context, defaultState, false, {});
	REQUIRE_MESSAGE(assembledHand.has_value(), assembledHand.error().message);
	auto assembledRecipe = assembleGraph(context, recipeState, false, {});
	REQUIRE_MESSAGE(assembledRecipe.has_value(), assembledRecipe.error().message);
	CHECK(contains(assembledRecipe->applied, "aa.fsr"));
	CHECK(contains(assembledRecipe->applied, "upscale.train"));
	CHECK(assembledRecipe->trainingDecorated);
	CHECK(trainingShapeMismatch(assembledRecipe->desc, false).empty());
	CHECK(trainingCompletenessMismatch(assembledRecipe->desc, false).empty());

	// 结构/附件/边/图哈希硬一致（两臂逐位相同）。
	const RgGraphDesc& hand = assembledHand->desc;
	const RgGraphDesc& recipe = assembledRecipe->desc;
	const std::string handActiveHash = rgActiveGraphHash(hand);
	const std::string recipeActiveHash = rgActiveGraphHash(recipe);
	const std::string handAttachHash = rgAttachmentTableHash(hand);
	const std::string recipeAttachHash = rgAttachmentTableHash(recipe);
	MESSAGE("P3 dual-arm: activeGraphHash hand=" << handActiveHash
		<< " recipe=" << recipeActiveHash << " / attachmentTableHash hand="
		<< handAttachHash << " recipe=" << recipeAttachHash);
	CHECK(handActiveHash == recipeActiveHash);
	CHECK(handAttachHash == recipeAttachHash);
	REQUIRE(hand.passes.size() == recipe.passes.size());
	REQUIRE(hand.attachments.size() == recipe.attachments.size());
	for (size_t i = 0; i < hand.passes.size(); ++i) {
		CHECK(hand.passes[i].name == recipe.passes[i].name);
		CHECK(hand.passes[i].state == recipe.passes[i].state);
	}
	for (size_t i = 0; i < hand.attachments.size(); ++i) {
		CHECK(hand.attachments[i].name == recipe.attachments[i].name);
		CHECK(hand.attachments[i].format == recipe.attachments[i].format);
		CHECK(hand.attachments[i].kind == recipe.attachments[i].kind);
	}
	const RgPassDesc* handRcas = findPass(hand, kTrainingRcasAdjointPassName);
	const RgPassDesc* recipeRcas = findPass(recipe, kTrainingRcasAdjointPassName);
	REQUIRE(handRcas != nullptr);
	REQUIRE(recipeRcas != nullptr);
	CHECK(recipeRcas->name == handRcas->name);
	CHECK(recipeRcas->state == handRcas->state);
	CHECK(recipeRcas->kind == handRcas->kind);
	CHECK(recipeRcas->compute.workgroup == handRcas->compute.workgroup);
	CHECK(recipeRcas->compute.dispatch == handRcas->compute.dispatch);
	CHECK(recipeRcas->compute.sizeFrom == handRcas->compute.sizeFrom);
	REQUIRE(recipeRcas->inputs.size() == handRcas->inputs.size());
	REQUIRE(recipeRcas->outputs.size() == handRcas->outputs.size());
	for (size_t i = 0; i < handRcas->inputs.size(); ++i) {
		CHECK(recipeRcas->inputs[i].attachment == handRcas->inputs[i].attachment);
		CHECK(recipeRcas->inputs[i].usage == handRcas->inputs[i].usage);
		CHECK(recipeRcas->inputs[i].loadOp == handRcas->inputs[i].loadOp);
		CHECK(recipeRcas->inputs[i].storeOp == handRcas->inputs[i].storeOp);
	}
	for (size_t i = 0; i < handRcas->outputs.size(); ++i) {
		CHECK(recipeRcas->outputs[i].attachment == handRcas->outputs[i].attachment);
		CHECK(recipeRcas->outputs[i].usage == handRcas->outputs[i].usage);
		CHECK(recipeRcas->outputs[i].loadOp == handRcas->outputs[i].loadOp);
		CHECK(recipeRcas->outputs[i].storeOp == handRcas->outputs[i].storeOp);
	}
	// 边顺序硬一致（双相位双边 + 参数缓冲读 + 两输出写）。
	REQUIRE(recipeRcas->inputs.size() == 4u);
	CHECK(recipeRcas->inputs[0].attachment == kTrainingDlossName);
	CHECK(recipeRcas->inputs[1].attachment == kUpscaleInternalUpscaled1Name);
	CHECK(recipeRcas->inputs[2].attachment == kUpscaleInternalUpscaled2Name);
	CHECK(recipeRcas->inputs[3].attachment == kUpscaleParamBufferName);
	REQUIRE(recipeRcas->outputs.size() == 2u);
	CHECK(recipeRcas->outputs[0].attachment == kTrainingRcasDinputName);
	CHECK(recipeRcas->outputs[1].attachment == kTrainingDparamsPartialName);

	// 默认交付图（trainingActive=false）零训练节点（与既有用例同口径复核）。
	const RgGraphState deliveryState = builtinIntent(runtime, ShadowConfig{});
	auto delivered = assembleGraph(context, deliveryState, false, {});
	REQUIRE_MESSAGE(delivered.has_value(), delivered.error().message);
	for (const RgPassDesc& pass : delivered->desc.passes)
		CHECK(pass.name.find("training") == std::string::npos);
	for (const RgAttachmentDesc& att : delivered->desc.attachments)
		CHECK(att.name.find("training") == std::string::npos);
}

}  // namespace Knodax
