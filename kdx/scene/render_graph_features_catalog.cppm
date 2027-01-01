module render_graph_features:catalog;

import render_graph_features;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import render_graph;      // deferredRenderGraphDesc + buildShadowBasePasses + kDepthName（base 名字与附件名现取）
import pass_vocabulary;   // VFX 的 state 名
import shadow_config;     // ShadowMode（shadow.* 实现的行为档）

// S0 目录：纯目录数据（语义槽 / 实现组 / 实现清单 / base 名字），与 resolver 的判定逻辑
// 分开住（失效形态不同轴：这里错 = 目录申报漂了；:impl 错 = 同一份数据解析出不同实现/哈希）。
// 配置 → 意图的映射与节点参数 schema 住在 :catalog_config（P2 图形侧按职责拆出，理由见该文件头）。

namespace Knodax {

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
			// 砍旧退化链：旧 `screen`/SSAO 已删；现在是 RTAO 与 GTAO 两个互斥生产者
			// （docs/ssgi_gtao_plan.md §6「AO 生产者（ao）」单生产者槽）。
			.choices = {
				RgIntentChoice{.choice = "ray", .implementations = {"ao.rtao"}},
				RgIntentChoice{.choice = "gtao", .implementations = {"ao.gtao"}},
			},
			.defaultChoice = "ray",
		},
		RgIntentSlot{
			.id = "gi",
			.implementationSlot = "gi",
			.choices = {
				RgIntentChoice{.choice = "baked", .implementations = {"gi.baked"}},
				RgIntentChoice{.choice = "realtime", .implementations = {"gi.realtime"}},
				// docs/ssgi_gtao_plan.md §6「GI 生产者（gi）」单生产者槽：SSGI 与 RTGI 互斥。
				RgIntentChoice{.choice = "ssgi", .implementations = {"gi.ssgi"}},
			},
			.defaultChoice = "baked",
		},
		RgIntentSlot{
			.id = "di",
			.implementationSlot = "di",
			// docs/raster_di_plan.md §2.2：直接光单生产者槽（di.raster vs di.restir 互斥单选）。
			.choices = {
				RgIntentChoice{.choice = "raster", .implementations = {"di.raster"}},
				RgIntentChoice{.choice = "restir", .implementations = {"di.restir"}},
			},
			.defaultChoice = "raster",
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
			.alternatives = {"ao.rtao", "ao.gtao"}, .defaultAlternative = "ao.rtao"},
		RgImplementationSlot{.id = "gi",
			.alternatives = {"gi.baked", "gi.realtime", "gi.ssgi"},
			.defaultAlternative = "gi.baked"},
		RgImplementationSlot{.id = "di",
			.alternatives = {"di.raster", "di.restir"},
			.defaultAlternative = "di.raster"},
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
//    evssm 另有 plan（矩链 compute pass + 图属多 mip offscreen 附件）──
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
	// EVSSM 矩链已从图外 sandwich 收进图内 compute pass（plan = planShadowEvssm）。
	// 矩图是图属多 mip offscreen RT：图声明规格/布局/barrier；EvssmShadow 只借缓存托管与
	// 描述符槽。它不再是图外工作项，所以没有 offGraphWork。
	catalog.implementations.push_back(RgImplementationDesc{.id = "shadow.evssm",
		.implementationSlot = "shadow.soft",
		.switchCost = RgSwitchCost::device, .structural = true,
		.providesPasses = {std::string{kEvssmMomentsState}},
		.providesAttachments = {std::string{kEvssmMomentsAttachment}},
		.shadowMode = ShadowMode::evssm,
		.requiresResidency = {RgResidencyKey::shadowVariants, RgResidencyKey::evssmModule}});
}

/** aa 三档：off / 自研 TAA / 可替换上采样节点（阶段 1 = vendor FSR 黑盒）。 */
void addAaImplementations(RgFeatureCatalog& catalog) {
	catalog.implementations.push_back(RgImplementationDesc{.id = "aa.off",
		.implementationSlot = "aa", .switchCost = RgSwitchCost::graph});
	catalog.implementations.push_back(RgImplementationDesc{.id = "aa.taa",
		.implementationSlot = "aa", .switchCost = RgSwitchCost::graph,
		.role = RgNodeRole::temporalAa,
		.implementationKind = RgNodeImplementationKind::ownedPasses,
		.capabilities = RgNodeCapabilities{.ownsTemporalHistory = true, .needsVelocity = true,
			.needsDepth = true, .needsJitter = true},
		.after = {"ssr", "velocity", "velocity_skinned"},
		.providesPasses = {"taa", "taa_commit"},
		.providesAttachments = {"taa_out", "taa_hist"},
		.requiresResidency = {RgResidencyKey::taaChain}});
	// 阶段 3：上采样角色默认实现 = 自家 8 条图内 bodyOwned compute pass（`upscale_*`，
	// planUpscaleOwn）+ 23 枚图属附件（含 `upscale_out`，上屏分辨率、extentBase=swapchain）；
	// 读 tonemap 当前色输入（链头）+ velocity + depth。附件规格单源 = 共享工厂
	// `upscaleOwnAttachmentDescs()`（与 plan/节点体构造期 ensure 同源）；vendor 黑盒单节点
	// （`planUpscale` / `FsrPassBody`，provides 1 pass + 1 附件）保留作对照/未来复用，不在
	// 默认路径。
	catalog.implementations.push_back(RgImplementationDesc{.id = "aa.fsr",
		.implementationSlot = "aa", .executionMode = RgExecutionMode::graphPass,
		.switchCost = RgSwitchCost::device,
		.role = RgNodeRole::upscale,
		.implementationKind = RgNodeImplementationKind::ownedPasses,
		.capabilities = RgNodeCapabilities{.ownsTemporalHistory = true, .needsVelocity = true,
			.needsDepth = true, .needsJitter = true, .needsExposure = true,
			.changesResolution = true},
		.requiresCapabilities = {RgCapabilityKey::fsrUpscaler},
		.requiresFeatures = {"velocity"},
		// 链尾次序：读 ao_apply / water / vfx / bloom 的链头输出，排在它们之后、tonemap 之前；
		// 与 ao_apply.requiresFeatures={"aa.fsr"} 不构成 after 环（ao_apply 不申报 after aa.fsr）。
		.after = {"velocity", "velocity_skinned", "ssr", "ao_apply", "water", "vfx", "bloom"},
		.providesPasses = {std::string{kUpscalePrepareInputsState},
			std::string{kUpscaleLumaPyramidState},
			std::string{kUpscaleShadingChangePyramidState},
			std::string{kUpscaleShadingChangeState},
			std::string{kUpscalePrepareReactivityState},
			std::string{kUpscaleLumaInstabilityState},
			std::string{kUpscaleAccumulateSharpenState}, std::string{kUpscaleRcasState}},
		.providesAttachments = {std::string{kUpscaleOutName},
			std::string{kUpscaleParamBufferName}},
		.requiresResidency = {RgResidencyKey::fsrModule, RgResidencyKey::velocity},
	});
	for (const auto& att : upscaleOwnAttachmentDescs())
		if (att.desc.name != kUpscaleOutName)
			catalog.implementations.back().providesAttachments.push_back(att.desc.name);
}

// ── ao：base 持 ao pass；rtao 是它的通道身份替换（不新增 pass） ──
// ── gi：两条**最终 GI 路径**共用 rtgi_bake（共享 provider，不属于替代项） ──
/** ao（单生产者槽：RTAO / GTAO）+ gi 三档。 */
void addAoGiImplementations(RgFeatureCatalog& catalog) {
	catalog.implementations.push_back(RgImplementationDesc{.id = "ao.rtao",
		.implementationSlot = "ao", .switchCost = RgSwitchCost::device,
		.structural = false,
		.requiresCapabilities = {RgCapabilityKey::rayTracing,
			RgCapabilityKey::accelerationStructure},
		.providesPasses = {"rtao"},
		.requiresResidency = {RgResidencyKey::tlas, RgResidencyKey::rtao}});
	// GTAO（docs/ssgi_gtao_plan.md 阶段 2）：屏幕空间地平线 AO，与 ao.rtao 互斥单选。
	// 需要共享 Hi-Z（trace 的层次深度步进）⟹ requiresFeatures + after 都把 hi_z 拉在前面；
	// 出口仍是同一张 R8 `ao` 附件（/readback 名单与施加点零改动）。
	catalog.implementations.push_back(RgImplementationDesc{.id = "ao.gtao",
		.implementationSlot = "ao", .switchCost = RgSwitchCost::graph,
		.structural = false,
		.requiresFeatures = {"hi_z"}, .after = {"hi_z"},
		.providesPasses = {std::string{kGtaoTracePassName}, std::string{kGtaoUpsamplePassName}},
		.providesAttachments = {std::string{kGtaoRawName}}});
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
	// SSGI（docs/ssgi_gtao_plan.md 阶段 3，批 3A）：屏幕空间 GI 漫反射，与 gi.realtime 互斥单选。
	// 需要共享 Hi-Z（trace 的层次深度步进）⟹ requiresFeatures + after 都把 hi_z 拉在前面；
	// before = ssr 保证合成在 SSR trace 之前（§2.4 光瓣隔离与次序）。
	catalog.implementations.push_back(RgImplementationDesc{.id = "gi.ssgi",
		.implementationSlot = "gi", .switchCost = RgSwitchCost::graph,
		.requiresFeatures = {"hi_z", "velocity"}, .after = {"hi_z", "velocity"},
		.before = {"ssr"},
		.providesPasses = {std::string{kSsgiTracePassName},
			std::string{kSsgiTemporalPassName}, std::string{kSsgiSpatialPassName},
			std::string{kSsgiApplyPassName}, std::string{kSsgiCommitPassName},
			std::string{kSsgiGuideCommitPassName}},
		.providesAttachments = {std::string{kSsgiRawName}, std::string{kSsgiTempName},
			std::string{kSsgiHistName}, std::string{kSsgiGuideName},
			std::string{kSsgiGuideHistName}, std::string{kSsgiFilteredName}}});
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

/**
 * `di` 单生产者槽的两条互斥实现（docs/raster_di_plan.md §2.2）：
 *  · `di.raster` = 光栅直接光路线（Tiled 剔除 + 分离的静态/动态点光阴影 + Hi-Z 接触阴影 +
 *    `light` pass 统一解析着色，不产 `rtgi_di_out`，不清零前向灯数组）。阶段 1 批 1B-1
 *    接入 Tiled 剔除（`di_tile_cull` + `di_tile_lights`）⟹ 需要共享 `hi_z`，且图形态真的
 *    变化（`structural = true`、`after = {"hi_z"}`）。
 *  · `di.restir` = 原正交特性 `rtgi.di` 归位（ReSTIR DI 四条 compute pass + `rtgi_di_out`）。
 */
void addDiImplementations(RgFeatureCatalog& catalog) {
	catalog.implementations.push_back(RgImplementationDesc{.id = "di.raster",
		.implementationSlot = "di",
		.switchCost = RgSwitchCost::graph,
		.structural = true,
		.requiresFeatures = {"hi_z"}, .after = {"hi_z"},
		.providesPasses = {std::string{kDiTileCullPassName}},
		.providesAttachments = {std::string{kDiTileBufferResourceName}}});
	// S3c：DI 蕴含**烘焙**（初始可见性射线要 TLAS），由 `rtgiBake` 能力承载；它**不**蕴含
	// `gi.realtime`（`qa/configs/di_point` 就是 realtime=false + di=true 的合法档）。
	// `after = {gi.realtime}` 只管落图次序，不是前置：两条链可独立生效。
	catalog.implementations.push_back(RgImplementationDesc{.id = "di.restir",
		.implementationSlot = "di",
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
	// 共享 Hi-Z 深度金字塔（批 1C）：正交特性。plan 在主 depth 写者（内建图 = geometry）之后
	// 插 bodyOwned compute pass，把主深度归约成多 mip `hi_z` 附件（rg32_sfloat、kHiZMipLevels 级）。
	// `after = {}`：锚点是 depth 写者本身，`insertPassAfter` 天然位于 geometry 紧后、ao/light 之前。
	catalog.implementations.push_back(RgImplementationDesc{.id = "hi_z",
		.switchCost = RgSwitchCost::graph,
		.providesPasses = {std::string{kHiZPassName}},
		.providesAttachments = {std::string{kHiZName}}});
	// 水面 v0（2026-12-09 拍板；P1-E1 起接后处理链尾）：正交特性，屏幕空间 compute 水。
	// `after` = 水面插在 TAA/SSR/ao_apply 之后、tonemap 之前（链上顺序 后处理 → water →
	// tonemap）：水面读 tonemap 的**当前**色输入（链头产物），不读固定 scene_hdr；自身不进
	// TAA（没有运动矢量，进 TAA 只会拖影），静止相机 + 静水档走 water_hist 静态累积，所以
	// 必须排在 TAA 之后。阶段 1 起 `aa.fsr` 是图内上采样节点、自己申报 after 含 water
	//（见 `aa.fsr.after`），不再需要 water 反向挂它。
	catalog.implementations.push_back(RgImplementationDesc{.id = "water",
		.switchCost = RgSwitchCost::graph,
		.after = {"aa.taa", "ssr", "ao_apply"},
		.providesPasses = {"water", "water_commit"},
		.providesAttachments = {"water_out", "water_hist"}});
	// HDR bloom（P2-H3/G1）：正交特性，四段 compute 后处理链。
	// `after` = TAA/SSR/ao_apply/water 之后、tonemap 之前：bloom 读 tonemap 的**当前**色输入
	//（water 在场时 = water_out），并把 tonemap 色输入 redirect 到 bloom_out。阶段 1 起
	// `aa.fsr` 的 after 含 bloom（上采样读 bloom_out 链头），由 `aa.fsr.after` 单向承担。
	catalog.implementations.push_back(RgImplementationDesc{.id = "bloom",
		.switchCost = RgSwitchCost::graph,
		.after = {"aa.taa", "ssr", "ao_apply", "water"},
		.providesPasses = {"bloom_prefilter", "bloom_blur_h", "bloom_blur_v", "bloom_apply"},
		.providesAttachments = {"bloom_prefiltered", "bloom_blur_h", "bloom_blur_v",
			"bloom_out"}});
	// VFX 粒子（P2 图形侧，docs/粒子特效_plan.md §5）：正交特性，Lua plan 是唯一 owner
	//（`kdx/data/plans/vfx_plan.lua`；没有同 id 的 C++ 生产 plan）。
	// `after` = TAA/SSR/ao_apply/water 之后（读 swapchain 色消费者的当前色输入 =
	// 后处理链链头产物，与 water/bloom 同一条链尾逻辑）；`before = {bloom}` = 粒子先叠进
	// vfx_out，bloom 再对整幅做辉光（晚落 = bloom 读不到粒子）。`aa.fsr` 的 after 含 vfx，
	// 上采样读到的链头在 vfx_out 之后。
	// `providesAttachments` 必须列全 plan 追加的**五枚**附件（不只是图像）：verifyProvides
	// 对新增附件逐名对账，buffer 附件也是附件（resident 不豁免申报）。
	catalog.implementations.push_back(RgImplementationDesc{.id = "vfx",
		.switchCost = RgSwitchCost::graph,
		.after = {"aa.taa", "ssr", "ao_apply", "water"},
		.before = {"bloom"},
		.providesPasses = {std::string{kVfxSimState}, std::string{kVfxCopyPassName},
			std::string{kVfxDrawState}},
		.providesAttachments = {std::string{kVfxOutName},
			std::string{kVfxParticlesBufferName}, std::string{kVfxSpawnBufferName},
			std::string{kVfxEmittersBufferName}, std::string{kVfxLutBufferName}}});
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
	// S4b-1：TLAS 逐帧 refit 的帧首段申报归位（旧表由 Renderer 硬编码）。它要求 rtgiBake
	// 能力（RT 硬前置）与 rtgi.realtime（gi.realtime 前置）：前置不满足现在由 resolver /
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
	// A3d-1：材质标定 debug 视图（diagnostics.lua 的 `material_debug` 字符串门）。
}

/**
 * 诊断类正交特性（picking / highlight / material_debug）的目录条目。
 *
 * 拆的判据 = 失效形态与消费者边界：这三枚都由 diagnostics.lua 门控、只服务 QA/调试读面
 * （不参与生产后处理链的链尾次序），与 addOrthogonalImplementations 里的后处理特性不同轴；
 * 直接触发 = 加 A3d-1 后 addOrthogonalImplementations 函数体 101/100 代码行贴线。纯搬移。
 */
void addDiagnosticImplementations(RgFeatureCatalog& catalog) {
	// 两条边与「highlight 改由 compileFeatures 落图」是**同一批**（§7 T9b）：
	//   after  = picking ⟹ picking 先落（highlight 的 depth 来源要看得到它）；
	//   before = 链上八枚（P2 图形侧起含 vfx）⟹ highlight 写的场景色必须在它们的 apply pass 之前叠好
	//            （taa/ssr/water/bloom 会把成片消费者的色输入改走自己的输出，晚落 = 高亮静默白画）。
	// 🔴 别把两条边拆开加：T8 实测（只加 after、highlight 仍由装配层先落图）⟹
	//   `--set diagnostics:picking=true` 每次启动都拒：
	//   `拒绝码 = order-conflict，特性 = diagnostics.picking，锚点 = diagnostics.highlight`
	//   （读数 → qa/log/kdx_rg_refactor_2026-12-08/t8/01_smoke_picking_WITH_edge.log）。
	// 机制：`checkAdoptionOrder` 不看对方有没有 plan，只看它的 `providesPasses` 里有没有一条
	// pass 已在图里（`presentPassOf`）⟹ 谁的 pass 先落图，谁就不能再声明「我必须在它之前」。
	// 拓扑侧由 `plannedActiveOrder` 的 afterSatisfied/beforeSatisfied 承担；行为矩阵 →
	// tests/test_render_graph_order.cppm。
	catalog.implementations.push_back(RgImplementationDesc{.id = "diagnostics.picking",
		.switchCost = RgSwitchCost::graph, .runtimeEditable = false,
		.providesPasses = {"picking"}, .providesAttachments = {"object_id"},
		.requiresResidency = {RgResidencyKey::pickingService}});
	catalog.implementations.push_back(RgImplementationDesc{.id = "diagnostics.highlight",
		.switchCost = RgSwitchCost::graph, .runtimeEditable = false,
		.after = {"diagnostics.picking"},
		.before = {"ssr", "velocity", "velocity_skinned", "aa.taa", "ao_apply", "water",
			"bloom", "vfx"},
		.providesPasses = {"highlight"}});
	// A3d-1：材质标定 debug 视图（diagnostics.lua 的 `material_debug` 字符串门）。独立 compute
	// pass + rgba16_sfloat storage 附件；门默认关 = 不进图 / 不建附件 / light.frag 一字不动。
	catalog.implementations.push_back(RgImplementationDesc{.id = "diagnostics.material_debug",
		.switchCost = RgSwitchCost::graph, .runtimeEditable = false,
		.providesPasses = {std::string{kMaterialDebugPassName}},
		.providesAttachments = {std::string{kMaterialDebugAttachmentName}}});
}

/**
 * 阶段 3B-2a/3B-2b-1/3B-2b-2b/3B-2b-2c/3B-2b-2d/阶段 4 切片 2：dev-only 训练图特性
 * （`upscale.train`）——双闸之一。只追加 loss+反向段（GT 上传 / loss / 固定顺序归约 /
 * rcas adjoint / pass7 adjoint replay / LR 转置 / pass6 图内 adjoint / pass5 4 旋钮
 * adjoint / dParams 固定顺序归约；`loss="l2_temporal"` 再加时域输入上传、
 * temporal dloss 与 prev-out history commit），不复制 8 pass 前向；要求 `aa.fsr` 生效且
 * 训练能力位 `upscaleTraining`（子系统声明 ∧ 训练模式激活）在场，否则 resolver 结构化拒绝。
 * provides 是两种形态（l2 = 9 pass/17 附件；l2_temporal = 16 pass/25 附件）的并集超集
 * （`verifyProvides` 只查产出 ⊆ 申报，多报不落图无害）。
 * 交付 `aa=fsr` 图不激活本特性 ⟹ 无任何训练节点/资源。
 */
void addTrainingImplementation(RgFeatureCatalog& catalog) {
	catalog.implementations.push_back(RgImplementationDesc{.id = "upscale.train",
		.switchCost = RgSwitchCost::graph,
		.requiresCapabilities = {RgCapabilityKey::fsrUpscaler,
			RgCapabilityKey::upscaleTraining},
		.requiresFeatures = {"aa.fsr"}, .after = {"aa.fsr"},
		.providesPasses = {std::string{kTrainingGtUploadState},
			std::string{kTrainingLossState}, std::string{kTrainingLossReduceState},
			std::string{kTrainingRcasAdjointState},
			std::string{kTrainingAccumAdjointState},
			std::string{kTrainingAccumLrAdjointState},
			std::string{kTrainingInstabilityAdjointState},
			std::string{kTrainingReactivityAdjointState},
			std::string{kTrainingDparamsReduceState},
			std::string{kTrainingPrevGtUploadState},
			std::string{kTrainingVelocityUploadState},
			std::string{kTrainingTemporalDlossState},
			std::string{kTrainingTemporalPrevOutClearState},
			std::string{kTrainingTemporalPrevOutAdjointState},
			std::string{kTrainingTemporalPrevOutFinalizeState},
			std::string{kTrainingPrevOutCommitPassName}},
		.providesAttachments = {std::string{kTrainingGtName},
			std::string{kTrainingDlossName}, std::string{kTrainingLossPartialName},
			std::string{kTrainingLossReadoutName}, std::string{kTrainingRcasDinputName},
			std::string{kTrainingDparamsPartialName},
			std::string{kTrainingAccumPartialName},
			std::string{kTrainingAccumDmaskLocalName},
			std::string{kTrainingAccumDlumaLocalName},
			std::string{kTrainingAccumDmaskName}, std::string{kTrainingAccumDlumaName},
			std::string{kTrainingReactivityPartialName},
			std::string{kTrainingDparamsReadoutName}, std::string{kTrainingGtBufferName},
			std::string{kTrainingLossScalarBufferName},
			std::string{kTrainingDparamsBufferName},
			std::string{kTrainingInstabilityDmaskName},
			std::string{kTrainingPrevOutName}, std::string{kTrainingPrevGtName},
			std::string{kTrainingVelocityName}, std::string{kTrainingTemporalDiffName},
			std::string{kTrainingPrevGtBufferName},
			std::string{kTrainingVelocityBufferName},
			std::string{kTrainingPrevOutDgradName},
			std::string{kTrainingPrevOutDgradAccumName}}});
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
	addDiImplementations(catalog);
	addDiagnosticImplementations(catalog);
	addMeshletCullImplementation(catalog);
	addTrainingImplementation(catalog);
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

}  // namespace Knodax