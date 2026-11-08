export module render_graph:decorate_rtgi;

import render_graph;       // RgGraphDesc / kRtgi* 契约常量 / kDepthName / kGBufferAttachments（主接口 export import 的叶子模块）
import :decorate_helpers;  // borrowDepthFromPriorWriter（与 :decorate 共用，2026-11-05 拆区）
import pass_vocabulary;    // kDeferredLightState（rtgi_trace 的锚点判据，与 :facts/:impl 同源）
import rlstd;

// 实时 RTGI 链的图装饰（2026-11-05 去噪链开工自 render_graph:decorate 拆出）。
//
// ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
//
// `:decorate` 住的是**成片消费者链**上的装饰器（highlight / taa / ao_apply / velocity / ssr——
// 全部锚「写 swapchain 且采色」的 tonemap，彼此有次序契约与色附件认错纪律）。本分区住的
// `decorateRtgiTracePass` 锚的是**另一个消费者**（deferred light），不在那条链上、不调共享锚点
// 判据、与 taa / ao_apply 无先后关系（豁免理由逐字见函数体上方原注释）。两类装饰器的失效形态
// 不同轴：链上错 = 消费者认错/插错位；rtgi 错 = GI 边没接上。直接触发点 = 去噪这一刀要往本
// 函数加 3 附件 + 3 compute pass + 1 commit blit，而 `:decorate` 实测 425/500 代码行贴线——
// 按职责拆，不压行数不找空位。先例 = `:usage` / `:compute` / `:facts` 三次同款接口分区。
//
// ## 为什么是**接口分区**（`export module`）而不是实现分区
//
// 逐字先例 = `render_graph:usage`：`decorateRtgiTracePass` 的**声明**（对外契约）住主接口
// `render_graph.cppm`（外部消费者 = main:graph 的 decorateRtgiTraceOrThrow），本分区只带它的
// **定义**；分区本身不被主接口 `export import` ⟹ 公开面一个名字都没多。
//
// ## 图现在的形状（生产段条数随门 `rtgi.sky_nee` 变，全链 8 或 9 pass + 2 blit）
//
// `rtgi_trace` →（门开：`rtgi_skynee`）→ `rtgi_temporal` → `rtgi_history_fix` →
// `rtgi_atrous0/1/2` → `rtgi_upsample` → …既有 pass（light/transparent 采 `rtgi_diffuse_full`）…
// → 帧末 `rtgi_commit`（fixed→hist）+ `rtgi_commit2`（fixed2→hist2）。
// à-trous 三轮是**表驱动**的（`render_graph.cppm` 的 `kRtgiAtrousStages`：接线 = 数据，
// 加轮次 = 改表 + 词表；装饰主循环、节点体接线、装配层注册全部跟着表走，零改动）。
// ⚠ 生产段条数可变 ⟹ 去噪段的插入下标**不能**再由 `lightIdx + 常数` 推（那条硬编码在
// `appendRtgiDenoiseTail` 的头注释里点名了为什么改成调用方给基准）。

namespace RGL {

namespace {

/**
 * 一条 à-trous pass 的声明（纯函数，表里一格进、一条 RgPassDesc 出）。
 * 接线表本体 = `render_graph.cppm` 的 `kRtgiAtrousStages`（单一真相源：装饰器 / 节点体 /
 * 装配层三处消费同一份；本文件只负责「把它翻译成一条 RgPassDesc」）。
 * 输入序 = barrier 发射序：depth、normal（geometry 刚写，幂等声明）、accum / accum2（temporal
 * 刚写）、prev（上一轮刚写；round 0 的 prev = accum，**不重复声明**——compile 拒"同 pass 引用
 * 同一附件两次"，而 shader 侧 g_m1/g_prev 指同一枚堆槽由节点体的映射表兑现）。
 * @param stage      接线表里的一格
 * @param depthName  按角色反查到的 depth 附件名（「认角色不认名字」纪律，同 trace/temporal）
 */
RgPassDesc rtgiAtrousPassDesc(const RtgiAtrousStage& stage, const std::string& depthName) {
	RgPassDesc pass{
		.name = std::string{stage.passName}, .kind = RgPassKind::compute,
		.state = std::string{stage.passName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 rtgi_atrous.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{stage.outName},
		},
		.outputs = {RgPassAttachment{.attachment = std::string{stage.outName},
			.usage = RgUsage::storageImageWrite}},
		.inputs = {
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
			RgPassAttachment{.attachment = std::string{kGBufferNormalName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiFixedName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiFixed2Name},
				.usage = RgUsage::sampleRead}}};
	if (stage.prevName != kRtgiFixedName)
		pass.inputs.push_back(
			RgPassAttachment{.attachment = std::string{stage.prevName},
				.usage = RgUsage::sampleRead});
	return pass;
}

/**
 * 实时链全部 11 张附件的申报（纯数据落表，无判据——判据全在常量族与 `RgAttachmentDesc` 的
 * 字段注释里）。从装饰主函数拆出的判据 = 失效形态分家：附件规格错 = `checkSpec` 项数对账 /
 * VVL usage 红；pass 接线错 = 读前置拒 / 消费者采错图。前者今天全部逐字同构于常量族（规格
 * 三件套 extentScale/storageImage/history 各一条纪律），后者有表驱动的顺序判据。
 * @param desc 图声明（原地追加 attachments）
 * @param skyNee 门 `rtgi.sky_nee`：开 = 多申报一张 `rtgi_signal_nee`（trace 的 L 加上天空亮格那一项
 *               的落点）。门关 = **这张附件不存在**，`rtgi_temporal` 的 signal 输入边仍指
 *               `rtgi_signal` ⟹ 出厂锚逐位不变（结构性旁路，不是"落了但没人写"）。
 */
void appendRtgiAttachments(RgGraphDesc& desc, bool skyNee) {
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
	// ── 时域那一档的两张附件（与 signal 同缩放、同格式）──
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kRtgiAccumName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiSignalFormat},
		.extentScale = kRtgiSignalScale,
		// 与 signal 同档：temporal 以 storageImageWrite 写它（eGeneral），à-trous 与帧末 commit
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
	// ── 去噪第一刀：二阶矩两附件（格式换 rgba32_sfloat，理由 → kRtgiAccum2Name 那条 🔴；
	//    其余形态与 accum/hist 逐字同型：同缩放、同 storage/history 分工）──
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kRtgiAccum2Name}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiMomentFormat},
		.extentScale = kRtgiSignalScale,
		// temporal 写（eGeneral），à-trous 三 pass 与帧末 commit2 blit 分别以 SRO / Tsrc 读。
		.storageImage = true});
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kRtgiHist2Name}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiMomentFormat},
		.extentScale = kRtgiSignalScale,
		// 与 rtgi_hist 同一条纪律：只被采样、只被 blit（commit2）写，不给 storage 档。
		.history = true});
	// ── 探针先验（history-fix）：fixed / fixed2（半分辨率；写者 history_fix，读者 à-trous 与
	//    帧末 commit；纯逐帧不 history）──
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kRtgiFixedName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiSignalFormat},
		.extentScale = kRtgiSignalScale,
		.storageImage = true});
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kRtgiFixed2Name}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiMomentFormat},
		.extentScale = kRtgiSignalScale,
		.storageImage = true});
	// ── 去噪第一刀：à-trous 三张图（A/B/diffuse，同 signal 的 storage 档；纯逐帧不 history）──
	for (const auto& stage : kRtgiAtrousStages)
		desc.attachments.push_back(RgAttachmentDesc{
			.name = std::string{stage.outName}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiSignalFormat},
			.extentScale = kRtgiSignalScale,
			// 写者 = 本轮 compute（eGeneral），读者 = 下一轮 compute / 消费者 light/transparent
			//（SRO）。diffuse 从本刀起是链内部数据，只有 upsample 读它。
			.storageImage = true});
	// ── 全分辨率上采样（§6 刀 7）：`rtgi_diffuse_full` ──
	// 🔴 **不给 extentScale**（= 跟随渲染网格 = 全分辨率）：本图就是半分辨率链的上采样结果，
	// 消费者按全分辨率像素中心采它。规格与半分辨率档的差别只有 extent。
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kRtgiDiffuseFullName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiSignalFormat},
		// 写者 = rtgi_upsample（eGeneral），读者 = light / transparent（SRO）。它的采样档 =
		// binding 52 烘进条目的那一枚（ensureRtgiDiffuseFullSlot）。
		.storageImage = true});
	// ── 天空亮格显式采样（门 `rtgi.sky_nee`）：`rtgi_signal_nee`（与 signal 同格式同缩放同 storage
	//    档，纯逐帧不 history）。🔴 门关 = 这条 push_back 不发生，图里的附件项数与出厂态逐字相同
	//    （`checkSpec` 的项数对账与四枚锚共同守着这条）。──
	if (skyNee)
		desc.attachments.push_back(RgAttachmentDesc{
			.name = std::string{kRtgiSignalNeeName}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiSignalFormat},
			.extentScale = kRtgiSignalScale,
			// 写者 = rtgi_skynee（eGeneral），读者 = rtgi_temporal（SRO）。布局链
			// trace(eGeneral 写 signal) → skynee(SRO 读 signal / eGeneral 写 signal_nee)
			// → temporal(SRO 读 signal_nee)，三段全靠下面三条 pass 的**先后序**成立。
			.storageImage = true});
}

/**
 * 实时链的**后半段**（à-trous 三轮 + 全分辨率上采样 + 消费者边 + 帧末提交）。
 *
 * 从 `decorateRtgiTracePass` 拆出的判据 = 代码行红线（主函数 > 100）+ 职责可分：前半 =
 * 三条生产 pass（trace / temporal / history_fix）的插入；本段 = 去噪/上采样与**消费者/提交**
 * 这类"接线收尾"。纯搬移，行为零变化。
 *
 * @param desc       图声明（原地插入 pass、追加消费者输入边、追加帧末 blit）
 * @param denoiseIdx 本轮插入基准下标 = **生产段最后一条 pass 之后**的位置（`rtgi_trace` 之后是
 *                   `lightIdx + 1`，门 `rtgi.sky_nee` 开时中间多一条 `rtgi_skynee` ⟹ `+2`）。
 *                   🔴 它**不是** `lightIdx`：本函数原来直接吃 `lightIdx` 再 `+3`，那是"生产段恰好
 *                   三条"的硬编码；天空亮格那一刀让生产段条数变成可变的，基准只能由唯一知道条数的
 *                   调用方给（在两个地方各数一遍 pass 条数 = 加一条 pass 就静默错位的第二个真相源）。
 * @param depthName  按角色反查到的 depth 附件名
 */
void appendRtgiDenoiseTail(RgGraphDesc& desc, size_t denoiseIdx, const std::string& depthName) {
	// ── à-trous 三轮（去噪第一刀，表驱动，依次插在 history_fix 之后）──
	// 第 k 轮读第 k−1 轮本帧刚写的输出，顺序反了 = 「读前置」编译期拒；三轮都读 fixed / fixed2
	// （SRO，幂等声明）。
	size_t atrousIdx = denoiseIdx;
	for (const auto& stage : kRtgiAtrousStages)
		desc.passes.insert(desc.passes.begin() + static_cast<long>(atrousIdx++),
			rtgiAtrousPassDesc(stage, depthName));

	// ── pass 六：全分辨率联合双边上采样（§6 刀 7）──
	// 读半分辨率 `rtgi_diffuse` + 全分辨率 depth/normal，写全分辨率 `rtgi_diffuse_full`——
	// 消费者读的就是它。插在最后一轮 à-trous 之后、light 之前（`atrousIdx` 此刻 = lightIdx+6）。
	// 🔴 尺寸来源 = 输出（全分辨率），workgroup 与 rtgi_upsample.comp.slang 的 [numthreads(8,8,1)]
	// 逐字一致；深度/法向的 sampleRead 与 à-trous 同一条幂等声明（geometry 刚写）。
	desc.passes.insert(desc.passes.begin() + static_cast<long>(atrousIdx), RgPassDesc{
		.name = std::string{kRtgiUpsamplePassName}, .kind = RgPassKind::compute,
		.state = std::string{kRtgiUpsamplePassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},
			.sizeFrom = std::string{kRtgiDiffuseFullName},
		},
		.outputs = {RgPassAttachment{.attachment = std::string{kRtgiDiffuseFullName},
			.usage = RgUsage::storageImageWrite}},
		.inputs = {
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
			RgPassAttachment{.attachment = std::string{kGBufferNormalName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiDiffuseName},
				.usage = RgUsage::sampleRead}}});

	// ── 消费者声明 ────────────────────────────────────────────────────────────────
	// light / transparent 各**追加**一条 sampleRead：`rtgi.slang` 的实时分支真的在采它（门
	// `aoParams.z`），不声明这条输入边 = 采样时布局未转换的 VVL 错误（与 decorateShadowPass
	// 那条「不接的话编译器不会为它生成 DSAO→ShaderReadOnly 转换」同理）。
	// 🔴 **全分辨率上采样那一刀起换成 `rtgi_diffuse_full`**（上一刀是半分辨率 `rtgi_diffuse`，
	// 再上一刀是 `rtgi_accum` / `rtgi_signal`）：消费者要的是**空间滤波 + 上采样后**的全分辨率
	// L，`rtgi_diffuse` 从此也退为链内部数据（只有 upsample 读）。布局链随之变成
	// upsample 写(eGeneral) → light / transparent 读(SRO)。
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
			pass.inputs.push_back(RgPassAttachment{
				.attachment = std::string{kRtgiDiffuseFullName},
				.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
				.storeOp = RgStoreOp::store});

	// ── 帧末：两条历史提交（fixed → hist、fixed2 → hist2 整幅拷贝）──
	// 放图末使本帧所有对 fixed/fixed2 的读（à-trous 三轮）先于提交完成；下一帧的跨帧读由
	// history 的帧首 barrier 建立依赖。逐字照 decorateTaaPass 的 taa_commit。两端同格式、
	// 同半分辨率 ⟹ `recordBlitPass` 那条 1:1 拷贝（不是缩放，缩放就不是"提交历史"了；1:1 档
	// 的 filter = NEAREST 的理由在 vkrenderer_passrec 那条注释）。
	desc.passes.push_back(RgPassDesc{
		.name = std::string{kRtgiCommitPassName}, .kind = RgPassKind::blit,
		.outputs = {RgPassAttachment{.attachment = std::string{kRtgiHistName},
			.usage = RgUsage::transferWrite}},
		.inputs = {RgPassAttachment{.attachment = std::string{kRtgiFixedName},
			.usage = RgUsage::transferRead}}});
	desc.passes.push_back(RgPassDesc{
		.name = std::string{kRtgiCommit2PassName}, .kind = RgPassKind::blit,
		.outputs = {RgPassAttachment{.attachment = std::string{kRtgiHist2Name},
			.usage = RgUsage::transferWrite}},
		.inputs = {RgPassAttachment{.attachment = std::string{kRtgiFixed2Name},
			.usage = RgUsage::transferRead}}});
}

}  // namespace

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
 *     本模块头部「认角色不认名字」纪律），与 ssr/velocity/taa 同款；
 *  ③ 插入用 `begin() + lightIdx`，**不**改任何既有 pass 的**色**输入（只给消费者**追加**
 *     一条 GI 输入，见下面那段）；
 *  ④ 时域那两附件 + 两 pass 照 `decorateTaaPass` 的**提交形态**（`taa_out` + `taa_hist` +
 *     `taa_commit`）而不是乒乓——"乒乓编不过"的确切机制 → `kRtgiAccumName` 那族常量的声明处
 *     注释；去噪第一刀的二阶矩（accum2/hist2/commit2）逐字复制该形态，两对并列。
 *
 * 🔴 输入序 = barrier 发射序：trace 侧 depth 在前、gbuffer_normal 在后；temporal 侧 depth、
 * signal、hist、hist2（历史**排最后**，逐字照 taa pass 那条）；à-trous 侧 depth、normal、
 * accum、accum2、prev。各 pass 读的都是 geometry/temporal/上一轮刚写的内容，声明是**幂等**的
 * （不改变最终布局，只保证「本 pass 采样时布局已转换」这条保证来自图声明而不是「没人中途写它」
 * 的巧合——ssr_trace 那条延迟引信同因）。
 *
 * ## 门 `rtgi.sky_nee`（天空亮格显式采样）只动**两处**
 *
 *  ① 生产段多插一条 `rtgi_skynee`（trace 之后、temporal 之前）+ 多落一张 `rtgi_signal_nee`；
 *  ② `rtgi_temporal` 的 `g_signal` 输入边从 `rtgi_signal` 换成 `rtgi_signal_nee`。
 * 其余（history_fix / à-trous ×3 / upsample / 消费者边 / 帧末两条 commit）**一个字不改**——这正是
 * A/B 读数可归因的前提：换的只有「本帧 L 里有没有那一格天空的显式贡献」，时域/空间滤波/上采样/
 * 消费者四处逐字同图。
 * @param skyNee 门 `rtgi.sky_nee`（由 `decorateRtgiTraceOrThrow` 从配置透传；装饰器本体**不读配置**
 *               ——第二个读配置的地方 = 两条路径可以各自认为该自己上）
 */
bool decorateRtgiTracePass(RgGraphDesc& desc, bool skyNee) {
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

	// 全部附件的申报（规格/分工的逐条理由住在 helper 与常量族注释里；门开的 signal_nee 在这一份里）。
	appendRtgiAttachments(desc, skyNee);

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

	// ── 天空亮格显式采样（门 `rtgi.sky_nee`）：插在 trace **之后**、temporal 之前 ──
	// 它读 trace 本帧刚写的 `rtgi_signal`（布局链 trace(eGeneral) → 本 pass(SRO)，反过来插 =
	// 「读前置」编译期拒），写 `rtgi_signal_nee` 给 temporal 读。
	// 🔴 门关 = 这一整段不发生（pass 不落图、state 不查注册表、附件不落图），生产段条数因此是
	// **可变**的，下面所有插入下标都从 `temporalIdx` 走，不再写 `lightIdx + 常数`。
	size_t temporalIdx = lightIdx + 1;
	if (skyNee) {
		desc.passes.insert(desc.passes.begin() + static_cast<long>(temporalIdx), RgPassDesc{
			.name = std::string{kRtgiSkyNeePassName}, .kind = RgPassKind::compute,
			// state 名 = ComputeRegistry 的条目名（词表 = pass_vocabulary::kComputePassStates）。
			.state = std::string{kRtgiSkyNeePassName},
			// dispatch 尺寸来源 = 本 pass 自己写的那张半分辨率图（与 trace 同缩放）。
			.compute = RgComputeDesc{
				.workgroup = {8u, 8u, 1u},  // 与 rtgi_skynee.comp.slang 的 [numthreads(8,8,1)] 逐字一致
				.sizeFrom = std::string{kRtgiSignalNeeName},
			},
			.outputs = {RgPassAttachment{.attachment = std::string{kRtgiSignalNeeName},
				.usage = RgUsage::storageImageWrite}},
			// 输入序 = barrier 发射序：depth（geometry 刚写）、normal（geometry 刚写）、
			// signal（trace 刚写，🔴 排最后 = 它是本帧最新的一次写，barrier 链上必须在最末）。
			.inputs = {
				RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
					.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kGBufferNormalName},
					.usage = RgUsage::sampleRead},
				RgPassAttachment{.attachment = std::string{kRtgiSignalName},
					.usage = RgUsage::sampleRead}}});
		++temporalIdx;
	}

	// ── 时域那一档：temporal（本帧 + 上一帧累积 → accum + accum2）──
	// 插在 trace（门开时还有 skynee）**之后**：它读的是上游本帧刚写的 signal，布局链由这两条声明的
	// 先后决定；反过来插 = 「读前置」编译期拒。
	// 🔴 `g_signal` 读哪张图 = `skyNee` 单点决定（门开读 `rtgi_signal_nee`，门关读 `rtgi_signal`）。
	// 节点体那侧按**同一个** bool 选槽（`RtgiTemporal` 的构造参数），两边共用图侧这一个决定。
	const std::string signalName(skyNee ? std::string{kRtgiSignalNeeName}
		: std::string{kRtgiSignalName});
	desc.passes.insert(desc.passes.begin() + static_cast<long>(temporalIdx), RgPassDesc{
		.name = std::string{kRtgiTemporalPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRtgiTemporalPassName},
		// dispatch 尺寸来源 = 本 pass 自己写的 accum（不是 signal：signal 由上一条 pass 写，
		// precheckComputeOutputs 的"sizeFrom 必须命中本 pass 的 storageImageWrite 输出"拒它）。
		// ⚠ 本 pass 有**两条** storageImageWrite 输出（accum + accum2，同 extent），precheck
		// 只要求 sizeFrom 命中其一。
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 rtgi_temporal.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{kRtgiAccumName},
		},
		.outputs = {
			RgPassAttachment{.attachment = std::string{kRtgiAccumName},
				.usage = RgUsage::storageImageWrite},
			// 去噪第一刀：二阶矩与一阶矩同一条递推（同一个 α），一个 pass 一次 dispatch 写完
			// 两张——拆成两条 pass 要多一次全图 barrier，而它们连"哪些像素有效"的判断都共享。
			RgPassAttachment{.attachment = std::string{kRtgiAccum2Name},
				.usage = RgUsage::storageImageWrite}},
		// 输入序 = barrier 发射序：depth（geometry 刚写）、signal（上游刚写）、hist / hist2
		// （跨帧历史排最后，逐字照 decorateTaaPass 那条；两枚同生同死，相邻排一起）。
		// 🔴 signal 的**名字**由 `signalName` 单点决定（门关 = `rtgi_signal` 逐字不变；门开 =
		// `rtgi_signal_nee`）。这条边是「temporal 到底吃不吃 A 格那一项」的唯一开关，别在节点体里
		// 再判一次（两处各判 = 一边换了一边没换 = NEE 白付或双计）。
		.inputs = {
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
			RgPassAttachment{.attachment = signalName,
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiHistName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiHist2Name},
				.usage = RgUsage::sampleRead}}});

	// ── pass 三：探针先验（history-fix 后半，§6 刀 6）──
	// 读 temporal 本帧刚写的 accum / accum2 + geometry 的 depth / normal + 世界空间探针场
	// （9 张 SH9 3D 图，binding 36..45 由 rtgi_volume_field 声明），对**历史长度低**的像素用
	// 探针 E→L 补初值，其余逐字节拷贝；写 fixed / fixed2（à-trous 与帧末 commit 的源）。
	// 插在 temporal 之后、à-trous 之前：顺序反了 = 「读前置」编译期拒。
	// 🔴 下标 = `temporalIdx + 1`（temporal 刚插在它前面），不是写死的 `lightIdx + 2`——生产段条数
	// 随门 `rtgi.sky_nee` 变，写死的数会在门开时把 history_fix 插到 temporal **前面**。
	desc.passes.insert(desc.passes.begin() + static_cast<long>(temporalIdx) + 1, RgPassDesc{
		.name = std::string{kRtgiHistoryFixPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRtgiHistoryFixPassName},
		// sizeFrom = 自己的一阶矩输出（precheck 只要求命中一条 storageImageWrite）。
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 rtgi_history_fix.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{kRtgiFixedName},
		},
		.outputs = {
			RgPassAttachment{.attachment = std::string{kRtgiFixedName},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRtgiFixed2Name},
				.usage = RgUsage::storageImageWrite}},
		// 输入序 = barrier 发射序：depth（geometry）、normal（geometry）、accum / accum2
		// （temporal 刚写）。探针场的 9 张 3D 图不在图附件里（它们由烘焙持有的一次性资源），
		// 不产生图边。
		.inputs = {
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
			RgPassAttachment{.attachment = std::string{kGBufferNormalName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiAccumName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiAccum2Name},
				.usage = RgUsage::sampleRead}}});

	appendRtgiDenoiseTail(desc, temporalIdx + 2, depthName);
	return true;
}

}  // namespace RGL
