export module render_graph_assembly;

import kdxstd;
import render_graph;            // RgGraphDesc / CompiledRenderGraph / RgHighlightPlan
import render_graph_features;   // RgFeatureCatalog / RgResolutionReport / RgProvenance / RgRefusal
import render_graph_feature_compiler;  // RgFeatureCompileResult（applied / highlightPlan）
import render_graph_runtime_plan;      // RgRuntimeResourcePlan / selectVariantStates（S4.5）
import offgraph_contract;       // RgOffGraphWorkDecl
import offgraph_sync;           // RgSyncEdgeId（图外写账本行的证明边）
import runtime_config;          // RuntimeConfig
import shadow_config;           // ShadowConfig

// S5a 第一刀：把启动期「base + 意图 → 可装配图」这一整段从 main:graph 搬进 kdxscene。
//
// ## 缝 = 生命周期阶段 + 输入输出类型（不是找空位）
// 本模块只吃**值**（图描述、目录、配置快照、能力快照、意图），只吐**图与随图的报告**；
// 不碰 registry / 设备 / 窗口 / 配置加载。main:graph 的 compileGraphOrThrow 从此只负责
// 「load render_graph.lua → 造 context → builtinIntent → 薄包装映射 / 启动失败抛错」，
// 而后面的 S5 service trial 可以直接调 assembleGraph 拿结构化拒绝（RgRefusal）。
//
// 族内仍按既有次序做事：base plan 求值（含无条件 shadow 拓扑）→ reserved 附件 → 意图解析 →
// compileFeatures（含 picking / highlight）→ 变体 state → compileRenderGraph。highlight 的
// 次序 = 目录 `before` 五枚 + `after` picking，由 `checkAdoptionOrder`/拓扑序承担，不再由
// 装配层手写。base/stylized/feature plan 每次安全点按当前 `RgGraphState` 重新求值（不缓存
// 启动图）；失败保留调用方旧 committed 图（装配层只返回结构化拒绝）。
//
// 🔴 本模块不 import main，也不再读全局 diagnostics()/shadowConfig()：门位由 context
// 的布尔/配置快照带进来，启动包装层是唯一读全局的人。

namespace Knodax {

/**
 * 一次图组装的全部输入（纯值快照）。
 * @param basePlanProvider 可重求值的 base plan 来源（`plan base` / `plan stylized`；
 *        `${RgGraphState::preset}` 选路）。每次 `assembleGraph` 从空图求值，不缓存启动 desc；
 *        空/加载失败/求值拒绝 = 结构化拒绝（不回落 C++ 基图）。shared_ptr 随 context/seed 保活
 * @param catalog 特性目录（builtinFeatureCatalog()；base 名字由本次求值结果补填）
 * @param capability 设备/装配能力快照（resolver / compileFeatures 的入参；不在这里读设备）
 * @param runtime 配置真相源（builtinIntent 的上游；S5 trial 用同一份快照）
 * @param shadow 阴影配置快照（builtinIntent 的 contact/point/izb/mode 来源）
 * @param diagnosticsPicking 进程级诊断注入（不落盘；S4.5 residency 的 pickingService 位）
 */
export struct RgGraphAssemblyContext {
	std::shared_ptr<const RgBasePlanProvider> basePlanProvider;
	RgFeatureCatalog catalog;
	RgCapability capability;
	RuntimeConfig runtime;
	ShadowConfig shadow;
	bool diagnosticsPicking = false;
	/// A3d-1：材质标定 debug 视图门（diagnostics.lua `material_debug != "off"`；不落盘）。
	bool diagnosticsMaterialDebug = false;
	/// 可选外部 plan provider（W2b：Lua plan）。空 = 只用静态 C++ 表；装配层/编辑器服务
	/// 复制 context 时 shared_ptr 一起保活（provider 生命周期盖住所有 assembleGraph 调用）。
	std::shared_ptr<const RgPlanProvider> planProvider;
};

/**
 * 组装产物：编译图 + 随图事实 + 报告。字段与 main 的 `CompiledGraphResult` 一一对应，
 * 启动包装层只做逐字段搬运，不重新推导任何布尔。
 */
export struct RgGraphAssemblyResult {
	CompiledRenderGraph graph;
	RgGraphDesc desc;                              ///< 装饰后的图声明（move 进 DynamicRenderGraph）
	/// 本次装配实际使用的目录（basePasses/baseAttachments 由本次求值的 base desc 补填）；
	/// 服务把它作为 committed 目录快照，RPC `/graph/catalog` 不再读 C++ oracle 名单。
	RgFeatureCatalog catalog;
	RgResolutionReport resolution;                 ///< 解析报告（日志 / S5 只读面）
	RgFeatureReport report;                        ///< 特性状态报告
	RgProvenance provenance;                       ///< pass / 附件归属（reserved 已补主）
	/** 本次装配**真正建好**的常驻资源（唯一规则 residencyFor 的产物）。
	 *  只含装配层看得见的事实；tlas / fsr / rtao / rtgi 节点体由应用侧在烘焙后补齐
	 *  （见 render_graph_runtime_plan::completeResidencyFromAppFacts）。 */
	RgResidency residency;
	std::vector<std::string> applied;              ///< 实际应用序
	RgHighlightPlan highlightPlan;                 ///< 从 compileFeatures 实际应用的 highlight plan 派生（未生效 = applicable false）
	std::vector<RgOffGraphWorkDecl> offGraphWork;  ///< 目录声明的图外工作（不按 active 过滤）

	bool deferredMode = false;
	bool taaDecorated = false;
	bool velocityDecorated = false;
	bool aoApplyDecorated = false;
	bool ssrDecorated = false;
	bool rtgiTraceDecorated = false;
	bool rtgiDiDecorated = false;
	/// `di` 槽的 `di.raster` 实现是否生效（语义槽解析结果；阶段 0 还没有执行计划，
	/// 该事实供 `di` 槽互斥与后续阶段接线对账）。
	bool diRasterDecorated = false;
	/// 共享 Hi-Z 深度金字塔是否落图（图里有 `hi_z` compute pass）。装配层据此把共享
	/// `hi_z` 全 mip sampled 槽在 C1 前 ensure 并烘进 light 条目 binding 85
	/// （Top-2 点光屏幕空间近场接触阴影，阶段 3 批 3B）；false = light 绑 1×1 fallback。
	bool hiZDecorated = false;
	bool rtaoDecorated = false;
	/// GTAO（`ao.gtao`）是否落图：图里有 state == `gtao_trace`（compute）或 `gtao_upsample`
	/// （全屏）的 pass。装配层据此注册 `GtaoTraceBody` 与 `gtao_upsample` 条目。
	bool gtaoDecorated = false;
	/// SSGI（`gi.ssgi`）是否落图：实现 `gi.ssgi` 实际生效（图里有 `ssgi_trace` /
	/// `ssgi_apply`）。装配层据此领 `ssgi_raw` 双槽、建 `ssgi_apply` 条目、注册
	/// `SsgiTraceBody` 并把 `RtgiGridTuning::ssgiConsume` 置真（与 RTGI 互斥）。
	bool ssgiDecorated = false;
	bool contactShadowDecorated = false;
	bool pointShadowDecorated = false;
	/// 水面 v0 compute pass 是否落图（门 `water.enabled` 且 plan 未拒绝）。装配层据此
	/// 领 water_out RT + 建 `tonemap_water` 变体条目 + 构造 WaterPass 节点体。
	bool waterDecorated = false;
	/// HDR bloom 后处理链是否落图（门 `bloom.enabled` 且 planBloom 未拒绝）。装配层据此
	/// 领四张 bloom RT + 建 `tonemap_bloom` 变体条目 + 注册四条 BloomPass 节点体。
	bool bloomDecorated = false;
	/// 标准透射是否落图（P2b：场景有 transmission>0 的 primitive 且 planMaterialTransmission
	/// 未拒绝）。装配层据此领 transmission_color RT + 构造 TransmissionCopyPass 节点体；
	/// false = 图里没有 transmission_copy、透明段条目绑白纹理槽、默认场景逐位不变。
	bool transmissionDecorated = false;
	/// A3d-1 材质标定 debug 视图是否落图（diagnostics.lua `material_debug != "off"` 且
	/// planMaterialDebug 未拒绝）。装配层据此领 material_debug RT + 构造 MaterialDebugPass。
	bool materialDebugDecorated = false;
	/// 阶段 3B-2a：dev-only 训练图特性是否落图（applied 含 `upscale.train`）。装配层据此在
	/// 注册表校验后构造训练 loss 段节点体；false = 交付图无训练节点/资源。
	bool trainingDecorated = false;
};

/**
 * 一条**图外写申报**的账本行（P3a2c2）：`(resource, usage)` → 证明「写真的发生」的模块边。
 *
 * 两个半边各回答一件事：
 *  - `proveEdge`：该写命令录过之后，模块**必发**的那条 `OffGraphSync` 边（发射账里有实发次数）。
 *    没有这条边 = 「申报了写」只是声明，帧末无从对账。
 *  - `requiresGraphMemoryBarrier`：写→首个图内读者那条内存屏障是否**已归图**（图计划里发）。
 *    true 的（AS build→ray query）沿用 `asWriteCovered` 的双半边判据；false 的只要求
 *    `proveEdge` 实发 > 0（copy→compute 那条仍归模块）。
 */
export struct RgOffGraphWriteCoverage {
	std::string_view resource;             ///< 资源名（图附件名 / 注册名）
	RgUsage usage;                         ///< 写语义（asBuildWrite / asCopyWrite）
	RgSyncEdgeId proveEdge;                ///< 证明写发生的模块边
	bool requiresGraphMemoryBarrier = false;  ///< 是否另需图产内存屏障计数 > 0
};

/**
 * 图外写账本表（唯一真相源，数据面在 `:impl`）。
 *
 * 🔴 它的两个消费点方向相反，缺一不可：
 *  - 启动期 `buildBarrierLedger`：每条图外写申报都必须命中一行（否则拒启动）；
 *  - 帧末 `checkOffGraphWriteEmission`（Renderer）：每行要的证明边必须真的发过。
 * 加一条图外写而不加行 = 启动期拒；加行而不发边 = 帧末拒。只加声明两处都静默的形态不存在。
 * @return 全部账本行
 */
export std::span<const RgOffGraphWriteCoverage> offGraphWriteCoverages();

/**
 * 按 `(resource, usage)` 精确查账本行（`buildBarrierLedger` 与帧末检查共用这一条匹配口径）。
 * @param resource 资源名
 * @param usage    写语义
 * @return 命中行；没有 = nullptr
 */
export const RgOffGraphWriteCoverage* findOffGraphWriteCoverage(std::string_view resource,
	RgUsage usage);

/** 一条账本条目的覆盖来源。 */
export enum class RgLedgerCoverage : uint8_t {
	none,      ///< 没有申报覆盖（resident 只读 buffer 等合法形态，或缺口）
	graphPlan, ///< 图计划覆盖（image 布局转换 / 图产的 buffer 屏障）
	edge,      ///< 附件↔边 表或图外写账本的模块边（`coverageEdge` 是边名）
};

/**
 * 账本里**逐资源**的一行（P3a2c2）：数出来的是「图看见了什么、覆盖从哪来」。
 *
 * 读/写者数 = pass 声明面上的引用次数（input / output 各算一侧），不是发射次数；
 * `imageTransitions` = 编译产物里针对该 slot 的 `RgPassPlan::barriers` 条数（按 slot 反查名字，
 * buffer/AS 结构性为 0）。
 */
export struct RgBarrierLedgerEntry {
	std::string resource;                    ///< 附件名
	RgAttachmentKind kind = RgAttachmentKind::swapchain;  ///< 附件种类
	bool resident = false;                   ///< 图外生产、图内只读（P3a2c1 语义）
	bool reserved = false;                   ///< S4.5 预规划占位（image 零使用拒绝的豁免）
	uint32_t graphReaders = 0;               ///< 作为 input 被引用的次数
	uint32_t graphWriters = 0;               ///< 作为 output 被引用的次数
	uint32_t imageTransitions = 0;            ///< 图针对本 slot 计划的布局转换条数
	RgLedgerCoverage coverage = RgLedgerCoverage::none;  ///< 覆盖来源
	std::string coverageEdge;                ///< coverage == edge 时的边名
};

/** 账本的汇总读数（由 `RgBarrierLedger::entries` 与图外写申报派生，不另记一份）。 */
export struct RgBarrierLedgerSummary {
	uint32_t imageAttachments = 0;    ///< kind=offscreen/depth/depthOffscreen/swapchain 的附件数
	uint32_t imageTransitions = 0;     ///< 所有 pass 的 barriers 条数（布局转换期望）
	uint32_t bufferAttachments = 0;    ///< kind=buffer 的附件数
	uint32_t bufferEdgeCovered = 0;    ///< 其中由附件↔边 表覆盖的数（双声明判据见对账函数）
	uint32_t asAttachments = 0;        ///< kind=accelerationStructure 的附件数
	uint32_t asReaders = 0;            ///< asRead 输入边总数
	uint32_t offGraphWrites = 0;       ///< 图外工作项申报的写资源总数
	uint32_t offGraphWriteCovered = 0; ///< 其中有账本行的数
};

/** 逐资源条目 + 汇总（启动期日志与测试的观测面）。 */
export struct RgBarrierLedger {
	std::vector<RgBarrierLedgerEntry> entries;  ///< 声明序（= desc.attachments 序）
	RgBarrierLedgerSummary summary;            ///< 从条目与图外写申报派生
};

/**
 * 启动期**期望账本**：把 image / buffer / AS / 图外写四类的覆盖面数出来，并拒绝缺覆盖的形态
 * （P3a2c2；声明与分工见 `RgBarrierLedger` 各字段）。
 *
 * 拒绝面（其余交给既有检查，不重复拒绝）：
 *  - 非 reserved 的 image 附件没有任何 pass 引用（input/output）→ 拒（点名附件）；
 *  - buffer 附件的图内双声明缺附件↔边 行 → 拒（判据本体复用 `reconcileAttachmentSyncEdges`，
 *    这里不重写一套）；
 *  - 图外写申报没有账本行 → 拒（点名工作项 + 资源 + usage）。
 * AS 零读者**只统计不拒绝**：那条拒绝归 `planAccelerationStructureWrites`（装配路径上先跑），
 * 两处各判一遍会让同一个错误出两条消息、且两条迟早漂。
 *
 * @param compiled 编译产物（barriers 的计数面）
 * @param desc 终图声明（附件 kind / pass 引用 / 双声明判据）
 * @param offGraphWork 目录申报的图外工作（不按 active 过滤）
 * @return 账本；缺覆盖 = 结构化拒绝
 */
export std::expected<RgBarrierLedger, RgRefusal> buildBarrierLedger(
	const CompiledRenderGraph& compiled, const RgGraphDesc& desc,
	std::span<const RgOffGraphWorkDecl> offGraphWork);

/**
 * S5a 第三刀：建 `RgGraphEditorService` 用的**启动期基线种子**——把启动那一次组装的事实
 * 原样带进服务，服务构造因此不必再跑一遍 `assembleGraph`（启动日志与耗时不翻倍，也不会
 * 两份图分叉）。
 *
 * 两条纪律：
 * ① 它是**同一次**组装的事实，不是第二份真相：`context` / `state` / `desc` / `resolution` /
 *    `report` / `provenance` 必须全部出自同一次 `compileGraphOrThrow → assembleGraph`，
 *    不许东取一次解析、西取一次编译拼起来。
 * ② 它**只给服务当基线**，别拿它当图来源：`desc` 是终图形态（含 reserved 附件）的副本，
 *    真正的图仍由 `CompiledGraphResult::graph` / `DynamicRenderGraph` 持有；拿种子当图用会
 *    绕过执行器校验与脏驱动派生。
 */
export struct RgGraphServiceSeed {
	RgGraphAssemblyContext context;  ///< 试算输入（S5b-3 起 override 不在 context，见末位 overrides）
	RgGraphState state;              ///< 启动意图（builtinIntent 产物）
	RgGraphDesc desc;                ///< 基线图（终图形态，含 reserved）
	RgResolutionReport resolution;   ///< 同一次组装的解析报告
	RgFeatureReport report;          ///< 同一次组装的特性报告
	RgProvenance provenance;         ///< 同一次组装的归属
	RgResidency residency;           ///< 同一次组装的常驻资源（应用侧事后补齐后的最终值）
	/** 同一次会话的 committed override（S5b-3，末位 = 追加字段，旧七枚聚合初始化不破）：
	 *  服务据此回填 committedOverrides，「读面回的 override」与「组装时吃的 override」同源。
	 *  启动期为空。 */
	std::vector<RgResolutionOverride> overrides;
};

/**
 * DI 灯 buffer 的 copy→shader read 外部 buffer 屏障派生（P3b-BUF 第一刀；实现住
 * `:buffers` 分区）。门关 `di.restir` 或附件不在图里 = 零条；有附件无 storageRead 读者 =
 * 结构化拒绝（屏障无锚点）。
 * @param desc           终图声明（featureCompile 之后、compileRenderGraph 之前）
 * @param activeFeatures 本次解析的生效特性 id
 * @return 外部 buffer 屏障；失败 = 结构化拒绝
 */
export std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal> planDiLightBufferBarrier(
	const RgGraphDesc& desc, std::span<const std::string> activeFeatures);

/**
 * 阶段 3B-1：自家上采样可训练参数缓冲的 hostWrite→computeRead 外部 buffer 屏障派生（实现
 * 住 `:buffers` 分区）。门关 `aa.fsr` 或附件不在图里 = 零条；有附件无 storageRead 读者 =
 * 结构化拒绝（屏障无锚点）。
 * @param desc           终图声明（featureCompile 之后、compileRenderGraph 之前）
 * @param activeFeatures 本次解析的生效特性 id
 * @return 外部 buffer 屏障；失败 = 结构化拒绝
 */
export std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal>
planUpscaleParamBufferBarrier(const RgGraphDesc& desc,
	std::span<const std::string> activeFeatures);

/**
 * 阶段 3B-2a：训练 GT 宿主上传缓冲（`training_gt_buffer`）的 **hostWrite→computeRead** 外部
 * buffer 屏障派生（实现住 `:buffers`）。门关（`upscale.train` 未生效）或附件不在图里 = 零条；
 * 有附件无 `storageRead` 读者 = 结构化拒绝（屏障无锚点）。锚点 = 首个 storageRead 读者
 * （`training_gt_upload`）。
 * @param desc           终图声明（featureCompile 之后、compileRenderGraph 之前）
 * @param activeFeatures 本次解析的生效特性 id
 * @return 外部 buffer 屏障；失败 = 结构化拒绝
 */
export std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal>
planTrainingGtBufferBarrier(const RgGraphDesc& desc,
	std::span<const std::string> activeFeatures);

/**
 * 阶段 4 切片 3a：训练时间维 warp 转置的定点累加缓冲（`training_prev_out_dgrad_accum`）
 * 三段外部 buffer 屏障派生（实现住 `:buffers`）。惰性 buffer 不产生图布局链/barrier，三跳
 * 由本函数锚定到对应的三个 pass：clear 前（上一帧 finalize 读 → 本帧 clear 写，跨帧 WAR）、
 * adjoint 前（clear 写 → adjoint 原子读写）、finalize 前（adjoint 原子写 → finalize 读）。
 * 门关（`upscale.train` 未生效）或附件不在图里（l2 形态）= 零条；附件在而三 pass/边不齐 =
 * 结构化拒绝（屏障无锚点）。l2 形态零变化。
 * @param desc           终图声明（featureCompile 之后、compileRenderGraph 之前）
 * @param activeFeatures 本次解析的生效特性 id
 * @return 外部 buffer 屏障；失败 = 结构化拒绝
 */
export std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal>
planTrainingPrevOutAccumBarriers(const RgGraphDesc& desc,
	std::span<const std::string> activeFeatures);

/**
 * 本次选路的 base 图求值（实现住 `:base` 分区，见该文件头）：从**空图**调 base plan 来源
 * （`provider.resolve(RgGraphState::preset)`）并套 `applyFeaturePlan`，每次调用重新求值
 * （不缓存求值结果）；shadow 参数（级联数 / map size / 列数 / 块边长 / 格式 / 名字）从
 * C++ 单一来源注入 `RgPlanInput::params`。provider 返回空 / 加载失败 / 求值拒绝 =
 * 结构化拒绝（不回落 C++ 图）。
 * @param provider base plan 来源（空 = 结构化拒绝，不回落 C++ 图）
 * @param selection 选路 key（`builtin_deferred` / `stylized/<name>`）
 * @param backprop 图级反向开关（`RgGraphState::backprop`）
 * @param catalog 可选：非空时从本次求值的 base desc 补填 basePasses/baseAttachments/basePreset
 * @return base 图声明或结构化拒绝
 */
export [[nodiscard]] std::expected<RgGraphDesc, RgRefusal> evaluateBasePlanGraph(
	const RgBasePlanProvider* provider, std::string_view selection, bool backprop,
	RgFeatureCatalog* catalog = nullptr);

/**
 * 纯图组装（启动与 S5 trial 共用）。`state` 是已由 builtinIntent 算出的意图；
 * `includeMeshletCull=false` 时本函数自己关掉早图里的 meshlet_cull（等价
 * suppressMeshletCullForEarlyGraph），终图传 true。
 *
 * 失败语义：
 *  - 特性层拒绝（adoptFeature / compileFeatures）原样带 RgRefusal；
 *  - 编译失败也折成 RgRefusal：`feature` 为目的标签，`anchor` 为 "compile"，
 *    `message` 已是完整启动文案；启动包装层遇到它直接
 *    `throw std::runtime_error(message)`，其余按 `featureRefused` 格式抛。
 *
 * @param context 纯值输入快照
 * @param state 艺术意图（调用方 builtinIntent 的产物）
 * @param includeMeshletCull 终图标志
 * @param overrides **本次操作**的会话 override（不落盘；启动期给 {}）。它进 `resolve` 与
 *   `compileFeatures`，所以「解析报告 / 图 / stateHash」看到的是同一份选择。S5b-3 起它不再
 *   是 context 的成员：override 随操作走，trial/commit 各带各的，committed 那份由服务单独持有。
 * @return 组装产物或结构化拒绝
 */
export [[nodiscard]] std::expected<RgGraphAssemblyResult, RgRefusal> assembleGraph(
	const RgGraphAssemblyContext& context, const RgGraphState& state, bool includeMeshletCull,
	std::span<const RgResolutionOverride> overrides = {});

}  // namespace Knodax
