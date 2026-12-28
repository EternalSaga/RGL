//
// engine_forensics.cpp —— 引擎失败归因的**纯文本层**：日志尾部取证 + 连拍锚点两条校验文案。
//
// ## 这条缝在哪（判据 = 生命周期与访问面，不是「engine.cpp 有空位」）
//
// `engine.cpp` 的主体是「fork 子进程 → 挂 HTTP 会话 → 逐端点收发」：它的正确性要靠真机跑才
// 看得见，而且每加一枚端点都要重编 httplib 的消费面。本文件这三枚正相反：
//
//   · 输入输出全是 `std::string` / `uint32_t` / `bool`，**不碰子进程、不碰 HTTP、不碰磁盘
//     写入**（只有 `logTail` 读一个已存在的日志文件）；
//   · 它们是 `imgqa selftest` **直接喂合成值**的对象（`selftest.cpp` 的 `testEngineLogTail`、
//     `testBurstAnchor`）——判据不许只活在注释里（债-92），所以它们既不能在匿名 namespace，
//     也不该和一堆只有真机才跑得动的代码住一个 TU；
//   · 改动原因不同轴：这里改的是「报错文案与判定条件」，`engine.cpp` 改的是「会话与端点」。
//
// 搬移动机也照实记（不是纯审美）：`Engine::readback` 要加 `attachments` 参数（`imgqa regions
// --capture` 要吃 debug 附件），而 engine.cpp 当时已 473 代码行、贴着工具侧 500 上限
// （`tools/checks/config.py` 的 `TOOL_FILE_THRESHOLD`）——压在那条线上继续加代码，下一个改
// httplib 会话的人只会去干「找个有余量的文件塞」那种事。先例 = `engine_spv.cpp` 头注
// 「拆出：本文件加 /readback 后顶到 500 行」。
//
// 🔴 **逐字节搬移，未改一行逻辑**：三枚函数的函数体、文案、边界判定与搬移前相同（对账方式 =
// 改动前后非注释行多重集差为空，见本轮交付报告）。
//
#include "imgqa.h"

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace Knodax::imgqa {

/**
 * 引擎日志尾部（「配置写出来必须能被引擎接受」这条自检的**取证**部分）。
 *
 * 判据本体在 Engine 构造：RPC 就绪 = 引擎走完了全部配置加载（ConfigLoadFailed 抛在
 * RPC 挂起之前）；RPC 永不就绪 / 进程提前退出 = 配置**没被接受**。此时最贵的失效是
 * 拿着"超时"或 `strerror(status)`（对 wait status 用 strerror = 驴唇不对马嘴）去排查，
 * 而引擎早就把 `[error] ... ConfigLoadFailed ...` 写进了日志——把尾部原样带进异常，
 * 失效当场可读（本轮缺陷 B：REF 组 runtime.lua 被写成嵌套表，报错只有半行截断路径）。
 *
 * 声明在 `imgqa.h`（不在匿名 namespace：selftest 要直接喂合成日志核尾部口径——
 * 债-92 的教训正是「存在理由被静默废掉而无人红过闸门」，这条判据不许只活在注释里）。
 */
std::string logTail(const std::string& path, int lines)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return "(日志读不到: " + path + ")";
    std::vector<std::string> ring(static_cast<size_t>(lines));
    std::string line;
    long n = 0;
    while (std::getline(in, line)) {
        // 二进制读 + Windows 文本写出的 "\r\n" 会把 '\r' 留在行尾；判据按闭式
        // "L2" 逐字比对，先归一掉 carriage return（POSIX 侧本来就没有）。
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        ring[static_cast<size_t>(n % lines)] = line;
        ++n;
    }
    std::ostringstream out;
    if (n == 0)
        return "(日志为空)";
    const long start = n > lines ? n - lines : 0;  // n 行取尾 lines 行：起点 = n − lines（债-92：
    // 写成 n 时循环体一次不进 = 恒空串，两个调用点全绿着把取证废掉）
    for (long i = start; i < n; ++i)
        out << "\n    | " << ring[static_cast<size_t>(i % lines)];
    return out.str();
}

// ── 债-89：连拍锚校验（纯函数，selftest 喂合成值直测，先例 = logTail 的「判据不许只活在
//    注释里」）──────────────────────────────────────────────────────────────────────

std::string burstAnchorMissError(uint32_t startFrame, uint32_t frameNow)
{
    // `==` 还来得及：请求在帧首钩子里 drain，本帧 drawFrame 尚未跑（引擎侧同口径，见
    // rpcHandleShotBurst）。只有**越过**才算错过。
    if (frameNow <= startFrame)
        return {};
    return "连拍锚点帧 " + std::to_string(startFrame) + " 已过（引擎当前帧 "
        + std::to_string(frameNow) + "）——锚点 = 绝对帧号，必须高于 RPC 就绪落在的第几帧："
          "抬高 kBurstAnchorBase，或查引擎是否被上一次 burst/卡死拖慢；**不许静默退回相对锚**"
          "（债-89：那等于把彩票藏起来）";
}

std::string burstAnchorEchoError(uint32_t startFrame, bool echoedPresent, uint32_t echoedFrame)
{
    // 缺回显 = 旧构建不认识 start_frame 字段（HTTP 层对未知字段静默宽容）⟹ burst 实际按
    // 相对锚跑了，而读数看起来完全正常 = 债-89 要消灭的正是这种「藏起来的彩票」。
    if (!echoedPresent)
        return "/shotburst 应答没有 startFrame 回显（请求锚点 " + std::to_string(startFrame)
            + "）——引擎构建不认识 start_frame，连拍实际按相对锚在跑（静默退化）。"
              "确认 kdx 是含债-89 锚点支持的构建后重跑";
    if (echoedFrame != startFrame)
        return "连拍首张落帧 " + std::to_string(echoedFrame) + " ≠ 锚点 "
            + std::to_string(startFrame) + "（锚帧被 acquire 跳帧？）——采集相位不是请求的"
              "相位，本组数作废，重跑或换锚点";
    return {};
}

}  // namespace Knodax::imgqa
