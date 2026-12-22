module render_graph_features:catalog;

import render_graph_features;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import render_graph;      // deferredRenderGraphDesc + buildShadowBasePasses + kDepthName（base 名字与附件名现取）
import pass_vocabulary;   // kTonemapState（aa.fsr 的图外消费者挂点 state）
import runtime_config;    // RuntimeConfig / AaMode / AoMode / SsrTuning（节点参数默认值）
import shadow_config;     // ShadowConfig / ShadowMode / ContactShadowMode / PointShadowMode
import scene_param_defaults;  // aa / ao 节点参数默认值的唯一真相源（不抄数字；不 import 整份 scene_config，避免 rlframe 经目录吃进 entities[].physics）

// S0 目录与配置映射：这两块是**数据**，与 resolver 的判定逻辑分开住（失效形态不同轴：
// 这里错 = 目录/映射漂了；:impl 错 = 同一份数据解析出不同实现/哈希）。

namespace RGL {

namespace {

/** base pass/附件名现取：deferred 图 + **无条件** shadow base finalize（不另抄一份名单）。 */
void addBaseNames(RgFeatureCatalog& catalog) {
	RgGraphDesc base = deferredRenderGraphDesc();
	buildShadowBasePasses(base, 4096u);
	for (const auto& pass : base.passes)
		catalog.basePasses.push_back(pass.name);
	for (const auto& att : base.attachments)
		catalog.baseAttachments.push_back(att.name);
}

/** 艺术语义槽：项目文件只存这里的 choice，不存实现 id。 */
void addIntentSlots(RgFeatureCatalog& catalog) {
	catalog.intentSlots = {
		RgIntentSlot{
			.id = "shadow.quality",
			.implementationSlot = "shadow.soft",
			.choices = {
				RgIntentChoice{.choice = "none", .implementations = {"shadow.none"}},
				RgIntentChoice{.choice = "hard", .implementations = {"shadow.csm"}},
				RgIntentChoice{.choice = "soft", .implementations = {"shadow.pcss"}},
				RgIntentChoice{.choice = "very_soft", .implementations = {"shadow.evssm"}},
			},
			.defaultChoice = "hard",
		},
		RgIntentSlot{
			.id = "aa",
			.implementationSlot = "aa",
			.choices = {
				RgIntentChoice{.choice = "off", .implementations = {"aa.off"}},
				RgIntentChoice{.choice = "aa", .implementations = {"aa.taa"}},
				RgIntentChoice{.choice = "upscale", .implementations = {"aa.fsr"}},
			},
			.defaultChoice = "off",
		},
		RgIntentSlot{
			.id = "ao",
			.implementationSlot = "ao",
			.choices = {
				RgIntentChoice{.choice = "screen", .implementations = {"ao.ssao"}},
				RgIntentChoice{.choice = "ray", .implementations = {"ao.rtao"}},
			},
			.defaultChoice = "screen",
		},
		RgIntentSlot{
			.id = "gi",
			.implementationSlot = "gi",
			.choices = {
				RgIntentChoice{.choice = "baked", .implementations = {"gi.baked"}},
				RgIntentChoice{.choice = "realtime", .implementations = {"gi.realtime"}},
			},
			.defaultChoice = "baked",
		},
		RgIntentSlot{
			.id = "contact_shadow",
			.implementationSlot = "contact_shadow",
			.choices = {
				RgIntentChoice{.choice = "off", .implementations = {"contact_shadow.off"}},
				RgIntentChoice{.choice = "screen", .implementations = {"contact_shadow.ss"}},
				RgIntentChoice{.choice = "ray", .implementations = {"contact_shadow.rt"}},
			},
			.defaultChoice = "off",
		},
		RgIntentSlot{
			.id = "point_shadows",
			.implementationSlot = "point_shadows",
			.choices = {
				RgIntentChoice{.choice = "off", .implementations = {"point_shadows.off"}},
				RgIntentChoice{.choice = "ray", .implementations = {"point_shadows.rt"}},
				// I2 Phase 1c：旧两档名字逐位不变（ray = 旧 RT 兼容锚）；新三档各自点名实现。
				// 下一批收口第 3 刀起 evssm/hybrid 在 point_shadow 之前多两枚图节点
				//（face graphics + 矩链 compute），rt_ssp 仍是纯 point_shadow 形态。
				RgIntentChoice{.choice = "rt_ssp",
					.implementations = {"point_shadows.rt_ssp"}},
				RgIntentChoice{.choice = "evssm", .implementations = {"point_shadows.evssm"}},
				RgIntentChoice{.choice = "hybrid",
					.implementations = {"point_shadows.hybrid"}},
			},
			.defaultChoice = "off",
		},
	};
}

/** 技术实现组：组内互斥，恰好一个替代项。 */
void addImplementationSlots(RgFeatureCatalog& catalog) {
	catalog.implementationSlots = {
		RgImplementationSlot{.id = "shadow.soft",
			.alternatives = {"shadow.none", "shadow.csm", "shadow.pcss", "shadow.evssm"},
			.defaultAlternative = "shadow.csm"},
		RgImplementationSlot{.id = "aa",
			.alternatives = {"aa.off", "aa.taa", "aa.fsr"}, .defaultAlternative = "aa.off"},
		RgImplementationSlot{.id = "ao",
			.alternatives = {"ao.ssao", "ao.rtao"}, .defaultAlternative = "ao.ssao"},
		RgImplementationSlot{.id = "gi",
			.alternatives = {"gi.baked", "gi.realtime"}, .defaultAlternative = "gi.baked"},
		RgImplementationSlot{.id = "contact_shadow",
			.alternatives = {"contact_shadow.off", "contact_shadow.ss", "contact_shadow.rt"},
			.defaultAlternative = "contact_shadow.off"},
		RgImplementationSlot{.id = "point_shadows",
			.alternatives = {"point_shadows.off", "point_shadows.rt",
				"point_shadows.rt_ssp", "point_shadows.evssm", "point_shadows.hybrid"},
			.defaultAlternative = "point_shadows.off"},
	};
}

// ── shadow.soft：shadow pass 由 base 无条件持有；none/csm/pcss 三档只改 SPV / 零 draw，
//    evssm 另有 plan（矩链 compute pass + externalImage 附件）──
/** shadow.soft 的四档实现。 */
void addShadowImplementations(RgFeatureCatalog& catalog) {
	// S3d：四档都带 `shadowMode`（装配变体，plan/ops 不消费）。EVSSM 是 shader 变体，
	// 没有设备能力门；旧 `evssmShadow` 幽灵键已删，否则 very_soft 在这台机器上恒 unavailable。
	catalog.implementations.push_back(RgImplementationDesc{.id = "shadow.none",
		.implementationSlot = "shadow.soft", .switchCost = RgSwitchCost::hot,
		.structural = false, .shadowMode = ShadowMode::none,
		.requiresResidency = {RgResidencyKey::shadowVariants}});
	catalog.implementations.push_back(RgImplementationDesc{.id = "shadow.csm",
		.implementationSlot = "shadow.soft", .switchCost = RgSwitchCost::hot,
		.structural = false, .shadowMode = ShadowMode::csm,
		.requiresResidency = {RgResidencyKey::shadowVariants}});
	catalog.implementations.push_back(RgImplementationDesc{.id = "shadow.pcss",
		.implementationSlot = "shadow.soft", .switchCost = RgSwitchCost::graph,
		.structural = false, .shadowMode = ShadowMode::pcss,
		.requiresResidency = {RgResidencyKey::shadowVariants}});
	// 下一批收口第 1 刀：EVSSM 矩链从图外 sandwich 收进图内 compute pass（plan = planShadowEvssm）。
	// 矩图是模块自有持久图像（externalImage）：图表达逻辑依赖/位置，资源与 barrier 仍归
	// EvssmShadow。它不再是图外工作项，所以没有 offGraphWork。
	catalog.implementations.push_back(RgImplementationDesc{.id = "shadow.evssm",
		.implementationSlot = "shadow.soft",
		.switchCost = RgSwitchCost::device, .structural = true,
		.providesPasses = {std::string{kEvssmMomentsState}},
		.providesAttachments = {std::string{kEvssmMomentsAttachment}},
		.shadowMode = ShadowMode::evssm,
		.requiresResidency = {RgResidencyKey::shadowVariants, RgResidencyKey::evssmModule}});
}

/** aa 三档：off / 自研 TAA / FSR 外部上采样。 */
void addAaImplementations(RgFeatureCatalog& catalog) {
	catalog.implementations.push_back(RgImplementationDesc{.id = "aa.off",
		.implementationSlot = "aa", .switchCost = RgSwitchCost::graph});
	catalog.implementations.push_back(RgImplementationDesc{.id = "aa.taa",
		.implementationSlot = "aa", .switchCost = RgSwitchCost::graph,
		.after = {"ssr", "velocity", "velocity_skinned"},
		.providesPasses = {"taa", "taa_commit"},
		.providesAttachments = {"taa_out", "taa_hist"},
		.requiresResidency = {RgResidencyKey::taaChain}});
	catalog.implementations.push_back(RgImplementationDesc{.id = "aa.fsr",
		.implementationSlot = "aa", .executionMode = RgExecutionMode::external,
		.switchCost = RgSwitchCost::device,
		.requiresCapabilities = {RgCapabilityKey::fsrUpscaler},
		.requiresFeatures = {"velocity"},
		// S2c / 债-213：FSR 在图外读 depth + 锚点 pass 的色输入。以前这条 depth→SRO 靠
		// velocity_skinned 顺手给 tonemap 加边，关掉 object_motion 就复现债-213；现在由声明驱动。
		.externalConsumers = {RgExternalConsumer{
			.name = "fsr_upscale",
			.anchorKind = RgPassKind::drawLight,
			.anchorState = std::string{kTonemapState},
			.reads = {RgExternalRead{.attachment = std::string{kDepthName}}},
			.readAnchorColorInput = true,
		}},
		// S4a：FSR 的图外 compute 申报（锚点照抄 Renderer 旧表，mayBeAbsent 保留债-128 理由）。
		// 与上面 S2c 的 externalConsumers 是两条独立边：那条管图像布局转换，这条管工作项位置。
		.offGraphWork = {RgOffGraphWorkDecl{.name = std::string{kWorkFsrUpscale},
			.anchor = RgOffGraphAnchor{.kind = RgOffGraphAnchor::Kind::beforePass,
				.passKind = RgPassKind::drawLight, .passState = std::string{kTonemapState},
				.mayBeAbsent = true}}},
		.requiresResidency = {RgResidencyKey::fsrModule, RgResidencyKey::velocity},
	});
}

// ── ao：base 持 ao pass；rtao 是它的通道身份替换（不新增 pass） ──
// ── gi：两条**最终 GI 路径**共用 rtgi_bake（共享 provider，不属于替代项） ──
/** ao 两档 + gi 两档。 */
void addAoGiImplementations(RgFeatureCatalog& catalog) {
	catalog.implementations.push_back(RgImplementationDesc{.id = "ao.ssao",
		.implementationSlot = "ao", .switchCost = RgSwitchCost::device,
		.structural = false});
	catalog.implementations.push_back(RgImplementationDesc{.id = "ao.rtao",
		.implementationSlot = "ao", .switchCost = RgSwitchCost::device,
		.structural = false,
		.requiresCapabilities = {RgCapabilityKey::rayTracing,
			RgCapabilityKey::accelerationStructure},
		.providesPasses = {"rtao"},
		.requiresResidency = {RgResidencyKey::tlas, RgResidencyKey::rtao}});
	catalog.implementations.push_back(RgImplementationDesc{.id = "gi.baked",
		.implementationSlot = "gi", .switchCost = RgSwitchCost::graph,
		.structural = false, .requiresCapabilities = {RgCapabilityKey::rtgiBake}});
	catalog.implementations.push_back(RgImplementationDesc{.id = "gi.realtime",
		.implementationSlot = "gi", .switchCost = RgSwitchCost::graph, .legacy = true,
		.requiresCapabilities = {RgCapabilityKey::rayTracing,
			RgCapabilityKey::accelerationStructure, RgCapabilityKey::rtgiBake},
		.providesPassPrefixes = {"rtgi_", "restir_"},
		// P3a2a：`scene_tlas` 不匹配任何前缀 ⟹ 必须逐名申报（本特性是它的图内落图者）。
		.providesAttachments = {std::string{kSceneTlasResourceName}},
		.providesAttachmentPrefixes = {"rtgi_", "restir_"},
		.requiresResidency = {RgResidencyKey::rtgiRealtimeModule, RgResidencyKey::tlas}});
}

/** contact_shadow / point_shadows：各一条全屏 pass + 一张可见度附件。 */
void addShadowVisibilityImplementations(RgFeatureCatalog& catalog) {
	catalog.implementations.push_back(RgImplementationDesc{.id = "contact_shadow.off",
		.implementationSlot = "contact_shadow", .switchCost = RgSwitchCost::hot});
	catalog.implementations.push_back(RgImplementationDesc{.id = "contact_shadow.ss",
		.implementationSlot = "contact_shadow", .switchCost = RgSwitchCost::graph,
		.providesPasses = {"contact_shadow"}, .providesAttachments = {"contact_shadow"},
		.requiresResidency = {RgResidencyKey::contactShadow}});
	catalog.implementations.push_back(RgImplementationDesc{.id = "contact_shadow.rt",
		.implementationSlot = "contact_shadow", .switchCost = RgSwitchCost::graph,
		.requiresCapabilities = {RgCapabilityKey::rayTracing,
			RgCapabilityKey::accelerationStructure},
		.providesPasses = {"contact_shadow"}, .providesAttachments = {"contact_shadow"},
		.requiresResidency = {RgResidencyKey::contactShadow, RgResidencyKey::tlas}});
	catalog.implementations.push_back(RgImplementationDesc{.id = "point_shadows.off",
		.implementationSlot = "point_shadows", .switchCost = RgSwitchCost::hot});
	catalog.implementations.push_back(RgImplementationDesc{.id = "point_shadows.rt",
		.implementationSlot = "point_shadows", .switchCost = RgSwitchCost::graph,
		.requiresCapabilities = {RgCapabilityKey::rayTracing,
			RgCapabilityKey::accelerationStructure},
		.providesPasses = {"point_shadow"}, .providesAttachments = {"point_shadow"},
		.requiresResidency = {RgResidencyKey::pointShadow, RgResidencyKey::tlas}});
	// I2 Phase 1c：RT 多 SSP 后端（采样在 Phase 2 接）。图面与 rt 完全相同（同一条
	// point_shadow pass / 附件 / 常驻），差别只在 SPV 采样数与策略块。
	catalog.implementations.push_back(RgImplementationDesc{.id = "point_shadows.rt_ssp",
		.implementationSlot = "point_shadows", .switchCost = RgSwitchCost::graph,
		.requiresCapabilities = {RgCapabilityKey::rayTracing,
			RgCapabilityKey::accelerationStructure},
		.providesPasses = {"point_shadow"}, .providesAttachments = {"point_shadow"},
		.requiresResidency = {RgResidencyKey::pointShadow, RgResidencyKey::tlas}});
	// I2 Phase 1c：EVSSM 点光后端。下一批收口第 3 刀起它在 point_shadow 之前落两枚图节点
	// （face 深度图集 graphics + 矩链 compute，资源归 PointEvssmShadow）。仍要求 RT 能力 +
	// TLAS：point_shadow 的策略 SPV 含 RayQuery（TLAS 缺席跑不起来）。TODO(I2 Phase 3)：
	// EVSSM 的 SPV 从 point_shadow.frag 拆出、不再含 RayQuery 之后，删掉这里的
	// rayTracing / accelerationStructure 能力门与 tlas 常驻要求（EVSSM 不需要 TLAS）。
	// `pointEvssmModule` = 节点体在启动装配期已构造（门 = 启动图里真有那两条 pass）；
	// 缺它时运行期切到本档会被拒，而不是重编译后才在缺条目处失败。
	catalog.implementations.push_back(RgImplementationDesc{.id = "point_shadows.evssm",
		.implementationSlot = "point_shadows", .switchCost = RgSwitchCost::graph,
		.requiresCapabilities = {RgCapabilityKey::rayTracing,
			RgCapabilityKey::accelerationStructure},
		.providesPasses = {"point_shadow", std::string{kPointEvssmFaceState},
			std::string{kPointEvssmMomentsState}},
		.providesAttachments = {"point_shadow", std::string{kPointEvssmDepthAttachment},
			std::string{kPointEvssmMomentsAttachment}},
		.requiresResidency = {RgResidencyKey::pointShadow, RgResidencyKey::tlas,
			RgResidencyKey::pointEvssmModule}});
	// I2 Phase 1c：hybrid preset（近 RT 多 SSP / 远 EVSSM）。近层要 RT ⟹ 能力/常驻同 rt；
	// 远景 EVSSM 层的图节点与 evssm 档逐位相同（同一个 plan 扩展）。
	catalog.implementations.push_back(RgImplementationDesc{.id = "point_shadows.hybrid",
		.implementationSlot = "point_shadows", .switchCost = RgSwitchCost::graph,
		.requiresCapabilities = {RgCapabilityKey::rayTracing,
			RgCapabilityKey::accelerationStructure},
		.providesPasses = {"point_shadow", std::string{kPointEvssmFaceState},
			std::string{kPointEvssmMomentsState}},
		.providesAttachments = {"point_shadow", std::string{kPointEvssmDepthAttachment},
			std::string{kPointEvssmMomentsAttachment}},
		.requiresResidency = {RgResidencyKey::pointShadow, RgResidencyKey::tlas,
			RgResidencyKey::pointEvssmModule}});
}

/** 正交特性（不进组，独立开关）。 */
void addOrthogonalImplementations(RgFeatureCatalog& catalog) {
	catalog.implementations.push_back(RgImplementationDesc{.id = "ssr",
		.switchCost = RgSwitchCost::graph, .providesPasses = {"ssr_trace", "ssr"},
		.providesAttachments = {"ssr_trace", "ssr_applied"},
		.requiresResidency = {RgResidencyKey::ssrChain}});
	// S3c：velocity 必须排在 gi.realtime 之后——`rtgi_denoise_pack` 读 velocity，而 trace 的
	// denoise_pack 插在 light 之前、velocity 插在成片消费者之前；反过来先插 velocity，denoise_pack
	// 就会读到一个「未来才写」的附件（编译期不报、画面对不上）。ssr 仍是原链上的前驱。
	catalog.implementations.push_back(RgImplementationDesc{.id = "velocity",
		.switchCost = RgSwitchCost::graph, .after = {"ssr", "gi.realtime"},
		.providesPasses = {"velocity"}, .providesAttachments = {"velocity"},
		.requiresResidency = {RgResidencyKey::velocity}});
	catalog.implementations.push_back(RgImplementationDesc{.id = "velocity_skinned",
		.switchCost = RgSwitchCost::graph, .requiresFeatures = {"velocity"},
		.after = {"velocity"}, .providesPasses = {"velocity_skinned"},
		.requiresResidency = {RgResidencyKey::velocity}});
	// 水面 v0（2026-12-09 拍板；P1-E1 起接后处理链尾）：正交特性，屏幕空间 compute 水。
	// `after` = 水面插在 TAA/FSR/SSR/ao_apply 之后、tonemap 之前（链上顺序 后处理 → water →
	// tonemap）：水面读 tonemap 的**当前**色输入（链头产物），不读固定 scene_hdr；自身不进
	// TAA（没有运动矢量，进 TAA 只会拖影），静止相机 + 静水档走 water_hist 静态累积，所以
	// 必须排在 TAA/FSR 之后。
	// `aa.fsr` 没有图内 pass，这条边对它是语义申报（FSR 在图外读 tonemap 的色输入 = 水面
	// 输出）；其余三枚由 `checkAdoptionOrder` 当硬次序判。
	catalog.implementations.push_back(RgImplementationDesc{.id = "water",
		.switchCost = RgSwitchCost::graph,
		.after = {"aa.taa", "aa.fsr", "ssr", "ao_apply"},
		.providesPasses = {"water", "water_commit"},
		.providesAttachments = {"water_out", "water_hist"}});
	// HDR bloom（P2-H3/G1）：正交特性，四段 compute 后处理链。
	// `after` = TAA/FSR（语义顺序）/SSR/ao_apply/water 之后、tonemap 之前：bloom 读 tonemap 的
	// **当前**色输入（water 在场时 = water_out），并把 tonemap 色输入 redirect 到 bloom_out；
	// FSR 的色输入链同样读到 bloom_out（graphFsrColorInput）。`aa.fsr` 没有图内 pass，这条
	// 边对它是语义申报（FR 在图外读 tonemap 锚点色输入 = bloom_out）。
	catalog.implementations.push_back(RgImplementationDesc{.id = "bloom",
		.switchCost = RgSwitchCost::graph,
		.after = {"aa.taa", "aa.fsr", "ssr", "ao_apply", "water"},
		.providesPasses = {"bloom_prefilter", "bloom_blur_h", "bloom_blur_v", "bloom_apply"},
		.providesAttachments = {"bloom_prefiltered", "bloom_blur_h", "bloom_blur_v",
			"bloom_out"}});
	// 标准透射（P2b）：正交特性，场景有 transmission>0 的 primitive 时自动激活
	// （builtinIntent 的 sceneHasTransmission），不设强制关门。plan 在 transparent 之前
	// 插 transmission_copy 并让透明段采样 transmission_color。`runtimeEditable=false`：
	// 激活事实来自场景资产内容，不是运行期旋钮。
	catalog.implementations.push_back(RgImplementationDesc{.id = "material.transmission",
		.switchCost = RgSwitchCost::graph, .runtimeEditable = false,
		.providesPasses = {std::string{kTransmissionCopyPassName}},
		.providesAttachments = {std::string{kTransmissionColorName}}});
	// FSR 的 AO 施加点（aa=fsr 时把 AO 乘进成片，tonemap 不再自己乘）：一条 pass + 一张附件。
	catalog.implementations.push_back(RgImplementationDesc{.id = "ao_apply",
		.switchCost = RgSwitchCost::graph, .requiresFeatures = {"aa.fsr"},
		.after = {"ssr", "velocity", "velocity_skinned"},
		.providesPasses = {"ao_apply"},
		.providesAttachments = {"ao_applied"},
		.requiresResidency = {RgResidencyKey::aoApply}});
	// IZB 是光空间硬影 mask 的 SPV 变体 + 两条图内 pass（下一批收口第 2 刀：create compute
	// 与 mask graphics 都收进图，plan = planShadowIzb）。它不再是图外工作项。
	catalog.implementations.push_back(RgImplementationDesc{.id = "shadow.izb",
		.executionMode = RgExecutionMode::graphPass,
		// structural 留默认 true：关档 = plan 不插两条 pass（图形态真的变），与 EVSSM 同档。
		.switchCost = RgSwitchCost::device,
		.providesPasses = {std::string{kIzbCreateState}, std::string{kIzbMaskState}},
		.providesAttachments = {std::string{kIzbHeadAttachment},
			std::string{kIzbNodesAttachment}, std::string{kIzbMaskAttachment}},
		.requiresResidency = {RgResidencyKey::izb}});
	// GI 烘焙是 `gi` 两个替代项的**共享 provider**：启动期一次性，不是替代项。
	// 这里登记它是为了让面板能显示“bake 在不在场”；它不参与组切换（reload 档、不可编辑）。
	catalog.implementations.push_back(RgImplementationDesc{.id = "rtgi.bake",
		.executionMode = RgExecutionMode::startupBake,
		.switchCost = RgSwitchCost::reload, .structural = false,
		.runtimeEditable = false});
	// S3c：DI 蕴含**烘焙**（初始可见性射线要 TLAS），由 `rtgiBake` 能力承载；它**不**蕴含
	// `gi.realtime`（`qa/configs/di_point` 就是 realtime=false + di=true 的合法档）。
	// `after = {gi.realtime}` 只管落图次序，不是前置：两条链可独立生效。
	catalog.implementations.push_back(RgImplementationDesc{.id = "rtgi.di",
		.switchCost = RgSwitchCost::graph,
		.requiresCapabilities = {RgCapabilityKey::rayTracing,
			RgCapabilityKey::accelerationStructure, RgCapabilityKey::rtgiBake},
		.after = {"gi.realtime"},
		.providesPassPrefixes = {"rtgi_di_"},
		// P3a2a：同 gi.realtime——`scene_tlas` 无前缀可匹配，逐名申报。它与 gi.realtime
		// 都可能先落图（di_point 档 = baked GI + DI），谁先落谁负责申报，目录两边都写。
		// P3a2c1：DI 灯 buffer 也不匹配 `rtgi_di_` 前缀（名字是 `di_light_buffer`），同样逐名申报。
		// P3a2c2：上一帧 TLAS ring 的逻辑名（只在 dynamic_tlas 档真的落图；provides 是声明面，
		// 不要求每档都出现）。
		.providesAttachments = {std::string{kSceneTlasResourceName},
			std::string{kDiLightBufferResourceName},
			std::string{kSceneTlasPrevResourceName}},
		.providesAttachmentPrefixes = {"rtgi_di_"},
		.requiresResidency = {RgResidencyKey::rtgiRealtimeModule, RgResidencyKey::tlas}});
	// S4b-1：TLAS 逐帧 refit 的帧首段申报归位（旧表由 Renderer 硬编码）。它蕴含 rtgi.enabled
	// （rtgiBake 能力）与 rtgi.realtime（gi.realtime 前置）：前置不满足现在由 resolver /
	// compileFeatures 结构化拒绝；装配期 `wireRtgiDynamicTlas` 仍做设备/装配事实的硬失败，
	// 两者职责不同（前者挡配置，后者挡设备）。装配期挂 `tlasRefit` 指针，运行期不换。
	catalog.implementations.push_back(RgImplementationDesc{.id = "rtgi.dynamic_tlas",
		.switchCost = RgSwitchCost::graph, .runtimeEditable = false,
		.requiresCapabilities = {RgCapabilityKey::rayTracing,
			RgCapabilityKey::accelerationStructure, RgCapabilityKey::rtgiBake},
		.requiresFeatures = {"gi.realtime"},
		.offGraphWork = {RgOffGraphWorkDecl{.name = std::string{kWorkTlasRefit},
			.anchor = RgOffGraphAnchor{.kind = RgOffGraphAnchor::Kind::framePrologue},
			// P3a1：读写面的第一条真实申报 = TLAS 是本工作项的写资源（构建/refit）。
			// 只声明**跨模块可见**的资源：实例数组 / scratch 是 RtAssembly 私有，不进声明。
			// P3a2c2：第二条写 = previous ring 的 clone 目的（asCopyWrite）——同一工作项
			// （`recordTlasBuild` 里 build 之后紧跟 copy），资源是逻辑名 `scene_tlas_prev`。
			.writes = {RgOffGraphResourceUse{.resource = std::string{kSceneTlasResourceName},
						  .usage = RgUsage::asBuildWrite},
				RgOffGraphResourceUse{.resource = std::string{kSceneTlasPrevResourceName},
					.usage = RgUsage::asCopyWrite}}}}});
	// 五个 RTGI trace 分支门是**正交特性**（无 plan、无 provides）：它们不改申报归属，只进
	// `RgPlanInput::activeFeatures` 供 `planRtgiTrace` 读。S3c 起 requiresFeatures 由
	// `computeFeatureActivation` 的前置闭包真正裁决，非法组合在 resolver/compileFeatures 拒绝。
	catalog.implementations.push_back(RgImplementationDesc{.id = "rtgi.restir_spatial",
		.switchCost = RgSwitchCost::graph, .requiresFeatures = {"gi.realtime"},
		.requiresResidency = {RgResidencyKey::rtgiRealtimeModule, RgResidencyKey::tlas}});
	catalog.implementations.push_back(RgImplementationDesc{.id = "rtgi.denoise_shape",
		.switchCost = RgSwitchCost::graph, .requiresFeatures = {"gi.realtime"},
		.requiresResidency = {RgResidencyKey::rtgiRealtimeModule, RgResidencyKey::tlas}});
	catalog.implementations.push_back(RgImplementationDesc{.id = "rtgi.denoise_split_tail",
		.switchCost = RgSwitchCost::graph,
		.requiresFeatures = {"rtgi.denoise_shape"},
		.requiresResidency = {RgResidencyKey::rtgiRealtimeModule, RgResidencyKey::tlas}});
	// S1b：两枚诊断特性。两枚都由 `compileFeatures` 落图（§7 T8 起 picking、T9b 起 highlight）：
	// highlight 的 storeOp 补丁带申报原值（`RgEditOp::expectedOriginal`），派生出的
	// `RgHighlightPlan`（`RgFeatureCompileResult::highlightPlan`）供运行期撤回还原。
	catalog.implementations.push_back(RgImplementationDesc{.id = "diagnostics.picking",
		.switchCost = RgSwitchCost::graph, .runtimeEditable = false,
		.providesPasses = {"picking"}, .providesAttachments = {"object_id"},
		.requiresResidency = {RgResidencyKey::pickingService}});
	// 两条边与「highlight 改由 compileFeatures 落图」是**同一批**（§7 T9b）：
	//   after  = picking ⟹ picking 先落（highlight 的 depth 来源要看得到它）；
	//   before = 链上七枚 ⟹ highlight 写的场景色必须在它们的 apply pass 之前叠好
	//            （taa/ssr/water/bloom 会把成片消费者的色输入改走自己的输出，晚落 = 高亮静默白画）。
	// 🔴 别把两条边拆开加：T8 实测（只加 after、highlight 仍由装配层先落图）⟹
	//   `--set diagnostics:picking=true` 每次启动都拒：
	//   `拒绝码 = order-conflict，特性 = diagnostics.picking，锚点 = diagnostics.highlight`
	//   （读数 → qa/log/rgl_rg_refactor_2026-12-08/t8/01_smoke_picking_WITH_edge.log）。
	// 机制：`checkAdoptionOrder` 不看对方有没有 plan，只看它的 `providesPasses` 里有没有一条
	// pass 已在图里（`presentPassOf`）⟹ 谁的 pass 先落图，谁就不能再声明「我必须在它之前」。
	// 拓扑侧由 `plannedActiveOrder` 的 afterSatisfied/beforeSatisfied 承担；行为矩阵 →
	// tests/test_render_graph_order.cppm。
	catalog.implementations.push_back(RgImplementationDesc{.id = "diagnostics.highlight",
		.switchCost = RgSwitchCost::graph, .runtimeEditable = false,
		.after = {"diagnostics.picking"},
		.before = {"ssr", "velocity", "velocity_skinned", "aa.taa", "ao_apply", "water",
			"bloom"},
		.providesPasses = {"highlight"}});
}

/**
 * S4b-3b：逐簇视锥剔除的正交特性。它与五个图外申报项**不同轴**——本特性拥有的是**图内**
 * 图首 buffer-only compute pass（dispatch=bodyOwned，组数由节点体按 nItems 定），所以没有
 * `offGraphWork`；两张 buffer 的名字直接吃 `pass_vocabulary` 的单一真相源（不抄字面量）。
 * 关档 = 状态里没有这枚 active 特性 ⟹ 没有 pass、没有附件、没有 dispatch（逐位不变）。
 */
void addMeshletCullImplementation(RgFeatureCatalog& catalog) {
	catalog.implementations.push_back(RgImplementationDesc{.id = "meshlet_cull",
		.executionMode = RgExecutionMode::graphPass, .switchCost = RgSwitchCost::graph,
		.runtimeEditable = false,
		.providesPasses = {std::string{kMeshletCullState}},
		.providesAttachments = {std::string{kMeshletCullItemsAttachment},
			std::string{kMeshletVisibleFlagsAttachment}}});
}

/**
 * water 参数表：schema 声明与 builtinIntent 种值共用同一份名字 + 成员指针。
 * 两处各抄一份名字 = 第二个真相源（schema 叫 foamDepth、种值时叫 foam_depth 也不会报错）。
 * 只收标量：RgParamType 没有 vec3，四个颜色数组仍只在 WaterTuning 里。
 */
struct WaterParamField {
	std::string_view name;      ///< 参数名（schema / 图状态 / Lua 共用）
	float WaterTuning::* member;///< WaterTuning 字段（默认值与当前值都从这里取）
	std::string_view unit;     ///< 单位（可空；只进 schema 文档面）
};

constexpr WaterParamField kWaterParamFields[] = {
	{"level", &WaterTuning::level, "m"},
	{"waveScale", &WaterTuning::waveScale, "rad/m"},
	{"waveSpeed", &WaterTuning::waveSpeed, "rad/s"},
	{"normalStrength", &WaterTuning::normalStrength, ""},
	{"refraction", &WaterTuning::refraction, ""},
	{"absorptionDistance", &WaterTuning::absorptionDistance, ""},
	{"f0", &WaterTuning::f0, ""},
	{"depthScale", &WaterTuning::depthScale, "m"},
	{"foamDepth", &WaterTuning::foamDepth, "m"},
	{"foamStrength", &WaterTuning::foamStrength, ""},
};

/**
 * S1b 节点参数 schema 第一版：只收有真实配置来源的节点。
 * 默认值从配置结构体的默认实例读（不抄数字：抄一次漂一次）；GI 有跨参数约束、
 * tonemap 没有 base-node 存储，两族等后续刀再做。
 */
void addNodeParamSchemas(RgFeatureCatalog& catalog) {
	const ShadowConfig shadowDefaults;
	const RuntimeConfig runtimeDefaults;
	const auto numeric = [](std::string name, RgParamType type, double min, double max,
			double value, bool bounded, std::string unit, RgParamEffect effect) {
		return RgParamDesc{.name = std::move(name), .type = type, .minValue = min,
			.maxValue = max, .defaultValue = value, .effect = effect,
			.unit = std::move(unit), .bounded = bounded};
	};
	const auto boolean = [](std::string name, bool value, RgParamEffect effect) {
		return RgParamDesc{.name = std::move(name), .type = RgParamType::boolean,
			.effect = effect, .defaultBoolean = value};
	};

	catalog.nodeParams.push_back(RgNodeParamSchema{.node = "shadow.quality",
		.slot = "shadow.quality",
		.params = {
			numeric("soft.sun_degrees", RgParamType::floating, 0.0, 5.0,
				shadowDefaults.pcss.sunDegrees, true, "°", RgParamEffect::reload),
			numeric("soft.search_radius", RgParamType::floating, 1.0, 64.0,
				shadowDefaults.pcss.searchRadius, true, "atlas texels", RgParamEffect::reload),
			numeric("soft.max_penumbra", RgParamType::floating, 1.0, 64.0,
				shadowDefaults.pcss.maxPenumbra, true, "atlas texels", RgParamEffect::reload),
			numeric("soft.min_footprint_texels", RgParamType::floating, 0.0, 64.0,
				shadowDefaults.pcss.minFootprintTexels, true, "atlas texels",
				RgParamEffect::reload),
			numeric("izb.grid", RgParamType::integer, 64.0, 2048.0,
				static_cast<double>(shadowDefaults.izbGrid), true, "cells",
				RgParamEffect::reload)},
		.effect = RgParamEffect::reload});

	catalog.nodeParams.push_back(RgNodeParamSchema{.node = "aa", .slot = "aa",
		.params = {
			numeric("temporal.feedback", RgParamType::floating, 0.0, 0.0,
				kSceneTaaFeedback, false, "", RgParamEffect::hot),
			numeric("temporal.jitter_scale", RgParamType::floating, 0.0, 0.0,
				kSceneTaaJitterScale, false, "", RgParamEffect::hot),
			boolean("temporal.base_space", kSceneTaaBaseSpace, RgParamEffect::hot),
			boolean("temporal.reprojection", kSceneTaaReprojection, RgParamEffect::hot)},
		.effect = RgParamEffect::hot});

	catalog.nodeParams.push_back(RgNodeParamSchema{.node = "ao", .slot = "ao",
		.params = {numeric("strength", RgParamType::floating, 0.0, 0.0,
			kSceneAoStrength, false, "", RgParamEffect::hot)},
		.effect = RgParamEffect::hot});

	// ssr 是正交实现（没有语义槽）：按实现 id 存进 RgFeatureState.params。
	catalog.nodeParams.push_back(RgNodeParamSchema{.node = "ssr", .slot = "",
		.params = {
			numeric("max_distance_radii", RgParamType::floating, 0.0, 0.0,
				runtimeDefaults.ssr.maxDistanceRadii, false, "scene radii", RgParamEffect::hot),
			numeric("thickness_px", RgParamType::floating, 0.0, 0.0,
				runtimeDefaults.ssr.thicknessPx, false, "px", RgParamEffect::hot),
			numeric("bias_px", RgParamType::floating, 0.0, 0.0,
				runtimeDefaults.ssr.biasPx, false, "px", RgParamEffect::hot),
			numeric("blur_scale", RgParamType::floating, 0.0, 0.0,
				runtimeDefaults.ssr.blurScale, false, "px", RgParamEffect::hot)},
		.effect = RgParamEffect::hot});

	// water 是正交实现：参数进 RgFeatureState.params，plan 经 RgPlanInput 读取。
	// 全部 hot（只写 scene data）、bounded=false（上下界未定，不抄数字）。
	std::vector<RgParamDesc> waterParams;
	for (const WaterParamField& field : kWaterParamFields)
		waterParams.push_back(numeric(std::string{field.name}, RgParamType::floating, 0.0, 0.0,
			runtimeDefaults.water.*field.member, false, std::string{field.unit},
			RgParamEffect::hot));
	catalog.nodeParams.push_back(RgNodeParamSchema{.node = "water", .slot = "",
		.params = std::move(waterParams), .effect = RgParamEffect::hot});
}

}  // namespace

/** 内建 deferred 预设的 S0 目录（声明与契约见主接口）。 */
RgFeatureCatalog builtinFeatureCatalog() {
	RgFeatureCatalog catalog;
	catalog.basePreset = "builtin.deferred";
	addBaseNames(catalog);
	addIntentSlots(catalog);
	addImplementationSlots(catalog);
	addShadowImplementations(catalog);
	addAaImplementations(catalog);
	addAoGiImplementations(catalog);
	addShadowVisibilityImplementations(catalog);
	addOrthogonalImplementations(catalog);
	addMeshletCullImplementation(catalog);
	addNodeParamSchemas(catalog);
	return catalog;
}

/** 图外工作申报的收集（声明/契约见主接口）：目录序、不按 active 过滤。 */
std::vector<RgOffGraphWorkDecl> offGraphWorkDecls(const RgFeatureCatalog& catalog) {
	std::vector<RgOffGraphWorkDecl> out;
	for (const auto& impl : catalog.implementations)
		for (const auto& work : impl.offGraphWork)
			out.push_back(work);
	return out;
}

/** 配置枚举 → 语义档的映射（声明与契约见主接口）。 */
RgGraphState builtinIntent(const RuntimeConfig& runtime, const ShadowConfig& shadow,
	bool diagnosticsPicking, bool sceneHasTransmission) {
	RgGraphState state;
	state.preset = "builtin.deferred";
	auto intent = [&](std::string slot, std::string choice) {
		state.intent.push_back(
			RgIntentSlotState{.slot = std::move(slot), .choice = std::move(choice)});
	};
	auto feature = [&](std::string id, bool enabled) {
		state.orthogonal.push_back(RgFeatureState{.id = std::move(id), .enabled = enabled});
	};

	switch (shadow.mode) {
		case ShadowMode::none: intent("shadow.quality", "none"); break;
		case ShadowMode::csm: intent("shadow.quality", "hard"); break;
		case ShadowMode::pcss: intent("shadow.quality", "soft"); break;
		case ShadowMode::evssm: intent("shadow.quality", "very_soft"); break;
	}
	switch (runtime.aa) {
		case AaMode::off: intent("aa", "off"); break;
		case AaMode::taa: intent("aa", "aa"); break;
		case AaMode::fsr: intent("aa", "upscale"); break;
	}
	switch (runtime.aoMode) {
		case AoMode::ssao: intent("ao", "screen"); break;
		case AoMode::rtao: intent("ao", "ray"); break;
	}
	intent("gi", runtime.rtgiRealtime ? "realtime" : "baked");
	switch (shadow.contactShadow) {
		case ContactShadowMode::off: intent("contact_shadow", "off"); break;
		case ContactShadowMode::screenSpace: intent("contact_shadow", "screen"); break;
		case ContactShadowMode::rayTraced: intent("contact_shadow", "ray"); break;
	}
	switch (shadow.pointShadows) {
		case PointShadowMode::off: intent("point_shadows", "off"); break;
		case PointShadowMode::rt: intent("point_shadows", "ray"); break;
		// I2 Phase 1c：新三档各有自己的意图名；evssm/hybrid 的 EVSSM 附件/pass 在 Phase 3 接，
		// 在那之前它们的 plan 仍落共用的 point_shadow pass（有影胜过静默无影）。
		case PointShadowMode::rtSsp: intent("point_shadows", "rt_ssp"); break;
		case PointShadowMode::evssm: intent("point_shadows", "evssm"); break;
		case PointShadowMode::hybrid: intent("point_shadows", "hybrid"); break;
	}

	feature("ssr", runtime.ssrEnabled);
	feature("water", runtime.water.enabled);
	feature("bloom", runtime.bloom.enabled);
	// P2b：标准透射由**场景资产事实**自动激活（任意 primitive transmission > 0），没有强制关
	// 特性门（用户 2026-12-17 拍板：不做特性关/开 A/B 配对臂）。false = 图里不插 transmission_copy、
	// 不领 transmission_color、透明段条目绑白纹理槽 ⟹ 默认场景逐位不变。
	feature("material.transmission", sceneHasTransmission);
	feature("velocity", runtime.velocityField);
	feature("velocity_skinned", runtime.velocityObjectMotion);
	feature("ao_apply", runtime.aaWantsFsr());
	feature("shadow.izb", shadow.izb);
	feature("rtgi.bake", runtime.rtgiEnabled);
	feature("rtgi.di", runtime.rtgiDi);
	feature("rtgi.dynamic_tlas", runtime.rtgiDynamicTlas);  // S4b-1：正交开关同族映射
	// S4b-3b：meshlet 资产与逐簇剔除两道门都开才请求图内 cull pass（单项开 = 无消费者 /
	// 无产物，状态里这枚 active 特性不出现）。终图还叠加「服务在场且 itemCount>0」的运行期
	// 事实（见 main:meshlet_graph）——这里只映射配置意图，不做设备/装配裁决。
	feature("meshlet_cull", runtime.meshletAssets && runtime.meshletCull);
	// S3a：三个分支门进正交状态（无 plan，只作 `planRtgiTrace` 的输入）。
	feature("rtgi.restir_spatial", runtime.rtgiRestirSpatial);
	feature("rtgi.denoise_shape", runtime.rtgiDenoiseShape);
	feature("rtgi.denoise_split_tail", runtime.rtgiDenoiseSplitTail);
	// S1b：诊断开关不是艺术意图（进程级注入、不落盘），但图内归属/报告需要两枚正交项在 state
	// 里，所以无论开关真假都追加；highlight 也跟着 picking 同门（两者今天共用 diagnostics.picking）。
	feature("diagnostics.picking", diagnosticsPicking);
	feature("diagnostics.highlight", diagnosticsPicking);
	// W3：water 的标量参数从 RuntimeConfig 种进图状态（名字/成员与 schema 同一份表）。
	for (RgFeatureState& entry : state.orthogonal) {
		if (entry.id != "water")
			continue;
		for (const WaterParamField& field : kWaterParamFields)
			entry.params.push_back(RgParamValue{.name = std::string{field.name},
				.number = static_cast<double>(runtime.water.*field.member)});
	}
	return state;
}

}  // namespace RGL