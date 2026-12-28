module;
#include <cstdio>
#include <cstdlib>
#include <cstring>
/**
 * kdx_rpc_fake_plugin —— 测试用的假 RPC 插件（只被 kdx_tests / rpc_host 测试加载）。
 *
 * 实现与真插件相同的 rpc_api 契约，但不开端口：`create` 记下宿主回调表并按模式
 * 起一个线程调一次 `host->request`，把 (status, body) 写进 `KDX_RPC_FAKE_LOG`。
 * `KDX_RPC_FAKE_MODE` 控制失败形态（握手拒绝 / 空函数 / 创建失败）与请求模式
 * （normal = 等测试 poll 兑现；hold = 等宿主停机结算；timeout = 等端点超时）。
 */
export module kdx_rpc_fake_plugin;

import kdxstd;
import rpc_api;

using namespace Knodax;

namespace {

const char* fakeMode() {
	const char* mode = std::getenv("KDX_RPC_FAKE_MODE");
	return mode != nullptr ? mode : "";
}

bool modeIs(const char* wanted) {
	return std::strcmp(fakeMode(), wanted) == 0;
}

void logLine(const char* text) {
	const char* path = std::getenv("KDX_RPC_FAKE_LOG");
	if (path == nullptr || path[0] == '\0')
		return;
	std::FILE* file = std::fopen(path, "a");
	if (file == nullptr)
		return;
	std::fputs(text, file);
	std::fputc('\n', file);
	std::fclose(file);
}

void writeFakeError(char* error, uint32_t errorSize, const char* text) {
	if (error == nullptr || errorSize == 0)
		return;
	const size_t n = std::strlen(text);
	const size_t copyN = n < errorSize - 1 ? n : errorSize - 1;
	std::memcpy(error, text, copyN);
	error[copyN] = '\0';
}

/** 假插件句柄：宿主回调 + 请求线程（destroy 时 join）。 */
struct FakePlugin {
	const RpcHostApi* host = nullptr;
	void* hostCtx = nullptr;
	std::thread worker;
};

/**
 * 请求线程体：调一次宿主回调并记录应答。
 * routeId 取环境变量（默认 0 = routes 端点，超时档最短），超时/停机由宿主结算。
 */
void runRequest(const RpcHostApi* host, void* hostCtx) {
	const char* routeText = std::getenv("KDX_RPC_FAKE_ROUTE");
	const auto routeId = routeText != nullptr ? static_cast<uint32_t>(std::atoi(routeText)) : 0u;
	int32_t status = 0;
	const char* body = nullptr;
	uint32_t size = 0;
	const bool ok = host->request(hostCtx, "GET", "/state", "", routeId, &status, &body, &size);
	char line[512]{};
	std::snprintf(line, sizeof line, "reply ok=%u status=%d body=%.400s", ok ? 1u : 0u, status,
		body != nullptr ? body : "(null)");
	logLine(line);
}

void* fakeCreate(const RpcHostApi* host, void* hostCtx, const char* bindHost, uint32_t port,
	char* error, uint32_t errorSize) noexcept {
	char line[256]{};
	std::snprintf(line, sizeof line, "create bind=%s port=%u", bindHost != nullptr ? bindHost : "(null)",
		port);
	logLine(line);
	if (modeIs("create_fail")) {
		writeFakeError(error, errorSize, "fake rpc create failed");
		return nullptr;
	}
	auto plugin = std::make_unique<FakePlugin>();
	plugin->host = host;
	plugin->hostCtx = hostCtx;
	plugin->worker = std::thread([host, hostCtx] { runRequest(host, hostCtx); });
	return plugin.release();
}

void fakeDestroy(void* handle) noexcept {
	logLine("destroy");
	auto* plugin = static_cast<FakePlugin*>(handle);
	if (plugin == nullptr)
		return;
	if (plugin->worker.joinable())
		plugin->worker.join();
	delete plugin;
}

const RpcPluginApi* fakeTableForMode() {
	static RpcPluginApi table{};
	table.abiVersion = modeIs("reject_version") ? 999u : kRpcApiVersion;
	table.structSize = modeIs("bad_size") ? 1u : static_cast<uint32_t>(sizeof(RpcPluginApi));
	table.create = modeIs("null_fn") ? nullptr : &fakeCreate;
	table.destroy = &fakeDestroy;
	return &table;
}

}  // namespace

extern "C" {
export const RpcPluginApi* kdx_rpc_plugin_v1(uint32_t hostAbiVersion) noexcept {
	if (modeIs("entry_null"))
		return nullptr;
	if (hostAbiVersion != kRpcApiVersion)
		return nullptr;
	return fakeTableForMode();
}
}
