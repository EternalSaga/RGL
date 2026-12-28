// editor_channel.cppm —— 编辑器线程 → 引擎线程的单向快照通道（所有权与合并语义最小切片）。
//
// 本刀只验证「谁是唯一写者 / 中间版本能不能丢 / 引擎落后会不会错」，不接 Vulkan、
// 不接 registry、不碰 UI；真实 doc 形态由 E1 定，这里 payload 是不透明字节。
//
// ## 缝的判据（不是文件余量）
// 这份通信搬的是编辑器线程 ↔ 引擎线程的 doc/view/命令与事实槽，属于**编辑器语义**：
// 零 VkDevice、零 ECS、零 JSON、零网络，但按分层裁决住 kdxeditor（kdx/game/editor/），
// 不进 kdxbase 内核。它不能被塞进渲染侧：编辑器侧要能在没有设备、没有场景库的单测里
// 直接构造并断言；也不能塞进 UI 侧：引擎线程是另一个 TU，只能 import 同一份类型才能
// 不重编出第二套协议。契约（发布序号 / view.docGeneration / 覆盖写）本刀逐字不变。
//
// ## 所有权：每个槽只有一个写者
//   · editor 线程写：publishDoc / publishView / pushRunCommand（doc 是唯一真相源，
//     view 是它的观察参数，Start/Stop 是试玩意图）；
//   · engine 线程写：publishStatus / publishApplyReport（应用结果和观测事实）；
//   · 对侧只读或取走：takeDoc / takeView / takeRunCommand / latestStatus /
//     latestApplyReport。latest* 是窥视不消费，take* 是取走且只给一次。
// 一把 mutex 保护全部槽：快照的 generation 与 payload / camera / selection 不会被撕裂，
// 也没有「先写一半」的窗口。接口里没有 condvar、没有 wait、没有忙等。
//
// ## generation = 发布序号（消息 id），不是 doc 内容版本
// DocSnapshot::generation / ViewSnapshot::generation 都由编辑器侧单调递增分配，只标识
// 「第几次发布」；撤销重放旧内容时，必须给它一个新的、更大的序号再发布。通道不比较
// generation，只按调用先后覆盖：engine 侧看到的序号单调不减（重放的旧内容也是新序号）。
// ApplyReport::generation 回的同样是这个序号，不是内容版本——本切片不设 docVersion，
// 内容版本属于 doc 自己（由 E1 定），不借通道字段表达。
//
// ## 覆盖写为什么安全
// doc/view 槽是 **last-write-wins 单槽**：publish 覆盖未取走的旧快照，返回本轮丢弃的
// 旧 generation 数（0 或 1）。编辑器在内存里连续改 100 版，中间 99 版不是事务、也不
// 是引擎需要重放的历史——拾取、选中、撤销全在编辑器侧本地完成，不跨线程。引擎只做
// 投影：帧首 take 一次「最新」快照然后应用、渲染，丢弃中间版本等价于编辑器本地把
// 连续修改合成一次提交，不会丢任何将被观察到的终态。
//
// ## 引擎落后多少帧都不影响正确性
// take 到的可能是 N 帧前的快照：画面落后 N 帧，但 doc 的真相仍在编辑器内存里，撤销
// 不依赖引擎见过每一版；hover/selection 的当下值也不需要引擎回问。回程只有两个事实
// 槽（RunStatus / ApplyReport），没有每帧请求-应答、没有 pick 请求、没有 revision/409。
//
// 判据 = tests/test_editor_channel.cppm。
export module editor_channel;

import kdxstd;

namespace Knodax {

/** 试玩命令的种类（编辑 → 引擎）。 */
export enum class RunCommandKind : uint8_t { Start, Stop };

/** 试玩运行状态的种类（引擎 → 编辑，观测事实）。 */
export enum class RunStatusKind : uint8_t { Stopped, Running, Failed };

/**
 * 文档快照：generation = 编辑器分配的单调递增**发布序号**（消息 id），不是 doc 内容版本。
 * payload 是不透明字节（真实 doc 由 E1 定）；撤销重放的旧内容必须配一个新序号再发布。
 */
export struct DocSnapshot {
	uint64_t generation = 0;    ///< 单调递增发布序号（消息 id）；不是内容版本，不可复用
	std::string payload;        ///< 不透明文档字节；本切片不解释其内容
};

/** 相机快照（纯值，零 Vulkan / 零 ECS；真实相机由 E1 定）。 */
export struct CameraSnapshot {
	double eye[3] = {0.0, 0.0, 0.0};     ///< 视点世界坐标
	double target[3] = {0.0, 0.0, -1.0}; ///< 注视点世界坐标
	double up[3] = {0.0, 1.0, 0.0};      ///< 上方向
	double fovY = 0.7853981633974483;    ///< 垂直视场角（弧度）
};

/**
 * 视图快照：相机 + 选中集 + 悬停（选中/悬停在编辑器侧算出，这里只是投影输入）。
 * generation = view 自己的发布序号；docGeneration = 这份 view 依据的 doc 发布序号。
 * 引擎要等 docGeneration <= 已应用的 doc 序号才应用这份 view；本通道不做该裁决。
 */
export struct ViewSnapshot {
	uint64_t generation = 0;              ///< view 的单调递增发布序号（与 doc 序号独立）
	uint64_t docGeneration = 0;           ///< 这份 view 是基于哪一版 doc（发布序号）算出的
	CameraSnapshot camera{};              ///< 相机状态
	std::vector<uint64_t> selection;      ///< 选中的对象 id（有序）
	std::optional<uint64_t> hover;        ///< 悬停对象 id，空 = 无悬停
};

/** 试玩命令：Start/Stop 携带发出时所用的 doc 发布序号。 */
export struct RunCommand {
	RunCommandKind kind = RunCommandKind::Stop; ///< Start 或 Stop
	uint64_t docGeneration = 0;                 ///< 命令发出时的 doc 发布序号
};

/** 试玩状态：引擎侧发布，编辑器侧窥视（不取走）。 */
export struct RunStatus {
	RunStatusKind kind = RunStatusKind::Stopped; ///< 当前运行状态
	std::string reason;                          ///< Failed 时的事由，其余为空
};

/** 应用报告：引擎把某一版 doc 应用后的事实回给编辑器。 */
export struct ApplyReport {
	uint64_t generation = 0;  ///< 被应用的 doc 发布序号（不是内容版本；本切片无 docVersion）
	bool ok = false;          ///< 应用是否成功
	std::string failedDocId;  ///< 失败时的文档 id（成功时为空）
	std::string reason;       ///< 失败事由（成功时为空）
};

/**
 * 编辑器线程 → 引擎线程快照通道：单槽覆盖写 + 有界命令队列 + 两个事实槽。
 *
 * 全部成员由一把 mutex 保护；接口零设备、零 ECS、零 JSON 依赖。
 */
export class EditorChannel {
public:
	/** 运行命令队列容量（满时 push 返回 false，不阻塞、不扩容）。 */
	static constexpr size_t kRunCommandCapacity = 8;

	/**
	 * 编辑器侧发布文档快照（覆盖写）。
	 * @param snapshot 最新文档快照
	 * @return 本次覆盖掉的「未取走旧快照」个数：0 或 1
	 */
	uint64_t publishDoc(DocSnapshot snapshot) {
		std::lock_guard<std::mutex> lock(channelMutex);
		const uint64_t dropped = docSlot.has_value() ? 1u : 0u;
		docSlot = std::move(snapshot);
		return dropped;
	}

	/**
	 * 编辑器侧发布视图快照（覆盖写；不推进 doc 发布序号）。
	 * 编辑器必须先 publishDoc 再 publishView：snapshot.docGeneration 指向的那份 doc
	 * 应当已经发布；engine 侧用 docGeneration <= 已应用 doc 序号判断 view 是否可用，
	 * 本通道保持哑通道，不替引擎做这个裁决。
	 * @param snapshot 最新视图快照
	 * @return 本次覆盖掉的「未取走旧快照」个数：0 或 1
	 */
	uint64_t publishView(ViewSnapshot snapshot) {
		std::lock_guard<std::mutex> lock(channelMutex);
		const uint64_t dropped = viewSlot.has_value() ? 1u : 0u;
		viewSlot = std::move(snapshot);
		return dropped;
	}

	/**
	 * 引擎侧帧首取文档快照；取走后同一版不会再给第二次。
	 * @return 最新快照；没有新版本时空
	 */
	std::optional<DocSnapshot> takeDoc() {
		std::lock_guard<std::mutex> lock(channelMutex);
		return takeSlot(docSlot);
	}

	/**
	 * 引擎侧帧首取视图快照；取走后同一版不会再给第二次。
	 * @return 最新快照；没有新版本时空
	 */
	std::optional<ViewSnapshot> takeView() {
		std::lock_guard<std::mutex> lock(channelMutex);
		return takeSlot(viewSlot);
	}

	/**
	 * 编辑器侧入队试玩命令（FIFO）。满时立即返回 false，不阻塞。
	 * @param command 一条 Start/Stop 命令
	 * @return 是否入队成功
	 */
	bool pushRunCommand(RunCommand command) {
		std::lock_guard<std::mutex> lock(channelMutex);
		if (runCommands.size() >= kRunCommandCapacity)
			return false;
		runCommands.push_back(std::move(command));
		return true;
	}

	/**
	 * 引擎侧取队首试玩命令（取走即消费）。
	 * @return 队首命令；队列空时空
	 */
	std::optional<RunCommand> takeRunCommand() {
		std::lock_guard<std::mutex> lock(channelMutex);
		if (runCommands.empty())
			return std::nullopt;
		RunCommand front = std::move(runCommands.front());
		runCommands.pop_front();
		return front;
	}

	/** 引擎侧发布最新运行状态（覆盖写；窥视不消费）。 */
	void publishStatus(RunStatus nextStatus) {
		std::lock_guard<std::mutex> lock(channelMutex);
		statusSlot = std::move(nextStatus);
	}

	/** 引擎侧发布最新应用报告（覆盖写；窥视不消费）。 */
	void publishApplyReport(ApplyReport nextReport) {
		std::lock_guard<std::mutex> lock(channelMutex);
		applyReportSlot = std::move(nextReport);
	}

	/**
	 * 编辑器侧窥视最新运行状态（不消费，可反复读）。
	 * @return 最新状态；从未发布时空
	 */
	std::optional<RunStatus> latestStatus() const {
		std::lock_guard<std::mutex> lock(channelMutex);
		return statusSlot;
	}

	/**
	 * 编辑器侧窥视最新应用报告（不消费，可反复读）。
	 * @return 最新报告；从未发布时空
	 */
	std::optional<ApplyReport> latestApplyReport() const {
		std::lock_guard<std::mutex> lock(channelMutex);
		return applyReportSlot;
	}

private:
	/** 单槽取走：调用方已持锁。 */
	template <typename T>
	static std::optional<T> takeSlot(std::optional<T>& slot) {
		if (!slot)
			return std::nullopt;
		std::optional<T> out = std::move(slot);
		slot.reset();
		return out;
	}

	mutable std::mutex channelMutex;  ///< 全部槽的唯一锁（latest* 为 const，故 mutable）
	std::optional<DocSnapshot> docSlot;
	std::optional<ViewSnapshot> viewSlot;
	std::deque<RunCommand> runCommands;
	std::optional<RunStatus> statusSlot;
	std::optional<ApplyReport> applyReportSlot;
};

}  // namespace Knodax
