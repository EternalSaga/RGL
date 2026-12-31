module;
// main 接口分片（main:contract_graph_types）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_graph_types;
import kdxstd;
import render_graph;
import render_graph_assembly;
import offgraph_contract;

namespace Knodax {


/** 渲染意图图编译产物（图 + deferred 路线标志 + 路线意图枚举，按 variant 求值）。
 *  variant 随产物带出供 gate_lint 交叉校验（意图 vs 图事实，git:docs/archive/gate_lint_plan.md §3-A）。 */
export struct CompiledGraphResult {
	CompiledRenderGraph graph;
	// B2-4③′（D5 第一刀）：图描述本体随产物带出 → move 进 Renderer::DynamicRenderGraph。
	// 图自此是脏驱动派生件；`graph` 只是**首编译**产物（main 已校验，Renderer 不重复编译）。
	RgGraphDesc desc;
	/// deferred 装配路径开关（G-buffer 槽 / light 条目 / HDR 链）。2026-10-18 刀② 起
	/// 取值 = **图事实** `graphHasDeferredLight(compiled.passes)`（原 = 配置层 variant，
	/// 那枚"没有消费者的真相源"已删）——自定义图手写了 light pass，装配就给它建条目，
	/// 装配与图对账不再靠配置意图。
	bool deferredMode = false;
	/// 批 12.6：TAA 装饰是否落图（门开且图形态支持）。装配层据此决定 TAA RT/条目
	/// 是否领建——装饰失败时条目建了也无人执行，不如整套不建。
	bool taaDecorated = false;
	/// 批 14.4：逐像素速度场装饰是否落图（门开且图形态支持）。装配层据此决定 velocity
	/// RT / velocity 条目是否领建。与 taaDecorated 同构，但**互相独立**：速度场是 FSR
	/// 的前置，不是 TAA 的一部分（判据全文 → docs/phase14_plan.md §1.10）。
	bool velocityDecorated = false;
	/// 批 14.5 第三批：AO 施加专用 pass 是否落图（FSR 门开**且** taa 不在图里**且**有 ao
	/// 附件）。装配层据此决定 ao_applied RT / ao_apply 条目是否领建，并把「AO 已在 tonemap
	/// 之前施加」这个标志置真（tonemap 据此跳过自己的乘法）。与 taaDecorated **互斥**：
	/// 两条路各有一个施加点，绝不双施。判据全文 → `shaders/ao_apply.frag.slang` 头注释。
	bool aoApplyDecorated = false;
	/// 批 15.1 前半：SSR pass 是否落图（门开**且**图里有 G-buffer position 附件 = deferred
	/// 形态）。批 15.3B 起 = trace + apply **两个 pass 一起**落图。装配层据此决定
	/// ssr_trace / ssr_applied RT 与两条目是否领建，并把色输入优先级链的
	/// 「ssr_applied 档」接上（taa / ao_apply / tonemap 的色输入槽跟着换）。与 taaDecorated
	/// 是**串联**关系（SSR 先合成、TAA 后滤波），不互斥。判据全文 → `shaders/ssr_trace.frag.slang`。
	bool ssrDecorated = false;
	/// 水面 v0 compute pass 是否落图（门 `water.enabled` 且 `planWater` 未拒绝）。装配层据此
	/// 决定 water_out RT / `tonemap_water` 变体条目 / WaterPass 节点体是否领建；水面是后处理
	/// 链尾（TAA/FSR/SSR/ao_apply 之后、tonemap 之前），读 tonemap 的当前色输入。
	bool waterDecorated = false;
	/// HDR bloom 后处理链是否落图（门 `bloom.enabled` 且 `planBloom` 未拒绝）。装配层据此
	/// 领四张 bloom RT、建 `tonemap_bloom` 变体条目、注册四条 BloomPass 节点体；bloom 是
	/// water 之后、tonemap 之前的最后一段（读 tonemap 当前色输入并 redirect 到 bloom_out）。
	bool bloomDecorated = false;
	/// VFX 粒子图是否落图（门 `vfx.enabled` 且 `vfx_plan.lua` 未拒绝）。装配层据此把
	/// `vfx_out` 的采样槽烘进 `tonemap_vfx` 变体条目（图侧 redirect 只管布局，真正换读图
	/// 的还有描述符这一条通道）。与 `assembleVfx` 的判据同一图事实表达式。
	bool vfxDecorated = false;
	/// 标准透射（P2b）是否落图：场景有 transmission>0 的 primitive（builtinIntent 自动激活）
	/// 且 `planMaterialTransmission` 未拒绝。装配层据此决定 transmission_color RT 的
	/// sampled 槽是否在 C1 前领、TransmissionCopyPass 节点体是否构造并登记进 ComputeRegistry；
	/// false = 图里没有 transmission_copy / 透明段条目绑白纹理槽 / 默认场景逐位不变。
	bool transmissionDecorated = false;
	/// A3d-1：材质标定 debug 视图是否落图（`diagnostics.material_debug != "off"` 且
	/// planMaterialDebug 未拒绝）。装配层据此领 material_debug RT + 构造 MaterialDebugPass。
	bool materialDebugDecorated = false;
	/// 阶段 3B-2a：dev-only 训练图特性（`upscale.train`）是否落图。装配层据此登记 loss 段
	/// 节点体/GT 缓冲；false = 交付图无训练节点/资源。
	bool trainingDecorated = false;
	/// 动态 GI 生产段是否落图（门 `rtgi.realtime` 开 **且**图里有 deferred 光照 pass +
	/// 完整 G-buffer 契约）。装配层据此决定 ReSTIR 生产段与共享去噪尾的节点体是否构造并
	/// 登记进 `ComputeRegistry`。
	///
	/// 🔴 **为什么必须带出这一个布尔**（而不是让装配层自己读 `runtime.rtgiRealtime`）：
	/// 图里有 compute pass 而注册表里没有条目 = `Renderer` 构造期 throw（那条核对是
	/// compute pass 档第一刀立的）。两个判据若一个吃配置、一个吃实际图形态，"装饰器返回了
	/// false"这一格就会分家——而今天它返回 false 会先拒启动，所以两者**暂时**等价。
	/// 带出实际图形态 = 把"暂时等价"变成"结构上不可能不等价"（同 `taaDecorated` /
	/// `fsrUsable` 那条"取实际图形态而非配置推导值"的既有纪律）。
	bool rtgiTraceDecorated = false;
	/// ReSTIR DI Stage 4b：四条 DI compute pass 是否落图（`di` 槽选 `di.restir` **且**图里
	/// 有 deferred light + 完整 G-buffer 契约）。装配层据此决定 `RtgiDiInitial` 节点体是否注册；
	/// 该 pass 写 `rtgi_di_out`，消费者 = deferred `light` pass（binding 57）。
	bool rtgiDiDecorated = false;
	/// `di` 槽的 `di.raster` 实现是否生效（与 `rtgiDiDecorated` 互斥：单生产者语义槽）。
	/// 阶段 0 只带出槽解析事实，尚无 raster 执行链。
	bool diRasterDecorated = false;
	/// 共享 Hi-Z 深度金字塔是否落图（图里有 `hi_z` compute pass）。装配层据此在 C1 前
	/// ensure 共享 `hi_z` 全 mip sampled 槽并烘进 light 条目 binding 85（阶段 3 批 3B
	/// Top-2 点光屏幕空间近场接触阴影）；false = binding 85 绑 1×1 fallback。
	bool hiZDecorated = false;
	/// AO 单生产者槽的 RTAO 实现是否落图（图里有 state == `"rtao"` 的 pass）。
	/// 落图 = `ao.rtao` plan 已把那条 `ao` pass 的 name/state 改成 `"rtao"`。装配层据此决定建
	/// AO 条目：true = `addRtaoEntry`（条目 "rtao"，rtao.frag.spv，多绑 gbuffer_normal + TLAS），
	/// false = 图上没有 RTAO pass（自定义图或无 AO pass；**GTAO 落图时必须为 false**）。
	///
	/// 🔴 与 `rtgiTraceDecorated` 同一条「带出**实际图形态**而非配置意图」的纪律：判据 = 实际图
	/// 里有 state == `"rtao"` 的 pass（不是 `applied` 含 `ao.rtao` 的代理），GTAO 换成
	/// `gtao_upsample` 时本字段必须保持 false（否则会误触 RTAO 专属的 TLAS 蕴含判点与条目）。
	bool rtaoDecorated = false;
	/// GTAO 实现是否落图（图里有 state == `"gtao_trace"` 或 `"gtao_upsample"` 的 pass）。
	/// 装配层据此注册 `GtaoTraceBody`（`kGtaoTraceState`）与 `addGtaoUpsampleEntry`，并领
	/// `gtao_raw` 的 sampled/storage 双槽。与 `rtaoDecorated` **互斥**（AO 单生产者槽）。
	bool gtaoDecorated = false;
	/// SSGI（`gi.ssgi`）实现是否落图（`applied` 含 `"gi.ssgi"`；图里因此有 `ssgi_trace` /
	/// `ssgi_apply` 与 `ssgi_raw`）。装配层据此领 `ssgi_raw` 双槽、建 `ssgi_apply` 条目、
	/// 注册 `SsgiTraceBody`，并置 `RtgiGridTuning::ssgiConsume`（与 `rtgiTraceDecorated`
	/// **互斥** —— GI 单生产者槽）。
	bool ssgiDecorated = false;
	/// 债-178 **接触阴影**（门 configs/shadow.lua 顶层 `contact_shadow`，三档 off/ss/rt）是否落图
	/// （档 != off **且**图里有 deferred 光照 pass **且** G-buffer 契约表齐）。落图 = 图里多了一条
	/// `contact_shadow` 全屏 pass + 一张 R8 附件，且 light 多了一条 sampleRead 输入。装配层据此决定：
	///  · 建 `contact_shadow` 条目（`addContactShadowEntry`，SPV 由**档位**选，见下面那条）；
	///  · `ensureContactShadowSlot` 领那张图的采样槽（light 条目 binding 17）；
	/// 关（出厂默认 `"off"`）= false = 两件事一件都不做，而 light 条目 binding 17 指向 1×1 白纹理。
	/// 🔴 本字段只回答「**有没有**」，「**哪一份 SPV**」由档位回答（`"ss"` 采深度、`"rt"` 追 TLAS，
	/// 两者的绑定面不同）。两个源必须合取使用（`assembleBackEnd` 里做）：只看档位而忽略本字段 =
	/// 建了一条没有 pass 执行的条目；只看本字段而不知道档位 = 选错 frag。
	/// 🔴 与 `rtaoDecorated` 同一条「带出**实际图形态**而非配置意图」的纪律：门开而装饰没落图时
	/// 装配若照样建条目 = 建了一条没有 pass 执行的条目，而图上那条 light 又没声明输入 =
	/// 采一张从未转布局的图（VVL 布局不符）。今天 plan 的结构化拒绝（`missingAnchor` /
	/// `missingRole`）会先拒启动，所以两者**暂时**等价；带出图形态 = 把"暂时等价"变成
	/// "结构上不可能不等价"。
	bool contactShadowDecorated = false;
	/// 前向点光硬阴影（门 configs/shadow.lua 顶层 `point_shadows`，两档 off/rt）是否落图
	/// （档 = "rt" 且图里有 deferred light pass 且 G-buffer 契约表齐）。落图 = 图里多了一条
	/// `point_shadow` 全屏 pass + 一张 RGBA8 附件（旧图形态兼容），可见度经按灯数伸缩的
	/// storage buffer（binding 63）由 `shadeLights` 点光分支读取；`planPointShadowRt` 保留
	/// legacy sampleRead 图边以维持既有图形态/测试契约。装配层据此建 `point_shadow` 条目并
	/// 分配可见度 buffer；关 = false = 这一段不建，scene header `pointShadowWords = 0` 精确旁路。
	/// 带出**实际图形态**的纪律同 contactShadowDecorated。
	bool pointShadowDecorated = false;
	/**
	 * B2-5：highlight 装饰**实际落图的那张申报单**（`applicable = false` = 门没开或图形态
	 * 不支持，与图里没有 highlight 一一对应）。
	 *
	 * 为什么必须随产物带出（而不是让装配层事后"重新算一遍"）：撤回这个 pass 时要还原的
	 * 跨 pass 补丁**原值**只存在于「装饰落图之前」的那一刻，事后重算问不到（图已经是
	 * 装饰后的样子）。装配层拿它调 `DynamicRenderGraph::adoptPass` 把它登记成可撤 ——
	 * 于是「启动期装饰」与「运行期插拔」吃的是同一张单子，A→B→A′ 往返判据不是自证。
	 */
	RgHighlightPlan highlightPlan;
	/**
	 * S4a：特性目录声明的图外工作项；S4b-1 起是四项（含 rtgi_tlas_refit）。
	 * 申报集稳定、不按 active 过滤；Renderer 构造时与自己的 meshlet_cull 合并，
	 * 相位/覆盖/门位机制完全沿用既有实现。
	 */
	std::vector<RgOffGraphWorkDecl> offGraphWork;
	/**
	 * S5a 第三刀：**启动那一次** `assembleGraph` 的七枚事实（种子），供建图编辑服务当基线。
	 * 它在 `compileGraphOrThrow` 里 move `desc` 之前拷出；`finalizeMeshletCullGraph` 替换
	 * `graphResult` 时随整个产物换成终图那份。调用点必须在 `assembleBackEnd` 整体 move
	 * `graphResult` **之前**把它取成局部量。
	 */
	RgGraphServiceSeed serviceSeed;
};

}  // namespace Knodax
