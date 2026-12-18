#ifndef RGL_IMGQA_RTGI_GRID_H
#define RGL_IMGQA_RTGI_GRID_H
// rtgi_grid.h —— `imgqa rtgi-grid`（RTGI 批 2 刀 5：世界空间 SH9 探针网格的闭式对拍）的跨 TU 面。
//
// ## 这台仪器判什么（brief = git:docs/rtgi批2_场景TLAS.md §1.11）
//
// 引擎开着 rtgi 起跑 → 读烘焙落盘的 `rtgi_grid_probes.bin` + `rtgi_grid_rays.bin` +
// `rtgi_grid_cells_r{R}.bin` / `rtgi_grid_cells_r{4R}.bin` → **独立第二实现**算出每个探针每个
// 系数该是多少并对拍。判的是「追交 + 加权 + 归约 + 存储」这套机器，**不是**「物理对不对」
// （决定 C 的契约原文——把这句读丢，"闭式对拍过了"就会被读成"GI 物理对了"）。
//
// ## 判据分层（决定 D 的精度分层，不许含糊成"都是解析解"）
//
//   · **重放（紧）**：逐条 dump 射线用 `rtgi_closed_form.cpp` 的解析求交（刀 4b-1 的既有件，
//     复用不重写）重放 → 同一 MC 估计量的独立实现 → 与 GPU cell 逐系数对拍。容差 = 不假设相消
//     的最坏情形 float32 累加界 `4π·u₃₂·maxL·maxY·R×4`（唯一出处 = 下面的 `rtgiGridTightTol`）。
//     它抓"加权/归约/归一化/存储"错（变异 ①②③ 的第一现场），**逐格**判。
//   · **精确闭式（l=0/l=1）**：`∫dω`（立体角）与 `∫ω dω`（矢量一阶矩）**只依赖区域边界** ⟹
//     球面多边形有闭式（公式推导在 rtgi_grid_sh.cpp 头注释）；物体间遮挡用"球面凸多边形裁剪 +
//     容斥"处理。🔴 深度序判不出序的那块**不整格跳过**，而是换成一个可推导的**有界区间**
//     （`RtgiExactProbe::ambBound`，理由与做法见下面该结构体的注释）。采样误差项按**同一 golden
//     序列两层嵌套估计之差** `3·|S_4R − S_R|` 计，**不是** 独立样本口径的 σ̂/√R（实测那条会
//     系统性低估，见 rtgi_grid.cpp 的 exact 段）；本层按**聚合 RMS** 判（理由同处）。
//   · **参考实现（l=2）**：双分辨率确定性球面求积（经纬 GL），自身由 l=0 精确值钉住——
//     它错了会当场红，所以不会与 GPU 侧"一起错"（决定 D 的硬要求，常驻自检 = selftest 界锚）。
//   · **误差单调性**：同一探针（golden 前缀性）、射线数 ×4，与 l=0 精确值的 RMS 偏差
//     **严格下降且降幅 ≥ 1.5×**（不写死 2.0——GPU float 噪声会吃掉理论 2.0 的零头）。
//
// ## 判据成对（§1.11.3，本批第四次）
//
//   · 正半 = 上面四条全过；🔴 反半 = 在落盘 cells 的**字节**上注入错值（改一个探针一个系数 /
//     翻 DC 符号 / 整探针置零 / 两探针互换），断言判据必须红且红在"哪个探针、哪个系数"；
//     注入器自带"我能改变判据结果"的常驻自检（恒等注入必须被识破）。
//   · 🔴 输入敏感性（本刀特有，防"两侧一起错"）：改 build 副本数据档里 **wall** 预设的
//     baseColor.r ⟹ 重烘的网格必须**朝预测方向、按预测幅度**变。预测是**精确**的（不含 MC 噪声）：
//     两次烘焙吃**同一批射线 + 同一份命中**（先字节对字节验 hits 逐位相同，不成立就抛）⟹
//     Δc_l = (4π/R)·Δρ·Σ_{命中被改色实例的槽} Y_l(d_i)，右边全是已知量，容差只剩两次 float32
//     累加各一次舍入 = 2×紧容差。🔴 靶选 wall 不选 ground：数据档自己有一条可用性判据
//     （「地面线性亮度 ≤ 其余每枚的 1/2」），抬地面 = 改被测方的契约（实机第一跑引擎直接拒启动）。
//     它抓"颜色根本没进着色器"这类两侧同时失效的形态。
//   · 门关零命令：门关态起跑，五件产物**不得出现**、日志**不得有**烘焙行（产物起跑前删除，
//     与 rtgi-hits 守卫 ① 同法）。
//
// ## 缝按职责切在各层 TU（每层失效形态不同；清单以 `tools/imgqa/CMakeLists.txt` 为准）
//
//   · `rtgi_scene_facts.cpp`（既有，扩展）= 数据消费层：+baseColor +rtgi.grid 参数。
//   · `rtgi_grid_sh.cpp`      = **SH 与闭式几何层**（纯函数，selftest 直接打）：基函数（double、
//     从 π 推导，不抄 shader 字面量——工具是独立第二实现）、球面多边形矩、凸剪、精确系数、
//     可见性累加、缝隙带偏置、单调性判决线。失效形态 = 「算错」。
//   · `rtgi_grid_replay.cpp`  = **重放与参考求积层**（纯函数，selftest 直接打）：逐条射线解析
//     重放的两套累加（fromGpu / replay）+ 双分辨率 GL 参考 + 逐格判定。失效形态 = 「算子写坏」。
//   · `rtgi_grid_inject.cpp`  = **反半注入器**（纯函数）：cells 字节上造错值 + 「改没改」自检。
//   · `rtgi_grid_engine.cpp`  = **引擎会话与前置守卫**：配置副本 staging + 起引擎 + 读盘 +
//     汇总行解析 + 三条"这次跑的东西配得上被对拍"的守卫。失效形态 = 「跑错东西」。
//   · `rtgi_grid_judge.cpp`   = **深臂判据比较层**：把已算好的四套数比成 Verdict（容差怎么来、
//     归因点到哪一格）。失效形态 = 「容差口径错」。缝与理由全文 → `rtgi_grid_judge.h` 头注释。
//   · `rtgi_grid_weak.cpp`    = **浅臂判据层**（刀 5b）：五件字节 → 五个结构事实，**零容差**。
//     失效形态 = 「计数口径错」（与深臂的「容差口径错」排查路径不同，故各住一个 TU）。
//   · `rtgi_grid_arms.cpp`    = **两条对照臂**：改预设色重烘（RAII 逐字节还原）+ 门关零命令。
//     失效形态 = 「臂自己没生效却报绿」。
//   · `rtgi_grid.cpp`         = **仪器编排**：读盘互推守卫 + 正半五条/反半四条/敏感性/门关的
//     编排 + 浅臂分流（`--weak` → runWeakArm）+ Verdict + logCall 台账。
//
// 🔴 闭式侧**不 import 引擎**（`tools/imgqa/CMakeLists.txt` 明写）。场景事实全部来自数据档 +
// 配置（一个数值不手抄）；SH 基的"引擎侧唯一声明点"（sh9.slang）与工具侧 double 版**刻意**
// 是两份独立实现——对账它们的源树字面量判据住在 tests/test_rtgi_bake.cppm（引擎侧），本工具
// 的基函数由 π 闭式推导（`0.5·√(1/π)` 等），漂了会表现为"重放/精确全红"，不会一起错。
//
// ## 浅臂 `--weak`（刀 5b，债-167 的修法本体；brief = §1.12，四条判据 = §1.12.2）
//
// 出厂场景（bistro）含 glb ⟹ 闭式对拍**设计性不可用**（闭式侧没有模型），而"烘焙在出厂场景上
// 变成恒零"原本没有机器会红。浅臂 = 跑一次引擎 + 读五件 + **四条结构性判据**（产物互推 /
// 九系数非全零 / 命中率>0 / 方向性 / 通道区分度）。三条红线（决定 G/H/I 的兑现）：
//  ① 🔴 判据与 AABB **无关**——出厂 `grid = {}` 吃引擎默认 AABB（只占 bistro 包围球 0.35%，
//     §1.12.1），命中率**没有**合理区间可写；互推基准 = 日志回显（配置缺位时抄引擎默认值 =
//     第二个来源，`loadGridParams` 的裁决）。
//  ② 🔴 浅臂只判「烘焙跑了 + 产物不是垃圾」，**不判数值正确性、不判 AABB 合理性**——读数不许
//     被读成「bistro 的 GI 验过了」（债-168 未定）。两条「不许」的全文在契约表（`imgqa check`）。
//  ③ 产物跑完即删（浅臂不产生可对比的历史读数，留基线 = 留一条会漂的副本）。
// 分流点 = `rtgi_grid.cpp` 原 `fullyModeled` 守卫处；浅臂跳过闭式对拍、敏感性双臂、反半注入、
// 门关臂（决定 G：显式开关，不做自动降级——自动降级 = 配置一漂就从强判据**静默**变弱判据）。

#include "imgqa.h"      // Verdict / Engine 会话辅助 / projectRoot（本头是这台仪器的跨 TU 面）
#include "rtgi_hits.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <numbers>
#include <span>
#include <string>
#include <vector>

namespace RGL::imgqa {

/// float32 的单位舍入 u = 2⁻²⁴（每次舍入的相对误差上界；GPU 侧串行累加的误差模型用它）。
constexpr double kGridU32 = 5.9604644775390625e-8;

// ── SH 与闭式几何层（rtgi_grid_sh.cpp，纯函数）────────────────────────────────

/// 第 l 项实数 SH 基（double；l ∈ [0,9)，顺序 = 引擎 sh9.slang / scene.slang::irradianceSH：
/// {1, y, z, x, xy, yz, (3z²−1), xz, (x²−y²)} 乘推导常数）。d 须单位。
/// 🔴 常数从 π 闭式推导（0.5/√π、√(3/4π)、√(15/4π)、¼√(5/π)、¼√(15/π)），不抄字面量——
/// 与引擎侧的"同一约定"由 tests/test_rtgi_bake.cppm 的源树对账 + 本工具的精确判据双向钉住。
double rtgiSh9Basis(int l, const double d[3]);

/// max_{|d|=1} |Y_l(d)|（缝隙带偏置项的因子；从同一组推导常数算，不另抄数）。
double rtgiSh9MaxAbs(int l);

/// 紧容差（判据分层 ①）的**唯一公式**：GPU 侧是 float32 串行累加 R 条 `L·Y_l(d)`，最后乘
/// 4π/R。每步舍入 ≤ u·|累加量|，**不假设任何相消**的最坏情形 = R·u·maxL·maxY，乘回 (4π/R)
/// 得 4π·u·maxL·maxY；再 ×4 覆盖逐条 Y 求值（float32 的 3z²−1 这类）与 π 字面量截断的常数
/// 因子。🔴 住在头 = 比较算子与反半注入器**共用同一份**：两边各写一遍就会漂，而注入器
/// "注入 40×tol 必然越界"这条性质完全依赖两边是同一个数。
/// @param maxRadiance 一切实例的最大通道亮度（决定 C 的发射值；由调用方从数据档算，不假设 1）
[[nodiscard]] inline double rtgiGridTightTol(double raysPerProbe, double maxRadiance)
{
    double maxY = 0.0;
    for (int l = 0; l < 9; ++l)
        maxY = std::max(maxY, rtgiSh9MaxAbs(l));
    return 4.0 * std::numbers::pi * kGridU32 * maxRadiance * maxY * raysPerProbe * 4.0;
}

/// 一枚实例的世界系网格顶点（盒 = 8 角；球 = makeUVSphere 参数化逐顶点；位姿契约同
/// rtgi_closed_form 的 Pose：T·Rx·Ry·Rz·S，度、均匀缩放）。凸体 ⟹  silhouette = 投影凸包。
std::vector<std::array<double, 3>> rtgiGridWorldVertices(const RtgiInstance& inst);

/// 球面凸多边形（单位顶点、CCW 从球外看）对另一枚的裁剪（Sutherland–Hodgman，半平面 =
/// 大圆面）。退化（空）返回空表。
std::vector<std::array<double, 3>> rtgiGridClipSpherePoly(
    const std::vector<std::array<double, 3>>& subject,
    const std::vector<std::array<double, 3>>& clip);

/// 两球面凸多边形是否相交（非零面积）。
bool rtgiGridPolysOverlap(const std::vector<std::array<double, 3>>& a,
    const std::vector<std::array<double, 3>>& b);

/// 球面凸多边形的 0 阶矩（立体角，球面角盈）与 1 阶矩 ∫ω dω = ½Σ θ_e·n̂_e（推导在实现头注）。
void rtgiGridPolyMoments(const std::vector<std::array<double, 3>>& poly, double& m0,
    double m1[3]);

/// 一枚探针的**精确**系数（l=0..3，含物体间遮挡的容斥）。
///
/// 🔴 **深度序判不出来的那部分不整格跳过，而是换成一个有界区间**（实测教训：proc_scene 两面
/// 墙在角落**互相穿插**（A 占 x∈[−4,4]·z∈[−5.05,−4.95]、B 占 x∈[−4.05,−3.95]·z∈[−5,3]，交叠
/// 非空 ⟹ 不存在分离平面），256/256 枚探针都判不出它们的序。整格跳过 = 精确判据直接空转，
/// 而"空集上的全绿"正是本批点名的假绿形态）。做法：把"与不可判邻居重叠"的那块区域从该实例
/// 的可见区域里**也剪掉**，另记其面积；该块的贡献用 |Δc_l| ≤ Σ_k ρ_k·max|Y_l|·面积 卡住。
/// 于是精确值 = 干净区域上的**精确**值 + 一个可推导的区间宽度，判据仍然成立（只是变宽），
/// 而"这块仪器到底钉住了多少天空"变成一条**读数**（非空性守卫判它）。
/// `vis0[k]` = 实例 k 的干净可见立体角（缝隙带偏置项的输入）。
struct RtgiExactProbe {
    double c[4][3] = {};      ///< l=0..3 的 radiance 投影系数（干净区域上的精确值，rgb 三通道）
    double vis0[64] = {};     ///< 每实例干净可见立体角（instances 序；>64 实例 = 抛）
    double ambArea = 0.0;     ///< 判不出序的区域总面积（球面度；0 = 本探针的精确值是点值）
    double ambBound[4] = {};  ///< 每 l 的 |Δc_l| 上界 = Σ_k ρ_k·max|Y_l|·ambArea_k
    bool ambiguous = false;   ///< ambArea > 0（区间非退化，不是"跳过"）
    /// 不可判的实例对（(a<<8)|b，实例下标）——**诊断面**：非空性守卫报"精确判据钉不住"时必须
    /// 说得出是哪几枚互相判不出序，否则排查者只能猜（本批实测就是靠它定位到那两面墙的）。
    std::vector<uint16_t> unorderable;
};
RtgiExactProbe rtgiGridExactProbe(const double probePos[3],
    const std::vector<RtgiInstance>& instances, double tMax);

/// 探针到最近几何的距离（"探针必须落在一切实例之外"前提守卫；盒 = OBB 距离、球 = 理想球
/// 距离减 G——网格 ⊆ 理想球 ⟹ 本值是**保守下界**，被未来改场景破坏时当场拒跑）。
double rtgiGridProbeClearance(const double probePos[3], const RtgiInstance& inst);

/// 逐射线重放（决定 B：吃 dump 的射线 + 逐射线命中事实）→ 每探针两套 MC 累加 +
/// 缝隙带不确定计数 + 样本方差（精确判据的容差因子，全部推导量、无手调数）。
///
/// 🔴 **两套累加各判各的失效形态**（这是本仪器比"一个对拍循环"强的地方）：
///  · `fromGpu` = 用 **GPU 报的命中**（hits.bin）+ 工具自己的基函数/归一化累加。它与 GPU
///    cell 的差 = 纯"加权 + 归约 + 存储"的差（追交被消元）⟹ 紧容差（float 噪声模型），
///    变异 ①（基分量换序）②（π 漏乘）与注入全部红在这一层。
///  · `replay`  = 用**解析追交**的命中累加。它与精确闭式的差 = MC 噪声 + 缝隙带偏置
///    ⟹ 统计容差（5σ/√R + 推导偏置项），抓"两侧一起算错同一件事"之外的几何错。
///  · 逐射线：GPU 命中 ∉ 解析候选集（或 miss/命中不一致且非缝隙带）= 追交错，单独计数
///    并红（刀 4b-1 的逐像素形态在网格里的等价物；"命中了更远的候选"只计信息位——
///    遮挡序的系统性错由 replay vs 精确那一层兜）。
struct RtgiReplayProbe {
    /// 布局 = 探针数 × 9 系数，每格 array<double,3> = rgb（`&v[p*9]` 可直接喂
    /// `rtgiGridCompareProbe` 的 `double (*)[3]`——两套累加共用同一布局不是巧合：
    /// 反半的"逐格比较"必须与正半吃**同一个内存形态**，否则反半红的位置说明不了正半）。
    std::vector<std::array<double, 3>> fromGpu;  ///< 探针×9（GPU 报的命中 → MC 累加）
    std::vector<std::array<double, 3>> replay;   ///< 探针×9（解析追交的命中 → MC 累加）
    /// 探针×9：**真天空**（miss 射线按 HDR 逐方向取值）的 MC 累加（债-172）。与上面两套
    /// 并列而不是相加：烘焙的 total − surface 要跟它比；surface 臂仍与 miss=0 的旧口径逐位可比。
    std::vector<std::array<double, 3>> sky;
    std::vector<uint32_t> skyRays;               ///< 每探针 miss 射线数（天空项非平凡性的分母）
    std::vector<double> sigma;                   ///< 探针×9×3 的样本 σ（高档才有）
    std::vector<uint32_t> uncertain;             ///< 每探针缝隙带射线数（容差推导输入）
    std::vector<uint64_t> badHit;                ///< 每探针"GPU 命中不在候选集"的射线数（红）
    std::vector<uint64_t> orderTie;              ///< 每探针"命中了非最近候选"的射线数（信息位）
    std::vector<uint64_t> hits;                  ///< 每探针 GPU 命中数（非平凡性读数）
};
struct RtgiReplayResult {
    RtgiReplayProbe low;   ///< 每探针前 R 条
    RtgiReplayProbe high;  ///< 每探针全量 4R 条
};
/// @param sky 真天空场（债-172；`nullptr` = 不做天空累加，`sky` 数组保持空）
RtgiReplayResult rtgiGridReplay(const std::vector<RtgiRay>& rays,
    const std::vector<uint32_t>& hitInst, uint32_t probeCount, uint32_t raysPerProbe,
    const std::vector<RtgiInstanceGeom>& geom, double tMax,
    const struct RtgiSkyField* sky = nullptr);

/// 逐格判定（正半主判据 + 反半共用同一个算子）：GPU cell vs `fromGpu` 累加，容差 =
/// `rtgiGridTightTol`（唯一公式，注入器共用）。
struct RtgiCellVerdict {
    bool ok = true;
    int coeff = -1;              ///< 首个红的系数下标（0..8），-1 = 全绿
    int channel = -1;            ///< 0/1/2 = r/g/b
    double deviation = 0.0;      ///< 全部 27 格里 |GPU − fromGpu| 的最大者
    double tol = 0.0;            ///< 最大偏差那一格的容差（推导值；反半"红在哪"的读数分母）
    double maxRatio = 0.0;       ///< 全 27 格里 偏差/容差 的最大者（绿的时候读它有多绿）
};
RtgiCellVerdict rtgiGridCompareProbe(const float* cell,
    const std::array<double, 3>* fromGpu, double raysPerProbe, double maxRadiance);

/// 参考实现（决定 D 的 l=2 判据载体）的误差估计对：低/高两分辨率同算，
/// `errEst = |high − low|`（保守：对 O(1/n) 收敛 |hi−lo| ≈ err_hi）。自检（常驻）：
/// ① `|ref.l0 − exact.l0| ≤ 3·errEst.l0 + tolB`（参考实现被 l=0 精确值钉住——它错了当场红，
/// 不会与 GPU 侧"一起错"）；② `errEst ≤ 0.05·|ref|max + 1e-4`（收敛性要求：采样数被改坏
/// 时 ① 的容差会跟着变大而漏红，② 从另一边关门——变异 ④ 的红点）。
struct RtgiReferenceProbe {
    double c[9][3] = {};    ///< 高分辨率参考系数
    double err[9][3] = {};  ///< |high − low|（每系数每通道）
    double scale = 0.0;     ///< max|c|（收敛性要求的分母）
};
void rtgiGridReferenceProbe(const double probePos[3], const std::vector<RtgiInstanceGeom>& geom,
    double tMax, RtgiReferenceProbe& out);

/// 单档经纬 GL 求积（与烘焙的 golden 序列**完全无关**的独立采样格；决定 D 的"参考实现"必须
/// 独立于被判的采样方式）。逐样本用 `rtgiExpectHit` 的解析追交取 L。selftest 用小分辨率对账
/// 闭式（∫Y_lY_m = δ_lm、常值辐照度 → 只有 l=0 非零），仪器用 48×96 / 96×192 两档求误差。
void rtgiGridReferenceTier(const double probePos[3], const std::vector<RtgiInstanceGeom>& geom,
    double tMax, int nLat, int nLon, double out[9][3]);

/// GT 天空项的一条采样（`rt_gt_sky_samples.bin` 的一条 24B 记录：方向 + 已加权 contrib）。
struct RtgiGtSkySample {
    double dir[3] = {};
    double contrib[3] = {};
};

/// GT 天空项的**独立可见性参考**（吃 GT 的采样表 + 解析追交，见 `rtgiGridGtSkyReference`）。
struct RtgiGtSkyRef {
    double c[9][3] = {};       ///< Σ_{可见样本} contrib·Y_l（与 GPU 天空 cell 同口径）
    double gapBound[9][3] = {}; ///< 缝隙带样本的 |contrib|·max|Y_l| 上界（逐系数逐通道）
    uint64_t missSamples = 0;  ///< 解析判为"可见天空"的样本数
    uint64_t gapSamples = 0;   ///< 解析判为"缝隙带"（球内接网格，命中与否未定）的样本数
};

/// GT 天空项的独立可见性参考：对每条采样方向用 `rtgiExpectHit`（盒/理想球解析追交，与
/// Vulkan TLAS 是两套实现）判可见性，再按同一张采样表的 contrib 累加 SH。
///
/// 🔴 **求积噪声被消掉**：两侧吃同一张表（方向 + 权重），所以本判据只判"可见性 + 累加"，
/// 不判 1024 条方向的求积误差（后者由无遮挡臂对 `projectRadianceSH9` 单独量）。
/// 盒子 = 确定的命中/未命中；理想球与内接网格的**缝隙带**（`cand.uncertain`）不进点值，
/// 只进 `gapBound`——与烘焙侧 `gapBandBias` 同一条纪律。
/// @param probePos 探针世界坐标（绝对空间，与 `rt_gt_sky_probes.bin` 同源）
/// @param samples GT 采样表（全探针共用）
/// @param geom 解析几何视图（盒/球 + 球的网格缝隙 G）
/// @param tMax 射线远界（与 GT push 同值）
RtgiGtSkyRef rtgiGridGtSkyReference(const double probePos[3],
    const std::vector<RtgiGtSkySample>& samples, const std::vector<RtgiInstanceGeom>& geom,
    double tMax);

/// 三带辐照度贡献（l0/l1/l2 分开累加；输出按 [带][通道]）。与 `rtgiIrradianceAt` 同一条
/// 余弦卷积，只是不把三带相加——per-band 误差读数用它（`gi-gt`），避免第二份带因子。
void rtgiIrradianceBands(const float cell[27], const double n[3], double band[3][3]);

/// 引擎 `scene.slang::irradianceSH` 的 double 版（余弦卷积）：由 radiance SH9 求法向 n 的
/// 出射漫反射辐照度。`E = π·Y0·c0 + (2π/3)·Σ_l1 + (π/4)·Σ_l2`。工具侧独立实现（从 π 推导，
/// 不抄 shader 字面量）；selftest 用"常数辐亮度场 ⟹ E = πL（与 n 无关）"钉住卷积因子。
void rtgiIrradianceAt(const float cell[27], const double n[3], double out[3]);

/// `rtgi-grid` 的 L1 读数与 `gi-gt` 的同位置探针截断臂**共用**的 10 个固定法向：
/// 前 6 条 = ±x/±y/±z（逐位轴单位向量），后 4 条 = 四面体斜向 (1,±1,±1)/√3。
/// 🔴 本函数是**薄包装**：数值与顺序的唯一出处 = rlbase 的 `rtgi_l1_normals.cppm`
/// （引擎 `rt_gt:probe` 填 `g_normals` 吃同一份——同探针 payload 的行序契约两侧都消费它）。
/// 顺序即两条仪器的"同一法向集"契约——各抄一份 = 两台仪器在无人察觉时漂开。
[[nodiscard]] std::array<std::array<double, 3>, 10> rtgiL1Normals();

/// 三带增益拟合的结果（`sh_band_gain` 的**最优全局值** + 拟合前后的辐照度域 RMS）。
/// `rawRms` = 增益取 1 时的误差；`bestRms` = 最优全局三带增益后的残差——残差是**空间残差**，
/// 任何全局旋钮都消不掉（要空间 GI/AO）。拟合跨探针×法向×通道，单一组增益（与 `ShBandGain`
/// 的语义一致：l0/l1/l2 各一个数、作用于 RGB 全部通道）。
struct RtgiBandFit {
    double gain[3] = {1.0, 1.0, 1.0};  ///< l0 / l1 / l2 的最优增益
    double rawRms = 0.0;               ///< 增益=1 的相对 RMS
    double bestRms = 0.0;              ///< 最优增益后的相对 RMS（空间残差）
    uint64_t samples = 0;              ///< 参与拟合的样本数（探针×法向×通道）
};

/// 由"每样本的三带贡献 + 目标辐照度"拟合三带增益（最小二乘 3×3；退化时回落到增益 1）。
/// @param band 每样本的 [E0,E1,E2]（解析天空 SH 的三带辐照度贡献，逐通道）
/// @param target 每样本的目标辐照度（GT 含遮挡天空，逐通道）
RtgiBandFit rtgiFitBandGain(std::span<const std::array<double, 3>> band,
    std::span<const double> target);


/// 单调性判决（决定 D 的"×4 射线"那半；纯函数，selftest 直接打）。
/// RMS 偏差必须**严格下降**且降幅 ≥ 1.5：MC 噪声按 1/√N 给理论 2.0，但 GPU 的 float32 噪声不随
/// N 下降，会把 2.0 吃掉零头——写死 2.0 会把"噪声底到了"读成失败；而"严格下降"仍在，所以 1.5
/// 不是放宽（不降就是没在收敛）。
[[nodiscard]] bool rtgiGridMonoVerdict(double rmsLow, double rmsHigh, double& ratioOut);

/// 反半注入器共用的 cells 记录尺寸（= sizeof(RtgiProbeGridCell) 的独立闭式：27×4，
/// 出处 = rtgi_probe_grid.slang 的"全标量零 padding"，与 tests 的独立判据同源不同抄）。
constexpr uint32_t kGridCellFloats = 27u;
constexpr uint32_t kGridCellBytes = kGridCellFloats * 4u;
constexpr uint32_t kGridProbeBytes = 3u * 4u;
constexpr uint32_t kGridRayBytes = 24u;
constexpr uint32_t kGridCoefCount = 9u;
/// 引擎侧 kGridRayMultiplier 的镜像（rgl/rtgi_bake.cppm 是声明处；漂了的第一现场 =
/// 本工具按 4R 推文件名/射线数而**读不到/互推失败**，大声抛不是静默）。
constexpr uint32_t kGridRayMultiplier = 4u;

// ── 反半注入器（rtgi_grid_inject.cpp，纯函数）─────────────────────────────────

enum class RtgiGridInjectKind {
    CoeffBump,   ///< 一个探针的一个系数挪出容差（l=4 的 r 通道，+40×tol）
    DcSignFlip,  ///< 一个探针的 DC r 分量翻号
    ProbeZero,   ///< 一个探针整体置零（27 个 float）
    ProbeSwap,   ///< 两探针的 cell 互换（判据必须红在**两**格）
};

struct RtgiGridInjection {
    std::vector<uint8_t> bytes;
    std::vector<uint32_t> probes;  ///< 预期红格的探针下标（升序；ProbeSwap = 两枚）
    int coeff = -1;                ///< 预期首个红系数（CoeffBump/DcSignFlip 用；-1 = 不限）
    int channel = -1;              ///< 预期首个红通道（同上；-1 = 不限）
};

/// 在 cells 字节上做一次注入（选格 = 光栅序第一条满足谓词的探针，确定性无随机；找不到 = 抛
/// ——场景不满足反半前提是大声失败，不静默跳过）。`maxRadiance` 与正半比较算子同一个来源。
RtgiGridInjection rtgiGridInject(RtgiGridInjectKind kind, const std::vector<uint8_t>& cellsBytes,
    uint32_t probeCount, double raysPerProbe, double maxRadiance);

/// 注入器自检：注入是否真的改变了字节（恒等注入 = false ⟹ "注入器停用"形态被识破）。
[[nodiscard]] bool rtgiGridInjectionChanged(const RtgiGridInjection& inj,
    const std::vector<uint8_t>& originalBytes);

// ── 仪器编排（rtgi_grid.cpp）──────────────────────────────────────────────────

// ── 仪器编排（跨 rtgi_grid.cpp / rtgi_grid_arms.cpp 的共享面）─────────────────
//
// 🔴 这条缝按**生命周期阶段**切，不是按行数找空位：`rtgi_grid.cpp` = 基线臂（跑一次引擎 →
// 读盘 → 全部闭式判据 + 反半），`rtgi_grid_arms.cpp` = 为了"判据不是空转"而**再跑**的两次
// 引擎会话（改输入的敏感性臂、关门的零命令臂）。两者失效形态不同——前者红了查"算子/读盘"，
// 后者红了查"引擎会话与差分"；而基线判据一行都不依赖额外臂（额外臂抛了，正半读数已经打在
// stdout 上，债-166 同族教训）。下面这组声明就是它们之间唯一需要互相知道的东西。

/// 产物文件名（唯一出处；引擎侧 = rgl/rtgi_bake_dump.cppm::dumpGridOutputs）。
inline constexpr const char* kGridProbesName = "rtgi_grid_probes.bin";
inline constexpr const char* kGridRaysName = "rtgi_grid_rays.bin";
inline constexpr const char* kGridHitsName = "rtgi_grid_hits.bin";
/// cells 文件名（R/4R 两档；`rays` 传错 = 读不到文件 = 大声抛，不静默读到旧档）。
[[nodiscard]] std::string gridCellsName(uint32_t rays);
/// 只含命中面的 cells 文件名（债-172；`rtgi_grid_cells_surface_r{R}.bin`）。
[[nodiscard]] std::string gridSurfaceCellsName(uint32_t rays);

/// 引擎汇总行的读数（格式唯一出处 = rtgi_bake_dump.cppm::logGridSummary）。
struct GridLogSummary {
    uint64_t probes = 0, raysLow = 0, raysHigh = 0, hitsLow = 0, hitsHigh = 0;
    bool hasFilterLinear = false;  ///< 行里没有 filterLinear= 字段（改了日志格式）
    bool filterLinear = false;     ///< 决定 E 的能力读数（本机实测，不猜不写死）
};

/// 一次基线会话的读盘面（五件产物 + 解码后的射线/命中 + 汇总行读数）。住头 = 引擎会话层
/// （rtgi_grid_engine.cpp）的三道守卫要按字段名读它，而它的生命周期归基线臂。
struct Baseline {
    /// `cellsLow/High` = **只含命中面**（判据的紧臂口径，与 miss=0 时代的读数逐位可比）；
    /// `totalLow/High` = 命中面 + 天空（债-172 起的真实交付形态；消费者是 renderer 与 L1 读数）。
    std::vector<uint8_t> probesBytes, raysBytes, hitsBytes, cellsLow, cellsHigh;
    std::vector<uint8_t> totalLow, totalHigh;
    /// M1a：逐射线 UV 通路记录（16B/射线；命中处读顶点池的验证载体）。
    std::vector<uint8_t> uvHigh;
    /// GT 天空项三件（刀 6-C 的新判据输入；rtgi.reference 门开时才有）
    std::vector<uint8_t> gtSamplesBytes, gtProbesBytes, gtSkyCellsBytes;
    std::vector<uint8_t> gtTotalBytes, gtBounceBytes;  // 刀 6-E：L1 读数（总传输 / 命中面）
    std::vector<uint8_t> gtAnalyticBytes, gtUnoccBytes;  // L1 阈值下界（解析天空 / 无遮挡臂）
    std::vector<RtgiGtSkySample> gtSamples;
    std::vector<RtgiRay> rays;
    std::vector<uint32_t> hitInst;
    GridLogSummary summary;
};

/// 五件互推（不是同一次 run 的产物 = 抛；日志回显 ≠ 配置 = 抛）。
void guardArtifactSizes(uint32_t probeCount, uint32_t raysLow, uint32_t raysHigh,
    const GridLogSummary& summary, const Baseline& b);

/// 格点阵对账：probes.bin 必须等于配置 AABB 现算的格点（公式漂移 = 米级差，容差 1e-5 只盖
/// float 收窄；这是「格点阵公式只有一份」的机器对账，见 rtgi_bake.cppm 落盘契约）。
void guardLattice(const std::vector<uint8_t>& probesBytes, const RtgiGridParams& gp);

/// 探针必须在一切几何之外（精确闭式与逐射线重放的共同前提；被未来改场景破坏时当场拒跑）。
void guardClearance(const std::vector<uint8_t>& probesBytes, uint32_t probeCount,
    const std::vector<RtgiInstance>& instances);

/// 从引擎日志取**最后一条**网格烘焙汇总行。门关臂读不到 = 正常（required=false）；
/// 基线臂读不到 = 抛（rtgi 门没开 / RT 能力不齐 / 烘焙崩在落盘之前，三种都要点名）。
GridLogSummary parseGridSummary(const std::string& logPath, bool required);

/// 复制冻结配置目录成本仪器专用副本，并按臂改三枚键（rpc=true / rpc_port=8788 /
/// rtgi.enabled=按臂）。渲染门一个不碰。返回副本目录（Engine 的 profileDir）。
[[nodiscard]] std::string stageGridProfile(const std::string& configDir, bool rtgiOn,
    bool rtgiReference = false);

/// 删除五件产物（起跑前删 = "门关零产物"的唯一可靠证据；同 rtgi-hits 守卫 ①）。
void deleteGridArtifacts(const std::string& runDir, uint32_t raysLow, uint32_t raysHigh);

/// 删除 GT 侧的 `rt_gt*` 产物（刀 6-C 起基线臂会跑 GT；门关臂必须证明它们也不出现）。
void deleteGtArtifacts(const std::string& runDir);

/// 删除 runDir 里**全部** `rtgi_grid_*` 产物（浅臂专用，刀 5b）：浅臂起跑前不知道 R（配置
/// `grid = {}` = 引擎默认，闭式侧不许抄），按名删不掉旧档的 R 档；前缀 glob 顺带把**历史 R**
/// 留下的 cells 旧档也清掉（它们混在 = "写一半"的同一家族形态）。决定 I：浅臂**跑完也走这条**
/// 删——产物不落盘、不进 regress 对拍。同目录的探针仪器产物前缀是 `rtgi_probe_`（实测
/// build/rgl/ 现场 + rgl/rtgi_probe_impl.cppm 的落盘名），不会被本前缀误删（五件文件名唯一
/// 出处 = rgl/rtgi_bake_dump.cppm::dumpGridOutputs）。
void deleteAllGridArtifacts(const std::string& runDir);

/// 跑一次引擎（profile 已按臂改好）并返回日志路径。烘焙在启动期已完成并落盘。
[[nodiscard]] std::string runGridEngine(const std::string& profile, const std::string& runDir);

/// 读一份 bin（读不到 = 抛，带"网格烘焙没跑？"的归因方向）。
[[nodiscard]] std::vector<uint8_t> readGridBin(const std::string& path);

/// 小端 float32 / uint32 读（同 rtgi_hits.h 的读盘口径：记录尺寸由互推守卫，不写死场景）。
[[nodiscard]] float gridF32at(const std::vector<uint8_t>& b, size_t byte);
[[nodiscard]] uint32_t gridU32at(const std::vector<uint8_t>& b, size_t byte);

/// 一切实例的最大通道亮度（决定 C 的发射值上界；紧容差与缝隙带偏置共用，不假设 1）。
[[nodiscard]] double gridMaxRadiance(const std::vector<RtgiInstance>& instances);

/// 输入敏感性臂（§1.11.3 的第三条判据）的输入包。
struct GridSensitivityInput {
    std::string configDir, profile, runDir, presetPath;
    const RtgiSceneFacts* facts = nullptr;       ///< 基线 facts（改色**前**的颜色 = 预测的基准）
    const std::vector<RtgiRay>* rays = nullptr;  ///< 基线 dump 的射线（每探针 4R 条）
    const std::vector<uint32_t>* hitInst = nullptr;  ///< 基线逐射线命中（k+1 编码）
    const std::vector<uint8_t>* cellsBase = nullptr;  ///< 基线 cells（高档）
    uint32_t probeCount = 0, raysHigh = 0;
    double maxRadiance = 0.0;
};

/// 输入敏感性臂：改 build 副本数据档里 ground 预设的 baseColor.r → 重烘 → **逐条射线**算出
/// 预测差 Δc_l = (4π/R)·Δρ·Σ_{命中 ground} Y_l(d_i)（吃两次烘焙共同的 hits 事实 ⟹ 预测是
/// **精确**的，不含 MC 噪声），与实测差对拍；g/b 通道必须逐位不动。跑完逐字节还原数据档。
[[nodiscard]] Verdict runGridSensitivityArm(const GridSensitivityInput& in);

/// 门关臂：rtgi.enabled=false 起跑 → 五件产物不得出现 + 日志不得有烘焙行（零命令的机器形态）。
[[nodiscard]] Verdict runGridGateOffArm(const std::string& configDir, const std::string& runDir,
    uint32_t raysLow, uint32_t raysHigh);

// 子命令本体 cmdRtgiGrid 的声明住 imgqa.h（声明集中惯例，同 rtgi_hits.h）。

}  // namespace RGL::imgqa

#endif  // RGL_IMGQA_RTGI_GRID_H
