export module render_graph_feature_compiler;

import kdxstd;
import render_graph;            // RgGraphDesc / RgAttachmentDesc / RgPassDesc
import render_graph_features;  // RgFeatureCatalog / RgGraphState / RgResolutionReport / RgRefusal
import shadow_config;          // 点光 EVSSM 策略默认值（RgPlanInput 默认字段与 ShadowConfig 同源）

// S1 特性契约（skill `kdx-render-feature`）：
// 特性只**声明**一份小而封闭的编辑操作（`RgEditOp`），不碰 `RgGraphDesc&`；落图、锚点校验、
// 名字冲突、申报对账都由本模块的唯一写者 `applyFeaturePlan` 做。
//
// **哪些实现有 plan 的名单不在这里抄** = `featurePlanFunction`（:plans）的查表体。今天落在表外的
// 实现有一个共同点：**自己不声明图编辑**——图外帧首/启动期工作
// （`rtgi.dynamic_tlas` / `rtgi.bake`）、关档与行为档（`aa.off` /
// `gi.baked` / `contact_shadow.off` / `point_shadows.off`）、RTGI trace 的五枚分支门（只进
// `RgPlanInput::activeFeatures`，改图的是 `planRtgiTrace`）、基础图构造（`shadow.none/csm/pcss`
// 三档，见 skill `kdx-render-feature` §0.4 不变量 2）。有人 adopt 它们时
// `adoptFeature` 返回 `legacyNotPlanned` 出声，不静默跳过。⚠ 码名里的 "legacy" 是历史口径：
// 今天"表外"不等于"还没迁"（改码名要连 RPC 与测试一起，本任务不动）。
// ⚠ shadow.evssm 自下一批收口第 1 刀起、shadow.izb 自第 2 刀起**有 plan**
//（`planShadowEvssm`：矩链 compute pass + 外部图像附件；`planShadowIzb`：create compute +
// mask graphics + 三枚 buffer 附件 + light 读边），两者都是 shadow 四档里声明图编辑的档。
// ⚠ T1（2026-12-09）起 RTGI trace 的 plan（`planRtgiTrace`）也直接产出显式 `RgEditOp`：
// 形状住 `:plans_rtgi_attach` / `:plans_rtgi_passes` / `:plans_rtgi_denoise`。
// 历史指针：通用桥 `diffPlans` 与旧 `decorateRtgiTracePass` 已随 T2（2026-12-09）删除。

namespace Knodax {

/** plan/ops 的封闭词汇（只收今天有真实消费者的操作；加一种必须同时有 plan 用）。 */
export enum class RgEditOpKind : uint8_t {
	appendAttachment = 0,  ///< 往图末追加附件
	insertPassBefore,      ///< 按锚点 pass 名前插一条 pass
	insertPassAfter,       ///< 按锚点 pass 名后插一条 pass
	appendPass,            ///< 追加到图末
	redirectInput,         ///< 把某 pass 的一条输入从 A 改到 B
	appendInput,           ///< 给某 pass 追加一条读边
	patchStoreOp,          ///< 改别的 pass 的 storeOp
	replacePassIdentity,   ///< 改既有 pass 的 name/state
};

/**
 * 一条编辑操作。**平铺结构**而不是 variant：词汇小而封闭，每个 op 只用其中几个字段；
 * 字段含义按 `kind` 解释（见各字段注释），`applyFeaturePlan` 对它做校验。
 */
export struct RgEditOp {
	RgEditOpKind kind = RgEditOpKind::appendAttachment;  ///< 操作种类

	RgAttachmentDesc attachment;  ///< appendAttachment：要追加的附件
	RgPassDesc pass;              ///< insert/appendPass：要插入的 pass
	std::string anchor;           ///< insertPassBefore/After：锚点 pass 名
	std::string targetPass;       ///< 被改的 pass 名（redirectInput/appendInput/patchStoreOp/replacePassIdentity）
	std::string targetAttachment; ///< patchStoreOp：被改的那条 output 附件名
	std::string fromAttachment;   ///< redirectInput：旧输入附件名
	std::string toAttachment;     ///< redirectInput：新输入附件名
	RgUsage usage = RgUsage::sampleRead;  ///< redirectInput/patchStoreOp：限定哪条 usage
	RgPassAttachment input;       ///< appendInput：要追加的读边
	RgStoreOp storeOp = RgStoreOp::store;  ///< patchStoreOp：改成什么
	std::string newName;          ///< replacePassIdentity：新 pass 名
	std::string newState;         ///< replacePassIdentity：新 state 名
	/**
	 * patchStoreOp 专用：**申报的前值**。
	 * - `nullopt` = 不核对（既有 plan 全走这条：它们只表达「改成什么」）；
	 * - 有值 = `applyFeaturePlan` 必须先看到目标 output 的当前值 == 本值才落，否则拒绝
	 *   （`invalidEdit`，消息点名 pass / 附件 / 当前值 / 申报值）。
	 *
	 * 为什么需要：可逆配方（highlight）要在**算计划时**读原值、落计划时核对它——图在两步
	 * 之间被改过就拒绝，而不是把过期计划静默落成一张编译得过、语义却错的图。
	 * 与 `RgStoreOpPatch::originalStoreOp` 是同一条信息的不同宿主（那个是运行期申报单，
	 * 这个是编译期 op）；原值只在 pristine desc 上问得到，落下去就再也问不到。
	 */
	std::optional<RgStoreOp> expectedOriginal;
};

/** 一份特性计划：只读 `const RgGraphDesc&` 算出来的编辑操作；不直接改图。 */
export struct RgFeaturePlan {
	std::vector<RgEditOp> ops;  ///< 落图操作（按计划序应用；锚点用名字，不按下标）
	RgRefusal refusal;          ///< 非 none = 这条计划拒绝落图
};

/**
 * 计划只读输入（S3a 结构 / S3c 口径）：显式区分「本实现的参数」与「全图 active 项」。
 *
 * 🔴 `activeFeatures` 不是从 `params` 里再抄一份 bool，也不是「enabled 就算 active」：它是
 * `computeFeatureActivation` 满足前置闭包后的生效集（`RgResolutionReport::activeFeatures`），
 * 无 plan 的 gate 标志只有在蕴含成立时才在里面。RTGI 五个分支门据此读（旧装饰器本体与
 * `diffPlans` 桥已随 T2 删除，它们当年只吃裸 bool）。
 */
export struct RgPlanInput {
	std::span<const RgParamValue> params;       ///< 本实现的节点/槽参数
	std::span<const std::string> activeFeatures;  ///< 满足前置闭包后的生效集（S3c）
	/// 点光 EVSSM 策略参数（`PointShadowPolicy::evssmMaxLights/evssmFaceResolution` 的
	/// 编译期快照；`planPointShadowEvssm/Hybrid` 据此声明矩图/深度图集的 extent/mip）。
	uint32_t pointEvssmMaxLights = kPointShadowPolicyDefaultEvssmMaxLights;
	uint32_t pointEvssmFaceResolution = kPointShadowPolicyDefaultEvssmFaceResolution;
};

/** 点光 EVSSM 策略快照：装配层从 `RgGraphAssemblyContext::shadow.pointShadowPolicy` 取出，
 *  随 `compileFeatures` → plan 输入透传（不读全局单例；`just test` / 编辑器试算同源）。 */
export struct RgPointEvssmPlanPolicy {
	uint32_t maxLights = kPointShadowPolicyDefaultEvssmMaxLights;
	uint32_t faceResolution = kPointShadowPolicyDefaultEvssmFaceResolution;
};

/**
 * 特性计划函数（纯函数）：只读当前工作图 + 计划输入，返回计划。
 * 例：`planVelocity` / `planContactShadowSs` / `planRtgiTrace` / `planRtgiDi`。
 *
 * 从裸函数指针改成 `std::function`（2026-12-10，W2b）：Lua plan 宿主需要捕获自己的
 * `LuaGraphPlanHost`，裸指针没有 context。计划求值只在启动/编辑器安全点、不在逐帧热路径，
 * 这点间接调用成本可忽略；静态 C++ plan 仍可直接隐式转换。
 */
export using RgFeaturePlanFn = std::function<RgFeaturePlan(const RgGraphDesc& desc,
	const RgPlanInput& input)>;

/**
 * 外部 plan 提供者（W2b）：装配层可选注入，用来把某个 feature 的 plan 交给 Lua 宿主。
 *
 * 编译器**不 import Lua**：它只认这个抽象接口；`LuaPlanProvider`（lua_graph_plan 模块）
 * 实现它，main 启动期创建并挂到 `RgGraphAssemblyContext::planProvider`。
 * 返回空 = 本 provider 不接管该 feature，回落到静态 C++ 表。
 */
export class RgPlanProvider {
  public:
	/** 虚析构：provider 经 `shared_ptr<const RgPlanProvider>` 持有，删除器必须走基类。 */
	virtual ~RgPlanProvider() = default;
	/**
	 * @param featureId 实现 id（例："water"）
	 * @return 该 feature 的 plan 函数；空 = 不接管 / 未装载
	 */
	[[nodiscard]] virtual RgFeaturePlanFn resolve(std::string_view featureId) const = 0;
};

/**
 * RTGI trace 的计划函数（S3a；T1 起显式 ops）：纯函数，不碰入参。直接发
 * `appendAttachment` / `insertPassBefore` / `appendInput` / `patchStoreOp` / `appendPass`，
 * 门从 `RgPlanInput::activeFeatures` 读。显式 ops；旧 oracle（`planRtgiTrace` /
 * `diffPlans`）已随 T2 删除。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（五个 gate 标志在 `activeFeatures` 里）
 * @return 编辑 ops；锚点/G-buffer 契约未过 = 拒绝
 */
export [[nodiscard]] RgFeaturePlan planRtgiTrace(const RgGraphDesc& desc,
	const RgPlanInput& input);

/**
 * ReSTIR DI 的计划函数（S3b/D1a）：纯函数，不碰入参。直接产出显式 `RgEditOp`；旧 DI
 * 装饰器已随 D1b（2026-12-09）删除。它只读一个分支门：`rtgi.dynamic_tlas`
 * （previous TLAS ring 是否申报读边）；`rtgi.di` 的蕴含/启用检查由 `computeFeatureActivation`
 * + `adoptFeature` 裁决（S3c）。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（`activeFeatures` 里有 `rtgi.dynamic_tlas` 才申报 prev ring）
 * @return 编辑 ops；锚点/G-buffer 契约未过 = 拒绝
 */
export [[nodiscard]] RgFeaturePlan planRtgiDi(const RgGraphDesc& desc,
	const RgPlanInput& input);

/**
 * 诊断拾取的计划函数（S1b）：显式两条 op（object_id 附件 + picking pass），与已退场的旧
 * `decoratePickingPass` 逐字段相同（旧入口随 §7 T8 删除，形状锚见
 * `tests/test_render_graph_feature_compiler.cppm` 组 6）。§7 T8 起它与链上特性同批由
 * `compileFeatures` 落图，插入位置由本函数的**锚点**（首个 opaque + depthWrite 的 drawMesh
 * pass）决定，不再由「谁先 adopt」决定。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略）
 * @return 编辑 ops；无 opaque+depth 锚点 / depth 附件名不可得 = 拒绝
 */
export [[nodiscard]] RgFeaturePlan planDiagnosticsPicking(const RgGraphDesc& desc,
	const RgPlanInput& input);

/**
 * 诊断高亮的计划函数（T9a）：显式 ops —— 在成片消费者之前插一条 highlight pass，
 * 必要时把前驱 depth 写者的 storeOp 补成 store（**带申报原值**，见
 * `RgEditOp::expectedOriginal`）。旧可逆配方已随 §7 T9c 删除 ⟹ 本函数是唯一 plan；
 * 形状 golden = `tests/test_render_graph_feature_compiler.cppm` 组 8。
 *
 * 与 `planDiagnosticsPicking` 同属诊断，但**失效形态不同轴**：picking 缺的是 depth 锚点
 * （opaque+depthWrite 的 pass）；highlight 缺的是成片消费者 / 前驱 depth 写者，而且它要一条
 * 带原值的 storeOp 补丁（可逆配方撤回时要还原的那个值）：
 * - 无「写 swapchain 且 sampleRead 色附件」的 pass → `missingRole`（anchor `sceneColor`）；
 * - 插入点之前无人写 depth → `missingRole`（anchor `depth`）。
 *
 * 次序**不在本函数里判**：highlight 的次序由目录边（`after = {diagnostics.picking}` /
 * `before = {链上五枚}`）与 `checkAdoptionOrder` / 拓扑序承担（§7 T9b 起与 picking 同批由
 * `compileFeatures` 落图）。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略）
 * @return 编辑 ops；锚点/前驱 depth 缺失 = 拒绝
 */
export [[nodiscard]] RgFeaturePlan planDiagnosticsHighlight(const RgGraphDesc& desc,
	const RgPlanInput& input);

/**
 * 逐簇剔除的计划函数（S4b-3b）：图首追加一条 bodyOwned buffer-only compute pass + 两张 buffer
 * 附件，替换掉原图外帧首 dispatch。服务缺位 / 关档时不被 adopt（判据在 main:meshlet_graph），
 * 本函数本身是纯图编辑，不入设备/注册表。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略）
 * @return 编辑 ops；已接过 = 空 ops
 */
export [[nodiscard]] RgFeaturePlan planMeshletCull(const RgGraphDesc& desc,
	const RgPlanInput& input);

/**
 * 水面 v0 的计划函数（2026-12-09）：append `water_out` + 在 tonemap 前插 compute pass
 * + redirect tonemap 的色输入。水面读 tonemap 的**当前**色输入（后处理链链头产物），
 * 次序由目录 `water.after = {aa.taa, ssr, ao_apply}` 承担。缺 tonemap =
 * `missingAnchor`；缺 depth / 色输入 = `missingRole`。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略；水面参数在 scene data，不在 plan 里）
 * @return 编辑 ops；已接过 = 空 ops
 */
export [[nodiscard]] RgFeaturePlan planWater(const RgGraphDesc& desc, const RgPlanInput& input);

/**
 * HDR bloom 后处理链的计划函数（P2-H3/G1）：append 四张附件（`bloom_prefiltered` /
 * `bloom_blur_h` / `bloom_blur_v` 1/4 分辨率 + 全分辨率 `bloom_out`，全部 rgba16_sfloat、
 * storageImage）+ 在 tonemap 之前按序插四条 compute pass（prefilter → blur_h → blur_v →
 * apply）+ 把 tonemap 的色输入 redirect 到 `bloom_out`。
 *
 * 链序：bloom 读 tonemap 的**当前**色输入（可能是 scene_hdr / ssr_applied / taa_out /
 * ao_applied / water_out），次序由目录 `bloom.after = {aa.taa, ssr, ao_apply, water}`
 * 承担（TAA 之后、tonemap 之前）。缺 tonemap = `missingAnchor`；tonemap 没有
 * sampleRead 色输入 = `missingRole`。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略；参数在 BloomTuning，由节点体持有）
 * @return 编辑 ops；已接过 = 空 ops
 */
export [[nodiscard]] RgFeaturePlan planBloom(const RgGraphDesc& desc, const RgPlanInput& input);

/**
 * 标准透射的计划函数（P2b）：append `transmission_color` + 在透明段前插 compute pass
 * `transmission_copy`（读 scene_hdr 写副本）+ 给透明段追加 `transmission_color` 的 sampleRead
 * 输入。缺透明段 = `missingAnchor`；多个透明段 = `ambiguousAnchor`；缺 scene_hdr / deferred
 * light = `missingRole` / `missingAnchor`。已接过 = 空 ops。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略；透射参数在 per-object 材质扩展表）
 * @return 编辑 ops
 */
export [[nodiscard]] RgFeaturePlan planMaterialTransmission(const RgGraphDesc& desc,
	const RgPlanInput& input);

/**
 * A3d-1 材质标定 debug 视图的计划函数：append `material_debug`（rgba16_sfloat、
 * storageImage）+ 在 deferred light 之前插 compute pass `material_debug`（读 G-buffer
 * albedo/metalrough/position + depth）。缺 deferred light = `missingAnchor`；G-buffer
 * 契约不齐 / 缺 depth = `missingRole`。门关时本 plan 不被 adopt（图逐位不变）。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略；视图选择走 shader push）
 * @return 编辑 ops；已落图 = 空 ops
 */
export [[nodiscard]] RgFeaturePlan planMaterialDebug(const RgGraphDesc& desc,
	const RgPlanInput& input);

/**
 * 方向光 EVSSM 矩链的计划函数：append `evssm_moments` 图属 RT 附件（多 mip offscreen +
 * 每 mip storage/全 mip sampled 描述符链，规格由 `evssmMomentsAttachmentDesc` 单源给）+ 在
 * deferred light pass 之前插一条 bodyOwned compute pass `evssm_moments`（输入 `shadow_map`
 * sampleRead，保证排在阴影生产者之后；输出 `evssm_moments` storageImageWrite）+ 给 light
 * pass 补一条 `evssm_moments` sampleRead 输入。图产布局链/barrier（compute 写 General →
 * light 采样 SRO）；节点体 `EvssmMomentsBody` 只录 dispatch 与 mip 级间链边
 * （`evssm_moments_chain`）。缺 deferred light = `missingAnchor`；缺 `shadow_map` 附件 =
 * `missingRole`。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略；档位已由特性生效集决定）
 * @return 编辑 ops；已接过 = 空 ops
 */
export [[nodiscard]] RgFeaturePlan planShadowEvssm(const RgGraphDesc& desc,
	const RgPlanInput& input);

/**
 * 共享 Hi-Z 深度金字塔的计划函数（批 1C）：append `hi_z` 图属多 mip offscreen 附件（规格 =
 * `hiZAttachmentDesc` 单源：rg32_sfloat、extent {0,0} 跟随、`kHiZMipLevels` 级、每 mip storage +
 * 全 mip sampled 描述符链）+ 给主深度写者（内建图 = `geometry`）补 `storeOp = store` + 在该写者
 * 之后插 bodyOwned compute pass `hi_z`（读 `depth` sampleRead，写 `hi_z` storageImageWrite；
 * `insertPassAfter` 天然位于 geometry 紧后、ao/light 之前）。缺 depth 写者 = `missingAnchor`。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略）
 * @return 编辑 ops；已接过 = 空 ops
 */
export [[nodiscard]] RgFeaturePlan planHiZ(const RgGraphDesc& desc, const RgPlanInput& input);

/**
 * 可替换上采样节点的计划函数（阶段 1 `aa.fsr`）：append `upscale_out`（规格 =
 * `upscaleOutAttachmentDesc`：offscreen rgba16_sfloat storageImage extentBase=swapchain）+
 * 在 tonemap 之前插 bodyOwned compute pass `upscale`（读 tonemap 当前色输入 / velocity /
 * depth，写 upscale_out）+ redirect tonemap 旧色输入 → `upscale_out`。
 * 缺 tonemap = `missingAnchor`；缺色输入 / depth / velocity = `missingRole`。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略）
 * @return 编辑 ops；已接过 = 空 ops
 */
export [[nodiscard]] RgFeaturePlan planUpscale(const RgGraphDesc& desc, const RgPlanInput& input);

/**
 * 阶段 3 自家上采样实现（`upscale.fsr_own`）的**图内 8 pass 骨架**计划函数
 * （声明/形状/clear 承载裁决见 `:plans_upscale_own` 文件头）。
 *
 * 与阶段 1 黑盒 `planUpscale` **并存但互斥**：本函数产出完整替换图（`upscale_tables` 表驱动的
 * 22 附件 + `upscale_out` + 按 vendor 调度序的 8 条 bodyOwned compute pass + tonemap
 * redirect）；图里已有 `upscale` pass / `upscale_out` 时结构化拒绝（`orderConflict`）。
 * 幂等（已有 `upscale_prepare_inputs` = 空 ops）。缺 tonemap = `missingAnchor`；缺色输入 /
 * depth / velocity = `missingRole`。阶段 3A 起 `aa.fsr` 的生产 plan owner 是 Lua
 * （`kdx/data/plans/upscale_own_plan.lua` + `LuaPlanProvider`）；本函数只保留为**测试 oracle**
 * （不在生产静态表里；vendor `planUpscale` 保留作对照/互斥拒绝面）。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略）
 * @return 编辑 ops；已落图 = 空 ops
 */
export [[nodiscard]] RgFeaturePlan planUpscaleOwn(const RgGraphDesc& desc,
	const RgPlanInput& input);

/**
 * GTAO 的计划函数（docs/ssgi_gtao_plan.md 阶段 2，`ao.gtao`）：append `gtao_raw`
 * （r8_unorm offscreen、半分辨率、storageImage）+ 在 state=`ao` 的 base pass 之前插
 * `gtao_trace` compute pass（读 depth / `hi_z` / `gbuffer_normal`，写 `gtao_raw`）+
 * `replacePassIdentity` 把 `ao` 改成 `gtao_upsample` + 给它追加 `gtao_raw` 与
 * `gbuffer_normal` sampleRead。出口附件仍是同一张 R8 `ao`（与 `ao.rtao` 互斥单选）。
 * 缺 state=`ao` 锚点 = `missingAnchor`；缺 `hi_z` 或 `gbuffer_normal` = `missingRole`。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略）
 * @return 编辑 ops；已接过 = 空 ops
 */
export [[nodiscard]] RgFeaturePlan planGtao(const RgGraphDesc& desc, const RgPlanInput& input);

/**
 * SSGI 的计划函数（docs/ssgi_gtao_plan.md 阶段 3，`gi.ssgi`）：append `ssgi_raw`
 * （rgba16_sfloat offscreen、半分辨率、storageImage）+ 在 deferred `light` pass 紧后插
 * `ssgi_trace` compute pass + 紧后插 `ssgi_apply` 全屏 pass（预乘加色合入 `scene_hdr`）。
 * 缺 deferred light = `missingAnchor`；缺 `hi_z` 或 G-buffer 契约不齐 = `missingRole`。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略）
 * @return 编辑 ops；已接过 = 空 ops
 */
export [[nodiscard]] RgFeaturePlan planSsgi(const RgGraphDesc& desc, const RgPlanInput& input);

/**
 * `di.raster` 的计划函数（docs/raster_di_plan.md 阶段 1 批 1B-1）：append `di_tile_lights`
 * buffer 附件 + 在 deferred `light` pass 之前插 bodyOwned compute pass `di_tile_cull`（读
 * 共享 `hi_z` sampleRead、写 `di_tile_lights` storageWrite）+ 给 `light` 与 `transparent`
 * 追加 `di_tile_lights` 的 storageRead 依赖边。缺 deferred light = `missingAnchor`；
 * 缺 `hi_z` = `missingRole`。已落图 = 空 ops。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略）
 * @return 编辑 ops；已接过 = 空 ops
 */
export [[nodiscard]] RgFeaturePlan planDiRaster(const RgGraphDesc& desc,
	const RgPlanInput& input);

/**
 * IZB 的计划函数（下一批渲染图收口第 2 刀）：append 三枚 buffer 附件（`izb_head` /
 * `izb_nodes` / `izb_mask`，资源归 `IzbService`）+ 在 deferred light pass 之前依次插
 *  - `izb_create` bodyOwned compute pass（读 `depth` sampleRead、写 head/nodes storageWrite；
 *    create/prime/dump/mask 清零都在它的节点体里），
 *  - `izb_mask` graphics pass（读 head/nodes storageRead、写 mask storageWrite；零附件
 *    渲染 + shadow0 段重放由节点体自己录），
 * 并给 light pass 补一条 `izb_mask` storageRead 输入（light.frag 无条件绑定并 Load 它）。
 *
 * 图只对 buffer 边做排序/校验，不物化 barrier（模块经 `offgraph_sync` 发）。缺 deferred
 * light = `missingAnchor`；缺 `depth` 附件 = `missingRole`。
 * @param desc 当前工作图（只读）
 * @param input 计划输入（本计划忽略；档位已由特性生效集决定）
 * @return 编辑 ops；已接过 = 空 ops
 */
export [[nodiscard]] RgFeaturePlan planShadowIzb(const RgGraphDesc& desc,
	const RgPlanInput& input);

/**
 * 查某实现的计划函数。
 * @param featureId 实现 id（例："velocity" / "point_shadows.rt"）
 * @param provider 可选外部 provider（W2b：Lua plan）；空 = 只查静态 C++ 表
 * @return 计划函数；空 = 还没迁移到 plan/ops（`legacyNotPlanned`）
 */
export [[nodiscard]] RgFeaturePlanFn featurePlanFunction(std::string_view featureId,
	const RgPlanProvider* provider = nullptr);

/**
 * 应用一份计划（**唯一写者**）。每条 op 当场校验锚点/名字/引用；任一失败 = 整份计划不落
 * （返回 refusal，`desc` 可能已被前面的 op 改过——调用方必须拿**副本**试算/提交）。
 * @param desc 目标图（原地修改；失败时调用方应丢弃）
 * @param plan 计划
 * @return 结构化拒绝；`refused()` 为 false = 全部 op 已应用
 */
export [[nodiscard]] RgRefusal applyFeaturePlan(RgGraphDesc& desc, const RgFeaturePlan& plan);

/**
 * 把一枚**已生效**的特性落到图上：查计划函数 → 应用 → 核对目录申报的 provides。
 * 未生效 / 没迁移 / 计划拒绝 / 申报不等 = 结构化拒绝，不静默跳过。
 * @param desc 目标图
 * @param catalog 特性目录
 * @param state 艺术意图
 * @param report 解析报告（判断该实现在当前是否生效）
 * @param featureId 要落的实现 id
 * @param params 节点/槽参数（S1 的简单特性不用；留给 S2）
 * @param provider 可选外部 plan provider（W2b：Lua plan）
 * @return 结构化拒绝；`refused()` 为 false = 已落图且申报对上
 */
export [[nodiscard]] RgRefusal adoptFeature(RgGraphDesc& desc, const RgFeatureCatalog& catalog,
	const RgGraphState& state, const RgResolutionReport& report, std::string_view featureId,
	std::span<const RgParamValue> params = {}, const RgPlanProvider* provider = nullptr);

/**
 * 按语义槽落图：取该槽当前解析出的实现，再走 `adoptFeature`。
 * 组切换（`contact_shadow` / `point_shadows`）因此只需要换意图，不需要换调用点。
 * @param desc 目标图
 * @param catalog 特性目录
 * @param state 艺术意图
 * @param report 解析报告
 * @param intentSlot 语义槽 id（例："contact_shadow"）
 * @param params 节点/槽参数
 * @param provider 可选外部 plan provider（W2b：Lua plan）
 * @return 结构化拒绝；`refused()` 为 false = 已落图
 */
export [[nodiscard]] RgRefusal adoptIntentSlot(RgGraphDesc& desc,
	const RgFeatureCatalog& catalog, const RgGraphState& state,
	const RgResolutionReport& report, std::string_view intentSlot,
	std::span<const RgParamValue> params = {}, const RgPlanProvider* provider = nullptr);

/**
 * 一次全量特性编译：从 base 图出发，按 `after`/`before` 拓扑排序应用**所有已迁移到
 * plan/ops 且当前生效**的特性。没迁移的特性（RTGI / IBL 等）跳过——它们仍由
 * 旧装饰器链落图。
 *
 * 这是 A→B→A 的落点：`withdraw` 不是反向补丁，而是拿同一份 base + 新状态重算一遍。
 * @param base 起始图（base + 已落图的旧装饰器）
 * @param catalog 特性目录
 * @param state 艺术意图
 * @param capability 能力快照
 * @param overrides 会话 override（不落盘）
 * @return 新图 + 解析/报告/provenance + 实际应用序；拒绝时 `desc` = base（不改半态）
 */
export struct RgFeatureCompileResult {
	RgGraphDesc desc;                 ///< 新图（失败时 = base）
	RgResolutionReport resolution;    ///< 解析报告
	RgFeatureReport report;           ///< 特性状态报告
	RgProvenance provenance;          ///< 归属表
	std::vector<std::string> applied; ///< 实际应用的实现 id（拓扑序）
	/**
	 * 从**实际应用**的 `diagnostics.highlight` plan 派生的运行期申报单（T9b）。
	 * 未生效 / 门关 / 拒绝时 `applicable = false`（Renderer 门关档的行为）。
	 * 🔴 为什么必须由编译期带出：运行期撤回要还原的 `originalStoreOp` 只在落图前的
	 * pristine 图上问得到，`compileFeatures` 一落图就再也读不到（见 `RgStoreOpPatch`）。
	 */
	RgHighlightPlan highlightPlan;
	RgRefusal refusal;                ///< 非 none = 整份编译拒绝
};

/**
 * 全量特性编译（plan/ops 子集）。
 * @param base 起始图
 * @param catalog 特性目录
 * @param state 艺术意图
 * @param capability 能力快照
 * @param overrides 会话 override
 * @param skip 本次跳过不落图的 id（S3a：`gi.realtime` 已在原位 `adoptFeature`，避免重复落图）
 * @param provider 可选外部 plan provider（W2b：Lua plan）
 * @return 编译结果（失败时不动 base，`refusal` 带结构化原因）
 */
export [[nodiscard]] RgFeatureCompileResult compileFeatures(const RgGraphDesc& base,
	const RgFeatureCatalog& catalog, const RgGraphState& state,
	const RgCapability& capability, std::span<const RgResolutionOverride> overrides = {},
	std::initializer_list<std::string_view> skip = {}, const RgPlanProvider* provider = nullptr,
	RgPointEvssmPlanPolicy pointEvssm = {});

/**
 * 编辑操作种类的可读名（日志/报错共用）。
 * @param kind 操作种类
 * @return 与枚举一一对应的字符串
 */
export std::string_view editOpName(RgEditOpKind kind);

}  // namespace Knodax