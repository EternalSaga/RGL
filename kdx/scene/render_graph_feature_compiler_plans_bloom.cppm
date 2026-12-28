module render_graph_feature_compiler:plans_bloom;

import render_graph_feature_compiler;  // RgFeaturePlan / planBloom 声明
import :helpers;                       // featureRefusal / hasAttachment / sampledColorInput
import kdxstd;
import render_graph;                   // RgPassDesc / RgAttachmentDesc / RgUsage / RgComputeDesc
import render_graph_features;          // RgRefusalCode
import pass_vocabulary;                // kTonemapState / 四条 kBloom*State

// HDR bloom 后处理链的 plan 分区（P2-H3/G1）。
//
// ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
//
// 与 water 单一 pass 不同，bloom 是**一条四段链**：prefilter → blur_h → blur_v → apply，
// 四张附件、四组读写边、一次 tonemap redirect 必须在同一个计划里**保持次序**（插错一段 =
// 后续段读到未来才写的图，编译期不报、画面只是辉光错位）。这条链的中间附件与 pass 一一对应、
// 互相引用，放在通用 `:plans` 里会让"哪一段读哪一张"的正确性混进别的特性的 diff；
// 独立分区让 G1 的后续（半径/降采样档/多 mip）只改这一处。
//
// ## 链序不在本函数判
//
// 目录 `bloom.after = {aa.taa, aa.fsr, ssr, ao_apply, water}` + `checkAdoptionOrder` 保证
// bloom 落在 TAA/FSR/SSR/ao_apply/water 之后、tonemap 之前；本函数只按当前工作图解析
// tonemap 的**当前色输入**（链头产物）并把它 redirect 到 `bloom_out`。
//
// ## 形状
//
//  · 幂等：图里已有 `bloom_out` = 空 ops；
//  · 锚点：必须有 tonemap pass（`missingAnchor`）且它有 sampleRead 的色输入（`missingRole`）；
//  · 附件：`bloom_prefiltered` / `bloom_blur_h` / `bloom_blur_v` 1/4 分辨率 + 全分辨率
//    `bloom_out`，全部 rgba16_sfloat、storageImage=true（合同常量 → render_graph_contracts）；
//  · pass：四条 compute（workgroup 8×8×1、dispatch = imageExtent、sizeFrom = 自己的输出），
//    逐段插在 tonemap 之前；
//  · 末条：redirect tonemap 的旧色输入 → `bloom_out`（sampleRead）。

namespace Knodax {

namespace {

/** tonemap pass（锚点；不在 = nullptr）。 */
const RgPassDesc* findTonemap(const RgGraphDesc& desc) {
	for (const auto& pass : desc.passes)
		if (pass.name == kTonemapState)
			return &pass;
	return nullptr;
}

/** 一条 sampleRead 输入边。 */
RgPassAttachment sampleRead(std::string_view attachment) {
	return RgPassAttachment{.attachment = std::string{attachment},
		.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store};
}

/** 一段 bloom compute pass（插在 tonemap 之前；state = pass 名 = 注册表条目名）。 */
RgEditOp bloomPassOp(std::string_view state, std::string_view output,
	std::initializer_list<RgPassAttachment> inputs) {
	return RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{state},
			.kind = RgPassKind::compute,
			.state = std::string{state},
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
				.dispatch = RgComputeDispatch::imageExtent,
				.sizeFrom = std::string{output}},
			.outputs = {RgPassAttachment{.attachment = std::string{output},
				.usage = RgUsage::storageImageWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
			.inputs = inputs},
		.anchor = std::string{kTonemapState}};
}

}  // namespace

/** HDR bloom 后处理链（声明/契约见主接口）。 */
RgFeaturePlan planBloom(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// 幂等：已经落过 bloom_out = 空 ops（重编译 / 编辑器 trial 可能在同一张图上再跑）。
	if (hasAttachment(desc, kBloomOutName))
		return plan;
	const RgPassDesc* tonemap = findTonemap(desc);
	if (tonemap == nullptr) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "bloom",
			std::string{kTonemapState},
			"图里没有 tonemap pass（bloom 要插在它之前、并 redirect 它的色输入）；"
			"确认内建图含 tonemap，或把 bloom.enabled 关掉");
		return plan;
	}
	const auto colorInput = sampledColorInput(desc, tonemap->name);
	if (!colorInput) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "bloom",
			"tonemap color input",
			"tonemap 没有 sampleRead 的色输入（bloom 不知道该从哪张成片取辉光）；"
			"给 tonemap pass 声明一条色附件输入，或把 bloom.enabled 关掉");
		return plan;
	}
	const auto appendAttachment = [&plan](std::string_view name, float extentScale) {
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
			.attachment = RgAttachmentDesc{.name = std::string{name},
				.kind = RgAttachmentKind::offscreen, .format = std::string{kBloomFormat},
				.extentScale = extentScale, .storageImage = true}});
	};
	appendAttachment(kBloomPrefilteredName, kBloomScale);
	appendAttachment(kBloomBlurHName, kBloomScale);
	appendAttachment(kBloomBlurVName, kBloomScale);
	appendAttachment(kBloomOutName, 0.0f);  // 全分辨率 = 跟随（extentScale 0）
	// 四段按序插在 tonemap 之前：每次 insertPassBefore 都落在 tonemap 前面、上一段之后。
	plan.ops.push_back(bloomPassOp(kBloomPrefilterState, kBloomPrefilteredName,
		{sampleRead(*colorInput)}));
	plan.ops.push_back(bloomPassOp(kBloomBlurHState, kBloomBlurHName,
		{sampleRead(kBloomPrefilteredName)}));
	plan.ops.push_back(bloomPassOp(kBloomBlurVState, kBloomBlurVName,
		{sampleRead(kBloomBlurHName)}));
	plan.ops.push_back(bloomPassOp(kBloomApplyState, kBloomOutName,
		{sampleRead(*colorInput), sampleRead(kBloomBlurVName)}));
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::redirectInput,
		.targetPass = tonemap->name, .fromAttachment = *colorInput,
		.toAttachment = std::string{kBloomOutName}, .usage = RgUsage::sampleRead});
	return plan;
}

}  // namespace Knodax
