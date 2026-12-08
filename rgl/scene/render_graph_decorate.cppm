module render_graph:decorate;

import render_graph;
import scene_context;  // shadowPassName / shadowDrawSource（阴影 pass 名与段名的单一来源）
import scene_data;     // kActiveShadowCascades / kShadowMapSize  // clang 不给 partition 实现单元隐式 import 主接口——必须显式
import rlstd;

// 诊断装饰 pass（2026-09-29 自 render_graph_impl 拆出，解该文件 500 代码行红线）：
// picking / highlight 两个 pass 的"图装饰"——它们不参与正常渲染，只在
// `diagnostics.picking` 门开时由 main 装配层调用，往图里追加附件/pass。
// 契约（为何插在图中间、为何要改前一个 pass 的 storeOp）见 render_graph.cppm 接口注释。
//
// 纪律：装饰只认"角色"不认名字——depth 附件名从写它的 pass 反查（`priorDepthWriter`）、
// 场景色附件名从"写 swapchain 且采样它"的那个 pass 反查（`swapchainColorConsumerIndex`）。
// 🔴 两条判据为什么各是一个整体（含 2026-10-18 那个高亮破口）→ render_graph.cppm 的接口注释。
// 角色判据而非名字，故内建 deferred 图与自定义图（附件名
// scene_hdr / scene_rt 各不相同）都自动适用，无需为图形态写分支（forward 内建变体已随刀②.2 删除）。

namespace RGL {

namespace {

/** pass 是否写 depth（含 depthWrite 角色的输出）。 */
bool writesDepth(const RgPassDesc& pass) {
	return std::ranges::any_of(pass.outputs, [](const RgPassAttachment& o) {
		return o.usage == RgUsage::depthWrite;
	});
}

/**
 * 补丁目标 usage（**按名字定位**，与 `RgStoreOpPatch` 的红线一致）；找不到 = nullptr。
 * @param desc 图描述
 * @param patch 补丁（passName + attachment + usage 三元组定位）
 * @return 指向那条 output 的只读指针
 */
const RgPassAttachment* findUsage(const RgGraphDesc& desc, const RgStoreOpPatch& patch) {
	for (const auto& pass : desc.passes) {
		if (pass.name != patch.passName)
			continue;
		for (const auto& out : pass.outputs)
			if (out.attachment == patch.attachment && out.usage == patch.usage)
				return &out;
	}
	return nullptr;
}

// 本分区原来在匿名 namespace 里私有实现的四条图编辑原语（`priorDepthWriter` /
// `isColorAttachment` / `sampledColorName` / `swapchainColorConsumerIndex`）已收成一份：
// 声明在 `render_graph` 主接口（含全部论证），定义住 `:facts`（P1-d，2026-12-08）。
// 收口前它们与 `render_graph_feature_compiler:helpers` 里那一份**逐字同义而不同源**，
// 两份的漂移形态是"插入点整条挪位"，不是文案错。调用点不变（旧护栏
// `decoration_order_predicate_checks` 扫的就是本文件里"谁调锚点却没问次序判据"，已随链装饰器退场而
// 退役 → docs/风格检查规则.md §15.7；今天扫本文件的是 `production_decorator_checks`，只管入口名单）。
// `borrowDepthFromPriorWriter`（带副作用，不是判据）仍在 `:decorate_helpers`。

}  // namespace

/**
 * graphDecoratedTooLate 定义（契约见 render_graph.cppm 接口注释：**装饰次序判据的单一来源**）。
 *
 * 判据本体 = 「图里有没有那两枚**必须最后装饰**的 pass」，一条 `any_of`，不掺别的条件——
 * 所以链上任何装饰器都能无条件复用它：纯只读、零副作用、不吃锚点也不吃 depth，先问后插
 * 都不动图。🔴 **别把它当新效果的次序机制**：新链效果的次序由目录 `after/before` +
 * `checkAdoptionOrder` 判（行为矩阵 = `tests/test_render_graph_order.cppm`）。今天**生产路径只剩
 * `planHighlightDecoration` 一处调用它**（链上其余成员都不问它：velocity / ssr / taa 的次序已并进
 * 目录轨；ao_apply 走的是自己的「taa 在图里就跳过」互斥跳过、从来不调本函数，而它连同这处互斥
 * 已随 §7 T7b2b2 退场），它的生死随 **highlight** 的裁决（§7 T9）决定；旧的"豁免名单由本函数体
 * 反推"那套对账随链装饰器退场一起退役（→ docs/风格检查规则.md §15.7），不许在别处另抄一份
 * "谁是晚装饰器"。
 */
bool graphDecoratedTooLate(const RgGraphDesc& desc) {
	return std::ranges::any_of(desc.passes, [](const RgPassDesc& p) {
		return p.name == std::string{kTaaPassName} || p.name == std::string{kAoApplyPassName};
	});
}

/**
 * planHighlightDecoration 定义（契约见 render_graph.cppm 的 `RgHighlightPlan`）。
 *
 * 插入点与 depth 来源均按角色反查（见本文件头部纪律）；颜色写既有场景色附件（load 保留成片，
 * 高亮 alpha 混合叠加），插图末 = 落在 tonemap 之后、盖不到上屏内容，故必须插在消费 pass 之前。
 *
 * 🔴 **锚点 = 与 taa / ao_apply / ssr / velocity 的 plan 同一条共享判据** `swapchainColorConsumerIndex`
 *（「写 swapchain 且 sampleRead 色附件」）。此前用的是 `firstColorConsumerIndex`
 *（「首个 sampleRead 色附件」，**不要求写 swapchain**），那是 forward 图的形状——forward 里
 * 第一个色消费者恰好就是成片消费者。deferred 单路线下它先命中 **light**（`gbuffer_albedo` 是
 * offscreen，`isColorAttachment` 判 true）⟹ 高亮被插到 light 之前、把边缘光 alpha 混合进
 * **albedo G-buffer**（还发生在光照之前）。2026-10-18 实测：`tests/test_render_graph.cppm`
 * 那四条 highlight 用例喂的全是合成图（opaque 写 `scene` / tonemap 采 `scene` = forward 形状），
 * **真 deferred 图一次都没喂进这个装饰器**，所以破口静默存在。用例已补（组 8 末）。
 *
 * 次序契约同链上其他装饰器：`graphDecoratedTooLate` 为真（taa / ao_apply 已在图里）= 本装饰
 * 插到它们之后 ⟹ 写的是成片而 tonemap 读的是 taa_out ⟹ **高亮静默白画**。正确调用序
 *（main_impl 先高亮后链）下永不触发，触发即调用序被挪错。
 *
 * 跨 pass 补丁 = 前一个 depth 写者的 storeOp 改 store（否则自定义图的 transparent 段按
 * "depth 后续无人用"的优化声明 dontCare，高亮读到未定义内容；原 forward 图正是此形态，
 * 已随刀②.2 删除）。
 */
RgHighlightPlan planHighlightDecoration(const RgGraphDesc& desc) {
	RgHighlightPlan plan;
	if (graphDecoratedTooLate(desc))
		return plan;  // 装饰太晚（挪错调用序）：不适用，比插错位置好
	const auto consumeIdx = swapchainColorConsumerIndex(desc);
	if (!consumeIdx)
		return plan;  // 图形态不支持（无「写 swapchain 且采色」的 pass = 无成片可叠加，
	                  // 自定义 blit 上屏图正是此形态：transferRead 不是 sampleRead）
	const auto prior = priorDepthWriter(desc, *consumeIdx);
	if (!prior)
		return plan;  // 插入点前无人写 depth = 高亮会糊成一片，判不支持
	plan.applicable = true;
	// 插入点记成**名字**而不是下标：动态插拔会让下标漂移，而「排在谁之前」不会。
	plan.decl.insertBefore = desc.passes[*consumeIdx].name;
	// 写场景色（load 保留成片，alpha 混合叠加）+ depth（load；实际是否真写由 state_kit
	// highlightState 关掉，此处 depthWrite 是「渲染深度附件」的声明位）
	plan.decl.pass = RgPassDesc {
		.name = "highlight",
		.state = "highlight",
		.drawSource = "opaque",
		.outputs = {
			RgPassAttachment { .attachment = *sampledColorName(desc, desc.passes[*consumeIdx]),
				.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store },
			RgPassAttachment { .attachment = prior->second.attachment, .usage = RgUsage::depthWrite,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store }
		}
	};
	// ⚠ 只在**真的需要改**时才发补丁：内建 deferred 图里前驱本来就是 store，
	// 发一条 store→store 的补丁只会给撤回添一个「还原成什么」的悬案。原值**在这里**读、且只能
	// 在这里读——补丁落盘后就再也问不到「申报前它是什么」（见 RgStoreOpPatch::originalStoreOp）。
	if (prior->second.storeOp != RgStoreOp::store)
		plan.decl.patches.push_back(RgStoreOpPatch {
			.passName = desc.passes[prior->first].name,
			.attachment = prior->second.attachment,
			.usage = RgUsage::depthWrite,
			.newStoreOp = RgStoreOp::store,
			.originalStoreOp = prior->second.storeOp,
		});
	return plan;
}

/**
 * 落一条跨 pass 补丁到 desc。
 * @return 是否命中目标 usage（未命中 = 计划与图不符）
 */
bool applyOnePatch(RgGraphDesc& desc, const RgStoreOpPatch& patch) {
	for (auto& pass : desc.passes) {
		if (pass.name != patch.passName)
			continue;
		for (auto& out : pass.outputs)
			if (out.attachment == patch.attachment && out.usage == patch.usage) {
				out.storeOp = patch.newStoreOp;
				return true;
			}
	}
	return false;
}

/**
 * applyHighlightPlan 定义（契约见 render_graph.cppm 的 `RgHighlightPlan`）。
 *
 * 两道校验都是「图在算计划与落计划之间被人改过」的出声口，任一不过就**拒落且不动 desc**：
 *  1. `insertBefore` 必须仍是本 desc 的「写 swapchain 且采色」消费者（与 plan 同一锚点判据）；
 *  2. 每条补丁目标当前值必须 = 申报的 `originalStoreOp`。
 * 静默按过期计划落图 = 产出一张编译得过、语义却错（load 未定义内容）的图。
 */
bool applyHighlightPlan(RgGraphDesc& desc, const RgHighlightPlan& plan) {
	if (!plan.applicable)
		return false;
	const auto consumeIdx = swapchainColorConsumerIndex(desc);
	if (!consumeIdx || desc.passes[*consumeIdx].name != plan.decl.insertBefore)
		return false;
	// 补丁先核对再落（先核对全部，避免"改了一半"）
	for (const auto& patch : plan.decl.patches) {
		const auto* usage = findUsage(desc, patch);
		if (!usage || usage->storeOp != patch.originalStoreOp)
			return false;
	}
	desc.passes.insert(desc.passes.begin() + static_cast<long>(*consumeIdx), plan.decl.pass);
	// 目标存在性上面已逐条核对过 ⟹ 这里不可能落空（落空只可能是上面那条判据被改坏）
	for (const auto& patch : plan.decl.patches)
		applyOnePatch(desc, patch);
	return true;
}

/**
 * decoratePickingPass 定义（契约见 render_graph.cppm 接口注释）。depth 附件名从锚点
 * pass 的 depthWrite 输出取（不硬编码 "depth"，deferred/自定义图名同约定但零
 * 假设）；object_id clear 全零（VkClearValue union：float 0.0 与 uint32 0 同表示，
 * r32ui 下 float 默认值 {0.1,…} 会 reinterpret 成垃圾 id，必须显式零）。
 */
bool decoratePickingPass(RgGraphDesc& desc) {
	// 锚点 = 首个带 depth 输出的 opaque drawMesh pass（scene depth 已写 = picking 测深得可见层）
	// 下标式而非迭代器：本分区 GMF 为空，std::next 不在 rlstd 导出面内（不为它扩面）。
	size_t anchorIdx = desc.passes.size();
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].kind == RgPassKind::drawMesh && desc.passes[i].drawSource == "opaque"
			&& writesDepth(desc.passes[i])) {
			anchorIdx = i;
			break;
		}
	if (anchorIdx == desc.passes.size())
		return false;  // 图形态不支持（object-id pass 无 depth 可测）
	std::string depthAtt;
	for (const auto& out : desc.passes[anchorIdx].outputs)
		if (out.usage == RgUsage::depthWrite) {
			depthAtt = out.attachment;
			break;
		}
	desc.attachments.push_back(RgAttachmentDesc{
		.name = "object_id", .kind = RgAttachmentKind::offscreen, .format = "r32_uint"});
	desc.passes.insert(desc.passes.begin() + static_cast<long>(anchorIdx) + 1, RgPassDesc{
		.name = "picking", .state = "picking", .drawSource = "opaque",
		.outputs = {
			RgPassAttachment{.attachment = "object_id", .usage = RgUsage::colorWrite,
				.loadOp = RgLoadOp::clear, .storeOp = RgStoreOp::store,
				.clear = RgClearValue{{0.0f, 0.0f, 0.0f, 0.0f}, 1.0f}},
			RgPassAttachment{.attachment = depthAtt, .usage = RgUsage::depthWrite,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store}}});
	return true;
}

/**
 * decorateShadowPass 定义（契约见 render_graph.cppm 接口注释，含"当前段内零 draw、
 * 画面逐位不变"的诚实声明）。与 picking / highlight 两个装饰的关键差别：**不需要**
 * 按角色反查——阴影 pass 自为一体（自带专属深度附件），既不读既有拓扑也不借既有附件，
 * 故任何图形态（deferred / 自定义图）都直接适用，前插即可；也正因它没有任何
 * 「图形态不支持」的失败分支，返回类型是 void（债-129 S1c：原 `bool` 恒真、唯一生产
 * 调用点把返回值丢掉，留着会让 selfCheck 误以为自己在断一条真判据）。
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

// decorateAoApplyPass 已退场（2026-12-08，长程计划 §7 T7b2b2）：退场说明见本段尾。

// decorateRtgiTracePass 已搬进接口分区 `:decorate_rtgi`（2026-11-05 去噪链开工，纯搬移；
// 拆的判据 = 它锚 deferred light 而非成片消费者链，与本分区的链装饰器（taa / ao_apply 已退场）
// 职责不同轴）。
//
// 🔴 **P2-b（2026-12-08，长程计划 §7 T6）退场的三枚旧装饰器**：`decorateContactShadowPass` /
// `decoratePointShadowPass` / `applyRtaoChannel` 的定义与主接口声明都已删除。它们在 `rgl/` 内
// 早已零生产调用者（生产路径 = catalog + `featurePlanFunction` + `applyFeaturePlan`）：
//  - 接触阴影 ss / rt 档 → `planContactShadowSs` / `planContactShadowRt`（feature id
//    `contact_shadow.ss` / `contact_shadow.rt`，档差异 = 要不要 depth 那条 sampleRead）；
//  - 前向点光硬阴影 rt 档 → `planPointShadowRt`（feature id `point_shadows.rt`）；
//  - RTAO 通道 → `planRtao`（feature id `ao.rtao`，`replacePassIdentity` + `appendInput`）。
// 原先由返回值 `false` 表达的「图不支持」现在是带码的结构化拒绝（`missingAnchor` = 锚点
// pass 不在 / `missingRole` = G-buffer 契约不齐、没有 gbuffer_normal，**或 ss 档反查不到前驱
// depth 写者**）。最后那条与旧函数不同源（2026-12-08 裁决，长程计划 §2 不变量 5）：旧函数借不到
// 时引用规范名 `depth` 照插、判定交回 compile，可 ss 档连名字都没有 ⟹ 照插只是让图上少一条输入，
// compile 对它放行，「这张图接不了 ss 档」会被伪装成「接好了」。行为与拒绝面由
// `tests/test_render_graph.cppm`（形状 + 幂等 + 拒绝且不动图）与
// `tests/test_render_graph_feature_compiler.cppm`（目录入口）继续钉住。
//
// 🔴 **P2-c 第一半（2026-12-08，长程计划 §7 T7a）退场的链装饰器**：`decorateSsrPass` 的定义与
// 主接口声明都已删除（`rgl/` 内早已零生产调用者：装配层 = catalog + `featurePlanFunction` +
// `applyFeaturePlan` / `adoptFeature`）。SSR 现在只有一条来路 = feature id `ssr` → `planSsr`
// （`render_graph_feature_compiler_plans.cppm`）：两张附件 + trace/apply 两条 `insertPassBefore`
// + 一条 `redirectInput`（把成片消费者的色输入换成 `ssr_applied`）+ 一条 `patchStoreOp`。
// 原先三条跳过条件的去处，逐条对上：
//  ① 「图里已有 taa / ao_apply = 装饰太晚」→ **目录次序**：`aa.taa.after` 与 `ao_apply.after`
//    都含 `ssr` ⟹ `checkAdoptionOrder` 在 adopt 入口拦，拒绝码 `orderConflict`。🔴 plan 里
//    **没有**这条早退（S3c 的裁决：次序不住 plan），所以直接喂 `applyFeaturePlan` 时那张
//    "插到 taa 之后"的坏图**会落成功** —— 次序面只在 `adoptFeature` 入口钉得住（用例分两条入口，
//    别把它们当同一条判据）。
//  ② 「找不到成片消费者」→ `missingRole`（anchor = `sceneColor`）；
//  ③ 「G-buffer 契约表不齐」→ `missingRole`（anchor = `gbuffer`；判据本体与"查全表"的理由
//    都在 `rgGBufferContractHeld` 的接口注释，ssr 只是问者之一）。
// 深度那条同 velocity 的先例：按角色反查（`priorDepthWriter`）拿到名字**并**顺手发一条
// `patchStoreOp`；反查不到时引用规范名 `depth` 照插、判定交回 compile（债-129 S3-A 的契约，
// 一字未动）。行为面与拒绝面由 `tests/test_render_graph.cppm`（形状 + 图形态/次序拒绝 + 与
// taa/ao_apply 复合 + 缺 depth 交回 compile）与 `tests/test_render_graph_feature_compiler.cppm`
// （golden 形状 + 目录入口）继续钉住。
// 🔴 **P2-c 第二半（2026-12-08，长程计划 §7 T7b1）退场的链装饰器**：`decorateTaaPass` 的定义与
// 主接口声明都已删除（`rgl/` 内早已零生产调用者：装配层 = catalog + `adoptFeature("aa.taa")`）。
// TAA 现在只有一条来路 = feature id `aa.taa` → `planTaa`（`render_graph_feature_compiler_plans.cppm`）：
// 两条 `appendAttachment`（`taa_out` + 带 history 的 `taa_hist`）+ 一条 `insertPassBefore`
// （`taa`，插在成片消费者之前）+ 一条 `redirectInput`（消费者的色输入换成 `taa_out`）+ 一条
// `appendPass`（帧末 `taa_commit` blit）+ 一条 `patchStoreOp`（前驱 depth 写者）。原接口注释里
// 那份「三件套」契约（为何用两图 + 帧末 copy 而不是单图原地 = feedback loop；为何必须排在
// highlight 之后）逐条搬到 `planTaa` 的注释与目录的 `aa.taa.after`，没有随之消失。
// 原先由返回值 `false` 表达的「图里没有『写 swapchain 且采色』的 pass」现在是带码的结构化拒绝
// （`missingRole`，anchor = `sceneColor`），由 `tests/test_render_graph.cppm`（形状 + 图形态拒绝
// + AO 施加点 + 与 ssr/ao_apply 复合 + 缺 depth 交回 compile + 目录次序）与
// `tests/test_render_graph_feature_compiler.cppm`（真 deferred 图上的 golden 形状）继续钉住。
// 🔴 **P2-c 第三半（2026-12-08，长程计划 §7 T7b2b2）退场的最后一枚链装饰器**：`decorateAoApplyPass`
// 的定义与主接口声明都已删除（`rgl/` 内早已零生产调用者：装配层 = catalog +
// `featurePlanFunction("ao_apply")` + `applyFeaturePlan`），**同一批**已把它从
// `PRODUCTION_DECORATOR_ALLOWLIST` 划掉（不划 = 「名单落空」ERROR 当场红 → docs/风格检查规则.md §15.3）。
// AO 施加点现在只有一条来路 = feature id `ao_apply` → `planAoApply`
// （`render_graph_feature_compiler_plans.cppm`）：一条 `appendAttachment`（`ao_applied`）
// + 一条 `insertPassBefore`（`ao_apply`，插在成片消费者之前，输入序 = 色在前、ao 在后）
// + 一条 `redirectInput`（消费者的色输入换成 `ao_applied`）。**没有** `appendPass` = 没有帧末
// copy（本特性不跨帧，与 `planTaa` 的关键差别）。原两条跳过条件的去处，逐条对上：
//  ① 「图里已有 taa = 双施」→ 仍**住在 plan 本体**（`hasPass(kTaaPassName)`，拒绝码
//    `orderConflict` + anchor `aa.taa`）。🔴 这条与 ssr / velocity 的 ① **不是一回事**：那两枚
//    的「taa 已在图里」是**次序**（不住 plan，只在 `adoptFeature` 拦得到），本条是**互斥**
//    （AO 施加点只能有一个，与图里怎么排无关）⟹ 本条**两条入口都拦得到**（`applyPlanned` 与
//    `adoptForTest` 都给 `orderConflict`）。目录那半（`ao_apply.after`）钉的是 ssr / velocity
//    的次序，不重复承担这条互斥。
//  ② 「找不到『写 swapchain 且采色』的 pass」→ `missingRole`（anchor = `sceneColor`）。
// 缺 `ao` 附件**照插**、判定交回 `compileRenderGraph` 那条换契约（债-129 S3-A）一字未动：
// plan 同样不自查缺附件。行为面与拒绝面由 `tests/test_render_graph.cppm`（形状 + 互斥/锚点拒绝
// + 缺 ao 照插交 compile + 与 ssr/taa 复合 + late 图夹具）与
// `tests/test_render_graph_feature_compiler.cppm`（真 deferred 图上的 golden 形状）继续钉住。
//
// ⚠ 留在本分区的**共享原语**没有跟着退场：`graphDecoratedTooLate`（生产调用者今天只剩
// `planHighlightDecoration` 一处——链上其余成员都不问它，退场的那枚 ao_apply 用的也是自己的
// 互斥跳过；钉这条判据的旧护栏已换轨 → docs/风格检查规则.md §15.7，
// 入口名单 = `production_decorator_checks` 的 allowlist）、`swapchainColorConsumerIndex` /
// `priorDepthWriter`（`:facts` 定义）、
// `borrowDepthFromPriorWriter`（`:decorate_helpers`）——它们仍服务 rtgi / di / plans
// （ao_apply 与 taa 那份色锚点/storeOp 改写今天分别由 `planAoApply` 的 `insertPassBefore` +
// `redirectInput` 与 `planTaa` 的 `patchStoreOp` 表达），删它们 = 删别人的腿。

}  // namespace RGL
