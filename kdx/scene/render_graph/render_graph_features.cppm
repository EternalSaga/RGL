export module render_graph_features;

import kdxstd;
export import param_value;  // RgParamValue：hot 镜像表住 kdxbase，值类型必须先下沉一层（既有调用点零改动）
import render_graph;  // RgGraphDesc / deferredRenderGraphDesc：provenance 吃编译前的图声明
import runtime_config;  // RuntimeConfig / AaMode / GiSource（builtinIntent 的配置映射）
import shadow_config;  // ShadowConfig / ShadowMode / ContactShadowMode / PointShadowMode
import offgraph_contract;  // RgOffGraphWorkDecl + 五个申报名常量（S4a：特性目录申报图外工作）

// 渲染图特性层（S0 地基）——艺术意图 ↔ 能力绑定 ↔ 执行意图的三份值类型。
//
// 本模块**不改任何渲染行为**，也不 import 设备：它只回答三件事：
//   ① 场景配置想表达什么（builtinIntent：语义槽 + 正交特性）；
//   ② 这台机器能把它解析成哪个实现（resolve：纯函数 + 确定性 stateHash）；
//   ③ 编译图里的每个 pass / 附件归谁（buildProvenance：base 还是某枚特性）。
//
// 分层要点（skill `kdx-render-feature` / docs/架构.md）：
//   · **艺术意图不含实现 id**：RgGraphState 只存语义档（shadow.quality = soft）与参数，
//     不存 evssm / fsr 这类实现名；实现名只出现在 resolve 的产物 RgResolution 里。
//   · **组内互斥**：RgImplementationSlot 是技术层的实现组（shadow.soft / aa / ao / gi /
//     contact_shadow / point_shadows），恰好一个替代项生效。场景配置到一个语义档的映射
//     住 RgIntentChoice；resolver 先按语义档取候选实现，再按能力挑一个。
//   · **共享 provider 不属于替代项**：GI 烘焙（rtgi_bake）是 `gi` 两个替代项的共享资源，
//     不出现在 provides 里，也不会随组切换销毁（§4.13.3）。
//
// S0 的 catalog 只覆盖现有装饰器中**名字可枚举**的那部分；RTGI 链先按前缀（rtgi_ / restir_）
// 归属并标 legacy，S3 迁移时换成逐名 provides。自定义 base 图暂不支持（seams/roles 在 S1）。

namespace Knodax {

/**
 * 切换代价档（docs §4.13.4）。面板必须显示它，不能把所有切换都画成“瞬切”。
 * - hot：只改 uniform/参数，不碰图拓扑；
 * - graph：设备资源已常驻，只改 desc/pass，安全点重编译；
 * - device：要构造/销毁模块或描述符条目，等 in-flight、旧模块延迟销毁；
 * - reload：改的是 base 图/启动期 provider，运行期拒绝。
 */
export enum class RgSwitchCost : uint8_t {
	hot,     ///< 即时生效，不重编译
	graph,   ///< 安全点重编译
	device,  ///< 安全点 + 等 fence + 模块交换
	reload,  ///< 运行期不可改，提示保存/重载
};

/** 执行方式（只影响谁录命令/谁发屏障，不影响能不能在面板里开关）。 */
export enum class RgExecutionMode : uint8_t {
	graphPass,     ///< 图内 pass（图像 barrier 图发）
	offGraphWork,  ///< 图外工作项（模块录、模块发；图做位置/布局契约）
	external,      ///< vendor / 独立 CB（图只做归属与输入契约）
	startupBake,   ///< 启动期一次性（不逐帧；只作某条替代路的 provider）
};

/** 可替换节点角色（阶段 1：上采样 / 时域解析两个角色共用同一套节点契约）。 */
export enum class RgNodeRole : uint8_t {
	none = 0,     ///< 普通特性/实现（默认）
	upscale,      ///< 上采样角色：读链头色 + depth/velocity，写上屏分辨率输出
	temporalAa,   ///< 时域解析（TAA）角色：同分辨率时域滤波
};

/** 节点实现形态：图内多 pass 自有实现 vs 单 pass 黑盒（内部私有）。 */
export enum class RgNodeImplementationKind : uint8_t {
	ownedPasses = 0,  ///< 图内多 pass 组成（阶段 3 自家实现）
	opaqueNode,       ///< 单个不透明黑盒节点（阶段 1 vendor FSR）
};

/** 节点能力描述（可替换节点契约的一部分；plan 期用于互斥/依赖推导）。 */
export struct RgNodeCapabilities {
	bool ownsTemporalHistory = false;  ///< 自己持有跨帧时域历史（至多一个 active）
	bool needsVelocity = false;        ///< 需要 velocity 输入
	bool needsDepth = false;           ///< 需要 depth 输入
	bool needsJitter = false;          ///< 需要抖动参数
	bool needsExposure = false;        ///< 需要曝光标量
	bool changesResolution = false;    ///< 输出 extent = 上屏 extent（非渲染 extent）
	/** 值相等（测试/契约核对用）。 */
	bool operator==(const RgNodeCapabilities&) const = default;
};

/** 参数类型（节点参数 schema 的类型词表）。 */
export enum class RgParamType : uint8_t {
	boolean,      ///< 布尔开关
	integer,      ///< 整数
	floating,     ///< 浮点
	enumeration,  ///< 枚举串
};

/** 参数生效档：编辑器按它决定“拖一下即时生效”还是“会重编译/要重启”。 */
export enum class RgParamEffect : uint8_t {
	hot,     ///< 只改 uniform/参数
	graph,   ///< 走安全点重编译
	device,  ///< 需要模块/资源交换
	reload,  ///< 运行期拒绝，保存后重载
};

/**
 * 能力键 = **设备/装配事实**，不来自艺术编辑器。
 * S0 只收 resolver 今天真正要读的几项；新增一项必须同时有消费者（不建装饰性枚举）。
 */
export enum class RgCapabilityKey : uint8_t {
	rayTracing = 0,          ///< RT pipeline / ray query 可用
	accelerationStructure,   ///< TLAS/BLAS 已在场
	rtgiBake,                ///< SH9 探针场烘焙产物在场
	fsrUpscaler,             ///< FSR 3.1 上采样模块可用
	// S3d：evssmShadow 已删——EVSSM 是 shader 变体，全仓没有该能力生产者；留着会让
	// shadow.quality=very_soft 恒 unavailable（幽灵键）。加新键必须同时有装配层生产者。
	count,                   ///< 哨兵（数组长度；不是能力）
};

/** 能力键个数（RgCapability 的定长数组长度）。 */
export inline constexpr size_t kRgCapabilityKeyCount =
	static_cast<size_t>(RgCapabilityKey::count);

/**
 * 运行期常驻资源键（S4.5）。与 `RgCapabilityKey` 分开：
 * - capability = **设备/装配条件**能不能（有光追、有 FSR 能力）；
 * - residency = **这次启动实际把哪些资源/条目建好了**（TAA RT、SSR 两条目、shadow 四档…）。
 *
 * 目录里的实现声明 `requiresResidency`；service 在提交前查这份快照。
 * 加一个键必须同时有装配层生产者，否则就是装饰性枚举。
 */
export enum class RgResidencyKey : uint8_t {
	taaChain = 0,        ///< taa_out / taa_hist + taa 色链变体条目
	ssrChain,            ///< ssr_trace / ssr_applied + ssr 条目
	aoApply,             ///< ao_applied + ao_apply 色链变体
	velocity,            ///< velocity RT + 条目
	contactShadow,       ///< contact_shadow RT + light 变体
	pointShadow,         ///< point_shadow RT + light 变体
	shadowVariants,      ///< 四档 shadow SPV + 每资产绑定
	izb,                 ///< light_izb 变体 + IZB buffer 申报
	pickingService,      ///< PickingService 真实存在
	tlas,                ///< RTGI / RTAO / 光线接触阴影共用的 TLAS
	rtao,                ///< rtao 条目 + G-buffer 绑定
	fsrModule,           ///< FsrUpscaler 已构造
	evssmModule,         ///< EVSSM 矩图资源/模块已构造
	pointEvssmModule,    ///< 点光 EVSSM 两枚图节点体已构造（下一批收口第 3 刀）
	rtgiRealtimeModule,  ///< 实时 GI / DI / ReSTIR 节点体与 buffer 已构造
	count,               ///< 哨兵（数组长度；不是常驻资源）
};

/** 常驻资源键个数（RgResidency 的定长数组长度）。 */
export inline constexpr size_t kRgResidencyKeyCount =
	static_cast<size_t>(RgResidencyKey::count);

/** 本次装配的常驻资源快照（只读值类型；不来自艺术编辑器）。 */
export struct RgResidency {
	std::array<bool, kRgResidencyKeyCount> available{};

	/**
	 * 置位/清零一项常驻资源。
	 * @param key 常驻键
	 * @param value true = 已建好
	 */
	void set(RgResidencyKey key, bool value = true) {
		available[static_cast<size_t>(key)] = value;
	}

	/**
	 * 查询一项常驻资源。
	 * @param key 常驻键
	 * @return 是否已建好
	 */
	[[nodiscard]] bool has(RgResidencyKey key) const {
		return available[static_cast<size_t>(key)];
	}
};

/**
 * 能力的**可快照值类型**。resolver 只读它，不读 DeviceContext / 配置 / 全局单例；
 * 装配层在启动期把设备扩展、限额、烘焙产物在场位填进来（S5 的 RgCapability 序列化面）。
 */
export struct RgCapability {
	std::array<bool, kRgCapabilityKeyCount> available{};

	/**
	 * 置位/清零一项能力。
	 * @param key 能力键
	 * @param value true = 可用
	 */
	void set(RgCapabilityKey key, bool value = true) {
		available[static_cast<size_t>(key)] = value;
	}

	/**
	 * 查询一项能力。
	 * @param key 能力键
	 * @return 是否可用
	 */
	[[nodiscard]] bool has(RgCapabilityKey key) const {
		return available[static_cast<size_t>(key)];
	}

	/**
	 * 置位/清零一项扩展注册的能力（名字键由扩展 descriptor 提供）。
	 * @param key 扩展能力名
	 * @param value true = 可用
	 */
	void setExtension(std::string_view key, bool value = true) {
		extensionAvailable[std::string{key}] = value;
	}

	/**
	 * 查询一项扩展能力。
	 * @param key 扩展能力名
	 * @return 是否可用（未注册/未置位 = false）
	 */
	[[nodiscard]] bool hasExtension(std::string_view key) const {
		const auto it = extensionAvailable.find(key);
		return it != extensionAvailable.end() && it->second;
	}

	/// 扩展能力快照（按名字排序，确定性哈希/观测面用）。
	std::map<std::string, bool, std::less<>> extensionAvailable{};
};

/** 拒绝码（S0 只收 resolver / 编辑事务今天真的会产出的码；装饰器锚点码随 S1/S2 迁移）。 */
export enum class RgRefusalCode : uint8_t {
	none = 0,             ///< 未拒绝
	unknownSlot,          ///< 意图槽 id 不在目录
	unknownChoice,        ///< 语义档不在该槽的 choices
	unknownFeature,       ///< 正交特性 id 不在目录
	capabilityMissing,    ///< 候选实现需要的能力不齐
	missingFeature,       ///< 候选实现依赖的正交特性没开
	invalidEdit,          ///< 该编辑方式对这个对象不合法（例：直接 enable 组替代项）
	overrideRejected,     ///< 会话 override 越权（不在候选/不可用/代价档不允许）
	notRuntimeEditable,   ///< 该对象运行期不可改（reload 档）
	missingAnchor,        ///< 计划要的锚点 pass / 附件不在图里
	ambiguousAnchor,      ///< 锚点命中多个（图形态不唯一）
	missingRole,          ///< 计划要的语义资源没解析到（例：场景色消费者）
	nameCollision,        ///< 计划要加的 pass/附件名已存在
	orderConflict,        ///< 装饰太晚 / 次序不满足
	providesMismatch,     ///< 计划实际产出的 pass/附件与目录申报不等
	featureNotActive,     ///< 想 adopt 一个当前未生效的特性
	legacyNotPlanned,     ///< 该特性还没迁移到 plan/ops
	unknownParam,         ///< 节点参数名不在 schema 里（setNodeParam 的拒绝）
	compileFailed,        ///< 图组装后 compileRenderGraph 拒绝（S5a 组装层）
	notCommittable,       ///< 没接提交目标（只读/测试装配）：只能 trial，不能 commit
	revisionConflict,     ///< baseRevision 与 drain 时的 currentRevision 不符（S5b-4；HTTP 409）
	count,                ///< 哨兵（不是拒绝码）
};

/**
 * 结构化拒绝（与启动期组装层折出的启动失败同一个结果类型；没有 “warn + 继续跑” 档）。
 */
export struct RgRefusal {
	RgRefusalCode code = RgRefusalCode::none;  ///< 拒绝码
	std::string feature;                       ///< 哪个特性/槽
	std::string anchor;                        ///< 哪个能力/依赖没命中
	std::string message;                       ///< 一句人话 + 怎么修

	/**
	 * 是否真的拒绝了。
	 * @return code != none
	 */
	[[nodiscard]] bool refused() const { return code != RgRefusalCode::none; }
};

// ── 特性计划契约（plan/ops 的类型面）──────────────────────────────────────────
//
// 拆的判据 = 职责边界：这些类型是「plan 产出什么、宿主期望什么」的**契约**（与 RgGraphState /
// RgRefusal 同轴），不是编译/落图实现；拆来后 Lua 图宿主接口只 import 本契约模块即可拿到
// RgFeaturePlan / RgPlanInput，不必把整份 `render_graph_feature_compiler`（及其实现/分片）
// 拉进 import 闭包（`render_graph_feature_compiler` 仍 `export import` 转出，既有消费方零改动）。
// 编译/落图函数（applyFeaturePlan / compileFeatures）仍住 `render_graph_feature_compiler`。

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
	/// 图级反向开关（中性机制：由注册的图扩展在 seedIntent 时种入）。
	/// 默认 false = 推断（只前向）；true = 允许 plan 按反向形态增补节点。
	bool backprop = false;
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
 * 基础图 plan 来源（`plan base` / `plan stylized`）：每次 `assembleGraph` 按当前状态
 * （`RgGraphState::preset`）重新求值，**不缓存求值结果**，加载/求值失败以结构化拒绝返回，
 * 不回落 C++ 图。生产实现 = `LuaBasePlanProvider`（kdxscene），测试可注入自己的 provider。
 */
export class RgBasePlanProvider {
  public:
	/** 虚析构：provider 经 `shared_ptr<const RgBasePlanProvider>` 持有。 */
	virtual ~RgBasePlanProvider() = default;
	/**
	 * @param selection 选路 key：`builtin_deferred`（plan base）或 `stylized/<name>`
	 *        （plan stylized）
	 * @return 该选路的 plan 函数（在空图上求值）；空或返回拒绝 = 装配期结构化拒绝
	 */
	[[nodiscard]] virtual RgFeaturePlanFn resolve(std::string_view selection) const = 0;
};

/** 一个节点/槽参数的声明（名字、类型、范围、默认值、生效档）。 */
export struct RgParamDesc {
	std::string name;                              ///< 参数名
	RgParamType type = RgParamType::floating;      ///< 类型
	double minValue = 0.0;                         ///< 下界（integer/floating）
	double maxValue = 0.0;                         ///< 上界（integer/floating）
	double defaultValue = 0.0;                     ///< 默认值（integer/floating）
	RgParamEffect effect = RgParamEffect::hot;     ///< 生效档
	std::string unit;                              ///< 单位（可空）
	bool bounded = false;                          ///< min/max 是否参与校验（false = 只校验类型）
	std::string defaultText;                       ///< enumeration 的默认值
	bool defaultBoolean = false;                   ///< boolean 的默认值（defaultValue 不参与）
	std::vector<std::string> choices;              ///< enumeration 的合法值（第一版为空）
};

/** 节点/端口参数 schema：参数属于节点/语义槽，不属于某个具体实现。 */
export struct RgNodeParamSchema {
	std::string node;                    ///< pass 名或 seam/role
	std::string slot;                    ///< 可空：属于哪个语义槽
	std::vector<RgParamDesc> params;     ///< 参数声明
	RgParamEffect effect = RgParamEffect::hot;  ///< 本节点默认生效档
};

/** 艺术语义档 → 候选实现 id（按优先序）。项目文件只存左边，右边是目录派生的。 */
export struct RgIntentChoice {
	std::string choice;                      ///< 语义档名（艺术编辑器可见）
	std::vector<std::string> implementations;///< 候选实现 id（按优先序）
};

/** 艺术语义槽（例：shadow.quality = none/hard/soft/very_soft）。 */
export struct RgIntentSlot {
	std::string id;                            ///< 语义槽 id
	std::string implementationSlot;            ///< 对应的技术实现组 id
	std::vector<RgIntentChoice> choices;       ///< 语义档与候选实现
	std::string defaultChoice;                 ///< 启动缺省
	bool required = true;                      ///< 是否必须恰好一个
};

/** 持久意图里的一条语义槽状态（**不含实现 id**）。 */
export struct RgIntentSlotState {
	std::string slot;                    ///< 语义槽 id
	std::string choice;                  ///< 语义档
	std::vector<RgParamValue> params;    ///< 节点/槽参数值

	/** 值相等（事务/测试比较用）。 */
	bool operator==(const RgIntentSlotState&) const = default;
};

/** 持久意图里的一条正交特性状态（例：ssr / velocity / shadow.izb）。 */
export struct RgFeatureState {
	std::string id;                      ///< 正交特性 id
	bool enabled = false;                ///< 开关
	std::vector<RgParamValue> params;    ///< 参数值

	/** 值相等（事务/测试比较用）。 */
	bool operator==(const RgFeatureState&) const = default;
};

/**
 * 艺术意图（项目文件/场景档存这一份）。**只含语义档 + 参数 + 正交开关**，不含实现 id，
 * 换机器重新解析。
 */
export struct RgGraphState {
	/**
	 * base 选路（`RgBasePlanProvider::resolve` 的 key）：`builtin_deferred` = plan base 预设，
	 * `stylized/<name>` = plan stylized；空 = 未选（装配期结构化拒绝，不回落 C++ 图）。
	 */
	std::string preset = "builtin_deferred";
	/// 图级反向开关（单开关）：中性机制，由注册的图扩展在 `builtinIntent` 时种入。
	/// false = 推断（只前向）；true = 反向子图。运行期切换由编辑服务结构化拒绝
	/// （扩展资源/plan provider 只在启动期按它装配）。
	bool backprop = false;
	std::vector<RgIntentSlotState> intent;    ///< 语义槽状态（持久）
	// 🔴 `orthogonal` 里 `diagnostics.*` 是**进程级注入、不落盘**（S1b）：序列化按 id 前缀过滤；
	// 其余项才是项目文件里的持久开关。
	std::vector<RgFeatureState> orthogonal;   ///< 正交特性状态（持久；`diagnostics.*` 例外）

	/** 值相等（事务/测试比较用）。 */
	bool operator==(const RgGraphState&) const = default;
};

/** 技术实现组（检视器视图；组内替代项互斥，恰好一个生效）。 */
export struct RgImplementationSlot {
	std::string id;                        ///< 实现组 id（shadow.soft / aa / ao / gi ...）
	std::vector<std::string> alternatives; ///< 替代项 feature id（按显示序）
	bool required = true;                  ///< true = 恰好一个；false = 可全关
	std::string defaultAlternative;        ///< 启动缺省
};

/** 具体实现（技术层；艺术意图里不出现它）。 */
export struct RgImplementationDesc {
	std::string id;                                  ///< 实现 id（csm / evssm / fsr / rtgi ...）
	std::string implementationSlot;                  ///< 所属实现组；空 = 正交特性
	RgExecutionMode executionMode = RgExecutionMode::graphPass;  ///< 执行方式
	RgSwitchCost switchCost = RgSwitchCost::hot;     ///< 切换代价
	bool structural = true;                          ///< true = 关 = 不在图里；false = 图常驻、行为性关闭
	bool runtimeEditable = true;                     ///< 运行期可编辑
	bool legacy = false;                             ///< 尚未迁移到逐名 provides（S0 的 RTGI 前缀档）
	RgNodeRole role = RgNodeRole::none;              ///< 可替换节点角色（默认非节点角色）
	RgNodeImplementationKind implementationKind = RgNodeImplementationKind::ownedPasses;
	RgNodeCapabilities capabilities;                 ///< 节点能力描述（默认全 false）
	std::vector<RgCapabilityKey> requiresCapabilities;  ///< 设备/装配前置
	/// 扩展注册的命名能力前置（由 `RgGraphExtensionDesc::capabilityKey` 声明）。
	std::vector<std::string> requiresExtensionCapabilities;
	std::vector<std::string> requiresFeatures;       ///< 图内特性前置（例：aa.fsr 要 velocity）
	std::vector<std::string> after;                  ///< 显式次序：本特性排在这些之后
	std::vector<std::string> before;                 ///< 显式次序：本特性排在这些之前
	std::vector<std::string> providesPasses;         ///< 逐名申报的 pass
	std::vector<std::string> providesPassPrefixes;   ///< 前缀申报（legacy 档；S3 换逐名）
	std::vector<std::string> providesAttachments;    ///< 逐名申报的附件
	std::vector<std::string> providesAttachmentPrefixes;  ///< 前缀申报（legacy 档）
	// S3d：行为性实现的装配变体（仅 shadow.* 填；plan/ops 不消费）。解析结果经
	// shadowModeOfResolution 取它，main 在 ShaderRegistry 之前写进 activeShadowFormPlan。
	std::optional<ShadowMode> shadowMode;
	// S4a：本实现声明的图外工作项（不由 plan 落图）。申报集稳定、不按 active 过滤；
	// 启用与否仍由 Renderer 的门位数组表达，相位/覆盖机制完全不动。
	std::vector<RgOffGraphWorkDecl> offGraphWork;
	// S4.5：运行期切换前必须已经在场的常驻资源。空 = 只换图即可（或本实现不可运行期编辑）。
	// service 用 `missingResidency` 把它和 RgResidency 快照对上；缺一项 = 结构化拒绝。
	std::vector<RgResidencyKey> requiresResidency;
};

/**
 * 特性目录：语义槽 + 实现组 + 实现 + base 的 pass/附件名。
 * 编译/provenance 只吃这份声明，不 import 具体装饰器。
 */
export struct RgFeatureCatalog {
	std::string basePreset;                          ///< base 预设名
	std::vector<std::string> basePasses;             ///< base 自有的 pass 名
	std::vector<std::string> baseAttachments;        ///< base 自有的附件名
	std::vector<RgIntentSlot> intentSlots;           ///< 艺术语义槽
	std::vector<RgImplementationSlot> implementationSlots;  ///< 技术实现组
	std::vector<RgImplementationDesc> implementations;      ///< 具体实现 + 正交特性
	std::vector<RgNodeParamSchema> nodeParams;              ///< S1b 节点参数 schema（shadow / aa / ao / ssr / water）

	/**
	 * 按 id 查语义槽。
	 * @param id 语义槽 id
	 * @return 命中指针；未命中 null
	 */
	[[nodiscard]] const RgIntentSlot* intentSlot(std::string_view id) const;

	/**
	 * 按 id 查技术实现组。
	 * @param id 实现组 id
	 * @return 命中指针；未命中 null
	 */
	[[nodiscard]] const RgImplementationSlot* implementationSlot(std::string_view id) const;

	/**
	 * 按 id 查具体实现/正交特性。
	 * @param id 实现 id
	 * @return 命中指针；未命中 null
	 */
	[[nodiscard]] const RgImplementationDesc* implementation(std::string_view id) const;

	/**
	 * 按节点/槽 id 查参数 schema。
	 * @param node schema.node（语义槽 id 或正交特性 id）
	 * @return 命中指针；未命中 null
	 */
	[[nodiscard]] const RgNodeParamSchema* nodeParamSchema(std::string_view node) const;
};

/** 解析状态：resolved = 有实现；unavailable = 这台机器/这次装配没有可用实现。 */
export enum class RgResolutionStatus : uint8_t {
	resolved = 0,  ///< 已解析到实现
	unavailable,   ///< 没有可用实现（带 refusal）
};

/** 一条实现组的解析结果（**派生件**，不写回 RgGraphState）。 */
export struct RgResolution {
	std::string intentSlot;          ///< 来源语义槽
	std::string implementationSlot;  ///< 实现组 id
	std::string implementation;      ///< 解析出的实现 id；unavailable 时为空
	RgResolutionStatus status = RgResolutionStatus::unavailable;  ///< 状态
	RgSwitchCost switchCost = RgSwitchCost::hot;  ///< 该实现的切换代价
	RgRefusal refusal;               ///< 为什么不可用
	RgRefusal overrideRefusal;       ///< 会话 override 被拒的原因（无 override = none）
};

/** 一次解析的完整报告（按 catalog 的语义槽序；确定性）。 */
export struct RgResolutionReport {
	std::vector<RgResolution> resolutions;  ///< 每个语义槽一条
	// S3c：生效集与第一条非法选择，一次解析算完（plan / 报告 / provenance 共用，零第二口径）。
	std::vector<std::string> activeFeatures;  ///< 满足前置闭包后的生效 id（组实现 + 正交）
	RgRefusal selectionRefusal;               ///< enabled 但能力/前置不满足的第一条（none = 合法）
	std::string stateHash;                  ///< (意图 + 能力 + 解析结果) 的确定性哈希

	/**
	 * 按语义槽 id 查解析结果。
	 * @param intentSlot 语义槽 id
	 * @return 命中指针；未命中 null
	 */
	[[nodiscard]] const RgResolution* find(std::string_view intentSlot) const;
};

/**
 * 会话 override（运行期检视器写，**不落盘**）：只改这次进程的解析选择，
 * 不写 RgGraphState；换场景/重载时清空。
 */
export struct RgResolutionOverride {
	std::string implementationSlot;  ///< 实现组 id
	std::string implementation;      ///< 想切的实现 id
};

/** 特性报告状态（面板用：active / 灰掉 / 不可用 / 未知）。 */
export enum class RgFeatureStatus : uint8_t {
	active = 0,   ///< 当前生效
	inactive,     ///< 在目录里但未选中
	unavailable,  ///< 选中了但能力/前置不满足
	unknown,      ///< 状态里有、目录里没有（非法意图）
};

/** 特性报告条目。 */
export struct RgFeatureReportEntry {
	std::string id;                               ///< 特性/实现 id
	RgFeatureStatus status = RgFeatureStatus::inactive;  ///< 状态
	bool legacy = false;                          ///< 尚未迁移到逐名 provides
	RgRefusal refusal;                            ///< 不可用原因
};

/** 特性报告（面板/日志的数据源；不是第二份图状态）。 */
export struct RgFeatureReport {
	std::vector<RgFeatureReportEntry> entries;  ///< 按目录序 + 未知项（排序后）
};

/** provenance 的归属种类。 */
export enum class RgProvenanceOwnerKind : uint8_t {
	base = 0,  ///< base 图自有
	feature,   ///< 某枚特性产出
	unknown,   ///< 没有任何声明认领（= 有路径绕过特性层，测试红）
};

/** 一个 pass/附件的归属。 */
export struct RgProvenanceEntry {
	std::string name;                              ///< pass / 附件名
	RgProvenanceOwnerKind owner = RgProvenanceOwnerKind::unknown;  ///< 归属种类
	std::string feature;                           ///< owner = feature 时的特性 id
	// S4.5：该附件是运行期资源表里的 reserved 占位（当前可能没有 pass 引用，但 slot 已建）。
	// 只影响观测面；owner/feature 仍指向拥有它的特性。
	bool reserved = false;
};

/** 编译前图声明的归属表（每个 pass/附件都要有主）。 */
export struct RgProvenance {
	std::vector<RgProvenanceEntry> passes;         ///< 按图的 pass 序
	std::vector<RgProvenanceEntry> attachments;    ///< 按图的附件序

	/**
	 * 没有任何声明认领的条目数（判据：必须为 0）。
	 * @return unknown 的 pass + 附件数
	 */
	[[nodiscard]] size_t unknownCount() const {
		size_t n = 0;
		for (const auto& p : passes) n += p.owner == RgProvenanceOwnerKind::unknown ? 1 : 0;
		for (const auto& a : attachments) n += a.owner == RgProvenanceOwnerKind::unknown ? 1 : 0;
		return n;
	}
};

/** 运行期编辑事务的封闭词汇（S0 只有状态编辑；图形态 op 随 S1 的 plan/ops 进场）。 */
export enum class RgGraphEditKind : uint8_t {
	setIntentChoice = 0,  ///< 改语义档（组切换 = 一次事务）
	setFeatureEnabled,    ///< 开关正交特性
	setNodeParam,         ///< 写节点参数（先类型/范围/生效档校验，失败不改 state）
};

/** 一条运行期编辑。 */
export struct RgGraphEdit {
	RgGraphEditKind kind = RgGraphEditKind::setIntentChoice;  ///< op
	std::string slot;    ///< setIntentChoice：语义槽 id
	std::string choice;  ///< setIntentChoice：语义档
	std::string feature; ///< setFeatureEnabled：正交特性 id
	bool enabled = false;///< setFeatureEnabled：目标状态
	std::string node;    ///< setNodeParam：schema.node（槽 id 或正交特性 id）
	std::string param;   ///< setNodeParam：参数名
	RgParamValue value;  ///< setNodeParam：新值
};

/**
 * 一个扩展要挂载的 plan 脚本声明：feature id → `data/plans/<file>`。
 * plan 由 app 的 LuaPlanProvider 装载（编译器不 import Lua）。
 */
export struct RgGraphExtensionPlanScript {
	std::string featureId;   ///< 实现/特性 id（plan 表键）
	std::string scriptFile;  ///< 相对 `data/plans/` 的脚本文件名
};

/**
 * 扩展自持词表（Stage 3，债-242）：Lua prelude 的运行期补充 + 执行器 compute state 校验面。
 * spans 指向扩展所有的静态数组（注册期上报，之后只读）；空 span = 该档无扩展词表。
 */
export struct RgGraphExtensionVocabulary {
	std::span<const std::string_view> names{};             ///< 附件/pass 名（rg.name 补充）
	std::span<const std::string_view> computePassStates{}; ///< compute pass state（rg.state/校验）
	std::span<const std::string_view> featureIds{};        ///< 特性 id（rg.feature 补充）
};

/**
 * 一个**中性图扩展**的显式注册描述符（typed struct + 窄函数指针；无全局构造自注册）。
 *
 * 图编译器只认识图与这些机制，不认识具体子系统；扩展（如训练）自持 feature 目录项、
 * 节点参数 schema、意图种子、资源登记、plan 脚本声明、词表与命名能力位。注册发生在启动期
 * `loadSubsystemConfigs` 之后、`prepareSceneGraphCapability` / `compileEarlyGraph` 之前。
 * 固定表序 = 注册序；重复 id 响亮失败（`std::runtime_error`）。
 */
export struct RgGraphExtensionDesc {
	std::string_view id;                          ///< 扩展唯一 id（重复注册拒绝）
	std::shared_ptr<const void> context;          ///< 扩展私有上下文（由扩展自己解释；引用计数保活）
	void (*addImplementations)(RgFeatureCatalog&, const void* context) = nullptr;
	void (*addNodeParamSchemas)(RgFeatureCatalog&, const void* context) = nullptr;
	void (*seedIntent)(RgGraphState&, const void* context) = nullptr;
	std::vector<RgGraphExtensionPlanScript> (*planScripts)(
		const void* context, const RuntimeConfig& runtime) = nullptr;
	void (*registerResources)(const void* context, std::array<uint32_t, 2> outputExtent,
		std::array<uint32_t, 2> renderExtent) = nullptr;
	RgGraphExtensionVocabulary (*vocabulary)(const void* context) = nullptr;
	std::string_view capabilityKey{};             ///< 非空 = 扩展声明一枚命名能力位
	bool (*capabilityAvailable)(const void* context) = nullptr;
	/// 无 provider/静态表接管时的结构化兜底 plan 函数（按 featureId 返回；空 = 不提供）。
	RgFeaturePlanFn (*planFunction)(std::string_view featureId, const void* context) = nullptr;
	/// 注册期挂钩：扩展登记自己的进程级查询表（如 view/recipe 目录；抛异常 = 注册回滚）。
	void (*onRegister)(const void* context) = nullptr;
	/// 清理期挂钩（测试隔离；与 onRegister 成对；逆序调用，异常不阻断清理）。
	void (*onUnregister)(const void* context) = nullptr;
	/**
	 * 外部 buffer 屏障规则回调（Stage 5，债-242）：扩展自持「图外 buffer 生产者 → 图内
	 * 首个 reader」的 `RgExternalBufferBarrier` 派生。装配层在 DI / 上采样参数两个内建规则
	 * 之后**按注册序**逐个调用非空回调并合并结果。
	 *
	 * 语义：返回空 vector = 本次不产屏障（门关/附件不在图里）；返回 `std::unexpected` =
	 * 结构化拒绝（屏障无锚点等，装配层原样返回，不吞不降级）。
	 */
	std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal> (*externalBufferBarriers)(
		const RgGraphDesc& desc, std::span<const std::string> activeFeatures,
		const void* context) = nullptr;
};

/**
 * 注册一个图扩展描述符（启动期显式调用；重复 id 抛 std::runtime_error）。
 * 推入描述符后依次调用 `onRegister`（失败则回滚本轮登记并重抛）与 `vocabulary`
 * 的 compute pass state 转发；注册表固定表序 = 注册序。
 * @param desc 扩展描述符（值拷贝；context 的 shared_ptr 随注册表保活）
 */
export void registerGraphExtension(RgGraphExtensionDesc desc);

/**
 * 清空图扩展注册表（测试隔离用；生产启动期不调用）。
 * 先按注册逆序调用各扩展的 `onUnregister`（单个异常被吞掉不阻断清理），再清空扩展表与
 * 扩展 compute pass state 词表。
 */
export void clearGraphExtensionsForTests();

/**
 * 当前已注册图扩展（注册序；只读）。
 * @return 扩展描述符视图
 */
export [[nodiscard]] std::span<const RgGraphExtensionDesc> graphExtensions();

/**
 * 收集所有已注册扩展当前要装载的 plan 脚本（按注册序/flatten）。
 * @param runtime 运行配置（扩展按 gate 决定是否声明脚本）
 * @return plan 脚本声明列表
 */
export [[nodiscard]] std::vector<RgGraphExtensionPlanScript> graphExtensionPlanScripts(
	const RuntimeConfig& runtime);

/**
 * 把所有已注册扩展的命名能力位写进能力快照（`capabilityAvailable` 决定值）。
 * @param capability 目标能力快照（就地更新）
 */
export void applyGraphExtensionCapabilities(RgCapability& capability);

/**
 * 收集已注册扩展声明的附件/pass 名（按注册序 flatten，供 Lua prelude 补 rg.name）。
 * @return 扩展名字词表
 */
export [[nodiscard]] std::vector<std::string_view> graphExtensionVocabularyNames();

/**
 * 收集已注册扩展声明的特性 id（按注册序 flatten，供 Lua prelude 补 rg.feature）。
 * @return 扩展特性 id 词表
 */
export [[nodiscard]] std::vector<std::string_view> graphExtensionVocabularyFeatureIds();

/**
 * 内建 deferred 预设的 S0 目录（语义槽 / 实现组 / 实现）。
 * `basePasses` / `baseAttachments` 留空：装配层在本次实际求值的 base desc 上调用
 * `fillCatalogBaseNames` 补填（不再从 C++ oracle 抄名单；单独用目录做解析的测试不依赖它们）。
 * @return 目录值（纯数据）
 */
export RgFeatureCatalog builtinFeatureCatalog();

/**
 * 从本次实际求值的 base 图声明补填目录的 base pass/附件名（清空后按声明序写入）。
 * 装配层在 base plan 求值成功、特性编译之前调用；provenance 的 base 归属吃这一份。
 * @param catalog 目标目录（就地改）
 * @param baseDesc 本次实际求值的 base 图（含 base plan 声明的 shadow 拓扑）
 */
export void fillCatalogBaseNames(RgFeatureCatalog& catalog, const RgGraphDesc& baseDesc);

/**
 * 节点参数 schema 的装配（S1b 第一版；定义在 :catalog_config）。
 *
 * 默认值从配置结构体的默认实例读（不抄数字：抄一次漂一次）；与 `builtinIntent` 同住一个
 * 分区，因为两者是同一件事的两面——配置里的值/默认值 ↔ 图状态里的参数。只由
 * `builtinFeatureCatalog` 调用；跨分区调用故在主接口声明。
 * @param catalog 目标目录（追加 `nodeParams`）
 */
export void addNodeParamSchemas(RgFeatureCatalog& catalog);

/**
 * S4a：按目录序收集所有实现的图外工作申报（`RgImplementationDesc::offGraphWork`）。
 * 🔴 不按 active 过滤：申报集要稳定，启用与否由 Renderer 现有门位数组表达（OffGraphWorkTable
 * 的既有语义）。下一批收口第 1 刀起 EVSSM 矩链已纳图，不再有引擎-owned 申报。
 * @param catalog 特性目录
 * @return 特性拥有的申报（阶段 1 起只剩 rtgi_tlas_refit 一项）
 */
export [[nodiscard]] std::vector<RgOffGraphWorkDecl> offGraphWorkDecls(
	const RgFeatureCatalog& catalog);

/**
 * 把已解析的 RuntimeConfig / ShadowConfig 折叠成**艺术意图**（不含实现 id）。
 * 配置层已是单一真相源；本函数只做“枚举 → 语义档”的映射，不做能力裁决。
 * @param runtime runtime.lua 解析结果
 * @param shadow shadow.lua 解析结果
 * @param diagnosticsPicking 进程级诊断门（不落盘；两枚 diagnostics.* 都按它置 enabled）
 * @param sceneHasTransmission 场景事实：任意 primitive 的 transmissionFactor > 0（P2b）。
 *        true = 正交特性 `material.transmission` 进意图（自动激活，无强制关门）；
 *        默认 false ⟹ 既有调用/测试语义不变、无透射场景不插 pass。
 * @param preset base 选路 key（`builtin_deferred` / `stylized/<name>`；来自 render_graph.lua 显式
 *        选路，默认 `builtin_deferred`）。扩展状态/backprop 由已注册的图扩展 seedIntent 注入。
 * @return 内建预设的持久意图
 */
export RgGraphState builtinIntent(const RuntimeConfig& runtime, const ShadowConfig& shadow,
	bool diagnosticsPicking = false, bool sceneHasTransmission = false,
	bool diagnosticsMaterialDebug = false, std::string preset = "builtin_deferred");

/**
 * 纯函数解析：语义档 + 能力 + 会话 override → 每个实现组选一个实现。
 * 同一 (state, catalog, capability, overrides) ⟹ 同一 report + 同一 stateHash。
 * **不降级语义档**：某个档无实现 = unavailable，不会偷偷换成另一个档。
 * @param state 艺术意图
 * @param catalog 特性目录
 * @param capability 设备/装配能力快照
 * @param overrides 会话 override（不落盘；可空）
 * @return 解析报告（含确定性 stateHash）
 */
export [[nodiscard]] RgResolutionReport resolve(const RgGraphState& state,
	const RgFeatureCatalog& catalog, const RgCapability& capability,
	std::span<const RgResolutionOverride> overrides = {});

/**
 * 语义槽的 effective choice：state 里没这条槽就用 `slot.defaultChoice`（resolver 与编辑器
 * 共用这一条；不要在调用点重写「查 state.intent，找不到取 default」的规则）。
 * 🔴 这条规则决定三件事：resolver 选哪个档、面板的 `nodeActive`（要不要写运行时镜像）、
 * 「这次有没有换档」（`rgNewlyUnavailableSlot` 拒不拒这笔编辑）。各写一份 = 编辑器按自己
 * 那套放行，随后 resolver 按另一套装配。
 * @param state 艺术意图
 * @param slot 语义槽（目录里的声明；调用方负责查到它）
 * @return 生效档名（state 里没有该槽、目录也没缺省 = 空串）
 */
export [[nodiscard]] std::string rgEffectiveChoice(const RgGraphState& state,
	const RgIntentSlot& slot);

/**
 * 应用一条运行期状态编辑（不重编译、不碰设备）。失败时 state 不变。
 * `reload` 档与“直接 enable 组替代项”在这里就拒绝，不留给渲染侧祈祷。
 * @param state 目标状态（失败时不改）
 * @param catalog 特性目录
 * @param edit 编辑 op
 * @return 结构化拒绝；`refused()` 为 false = 已应用
 */
export [[nodiscard]] RgRefusal applyGraphEdit(RgGraphState& state,
	const RgFeatureCatalog& catalog, const RgGraphEdit& edit);

/**
 * 一条节点参数值的**唯一校验面**（S5b-3 抽出，住 `:params`）：schema / 参数名 / 生效档 /
 * 类型 / 范围。`setNodeParamEdit` 与整份状态提交都调它——任何人想加一条判据只改这里，
 * 不会出现「delta 编辑拒了、整份状态放过」的第二份校验。
 * @param catalog 特性目录（schema 的唯一来源）
 * @param node schema.node（语义槽 id 或正交特性 id）
 * @param param 参数名
 * @param value 待写入的值
 * @param ignoreEffect 跳过生效档检查（整份状态校验用：reload 参数原样带过来不算编辑，
 *   变化与否由 service 的效果门裁决；单条 setNodeParam 仍用默认值 false）
 * @return 拒绝；none = 合法（调用方随后落值）
 */
export [[nodiscard]] RgRefusal validateNodeParam(const RgFeatureCatalog& catalog,
	std::string_view node, std::string_view param, const RgParamValue& value,
	bool ignoreEffect = false);

/**
 * `setNodeParam` 的实现（S1b，住 `:params` 分区）；`applyGraphEdit` 的 switch 只做转发。
 * 先全量校验（schema / 类型 / 范围 / 生效档），全部通过后才创建槽/正交条目并写值。
 * @param state 目标状态（失败时不改）
 * @param catalog 特性目录
 * @param edit setNodeParam 编辑
 * @return 结构化拒绝；`refused()` 为 false = 已写入
 */
export [[nodiscard]] RgRefusal setNodeParamEdit(RgGraphState& state,
	const RgFeatureCatalog& catalog, const RgGraphEdit& edit);

/**
 * 读一个节点参数的当前值（S1b）：有存值取存值，否则返回 schema 默认值；未知参数 = nullopt。
 * @param state 艺术意图
 * @param schema 参数 schema
 * @param param 参数名
 * @return 参数值；nullopt = 不在 schema 里
 */
export [[nodiscard]] std::optional<RgParamValue> nodeParamValue(const RgGraphState& state,
	const RgNodeParamSchema& schema, std::string_view param);

/**
 * state 里**显式存过**的节点参数（不取 schema 默认值；未存过 = nullptr）。
 * 🔴 与 `nodeParamValue` 是两件事：后者回落 schema 默认值（面板显示生效值），前者只回答
 * 「state 里有没有这条」。编辑器写 hot 镜像时**必须**用本函数——补默认值会让一次无关提交
 * 把 `di_point.ao.strength` 悄悄改回 0.0（提交成功但画面变了）。
 * @param state 艺术意图
 * @param schema 参数 schema（`slot` 非空 → 查语义槽，否则查正交实现）
 * @return 存值容器；nullptr = state 里没有这个宿主
 */
export [[nodiscard]] const std::vector<RgParamValue>* rgStoredParams(
	const RgGraphState& state, const RgNodeParamSchema& schema);

/**
 * 生效集 + 第一条非法选择（S3c）：只看「目录存在 + 能力齐 + requiresFeatures 全在已满足集」。
 * 🔴 前置按已满足集迭代到不动点；环 = 永不满足（不假装生效）。顺序 = 候选序（组解析序 +
 * 状态序），与满足先后无关。`resolve` 算一次写进 `RgResolutionReport`，后面所有消费者共享。
 */
export struct RgFeatureActivation {
	std::vector<std::string> active;  ///< 满足前置闭包后的生效 id（组实现 + 正交）
	RgRefusal refusal;                ///< 第一条 enabled 但能力/前置不满足的拒绝（none = 合法）
};

/**
 * 算生效集与第一条非法正交选择（纯函数；`resolve` 在组解析后调一次）。
 * @param state 艺术意图
 * @param catalog 特性目录
 * @param capability 能力快照
 * @param report 组解析报告（只读 resolutions）
 * @return 生效闭包 + 拒绝
 */
export [[nodiscard]] RgFeatureActivation computeFeatureActivation(
	const RgGraphState& state, const RgFeatureCatalog& catalog,
	const RgCapability& capability, const RgResolutionReport& report);

/**
 * 某实现不可用时的**唯一原因**口径：缺能力优先（anchor = capabilityKeyName），其次缺前置
 * （anchor = 第一个不满足的 required id）。resolver / 报告 / 生效集共用，不各写一套。
 * @param impl 实现描述
 * @param capability 能力快照
 * @param required 第一个不满足的前置 id（空串 = 前置全满足）
 * @return 结构化拒绝
 */
export [[nodiscard]] RgRefusal featureRefusalFor(const RgImplementationDesc& impl,
	const RgCapability& capability, std::string_view required);

/**
 * 当前生效特性 id（S3c 起只读 `report.activeFeatures`；不再按 enabled 现算）。
 * 🔴 单一来源：resolver 的前置/拒绝判定与 `RgPlanInput::activeFeatures` 吃同一份口径。
 * @param state 艺术意图（签名保留，内容忽略）
 * @param report 解析报告
 * @return 生效 id（组序 + 状态序，确定）
 */
export [[nodiscard]] std::vector<std::string> activeFeatureIds(const RgGraphState& state,
	const RgResolutionReport& report);

/**
 * S3d：从 `shadow.quality` 的解析结果取装配变体 `RgImplementationDesc::shadowMode`。
 * 🔴 未 resolved / 实现不在目录 / 目录没声明变体 = nullopt（启动期拒绝，不静默换档）。
 * @param catalog 特性目录
 * @param report 解析报告
 * @return 装配应使用的 ShadowMode；nullopt = 解析链不完整
 */
export [[nodiscard]] std::optional<ShadowMode> shadowModeOfResolution(
	const RgFeatureCatalog& catalog, const RgResolutionReport& report);

/**
 * 生成特性报告（每个实现 + 正交特性的 active/inactive/unavailable）。
 * @param catalog 特性目录
 * @param state 艺术意图
 * @param capability 能力快照（正交特性的能力前置要在这里判）
 * @param report 解析报告
 * @return 面板/日志可读的报告
 */
export [[nodiscard]] RgFeatureReport buildFeatureReport(const RgFeatureCatalog& catalog,
	const RgGraphState& state, const RgCapability& capability,
	const RgResolutionReport& report);

/**
 * 给编译前的图声明打归属：每个 pass / 附件必须是 base 或某枚生效特性。
 * 精确名字优先；legacy 实现按最长前缀匹配（S0 的 RTGI 链）。
 * 前提：desc 已按 `resolve` 的生效集装饰——不可用特性不会落图（落图路径会在启动期拒）。
 * @param desc 当前工作图（base + 已落图的装饰）
 * @param catalog 特性目录
 * @param state 艺术意图
 * @param report 解析报告
 * @return 归属表（unknown = 有路径绕过特性层）
 */
export [[nodiscard]] RgProvenance buildProvenance(const RgGraphDesc& desc,
	const RgFeatureCatalog& catalog, const RgGraphState& state,
	const RgResolutionReport& report);

/**
 * 确定性状态哈希（FNV-1a 64 位，16 位十六进制）。输入按目录序/能力键序规范化，
 * 与 state 里的向量顺序无关；同一进程/跨进程同输入同哈希。
 * @param state 艺术意图
 * @param capability 能力快照
 * @param report 解析结果（本函数忽略其 stateHash 字段）
 * @return 16 位十六进制串
 */
export [[nodiscard]] std::string rgStateHash(const RgGraphState& state,
	const RgCapability& capability, const RgResolutionReport& report);

/**
 * canonical string → FNV-1a 64 → 16 位小写十六进制（`rgStateHash` 与活动图/附件表摘要的
 * 唯一实现；字段用 `rgAppendCanonicalField` 拼）。
 * 🔴 输出是 RPC 面（`generated/rpc_schema.md` 的 stateHash / activeGraphHash /
 * attachmentTableHash）：任何改动必须保持 16 位 hex 逐位不变。`tests/test_editor_channel.cppm`
 * 与 `tests/test_compute_bindings.cppm` 里各有一份**测试侧独立实现**的 FNV，那是兜底锚，
 * 不要拿它们改成转调本函数（共享实现就失去第三方意义）。
 * @param canonical 已规范化的哈希输入
 * @return 16 位小写十六进制串
 */
export [[nodiscard]] std::string rgCanonicalHash(std::string_view canonical);

/**
 * canonical 串的长度前缀字段（`len:value;`）：避免相邻字段拼接歧义（"ab" + "c" 与 "a" + "bc"
 * 的字节不同）。所有 canonical 输入只用这一份拼法。
 * @param out 目标 canonical 串（追加）
 * @param value 字段值
 */
export void rgAppendCanonicalField(std::string& out, std::string_view value);

/**
 * 能力键的可读名（报错归因用；穷尽 switch，加键必须编译不过）。
 * @param key 能力键
 * @return 与枚举一一对应的字符串
 */
export std::string_view capabilityKeyName(RgCapabilityKey key);

/**
 * 常驻资源键的可读名（报错归因用；穷尽 switch，加键必须编译不过）。
 * @param key 常驻键
 * @return 与枚举一一对应的字符串
 */
export std::string_view residencyKeyName(RgResidencyKey key);

/**
 * 候选实现缺的第一项常驻资源（全齐 = nullopt）。
 * @param impl 实现描述
 * @param residency 本次装配快照
 * @return 缺的第一项；nullopt = 齐备
 */
export [[nodiscard]] std::optional<RgResidencyKey> missingResidency(
	const RgImplementationDesc& impl, const RgResidency& residency);

/**
 * 候选实现缺的第一项能力名（内置键或扩展命名键；全齐 = nullopt）。
 * @param impl 实现描述
 * @param capability 能力快照
 * @return 缺的第一项能力名；nullopt = 可用
 */
export [[nodiscard]] std::optional<std::string> missingCapabilityName(
	const RgImplementationDesc& impl, const RgCapability& capability);

/**
 * 切换代价档的可读名（日志/报错共用）。
 * @param cost 档位
 * @return 与枚举一一对应的字符串
 */
export std::string_view switchCostName(RgSwitchCost cost);

/**
 * 拒绝码的可读名（日志/报错共用）。
 * @param code 拒绝码
 * @return 与枚举一一对应的字符串
 */
export std::string_view refusalCodeName(RgRefusalCode code);

/**
 * 特性状态的可读名（日志/报错共用）。
 * @param status 状态
 * @return 与枚举一一对应的字符串
 */
export std::string_view featureStatusName(RgFeatureStatus status);

}  // namespace Knodax