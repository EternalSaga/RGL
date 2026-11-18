export module render_graph:decorate_rtgi_attach;

import render_graph;        // clang 不给 partition 单元隐式 import 主接口——必须显式
                            // + RgGraphDesc / RgAttachmentDesc / kRtgi* / kRestir* / kRtgiAtrousStages
import :decorate_rtgi_nrd;  // appendRtgiNrdAttachments（NRD 形状尾那批附件的申报，本分区只在折点处调它）
import rlstd;

// 实时 RTGI 链的**附件申报**（两条臂各自独有的 + 共用的去噪尾那几张）。
// 2026-11-16 本刀自 `render_graph:decorate_rtgi` 拆出。
//
// ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
//
// 三条边界叠在这里，任一条单独都够：
//  ① **数据流方向 / 写的对象不同**：本分区只往 `desc.attachments` 里 push（"这张图存在、
//     什么规格、谁 history 谁 storage"），一条 pass 都不发；`decorateRtgiTracePass` 那条线
//     只往 `desc.passes` 里 insert 与追加输入边（"谁读谁写、插在第几格"）。同一份契约常量
//     被两边按不同轴切：附件侧按**规格档**（signal / moment / 全分辨率、storage / history），
//     pass 侧按**链段与插入下标**。
//  ② **失效形态不同轴**：本分区的错 = 规格档选错 / 漏申报一张 / 多申报一张（现场是
//     `checkSpec` 项数对账红、VVL 报 usage 不含请求的位、或"白分配一张图 + 每帧一条
//     `attachment … is never used by any pass` 警告"）；pass 侧的错 = 插入下标漂 / 输入边接错图
//     （现场是读前置编译期拒、或消费者采到隔壁那张图）。这两类在 `appendRtgiAttachments`
//     的原头注释里**本来就被写成一条拆函数判据**（"失效形态分家：附件规格错 = … / pass 接线错
//     = …"），本刀只是把同一条缝从函数级抬到文件级。
//  ③ **本刀改的正是这条边界**：à-trous 新增一枚 `rtgi_nrd_len` 输入（σ_l 的逐像素历史长度），
//     需要**同时**动附件侧（len 已由 `:decorate_rtgi_nrd` 申报，本分区只核对"它带采样档"）与
//     pass 侧（每条 à-trous pass 多一条 sampleRead 边）。两边各一处、各按自己的判据改，
//     混在一个文件里就会互相掩护。
//
// 触发点（实测读数，不是预估）：`render_graph_decorate_rtgi.cppm` 拆前 **495/500** 代码行，
// 本刀要往 `rtgiAtrousPassDesc` 与 `RtgiDenoiseTailNames` 各加一条 ⟹ 混住即超线。上限不是要
// 绕的，是要找缝的（先例 = `:decorate_helpers` / `:decorate_rtgi` / `:decorate_di` /
// `:decorate_rtgi_nrd` 四次同款，其中 `:decorate_di` 那次的触发理由就是"本文件 495/500 贴线"）。
//
// 🔴 **拆区那一步是纯搬移**：`appendRtgiLegacyAttachments` / `appendRestirAttachments` /
//   `appendRtgiAttachments` 三个函数体与它们的全部注释逐字搬自 `:decorate_rtgi`，非注释行
//   多重集差 0（对账脚本与读数见本刀报告）。唯一的新增名字是 `appendRtgiAttachments` 的可见性
//   ——它从"兄弟匿名命名空间"变成"同模块 namespace 作用域"（跨分区要能查到它），
//   **没有** `export` ⟹ 不具链接名仍在模块内，主接口不 `export import` 本分区 ⟹ 模块公开面
//   一个名字都没多（先例 = `:decorate_rtgi_nrd` 的同款声明）。

namespace RGL {

namespace {

/**
 * **对照臂**（`restir = false`）独有的五张附件：signal / accum / hist / accum2 / hist2。
 * 逐字搬自本刀之前住在 `appendRtgiAttachments` 里的那五段，**规格一字未改**（改一个字就是拿
 * 对照臂的出厂锚给实验臂买单）。
 *
 * 只在 `!restir` 时调用。ReSTIR 臂里它们的写者（trace / temporal）与读者（temporal /
 * history_fix）都被替换掉了 ⟹ 留着 = 白分配五张半分辨率图 + 每帧两条无人读的 commit blit，
 * 而图的「附件从未被读」warning 会替我们响（响在 checks 里，不是响在验收上——所以本刀是
 * **不申报**，不是申报了忽略）。
 */
void appendRtgiLegacyAttachments(RgGraphDesc& desc) {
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
}

/**
 * **实验臂**（门 `rtgi.restir`）独有的三张 reservoir 附件。三张**同规格**
 * （`kRtgiMomentFormat` + `kRestirScale` + storage 档），所以吃 `kRestirReservoirNames`
 * 那张表而不是三段字面量 —— 先例 = `kRtgiAtrousStages`（接线 = 数据）。
 *
 * 🔴 三张必须**一起**申报：少一张 = 装饰器说 init 写两张、节点体却按三张烘 mapping，
 * 现场是「reservoir 的第三个通道（radiance）指到隔壁那张图的 storage 槽」——
 * 画面照动、compile 照过、VVL 照静默，只有 GI 颜色是错的。表 + 一个循环在结构上不给漏的机会。
 *
 * 格式为什么是 rgba32_sfloat 而不是 rgba16_sfloat → `kRestirReservoir0Name` 那族常量的声明处。
 */
void appendRestirAttachments(RgGraphDesc& desc, bool spatial) {
	// 四张同规格图（三张 reservoir + 一张候选集方差）：先例 = `kRtgiAtrousStages`（接线 = 数据）。
	// 🔴 方差那张**不在** `kRestirReservoirNames` 里（它不是 reservoir 的字段，理由在
	// `kRestirVarianceName` 的声明处），所以这里显式两段而不是一张四元表 —— 合并会把
	// "reservoir 有几张图"这个第 2 段要按名查的事实稀释掉。
	for (const auto name : kRestirReservoirNames)
		desc.attachments.push_back(RgAttachmentDesc{
			.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiMomentFormat},
			.extentScale = kRestirScale,
			// 写者 = restir_init（eGeneral），读者 = restir_resolve（SRO）。纯逐帧不 history。
			.storageImage = true});
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kRestirVarianceName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiMomentFormat},
		.extentScale = kRestirScale,
		.storageImage = true});

	// ── 第 2 段：temporal 的四张输出（与 init 的四张同规格，只是另一组附件）──
	// 为什么不能就地覆盖 init 的图 → `kRestirTemporal0Name` 那族常量的声明处（self-copy 那条）。
	// 写者 = restir_temporal（eGeneral），读者 = restir_resolve（SRO）+ 帧末 commit blit（Tsrc）。
	for (const auto name : kRestirTemporalImageNames)
		desc.attachments.push_back(RgAttachmentDesc{
			.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiMomentFormat},
			.extentScale = kRestirScale,
			.storageImage = true});

	// ── 第 3 段：spatial 的四张输出（与 temporal 的四张**逐字同规格**，只是另一组附件）──
	// 为什么又是一组新附件而不是就地覆盖 temporal 的四张：本 pass 要读**邻居**的 temporal
	// reservoir，同时写自己 —— 同一张图既 sampleRead 又 storageImageWrite 是图编译期禁止的
	// feedback（好事），而"读邻居第 h 行、写本像素第 h 行"这种自拷贝即使允许也没有正确性保证。
	// 🔴 spatial 自己**不** host `history=true`；但门开时帧末四条 `restir_commit*` 的**源**
	//   就是这四张（`kRestirCommitsSpatial`），下一帧 temporal 读到的历史 = 上一帧最终的
	//   spatial reservoir（标准 ST-ReSTIR 的跨帧累积；规格 §6.1 的提交源规定）。
	//   写者 = restir_spatial（eGeneral），读者 = restir_resolve（SRO）+
	//   帧末四条 commit blit（transferRead）。
	// 🔴 按门 `rtgi.restir_spatial` 申报：门关时这四张**不许**留在图里。
	// 漏这条 if 的现场不是崩溃，是"白分配四张半分辨率 RGBA32F + 每帧一条
	// `attachment 'restir_spatial0' is never used by any pass` 警告"（实测），
	// 而警告会被当成门关噪声忽略掉 —— 那正是本项目要抓的半吊子形态。
	if (spatial)
		for (const auto name : kRestirSpatialImageNames)
			desc.attachments.push_back(RgAttachmentDesc{
				.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
				.format = std::string{kRtgiMomentFormat},
				.extentScale = kRestirScale,
				.storageImage = true});

	// ── 第 2 段：跨帧历史的四张图（`history = true` 而 `storageImage = false`）──
	// 🔴 与上面 temporal 那四张的**唯一**差别就是这三个 flag：本帧第一手读它的是
	// `restir_temporal`，读的是上一帧留下的内容（读前置豁免 + 帧首 barrier 的 src 提到
	// AllCommands/MemoryWrite，语义 → `RgAttachmentDesc::history`）；而「帧内必须至少有一个
	// pass 写它」那条编译期校验由帧末四条 `restir_commit*` blit 满足。它们**不被任何 compute 写**
	// （写者是 blit），所以不给 storage 档——给了就是多要一个 STORAGE usage + 多一枚描述符，
	// 而启动期与逐帧两侧 `checkSpec` 还要逐字对齐那份多出来的规格（逐字先例 = `kRtgiHistName`）。
	for (const auto name : kRestirHistImageNames)
		desc.attachments.push_back(RgAttachmentDesc{
			.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiMomentFormat},
			.extentScale = kRestirScale,
			.history = true});

	// ── 第 2.5 段：primary 接收面三张当前图（init 的第 5/6/7 张输出）+ 三张历史 ──
	// 存在理由（第 2 段没有它 ⟹ 表面匹配结构上失效）→ `restir_temporal.comp.slang` 文件头。
	// 🔴 规格与上面 reservoir 那批**逐字相同**（同格式、同缩放、同 storage/history 分工），
	//   差别只在"装的是哪几个量"。所以这里复用同一段形状，不另立一份规格。
	for (const auto name : kRestirSurfaceImageNames)
		desc.attachments.push_back(RgAttachmentDesc{
			.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiMomentFormat},
			.extentScale = kRestirScale,
			.storageImage = true});
	for (const auto name : kRestirSurfaceHistImageNames)
		desc.attachments.push_back(RgAttachmentDesc{
			.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiMomentFormat},
			.extentScale = kRestirScale,
			.history = true});
}

}  // namespace

/**
 * 实时链全部附件的申报（纯数据落表，无判据——判据全在常量族与 `RgAttachmentDesc` 的
 * 字段注释里）。从装饰主函数拆出的判据 = 失效形态分家：附件规格错 = `checkSpec` 项数对账 /
 * VVL usage 红；pass 接线错 = 读前置拒 / 消费者采错图。前者今天全部逐字同构于常量族（规格
 * 三件套 extentScale/storageImage/history 各一条纪律），后者有表驱动的顺序判据。
 *
 * 两条臂的**共同**附件 = fixed / fixed2 / à-trous 三张 / diffuse_full（去噪尾，一字不改）；
 * 各自独有的部分交给上面两个 helper，本函数只决定装哪一份。
 * @param desc 图声明（原地追加 attachments）
 * @param skyNee 门 `rtgi.sky_nee`（**对照臂内部**的分支）：开 = 多申报一张 `rtgi_signal_nee`
 *               （trace 的 L 加上天空亮格那一项的落点）。门关 = **这张附件不存在**，
 *               `rtgi_temporal` 的 signal 输入边仍指 `rtgi_signal` ⟹ 出厂锚逐位不变
 *               （结构性旁路，不是"落了但没人写"）。
 *               🔴 实验臂**不读**它：`restir_init` 自己沿半球追射线查天空表，没有"signal 的
 *               NEE 版本"这个中间量，所以两门同时开在图上是接不起来的 —— 那条互斥的判点在
 *               `decorateRtgiTraceOrThrow`（本装饰器不读配置，第二个读配置的地方 = 两条路径
 *               可以各自认为该自己上）。
 * @param restir 门 `rtgi.restir`：true = 装实验臂那三张 reservoir 附件，**不**装对照臂的五张。
 * @param nrdShape 门 `rtgi.nrd_shape`：true 且 `restir` = 多装 NRD 形状尾那一整批附件（条数与格式
 *                 全在那两张表里，本文件不抄数字——抄一次漂一次；P1 加 `rtgi_hitdist` 时表涨了一行，
 *                 这里一个字没动）。🔴 判点是 `restir && nrdShape` 而**不是** `nrdShape` 单独：本门
 *                 蕴含 `restir`（判点在 `decorateRtgiTraceOrThrow`，不满足即拒启动），但装饰器
 *                 **不依赖它没漏判**——与 `skyNee && !restir` 那条同一条纪律（`if (restir)` 那条
 *                 分支根本不读 skyNee）。规格与「门关不申报」的理由 → `:decorate_rtgi_nrd` 的
 *                 `appendRtgiNrdAttachments`。
 * @param splitTail **已折好**的合取「自研尾的分通道档」（`restir && nrdShape && !nrdExternal &&
 *                 rtgi.nrd_split_tail`）。🔴 折点在 `decorateRtgiTracePass` 入口（四个裸 bool
 *                 只在那里同时在手上），本函数**不**自己再判一遍：它与 `insertRestirPasses` 的
 *                 第四条输出边必须同真同假，各折一次迟早漂（本仓那条"图边指 A 而描述符指 B"）。
 *                 只在 `restir && nrdShape && !nrdExternal` 支被读（真 NRD 尾与本档互斥）。
 * @param wetSpecFilter **已折好**的合取「P4a 湿面 spec 后置滤波」（`splitTail && 配置位`）。
 *                 🔴 折点在 `decorateRtgiTracePass` 入口，本函数不再与配置单独判一次；它只在
 *                 `restir && nrdShape && !nrdExternal` 支被读，传给 `appendRtgiNrdAttachments`。
 */
void appendRtgiAttachments(RgGraphDesc& desc, bool skyNee, bool restir, bool spatial,
	bool nrdShape, bool nrdExternal, bool splitTail, bool wetSpecFilter) {
	if (restir)
		appendRestirAttachments(desc, spatial);
	else
		appendRtgiLegacyAttachments(desc);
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
	// 🔴 真 NRD 尾不插 à-trous，也不写 `rtgi_diffuse`（external_unpack 直接写
	// `rtgi_nrd_diffuse`）。门开时仍申报这三张 = 三条 `never used by any pass` 警告，实测抓到。
	if (!nrdExternal) {
		for (const auto& stage : kRtgiAtrousStages)
			desc.attachments.push_back(RgAttachmentDesc{
				.name = std::string{stage.outName}, .kind = RgAttachmentKind::offscreen,
				.format = std::string{kRtgiSignalFormat},
				.extentScale = kRtgiSignalScale,
				// 写者 = 本轮 compute（eGeneral），读者 = 下一轮 compute / 消费者 light/transparent
				//（SRO）。diffuse 从本刀起是链内部数据，只有 upsample 读它。
				.storageImage = true});
	}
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
	// 🔴 第 5 刀：条件从 `skyNee` 收紧成 `skyNee && !restir`。这张图是**对照臂专用**的
	//   （写者 `rtgi_skynee` / 读者 `rtgi_temporal`，两条 pass 在实验臂里都不存在）。
	//   实验臂的同一件事由 `restir_resolve` 内部做（划分契约与判据见那份文件头），它不需要
	//   中间附件。放开两门共存而漏掉这条 if 的现场不是崩溃，是"白分配一张半分辨率 RGBA16F
	//   + 每帧一条 `attachment 'rtgi_signal_nee' is never used by any pass` 警告"
	//   （Stage 3 的 spatial 附件实测过同型形态，那次也是这么修的）。
	if (skyNee && !restir)
		desc.attachments.push_back(RgAttachmentDesc{
			.name = std::string{kRtgiSignalNeeName}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiSignalFormat},
			.extentScale = kRtgiSignalScale,
			// 写者 = rtgi_skynee（eGeneral），读者 = rtgi_temporal（SRO）。布局链
			// trace(eGeneral 写 signal) → skynee(SRO 读 signal / eGeneral 写 signal_nee)
			// → temporal(SRO 读 signal_nee)，三段全靠下面三条 pass 的**先后序**成立。
			.storageImage = true});
	// ── NRD 形状去噪尾（门 `rtgi.nrd_shape`）的七张附件（六张 storage + 一张 history）──
	// 规格与「门关不申报」这条判据的逐条理由住在 `:decorate_rtgi_nrd` 的
	// `appendRtgiNrdAttachments` 与 `kRtgiNrd*Name` 那族常量的声明处，本处只留折点。
	// 🔴 判点是 `restir && nrdShape` 而**不是** `nrdShape` 单独：本门蕴含 `restir`
	// （判点在 `decorateRtgiTraceOrThrow`，不满足即拒启动），但装饰器**不依赖它没漏判**
	// ——与 `skyNee && !restir` 那条同一条纪律（`if (restir)` 那条分支根本不读 skyNee）。
	if (restir && nrdShape)
		appendRtgiNrdAttachments(desc, nrdExternal, splitTail, wetSpecFilter);
}

}  // namespace RGL
