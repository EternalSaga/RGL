export module render_graph_assembly;

import rlstd;
import render_graph;            // RgGraphDesc / CompiledRenderGraph / RgHighlightPlan / RgExternalConsumer
import render_graph_features;   // RgFeatureCatalog / RgResolutionReport / RgProvenance / RgRefusal
import render_graph_feature_compiler;  // RgFeatureCompileResult（applied / externalConsumers）
import render_graph_runtime_plan;      // RgRuntimeResourcePlan / selectVariantStates（S4.5）
import offgraph_contract;       // RgOffGraphWorkDecl
import runtime_config;          // RuntimeConfig
import shadow_config;           // ShadowConfig

// S5a 第一刀：把启动期「base + 意图 → 可装配图」这一整段从 main:graph 搬进 rlscene。
//
// ## 缝 = 生命周期阶段 + 输入输出类型（不是找空位）
// 本模块只吃**值**（图描述、目录、配置快照、能力快照、意图），只吐**图与随图的报告**；
// 不碰 registry / 设备 / 窗口 / 配置加载。main:graph 的 compileGraphOrThrow 从此只负责
// 「load render_graph.lua → 造 context → builtinIntent → 薄包装映射 / 启动失败抛错」，
// 而后面的 S5 service trial 可以直接调 assembleGraph 拿结构化拒绝（RgRefusal）。
//
// 族内仍按既有次序做事：reserved 附件 → 意图解析 → shadow 基础图 → compileFeatures
//（含 picking / highlight）→ 变体 state → compileRenderGraph。highlight 的次序 = 目录
// `before` 五枚 + `after` picking，由 `checkAdoptionOrder`/拓扑序承担，不再由装配层手写。
//
// 🔴 本模块不 import main，也不再读全局 diagnostics()/shadowConfig()：门位由 context
// 的布尔/配置快照带进来，启动包装层是唯一读全局的人。

namespace RGL {

/**
 * 一次图组装的全部输入（纯值快照）。
 * @param baseDesc 已 load 的 render_graph.lua（含自定义图，尚未追加 reserved 附件）
 * @param catalog 特性目录（builtinFeatureCatalog()）
 * @param capability 设备/装配能力快照（resolver / compileFeatures 的入参；不在这里读设备）
 * @param runtime 配置真相源（builtinIntent 的上游；S5 trial 用同一份快照）
 * @param shadow 阴影配置快照（builtinIntent 的 contact/point/izb/mode 来源）
 * @param diagnosticsPicking 进程级诊断注入（不落盘；S4.5 residency 的 pickingService 位）
 */
export struct RgGraphAssemblyContext {
	RgGraphDesc baseDesc;
	RgFeatureCatalog catalog;
	RgCapability capability;
	RuntimeConfig runtime;
	ShadowConfig shadow;
	bool diagnosticsPicking = false;
};

/**
 * 组装产物：编译图 + 随图事实 + 报告。字段与 main 的 `CompiledGraphResult` 一一对应，
 * 启动包装层只做逐字段搬运，不重新推导任何布尔。
 */
export struct RgGraphAssemblyResult {
	CompiledRenderGraph graph;
	RgGraphDesc desc;                              ///< 装饰后的图声明（move 进 DynamicRenderGraph）
	RgResolutionReport resolution;                 ///< 解析报告（日志 / S5 只读面）
	RgFeatureReport report;                        ///< 特性状态报告
	RgProvenance provenance;                       ///< pass / 附件归属（reserved 已补主）
	/** 本次装配**真正建好**的常驻资源（唯一规则 residencyFor 的产物）。
	 *  只含装配层看得见的事实；tlas / fsr / rtao / rtgi 节点体由应用侧在烘焙后补齐
	 *  （见 render_graph_runtime_plan::completeResidencyFromAppFacts）。 */
	RgResidency residency;
	std::vector<std::string> applied;              ///< 实际应用序
	std::vector<RgExternalConsumer> externalConsumers;
	RgHighlightPlan highlightPlan;                 ///< 从 compileFeatures 实际应用的 highlight plan 派生（未生效 = applicable false）
	std::vector<RgOffGraphWorkDecl> offGraphWork;  ///< 目录声明的图外工作（不按 active 过滤）

	bool deferredMode = false;
	bool taaDecorated = false;
	bool velocityDecorated = false;
	bool aoApplyDecorated = false;
	bool ssrDecorated = false;
	bool rtgiTraceDecorated = false;
	bool rtgiDiDecorated = false;
	bool rtaoDecorated = false;
	bool contactShadowDecorated = false;
	bool pointShadowDecorated = false;
};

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

}  // namespace RGL
