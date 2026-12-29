module;
#include <doctest/doctest.h>
#include <cstdlib>
#include <sstream>
#include <string>
/**
 * test_rpc_host —— RPC 宿主支持库（kdxrpc_host，不属于引擎七层）与假插件的纯逻辑判据。
 *
 * 用真 `RpcHost` + 真 `dlopen` 加载测试假插件（kdx_rpc_fake_plugin，不开端口），断言：
 * 插件缺失/ABI 握手的每种失败都降级不崩、请求队列由 poll 兑现、超时 504、停机 503 结算，
 * 以及 `RpcRouter` 的 /quit 分流与「provider 注销后场景路由 503」。
 *
 * ## 变异红线
 *
 * R1 删掉 ABI 版本/结构大小/空函数表检查 →「握手失败拒绝」四条红；
 * R2 poll 不 drain 队列 →「请求经 poll 兑现」红；
 * R3 停机不结算 inFlight →「停机把在途结算成 503」红；
 * R4 超时不撤单/不返回 504 →「超时 504」红；
 * R5 RpcRouter 无 provider 时仍调空 apply（或回 200）→「provider 注销后 503」红；
 * R6 /quit 依赖 provider 才可用 →「无场景世界 /quit 也回包」红。
 */
export module test_rpc_host;

import kdxstd;
import kdxxjson;   // 手拼 JSON 文档已被 source_checks 禁（债-230）：夹具一律构造式
import file_io;
import rpc_host;
import debug_rpc;

namespace Knodax {
namespace {

std::string tempPath(const char* name) {
	return (std::filesystem::temp_directory_path() / name).string();
}

/** 设置环境变量（测试进程单线程；析构时清空假插件开关）。 */
void setEnv(const char* name, const char* value) {
#if defined(_WIN32)
	_putenv_s(name, value != nullptr ? value : "");
#else
	if (value != nullptr)
		setenv(name, value, 1);
	else
		unsetenv(name);
#endif
}

/** 读假插件写出的整份日志（文件不存在 = 空串）。 */
std::string readLog(const std::string& path) {
	if (auto text = Knodax::file_io::readText(path))
		return *text;
	return {};
}

/** 轮询日志直到出现 needle（或超时），返回最后一次读数。 */
std::string waitLog(const std::string& path, std::string_view needle, int maxMs) {
	for (int waited = 0; waited < maxMs; waited += 25) {
		std::string text = readLog(path);
		if (text.find(needle) != std::string::npos)
			return text;
		std::this_thread::sleep_for(std::chrono::milliseconds(25));
	}
	return readLog(path);
}

/** 假插件日志/模式环境（构造清文件，析构清变量）。 */
struct LogEnv {
	std::string path = tempPath("kdx_rpc_fake_host.log");
	explicit LogEnv(const char* mode = "") {
		std::filesystem::remove(path);
		setEnv("KDX_RPC_FAKE_LOG", path.c_str());
		setEnv("KDX_RPC_FAKE_MODE", mode);
	}
	~LogEnv() {
		setEnv("KDX_RPC_FAKE_LOG", nullptr);
		setEnv("KDX_RPC_FAKE_MODE", nullptr);
		std::filesystem::remove(path);
	}
};

}  // namespace

TEST_CASE("rpc_host：插件缺失 = start 失败、不崩、running 恒 false") {
	RpcHost host;
	std::string error;
	CHECK_FALSE(host.start("127.0.0.1", 65000, "/nonexistent/libkdxrpc.so", error));
	CHECK_FALSE(host.running());
	CHECK(error.find("cannot open RPC plugin") != std::string::npos);
	host.stop();  // 未启动 = 幂等早退
}

TEST_CASE("rpc_host：ABI 握手每种失败都拒绝加载") {
	struct Case {
		const char* mode;
		const char* needle;
	};
	const Case cases[] = {
		{"entry_null", "rejected ABI version"},
		{"reject_version", "ABI version"},
		{"bad_size", "table size"},
		{"null_fn", "null function pointers"},
		{"create_fail", "failed to start"},
	};
	for (const Case& c : cases) {
		LogEnv env(c.mode);
		RpcHost host;
		std::string error;
		CAPTURE(c.mode);
		CHECK_FALSE(host.start("127.0.0.1", 65000, KDX_FAKE_RPC_PLUGIN_PATH, error));
		CHECK_FALSE(host.running());
		CHECK(error.find(c.needle) != std::string::npos);
		if (std::string_view{c.mode} == "create_fail")
			CHECK(readLog(env.path).find("create") != std::string::npos);
	}
}

TEST_CASE("rpc_host：请求入队、poll 在帧边界兑现") {
	LogEnv env;
	RpcHost host;
	int applied = 0;
	host.setApplier([&applied](const RpcRequest& request, RpcResponder responder) {
		CHECK(request.method == "GET");
		CHECK(request.path == "/state");
		++applied;
		responder.resolve(200, nlohmann::json{{"ok", true}}.dump());
	});
	std::string error;
	REQUIRE(host.start("127.0.0.1", 65000, KDX_FAKE_RPC_PLUGIN_PATH, error));
	CHECK(host.running());
	// 假插件线程入队后等 poll：反复 poll 直到应答落日志。
	std::string finalLog;
	for (int i = 0; i < 200; ++i) {
		host.poll();
		finalLog = readLog(env.path);
		if (finalLog.find("reply") != std::string::npos)
			break;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	host.stop();
	const std::string logAfterStop = readLog(env.path);
	CHECK(applied == 1);
	CHECK(logAfterStop.find("create bind=127.0.0.1 port=65000") != std::string::npos);
	CHECK(logAfterStop.find("reply ok=1 status=200 body={\"ok\":true}") != std::string::npos);
	CHECK(logAfterStop.find("destroy") != std::string::npos);
}

TEST_CASE("rpc_host：停机把在途请求结算成 503（不等超时）") {
	LogEnv env;
	RpcHost host;
	host.setApplier([](const RpcRequest&, RpcResponder) {
		// 故意不兑现：模拟跨帧端点还握着句柄时场景卸载。
	});
	std::string error;
	REQUIRE(host.start("127.0.0.1", 65000, KDX_FAKE_RPC_PLUGIN_PATH, error));
	std::this_thread::sleep_for(std::chrono::milliseconds(100));  // 让假插件线程入队
	host.stop();
	const std::string log = readLog(env.path);
	INFO(log);
	CHECK(log.find("reply ok=1 status=503 body={\"ok\":false,\"error\":\"server stopping\"}")
		!= std::string::npos);
}

TEST_CASE("rpc_host：帧边界不跑 = 该端点超时 504") {
	LogEnv env;  // route 0（GET /）超时档 2000ms
	RpcHost host;
	host.setApplier([](const RpcRequest&, RpcResponder) {
		// 不 poll，也不兑现：等 wait_for 超时。
	});
	std::string error;
	REQUIRE(host.start("127.0.0.1", 65000, KDX_FAKE_RPC_PLUGIN_PATH, error));
	const std::string log = waitLog(env.path, "reply", 5000);
	INFO(log);
	CHECK(log.find("reply ok=1 status=504") != std::string::npos);
	CHECK(log.find("timeout: frame boundary did not run in time") != std::string::npos);
	host.stop();
}

TEST_CASE("rpc_router：/quit 无场景世界也回包、其余场景路由 503、provider 注销后回到 503") {
	RpcProviderRegistry providers;
	RpcRouter router(providers);
	bool quit = false;
	router.setQuitHandler([&quit](const RpcRequest&, RpcResponder responder) {
		quit = true;
		responder.resolve(200, nlohmann::json{{"ok", true}, {"frame", 7}}.dump());
	});

	auto call = [&router](const RpcRequest& request) {
		auto promise = std::make_shared<std::promise<RpcReply>>();
		auto future = promise->get_future();
		router.dispatch(request, RpcResponder{promise});
		REQUIRE(future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
		return future.get();
	};

	const RpcReply quitReply = call(RpcRequest{"POST", "/quit", ""});
	CHECK(quit);
	CHECK(quitReply.status == 200);
	CHECK(quitReply.body.find("\"frame\":7") != std::string::npos);

	const RpcReply noScene = call(RpcRequest{"GET", "/state", ""});
	CHECK(noScene.status == 503);
	CHECK(noScene.body.find("scene world unavailable") != std::string::npos);

	auto provider = std::make_shared<RpcProvider>();
	provider->apply = [](const RpcRequest&, RpcResponder responder) {
		responder.resolve(200, nlohmann::json{{"ok", true}, {"scene", 1}}.dump());
	};
	providers.set(provider);
	const RpcReply withScene = call(RpcRequest{"GET", "/state", ""});
	CHECK(withScene.status == 200);
	CHECK(withScene.body.find("\"scene\":1") != std::string::npos);

	providers.clear();  // 场景世界析构前注销
	const RpcReply afterUnload = call(RpcRequest{"GET", "/state", ""});
	CHECK(afterUnload.status == 503);
	CHECK(afterUnload.body.find("scene world unavailable") != std::string::npos);
}

TEST_CASE("rpc_provider_lease：析构顺序 = shutdown 在途结算 → 注销") {
	std::string log;
	auto provider = std::make_shared<RpcProvider>();
	provider->shutdown = [&log] { log += "shutdown;"; };
	{
		RpcProviderLease lease(provider, [&log](std::shared_ptr<RpcProvider> current) {
			log += current ? "set;" : "clear;";
		});
		CHECK(lease.active());
	}
	CHECK(log == "set;shutdown;clear;");
}

}  // namespace Knodax
