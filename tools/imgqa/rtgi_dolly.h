#pragma once
//
// rtgi_dolly.h —— `imgqa rtgi-dolly` 的**跨 TU 词汇**（采集行 / 一臂产物 / 计划 / 派生读数 /
// 报告累加器）。
//
//   为什么单独一枚头（缝 = 职责边界，不是「哪个文件有空位」）：本量具有三个 TU，切在
//   「**驱动引擎取数**」→「**把数算出来并摆成表**」→「**判这些数能不能信**」：
//     · `rtgi_dolly.cpp`         = 采集编排：交付配置副本（rtgi 双门 + 可选 NRD 三门）→ 起引擎 →
//                                  三条腿逐行「RPC 写机位 + 绝对帧锚采一张」→ 读图 → 扫引擎日志；
//     · `rtgi_dolly_report.cpp`  = 派生读数 + 逐行表 + summary（**不判任何东西**）；
//     · `rtgi_dolly_guards.cpp`  = 七道仪器守卫（唯一能决定退出码的地方）。
//   切「出表」与「守卫」这一刀的先例 = `temporal_tail_camera.cpp`（采集 vs 判据编排）与
//   `rtgi_grid_judge.cpp`。理由不是行数：守卫的判据随仪器演进反复改，而表的列就是**口径**，
//   两者挤在一个 TU 里时「改判据」与「改口径」的 diff 会互相淹掉。
//   纯度量算子（阶梯 / 时序表 / 描述统计 / 滞后比 / 历史在场性判据）在 `rtgi_dolly_metric.h`——
//   那层连 IO 都没有，本头不重复它。
//
//   ## 三条腿共用同一种「行」（`RtgiDollyShot`）是刻意的
//
//   动态腿（逐档换机位、短停留）、静态参考腿（逐档换机位、长停留）、探针腿（一次远超历史阈值
//   的大跳之后的首帧与沉降帧）在**时序结构**上是同一件事：写机位 → 等到绝对帧锚 → 采一张。
//   分成三种结构就会各抄一份「帧号回显」与「dwell」的口径，而「这一行有几帧历史」正是三腿共用、
//   且所有滞后读数都要吃的那一维。腿只由 `leg` 一个枚举区分。
//
//   ⚠ `dwell` 是**回显出来的**（请求锚点 − 写完机位后读回的帧计数），不是配置值：RPC 写入落在
//   第几帧由 HTTP 时序决定，只有落帧是引擎回显的（`Engine::shotBurstAt` 的 `startFrame` 三道
//   闸门）。动态腿的读数全建立在「同档位姿、不同历史深度」这个对比上，所以 dwell 必须逐行打印，
//   而两腿/两臂的 dwell 分布要能对照（守卫 G3 干的就是这件事）。
//
#include <array>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "imgqa.h"  // EngineCameraPose（引擎回显的 yaw/pitch/fov）

namespace RGL::imgqa {

/// 一行的来源腿（语义见文件头）。
enum class RtgiDollyLeg {
    In,           ///< 动态·进场（阶梯 0..hops）
    Out,          ///< 动态·出场（阶梯 hops−1..0，与进场同档位 ⟹ 位姿逐位相同）
    Static,       ///< 静态参考（长停留收敛态，同档位）
    ProbeHop,     ///< 探针·远超历史阈值的大跳之后的**首帧**（「历史死了」那一端）
    ProbeSettled, ///< 探针·大跳后长停留的沉降态（与静态参考同口径，但位姿是探针位姿）
};
[[nodiscard]] const char* rtgiDollyLegName(RtgiDollyLeg leg);

/// 一次采集的完整回显（三条腿共用）。
struct RtgiDollyShot {
    int slot = 0;  ///< 全局序号（= 打印序）
    int pose = 0;  ///< 阶梯档位下标 i（同 i ⟹ 同位姿，理由 → `rtgiDollyDistance` 头注）
    RtgiDollyLeg leg = RtgiDollyLeg::In;
    double dist = 0.0;      ///< 沿相机前向的位移（世界单位，带符号：>0 推进）
    uint32_t anchor = 0;    ///< 采集帧号 = 请求给 /shotburst 的绝对帧锚（引擎闸门兑现，见采集 TU 头）
    uint32_t dwell = 0;     ///< anchor − 写完机位后读回的帧计数（= 本行的历史深度，≥1）
    uint32_t gap = 0;       ///< 与上一行 anchor 的差（实测「帧/行」，含 PNG 编码占用的帧；首行 = 0 → 打印 `-`）
    std::array<double, 3> echoedPos{};  ///< 引擎回显的 position（守卫吃它，不吃命令行值）
    std::string file;       ///< PNG 绝对路径（附件/后缓冲按 plan.attachment）
    cv::Mat luma;           ///< 字节域 Rec.709 luma（`byteLuma` 产出，口径同 rtgi-motion）
};

/// 一臂引擎日志的扫描结果（G2/G4 的原料；口径同 `rtgi_motion.cpp` 的同名结构）。
struct RtgiDollyLogScan {
    int errorLines = 0;
    int vvlLines = 0;
    bool realtime = false;     ///< 日志有 `rtgi: realtime upsample`（实时链在图里）
    bool diffuseFull = false;  ///< 日志有 `rtgi_diffuse_full`（采的那条附件存在）
    bool restir = false;       ///< 日志有 `rtgi restir:`（--nrd 臂的蕴含前置）
    bool nrdExternal = false;  ///< 日志有 `rtgi: nrd_external`（真 NRD 尾真的装了）
};

/// 一臂（= 一次引擎进程）的全部产物。
struct RtgiDollyArm {
    std::vector<RtgiDollyShot> dyn;    ///< 动态腿（进场 + 出场拼成一条序列）
    std::vector<RtgiDollyShot> ref;    ///< 静态参考腿（每档位一张；`--ref-warm 0` = 空）
    std::vector<RtgiDollyShot> probe;  ///< 探针腿（大跳首帧 + 沉降帧）
    EngineCameraPose posePre{};    ///< 动态腿起跑前的 yaw/pitch/fov
    EngineCameraPose posePost{};   ///< 动态腿收尾后的同一组（G1：证明全程只平移没转）
    RtgiDollyLogScan log;
    int shifted = 0;  ///< 锚点被后移的行数（G3 数着报；不是静默让步，见 `captureRow`）
};

/// 一次运行的**计划**（两臂共用同一份 ⟹ 两臂的锚点表逐位相同，这是跨臂对比的前提）。
struct RtgiDollyPlan {
    std::string cameraName;
    double step = 0.0;       ///< 每跳位移（世界单位/跳）——引擎跳切判据吃的就是这一枚
    uint32_t stride = 0;     ///< 相邻锚点的帧距（计划值；实测帧距 = 行的 `gap`）
    uint32_t dwell = 0;      ///< 计划停留（写入机位 → 采集之间至少渲染几帧）
    int hops = 0;            ///< 每腿跳数（阶梯档位数 = hops + 1）
    uint32_t warm = 0;       ///< 动态腿起跑前的热身帧数（第一行锚点 = kBurstAnchorBase + warm）
    uint32_t refWarm = 0;    ///< 静态参考的沉降帧数（0 = 不跑静态参考腿）
    double probeDist = 0.0;  ///< 探针大跳的位移（世界单位，**带符号**；负 = 沿视线拉远）
    double edgePct = 0.90;   ///< 边缘带分位
    bool roundtrip = true;   ///< 是否跑出场腿（口径 (b)）
    bool nrd = false;        ///< 是否开真 NRD 尾
    uint32_t firstAnchor = 0;///< 第一行的绝对帧锚（= kBurstAnchorBase + warm）
    /// 采集目标：`"swapchain"` = 交付面后缓冲（默认，全屏亮度就是用户看到的那张）；
    /// 其它值 = 具名附件（如 `rtgi_diffuse_full` = GI 链尾）。空串按 swapchain 处理。
    std::string attachment = "swapchain";
};

/**
 * 一行的**派生**读数（`rtgi_dolly_report.cpp` 算，守卫读）。
 *
 * 为什么不回写进 `RtgiDollyShot`：那枚的每个字段都是「引擎回显的事实」，打印与守卫都要能说出
 * 「这一列是机器报的」；算出来的东西混进去，那条边界就没了。
 * 所有「无定义」一律 NaN（空带 / 首行无前帧 / 参考腿没采 / 滞后分母不足 / 首档没有前一档），
 * 由打印层出「—」，绝不粉饰成 0（同 `rtgi_motion_metric.h` 的空带纪律）。
 */
struct RtgiDollyRowStat {
    double mean = 0.0;       ///< 全屏 meanLuma
    double noise = 0.0;      ///< 全屏 spN（水平+垂直相邻像素 |Δluma| 的合并均值）
    double adj = 0.0;        ///< 与上一行的全屏 mean|Δluma|（首行 = NaN）
    double bandNoise = 0.0;  ///< 边缘带内 spN（空带 = NaN）
    double bandAdj = 0.0;    ///< 边缘带内相邻差（首行 / 本行空带 = NaN）
    int64_t bandPx = 0;      ///< 边缘带像素数（0 = 空带）
    double refMean = 0.0;    ///< 同档位静态参考的 meanLuma（参考腿没采 = NaN）
    double delta = 0.0;      ///< mean − refMean = 口径 (a) 的「运动偏离」（没采 = NaN）
    double lag = 0.0;        ///< mean|本行 − 同档参考|
    double signal = 0.0;     ///< mean|前一档参考 − 同档参考|（一档的静态台阶 = 滞后比的分母）
    double ratio = 0.0;      ///< lag / signal（分母不足 / 首档 / 参考没采 = NaN）
    double clipHi = 0.0;     ///< 像素 ≥254 的占比（**削顶**：字节域里不可逆，与 255 一起算）
    double clipLo = 0.0;     ///< 像素 ==0 的占比（**压黑**：同一种不可逆）
};

/// 一条臂的全部派生读数（三条腿各一份，与 `RtgiDollyArm` 的三条腿同序）。
struct RtgiDollyStats {
    std::vector<RtgiDollyRowStat> dyn;
    std::vector<RtgiDollyRowStat> ref;
    std::vector<RtgiDollyRowStat> probe;
};

/// 报告 = 同时进 stdout 与 result.txt 的**同一份**文本（两份各写一遍迟早漂成两个结论）。
/// 形态与 `rtgi_motion.cpp` 的同名结构一致；提到本头是为了三个 TU 共用一份，不抄第二份。
struct RtgiDollyReport {
    std::string text;
    /// 🔴 挂 `printf` 格式检查：本函数不收编译期检查时，格式串与实参错位不会报错，而是让
    /// `%s` 去解引用一个小整数（首跑真机 = SIGSEGV；stdout 走管道全缓冲 ⟹ 连已打印的行都丢）。
    __attribute__((format(printf, 2, 3))) void print(const char* fmt, ...)
    {
        char buf[4096];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        text += buf;
        std::fputs(buf, stdout);
    }
};

/// 读数格式化：NaN = 「—」（首行 / 空带 / 分母不足三种「无定义」共用一个记号，原因在表头与
/// 守卫里点名，不在数字上打哑谜）。口径同 `rtgi_motion.cpp` 的 d4/d6，提到本头供三个 TU 用。
[[nodiscard]] std::string rtgiDollyNum(double v, int digits = 4);

/**
 * `/shotburst` 请求发出前**必须**还剩这么多帧（采集与守卫共用同一枚，所以住本头）。
 *
 * 请求要赶在锚点之前被引擎 drain 到，否则 409。等锚在**引擎侧**的帧首钩子里做（客户端不
 * `advanceToFrame`——插一次客户端轮询反而更糟，它的 20ms 过冲就是 1–2 帧，实测把 dwell=2 的
 * 首版直接打成 409），所以余量完全由 dwell 与「上一行的采集往返」承担。
 * 本机 headless ≈62 fps（1280×720、rtgi 实时链开，2026-11-11 量）：「读帧计数 + POST + 引擎
 * drain」实测 2–3 帧，8 帧 = 一倍余量。想量更短的历史深度得先让采集时序变成引擎侧的帧号纯函数
 * （那是 `rtgi-motion` 的形态，代价 = 只能旋转、无视差）。
 */
inline constexpr uint32_t kRtgiDollyPostMargin = 8;

/// 削顶告警阈值（全屏像素里 ≥254 的占比）。字节域口径下 255 堆积是不可逆的（头注「已知局限」），
/// 所以「均值亮度」这种主指标在饱和画面上**没有**含义——G5 出声，但不红（那是场景/曝光的事，
/// 不是仪器坏）。
inline constexpr double kRtgiDollySaturateWarn = 0.2;


/// 算一条臂的全部派生读数（住 `rtgi_dolly_report.cpp`；**不判**任何事、不打印）。
/// 与 `printRtgiDollyArm` 分开是必须的：守卫要在打印之后拿同一份数求值，而重算一遍 = 两次
/// 边缘带分位可能因浮点序不同给出不同集合（口径漂而表不变，正是最难查的那种）。
RtgiDollyStats computeRtgiDollyStats(const RtgiDollyArm& arm, const RtgiDollyPlan& plan);

/// 摆出一条臂的全部表与 summary（住 `rtgi_dolly_report.cpp`；**不判**任何事）。
void printRtgiDollyArm(RtgiDollyReport& r, const char* name, const RtgiDollyArm& arm,
    const RtgiDollyStats& s, const RtgiDollyPlan& plan);

/// 跑七道仪器守卫（住 `rtgi_dolly_guards.cpp`）。返回守卫是否全绿——本命令**没有画质阈值**，
/// 非零退出的唯一途径就是这里红。
bool runRtgiDollyGuards(RtgiDollyReport& r, const RtgiDollyArm& a, const RtgiDollyArm& b,
    const RtgiDollyStats& sa, const RtgiDollyStats& sb, const RtgiDollyPlan& plan, bool aaMode);

}  // namespace RGL::imgqa
