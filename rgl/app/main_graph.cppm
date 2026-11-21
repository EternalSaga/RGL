module;
#include <fmt/format.h>

// 入口模块 main 的分区实现单元（module main:graph;）——**渲染意图图这一族**：读
// configs/render_graph.lua → 按配置请求的能力装饰图 → compileRenderGraph 出可执行图。
//
// 【为什么从 main:impl 拆出来】main:impl 已顶在「单文件代码行 ≤ 500」上限（实测 499/500），
// 而它里面 `main()` 一个函数就占 120 行（上限也是 120）——**下一个启动步骤已经加不进去了**。
// 上限不是要绕的，是要找缝的。缝在这里：这一族回答的是"**这张渲染图长什么样**"（配置 →
// 装饰 → 编译），而 main:impl 剩下的部分回答的是"**进程怎么从零活起来**"（配置加载 → 建窗 →
// registry context → RAII 对象声明序 → 帧循环）。判据是**输入输出**：本单元的每个函数要么吃
// `RgGraphDesc&`（图描述本体）要么吐 `CompiledGraphResult`，**一次都不碰 registry、不碰设备、
// 不碰窗口**；main:impl 侧则反过来。缝在类型上，不是按行数切的。
//
// 🔴 本单元带着一条**启动期硬失败契约**（债-129 S3-C）：六个装饰失败出口（picking / highlight
//   在本单元的 compileGraphOrThrow 内，ssr / velocity / taa / ao_apply 在四个包装层里）全部是
//   「配置请求了该能力而本图接不了 ⟹ 抛 std::runtime_error 拒启动」，没有一处留 warn。理由与
//   逐条未命中判据 → decorationRefused 的注释。搬动这条链时**别把任何一格改回 warn**：
//   装饰器返回 false 的图 compileRenderGraph 照样编得过（能力没落图不是布局错误），warn +
//   继续跑 = 「配了能力却静默拿到出厂图」，而画面照出、smoke 也照绿。
//
// 🔴 装饰**次序**是判据而不是风格（详见 compileGraphOrThrow 体内注释）：shadow 无条件 →
//   ssr → velocity → taa → ao_apply。挪错序的形态是"图合法、布局合法、像素静默错"，
//   decorateSsrPass / decorateVelocityPass 的跳过条件把它从不可观测变成可观测失败（拒启动）。
//
// 可见性同姊妹分区：声明在 main.cppm（export），定义在本单元（不带 export）。
module main:graph;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import render_graph;
import render_graph_config;  // loadRenderGraphConfig（configs/render_graph.lua → RgGraphDesc）
import runtime_config;  // RuntimeConfig（四个图形态开关的唯一来源 + rtgi.gi_source 选路）
import shadow_config;   // shadowConfig() / shadowFormPlan()（接触阴影的门：configs/shadow.lua 顶层 contact_shadow）
import ddgi_volume;     // DdgiVolumeDesc / decorateDdgiPasses 的 extent 来源（DDGI M1-B）
import scene_data;      // kActiveShadowCascades（阴影装饰日志的级联数读数）
import diagnostics;     // diagnostics().picking（object_id / highlight 装饰门）
import rllogger;

namespace RGL {

/** 渲染图编译器自检（失败项逐条日志；false = 启动期报错退出）。 */
bool checkRenderGraphSelfCheck() {
	auto failures = renderGraphSelfCheck();
	if (failures.empty())
		return true;
	auto* logger = RLLogger::getInstance();
	for (const auto& f : failures)
		if (logger) logger->error("RenderGraph self-check: {}", f);
	return false;
}

/** 渲染图配置加载 + compileRenderGraph（校验 + barrier 布局链推导，错误抛 std::runtime_error）+ deferredMode 求值。
 *  Phase 10 批 10.5：diagnostics.picking（默认关）= 编译前 decoratePickingPass 装饰
 *  object_id pass（D10 编译图期门控——默认关不调用 = 图逐位同 diff0）。
 *  🔴 债-129 S3-C：六个装饰失败出口（本函数内的 picking / highlight，与四个 decorateXxxOrThrow
 *  包装层里的 ssr / velocity / taa / ao_apply）全部改成「抛 std::runtime_error 拒启动」，
 *  与 compile 本身同一形态，没有一处留 warn。 */
/**
 * 「配置请求了该能力，而本图接不了它」的启动失败异常（债-129 S3-C：warn → **拒启动**）。
 *
 * 为什么必须抛而不能留 warn：装饰器返回 false 的图 `compileRenderGraph` **照样编得过**——能力没
 * 落图不是布局错误（实测：offscreen 变体 + aa="taa" 插不出 taa pass，图能编能画、TAA 零效果），
 * 所以 S3-A 那招「删 skip 让 compile 接手」在这一格拿不到收益。而 warn + 继续跑 = 「配了能力却
 * 静默拿到出厂图」= 本债的病本体（§项目哲学 4）。抛出与 compile 失败同一条路：main 的 catch 打
 * 「错误: {}」并返回 -1 ⟹ smoke 的「引擎非零退出必须 FAIL」直接吃到（工具侧不必再钉文案）。
 * 消息三段 = ①哪枚配置键 ②**具体哪条判据**没命中（判据函数名，不是"图形态不支持"）③怎么修。
 * @param capability 配置键/能力与请求值（如 `ssr.enabled = true`）
 * @param why 未命中的判据本体（装饰器里那条 `return false` 的判据名 + 它的语义）
 * @param fix 怎么改配置才起得来（换 variant / 关该能力）
 * @return 只为能被 `throw` 用（调用点 `throw decorationRefused(…)`，永不返回正常值）
 */
std::runtime_error decorationRefused(std::string_view capability, std::string_view why, std::string_view fix) {
	return std::runtime_error(fmt::format("{} 已请求，但本图接不了它 ⟹ 启动失败（不降级：静默跳过 = 本次运行没有"
		"该能力，而画面照出、compile 也不报错）。未命中的判据：{}。修法：{}。", capability, why, fix));
}

/**
 * 批 14.4 速度场图装饰（与 decorateTaaOrThrow 同构；抽函数控复杂度）。
 * 关（默认）= 不调 decorateVelocityPass = 图里根本没有这个 pass（**结构性**逐位不变，
 * 不是"有但旁路"）。🔴 债-129 S3-C：开而装饰器返回 false = 拒启动（理由见
 * `decorationRefused`）；装饰器本体保留 `bool` 契约（它是「落没落」的单一来源，S1b 已论证，
 * 且单测直接吃它），本包装层只把 false 换成失败。
 * 🔴 **债-129 S3：装饰器现在有两条判据**（① 次序 = `graphDecoratedTooLate` 命中，即 taa /
 * ao_apply 已在图里；② 锚点 = `swapchainColorConsumerIndex` 未命中），所以消息**必须按命中的
 * 那条选**——两条都报"锚点未命中"就是假消息，而 S3-C 的纪律是"消息点名哪条判据没命中"。
 * 选消息用的还是**同一个纯谓词**（对 `desc` 再求值一次，不是第二份判据），故本行净增 0 代码行。
 * @return 是否真正装饰落图（false 只可能是「没请求」）
 */
bool decorateVelocityOrThrow(RgGraphDesc& desc, bool velocityEnabled) {
	if (!velocityEnabled)
		return false;
	if (decorateVelocityPass(desc))
		return true;
	throw decorationRefused("velocity（aa=\"fsr\" 隐含打开）", graphDecoratedTooLate(desc) ? "次序判据 graphDecoratedTooLate 命中 = 图里已有 taa / ao_apply pass（**不是**锚点未命中）⟹ main_impl 的「velocity 先于 taa / ao_apply 装饰」调用序被挪错：本 pass 会夹在它们与 tonemap 之间、吃不到时域滤波，而 compile 照样过、画面静默错"
		: "swapchainColorConsumerIndex 未命中 = 图里没有 pass 同时「写 swapchain 附件」且「sampleRead 场景色附件」（速度场 pass 的落点）；自定义 blit 上屏图用 composite blit（transferRead ≠ sampleRead）必无落点",
		graphDecoratedTooLate(desc) ? "把 decorateVelocityOrThrow 的调用挪回 decorateTaaOrThrow / decorateAoApplyOrThrow 之前（本文件 compileGraphOrThrow 尾段；次序契约与判据本体 → render_graph.cppm 的 graphDecoratedTooLate）" : "删 render_graph.lua 的 attachments/passes 两键（回落内建 deferred 图），或 aa 改 \"off\"/\"taa\"（runtime.lua，速度场由 aa 派生）");
}

/**
 * 批 14.5 第三批：AO 施加专用 pass 的图装饰（抽函数控复杂度）。
 *
 * 门 = **FSR 门开**（`runtime.fsr_upscaler`）。为什么不是「FSR 真的接起来了」：FSR 的可用性
 * （shader16 / 三个输入附件）要到装配层才裁决完，而本装饰在图编译期。这个先后顺序**不影响
 * 正确性**——施加点标志取的是**实际图形态**（`aoApplyDecorated`），所以「本 pass 在图里但
 * FSR 最终没接」= AO 由本 pass 施加、tonemap 跳过，画面只是比 tonemap 路径多一次 RGBA16F
 * 量化，不会双施也不会零施。
 *
 * 装饰器自己还会查「taa 不在图里」（互斥）与「有采色上屏的消费者」（锚点）。🔴 债-129 S3-A：
 *  原第三条「本图有 ao 附件」**已删** —— 缺 ao 时照插、由 `compileRenderGraph` 硬拒（进程起不来）。
 * 🔴 债-129 S3-C：剩下两条真 skip 任一命中 = **拒启动**（旧形态是 **debug 级** + 继续跑——连 warn
 *  都不是，是七处出声点里最响的一记沉默：aa="fsr" 开着而 AO 施加点没搬进专用 pass，画面照出、
 *  只是与档位声明不符）。
 * @return 是否真正装饰落图（false 只可能是「没请求」）
 */
bool decorateAoApplyOrThrow(RgGraphDesc& desc, bool fsrEnabled) {
	if (!fsrEnabled)
		return false;
	if (decorateAoApplyPass(desc))
		return true;
	throw decorationRefused("aa = \"fsr\"", "decorateAoApplyPass 两条判据之一未过：① taa pass 已在图里 = 施加点已被它占（aa 三态互斥 ⟹ "
		"正常配置走不到 ①，走到就是 main_impl 的装饰顺序被挪错）② swapchainColorConsumerIndex 未命中 = 无 pass 同时「写 swapchain」且"
		"「sampleRead 场景色」（本 pass 要插在它前并把色输入换成 ao_applied）；自定义 blit 上屏图 blit 上屏故必然无落点",
		"删 render_graph.lua 的 attachments/passes 两键（回落内建 deferred 图），或 aa 改 \"off\"/\"taa\"");
}

/**
 * 批 12.6 TAA 图装饰（compileGraphOrThrow 尾段调用；抽函数控复杂度）。
 * 关（默认）= 不调 decorateTaaPass = 图逐位不变。
 * 🔴 债-129 S3-C：开而装饰器返回 false = **拒启动**（旧行为是 warn + 装配层据 false 整套不建 TAA
 *  RT（条目建了也无人执行）= 本次运行没有时域抗锯齿而画面逐位等于 aa = "off"）。装饰器本体保留
 *  bool 契约（单测直接吃它）。
 * @return 是否真正装饰落图（false 只可能是「没请求」）
 */
bool decorateTaaOrThrow(RgGraphDesc& desc, bool taaEnabled) {
	if (!taaEnabled)
		return false;
	if (decorateTaaPass(desc))
		return true;
	throw decorationRefused("aa = \"taa\"", "swapchainColorConsumerIndex 未命中 = 图里没有 pass 同时「写 swapchain 附件」且「sampleRead "
		"场景色附件」（= tonemap，taa pass 要插在它前并把它的色输入换成 taa_out）；自定义 blit 上屏图用 composite blit = 必无落点",
		"删 render_graph.lua 的 attachments/passes 两键（回落内建 deferred 图），或 aa 改 \"off\"/\"fsr\"");
}

/**
 * 批 15.1 前半：SSR 图装饰（与 decorateVelocityOrThrow 同构；抽函数控复杂度）。
 * 关（默认）= 不调 decorateSsrPass = 图里根本没有这个 pass（**结构性**逐位不变，
 * 不是"有但旁路"）。🔴 债-129 S3-A：原第四条「借不到可 store 的 depth」**已删** ——
 * 借不到时引用规范名照插、由 `compileRenderGraph` 硬拒（进程起不来），不再走本处的降级出声。
 * 🔴 债-129 S3-C：剩下三条真 skip 任一命中 = **拒启动**（旧行为是 warn + 装配层整套不建 = 本次
 *  运行没有屏幕空间反射）。三条里只有 ③（G-buffer 契约表）是 compile **放过**的形态（`emissive`
 *  不被任何 pass 引用 ⟹ 缺了也不报未知附件），①② 同样是「图合法而能力没落图」——三条都得拒。
 * @return 是否真正装饰落图（false 只可能是「没请求」）
 */
bool decorateSsrOrThrow(RgGraphDesc& desc, bool ssrEnabled) {
	if (!ssrEnabled)
		return false;
	if (decorateSsrPass(desc))
		return true;
	throw decorationRefused("ssr.enabled = true", "decorateSsrPass 三条判据之一未过：① taa / ao_apply 已在图里 = main_impl 的"
		"「SSR 先于它们装饰」调用序被挪错 ② swapchainColorConsumerIndex 未命中 = 无 pass 同时「写 swapchain」且「sampleRead 场景色」"
		"（自定义 blit 上屏图）③ G-buffer 契约表 kGBufferAttachments 通道不齐 = 这张图不是 deferred 图（SSR 是 deferred-only；"
		"当年 D1 对等豁免拍板 forward 不跟，docs/phase15_plan.md §0.1，forward 已随刀②.2 删除；含不被引用的 emissive ⟹ compile 不替你拒这条）", "删 render_graph.lua 的 attachments/passes 两键（回落内建 deferred 图），或 ssr.enabled = false");
}

/**
 * 实时链 compute pass 档第三刀：`rtgi_trace` 图装饰（与 `decorateSsrOrThrow` 同构；抽函数控复杂度）。
 *
 * 关（默认）= 不调 `decorateRtgiTracePass` = 图里根本没有这条 pass（**结构性**逐位不变，四枚
 * 截图锚的前提，不是"有但旁路"）。
 *
 * 🔴 开而装饰器返回 false = **拒启动**（`decorationRefused`），与 ssr / taa / velocity / ao_apply
 * 四条同纪律（债-129 S3-C）：装饰器返回 false 的图 `compileRenderGraph` **照样编得过**（能力没
 * 落图不是布局错误），warn + 继续跑 = 配了能力却静默拿到出厂图。两条未过判据都在装饰器接口
 * 注释里（① 无 deferred 光照 pass ② G-buffer 契约表不齐），两条都是「这张图不是我们要贴的那张」。
 *
 * ⚠ 本包装**不**判「`rtgi.enabled` 没开」——那是**蕴含关系**，判点在装配层
 * （`assembleBackEnd` 拿 `RtgiBake::traceSlots()` 无值即抛）。为什么分两处：装饰器只管图形态
 * （它跑在 compile 之前，此刻连设备资源都还没领），而"烘焙在不在场"是装配事实。两处各自硬失败，
 * 消息各点名自己那一半，合起来覆盖 `rtgi.realtime=true` 的全部失败形态。
 *
 * ## 天空亮格显式采样（门 `rtgi.sky_nee`）：本包装是它**唯一**的准入裁决点
 *
 * 只有这里同时拿着 `rtgi.realtime` / `rtgi.sky_nee` / `rtgi.restir` / `rtgi.gi_source` 四枚配置，而
 * `decorateDdgiOrThrow` 在它**之后**跑（判到那边时实时链已经插完，冲突已经晚了）。装饰器本体只吃
 * bool、不读配置——第二个读配置的地方 = 两条路径可以各自认为该自己上。
 *
 * 同一节里还挂着 ReSTIR GI 第 1 段（门 `rtgi.restir`）的三条准入判据（蕴含 realtime、
 * 与 sky_nee 互斥、与 ddgi 互斥）。互斥的那两条是**第 1 段的定义性限制**：sky_nee 那条 pass
 * 接不到 ReSTIR 臂上（它两端都是被替换掉的 signal），理由全文在判据旁边。
 *
 * @param desc    图声明（原地修改）
 * @param runtime 配置（本包装读六枚：`rtgiRealtime` / `rtgiSkyNee` / `rtgiRestir` /
 *                `rtgiRestirSpatial` / `rtgiNrdShape` / `giSource`。
 *                收整个 config 而不是一个 bool 的理由 = 上面那几条蕴含/互斥判据；形参形态先例 =
 *                同文件的 `decorateDdgiOrThrow(desc, runtime)`）
 * @throw std::runtime_error 九种形态：① `sky_nee` 而 `realtime` 假 ② `sky_nee` 而 `gi_source=ddgi`
 *                           ③ `restir` 而 `realtime` 假 ④ `restir` 而 `gi_source=ddgi`
 *                           ⑤ `restir_spatial` 而 `restir` 假（第 3 段的蕴含）
 *                           ⑥ `nrd_shape` 而 `restir` 假（NRD 形状尾的蕴含）
 *                           ⑦ `nrd_split_tail` 而 `restir`/`nrd_shape` 假（P2a 分通道档的蕴含）
 *                           ⑧ 门开而装饰器两条图判据之一未过
 *                           ⚠ 第 5 刀删掉了原来那条「`restir` 而 `sky_nee`」的互斥 —— 两门现在
 *                           可以共存（各自臂内各接各的 NEE 落点），判据见函数体那段注释。
 * @return 是否真正装饰落图（false 只可能是「没请求」）
 */
/**
 * 自研尾**分通道档**（门 `rtgi.nrd_split_tail`，P2a）的蕴含判据（装配前置，默认门关）。
 *
 * 🔴 必须排在 `!rtgiRealtime` 早退**之前**（逐字同
 *   sky_nee 那几条的理由）：漏判的现场不是崩溃，是"配了能力而什么都没发生"的静默 return false。
 * · 蕴含 `restir && nrd_shape`：本档改的是 `restir_resolve` 的输出与**去噪尾**的矩落点，
 *   两条都不在对照臂 / 门关尾里；开在对照臂上 = 多一张无人读的附件，且第 2 步之后会是
 *   两路 demod 写进 `rtgi_fixed`/`rtgi_fixed2` 而下游按旧口径读（那是"画面暗一个 albedo 倍"）。
 */
void requireNrdSplitTailRelations(const RuntimeConfig& runtime) {
	if (!runtime.rtgiNrdSplitTail)
		return;
	if (!runtime.rtgiRestir || !runtime.rtgiNrdShape)
		throw decorationRefused("rtgi.nrd_split_tail = true",
			"本门蕴含 rtgi.restir 与 rtgi.nrd_shape：它改的是 restir_resolve 的第四条输出与去噪尾"
			"的矩落点（rtgi_fixed_variance），这两处只在 ReSTIR 臂的 NRD 形状尾里存在",
			"rtgi.restir = true 且 rtgi.nrd_shape = true（这才是本门要跑的尾），或 rtgi.nrd_split_tail = false");
}

/**
 * P4a 能力组（`rtgi.denoise.wet_spec_filter`）的**蕴含**判据。
 *
 * 它读的是 spec 那一路三轮 à-trous 的输出、写 `rtgi_diffuse_spec_wet`，而那条链只在
 * `nrd_split_tail` 档存在。`nrd_split_tail` 自己的 helper 已经保证了 `restir && nrd_shape`，
 * 所以本处只再判一次它——判点写在最靠前的位置，与其余蕴含判据同一条纪律
 * （否则「配了能力而什么都没发生」会走成静默的 return false）。
 */
void requireWetSpecFilterRelations(const RuntimeConfig& runtime) {
	// 🔴 P4b（2026-11-19）起本函数管**整条能力组链**的两级蕴含，且**不**在 `!wetSpecFilter` 时
	//   早退——否则「只开 wet_spec_firefly」这条非法组合会走成一次静默的无事发生（配了能力而
	//   什么都没变，正是本仓反复登记的假绿形态）。判点仍然**只有这一处**（解析期不判跨键蕴含，
	//   免得两处可以各自判得不一样）。
	if (runtime.rtgiDenoiseWetSpecFirefly && !runtime.rtgiDenoiseWetSpecFilter)
		throw decorationRefused("rtgi.denoise.wet_spec_firefly = true",
			"本门蕴含 rtgi.denoise.wet_spec_filter：火点抑制是 `rtgi_wet_spec_filter` 那条 pass "
			"**里面**的分支（它读 rtgi_wet_weight.y，而那张图只在能力组开时才存在），能力组关着"
			"开它 = 一条没有读者的配置位，图与画面都不会有任何变化",
			"rtgi.denoise.wet_spec_filter = true（这才是本档要挂的 pass），"
			"或 rtgi.denoise.wet_spec_firefly = false");
	if (!runtime.rtgiDenoiseWetSpecFilter)
		return;
	if (!runtime.rtgiNrdSplitTail)
		throw decorationRefused("rtgi.denoise.wet_spec_filter = true",
			"本门蕴含 rtgi.nrd_split_tail：它读的是 spec 那一路三轮 à-trous 的输出"
			"（rtgi_diffuse_spec），而那条链只在自研分通道档存在；关着分通道档开它 = "
			"一条没有输入也没有输出的能力组，图里不会出现任何东西",
			"rtgi.nrd_split_tail = true（这才是本门要跑的尾），或 rtgi.denoise.wet_spec_filter = false");
}

/** RTGI 图装饰包装（判据全文见上一段）。 */
bool decorateRtgiTraceOrThrow(RgGraphDesc& desc, const RuntimeConfig& runtime) {
	const bool rtgiRealtime = runtime.rtgiRealtime;
	// 🔴 蕴含判据必须排在 `!rtgiRealtime` 早退**之前**：否则「sky_nee=true 而 realtime=false」会
	// 走成一次静默的 return false = 配了能力而什么都没发生，正是本仓反复登记的假绿形态。
	if (runtime.rtgiSkyNee && !rtgiRealtime)
		throw decorationRefused("rtgi.sky_nee = true",
			"本门蕴含 rtgi.realtime：rtgi_skynee 是**插进**实时链的（rtgi_trace 之后、rtgi_temporal "
			"之前，读 trace 的本帧 L、写 temporal 要读的 signal_nee），实时链整条不在图里时它没有"
			"任何上下游可接",
			"rtgi.realtime = true（推荐，这才是本门要跑的臂），或 rtgi.sky_nee = false");
	// 🔴 互斥判据：DDGI 与本链都往 light/transparent 挂 GI 输入边，而 `decorateDdgiOrThrow` 在本
	// 函数**之后**跑（见 compileGraphOrThrow 的调用序）——不在这里拒，症状是图里两条 GI 链并存、
	// 交付画面的间接漫反射到底来自哪条没有任何地方说过。
	if (runtime.rtgiSkyNee && runtime.giSource == GiSource::ddgi)
		throw decorationRefused("rtgi.sky_nee = true 且 rtgi.gi_source = \"ddgi\"",
			"两个 GI 来源互斥：天空亮格显式采样补的是**屏幕空间实时链**的入射光（它的产物写进 "
			"rtgi_signal_nee 给 rtgi_temporal 累积），DDGI 是世界空间探针网格的另一条 GI。同时上 = "
			"light/transparent 上两条 GI 输入边，而本门的全部判据都建立在「这一臂的 GI 来自实时链」上",
			"rtgi.gi_source = \"sh9\"（实时链 + 天空亮格这条臂），或 rtgi.sky_nee = false");
	// ── ReSTIR GI 第 1 段（门 `rtgi.restir`）三条准入判据 ──
	// 与上面 sky_nee 那两条同构、同理由（蕴含判据必须排在 `!rtgiRealtime` 早退之前）。
	if (runtime.rtgiRestir && !rtgiRealtime)
		throw decorationRefused("rtgi.restir = true",
			"本门蕴含 rtgi.realtime：restir_init/restir_resolve 是**替换**实时链生产段的（它们写的是 "
			"rtgi_fixed/rtgi_fixed2，读者是 à-trous 三轮与 upsample，而那几条 pass 由本装饰器在"
			"实时链分支里插），实时链整条不在图里时它们没有下游可接",
			"rtgi.realtime = true（推荐，这才是本门要跑的臂），或 rtgi.restir = false");
	// ── `restir` 与 `sky_nee` **不再互斥**（第 5 刀）：同一道门，两条臂各接各的 ──────────────
	// 原来这里 throw，理由是「rtgi_skynee 那条 pass 在实验臂里没有输入也没有输出」—— 那条理由
	// **到今天仍然成立**，成立的是那条 **pass**，不是那件**事**。第 5 刀把"把太阳格从随机采样里
	// 拿掉、改成确定性 NEE"这件事在实验臂里落到了 `restir_resolve` 内部（划分契约、π 契约、
	// 天空像素不补、cosθ 判据全部逐字沿用对照臂那份），于是：
	//   · 对照臂（restir=false）：`rtgi_skynee` pass + `rtgi_signal_nee` 附件，**一字未动**；
	//   · 实验臂（restir=true）：不插那条 pass、不申报那张附件（`appendRtgiAttachments` 里
	//     `skyNee && !restir`），NEE 在 resolve 内；
	//   · 两臂的 A 格判定都来自烘焙的**同一个** `RtgiTraceSlots::skyNee`（判据说"无集中亮源"
	//     时是 enabled=false），谁都不重算划分、谁都不读配置。
	// 🔴 第 6 刀：本臂**不再需要**用户同时开 `rtgi.sky_nee` —— 划分的启起点是
	//   `main_rtgi_boot.cppm` 的 `.skyNee = rtgiSkyNee || rtgiRestir`（安全不变式写在那里）。
	//   于是 `restir = true + sky_nee = false` 这一档的含义从"无 NEE 的 B 臂"（实测全帧能量
	//   偏低 5.10%）变成了"带 NEE 的 ReSTIR 臂"，而**图形态一点没变**：本函数传给装饰器的
	//   仍是配置 `runtime.rtgiSkyNee`，那条 legacy pass 与那张附件的插入条件 `skyNee && !restir`
	//   在 restir 为真时恒假。变的只有烘焙那侧 —— B-only 表建不建、resolve 补不补 A 格。
	// ⚠ 为什么不是"往 init 的候选集里加一条定向候选"（第 1 段文件头当年猜的形态）：那条路里太阳
	//   样本仍然是**随机被选中**的，逐帧方差只是变小而不是归零；本刀要治的正是那个逐帧来去。
	//   放在 resolve 之后（à-trous 之前）的确定项，方差恒为 0。
	// 🔴 与 DDGI 互斥：判据与上面 sky_nee 那条同一条（两条 GI 链都往 light/transparent 挂输入边），
	// 而 `decorateDdgiOrThrow` 在本函数**之后**跑。
	if (runtime.rtgiRestir && runtime.giSource == GiSource::ddgi)
		throw decorationRefused("rtgi.restir = true 且 rtgi.gi_source = \"ddgi\"",
			"两个 GI 来源互斥：ReSTIR 臂替换的是**屏幕空间实时链**的生产段（产物经 à-trous + "
			"upsample 后进 light/transparent 的 GI 输入边），DDGI 是世界空间探针网格的另一条 GI。"
			"同时上 = light/transparent 上两条 GI 输入边，而本臂的全部判据都建立在「这一臂的 GI "
			"来自 ReSTIR reservoir」上",
			"rtgi.gi_source = \"sh9\"（ReSTIR 这条臂），或 rtgi.restir = false");
	// 🔴 第 3 段门的**蕴含**判据（必须排在 `!rtgiRealtime` 早退之前，理由逐字同上面 sky_nee
	// 那条：否则"配了能力而什么都没发生"会走成一次静默的 return false）。
	// `restir_spatial` 只是把 temporal 的输出再合并一次同帧邻居，`restir` 关时它既没有输入
	//（temporal 四张不在图里）也没有输出读者（resolve 不在图里）—— 配了它而 restir 关，
	// 唯一可能的"生效"就是白申报四张附件，那正是本门要消掉的形态。
	if (runtime.rtgiRestirSpatial && !runtime.rtgiRestir)
		throw decorationRefused("rtgi.restir_spatial = true",
			"本门蕴含 rtgi.restir：restir_spatial 读的是 restir_temporal 本帧刚写的四张 reservoir、"
			"写的四张只由 restir_resolve 消费，而这两条 pass 都在 rtgi.restir 的实验臂生产段里；"
			"restir 关时实时链生产段是 trace/temporal/history_fix 那四条，它没有输入也没有读者",
			"rtgi.restir = true（这才是本门要跑的臂），或 rtgi.restir_spatial = false");
	// 🔴 NRD 形状尾门的**蕴含**判据（必须排在 `!rtgiRealtime` 早退之前，理由逐字同上面 sky_nee
	// 与 restir_spatial 那两条：否则「配了能力而什么都没发生」会走成一次静默的 return false）。
	// 本线要回答的第一件事是「换图不换数值能不能被机器验」，而它的读数口径是**对 ReSTIR 交付面**：
	// pack 读的 `rtgi_fixed` 在两条臂里都有写者，所以 restir 关时接上去**也编得过、也不崩**——
	// 只是那条恒等锚判的不再是本线要判的东西（对照臂的 à-trous 输入另有其门）。正因为漏判的现场
	// 是"静默多跑两条 pass"而不是报错，判点只能放在这里，不能指望图侧或 compile。
	requireNrdSplitTailRelations(runtime);
	requireWetSpecFilterRelations(runtime);
	if (runtime.rtgiNrdShape && !runtime.rtgiRestir)
		throw decorationRefused("rtgi.nrd_shape = true",
			"本门蕴含 rtgi.restir：两条恒等 pass 夹的是 **ReSTIR 臂**的去噪尾（pack 读的 rtgi_fixed "
			"以 restir_resolve 为写者、本线的逐位锚以 ReSTIR 交付面为读数口径），而 à-trous 三轮与 "
			"upsample 换读的那两张 nrd 附件只在 restir 为真时才申报；restir 关时开本门只会白跑两条 "
			"pass，而画面与门关逐位相同 = 一条没有任何东西在判的能力",
			"rtgi.restir = true（这才是本门要跑的臂），或 rtgi.nrd_shape = false");
	if (!rtgiRealtime)
		return false;
	if (decorateRtgiTracePass(desc, runtime.rtgiSkyNee, runtime.rtgiRestir,
			runtime.rtgiRestirSpatial, runtime.rtgiNrdShape,
			runtime.rtgiNrdSplitTail, runtime.rtgiDenoiseWetSpecFilter))
		return true;
	throw decorationRefused("rtgi.realtime = true", "decorateRtgiTracePass 两条判据之一未过：① 图里没有 kind=drawLight 且 "
		"state=\"light\" 的 pass（rtgi_trace 锚在它之前——它读的 depth/gbuffer_normal 由 geometry 写，"
		"而它的消费者是 light；自定义图没写 deferred 光照 pass 就无处可插）② G-buffer 契约表 "
		"kGBufferAttachments 通道不齐 = 这张图不是 deferred 图（实时 GI 与 SSR 同一条 deferred-only "
		"边界，含不被引用的通道 ⟹ compile 不替你拒这条）",
		"删 render_graph.lua 的 attachments/passes 两键（回落内建 deferred 图），或 rtgi.realtime = false");
}

/**
 * ReSTIR DI Stage 4b 的图装饰包装：与 `decorateRtgiTraceOrThrow` 同构（蕴含判据排在早退之前）。
 *
 * - `rtgi.di=false` → 返回 false，不调装饰器（图逐位不变）。
 * - `rtgi.di=true && !rtgi.enabled` → **拒启动**：DI 的初始可见性射线要 TLAS，而 TLAS 由
 *   `rtgi.enabled` 的烘焙建立；静默跳过 = 配了 DI 却没有 DI。
 * - 图里没有 deferred `light` pass / G-buffer 契约不齐 → 拒启动（`decorateRtgiDiPass` 返回
 *   false 的唯一两种来源），消息点名缺哪类锚点。
 * @param desc    图声明（原地修改）
 * @param runtime 配置（本包装读 `rtgiDi` / `rtgiEnabled` 两枚）
 * @return 是否真正装饰落图
 */
bool decorateRtgiDiOrThrow(RgGraphDesc& desc, const RuntimeConfig& runtime) {
	if (!runtime.rtgiDi)
		return false;
	if (!runtime.rtgiEnabled)
		throw decorationRefused("rtgi.di = true",
			"DI initial sampling 的初始可见性射线要 TLAS，而 TLAS 只在 rtgi.enabled 的"
			"烘焙里建立；rtgi.enabled=false 时没有 TLAS 可绑，静默跳过就是「配了 DI 却没有 DI」",
			"rtgi.enabled = true（并确保 RT 设备可用），或 rtgi.di = false");
	if (!decorateRtgiDiPass(desc))
		throw decorationRefused("rtgi.di = true",
			"图里没有 state=light 的 drawLight pass，或 kGBufferAttachments 契约表不齐 —— "
			"DI initial sampling 读 depth/normal/albedo/metalrough，并锚在 light 之前",
			"用 deferredRenderGraphDesc（或补齐 light pass + G-buffer 契约），或 rtgi.di = false");
	return true;
}

/**
 * DDGI（M1-B，选路键 `rtgi.gi_source`）的图装饰包装：与 `decorateRtgiTraceOrThrow` 同构。
 *
 * 关（出厂默认 `"sh9"`）= 不调 `decorateDdgiPasses` = 图里根本没有那三条 pass（**结构性**逐位
 * 不变，出厂锚的前提，不是"有但旁路"）。
 * 🔴 开而装饰器返回 false = **拒启动**（`decorationRefused`），与 ssr / taa / velocity / ao_apply /
 * rtgi_trace / rtao 同纪律（债-129 S3-C）：装饰器返回 false 的图 `compileRenderGraph` **照样编得过**
 * （pass 没落图不是布局错误），warn + 继续跑 = 配了 DDGI 而静默拿到出厂图，而 DDGI 臂的全部判据
 * 都建立在「这一臂的 GI 来自探针网格」上。
 *
 * ⚠ 本包装**不**判「`rtgi.enabled` 没开」——那是**蕴含关系**，判点在装配层
 * （`assembleDdgiPasses` 的 `ddgiCheckEnabled`，那里才看得见烘焙有没有产出 TLAS）。分工逐字照
 * `decorateRtgiTraceOrThrow`：装饰器只管图形态（跑在 compile 之前，此刻连设备资源都还没领）。
 *
 * @return 是否真正装饰落图（false 只可能是「没选 ddgi 档」）
 */
bool decorateDdgiOrThrow(RgGraphDesc& desc, const RuntimeConfig& runtime) {
	if (runtime.giSource != GiSource::ddgi)
		return false;
	// 体积描述由 `rtgi.grid` 现造（装饰器需要五张图的 extent）。非法参数在这里就抛
	// `std::invalid_argument` 并点名是哪一项——启动期硬失败，不留到装配层。
	const DdgiVolumeDesc volume = ddgiVolumeFromRuntime(runtime);
	if (decorateDdgiPasses(desc, volume))
		return true;
	throw decorationRefused("rtgi.gi_source = \"ddgi\"", "decorateDdgiPasses 两条判据之一未过："
		"① 图里没有 kind=drawLight 且 state=\"light\" 的 pass（三条 ddgi pass 插在它之前——"
		"图集的消费者是 light / transparent，自定义图没写 deferred 光照 pass 就无处可插）"
		"② G-buffer 契约表 kGBufferAttachments 通道不齐 = 这张图不是 deferred 图"
		"（DDGI 与 SSR / 实时 GI 同一条 deferred-only 边界）",
		"删 render_graph.lua 的 attachments/passes 两键（回落内建 deferred 图），"
		"或 rtgi.gi_source = \"sh9\"");
}

/**
 * `ao.mode = "rtao"`（ray-traced AO 通道）的图装饰包装：把**既有的** `ao` pass 换成 rtao 通道
 * ——重命名 pass/state 成 `"rtao"`（= 执行器据此查到 `rtao` 管线条目）+ 追加一条
 * `gbuffer_normal` 的 sampleRead 输入。
 *
 * ssao 档（默认）= 不调 `applyRtaoChannel` = 图逐位不变（四枚截图锚的前提，**结构性**旁路）。
 * 🔴 rtao 档而装饰器返回 false = **拒启动**（`decorationRefused`），与 picking / highlight / ssr /
 * velocity / taa / ao_apply / rtgi_trace 同纪律（债-129 S3-C）：装饰器返回 false 的图
 * `compileRenderGraph` **照样编得过**（少一条输入边不是布局错误），warn + 继续跑 = 配了 rtao
 * 而 shader 采一张从未转布局的图（VVL 报布局不符）或压根没接上。
 *
 * ⚠ 本包装**不**判「`rtgi.enabled` 没开」——那是**蕴含关系**，判点在装配层
 * （`main:shadow_slots::rtaoTlasSlotOrThrow`，那里才看得见烘焙有没有产出 TLAS）。分工逐字同
 * `decorateRtgiTraceOrThrow`：装饰器只管图形态（它跑在 compile 之前，此刻连设备资源都还没领），
 * 而"烘焙在不在场"是装配事实。两处各自硬失败、各点名自己那一半。
 *
 * @return 是否真正装饰落图（false 只可能是「没选 rtao 档」）
 */
bool decorateRtaoOrThrow(RgGraphDesc& desc, AoMode aoMode) {
	if (aoMode != AoMode::rtao)
		return false;
	if (applyRtaoChannel(desc))
		return true;
	throw decorationRefused("ao.mode = \"rtao\"", "applyRtaoChannel 两条判据之一未过：① 图里没有 state=\"ao\" 的 "
		"pass（rtao 通道改的就是那条 pass 的身份，没有它就没有可改的对象；自定义图没写 AO pass 即如此）"
		"② 图里没有 gbuffer_normal 附件 = 这张图不是 deferred 图（RTAO 的法向来自它，与 SSR / 实时 GI "
		"同一条 deferred-only 边界）",
		"删 render_graph.lua 的 attachments/passes 两键（回落内建 deferred 图），或 ao.mode = \"ssao\"");
}

/**
 * 债-178 **接触阴影**（门 = configs/shadow.lua 顶层 `contact_shadow`，三档 off/ss/rt）的图装饰包装：
 * 与 `decorateRtaoOrThrow` / `decorateRtgiTraceOrThrow` 同构。
 *
 * 关（出厂默认 `"off"`）= 不调 `decorateContactShadowPass` = 图里根本没有这条 pass、没有这张
 * 附件（**结构性**逐位不变，出厂截图锚 a7f66306a94ffb6e 的前提，不是"有但旁路"）。
 * 🔴 开而装饰器返回 false = **拒启动**（`decorationRefused`），与 picking / highlight / ssr /
 * velocity / taa / ao_apply / rtgi_trace / rtao / ddgi 同纪律（债-129 S3-C）：装饰器返回 false
 * 的图 `compileRenderGraph` **照样编得过**（少一条 pass 不是布局错误），warn + 继续跑 =
 * 配了接触阴影而静默拿到出厂图，而这条能力的全部判据都建立在「这一臂的图里有 contact_shadow」上。
 *
 * 🔴 本包装收**档位**而不是布尔：那条 depth 输入是**档相关**的（ss 采深度、rt 不采），而它必须
 * 与装配层选的那份 SPV 同源。同源的做法 = 两边都从 `shadowFormPlan()` 那一份枚举算，
 * 装饰器侧传 `wantsDepthInput`、装配侧传 `mode`（判点 `main:assets::gBufferSlotsAndLightEntry`）。
 * 两处不同源的后果不是「画面错」而是 **VVL 报布局不符**（ss 少声明）或白搭一趟 barrier（rt 多声明）。
 *
 * ⚠ 本包装**不**判「`rtgi.enabled` 没开」——那是**蕴含关系**，且只对 `"rt"` 档成立，判点在装配层
 * （`main:shadow_slots::contactTlasSlotOrThrow`，那里才看得见烘焙有没有产出 TLAS）。分工逐字同
 * `decorateRtaoOrThrow`：装饰器只管图形态（跑在 compile 之前，此刻连设备资源都还没领），
 * 而"烘焙在不在场"是装配事实。两处各自硬失败、各点名自己那一半。
 *
 * @param desc 图声明（原地修改）
 * @param mode 接触阴影档位（off = 不调装饰器）
 * @return 是否真正装饰落图（false 只可能是「没请求」= off）
 */
bool decorateContactShadowOrThrow(RgGraphDesc& desc, ContactShadowMode mode) {
	if (mode == ContactShadowMode::off)
		return false;
	if (decorateContactShadowPass(desc, mode == ContactShadowMode::screenSpace))
		return true;
	const std::string asked = std::string{"shadow.contact_shadow = \""}
		+ contactShadowModeName(mode) + "\"";
	throw decorationRefused(asked, "decorateContactShadowPass 两条判据之一未过："
		"① 图里没有 kind=drawLight 且 state=\"light\" 的 pass（contact_shadow 的可见度只被 deferred "
		"光照消费，插在它之前；自定义图没写 deferred 光照 pass 就无处可插，也没人乘这张图）"
		"② G-buffer 契约表 kGBufferAttachments 通道不齐 = 这张图不是 deferred 图（接触阴影的射线原点"
		"与法向来自 gbuffer_position / gbuffer_normal，与 SSR / 实时 GI / RTAO 同一条 deferred-only 边界）",
		"删 render_graph.lua 的 attachments/passes 两键（回落内建 deferred 图），或 shadow.contact_shadow = \"off\"");
}

/**
 * 前向点光硬阴影（门 = configs/shadow.lua 顶层 `point_shadows`，两档 off/rt）的图装饰包装：
 * 与 `decorateContactShadowOrThrow` 同构。
 *
 * 关（代码默认 `"off"`）= 不调 `decoratePointShadowPass` = 图里根本没有这条 pass/附件
 * （结构性逐位不变，QA 靶目录不写本键就走这一臂）。开而装饰器返回 false = **拒启动**
 * （`decorationRefused`），同债-129 S3-C 的纪律：装饰器返回 false 的图 compile 照样编得过，
 * warn + 继续 = 配了点光阴影却静默拿到出厂图，而这条能力的判据全建立在"这一臂的图里有
 * point_shadow"上。
 *
 * ⚠ 本包装不判 `rtgi.enabled`——那是蕴含关系，判点在装配层
 * （`main:shadow_slots::pointShadowTlasSlotOrThrow`，那里才看得见烘焙有没有产出 TLAS）。
 * @param mode 点光阴影档位（off = 不调装饰器）
 * @return 是否真正装饰落图（false 只可能是「没请求」= off）
 */
bool decoratePointShadowOrThrow(RgGraphDesc& desc, PointShadowMode mode) {
	if (mode == PointShadowMode::off)
		return false;
	if (decoratePointShadowPass(desc))
		return true;
	const std::string asked = std::string{"shadow.point_shadows = \""}
		+ pointShadowModeName(mode) + "\"";
	throw decorationRefused(asked, "decoratePointShadowPass 两条判据之一未过："
		"① 图里没有 kind=drawLight 且 state=\"light\" 的 pass（point_shadow 的可见度只被 deferred "
		"光照消费，插在它之前；自定义图没写 deferred 光照 pass 就无处可插，也没人乘这张图）"
		"② G-buffer 契约表 kGBufferAttachments 通道不齐 = 这张图不是 deferred 图（射线原点"
		"与法向来自 gbuffer_position / gbuffer_normal，与 SSR / 实时 GI / RTAO 同一条 deferred-only 边界）",
		"删 render_graph.lua 的 attachments/passes 两键（回落内建 deferred 图），或 shadow.point_shadows = \"off\"");
}

/**
 * 加载 configs/render_graph.lua + `compileRenderGraph`（校验 + barrier 布局链推导）+
 * 按**图事实**求值 `deferredMode`（2026-10-18 刀②：原按配置层 variant，那枚枚举已删——
 * 装配路径消费图事实 `graphHasDeferredLight`，自定义图手写 light pass 也照样拿到装配）。
 *
 * 四个图形态开关全部由 `RuntimeConfig` 派生（`aaWantsTaa()` / `velocityField` / `aaWantsFsr()` /
 * `ssr.enabled`）——**单一真相源在 runtime_config**，调用点不逐项推导，省行也防漏传。
 *
 * 🔴 **失败即起不来**（债-129 S3-C，2026-10-17）：任何图错误**或任何「配置请求了本图接不了的能力」**
 * 都抛 `std::runtime_error`，由 `main` 的 catch 打 `错误: {}` 并返回 -1。后者取代了此前六个
 * 「warn + 继续启动」出口——静默跳过 = 本次运行没有该能力而画面照出，且 compile 不报错（图是**合法**
 * 的，只是没接线），正是本债的病。各出口的未命中判据见四个 `decorateXxxOrThrow` 的注释。
 *
 * @param path   render_graph.lua 的路径（调用点给 `configPath(...)`）
 * @param runtime 已解析的 runtime 配置（四个开关的唯一来源）
 * @return 编译图 + 各装饰是否落图（`CompiledGraphResult`；抛异常时调用方拿不到它）
 */
CompiledGraphResult compileGraphOrThrow(const char* path, const RuntimeConfig& runtime) {
	// 批 15.1 前半：四个图形态开关改由 RuntimeConfig 派生（= 原四形参的逐位同值来源，
	// 单一真相源在 runtime_config；main() 调用点不再逐项推导，省行也防漏传）。
	const bool taaEnabled = runtime.aaWantsTaa();
	const bool velocityEnabled = runtime.velocityField;
	const bool fsrEnabled = runtime.aaWantsFsr();
	const bool ssrEnabled = runtime.ssrEnabled;
	auto graphConfig = loadRenderGraphConfig(path);
	if (!graphConfig)
		throw std::runtime_error(graphConfig.error().describe());
	RgGraphDesc desc = std::move(*graphConfig);
	// 🔴 债-129 S3-C：装饰失败**不再出声了事**，改成抛 std::runtime_error 拒启动（与下面
	// compileRenderGraph 失败同一形态、同一层级——都在启动期、都不进帧循环）。理由：装饰器返回
	// false 的图 compile **照样编得过**（能力没落图不是布局错误），warn + 继续跑 = 配了能力却静默
	// 拿到出厂图 = 本债的病本体。消息必须点名「哪个配置键 / 哪条锚点判据没命中 / 怎么修」，
	// 让「为什么没插进去」不用读代码（旧 warn 已做到的那半保留）。两处同门 = diagnostics.picking：
	// object_id 的锚点内建图都有（缺它 = 自定义 passes 的事），高亮的锚点在 blit 上屏图必不命中
	// （blit 上屏 = 无 sampleRead 色消费者）——这两条事实从旧消息里挪到这里，消息本体保持短。
	if (diagnostics().picking && !decoratePickingPass(desc)) {
		throw decorationRefused("diagnostics.picking = true", "decoratePickingPass 锚点未命中 = 图里没有「kind = drawMesh 且 "
			"drawSource = opaque 且输出 depthWrite」的 pass（object_id pass 插在它后面、借它的 depth 附件测深）",
			"在 render_graph.lua 的 passes 里补一个 opaque + depth 的 draw pass，或 diagnostics.lua 的 picking = false");
	}
	// 批 10.7：高亮 pass 装饰（写既有 scene_hdr + depth，插图末；同门 = 默认关不调用）。
	// B2-5 起拆成 plan + apply 两步，且**计划无条件算**（纯函数、无副作用）：
	//  - 门开 → 落图，并把这张单子交给 Renderer 登记成「可撤回」；
	//  - 门关 → 不落图，但单子照样带出去当「从零插上它」的配方（RPC 打开关才有的可插）。
	// 为什么不能等运行期再算：撤回要还原的跨 pass 补丁**原值**只在「装饰落图之前」问得到
	// （见 RgStoreOpPatch::originalStoreOp），事后重算问到的已经是装饰后的值。
	CompiledGraphResult result;  // 只用来带 highlightPlan 出去（其余字段末尾聚合初始化）
	result.highlightPlan = planHighlightDecoration(desc);
	if (diagnostics().picking && !applyHighlightPlan(desc, result.highlightPlan)) {
		// 🔴 债-129 S3-C：这里原来还有一句 `result.highlightPlan = {};`（"没落图 = 没有可登记的
		// 东西"）—— 随 warn→throw 一起删：抛出去之后 result 整个作废，那句成了不可达的死码。
		throw decorationRefused("diagnostics.picking = true", "planHighlightDecoration 判不适用 = 图里没有「首个 sampleRead 场景色"
			"附件」的 pass（高亮要插在它之前、写同一张色附件叠加），或其前无 depth 写者可借；自定义 blit 上屏图 = 无色消费者",
			"删掉 render_graph.lua 的 attachments/passes 两键（回落内建 deferred 图），或 diagnostics.lua 的 picking = false");
	}
	// Phase 11 批 11.2：阴影 pass 装饰**无条件**（不再由 diagnostics 门控）。原因（实测驱动）：
	// 光照管线条目**无条件把阴影图的描述槽烘焙进去**，所以图里必须无条件地有这张图
	// 与其布局链（否则开关时描述绑定的图从未被任何 pass 转换布局 → 采样它就报 VVL）。
	// 门控改到渲染侧：关时阴影段**零 draw**（只清 4 MB 深度，近乎免费），图内全是
	// 1.0 = 无遮挡 → 采样结果恒为全亮 → 成片逐位不变。
	decorateShadowPass(desc, kShadowMapSize);
	if (auto* logger = RLLogger::getInstance())
		logger->info("shadow: 已装饰 depth-only 阴影 pass（{}² {}，{} 级；投影体清单由 "
			"shadow.lua 的 mode 门控（形态表 drawAtlas），mode = \"none\" 时段内零 draw = 画面逐位不变）",
			kShadowMapSize, kShadowMapFormat, kActiveShadowCascades);
	// 实时链 compute pass 档第三刀：`rtgi_trace` 插在 shadow **之后**、ssr **之前**。
	// 为什么是这个位置（不是"随便找个空位"）：
	//  ① 必须在 shadow 之后 —— `decorateShadowPass` 会往 `state ∈ {opaque, transparent, light}` 的
	//     pass 上追加阴影图输入。本 pass 排在它之后 ⟹ 自动**不**被追加（trace 不采阴影图），
	//     不必为"哪些 pass 该有阴影输入"再写一份判据（那份名单的唯一主人是 shadow 装饰器）。
	//  ② 必须在 ssr 之前 —— 与 ssr 无依赖关系（两者读同一批 G-buffer/depth、写不同的图），但
	//     ssr / velocity / taa / ao_apply 四个装饰器都锚「写 swapchain 且采色」的 tonemap 并按
	//     当时的下标插入。本 pass 插在 **light** 之前，位置在 tonemap 之前两格以上，先插后插
	//     都不改变那四个的下标搜索结果（它们现搜、不缓存下标）；而反过来若让本 pass 后插，
	//     它就得多背一条"别踩链上装饰器的下标"的隐性契约。先插 = 少一条要维护的不变量。
	//  ③ 与 ssr/taa 的 tonemap 前插点**无冲突**：那四个插在 tonemap 之前，本 pass 插在 light
	//     之前，两个插入点之间隔着 light + transparent 两条 pass。
	// 默认关 = 不调用 = 图里没有这条 pass = 四枚截图锚逐位不变（门 = rtgi.realtime）。
	const bool rtgiTraceDecorated = decorateRtgiTraceOrThrow(desc, runtime);
	// ReSTIR DI Stage 4b：门开 = 在 light 之前插 full-res `initial → temporal → spatial →
	// final` 四条 pass + 13 张附件 + 4 条历史提交。与 rtgi_trace 无依赖（不读也不写 GI 的任何附件），但同锚 light 之前；
	// 门关 = 不调 = 图里没有这条 pass/附件（结构性逐位不变）。
	const bool rtgiDiDecorated = decorateRtgiDiOrThrow(desc, runtime);
	// `ao.mode = "rtao"`（ray-traced AO 通道）：把**既有的** `ao` pass 换成 rtao 通道（重命名
	// pass/state + 追加一条 gbuffer_normal 的 sampleRead 输入）。与上面那条 rtgi_trace 不同，
	// 它**不新增 pass**、只改一条既有 pass 的身份与输入列表 ⟹ 与 ssr / velocity / taa /
	// ao_apply 的下标搜索零交互（那四个锚的是 tonemap，本条改的是 ao 的 name/state/inputs）。
	// 放在 rtgi_trace 之后纯属"按门从上往下读"的位置，不是次序契约。
	// 默认 "ssao" = 不调用 = 图逐位不变（四枚截图锚的前提；选路键 = ao.mode）。
	const bool rtaoDecorated = decorateRtaoOrThrow(desc, runtime.aoMode);
	// DDGI（M1-B，选路键 `rtgi.gi_source`）：三条 compute pass + 五张附件 + 两条帧末提交。
	// 关（出厂默认 `"sh9"`）= 不调装饰器 = 图里根本没有这些 pass（**结构性**逐位不变，
	// 出厂锚 a7f66306a94ffb6e 的前提，不是"有但旁路"）。
	// ⚠ 与上面 `decorateRtgiTraceOrThrow` 同一条分工：本包装**不**判「`rtgi.enabled` 没开」——
	// 那是蕴含关系，判点在装配层（`assembleDdgiPasses` 拿 `ddgiCheckEnabled` 拒启动）。
	// 位置排在 rtgi_trace 之后纯属「按门从上往下读」，不是次序契约：两条链都锚 light 之前、
	// 各自**现搜**下标（不缓存），互不改对方的搜索结果里 `state=="light"` 的命中位置。
	const bool ddgiDecorated = decorateDdgiOrThrow(desc, runtime);
	// 债-178 **接触阴影**（门 = configs/shadow.lua 顶层 `contact_shadow`，出厂 "off"）：加一张
	// R8 可见度附件 + 一条全屏 pass，插在 **light 之前**，并给 light 追加一条 sampleRead 输入。
	// 位置排在 ddgi 之后纯属「按门从上往下读」，不是次序契约：它锚的是 light（与 rtgi_trace /
	// ddgi 同一个锚点，三条各自**现搜** `state=="light"` 的下标），而 ssr / velocity / taa /
	// ao_apply 四个锚的是 tonemap——本装饰插在 light 之前，位置在 tonemap 之前两格以上，
	// 先插后插都不改变那四个的下标搜索结果（它们现搜、不缓存下标）。
	// 关（出厂默认）= 不调用 = 图里没有这条 pass = 出厂锚逐位不变（结构性旁路）。
	const bool contactShadowDecorated = decorateContactShadowOrThrow(desc,
		shadowFormPlan(shadowConfig()).contactShadow);
	// 前向点光硬阴影（门 configs/shadow.lua 顶层 `point_shadows`，出厂 "rt"）：加一张 RGBA8 附件
	// + 一条全屏 pass，插在 **light 之前**，给 light 追加 binding 19 的 sampleRead。位置排在
	// contact shadow 之后纯属「按门从上往下读」，不是次序契约：两者各自现搜 `state=="light"`
	// 下标再插，互不改对方的搜索结果（都不碰成片消费者链的锚点）。
	// 关 = 不调用 = 图里没有这条 pass/附件（结构性旁路）。
	const bool pointShadowDecorated = decoratePointShadowOrThrow(desc,
		shadowFormPlan(shadowConfig()).pointShadows);
	// 批 15.1 前半：SSR 装饰插在 shadow **之后**、velocity / taa / ao_apply **之前**。理由：
	//  ① SSR 读 scene_hdr（light pass 的产物），必须在其后——light 在图本体里，任何装饰都
	//     在它之后跑，shadow 之后自然满足；
	//  ② velocity / taa / ao_apply 三个装饰器都**动态**读「消费者当前的色附件」
	//     （sampledColorName）⟹ SSR 先插，它们自动读到 ssr_applied，链自己接成
	//     scene_hdr → ssr_applied → [taa_out | ao_applied] → tonemap。这是这些装饰器可
	//     复合的既有性质，不要破坏它。TAA 读到含 SSR 的成片 = 正确（时域滤波该滤最终画面）。
	// 批 15.1 后半：这条顺序不变量不再只由本注释承载——decorateSsrPass 跳过条件 1 在
	//   taa / ao_apply 已在图里时返回 false（= SSR 静默消失，smoke --ssr 双向核对可见），
	//   把「挪错顺序」从不可观测（SSR 静默建在时域滤波之后 = 图/布局/像素三层全无异常）
	//   变成可观测失败。挪错顺序的端到端兜底（aa=taa 档 SSR 开/关差分必须不同）→
	//   phase15_plan §3.2 缺口 1/2。
	// 默认关 = 不调用 = 图逐位不变（D10 纪律；门 = runtime.lua ssr.enabled，与 aa 正交）。
	const bool ssrDecorated = decorateSsrOrThrow(desc, ssrEnabled);	// 批 12.6 TAA 装饰**必须最后**（在 picking / highlight / shadow 之后）：它把
	// 「写 swapchain 且采色」的 pass（tonemap）的输入换成时域结果，若 highlight 后插
	// 就会落在 taa 与 tonemap 之间而吃不到滤波。默认关 = 不装饰 = 图逐位不变（D10 纪律）。
	// 批 14.4 速度场装饰**先于** TAA（TAA 保持「必须最后」的既有纪律）。无 NRD 尾时落点
	// = [velocity, taa, tonemap]；有 `rtgi_nrd_pack` 时 velocity 被插在 pack **之前**
	// （NRD 的 IN_MV 必须读本帧速度场，见 `decorateVelocityPass` 的插入点注释），TAA 仍紧贴
	// tonemap。两者都只 sampleRead depth，锚点现搜 ⟹ 提前不会让 TAA 认错消费者。
	const bool velocityDecorated = decorateVelocityOrThrow(desc, velocityEnabled);
	const bool taaDecorated = decorateTaaOrThrow(desc, taaEnabled);
	// 批 14.5 第三批：AO 施加 pass **必须在 taa 之后**装饰——它自己要先看「taa 在不在图里」
	// 决定跳过，而它本身是真正的成片消费者，先插会让前面的装饰认错锚点。
	const bool aoApplyDecorated = decorateAoApplyOrThrow(desc, fsrEnabled);
	auto compiledGraph = compileRenderGraph(desc);
	if (!compiledGraph)
		throw std::runtime_error(fmt::format("render graph compile failed: {}",
			compiledGraph.error().describe()));
	// deferredMode = **图事实**（刀②）：编译图里有没有人在跑 deferred 光照。装配层据此
	// 决定 G-buffer 槽 / light 条目 / HDR 链——消费图真值而非配置意图（旧 variant 双源
	// 及其对账 lint 已随 `docs/archive/图变体收敛_plan.md` §4 拆除）。
	const bool deferredMode = graphHasDeferredLight(compiledGraph->passes);
	return CompiledGraphResult{std::move(*compiledGraph), std::move(desc),
		deferredMode, taaDecorated, velocityDecorated, aoApplyDecorated, ssrDecorated,
		rtgiTraceDecorated, rtgiDiDecorated, rtaoDecorated, ddgiDecorated, contactShadowDecorated,
		pointShadowDecorated, std::move(result.highlightPlan)};
}
}  // namespace RGL
