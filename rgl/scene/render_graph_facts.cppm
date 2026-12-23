module render_graph:facts;

import render_graph;  // clang 不给 partition 实现单元隐式 import 主接口——必须显式
import rlstd;
import pass_vocabulary;  // kDeferredLightState / kEvssm*Attachment / kEvssmMipLevels
import point_evssm_layout;  // pointEvssmAtlasLayout（点光 EVSSM 图集布局）
import shadow_config;  // kPointShadowEvssmMaxLights（图集灯预算契约上限）
import :usage;  // aspectOf / frameStartDiscards（编译附件视图与编译期同源）

// 图事实查询面（债-129 S1a 自 render_graph_impl 拆出，解该文件 500 代码行红线；先例 =
// :formats / :decorate / :usage / :rtslot 四次同款拆分）。
//
// 为什么单独一个分区而不是留在 :impl：:impl 是**编译算法**（意图 → 执行序列的翻译，
// 改它要回答"布局链怎么推"），本分区是**编译产物的查询面**（"图长什么样"，改它要回答
// "谁在问、粒度对不对"）。两者的变更原因不同，混在一个文件里会让"加一条谓词"看起来像
// 动编译算法。
//
// 🔴 为什么必须是**实现**分区（不是 `export module`）：声明全在主接口 `render_graph.cppm`
// 里，本文件只给定义 ⟹ 公开面一个名字都不多。写成接口分区会造出第二份声明面。
//
// 🔴 每条谓词都必须有生产侧调用者（无问者 = `OffGraphSchedule::isSchedulable` 第二）。
// 判据不是纪律句 = source_checks 的 `graph_fact_predicate_checks`（按主接口里 `graph<大写>(`
// 的命名约定扫，含"被活谓词调用才算活"的传递闭包）。接口注释与裁决句 → render_graph.cppm。
//
// ⚠ 本分区末尾另有 **六条** desc 侧判据：`rgDeferredLightIndex` / `rgGBufferContractHeld`
// （审计 D4/D5）+ `priorDepthWriter` / `isColorAttachment` / `sampledColorName` /
// `swapchainColorConsumerIndex`（P1-d 原语单源，2026-12-08，四对双写收成一份）。它们的名字
// **故意**不带 `graph` 前缀 ⟹ 不在上面那条护栏的扫描面内。
// 理由 = 那条护栏的口径是「编译图的查询面」，而这几条吃的是装饰前的 `RgGraphDesc`
// （问者 = 装饰器与 plan，不是运行期）；输入类型不同轴的判据不并名单（不合并的理由 →
// 主接口各自的接口注释）。它们的存活因此靠调用点本身，不靠护栏。
//
// ⚠ 下面的问者数 = 2026-12-09（T2 之后）现算：扫 `rgl/**/*.cppm`
// 全量、剥注释、剔除本分区的定义行与主接口的声明行。链上九枚旧装饰器退场（P2-a/b/c）与
// highlight 旧配方删除（T9c）之后，RTGI trace 的旧装饰器也随 T2 退场 ⟹ 图侧已没有装饰器问者：
//   今天这几条判据的问者 = `:plans`（特性计划）+ `:plans_rtgi` + `:plans_rtgi_passes` +
//   `:plans_highlight`，所以下面每处都点名到具体函数，不写「:plans N」这种整分区计数。
//   `rgGBufferContractHeld` = 4：`:plans` 的 `deferredLightAnchor` + `planSsr` + `:plans_rtgi`
//     的 `planRtgiTrace` + `planRtgiDi`；
//   `rgDeferredLightIndex` = 3：`:plans` 的 `deferredLightAnchor` + `:plans_rtgi` 的两处归因
//     （`planRtgiTrace` / `planRtgiDi`）；
//   `swapchainColorConsumerIndex` = 6：`:plans` 5 + `:plans_highlight` 1；
//   `sampledColorName` = 5：`:plans` 3 + `:plans_highlight` 1 + 本分区的
//     `swapchainColorConsumerIndex`；
//   `priorDepthWriter` = 8：`:plans_rtgi` 的 `appendDiDepthPatch` + `:plans_rtgi_passes` 的
//     `appendRtgiDepthPatch` + `:plans` 5 + `:plans_highlight` 1；
//   `isColorAttachment` = 1：本分区的 `sampledColorName`（它此前在两个模块里各有一份、各自只服务
//     自己那份 `sampledColorName` ⟹ 单源后问者仍是 1；留主接口声明是为了把「什么算色附件」这条
//     语义也只写一遍，见主接口那条穷尽 switch 的论证）。

namespace RGL {

/** graphHasDeferredLight 定义（接口注释见 render_graph.cppm：图事实层判据，收口原
 *  IZB / EVSSM 两处逐字相同的 any_of）。债-129 S1a 起 = `graphHasPassState` 的薄封装，
 *  本模块因此只剩**一份** pass 扫描（先例不能留成孤本，否则新谓词与它各扫一遍）。 */
bool graphHasDeferredLight(std::span<const RgPassPlan> passes) {
	return graphHasPassState(passes, RgPassKind::drawLight, kDeferredLightState);
}

/** 按名定位编译图附件（实现；接口注释 → render_graph.cppm）。 */
std::optional<RgAttachmentSlot> graphAttachmentSlot(
	std::span<const RgCompiledAttachment> attachments, std::string_view name) {
	const auto it = std::ranges::find_if(attachments,
		[name](const RgCompiledAttachment& a) { return a.name == name; });
	if (it == attachments.end())
		return std::nullopt;
	return static_cast<RgAttachmentSlot>(it - attachments.begin());
}

/** 按 kind 定位编译图附件（实现；与按名查不同轴 → `kDepthName`）。 */
std::optional<RgAttachmentSlot> graphAttachmentSlotByKind(
	std::span<const RgCompiledAttachment> attachments, RgAttachmentKind kind) {
	const auto it = std::ranges::find_if(attachments,
		[kind](const RgCompiledAttachment& a) { return a.kind == kind; });
	if (it == attachments.end())
		return std::nullopt;
	return static_cast<RgAttachmentSlot>(it - attachments.begin());
}

/** 图里是否有 (kind, state) 这一档 pass（实现；`graphHasDeferredLight` 的泛化）。 */
bool graphHasPassState(std::span<const RgPassPlan> passes, RgPassKind kind, std::string_view state) {
	return std::ranges::any_of(passes,
		[&](const RgPassPlan& p) { return p.kind == kind && p.state == state; });
}

/** rgDeferredLightIndex 定义（实现；接口注释 → render_graph.cppm，含「desc 侧 ≠ 编译产物侧」
 *  那条不合并的理由）。 */
std::optional<size_t> rgDeferredLightIndex(const RgGraphDesc& desc) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].kind == RgPassKind::drawLight
			&& desc.passes[i].state == kDeferredLightState)
			return i;
	return std::nullopt;
}

/** rgGBufferContractHeld 定义（实现；接口注释 → render_graph.cppm）。 */
bool rgGBufferContractHeld(const RgGraphDesc& desc) {
	return std::ranges::all_of(kGBufferAttachments, [&](const RgGBufferDesc& gb) {
		return std::ranges::any_of(desc.attachments,
			[&](const RgAttachmentDesc& a) { return a.name == gb.name; });
	});
}

/** priorDepthWriter 定义（实现；接口注释 → render_graph.cppm，含「返回整条附件」的理由）。
 *  从**后**往前扫 = 借 depth 的语义是「插在这里 ⟹ 前面最近的写者存下来的东西我读得到」。
 *  P1-d 单源前这里是两份（本仓这份逐字未动，另一份是 `render_graph_feature_compiler:helpers`
 *  的名字版）；搬移无损 = 非注释行多重集差 0。 */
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

/** isColorAttachment 定义（实现；接口注释 → render_graph.cppm，含「第五个 kind 为什么不能
 *  静默按色处理 ⟹ 写成穷尽 switch」那条论证）。 */
bool isColorAttachment(const RgGraphDesc& desc, std::string_view name) {
	const auto it = std::ranges::find_if(desc.attachments,
		[&](const RgAttachmentDesc& a) { return a.name == name; });
	if (it == desc.attachments.end())
		return true;  // 名不在表内 = 未知，按色处理（原语义）
	switch (it->kind) {
		case RgAttachmentKind::swapchain: return true;
		case RgAttachmentKind::depth: return false;  // 主深度图必须排除（撞名史见接口注释）
		case RgAttachmentKind::offscreen: return true;
		case RgAttachmentKind::depthOffscreen: return true;  // 阴影图按色（既有语义，未改）
		// buffer 档**不是**色附件。这里判 false 的实际作用比"分类正确"更具体：本判据的下游是
		// `sampledColorName`，它只扫 `sampleRead` 输入，而 buffer 只能被 storage* 引用
		// （`validatePassRef` 那条双向规则），所以严格说走不到这里——但"走不到"是**另一处**
		// 判据给的保证，本函数不许依赖它（装饰器跑在 compile 之前，那时那条规则还没执行）。
		// 判 true 的静默后果正是接口注释那条：高亮 / TAA / velocity 三处编辑的插入点一起挪位。
		case RgAttachmentKind::buffer: return false;
		// AS 同理不是色附件；它的引用档只有 asRead（compute 输入），永远到不了采色那条路。
		case RgAttachmentKind::accelerationStructure: return false;
		// externalImage 也不是"色链上的图"：它归模块（EVSSM 矩图由 light 采），若判 true，
		// `sampledColorName` 会把它当成成片色输入，TAA / velocity / highlight 的插入点跟着挪位。
		case RgAttachmentKind::externalImage: return false;
	}
	return true;  // 不可达（穷尽），消 -Wreturn-type
}

/** sampledColorName 定义（实现；接口注释 → render_graph.cppm，含「必须排除 depth」那条
 *  ao 形态的反例）。 */
std::optional<std::string> sampledColorName(const RgGraphDesc& desc, const RgPassDesc& pass) {
	for (const auto& in : pass.inputs)
		if (in.usage == RgUsage::sampleRead && isColorAttachment(desc, in.attachment))
			return in.attachment;
	return std::nullopt;
}

/** swapchainColorConsumerIndex 定义（实现；接口注释 → render_graph.cppm，含「两条条件必须
 *  一起用」那条高亮破口的论证）。 */
std::optional<size_t> swapchainColorConsumerIndex(const RgGraphDesc& desc) {
	const auto swapIt = std::ranges::find(desc.attachments, RgAttachmentKind::swapchain,
		&RgAttachmentDesc::kind);
	if (swapIt == desc.attachments.end())
		return std::nullopt;
	for (size_t i = 0; i < desc.passes.size(); ++i) {
		const auto& pass = desc.passes[i];
		const bool writesSwapchain = std::ranges::any_of(pass.outputs,
			[&](const RgPassAttachment& out) { return out.attachment == swapIt->name; });
		if (writesSwapchain && sampledColorName(desc, pass))
			return i;
	}
	return std::nullopt;
}

/** 图里是否有 pass 消费透明绘制段（实现；判据为何是 drawSource 而不是 state → 接口注释）。 */
bool graphDrawsTransparentSegment(std::span<const RgPassPlan> passes) {
	return std::ranges::any_of(passes,
		[](const RgPassPlan& p) { return p.drawSource == kTransparentDrawSource; });
}

/** FSR 色输入优先级链（实现；链的语义与它的历史事故 → render_graph.cppm 接口注释）。
 *  🔴 六档序 = `assembleHdrAoChain` 的 tonemap 色输入链**逐档同序**，两处必须一致；
 *  单测以「六枚附件在/不在的 64 种组合」钉住两者同解（见 tests/test_render_graph 组 10）。 */
std::optional<RgFsrColorInput> graphFsrColorInput(
	std::span<const RgCompiledAttachment> attachments) {
	// 优先级链本体（收口前在 `Renderer::initFsr` 里是三次按名现查 + 两次比较）。
	// 逐位不变式：ao_applied 在 → 取它且 baseSpace=false；否则 taa_out 在 → 取它且
	// baseSpace=true（taa_out 自批 13.5 起已在基空间）；否则 ssr_applied → baseSpace=false
	// （它由 scene_hdr 合成而来，抖动还在）；否则 scene_hdr → baseSpace=false。
	// P1-E1：水面是链尾 —— 它逐像素重混但**不重投影** ⟹ 输出保留输入那一档的抖动相位；
	// 输入 = 它下面优先级最高的存在档，而链上只有 taa_out 是基空间。所以 water_out 的
	// baseSpace = 「ao_applied 不在 且 taa_out 在」。FSR 真生效时 aa 槽必为 aa.fsr ⟹ TAA
	// 不在图里、ao_apply 在 ⟹ 实际恒非基空间；这里按纯函数契约把任意组合也答对。
	// G1：bloom_out 是新的链尾（water 之后），规则与 water 逐字相同（它同样不重投影，只
	// 重混 + 加辉光）。
	if (const auto bloom = graphAttachmentSlot(attachments, kBloomOutName)) {
		const bool inputBaseSpace = !graphAttachmentSlot(attachments, kAoAppliedName)
			&& graphAttachmentSlot(attachments, kTaaOutName).has_value();
		return RgFsrColorInput{.slot = *bloom, .baseSpace = inputBaseSpace};
	}
	// VFX（P1）：与 tonemap 条目同一条链序（bloom > vfx > water > …）。vfx_out 是全幅重混、
	// **不重投影**（同 water/bloom）⟹ 基空间判定与它们逐字相同。
	if (const auto vfx = graphAttachmentSlot(attachments, kVfxOutName)) {
		const bool inputBaseSpace = !graphAttachmentSlot(attachments, kAoAppliedName)
			&& graphAttachmentSlot(attachments, kTaaOutName).has_value();
		return RgFsrColorInput{.slot = *vfx, .baseSpace = inputBaseSpace};
	}
	if (const auto water = graphAttachmentSlot(attachments, kWaterOutName)) {
		const bool inputBaseSpace = !graphAttachmentSlot(attachments, kAoAppliedName)
			&& graphAttachmentSlot(attachments, kTaaOutName).has_value();
		return RgFsrColorInput{.slot = *water, .baseSpace = inputBaseSpace};
	}
	if (const auto ao = graphAttachmentSlot(attachments, kAoAppliedName))
		return RgFsrColorInput{.slot = *ao, .baseSpace = false};
	if (const auto taa = graphAttachmentSlot(attachments, kTaaOutName))
		return RgFsrColorInput{.slot = *taa, .baseSpace = true};
	// 🔴 这一档是 2026-10-16 补的**漏档修复**：`initFsr` 的原始三档链没有 `ssr_applied`，
	// 而装配层的链有 ⟹ 图里有 `ssr_applied` 而链头落不到它时，tonemap 读 `ssr_applied`
	// 而 FSR 读 `scene_hdr` = **SSR 整条静默丢掉**（不报错、VVL 不抓、症状只是"SSR 没生效"）。
	//
	// 🔴 **债-129 S3-A 之后本档已不可达**（补漏的那次改动与 S3-A 同一天，S3-A 把它的触发
	//  前提删掉了）。论证链：本档要被选中 ⟺ 图里有 `ssr_applied` 且 `ao_applied` / `taa_out`
	//  都不在 ⟹ ① ssr 装饰成功了（要锚点 + 全 G-buffer 契约表）；② 要有人拿这个答案就得 FSR
	//  真接线 ⟹ `aaWantsFsr()` 为真（`main_impl` 装饰侧与装配侧取的是**同一个** `aaWantsFsr()`，
	//  不存在「FSR 接了但 ao_apply 没被调」的配置）⟹ `planAoApply` 必被调；③ 而
	//  ao_apply 剩下的两条跳过条件在这里都不成立：B 类「taa 在图里」与 ssr 自己的 B 类同命中
	//  taa（不可能一个跳一个插），C 类锚点与 ssr 共用同一个 `swapchainColorConsumerIndex`
	//  （ssr 都过了）⟹ ao_apply **照插**（原 A 类「无 ao 附件」已删）。于是只剩两个出口：
	//  图里有 `ao` 附件 → `ao_applied` 在链头，本档轮不到；图里没有 → compile 硬拒、**进程起
	//  不来**。（运行期 `declarePass` 只能**增**附件、摘不掉 `ao_applied`，也造不出本形态。）
	//
	// ⚠ **仍然保留这一档，别顺手删**：① 装配层 `assembleHdrAoChain` 的 tonemap 链与它同序，两条
	//  链必须**结构同序**，删了就重新打开上面那个漏档洞；② 「不可达」是**装饰门控**的性质而不是
	//  链的性质，门控会变（S3-A 本身就是同一条链上门控变过一次的反例）；③ 32 组合表把本档当
	//  纯函数契约在测，链的正确性不依赖可达性。
	if (const auto ssr = graphAttachmentSlot(attachments, kSsrAppliedName))
		return RgFsrColorInput{.slot = *ssr, .baseSpace = false};
	if (const auto hdr = graphAttachmentSlot(attachments, kSceneHdrName))
		return RgFsrColorInput{.slot = *hdr, .baseSpace = false};
	return std::nullopt;
}

/** 解析 FSR 三个输入附件（实现；`complete()` 才是两处判据共享的本体）。 */
RgFsrInputs graphFsrInputs(std::span<const RgCompiledAttachment> attachments) {
	return RgFsrInputs{
		.color = graphFsrColorInput(attachments),
		.velocity = graphAttachmentSlot(attachments, kVelocityName),
		// 深度按**名**查（`kDepthName`），与 IZB 按 kind 查不同轴 → 接口注释。
		.depth = graphAttachmentSlot(attachments, kDepthName),
	};
}

namespace {

/** 矩图类附件的描述符链：每 mip 一枚 STORAGE_IMAGE(General) + 一枚全 mip SAMPLED_IMAGE(SRO)。 */
std::vector<RgAttachmentDescriptorDesc> momentsDescriptorChain(uint32_t mipLevels) {
	std::vector<RgAttachmentDescriptorDesc> descriptors;
	descriptors.reserve(mipLevels + 1u);
	for (uint32_t mip = 0; mip < mipLevels; ++mip)
		descriptors.push_back(RgAttachmentDescriptorDesc{.mipLevel = mip, .mipCount = 1u,
			.type = vk::DescriptorType::eStorageImage, .layout = vk::ImageLayout::eGeneral});
	descriptors.push_back(RgAttachmentDescriptorDesc{.mipLevel = 0, .mipCount = mipLevels,
		.type = vk::DescriptorType::eSampledImage,
		.layout = vk::ImageLayout::eShaderReadOnlyOptimal});
	return descriptors;
}

/** 矩图类附件的统一规格（名字/格式/使用域/描述符链）；extent 与 mip 数由调用方给。 */
RgAttachmentDesc momentsAttachment(std::string_view name, std::array<uint32_t, 2> extent,
	uint32_t mipLevels) {
	RgAttachmentDesc desc;
	desc.name = std::string{name};
	desc.kind = RgAttachmentKind::offscreen;
	desc.format = std::string{kSceneHdrFormat};
	desc.extent = extent;
	desc.mipLevels = mipLevels;
	desc.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
	desc.descriptors = momentsDescriptorChain(mipLevels);
	return desc;
}

}  // namespace

/** 方向光 EVSSM 矩图附件工厂（契约见主接口声明）。 */
RgAttachmentDesc evssmMomentsAttachmentDesc() {
	return momentsAttachment(kEvssmMomentsAttachment, {kShadowMapSize, kShadowMapSize},
		kEvssmMipLevels);
}

/** 点光 EVSSM 深度图集附件工厂（契约见主接口声明）。 */
RgAttachmentDesc pointEvssmDepthAttachmentDesc(uint32_t maxLights, uint32_t faceResolution) {
	const PointEvssmAtlasLayout layout = pointEvssmAtlasLayout(
		std::min(maxLights, kPointShadowEvssmMaxLights), faceResolution);
	RgAttachmentDesc desc;
	desc.name = std::string{kPointEvssmDepthAttachment};
	desc.kind = RgAttachmentKind::depthOffscreen;
	desc.format = "d32_sfloat";
	desc.extent = {layout.atlasSize, layout.atlasSize};
	return desc;
}

/** 点光 EVSSM 矩图附件工厂（契约见主接口声明）。 */
RgAttachmentDesc pointEvssmMomentsAttachmentDesc(uint32_t maxLights, uint32_t faceResolution) {
	const PointEvssmAtlasLayout layout = pointEvssmAtlasLayout(
		std::min(maxLights, kPointShadowEvssmMaxLights), faceResolution);
	return momentsAttachment(kPointEvssmMomentsAttachment,
		{layout.atlasSize, layout.atlasSize}, layout.mipLevels);
}

/** 声明 → 编译期同形记录（契约见主接口声明）。 */
RgCompiledAttachment compiledAttachmentFromDesc(const RgAttachmentDesc& desc) {
	RgCompiledAttachment out;
	out.name = desc.name;
	out.kind = desc.kind;
	out.format = desc.format;
	out.extent = desc.extent;
	out.extentScale = desc.extentScale;
	out.aspect = aspectOf(desc.kind);
	out.frameStartDiscard = frameStartDiscards(desc.kind);
	out.history = desc.history;
	out.storageImage = desc.storageImage;
	out.reserved = desc.reserved;
	out.resident = desc.resident;
	out.mipLevels = desc.mipLevels;
	out.usage = desc.usage;
	out.descriptors = desc.descriptors;
	return out;
}

}  // namespace RGL
