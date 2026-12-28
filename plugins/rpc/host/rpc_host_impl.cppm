module;
#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include <chrono>
#include <cstring>
#include <fmt/format.h>
/**
 * rpc_host 的实现分区（module rpc_host:impl;）：平台动态库薄封装、插件 ABI 握手、
 * 请求队列 / promise 超时与停机结算、帧边界 poll。
 */
module rpc_host:impl;

import rpc_host;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxlogger;
import rpc_api;             // 宿主↔插件窄 ABI 契约
import debug_rpc;           // RpcRequest / RpcReply / RpcResponder / RpcProvider
import debug_rpc_payload;   // rpcReject / rpcQuitReplyJson（运输层统一错误体与 /quit 回包）
import rpc_schema_generated;  // 每端点超时档 + 路由身份（routeId 从插件注册闭包带下来）

namespace Knodax {
namespace {

using PluginEntryFn = RpcPluginEntry;

/** 把 dlsym 的 void* 安全落到函数指针（避免对象/函数指针强转告警）。 */
template <typename Fn>
[[nodiscard]] Fn symbolAs(void* symbol) {
	static_assert(sizeof(Fn) == sizeof(symbol));
	Fn fn = nullptr;
	std::memcpy(&fn, &symbol, sizeof(fn));
	return fn;
}

/** 运输层错误体（统一形状 `{"ok":false,"error":...}`；命令级错误由 applier 自行构造）。 */
[[nodiscard]] std::string errorBody(std::string_view message) {
	std::string out = R"({"ok":false,"error":")";
	for (const char c : message) {
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (static_cast<unsigned char>(c) < 0x20)
				out += '?';
			else
				out += c;
			break;
		}
	}
	out += "\"}";
	return out;
}

/** 检查插件函数表字段齐不齐；缺任一函数指针即拒（否则运行期空调用）。 */
[[nodiscard]] bool validApiTable(const RpcPluginApi& api) {
	return api.create != nullptr && api.destroy != nullptr;
}

/** 是否明确不是 loopback（非 loopback 绑定 = 无鉴权调试面暴露到网络，要出声）。 */
[[nodiscard]] bool isNonLoopback(std::string_view host) {
	return host != "127.0.0.1" && host != "localhost" && host != "::1";
}

}  // namespace

struct RpcHost::Impl {
	/** 动态库薄封装（不引 Boost.DLL；Linux/macOS dlopen，Windows LoadLibrary，同 audio_host）。 */
	struct LibraryHandle {
#if defined(_WIN32)
		HMODULE handle = nullptr;

		[[nodiscard]] bool open(std::string_view path, std::string& error) {
			handle = ::LoadLibraryA(std::string{path}.c_str());
			if (handle == nullptr) {
				error = fmt::format("LoadLibrary failed (error {})", ::GetLastError());
				return false;
			}
			return true;
		}

		[[nodiscard]] void* symbol(const char* name, std::string& error) const {
			const FARPROC found = ::GetProcAddress(handle, name);
			if (found == nullptr) {
				error = fmt::format("GetProcAddress failed (error {})", ::GetLastError());
				return nullptr;
			}
			void* out = nullptr;
			static_assert(sizeof(out) == sizeof(found));
			std::memcpy(&out, &found, sizeof(out));
			return out;
		}

		void close() {
			if (handle != nullptr) {
				::FreeLibrary(handle);
				handle = nullptr;
			}
		}
#else
		void* handle = nullptr;

		[[nodiscard]] bool open(std::string_view path, std::string& error) {
			handle = ::dlopen(std::string{path}.c_str(), RTLD_NOW | RTLD_LOCAL);
			if (handle == nullptr) {
				const char* why = ::dlerror();
				error = why != nullptr ? why : "dlopen failed";
				return false;
			}
			return true;
		}

		[[nodiscard]] void* symbol(const char* name, std::string& error) const {
			::dlerror();
			void* found = ::dlsym(handle, name);
			if (found == nullptr) {
				const char* why = ::dlerror();
				error = why != nullptr ? why : "dlsym failed";
			}
			return found;
		}

		void close() {
			if (handle != nullptr) {
				::dlclose(handle);
				handle = nullptr;
			}
		}
#endif
	};

	/** 队列条目（原始请求 + 待兑现 promise——超时/停机按 promise 指针认领结算）。 */
	struct Pending {
		RpcRequest request;
		std::shared_ptr<std::promise<RpcReply>> reply;
	};

	LibraryHandle library;          // 插件动态库
	const RpcPluginApi* api = nullptr;  // 插件函数表（插件静态持有）
	void* plugin = nullptr;         // 插件句柄（create 返回）
	RpcHostApi hostApi;             // 交给插件的宿主回调表
	std::mutex mutex;               // 保护 started / stopping / queue / inFlight
	std::deque<Pending> queue;       // 待帧边界消费（引擎线程 poll() drain）
	std::vector<std::shared_ptr<std::promise<RpcReply>>> inFlight;  // 在途（HTTP 线程自注销）
	Applier applier;                // 帧边界执行器（装配期设置，start 后不再改）
	bool started = false;           // 插件功能在跑（mutex 保护：HTTP 线程也读）
	bool stopping = false;          // 停机结算中（mutex 保护：新请求直接 503）

	/** 插件 HTTP 线程 → 宿主队列的入口（函数表里唯一的回调）。 */
	static bool requestThunk(void* self, const char* method, const char* path, const char* body,
		uint32_t routeId, int32_t* outStatus, const char** outBody, uint32_t* outBodySize) noexcept;

	/** 入队 + 等帧边界兑现（超时 = 该端点 timeout_ms；停机 / 未装配 = 503）。 */
	RpcReply awaitReply(const RpcRequest& request, RpcRouteId route);
};

bool RpcHost::Impl::requestThunk(void* self, const char* method, const char* path,
	const char* body, uint32_t routeId, int32_t* outStatus, const char** outBody,
	uint32_t* outBodySize) noexcept {
	if (self == nullptr || outStatus == nullptr || outBody == nullptr || outBodySize == nullptr)
		return false;
	*outBody = nullptr;
	*outBodySize = 0;
	if (method == nullptr || path == nullptr || routeId >= kRpcRouteCount) {
		static constexpr std::string_view kBadRequest = R"({"ok":false,"error":"invalid rpc request"})";
		*outStatus = 503;
		*outBody = kBadRequest.data();
		*outBodySize = static_cast<uint32_t>(kBadRequest.size());
		return false;
	}
	try {
		auto* p = static_cast<Impl*>(self);
		RpcReply reply = p->awaitReply(
			RpcRequest{std::string{method}, std::string{path}, body != nullptr ? std::string{body} : std::string{}},
			static_cast<RpcRouteId>(routeId));
		// body 的存活期 = 该 HTTP 线程的下一次 request 调用（thread_local 兜住"插件在
		// request 返回后才写响应"这一实际用法）；插件必须在下次调用前拷走。
		thread_local std::string lastReplyBody;
		lastReplyBody = std::move(reply.body);
		*outStatus = reply.status;
		*outBody = lastReplyBody.c_str();
		*outBodySize = static_cast<uint32_t>(lastReplyBody.size());
		return true;
	} catch (...) {
		static constexpr std::string_view kFailure = R"({"ok":false,"error":"rpc host failure"})";
		*outStatus = 500;
		*outBody = kFailure.data();
		*outBodySize = static_cast<uint32_t>(kFailure.size());
		return false;
	}
}

RpcReply RpcHost::Impl::awaitReply(const RpcRequest& request, RpcRouteId route) {
	auto reply = std::make_shared<std::promise<RpcReply>>();
	auto future = reply->get_future();
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (!started || stopping)
			return RpcReply{503, errorBody(stopping ? "server stopping" : "server not started")};
		if (!applier)
			return RpcReply{503, errorBody("no applier (server not wired)")};
		inFlight.push_back(reply);
		queue.push_back(Pending{request, reply});
	}

	// 超时 = 该端点在能力清单里登记的那一档（注册期把身份绑进闭包，故这里不必按路径反查）。
	const auto timeout = std::chrono::milliseconds(rpcRouteById(route).timeoutMs);
	if (future.wait_for(timeout) != std::future_status::ready) {
		// 尽力撤单：还躺在队列里就丢弃（已交 applier 的撤不掉——晚一步套用，无害）
		std::lock_guard<std::mutex> lock(mutex);
		auto queued = std::ranges::find_if(queue,
			[&reply](const Pending& e) { return e.reply == reply; });
		if (queued != queue.end())
			queue.erase(queued);
		auto tracked = std::ranges::find(inFlight, reply);
		if (tracked != inFlight.end())
			inFlight.erase(tracked);
		return RpcReply{504, errorBody("timeout: frame boundary did not run in time")};
	}
	{
		std::lock_guard<std::mutex> lock(mutex);
		auto tracked = std::ranges::find(inFlight, reply);
		if (tracked != inFlight.end())
			inFlight.erase(tracked);
	}
	try {
		return future.get();
	} catch (const std::future_error&) {
		return RpcReply{503, errorBody("reply dropped before it was produced")};
	}
}

RpcRouter::RpcRouter(RpcProviderRegistry& providers) : providers(providers) {}

void RpcRouter::setQuitHandler(QuitHandler handler) { quitHandler = std::move(handler); }

void RpcRouter::dispatch(const RpcRequest& request, RpcResponder responder) {
	// 路由身份只从生成表查（不写路径字面量 = 单源不回退）；未知路由不会到 applier
	// （插件只注册表内路由），这里按场景路由兜底。
	std::optional<RpcRouteId> route;
	for (const auto& def : kRpcRoutes) {
		if (def.path == request.path && def.methodText == request.method) {
			route = def.id;
			break;
		}
	}
	if (route && *route == RpcRouteId::quit) {
		if (quitHandler) {
			quitHandler(request, std::move(responder));
			return;
		}
		responder.resolve(200, rpcQuitReplyJson(0));
		return;
	}
	auto provider = providers.get();
	if (!provider || !provider->apply) {
		rpcReject(responder, 503, "scene world unavailable");
		return;
	}
	provider->apply(request, std::move(responder));
}

void RpcProviderRegistry::set(std::shared_ptr<RpcProvider> provider) {
	std::lock_guard<std::mutex> lock(mutex);
	current = std::move(provider);
}

std::shared_ptr<RpcProvider> RpcProviderRegistry::get() const {
	std::lock_guard<std::mutex> lock(mutex);
	return current;
}

void RpcProviderRegistry::clear() { set(nullptr); }

RpcProviderLease::RpcProviderLease(std::shared_ptr<RpcProvider> provider,
	std::function<void(std::shared_ptr<RpcProvider>)> setter)
	: provider(std::move(provider)), setter(std::move(setter)) {
	if (this->setter)
		this->setter(this->provider);
}

RpcProviderLease::~RpcProviderLease() {
	if (!provider)
		return;
	if (provider->shutdown)
		provider->shutdown();
	if (setter)
		setter(nullptr);
	provider.reset();
}

RpcProviderLease::RpcProviderLease(RpcProviderLease&& other) noexcept
	: provider(std::move(other.provider)), setter(std::move(other.setter)) {
	other.provider.reset();
	other.setter = {};
}

RpcProviderLease& RpcProviderLease::operator=(RpcProviderLease&& other) noexcept {
	if (this == &other)
		return *this;
	if (provider) {
		if (provider->shutdown)
			provider->shutdown();
		if (setter)
			setter(nullptr);
	}
	provider = std::move(other.provider);
	setter = std::move(other.setter);
	other.provider.reset();
	other.setter = {};
	return *this;
}

RpcHost::RpcHost() : impl(std::make_unique<Impl>()) {}

RpcHost::~RpcHost() { stop(); }  // 幂等兜底（未 start = 早退）

void RpcHost::setApplier(Applier applier) {
	// 装配期单线程写（start 之前）——poll() 据此在锁外读是同一线程，无数据竞争
	if (impl)
		impl->applier = std::move(applier);
}

bool RpcHost::running() const {
	if (!impl)
		return false;
	std::lock_guard<std::mutex> lock(impl->mutex);
	return impl->started;
}

bool RpcHost::start(std::string bindHost, int port, std::string_view pluginPath,
	std::string& error) {
	if (!impl)
		return false;
	Impl* p = impl.get();
	{
		std::lock_guard<std::mutex> lock(p->mutex);
		if (p->started)
			return true;
	}
	if (port < 1 || port > 65535) {
		error = fmt::format("invalid RPC port {}", port);
		return false;
	}
	if (!p->library.open(pluginPath, error)) {
		error = fmt::format("cannot open RPC plugin '{}': {}", pluginPath, error);
		return false;
	}
	void* entrySymbol = p->library.symbol(std::string{kRpcPluginEntryName}.c_str(), error);
	if (entrySymbol == nullptr) {
		error = fmt::format("RPC plugin '{}' missing entry '{}': {}", pluginPath,
			kRpcPluginEntryName, error);
		p->library.close();
		return false;
	}
	const PluginEntryFn entry = symbolAs<PluginEntryFn>(entrySymbol);
	const RpcPluginApi* api = entry(kRpcApiVersion);
	if (api == nullptr) {
		error = fmt::format("RPC plugin '{}' rejected ABI version {}", pluginPath, kRpcApiVersion);
		p->library.close();
		return false;
	}
	if (api->abiVersion != kRpcApiVersion) {
		error = fmt::format("RPC plugin '{}' ABI version {} != host {}", pluginPath, api->abiVersion,
			kRpcApiVersion);
		p->library.close();
		return false;
	}
	if (api->structSize != sizeof(RpcPluginApi)) {
		error = fmt::format("RPC plugin '{}' table size {} != host {}", pluginPath, api->structSize,
			sizeof(RpcPluginApi));
		p->library.close();
		return false;
	}
	if (!validApiTable(*api)) {
		error = fmt::format("RPC plugin '{}' has null function pointers", pluginPath);
		p->library.close();
		return false;
	}
	p->api = api;
	p->hostApi = RpcHostApi{.abiVersion = kRpcApiVersion,
		.structSize = sizeof(RpcHostApi), .request = &Impl::requestThunk};
	{
		// 插件 create 一返回就可能有 HTTP 线程调 requestThunk：先置 started 再 create，
		// 失败再回滚（与旧 DebugRpcServer「先 bind 再起线程」的可信返回值同语义）。
		std::lock_guard<std::mutex> lock(p->mutex);
		p->started = true;
		p->stopping = false;
	}
	char errBuf[256]{};
	p->plugin = api->create(&p->hostApi, p, bindHost.c_str(), static_cast<uint32_t>(port),
		errBuf, sizeof errBuf);
	if (p->plugin == nullptr) {
		error = fmt::format("RPC plugin '{}' failed to start on {}:{}: {}", pluginPath, bindHost,
			port, errBuf[0] != '\0' ? errBuf : "(no plugin error)");
		{
			std::lock_guard<std::mutex> lock(p->mutex);
			p->started = false;
		}
		p->api = nullptr;
		p->library.close();
		return false;
	}
	if (auto* logger = KDXLogger::getInstance()) {
		if (isNonLoopback(bindHost))
			logger->warn("rpc: 绑定非 loopback 地址 {}（调试面无鉴权，只应在可信网络使用）",
				bindHost);
		logger->info("rpc: HTTP RPC 监听 {}:{}（{} 条路由；插件 {}）", bindHost, port,
			kRpcRouteCount, pluginPath);
	}
	return true;
}

void RpcHost::stop() {
	if (!impl)
		return;
	Impl* p = impl.get();
	{
		std::lock_guard<std::mutex> lock(p->mutex);
		if (!p->started)
			return;
		// 先结算后关监听：在途请求立刻拿 503（含已交 applier 但未兑现的），不等超时
		p->stopping = true;
		for (const auto& reply : p->inFlight) {
			try {
				reply->set_value(RpcReply{503, errorBody("server stopping")});
			} catch (const std::future_error&) {
				// 已被 applier 兑现：幂等 no-op
			}
		}
		p->queue.clear();  // 未交 applier 的条目一并丢弃（promise 已在上面 503）
		p->inFlight.clear();
	}
	// 插件 destroy = 停监听 + join HTTP 线程；此后函数表与库才可卸载（顺序反了就是
	// "库已卸、函数表还在用"，同 audio_host 的 unmount 纪律）。
	if (p->api != nullptr && p->plugin != nullptr && p->api->destroy != nullptr)
		p->api->destroy(p->plugin);
	p->plugin = nullptr;
	p->api = nullptr;
	p->library.close();
	{
		std::lock_guard<std::mutex> lock(p->mutex);
		p->started = false;
		p->stopping = false;
	}
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rpc: 已停机（在途请求全部 503）");
}

void RpcHost::poll() {
	if (!impl)
		return;
	Impl* p = impl.get();
	std::deque<Impl::Pending> batch;
	{
		std::lock_guard<std::mutex> lock(p->mutex);
		if (!p->started || p->queue.empty())
			return;  // 空队列零开销（每帧帧首必经）
		batch.swap(p->queue);
	}
	// applier 在锁外调用（装配期已设、不再改）——applier 内不得回调本对象，防死锁
	for (auto& pending : batch) {
		if (!p->applier) {
			try {
				pending.reply->set_value(RpcReply{503, errorBody("no applier (server not wired)")});
			} catch (const std::future_error&) {
			}
			continue;
		}
		p->applier(pending.request, RpcResponder(pending.reply));
	}
}

}  // namespace Knodax
