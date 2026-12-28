module;
/**
 * main:rpc —— app 持久的 RPC 调试/自动化子系统（跨场景世界存活）。
 *
 * ## 职责
 *
 * ① 按 `diagnostics.rpc` 门加载动态插件（`RpcHost`）并起监听；门关 / 插件缺失 / ABI 不符 /
 *    bind 失败都只打一条错误日志并降级，不阻断引擎与编辑器；
 * ② 持有场景 provider 单槽与 `/quit` 分流（`RpcRouter`）：`/quit` 恒由 app 处理，
 *    其余场景路由在没有场景世界时回 503；
 * ③ 提供 `poll()`（帧边界 / 空场景等待期由场景宿主驱动）与 provider 注册/注销回调
 *    （`SceneWorldIo` 的两枚 std::function）。
 *
 * ## 边界
 *
 * 本分区属于 main（kdx/app）；`kdxrpc_host` 只被组合根与测试链接，渲染内核 / 游戏层不 import
 * 它。HTTP 服务器不在本进程库里，而在独立插件 `kdxrpc`（`plugins/rpc/plugin`）。
 */
export module main:rpc;

import kdxstd;
import rpc_host;          // RpcHost / RpcProviderRegistry / RpcRouter（宿主支持库）
import debug_rpc;         // RpcProvider / RpcRequest / RpcResponder（纯值类型）
import debug_rpc_payload;  // rpcQuitReplyJson（无场景世界时的 /quit 回包）
import diagnostics;       // diagnostics().rpc / rpcHost / rpcPort
import kdxlogger;

namespace Knodax {

namespace {

/**
 * 默认 RPC 插件路径（CWD = build/kdx 下的 `plugins/<name>`）；`KDX_RPC_PLUGIN_PATH` 可覆盖。
 * 打包版不装插件时这里指向不存在的文件 → start 失败 → 一条错误日志后关闭 RPC。
 * @return 插件动态库相对/绝对路径
 */
[[nodiscard]] std::string defaultRpcPluginPath() {
	if (const char* overridePath = std::getenv("KDX_RPC_PLUGIN_PATH");
		overridePath != nullptr && overridePath[0] != '\0')
		return std::string{overridePath};
#if defined(_WIN32)
	return "plugins/kdxrpc.dll";
#elif defined(__APPLE__)
	return "plugins/libkdxrpc.dylib";
#else
	return "plugins/libkdxrpc.so";
#endif
}

}  // namespace

/**
 * app 持久的 RPC 运行时：一个宿主 + 一个场景 provider 单槽 + `/quit` 分流。
 *
 * 线程模型：`start` / `stop` / `poll` / provider 注册都在引擎线程；HTTP 线程只经插件回调
 * 入队，执行永远回到 `poll()`。
 */
export class AppRpc {
  public:
	/** 构造未启动的运行时（不 dlopen、不起线程）。 */
	AppRpc();
	/** 停机（幂等；插件线程 join 后才卸载动态库）。 */
	~AppRpc();

	/** 禁拷贝（独占插件句柄与队列）。 */
	AppRpc(const AppRpc&) = delete;
	/** @see 禁拷贝 */
	AppRpc& operator=(const AppRpc&) = delete;

	/** 按诊断门启动宿主（门关 = 一行都不做）。 */
	void start();
	/** 停机（幂等）。 */
	void stop();
	/** 帧边界 / 空场景等待期：drain 请求队列并分流。 */
	void poll();
	/** 帧计数（`/quit` 在无场景世界时的回包读数）。 */
	void noteFrame() { ++frame; }

	/** @return 插件功能是否在跑（决定场景世界要不要挂 provider） */
	[[nodiscard]] bool running() const;

	/** provider 注册口（未运行 = 空 function；场景世界据此判断 RPC 是否启用）。 */
	[[nodiscard]] std::function<void(std::shared_ptr<RpcProvider>)> providerSetter();
	/** 帧边界 poll 口（未运行 = 空 function）。 */
	[[nodiscard]] std::function<void()> poller();

	/** app 级 `/quit` 旗标（场景宿主的意图来源与帧边界退出判据共读）。 */
	[[nodiscard]] std::atomic<bool>& quitFlag() { return quit; }

  private:
	/** app 级 RPC 分流（/quit 置旗标；场景在时转给 provider；否则 503）。 */
	void dispatch(const RpcRequest& request, RpcResponder responder);

	RpcHost host;
	RpcProviderRegistry providers;
	RpcRouter router;
	std::atomic<bool> quit{false};
	uint32_t frame = 0;  // 只在引擎线程写
};

AppRpc::AppRpc() : router(providers) {}

AppRpc::~AppRpc() { stop(); }

void AppRpc::start() {
	if (!diagnostics().rpc)
		return;  // 门关 = 零 dlopen / 零线程 / 零钩子（旧行为逐位不变）
	// /quit 恒由 app 处理：场景在时转给既有 handler（回显场景帧号、置 AppExit），
	// 不在时 app 自己回包；两条路都置退出旗标，帧边界 / 空场景等待都能干净收尾。
	router.setQuitHandler([this](const RpcRequest& request, RpcResponder responder) {
		quit.store(true);
		if (auto provider = providers.get(); provider && provider->apply) {
			provider->apply(request, std::move(responder));
			return;
		}
		responder.resolve(200, rpcQuitReplyJson(frame));
	});
	host.setApplier([this](const RpcRequest& request, RpcResponder responder) {
		dispatch(request, std::move(responder));
	});
	std::string error;
	if (!host.start(diagnostics().rpcHost, static_cast<int>(diagnostics().rpcPort),
			defaultRpcPluginPath(), error))
		if (auto* logger = KDXLogger::getInstance())
			logger->error("rpc: {}", error);  // 插件缺失 / ABI 不符 / bind 失败：降级关，不崩
}

void AppRpc::stop() { host.stop(); }

void AppRpc::poll() { host.poll(); }

bool AppRpc::running() const { return host.running(); }

std::function<void(std::shared_ptr<RpcProvider>)> AppRpc::providerSetter() {
	if (!host.running())
		return {};
	return [this](std::shared_ptr<RpcProvider> provider) { providers.set(std::move(provider)); };
}

std::function<void()> AppRpc::poller() {
	if (!host.running())
		return {};
	return [this] { host.poll(); };
}

void AppRpc::dispatch(const RpcRequest& request, RpcResponder responder) {
	router.dispatch(request, std::move(responder));
}

}  // namespace Knodax
