module render_graph:decorate;

import render_graph;
import scene_context;  // shadowPassName / shadowDrawSource（阴影 pass 名与段名的单一来源）
import scene_data;     // kActiveShadowCascades / kShadowMapSize  // clang 不给 partition 实现单元隐式 import 主接口——必须显式
import rlstd;

// 本分区今天只剩 shadow base finalize（`decorateShadowPass`；T10 改名搬家）。
// highlight 的旧可逆配方（`planHighlightDecoration` / `applyHighlightPlan`）与装饰次序谓词
// `graphDecoratedTooLate` 已随 §7 T9c（2026-12-08）删除：highlight 现在只有一条来路 =
// `:plans_highlight` 的 `planDiagnosticsHighlight` 产出 ops、`compileFeatures` 落图，并从
// **已应用**的 plan 派生 `RgHighlightPlan`（`RgFeatureCompileResult::highlightPlan`，运行期
// 撤回吃它）。次序契约 = 目录 `after/before` + `checkAdoptionOrder` +
// `tests/test_render_graph_order.cppm`，不再有装饰器内联的次序早退。
// 旧配方的语义与 2026-10-18 高亮破口的历史 → `docs/渲染图装饰层级_讨论稿.md`、长程计划 §7 T9。

namespace RGL {

/**
 * decorateShadowPass 定义（契约见 render_graph.cppm 接口注释，含"当前段内零 draw、
 * 画面逐位不变"的诚实声明）。与已退场的链装饰器的关键差别：**不需要**按角色反查——
 * 阴影 pass 自为一体（自带专属深度附件），既不读既有拓扑也不借既有附件，故任何图形态
 * （deferred / 自定义图）都直接适用，前插即可；也正因它没有任何「图形态不支持」的失败
 * 分支，返回类型是 void（债-129 S1c：原 `bool` 恒真、唯一生产调用点把返回值丢掉，留着
 * 会让 selfCheck 误以为自己在断一条真判据）。
 */
void decorateShadowPass(RgGraphDesc& desc, uint32_t mapSize) {
	const uint32_t cols = shadowAtlasColumns(kActiveShadowCascades);
	const uint32_t tile = shadowTileSize(cols);
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kShadowMapName},
		.kind = RgAttachmentKind::depthOffscreen,
		.format = std::string{kShadowMapFormat},
		// 图集整幅 = 列数×mapSize（列数跟**生效级数**走，见 shadowAtlasColumns）。独立分辨率，与窗口解耦。
		// 为何不固定 2×2：图集整幅决定每块的实际分辨率，固定 2×2 意味着只用 1 级时
		// 白占 3/4 画布、阴影分辨率从 2048² 降到 1024²。切到更多级时整幅变 → 新图/新槽在启动期重建
		// （ensureShadowMapSlot 已在烘管线条目之前用同一公式算出同一尺寸 → 命中缓存，不重建）。
		.extent = {mapSize, mapSize},
	});
	// 图首插入 N 个 pass（一级一个），各渲染图集里自己那一块子矩形。插图首（不是图末）：
	// ① 阴影深度不依赖相机深度，放最前 barrier 链最短；② 天然先于所有要读它的 pass。
	for (uint32_t c = 0; c < kActiveShadowCascades; ++c) {
		// 每级都 loadOp = clear：**动态渲染的 clear 只作用于本 pass 的 renderArea**
		// （= 自己的分块子矩形，见 RgPassDesc::viewport 注），分块互不重叠 → 清不到别级。
		// 若误按"clear 会洗掉整幅"只清级 0（2026-09-29 4 级首测即此坑），块 1..N 永不初始化
		// → 采到未定义深度（实测 ≈0 → 全判影，画面整幅加深 60% 像素）。清值 1.0 = 无遮挡。
		desc.passes.insert(desc.passes.begin() + static_cast<long>(c), RgPassDesc{
			.name = std::string{shadowPassName()} + (c == 0 ? "" : std::to_string(c)),
			.kind = RgPassKind::drawMesh,
			.state = "shadow",
			.drawSource = shadowDrawSource(c),
			.viewport = shadowTile(c, tile, cols),
			.outputs = {RgPassAttachment{.attachment = std::string{kShadowMapName},
				.usage = RgUsage::depthWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
		});
	}
	// 消费方声明：把阴影图作为 sampleRead 输入接到**光照 pass**。不接的话编译器不会为它生成
	// DSAO → ShaderReadOnly 的布局转换，采样端就会报 VVL。按 state 而不是按 pass 名：原 forward
	// 图的光照在 opaque/transparent 段（该图已随刀②.2 删除，词表条目保留），deferred 图的光照在
	// light pass（state="light"）——三个 state 名在任何图里都是语义角色（自定义图可在 opaque 段光照）。
	static constexpr std::array<std::string_view, 3> kShadowLitStates{"opaque", "transparent", "light"};
	for (auto& pass : desc.passes)
		if (std::ranges::any_of(kShadowLitStates, [&](std::string_view s) { return pass.state == s; }))
			pass.inputs.push_back(RgPassAttachment{.attachment = std::string{kShadowMapName},
				.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store});
}

// ── 已退场的装饰器（逐条留指针，别在别处另抄一份"谁还在"）──────────────────────────

// decorateAoApplyPass 已退场（2026-12-08，长程计划 §7 T7b2b2）。
// decorateRtgiTracePass 已搬进接口分区 `:decorate_rtgi`（2026-11-05 去噪链开工，纯搬移；
// 拆的判据 = 它锚 deferred light 而非成片消费者链，与链装饰器职责不同轴）。
// 🔴 **P2-b（§7 T6）退场的三枚**：`decorateContactShadowPass` / `decoratePointShadowPass` /
// `applyRtaoChannel`。生产路径 = catalog + `featurePlanFunction` + `applyFeaturePlan`：
//  - 接触阴影 ss / rt 档 → `planContactShadowSs` / `planContactShadowRt`（`contact_shadow.ss` /
//    `contact_shadow.rt`）；
//  - 前向点光硬阴影 rt 档 → `planPointShadowRt`（`point_shadows.rt`）；
//  - RTAO 通道 → `planRtao`（`ao.rtao`，`replacePassIdentity` + `appendInput`）。
// 原先由返回值 `false` 表达的「图不支持」现在是带码的结构化拒绝（`missingAnchor` /
// `missingRole`）。行为与拒绝面由 `tests/test_render_graph.cppm` 与
// `tests/test_render_graph_feature_compiler.cppm` 继续钉住。
// 🔴 **P2-c（§7 T7a / T7b1 / T7b2b2）退场的链装饰器**：`decorateSsrPass` / `decorateTaaPass` /
// `decorateAoApplyPass`。今天链上效果只有一条来路 = feature id → plan（`planSsr` / `planTaa` /
// `planAoApply`，`render_graph_feature_compiler_plans.cppm`）+ `applyFeaturePlan` / `adoptFeature`。
// 原接口注释里的形状契约（ssr 两附件 + trace/apply + 换色输入 + depth 补丁；taa 两图 + 帧末
// commit + 换色输入；ao_apply 一附件 + 施加 + 换色输入）逐条搬进了对应 plan 的注释。
// 原「装饰太晚」的次序早退 → 目录 `after`/`before` + `checkAdoptionOrder`（拒绝码
// `orderConflict`，行为矩阵 = `tests/test_render_graph_order.cppm`）；ao_apply 的「taa 在图里」
// 是**互斥**、仍住在 `planAoApply` 本体。原「找不到成片消费者」→ `missingRole`（anchor
// `sceneColor`）。
// 🔴 **P2-d（§7 T8）退场的最后一枚**：`decoratePickingPass`。拾取现在只有一条来路 =
// `diagnostics.picking` → `planDiagnosticsPicking`（`render_graph_feature_compiler_plans_picking.cppm`）：
// 一条 `appendAttachment`（object_id，r32_uint）+ 一条 `insertPassAfter`（锚点 = 首个
// `drawSource=="opaque"` 且带 depthWrite 输出的 drawMesh pass），两张输出（object_id clear
// **四个分量全零** + 借来的 depth load/store）。
// ⚠ 共享原语没有跟着退场：`swapchainColorConsumerIndex` / `sampledColorName` /
// `priorDepthWriter` / `isColorAttachment`（`:facts` 定义）仍服务 `:plans` + `:plans_highlight`
// 与 `:decorate_rtgi` / `:decorate_di`；`borrowDepthFromPriorWriter`（`:decorate_helpers`）
// 服务那两枚 RTGI/DI 装饰。问者数 = `render_graph_facts.cppm` 段头（现算，别凭记忆）。
// `graphDecoratedTooLate` 已随 T9c 删除；次序契约见本文件头部。

}  // namespace RGL
