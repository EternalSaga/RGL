module;
module render_graph_feature_compiler:plans;
import kdxfmt;

import render_graph_feature_compiler;
import :helpers;
import :plans_rtgi;     // S3a：RTGI 桥（planRtgiTrace）按职责另住一个分区
import :plans_picking;  // S1b：诊断 picking（与链上简单特性失效形态不同轴，§7 T8 起同批由 compileFeatures 落图）
import :plans_highlight;  // T9a/T9b：诊断 highlight（带申报原值的 storeOp 补丁；§7 T9b 起由 compileFeatures 落图）
import :plans_meshlet;  // S4b-3b：图首 buffer-only compute pass（与图形 pass 的布局链职责不同轴）
import :plans_water;    // 水面 v0：后处理链尾、tonemap 前插 screen-space compute pass
import :plans_bloom;    // HDR bloom：tonemap 前插四段 compute 链（prefilter → blur → apply）
import :plans_transmission;  // 标准透射：透明段前插背景色副本 + 透明段采样它
import :plans_material_debug;  // A3d-1 材质标定 debug 视图：light 前插独立受门 compute pass
// `:plans_ssgi` 的定义经主接口声明（`planSsgi` 已在 `render_graph_feature_compiler.cppm` export），
// 本分区不额外 `import :plans_ssgi`：新加一条 import 会把本文件的 import 闭包从 57 推到 58 撞预算
// （按需 import 分片 / 拆接口是处置，不是扩基线）。定义与编译单元登记在 kdx/CMakeLists.txt。
import :plans_izb;     // next 批收口第 2 刀：IZB 的 create（compute）+ mask（graphics）落图
import :plans_point_shadows;  // next 批收口第 3 刀：点光阴影四档（evssm/hybrid 含 face+矩链节点）
import kdxstd;
import render_graph;
import render_graph_features;
import pass_vocabulary;  // kContactShadowState / kEvssmMomentsState

// S1 简单特性的 plan 函数：只读当前工作图，返回 `RgEditOp` 列表。不碰任何设备/全局单例。
// S1b 起含 diagnostics.picking：它曾长期是**唯一**留在装配层原位 adopt 的特性（highlight 的
// `priorDepthWriter` 配方依赖 picking 成为当时的 depth 写者，见 §4.18）；§7 T8 起它和链上特性
// 同批由 `compileFeatures` 落图，插入位置改由本表这条 plan 的**锚点**决定。

namespace Knodax {

namespace {

/** velocity：一个附件 + 一条全屏 pass（必要时把前驱 depth 的 storeOp 补成 store）。 */
RgFeaturePlan planVelocity(const RgGraphDesc& desc, const RgPlanInput& input) {
	RgFeaturePlan plan;
	// S3c：次序由目录 after/before + checkAdoptionOrder 守，这里不再硬编码 taa/ao_apply 早退。
	const auto consumerIdx = swapchainColorConsumerIndex(desc);
	if (!consumerIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "velocity", "sceneColor",
			"图里没有「写 swapchain 且 sampleRead 色附件」的 pass（速度场无处落点）");
		return plan;
	}
	size_t insertIdx = *consumerIdx;
	if (const auto packIdx = findPassIndexByState(desc, kRtgiDenoisePackPassName))
		insertIdx = *packIdx;
	// SSGI 的 ssgi_temporal 读 velocity 而插在 deferred light 紧后，因此 gi.ssgi 生效时
	// velocity 必须落在 light 之前（与 denoise_pack 同理：消费者在 light 紧后，速度场不能
	// 留在成片消费者之前那个「未来才写」的位置）。
	const bool ssgiActive = std::ranges::any_of(input.activeFeatures,
		[](const std::string& id) { return id == "gi.ssgi"; });
	if (ssgiActive) {
		if (const auto lightIdx = findPassIndexByState(desc, kDeferredLightState))
			insertIdx = *lightIdx;
	}
	std::string depthName{std::string{kDepthName}};
	if (const auto prior = priorDepthWriter(desc, insertIdx)) {
		depthName = prior->second.attachment;
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
			.targetPass = desc.passes[prior->first].name,
			.targetAttachment = prior->second.attachment, .usage = RgUsage::depthWrite,
			.storeOp = RgStoreOp::store});
	}
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kVelocityName},
			.kind = RgAttachmentKind::offscreen, .format = std::string{kVelocityFormat}}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{kVelocityPassName},
			.kind = RgPassKind::drawLight, .state = "velocity",
			.outputs = {RgPassAttachment{.attachment = std::string{kVelocityName},
				.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
			.inputs = {RgPassAttachment{.attachment = depthName,
				.usage = RgUsage::sampleRead}}},
		.anchor = desc.passes[insertIdx].name});
	return plan;
}

/** velocity_skinned：velocity 之后一条 load+store 的蒙皮 prepass。 */
RgFeaturePlan planVelocitySkinned(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// S3c：次序由目录的 requiresFeatures/after + checkAdoptionOrder 守（同 velocity）。
	const auto velocityIdx = findPassIndexByState(desc, kVelocityPassName);
	if (!velocityIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::missingFeature, "velocity_skinned",
			"velocity", "velocity pass 不在图里（prepass 写的就是它）");
		return plan;
	}
	std::string depthName{std::string{kDepthName}};
	if (const auto prior = priorDepthWriter(desc, *velocityIdx))
		depthName = prior->second.attachment;
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassAfter,
		.pass = RgPassDesc{.name = std::string{kVelocitySkinnedPassName},
			.kind = RgPassKind::drawMesh,
			.state = std::string{kVelocitySkinnedPassName}, .drawSource = "opaque",
			.outputs = {
				RgPassAttachment{.attachment = std::string{kVelocityName},
					.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = depthName, .usage = RgUsage::depthWrite,
					.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store}}},
		.anchor = desc.passes[*velocityIdx].name});
	if (const auto consumerIdx = swapchainColorConsumerIndex(desc))
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
			.targetPass = desc.passes[*consumerIdx].name,
			.input = RgPassAttachment{.attachment = depthName,
				.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
				.storeOp = RgStoreOp::store}});
	return plan;
}


/** contact_shadow 的共用尾巴：附件 + pass + light 输入。 */
void appendContactShadowOps(RgFeaturePlan& plan, size_t lightIdx, const RgGraphDesc& desc,
	std::optional<std::pair<size_t, RgPassAttachment>> prior) {
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kContactShadowName},
			.kind = RgAttachmentKind::offscreen,
			.format = std::string{kContactShadowFormat}}});
	RgPassDesc pass{.name = std::string{kContactShadowPassName},
		.kind = RgPassKind::drawLight, .state = std::string{kContactShadowState},
		.outputs = {RgPassAttachment{.attachment = std::string{kContactShadowName},
			.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
			.storeOp = RgStoreOp::store,
			.clear = RgClearValue{{1.0f, 1.0f, 1.0f, 1.0f}, 1.0f}}},
		.inputs = {
			RgPassAttachment{.attachment = std::string{kGBufferPositionName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kGBufferNormalName},
				.usage = RgUsage::sampleRead}}};
	if (prior)
		pass.inputs.push_back(RgPassAttachment{.attachment = prior->second.attachment,
			.usage = RgUsage::sampleRead});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = std::move(pass), .anchor = desc.passes[lightIdx].name});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
		.targetPass = desc.passes[lightIdx].name,
		.input = RgPassAttachment{.attachment = std::string{kContactShadowName},
			.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
			.storeOp = RgStoreOp::store}});
}

/** contact_shadow = ss：读 depth；反查前驱 depth 并补 store。🔴 **反查不到 = 结构化拒绝**（见函数体）。 */
RgFeaturePlan planContactShadowSs(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	if (hasPass(desc, kContactShadowPassName))
		return plan;  // 幂等：已接好 = 成功，无 op
	const auto lightIdx = deferredLightAnchor(desc, plan, "contact_shadow.ss");
	if (!lightIdx)
		return plan;
	const auto prior = priorDepthWriter(desc, *lightIdx);
	if (!prior) {
		// 🔴 skill `kdx-render-feature` §0.4 不变量 5：不支持 = 结构化拒绝，**没有**「少发那条 depth 输入 + 少发那条
		// store 补丁、其余照插」这一档。ss 档那条 SPV 采 depthTex，图上少了这条 sampleRead 就没有
		// ColorAttachmentOptimal → ShaderReadOnly 的布局转换，而 compile 看不见这件事：它只校验
		// 「声明了的引用」，SPV 声明了而图没声明 = 它眼里这张图完全合法 ⟹ 不拒就是把「这张图接不了
		// ss 档」伪装成「接好了」，症状推迟到真机 VVL。
		// ⚠ 已退场的 `decorateContactShadowPass` 在这里是引用规范名 `depth` 照插、判定交回 compile
		//（债-129 S3-A 那条换契约）。那条契约的射程是 taa / velocity / ssr / ao_apply：那四枚**借到
		// 名字才有意义**，而 ss 档连名字都借不到时，照插出来的图没有任何一处的判据会替我们出声。
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "contact_shadow.ss",
			std::string{kDepthName},
			"ss 档要读 depth，但插入点（deferred light）之前没有任何 pass 写 depth（按角色反查失败）");
		return plan;
	}
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
		.targetPass = desc.passes[prior->first].name,
		.targetAttachment = prior->second.attachment, .usage = RgUsage::depthWrite,
		.storeOp = RgStoreOp::store});
	appendContactShadowOps(plan, *lightIdx, desc, prior);
	return plan;
}

/** contact_shadow = rt：不读 depth，纯增量。 */
RgFeaturePlan planContactShadowRt(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	if (hasPass(desc, kContactShadowPassName))
		return plan;  // 幂等
	const auto lightIdx = deferredLightAnchor(desc, plan, "contact_shadow.rt");
	if (!lightIdx)
		return plan;
	appendContactShadowOps(plan, *lightIdx, desc, std::nullopt);
	return plan;
}

/** SSR：trace + apply 两条 pass + 两张附件 + 改 tonemap 的色输入。
 *  🔴 次序（P1-D1）：trace 插在**透明段之前**（没有透明段时仍在消费者之前），apply 留在消费者
 *  之前。理由 = 反射源与 IBL 相减只能看不透明场景：透明段把玻璃/灯罩混合进 scene_hdr，而
 *  G-buffer/深度只有不透明面 ⟹ trace 若排在透明之后，反射源会含进玻璃内容、相减也对不上
 *  被混合过的像素。apply 必须留在透明之后（它把反射和加到最终成片，不能丢透明结果）。 */
RgFeaturePlan planSsr(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// S3c：次序由目录 after/before + checkAdoptionOrder 守，这里不再硬编码 taa/ao_apply 早退。
	const auto consumerIdx = swapchainColorConsumerIndex(desc);
	if (!consumerIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "ssr", "sceneColor",
			"图里没有「写 swapchain 且 sampleRead 色附件」的 pass（SSR 无处落点）");
		return plan;
	}
	if (!rgGBufferContractHeld(desc)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "ssr", "gbuffer",
			"G-buffer 契约表不齐（这张图不是 deferred 图）");
		return plan;
	}
	const std::string colorAtt = sampledColorName(desc, desc.passes[*consumerIdx]).value();
	// trace 的落点：透明段之前（见函数头）。透明段按 drawSource 认（与 planPointShadowRt 同法），
	// 不看 state 名——自定义图可以给这条 pass 起别的名字。
	size_t traceInsertIdx = *consumerIdx;
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].drawSource == "transparent") {
			traceInsertIdx = i;
			break;
		}
	// 反射源 = 不透明成片。scene_hdr 是 light pass 的输出契约名；自定义图里没有它时退回
	// 消费者的色输入（与旧行为一致，至少不是死输入）。
	const std::string traceColorAtt
		= std::ranges::any_of(desc.attachments,
			[](const RgAttachmentDesc& a) { return a.name == kSceneHdrName; })
		? std::string{kSceneHdrName} : colorAtt;
	std::string depthName{std::string{kDepthName}};
	if (const auto prior = priorDepthWriter(desc, traceInsertIdx)) {
		depthName = prior->second.attachment;
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
			.targetPass = desc.passes[prior->first].name,
			.targetAttachment = prior->second.attachment, .usage = RgUsage::depthWrite,
			.storeOp = RgStoreOp::store});
	}
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kSsrTraceName},
			.kind = RgAttachmentKind::offscreen, .format = std::string{kSsrTraceFormat},
			.extentScale = kSsrTraceScale}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kSsrAppliedName},
			.kind = RgAttachmentKind::offscreen,
			.format = std::string{kSsrAppliedFormat}}});

	RgPassDesc trace{.name = std::string{kSsrTracePassName},
		.kind = RgPassKind::drawLight, .state = std::string{kSsrTracePassName},
		.outputs = {RgPassAttachment{.attachment = std::string{kSsrTraceName},
			.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
			.storeOp = RgStoreOp::store,
			.clear = RgClearValue{{0.0f, 0.0f, 0.0f, 0.0f}, 1.0f}}},
		.inputs = {RgPassAttachment{.attachment = traceColorAtt,
			.usage = RgUsage::sampleRead}}};
	for (const auto& gb : kGBufferAttachments)
		if (gb.name != kGBufferEmissiveName)
			trace.inputs.push_back(RgPassAttachment{.attachment = std::string{gb.name},
				.usage = RgUsage::sampleRead});
	trace.inputs.push_back(RgPassAttachment{.attachment = depthName,
		.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
		.storeOp = RgStoreOp::store});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = std::move(trace), .anchor = desc.passes[traceInsertIdx].name});

	RgPassDesc apply{.name = std::string{kSsrPassName},
		.kind = RgPassKind::drawLight, .state = std::string{kSsrPassName},
		.outputs = {RgPassAttachment{.attachment = std::string{kSsrAppliedName},
			.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
			.storeOp = RgStoreOp::store}},
		.inputs = {
			RgPassAttachment{.attachment = colorAtt, .usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kSsrTraceName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kGBufferMetalRoughName},
				.usage = RgUsage::sampleRead},
			// 材质启发式火点钳制（F6）：GGX 过渡域 × 金属 × facing 需要法线朝向 n·v。
			RgPassAttachment{.attachment = std::string{kGBufferNormalName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kGBufferPositionName},
				.usage = RgUsage::sampleRead}}};
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = std::move(apply), .anchor = desc.passes[*consumerIdx].name});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::redirectInput,
		.targetPass = desc.passes[*consumerIdx].name, .fromAttachment = colorAtt,
		.toAttachment = std::string{kSsrAppliedName}, .usage = RgUsage::sampleRead});
	return plan;
}

/** TAA：两附件 + 一条历史 pass + 帧末 commit + 改 tonemap 的色输入。 */
RgFeaturePlan planTaa(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	const auto consumerIdx = swapchainColorConsumerIndex(desc);
	if (!consumerIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "aa.taa", "sceneColor",
			"图里没有「写 swapchain 且 sampleRead 色附件」的 pass（TAA 无处落点）");
		return plan;
	}
	const std::string colorAtt = sampledColorName(desc, desc.passes[*consumerIdx]).value();
	std::string depthName{std::string{kDepthName}};
	if (const auto prior = priorDepthWriter(desc, *consumerIdx)) {
		depthName = prior->second.attachment;
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
			.targetPass = desc.passes[prior->first].name,
			.targetAttachment = prior->second.attachment, .usage = RgUsage::depthWrite,
			.storeOp = RgStoreOp::store});
	}
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kTaaOutName},
			.kind = RgAttachmentKind::offscreen, .format = std::string{kTaaFormat}}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kTaaHistName},
			.kind = RgAttachmentKind::offscreen, .format = std::string{kTaaFormat},
			.history = true}});
	RgPassDesc pass{.name = std::string{kTaaPassName},
		.kind = RgPassKind::drawLight, .state = "taa",
		.outputs = {RgPassAttachment{.attachment = std::string{kTaaOutName},
			.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
			.storeOp = RgStoreOp::store}},
		.inputs = {
			RgPassAttachment{.attachment = colorAtt, .usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead}}};
	if (hasAttachment(desc, kAoName))
		pass.inputs.push_back(RgPassAttachment{.attachment = std::string{kAoName},
			.usage = RgUsage::sampleRead});
	pass.inputs.push_back(RgPassAttachment{.attachment = std::string{kTaaHistName},
		.usage = RgUsage::sampleRead});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = std::move(pass), .anchor = desc.passes[*consumerIdx].name});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::redirectInput,
		.targetPass = desc.passes[*consumerIdx].name, .fromAttachment = colorAtt,
		.toAttachment = std::string{kTaaOutName}, .usage = RgUsage::sampleRead});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendPass,
		.pass = RgPassDesc{.name = std::string{kTaaCommitPassName},
			.kind = RgPassKind::blit,
			.outputs = {RgPassAttachment{.attachment = std::string{kTaaHistName},
				.usage = RgUsage::transferWrite}},
			.inputs = {RgPassAttachment{.attachment = std::string{kTaaOutName},
				.usage = RgUsage::transferRead}}}});
	return plan;
}

/** AO 施加专用 pass（FSR 档）：一附件 + 一 pass + 改 tonemap 的色输入。 */
RgFeaturePlan planAoApply(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	if (hasPass(desc, kTaaPassName)) {
		plan.refusal = featureRefusal(RgRefusalCode::orderConflict, "ao_apply", "aa.taa",
			"AO 施加点只能有一个（TAA 已在图里）");
		return plan;
	}
	const auto consumerIdx = swapchainColorConsumerIndex(desc);
	if (!consumerIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "ao_apply", "sceneColor",
			"图里没有「写 swapchain 且 sampleRead 色附件」的 pass（AO 施加点无处落点）");
		return plan;
	}
	const std::string colorAtt = sampledColorName(desc, desc.passes[*consumerIdx]).value();
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kAoAppliedName},
			.kind = RgAttachmentKind::offscreen,
			.format = std::string{kAoAppliedFormat}}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{kAoApplyPassName},
			.kind = RgPassKind::drawLight, .state = std::string{kAoApplyPassName},
			.outputs = {RgPassAttachment{.attachment = std::string{kAoAppliedName},
				.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
			.inputs = {
				RgPassAttachment{.attachment = colorAtt, .usage = RgUsage::sampleRead,
					.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kAoName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store}}},
		.anchor = desc.passes[*consumerIdx].name});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::redirectInput,
		.targetPass = desc.passes[*consumerIdx].name, .fromAttachment = colorAtt,
		.toAttachment = std::string{kAoAppliedName}, .usage = RgUsage::sampleRead});
	return plan;
}

/** RTAO：把既有 ao pass 的身份换成 rtao，并追加 gbuffer_normal 读边。 */
RgFeaturePlan planRtao(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	if (findPassIndexByState(desc, kRtaoState))
		return plan;  // 幂等：已经接过
	const auto aoIdx = findPassIndexByState(desc, kAoState);
	if (!aoIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "ao.rtao",
			std::string{kAoState}, "图里没有 state=ao 的 pass（RTAO 改的就是它）");
		return plan;
	}
	if (!hasAttachment(desc, kGBufferNormalName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "ao.rtao",
			std::string{kGBufferNormalName}, "图里没有 gbuffer_normal（RTAO 的法向来源）");
		return plan;
	}
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::replacePassIdentity,
		.targetPass = desc.passes[*aoIdx].name, .newName = std::string{kRtaoState},
		.newState = std::string{kRtaoState}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
		.targetPass = std::string{kRtaoState},
		.input = RgPassAttachment{.attachment = std::string{kGBufferNormalName},
			.usage = RgUsage::sampleRead}});
	return plan;
}

/**
 * 产出 compute pass 的 plan 查表（GI trace / DI / 逐簇剔除 / 透射 / bloom / EVSSM 矩链）。
 * 与图形族的区别 = 它们的 plan 都产出 compute pass（attach/buffer/后处理链），
 * 分开是为了让两支的 if 链各自短到能一眼核对（认知复杂度护栏）。
 * EVSSM 矩链按「产出什么」归在这里（不是按 id 前缀）：它是 shadow 族里唯一产 compute pass 的 plan。
 * 水面 v0 的 plan 由 **LuaPlanProvider** 接管（W2b，2026-12-10）；C++ `planWater`
 * 保留为测试 oracle，不在生产静态表里（一个特性只能有一个 plan owner）。
 */
RgFeaturePlanFn computeChainPlanFunction(std::string_view featureId) {
	if (featureId == "gi.realtime")
		return planRtgiTrace;
	if (featureId == "di.restir")
		return planRtgiDi;  // S3b：显式 ops；蕴含由 computeFeatureActivation 判
	if (featureId == "meshlet_cull")
		return planMeshletCull;  // S4b-3b：图首 bodyOwned compute pass
	if (featureId == "material.transmission")
		return planMaterialTransmission;  // P2b：背景色副本 + 透明段采样
	if (featureId == "bloom")
		return planBloom;  // G1：HDR bloom 四段链（tonemap 前、后处理链尾之后）
	if (featureId == "shadow.evssm")
		return planShadowEvssm;  // 矩链 compute pass + 图属多 mip offscreen 附件
	if (featureId == "shadow.izb")
		return planShadowIzb;  // 下一批收口第 2 刀：create compute + mask graphics
	if (featureId == "hi_z")
		return planHiZ;  // 批 1C：主深度 → 多 mip (min,max) 金字塔 compute pass
	// `aa.fsr` 前向 plan 生产 owner = Lua（阶段 3A：`kdx/data/plans/upscale_own_plan.lua`，
	// 由 `main:graph` 的 LuaPlanProvider 装载）。C++ `planUpscaleOwn` 只留测试 oracle，
	// 不在生产静态表里（一个特性只能有一个 plan owner）。
	if (featureId == "gi.ssgi")
		return planSsgi;  // docs/ssgi_gtao_plan.md 阶段 3：GI 单生产者槽的屏幕空间 SSGI
	if (featureId == "di.raster")
		return planDiRaster;  // docs/raster_di_plan.md 阶段 1 批 1B-1：Tiled 光源剔除接线
	return nullptr;
}

/**
 * 阶段 3B-2a：`upscale.train` 只有 Lua plan owner（`upscale_train_plan.lua`）；静态表里
 * 不留 C++ 前向/训练 plan 副本，但保留这条**结构化拒绝**兜底——特性生效而 provider 没装载时
 * 必须响亮拒绝（`legacyNotPlanned`），不能静默跳过变成「看起来开了训练其实没落图」。
 */
RgFeaturePlan planUpscaleTrainProviderRequired(const RgGraphDesc&, const RgPlanInput&) {
	RgFeaturePlan plan;
	plan.refusal = featureRefusal(RgRefusalCode::legacyNotPlanned, "upscale.train", "plan",
		"训练图特性 'upscale.train' 的 plan owner 是 Lua 脚本 upscale_train_plan.lua；"
		"当前没有挂载其 LuaPlanProvider（训练子系统未声明/未装载，或 provider 装载失败）");
	return plan;
}

/** 诊断特性的 plan 查表（picking / highlight / material_debug；拆出守认知复杂度阈值）。 */
RgFeaturePlanFn diagnosticFeaturePlanFunction(std::string_view featureId) {
	if (featureId == "diagnostics.picking")
		return planDiagnosticsPicking;  // S1b：显式 ops（§7 T8 起与链上特性同批由 compileFeatures 落图）
	if (featureId == "diagnostics.highlight")
		return planDiagnosticsHighlight;  // T9b：同门，次序由目录 after/before 承担
	if (featureId == "diagnostics.material_debug")
		return planMaterialDebug;  // A3d-1：材质标定 debug 视图（light 前独立 compute pass）
	if (featureId == "upscale.train")
		return planUpscaleTrainProviderRequired;  // 阶段 3B-2a：Lua provider 未装载 = 结构化拒绝
	return nullptr;
}

/** 静态 C++ plan 表（外部 provider 没接管时的回落）。 */
RgFeaturePlanFn staticFeaturePlanFunction(std::string_view featureId) {
	if (featureId == "velocity")
		return planVelocity;
	if (featureId == "velocity_skinned")
		return planVelocitySkinned;
	if (featureId == "ssr")
		return planSsr;
	if (featureId == "aa.taa")
		return planTaa;
	if (featureId == "ao_apply")
		return planAoApply;
	if (featureId == "ao.rtao")
		return planRtao;
	if (featureId == "ao.gtao")
		return planGtao;  // 批 2A：AO 单生产者槽的屏幕空间 GTAO（与 ao.rtao 互斥单选）
	if (featureId == "contact_shadow.ss")
		return planContactShadowSs;
	if (featureId == "contact_shadow.rt")
		return planContactShadowRt;
	if (featureId == "point_shadows.rt")
		return planPointShadowRt;
	// I2 Phase 1c：新三档与 rt 共用同一条 point_shadow 图形态，只有拒绝文案里的 feature id 不同。
	if (featureId == "point_shadows.rt_ssp")
		return planPointShadowRtSsp;
	if (featureId == "point_shadows.evssm")
		return planPointShadowEvssm;
	if (featureId == "point_shadows.hybrid")
		return planPointShadowHybrid;
	if (auto fn = diagnosticFeaturePlanFunction(featureId))
		return fn;
	if (auto fn = computeChainPlanFunction(featureId))
		return fn;
	return nullptr;
}

}  // namespace

/**
 * shadow.evssm：矩链 compute pass 落图（声明/契约 → 主接口）。
 *
 * 形状：`evssm_moments` 图属多 mip offscreen 附件（规格 = `evssmMomentsAttachmentDesc`
 * 单源：8 mip RGBA16F、每 mip storage + 全 mip sampled）→ light 之前插 bodyOwned compute
 * （shadow_map sampleRead 入 / evssm_moments storageImageWrite 出）→ light 补 evssm_moments
 * sampleRead 输入。附件先于两条引用 op 追加（appendInput 当场校验附件在场）。
 *
 * 定义在匿名 namespace **之外**：主接口声明了它（export），内部链接的定义不满足那条声明
 * （链接期 undefined reference，本刀实测踩中）。它用的 helper 仍在上面的匿名 namespace 里
 * ——同一 TU 的未限定查找照样找得到，不需要把它们也抬出来。
 */
RgFeaturePlan planShadowEvssm(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// 幂等：名字是判据（不按下标）——同一份 desc 可能被重编译/trial 跑两次。
	if (hasPass(desc, kEvssmMomentsState))
		return plan;
	const auto lightIdx = deferredLightAnchor(desc, plan, "shadow.evssm");
	if (!lightIdx)
		return plan;
	if (!hasAttachment(desc, kShadowMapName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "shadow.evssm",
			std::string{kShadowMapName},
			"矩链从阴影图派生，但图里没有 shadow_map 附件（EVSSM 读的就是它）");
		return plan;
	}
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		// 图属 RT：规格由共享工厂单源给（plan 与节点体启动期 ensure 同吃），图产布局链/barrier。
		.attachment = evssmMomentsAttachmentDesc()});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{kEvssmMomentsState},
			.kind = RgPassKind::compute, .state = std::string{kEvssmMomentsState},
			.compute = RgComputeDesc{
				// schema 占位：bodyOwned 档不消费 workgroup，dispatch 由矩链自己决定。
				.workgroup = {1u, 1u, 1u},
				.dispatch = RgComputeDispatch::bodyOwned},
			.outputs = {RgPassAttachment{.attachment = std::string{kEvssmMomentsAttachment},
				.usage = RgUsage::storageImageWrite}},
			.inputs = {RgPassAttachment{.attachment = std::string{kShadowMapName},
				.usage = RgUsage::sampleRead}}},
		.anchor = desc.passes[*lightIdx].name});
	// 消费者边：EVSSM 变体的 light 采样矩图（binding 15）。图看见它才会把 write→read 记成
	// 共享；也正因这条边，矩图附件不是"零使用"。
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
		.targetPass = desc.passes[*lightIdx].name,
		.input = RgPassAttachment{.attachment = std::string{kEvssmMomentsAttachment},
			.usage = RgUsage::sampleRead}});
	return plan;
}


/** 计划函数查表（声明与契约见主接口）：外部 provider 优先，再查静态 C++ 表。 */
RgFeaturePlanFn featurePlanFunction(std::string_view featureId, const RgPlanProvider* provider) {
	if (provider != nullptr) {
		if (auto fn = provider->resolve(featureId))
			return fn;
	}
	return staticFeaturePlanFunction(featureId);
}

}  // namespace Knodax
