#pragma once
//
// rtgi_motion.h —— `imgqa rtgi-motion` 的**跨 TU 词汇**（激励 / 一臂产物 / 报告累加器 / 口径常量）。
//
//   为什么单独一枚头（缝 = 职责边界，不是「哪个文件有空位」）：本量具有两个 TU，切在
//   「**驱动引擎取数并把数摆成表**」→「**判这些数能不能信**」：
//     · `rtgi_motion.cpp`        = 采集 + 出表：交付配置副本（rtgi 双门 + 一枚激励键）→ 绝对帧锚
//                                  连拍 GI 附件 → 逐帧读图 → 逐帧表与 A/B 表 → result.txt；
//     · `rtgi_motion_guards.cpp` = 六道仪器守卫 G1–G6（本命令**唯一能决定退出码的地方**）。
//   切这一刀的判据不是行数（加推拉档会让采集 TU 贴着 500 行代码上限，但那只是把已有的缝压扁）：
//   表的列就是**口径**（改它要连文档与 selftest 一起改），守卫的红线随仪器反复改；两种改动挤在
//   一个 TU 里时 diff 互相淹掉。同一条缝的先例 = `rtgi_dolly.h` + `rtgi_dolly_guards.cpp`。
//   纯度量算子（字节域 luma 的帧序列统计 / 边缘带 / A-B 对比 / **推拉速率闭式**）在
//   `rtgi_motion_metric.h`——那层连 IO 都没有，本头不重复它。
//
//   ## 一臂的每个字段都是「引擎回显」，没有一项来自命令行
//
//   守卫吃的必须是机器报的数而不是我们写进去的数（「用被测量证明被测量」是这类仪器最阴的失效，
//   `Engine::setCameraEcho` 与 `Engine::cameraPosition` 各为这件事立过一条线）。所以
//   `RtgiMotionPose` 的 yaw/pitch/position/target 全部来自 `POST /camera` 的只读回显，
//   `framePre/framePost` 来自 `GET /` 的 `frame`，而配置里的激励值只在**守卫右侧**出现。
//
//   ## 激励有两种形态，而它们共用一台仪器是刻意的（也仅到此为止）
//
//   偏航档（`--yaw`）= 原地绕 up 轴匀速转，无视差、无去遮挡；推拉档（`--dolly`）= 沿视线匀速
//   平移，有视差、有去遮挡。两者都是**帧号纯函数**且都**零 RPC 写相机** ⟹ 同一条采集时序、同一
//   道 G2/G4/G5/G6，只有 G1（激励在场）与 G3（两臂对齐）需要各自的度量。
//   🔴 这里没有第三种形态：`rtgi-dolly` 那台是**每行一次 RPC 写机位**的跳跃式采集，时序前提
//   与本量具相反（它的落帧带 ±1 帧不确定），所以它自成一台命令，理由全文 → `rtgi_dolly.h` 头注。
//
#include <array>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "rtgi_gates.h"  // 采集面/去噪尾的共用词汇（kRtgiAttachment + 日志指纹表 + nrdBuildNotice）
#include "rtgi_motion_metric.h"  // 逐级结果表要吃的两族读数（亮度分布 / 尖峰突出度）
#include "rtgi_motion_sharpness.h"  // 边宽列（10–90% 上升宽度）的窗口口径与逐帧/配对读数

namespace RGL::imgqa {

/// 弧度 → 度（表与守卫都按度打印/判，命令行按 rad 收）。
inline constexpr double kRtgiMotionRad2Deg = 57.29577951308232087680;

/// 运动激励的两种形态（互斥；为什么互斥 → `-h` 与 `cmdRtgiMotion` 的用法行）。
enum class RtgiMotionStimulus {
    Yaw,   ///< `camera.lua frame_yaw`：原地匀速偏航（位置不动，**无视差**）
    Dolly, ///< `camera.lua frame_dolly`：沿视线匀速推拉（朝向不动，**有视差 = 有去遮挡**）
};

/// 一次运行的激励（两臂同一份 ⟹ 表与守卫吃的是同一把尺）。
struct RtgiMotionStimulusSpec {
    RtgiMotionStimulus kind = RtgiMotionStimulus::Yaw;
    double yawRadPerFrame = 0.0;      ///< Yaw 档：rad/帧（写进 camera.lua `frame_yaw`）
    double dollyMeterPerFrame = 0.0;  ///< Dolly 档：米/帧（写进 `frame_dolly`；>0 = 推进）
    /// 本档的「配置值」刻度（守卫与表右侧那一列）：偏航档 = 度/帧，推拉档 = 米/帧。
    /// 一台仪器两个量纲，所以**不许**拿这一个数跨档比较——它只是回显与容差的基准。
    [[nodiscard]] double configuredRate() const
    {
        return kind == RtgiMotionStimulus::Yaw
            ? yawRadPerFrame * kRtgiMotionRad2Deg
            : dollyMeterPerFrame;
    }
};

/// 一条「本跑必须真出现过的日志指纹」在一臂日志里的命中情况（G2 的原料）。
/// 存**命中行数 + 首行原文**而不是只存 bool：守卫红时要能说出「我找的是这条，日志里没有」，
/// 绿时要能说出「它是这一行」（否则一声「在」不能区分「链真在图里」与「needle 写宽了」）。
struct RtgiMotionLogHit {
    std::string needle;   ///< 要找的子串（唯一出处 = `rtgi_gates.h` 的指纹表）
    std::string what;     ///< 它证明什么（红时直接给读者看）
    int lines = 0;        ///< 命中行数（0 = 本臂日志里没出现过）
    std::string sample;   ///< 首个命中行的原文（截断到 120 字符，够认即可）
};

/// 一臂引擎日志的扫描结果（G2/G4 的原料；口径同 `rtgi_dolly.h` 的同名结构）。
struct RtgiMotionLogScan {
    int errorLines = 0;
    int vvlLines = 0;
    /// 与 `rtgiRequiredLogNeedles()` 那份清单**同序同数**（G2 逐条判 `lines > 0`）。
    std::vector<RtgiMotionLogHit> hits;
    /// 本臂日志里有 `rtgi restir:`（= 这条臂跑的是 ReSTIR 生产段）。**不参与 G2 求值**：
    /// 它存在的理由只有一条 —— 两臂里只有一臂为真时，两臂的**同名附件装的不是同一个量**
    /// （对照臂 = 入射 L，ReSTIR 臂 = 已乘 BRDF 的出射 radiance；文件与函数名见
    /// `rtgi_motion.cpp::printDomainCaveat`）。那句话必须由引擎报的这条事实撑着，
    /// 不能由「调用侧知道自己在 `--config-b` 里写了什么」撑着（用被测量证明被测量）。
    bool restirArm = false;
};

/// 这一跑采**哪一面**、装**哪条尾**（两臂同一份 ⟹ 表与守卫吃的是同一把尺）。
/// 默认值 = 加这两个旋钮之前的唯一形态（GI 链尾 + 自研尾），缺省档逐位兼容靠它。
struct RtgiMotionCapture {
    std::string attachment = kRtgiAttachment;  ///< CLI 原文（`delivery`/`swapchain`/空 = 交付面）
    bool nrd = false;                          ///< 真 NRD 尾（蕴含 restir + nrd_shape）
    /// 去噪尾的档位名（表与 -h 都按这一句回显；两档之外没有第三档）。
    [[nodiscard]] const char* tailName() const { return nrd ? "真 NRD 尾" : "自研尾"; }
};

/**
 * 一次姿态回显（burst 前 / 后各一次）。
 *
 * 为什么把角度与位置装进同一枚结构而 `imgqa.h` 那边刻意分成两枚（`EngineCameraPose` /
 * `EngineCamPos`）：那边要防的是「dolly 有没有真的推动相机被写成 yaw 变了没有」——**取值入口**
 * 必须按族分开。到了本量具这里，推拉档的 G1 恰恰要**同时**看两者（位移沿视线 + 全程没转），
 * 而一次采集就是两次只读 RPC，成对存下来才能说「这四个数是同一次回显」。
 */
struct RtgiMotionPose {
    double yawDegrees = 0.0;
    double pitchDegrees = 0.0;
    std::array<double, 3> position{};
    std::array<double, 3> target{};
    /// 引擎回显的视线方向（**不做归一化在这里**：口径闭式在 `rtgiMotionDollyRate`，
    /// 那里被 selftest 直测；本处只负责把 target−position 这对原始值带过去）。
    [[nodiscard]] std::array<double, 3> aim() const
    {
        return { target[0] - position[0], target[1] - position[1], target[2] - position[2] };
    }
};

/// 一臂（= 一次引擎进程）的全部产物。
struct RtgiMotionArm {
    std::vector<cv::Mat> lumas;      ///< 字节域 Rec.709 luma（byteLuma 产出，顺序 = 帧序）
    std::vector<std::string> files;  ///< 引擎回显的 PNG 绝对路径（G5 逐字节比对吃它）
    RtgiMotionPose pre{};            ///< 连拍开始前那次只读回显
    RtgiMotionPose post{};           ///< 连拍收尾后那次**同一种读序**的只读回显
    uint32_t framePre = 0;
    uint32_t framePost = 0;
    RtgiMotionLogScan log;
    /// 两次回显之间的引擎帧数（G1 的**分母**；≤0 = 帧计数没推进 = 采集坏了，守卫当场红）。
    [[nodiscard]] long frameSpan() const
    {
        return static_cast<long>(framePost) - static_cast<long>(framePre);
    }
};

/// 一臂的 A/B 汇总（G5 的原料；逐帧明细在 `RtgiMotionAbStat`，度量层产出）。
struct RtgiMotionAbSummary {
    int64_t changedTotal = 0;
    double maxMeanD = 0.0;
};

/**
 * 一次运行的**不变量**（单面跑与逐级跑共用；两臂、各级都是同一份）。
 *
 * 为什么要把它们收成一个结构而不是继续往函数签名上加参数：`--ladder` 起，「一跑」变成
 * 「N 个采集面各一跑」，而激励/锚点/帧数/边缘带分位**必须**在 N 跑之间逐字相同 —— 那正是
 * 逐级表能横向比的前提（帧驱动激励 = 帧号纯函数 ⟹ 同一个绝对锚点就是同一台相机、同一串
 * 抖动相位）。参数摊在签名上时，「某一处少传了一枚 warm」编译能过、表也照样出，只是那一级的
 * 锚点不同 = 整张表静默失去可比性。收成一枚 = 只有一处能定它。
 */
struct RtgiMotionRun {
    std::string configDir;   ///< A 臂配置基底（绝对路径）
    std::string configBDir;  ///< B 臂配置基底（空 = A/A 自检）
    std::string outRoot;     ///< 输出根（绝对；单面跑写 `arm_a`/`arm_b`，逐级跑再按面分目录）
    std::string profileBase; ///< `buildRglDir()`：profile 目录的公共前缀
    RtgiMotionStimulusSpec stim;
    uint32_t anchor = 0;     ///< 绝对帧锚（= kBurstAnchorBase + warm）
    uint32_t burst = 0;
    double edgePct = 0.90;
    [[nodiscard]] bool aaMode() const { return configBDir.empty() || configBDir == configDir; }
};

/// 一个采集面的一跑之结果（逐级汇总表的原料；**读数 + 守卫结论**，不含画质判断）。
struct RtgiMotionLevelResult {
    std::string attachment;          ///< 采集面（CLI 原文）
    RtgiLumaDistribution distA{};    ///< 臂 A 的亮度分布（帧数 0 = 没采到）
    RtgiLumaDistribution distB{};
    RtgiSpikeProminence spikeA{};    ///< 臂 A 的边缘带时域残差尖峰突出度
    RtgiSpikeProminence spikeB{};
    /// 臂 A/B 的边宽跨帧读数（`crossP50` = 中位数 px）。半分辨率那几级整列不适用时
    /// 三格全是 NaN ⟹ 表里画「—」，**不画 0**（0 px = 「比一条像素还利」，那是假结论）。
    RtgiMotionSharpSeries sharpA{};
    RtgiMotionSharpSeries sharpB{};
    bool collected = false;          ///< 两臂都采到了才算 false（那一行的比值全是「—」）
    bool guardsOk = false;           ///< 那一跑六道守卫是否全绿
};

/// 报告 = 同时进 stdout 与 result.txt 的**同一份**文本（两份各写一遍迟早漂成两个结论）。
/// 形态与 `rtgi_dolly.h` 的同名结构一致；提到本头是为了两个 TU 共用一份，不抄第二份。
struct RtgiMotionReport {
    std::string text;
    /// 🔴 挂 `printf` 格式检查：本函数不收编译期检查时，格式串与实参错位不会报错，而是让
    /// `%s` 去解引用一个小整数（`rtgi-dolly` 首跑真机 = SIGSEGV 就是这么来的）。
    __attribute__((format(printf, 2, 3))) void print(const char* fmt, ...)
    {
        char buf[2048];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        text += buf;
        std::fputs(buf, stdout);
    }
};

// ── 边宽列（10–90% 上升宽度；住 `rtgi_motion_sharpness.cpp`）─────────────────────────
// 拆缝理由 = 那个 TU 的头注（一根秤砣的口径与排布，和「一面之内怎么起引擎」不同轴）。
// 算子与采样在度量层（`rtgi_motion_metric.*`），本头只出「口径文本 + 三个打印入口」。

/// 采样窗口的**一句**人话回显（表头与 `-h` 共用这一份，两处各写一遍迟早漂成两种口径）。
[[nodiscard]] std::string rtgiMotionSharpGeometryText();

/// 一臂的边宽汇总行（与尖峰那两行并排打印）。`unavailable` 非空 = 本采集面整列不适用，
/// 把原因原文打出来（尺寸不符那格的处置是「换面或重标窗口」，不是给一个数）。
void printRtgiMotionSharpSummary(RtgiMotionReport& r, const char* armName,
    const RtgiMotionSharpSeries& s, const std::string& unavailable = {});

/// 逐帧边宽表 + 两臂配对汇总（A/B 都要采到才打印；`pair` = `rtgiMotionSharpPair` 的产物）。
void printRtgiMotionSharpTable(RtgiMotionReport& r, const RtgiMotionSharpSeries& a,
    const RtgiMotionSharpSeries& b, const RtgiMotionSharpPair& pair);

/// 读数格式化：NaN = 「—」（空带 / 首帧无前帧 / changed 空集 / 帧计数没推进这几种「无定义」
/// 共用一个记号，具体原因在表头与守卫里点名，不在数字上打哑谜）。口径同 `rtgiDollyNum`。
[[nodiscard]] std::string rtgiMotionNum(double v, int digits = 4);

/// 三元组 → 「(x, y, z)」文本（表与守卫共用一份：推拉档的机位回显在两处出现，各写一遍就会
/// 有一处先改位数，读者对不上两边是不是同一个数）。
[[nodiscard]] std::string rtgiMotionVecText(const std::array<double, 3>& v);

/// 把角度差折回 (−180, 180]：yaw 是累加角，跨 0°/360° 边界时直减会跳 360（先例 =
/// `temporal_smear.cpp` 的配对折角）。
[[nodiscard]] double rtgiMotionFoldDeg(double deg);

/// 跑六道仪器守卫（住 `rtgi_motion_guards.cpp`）。返回守卫是否全绿——本命令**没有画质阈值**，
/// 非零退出的唯一途径就是这里红。`capture` = 这一跑采的那一面 + 那条尾：G2 按它现算
/// 「该出现哪几行日志」（判据随采集口径分岔，见 `rtgi_gates.h`）。
bool runRtgiMotionGuards(RtgiMotionReport& r, const RtgiMotionArm& a, const RtgiMotionArm& b,
    const RtgiMotionStimulusSpec& stim, const RtgiMotionCapture& capture, uint32_t anchor,
    uint32_t burst, bool aaMode, const RtgiMotionAbSummary& ab);

// ── 逐级清单与逐级汇总表（住 `rtgi_motion_ladder.cpp`；拆缝理由见那个 TU 的头注）──────
// 三个都是**纯函数**（字符串进、字符串/表出，不碰引擎不碰磁盘）⟹ selftest 闭式直测。
// 「一面之内的一跑」（两臂采集 + 表 + 守卫）不抬进本头：它的调用点与定义同 TU
// （`cmdRtgiMotion` 的逐级循环就在 `rtgi_motion.cpp`），抬出来只会多一处能被绕过的入口。

/// 逗号分隔的面名清单（去空白、跳空段）。`--ladder` 与单枚 `--attachment` 共用这一支笔。
[[nodiscard]] std::vector<std::string> rtgiMotionSplitFaces(const std::string& spec);

/// `--ladder` 的规格 → 采集面清单：交付面的两个别名（delivery/swapchain/空值）归一成
/// `delivery`，同名面只留一次（跑两遍 = 白付两次引擎进程，还会在表里冒充两级）。
[[nodiscard]] std::vector<std::string> rtgiMotionLadderLevels(const std::string& ladderSpec);

/// 第 `index` 面的产物子目录名（「序号_面名」：序号让目录按采集序排，面名让人不打开 result.txt
/// 也知道里面是哪一面）。
[[nodiscard]] std::string rtgiMotionLevelDir(size_t index, const std::string& attachment);

/// 逐级汇总表（两臂的 mean/p50/p95/削顶/压黑/尖峰突出度 + 比值，一面一行）。
void printRtgiMotionLadderTable(
    RtgiMotionReport& r, const std::vector<RtgiMotionLevelResult>& levels);

}  // namespace RGL::imgqa
