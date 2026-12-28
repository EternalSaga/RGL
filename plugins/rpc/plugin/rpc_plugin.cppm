module;
#include <httplib.h>  // cpp-httplib（header-only；只活在本插件动态库，不进任何引擎库）
/**
 * rpc_plugin —— RPC 调试/自动化子系统的**HTTP 插件**（独立动态库 `kdxrpc`）。
 *
 * ## 为什么是插件
 *
 * HTTP 服务器（cpp-httplib）、监听线程和端口探测都是调试/自动化面的全部运行时成本，
 * 而它们对渲染内核零贡献。做成动态库后，打包版可以不装（CMake `KDX_RPC_PLUGIN=OFF`
 * 或缺文件），攻击面只剩一个降级日志；开发版照常开。
 *
 * ## 契约
 *
 * 宿主与插件之间只有 `rpc_api` 的窄 ABI：本插件遍历 `rpc_schema_generated` 的生成表注册
 * 路由，把 (method, path, body, routeId) 交给宿主回调，再把宿主给的应答写进 HTTP 响应。
 * 它**不持有** registry / renderer / 资产表，也不做 schema 校验或 JSON 语义。
 *
 * ## 线程/生命周期
 *
 * `create` = 探端口（已有监听者则拒绝）→ bind → 起监听线程；`destroy` = stop → join →
 * 释放。HTTP 线程只经宿主回调入队，执行仍在引擎线程帧边界。
 */
export module rpc_plugin;

import kdxstd;
import rpc_api;
import rpc_schema_generated;  // 路由表（注册循环的唯一来源；真相源 = kdx/rpc_schema.lua）

namespace Knodax {
namespace {

/** 插件句柄：HTTP 服务 + 监听线程（宿主只经 rpc_api 持有它的 void*）。 */
struct Plugin {
	const RpcHostApi* host = nullptr;  // 宿主回调表（插件静态持有）
	void* hostCtx = nullptr;           // 宿主对象（request 的 self）
	httplib::Server server;            // 同步版监听（bind_to_port → listen_after_bind）
	std::thread listener;              // 监听线程（listen_after_bind 阻塞到 destroy）
};

/** 把可读原因写进宿主提供的错误缓冲区（截断但保证 NUL 结尾）。 */
void writeError(char* error, uint32_t errorSize, std::string_view text) {
	if (error == nullptr || errorSize == 0)
		return;
	const size_t copyN = text.size() < errorSize - 1 ? text.size() : errorSize - 1;
	for (size_t i = 0; i < copyN; ++i)
		error[i] = text[i];
	error[copyN] = '\0';
}

/** 写 JSON 应答体（content-type 固定；状态码沿用宿主给的）。 */
void respondJson(httplib::Response& res, int status, const char* body, uint32_t size) {
	res.status = status;
	res.set_content(body, size, "application/json; charset=utf-8");
}

/**
 * 一次 HTTP 请求 → 宿主队列 → 回包。
 *
 * 宿主回调阻塞到帧边界兑现 / 超时 / 停机；body 指针只在回调期间有效，所以这里当场
 * 拷进 httplib 的响应（`set_content` 拷贝）。
 */
void handleRequest(Plugin& plugin, RpcRouteId id, const httplib::Request& req,
	httplib::Response& res) {
	int32_t status = 500;
	const char* body = nullptr;
	uint32_t size = 0;
	bool ok = false;
	if (plugin.host != nullptr && plugin.host->request != nullptr)
		ok = plugin.host->request(plugin.hostCtx, req.method.c_str(), req.path.c_str(),
			req.body.c_str(), static_cast<uint32_t>(id), &status, &body, &size);
	if (body != nullptr && size > 0) {
		respondJson(res, ok || status >= 400 ? status : 500, body, size);
		return;
	}
	static constexpr std::string_view kNoReply =
		R"({"ok":false,"error":"rpc host returned no reply"})";
	respondJson(res, 503, kNoReply.data(), static_cast<uint32_t>(kNoReply.size()));
}

/** 遍历生成表逐条注册（手写路径字面量在这里不存在 = 单源不回退）。 */
void registerRoutes(Plugin& plugin) {
	for (const auto& route : kRpcRoutes) {
		auto handler = [&plugin, id = route.id](const httplib::Request& req,
						 httplib::Response& res) { handleRequest(plugin, id, req, res); };
		// 不写 default：方法只有生成表里四档，第五档（schema 写错）在生成物里就编不过。
		switch (route.method) {
		case RpcRouteMethod::GET: plugin.server.Get(std::string(route.path), handler); break;
		case RpcRouteMethod::POST: plugin.server.Post(std::string(route.path), handler); break;
		case RpcRouteMethod::PUT: plugin.server.Put(std::string(route.path), handler); break;
		case RpcRouteMethod::Delete:
			plugin.server.Delete(std::string(route.path), handler);
			break;
		}
	}
	// httplib 对**所有** status≥400 都回调 error handler（返回值只控制 range 应用），
	// 故只补空体：自家 handler 自产的 400/404/409/503/504 载荷不能被覆盖。
	plugin.server.set_error_handler([](const httplib::Request&, httplib::Response& res) {
		if (res.body.empty())
			res.set_content(R"({"ok":false,"error":"unknown route"})",
				"application/json; charset=utf-8");
	});
}

/**
 * 起服务（`RpcPluginApi::create`）：探端口 → bind → 监听线程。
 * @return 插件句柄；nullptr = 失败（原因写 error）
 */
void* rpcCreate(const RpcHostApi* host, void* hostCtx, const char* bindHost, uint32_t port,
	char* error, uint32_t errorSize) noexcept {
	try {
		if (host == nullptr || host->request == nullptr) {
			writeError(error, errorSize, "host callback table is incomplete");
			return nullptr;
		}
		const std::string hostText = bindHost != nullptr && bindHost[0] != '\0' ? bindHost
									 : std::string{"127.0.0.1"};
		auto plugin = std::make_unique<Plugin>();
		plugin->host = host;
		plugin->hostCtx = hostCtx;
		registerRoutes(*plugin);

		// bind 前探端口：cpp-httplib 在 Linux 启用 SO_REUSEPORT，多实例可同时"bind 成功"，
		// 连接却被内核按四元组哈希分流（症状 = 请求随机打到别的实例、两边日志都说监听成功）。
		// 能连上 = 已有监听者，直接拒绝并说清原因，胜过静默分流。
		{
			httplib::Client probe(hostText, static_cast<int>(port));
			probe.set_connection_timeout(std::chrono::milliseconds(1000));
			probe.set_read_timeout(std::chrono::milliseconds(1000));
			if (probe.Get("/")) {
				writeError(error, errorSize,
					"another process is already listening (SO_REUSEPORT would split "
					"requests); stop it first (pgrep -cx kdx)");
				return nullptr;
			}
		}
		if (!plugin->server.bind_to_port(hostText, static_cast<int>(port))) {
			writeError(error, errorSize, "bind failed (port in use or no permission)");
			return nullptr;
		}
		Plugin* raw = plugin.get();
		raw->listener = std::thread([raw] { raw->server.listen_after_bind(); });
		return plugin.release();
	} catch (const std::exception& e) {
		writeError(error, errorSize, e.what());
		return nullptr;
	} catch (...) {
		writeError(error, errorSize, "unknown exception");
		return nullptr;
	}
}

/** 停服务（`RpcPluginApi::destroy`）：stop → join → 释放；nullptr 安全。 */
void rpcDestroy(void* handle) noexcept {
	auto* plugin = static_cast<Plugin*>(handle);
	if (plugin == nullptr)
		return;
	plugin->server.stop();
	if (plugin->listener.joinable())
		plugin->listener.join();
	delete plugin;
}

/** 函数表（插件静态持有；abiVersion/structSize 是握手字段）。 */
const RpcPluginApi* pluginTable() {
	static const RpcPluginApi table = [] {
		RpcPluginApi api;
		api.abiVersion = kRpcApiVersion;
		api.structSize = sizeof(RpcPluginApi);
		api.create = &rpcCreate;
		api.destroy = &rpcDestroy;
		return api;
	}();
	return &table;
}

}  // namespace
}  // namespace Knodax

extern "C" {
/** 插件入口：`RpcPluginEntry` 的 C 符号（名字与签名见 rpc_api）。 */
export const Knodax::RpcPluginApi* kdx_rpc_plugin_v1(uint32_t hostAbiVersion) noexcept {
	if (hostAbiVersion != Knodax::kRpcApiVersion)
		return nullptr;
	return Knodax::pluginTable();
}
}
