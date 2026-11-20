export module render_graph:decorate_rtgi;

import render_graph;       // RgGraphDesc / kRtgi* 契约常量 / kDepthName / kGBufferAttachments（主接口 export import 的叶子模块）
import :decorate_helpers;  // borrowDepthFromPriorWriter（与 :decorate 共用，2026-11-05 拆区）
import :decorate_rtgi_attach;  // 实时链全部附件的申报（两条臂各自独有 + 共用的去噪尾几张，2026-11-16 拆区）
import :decorate_rtgi_nrd; // NRD 形状尾的图声明（附件 + 三条 pass + commit，2026-11-10 第二刀拆区）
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
// ## 附件申报住在隔壁分区（`:decorate_rtgi_attach`，2026-11-16 拆出）
//
// 本文件**只**往 `desc.passes` 插 pass、给既有 pass 追加输入边；「哪些附件存在、什么规格」
// 整段（`appendRtgiAttachments` 与它的两个 helper）搬到 `:decorate_rtgi_attach`。缝 = 数据流
// 对象 + 失效形态双重边界，判据全文在新文件头；本文件只在第 ④ 步调它一次（装附件）。
// 触发点 = 本文件实测 495/500 代码行，而 à-trous 新增 `rtgi_nrd_len` 输入要往这里加一条读边
// ——按职责拆，不压行数不找空位（先例 = `:decorate_di` 那次的触发理由正是同一枚 495）。
//
// ## 图现在的形状（三条臂，共用同一条去噪尾）
//
// 对照臂（`restir = false`，出厂默认；生产段条数随门 `rtgi.sky_nee` 变，全链 8 或 9 pass + 2 blit）：
//  `rtgi_trace` →（门开：`rtgi_skynee`）→ `rtgi_temporal` → `rtgi_history_fix` →
//  `rtgi_atrous0/1/2` → `rtgi_upsample` → …既有 pass（light/transparent 采 `rtgi_diffuse_full`）…
//  → 帧末 `rtgi_commit`（fixed→hist）+ `rtgi_commit2`（fixed2→hist2）。
//
// ReSTIR 臂（`restir = true`，门 `rtgi.restir`，第 1 段无时间/空间复用；6 pass + 0 blit）：
//  `restir_init` → `restir_resolve` → `rtgi_atrous0/1/2` → `rtgi_upsample` → …同一条消费者边…
//  →（**无**帧末 commit：`rtgi_hist`/`rtgi_hist2` 在本臂没申报，唯一读者 `rtgi_temporal` 已被替换）
//
// 再去噪尾（门 `rtgi.nrd_shape`，蕴含 `rtgi.restir`；**图声明住在 `:decorate_rtgi_nrd`**，门关时
// 本文件对它的调用一次都不发生）：
//  `restir_resolve`（**尾在时多写一张** `rtgi_hitdist` = 被选中样本的原始米制命中距离，P1）→
//  **`rtgi_nrd_pack`**（四出：radiance / guides0 / guides1 / motion；输入侧尾在时多读一张 hitdist）→
//  **`rtgi_nrd_temporal`**（读四张 + 本帧 fixed2 + 两份 hist，写 accum 与 accum2 两张）→
//  `rtgi_atrous0/1/2`（`g_m1` 换读 accum、`g_m2` 换读 accum2，第三刀起两条矩同口径）→
//  **`rtgi_nrd_unpack`** → `rtgi_upsample`，帧末再补两条 1:1 blit：
//  **`rtgi_nrd_commit`**（accum→hist）与 **`rtgi_nrd_commit2`**（accum2→hist2）。
//  ⚠ 插入基准 `denoiseIdx` 因此**不**再等于「à-trous 第一条的下标」：pack 与 temporal 占掉前两格，
//    函数内部按 `nrdTail` 自己加二，调用方不必知道尾上多了几条（同 `skyNee` 让生产段条数可变
//    那次立的纪律）。
//
// 🔴 **两条臂只换生产段，不换第四格往后一个字**：`restir_resolve` 写的就是既有的
// `rtgi_fixed`/`rtgi_fixed2`，à-trous 认的「m1 是 L、m2 是它的二阶矩」那条口径没动 ⟹
// 三轮 à-trous、上采样、消费者 binding 52 全部零改动。这是本段读数能归因到
// 「reservoir 数学」一件事上的前提。
//
// 🔴 **两门同时开是接不起来的**：`rtgi.sky_nee` 补的是「trace 的本帧 L 里少算的那一格天空」，
// 而 `restir_init` 自己沿半球追射线查天空表、没有 signal 这个中间量。互斥判点在
// `decorateRtgiTraceOrThrow`（那里同时拿着三枚门），本装饰器不读配置、也不依赖它没漏判 ——
// `if (restir)` 那条分支根本不读 `skyNee`。
//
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
 * 刚写）、len（同一条 temporal 的第三条输出，门关档**整条缺席**）、prev（上一轮刚写；round 0 的
 * prev = accum，**不重复声明**——compile 拒"同 pass 引用同一附件两次"，而 shader 侧 g_m1/g_prev
 * 指同一枚堆槽由节点体的映射表兑现）。
 * @param stage      接线表里的一格
 * @param depthName  按角色反查到的 depth 附件名（「认角色不认名字」纪律，同 trace/temporal）
 * @param m1Name     `g_m1` 读哪张图（门 `rtgi.nrd_shape`：开 = `rtgi_nrd_accum`（temporal 的
 *                   一阶矩输出），关 = `rtgi_fixed`）。🔴 由调用点**单点**决定后传进来，本函数内不判门——
 *                   三轮各判一次 = 三处可以判得不一样（一轮读新图、两轮读旧图，画面"能动"
 *                   而没有任何一条断言会红）。节点体 `RtgiAtrous` 吃同一个 bool 选同一枚堆槽。
 * @param m2Name     `g_m2` 读哪张图（第三刀：开 = `rtgi_nrd_accum2`（temporal 的**二阶矩**输出），
 *                   关 = `rtgi_fixed2`）。与 `m1Name` **同一条判据、同一个来源**：à-trous 算的
 *                   `var = max(0, m2 − m1²)` 要求两条矩同口径，两条边各判一次门 = 可以判得一边
 *                   新一旧，而那正是本刀要修的病的**反向版本**（m1 累积、m2 瞬时 → p99 反升）。
 *                   所以它是**参数**而不是在本函数里 `if (nrdShape)`——三轮各判一次 = 三处真相。
 * 另有一条**恒发**的 `gbuffer_metalrough` 读边（2026-11-19 噪点批：法向边缘停止的 σ 吃中心格
 * 粗糙度）。它不随门变 —— 与 `lenName` 那条「门关连附件都没有」不同，metalrough 在 deferred 图
 * 里每一档都在。🔴 2026-11-20 B′ 起**读不读 = 这一臂吃哪枚编译产物**（门关 / legacy 档那枚里
 * 连 binding 声明都没有，见 `rtgi_realtime_denoise.cppm::atrousSpvPath`），**边照发**：
 * 附件在不在图里与谁读它是两件事，按门分叉边只会让图形态多出一种档去证明它是空的。
 *
 * @param lenName    `g_len`（σ_l 的逐像素历史长度）读哪张图，**空 = 本档不吃这张图**。
 *                   🔴 取值只准来自 `render_graph.cppm::rtgiAtrousLenName(nrdTail)`（门关返回空），
 *                   本函数内不判门，理由逐字同上面那两条；节点体吃同一个函数的返回值决定领不领
 *                   那枚采样槽（图边与描述符各写一份迟早漂）。空串时**不发边**：门关档那张图
 *                   根本不存在（`:decorate_rtgi_nrd` 整段不落地），发边 = 图编译期"引用未申报附件"。
 */
RgPassDesc rtgiAtrousPassDesc(const RtgiAtrousStage& stage, const std::string& depthName,
	std::string_view m1Name, std::string_view m2Name, std::string_view lenName) {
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
			// 中心格粗糙度（法向门的 σ_eff = σ_n + r⁴；2026-11-19 噪点批）。🔴 **所有臂都发这条
			// 边**（不像 `lenName` 那样按门发 / 别名）：`gbuffer_metalrough` 是 deferred G-buffer
			// 契约表的成员，每一档的图里都在 ⟹ 读不读由"这一臂吃哪枚编译产物"决定（唯一决定点
			// = 节点体 `atrousNormalRoughAware` + `atrousSpvPath`；OFF 态那枚 SPV 里连 binding 7
			// 都没有，那一臂的 mapping 也就少烘一条——少烘是安全方向，多烘才是 VVL 那一条）。
			RgPassAttachment{.attachment = std::string{kGBufferMetalRoughName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{m1Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{m2Name},
				.usage = RgUsage::sampleRead}}};
		// 🔴 只有**门开**才有这条边（`lenName` 空 = 门关，那张附件在本档根本不申报）。
		// 节点体 `RtgiAtrous` 吃**同一个** `rtgiAtrousLenName()` 的返回值决定领不领那枚采样槽
		// （图边与描述符各写一份迟早漂；门关那一档两边都"没有"：这边不发边、那边把描述符
		// 别名到本轮 g_m1，因为 SPV 无条件声明了 binding 6）。
		if (!lenName.empty())
			pass.inputs.push_back(
				RgPassAttachment{.attachment = std::string{lenName},
					.usage = RgUsage::sampleRead});
	// 🔴 这条判据比的是**接线表里的 prev**，不是上面那个 `m1Name`：门关时 m1 == prev == fixed，
	// 同一条 pass 引用同一附件两次会被 compile 拒，所以 round 0 不重复声明。门开（nrd_shape）时
	// m1 换成了 `rtgi_nrd_accum`，round 0 的 prev 仍是 `rtgi_fixed`——**仍不声明**：
	// ① 布局上不需要（本帧最后一次动 fixed 的是 pack，已把它转成 SRO，此后无人写它；
	//    第二刀在 pack 与本 pass 之间又插了一条 temporal，那条 pass **不碰** fixed，
	//    所以这条豁免与插入的条数无关——它依赖的是「没人再写它」，不是「紧邻」）；
	// ② 节点体的 `g_prev` 按 `stage.prevName` 取槽，与 m1 的槽各自独立，两边都指对了图。
	// 把这条判据改成 `!= m1Name` 会让 round 0 多一条 fixed 输入边（不红，只是多一条 barrier），
	// 但也**不会**修好任何东西——所以别"顺手统一"，两态各自的理由写在上面。
	if (stage.prevName != kRtgiFixedName)
		pass.inputs.push_back(
			RgPassAttachment{.attachment = std::string{stage.prevName},
				.usage = RgUsage::sampleRead});
	return pass;
}

/**
 * 去噪尾**三条换名的输入边**读哪张图（m1 / m2 / upsample 的 diffuse）——一个决定，不是三个。
 * 第四个成员 `len`（σ_l 的历史长度，2026-11-16）**不是**换名、而是"有没有"：门关 = 空串
 * （那边连附件都不申报），取值只准走 `render_graph.cppm::rtgiAtrousLenName`（理由见函数体那条 🔴）。
 *
 * ## 为什么这是一条缝（抽函数的判据 = 职责，不是"函数太长了"）
 *
 * `appendRtgiDenoiseTail` 的工作是「按顺序把 pass 插进图、把帧末 commit 落账」；而「门开时这
 * 三条输入边各改指哪张图」是**另一个问题**，它有一条独立的不变式：
 *  🔴 三条**同进同退**。第三刀之前这条不变式是断的（m1 换、m2 不换），症状不是崩溃而是白墙
 *     逐像素 p99 0.789→1.598——à-trous 算 `var = max(0, m2 − m1²)`，两条矩来自不同口径。
 *     摊在调用点的三个分元算子**表达不了**"必须一起"，收成一个函数的三个返回值才表达得了。
 * 而节点体 `RtgiAtrous` 吃的是**同一个** bool 选同三枚堆槽（图边与描述符是两条独立的路，
 * 各写一份迟早漂）。
 *
 * ⚠ m1 从第二刀起是 **temporal 的输出** `rtgi_nrd_accum`（不是 pack 的 radiance）：空间滤波要
 *   吃**已经过时域复用**的那一份（与 `restir_spatial` 读 temporal 输出而非 init 输出同一条
 *   判据方向）。m2 从第三刀起同理换成 `rtgi_nrd_accum2`。
 */
struct RtgiDenoiseTailNames {
	std::string_view m1;        ///< à-trous 的 g_m1
	std::string_view m2;        ///< à-trous 的 g_m2
	std::string_view upsampleIn;///< upsample 的 g_diffuse
	std::string_view len;       ///< à-trous 的 g_len（**空 = 门关，不发这条读边**）
};

/** 上面那条不变式的**唯一实现点**：门关三枚全指旧尾，门开三枚全指 nrd 尾（不许拆开各判）。 */
constexpr RtgiDenoiseTailNames rtgiDenoiseTailNames(bool nrdTail) {
	if (!nrdTail)
		return {kRtgiFixedName, kRtgiFixed2Name, kRtgiDiffuseName, {}};
	// 🔴 第四枚 `len` **不在**这里写字面量，也不在这里判一次门：取值入口 =
	// `render_graph.cppm::rtgiAtrousLenName`（节点体吃的是**同一个函数**）。在这里再写一份
	// `nrdTail ? kRtgiNrdLenName : {}` 就是两个真相源——两边各改一半的现场是"图边挂了、描述符
	// 指别名"或反之，前者静默（采到上一轮的图）、后者响亮（VVL）。
	return {kRtgiNrdAccumName, kRtgiNrdAccum2Name, kRtgiNrdDiffuseName,
		rtgiAtrousLenName(nrdTail)};
}

/**
 * 实时链的**后半段**（[NRD pack] + à-trous 三轮 + [NRD unpack] + 全分辨率上采样 + 消费者边 +
 * 帧末提交）。
 *
 * 从 `decorateRtgiTracePass` 拆出的判据 = 代码行红线（主函数 > 100）+ 职责可分：前半 =
 * 三条生产 pass（trace / temporal / history_fix）的插入；本段 = 去噪/上采样与**消费者/提交**
 * 这类"接线收尾"。纯搬移，行为零变化。
 *
 * @param desc       图声明（原地插入 pass、追加消费者输入边、追加帧末 blit）
 * @param denoiseIdx 本轮插入基准下标 = **生产段最后一条 pass 之后**的位置（`rtgi_trace` 之后是
 *                   `lightIdx + 1`，门 `rtgi.sky_nee` 开时中间多一条 `rtgi_skynee` ⟹ `+2`；
 *                   ReSTIR 臂生产段只有两条 ⟹ `lightIdx + 2`）。
 *                   🔴 它**不是** `lightIdx`：本函数原来直接吃 `lightIdx` 再 `+3`，那是"生产段恰好
 *                   三条"的硬编码；天空亮格那一刀让生产段条数变成可变的，基准只能由唯一知道条数的
 *                   调用方给（在两个地方各数一遍 pass 条数 = 加一条 pass 就静默错位的第二个真相源）。
 * @param depthName  按角色反查到的 depth 附件名
 * @param restir     门 `rtgi.restir`：true = **不发**帧末那两条 `rtgi_commit*` blit
 *                   （它们要写的 `rtgi_hist`/`rtgi_hist2` 在本臂没申报，唯一读者 `rtgi_temporal`
 *                   也被替换掉了）。理由全文在函数体那条 🔴。
 * @param spatial    门 `rtgi.restir_spatial`：只影响 ReSTIR 臂帧末四条 `restir_commit*` 的**源**
 *                   （开 = spatial 输出，关 = temporal 输出；标准 ST-ReSTIR 的跨帧累积）。
 * @param nrdShape   门 `rtgi.nrd_shape`：与 `restir` 合取成 `nrdTail` 后决定五件事（同进同退）——
 *                   ① à-trous 之前插 `rtgi_nrd_pack` + `rtgi_nrd_temporal`、② à-trous 之后 /
 *                   upsample 之前插 `rtgi_nrd_unpack`、③ à-trous 的 `g_m1` **与 `g_m2`** 换读
 *                   temporal 的两条输出（第三刀起 m2 也换，两条必须同进同退）、④ upsample 的
 *                   `g_diffuse` 换读 `rtgi_nrd_diffuse`、⑤ 帧末补**三**条 commit（accum→hist、
 *                   accum2→hist2、len→hist_len，第三条是第六刀）。
 *                   🔴 为假时**所有 pass / 输入边 / commit 逐字保持原样**（出厂四枚逐位锚的前提），
 *                   插入下标也不漂：`nrdTail` 为假时三处 insert 与那三条 commit 都不发生，
 *                   `atrousIdx` 的推进与改之前逐字相同。
 */
/** 真 NRD 尾：pack → adapter → external → external_unpack；返回下一个插入下标。 */
size_t appendRtgiNrdExternalPasses(RgGraphDesc& desc, size_t idx, const std::string& depthName) {
	desc.passes.insert(desc.passes.begin() + static_cast<long>(idx++),
		// 🔴 外部尾**恒**不带分通道档那两条边（读 specularDemod / 写 `_spec` radiance）：两条臂
		//   互斥（判点 = `decorateRtgiTracePass` 里那条合取 + `main_graph.cppm` 的拒启动），
		//   而真 NRD 尾自己完成"分通道 + 重建"。这里传常量 `false` 而不是把 splitTail 透传进来：
		//   透传 = 让"两枚互斥的门"在这条支线上还有可能同时为真，而那条形态没有定义。
		rtgiNrdPackPassDesc(depthName, /*splitTail=*/false, /*wetSpecFilter=*/false));
	desc.passes.insert(desc.passes.begin() + static_cast<long>(idx++),
		rtgiNrdAdapterPassDesc(depthName));
	desc.passes.insert(desc.passes.begin() + static_cast<long>(idx++),
		rtgiNrdExternalPassDesc());
	desc.passes.insert(desc.passes.begin() + static_cast<long>(idx++),
		rtgiNrdExternalUnpackPassDesc());
	return idx;
}

/** 自研尾：pack → temporal → à-trous×3 →（分通道档再走一遍 specular 那一路）→ unpack；返回下一个插入下标。 */
size_t appendRtgiNrdSelfPasses(RgGraphDesc& desc, size_t idx, const std::string& depthName,
	std::string_view m1Name, std::string_view m2Name, std::string_view lenName,
	bool splitTail, bool wetSpecFilter) {
	desc.passes.insert(desc.passes.begin() + static_cast<long>(idx++),
		rtgiNrdPackPassDesc(depthName, splitTail, wetSpecFilter));
	desc.passes.insert(desc.passes.begin() + static_cast<long>(idx++),
		rtgiNrdTemporalPassDesc(rtgiNrdMomentsName(splitTail, /*specPath=*/false),
			/*specPath=*/false, splitTail));
	for (const auto& stage : kRtgiAtrousStages)
		desc.passes.insert(desc.passes.begin() + static_cast<long>(idx++),
			rtgiAtrousPassDesc(stage, depthName, m1Name, m2Name, lenName));
	// ── P2a 第 2 步：specular 那一路（**同一条链的第二次**，不是第二套实现）───────────────
	// 🔴 排在 diffuse 那一路**之后**、unpack 之前：只有"diffuse 链先完成"这一条是承重的
	//   （unpack 要同时读 `rtgi_diffuse` 与 `rtgi_diffuse_spec`，两路的写者都必须在它之前）；
	//   两路之间没有数据边（guides / motion / variance 是两条**只读**的共享输入，读读不冲突），
	//   所以这里不需要交错，也不需要第二份 guides。
	// 🔴 三条 à-trous 的 m1/m2/len 换成 `_spec` 那一族（`rtgiNrdSignalNames(true)`），**表**换成
	//   `kRtgiAtrousStagesSpec`，其余（workgroup / step / depth / normal / SPV）与上面那三条
	//   逐字相同 —— "不许复制 shader"在本文件的全部落地就是这两行换名。
	if (splitTail) {
		const auto spec = rtgiNrdSignalNames(/*specPath=*/true);
		desc.passes.insert(desc.passes.begin() + static_cast<long>(idx++),
			rtgiNrdTemporalPassDesc(rtgiNrdMomentsName(splitTail, /*specPath=*/true),
				/*specPath=*/true, splitTail));
		for (const auto& stage : kRtgiAtrousStagesSpec)
			desc.passes.insert(desc.passes.begin() + static_cast<long>(idx++),
				rtgiAtrousPassDesc(stage, depthName, spec.accum, spec.accum2, spec.len));
	}
	// ── P4a 能力组（合取 `splitTail && wet_spec_filter`）：spec 那一路的湿面加权后置滤波 ──
	// 🔴 位置承重：排在 **spec 三轮之后、unpack 之前**——unpack 的 `g_specular` 输入名由
	//   `rtgiNrdSpecFilteredName` 指向本 pass 的输出（开档），所以本 pass 必须是它的写者且在前。
	// 🔴 **不是** à-trous 的第 4 轮（`kRtgiAtrousStagesSpec` 那条 static_assert 要求两路轮数与
	//   逐轮 step 逐字相同；加轮 = 要么破坏它、要么给不想要第 4 轮的 diffuse 路也加上）。
	//   形态 = 独立 pass + 独立附件 + 独立门，理由全文 → docs/denoiser_replay_plan.md §5.5。
	if (wetSpecFilter)
		desc.passes.insert(desc.passes.begin() + static_cast<long>(idx++),
			rtgiWetSpecFilterPassDesc(depthName));
	desc.passes.insert(desc.passes.begin() + static_cast<long>(idx++),
		rtgiNrdUnpackPassDesc(splitTail, wetSpecFilter));
	return idx;
}

/** 非 NRD 尾：只有 à-trous×3；返回下一个插入下标。 */
size_t appendRtgiAtrousOnly(RgGraphDesc& desc, size_t idx, const std::string& depthName,
	std::string_view m1Name, std::string_view m2Name, std::string_view lenName) {
	for (const auto& stage : kRtgiAtrousStages)
		desc.passes.insert(desc.passes.begin() + static_cast<long>(idx++),
			rtgiAtrousPassDesc(stage, depthName, m1Name, m2Name, lenName));
	return idx;
}

/** 按臂插入去噪段 + upsample + 消费者边 + 帧末 commit；三条形态互斥见函数体。 */
void appendRtgiDenoiseTail(RgGraphDesc& desc, size_t denoiseIdx, const std::string& depthName,
	bool restir, bool spatial, bool nrdShape, bool nrdExternal, bool splitTail,
	bool wetSpecFilter) {
	// 🔴 `nrdTail` 是本函数内**唯一**一处把两枚门折成一个量的地方（与 `appendRtgiAttachments`
	// 里那条同形）：附件申报与 pass 插入分在两个函数，各折一次迟早漂。
	// ⚠ P1 起这个合取的**消费者**从两个变三个（`insertRestirPasses` 的 hitdist 输出边），第三个折点在
	//   调用点（那里 `restir` 已为真，所以传的是 `nrdShape`）。合取本身仍只在上面那一行折。
	const bool nrdTail = restir && nrdShape;
	// 三条换名的输入边读哪张图（**一个决定**，同进同退的理由见 `rtgiDenoiseTailNames`）。
	const auto tailNames = rtgiDenoiseTailNames(nrdTail);
	const std::string_view m1Name = tailNames.m1;
	const std::string_view m2Name = tailNames.m2;
	const std::string_view upsampleInName = tailNames.upsampleIn;
	const std::string_view lenName = tailNames.len;   // 门关 = 空（不发读边，见 rtgiAtrousPassDesc）

	// ── NRD 入口两条（门 `rtgi.nrd_shape`）：依次插在三轮 à-trous **之前** ──
	// pack 读生产段刚写的 `rtgi_fixed` + 三张全分辨率 G-buffer（布局链 resolve(eGeneral) →
	// pack(SRO)，反过来插 = 读前置编译期拒），写四张半分辨率图；temporal 读那四张 + 跨帧历史，
	// 写 `rtgi_nrd_accum` 给三轮 à-trous 的 `g_m1` 读。两条的先后**不能换**：temporal 的输入
	// 由 pack 本帧刚写，换序 = 读前置当场拒（响亮，不是静默）。
	// 三条形态互斥：真 NRD 尾 / 自研 NRD 形状尾 / 原 à-trous 尾。分支收在这里，下面只有
	// 共用的 upsample + 消费者 + 帧末 commit。
	size_t atrousIdx = denoiseIdx;
	if (nrdTail)
		atrousIdx = nrdExternal
			? appendRtgiNrdExternalPasses(desc, denoiseIdx, depthName)
			: appendRtgiNrdSelfPasses(desc, denoiseIdx, depthName, m1Name, m2Name, lenName,
				splitTail, wetSpecFilter);
	else
		atrousIdx = appendRtgiAtrousOnly(desc, denoiseIdx, depthName, m1Name, m2Name, lenName);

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
			// 中心查询像素的粗糙度（法向门 σ_eff = σ_n + r⁴，2026-11-19 噪点批；推导 →
			// `rtgi_atrous_kernel.slang::rtgiNormalEdgeSigma`）。🔴 **所有臂都发**这条边，理由逐字
			// 同上面 `rtgiAtrousPassDesc` 里那一条：附件恒在，读不读由 push 位决定，而 mapping
			// 必须覆盖 SPV 声明的每条 binding。两路的门位同源（同一个 `splitTailArm`），否则
			// 边缘停止强度在 à-trous 与上采样之间分叉 = 交付读数里掺进「两种核」。
			RgPassAttachment{.attachment = std::string{kGBufferMetalRoughName},
				.usage = RgUsage::sampleRead},
			// 🔴 读哪张 = `upsampleInName` 单点决定（门关 = `rtgi_diffuse` 逐字不变；
			// nrd_shape 开 = `rtgi_nrd_diffuse`）。节点体 `RtgiUpsample` 吃**同一个 bool** 选同
			// 一枚堆槽——图边与描述符是两条独立的路，各写一份迟早漂（本仓实测过只改一边的静默错）。
			RgPassAttachment{.attachment = std::string{upsampleInName},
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

	// ── 帧末：历史提交（把本帧的结果抄进 history 附件，供下一帧跨帧读）──
	// 放图末使本帧所有对源的读先于提交完成；下一帧的跨帧读由 history 的帧首 barrier 建立依赖。
	// 逐字照 decorateTaaPass 的 taa_commit。两端同格式、同半分辨率 ⟹ `recordBlitPass` 那条
	// 1:1 拷贝（不是缩放，缩放就不是"提交历史"了；1:1 档的 filter = NEAREST 的理由在
	// vkrenderer_passrec 那条注释）。
	//
	// 🔴 **两条臂提交的是不同的东西**：
	//  · 对照臂 = `fixed → hist`、`fixed2 → hist2`（去噪链的一阶/二阶矩）。
	//  · 实验臂（第 2 段起）= temporal 的**四张**输出 → 四张 hist；spatial 门开时改提交
	//    spatial 的四张（`restirCommits(spatial)`）—— 下一帧 temporal 读到的就是上一帧最终的
	//    spatial reservoir，这是标准 ST-ReSTIR 的跨帧累积。第 1 段那条"本臂没有跨帧历史"的
	//    定义已经随 temporal 一起作废；留着 `if (restir) return;` 而不补这四条 = 四张
	//    `history = true` 的附件**本帧无人写** ⟹ 编译期⑤当场拒（响亮，不是静默）。
	//    反过来，附件不存在时这里再 push blit 就是引用未知附件，compile 也当场拒。
	if (restir) {
		// 🔴 配对关系由 `RgHistoryCommit` 这个**三元组**表达（pass 名 + 源 + 目的住同一个元素），
		// 而不是三份平行列表按下标对齐 —— 错位不会崩、不会报错，只会让"normal/M"读到上一帧的
		// "radiance/age"，那是一整类不报错的垃圾。第 2.5 段从 4 条涨到 7 条之后这条更要紧。
		for (const auto& c : restirCommits(spatial))
			desc.passes.push_back(RgPassDesc{
				.name = std::string{c.passName}, .kind = RgPassKind::blit,
				.outputs = {RgPassAttachment{.attachment = std::string{c.destination},
					.usage = RgUsage::transferWrite}},
				.inputs = {RgPassAttachment{.attachment = std::string{c.source},
					.usage = RgUsage::transferRead}}});
		// ── NRD 尾自己的两条历史提交（门 `rtgi.nrd_shape`）：accum→hist、accum2→hist2 ──
		// 🔴 它们**不在** `restirCommits()` 那张表里，是刻意的：那张表按 `spatial` 换源、七条同生
		// 同死（都是 ReSTIR reservoir 面），而这两条由**另一枚门** `rtgi.nrd_shape` 决定、源是
		// 去噪尾的 accum。并进那张表 = 「spatial 换档」与「nrd 开关」两件不相干的事共用一个判点，
		// 而 nrd 尾的 accum 在 spatial 换档时**不该**跟着换。
		// 🔴 排在 restir 那七条**之后**：本帧对两张 accum 的读（à-trous 三轮读 accum）此时都已
		// 声明完，提交走的是图末那条「所有读先于写」的通用纪律（逐字同 `rtgi_commit` 的理由）。
		// 两条由 `appendRtgiNrdCommits` 内部的一张 `RgHistoryCommit` 三元组表发出——第三刀涨到
		// 两条之后，"commit 把 accum2 提交进 hist" 这种错位在类型上表达不出来（先例 =
		// `kRestirCommits`），本处因此只留一个调用而不写两段字面量。
		if (nrdTail && !nrdExternal)
			appendRtgiNrdCommits(desc, splitTail);
		return;
	}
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

/**
 * **对照臂**（`restir = false`，出厂默认）的生产段：`rtgi_trace` →（门开：`rtgi_skynee`）→
 * `rtgi_temporal` → `rtgi_history_fix`，四条 pass。逐字搬自本刀之前住在
 * `decorateRtgiTracePass` 里的那四段，**接线一字未改**（改一个字就是拿对照臂的出厂锚给实验臂买单）。
 *
 * 从装饰主函数拆出的判据 = **臂**（与 `insertRestirPasses` 是同一条边界的两半）：两条臂的生产段
 * 没有一行共享，而函数体红线（100 行）只是把这条早就存在的边界显式化了。留在主函数里的是
 * 两条臂**共享**的四步：找锚点、查 G-buffer 契约、反查 depth、装附件。
 * @return 去噪段的插入基准下标 = 生产段最后一条之后（= `temporalIdx + 2`）。🔴 由本函数返回
 *         而不是调用方写死，理由逐字同 `appendRtgiDenoiseTail` 的 `denoiseIdx` 那条。
 */
size_t insertRtgiLegacyPasses(RgGraphDesc& desc, size_t lightIdx, const std::string& depthName,
	bool skyNee) {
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

	return temporalIdx + 2;
}

/**
 * 第 2 段新增的那条 pass：`restir_temporal`，插在 `restir_init` 之后（= `lightIdx + 1`）。
 *
 * 从 `insertRestirPasses` 单拆出来的判据 = **pass**（一条 pass 一个函数，与那条函数按"臂"
 * 拆是同一条边界的更细一层）。它有自己的 16 条绑定、自己的历史换代判据，而失效形态
 * （历史错位 / 邻域图案写反 / Jacobian 与重加权只做一个）与 init 或 resolve 的都不重叠。
 *
 * 输入序 = barrier 发射序：depth、normal（geometry 刚写）→ init 的四张（本帧刚写）→
 * **四张历史排最后**（跨帧读，逐字照 `decorateTaaPass` / `insertRtgiLegacyPasses` 那条）。
 * @param lightIdx 锚点下标；本函数假定 init 已占住 `lightIdx`
 */
void insertRestirTemporalPass(RgGraphDesc& desc, size_t lightIdx, const std::string& depthName) {
	desc.passes.insert(desc.passes.begin() + static_cast<long>(lightIdx) + 1, RgPassDesc{
		.name = std::string{kRestirTemporalPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRestirTemporalPassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 restir_temporal.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{kRestirTemporal0Name},
		},
		// 输出：temporal 的四张图**一起**接（少一张的失效形态逐字同 init 那条：那条通道指到
		// 别的图的 storage 槽，画面照动、compile 照过、VVL 照静默）。
		.outputs = {
			RgPassAttachment{.attachment = std::string{kRestirTemporal0Name},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRestirTemporal1Name},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRestirTemporal2Name},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRestirTemporalMetaName},
				.usage = RgUsage::storageImageWrite}},
		.inputs = {
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
			RgPassAttachment{.attachment = std::string{kGBufferNormalName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRestirReservoir0Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRestirReservoir1Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRestirReservoir2Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRestirVarianceName},
				.usage = RgUsage::sampleRead},
			// ── 四张跨帧历史（上一帧的最终输出；spatial 关 = temporal，spatial 开 = spatial）──
			// 🔴 这四条边是 `history = true` 的**读前置豁免**的唯一来源：漏一条 = 编译期按
			// "本帧没人写过它就读"报错（那是响亮失败，不是静默读到垃圾）。
			RgPassAttachment{.attachment = std::string{kRestirHist0Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRestirHist1Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRestirHist2Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRestirHistMetaName},
				.usage = RgUsage::sampleRead},
			// ── 第 2.5 段：上一帧 primary 接收面的三张历史（表面匹配/Jacobian 的旧接收面 + 材质）──
			// 🔴 这三条边是本段的全部意义：没有它们，temporal 只能拿当前 G-buffer 近似
			// 上一帧表面（读数：接受率 100%、切机位后也不拒）。
			RgPassAttachment{.attachment = std::string{kRestirSurfaceHist0Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRestirSurfaceHist1Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRestirSurfaceHist2Name},
				.usage = RgUsage::sampleRead}}});
}

/**
 * 第 3 段新增的那条 pass：`restir_spatial`，插在 `restir_temporal` 与 `restir_resolve` 之间
 * （= `lightIdx + 2`）。与 `insertRestirTemporalPass` 同一条拆法（**一条 pass 一个函数**）。
 *
 * ## 它读什么、为什么读 temporal 而不是 init
 *
 * 输入 = depth + normal + **temporal 本帧刚写的四张**（本像素与 8 个邻居同一组输入）。
 * 规格 §6.1 的 pass 顺序就是 temporal → spatial，spatial 合并的是"已经过时域复用"的那一份。
 * 🔴 本臂（k4n，`kMaxHistoryLength = 0`）下 temporal 是**透传**（历史权重归 0），
 *   所以"读 temporal 的输出"与"读 init 的输出"逐位相同 ⟹ k4n 无 spatial 与 k4n+spatial
 *   的差**只**归因到 spatial 这一件事，不掺"输入换了"这一项。
 *
 * ## 为什么它不新增 commit blit、也不新增 history 附件
 *
 * 本段**自己没有跨帧输入**（只读本帧 temporal 输出），所以结构上不会产生"历史还没重建好"
 * 那类运动瞬态；但门开时下一帧 temporal 读的是**本帧 spatial 的输出**（标准 ST-ReSTIR 的
 * 跨帧累积，→ `restir_spatial.comp.slang` 文件头「与规格（§3.3）的差异 ④」）。它不新增 blit /
 * history 附件，只切换既有四条 `restir_commit*` 的源（`kRestirCommitsSpatial`）。
 *
 * ## 少见的两条：无 `historyValid`、无 sceneTaa
 *
 * push 比 temporal 少一枚 `historyValid`（没有历史可判），SPV 里也只有 `sceneHeader`(22)
 * 一条 ConstantBuffer（不重投影）⟹ 节点体的 mapping 表比 temporal 短一截。
 * 这两条都是**判据**：多映射一条没声明的描述符 = VVL 报布局不符。
 */
void insertRestirSpatialPass(RgGraphDesc& desc, size_t lightIdx, const std::string& depthName) {
	desc.passes.insert(desc.passes.begin() + static_cast<long>(lightIdx) + 2, RgPassDesc{
		.name = std::string{kRestirSpatialPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRestirSpatialPassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 restir_spatial.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{kRestirSpatial0Name},
		},
		.outputs = {
			RgPassAttachment{.attachment = std::string{kRestirSpatial0Name},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRestirSpatial1Name},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRestirSpatial2Name},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRestirSpatialMetaName},
				.usage = RgUsage::storageImageWrite}},
		// 输入序 = barrier 发射序：depth、normal、albedo（geometry 刚写）→ temporal 的四张
		//（本帧刚写）。albedo 只服务材质相似判据（白墙 vs 门板）。
		// 🔴 四条 temporal 边是本 pass 的全部数据来源：漏一条 = 那条通道指到别的图的 storage 槽
		//（画面照动、compile 照过、VVL 照静默），机器判据 = 本文件末尾那条条数断言 +
		//  tests/test_render_graph.cppm 的 Stage 3 正反双向。
		.inputs = {
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
			RgPassAttachment{.attachment = std::string{kGBufferNormalName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kGBufferAlbedoName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRestirTemporal0Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRestirTemporal1Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRestirTemporal2Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRestirTemporalMetaName},
				.usage = RgUsage::sampleRead}}});
}

/**
 * `restir_resolve`（第 3 段 final shading）的图声明：读 temporal/spatial 刚写的四张 + init 的
 * 四张 + depth/normal，写既有的 `rtgi_fixed` / `rtgi_fixed2`，外加三条**按名可选**的输出边
 * （`rtgi_hitdist` + 两路方差）。从 `insertRestirPasses` 里整块搬出（P2b，2026-11-18）。
 *
 * ## 为什么这是一条缝（判据 = 职责边界，不是"上面那个函数长了"）
 *
 *  ① **两件事**：`insertRestirPasses` 管的是**次序**（四条 pass 插在哪、`light` 被推后几格、
 *     返回值 = 去噪尾基准），本函数管的是一条 pass **内部**读哪张写哪张。原判据 ⑨ 之所以要
 *     钉"下标全序"，就是因为这两件事混在一处时，"给 resolve 多挂一条边"与"生产段多一条 pass"
 *     会在同一个函数体里抢同一个 `lightIdx`。
 *  ② **失效形态不同**：次序错的现场是 `light` 读到本帧没人写过的图（去噪整段落到 light 之后）；
 *     本函数内错一条边的现场是"图边指 A 而描述符指 B"。前者响在图编译或画面整体，后者静默。
 *  ③ 搬出后那个"本文件最脆的一行"（`desc.passes[lightIdx + (spatial ? 3 : 2)]`，原来抄了
 *     **四**遍）**只剩一处**，且就在插入语句里；本函数体内不再有任何下标算术。
 * 先例 = 同文件的 `rtgiAtrousPassDesc` / `insertRestirTemporalPass` / `insertRestirSpatialPass`
 * ——一条 pass 一个函数是本模块既有的形态，本文件只是最后一条还写在外面的补齐。
 *
 * @param hitDistName / momentsName / momentsSpecName 三条**按名可选**输出（空串 = 本档不发这条
 *        边）。🔴 三条共用同一个挂载循环：它们的契约逐字相同（名字由 `render_graph.cppm` 的
 *        `rtgiHitDistName` / `rtgiFixedVarianceName` / `rtgiFixedVarianceSpecName` 决定，节点体
 *        `ensureResolveAuxSlot` 吃**同一批返回值**决定领真槽还是别名），分三段写 = 同一个契约
 *        三份字面量，加第四张时必然漏抄那个下标表达式。
 */
RgPassDesc restirResolvePassDesc(const std::string& depthName, bool spatial,
	std::string_view hitDistName, std::string_view momentsName,
	std::string_view momentsSpecName) {
	RgPassDesc pass{
		.name = std::string{kRestirResolvePassName}, .kind = RgPassKind::compute,
		.state = std::string{kRestirResolvePassName},
		// sizeFrom = 自己的一阶矩输出（precheck 只要求命中一条 storageImageWrite）。
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 restir_resolve.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{kRtgiFixedName},
		},
		.outputs = {
			RgPassAttachment{.attachment = std::string{kRtgiFixedName},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRtgiFixed2Name},
				.usage = RgUsage::storageImageWrite}},
		// 输入序 = barrier 发射序：depth（geometry 刚写）+ 四张 reservoir 面（下面按门追加）。
		// 🔴 那四张的名字**只有一个主人** = `restirResolveImageNames(spatial)`：门开吃 spatial
		//   的输出，门关吃 temporal 的四张。节点体 `RtgiRestirResolve` 吃**同一个函数**取同下标
		//   的堆槽 —— 图边与描述符是两条独立的路，各写一份迟早漂（本仓实测过只改一边的静默错，
		//   理由写在 `restirResolveImageNames` 上）。判据 = tests/test_render_graph.cppm 的
		//   正反双向（读该读的四张 + **不读**另一批四张），两档门各测一遍。
		// ⚠ 第 5 刀起本 pass **要读** gbuffer_normal：天空亮格的 NEE 项要 cosθ（门
		//   `rtgi.sky_nee`）。🔴 这条边**不按门分叉** —— 节点体 `RtgiRestirResolve` 恒绑
		//   g_normal/g_tlas/sceneHeader，图边也恒在。两边同进同退，否则就是本仓实测过的那条
		//   "图边指 A 而描述符指 B"的静默错（那条注释就在下面两行之上，不重述）。
		//   门关时的代价 = 一条 sampleRead barrier，而 gbuffer_normal 本来就被 à-trous 与
		//   upsample 读，布局转换不额外发生。
		// ⚠ 本 pass 仍**不读** init/temporal 之外的色附件：色度已在 reservoir.radiance 里。
		.inputs = {
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
			RgPassAttachment{.attachment = std::string{kGBufferNormalName},
				.usage = RgUsage::sampleRead}}};
	// 三条**按名可选**的输出边（`rtgi_hitdist` + 两路方差），空名 = 本档不发这条边。
	// 🔴 三条同一条契约、一个落点：名字各自只准来自 `render_graph.cppm` 的那三个具名函数
	//   （`rtgiHitDistName` / `rtgiFixedVarianceName` / `rtgiFixedVarianceSpecName`），节点体
	//   `RtgiRestirResolve` 吃**同一批返回值**决定领真槽还是别名（两边各判一次门 = 本仓那条
	//   "图边指 A 而描述符指 B"的静默错；写死字面量的形态实测过：门关档图编译报
	//   `pass 'restir_resolve' references unknown attachment ''` —— 响亮，但它响在所有
	//   `restir && !nrdShape` 的档，而那是合法形态）。
	// 三条都由**同一次** resolve dispatch 写 ⟹ 不另开 pass：方差与距离都要在候选还在线上的时候
	//   算（另开一条 pass 重建 = 第二个 `O` 的定义，而 à-trous 那侧只认 `var = max(0, m2 − m1²)`，
	//   它分辨不出"另一种方差"）。
	// 🔴 承重的从来是"这条边在不在"这**一件事**（节点体按变量名烘 mapping，位序不指错图）：
	//   边在而描述符指向别名图 = 读者读到没写过的图；描述符是真图而边不在 = 写者与读者之间
	//   没有 barrier。两种都静默。
	for (const auto name : {hitDistName, momentsName, momentsSpecName})
		if (!name.empty())
			pass.outputs.push_back(
				RgPassAttachment{.attachment = std::string{name},
					.usage = RgUsage::storageImageWrite});
	// 四张 reservoir 面按门追加（名单序，元数据在末，保持"最新写在末"的发射序）。
	// 🔴 名字只有一个主人 = `restirResolveImageNames(spatial)`，节点体 `RtgiRestirResolve` 吃
	//   **同一个函数**取同下标的堆槽（判据与"只改一边的静默错"实测记录见本文件那处调用与
	//   `tests/test_render_graph.cppm` 的正反双向）。
	for (const auto name : restirResolveImageNames(spatial))
		pass.inputs.push_back(
			RgPassAttachment{.attachment = std::string{name}, .usage = RgUsage::sampleRead});
	// 标准 final MIS 的 initial sample reservoir：本帧 init 的四张。它们已在图里（init 写、
	// temporal 读），这里只补 resolve 的读边；漏掉 = resolve 采样时布局未转换（VVL 响），
	// 而节点体按名取槽、图边按名发射，两条路必须同名单。
	for (const auto name : kRestirInitImageNames)
		pass.inputs.push_back(
			RgPassAttachment{.attachment = std::string{name}, .usage = RgUsage::sampleRead});
	return pass;
}

/**
 * **实验臂**（门 `rtgi.restir`）的生产段：`restir_init` → `restir_temporal` → `restir_resolve`，
 * 三条 pass。
 *
 * 位置与对照臂**同相位**（依次插在 light 之前），差别全在接的附件。
 * 🔴 它替换掉的是对照臂的**整条生产段**（trace / [skynee] / temporal / history_fix），
 * 而 `rtgi_fixed` / `rtgi_fixed2` 由 `restir_resolve` 写 ⟹ 去噪尾与消费者零改动，
 * 这正是本段读数能归因到「reservoir 数学」一件事上的前提。
 * 第 2 段起中间多一条 temporal ⟹ **返回值从 `lightIdx + 2` 变成 `+ 3`**：去噪段的插入基准
 * 由本函数给出（写死的数会随生产段条数漂，那条教训原文在 `insertRtgiLegacyPasses`）。
 *
 * @param desc      图声明（原地插入三条 pass）
 * @param lightIdx  锚点 pass 下标（三条依次插在 lightIdx / +1 / +2）
 * @param depthName   按角色反查到的 depth 附件名
 * @param spatial     门 `rtgi.restir_spatial`（决定 temporal 是否进图）
 * @param hitDistName 尾在时的命中距离附件名（P1 真 hitDist）；空 = 不挂那条输出边。
 *        🔴 取值只准来自 `render_graph.cppm::rtgiHitDistName(nrdTail)`，装配层给 resolve 节点体的
 *        push 位 `outHitDist` 吃的是**同一个函数**：两边各判一次就是「图边指 A 而描述符指 B」
 *        （本仓那条静默错的成因，见本文件 `rtgiResolveImageNames` 那条注释）。
 * @param momentsName 分通道档（P2a）时 diffuse 那一路的方差附件名；空 = 不挂那条输出边。
 *        🔴 取值与别名判点**逐字同上一条**（唯一来源 = `rtgiFixedVarianceName(splitTailArm)`，
 *        节点体给 push 位 `splitTail` 与描述符走同一个返回值）。形状与 P1 那枚完全同型，
 *        因此**不**合并成一个参数：两枚的合取不同（那个只看尾，这个还要看 `!nrdExternal` 与
 *        新门），合并 = 把两条独立判据伪装成一条。
 * @param momentsSpecName P2b（2026-11-18）：spec 那一路的方差附件名；空 = 不挂那条输出边。
 *        🔴 与上一条**同一个折好的合取**决定在不在（`rtgiFixedVarianceSpecName(splitTailArm)`），
 *        但名字是另一个常量 —— 两路各一张图的理由在 `kRtgiFixedVarianceSpecName` 声明处
 *        （一句话：`var` 属于组合出射 `O`，而 spec 的交付除过 `F0`）。
 *        ⚠ 刻意**不**改成"传一个 `std::span` 一张表"：三个入参**分开**写，是为了让"哪一路读哪张"
 *        这条判据在**参数表**上就能读出来（挂载那三条边的循环体是同一份契约，见
 *        `restirResolvePassDesc`；但那里只吃名字，判点仍在这三个入参上）。
 * @return 去噪段的插入基准下标 = 生产段最后一条之后（= lightIdx + 3）
 */
size_t insertRestirPasses(RgGraphDesc& desc, size_t lightIdx, const std::string& depthName,
                          bool spatial, std::string_view hitDistName,
                          std::string_view momentsName, std::string_view momentsSpecName) {
	desc.passes.insert(desc.passes.begin() + static_cast<long>(lightIdx), RgPassDesc{
		.name = std::string{kRestirInitPassName}, .kind = RgPassKind::compute,
		// state 名 = ComputeRegistry 的条目名（词表 = pass_vocabulary::kComputePassStates）。
		.state = std::string{kRestirInitPassName},
		// dispatch 尺寸来源 = 本 pass 自己写的那张半分辨率图（执行器按它的 extent 现算组数，
		// 口径 = computeDispatchGroups；图不猜、模块不重复算）。
		// ⚠ 本 pass 有**三条** storageImageWrite 输出（三张 reservoir 图，同 extent），
		// precheck 只要求 sizeFrom 命中其一。
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 restir_init.comp.slang 的 [numthreads(8,8,1)] 逐字一致
			.sizeFrom = std::string{kRestirReservoir0Name},
		},
		// 输出：三张 reservoir 图**一起**接（少一张 = 那条通道指到别的图的 storage 槽，
		// 画面照动、compile 照过、VVL 照静默，只有 reservoir 的一个字段是错的）。
		.outputs = {
			RgPassAttachment{.attachment = std::string{kRestirReservoir0Name},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRestirReservoir1Name},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRestirReservoir2Name},
				.usage = RgUsage::storageImageWrite},
			// 第 4 张：候选集的样本方差（与 reservoir 同一次 dispatch 写，不另开 pass ——
			// 方差要在候选还在线上的时候算，而候选只在线上那一次）。
			RgPassAttachment{.attachment = std::string{kRestirVarianceName},
				.usage = RgUsage::storageImageWrite},
			// ── 第 5/6/7 张：本帧 primary 接收面（第 2.5 段）──
			// 同一次 dispatch 写：接收面的 P/N 就是本 pass 算候选时用的那一份，
			// 另开一条 pass 去重建它 = 第二个 uv/深度纹素口径，静止机位下都会对不齐。
			RgPassAttachment{.attachment = std::string{kRestirSurface0Name},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRestirSurface1Name},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRestirSurface2Name},
				.usage = RgUsage::storageImageWrite}},
		.inputs = {
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
			RgPassAttachment{.attachment = std::string{kGBufferNormalName},
				.usage = RgUsage::sampleRead}}});

	// ── 第 2 段：时域复用（插在 init 与 resolve 之间，顺序反了 = 读前置编译期拒）──
	insertRestirTemporalPass(desc, lightIdx, depthName);
	// ── 第 3 段：同帧空间重采样（插在 temporal 与 resolve 之间，顺序反了 = 读前置编译期拒）──
	// 🔴 门 `rtgi.restir_spatial`（默认关）。门关 = 这条 pass 不在图里，而下面 resolve 的输入
	// 名同时退回 temporal 四张（两处同一个 bool）。只关 pass 不改输入名 = 图编译期"读前置"
	// 响亮拒绝（那是好事）；只改输入名不关 pass = spatial 白跑（那是本仓实测过的静默错）。
	if (spatial)
		insertRestirSpatialPass(desc, lightIdx, depthName);

	// ── final shading：读 temporal 本帧刚写的四张图，写既有的 fixed / fixed2 ──
	// 插在 temporal **之后**：布局链 temporal(eGeneral) → resolve(SRO) 由这两条声明的先后决定；
	// 反过来插 = 「读前置」编译期拒。
	// 🔴 输出是**既有的** `rtgi_fixed` / `rtgi_fixed2`（与对照臂的 history_fix 逐字同两个附件、
	// 同格式、同"m1 是 L、m2 是二阶矩"口径）—— 这一条接缝是 à-trous 三轮与 upsample
	// 零改动的全部依据。
	// 🔴 插入偏移 = resolve 之前那几条生产段的条数（init + temporal [+ spatial] = 2 或 3）。
	// 这些偏移全是**相对原始 lightIdx 的绝对量**，而每插一条 pass，`light` 自己也被推后一格。
	// 第 3 段加 spatial 时按"最后一条之后一格"的直觉把这里从 +3 改成 +4，现场是 `light` 读到
	// 本帧还没人写过的 `rtgi_diffuse_full`（去噪尾整段落到 light 之后）。机器判据 =
	// tests/test_render_graph.cppm 判据 ⑨（下标全序，含 `upsample < light`），两档门各跑一遍。
	desc.passes.insert(desc.passes.begin() + static_cast<long>(lightIdx) + (spatial ? 3 : 2),
		restirResolvePassDesc(depthName, spatial, hitDistName, momentsName, momentsSpecName));
	// 🔴 返回值 = **去噪尾的插入基准**，必须等于「生产段条数」= light 此刻的下标
	// （init + temporal [+ spatial] = 3 或 4）。判据不是"最后一条 pass 之后一格"那种直觉，
	// 理由逐字同上那条偏移注释。机器判据 = 判据 ⑨。
	return lightIdx + (spatial ? 4 : 3);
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
 * ## 本函数现在只做「两条臂共享的四步」，生产段交给两个 insert helper
 *
 *  ① 找锚点（deferred 光照 pass）② 查 G-buffer 契约表 ③ 按角色反查 depth ④ 装附件。
 *  之后按 `restir` 二选一：`insertRtgiLegacyPasses`（四条）或 `insertRestirPasses`（两条），
 *  两者各自返回去噪尾的插入基准；去噪尾 `appendRtgiDenoiseTail` 两条臂共享（它自己按 `restir`
 *  决定发不发帧末那两条 commit blit）。
 *
 * ## 门 `rtgi.sky_nee`（天空亮格显式采样，**只在对照臂内部**）只动**两处**
 *
 *  ① 生产段多插一条 `rtgi_skynee`（trace 之后、temporal 之前）+ 多落一张 `rtgi_signal_nee`；
 *  ② `rtgi_temporal` 的 `g_signal` 输入边从 `rtgi_signal` 换成 `rtgi_signal_nee`。
 * 其余（history_fix / à-trous ×3 / upsample / 消费者边 / 帧末两条 commit）**一个字不改**——这正是
 * A/B 读数可归因的前提：换的只有「本帧 L 里有没有那一格天空的显式贡献」，时域/空间滤波/上采样/
 * 消费者四处逐字同图。
 * @param skyNee 门 `rtgi.sky_nee`（由 `decorateRtgiTraceOrThrow` 从配置透传；装饰器本体**不读配置**
 *               ——第二个读配置的地方 = 两条路径可以各自认为该自己上）
 * @param restir 门 `rtgi.restir`（ReSTIR GI 第 1 段，同样由调用方透传）。开 = 生产段换成
 *               `restir_init → restir_resolve` 两条，**且** `skyNee` 被忽略（两条臂互斥，
 *               判点在 `decorateRtgiTraceOrThrow`；本函数不重复判，但也不依赖它没漏判 ——
 *               见下面 `if (restir)` 那条分支根本不读 skyNee）。
 * @param nrdShape 门 `rtgi.nrd_shape`（**NRD 形状去噪尾**，同样由调用方透传）。只在 `restir`
 *               为真时生效（`restir && nrdShape` 的合取各在附件申报与去噪尾里折一次，两处同形）：
 *               开 = 三轮 à-trous 之前插 pack + temporal、之后插 unpack，并把 `g_m1` / upsample
 *               的 `g_diffuse` 换读那两张新图，帧末补一条 `rtgi_nrd_commit`；关 = 去噪尾**逐字**
 *               保持原样（对照臂那条调用把实参写死 false，见函数体末尾那条 🔴）。蕴含判据
 *               （`nrd_shape` 而 `restir` 关 = 拒启动）在 `decorateRtgiTraceOrThrow`。
 *               🔴 第二刀起本门**不再**是「换图不换数值」：temporal 有跨帧状态，门开的画面与门关
 *               **不**逐位相同（那条锚随 pack 换成四张输出而失效，判据改走统计读数
 *               → `shaders/rtgi_nrd_temporal.comp.slang` 文件头「确定性」那节）。
 * @param nrdSplitTail 门 `rtgi.nrd_split_tail`（P2a 自研尾分通道档，契约全文 → 主接口声明处）。
 *               只在 `restir` 分支被读，且与 `nrdShape`/`nrdExternal` 折成 `splitTailArm`
 *               一次（折点与本文件那条 🔴）；对照臂那条调用**根本不传**（默认 false）。
 */
bool decorateRtgiTracePass(RgGraphDesc& desc, bool skyNee, bool restir, bool spatial,
	bool nrdShape, bool nrdExternal, bool nrdSplitTail, bool wetSpecFilter) {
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
	// 🔴 P2a 的分通道档合取在这里折**一次**（四个裸 bool 只在这里同时在手上），同真同退的两件
	//   事 = 附件申报（下面那行的末实参）与 resolve 的第三条输出边（`insertRestirPasses`）。
	//   判据本体 = `rtgiFixedVarianceName`（本文件与节点体共用它的返回值）。
	//   为什么本档要多一条 `!nrdExternal`（尾那枚合取不需要）：真 NRD 尾自己完成"分通道 + 重建"，
	//   它与本档**共用** `rtgi_fixed2` 的语义（那边装 specular + normHitDist），两条同时开 =
	//   同一张图两种写法。装配前置另有同名互斥判据（`main_gi.cppm` 拒启动），这里不靠它：
	//   漏判的现场是图上有两张无人能正确读的附件，而不是崩溃。
	const bool splitTailArm = restir && nrdShape && !nrdExternal && nrdSplitTail;
	// 🔴 P4a 能力组的合取在这里折**第二次**（同一个位置上），且**再与一次** splitTailArm：
	//   `wet_spec_filter` 是一枚调参块里的门，单独看它"能开"，但那条 pass 要读 `_spec` 那一路的
	//   图、而那条链只在分通道档存在。与上面那条同处折 = 两个"这条能力组在不在"的读数写不出来。
	//   装配层（`main_gi.cppm` 注册节点体 / 填 push）吃的是**同一个**折法（那边也有这两枚 bool）。
	const bool wetSpecFilterArm = splitTailArm && wetSpecFilter;
	appendRtgiAttachments(desc, skyNee, restir, spatial, nrdShape, nrdExternal, splitTailArm,
		wetSpecFilterArm);

	// ── 实验臂：两条 pass 接完就走，生产段的对照臂那三条一条都不插 ──
	// 🔴 早退而不是把 `if (restir)` 塞进下面每一段：对照臂的四段（trace / skynee / temporal /
	// history_fix）里任何一段被 restir 分支污染，都会让"门关逐位不变"这条出厂锚失去
	// **构造性**保证（变成"靠每个分支都写对了"）。两条臂在插 pass 这一步就是分开的两段代码，
	// 只有附件申报与去噪尾是共享的 —— 那两处各自按 bool 选内容。
	if (restir) {
		// 🔴 尾那个合取在这里折**一次**并喂给生产段（P1 的 hitdist 输出边由它决定）：
		//   `insertRestirPasses`（本行）、本文件的 `appendRtgiDenoiseTail`、attach 文件里的
		//   `appendRtgiAttachments` 三处都吃 `restir && nrdShape`，而本函数走到这里 `restir` 已为真，
		//   所以这里传的是 `nrdShape`（装配层给节点体的 push 位吃同一个 `rtgiHitDistName`）。
		appendRtgiDenoiseTail(desc,
			insertRestirPasses(desc, lightIdx, depthName, spatial, rtgiHitDistName(nrdShape),
				rtgiFixedVarianceName(splitTailArm), rtgiFixedVarianceSpecName(splitTailArm)),
			depthName, /*restir=*/true, spatial, nrdShape, nrdExternal, splitTailArm,
			wetSpecFilterArm);
		return true;
	}

	// ── 对照臂：生产段四条 pass（trace / [skynee] / temporal / history_fix）──
	// 插入本体在 `insertRtgiLegacyPasses`（与实验臂的 `insertRestirPasses` 是同一条边界的两半）。
	// 它返回去噪尾的插入基准 = 生产段最后一条之后（条数随门 `rtgi.sky_nee` 变，只有插它的那处知道）。
	// 🔴 最后一个实参**写死 false**（不是 `nrdShape`）：本门蕴含 `restir`，走到这里 `restir` 必假，
	// 于是 `nrdShape` 为真只可能是「配置错而判点漏了」。写死 false = 那种漏判最多让 NRD 尾
	// 不在对照臂图里（与出厂逐位同），而不是在一条没有 pack 读者的链上插两条 pass。
	appendRtgiDenoiseTail(desc, insertRtgiLegacyPasses(desc, lightIdx, depthName, skyNee),
		depthName, /*restir=*/false, /*spatial=*/false, /*nrdShape=*/false,
		/*nrdExternal=*/false, /*splitTail=*/false, /*wetSpecFilter=*/false);
	return true;
}

}  // namespace RGL
