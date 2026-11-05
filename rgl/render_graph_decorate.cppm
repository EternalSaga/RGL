module render_graph:decorate;

import render_graph;
import pass_vocabulary;  // kDeferredLightState（rtgi_trace 的锚点判据，与 :facts/:impl 同源）
import scene_context;  // shadowPassName / shadowDrawSource（阴影 pass 名与段名的单一来源）
import scene_data;     // kActiveShadowCascades / kShadowMapSize  // clang 不给 partition 实现单元隐式 import 主接口——必须显式
import rlstd;

// 诊断装饰 pass（2026-09-29 自 render_graph_impl 拆出，解该文件 500 代码行红线）：
// picking / highlight 两个 pass 的"图装饰"——它们不参与正常渲染，只在
// `diagnostics.picking` 门开时由 main 装配层调用，往图里追加附件/pass。
// 契约（为何插在图中间、为何要改前一个 pass 的 storeOp）见 render_graph.cppm 接口注释。
//
// 纪律：装饰只认"角色"不认名字——depth 附件名从写它的 pass 反查、场景色附件名从
// **写 swapchain 且采样它**的那个 pass 反查（🔴 两条必须一起用：deferred 图里"首个采样色附件的
// pass"是 light，它采的是 G-buffer 不是成片——只写后半句就是 2026-10-18 修掉的那个高亮破口，
// 见 planHighlightDecoration）。角色判据而非名字，故内建 deferred 图与自定义图（附件名
// scene_hdr / scene_rt 各不相同）都自动适用，无需为图形态写分支（forward 内建变体已随刀②.2 删除）。

namespace RGL {

namespace {

/**
 * 按名查附件是否算"色附件"（本判据的语义 = **不是主深度图**，不是"aspect 是颜色面"：
 * depthOffscreen（阴影图那类）在这里按色处理，既有语义见 tests/test_render_graph.cppm
 * 「highlight 装饰：采样深度的全屏 pass（ao 形态）不算色消费者」的精确语义注记。
 * 名不在表内 = 未知，按色处理（原语义，未改）。
 *
 * 🔴 为什么写成穷尽 switch 而不是 `kind != depth`：本判据**没有上游穷尽闸门**——它能
 * 到达任何 `sampleRead` 输入（`validatePassRef` 只 gate `depthWrite`，读角色不限 kind），
 * 所以第五个 kind 会静默被判成"色附件"，把 `sampledColorName` 找到的"首个色消费者"
 * 换成那个附件 ⟹ 高亮/TAA/velocity 三个装饰器的插入点一起挪位（图形态错，不是文案错）。
 * 与 `aspectOf` 那一族同一条理由：穷尽 switch 把"这一档算不算色"变成编译期必答。
 */
bool isColorAttachment(const RgGraphDesc& desc, const std::string& name) {
	const auto it = std::ranges::find_if(desc.attachments,
		[&name](const RgAttachmentDesc& a) { return a.name == name; });
	if (it == desc.attachments.end())
		return true;  // 名不在表内 = 未知，按色处理（原语义）
	switch (it->kind) {
		case RgAttachmentKind::swapchain: return true;
		case RgAttachmentKind::depth: return false;  // 主深度图必须排除（撞名史见上）
		case RgAttachmentKind::offscreen: return true;
		case RgAttachmentKind::depthOffscreen: return true;  // 阴影图按色（既有语义，未改）
		// buffer 档**不是**色附件。这里判 false 的实际作用比"分类正确"更具体：本判据的下游是
		// `sampledColorName`，它只扫 `sampleRead` 输入，而 buffer 只能被 storage* 引用
		// （`validatePassRef` 那条双向规则），所以严格说走不到这里——但"走不到"是**另一处**
		// 判据给的保证，本函数不许依赖它（装饰器跑在 compile 之前，那时那条规则还没执行）。
		// 判 true 的静默后果正是 §7.16 表里那一行：高亮 / TAA / velocity 三个装饰器的插入点一起挪位。
		case RgAttachmentKind::buffer: return false;
	}
	return true;  // 不可达（穷尽），消 -Wreturn-type
}

/** pass 是否写 depth（含 depthWrite 角色的输出）。 */
bool writesDepth(const RgPassDesc& pass) {
	return std::ranges::any_of(pass.outputs, [](const RgPassAttachment& o) {
		return o.usage == RgUsage::depthWrite;
	});
}

/**
 * pass 的 sampleRead 输入里**首个色附件**的名字（无则 nullopt）。
 * 必须排除 depth：ao pass（Phase 11 批 11.4）也以 sampleRead 读 depth，若只看 usage
 * 会把它误当成"消费成片"的点 → 高亮的 colorAtt 与 depthAtt 撞名 → 编译期报
 * "references attachment 'depth' more than once"。
 */
std::optional<std::string> sampledColorName(const RgGraphDesc& desc, const RgPassDesc& pass) {
	for (const auto& in : pass.inputs)
		if (in.usage == RgUsage::sampleRead && isColorAttachment(desc, in.attachment))
			return in.attachment;
	return std::nullopt;
}

/**
 * 「**写 swapchain 且** sampleRead 色附件」的 pass 下标（两条路线都是 tonemap）。
 *
 * 批 14.4 自 `decorateTaaPass` 抽出为**共享锚点判据**（taa 与 velocity 两个装饰器认同一个
 * 消费者；各写一份必然漂移）。刻意要求"写 swapchain"：自定义 blit 上屏图用 blit 上屏
 * （transferRead 不是 sampleRead）⟹ 返回 nullopt，两个装饰器都自动不参与该图形态。
 */
std::optional<size_t> swapchainColorConsumerIndex(const RgGraphDesc& desc) {
	const auto swapIt = std::ranges::find(desc.attachments, RgAttachmentKind::swapchain,
		&RgAttachmentDesc::kind);
	if (swapIt == desc.attachments.end())
		return std::nullopt;
	for (size_t i = 0; i < desc.passes.size(); ++i) {
		const auto& p = desc.passes[i];
		const bool writesSwapchain = std::ranges::any_of(p.outputs,
			[&](const RgPassAttachment& o) { return o.attachment == swapIt->name; });
		if (writesSwapchain && sampledColorName(desc, p))
			return i;
	}
	return std::nullopt;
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

/**
 * 插入点之前**最后一个写 depth 的 pass**（纯查询版，B2-5）。
 *
 * 为什么从 `borrowDepthFromPriorWriter`（边查边改）拆成纯查询：B2-5 起「改前驱 storeOp」这件事
 * 要能被**记录 + 还原**（撤 pass 时必须还原成原值），于是补丁得先算成数据（`RgStoreOpPatch`）
 * 再由 apply 落盘 —— 边查边改的函数产不出「原值是什么」这条信息。
 *
 * @return {pass 下标, 那条 depthWrite 输出}；插入点之前无人写 depth 时 nullopt
 *         （高亮会糊成一片，判不支持）
 */
std::optional<std::pair<size_t, RgPassAttachment>> priorDepthWriter(const RgGraphDesc& desc,
	size_t insertIdx) {
	for (size_t i = insertIdx; i-- > 0;) {
		for (const auto& out : desc.passes[i].outputs) {
			if (out.usage != RgUsage::depthWrite)
				continue;
			return std::pair { i, out };
		}
	}
	return std::nullopt;
}

/**
 * 上面那条的「边查边改」版：查到就顺手把它的 storeOp 改成 store 并返回附件名。
 *
 * B2-5 起 highlight 不再走它（要走纯查询 + 可还原的补丁），但 taa / ssr / velocity 三个装饰器
 * 仍在用——它们没有「撤回」这一档（一次性启动期装饰），保留原形态即可。
 */
std::optional<std::string> borrowDepthFromPriorWriter(RgGraphDesc& desc, size_t insertIdx) {
	const auto prior = priorDepthWriter(desc, insertIdx);
	if (!prior)
		return std::nullopt;
	for (auto& out : desc.passes[prior->first].outputs)
		if (out.usage == RgUsage::depthWrite && out.attachment == prior->second.attachment) {
			out.storeOp = RgStoreOp::store;  // 装饰的一部分；门关 = 不调用 = 图逐位同
			break;
		}
	return prior->second.attachment;
}

}  // namespace

/**
 * graphDecoratedTooLate 定义（契约见 render_graph.cppm 接口注释：**装饰次序判据的单一来源**）。
 *
 * 判据本体 = 「图里有没有那两枚**必须最后装饰**的 pass」，一条 `any_of`，不掺别的条件——
 * 所以链上任何装饰器都能无条件复用它：纯只读、零副作用、不吃锚点也不吃 depth，先问后插
 * 都不动图。🔴 新增"必须排在 taa / ao_apply 之前"的装饰器时，**只改这一处**（加它要拒绝的
 * pass 名），豁免面由 source_checks 的 `decoration_order_predicate_checks` 从本函数体反推，
 * 不需要也不许在别处登记"谁是晚装饰器"。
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
 * 🔴 **锚点 = 与 taa / ao_apply / ssr / velocity 同一条共享判据** `swapchainColorConsumerIndex`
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

/**
 * decorateTaaPass 定义（契约见 render_graph.cppm 接口注释：三件套 = 两附件 +
 * taa pass + 帧末 commit blit；消费者输入改写的角色反查纪律同 picking / highlight）。
 */
bool decorateTaaPass(RgGraphDesc& desc) {
	// 锚点 = 「写 swapchain 且 sampleRead 色附件」的 pass（两条路线都是 tonemap）；
	// 判据自批 14.4 起与 velocity 装饰器共享（见 swapchainColorConsumerIndex）。
	const auto consumerIdx = swapchainColorConsumerIndex(desc);
	if (!consumerIdx)
		return false;
	auto colorAtt = sampledColorName(desc, desc.passes[*consumerIdx]);  // 上一步已保证有值
	auto depthAtt = borrowDepthFromPriorWriter(desc, *consumerIdx);
	// 🔴 债-129 S3-A：这里原来有一条 `if (!depthAtt) return false;` 的自我审查——删了。
	//    没有前驱 depth 写者时引用规范名，把判定交回 compile：图里没这张附件 →
	//    `references unknown attachment 'depth'`；有附件但插入点之前没人写 → 「读前置」拒。
	//    两种都是**正确的硬失败**（旧行为是 warn + 该能力静默不生效 = 本债的病）。
	// ⚠ 残余：若图把深度附件起了别的名字（如 `g_depth`）**且**写者在插入点之后，报错会点名
	//    `depth` 而非 `g_depth`——消息不如「read before write」精确，但拒得对。
	//    按 usage 查到的名字仍然优先（上面那行），所以内建图与「改名但写者在前」的图**行为不变**。
	const std::string depthName = depthAtt.value_or(std::string{kDepthName});

	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kTaaOutName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kTaaFormat}});
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kTaaHistName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kTaaFormat},
		// 跨帧历史：本帧首手读它拿上一帧结果（读前置豁免 + 帧首 barrier src 提档，
		// 语义见 RgAttachmentDesc::history）。本附件由帧末 taa_commit 写入 →
		// 「必须被写」的编译期校验亦成立。
		.history = true});

	RgPassDesc taaPass{
		.name = std::string{kTaaPassName}, .kind = RgPassKind::drawLight, .state = "taa",
		.outputs = {RgPassAttachment{.attachment = std::string{kTaaOutName},
			.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear, .storeOp = RgStoreOp::store}},
		// 输入序 = barrier 发射序：先成片与深度（本帧刚写），再 AO（本帧 ao pass 刚写），
		// 最后历史（帧首跨帧读）
		.inputs = {
			RgPassAttachment{.attachment = *colorAtt, .usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead}}};
	// 批 13.6：AO 施加点搬进 taa pass ⟹ 本 pass 现在**采样** ao 附件，必须声明 sampleRead
	// 输入——否则编译器不为它生成 ColorAttachmentOptimal → ShaderReadOnly 的布局转换，
	// 采样端直接报 VVL（同 decorateShadowPass 里阴影图那条教训）。
	// ⚠ 位置在**色输入之后**：`sampledColorName` 取「首个 sampleRead 色附件」，而 AO 也是
	//   色附件——排在前面会让 highlight / taa 两处装饰把 AO 误认成场景色。
	// 按附件**存在性**判（无 ao pass 的图形态零假设跳过），不假设变体。
	for (const auto& att : desc.attachments)
		if (att.name == std::string{kAoName}) {
			taaPass.inputs.push_back(
				RgPassAttachment{.attachment = att.name, .usage = RgUsage::sampleRead});
			break;
		}
	taaPass.inputs.push_back(RgPassAttachment{
		.attachment = std::string{kTaaHistName}, .usage = RgUsage::sampleRead});
	desc.passes.insert(desc.passes.begin() + static_cast<long>(*consumerIdx), std::move(taaPass));

	// 消费者的色输入换成时域结果（taa_out）——tonemap 因此吃 TAA 输出而非原始成片
	for (auto& in : desc.passes[*consumerIdx + 1].inputs)
		if (in.attachment == *colorAtt && in.usage == RgUsage::sampleRead) {
			in.attachment = std::string{kTaaOutName};
			break;
		}

	// 帧末：taa_out → taa_hist 整幅拷贝（历史提交）。放图末使本帧所有对 taa_out 的读
	// （= tonemap）先于提交完成；下一帧的跨帧读由 history 帧首 barrier 建立依赖。
	desc.passes.push_back(RgPassDesc{
		.name = std::string{kTaaCommitPassName}, .kind = RgPassKind::blit,
		.outputs = {RgPassAttachment{.attachment = std::string{kTaaHistName},
			.usage = RgUsage::transferWrite}},
		.inputs = {RgPassAttachment{.attachment = std::string{kTaaOutName},
			.usage = RgUsage::transferRead}}});
	return true;
}

/**
 * decorateAoApplyPass 定义（契约见 render_graph.cppm 接口注释：次序契约 + 互斥跳过）。
 *
 * 🔴 债-129 S3-A 起本函数只剩**一条**自我审查（「taa 在图里 = AO 施加点已被它占」= 互斥）；
 *    原第二条「图里没有 ao 附件」已删（理由见函数体内注释）。接口注释里那份「跳过条件
 *    （两条）」的编号清单已同步成现行形态（2026-10-16 收账）。
 */
bool decorateAoApplyPass(RgGraphDesc& desc) {
	// 互斥跳过：taa pass 在图里 ⟹ AO 施加点已经在那儿了（批 13.6），插本 pass = 双施。
	for (const auto& p : desc.passes)
		if (p.name == std::string{kTaaPassName})
			return false;
	// 锚点 = 「写 swapchain 且 sampleRead 色附件」的 pass（与 taa / velocity 同一个）。
	const auto consumerIdx = swapchainColorConsumerIndex(desc);
	if (!consumerIdx)
		return false;
	auto colorAtt = sampledColorName(desc, desc.passes[*consumerIdx]);  // 上一步已保证有值
	// 🔴 债-129 S3-A：这里原来有一条「图里没有 ao 附件就跳过」（`hasAo`）的自我审查——删了。
	//    本装饰器引用的本来就是常量名 kAoName，图里没这张附件 ⟹ 交回 compile 报
	//    `references unknown attachment 'ao'`（**正确的硬失败**）。旧行为是 warn + AO 施加
	//    点静默退回 tonemap 内 = 本债的病；而「怕装饰出引用不存在附件的 pass 所以先 skip」
	//    恰恰把我们要的编译期错误给藏掉了（§项目哲学 4：让错的东西编不过 > 让错的东西被看见）。
	//    内建 deferred 图**无条件**声明 ao（render_graph_builtin.cppm；forward 图同刀已删），
	//    自定义 blit 上屏图走不到这里（上面锚点判据先 false）⟹ 出厂形态逐位不变。

	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kAoAppliedName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kAoAppliedFormat}});

	RgPassDesc pass{
		.name = std::string{kAoApplyPassName}, .kind = RgPassKind::drawLight,
		.state = std::string{kAoApplyPassName},
		.outputs = {RgPassAttachment{.attachment = std::string{kAoAppliedName},
			.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear, .storeOp = RgStoreOp::store}},
		// 输入序 = barrier 发射序：先成片（本帧刚写）、再 AO（ao pass 刚写）。
		// ⚠ 色必须排在 ao **之前**：`sampledColorName` 取「首个 sampleRead 色附件」，而 ao
		//   也是色附件——排在前面会让后续装饰把 AO 误认成场景色（decorateTaaPass 同条纪律）。
		.inputs = {
			RgPassAttachment{.attachment = *colorAtt, .usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kAoName}, .usage = RgUsage::sampleRead}}};
	desc.passes.insert(desc.passes.begin() + static_cast<long>(*consumerIdx), std::move(pass));

	// 消费者的色输入换成 AO-后的成片（tonemap 因此不再自己乘 AO，见 scene data 施加点标志）。
	for (auto& in : desc.passes[*consumerIdx + 1].inputs)
		if (in.attachment == *colorAtt && in.usage == RgUsage::sampleRead) {
			in.attachment = std::string{kAoAppliedName};
			break;
		}
	return true;
}

/**
 * decorateVelocityPass 定义（契约见 render_graph.cppm 接口注释）：一个附件 + 一个全屏 pass，
 * 无历史、无 commit、不改任何消费者的输入——**纯增量**，这是"门关 = 图逐位不变"能结构性
 * 成立的原因（门关 = 不调本函数 = 图里根本没有这个 pass，而不是"有但旁路"）。
 *
 * 与 taa 装饰的三处差别（照抄 taa 会错的地方）：
 *  - **不改消费者输入**：taa 要把 tonemap 的色输入换成 taa_out；速度场没有下游（14.5 才接
 *    FSR），换输入 = 凭空改交付路径。
 *  - **不采色附件**：只 sampleRead depth。⟹ `sampledColorName` 对本 pass 返回 nullopt，
 *    不会被 highlight / taa 的锚点搜索误认成"消费成片的点"（`decorateTaaPass` 里那条
 *    「AO 也是色附件，排在 inputs 前面会误认」的教训在此不适用，但**新增色输入时必须重查**）。
 *  - **无 history 附件**：速度场每帧全量重算，不跨帧携带状态。
 */
bool decorateVelocityPass(RgGraphDesc& desc) {
	// 跳过条件 1 = **装饰太晚**（债-129 S3）：taa / ao_apply 已在图里 ⟹ main_impl 的「velocity
	// 先于它们装饰」调用序被人挪错。判据与 decorateSsrPass **同一份实现**（graphDecoratedTooLate，
	// 单一来源），这里只问它。挪错的症状 = 本 pass 夹在它们与 tonemap 之间、**吃不到时域滤波**，
	// 而图 compile 照样过、无 hazard、无 warning、画面静默错——本条把它变成可观测失败。
	// 🔴 正确调用序下**永不触发**（实测 velocity 在 taa / ao_apply 之前）⟹ 出厂形态逐位不变。
	// ⚠ **两半的可达性不同**（2026-10-17 实测，别照抄旧论证）：`aa` 是三态互斥键，而
	//   velocityField 只在 aa="fsr" 时置真（runtime_config_impl.cppm 全项目唯一置重点）⟹
	//   **velocity 与 taa 根本不可能同时在图里**，"velocity 挪到 taa 之后"今天配不出来（把
	//   main_impl 那两个调用对调 = 启动照过、图逐位不变，实测）。真正可达的挪错是
	//   **velocity 挪到 ao_apply 之后**（aa="fsr" 同时开 velocity 与 ao_apply）——变异红线 A
	//   实测它拒启动。taa 那一半因此是**防御性**的：velocity_field 键撤并（S2.5-C）之前它可达，
	//   将来谁把它重新独立出来就重新可达；而共用判据本来就要同时拒两枚（ssr 需要），
	//   velocity 吃共用判据顺手拿到，不需要也不应该为它单开一条只查 ao_apply 的判据。
	if (graphDecoratedTooLate(desc))
		return false;
	// 跳过条件 2 = 找不到锚点（与 taa / ssr / ao_apply 同一个共享判据）。
	const auto consumerIdx = swapchainColorConsumerIndex(desc);
	if (!consumerIdx)
		return false;  // 自定义 blit 上屏图：无"写 swapchain 且采色"的 pass
	// depth 附件名从"插入点之前最后一个写 depth 的 pass"反查（不硬编码 "depth"，内建两图与
	// 自定义图自动适用），并顺手把它的 storeOp 修成 store——否则自定义图的 depth 按"后续
	// 无人用"声明 dontCare，本 pass 读到未定义内容，且编译期"后续使用的写必须 store"校验
	// 会直接失败（同 ao 批 11.4 那条教训，见 configs/render_graph.lua:57 的硬警告）。
	auto depthAtt = borrowDepthFromPriorWriter(desc, *consumerIdx);
	// 🔴 债-129 S3-A：这里原来有一条 `if (!depthAtt) return false;`（插入点之前无人写 depth
	//    = 速度场无从算起）的自我审查——删了。没有前驱 depth 写者时引用规范名，把判定交回
	//    compile：图里没这张附件 → `references unknown attachment 'depth'`；有附件但插入点
	//    之前没人写 → 「读前置」拒。两种都是**正确的硬失败**（旧行为是 warn + 无速度场）。
	// ⚠ 残余与「按 usage 查到的名字优先」同 decorateTaaPass，那边注释为准。
	const std::string depthName = depthAtt.value_or(std::string{kDepthName});

	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kVelocityName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kVelocityFormat}});
	desc.passes.insert(desc.passes.begin() + static_cast<long>(*consumerIdx), RgPassDesc{
		.name = std::string{kVelocityPassName}, .kind = RgPassKind::drawLight,
		.state = "velocity",
		.outputs = {RgPassAttachment{.attachment = std::string{kVelocityName},
			.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear, .storeOp = RgStoreOp::store}},
		.inputs = {RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead}}});
	return true;
}

/**
 * decorateSsrPass 定义（契约见 render_graph.cppm 接口注释：次序契约 + 跳过条件）。
 *
 * 🔴 债-129 S3-A：原「跳过条件 4 = 借不到可 store 的 depth」已删（现剩三条：时序互斥、
 *    锚点、G-buffer 契约表）。接口注释里那份「跳过条件（四条）」编号清单已同步（2026-10-16
 *    收账），条件 3 那条与 S3-A 口径相反的理由也一并改写成了独立成立的那条。
 *
 * 批 15.3 子步 B = **双 pass**（trace 半分辨率 march + apply 全分辨率模糊加法；拆分论证 →
 * shaders/ssr_trace.frag.slang 文件头）。形状 = decorateAoApplyPass 的同构三件套的加倍版：
 * 两附件 + 两全屏 pass + 换消费者色输入，三条纪律逐字继承：outputs = colorWrite + clear +
 * store；色输入排 inputs 首位（`sampledColorName` 取「首个 sampleRead 色附件」，别的色附件
 * 排前面会让后续装饰器认错场景色——本装饰的输入里共有五个色附件（gbuffer_* 四通道 +
 * ssr_trace），这条纪律比 ao_apply 更易被破，由单测逐位钉输入序）；插入用 `begin() +
 * consumerIdx`、换消费者输入用 `consumerIdx + 2`（插入了两个 pass）。
 * trace 先插、apply 后插（apply 采 trace 的输出，图序 = 执行序）。
 */
bool decorateSsrPass(RgGraphDesc& desc) {
	// 跳过条件 1 = **装饰太晚**（taa / ao_apply 已在图里 ⟹ main_impl 的「SSR 先于它们装饰」
	// 调用序被人挪错）。这条把那条调用顺序不变量变成**结构性**的，三件事必须写清：
	//  ① 挪错的症状从「SSR 静默建在时域滤波之后」变成「SSR 静默消失」——前者图仍自洽
	//    （能编译、无 hazard、无 warning，只是抖动网格不匹配且 SSR 不被滤波），图/布局/
	//    像素三个层面都无异常，单测与冒烟全绿抓不到（缺口 2，phase15_plan §3.2）；后者
	//    可被观测（tools/smoke.py --ssr 的双向核对看见能力段 ssr_applied/ssr_trace 附件
	//    消失即 FAIL；启动日志的 RT 行给人读，不是判据——能力观测批 2）。
	//  ② 端到端兜底 = 真 shader 落地后 `aa=taa` 档 SSR 开/关差分必须不同（那条判据由主
	//    agent 在 15.1 后半验收执行，护栏设计 → phase15_plan §3.2 缺口 1/2）。
	//  ③ 与 decorateAoApplyPass 的「taa 在图里就跳过」**语义不同**：那条是**互斥**（AO
	//    施加点只能有一个），本条是**时序**（SSR 与 TAA 串联而非互斥——正确调用序下
	//    taa/ao_apply 必然还没进图，本条不改变任何正确顺序的行为，只把「顺序错」变成
	//    可观测失败）。别把两条读成同一种东西。
	//  ④ 判据本体自**债-129 S3** 起抽成 render_graph 的导出谓词 `graphDecoratedTooLate`，与
	//    `decorateVelocityPass` **同吃这一份**（两份同构循环 = 两个真相源 = 本债反复登记的
	//    反模式）；抽取是**纯的**——拒绝条件仍是「图里已有 taa 或 ao_apply」，一字未动。
	if (graphDecoratedTooLate(desc))
		return false;
	// 跳过条件 2 = 找不到「写 swapchain 且 sampleRead 色附件」的锚点（与 taa / velocity /
	// ao_apply 同一个共享判据）；自定义 blit 上屏图用 blit 上屏（transferRead ≠ sampleRead）。
	const auto consumerIdx = swapchainColorConsumerIndex(desc);
	if (!consumerIdx)
		return false;
	auto colorAtt = sampledColorName(desc, desc.passes[*consumerIdx]);  // 上一步已保证有值
	// 跳过条件 3 = **SSR 的 deferred-only 边界**（当年 D1 对等豁免拍板 forward 不跟，出处
	// `docs/phase15_plan.md` §0.1；forward 已随刀②.2 删除，这条边界现在是唯一形态）。判据 =
	// 「图里**逐一**有 kGBufferAttachments 契约表的全部
	// 通道」，不再是前半的「有 position 即可」。
	// 🔴 查**全表**而非只查 trace 真正引用的那四个，唯一站得住的理由是「表就是契约」：缺任何
	//    一通道 = 这张图**不是 deferredRenderGraphDesc 产出的那张**，本装饰就不该往上贴。
	//    `emissive` 虽不被任何 pass 采样，也是契约表成员，存在性上不豁免 —— 而正因为它不被引用，
	//    缺了它 `compileRenderGraph` **照样放行**，所以这条**不是**在防编译错误。
	// ⚠ 与债-129 S3-A 删掉的四条 A 类 skip **不同类**：本条拦的是「compile 放过的不完整契约」，
	//    不是「compile 会拒的形态」。旧文案在这里写的理由是「半张契约表会装饰出引用不存在附件的
	//    pass（编译期「未知附件」错误，图起不来）……跳过比装饰出悬空引用**保守**」——那条与
	//    S3-A 的口径正好相反，已删（2026-10-16 收账）；留着它后来者会拿本条当「A 类也该留」的依据。
	const bool gBufferContractHeld = std::ranges::all_of(kGBufferAttachments,
		[&](const RgGBufferDesc& gb) {
			return std::ranges::any_of(desc.attachments,
				[&](const RgAttachmentDesc& a) { return a.name == gb.name; });
		});
	if (!gBufferContractHeld)
		return false;
	// 深度附件名从「插入点之前最后一个写 depth 的 pass」反查（本文件头部「认角色不认名字」
	// 纪律，同 decorateVelocityPass），而**不是**照 aoPass 硬编码 "depth"——那是内建图描述，
	// "depth" 在同函数里定义；装饰器硬编码违本文件纪律，且反查顺手把它的 storeOp 修成
	// store：depth 按「后续无人用」声明 dontCare 的图会让本 pass 读到未定义内容、且编译期
	// 「后续使用的写必须 store」校验直接失败（velocity 记过的教训）。usage 三件套
	// （sampleRead/load/store）仍照 aoPass。
	auto depthAtt = borrowDepthFromPriorWriter(desc, *consumerIdx);
	// 🔴 债-129 S3-A：这里原来有一条 `if (!depthAtt) return false;`（原「跳过条件 4 = 借不到
	//    可 store 的 depth」）的自我审查——删了。反查不到时引用规范名，把判定交回 compile：
	//    图里没这张附件 → `references unknown attachment 'depth'`；有附件但插入点之前没人写
	//    → 「读前置」拒。⚠ 上面「跳过条件 3」（G-buffer 契约表全体存在）**判据原样保留**：它
	//    拦的是 compile **放过**的不完整契约（`emissive` 不被引用 ⟹ 缺了也不报错），与本条不同类，
	//    论证见那里的段头。
	const std::string depthName = depthAtt.value_or(std::string{kDepthName});

	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kSsrTraceName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kSsrTraceFormat},
		// 半分辨率跟随渲染网格（口径/校验 → RgAttachmentDesc::extentScale 与 scaleRtExtent）；
		// 写它的 pass 其 viewport/renderArea 随缩放后 extent（SlotResolver::renderRectFor ②）。
		.extentScale = kSsrTraceScale});
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kSsrAppliedName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kSsrAppliedFormat}});

	// ── trace pass（半分辨率 march 本体，写 premultiplied 反射贡献）──
	RgPassDesc trace{
		.name = std::string{kSsrTracePassName}, .kind = RgPassKind::drawLight,
		.state = std::string{kSsrTracePassName},
		// clear 全零 = 「无贡献」哨兵值本身（premultiplied 契约的零元）。全屏 pass 每像素
		// 必写，清值本无关紧要，但让「未写到的 texel」与「早退写入的 texel」同值 = 零，
		// 不给未来的形态漏洞留「清成 0.1 灰被 apply 当真反射」的机会。
		.outputs = {RgPassAttachment{.attachment = std::string{kSsrTraceName},
			.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear, .storeOp = RgStoreOp::store,
			.clear = RgClearValue{{0.0f, 0.0f, 0.0f, 0.0f}, 1.0f}}},
		// 输入序 = barrier 发射序，且**色恒排首位**：`sampledColorName` 取「首个
		// sampleRead 色附件」，gbuffer_* 四通道全是色附件——任何一个排在成片前，下游
		// taa / ao_apply 装饰就会认错场景色（ao_apply 同款纪律，那里是 ao）。其余顺序：
		// G-buffer 由 geometry 写、light pass 采样时已转 ShaderReadOnly（本 pass 再声明
		// = 幂等，但没有这条声明，真 shader 采样它们的布局保证就来自「没人中途写它」的
		// 巧合而不是图——15.1 后半要拆的延迟引信）；depth 由 ao 之前的 geometry 写。
		.inputs = {
			RgPassAttachment{.attachment = *colorAtt, .usage = RgUsage::sampleRead}}};
	for (const auto& gb : kGBufferAttachments)
		if (gb.name != kGBufferEmissiveName)  // emissive 不被 SSR 消费，不声明读边
			trace.inputs.push_back(RgPassAttachment{.attachment = std::string{gb.name},
				.usage = RgUsage::sampleRead});
	trace.inputs.push_back(RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
		.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store});

	// ── apply pass（全分辨率，粗糙度感知螺旋模糊 + 加法，写 ssr_applied）──
	// pass/state 名**沿用 "ssr"**（15.1 起消费者链的锚点不动；批 2 起 smoke 判据吃的是
	// 能力段附件名 ssr_applied / ssr_trace，启动日志行只剩人读用途，不在契约里）。
	RgPassDesc apply{
		.name = std::string{kSsrPassName}, .kind = RgPassKind::drawLight,
		.state = std::string{kSsrPassName},
		.outputs = {RgPassAttachment{.attachment = std::string{kSsrAppliedName},
			.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear, .storeOp = RgStoreOp::store}},
		// 输入序同纪律：成片排首位（apply 的直通早退路径要 Load 它），ssr_trace 第二
		// （本帧 trace pass 刚写 → 它的 CAO→ShaderReadOnly barrier 由这条声明生成），
		// gbuffer_metalrough 第三（geometry 写，幂等声明）。
		.inputs = {
			RgPassAttachment{.attachment = *colorAtt, .usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kSsrTraceName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kGBufferMetalRoughName},
				.usage = RgUsage::sampleRead}}};

	// 先插 apply 再插 trace（同一位置两次 insert ⟹ 净序 = trace, apply, 消费者）。
	desc.passes.insert(desc.passes.begin() + static_cast<long>(*consumerIdx), std::move(apply));
	desc.passes.insert(desc.passes.begin() + static_cast<long>(*consumerIdx), std::move(trace));

	// 消费者的色输入换成 SSR 后的成片（消费者此刻在 consumerIdx + 2）。下游装饰器（本装饰
	// 之后才跑的 taa / ao_apply）此刻再搜 `sampledColorName` 会读到 ssr_applied ⟹ 链自动接成
	// scene_hdr → ssr_applied → [taa_out | ao_applied] → tonemap（可复合性 = 既有性质）。
	for (auto& in : desc.passes[*consumerIdx + 2].inputs)
		if (in.attachment == *colorAtt && in.usage == RgUsage::sampleRead) {
			in.attachment = std::string{kSsrAppliedName};
			break;
		}
	return true;
}

/**
 * decorateRtgiTracePass 定义（契约见 render_graph.cppm 接口注释：锚点为什么是 light、
 * 两条跳过条件）。
 *
 * 形状 = `decorateSsrPass` 的**一半**（附件 + pass，不换任何消费者的**色**输入），差别全在
 * pass 的档：`kind = compute` + 输出用 `storageImageWrite` + 声明块带 workgroup 与 sizeFrom。
 * 四条继承的纪律：
 *  ① 附件名/格式/缩放/`storageImage` 全吃 `kRtgi*` 常量（单一真相源，模块侧 ensure 用
 *     同一份 ⟹ 每帧 `ensureOffscreenAttachments` 与启动期规格逐项一致，`checkSpec` 的项数对账
 *     不会报漂移——那条红线的原文在 `RgAttachmentDesc::storageImage` 声明处）；
 *  ② depth 名按 usage 反查 + 顺手把前驱 storeOp 修成 store（`borrowDepthFromPriorWriter`，
 *     本文件头部「认角色不认名字」纪律），与 ssr/velocity/taa 同款；
 *  ③ 插入用 `begin() + lightIdx`，**不**改任何既有 pass 的**色**输入（只给消费者**追加**
 *     一条 GI 输入，见下面那段）；
 *  ④ 时域那两附件 + 两 pass（本刀新增）照 `decorateTaaPass` 的**提交形态**（`taa_out` +
 *     `taa_hist` + `taa_commit`）而不是乒乓——"乒乓编不过"的确切机制 → `kRtgiAccumName`
 *     那族常量的声明处注释。
 *
 * 🔴 输入序 = barrier 发射序：trace 侧 depth 在前、gbuffer_normal 在后；temporal 侧 depth、
 * signal、hist（历史**排最后**，逐字照 taa pass 那条）。两者读的都是 geometry 写的 depth /
 * G-buffer，声明是**幂等**的（不改变最终布局，只保证「本 pass 采样时布局已转换」这条保证来自
 * 图声明而不是「没人中途写它」的巧合——ssr_trace 那条延迟引信同因）。
 */
bool decorateRtgiTracePass(RgGraphDesc& desc) {
	// 跳过条件 1 = 锚点未命中：图里没有 deferred 光照 pass（kind + state 两条一起判，
	// 与 `graphHasDeferredLight` 编译图侧的判据同轴——这里是 desc 侧，那边是编译产物侧）。
	const auto lightIt = std::ranges::find_if(desc.passes, [](const RgPassDesc& p) {
		return p.kind == RgPassKind::drawLight && p.state == kDeferredLightState;
	});
	if (lightIt == desc.passes.end())
		return false;
	const size_t lightIdx = static_cast<size_t>(lightIt - desc.passes.begin());
	// 跳过条件 2 = G-buffer 契约表不齐（deferred-only 边界，判据与 decorateSsrPass 逐字同）。
	const bool gBufferContractHeld = std::ranges::all_of(kGBufferAttachments,
		[&](const RgGBufferDesc& gb) {
			return std::ranges::any_of(desc.attachments,
				[&](const RgAttachmentDesc& a) { return a.name == gb.name; });
		});
	if (!gBufferContractHeld)
		return false;
	// depth 按角色反查（同 decorateSsrPass 那段：借不到时引用规范名照插，判定交回 compile）。
	const auto depthAtt = borrowDepthFromPriorWriter(desc, lightIdx);
	const std::string depthName = depthAtt.value_or(std::string{kDepthName});

	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kRtgiSignalName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiSignalFormat},
		// 半分辨率跟随渲染网格（口径 = scaleRtExtent，与模块启动期 ensure 共用同一函数）。
		.extentScale = kRtgiSignalScale,
		// 🔴 compute 的 storage image 输出：不给这枚位，执行器装配出的图 usage 不含 STORAGE
		// ⟹ storage view 非法（VVL 报 image usage 不含请求的位），而 `storageSlot()` 恒 nullopt
		// = 模块烘不出 shader object。附件级校验（validateAttachmentStorageImage）同时要求
		// kind=offscreen + 具名格式，两条本处都满足。
		.storageImage = true});
	// ── 时域那一档的两张附件（本刀新增，与 signal 同缩放、同格式）──
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kRtgiAccumName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiSignalFormat},
		.extentScale = kRtgiSignalScale,
		// 与 signal 同档：temporal 以 storageImageWrite 写它（eGeneral），消费者与帧末 commit
		// blit 分别以 SRO / Tsrc 读它。
		.storageImage = true});
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kRtgiHistName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiSignalFormat},
		.extentScale = kRtgiSignalScale,
		// 🔴 **history=true 而 storageImage=false**：本帧第一手读它的是 rtgi_temporal，读的是
		// 上一帧留下的内容（读前置豁免 + 帧首 barrier 的 src 提到 AllCommands/MemoryWrite，
		// 语义见 `RgAttachmentDesc::history`）；而「帧内必须至少有一个 pass 写它」那条编译期
		// 校验由帧末 `rtgi_commit` 满足。它**不被任何 compute 写**（写者是 blit），所以不给
		// storage 档——给了就是多要一个 STORAGE usage + 多一枚描述符，而启动期与逐帧两侧
		// `checkSpec` 还要逐字对齐那份多出来的规格。
		.history = true});

	desc.passes.insert(desc.passes.begin() + static_cast<long>(lightIdx), RgPassDesc{
		.name = std::string{kRtgiTracePassName}, .kind = RgPassKind::compute,
		// state 名 = ComputeRegistry 的条目名（词表 = pass_vocabulary::kComputePassStates）。
		.state = std::string{kRtgiTracePassName},
		// dispatch 尺寸来源 = 本 pass 自己写的那张半分辨率图（执行器按它的 extent 现算组数，
		// 口径 = computeDispatchGroups；图不猜、模块不重复算）。
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 rtgi_trace.comp.slang 的 [numthreads(8,8,1)] 逐字一致
			.sizeFrom = std::string{kRtgiSignalName},
		},
		// 输出：storageImageWrite（compute 不调 beginRendering，colorWrite 会被
		// precheckComputeOutputs 拒）。loadOp/storeOp 对 image barrier 无意义（该 usage 的
		// layout 是 eGeneral，写角色判定走 isWriteUsage ⟹ 游标照常推进）。
		.outputs = {RgPassAttachment{.attachment = std::string{kRtgiSignalName},
			.usage = RgUsage::storageImageWrite}},
		.inputs = {
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
			RgPassAttachment{.attachment = std::string{kGBufferNormalName},
				.usage = RgUsage::sampleRead}}});

	// ── pass 二：temporal（本帧 + 上一帧累积 → accum）──
	// 插在 trace **之后**（`lightIdx + 1`）：它读 trace 本帧刚写的 signal，布局链
	// trace(eGeneral) → temporal(SRO) 由这两条声明的先后决定；反过来插 = 「读前置」被 compile 拒。
	desc.passes.insert(desc.passes.begin() + static_cast<long>(lightIdx) + 1, RgPassDesc{
		.name = std::string{kRtgiTemporalPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRtgiTemporalPassName},
		// dispatch 尺寸来源 = 本 pass 自己写的 accum（不是 signal：signal 由上一条 pass 写，
		// precheckComputeOutputs 的"sizeFrom 必须命中本 pass 的 storageImageWrite 输出"拒它）。
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 rtgi_temporal.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{kRtgiAccumName},
		},
		.outputs = {RgPassAttachment{.attachment = std::string{kRtgiAccumName},
			.usage = RgUsage::storageImageWrite}},
		// 输入序 = barrier 发射序：depth（geometry 刚写）、signal（trace 刚写）、hist（跨帧历史
		// 排最后，逐字照 decorateTaaPass 那条）。
		.inputs = {
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
			RgPassAttachment{.attachment = std::string{kRtgiSignalName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiHistName},
				.usage = RgUsage::sampleRead}}});

	// ── 消费者声明 ────────────────────────────────────────────────────────────────
	// light / transparent 各**追加**一条 sampleRead：`rtgi.slang` 的实时分支真的在采它（门
	// `aoParams.z`），不声明这条输入边 = 采样时布局未转换的 VVL 错误（与 decorateShadowPass
	// 那条「不接的话编译器不会为它生成 DSAO→ShaderReadOnly 转换」同理）。
	// 🔴 **本刀换成 `rtgi_accum`**（上一刀是 `rtgi_signal`）：消费者要的是**时域后**的 L，而
	// `rtgi_signal` 从此只有 temporal 一个读者。布局链随之变成
	// temporal 写(eGeneral) → light / transparent 读(SRO) → commit blit 读(Tsrc)。
	// 🔴 **追加在末尾，不插首位**：`sampledColorName` 取的是**首个** sampleRead 色附件，虽然它
	//    查的是 tonemap（本 pass 不在那条链上），保持这条纪律比"今天恰好查不到"更便宜。
	// 🔴 按 **state** 而不是 pass 名找（与 decorateShadowPass 的 `kShadowLitStates` 同一手法）：
	//    自定义图可以改 pass 名，而 state = "light" / "transparent" 是语义角色（词表在
	//    pass_vocabulary；"light" 有具名常量，"transparent" 与 kShadowLitStates 一样用字面量——
	//    那边没有为 meshPass 档的 state 名升具名常量，本处不自造第二个）。
	//    transparent 缺席（自定义图没画透明段）= 只接 light，**不算失败**：那条 pass 不在场
	//    就没有第二个消费者，也就没有布局问题。
	static constexpr std::array<std::string_view, 2> kRtgiSignalConsumerStates{
		kDeferredLightState, "transparent"};
	for (auto& pass : desc.passes)
		if (std::ranges::any_of(kRtgiSignalConsumerStates,
				[&](std::string_view s) { return pass.state == s; }))
			pass.inputs.push_back(RgPassAttachment{.attachment = std::string{kRtgiAccumName},
				.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
				.storeOp = RgStoreOp::store});

	// ── 帧末：历史提交（accum → hist 整幅拷贝）──
	// 放图末使本帧所有对 accum 的读（light / transparent）先于提交完成；下一帧的跨帧读由
	// history 的帧首 barrier 建立依赖。逐字照 decorateTaaPass 的 taa_commit。两端同格式、
	// 同半分辨率 ⟹ `recordBlitPass` 那条 1:1 拷贝（不是缩放，缩放就不是"提交历史"了）。
	desc.passes.push_back(RgPassDesc{
		.name = std::string{kRtgiCommitPassName}, .kind = RgPassKind::blit,
		.outputs = {RgPassAttachment{.attachment = std::string{kRtgiHistName},
			.usage = RgUsage::transferWrite}},
		.inputs = {RgPassAttachment{.attachment = std::string{kRtgiAccumName},
			.usage = RgUsage::transferRead}}});
	return true;
}

}  // namespace RGL
