#pragma once
//
// rtgi_dolly_metric.h —— `imgqa rtgi-dolly` 的**纯度量层**（无引擎、无 IO、除 OpenCV 外无依赖）。
//
//   为什么拆这一刀（同 `rtgi_motion_metric.h` / `shadow_kernel_metric.*` 那条「口径 vs 仪器」的缝）：
//   阶梯机位、描述统计、滞后比值、历史在场性判据这四族算子要能被**合成小图 / 合成数字闭式自检**
//   （`selftest_rtgi_dolly.cpp`，不启引擎）。留在采集 TU 里，selftest 就够不着它们。
//   跨 TU 的类型与口径常量唯一出处 = 本头。
//
//   ## 比较域 = 8-bit PNG 字节域 luma（与 `rtgi_motion_metric.h` **同一个口径**，不另立）
//
//   luma 本体复用 `byteLuma`（Rec.709 权重直接吃字节、不做 sRGB 解码），整帧 / 边缘带统计复用
//   `rtgiMeanLuma` / `rtgiSpatialNoise` / `rtgiTemporalResidual` / `rtgiEdgeBand`，分位复用
//   `percentileOf`——**一个算子都不抄第二份**（两份 p99 下标口径一旦不同，两台仪器的「p99」看着
//   可比、其实不可比，AGENTS 哲学第 1 条）。本层只新增三件 rtgi-motion 没有的概念：
//   ① 阶梯机位（沿相机前向的**纯平移**，position 与 target 同步 ⟹ 朝向逐位不变）；
//   ② 描述统计（mean / absMean / stddev / p50 / p99 / max，**NaN 跳过**）；
//   ③ 滞后比值与「历史在场性」判据（见下）。
//
//   ## ① 位移为什么由**下标乘**出来，不在两腿之间累加
//
//   往返 dolly 的立命点 = 进场与出场经过**同一个位姿**，两处的差才是纯时域量。若位移按
//   `d += step` 累加，浮点累加序在两腿上不同 ⟹ 同一个位姿的 double 逐位不同 ⟹ 「同位姿对比」
//   的差里掺进机器 epsilon 级别的伪差（读数极小但非零，会被读成「有微小滞后」）。故
//   `rtgiDollyDistance(i, step) = i * step`：同一下标 ⟹ 同一个乘法 ⟹ **逐位相同**，
//   selftest 用 `==`（不是容差）钉这一条。
//
//   ## ② 描述统计的 NaN 纪律（与 rtgi-motion 的「空带 / 首帧」同一条）
//
//   「没有样本」与「样本的统计量是 0」是两件事：NaN 一律**剔除**后统计，剔除到空集就出
//   全 NaN + n=0，由打印层显式出「—」。绝不把 NaN 混进均值（读者会把 nan 当 0），也绝不把
//   「全是 NaN」粉饰成「统计量 = 0」（那是假绿）。
//
//   ## ③ 「本步长有没有把历史切掉」为什么只能**当场量**
//
//   引擎的跳切判据 `cameraJumps`（`kdx/taa_jitter.cppm`）：单帧位移 > 0.25·sceneRadius
//   ⟹ `historyValid = 0`。本仓两处消费它：TAA 历史，以及**去噪尾**的 `denoiseHistoryValid`
//   （`kdx/ecs_impl.cppm` 把同一个纯函数以 `enabled=true` 再调一次，注释写明「去噪尾在 aa=off
//   下也跑」）。而阈值里的 `sceneRadius` 是 CPU 侧 `SceneBounds.radius`，**imgqa 不链 kdx、
//   拿不到**（`temporal_step.cpp` 记过同一课）。所以本量具不猜阈值，改成**同一次运行内的两点标定**：
//
//     · `spN_static` = 静态参考（长累积）的水平/垂直相邻差 → 「历史活着、已收敛」那一端
//     · `spN_cut`    = 一次**远超任何合理阈值**的大跳之后的首帧 → 「历史死了」那一端
//     · `spN_dolly`  = 本步长下动态序列的中位 → 待判的那个数
//
//   判据 = `spN_dolly` 离哪一端近，`rtgiHistoryState` 是这条比的**纯函数**（端点重合时给
//   Indeterminate 而不是硬判——两端没分开 = 本场景本档位下这个探针没有动态范围，说「判不了」
//   比说「PASS」诚实）。`先跑小步长并自证` 的自证就是这三个数 + 这个枚举，随表打印。
//
//   🔴 **2026-11-11 实测：这个两点标定在 doorframe 上不成立**（`--probe -1` 与 `-40` 都判不了）：
//   大跳首帧的 spN 与同位姿沉降差 < 0.07，而静态端（4.82）与探针端（3.02–3.79）差 > 1 ——
//   差值被「探针换了位姿」的内容差异主导，不随历史被切而抬。所以 G6 只是**顾问**（Indeterminate
//   不红），不能拿它当「历史在场」的证明；硬证据是 G1（只平移）与 G3（锚点逐行兑现）。
//   要真正判 cameraJumps 得把 CPU 侧 `SceneBounds.radius` 暴露给 imgqa（未做），不是加大探针。
//
//   ⚠ 口径边界（不许越过去读）：`rtgi_diffuse_full` 的时域是 `rtgi_temporal` 的 EMA，它的历史
//   有效性判据是**世界距离遮挡**（`restir_temporal.comp.slang` 文件头），**不经** `cameraJumps`；
//   所以本探针判的是「这一跳之后还有没有可用的历史」这个**现象**，不判「是 cameraJumps 切的
//   还是遮挡判据拒的」。要归因到具体判据得看被测的是哪条链（普通臂 / `--denoise` 臂），
//   命令的头注与 -h 各自写明。
//
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {

struct BistroCam;  ///< 机位表本体在 `temporal_residual.h`（仓库资产 kBistroCams）

/// 一次沿前向平移后的机位（position 与 target **同步**平移 ⟹ yaw/pitch/fov 逐位不变）。
struct RtgiDollyPose {
    std::array<double, 3> position{};
    std::array<double, 3> target{};
    double fov = 0.0;  ///< 逐字透传 `base.fov`（工具不另定一枚 45 = 第二份真相）
};

/// 相机前向单位向量 = `normalize(target − position)`（`position == target` = 抛：无从定朝向）。
[[nodiscard]] std::array<double, 3> rtgiDollyForward(const BistroCam& base);

/**
 * 命令行机位规格 → 位姿：`"px,py,pz;tx,ty,tz;fov"`（三段用 `;` 分隔，允许空格）。
 *
 * 为什么需要它：`--camera` 的机位表是 bistro 的仓库资产（`kBistroCams`），而本量具现在也要
 * 跑别的场景（village_fantasy 的机位住在资产目录自己的 scene_layout.py，不许在 imgqa 里抄
 * 第二份）。规格串由调用方从那份单一真相源生成后原样传入。
 *
 * 形状不认识（段数/个数不对、非数、非有限、fov ≤ 0、position == target）一律 `nullopt`：
 * 调用侧点名原文与期望格式并失败，**绝不**静默回落到默认机位（那是在另一个机位上下判据）。
 */
[[nodiscard]] std::optional<RtgiDollyPose> rtgiDollyPoseFromSpec(std::string_view spec);

/**
 * 世界 up（与 `kdx/base/model/camera.cppm::CameraState::up` 的初值同一枚约定 = +Y）。
 * 🔴 它是**引擎的**约定，不是本工具可选的旋钮：右向量算错一根轴 ⟹ 「左右横移」量成"上下飘"，
 *   而表上三列照样出数（`lag` / DCR / 火点都不认识相机往哪儿动）。闭式锚 =
 *   `selftest_rtgi_dolly.cpp` 里那组「right ⟂ forward ⟂ up、且朝向逐位不变」。
 */
inline constexpr std::array<double, 3> kRtgiMotionUp{0.0, 1.0, 0.0};

/// 往返阶梯的运动轴（两种都是**纯平移**：position 与 target 同步 ⟹ 朝向逐位不变）。
enum class RtgiMotionAxis {
    Forward,  ///< `dolly`：沿视线推拉（有视差、有去遮挡）
    Right,    ///< `truck`：沿相机右向量横移（用户报的主症状「左右移动下最明显」）
};

/// 相机右向量 = `normalize(cross(forward, worldUp))`（右手系、up=+Y 下 = 屏幕右）。
/// 🔴 视线与世界 up 接近平行（正俯仰 90°）= **退化** ⟹ 抛并点名机位：此时「左右」在屏幕上
///   没有唯一方向，硬给一个数会静默变成沿某条随机轴平移。dolly 轴不受这条影响。
[[nodiscard]] std::array<double, 3> rtgiDollyRight(const BistroCam& base);

/// `base` 沿给定轴平移 `distance`（带符号）。两种轴共用同一份加法 ⟹ 除了轴向量本身，
/// 阶梯、锚点表、落帧口径**没有任何一处**按运动种类分岔（这是「truck 不复制一台仪器」的机器形态）。
[[nodiscard]] RtgiDollyPose rtgiTranslatePose(
    const BistroCam& base, double distance, RtgiMotionAxis axis);

/// `base` 沿前向平移 `distance`（>0 推进、<0 拉远）。**不**改 fov。
/// = `rtgiTranslatePose(base, distance, Forward)` 的薄壳：既有调用点（`rtgi-dolly` 那台）一个不改，
/// 因此它的读数逐位不变；新代码请直接用 `rtgiTranslatePose`，别再按名字猜轴。
[[nodiscard]] RtgiDollyPose rtgiDollyPose(const BistroCam& base, double distance);

/// 运动轴 → 人话名（表头与 `rows.json` 用；两份文案同源，不各写一遍）。
[[nodiscard]] const char* rtgiMotionAxisName(RtgiMotionAxis axis);

/// 第 `i` 档的位移 = `i * step`（**由下标乘**，理由见头注 ①）。`i < 0` 或 step 非有限 = 抛。
[[nodiscard]] double rtgiDollyDistance(int i, double step);

/**
 * 阶梯的档位序列（= 采集序）。`roundtrip = true`：进场 `0..hops` 再出场 `hops−1..0`
 * （同一档位出现两次 = 往返口径的本体；**不重复**采 `hops` 那一档两次，也不在 `0` 处首尾重复）。
 * `roundtrip = false`：只跑进场 `0..hops`。
 * @param hops 每腿跳数（≥1；0 = 没有运动 = 本命令无对象，抛）
 */
[[nodiscard]] std::vector<int> rtgiDollyLadder(int hops, bool roundtrip);

/**
 * 采集时序表（**纯函数**，selftest 直测）：档位 → 绝对帧锚 → 计划停留。
 *
 * 为什么把它从采集 TU 提出来（缝 = 「算该在哪些帧采」vs「真的去采」）：本命令的全部可复现性
 * 主张都落在这张表上——锚点是**帧号的纯函数**（不是「写完睡一会儿」），跨进程同一组输入出同一
 * 张表。留在匿名 namespace 里，这条主张就只有注释在替它说话。
 *
 * 非法输入 = **抛**，不静默改间隔：间隔被悄悄改小 ⟹ 每帧的历史深度变了 ⟹ 读数是另一个口径的，
 * 而表格长得一模一样（`shotBurstAt` 当年判死的「静默退回相对锚」是同一类失效）。
 * ⚠ 采集侧另有一条**运行期**退让（引擎没跟上时把整段锚点后移），它由守卫 G3 数着行数并打印；
 * 本函数管的是「计划」，不是「让步」。
 *
 * @param startFrame 第一行的锚点（= kBurstAnchorBase + 热身）；必须 > lead
 * @param ladder     每行取的档位（`rtgiDollyLadder` 的产物；空 = 抛）
 * @param lead       计划停留（写入机位 → 采集之间渲染的帧数，≥1）
 * @param spacing    相邻锚点的帧距（≥ lead + 2：留量给「写入落帧 + 两次 HTTP 往返」）
 */
struct RtgiDollyTiming {
    std::vector<int> pose;             ///< 每行的档位
    std::vector<uint32_t> anchor;      ///< 每行的绝对帧锚（计划值）
    std::vector<uint32_t> writeBy;     ///< 写完机位后读回的帧计数上界（= anchor − lead）
    uint32_t lead = 0;
    uint32_t spacing = 0;
};
[[nodiscard]] RtgiDollyTiming rtgiDollySchedule(
    uint32_t startFrame, const std::vector<int>& ladder, uint32_t lead, uint32_t spacing);

/// 一次沿前向的位移在像素上该有多大：`dist × (heightPx / (2·tan(fov/2))) ÷ depth`（针孔）。
/// `depth ≤ 0` = 抛（目标在相机后/重合时「位移多少像素」无从定义）。**只作换算说明**，不进判据。
[[nodiscard]] double rtgiHopPixels(double dist, double depth, double heightPx, double fovDegrees);

/// 一列数的描述统计。空集 / 全 NaN ⟹ 全 NaN + `n = 0`（**不是** 0，见头注 ②）。
/// `stddev` = 总体标准差（除以 n，不是 n−1：本层要的是「这批读数的离散度」，不是对总体的估计）。
struct RtgiSummary {
    double mean = 0.0;     ///< 算术均值（NaN 已剔除）
    double absMean = 0.0;  ///< |x| 的均值（**不与 mean 混**：正负相消时 mean 会假装「没变化」）
    double stddev = 0.0;   ///< 总体标准差
    double p50 = 0.0;      ///< **p50 分位**（`percentileOf` 同一下标口径，**不是真中位**：偶数样本上低半个序）
    double p99 = 0.0;      ///< p99 分位（同上）
    double max = 0.0;      ///< 最大值（有符号，不是 |x| 的最大）
    int64_t n = 0;         ///< 参与统计的样本数（NaN 剔除后）
    [[nodiscard]] bool empty() const { return n == 0; }
};
[[nodiscard]] RtgiSummary rtgiSummarize(const std::vector<double>& xs);

/// 滞后比值（「本帧离它的收敛态有多远」÷「相邻两档的收敛态之间有多远」）。
/// 分子 = `mean|dyn − refNow|`，分母 = `mean|refPrev − refNow|`。**分母 ≤ `signalFloor` ⟹ ratio = NaN**
/// （除以「两档看起来一样」的分母 = 把噪声放大成读数；NaN 由打印层出「—」，不是 0）。
/// 四张图尺寸不齐 = 抛（逐像素差没有定义）。
///
/// `mask`（2026-11-16 加，默认空 = **逐位不变**）：非空时分子分母都只在这个 `CV_8UC1` 掩膜内求
/// 均值（转给 `rtgiTemporalResidual` 的同一枚掩膜参数）。加它的判据 = `imgqa regions --labels
/// --motion dolly` 要**逐区域**的滞后比，而这条式的分子与分母必须吃**同一批像素**——在本函数外
/// 各自再实现一遍 masked mean 就是「两份 p99 下标口径」同类的错（AGENTS 哲学第 1 条）。
/// 🔴 `rtgi-dolly` 自己的调用点一个都没改（不传 mask）⟹ 那台的读数逐位不变，由
/// `selftest_rtgi_dolly.cpp` 与 `--regress` 的既有锚兜住。
struct RtgiLagStat {
    double lag = 0.0;      ///< 分子（LSB）
    double signal = 0.0;   ///< 分母（LSB）
    double ratio = 0.0;    ///< lag / signal；分母不足时 NaN
};
[[nodiscard]] RtgiLagStat rtgiLagStat(const cv::Mat& dyn, const cv::Mat& refNow,
    const cv::Mat& refPrev, double signalFloor = 0.05, const cv::Mat& mask = {});

/**
 * 字节域**削顶 / 压黑**占比（`.first` = ≥254 的占比，`.second` = ==0 的占比）。
 *
 * 为什么它是读数而不是脚注：本量具的整个口径是 8-bit PNG 字节域（与 rtgi-motion 同一条），而
 * 255 与 0 附近的差别被交付链吃掉了——均值亮度在一张 97% 削顶的图上是**假象**（它会说「画面
 * 亮且稳定」，其实是「什么都看不见」；`rtgi-dolly` 首跑真机就撞到这个形态：门洞机位的 GI 链尾
 * 附件整幅贴在 254 上，spN 只剩 0.02 LSB）。写进表里之后，「Δ(a) 只有 0.1 LSB」这句话到底是
 * 「时域链很稳」还是「图整个贴在 255 上」，读者一眼能分。
 * 阈值取 ≥254 而不是 ==255：254 已经在 sRGB 编码曲线的饱和段（再亮也只有 254/255 两格可去）。
 */
[[nodiscard]] std::pair<double, double> rtgiClipFractions(const cv::Mat& luma);

/// 历史在场性的三态。**Indeterminate 不是「通过」**：它说「本探针在这台机器/这个档位上没有
/// 分开两端，因此本批读数不能声称历史活着」。
enum class RtgiHistoryState { Alive, Cut, Indeterminate };
[[nodiscard]] const char* rtgiHistoryStateName(RtgiHistoryState s);

/**
 * 两点标定后的历史在场性判据（纯函数，selftest 直测）。
 *
 * 令 `head = spNCut − spNStatic`（探针的动态范围）。**先问两端有没有分开**：
 *   `head > kRtgiHistoryMinHeadFactor × spNStatic` **且** `head > kRtgiHistoryMinHeadAbs`；
 * 两条是 AND 而不是 OR：只用相对判据时，`spNStatic = 0`（全平图）会让任何 `head > 0` 都算
 * 「分开了」——0.5 LSB 的抖动被 100% 的比值判成可靠标定端，那是拿除法冒充证据。分不开 ⟹
 * **Indeterminate**（无从归因，说 PASS 是撒谎）。分开之后：
 *   · `spNDolly ≤ spNStatic + 0.25·head` ⟹ **Alive**（贴着「有历史」那一端）；
 *   · `spNDolly ≥ spNStatic + 0.75·head` ⟹ **Cut**（贴着「历史死了」那一端 = 本步长太大）；
 *   · 中间地带 ⟹ Indeterminate（不硬判：量具有责任说「分不出来」）。
 * 0.25 / 0.75 是对称的死区宽度，不是画质线；它判的是「数落在标定区间的哪一头」。
 * 任一端为 NaN / 负数 / `cut < static`（标定端反而更平 = 探针反了）= Indeterminate。
 */
[[nodiscard]] RtgiHistoryState rtgiHistoryState(
    double spNStatic, double spNDolly, double spNCut);

/// 探针动态范围下限（相对静态端）。见 `rtgiHistoryState`。
inline constexpr double kRtgiHistoryMinHeadFactor = 2.0;
/// 探针动态范围下限（绝对值，LSB；`spNStatic` 恰 0 时用这条兜住）。
inline constexpr double kRtgiHistoryMinHeadAbs = 1.0;

}  // namespace Knodax::imgqa
