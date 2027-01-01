// imgqa CLI。子命令：selftest / check / wiring / refuse / args / attribution / faces / switch / izb /
// swim / probe / temporal / temporal-residual / temporal-motion / temporal-feedback /
// temporal-flicker / temporal-homography / aa-coverage / taa-swim / shadow-softness /
// shadow-kernel-scale / shadow-grain / shadow-cascade-seam / shadow-caster-survival /
// shadow-cutout / blend-sort / diffstruct / diffblock / note / readback / rawdiff / ao-gt。
// （权威清单 = `cli_table.cpp` 的注册表，本行只是路标。）
//
// ## 本文件 = **路由**，不是仪器
//
// 这里只有：`main`（解析 → 校验 → 分发）与三条分派链（dispatch / dispatchRig / dispatchTemporal，
// 路由表顺序与 notWired 语义 = 契约，`imgqa -h` 与 `imgqa args` 逐字节对账打在它上面）。
// **判据命令一律住在自己的 TU**（一个仪器一个 TU 的既有先例：
// aa_coverage.cpp / shadow_softness.cpp）：
//
//   · rig_attribution.cpp  attribution / faces / switch —— 吃 manifest 区域归因的三条判据
//   · rig_shadow_field.cpp izb / swim —— izb_rig 影场仪器族（同一套 deferred+shadowPass 采集）
//   · probe.cpp            probe —— 闭式解探针（消费冻结配置目录，不吃 --glb）
//   · blend_sort.cpp       blend-sort —— 透明合成次序（同样消费冻结配置目录 + manifest 的
//                          closedForm 块；口径在 blend_sort_metric.cpp，selftest 直接打）
//   · registry_read.cpp    check / refuse —— 只读注册表的命令
//
// 缝按**仪器**切，不按行数切（护栏：单文件 < 500 代码行）。命令函数的**声明集中在 imgqa.h**
// （本仓惯例：实现分散、声明集中，不另设跨 TU 声明头）。加一条判据命令 = 新 TU + cli_table.cpp
// 的注册表 + 本文件分派链里的一行 + imgqa.h 一句声明，四处一起改（漏第三处 = notWired 那条红）。
#include "imgqa.h"
#include "cli.h"
#include "temporal_flicker.h"
#include "temporal_homography.h"

#include <array>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace Knodax::imgqa {

namespace {

/// `--config` 的展开口径 = `pathUnderProjectRoot`（唯一实现住 `engine.cpp`，契约四条见
/// `imgqa.h`）。这里只留一个**调用点名字**，不再自己判绝对性：原先本函数与
/// `regionPathUnderRoot`、`rtgi_grid_engine` / `rtgi_hits` 的 `src` 是四套不一致的判据，而
/// 「绝对目录被拼成 `/home/…/Knodax//tmp/…/scene.lua`、报出来却像配置读不到」那条实测踩过的坑
/// （`imgqa rtgi-grid` rc=3 停在读盘）正是"四份里有一份不对"能长出来的形态。
std::string configDirOrRoot(const std::string& configDir)
{
    return pathUnderProjectRoot(configDir);
}

/// 注册表里有这条命令、三条分派链却都没接 = 表与 dispatch 分家（两处必须一起改）。
/// 正常走不到：main 先查过 findSubcommand。
int notWired(const std::string& cmd)
{
    std::printf("子命令 %s 在注册表里但没接线\n", cmd.c_str());
    return 2;
}

/// 机位几何类的名字表（dispatch 靠它选链，与 dispatchRig 一一对应）。
bool isRigCommand(const std::string& cmd)
{
    static const std::set<std::string> kRig{"attribution", "faces", "switch", "izb", "swim",
        "probe", "ao-noise"};
    return kRig.contains(cmd);
}

/**
 * `temporal-tail` 的 spin / camera / step 分派（批 13.14a / 批 13.15）。
 *
 * 抽成独立函数的理由有二：① `dispatchTemporal` 的认知复杂度已到上限；② 更要紧的是
 * **拼错 `--motion` 必须报错**，不能静默回落 spin——否则「以为跑了机位运动、实际拿到
 * 静止机位的数」这种错误完全没有暴露途径（两个模式的读数都长得很像）。
 */
int dispatchTemporalTail(const Args& P)
{
    const std::string motion = P.get("--motion");
    if (motion != "camera" && motion != "spin" && motion != "step") {
        std::fprintf(stderr, "--motion 只认 camera / spin / step（收到 %s）\n", motion.c_str());
        return 2;
    }
    if (motion == "step")
        return cmdTemporalTailStep(P.get("--camera"), P.number("--step"), P.integer("--burst"),
            P.integer("--warm"), P.number("--tau"), P.integer("--margin"), P.has("--fsr"),
            P.has("--denoise"));
    if (motion == "camera")
        return cmdTemporalTailCamera(P.get("--camera"), P.number("--angle"),
            P.number("--gate-angle"), P.integer("--burst"), P.integer("--warm"),
            P.number("--tau"), P.integer("--margin"));
    return cmdTemporalTail(P.get("--camera"), P.number("--angle"), P.integer("--burst"),
        P.integer("--warm"), P.integer("--max-lag"), P.number("--tau"), P.integer("--margin"));
}

/// temporal-* 家族（7 条）——按前缀转出去，见 dispatch。
int dispatchTemporal(const std::string& cmd, const Args& P)
{
    if (cmd == "temporal")
        return cmdTemporal(P.integer("--pairs"), P.integer("--warm"), P.has("--base-space"));
    if (cmd == "temporal-residual")
        return cmdTemporalResidual(P.integer("--periods"), P.number("--warm-multiplier"),
            P.number("--slow-feedback"), P.has("--skip-slow"),
            P.has("--base-space"), P.has("--long-feedback"), P.has("--bistro"), P.get("--camera"),
            P.number("--long-feedback"), P.has("--diag-bs-off"), P.has("--reject"),
            P.has("--clip-abl"), P.number("--clip"), P.number("--clip-soft"));
    if (cmd == "temporal-motion")
        return cmdTemporalMotion(P.get("--camera"), P.get("--motion"), P.number("--angle"),
            P.integer("--burst"), P.integer("--warm"), P.integer("--warm-still"),
            P.number("--edge-pct"), P.number("--long-feedback"), P.number("--clip"),
            P.number("--clip-soft"));
    if (cmd == "temporal-tail")
        return dispatchTemporalTail(P);
    if (cmd == "temporal-feedback") {
        std::vector<double> fbs;
        std::stringstream fs(P.get("--fb"));
        for (std::string t; std::getline(fs, t, ',');)
            if (!t.empty())
                fbs.push_back(std::stod(t));
        return cmdTemporalFeedback(P.get("--camera"), P.number("--angle"),
            P.integer("--burst"), P.number("--edge-pct"), fbs, P.number("--kernel"));
    }
    if (cmd == "temporal-flicker")
        return cmdTemporalFlicker(P.get("--target"), P.number("--sweep"),
            P.integer("--frames"), P.integer("--halfwidth"), P.number("--rowfrac"),
            P.has("--verbose"), P.number("--kernel"), P.has("--fsr"));
    // A/B 侧：负数 = 不覆写 = 交付配置原样（默认）。三个口径对拍才能把「移动闪烁是
    // IBL 反射 / AO / 几何边 哪个驱动的」这个问题拆开。
    if (cmd == "temporal-homography")
        return cmdTemporalHomography(P.get("--target"), P.number("--sweep"),
            P.integer("--frames"), P.get("--out"), P.has("--bands"), P.number("--env"),
            P.number("--ao"));
    return notWired(cmd);
}

/// 吃 --glb/--camera 的机位几何类（7 条）——参数最长、改判据时最常动。
int dispatchRig(const std::string& cmd, const Args& P)
{
    if (cmd == "attribution")
        return cmdAttribution(P.get("--glb"), P.get("--camera"));
    if (cmd == "faces")
        return cmdFaces(P.get("--glb"), P.get("--piece"), P.has("--shadow"), P.has("--env"));
    if (cmd == "switch")
        return cmdSwitch(P.get("--glb"), P.get("--camera"), P.get("--allow-piece"),
            P.has("--env"));
    if (cmd == "izb")
        return cmdIzb(P.get("--glb"), P.get("--camera"));
    if (cmd == "swim")
        return cmdSwim(P.get("--glb"), P.get("--camera"), P.number("--dx"), P.has("--izb"),
            P.has("--evssm"));
    if (cmd == "probe") {
        const auto parse3 = [](const std::string& s) {
            std::array<double, 3> v{0, 0, 0};
            std::stringstream ss(s);
            std::string tok;
            for (size_t i = 0; i < 3 && std::getline(ss, tok, ','); ++i)
                v[i] = std::stod(tok);
            return v;
        };
        // --light = **指向光源**的方向 L（不是 scene.lua 的 direction）。默认值
        // 与 qa/configs/analytic 的 direction = (0.642788,0,-0.766044) 配对。
        const auto a = parse3(P.get("--albedo"));
        const auto lv = parse3(P.get("--light"));
        return cmdProbe(configDirOrRoot(P.get("--config")), P.integer("--x"),
            P.integer("--y"), {a[0], a[1], a[2]}, P.number("--rough"), P.number("--metal"),
            {lv[0], lv[1], lv[2]}, P.number("--intensity"), P.integer("--tol"),
            P.has("--light") || P.has("--intensity"));
    }
    if (cmd == "ao-noise")
        return cmdAoNoise(P.get("--glb"), P.get("--camera"),
            P.number("--strength"), P.integer("--radius"), P.integer("--pairs"),
            !P.has("--no-temporal"), P.has("--bistro"));
    return notWired(cmd);
}

int cmdMotionNoiseFromArgs(const Args& a)
{
    return cmdMotionNoise(a.get("--config"), a.number("--amplitude"), a.integer("--period"),
        a.integer("--cycles"), a.get("--focus-box"), a.get("--json"));
}

/// 「读参数 → 一句转发」的 flag 命令查表（与 dispatch 拆分：dispatch 加 fsr-oracle 后 121 行
/// 顶到工具侧 120 行上限；缝 = 元命令/位置参数 vs 一句转发的查表，同 kMeta 那条拆法）。
/// ⚠ 进这张表的前提 = 函数体**只有一句转发**；要判分支的（refuse / note 收位置参数）留在 dispatch。
int dispatchFlagCmd(const std::string& cmd, const Args& P)
{
    // 「读参数 → 一句转发」的算子同形 ⟹ 合成查表，理由与上面 kMeta 同一条：本函数的认知复杂度
    // 已到护栏上限（15），逐条加 if 会出界（第 8 条子命令就付过一次账）。
    // ⚠ 进这张表的前提 = 函数体**只有一句转发**；要判分支的（refuse / note 收位置参数）留在 if 里。
    // lambda 无捕获 ⟹ 转函数指针，与 kMeta 同型；`Args` 的取值接口全是 const，故按 const& 传。
    static const std::map<std::string, int (*)(const Args&)> kFlagCmd = {
        // 唯一「一句转发」之外还要**整枚 Args** 的命令：它 10 枚 flag，逐枚转参数只会让这里
        // 变成第二份默认值现场（注册表才是默认值的唯一真相源）。实现 → `regions.cpp`。
        { "regions", cmdRegions },
        // 同上：`seq-metrics` 吃 7 枚 flag（阶段 1C 动态配对序列指标，dev-only report-only）。
        // 实现 → `seq_metrics_cmd.cpp`。
        { "seq-metrics", cmdSeqMetrics },
        // 同上：`sensitivity-report` 3 枚 flag（数学视图阶段 2 dev-only 敏感度/归因报告）。
        // 实现 → `sensitivity_report_cmd.cpp`。
        { "sensitivity-report", +[](const Args& a) {
             return cmdSensitivityReport(a.get("--readback"), a.get("--state"), a.get("--json"));
         } },
        { "aa-coverage", +[](const Args& a) {
             return cmdAaCoverage(a.integer("--warm"), a.number("--feedback"),
                 a.has("--base-space"), a.number("--kernel"));
         } },
        { "taa-swim", +[](const Args& a) {
             return cmdTaaSwim(a.integer("--pairs"), a.integer("--warm"));
         } },
        { "diffstruct", +[](const Args& a) {
             return cmdDiffStruct(a.get("--a"), a.get("--b"), a.get("--gbuf"), a.number("--gate"),
                 a.has("--expect-dark"), a.number("--min-delta"));
         } },
        { "meandiff", +[](const Args& a) {
             return cmdMeanDiff(a.get("--a"), a.get("--b"), a.number("--core"), a.number("--gain"),
                 a.get("--out"));
         } },
        // 单图亮度分布读数（P1-F1）：一个必填图 + 可选 JSON 落盘，只出数不判决。
        { "luma-stats", +[](const Args& a) {
             return cmdLumaStats(a.get("--a"), a.get("--json"));
         } },
        // 火点指标：G-buffer 材质启发式分格 + 局部孤立对比读数（report-only）。
        { "firefly", +[](const Args& a) {
             return cmdFirefly(a.get("--dir"), a.get("--image"), a.get("--json"));
         } },
        // 动态噪点：G-buffer 分格 × 同相位回访摆幅（report-only，自己驱动引擎）。
        { "motion-noise", cmdMotionNoiseFromArgs },
        { "attachment-stats", +[](const Args& a) {
             return cmdAttachmentStats(a.get("--vel"), a.get("--mask"), a.number("--threshold"),
                 a.integer("--mask-id"), a.get("--json"));
          } },
        { "material-check", +[](const Args& a) {
             return cmdMaterialCheck(a.get("--arm"), a.get("--glb"), a.get("--objectid"),
                 a.get("--baseline-arm"), a.get("--baseline-objectid"), a.get("--materials"),
                 a.get("--groups"), a.get("--image"), a.get("--baseline-image"),
                 a.get("--json"), a.get("--scene"), a.get("--models-dir"),
                 a.get("--objectid-transparent"));
          } },
        { "diffblock", +[](const Args& a) {
             return cmdDiffBlock(a.get("--a"), a.get("--b"), a.integer("--r"), a.number("--tau"),
                 a.integer("--top"), a.get("--json"));
         } },
        // 同上：一个 flag（--config = 冻结配置目录，相对路径按工程根展开，同 `probe` 的
        // `--config` 惯例）。容差/界全部是推导量，**刻意不做成 flag**（可调 = 可被调绿）。
        // 场景无关的两图判据（同 diffblock 一族：不启引擎、PASS=0/FAIL=1）。阈值默认 1.0，
        // 放宽必须显式给 --min，依据只有 judgments.lua 里那两个实测锚（地板 + 灵敏度）。
        { "ssim", +[](const Args& a) {
             return cmdSsim(a.get("--a"), a.get("--b"), a.number("--min"), a.get("--align"),
                 a.get("--range"), a.get("--json"), a.has("--allow-domain-mismatch"));
         } },
        // 债-199：不启引擎的四目录 raw 对拍。四个目录名就是语义（两臂 × 每臂两跑），六枚
        // flag 逐枚转发；默认值（全空串）只在 cli_table_rawdiff.cpp 里写。
        { "rawdiff", +[](const Args& a) {
             return cmdRawdiff(a.get("--a1"), a.get("--a2"), a.get("--b1"), a.get("--b2"),
                 a.get("--attachments"), a.get("--json"));
         } },
        // 阶段 2 逐 pass oracle 按档对拍：不启引擎，吃两份 dump 目录（manifest + raw 容器）。
        { "fsr-oracle", +[](const Args& a) {
             return cmdFsrOracle(a.get("--ref"), a.get("--cand"), a.get("--json"),
                 a.has("--structure-only"));
         } },
        { "rtgi-hits", +[](const Args& a) {
             return cmdRtgiHits(configDirOrRoot(a.get("--config")));
         } },
        // 同上：一个 flag（--config = 冻结配置目录，相对路径按工程根展开）。网格参数从该目录
        // runtime.lua 的 rtgi.grid 读，容差全部是推导量，**刻意不做成 flag**（可调 = 可被调绿）。
        // --weak（刀 5b，决定 G）= 浅臂：**显式开关**，不做自动降级（自动降级 = 配置一漂就从
        // 强判据静默变弱判据）。分流与判据 → rtgi_grid.cpp::runWeakArm。
        { "rtgi-grid", +[](const Args& a) {
             return cmdRtgiGrid(configDirOrRoot(a.get("--config")), a.has("--weak"));
         } },
        // 同上：吃交付配置副本（`--config` 相对路径按工程根展开，同 `rtgi-hits`/`rtgi-grid` 惯例）。
        // `--config-b` 空串 = A/A 自检（cmdRtgiMotion 内判），非空才按工程根展开成第二臂基底。
        // 判据阈值（yaw/dolly/edge-pct/warm/burst）是量具的组成部分，但**本命令是运动态对比仪器**，
        // 与闭式对拍族「容差是推导量不做成 flag」不同：这里没有容差，只有激励与采集参数。
        // `--yaw` 要连「有没有显式给」一起吃（`has`）：两枚激励互斥，而只给 `--dolly` 时 `--yaw`
        // 仍是它的默认值（非零）——只看**值**就把这种命令误判成「两个激励都给了」，默认档会跑不了。
        { "rtgi-motion", +[](const Args& a) {
             const std::string b = a.get("--config-b");
             return cmdRtgiMotion(configDirOrRoot(a.get("--config")),
                 b.empty() ? std::string{} : configDirOrRoot(b), a.integer("--warm"),
                 a.integer("--burst"), a.number("--yaw"), a.number("--dolly"), a.has("--yaw"),
                 a.number("--edge-pct"), a.get("--attachment"), a.has("--attachment"),
                 a.get("--ladder"), a.get("--out"));
         } },
        // 同上：吃交付配置副本（`--config` 相对路径按工程根展开）。参数全是**激励与采集**量
        // （step / stride / dwell / frames / warm / ref-warm / probe / edge-pct），没有
        // 容差可调 ⟹ 本命令没有任何画质阈值，非零退出只可能来自七道仪器守卫。
        { "rtgi-dolly", +[](const Args& a) {
             const std::string b = a.get("--config-b");
             return cmdRtgiDolly(configDirOrRoot(a.get("--config")),
                 b.empty() ? std::string{} : configDirOrRoot(b), a.get("--camera"),
                 a.get("--camera-pose"),
                 a.number("--step"), a.integer("--stride"), a.integer("--frames"),
                 a.integer("--warm"), a.integer("--dwell"), a.integer("--ref-warm"),
                 a.number("--probe"), a.number("--edge-pct"), a.get("--attachment"),
                 a.has("--no-roundtrip"), a.get("--out"));
         } },
    };
    if (const auto fn = kFlagCmd.find(cmd); fn != kFlagCmd.end())
        return fn->second(P);
    return -1;  // 未命中：交回 dispatch 走 note / notWired（只打印一次未接线）
}

/// 子命令分发。**这里不许出现默认值字面量**——值一律来自注册表（cli_table.cpp），
/// 于是 -h 文本、`imgqa args` 回显与本函数不可能再各说各话。
///
/// 分派按家族拆链（temporal-* 走前缀、机位几何类走名字表、元命令走 kMeta 表、
/// 一句转发的 flag 命令走 dispatchFlagCmd 表）；本函数只留"要判分支"的 refuse/note。
int dispatch(const std::string& cmd, const Args& P)
{
    if (cmd.rfind("temporal", 0) == 0)
        return dispatchTemporal(cmd, P);
    if (isRigCommand(cmd))
        return dispatchRig(cmd, P);
    // 元命令 selftest / check / shadow-softness / shadow-kernel-scale 同形（零 flag、零
    // 参数）⟹ 合成一条查表。不是审美：本函数的认知复杂度已到护栏上限（15），加第 8 条子命令
    // （shadow-softness）就出界；查表把多条 if 收成一条，形态与上面「temporal 前缀」
    // 「isRigCommand 名字表」两条同构。
    // ⚠ 进这张表的前提 = **真的零 flag**。判据的阈值是量具的组成部分（写死在实现里的
    // constexpr），可调 flag 会让同一条判据在不同调用下给出不同的绿，那就不许走这张表。
    static const std::map<std::string, int (*)()> kMeta = {
        { "selftest", cmdSelftest },
        { "check", cmdCheck },
        { "wiring", cmdWiring },
        { "shadow-softness", cmdShadowSoftness },
        { "shadow-kernel-scale", cmdShadowKernelScale },
        { "shadow-grain", cmdShadowGrain },
        // 本命令**零 flag**（机位/尺寸/帧号/带子/阈值都是量具的组成部分，能调 = 能调绿）
        // ⟹ 进这张表的前提成立。阈值**刻意不做成 flag**：可调 = 可被调绿。
        { "shadow-cascade-seam", cmdShadowCascadeSeam },
        // 同上：零 flag；J1 阈值未定期只出 INFO（不进 rc），J2 是形状判据（无实测数字阈值）。
        { "shadow-caster-survival", cmdShadowCasterSurvival },
        // 同上：零 flag；J1/J2 界未定期只出 INFO（不进 rc），J3 是形状判据（容差从闭式推）。
        { "shadow-edge-ruler", cmdShadowEdgeRuler },
        // 同上：零 flag；三条判决线都有闭式可辩护的界（界 = 1 枚本级纹素 + 2 枚像素刻度），
        // 六道闸门 G1–G6 抛 = rc 3。相对坐标批 5 第 2 刀。
        { "shadow-edge-rebase", cmdShadowEdgeRebase },
        { "blend-sort", cmdBlendSort },
        // 同上：零 flag。债-152 的守卫——材质场（G-buffer roughness）世界不变性，六臂四判据，
        // J1/J4 修前红（量具先行：没有红读数的修复等于没修）。
        { "material-swim", cmdMaterialSwim },
        // 同上：零 flag。债-139 结案批——**零起伏平地**上影场的世界不变性（无地板残差 Q1 +
        // 四格时间稳定性 Q2 + 与 swim 的口径对照 Q3）。五条判决线 + 六道闸门（抛 rc=3）。
        { "shadow-swim-flat", cmdShadowSwimFlat },
        // 同上：零 flag。债-139 第二半——**垂直接收面**上影场的世界不变性 + 级联接缝的因果
        // 实验（四组对照给 S/T/C 比例；推拉相机翻分桶做干预，「拧它它就动」才算因果）。
        { "shadow-swim-wall", cmdShadowSwimWall },
        // 同上：零 flag。债-134 的先决——透明段 lit 变体的常驻像素贡献（双臂同源 + 引擎回显条数）。
        { "blend-lit", cmdBlendLit },
        // 同上：零 flag。commit 62bb181 的像素级判据——MASK 材质的阴影必须做 alpha 镂空。
        { "shadow-cutout", cmdShadowCutout },
        // 同上：零 flag。债-181——透明段消费 RTGI 探针网格的常驻颜色判据（红块 GI 弹射 +
        // BLEND/OPAQUE 同材质板 + ref/neutral 三条线）。
        { "transparent-gi", cmdTransparentGi },
        // 同上：零 flag。同帧原始回读的四条判据（容器契约 / 工具侧独立投影逐像素对拍 /
        // AO 阳性锚点 / 两次请求逐字节相同）——RPC 驱动，配置与阈值都是量具的组成部分。
        { "readback", cmdReadback },
        // 同上：零 flag，report-only。逐像素 SSAO AO vs GT 天空可见度（分布本身是交付，
        // 画质阈值刻意不存在；J2 只钉「仪器量到了东西」）。
        { "ao-gt", cmdAoGt },
        // 同上：零 flag，report-only。逐像素辐照度域 L1——GI 网格 vs GT 总传输。与 ao-gt 的
        // 分工：那条量 GI 关路径的 SSAO，这条量 GI 开时交付环境光的参考误差；J2 只钉
        // 「两边都量到了变化」，验收百分比仍待 owner 拍板。
        { "gi-gt", cmdGiGt },
        // 同上：零 flag。2AFC 盲选仪**出题端**（债-175 的验收步）：配置目录 / 机位表 / 种子 /
        // 缝宽 / 帧数 / 遍数全是量具的组成部分（可调 = 可被调绿）。画质阈值刻意不存在。
        { "gi-ab", cmdGiAb },
        // 同上：零 flag，且**不起引擎**（只吃 answers.txt + key.json）。报告口径 = 命中率 +
        // 95% CI，没有通过/不通过阈值；作答不合法一律 rc=3 并点名第几行第几对。
        { "gi-ab-score", cmdGiAbScore },
    };
    if (const auto meta = kMeta.find(cmd); meta != kMeta.end())
        return meta->second();
    if (cmd == "refuse") {
        const auto pos = P.positional();
        return cmdRefuse(pos.empty() ? "" : pos[0]);
    }
    if (cmd.rfind("note", 0) != 0) {
        const int rc = dispatchFlagCmd(cmd, P);
        if (rc != -1) return rc;
    }
    if (cmd == "note") {
        std::string text;
        for (const auto& p : P.positional())
            text += (text.empty() ? "" : " ") + p;
        return noteLastCall(text);
    }
    return notWired(cmd);
}
}  // namespace

}  // namespace Knodax::imgqa

int main(int argc, char** argv)
{
    using namespace Knodax::imgqa;
    const std::vector<std::string> args(argv + 1, argv + argc);
    if (args.empty() || args[0] == "-h" || args[0] == "--help" || args[0] == "help") {
        // 带子命令名 = 只看那一条（含每个 flag 的一行说明）；不带 = 全表。
        const SubcommandSpec* one = args.size() > 1 ? findSubcommand(args[1]) : nullptr;
        std::fputs(one != nullptr ? detailFor(*one).c_str() : usageText().c_str(), stdout);
        return 0;
    }
    const std::string cmd = args[0];
    const std::vector<std::string> rest(args.begin() + 1, args.end());
    try {
        // args 子命令按**目标子命令**的 spec 解析，必须先于外层 Args 分发——否则拿 args
        // 自己的 spec 去校验目标命令的 flag，必然报未知参数。
        if (cmd == "args")
            return cmdArgs(rest);
        const SubcommandSpec* spec = findSubcommand(cmd);
        if (spec == nullptr) {
            std::printf("未知子命令 %s（-h 看用法）\n", cmd.c_str());
            return 2;
        }
        const Args P(rest, *spec);
        P.rejectUnknown();  // 拼错的 flag 不许被静默忽略（那等于在默认值上跑判据）
        // 债-101①：耗时起点 = 进 dispatch 前（解析已结束，命令从这里起才**真正干活**）。
        // UsageError 只可能由解析层抛出（cli.cpp）⟹ 走到 catch(std::exception) 的必然是
        // 「已经干过活」的命令，崩溃记录天然有 secs 可写。
        markCallStart();
        const int rc = dispatch(cmd, P);
        // 未自记命令的兜底信封（logCallEnvelope 内部认 logCall 写过的富记录，不重复落笔）。
        // `note` 排除：它**回填最后一行**，信封再追一行会把下一次 note 的目标偷走。
        if (cmd != "note")
            logCallEnvelope(cmd, rest, rc);
        return rc;
    } catch (const UsageError& e) {
        std::fprintf(stderr, "错误: %s\n", e.what());
        return 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "错误: %s\n", e.what());
        // 崩溃也进台账（债-101①：崩掉的那次最想知道多久；已写过富记录则不动作）。
        logCallEnvelope(cmd, rest, 3, e.what());
        return 3;
    }
}
