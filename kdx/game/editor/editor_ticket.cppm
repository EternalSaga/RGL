export module editor_ticket;

import kdxstd;
import timing_util;        // steadyNowNs（1Hz 性能票据提交节流）
export import frame_perf;  // FramePerfSummary（引擎测量源的唯一汇总口径，随票据值类型转出）

/**
 * editor_ticket —— 跨所有权边界的一次性操作票据通道（kdxeditor，纯 CPU、零设备）。
 *
 * 设计稿 = `docs/编辑器ticket通道_设计.md`。这里不是线程通道，而是「调用方 → owner → 调用方」
 * 的一次性契约：
 *  - `submit` / `poll` 任意线程可调用（同线程、跨线程同一套 API，锁 + 值拷贝）；
 *  - 只有构造线程（owner）可在帧边界 `drain` / 退场 `cancelPending`；
 *  - 每张 ticket 恰好兑现一次（成功 / 拒绝 / 取消），二次 poll 为空；
 *  - 同通道严格 FIFO，容量固定 8、满时当场拒绝，不阻塞、不扩容；
 *  - 票据只带值（汇总/姿态），不携带原始样本、内部缓冲或所有权引用。
 *
 * `TicketChannel<Op, Result>` 按 owner 边界各实例一份，不是全局队列；这里不预埋没有消费者的
 * op kind，也不做跨进程 IPC 格式。
 *
 * 判据 = tests/test_editor_ticket.cppm。
 */

namespace Knodax {

/** 一次性操作凭证（0 = 无效/未分配；有效 ticket 从 1 起单调递增）。 */
export using EditorTicket = uint64_t;

/** 固定队列容量（独立常量：不是 `EditorProtocol` 的 32，也不是图编辑服务的 64）。 */
export inline constexpr size_t kEditorTicketCapacity = 8;

export template <typename OpT, typename ResultT>
/**
 * 通用票据通道：`Op` 是输入值，`Result` 是输出值。
 *
 * `makeCancelled` 在 owner 退场 `cancelPending` 时把队列里的 op 结算为取消结果；它只接收
 * ticket 与 op，不知道任何业务状态。构造本对象的线程 = owner 线程（drain/cancelPending 守卫）。
 */
class TicketChannel {
  public:
	using Op = OpT;
	using Result = ResultT;
	using Ticket = uint64_t;
	using CancelledFactory = Result (*)(Ticket, const Op&);

	/** 队列容量（固定；满时 submit 返回 nullopt）。 */
	static constexpr size_t kCapacity = kEditorTicketCapacity;

	/**
	 * @param makeCancelled 退场取消结果构造器（必须非空；只会在 cancelPending 调用）
	 */
	explicit TicketChannel(CancelledFactory makeCancelled) : ownerThread(std::this_thread::get_id()),
		cancelledFactory(makeCancelled) {}

	/** 不可拷贝（含 mutex 与唯一 owner 身份）。 */
	TicketChannel(const TicketChannel&) = delete;
	/** 不可赋值（同拷贝）。 */
	TicketChannel& operator=(const TicketChannel&) = delete;

	/**
	 * 提交一条 op（任意线程）。FIFO 入队；队满立即拒绝，不阻塞、不丢已有票据。
	 * @param op 输入值（值语义）
	 * @return 新 ticket；队满 = nullopt
	 */
	[[nodiscard]] std::optional<Ticket> submit(Op op) {
		std::lock_guard<std::mutex> lock(mutex);
		if (queue.size() >= kCapacity)
			return std::nullopt;
		const Ticket ticket = nextTicket++;
		queue.push_back(Queued{.ticket = ticket, .op = std::move(op)});
		return ticket;
	}

	/**
	 * owner 在帧边界执行全部已入队 op（单写者；严格 FIFO）。
	 * 执行在锁外进行，执行期间新提交的 op 留在队列里，按下一轮继续（不会插队）。
	 * @param execute 执行一条 op：`(Ticket, const Op&) -> Result`（须写入同一 ticket）
	 * @return 本轮执行的条数
	 */
	template <typename Execute>
	size_t drain(Execute&& execute) {
		requireOwner("drain");
		size_t executed = 0;
		for (;;) {
			std::optional<Queued> item;
			{
				std::lock_guard<std::mutex> lock(mutex);
				if (queue.empty())
					break;
				item.emplace(std::move(queue.front()));
				queue.pop_front();
			}
			Result result = execute(item->ticket, item->op);
			{
				std::lock_guard<std::mutex> lock(mutex);
				results.emplace(item->ticket, std::move(result));
			}
			++executed;
		}
		return executed;
	}

	/**
	 * owner 按 ticket 取结果（任意线程可 poll；同一 ticket 只成功一次）。
	 * @return 结果；未完成/已取走 = nullopt
	 */
	[[nodiscard]] std::optional<Result> poll(Ticket ticket) {
		std::lock_guard<std::mutex> lock(mutex);
		const auto it = results.find(ticket);
		if (it == results.end())
			return std::nullopt;
		Result out = std::move(it->second);
		results.erase(it);
		return out;
	}

	/**
	 * owner 退场收口：未执行的 op 全部结算为 cancelled（每 ticket 一次，顺序同入队）。
	 * 已 drain 的结果表不动；再调一次返回 0。
	 * @return 本次取消的未执行票据数
	 */
	size_t cancelPending() {
		requireOwner("cancelPending");
		if (cancelledFactory == nullptr)
			throw std::logic_error("TicketChannel::cancelPending: cancelled factory is null");
		std::deque<Queued> pending;
		{
			std::lock_guard<std::mutex> lock(mutex);
			if (queue.empty())
				return 0;
			pending.swap(queue);
		}
		for (const Queued& item : pending) {
			Result result = cancelledFactory(item.ticket, item.op);
			std::lock_guard<std::mutex> lock(mutex);
			results.emplace(item.ticket, std::move(result));
		}
		return pending.size();
	}

	/** 队列中尚未 drain 的条数（任意线程可读；结果表不计入）。 */
	[[nodiscard]] size_t pending() const {
		std::lock_guard<std::mutex> lock(mutex);
		return queue.size();
	}

  private:
	/** 队列里一条未执行的 op（ticket 由通道分配，op 按值持有）。 */
	struct Queued {
		Ticket ticket = 0;  ///< 通道分配的凭证
		Op op{};            ///< 值语义载荷
	};

	/** 非 owner 调用 drain/cancelPending = 契约违规（always-on 守卫）。 */
	void requireOwner(std::string_view method) const {
		if (std::this_thread::get_id() != ownerThread)
			throw std::logic_error(std::string{method}
				+ ": TicketChannel owner-thread-only (submit/poll may be called from any thread)");
	}

	std::thread::id ownerThread;  ///< 构造线程 = 唯一 owner
	CancelledFactory cancelledFactory = nullptr;  ///< 退场取消结果构造器
	mutable std::mutex mutex;      ///< 保护 queue/results/nextTicket
	std::deque<Queued> queue;      ///< 有界 FIFO（未执行）
	std::map<Ticket, Result> results;  ///< 已完成结果（poll 取走即删）
	Ticket nextTicket = 1;         ///< 单调递增凭证发号器（0 保留）
};

/** 首批两个真实消费者：引擎性能汇总回执、F1 相机机位回执。 */
export enum class EditorOpKind : uint8_t {
	QueryFramePerf,  ///< 查询引擎性能汇总（fps / frameMs / 1% low）
	LogCameraPose,   ///< F1：记录当前相机机位并回执姿态
};

/** 一条一次性操作的纯值载荷（无指针/引用/句柄；具体字段由 kind 解释）。 */
export struct EditorOp {
	EditorOpKind kind = EditorOpKind::QueryFramePerf;  ///< 操作种类
};

/** 相机机位回执（绝对层 double；fps 模式 target 为沿视线的假想远点，同历史日志口径）。 */
export struct EditorCameraPose {
	double position[3] = {0.0, 0.0, 0.0};  ///< 相机世界位置
	double target[3] = {0.0, 0.0, 0.0};    ///< 注视点 / fps 假想远点
	double fovDegrees = 0.0;               ///< 垂直视场角（度）
	bool fpsMode = false;                  ///< true = fps 模式
};

/** 失败/拒绝归因（机器码 + 可读说明）。 */
export struct EditorRefusal {
	std::string code;    ///< 机器码（如 "camera.no_owner" / "ticket.cancelled"）
	std::string detail;  ///< 可读原因
};

/** 一条票据的最终结果（成功 / 拒绝 / 取消三选一；每 ticket 恰好交付一次）。 */
export struct EditorResult {
	EditorTicket ticket = 0;  ///< 对应提交凭证
	EditorOpKind kind = EditorOpKind::QueryFramePerf;  ///< op 种类回显
	bool ok = false;          ///< true = 操作成功
	bool cancelled = false;   ///< true = owner 退场取消（未执行）
	EditorRefusal refusal;    ///< ok=false 且非 cancelled 时的结构化原因
	EditorCameraPose pose;    ///< kind=LogCameraPose 且 ok=true
	FramePerfSummary perf;    ///< kind=QueryFramePerf 且 ok=true（测量侧唯一汇总）
};

/** 具体通道别名：引擎性能票据通道（owner = 核心运行时帧边界/持久性能服务）。 */
export using EditorTicketChannel = TicketChannel<EditorOp, EditorResult>;

/**
 * 构造一条拒绝结果（handler 共用；不触碰通道状态）。
 * @param ticket 原 ticket
 * @param op 原 op（回显 kind）
 * @param code 机器码
 * @param detail 可读原因
 * @return ok=false, cancelled=false 的结果
 */
export EditorResult makeEditorRefusal(EditorTicket ticket, const EditorOp& op,
	std::string code, std::string detail) {
	EditorResult result;
	result.ticket = ticket;
	result.kind = op.kind;
	result.refusal = EditorRefusal{.code = std::move(code), .detail = std::move(detail)};
	return result;
}

/**
 * 退场取消结果构造器：所有 `TicketChannel<EditorOp, EditorResult>` 传给构造器的统一回调。
 * 取消不是业务拒绝（`refusal` 为空），调用方据 `cancelled=true` 区分。
 */
export EditorResult makeCancelledEditorResult(EditorTicket ticket, const EditorOp& op) {
	EditorResult result;
	result.ticket = ticket;
	result.kind = op.kind;
	result.cancelled = true;
	return result;
}

/**
 * 引擎性能汇总查询的执行器（owner 线程；读同一份 `FramePerfTracker` 汇总，不重算公式）。
 * @param ticket 原 ticket
 * @param op 必须是 QueryFramePerf
 * @param tracker 引擎 owner 的高频测量源；nullptr = 未装配
 * @return 汇总回执或结构化拒绝
 */
export EditorResult executeEditorPerfQuery(EditorTicket ticket, const EditorOp& op,
	const FramePerfTracker* tracker) {
	if (op.kind != EditorOpKind::QueryFramePerf)
		return makeEditorRefusal(ticket, op, "ticket.kind_mismatch",
			"performance ticket channel only accepts QueryFramePerf");
	if (tracker == nullptr)
		return makeEditorRefusal(ticket, op, "perf.unavailable",
			"frame perf tracker is not attached to this scene world");
	EditorResult result;
	result.ticket = ticket;
	result.kind = op.kind;
	result.ok = true;
	result.perf = tracker->summary();
	return result;
}

/**
 * 编辑器线程侧的性能票据客户端（wx 持有；引擎 owner 在场景宿主启动时 attach 通道）。
 *
 * 线程安全：内部 mutex 只保护通道句柄与在途 ticket；真正的提交/轮询仍由 `TicketChannel`
 * 自己的锁承担。1Hz 节流与「面板不可见不提交」由 `pollAndMaybeSubmit` 单点实现。
 */
export class EditorPerfTicketClient {
  public:
	/** 性能票据提交间隔（1Hz）。 */
	static constexpr uint64_t kQueryIntervalNs = 1'000'000'000ull;

	/** 引擎 owner 启动时绑定通道（同一会话只绑一次；重绑会丢弃旧在途记录）。 */
	void attach(std::shared_ptr<EditorTicketChannel> nextChannel) {
		std::lock_guard<std::mutex> lock(mutex);
		channel = std::move(nextChannel);
		pending.reset();
		lastSubmitNs = 0;
	}

	/** 引擎会话结束：解绑（不替 owner 结算；owner 线程自己 cancelPending）。 */
	void detach() {
		std::lock_guard<std::mutex> lock(mutex);
		pending.reset();
		channel.reset();
		lastSubmitNs = 0;
	}

	/**
	 * 提交一次性能汇总查询（已有在途查询/无通道/队满 = nullopt）。
	 * @return 新 ticket
	 */
	[[nodiscard]] std::optional<EditorTicket> submitQuery() {
		std::lock_guard<std::mutex> lock(mutex);
		if (!channel || pending)
			return std::nullopt;
		const auto ticket = channel->submit(EditorOp{.kind = EditorOpKind::QueryFramePerf});
		if (!ticket)
			return std::nullopt;
		pending = *ticket;
		return ticket;
	}

	/**
	 * 结算当前在途查询（未完成 = nullopt；成功/拒绝/取消都会清掉在途记录）。
	 * @return 结果值
	 */
	[[nodiscard]] std::optional<EditorResult> poll() {
		std::lock_guard<std::mutex> lock(mutex);
		if (!channel || !pending)
			return std::nullopt;
		std::optional<EditorResult> result = channel->poll(*pending);
		if (result)
			pending.reset();
		return result;
	}

	/** 是否有在途查询（UI 节流判断用）。 */
	[[nodiscard]] bool hasPending() const {
		std::lock_guard<std::mutex> lock(mutex);
		return pending.has_value();
	}

	/**
	 * 编辑器刷新入口：先结算在途回执，再按 1Hz + 可见性决定是否提交下一条查询。
	 * 不可见 = 停止提交；已有在途仍会 poll，保证结果表不悬挂。
	 * @param visible 性能窗口当前是否可见
	 * @return 本次取到的回执（无则 nullopt）
	 */
	[[nodiscard]] std::optional<EditorResult> pollAndMaybeSubmit(bool visible) {
		std::lock_guard<std::mutex> lock(mutex);
		if (!channel)
			return std::nullopt;
		std::optional<EditorResult> result;
		if (pending) {
			result = channel->poll(*pending);
			if (result)
				pending.reset();
		}
		if (visible && !pending) {
			const uint64_t nowNs = steadyNowNs();
			if (lastSubmitNs == 0 || nowNs - lastSubmitNs >= kQueryIntervalNs) {
				if (const auto ticket =
						channel->submit(EditorOp{.kind = EditorOpKind::QueryFramePerf}); ticket) {
					pending = *ticket;
					lastSubmitNs = nowNs;
				}
			}
		}
		return result;
	}

  private:
	mutable std::mutex mutex;  ///< 保护 channel / pending / lastSubmitNs
	std::shared_ptr<EditorTicketChannel> channel;  ///< 当前场景世界的性能票据通道
	std::optional<EditorTicket> pending;           ///< 在途 ticket（一次只允许一条）
	uint64_t lastSubmitNs = 0;                     ///< 上次提交时刻（steady ns；0 = 尚未提交）
};

}  // namespace Knodax
