#pragma once
//
// selftest.h —— `imgqa selftest` 的**跨 TU 共享层**（Checker + 两个共享断言辅助 + 133 条
// testXxx 声明）。
//
//   为什么拆：`selftest.cpp` 到 1927 代码行（工具侧上限 500）被文件护栏逼出刀。缝按**被测
//   仪器**切，一个仪器族一个 TU（先例 = `ao_noise_metric.h` / `temporal_swim.h` /
//   `shadow_kernel_metric.h`；同一个命令的整块不切两刀）：
//
//     · `selftest.cpp`             = **地基**：`image.cpp` 的图像算子（sRGB 往返 / ID 解码 /
//                                    连通域 / 任一通道差 / 分簇 / percentile100 空集守卫）+
//                                    `judge.cpp` 的判据与反模式注册表 + `cli.cpp` 的 CLI 注册表
//                                    + `cmdSelftest` 汇总路由
//     · `selftest_judgments.cpp`   = **判定口径与配置解析**：`temporal.cpp` 的 temporalDiffStat /
//                                    `makeProfile` 的键名校验 / `engine.cpp` 的 logTail 取证 /
//                                    `engine_lua_edit.cpp` 的表跨度边界（债-93）/
//                                    `material_attribution.cpp` 的 glb 长度校验（债-99）/
//                                    `analytic.cpp` 闭式解 / `aa_coverage.cpp` 的覆盖率反解
//     · `selftest_shadow.cpp`      = **阴影族两台量具**（shadow-softness / shadow-kernel-scale）：
//                                    profile 生成面（lua 覆写门）+ 度量算子面（闭式）
//     · `selftest_grain.cpp`       = **shadow-grain 口径层**（影场颗粒度，判据 3）：任务钦定
//                                    四条算子自检（棋盘/竖条纹=1.0、34 宽斜坡=1/33、常数=0）+
//                                    线性域锚点 / eps 守卫 / clip / 窗口纪律，全部闭式不启引擎
//     · `selftest_seam.cpp`        = **shadow-cascade-seam 口径层**（相邻级联阴影分歧，债-110）：
//                                    任务钦定台阶闭式（常数场=0、0.25 台阶=0.25、高度 1=1.0、
//                                    宽 33 斜坡 halfWidth=1=1/33）+ 翻转率精确分数与严格阈值 +
//                                    线性域锚点 / eps / clip / band 是分母 + 四条守卫各一条抛，
//                                    全部闭式不启引擎
//     · `selftest_survival.cpp`    = **shadow-caster-survival 口径层**（阴影遮挡体存活率，债-139
//                                    补位）：同图→四项恰 1.000 / 全 0→恰 0.000 / 🔴 立命断言
//                                    「只丢小块总面积不变」合成对（面积存活率恰 1 而小块档恰 0）/
//                                    消失-变淡各一条闭式 + 边界每半边 + 分档边界 + 8 邻接 +
//                                    空档 NaN + 守卫各一条抛 + 闸门 C/D + 挂号，全部闭式不启引擎
//     · `selftest_edge.cpp`        = **shadow-edge-ruler 口径层**（影边世界位置绝对尺）：🔴 立命
//                                    断言「合成斜坡 50% 过零点误差 <1e-9」+ 变宽 50% 点不动 +
//                                    全 0/全 1/多过零三守卫（多过零必须抛）+ worldPerpMm 闭式 +
//                                    级联公式链闭式对账 + 闸门 C/D（含零臂/零板空集合守卫）+
//                                    挂号，全部闭式不启引擎
//     · `selftest_ao_residual.cpp` = `ao_metrics.cpp` 的度量层 + `temporal_residual.cpp` 的
//                                    时域绝对残差（折叠 / 区域纪律 / τ 闭式 / 梯度能量）
//     · `selftest_bands.cpp`       = **不读图、不启引擎的纯度量层**：bandTableOf 分带 /
//                                    rejectCrossTab 交叉表 / EMA 抑制比 / diffstruct 结构差分
//     · `selftest_motion.cpp`      = **运动态时域族**：`temporal_flicker_metric.cpp` /
//                                    `temporal_homography_metric.cpp` / `temporal_yaw_remap.cpp`
//     · `selftest_block.cpp`       = **diffblock 形态判据**（★0.5-b1）：五条阳性锚点 /
//                                    τ 语义 / erode↔distanceTransform 等价性（合成亮度图直测
//                                    口径层，不读 PNG 不启引擎）
//     · `selftest_ao_noise.cpp`    = **ao-noise 口径层**（债-90/91/96）：diffFrames 帧差三量闭式 /
//                                    printAoScanline 的「无定义不出数」纪律 / oidOf 认不出即抛 /
//                                    burstDiffFiles 帧数不足早退出声（合成小图直测）
//     · `selftest_swim.cpp`        = **taa-swim 仪器层输出面**（债-94）：lagTable 输出行数
//                                    不随实测噪声变（合成帧序列 + captureStdout 直测打印形态）
//     · `selftest_blend_sort.cpp`  = **blend-sort 口径层**（债-132）：投影锚点 / 合成闭式 /
//                                    显示链金标准 / 判别力 / 三条拒跑 / 挂号（合成 BlendPiece
//                                    直打 `blend_sort_metric.cpp`，不启引擎、不读文件）
//     · `selftest_rtgi.cpp`        = **rtgi-hits 口径层**（RTGI 批 2 刀 4b-1）：数据消费层
//                                    （真实两份数据档 + 坏数据必炸）/ OBB 与球的闭式锚 /
//                                    决定 C 的推导本体（G 夹逼 + bound ≤ 2·G_chord/c 的注入
//                                    越界定理）/ 反半端到端（合成 4 像素场景四条注入各恰红
//                                    一格 + 恒等注入识破）/ 弱格式三臂 / bin 读盘往返
//     · `selftest_rtgi_grid.cpp`   = **rtgi-grid 闭式几何层**（RTGI 批 2 刀 5）：SH 基正交归一与
//                                    分量顺序 / 球面多边形矩三个闭式锚（八分球、球冠 1/n² 收敛、
//                                    裁剪方向）/ 精确系数（原点对称 ⟹ 奇数 l 恒 0；球冠对独立
//                                    闭式；遮挡对参考求积）
//     · `selftest_rtgi_grid_replay.cpp` = **rtgi-grid 累加与判决层**（同上，与被测层同缝切开：
//                                    那边到 511 代码行顶护栏）：重放两套累加对拍手工实现 / 方差
//                                    累加器接错源 / 紧容差与逐格判定与单调性判决线 / 反半四条
//                                    端到端 + 恒等注入识破 + 无靶必抛
//     · `selftest_readback.cpp`    = **readback 纯判据层**（同帧原始回读）：三个投影算子闭式锚 /
//                                    J2 合成 PNG 单字节变异 / J1 容器 width·名字·format 三变异 /
//                                    J3 全 255 与四个锚点值的边界 / J4 逐字节相同 / 挂号，
//                                    全部闭式不启引擎
//
//   为什么 Checker 必须住在这里：`chk` **只在失败时打印** ⟹ 全绿时 stdout 只有一句汇总，
//   这套自检**没有「逐条通过」的正向读数**。每个 TU 各抄一份 Checker 的后果不是编译不过，
//   而是 `bad` 变成九份，`cmdSelftest` 只看得见自己那一份 = 另外八份的失败**静默吞掉**。
//   共享小工具（throwsStd / captureStdout）同理：单一出处，别处不许再抄第二份。
//
//   ⚠ 断言条数 = 本文件的机械护栏：**口径必须连命令一起写死**，否则两个人数出两个数（实测踩过：
//   旧注释只写"grep -cE 数 chk 调用点"，改前用 `c\.chk\(` 数 .cpp 得 338、用 `\bchk\b` 连 .h 与
//   注释一起数得 343，护栏当场不可证伪）。**唯一口径**：
//       grep -cE 'c\.chk\(' tools/imgqa/selftest*.cpp | awk -F: '{s+=$2} END {print s}                   # = 1935
//   （只数 .cpp 里的调用点，**不含** selftest.h 的成员函数定义、不含注释。）
//   2026-11-18 读回通路批：1650 → 1705（+55）。**每族**都上过变异（不是逐条：拼名 / 空表
//   那类平凡断言靠同族的夹具一起被覆盖，没单独买变异），可红的实测出处 =
//   `toolfix/log/mutate_newgroups{,2,3,4}.txt`：`selftest_region_geom`（两种浮点档 + 单通道
//   统计 + 通道越界）、`selftest_region_table`（登记表声明格式 / 对账 / `rtgi_hitdist` 不在表里）、
//   `selftest_region_crops`（图名带腿）、`selftest_rtgi_dolly`（truck 轴闭式）、
//   2026-11-21 场景默认下沉批：1696 → 1698（两条都在 `testLuaEditBlockBoundary`，动因 =
//   出厂 `configs/scene.lua` 的 `environment.intensity` / `ao.strength` 搬进资产 sidecar 的
//   `scene` 段当默认（规则 → `docs/场景配置下沉_plan.md`），imgqa 的 envIntensity / aoStrength
//   覆写门改走 `forceValueInTable`「缺席即插」）：① **前提守卫**——出厂文件里这两枚键确实不在
//   （键哪天写回来，这条先红，而不是让"缺席即插"的锚点静默退化成恒真）；② 严格版
//   `overrideValueInTable` 在同一份真文件上**必须仍抛**（防"缺席即插"顺手把债-93 的表跨度
//   边界放松成跨表改键）。原「真交付锚」改写成"两枚键各落进自己的表 + 花括号仍配对"，条数不变。
//   2026-12-25 playground 锚点批：1845 → 1847（+2）——交付配置的默认场景改由 playground
//   profile 覆盖 scene.lua，entities 装靶门/机位写入/闭式场景事实改走同一生效解析；新增
//   「生效场景档可从交付配置独立读出」一条，原「无 profile/无 entities 必抛」改成显式清空
//   subsystems.lua 声明（否则 playground 档仍生效），仍逐条可红。
//   可红性逐条核过：① 往出厂 environment 块写回 `intensity` 即红；② 把严格版的未命中分支
//   也改成插即红；改写那条把插入落到表外（文件尾）即红（`countTableKeyHits` 数到 0）。
//   2026-11-20 F2 批：1705 → 1711（N0/N1 profile 显式 `denoise_shape` + `denoise_split_tail` +
//   债-204 后湿面那条已删，共 4 条；变异 = 把 N0 的 `denoise_shape` 分支写成 true，自检在
//   N0 那条红，见 `toolfix/log/mutate_denoise_n0.txt`）。
//   新 TU `selftest_capture_attachments`（`/state` 解析 / 名单装配 / `--motion` 词汇 / 账本腿核对）。
//   ⚠ 一处未由变异覆盖：`/state 解析：条目数…` 那条是**夹具写坏**（宽 1280 误写成 128）时自己
//   抓出来的（当场红），与变异等价但不是变异；留名免得后来者以为它也进过变异表。
//   2026-11-22 债-155：1696 → 1699（三条全在 `testShadowTransportSearch` ⑨c：固定分母最优
//   仍指回真答案 / 不等于诱饵 / 诱饵在固定分母口径下更差）。可红性实跑：把 `searchWorldShift`
//   的 `buildFixed` 挪进候选循环（M5），这三条全红，读数见 `shadow_transport_metric.h` 的 M5 段。
//   2026-11-22 债-199 第一半（rawdiff 判据层 + 自检）：1699 → 1726（+27，全在新 TU
//   `selftest_rawdiff.cpp`：确定性阳性锚 5 + 1 ULP 最小复现 5 + 抖动地板两侧 7 + 同落帧/格式/
//   尺寸/缺附件/重复前置 7 + half·float 解码器与格式表闭式锚 7，其中 5 条前置断言走同一个
//   `chkPrecondition` 静态调用点）。为什么涨：新增一台**不启引擎**的常驻门，六个场景各自要能被
//   单独证伪——1 ULP 那条是「15 texel × 1 ULP 而 PNG 锚照样命中」的最小机器复现，同落帧那条
//   钉死「不同落帧被读成逐位相同」的坑。可红性实跑：① 把 deterministic 跨臂"必须逐位相同"
//   改成恒真 → 1 ULP 用例红；② 删掉 checkFrames 调用 → 同落帧用例红。详见本轮报告。
//   2026-11-22 债-199 复核补洞（rawdiff 特殊档参与判决）：1726 → 1741（+15，全在
//   `testRawdiffSpecialBuckets`）：① 跨臂 +0→−0（signMismatch 1 > 地板 0，旧实现三指标全在
//   地板内会 PASS）② 跨臂引入 NaN（nonFiniteMismatch 1 > 地板 0，accountScalar 遇非有限就
//   return，maxAbs/maxUlp 都不记）③ 同一位模式 NaN 不算 mismatch（armA.nonFiniteMismatch==0）
//   各 5 条，另 1 条手搓 metrics 钉住 deterministic 分支里显式写出的两档（不靠 cellsDiff 兜底）。
//   为什么涨：前面把 signMismatch / nonFiniteMismatch 当"只计数不判决"的旁证，复核发现它们能被
//   格数地板放过，而债-199 的 raw 面带符号、也会出 NaN。可红性实跑：删掉 jittery 两项特殊档
//   比较 → ①当场红；cp 回滚核对 sha256 → 全绿。
//   2026-12-18 P0-C1：1775 → 1785（+2 在 `testKeyValidation`：交付 runtime.lua 的注释里出现
//   `headless = false` 时，覆写必须落在真键上而不是注释里。动因 = village_fantasy 对齐档实测：
//   旧 `replaceValue` 裸 find 命中头注释 ⟹ 引擎以窗口模式 2800×1575 跑而工具以为 headless
//   1280×720。可红性：把 engine_profile.cpp 的 `subLuaLine` 换回 `replaceValue` 两条都红。
//   +8 在 `checkDollyPoseSpec` / 挂号：`--camera-pose` 规格串的解析与拒绝形态，以及默认空串）。
//   2026-12-19 P1-F1：1785 → 1804（+19 全在新 TU `selftest_luma.cpp`：`luma-stats` 口径层的
//   最近秩分位 6（ramp 锚点 + 空集哨兵）、亮度系数 2（红/绿单通道钉顺序）、四像素全字段 7、
//   系数和与全白 2、254/1 反向 1、空图守卫 1。为什么涨：亮度的两个分位定义与逐像素钳位边界
//   是全部对比读数的地基，口径漂了没有任何图片判据能发现（每个数都"看起来像亮度"）。可红性：
//   见 `selftest_luma.cpp` 头注释的 M1–M5，逐条对应一个变异）。
//   🔴 改这个数字的仪式：只在**逐条可红**的断言进出时改。曾删掉 `topLevelValueOf` 的两条断言
//   ——npos 分支经 findKeyHits 不可达 ⟹ 改前改后都绿，**买了信心不买覆盖**，那种断言不配进这个数。
//   （数字怎么从 362 一路涨到今天的流水账不在这里维护，见 git log -p 与各 testXxx 的注释。）
//   丢一条断言**不会让任何东西变红**，它只会让「0 条失败」少守一件事——所以这条计数比编译更值得守。
//   ✅ 已机械化（债-123，2026-10-16）：`tools/checks/rules_text.py::imgqa_selftest_checks` 每次构建
//   三口径对账（本行 grep 行数 / 剥注释后出现次数 / 这里写死的期望），并双向对账 testXxx 的
//   2026-12-20 火点指标：1804 → 1823（+19 全在新 TU `selftest_firefly.cpp`：`firefly_metric`
//   口径层的阳性锚点/严格边界/中位 vs 均值/自发光与非 PBR 排除/法线守卫/细线簇/朝向与材质
//   分格/三条守卫；变异红线见该 TU 头注）。
//   2026-12-20 动态噪点：1823 → 1837（+14 全在新 TU `selftest_motion_noise.cpp`：摆幅/分格/
//   朝向/focus/NaN 跳过与四条守卫；变异红线见该 TU 头注）。
//   2026-12-23 债-221：1837 → 1840（+3 在 `selftest_velocity.cpp` ⑨：0..1 与 0..100 两把尺子
//   同一份数据的闭式值 + 同数字不同刻度的可区分性；另两条命名面检查是 `static_assert`，不进
//   本计数。可红性：把 percentileFraction 的 p 当 0..100 用（乘 100）→ 第一条红；把
//   percentile100 改吃 0..1 → 第三条红）。
//   2027-01-01 数学视图阶段 2 第 1 步：1909 → 1935（+26 全在新 TU `selftest_sensitivity.cpp`：
//   四种浮点格式闭式统计 / 非有限不计入范数 / 未知格式跳过 / 长度不符抛 + 合成 manifest/state
//   端到端 JSON 与反锚 declaredZeroButNonzero rc=1 + 缺输入抛）。变异红线见该 TU 头注。
//   2026-12-23 债-224 ②：1840 → 1847（+7 全在 `testDeliveryEntitiesGate`：下沉形态生成成功 /
//   靶落在场景档 / 全局不新增 entities / 靶全文恰 1 份 / 无位置抛 / 两来源并存抛 / 档名带
//   .lua 抛。可红性实测：把生效场景档解析判成恒假 → 4 条红；删掉档名后缀守卫 →
//   第 7 条红（它断言消息，因为不带守卫时「读文件失败」同样抛）。
//   声明·定义·cmdSelftest 调用三方集合——定义了没被路由 = 整条测试静默不跑，只有那条护栏抓。
//   判据与盲区 → docs/风格检查规则.md §13。
//
#include "imgqa.h"

#ifdef _WIN32
#include <io.h>  // _dup/_dup2/_fileno/_close（captureStdout 的 fd 换绑）
#else
#include <unistd.h>  // captureStdout 的 fd 换绑（dup/dup2/close）
#endif

#include <cstdio>
#include <exception>
#include <string>
#include <vector>

namespace Knodax::imgqa {

// fd 换绑的小包装：POSIX 与 MSVC CRT 名字不同，且不能 #define close（本仓另有
// 一个同名局部函数，宏会把它的名字改掉）。selftest 的其余部分完全不碰平台差异。
namespace {
#ifdef _WIN32
inline int fdDup(int fd) { return ::_dup(fd); }
inline int fdDup2(int from, int to) { return ::_dup2(from, to); }
inline int fdFileno(std::FILE* f) { return ::_fileno(f); }
inline int fdClose(int fd) { return ::_close(fd); }
#else
inline int fdDup(int fd) { return ::dup(fd); }
inline int fdDup2(int from, int to) { return ::dup2(from, to); }
inline int fdFileno(std::FILE* f) { return ::fileno(f); }
inline int fdClose(int fd) { return ::close(fd); }
#endif
}  // namespace

/// 失败计数器（**全部 selftest TU 只有这一份**）：只在失败时打印，`bad` = 失败条数，
/// 同时是 `cmdSelftest` 的退出码依据（非 0 → 1）。
struct Checker {
    int bad = 0;
    void chk(const char* name, bool cond, const std::string& extra = "")
    {
        if (!cond) {
            std::printf("  FAIL %s %s\n", name, extra.c_str());
            ++bad;
        }
    }
};

/// 断言「这一句必须抛 `std::exception`」。与 CLI 面的 `throwsUsage`（定义在 `selftest.cpp`）
/// **不是一条**：那条只吃 `UsageError` 类型，因为 main 靠它把 rc 分成 2（你敲错了）与 3
/// （跑挂了）；这条只问「抛没抛」，用于配置门与算子的前提守卫。
///
/// 跨 TU 共享：阴影族（臂塌缩拒绝 / 尺寸守卫）、diffstruct（前提守卫）、时域残差（缺帧 /
/// 奇周期）三处都用它。原先残差段自己还抄过一个同义的 `throws` lambda，已收敛到这一份。
template <class F>
bool throwsStd(F fn)
{
    try {
        fn();
        return false;
    } catch (const std::exception&) {
        return true;
    }
}

/// 捕获 `fn` 打印到 stdout 的内容（printf 级，含中文）。输出面自检共用（单一出处，
/// 同 `throwsStd` 的理由）：`printAoScanline`（债-91「不出数」= 输出里**没有**那行）与
/// `lagTable`（债-94 输出行数稳定性）判据的都是**打印形态**，只能从 stdout 上断言。
/// 实现 = 临时文件换绑 fd（`std::printf` 走 C 层 fd 1，C++ 流重定向管不到它）；
/// `fn` 抛异常也先把 stdout 换回来再传播——闸门自己不许把 stdout 弄丢。
template <class F>
std::string captureStdout(F fn)
{
    std::fflush(stdout);
    const int saved = fdDup(fdFileno(stdout));
    std::FILE* tmp = saved < 0 ? nullptr : std::tmpfile();
    if (tmp == nullptr) {  // 兜底：环境造不出临时文件就照常执行不出捕获（断言会因空串红）
        fn();
        return {};
    }
    fdDup2(fdFileno(tmp), fdFileno(stdout));
    std::exception_ptr err = nullptr;
    try {
        fn();
    } catch (...) {
        err = std::current_exception();
    }
    std::fflush(stdout);
    fdDup2(saved, fdFileno(stdout));
    fdClose(saved);
    if (err)
        std::rethrow_exception(err);
    std::rewind(tmp);
    std::string out;
    char buf[4096];
    for (size_t n = 0; (n = std::fread(buf, 1, sizeof buf, tmp)) > 0;)
        out.append(buf, n);
    std::fclose(tmp);
#ifdef _WIN32
    // MSVC CRT 的 stdout 以文本模式写 tmpfile()，'\n' 会变成 "\r\n"。判据一律按
    // '\n' 数行，捕获面因此必须先归一——否则 logTail 之类按整串比对的用例
    // 会把每行末尾的 '\r' 当成内容差异（本机实测 4 条误报）。
    std::string norm;
    norm.reserve(out.size());
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] == '\r' && i + 1 < out.size() && out[i + 1] == '\n')
            continue;
        norm.push_back(out[i]);
    }
    return norm;
#else
    return out;
#endif
}

// ── 133 条测试的声明（定义按仪器族分散在 `selftest*.cpp` 多个 TU——TU 条数不抄进注释，
//    glob 到谁是真相源；调用顺序只写在 `cmdSelftest`）──
void testAttachmentStats(Checker& c);  // D 批：速度附件掩膜内中位/分位（selftest_velocity.cpp）
void testMaterialMask(Checker& c);     // `material-check`：材质/隐藏组掩膜 + G-buffer 通道读数（selftest_material_mask.cpp）
void testSrgb(Checker& c);
void testObjectId(Checker& c);
void testRegion(Checker& c);
void testAnyChannelDiff(Checker& c);
void testClusters(Checker& c);
void testAnalytic(Checker& c);
void testRegistry(Checker& c);
void testJudgmentFamilies(Checker& c);
void testAntiPatterns(Checker& c);
void testTemporalDiff(Checker& c);
void testAaCoverage(Checker& c);
void testAoMetrics(Checker& c);
void testTemporalResidual(Checker& c);
void testLumaGradBands(Checker& c);
void testRejectCrossTab(Checker& c);
void testBoostFidelity(Checker& c);
void testTemporalFlicker(Checker& c);
void testYawRemapAgainstTruth(Checker& c);
void testYawRemapAnchors(Checker& c);
void testSmearPhiChain(Checker& c);
void testKeyValidation(Checker& c);
void testShadowSoftnessArms(Checker& c);
void testShadowSoftnessIzbForm(Checker& c);
void testShadowSoftnessCommentTrap(Checker& c);
void testShadowLuaSpanLastScalar(Checker& c);
void testDeliveryEntitiesGate(Checker& c);  // 债-224 ②：entities 下沉进场景档后第 8 门仍装得上靶
void testShadowSoftnessMetrics(Checker& c);
void testShadowKernelScale(Checker& c);
void testShadowKernelScaleSampling(Checker& c);
void testShadowKernelScaleInstrument(Checker& c);
void testShadowGrain(Checker& c);
void testShadowCutout(Checker& c);
void testTransparentGi(Checker& c);
void testTransparentGiGuards(Checker& c);
// `readback`（同帧原始回读）纯判据层：投影算子闭式锚 + J2 伪 PNG 变异 / 容器契约与 J1
// width·名字·format 三变异 / J3 两侧 + 挂号。顺序 = 依赖序（先钉算子，再钉契约与阈值）。
void testReadbackProjection(Checker& c);
void testReadbackContainer(Checker& c);
void testReadbackAoAndRegistration(Checker& c);
// `rawdiff`（债-199：两臂各两次回读的 raw 附件逐位对拍）纯判据层的自检段：确定性阳性锚 /
// 1 ULP 最小复现 / 抖动地板两侧 / 同落帧·格式·尺寸·缺附件前置 / half 解码器闭式锚。
// 顺序 = 依赖序（先钉解码器与 compare，再钉 judge 与前置）；全部合成字节不启引擎。
void testRawdiffDeterministic(Checker& c);
void testRawdiffOneUlp(Checker& c);
void testRawdiffJitterFloor(Checker& c);
void testRawdiffFramePrecondition(Checker& c);
void testRawdiffMismatchAndMissing(Checker& c);
void testRawdiffCodec(Checker& c);
// 主 agent 复核补的洞：signMismatch / nonFiniteMismatch 必须真参与两个分支的判决，不能只计数。
// +0→−0 / 跨臂引入 NaN 两侧（旧实现会被格数地板放过）+ 同一位模式 NaN 不算 mismatch。
void testRawdiffSpecialBuckets(Checker& c);
// `ao-gt`（逐像素 SSAO AO vs GT 天空可见度）纯判据层：oct 闭式互逆 / 三线性权重 /
// 逐探针 AO 比值 / 分布统计 / 覆盖守卫 / J2 变异红线 + 挂号。顺序 = 依赖序。
void testAoGtOct(Checker& c);
void testAoGtTrilinear(Checker& c);
void testAoGtProbeAo(Checker& c);
void testAoGtStats(Checker& c);
void testAoGtMutationAndRegistration(Checker& c);
// `gi-gt`（逐像素辐照度域 L1：GI 网格 vs GT 总传输）纯判据层：共享三线性锚 / L1 闭式 /
// 阳性对照 / 覆盖守卫 / 单通道变异红线 + 挂号。顺序 = 依赖序。
void testGiGtGridSample(Checker& c);
void testGiGtClosedForm(Checker& c);
void testGiGtPositiveControl(Checker& c);
void testGiGtCoverageGuard(Checker& c);
void testGiGtMutationAndRegistration(Checker& c);
// `gi-gt` 直接辐照度 GT 臂（债-175 第 ① 步）：均匀天空闭式 / 全遮挡分源 / 球冠投影立体角 /
// 缝隙带不进点值 / 通道缩放变异 / SH9 截断阳性锚 / bistro 范围门。全部闭式不启引擎。
void testGiGtDirectUniformSky(Checker& c);
void testGiGtDirectOcclusion(Checker& c);
void testGiGtDirectCap(Checker& c);
void testGiGtDirectGap(Checker& c);
void testGiGtDirectMutationAndAnchor(Checker& c);
void testGiGtDirectRangeGate(Checker& c);
// `gi-gt` bistro 段（GPU 逐像素直接 GT）：落盘文件头解析（正确头 / 坏 magic / 截断 payload /
// pixelCount 不符 / 负值）/ 三路统计闭式（pair 累加器的分母 = B，故 1/11 与 10% 两个方向都钉）/
// 冻结配置语义（缺门位/网格 → 抛；proc 与 bistro 都通过）+ 挂号。
// 🔴 名字是 `check...` 不是 `test...`：它们挂在既有 `testGiGtDirectRangeGate` 体内跑（同
// `checkPairStats` / `checkRtgiL1Normals` 的先例），不占 `cmdSelftest` 的路由位——否则
// `cmdSelftest` 会越过 120 代码行护栏。全部闭式不启引擎。
void checkGiGtBistroDirectFile(Checker& c);
void checkGiGtBistroTriple(Checker& c);
void checkGiGtBistroConfigSemantics(Checker& c);
void checkGiGtBistroRegistration(Checker& c);
// `gi-gt` bistro **同探针臂**（2a：bistro 的纯 SH9 截断）：文件头（正确/坏 magic/截断/
// normalCount 与共享法向集不符/floatsPerPair 不符/payloadBytes 不符 → 抛；负值/NaN → false）/
// 两路统计闭式（1/11 与 10% 两个方向 + 同位置 ≈ 0）/ 常数天空 E≈πL 绝对钉 / 半球阶跃天空
// 截断非零（阳性锚）/ J1 反例抛 / J2 反例 / 挂号。名字同样是 `check...`（挂在
// `testGiGtDirectRangeGate` 体内，不占路由位）。
void checkGiGtProbeFile(Checker& c);
void checkGiGtProbeArmStats(Checker& c);
// **表面探针臂**（阶段 3：表面位置上的纯 SH9 截断，`gi_gt_probe_direct.cpp` 表面档）：
// 表面 cells 头（KDXSPC1）/ probes 头（KDXSPV1）读入守卫各配正反用例 / 闭式两方向（1/11 与
// 10%）/ **同一把尺子**锚（同数据喂体探针臂与表面臂，total 全部读数逐位相等）/ 三方 count
// 互推反例 / J2 塌地板反例 / 挂号。名字同样是 `check...`（挂在同一测试体内，不占路由位）。
void checkGiGtSurfaceProbeFiles(Checker& c);
void checkGiGtSurfaceProbeArm(Checker& c);
// **2AFC 盲选仪**（债-175 的下一步：数值口径 → 感知口径）的纯算子层自检：随机化可复现 /
// 计分闭式（Wilson 两条独立路径 + 精确分数）/ 作答解析两侧 / 交付物（差异·并排·答案键往返）/
// 机位表两套编码互对账 / 冻结配置语义（含读盘变异四例）/ 挂号。全部闭式或读盘，**不启引擎**。
// 名字同样是 `check...`，挂在 `testGiGtDirectRangeGate` 体内（`cmdSelftest` 已正好 120 代码行，
// 再加一条 `testXxx(c);` 就出界；理由全文 → `selftest_gi_ab.cpp` 头注）。
void checkGiAbAll(Checker& c);
/// 2AFC 自检里**要碰文件系统**的那两半（交付物写读往返 + 把冻结配置复制到临时目录改坏）。
/// 缝 = 「算错数」vs「读错盘/拼错图/变异没生效」，两半的排查路径不重叠；由 `checkGiAbAll`
/// 调用（拆两个 TU 的触发点 = 加完 82 条断言后 526 代码行撞工具侧 500 上限）。
void checkGiAbDiskAll(Checker& c);
void testShadowSeam(Checker& c);
void testShadowSeamGuards(Checker& c);
void testShadowSeamSignalGates(Checker& c);
void testShadowCasterSurvival(Checker& c);
void testShadowCasterSurvivalGuards(Checker& c);
void testShadowEdgeRuler(Checker& c);
void testShadowEdgeRulerGuards(Checker& c);
void testDiffStructMetric(Checker& c);
void testDiffStructDomainGuard(Checker& c);
void testDiffBlockAnchors(Checker& c);
void testDiffBlockThinShapes(Checker& c);
void testDiffBlockRadiusSemantics(Checker& c);
void testDiffBlockErodeEquivalence(Checker& c);
void testDiffBlockErodeLaw(Checker& c);
void testDiffBlockReportSurface(Checker& c);

// `ssim` 段（2026-11-17「门关逐位锚 → 相似度」那一批）：口径层 `ssim_metric.cpp` 的四条锚点组
// （恒等**逐位** 1.0 / 模糊与加噪单调降 + 灵敏度 + 一条自曝短板 / 前提守卫与剔除 / 最近邻对齐），
// 全部喂合成 cv::Mat，不读盘不启引擎。定义住 `selftest_ssim.cpp`；缝按被测仪器切，同 diffblock 段。
void testSsimWindowAndIdentity(Checker& c);
void testSsimMonotonicAnchors(Checker& c);
void testSsimMaskAndGuards(Checker& c);
void testSsimAlignSurface(Checker& c);

// luma-stats 口径层（P1-F1）：最近秩分位与逐像素亮度统计（不读图、不启引擎）。
void testLumaStats(Checker& c);

// `seq-metrics`（阶段 1C 动态配对序列指标，dev-only report-only）：纯度量层的正反锚
// （identity=0 / 模糊·位移·亮度偏移必检出 / 冻结历史 vs 错帧 ghosting 可区分 / ULP 同格式才给）
// + depth 天空覆盖率与点名阈值 + 仪器层缺帧/错尺寸/非有限/预测缺失 fail-fast。定义住
// `selftest_seq.cpp`；缝按被测仪器切（同 luma/selftest 段）。
void testSeqMetrics(Checker& c);

// `sensitivity-report`（数学视图阶段 2 第 1 步 dev-only 报告）口径层自检：四种浮点格式闭式
// 统计 / 非有限不计入范数但计数 / 未知格式跳过 / 合成 manifest+state 端到端 JSON 与反锚
// declaredZeroButNonzero（rc=1）+ 缺输入抛。名字是 `check...` 不是 `test...`：挂在
// `testSeqMetrics` 体内跑（同 `checkGiAbAll` 先例，`cmdSelftest` 的 120 代码行上限）。
void checkSensitivityAll(Checker& c);

// 火点指标口径层：G-buffer 材质分格 + 局部孤立对比（不读图、不启引擎）。
void testFireflyMetric(Checker& c);

// 动态噪点口径层：同相位回访摆幅 × G-buffer 材质分格（纯函数、合成数据）。
void testMotionNoiseMetric(Checker& c);
void testCliRegistryShape(Checker& c);
void testCliArgsBehavior(Checker& c);
void testEngineLogTail(Checker& c);
void testBurstAnchor(Checker& c);
void testAoNoiseMetric(Checker& c);
void testSwimLagTableSurface(Checker& c);
void testLuaEditBlockBoundary(Checker& c);
void testGlbChunkValidation(Checker& c);
void testPercentile100(Checker& c);
void testCallLedger(Checker& c);
void testBlendSort(Checker& c);
void testBlendLit(Checker& c);
void testBlendLitBuckets(Checker& c);
void testGroundFieldReprojection(Checker& c);
void testGroundFieldUnmeasurable(Checker& c);
void testGroundFieldPairing(Checker& c);
void testGroundFieldSearchGuards(Checker& c);
void testGroundFieldCellGrid(Checker& c);

// —— `field_diff_metric.*`（连续量差的 mean/p99 口径层，债-154）——
// 影场与材质场**共用**的那一份统计口径 ⟹ 它红两台仪器的同名统计量一起不可比，而没有任何一条
// 判据会红（判据比的是各自的界）。四个测试的缝 = 问的东西（mean 口径 / p99 下标口径 /
// p99 不是 max 也不是 median 的反向 / 挂号），逐条说明见 `selftest_field_diff.cpp` 头注。
void testFieldDiffMean(Checker& c);
void testFieldDiffP99Index(Checker& c);
void testFieldDiffP99NotMaxNorMedian(Checker& c);
void testFieldDiffRegistration(Checker& c);

// —— `shadow_transport_metric.*`（shadow-swim-flat 的像素域搬运口径层，债-139 结案批）——
// 六个测试的缝 = **问的东西**（往返 / 横移 / 恒等与反向 / 侵蚀带 / 搜索 / 守卫与挂号），
// 逐条说明见 `selftest_swim_flat.cpp` 头注。
void testShadowTransportRoundTrip(Checker& c);
void testShadowTransportTranslation(Checker& c);
void testShadowTransportIdentity(Checker& c);
void testShadowTransportErosion(Checker& c);
void testShadowTransportSearch(Checker& c);
void testShadowTransportGuards(Checker& c);

// —— `shadow_wall_metric.*`（shadow-swim-wall 的级联索引逐位读出口径层，债-139 竖直面对照批）——
// 五个测试的缝 = 问的东西（投票四态 / 接缝方向与单调 / 守卫 / 水平面反证 / 挂号），
// 逐条说明见 `selftest_swim_wall.cpp` 头注。
void testWallVotes(Checker& c);
void testWallSeamDepth(Checker& c);
void testWallSeamGuards(Checker& c);
void testWallPlaneGeneric(Checker& c);
void testWallRegistration(Checker& c);

// —— `rtgi_*`（`rtgi-hits` 逐像素闭式对拍，RTGI 批 2 刀 4b-1）——
// 四个测试的缝 = 被测层（数据消费 / 闭式追交 / 决定 C 的推导本体 / 反半端到端），
// 逐条说明见 `selftest_rtgi.cpp` 头注。全部闭式不启引擎。
void testRtgiSceneFacts(Checker& c);
void testRtgiClosedForm(Checker& c);
void testRtgiSagitta(Checker& c);
void testRtgiInject(Checker& c);

// —— `rtgi_grid_*`（`rtgi-grid` SH9 探针网格闭式对拍，RTGI 批 2 刀 5）——
// 五个测试的缝 = 被测层（SH 基 / 球面多边形矩 / 精确闭式 / 重放与逐格判定 / 反半注入器），
// 逐条说明见 `selftest_rtgi_grid.cpp` 头注。全部闭式不启引擎。
void testRtgiGridBasis(Checker& c);
void testRtgiGridMoments(Checker& c);
void testRtgiGridExact(Checker& c);
void testRtgiGridReplay(Checker& c);
void testRtgiGridSigma(Checker& c);
void testRtgiGridRayClass(Checker& c);
void testRtgiGridMonoLine(Checker& c);
void testRtgiGridOperatorTeeth(Checker& c);
void testRtgiGridTolerance(Checker& c);
void testRtgiGridInject(Checker& c);
void testRtgiGridWeak(Checker& c);

// —— `rtgi_motion_metric.*`（`rtgi-motion` 运动态 RTGI 量具的纯度量层）——
// 名字是 `check...` 不是 `test...`：挂在 `testRtgiGridWeak` 体内跑（`cmdSelftest` 已正好 120
// 代码行，再加一条 `testXxx(c);` 就出界；先例 = `checkGiAbAll`）。缝 = 被测层（字节域 luma /
// 帧序列统计 / 边缘带 / A-B 对比 / 第 11/12 枚配置门 / 挂号），全部闭式不启引擎，
// 逐条说明见 `selftest_rtgi_motion.cpp` 头注。
void checkRtgiMotionAll(Checker& c);

// —— `rtgi_dolly_metric.*`（`rtgi-dolly` RPC 推拉机位的运动态 RTGI 量具的纯度量层）——
// 名字同样是 `check...` 不是 `test...`：由 `checkRtgiMotionAll` 调用（同族仪器的断言相邻排着，
// 而两台的度量层共用 `rtgi_motion_metric` 那几个算子）。缝 = 被测层（常数图与空集纪律 / 单帧跳变与
// 描述统计口径 / 线性趋势与滞后比 / 位姿阶梯「只平移」与往返逐位相同 / 锚点时序表 / 像移换算 /
// 历史在场性三态 / 第 15 枚配置门 / 挂号），全部闭式不启引擎，逐条说明见其 TU 头注。
void checkRtgiDollyAll(Checker& c);

// —— `rtgi_gates.*` + `rtgi_motion_ladder.*`（两台 RTGI 仪器**共用**的那一层）——
// 由 `checkRtgiMotionAll` 调用（同上：`cmdSelftest` 的 120 代码行上限）。缝 = 被测层：
// G2 的判据原料（「这一跑该出现哪几行引擎日志」的清单）+ 采集面 → RPC 字段的映射 +
// `--ladder` 清单解析。全部闭式不启引擎，逐条说明与变异红线见其 TU 头注。
void checkRtgiGatesAll(Checker& c);

// —— `rtgi_motion_metric.cpp` 本轮新增的两个**读数算子**（亮度分布 / 尖峰突出度）——
// 与 `checkRtgiMotionAll` 分文件的原因不是行数偏好：`selftest_rtgi_motion.cpp` 已 413 代码行，
// 再塞 60+ 条就贴 500 红线，而两段的被测算子与变异红线不同轴（那一段钉字节域统计与配置门，
// 这一段钉分位下标口径与「分母为 0 不许编比值」）。同样由 `checkRtgiMotionAll` 调用。
void checkRtgiMotionLevelsAll(Checker& c);

// —— `edge_profile_metric.*`（剖面上升沿的**共用**数值层）+ `rtgi_motion_sharpness.*`（边宽列）——
// 名字同样是 `check...`，挂在 `checkRtgiMotionAll` 体内（`cmdSelftest` 已正好 120 代码行上限）。
// 缝 = 被测层：那四件基元被 `shadow-edge-ruler`（过渡**位置**）与边宽列（过渡**宽度**）两台仪器
// 共用 ⟹ 它红两台一起不可比，而没有任何一条既有判据会红；所以这一段的断言全部**与仪器无关**
// （闭式斜坡 0.8·W、高斯 2.5631σ、五类失败两两不同文案、配对 Δ 恰 0 的阳性锚）。逐条与被测函数
// 一一对应，变异红线见该 TU 头注。全部闭式不启引擎。
void checkEdgeProfileAll(Checker& c);

// —— `rtgi_motion_sharpness.*`（`rtgi-motion` 边宽列的**消费侧**：采样窗口 / 统计 / 配对 / 出表）——
// 同样挂 `checkRtgiMotionAll` 体内。与上一段分文件的判据 = 被测层（数值层坏了两台仪器一起不可比，
// 这一层坏了只脏一台，且第一嫌疑是「窗口/采集」而不是「算子」）。阳性锚 = 同一份采集自比 ⟹ 配对
// Δ **逐位恰 0**；阴性锚 = 已知核再糊一刀 ⟹ 宽度单调变大；再加四格守卫的抛、不可测留 NaN 不补 0、
// 逐帧再平均不是池化、`-h` 文本与窗口常量逐枚对账。全部闭式不启引擎。
void checkEdgeSharpnessAll(Checker& c);

// —— `region_metric.*`（**按区域**算面内细节 DCR / 低频噪声 blockStd / 火点的纯度量层）——
// 名字同样是 `check...`：挂在 `testSmearPhiChain` 体内（`temporal-tail` 那一族的断言排在该族尾部；
// `cmdSelftest` 已正好 120 代码行上限，先例 = `checkRtgiMotionAll` / `checkGiAbAll`）。
// 缝 = 被测层：这一层的坏了会影响**所有**按区域量细节的读数（下一轮要加的 `regions` 子命令与将来的
// 尾族表），而它与任何一台仪器的采集时序无关。五条自证（阳性锚点 / 不量噪声 / 恒等 / 不可判 /
// 跨网格）+ 五条前提守卫，全部闭式不启引擎，逐条与变异红线见其 TU 头注。
void checkRegionsAll(Checker& c);

// —— `regions` 出表链的**量尺层**自检：`raw_view.*`（IEEE half 解码闭式锚 + 与 OpenCV 的
// 全 65536 个位模式逐位对拍 / Rec.709 权重 / 相机欧氏距离先加 renderOrigin）与 `region_bands.*`
// （三分位切点与压线归更远档 / 64×64 连续场三档像素数 / 2×2 降采样「≥50%」与末圈截断面积）。
// 由 `checkRegionsAll` 调用、排在 `checkRegionTableAll` 之前（先钉尺子再钉表）。
void checkRegionGeomAll(Checker& c);

// —— `regions --capture` / `--labels` 新增的三层：`raw_view.*`（字节→数值：IEEE half 解码 /
// 线性域 Rec.709 luma / 逐像素相机欧氏距离）、`region_bands.*`（距离带三分位 / 边界归属 / 2×2
// 掩膜降采样的「≥50%」）、`region_table.*`（材质类 × 距离带 × 三级阶梯的行装配与 JSON 形状）
// —— 由 `checkRegionsAll` 调用（同族仪器的断言相邻排着；`cmdSelftest` 的 120 代码行上限）。
// 缝 = 被测层：这三层坏了只脏 `regions` 这条出表链，而都与引擎采集时序无关 ⟹ 全部闭式可测。
// 十条变异红线与被钉住的口径逐条见其 TU 头注。
void checkRegionTableAll(Checker& c);

// —— `regions --motion dolly`（往返推拉 × 区域）那条动态腿：阶梯配对、三列算到区域掩膜上、
// 逐行聚合与 JSON 形状（`region_motion.*`）。由 `checkRegionsAll` 调用、紧跟上一条。
// 缝 = 口径而非文件位置：静态表的判据长在「档位归属与网格」上，动态表的判据长在「同一档位
// 出现两次」上，两族断言混在一枚 TU 里时改一条腿要翻另一条腿的 fixture。
void checkRegionMotionAll(Checker& c);

// —— 上面那台仪器的**画法本体**（`region_crops.{h,cpp}`）：窗口 / 压暗 / 放大 / 差分与量程 /
// 色带与色标 / 三联拼图 / 图名 / `--crop-rows` 解析。由 `checkRegionsAll` 调用、紧跟上一条。
// 缝 = 被测对象：读数改了只有 `selftest_region_motion.cpp` 该红，换一档量程或换一条色带只有本
// TU 该红（两族挤在一枚 TU 时实测 589 代码行 > 500，改一条腿要翻另一条腿的 fixture）。
void checkRegionCropsAll(Checker& c);

// —— `regions` 两条腿**共用的采集名单装配**（`regions_instrument.cpp`：`/state` 的 capabilities
// 解析 + 「我要的档 ∩ 图里实际有的」+ 缺档该跳/该抛 + `--motion` 词汇表）。由 `checkRegionsAll`
// 调用。缝 = 被测层：这一层坏了不做任何算术，只决定「产物里到底有没有那样东西」——
// 那两个洞（motion 只落交付面 / 外部臂静态采集 404）都住在这里，只能在这里钉住。
void checkCaptureAttachmentsAll(Checker& c);

/// `fsr-oracle` 纯判据层（阶段 2 逐 pass oracle 按档对拍）自检段：A0/A1 逐位 +
/// nonBitExact 放行 / B 档缺预算 FAIL 与预算覆盖 / 显式 A1→B 降档理由 / A0 结构面逐节 + 设备前置。
/// 由 `runSurfaceChecks` 直接调用（不走 testXxx 声明计数，入口住 `selftest_oracle.cpp`）。
void checkOracleAll(Checker& c);

}  // namespace Knodax::imgqa
