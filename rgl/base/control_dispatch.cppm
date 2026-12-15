export module control_dispatch;

import rlstd;

/**
 * control_dispatch —— 控制请求的**纯裁决内核**（rlbase：零 SDL / 零 wx / 零 ECS / 零 GPU 类型）。
 *
 * 设计稿 = docs/控制入口与wx协议_设计.md §1.1、§2.2 第 7 条、§4.2、§5 第 0 段、§6.2。
 *
 * ## 这条缝是什么
 *
 * 所有控制请求（设备输入归一后的动作、wx 面板意图/命令、控制器对相机/渲染参数/叠加层的写入）
 * 在进入下游 lane 之前先经过这里，拿到一份**带路由与处置的凭据** `Routed<T>`。下游 lane 的提交
 * 入口只接受 `Routed<T>`：凭据没有公开构造，签发入口要求一枚外部拿不到的私有印章，所以
 * “必须经过 dispatcher”是类型约束，不是注释。dispatcher 本身不搬数据——它只对请求的**元数据**
 * （来源/目标/owner/连续性/重要度/合并键）做裁决，业务值始终留在一枚随凭据移动的 payload 里。
 *
 * ## 三层裁决（顺序即语义，不拉成一张全局数字表）
 *
 * 0. **owner/模式一致性（第零层）**：`ControlRequest::owner.mode` 必须等于 dispatcher 的当前
 *    模式，否则 `Refuse`。唯一豁免 = **外壳的模式生命周期命令**（`Shell` 来源 +
 *    `ModeLifecycle` 目标）：外壳是模式宿主，它提交命令时 owner 是外壳自己，不属于当前模式。
 *    其余来源标 `modeLifecycle` 不能绕过这一层。
 * 1. **模式门（权限，不是优先级）**：当前模式决定“有没有资格进入”。
 *    **逃生命令**（`Shell` + `ModeLifecycle` + `modeLifecycle = true`）不受模式门屏蔽：
 *    试玩模式里也必须能回编辑器。反过来：只有外壳来源能发 `ModeLifecycle`，外壳来源也只能发它。
 *    试玩模式拒绝编辑器写控制（`Refuse`，不是伪装成 `Drop`）；编辑器模式不激活试玩游戏设计
 *    控制器。模式生命周期命令（停止试玩、保存、切模式）是外壳/会话命令，用
 *    `ControlRequest::modeLifecycle` 标出，不受此门屏蔽。
 * 2. **来源权威**（同一模式内）：按 `kSourceRanks`（control_dispatch_impl.cppm）比较来源层。
 *    编辑器模式 编辑器控制 > SDL3 视口相机；UI 来源 ImGuiOverlay > WxPanel；试玩模式
 *    GameDesign 高于一切（含 ImGui 调试）。重要度**不能**翻越来源层。
 * 3. **目标域内重要度**：只对**同一目标域、同一 channel** 比较 `ControlRequest::importance`。
 *    不同目标域各有各的占用表，永不互相比较；同帧同 `coalesceKey` 的连续量只保留最新 revision。
 *
 * ## 四种处置
 *
 * - `Accept`：进入 lane。
 * - `Coalesce`：同帧同键的旧值由本次覆盖（lane 只执行最新值，revision 记账）。
 * - `Drop`：合法请求但被更高优先级遮挡（必须有原因，计入统计）。
 * - `Refuse`：请求不能进入（模式门 / owner 冲突 / 不可丢弃请求输掉优先级）。
 *   🔴 编辑命令与按下沿等**不可丢弃**请求永远不会 `Drop`：`mustDeliver` 由目标域语义、
 *   连续性和 `droppable` 三处结构判定，调用方误填 `droppable = true` 也救不回来；冲突时
 *   只能 `Refuse` 并点名原因。
 *
 * ## 状态边界（只裁决，不搬运）
 *
 * 只持：当前模式、owner 声明表、编译期策略表、合并键最新 revision、决策统计与原因。
 * **不持 payload 缓冲、不复制业务值**：值随 `Routed<T>` 移动进 lane，dispatcher 从不保存它。
 * 线程模型：非线程安全（调用点 = 引擎线程的帧边界汇合点，设计稿 §4.4）。
 *
 * ⚠ **已知边界（不是可回滚事务）**：占用表只遮挡**后到**的请求。同一帧同一 (target, channel)
 * 里，低优先级请求若先到、高优先级后到，先签发的那枚凭据**不会被回收**。集成时要么按来源
 * 权威顺序提交，要么由 lane 保证后到的高优先级值覆盖先到的值；dispatcher 不做撤销。
 */

namespace RGL {

/** 当前激活的模式（模式宿主 app 声明；dispatcher 只引用，不维护第二份“谁激活”）。 */
export enum class ControlMode {
	Editor,
	Playtest,
};

/** 控制来源。数值只为可读性，权威关系住策略表，不靠枚举序。 */
export enum class ControlSource {
	Sdl3Viewport,  ///< SDL3 视口输入（相机连续量、动作）
	EditorControl, ///< 内建编辑器工具/会话（C++）
	WxPanel,       ///< wx 面板控件（意图 / 命令）
	ImGuiOverlay,  ///< 视口内 ImGui 叠加层的语义控制请求（绘制/焦点捕获走原生路径，不进本层）
	GameDesign,    ///< 试玩/正式游戏的设计控制器（玩法、剧情/规则相机、游戏内 UI）
	Shell,         ///< 编辑器外壳（wx 宿主/模式宿主）：**只**用于模式生命周期命令（逃生命令）
};

/** 目标域：优先级只在同一域内比较（设计稿 §1.1 的域内表）。 */
export enum class ControlTarget {
	InputAction,
	EditIntent,
	EditCommand,
	CameraView,
	RenderParam,
	Overlay,
	ModeLifecycle, ///< 模式生命周期（启动/停止试玩、回编辑器）：只有 Shell 来源能发
};

/** 请求的连续性形态（决定能否合并、能否被遮挡）。 */
export enum class ControlContinuity {
	Single,   ///< 一次性 / 按下沿：不可丢弃
	Level,    ///< 按住量
	Impulse,  ///< 本帧增量
	Snapshot, ///< 整份状态
};

/** 处置结果。 */
export enum class ControlDisposition {
	Accept,
	Coalesce,
	Drop,
	Refuse,
};

/** 归因码：为什么得到这个处置（测试与观测按它断言，不靠解析自由文本）。 */
export enum class ControlCause {
	None,
	ModeGate,
	OwnerConflict,
	SourceAuthority,
	DomainImportance,
	Coalesce,
};

/** 请求者声明的归属 = 模式 + 控制器/面板实例名。 */
export struct ControlOwner {
	ControlMode mode = ControlMode::Editor;  ///< 该实例属于哪个模式（owner 表按它分组；必须等于当前模式，见 ownerModeGate）
	std::string_view id;                     ///< 实例名（日志/冲突归因用；须比请求活得久）

	/** 逐字段相等（同 owner 重复声明不误报）。 */
	bool operator==(const ControlOwner&) const = default;
};

/**
 * 一条控制请求的**元数据**（不含业务值；值随 `dispatch` 的 payload 参数走）。
 *
 * 字段对应设计稿 §1.1 的建议形状，落地名如下：
 * `source` / `target` / `owner` / `continuity` / `droppable` / `coalesceKey`，
 * 另加两个为裁决服务的字段：
 * - `channel`：目标域内的动作/通道身份（如 "camera.orbit"、"field.move"、"edit.undo"）。
 *   优先级占用、owner 冲突、合并都按它分组；空串 = 整域一个通道。
 * - `importance`：**域内**重要度/等级，只在同模式、同来源层、同目标域、同 channel 内比较。
 * - `modeLifecycle`：true = 外壳/会话命令（停止试玩、保存、切模式）。它不是“被屏蔽的编辑器
 *   控制”，模式门必须放行（设计稿 §1.1 裁决顺序第 1 条）。只有 `Shell` 来源能把它和
 *   `ModeLifecycle` 目标一起用；普通来源标它不能绕过 owner/模式一致性。
 */
export struct ControlRequest {
	ControlSource source = ControlSource::Sdl3Viewport;
	ControlTarget target = ControlTarget::InputAction;
	ControlOwner owner{};
	ControlContinuity continuity = ControlContinuity::Single;
	bool droppable = false; ///< 是否允许被遮挡 / 同帧合并；命令与按下沿必须为 false
	bool modeLifecycle = false;
	int importance = 0;
	std::string_view channel;
	std::optional<std::string_view> coalesceKey;
};

/** 一条裁决结果（随 `Routed` 交给 lane，或作为失败原因返回）。 */
export struct ControlDecision {
	ControlDisposition disposition = ControlDisposition::Refuse;
	ControlTarget route = ControlTarget::InputAction; ///< 目标 lane（= 请求的 target）
	ControlCause cause = ControlCause::None;
	uint64_t revision = 0; ///< Coalesce/Accept 的合并序号；不参与合并时 0
	std::string reason;    ///< 给人看的原因（每个处置都非空；Drop/Refuse 必点名）

	/** @return true = 允许进入 lane（Accept 或 Coalesce） */
	[[nodiscard]] bool accepted() const {
		return disposition == ControlDisposition::Accept
			|| disposition == ControlDisposition::Coalesce;
	}
};

/** 累计决策统计（跨帧不清；模式切换也不清）。 */
export struct ControlStats {
	uint64_t accepted = 0;
	uint64_t coalesced = 0;
	uint64_t dropped = 0;
	uint64_t refused = 0;
};

/** owner 声明一个通道的结果。 */
export struct ClaimResult {
	bool accepted = false;
	std::string reason; ///< 成功也带一句；失败必点名两个 owner
};

/**
 * 控制仲裁器：只持裁决状态，不持业务值。
 *
 * 生命周期：引擎侧长生命周期对象（帧边界汇合点调用）；单线程使用。
 */
export class ControlDispatcher {
	/**
	 * 签发印章的类型：私有嵌套，外部代码无法命名它；实例是局部左值（见 `dispatch`），
	 * 外部拿不到任何左值引用 ⟹ `Routed::issue` 实际上只有本类能调用。
	 */
	struct Seal {};

    public:
	/**
	 * 准入凭据：`dispatch` 的唯一产物形态。
	 *
	 * 不可伪造：构造私有；公开的签发入口 `issue` 要求 `Seal&`，而 `Seal` 是
	 * `ControlDispatcher` 的私有类型、没有公开实例。没有默认构造，拷贝被删除。
	 * lane 的提交入口写成 `submit(Routed<T>)` 后，裸请求在类型上就递不进去。
	 * payload 只以移动方式传递（`dispatch` 取 `T` 值参数后逐段 `std::move`）。
	 */
	template <typename T>
	class Routed {
	    public:
		/** 移动构造（payload 随凭据移动；没有拷贝）。 */
		Routed(Routed&&) noexcept = default;
		/** 移动赋值。 */
		Routed& operator=(Routed&&) noexcept = default;
		/** 拷贝构造已删：凭据只能移动。 */
		Routed(const Routed&) = delete;
		/** 拷贝赋值已删：凭据只能移动。 */
		Routed& operator=(const Routed&) = delete;
		~Routed() = default;

		/**
		 * 签发入口：第三个参数是 `ControlDispatcher` 的私有印章，外部代码既不能命名
		 * 该类型、也拿不到它的左值引用。
		 * @param payload 业务值（移动进凭据）
		 * @param decision 裁决结果
		 * @param seal 签发印章（只有 dispatcher 的成员函数能提供）
		 * @return 可交给 lane 的凭据
		 */
		[[nodiscard]] static Routed issue(T payload, ControlDecision decision,
			Seal& seal) {
			(void)seal; // 印章只做类型门，不进凭据
			return Routed(std::move(payload), std::move(decision));
		}

		/** @return 本枚凭据的裁决（route / disposition / cause / revision / reason） */
		[[nodiscard]] const ControlDecision& decision() const noexcept { return verdict; }
		/** @return 可写 payload（lane 在凭据仍活时读/改） */
		[[nodiscard]] T& payload() & noexcept { return value; }
		/** @return 只读 payload */
		[[nodiscard]] const T& payload() const& noexcept { return value; }
		/** @return 右值 payload（lane 取走业务值时用它，避免拷贝） */
		[[nodiscard]] T&& payload() && noexcept { return std::move(value); }

	    private:
		/**
		 * 私有构造：只有 `issue`（本类的成员）能调用。
		 * @param payload 业务值
		 * @param decision 裁决结果
		 */
		Routed(T payload, ControlDecision decision)
			: value(std::move(payload)), verdict(std::move(decision)) {}

		T value;
		ControlDecision verdict;
	};

	/** @param mode 初始模式（默认编辑器） */
	explicit ControlDispatcher(ControlMode mode = ControlMode::Editor);

	/** 切模式：清掉上一模式的瞬时占用与合并键（不把按住状态泄漏过去，设计稿 §3.3）。 */
	void setMode(ControlMode mode);
	/** @return 当前激活模式 */
	[[nodiscard]] ControlMode mode() const noexcept;

	/** 帧边界：清本帧占用/合并键（revision 是全局单调的，不随帧重置）。 */
	void beginFrame();

	/**
	 * 声明「某模式的某 owner 消费某通道」。
	 *
	 * 同一模式同一通道第二个不同 owner = 拒绝并点名双方；同 owner 重复 = 幂等接受；
	 * 不同模式互不冲突（各模式有自己的绑定档，设计稿 §3.3）。
	 * @param owner 声明者（模式 + 实例名）
	 * @param channel 动作/通道名（空串拒绝）
	 * @return 接受与否 + 可读原因
	 */
	ClaimResult claim(const ControlOwner& owner, std::string_view channel);

	/**
	 * 裁决一条请求并签发凭据。
	 *
	 * @tparam T payload 类型（随凭据移动，dispatcher 不保存）
	 * @param request 请求元数据
	 * @param payload 业务值（只在被接受时随 `Routed<T>` 返回；被拒绝时销毁）
	 * @return 成功 = `Routed<T>`（Accept/Coalesce）；失败 = `ControlDecision`（Drop/Refuse）
	 */
	template <typename T>
	[[nodiscard]] std::expected<Routed<T>, ControlDecision> dispatch(
		const ControlRequest& request, T payload) {
		ControlDecision decision = decide(request);
		if (!decision.accepted())
			return std::unexpected(std::move(decision));
		Seal seal;
		return Routed<T>::issue(std::move(payload), std::move(decision), seal);
	}

	/** @return 累计决策统计（跨帧不清） */
	[[nodiscard]] const ControlStats& stats() const noexcept;
	/** @return 某合并键在本帧的最新 revision；本帧没见过 = 0 */
	[[nodiscard]] uint64_t coalesceRevision(std::string_view key) const;
	/** @return 最近一次 Drop/Refuse 的原因（用于观测；Accept/Coalesce 不覆盖它） */
	[[nodiscard]] std::string_view lastReason() const noexcept;

    private:
	/** owner 表条目：某模式下某通道已被某实例声明。 */
	struct ChannelClaim {
		ControlMode mode;
		std::string channel;
		std::string owner;
	};
	/** 合并键的最新 revision（本帧）。 */
	struct CoalesceEntry {
		std::string key;
		uint64_t revision;
	};
	/** 比较键：来源权威 + 域内重要度（先权威后重要度）。 */
	struct Priority {
		int authority;
		int importance;
	};
	/** 本帧某 (目标域, 通道) 的占用者 = 迄今最高优先级的那条请求。 */
	struct Occupancy {
		ControlTarget target;
		std::string channel;
		Priority priority;
		ControlSource source;
		std::string owner;
	};

	/** 跑三层裁决并记账（dispatch 的非模板主体）。 */
	ControlDecision decide(const ControlRequest& request);
	/** 第零层：owner 声明的模式必须等于当前模式（外壳生命周期是唯一豁免；其余 modeLifecycle 也不能绕过）。 */
	std::optional<ControlDecision> ownerModeGate(const ControlRequest& request) const;
	/** 第一层：模式门（权限）。被拒 = Refuse，不返回 Drop。 */
	std::optional<ControlDecision> modeGate(const ControlRequest& request) const;
	/** 第二层前置：owner 表冲突。 */
	std::optional<ControlDecision> ownerGate(const ControlRequest& request) const;
	/** 第二、三层：来源权威 + 域内重要度 + 同帧合并。 */
	ControlDecision priorityGate(const ControlRequest& request);
	/** @return 本帧该 (目标域, 通道) 的占用者；没有则 nullptr */
	Occupancy* findOccupancy(const ControlRequest& request);
	/** @return 该合并键在本帧的最新 revision；没有则 nullptr */
	const CoalesceEntry* findCoalesce(std::string_view key) const;
	/** 把裁决计入统计与最近原因。 */
	void record(const ControlDecision& decision);

	ControlMode activeMode;
	uint64_t nextRevision = 0;
	std::vector<ChannelClaim> claims;
	std::vector<CoalesceEntry> coalesce;
	std::vector<Occupancy> occupancy;
	ControlStats counters;
	std::string recentReason;
};

/** 凭据短名（lane 签名用）：= `ControlDispatcher::Routed<T>`。 */
export template <typename T>
using Routed = ControlDispatcher::Routed<T>;

}  // namespace RGL
