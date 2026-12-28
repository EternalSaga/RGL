module;
/**
 * rpc_host —— RPC 调试/自动化子系统的**宿主支持库**（独立于引擎七层，不被 kdxbase/kdxgfx/
 * kdxscene/kdxframe/kdxgame 的任何模块 import）。
 *
 * ## 为什么住这里而不是 kdxbase 或 main
 *
 * 它要做 dlopen/dlsym、持有插件函数表与句柄、跑请求队列与 promise 超时/停机结算；
 * kdxbase 不能被动态库生命周期污染，而 app 分区是入口模块、测试链不到。本模块只被组合根
 * （main 的 RPC 生命周期点）与测试链接，渲染内核 / 游戏层不 import 它。
 *
 * ## 与插件的分工（契约 = kdxbase 的 `rpc_api`）
 *
 * - 插件（`plugins/rpc/plugin`，动态库 `kdxrpc`）= HTTP 服务器 + 路由注册 + HTTP 线程；
 *   它把 (method, path, body, routeId) 交给宿主，不持有 registry/renderer。
 * - 宿主（本模块）= 请求队列、每端点超时、帧边界 `poll()`、applier 调用、停机结算。
 *
 * ## 生命周期
 *
 * `setApplier`（start 之前）→ `start`（加载插件 → ABI 握手 → 插件起监听）→ 帧边界
 * `poll()` → `stop`（先 503 结算在途 → 销毁插件并 join → 卸载动态库）。`stop` 幂等，
 * 析构兜底。插件缺失 / ABI 不符 / bind 失败 = `start` 返回 false + 可读原因，调用方
 * 日志降级即可，引擎与编辑器照常运行（打包时排除插件 = 少一份攻击面）。
 */
export module rpc_host;

import kdxstd;
import debug_rpc;

namespace Knodax {

/**
 * 场景作用域 provider 的单槽登记处（app 持久的 RPC 宿主与场景世界之间的桥）。
 *
 * 线程模型：引擎线程在场景装配/卸载时 `set` / `clear`，RPC 分发在同一个引擎线程的帧边界
 * 取用；加锁只是为了将来允许其它线程查询，不改变单写者语义（HTTP 线程永远不碰它）。
 */
export class RpcProviderRegistry {
  public:
	/** 登记当前场景的 provider（nullptr = 注销）。 */
	void set(std::shared_ptr<RpcProvider> provider);
	/** @return 当前 provider（空 = 没有场景世界）。 */
	[[nodiscard]] std::shared_ptr<RpcProvider> get() const;
	/** 注销（等价 set(nullptr)）。 */
	void clear();

  private:
	mutable std::mutex mutex;
	std::shared_ptr<RpcProvider> current;
};

/**
 * RPC 路由分流（app 持久的策略层，与 provider 单槽同住 = 可单测）。
 *
 * 职责：`/quit` 恒由 app 处理（没有场景世界也能请求干净退出），其余路由转给当前场景
 * provider；没有 provider = 503（场景路由在场景世界之外不可用）。HTTP 线程永远不直接
 * 调到这里：它只入队，本类的方法由引擎线程帧边界 `RpcHost::poll()` 的 applier 调用。
 */
export class RpcRouter {
  public:
	/** `/quit` 的 app 侧处理（置退出旗标 + 回包；场景在时可转给场景 handler）。 */
	using QuitHandler = std::function<void(const RpcRequest&, RpcResponder)>;

	/** @param providers 场景 provider 单槽（调用方保证活得更久） */
	explicit RpcRouter(RpcProviderRegistry& providers);

	/** 装配 /quit 处理（start 之前；缺省 = 直接回 ok + frame 0）。 */
	void setQuitHandler(QuitHandler handler);

	/**
	 * 分流一次请求并兑现 responder。
	 * @param request 原始请求
	 * @param responder 响应句柄（可交给场景 provider 跨帧持有）
	 */
	void dispatch(const RpcRequest& request, RpcResponder responder);

  private:
	RpcProviderRegistry& providers;
	QuitHandler quitHandler;
};

/**
 * 场景 provider 的 RAII 租约：构造即登记，析构 = 先 `shutdown`（在途应答 503）再注销。
 *
 * 为什么是独立类型而不是裸 std::function：持有者（场景世界的帧边界服务）析构时这个动作
 * 必须**先于**其余服务发生，且必须可移动（装配函数按值返回）。放进宿主支持库还让它能
 * 在单测里用假 setter 钉死「注销前结算」的顺序。
 */
export class RpcProviderLease {
  public:
	/** 空租约（未登记；析构无操作）。 */
	RpcProviderLease() = default;
	/**
	 * 登记 provider（立即调 setter(provider)）。
	 * @param provider 场景 provider（非空）
	 * @param setter 注销口（通常 = SceneWorldIo::rpcSetProvider）
	 */
	RpcProviderLease(std::shared_ptr<RpcProvider> provider,
		std::function<void(std::shared_ptr<RpcProvider>)> setter);
	/** 销毁：shutdown 在途请求 → setter(nullptr)（幂等）。 */
	~RpcProviderLease();
	/** 禁拷贝（独占注销动作）。 */
	RpcProviderLease(const RpcProviderLease&) = delete;
	/** @see 禁拷贝 */
	RpcProviderLease& operator=(const RpcProviderLease&) = delete;
	/** 移动构造（转移注销责任）。 */
	RpcProviderLease(RpcProviderLease&& other) noexcept;
	/** 移动赋值（先注销自身已持有的，再接管）。 */
	RpcProviderLease& operator=(RpcProviderLease&& other) noexcept;

	/** @return true = 持有已登记的 provider */
	[[nodiscard]] bool active() const { return static_cast<bool>(provider); }

  private:
	std::shared_ptr<RpcProvider> provider;
	std::function<void(std::shared_ptr<RpcProvider>)> setter;
};

/**
 * RPC 宿主：一个已加载插件的全部状态（不可拷贝；pimpl 隐藏平台动态库与插件 ABI）。
 *
 * 对外面与旧 `DebugRpcServer` 等价（start/stop/poll/setApplier/running），差别只在 HTTP
 * 实现住在插件里。析构自动 `stop()`；必须保证帧边界 `poll()` 在 `stop()` 前结束
 * （app 持久循环负责，与场景世界同寿的只是 provider，不是本对象）。
 */
export class RpcHost {
  public:
	/** 帧边界执行器（引擎线程调用）：解析请求 → 套用 → 兑现 responder（可留到下帧）。 */
	using Applier = std::function<void(const RpcRequest&, RpcResponder)>;

	/** 构造一个未启动的宿主。 */
	RpcHost();
	/** 析构兜底 = stop()（异常路径不泄漏插件线程）。 */
	~RpcHost();

	/** 禁拷贝（持有插件句柄、监听线程与队列，进程内唯一端点）。 */
	RpcHost(const RpcHost&) = delete;
	/** @see 禁拷贝 */
	RpcHost& operator=(const RpcHost&) = delete;

	/**
	 * 加载插件、握手并起监听（bind 同步做，故返回值可信）。
	 * @param bindHost 绑定地址（configs diagnostics.lua rpc_host；默认 loopback）
	 * @param port 端口（configs diagnostics.lua rpc_port）
	 * @param pluginPath 插件动态库路径（KDX_RPC_PLUGIN_PATH 可覆盖默认）
	 * @param error 失败原因（点名阶段：打开/入口/握手/起服务）
	 * @return false = 插件缺失 / ABI 不符 / bind 失败 → 调用方日志降级关，不崩
	 */
	[[nodiscard]] bool start(std::string bindHost, int port, std::string_view pluginPath,
		std::string& error);

	/** 停机（幂等）：未兑现请求全 503 → 销毁插件（join HTTP 线程）→ 卸载动态库。 */
	void stop();

	/**
	 * 帧边界挂点（引擎线程）：drain 队列 → applier 逐条喂。空队列 = 零开销。
	 * **applier 未装配时请求直接 503**（不入队悬挂）。
	 */
	void poll();

	/**
	 * 执行器装配（`start()` 之前；缺省空 = 全部请求 503）。
	 * @param applier 帧边界回调（捕获 registry/资产表/渲染器由调用方负责存活）
	 */
	void setApplier(Applier applier);

	/** @return 插件功能是否在跑（stop 后 = false）。 */
	[[nodiscard]] bool running() const;

  private:
	/** 插件句柄、队列与未兑现登记（只在 impl 单元可见）。 */
	struct Impl;
	std::unique_ptr<Impl> impl;
};

}  // namespace Knodax
