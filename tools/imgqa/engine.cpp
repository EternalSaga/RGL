// 引擎会话层：rgl 子进程生命周期 + httplib RPC 客户端。
//
// 四层缝（B5 拆文件 + 本批）：本文件 = **会话**（profile 目录之外的一切）；`engine_profile.cpp` =
// **配置语义**（把 ProfileOpts 翻译成 lua）；`engine_lua_edit.cpp` = **lua 文本编辑原语**；
// `engine_spv.cpp` = **SPV 新鲜度守卫**（只比 spv 与它自己的源闭包，不认识会话）。
// 本层不认识任何一份 lua 文件的名字，配置层也不 fork 进程——改超时/重试口径动这里，
// 加一个诊断键动那里。

#include "imgqa.h"
#include "engine_profile_gates.h"  // ensureRpcProfileForm（runEngineOnce 先铺 RPC 形态再驱动）
#include "engine_spv.h"  // checkShadersFresh（拆出：本文件加 /readback 后顶到 500 行）
#include "readback.h"  // Engine::readback 的回包类型（定义处；imgqa.h 只前置声明）

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>  // CreateProcess / WaitForSingleObject（fork/exec 在 Windows 上的等价路）
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <thread>

#include <httplib.h>
#include <nlohmann/json.hpp>

import raw_image;  // kRawReadbackAttachments（回读条数下界的唯一来源；只 import 这一枚契约模块,
                   // 理由同 `readback.cpp` 头注：不 import `capture_sink`，投影口径不是本层的事）

namespace fs = std::filesystem;
using nlohmann::json;

namespace RGL::imgqa {

const std::string& projectRoot()
{
    static const std::string root = [] {
        if (const char* env = std::getenv("RGL_ROOT"); env && *env)
            return std::string(env);
        return std::string(RGL_SOURCE_DIR);
    }();
    return root;
}

/// 引擎运行目录（声明在 `imgqa.h`，`blend_lit.cpp` 也吃它）。原先住本文件的匿名 namespace，
/// 提出来的理由不是"要给外面用"这一句空话，而是：`blend_lit.cpp` 要按**同一条基准**把
/// `/shot` 出的相对路径拼成绝对路径去读图，自己再拼一遍 `projectRoot() + "/build/rgl"` 就是
/// 第二份真相，而运行期可搬运（RGL_ROOT 覆盖 projectRoot）那条性质会跟着丢。
std::string buildRglDir() { return projectRoot() + "/build/rgl"; }

// ── Engine ─────────────────────────────────────────────────────────────────

// 进程层的跨平台薄封装：POSIX 用 pid_t + waitpid，Windows 用 HANDLE +
// WaitForSingleObject。会话层其余部分（HTTP/JSON/判据）两平台逐字共用。
#ifdef _WIN32
using ProcId = int64_t;  // 由 HANDLE 强转，-1 = 无进程
#else
using ProcId = pid_t;
#endif

namespace {

bool procTryWait(ProcId pid, int* code, bool block)
{
#ifdef _WIN32
    HANDLE h = reinterpret_cast<HANDLE>(pid);
    if (::WaitForSingleObject(h, block ? INFINITE : 0) != WAIT_OBJECT_0)
        return false;
    DWORD ec = 0;
    ::GetExitCodeProcess(h, &ec);
    *code = static_cast<int>(ec);
    return true;
#else
    int st = 0;
    if (::waitpid(pid, &st, block ? 0 : WNOHANG) != pid)
        return false;
    *code = st;
    return true;
#endif
}

void procClose(ProcId pid)
{
#ifdef _WIN32
    if (pid != -1)
        ::CloseHandle(reinterpret_cast<HANDLE>(pid));
#else
    (void)pid;
#endif
}

void procKill(ProcId pid)
{
    if (pid == -1)
        return;
#ifdef _WIN32
    HANDLE h = reinterpret_cast<HANDLE>(pid);
    ::TerminateProcess(h, 1);
    ::WaitForSingleObject(h, INFINITE);
    ::CloseHandle(h);
#else
    ::kill(pid, SIGTERM);
    int st = 0;
    ::waitpid(pid, &st, 0);
#endif
}

/// wait status / 退出码 → 文案里的退出码（POSIX 被信号杀给 -1，Windows 直接是码）。
#ifdef _WIN32
std::string exitCodeText(int code) { return std::to_string(code); }
std::string signalText(int) { return "0"; }
#else
std::string exitCodeText(int st) { return std::to_string(WIFEXITED(st) ? WEXITSTATUS(st) : -1); }
std::string signalText(int st) { return std::to_string(WIFSIGNALED(st) ? WTERMSIG(st) : 0); }
#endif

#ifdef _WIN32
/// Windows 子进程：CreateProcess 接 logPath 做 stdout/stderr，cwd = build/rgl，
/// RGL_CONFIG_DIR 临时写进父进程环境块（子进程继承），返回后恢复。fork+exec 在
/// Windows 没有等价语义，故单列一档；失败一律抛，不让"会话没起来"伪装成 RPC 超时。
ProcId spawnEngine(const std::string& bin, const std::string& logPath,
    const std::string& profileDir)
{
    char prev[4096]{};
    const DWORD n = ::GetEnvironmentVariableA("RGL_CONFIG_DIR", prev, sizeof prev);
    const bool hadPrev = n > 0 && n < sizeof prev;
    const std::string oldValue = hadPrev ? std::string(prev, n) : std::string{};
    ::SetEnvironmentVariableA("RGL_CONFIG_DIR", profileDir.c_str());

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE log = ::CreateFileA(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOA si{};  // C++ 聚合初始化只给 cb 会撞 -Wmissing-field-initializers
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = log;
    si.hStdError = log;
    PROCESS_INFORMATION pi{};
    std::string cmd = "\"" + bin + "\"";
    const BOOL ok = ::CreateProcessA(nullptr, cmd.data(), nullptr, &sa, TRUE, 0, nullptr,
        buildRglDir().c_str(), &si, &pi);
    const DWORD err = ok ? 0 : ::GetLastError();
    if (log != INVALID_HANDLE_VALUE)
        ::CloseHandle(log);
    if (hadPrev)
        ::SetEnvironmentVariableA("RGL_CONFIG_DIR", oldValue.c_str());
    else
        ::SetEnvironmentVariableA("RGL_CONFIG_DIR", nullptr);
    if (!ok)
        throw std::runtime_error("CreateProcess 引擎失败（GetLastError="
            + std::to_string(err) + "）");
    ::CloseHandle(pi.hThread);
    return reinterpret_cast<ProcId>(pi.hProcess);
}
#else
/// POSIX 子进程侧的全部动作（fork 之后才跑）：切 CWD → stdout/stderr 接日志 → exec。
/// **不得抛**：异常穿不过 `execl`，失败只能以非零码报出去（120/121/127 各指一处）。
void execEngineChild(const std::string& bin, const std::string& logPath,
    const std::string& profileDir)
{
    if (::chdir(buildRglDir().c_str()) != 0)
        _exit(120);
    if (freopen(logPath.c_str(), "wb", stdout) == nullptr)
        _exit(121);
    dup2(fileno(stdout), fileno(stderr));
    setenv("RGL_CONFIG_DIR", profileDir.c_str(), 1);
    execl(bin.c_str(), "rgl", static_cast<char*>(nullptr));
    _exit(127);
}
#endif

}  // namespace

struct Engine::Impl {
    std::string profileDir;
    int port;
    ProcId pid = -1;
    std::string logPath;
    std::unique_ptr<httplib::Client> http;

    void killTree()
    {
        procKill(pid);
        pid = -1;
    }
};

// ── 失败归因的纯文本层（logTail / burstAnchorMissError / burstAnchorEchoError）已搬进
//    `engine_forensics.cpp`：那三枚不碰子进程、不碰 HTTP 会话，且是 selftest 直接喂合成值
//    的对象 ⟹ 与「会话 + 进程生命周期」不同寿命（拆的判据 = 生命周期，不是行数；同
//    `engine_spv.cpp` 那次「本文件加东西顶到 500 行」的先例）。

Engine::Engine(std::string profileDir, int port) : impl_(new Impl{.profileDir = profileDir, .port = port})
{
    // 新鲜度守卫先于一切（所有引擎驱动路径统一受护，见 checkShadersFresh 注释）。
    checkShadersFresh();
    // 单实例纪律：pgrep 用 returncode 判存在。**不要**拿 `pgrep -c` 的 stdout 判真假
    // ——没找到时它打印 "0"，非空 → 误判成"有残留"而永远拒跑（本轮真实踩过）。
    if (std::system("pgrep -x rgl >/dev/null 2>&1") == 0)
        throw std::runtime_error(
            "已有 rgl 进程在跑。imgqa 要求单实例——并行实例会互相遮挡合成，同时扭曲画面与帧率");

#ifdef _WIN32
    const std::string bin = buildRglDir() + "/rgl.exe";
#else
    const std::string bin = buildRglDir() + "/rgl";
#endif
    impl_->logPath = buildRglDir() + "/imgqa_run.log";
    std::fflush(stdout);  // fork/CreateProcess 前 flush，理由见 runEngineOnce 同处注释
    std::fflush(stderr);
#ifdef _WIN32
    const ProcId pid = spawnEngine(bin, impl_->logPath, impl_->profileDir);
#else
    const pid_t pid = ::fork();
    if (pid < 0)
        throw std::runtime_error("fork 失败");
    if (pid == 0)
        execEngineChild(bin, impl_->logPath, impl_->profileDir);
#endif
    impl_->pid = pid;
    impl_->http = std::make_unique<httplib::Client>("127.0.0.1", port);
    impl_->http->set_connection_timeout(2, 0);
    impl_->http->set_read_timeout(20, 0);

    // 等 RPC 就绪（引擎启动要过 shader 反射/cubemap 卷积，数秒级；期间进程可能因配置
    // 错误退出——那要立刻报错并把日志路径给出，否则排查者对着超时猜）。
    //
    // **「配置写出来必须能被引擎接受」的自检本体**：RPC 就绪 ⟺ 引擎走完了全部配置加载
    // （ConfigLoadFailed 抛在 RPC 挂起之前）⟹ 本函数返回 = 写出的每个 profile 都被引擎
    // 接受；失败 = 配置没被接受，异常必须带日志尾部（logTail 注释：缺陷 B 的教训——
    // 「只测正则命中数」的自检恰恰放过了「语法合法但语义是嵌套表」的写坏形态）。
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (std::chrono::steady_clock::now() < deadline) {
        int st = 0;
        if (procTryWait(pid, &st, false)) {
            procClose(pid);
            impl_->pid = -1;
            throw std::runtime_error("引擎提前退出（exit="
                + exitCodeText(st) + ", signal=" + signalText(st)
                + "）= 写出的配置没被引擎接受，见 " + impl_->logPath + logTail(impl_->logPath));
        }
        if (impl_->http->Get("/"))
            return;
        // 10ms（原 250ms，债-89）：`GET /` 只在**帧边界**被 drain，就绪检测落在第几帧 =
        // 轮询粒度 × 帧率——250ms 粒度在本机 2500fps headless 下把就绪帧甩到 ~1260（改前
        // 亲验 burst 起始帧 194/1280 同命令两臂差 6 倍），绝对锚点基座就没有可信的上界。
        // 收紧到 10ms 后就绪帧 ≤ ~30，kBurstAnchorBase=512 留出一个数量级的余量。
        // 代价 = bind 前每轮一次 loopback 拒连（微秒级），60s 预算内 ≤ 数千次，可忽略。
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    impl_->killTree();
    throw std::runtime_error("RPC 端口 " + std::to_string(port) + " 60s 未就绪，见 "
        + impl_->logPath + logTail(impl_->logPath));
}

void Engine::setCamera(const Camera& cam, uint32_t yawAtFrame)
{
    // fps 模式下引擎先读 position 再读 target 反推朝向（引擎实现约定）。
    json body = {{"mode", "fps"}, {"position", cam.position},
        {"target", cam.target}, {"fovDegrees", cam.fovDegrees}};
    if (yawAtFrame != 0)
        body["yaw_at_frame"] = yawAtFrame;
    auto res = impl_->http->Post("/camera", body.dump(), "application/json");
    if (!res || res->status != 200)
        throw std::runtime_error("POST /camera 失败: "
            + (res ? std::to_string(res->status) + ": " + res->body : "无响应"));
    if (yawAtFrame == 0)
        return;
    // 回显自证（同 /shotburst 的 startFrame）：没回显 = 引擎没钉（旧构建 / 字段被吞），
    // 那机位就还是「写入落帧」的函数 = 彩票，必须抛，而不是继续跑出一组假可复现的数。
    const json out = json::parse(res->body);
    if (!out.contains("yawPinnedFrame") || out.at("yawPinnedFrame").get<uint32_t>() != yawAtFrame)
        throw std::runtime_error("/camera 没回显 yawPinnedFrame=" + std::to_string(yawAtFrame)
            + "（机位锚点未生效，读数不可复现）: " + res->body);
}

void Engine::setParam(const std::string& page, const std::string& label, double value)
{
    json body{{"label", label}, {"value", value}};
    if (!page.empty())
        body["page"] = page;
    auto res = impl_->http->Post("/param", body.dump(), "application/json");
    if (!res)
        throw std::runtime_error("POST /param 无响应");
    if (res->status != 200)
        throw std::runtime_error("POST /param 失败 " + std::to_string(res->status) + " label="
            + label + " page=" + page + ": " + res->body);
}

/**
 * `/state` 之类的响应**必须是 JSON 对象**；不是就把真因说出来。
 *
 * 为什么要有这条：引擎侧曾写成 `{{"render", {...}}}`（多一对花括号 ⟹ 该元素是单元素数组
 * 而不是 `{"key", value}` 二元对），nlohmann 于是把**整个** `/state` 序列化成数组。
 * 届时下游 `out.at("pages")` 只抛 `type_error.304 cannot use at() with array` —— 那条信息
 * 指向「调用侧用错了 API」，而真相是「服务端响应形状坏了」。差一层，指错人。
 */
static void requireJsonObject(const json& v, const char* what)
{
    if (v.is_object())
        return;
    throw std::runtime_error(std::string(what) + " 返回的不是 JSON 对象（是 "
        + std::string(v.type_name()) + "）⟹ 引擎侧响应构造坏了：查 rpcHandleState 的 "
          "initializer-list 里是否混入了非 {key, value} 二元对的元素");
}

double Engine::paramValue(const std::string& page, const std::string& label)
{
    auto res = impl_->http->Get("/state");
    if (!res || res->status != 200)
        throw std::runtime_error(
            "GET /state 失败: " + (res ? std::to_string(res->status) : std::string("无响应")));
    const json out = json::parse(res->body);
    requireJsonObject(out, "GET /state");
    for (const auto& p : out.at("pages")) {
        if (!page.empty() && p.value("name", "") != page)
            continue;
        for (const auto& e : p.at("entries"))
            if (e.value("label", "") == label && e.contains("value")
                && e["value"].is_number())
                return e["value"].get<double>();
    }
    // 找不到 = 滑杆被摘了 / label 改了名。宁可抛，也不要让调用侧拿到「默认值」当成回显。
    throw std::runtime_error("GET /state 里没有数值滑杆: label=" + label
        + " page=" + (page.empty() ? "<全页>" : page) + "（label 真相源 = 引擎生成的参数语义表）");
}

std::string Engine::stateRaw()
{
    auto res = impl_->http->Get("/state");
    // 两种失败分开报：无响应 = 连接层（进程已退 / 端口没绑），非 200 = 服务端拒了。
    // 合成一条会让「引擎跑完了」被读成「RPC 坏了」。
    if (!res)
        throw std::runtime_error("GET /state 无响应（连接失败：引擎进程已退出，或 diagnostics.rpc 没开）");
    if (res->status != 200)
        throw std::runtime_error("GET /state 失败 status=" + std::to_string(res->status));
    return res->body;
}

std::string Engine::shotTo(const std::string& file, const char* attachment, int gbuf)
{
    json body{{"file", file}};
    if (attachment)
        body["attachment"] = attachment;
    // 诊断直读 G-buffer 通道（线性原字节）。写盘名由引擎硬编码（gbuffer_N.png，见
    // writeCapturePng），file 键会被忽略——响应回真实路径，下面照它读。
    if (gbuf >= 0)
        body["gbuf"] = gbuf;
    auto res = impl_->http->Post("/shot", body.dump(), "application/json");
    if (!res)
        throw std::runtime_error("POST /shot 无响应");
    if (res->status != 200)
        throw std::runtime_error("POST /shot 失败 " + std::to_string(res->status) + ": "
            + res->body);
    const json out = json::parse(res->body);
    // 引擎跨帧结算后给**绝对路径**；若哪天变回相对，报错而不是静默按相对 CWD 找。
    fs::path p = out.at("file").get<std::string>();
    if (!fs::exists(p))
        throw std::runtime_error("/shot 返回的路径不存在: " + p.string());
    return p.string();
}

std::string Engine::shot(const std::string& tag, const char* attachment, int gbuf)
{
    return shotTo("screenshots/imgqa_" + tag + ".png", attachment, gbuf);
}

ReadbackBundle Engine::readback(const std::string& dir, const std::string& prefix,
    const std::vector<std::string>& attachments)
{
    json body{{"dir", dir}};
    if (!prefix.empty())
        body["prefix"] = prefix;
    // 只在点名了 debug 附件时才写 `attachments` 字段：不发 = 引擎按默认三项（+ 条件追加）走,
    // 既有仪器（readback / ao-gt / gi-gt）的请求体与回包**逐字不变**。
    // 字段名与引擎侧 `rpc_field::readback::attachments`（`rgl/rpc_schema.lua`）同一条；本文件
    // 按既有做法写字面量（`start_frame` / `attachment` 同理）——imgqa 只 import `raw_image`
    // 这一枚契约模块（`readback.cpp` 头注写明为什么不 import `capture_sink`），不该为了一个
    // 键名把引擎侧的 schema 生成物拖进 HTTP 会话层。
    if (!attachments.empty())
        body["attachments"] = attachments;
    auto res = impl_->http->Post("/readback", body.dump(), "application/json");
    if (!res)
        throw std::runtime_error("POST /readback 无响应（引擎没起来，或用的是没有该端点的旧构建）");
    if (res->status != 200)
        throw std::runtime_error(
            "POST /readback 失败 " + std::to_string(res->status) + ": " + res->body);
    const json out = json::parse(res->body);
    if (!out.is_object())
        throw std::runtime_error("/readback 回包不是 JSON 对象");
    ReadbackBundle b;
    b.frame = out.at("frame").get<uint32_t>();
    b.files = out.at("files").get<std::vector<std::string>>();
    b.pngs = out.at("pngs").get<std::vector<std::string>>();
    b.manifest = out.at("manifest").get<std::string>();
    // 协议形状在这里钉死：附件名单固有三条（kRawReadbackAttachments），**少一条 = 采集不完整**，
    // 绝不拿缺附件的结果去出判据。点名 debug 附件时追加项在末尾，所以下界 = 3 + 点名数
    // （为什么不是恰好相等 → `imgqa.h` 的 ⚠：点名的 debug 枚数由请求决定）。
    // 名字与顺序由调用侧按 manifest 对账（`readback.cpp` 的 J1 是既有那一条）。
    const size_t floorCount = RGL::kRawReadbackAttachments.size() + attachments.size();
    if (b.files.size() < floorCount || b.pngs.size() < floorCount)
        throw std::runtime_error("/readback 回包 files/pngs 条数 "
            + std::to_string(b.files.size()) + "/" + std::to_string(b.pngs.size())
            + " < 应有的 " + std::to_string(floorCount) + "（固定三项 + 点名 "
            + std::to_string(attachments.size()) + " 枚）");
    return b;
}

GtDirectBundle Engine::gtDirect()
{
    // 全屏 RT trace + 读回 + 落盘：schema 给 120s；默认 20s 会在慢设备上把「还在跑」
    // 误报成「没响应」。请求返回后立刻恢复，别的端点仍用短超时。
    impl_->http->set_read_timeout(120, 0);
    auto res = impl_->http->Post("/gt-direct", "{}", "application/json");
    impl_->http->set_read_timeout(20, 0);
    if (!res)
        throw std::runtime_error("POST /gt-direct 无响应（引擎没起来 / 旧构建没有该端点 / "
                                 "120s 超时）");
    if (res->status != 200)
        throw std::runtime_error(
            "POST /gt-direct 失败 " + std::to_string(res->status) + ": " + res->body);
    const json out = json::parse(res->body);
    if (!out.is_object())
        throw std::runtime_error("/gt-direct 回包不是 JSON 对象");
    GtDirectBundle b;
    b.frame = out.at("frame").get<uint32_t>();
    b.width = out.at("width").get<uint32_t>();
    b.height = out.at("height").get<uint32_t>();
    b.pixels = out.at("pixels").get<uint32_t>();
    b.file = out.at("file").get<std::string>();
    // 缺键 = false（旧构建不认识这枚键 = 静默没装，与「装了但失败」是同一种后果）。
    // 刻意不用 `at()`：那会让旧构建在这里抛「key not found」，把「引擎没这枚回显」
    // 报成「调用侧用错了字段」——消费方（`gi-ab`）要的是能判的 false。
    b.directGtInstalled = out.value("directGtInstalled", false);
    if (!fs::exists(b.file))
        throw std::runtime_error("/gt-direct 返回的文件不存在: " + b.file);
    return b;
}

double Engine::cameraYawDegrees()
{
    auto res = impl_->http->Post("/camera", "{}", "application/json");
    if (!res || res->status != 200)
        throw std::runtime_error(
            "POST /camera（只读回显）失败: " + (res ? std::to_string(res->status) : "无响应"));
    return json::parse(res->body).at("camera").at("yawDegrees").get<double>();
}

EngineCameraPose Engine::cameraPoseDegrees()
{
    auto res = impl_->http->Post("/camera", "{}", "application/json");
    if (!res || res->status != 200)
        throw std::runtime_error(
            "POST /camera（只读回显姿态）失败: " + (res ? std::to_string(res->status) : "无响应"));
    const json cam = json::parse(res->body).at("camera");
    return { cam.at("yawDegrees").get<double>(), cam.at("pitchDegrees").get<double>(),
        cam.at("fovDegrees").get<double>() };
}

void Engine::setCameraYaw(double yawDegrees)
{
    const json body{{"yawDegrees", yawDegrees}};
    auto res = impl_->http->Post("/camera", body.dump(), "application/json");
    if (!res || res->status != 200)
        throw std::runtime_error("POST /camera(yawDegrees) 失败: "
            + (res ? std::to_string(res->status) : "无响应"));
}

namespace {

/// `/camera` 回显里的 position/target 解析（`setCameraEcho` 与 `cameraPosition` 共用一份：
/// 「读回引擎侧的机位」这个口径只准有一处，两处各写各的字段名就会有一处先漂）。
/// 缺字段/形状不对一律抛（口径同 `requireJsonObject`：拿 {0,0,0} 当回显会让守卫以为相机没动）。
[[nodiscard]] EngineCamPos camPosFromJson(const json& cam, const char* what)
{
    EngineCamPos out;
    for (const char* key : { "position", "target" }) {
        if (!cam.contains(key) || !cam.at(key).is_array() || cam.at(key).size() != 3)
            throw std::runtime_error(std::string(what)
                + " 的回显缺合法 position/target（引擎侧 rpcCameraJson 的形状变了，"
                  "dolly 的「相机真的动了」守卫无从求值）");
        std::array<double, 3>& dst = std::string(key) == "position" ? out.position : out.target;
        for (int i = 0; i < 3; ++i)
            dst[i] = cam.at(key).at(static_cast<size_t>(i)).get<double>();
    }
    return out;
}

}  // namespace

EngineCamPos Engine::setCameraEcho(const Camera& cam)
{
    json body = { { "mode", "fps" }, { "position", cam.position },
        { "target", cam.target }, { "fovDegrees", cam.fovDegrees } };
    auto res = impl_->http->Post("/camera", body.dump(), "application/json");
    if (!res || res->status != 200)
        throw std::runtime_error("POST /camera（写机位取回显）失败: "
            + (res ? std::to_string(res->status) + ": " + res->body : "无响应"));
    return camPosFromJson(json::parse(res->body).at("camera"), "POST /camera 写入回显");
}

EngineCamPos Engine::cameraPosition()
{
    // 空 body = 只读回显（同 `cameraPoseDegrees` 那条线：`rpcHandleCamera` 对缺字段一律不改）。
    // 与写入版共用 `camPosFromJson` = 「读回引擎侧机位」的口径只有一份（两处各写各的字段名，
    // 必有一处先漂，而漂了的方向是「守卫以为相机纹丝不动」）。
    auto res = impl_->http->Post("/camera", "{}", "application/json");
    if (!res || res->status != 200)
        throw std::runtime_error(
            "POST /camera（只读回显机位）失败: " + (res ? std::to_string(res->status) : "无响应"));
    return camPosFromJson(json::parse(res->body).at("camera"), "POST /camera 只读回显");
}


namespace {

/// `GET /` 的 `frame` 字段（`Engine::frameCount` 与锚点预检共用一份解析；预检住在
/// postShotBurst 里，那里只拿得到 Impl，见其注释）。
[[nodiscard]] uint32_t readFrame(httplib::Client& http)
{
    auto res = http.Get("/");
    if (!res || res->status != 200)
        throw std::runtime_error("GET / 失败: " + (res ? std::to_string(res->status) : "无响应"));
    const json out = json::parse(res->body);
    return out.at("frame").get<uint32_t>();
}

}  // namespace

uint32_t Engine::frameCount()
{
    return readFrame(*impl_->http);
}

void Engine::advanceFrames(uint32_t n, int timeoutSec)
{
    // 目标 = 当前计数 + n。**相对只许用于「纯热身」**——它要的性质仅仅是「又渲染了 n 帧」，
    // 落点在第几帧无所谓。旧注释在此主张「用相对目标而不是绝对帧号：RPC 登记落在第几帧由
    // 启动时序决定，绝对号会让热身长度本身带噪声」——**该立场已被债-89 实测推翻**：它把
    // burst 落点的彩票扣在热身长度头上，而 burst 起始的绝对帧号**本身就是测量点**（抖动
    // 相位 = Halton(绝对帧号)、frame_yaw 机位 = 帧号纯函数；亲验同配置三跑边缘列飘 ±2px、
    // 一次整组 rc=1）。旧注释指出的困难是真的（RPC 就绪时引擎可能已跑过目标绝对帧号），
    // 现在的正面解法 = `advanceToFrame` + `shotBurstAt`：锚点选在远高于启动时序抖动
    // （kBurstAnchorBase），真错过 = 响亮抛，**永不**静默退回相对。
    const uint32_t target = frameCount() + n;
    const auto deadline
        = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSec);
    uint32_t last = 0;
    int stalled = 0;
    while (true) {
        const uint32_t now = frameCount();
        if (now >= target)
            return;
        // 帧计数不推进 = 引擎卡死（不是"慢"）。静默少热身比报错贵得多：量到的是历史瞬态，
        // 而读数看起来完全正常（画面被冻在初始相位 ⟹ 残差反而更小 = 假绿）。
        stalled = now == last ? stalled + 1 : 0;
        last = now;
        if (stalled > 200)
            throw std::runtime_error("帧计数停在 " + std::to_string(now) + "（引擎卡死？），"
                + "热身 " + std::to_string(n) + " 帧未完成——拒绝在瞬态上下判据");
        if (std::chrono::steady_clock::now() > deadline)
            throw std::runtime_error("热身超时：目标帧 " + std::to_string(target) + " 停在 "
                + std::to_string(now));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

void Engine::advanceToFrame(uint32_t absFrame, int timeoutSec)
{
    // 调用时锚点已过 = 测量点已经丢了 ⟹ 当场抛（文案可归因到「抬基座/查卡死」，见
    // burstAnchorMissError）。这里**没有**「那就改成相对推进」的分支——那是债-89 判死的
    // 静默退化形态。
    if (const auto err = burstAnchorMissError(absFrame, frameCount()); !err.empty())
        throw std::runtime_error(err);
    const auto deadline
        = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSec);
    uint32_t last = 0;
    int stalled = 0;
    while (true) {
        const uint32_t now = frameCount();
        if (now >= absFrame)
            return;
        // 卡死检测与 advanceFrames 同口径（静默少热身 = 在历史瞬态上下判据）。
        stalled = now == last ? stalled + 1 : 0;
        last = now;
        if (stalled > 200)
            throw std::runtime_error("帧计数停在 " + std::to_string(now) + "（引擎卡死？），"
                + "绝对锚点帧 " + std::to_string(absFrame) + " 未到——拒绝在瞬态里继续采集");
        if (std::chrono::steady_clock::now() > deadline)
            throw std::runtime_error("advanceToFrame 超时：绝对锚点帧 " + std::to_string(absFrame)
                + "，停在 " + std::to_string(now));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

namespace {

/// 债-89 锚点闸门③：应答回显自证（burstAnchorEchoError 的文案直接做异常体）。拆成独立
/// 函数是认知复杂度红线，不是复用——只有 postShotBurst 调它。
void requireBurstAnchorEcho(const json& out, uint32_t startFrame)
{
    const bool present = out.contains("startFrame") && out["startFrame"].is_number_integer();
    const uint32_t echoed = present
        ? static_cast<uint32_t>(out["startFrame"].get<int64_t>()) : 0u;
    if (const auto err = burstAnchorEchoError(startFrame, present, echoed); !err.empty())
        throw std::runtime_error(err);
}

/// /shotburst 共用实现（`shotBurst` / `shotBurstAt` 两个入口；只吃 http 客户端——
/// `Engine::Impl` 是私有嵌套类型，自由函数点名越不过访问检查）。startFrame = 0 = **不发**
/// `start_frame` 字段（相对锚，现行为逐位不变）；> 0 = 绝对锚（债-89）。锚点路径的三道
/// 闸门全部响亮：① 发请求前预检帧计数（`burstAnchorMissError`）；② 引擎侧锚已过 = 409
/// 走 status 分支转抛（带引擎原文）；③ 应答回显自证（`burstAnchorEchoError`，缺回显 =
/// 旧构建静默忽略 start_frame，同样抛）。少任何一道，旧构建的静默忽略就会把判据悄悄退回
/// 彩票——三道都不许合并或省略。
std::vector<std::string> postShotBurst(httplib::Client& http, const std::string& dir,
    uint32_t n, uint32_t startFrame, const std::string& prefix, const std::string& attachment)
{
    json body{{"dir", dir}, {"n", static_cast<int>(n)}, {"prefix", prefix}};
    if (!attachment.empty())
        body["attachment"] = attachment;  // 具名附件连拍（temporal-motion 的 taa_out alpha 掩膜）
    if (startFrame != 0) {
        if (const auto err = burstAnchorMissError(startFrame, readFrame(http)); !err.empty())
            throw std::runtime_error(err);
        body["start_frame"] = startFrame;
    }
    // **读超时按张数放大**：/shotburst 的响应在最后一张写完才兑现 ⟹ 响应时间 = N×(帧时间 +
    // PNG 编码)。2560×1440 的 REF 组单张编码实测数百毫秒 ⟹ 32 张远超客户端默认 20s，
    // 症状是「POST /shotburst 无响应」（其实是客户端先挂断，引擎随后正常返回）。
    // 预算 8s/张（≈ 默认 20s 的 12 倍余量），上限 10 分钟；其它端点保持 20s（它们慢 = 真卡死）。
    // 带锚点的请求还含「等锚」段——调用侧先用 `advanceToFrame` 等到 lead 帧内才发（长等待
    // 留在客户端 300s 预算里），引擎侧等待 ≪ 本预算，也 ≪ 引擎侧 120s 的 burst 应答预算。
    http.set_read_timeout(std::min(600, std::max(20, static_cast<int>(n) * 8)), 0);
    auto res = http.Post("/shotburst", body.dump(), "application/json");
    http.set_read_timeout(20, 0);
    if (!res)
        throw std::runtime_error(
            "POST /shotburst 无响应（引擎没起来，或用的是没有该端点的旧构建）");
    if (res->status != 200)
        throw std::runtime_error(
            "POST /shotburst 失败 " + std::to_string(res->status) + ": " + res->body);
    const json out = json::parse(res->body);
    if (startFrame != 0)
        requireBurstAnchorEcho(out, startFrame);
    auto files = out.at("files").get<std::vector<std::string>>();
    // 少交一张就是采集不完整——宁可抛，也不要拿缺帧的序列去算相邻帧差（那会把
    // 「跨了两帧」悄悄当成「跨了一帧」，正是本端点要修的那个 bug 的翻版）。
    if (files.size() != n)
        throw std::runtime_error("/shotburst 只交了 " + std::to_string(files.size()) + "/"
            + std::to_string(n) + " 张");
    for (const auto& f : files)
        if (!fs::exists(f))
            throw std::runtime_error("/shotburst 返回的路径不存在: " + f);
    return files;
}

}  // namespace

std::vector<std::string> Engine::shotBurst(const std::string& dir, uint32_t n,
    const std::string& prefix, const std::string& attachment)
{
    return postShotBurst(*impl_->http, dir, n, 0, prefix, attachment);
}

std::vector<std::string> Engine::shotBurstAt(const std::string& dir, uint32_t n,
    uint32_t startFrame, const std::string& prefix, const std::string& attachment)
{
    return postShotBurst(*impl_->http, dir, n, startFrame, prefix, attachment);
}

Engine::~Engine()
{
    try {
        // /quit = 与用户关窗同一条干净退出路径（拿得到 profiler 收口；SIGTERM 会打断
        // present/in-flight）。失败才 SIGTERM 兜底。
        impl_->http->Post("/quit", "{}", "application/json");
        int st = 0;
        for (int i = 0; i < 80; ++i) {
            if (procTryWait(impl_->pid, &st, false)) {
                procClose(impl_->pid);
                impl_->pid = -1;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    } catch (...) {
    }
    impl_->killTree();
}

void runEngineOnce(const std::string& configDir, const ShotOnce& shot, int timeoutSec)
{
    // 先把副本铺成 RPC 形态，再驱动（改写口径与「键不在就追加到表尾」的理由 →
    // `ensureRpcProfileForm`）。顺序不能反：`Engine` 构造就要连 RPC。
    ensureRpcProfileForm(configDir);
    // 单实例纪律、SPV 新鲜度守卫、fork、等 RPC 就绪、`/quit` 收尸全在 `Engine` 里——
    // 本函数只是「起一次、推进到目标帧、出一张图、干净退出」这条最短路径的薄封装。
    // 引擎若因配置没被接受而提前退出，构造当场抛并附日志尾部（比旧路那句
    // 「N s 未退出（截图键未生效？）」指得准得多——旧路把「配置坏了」与「自截没开」混成一条）。
    Engine eng(configDir);
    // 帧号口径：`advanceFrames` 是**相对**推进（旧配置路是精确第 N 帧），落点 = 第 ≥N 的下一帧。
    // 本函数全部消费方的靶都是静态的（spin=false + aa=off）⟹ 与旧路逐位相同，三条锚已证。
    // 动态靶要钉死帧号请走 `shotBurstAt`（绝对帧锚），别改这里。
    if (shot.frame > 0)
        eng.advanceFrames(static_cast<uint32_t>(shot.frame), timeoutSec);
    // 返回值（引擎落盘的绝对路径）刻意不接：`shotTo` 内部已验「应答里的路径必须存在」，
    // 而调用侧读图用的就是它自己传进来的 `shot.file`（同一个 CWD 基准）——再拿一遍路径
    // 只会多出一个「两个路径哪个才是真相」的问题。
    static_cast<void>(eng.shotTo(shot.file, nullptr, shot.gbuf));
}

}  // namespace RGL::imgqa
