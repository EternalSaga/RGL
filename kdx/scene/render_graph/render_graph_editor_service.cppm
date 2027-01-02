export module render_graph_editor_service;

import kdxstd;
import render_graph;            // RgGraphDesc（diff 的名字序来源）
import render_graph_features;   // 状态 / 目录 / 解析 / 编辑 / RgRefusal
import render_graph_assembly;   // RgGraphAssemblyContext / RgGraphAssemblyResult

// 图编辑服务：**只读面 + 线程安全队列 + trial/commit（内核无历史）**。
//
// ## 缝 = 生命周期阶段 + 副作用边界
// 本模块只做 CPU 值操作：读面吐快照（调用方拿不到内部 state 的写权限），submit 只入队，
// drain（渲染线程/测试的单消费者）把一条 edit 在**副本**上试算并写结果。trial 全程不碰
// committed；commit 用 sink 把试算好的图交给唯一写者（Renderer），**只有 sink 成功**才
// 替换 committed 快照并 revision+1。任何失败/拒绝/取消都是零成员改动。
//
// **不做 undo/redo**：service 只保留当前一份 committed 快照，没有历史栈；编辑器撤销 =
// 把上一份 RgGraphState 再提交一次（一次新 commit，不是内核反向补丁，设计 §5.5）。
// 内核不认 Renderer / 设备 / HTTP / JSON；RPC 只是这些接口的薄适配器（讨论稿 §4.12.7）。

namespace Knodax {

/** 提交凭证（0 = 队列满；有效 ticket 从 1 起）。 */
export struct RgEditTicket {
	uint64_t id = 0;
};

/** 一条 edit 的执行方式：trial = 只试算；commit = 验过之后交给 sink 换图。 */
export enum class RgEditMode : uint8_t { trial, commit };

/**
 * 跨线程读的种类（S5b-3）：与编辑共用一条 FIFO，drain 在 owner 线程拷值进结果表。
 * 三个直接读面是 owner-thread-only；任意线程想读就 submitRead + pollX。
 */
export enum class RgGraphReadKind : uint8_t { catalog, state, resolution };

/** 读命令凭证（与 edit ticket 共用计数器，各查各的结果表；0 = 队列满）。 */
export struct RgReadTicket {
	uint64_t id = 0;
};

/**
 * commit 交给写者的一次性载荷（渲染线程调用 sink）。
 * `graph` 是已经编译、已经过 service 侧常驻门的新图；`desc` 是它的同源声明（拷贝一份给
 * 写者核对/持有），`state` 是本 edit 试算用的意图。载荷交给 sink 即转移所有权。
 */
export struct RgGraphCommitRequest {
	RgGraphDesc desc;
	CompiledRenderGraph graph;  // move-only 语义（sink 收 &&）
	RgGraphState state;
};

/**
 * commit 的唯一写出点（服务持有，渲染线程 drain 里调用）。空 sink = 只读/测试装配，
 * commit 会返回 `notCommittable` 而不改任何状态。返回 none = 成功；否则整笔失败。
 * @note 契约：sink 必须**先完成全部可失败检查再换图**；失败时旧图/附件表/相位表不变。
 */
export using RgGraphCommitSink = std::function<RgRefusal(RgGraphCommitRequest&&)>;

/**
 * 一次成功 commit 写进运行时镜像的一条 hot 参数（S5 参数面）。
 * `node` = 目录 schema.node；`value` 是**生效值**（状态没写过时取 schema 默认值）。
 */
export struct RgNodeParamAssignment {
	std::string node;
	RgParamValue value;
};

/**
 * hot 镜像的写出点。**只在 commit 成功后调用，trial 永不调用**；每次调用携带本次试算里
 * active 节点中 state 显式存在的全部 hot 参数（不是只带变化的那几条，也不补 schema 默认值）。
 * 空 sink = 只读/测试装配；若确有 hot 参数要写而 sink 为空，commit 直接失败（不许静默不写）。
 */
export using RgNodeParamSink = std::function<void(std::span<const RgNodeParamAssignment>)>;

/**
 * 只读状态快照。字段都有消费者：stateHash 给 undo/trial 对账，revision 给 commit 递增，
 * pendingEdits + dirty 给队列满/在途判定，lastTrialNs 给性能读数，两个 Count 给面板图规模。
 */
export struct RgGraphSnapshot {
	std::string stateHash;
	uint32_t revision = 0;       ///< 提交修订号（trial 不增加；本刀恒 1）
	uint32_t pendingEdits = 0;   ///< 队列中未 drain 的条数
	uint64_t lastTrialNs = 0;    ///< 最近一次 trial 的 CPU 耗时
	size_t passCount = 0;        ///< 基线图 pass 数
	size_t attachmentCount = 0;  ///< 基线图附件数
	bool dirty = false;          ///< pendingEdits > 0
	/** committed 基线图的摘要（现算自 committedDesc，不是抄状态报告的第二份副本）。 */
	std::string activeGraphHash;      ///< rgActiveGraphHash(committedDesc)
	std::string attachmentTableHash;  ///< rgAttachmentTableHash(committedDesc)
};

/** 进程/线程级只读目录面（面板检视器用；不暴露内部可变对象）。 */
export struct RgGraphCatalogView {
	RgFeatureCatalog catalog;
	RgCapability capability;
	/** 本次装配真正建好的常驻资源（不是现算的假快照；S5b 第一刀）。 */
	RgResidency residency;
};

/** 艺术意图面：**不含实现 id**（实现名只在解析报告里）。 */
export struct RgGraphStateView {
	RgGraphState state;
	std::vector<RgResolutionOverride> overrides;
	RgGraphSnapshot snapshot;
};

/** 解析面：报表 + 归属 + 同一份快照。 */
export struct RgResolutionView {
	RgResolutionReport resolution;
	RgFeatureReport report;
	RgProvenance provenance;
	RgGraphSnapshot snapshot;
};

/** 一条输入附件被改道：index = 输入列表下标，before/after = 输入附件名。 */
export struct RgRedirectChange {
	std::string pass;
	uint32_t index = 0;
	std::string before;
	std::string after;
};

/** 一条同名输出附件的 storeOp 变化；before/after = 可读名（store / dontCare）。 */
export struct RgStoreOpChange {
	std::string pass;
	std::string attachment;
	std::string before;
	std::string after;
};

/** 一个同名附件的 reserved 占位变化。 */
export struct RgReservedChange {
	std::string attachment;
	bool before = false;
	bool after = false;
};

/**
 * trial 相对基线的按序差（不抄图；pass 按执行序、附件按 slot 序）。
 * 名字序差覆盖增删；三段变化只比两侧都存在的对象，长度差不算 redirect。
 */
export struct RgGraphDiff {
	std::vector<std::string> appearedPasses;
	std::vector<std::string> disappearedPasses;
	std::vector<std::string> appearedAttachments;
	std::vector<std::string> disappearedAttachments;
	std::vector<RgRedirectChange> redirectChanges;
	std::vector<RgStoreOpChange> storeOpChanges;
	std::vector<RgReservedChange> reservedChanges;
	std::string stateHashBefore;
	std::string stateHashAfter;
	std::string activeGraphHashBefore;
	std::string activeGraphHashAfter;
	std::string attachmentTableHashBefore;
	std::string attachmentTableHashAfter;
};

/**
 * 活动图的确定性摘要（FNV-1a 64，16 位十六进制小写）。按 pass 执行序规范化，喂
 * name / kind / state / entryState / drawSource / viewport 四项 / outputs + inputs 的
 * attachment+usage+loadOp+storeOp。含 entryState：软影档切换只改它，漏掉 = 摘要看不见。
 * @note RgGraphDesc 不携带 patch 列表（RgStoreOpPatch 只挂在 RgPassDeclaration 上，落图后
 *   只剩附件引用上的 storeOp）；补丁的最终效果已在 outputs/inputs 的 storeOp 里逐条吃进。
 */
export [[nodiscard]] std::string rgActiveGraphHash(const RgGraphDesc& desc);

/**
 * 附件表的确定性摘要（口径同 rgActiveGraphHash）。按附件 slot 序，喂 name / kind / format /
 * extent 两项 / extentScale / history / storageImage / reserved / resident / mipLevels / usage /
 * descriptorCount / extentBase / 每项描述符的 mipLevel+mipCount+type+layout。reserved 占位变化 = 表变。
 */
export [[nodiscard]] std::string rgAttachmentTableHash(const RgGraphDesc& desc);

/**
 * 两张图的按序差：名字增删 + redirect / storeOp / reserved 三段 + 图与附件表四个摘要。
 * @param before/after 两侧 desc（都是终图形态）
 * @param stateHashBefore/After 状态报告哈希（由调用方给，不从 desc 现算）
 */
export [[nodiscard]] RgGraphDiff rgDiffGraphs(const RgGraphDesc& before, const RgGraphDesc& after,
	std::string_view stateHashBefore, std::string_view stateHashAfter);

// ── 参数面（:params 实现分区的对外声明；实现在 render_graph_editor_service_params.cppm）──
/** delta `setNodeParam` 的 device/reload 效果门（apply 之后、resolve 之前）。 */
export [[nodiscard]] RgRefusal rgGateDeltaParamEffect(const RgFeatureCatalog& catalog,
	const RgGraphEdit& edit);
/** 整份状态的效果门：只查值变了的 reload/device 参数。 */
export [[nodiscard]] RgRefusal rgGateStateParamEffects(const RgFeatureCatalog& catalog,
	const RgGraphState& desired, const RgGraphState& committed);
/** 实现门：本次新解析出来的实现是否 runtimeEditable / 非 reload。 */
export [[nodiscard]] RgRefusal rgGateImplementationEditable(const RgFeatureCatalog& catalog,
	const RgResolutionReport& trial, const RgResolutionReport& committed);
/**
 * 成功 commit 后写镜像的 hot 赋值：active 节点中 state **显式存在**的参数（不补默认值；
 * state 目前是稀疏的，缺席者以镜像/启动配置为准）。
 */
export [[nodiscard]] std::vector<RgNodeParamAssignment> rgCollectHotAssignments(
	const RgFeatureCatalog& catalog, const RgGraphState& state,
	const RgResolutionReport& report);

/** 一条 trial 的结果（poll 逐 ticket 消费一次）。 */
export struct RgEditResult {
	RgEditTicket ticket;
	bool applied = false;     ///< 状态编辑本身是否成功
	bool executable = false;  ///< 试算（及 commit 的写者检查）是否成功
	/** 只有 commit 成功（含无变化提交）为真；trial 恒 false。 */
	bool committed = false;
	RgRefusal refusal;        ///< 编辑或组装拒绝（成功时 none）；停机取消仍为 none
	/** 停机时未执行（`cancelPending` 结算）：取消不是**图**的语义拒绝，`refusal` 保持 none。 */
	bool cancelled = false;
	RgGraphDiff diff;         ///< 失败/取消时四个数组空、hash 不变
	RgResolutionReport resolution;
	RgFeatureReport report;
	RgProvenance provenance;
	RgGraphSnapshot snapshot;  ///< **committed** 快照（trial 不改它）
	uint64_t trialNs = 0;
};

/**
 * 图编辑服务；单实例即可。启动路径用 `RgGraphServiceSeed` 构造（**不重跑组装**）；
 * 测试/便利路径保留"自己 assemble 一次"的构造。**S5b-3 并发模型 = 单所有者**：构造线程即
 * owner；committed 族（state/desc/resolution/report/provenance/overrides）只在 owner 线程读写、
 * 不再为它们加锁。`catalog/state/resolution` 变成 owner-thread-only（非 owner 抛 logic_error）；
 * `submit/submitRead/submitState/poll*` 任意线程，只碰由 queueMutex 保护的队列与结果表；
 * `drain` 只由 owner 线程跑（渲染线程/测试），读命令也在那里拷值——所以读回复天然自洽。
 */
export class RgGraphEditorService {
   public:
	/** 队列容量（满时 submit 返回 nullopt；RPC 409 留给后面的适配层）。 */
	static constexpr size_t kQueueCapacity = 64;

	/**
	 * 启动路径专用：只搬 seed 的七枚值，**不组装、不读设备/配置**。
	 * 这些值必须出自启动那一次 `assembleGraph`（见 `RgGraphServiceSeed` 的两条纪律）；
	 * `residency` 是同一次组装的常驻快照，额外补了应用侧在烘焙后才知的事实。
	 */
	explicit RgGraphEditorService(RgGraphServiceSeed seed, RgGraphCommitSink sink = {},
		RgNodeParamSink paramSink = {});

	/**
	 * 测试/便利构造：构造期 assembleGraph 一次作为启动基线；拒绝即抛。
	 * @param context 纯值输入快照
	 * @param initial 启动意图（builtinIntent 产物）
	 * @param overrides 会话 override（不落盘）
	 * @param sink commit 写出点；空 = 只读/测试装配（commit 返回 notCommittable）
	 * @param paramSink hot 镜像写出点；空 = 只读/测试装配（有 hot 参数要写时 commit 拒绝）
	 */
	explicit RgGraphEditorService(RgGraphAssemblyContext context, RgGraphState initial,
		std::vector<RgResolutionOverride> overrides = {}, RgGraphCommitSink sink = {},
		RgNodeParamSink paramSink = {});

	/**
	 * 三个直接读面：**owner-thread-only**（构造线程；通常是渲染线程）。非 owner 调用抛
	 * `std::logic_error`，消息点明跨线程读请走 submitRead/pollRead。这不是 debug assert，
	 * 而是一次 thread-id 比较的 always-on 守卫。
	 */
	[[nodiscard]] RgGraphCatalogView catalog() const;
	/** @return 艺术意图 + committed override + 快照（不含实现 id）；owner-only。 */
	[[nodiscard]] RgGraphStateView state() const;
	/** @return committed 解析 + 报告 + 归属 + 同一份快照；owner-only。 */
	[[nodiscard]] RgResolutionView resolution() const;

	/**
	 * 只入队，绝不碰状态；满队列返回 nullopt。默认 trial = 现调用点零改动。
	 * @param expectedRevision 可选 baseRevision；**只在 drain 执行时**与 currentRevision 比，
	 *   入队时不查（同一 tick 两条相同 base 的提交必须一成一拒，见 §7.9）。
	 */
	[[nodiscard]] std::optional<RgEditTicket> submit(RgGraphEdit edit,
		RgEditMode mode = RgEditMode::trial,
		std::optional<uint32_t> expectedRevision = std::nullopt);

	/**
	 * 整份期望状态（S5b-3，不是 delta）：trial/commit 共用与单条 edit 完全相同的前段
	 * （校验 → resolve → 常驻门 → 组装 → diff）与同一队列、同一 owner 写者。
	 * `overrides` 随本次操作走；commit 成功才成为 committed overrides。
	 * @param expectedRevision 可选 baseRevision；语义同 `submit`：drain 时裁决，不提前拒。
	 *   HTTP 层的 409 由它映射，kdxscene 不认识 baseRevision 的 HTTP 语义。
	 */
	[[nodiscard]] std::optional<RgEditTicket> submitState(RgGraphState desired,
		std::vector<RgResolutionOverride> overrides = {}, RgEditMode mode = RgEditMode::trial,
		std::optional<uint32_t> expectedRevision = std::nullopt);

	/** 跨线程读：任意线程只入队；与编辑共用 FIFO 与容量；满 = nullopt。 */
	[[nodiscard]] std::optional<RgReadTicket> submitRead(RgGraphReadKind kind);

	/** 消费一条读结果（任意线程，同 ticket 二次 poll = nullopt；停机未执行也 = nullopt）。 */
	[[nodiscard]] std::optional<RgGraphCatalogView> pollCatalog(RgReadTicket ticket);
	/** @return 状态视图；未执行 / 已消费 / 错类型均 nullopt。 */
	[[nodiscard]] std::optional<RgGraphStateView> pollState(RgReadTicket ticket);
	/** @return 解析视图；未执行 / 已消费 / 错类型均 nullopt。 */
	[[nodiscard]] std::optional<RgResolutionView> pollResolution(RgReadTicket ticket);

	/** 消费一条 edit 结果（同 ticket 二次 poll = nullopt）。 */
	[[nodiscard]] std::optional<RgEditResult> poll(RgEditTicket ticket);

	/** FIFO drain：逐条试算；trial 不改 committed，commit 成功才替换并 revision+1。 */
	void drain();

	/**
	 * 停机收口：把队列里尚未 drain 的 ticket 全部结算成 `cancelled=true, applied=false,
	 * executable=false`（四数组空、两 hash = 基线、`refusal` 保持 none、`trialNs=0`），结果进
	 * 结果表供 poll 每 ticket 取一次。锁内完成、不调用组装。
	 * @note 停机收口只在渲染线程/停机路径调用；与 `drain` 并发时，已从队列弹出的那一条
	 *   仍会照常完成（取消只覆盖“还没开始执行”的）。排队的**读**不进结果表：poll 返回
	 *   nullopt 就是它的终态（没有“读被取消”这种语义结果）。
	 * @return 取消的 edit ticket 数（0 = 没有排队编辑）
	 */
	size_t cancelPending();

   private:
	struct QueuedCommand;  // 下面定义：队列元素同时承载 delta / 整份状态 / 读命令

	/** 构造线程；committed 族与直接读面只属于它。 */
	std::thread::id ownerThread;

	/** 非 owner 线程碰直接读面/drain 时抛；always-on，一次 thread-id 比较。 */
	void requireOwner(std::string_view method) const;

	/** @return 当前 committed 快照（锁内读 pending / lastTrialNs；committed 族只在 owner 读）。 */
	[[nodiscard]] RgGraphSnapshot snapshot() const;

	/**
	 * 已持锁时填一份快照：两处回包（`/state` 与停机 cancel）共用同一份字段清单，
	 * `RgGraphSnapshot` 加字段不会再只补一侧。
	 * 🔴 调用方必须已持 `queueMutex`：本函数只读 committed 族与队列长度，自己不加锁。
	 * @param stateHash 调用方现算的那一枚（`snapshot()` = committed 报告的 stateHash；
	 *   `cancelPending()` = 同值的 baselineHash，复用它已算好的，不重算第二遍）
	 * @param pendingEdits 回包要报的排队条数（`snapshot()` = 队列长度；`cancelPending()` = 0，
	 *   队列马上就被清空；`dirty` 由它派生，两侧同一条规则）
	 */
	[[nodiscard]] RgGraphSnapshot makeSnapshotLocked(std::string_view stateHash,
		uint32_t pendingEdits) const;

	/** drain 中执行一条读命令：调内部读面拷值（owner 线程）→ 对应结果表（锁内）。 */
	void executeRead(uint64_t id, RgGraphReadKind kind);

	/**
	 * 一条操作的前段试算（全在副本上，committed 不变）：delta 应用或整份状态校验/接管 →
	 * resolve → 常驻门 → assemble → diff。缝 = 生命周期阶段：前段只回答「能不能试算出一张图」，
	 * drain 负责结果封装与 trial/commit 分流；两段失败形态不同（前段错=图不行，后段错=写者不行）。
	 * @param overrides 本次操作的**effective** overrides：delta = committedOverrides（owner
	 *   读），整份状态 = 随操作带来的那一份。两条路都只在这里选一次，入队线程不碰 committed。
	 * @return true = 试算成功（result.executable/diff 已填）；false = 已填拒绝与基线 diff
	 */
	bool trialEdit(const QueuedCommand& command, std::span<const RgResolutionOverride> overrides,
		RgGraphState& trialState, RgGraphAssemblyResult& trial, RgEditResult& result);

	/**
	 * commit 分支的写者调用与收口（drain 的 liveliness 之外，不持锁、单消费者）。
	 * 无变化提交不调 sink、不增 revision；sink 成功才替换 committed 快照并 revision+1；
	 * 无 sink / sink 拒绝时整笔零改动、diff 回填基线。
	 * @param overrides 本次操作的 override：成功时（含无变化提交）成为 committedOverrides；
	 *   图没变但会话选择变了也要记下，否则读面会回显旧 override。
	 * @return true = 提交成功（含无变化提交）
	 */
	bool commitTrial(const RgGraphState& trialState,
		std::span<const RgResolutionOverride> overrides, RgGraphAssemblyResult trial,
		RgEditResult& result);

	RgGraphAssemblyContext assemblyContext;
	RgGraphState committedState;
	// 基线只需图、报告、归属与两个计数（trial 不替换）；不再持有整张编译图。
	RgGraphDesc committedDesc;              ///< 基线图声明（终图形态，含 reserved）
	RgResolutionReport committedResolution; ///< 启动形态解析报告（stateHash 的输入）
	RgFeatureReport committedReport;        ///< 启动形态特性报告
	RgProvenance committedProvenance;       ///< 启动形态归属
	/** 本次装配已建好的常驻资源——trial 门的只读真相源（trial 不释放资源，commit 才查旧侧）。 */
	RgResidency committedResidency;
	/** 会话 override 的 committed 那一份（S5b-3）：只在 owner 线程随 commit 成功替换。 */
	std::vector<RgResolutionOverride> committedOverrides;

	/**
	 * 一条队列元素 = 凭证 + 操作类型 + 载荷。delta / 整份状态 / 读命令共用一条 FIFO：
	 * 跨类型顺序就是可见顺序（读排在 commit 后必然看到新版本），cancelPending 三种都覆盖。
	 */
	struct QueuedCommand {
		uint64_t id = 0;
		enum class Kind : uint8_t { edit, state, read } kind = Kind::edit;
		RgGraphEdit edit;                          ///< Kind::edit
		RgGraphState desired;                      ///< Kind::state
		std::vector<RgResolutionOverride> overrides;  ///< Kind::state（本次操作随行）
		RgEditMode mode = RgEditMode::trial;       ///< edit / state
		/** 队列元素带 baseRevision：**执行时**才比，入队线程不读 committed（S5b-4）。 */
		std::optional<uint32_t> expectedRevision{};
		RgGraphReadKind readKind = RgGraphReadKind::state;  ///< Kind::read
	};

	/** 只保护队列 / 四张结果表 / ticket 计数器 / pending 与 lastTrialNs；不保护 committed 族。 */
	mutable std::mutex queueMutex;
	std::deque<QueuedCommand> commandQueue;
	std::map<uint64_t, RgEditResult> editResults;
	std::map<uint64_t, RgGraphCatalogView> catalogResults;
	std::map<uint64_t, RgGraphStateView> stateResults;
	std::map<uint64_t, RgResolutionView> resolutionResults;
	RgGraphCommitSink commitSink;         ///< 空 = 不可提交（只读/测试装配）
	RgNodeParamSink paramSink;            ///< 空 = 不可写镜像（只读/测试装配）
	uint64_t ticketCounter = 1;           ///< edit 与 read 共用，id 全局唯一
	uint64_t lastTrialNs = 0;
	uint32_t currentRevision = 1;  ///< 启动形态即第 1 版；trial 不动，S5b commit 才递增
};

}  // namespace Knodax
