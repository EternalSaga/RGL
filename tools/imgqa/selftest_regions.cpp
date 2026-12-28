// selftest_regions.cpp —— `region_metric.{h,cpp}` 的闭式自检（**五条自证，缺一条不算**）。
//
// 入口 `checkRegionsAll` 挂在 `testSmearPhiChain` 体内（`temporal-tail` 那一族的断言排在族尾）。
// 不占 `cmdSelftest` 的路由位 = 该函数已正好 120 代码行上限，再加一条 `testXxx(c);` 就出界
// （先例 = `checkGiAbAll` / `checkRtgiMotionAll`，理由全文 → `selftest.h` 声明处）。
//
// 全部闭式：合成图直打算子，**不读盘、不启引擎**（判据 = 算子坏了读数也是假的，先钉算子）。
// 与 Python 的**同图对拍**不在这里（那要读 `.bin`，是一次性口径对账）→ `region_metric.h` 头注
// 「绝对刻度」里写的实测读数，以及本轮交付报告里的对拍表。
//
// ## 五条自证 ↔ 本文件的分组（任务钦定的分法，一条不多一条不少）
//   ① `checkRegionsAnchorKnownBlur`   阳性锚点：合成结构图（三种频率的正弦 + 阶跃）做已知箱式
//      模糊 r=1 / r=2 ⟹ DCR **单调下降**，且两档的衰减比各有一个**写死**的区间（区间怎么来的
//      见下面的读数注释；不在区间内 = 算子或半径档漂了）。
//   ② `checkRegionsNoiseInsensitive`  不量噪声：同一结构 + 两档已知幅度噪声 ⟹ DCR 变化 <20%；
//      🔴 同时 `blockStd` 必须**单调上升**并落在噪声幅度的闭式刻度上——只钉前一条的话，
//      「一个把噪声全抹掉的实现」也是绿的（那就是把「更糊」读成「更干净」）。
//   ③ `checkRegionsDeterministic`     恒等：同一输入重算两遍 ⟹ 结构体**逐字节**相同（`memcmp`）；
//      🔴 反向配一条「换掩膜必须不同」——否则常数实现同样通过逐字节相同这条。
//   ④ `checkRegionsUnmeasurable`      空掩膜 / 区域太小 ⟹ `maskPx` 如实（空 = 0、太小 = 实际数）
//      且统计量 NaN、`measurable()` 假；🔴 并且显式钉 `rms != 0.0`（0 会被读成「零细节」的结论）。
//      另配五条前提守卫（尺寸不符 / 通道数 / 位深 / 半径档反了 / 遍数 ≤0）**各一条抛**。
//   ⑤ `checkRegionsGridAndParams`     跨网格：同一张图用 `(1,4)` 与 `(1,2)` 两套参数 ⟹ 读数
//      **明显不同**（实测比值 1.4451，断言取 [1.30,2.0]；相同 = 参数没生效）。再加两条同族的
//      「参数真的生效」：`passes` 1↔2 换档必须动、伴生粗一档 `(2,4)` 的衰减方向必须与 `(1,4)`
//      同向；再加三档去脉冲必须给出三个不同的数。
//
// ## 变异红线（**7 条变异全部实跑过**，逐条读数 → `/tmp/opencode/regions_oracle/mutation_ledger{,2,3}.txt`；
// 每条都做了「还原后重跑基线并断言全绿」，最后一行就是那次的读数）
//   · `passes` 写死 2（忽略参数）→ **3 条红**，首条 = ① 的 r=1 衰减比越界（keep 0.812 → 0.653）。
//     🔴 这一条**对拍抓不到**（对拍用的就是参考实现的 `PASSES=2`，写死 2 恰好等于参考），只有
//     自检里那条「同图换 `passes` 必须动读数」抓得到 ⟹ 自检与对拍各守一半，谁也不能替谁；
//   · 中值改原地做（邻居读**已过滤**的行）→ **4 条红**，首条 = ① 的单调性（r=1 模糊后 rms 反而从
//     0.08525 涨到 0.09319）。与 Python 的对拍也红：差 **2.4%** 的 `DCR_rms`（0.18768 vs 0.19229）
//     ——`region_metric.cpp` 里那条注释就是这一刀的收据；
//   · 盒平滑边框改零填（两处夹紧都改成加 0）→ **1 条红**，红的是 ① 的**常数图阴性锚**：常数图的
//     rms 从 `3.0e-15` 跳到 **0.0443**（图边造出一整圈假细节）。对拍同时红 10 列（`DCR_rms` 偏
//     **3.35%**、`DCR_med` 偏 **3.15%**）⟹ 边框口径靠这条钉，不靠衰减比区间；
//   · 空掩膜给 0 而不是 NaN → **3 条红**（④ 的 `bothNan`、`rms != 0.0`、`measurable()`）；
//   · `darkFloor` 从「相对 meanDC」写成绝对值 → **第一版判据全绿**（同一个变异，自检 0 条失败）。
//     病因不在变异太弱，在**判据的输入形态违反了它要验的前提**：亮图上永远 `|hi| > δ`，地板
//     根本不参与分母（skill `kdx-test-discipline` 点名的第二种空转形态）。处置 = 把合成图直流
//     压到 ~4.2e-3（`convertTo(..., 0.01)`）再钉 ×4/×16 的逐字节不变，**不是**放宽断言；
//     改完重跑同一个变异 = **2 条红**（`0.016305` vs `×4 0.06522`、`×16 0.088073`）；
//   · 块 std 的 50% 覆盖门改成「块内任一像素在掩膜内」（实跑用 `need * 0`，保留 `need` 被引用，
//     否则 `-Werror` 的未使用变量会把构建打挂 ⟹ 拿到的是「构建失败」而不是「判据红」，同 skill
//     的「谓词类变异要保留参数使用」那一条）→ **2 条红**：②「掩膜外重噪声不进低频列」（门内
//     0.314 = 全屏值 ⟹ 门等于没挂）+ ④「空掩膜 ⟹ blocks 恰 0」。🔴 这条断言的掩膜 margin 必须
//     是 **56**（不是 32 的整数倍）：只有那样才有 25% 覆盖的边界块落在两种门的分歧带上；第一版取
//     64（每块要么 0% 要么 100%）⟹ 同一个变异**全绿**，实测抓到之后才改成 56。
//   · `pctRef` 换成 `percentileOf` 的 `floor(p·n)` → **自检 0 条红**（同图重算当然还是同位），
//     只有对拍抓得到：这一改让 `blockStd` 的 p99 偏 **1.86%**（880 块 ⟹ 名次差 1 就是 0.1% 的值）、
//     `firefly` 的 p999 偏 **2.8e-5**，而 `DCR_med`（92 万样本）**恰好一位不动**。
//     ⟹ 两个事实：⑴ **自检在这一条上是已知盲区**，写下来不装看见（内部一致 ≠ 与外部一致）；
//     ⑵ 两套分位刻度的差别**不在中位数上显形，在样本少的分位列上显形**——所以 `pctRef` 不许
//     「顺手统一」成 `percentileOf`（`region_metric.h` 头注「坑 2」带的就是这组实测数）。
//
// ## 本文件各组定值用的实测读数（2026-11-16 跑出来的，不是推算；定区间的依据就是这一段）
//
// 合成图 = `structureImage(480,270)`，全屏掩膜（`maskPx = 129600`），`(1,4)p2` 档：
//   · ① 原图 `rms = 0.127040` / `med = 0.091099` → 盒模糊 r=1 → `0.103129 / 0.073328`（keep
//     **0.81179**）→ r=2 → `0.062128 / 0.045621`（keep **0.60244**）；常数图 `rms = 3.02e-15`
//     （**不是**逐位 0，见 ① 里那条注释）、`med = 0`；掩膜只取有细节的上半 = `0.126940`，
//     只取铺平的下半 = `2.62e-15`。
//   · ② 噪声两档：A=0.002 → `rms 0.127037`（Δ **0.028%**）、A=0.02 → `0.126062`（Δ **0.77%**）；
//     同两档的 `blockStd` 在**有结构**的图上 = `0.131098 → 0.131545`，再加一档 A=0.10 →
//     `0.143032`（比值 1.0873）；在**平坦**图上 = `0 → 0.0011573 → 0.0115731`，对闭式 σ
//     （A/√3 = 0.0011547 / 0.0115470）的比都是 **1.0023**，两档比值 **10.0000**。
//   · ⑤ `(1,4)` vs `(1,2)`：`0.127040` vs `0.087914`（比值 **1.4451**）、`med` 比值 **1.4176**；
//     `passes` 1↔2：`0.189692` vs `0.127040`；伴生档 `(2,4)` 的 r=1 keep = **0.84478**；
//     去脉冲三档：`None 0.166360` > `Median3 0.138330` > `Median3Then2x2 0.127040`。
//   · ④ 暗图（`structureImage(64,48)` ×0.01，meanDC ≈ 4.2e-3）：`DCR_med = 0.016305`，×4 与 ×16
//     两档都**逐字节**仍是 `0.016305`（相对地板的闭式后果）；同一 fixture 的 `rms` 在 ×4 下相对差
//     **2.0e-4**，与闭式 `0.75·EPS/meanDC = 1.8e-4` 对上（差 10% 是 meanDC 的估算精度）。
//   · ② 覆盖门（margin=56 的窗 + 环带重噪声）：门内 `0.175981` / 全屏 `0.313999` / 干净参照
//     `0.131098` ⟹ 断言取「门内 < 0.8×全屏」；门被拆掉时门内恰等于全屏（变异实测）。
//   · ③ 钉的是「相同 / 不同」的逐字节形态，没有量级区间。
#include "selftest.h"

#include "region_labels.h"
#include "region_metric.h"

#include <cmath>
#include <cstdint>
#include <numbers>  // std::numbers::pi（M_PI 是 POSIX 逗号定义，MSVC 默认不给）
#include <cstring>
#include <string>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {
namespace {

/// 确定性噪声源（写死种子）。**不用 `rand()` / `random_device`**：真随机的失败无法重跑，
/// 而本文件里 ②③ 两条的判据都是「两次调用必须逐位相同」，随机源会让它自己就先红。
/// 形态 = 数值梯度法（LCG 高位取 41 bit 归一），与 `tests/test_support.cppm` 的 `Lcg` 同一族。
struct RegionLcg {
    uint64_t s = 0;
    explicit RegionLcg(uint64_t seed) : s(seed) {}
    double next01()
    {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<double>((s >> 23) & 0x1fffffffffffull) / static_cast<double>(1ull << 41);
    }
    /// [-1, 1) 均匀
    double nextSym() { return next01() * 2.0 - 1.0; }
};

/// 结构图：三种**不同频率**的正弦（λ=3 / 7 / 19 像素）+ 每 40 列一档的阶跃 + 纵向慢变。
/// 为什么是这一组：λ=3 落进 `median3` 的湮灭档（阳性锚点的下沿）、λ=7 落在 (1,4)p2 的通带峰、
/// λ=19 落在通带上沿之外（只有 r_b=4 那侧衰减少）——三个频率一起，任何一档半径写错都会有
/// 某一列的权重不对，而单频率图对「半径换档」几乎不敏感。
/// `flatFromRow >= 0` ⟹ 该往下一律铺平（造「同尺寸、两种内容」的两块区域，给掩膜敏感用例用）。
cv::Mat structureImage(int w, int h, int flatFromRow = -1)
{
    cv::Mat img(h, w, CV_64F);
    for (int y = 0; y < h; ++y) {
        double* dst = img.ptr<double>(y);
        const bool flat = flatFromRow >= 0 && y >= flatFromRow;
        for (int x = 0; x < w; ++x) {
            double v = 0.30;                                        // 直流（归一分母要吃它）
            v += 0.10 * std::sin(2.0 * std::numbers::pi * static_cast<double>(x % 3) / 3.0);
            v += 0.12 * std::sin(2.0 * std::numbers::pi * static_cast<double>(x % 7) / 7.0);
            v += 0.08 * std::sin(2.0 * std::numbers::pi * static_cast<double>((x + 2 * y) % 19) / 19.0);
            if (((x / 40) % 2) == 0)
                v += 0.12;                                          // 水平阶跃（边宽不该被本列看见）
            dst[x] = flat ? 0.42 : v;
        }
    }
    return img;
}

/// 加已知幅度噪声（均匀分布，幅度 = 半宽 A ⟹ 理论 σ = A/√3，② 的闭式刻度用它）。
cv::Mat addNoise(const cv::Mat& src, double amp, uint64_t seed)
{
    cv::Mat out;
    src.copyTo(out);
    RegionLcg rng(seed);
    for (int y = 0; y < out.rows; ++y) {
        double* dst = out.ptr<double>(y);
        for (int x = 0; x < out.cols; ++x)
            dst[x] += amp * rng.nextSym();
    }
    return out;
}

cv::Mat constantImage(int w, int h, double v)
{
    return cv::Mat(h, w, CV_64F, cv::Scalar(v));
}

/// 掩膜：整张 255，再把 `hole` 一圈置 0（用来造「区域比全屏小」与「块覆盖不足」两种形态）。
cv::Mat maskWithHole(const cv::Size& sz, int holePx)
{
    cv::Mat m(sz.height, sz.width, CV_8UC1, cv::Scalar(255));
    for (int y = 0; y < holePx; ++y)
        cv::Mat(m, cv::Rect(0, y, sz.width, 1)).setTo(0);
    for (int y = sz.height - holePx; y < sz.height; ++y)
        cv::Mat(m, cv::Rect(0, y, sz.width, 1)).setTo(0);
    return m;
}

/// 只在中心一块矩形里放掩膜（② 用它钉覆盖门：外面那圈放**大噪声**，进得来就红）。
cv::Mat maskCenter(const cv::Size& sz, int margin)
{
    cv::Mat m(sz.height, sz.width, CV_8UC1, cv::Scalar(0));
    cv::Mat(m, cv::Rect(margin, margin, sz.width - 2 * margin, sz.height - 2 * margin)).setTo(255);
    return m;
}

/// 全分辨率档（`detail.py: R_FULL`）与半分辨率档（`R_HALF`）、伴生粗一档（`C_FULL`）。
constexpr DcrParams kPFull{1, 4, 2, 0.02};
constexpr DcrParams kPHalf{1, 2, 2, 0.02};
constexpr DcrParams kPCoarse{2, 4, 2, 0.02};

std::string fix(double v, int prec = 6)
{
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*g", prec, v);
    return buf;
}

bool bothNan(const DcrResult& r)
{
    return std::isnan(r.rms) && std::isnan(r.med);
}

// ── ① 阳性锚点：已知模糊必须把 DCR 单调压下去 ────────────────────────────────────
void checkRegionsAnchorKnownBlur(Checker& c)
{
    const cv::Mat base = structureImage(480, 270);
    const cv::Mat empty;
    const DcrResult r0 = dcrMetric(base, empty, kPFull);
    const DcrResult r1 = dcrMetric(boxSmooth(base, 1, 1), empty, kPFull);  // 已知模糊：单盒 r=1
    const DcrResult r2 = dcrMetric(boxSmooth(base, 2, 1), empty, kPFull);  //                 r=2

    // 量级守卫：这张图在 λ=7 上有 12% 的正弦，落在 (1,4)p2 的通带峰 ⟹ rms 必然不接近 0。
    // 区间 [0.08, 0.20] 围住 2026-11-16 实测 **0.12704**（两侧各留 ~1.6 倍；读数打进 extra）。
    c.chk("regions①: 合成结构图 (1,4)p2 的 DCR_rms 落在 [0.08,0.20]",
        r0.rms > 0.08 && r0.rms < 0.20, "rms=" + fix(r0.rms));
    // 常数图 = **阴性锚**。🔴 这里不能钉 `== 0`：盒平滑走的是前缀和，常数在浮点里累加
    // `win` 次再相减会留下 ~1e-17 量级的残差（实测 rms = **3.0e-15**、med = 0），而带通吃
    // 的就是这种残差。判据因此是「比真实读数小 10 个数量级」，不是「逐位为 0」——
    // 真零的那条锚在 ③ 的逐字节相同里（同图重算必须同位）。
    const DcrResult konst = dcrMetric(constantImage(480, 270, 0.37), empty, kPFull);
    c.chk("regions①: 常数图的 DCR 比结构图低 10 个数量级以上（阴性锚，带通湮灭直流）",
        konst.rms < 1e-12 && konst.rms < 1e-10 * r0.rms,
        "常数=" + fix(konst.rms, 3) + " 结构=" + fix(r0.rms));
    // 单调性：两档已知模糊都必须**低于上一档**（detail.py 的 `_monotone` 同一口径：
    // r=1 就得低于原图，r=2 低于 r=1；只要求 r2<r0 会让「r1 反而上涨」漏过去）
    c.chk("regions①: r=1 箱式模糊 ⟹ DCR_rms 低于原图", r1.rms < r0.rms,
        fix(r0.rms) + " → " + fix(r1.rms));
    c.chk("regions①: r=2 箱式模糊 ⟹ DCR_rms 低于 r=1", r2.rms < r1.rms,
        fix(r1.rms) + " → " + fix(r2.rms));
    // 写死的衰减比区间：实测 **0.8118** 与 **0.6024**（各留 ±0.1 的余量）。
    // 为什么要钉区间而不是只钉方向：只钉方向时，「半径全写成同一个值」的实现**也是单调的**
    // （三档算同一个带通 ⟹ 比值恒 1，方向对但强度全丢），区间才把它抓住。
    c.chk("regions①: r=1 档的衰减比 keep ∈ [0.70,0.92]",
        r1.rms / r0.rms > 0.70 && r1.rms / r0.rms < 0.92, "keep=" + fix(r1.rms / r0.rms));
    c.chk("regions①: r=2 档的衰减比 keep ∈ [0.48,0.72]",
        r2.rms / r1.rms > 0.48 && r2.rms / r1.rms < 0.72, "keep=" + fix(r2.rms / r1.rms));
    // 两条列一起单调（detail.py 的同一纪律：一条被极值带偏时另一条还在）
    c.chk("regions①: DCR_med 同样单调下降（r1<r0 且 r2<r1）",
        r1.med < r0.med && r2.med < r1.med && r0.med > 0.0,
        "med " + fix(r0.med) + " → " + fix(r1.med) + " → " + fix(r2.med));
    // 掩膜确实换区域：同尺寸的两块内容（上半有细节、下半铺平），只取上半 vs 取下半
    const cv::Mat zones = structureImage(480, 270, 135);
    cv::Mat upper(zones.size(), CV_8UC1, cv::Scalar(0));
    cv::Mat(upper, cv::Rect(0, 0, zones.cols, 120)).setTo(255);
    cv::Mat lower(zones.size(), CV_8UC1, cv::Scalar(0));
    cv::Mat(lower, cv::Rect(0, 150, zones.cols, 120)).setTo(255);
    const DcrResult rUp = dcrMetric(zones, upper, kPFull);
    const DcrResult rLow = dcrMetric(zones, lower, kPFull);
    c.chk("regions①: 只改掩膜不改内容 ⟹ 读数会变（区域口径生效，不是整帧平均的别名）",
        rUp.rms > 5.0 * rLow.rms && rLow.rms >= 0.0 && !std::isnan(rLow.rms),
        "上半=" + fix(rUp.rms) + " 下半=" + fix(rLow.rms));
}

// ── ② 不量噪声：DCR 稳住，噪声列必须看见 ────────────────────────────────────────
void checkRegionsNoiseInsensitive(Checker& c)
{
    const cv::Mat base = structureImage(480, 270);
    const cv::Mat flat = constantImage(480, 270, 0.30);
    const cv::Mat empty;
    const double a1 = 0.002;   // 轻噪声（σ ≈ 0.001155）
    const double a2 = 0.02;    // 重噪声（σ ≈ 0.011547）—— 已经是「肉眼可见的颗粒」量级
    const double a3 = 0.10;    // 再加一档，专给低频噪声列用（见下面那条的判据说明）
    const cv::Mat n1 = addNoise(base, a1, 0x20261116ull);
    const cv::Mat n2 = addNoise(base, a2, 0x20261116ull);  // 同种子 ⟹ 同一组噪声序列，只差幅度
    const cv::Mat n3 = addNoise(base, a3, 0x20261116ull);

    const DcrResult r0 = dcrMetric(base, empty, kPFull);
    const DcrResult d1 = dcrMetric(n1, empty, kPFull);
    const DcrResult d2 = dcrMetric(n2, empty, kPFull);
    const double chg1 = std::fabs(d1.rms - r0.rms) / r0.rms;
    const double chg2 = std::fabs(d2.rms - r0.rms) / r0.rms;
    c.chk("regions②: 两档已知噪声下 DCR_rms 变化都 <20%", chg1 < 0.20 && chg2 < 0.20,
        "Δ轻=" + fix(chg1 * 100.0, 3) + "% Δ重=" + fix(chg2 * 100.0, 3) + "%");
    c.chk("regions②: 同上，DCR_med 变化也 <20%",
        std::fabs(d1.med - r0.med) / r0.med < 0.20 && std::fabs(d2.med - r0.med) / r0.med < 0.20,
        "med " + fix(r0.med) + " / " + fix(d1.med) + " / " + fix(d2.med));
    // 实测 Δ重 = 0.77%（不是「接近 0」也不是「超出」）。把它钉成一条**独立**判据：
    // 若哪天有人把去脉冲那一级删掉，噪声会直接灌进 band ⟹ Δ重 会跳到几十个百分点，
    // 这条比「<20%」先红，且红得能读出是谁干的。
    c.chk("regions②: 重噪声档的 Δ 仍在 5% 以内（去脉冲那一级还活着）", chg2 < 0.05,
        "Δ重=" + fix(chg2 * 100.0, 3) + "%");

    const BlockStdResult b0 = blockStdMetric(base, empty, 32);
    const BlockStdResult b2 = blockStdMetric(n2, empty, 32);
    const BlockStdResult b3 = blockStdMetric(n3, empty, 32);
    // 🔴 噪声列不许失明。档位选择是实测出来的：**有结构的图上** σ=0.0012 的噪声只让块 std
    // 动 4e-5 相对量（块内本来就有 0.131 的结构起伏），所以方向性这条用 a2/a3 两档
    // （实测 0.1311 → 0.1315 → 0.1432）；而**闭式刻度**只能在纯噪声图上钉（下面那条），
    // 否则钉的是结构不是噪声。
    c.chk("regions②: 结构图上的 blockStd 随噪声幅度单调上升（噪声不许失明）",
        b2.mean > b0.mean && b3.mean > b2.mean,
        "mean " + fix(b0.mean) + " → " + fix(b2.mean) + " → " + fix(b3.mean));
    c.chk("regions②: σ 涨 5 倍 ⟹ blockStd 至少涨 5%（判据强度，不是方向）",
        b3.mean > 1.05 * b2.mean, fix(b2.mean) + " → " + fix(b3.mean));
    // 🔴 闭式刻度（只能在**平坦**图上钉）：均匀噪声半宽 A ⟹ σ = A/√3；块内标准差（n=1024）
    // 的期望 ≈ σ（相对偏差 ≈ 1/√(2n) ≈ 2.2%）。实测 mean(f2)/σ = **1.0023**、
    // mean(f1)/σ = **1.0023**、mean(f2)/mean(f1) = **10.000**（幅度比 10 倍，逐位复现）。
    // 区间取 [0.8,1.2]σ 与 [8,12.5] 倍：抓得住「把幅度当 σ」（1.73σ）与「方差当标准差」
    // （差一个数量级）这两类单位漂法，同时容得下有限样本抖动。
    const cv::Mat f1 = addNoise(flat, a1, 0x20261116ull);
    const cv::Mat f2 = addNoise(flat, a2, 0x20261116ull);
    const BlockStdResult bf1 = blockStdMetric(f1, empty, 32);
    const BlockStdResult bf2 = blockStdMetric(f2, empty, 32);
    const double s1 = a1 / std::sqrt(3.0);
    const double s2 = a2 / std::sqrt(3.0);
    c.chk("regions②: 纯噪声图的 blockStd 落在闭式刻度上（两档都 ∈[0.8,1.2]·A/√3）",
        bf1.mean > 0.8 * s1 && bf1.mean < 1.2 * s1 && bf2.mean > 0.8 * s2 && bf2.mean < 1.2 * s2,
        "轻 " + fix(bf1.mean) + " vs σ " + fix(s1) + "；重 " + fix(bf2.mean) + " vs σ " + fix(s2));
    c.chk("regions②: 噪声幅度涨 10 倍 ⟹ 纯噪声图的 blockStd 涨 8–12.5 倍",
        bf2.mean > 8.0 * bf1.mean && bf2.mean < 12.5 * bf1.mean,
        "比值=" + fix(bf2.mean / bf1.mean));
    // MSVC 的 long double = double，sum/n 回舍后可能与存进去的 0.30 差 1ULP ⟹
    // 离差平方和不再是逐项精确 0，而是 ~1e-32、std ~1e-16。Linux 的 80-bit long double
    // 恰好能逐位回到常数，才让"== 0"成立。判据改成近 0（仍远小于噪声档 0.0012）。
    const double kFlatStd = blockStdMetric(flat, empty, 32).mean;
    c.chk("regions②: 常数图的 blockStd 近 0（闭式锚：常数块的离差平方和逐项为 0）",
        kFlatStd < 1e-9, "实得 " + fix(kFlatStd));
    // 覆盖门的反向用例：掩膜外放一大片重噪声。门写对 ⟹ 那些块不计入 ⟹ mean 只由干净的中心块决定。
    // 🔴 margin 取 **56**（不是 32 的整数倍）：边界处的块只被覆盖 8/32 = 25%，正好落在「50% 门」
    // 与「任一像素门」的**分歧带**里。取 64 时每个块要么 0% 要么 100% 覆盖 ⟹ 两种门给出同一个数
    // ⟹ 这条断言对着「门被写成任一像素」的变异**全绿**（2026-11-16 变异实测就是这个形态）。
    cv::Mat noisyOutside = base.clone();
    for (int y = 0; y < noisyOutside.rows; ++y) {
        for (int x = 0; x < noisyOutside.cols; ++x) {
            const bool inCenter = x >= 56 && x < noisyOutside.cols - 56 && y >= 56
                && y < noisyOutside.rows - 56;
            if (!inCenter)
                noisyOutside.at<double>(y, x) += 0.5 * (((x * 7 + y * 13) / 5) % 3) - 1.0;
        }
    }
    const BlockStdResult gated = blockStdMetric(noisyOutside, maskCenter(noisyOutside.size(), 56), 32);
    const BlockStdResult ungated = blockStdMetric(noisyOutside, empty, 32);
    const BlockStdResult clean = blockStdMetric(base, empty, 32);  // 同一张图，没有环带噪声
    c.chk("regions②: 掩膜外的重噪声不进低频列（≥50% 覆盖门生效；门弱化就红）",
        gated.mean < 0.8 * ungated.mean,
        "门内=" + fix(gated.mean) + " 全屏（=门被拆掉时的样子）=" + fix(ungated.mean)
            + " 干净参照=" + fix(clean.mean));
    // 火点列：已知脉冲必须被数到（0/1/2 三档闭式），且它不吃「一片区域都亮」
    cv::Mat sparks = base.clone();
    sparks.at<double>(100, 100) = 1.5;   // >1 与 >2？→ 只 >1
    sparks.at<double>(101, 100) = 3.0;   // >1 且 >2
    sparks.at<double>(102, 100) = 5.0;   // >1、>2、>4
    const FireflyResult ff = fireflyMetric(sparks, empty);
    const FireflyResult ff0 = fireflyMetric(base, empty);
    c.chk("regions②: 三枚已知火点 ⟹ >1/>2/>4 各恰 3/2/1（计数闭式）",
        ff.over1 - ff0.over1 == 3 && ff.over2 - ff0.over2 == 2 && ff.over4 - ff0.over4 == 1,
        ">1=+" + fix(static_cast<double>(ff.over1 - ff0.over1), 1)
            + " >2=+" + fix(static_cast<double>(ff.over2 - ff0.over2), 1)
            + " >4=+" + fix(static_cast<double>(ff.over4 - ff0.over4), 1));
    c.chk("regions②: 火点的 max 恰为最大脉冲（5.0，闭式）", ff.max == 5.0, fix(ff.max));
    c.chk("regions②: 无脉冲结构图的 over_top 恰 0（这张图最大 <16）", ff0.overTop == 0);
}

// ── ③ 恒等：同图重算逐字节相同 ───────────────────────────────────────────────────
void checkRegionsDeterministic(Checker& c)
{
    const cv::Mat base = structureImage(480, 270);
    const cv::Mat noisy = addNoise(base, 0.01, 0x5EEDull);
    const cv::Mat empty;
    const cv::Mat hole = maskWithHole(base.size(), 37);  // 非整除 32 的边带 ⟹ 也压一遍块覆盖门

    const DcrResult a = dcrMetric(noisy, hole, kPFull);
    const DcrResult b = dcrMetric(noisy, hole, kPFull);
    const BlockStdResult ba = blockStdMetric(noisy, hole, 32);
    const BlockStdResult bb = blockStdMetric(noisy, hole, 32);
    const FireflyResult fa = fireflyMetric(noisy, hole);
    const FireflyResult fb = fireflyMetric(noisy, hole);
    c.chk("regions③: 同输入重算 DcrResult **逐字节**相同（memcmp，不是容差）",
        std::memcmp(&a, &b, sizeof a) == 0);
    c.chk("regions③: 同输入重算 BlockStdResult 逐字节相同", std::memcmp(&ba, &bb, sizeof ba) == 0);
    c.chk("regions③: 同输入重算 FireflyResult 逐字节相同", std::memcmp(&fa, &fb, sizeof fb) == 0);
    // 反向：换掩膜必须**不同**。缺这条的话「算子退化成常数」也能通过上面三条（恒等的最强反向）。
    const DcrResult aFull = dcrMetric(noisy, empty, kPFull);
    const BlockStdResult bBase = blockStdMetric(base, hole, 32);  // 换**内容**（同一块掩膜）
    c.chk("regions③: 换掩膜后 DCR 确实变了（防空洞：常数实现也能『逐字节相同』）",
        std::memcmp(&a, &aFull, sizeof a) != 0);
    c.chk("regions③: 换内容后 blockStd 确实变了（同上，反向配在噪声列）",
        std::memcmp(&ba, &bBase, sizeof ba) != 0);
}

// ── ④ 不可判：空掩膜 / 区域太小 / 前提守卫 ───────────────────────────────────────
void checkRegionsUnmeasurable(Checker& c)
{
    const cv::Mat base = structureImage(240, 160);
    const cv::Mat empty;
    // 空掩膜（全 0，不是「没传」——没传是本层的「全屏」契约）
    cv::Mat none(base.size(), CV_8UC1, cv::Scalar(0));
    const DcrResult rNone = dcrMetric(base, none, kPFull);
    c.chk("regions④: 空掩膜 ⟹ maskPx 恰 0 且 measurable() 假",
        rNone.maskPx == 0 && !rNone.measurable(), "maskPx=" + fix(static_cast<double>(rNone.maskPx), 1));
    c.chk("regions④: 空掩膜 ⟹ rms/med 都是 NaN", bothNan(rNone));
    c.chk("regions④: 🔴 空掩膜的读数**不是 0**（0 会被读成「零细节」的结论）",
        rNone.rms != 0.0 && rNone.med != 0.0);
    c.chk("regions④: 空掩膜 ⟹ blockStd 的 blocks 恰 0 且三个统计量 NaN",
        blockStdMetric(base, none, 32).blocks == 0 && std::isnan(blockStdMetric(base, none, 32).mean));
    const FireflyResult ffNone = fireflyMetric(base, none);
    c.chk("regions④: 空掩膜 ⟹ firefly 的 samples 恰 0、计数仍为 0、统计量 NaN",
        ffNone.samples == 0 && ffNone.over1 == 0 && !ffNone.measurable() && std::isnan(ffNone.max)
            && ffNone.p999 != 0.0);

    // 区域太小（4×4 = 16 px < kRegionMinPx）：maskPx **如实**（不谎报 0），统计量 NaN
    cv::Mat tiny(base.size(), CV_8UC1, cv::Scalar(0));
    cv::Mat(tiny, cv::Rect(10, 10, 4, 4)).setTo(255);
    const DcrResult rTiny = dcrMetric(base, tiny, kPFull);
    c.chk("regions④: 16 像素的区域 ⟹ maskPx 如实报 16（**不改成 0**，谎报会丢掉『为什么没数』）",
        rTiny.maskPx == 16, "maskPx=" + fix(static_cast<double>(rTiny.maskPx), 1));
    c.chk("regions④: 16 像素的区域 ⟹ 不可判（measurable 假 + rms/med NaN + 不是 0）",
        !rTiny.measurable() && bothNan(rTiny) && rTiny.rms != 0.0);
    c.chk("regions④: 阈值下界成立 ⟹ 同形状放大到 kRegionMinPx 就能出数（反向配一条）",
        [&] {
            cv::Mat ok(base.size(), CV_8UC1, cv::Scalar(0));
            cv::Mat(ok, cv::Rect(8, 8, 8, 8)).setTo(255);  // 64 px = 恰 kRegionMinPx
            const DcrResult r = dcrMetric(base, ok, kPFull);
            return r.maskPx == kRegionMinPx && r.measurable() && !std::isnan(r.rms);
        }());
    // 暗区地板与「+EPS」的语义（detail.py 的 `EPS` / `DELTA` 两条，各自都有一条闭式后果）。
    // 🔴 图必须**够暗**（实测把直流压到 ~4.2e-3）：地板是 `δ·|meanDC|`，图一亮 `|hi|` 就永远
    // 大于地板，「相对」与「绝对」两种写法算出同一个数 ⟹ 这条判据在亮图上是**空转的**
    //（2026-11-16 变异实测：第一版用原亮度图 + `darkFloor` 改绝对，自检**全绿**）。
    // 压暗之后：×4（2 的幂，逐位精确）让分子分母同时 ×4 ⟹ 相对地板的商**逐字节不变**；
    // 绝对地板不跟着缩放 ⟹ med 随亮度涨 ⟹ 这条立刻红（已实跑验证）。`rms` 只差 `+EPS` 一项。
    cv::Mat dim;
    structureImage(64, 48).convertTo(dim, CV_64F, 0.01);  // 直流 ~4.2e-3：让地板真的参与分母
    const DcrResult d1x = dcrMetric(dim, empty, kPFull);
    cv::Mat dim4;
    dim.convertTo(dim4, CV_64F, 4.0);  // ×4：浮点里精确
    const DcrResult d4x = dcrMetric(dim4, empty, kPFull);
    c.chk("regions④: 暗图整图 ×4（2 的幂）⟹ DCR_med **逐字节**相同（地板是相对 meanDC 的闭式后果）",
        std::memcmp(&d1x.med, &d4x.med, sizeof(double)) == 0,
        fix(d1x.med) + " vs ×4 " + fix(d4x.med));
    c.chk("regions④: 同上 ⟹ DCR_rms 的相对差恰等于 +EPS 那一项（闭式 0.75·EPS/|meanDC|）",
        std::fabs(d4x.rms / d1x.rms - 1.0) < 1e-3,
        fix(d1x.rms) + " vs ×4 " + fix(d4x.rms) + " 相对差=" + fix(d4x.rms / d1x.rms - 1.0, 3)
            + "（暗图 meanDC≈4.2e-3 ⟹ 闭式预言 1.8e-4；**别**把这条收紧到 1e-5：图越暗 EPS 占比越大）");
    // 压暗这件事本身也要有判据，否则「地板在亮图上空转」会伪装成「地板是对的」：
    // 绝对地板（δ）下 med 会随亮度线性上涨，相对地板下不涨。这里用两档亮度**同图**对拍。
    cv::Mat dim16;
    dim.convertTo(dim16, CV_64F, 16.0);  // = ×16，仍是 2 的幂
    const DcrResult d16x = dcrMetric(dim16, empty, kPFull);
    c.chk("regions④: 暗图再亮 16 倍 ⟹ DCR_med 仍逐字节不变（两档都压在地板之上/之内都成立）",
        std::memcmp(&d1x.med, &d16x.med, sizeof(double)) == 0,
        fix(d1x.med) + " vs ×16 " + fix(d16x.med));
    const DcrResult black = dcrMetric(constantImage(64, 48, 0.0), empty, kPFull);
    c.chk("regions④: 纯黑图 ⟹ rms 仍是**有限数**（不是 NaN/inf：`+1e-6` 那条守卫的闭式后果）",
        std::isfinite(black.rms) && black.rms == 0.0, "rms=" + fix(black.rms));

    // 五条前提守卫，各一条抛（尺寸不符 / 通道数 / 位深 / 半径档反了 / 遍数 ≤0）
    cv::Mat wrongSize(base.cols / 2, base.rows / 2, CV_8UC1, cv::Scalar(255));
    cv::Mat threeChannel(base.size(), CV_8UC3, cv::Scalar(255, 255, 255));
    cv::Mat byteDomain(base.size(), CV_8UC1, cv::Scalar(7));
    c.chk("regions④: mask 尺寸与图不符 ⟹ 抛（不做隐式 resize）",
        throwsStd([&] { (void)dcrMetric(base, wrongSize, kPFull); }));
    c.chk("regions④: 三通道图 ⟹ 抛（本层不替调用方挑通道）",
        throwsStd([&] { (void)dcrMetric(threeChannel, empty, kPFull); }));
    c.chk("regions④: 字节域 CV_8UC1 ⟹ 抛（先到线性域再进来）",
        throwsStd([&] { (void)dcrMetric(byteDomain, empty, kPFull); }));
    c.chk("regions④: rSmall > rBig ⟹ 抛（带通反号，rms 仍为正 = 无声的错）",
        throwsStd([&] { (void)dcrMetric(base, empty, DcrParams{4, 1, 2, 0.02}); }));
    c.chk("regions④: passes ≤ 0 ⟹ 抛（直通档会让 band 恒 0 = 假装「零细节」）",
        throwsStd([&] { (void)dcrMetric(base, empty, DcrParams{1, 4, 0, 0.02}); }));
    c.chk("regions④: 掩膜非 CV_8UC1 ⟹ 抛", throwsStd([&] {
        cv::Mat fmask(base.size(), CV_32FC1, cv::Scalar(1.0));
        (void)blockStdMetric(base, fmask, 32);
    }));
    // NaN 输入不许污染火点列（剔除并计数）
    cv::Mat withNan = base.clone();
    withNan.at<double>(5, 5) = std::numeric_limits<double>::quiet_NaN();
    withNan.at<double>(6, 5) = 20.0;
    const FireflyResult ffNan = fireflyMetric(withNan, empty);
    c.chk("regions④: 图里一枚 NaN ⟹ nonFinite 恰 1 且 max 仍是有限值（不当 0、不传染）",
        ffNan.nonFinite == 1 && ffNan.max == 20.0 && ffNan.overTop == 1,
        "nonFinite=" + fix(static_cast<double>(ffNan.nonFinite), 1) + " max=" + fix(ffNan.max));
}

// ── ⑤ 跨网格与参数生效 ───────────────────────────────────────────────────────────
void checkRegionsGridAndParams(Checker& c)
{
    const cv::Mat base = structureImage(480, 270);
    const cv::Mat empty;
    const DcrResult full = dcrMetric(base, empty, kPFull);
    const DcrResult half = dcrMetric(base, empty, kPHalf);
    const double ratio = full.rms / half.rms;
    // 读数必须**明显不同**：实测比值 **1.4451**（`band` 的下沿从 λ≈4 推到 λ≈2，通带变宽 ⟹
    // rms 涨、med 涨到 1.4176）。线取 1.30：两档若被写成同一组半径，比值恒 1 ⟹ 这条红
    //（任务钦定的「参数没生效」形态）；上限 2.0 再抓一次「档位被写反/写歪」的形态。
    c.chk("regions⑤: (1,4) 与 (1,2) 两套参数的读数明显不同（比值 ∈[1.30,2.0]）",
        ratio > 1.30 && ratio < 2.0,
        "rms 全=" + fix(full.rms) + " 半=" + fix(half.rms) + " 比值=" + fix(ratio));
    c.chk("regions⑤: med 列同样明显不同（比值 ∈[1.20,2.0]）",
        full.med / half.med > 1.20 && full.med / half.med < 2.0,
        "med 全=" + fix(full.med) + " 半=" + fix(half.med) + " 比值=" + fix(full.med / half.med));
    const DcrResult p1 = dcrMetric(base, empty, DcrParams{1, 4, 1, 0.02});
    c.chk("regions⑤: passes 2↔1 换档必须动读数（帐篷核 vs 单盒，通带不同）",
        p1.rms != full.rms && std::fabs(p1.rms / full.rms - 1.0) > 0.05,
        "p1=" + fix(p1.rms) + " p2=" + fix(full.rms));
    // 换带同向（detail.py 的伴生带纪律）：粗一档 `(2,4)` 的衰减方向必须与 `(1,4)` 一致
    const DcrResult c0 = dcrMetric(base, empty, kPCoarse);
    const DcrResult c1 = dcrMetric(boxSmooth(base, 1, 1), empty, kPCoarse);
    const double keepFull = dcrMetric(boxSmooth(base, 1, 1), empty, kPFull).rms / full.rms;
    const double keepCoarse = c1.rms / c0.rms;
    c.chk("regions⑤: 伴生粗一档 (2,4) 的 r=1 衰减方向与 (1,4) 同向（都 <1）",
        keepFull < 1.0 && keepCoarse < 1.0,
        "keep(1,4)=" + fix(keepFull) + " keep(2,4)=" + fix(keepCoarse));
    // 去脉冲档必须真的换了东西：`None` 比中值档更「看得见噪声」，而 λ=3 那一级会被中值吃掉
    const double rmsNone = dcrMetric(base, empty, kPFull, DespikeStage::None).rms;
    const double rmsMed = dcrMetric(base, empty, kPFull, DespikeStage::Median3).rms;
    const double rmsBoth = dcrMetric(base, empty, kPFull, DespikeStage::Median3Then2x2).rms;
    c.chk("regions⑤: 三档去脉冲给出三个不同的数（档位没被写死成一份）",
        rmsNone != rmsMed && rmsMed != rmsBoth && rmsNone != rmsBoth,
        fix(rmsNone) + " / " + fix(rmsMed) + " / " + fix(rmsBoth));
    c.chk("regions⑤: 去脉冲越强（档位越往下）DCR 越低（λ=2、3 那两级确实被钉掉）",
        rmsNone > rmsMed && rmsMed > rmsBoth,
        fix(rmsNone) + " ≥ " + fix(rmsMed) + " ≥ " + fix(rmsBoth));
}

// ── ⑥ objectID ↔ primitive 映射（picking 的 +1 偏移）─────────────────────────────
// 这一条是**真踩过的坑**：`prims[oid]` 把每个像素归到下一个 primitive 的材质上，
// 不报错、不越界（相邻 primitive 多半同材质），只有最后一个 primitive 会露馅成
// `unnamed#<oid>`。所以必须有一条闭式断言把「id = slot+1」钉在纯函数上。
void checkRegionsOidMapping(Checker& c)
{
    std::vector<GlbPrim> prims(3);
    prims[0].index = 0;
    prims[0].material = "Mat_AAA";
    prims[1].index = 1;
    prims[1].material = "Mat_BBB";
    prims[2].index = 2;
    prims[2].material = "Mat_CCC";
    const std::vector<RegionRule> rules{ { "region_a", { "Mat_AAA" } },
        { "region_b", { "Mat_BBB" } } };

    // 4 个像素：0 = 背景；1/2/3 = objectSlot 0/1/2 的 +1 值（slot2 没规则 ⟹ other）
    cv::Mat ids(1, 4, CV_32SC1);
    ids.at<int32_t>(0, 0) = 0;
    ids.at<int32_t>(0, 1) = 1;
    ids.at<int32_t>(0, 2) = 2;
    ids.at<int32_t>(0, 3) = 3;
    const Labeling lab = labelRegions(ids, prims, rules);

    c.chk("regions⑥: oid=1 → prims[0]（Mat_AAA）⟹ region_a，不是 region_b",
        lab.labels.at<uint16_t>(0, 1) == 1,
        "label=" + std::to_string(lab.labels.at<uint16_t>(0, 1)));
    c.chk("regions⑥: oid=2 → prims[1]（Mat_BBB）⟹ region_b，不是 other",
        lab.labels.at<uint16_t>(0, 2) == 2,
        "label=" + std::to_string(lab.labels.at<uint16_t>(0, 2)));
    c.chk("regions⑥: oid=3 → prims[2]（Mat_CCC 无规则）⟹ other",
        lab.labels.at<uint16_t>(0, 3) == 3,
        "label=" + std::to_string(lab.labels.at<uint16_t>(0, 3)));
    c.chk("regions⑥: oid=0 是背景，不进任何区域（标签 = 0）",
        lab.labels.at<uint16_t>(0, 0) == 0);
    c.chk("regions⑥: 三个 id 全在 [1,3] ⟹ idOutOfRange 恰 0（+1 偏移下不再误报）",
        lab.idOutOfRange == 0, "outOfRange=" + std::to_string(lab.idOutOfRange));
    c.chk("regions⑥: 图例像素 = 3（不是 4：背景不计），且 region_a/region_b/other 各 1",
        lab.legend.size() == 3 && lab.legend[0].pixels == 1 && lab.legend[1].pixels == 1
            && lab.legend[2].pixels == 1,
        "legend=" + std::to_string(lab.legend.size()));

    // 越界那一侧：oid = prims.size()+1 必须被记成 out-of-range（而不是悄悄进 other 不报）
    cv::Mat bad(1, 1, CV_32SC1);
    bad.at<int32_t>(0, 0) = 4;
    const Labeling labBad = labelRegions(bad, prims, rules);
    c.chk("regions⑥: oid = prims.size()+1 ⟹ idOutOfRange 恰 1（映射链断的警报还在）",
        labBad.idOutOfRange == 1, "outOfRange=" + std::to_string(labBad.idOutOfRange));
}

}  // namespace

// ── 派生场搬到区域循环之外（`makeDcrField` / `makeBlockStdField` / `toLuma64`）──────
//
// 出表现在是「每帧每档建一次场 + 逐区域只做掩膜内聚合」。这一族的判据不是「新旧差不多」，
// 是**逐位相同**：`dcrMetric` 现在就是「建场 + 聚合一次」的薄壳，所以任何一位分开都说明
// 有人把两条路分成了两份实现（那才是真正的病根，AGENTS 哲学第 1 条）。
// 另有一条**掩膜无关性**：场既然能搬到区域循环外面，前提就是滤波结果与掩膜无关 ——
// 这条用「左半 + 右半按像素数加权合并 == 全屏」来钉（浮点累加序不同，故给 1e-12 相对容差；
// 真表的结论差是 5% 量级，1e-12 足够严）。

void checkRegionsFieldHoist(Checker& c)
{
    const cv::Mat img = addNoise(structureImage(96, 64), 0.05, 7);
    DcrParams p;
    p.rSmall = 1;
    p.rBig = 4;
    cv::Mat left = cv::Mat::zeros(img.size(), CV_8UC1);
    left(cv::Rect(0, 0, img.cols / 2, img.rows)).setTo(255);
    cv::Mat right;
    cv::bitwise_not(left, right);
    const std::vector<cv::Mat> masks = { cv::Mat(), maskCenter(img.size(), 6),
        maskWithHole(img.size(), 8), left, right };
    const DcrField field = makeDcrFieldFromLuma(img, p);
    const BlockStdField blocks = makeBlockStdField(img, 32);
    const cv::Mat luma64 = toLuma64(img);
    bool dcrSame = true;
    bool blockSame = true;
    bool ffSame = true;
    for (const auto& m : masks) {
        const DcrResult a = dcrFromField(field, m);
        const DcrResult b = dcrMetric(img, m, p);
        dcrSame = dcrSame && a.rms == b.rms && a.med == b.med && a.maskPx == b.maskPx;
        const BlockStdResult x = blockStdFromField(blocks, m);
        const BlockStdResult y = blockStdMetric(img, m, 32);
        blockSame = blockSame && x.mean == y.mean && x.p99 == y.p99 && x.max == y.max
            && x.blocks == y.blocks;
        const FireflyResult f1 = fireflyOnLuma64(luma64, m);
        const FireflyResult f2 = fireflyMetric(img, m);
        ffSame = ffSame && f1.p999 == f2.p999 && f1.max == f2.max && f1.samples == f2.samples
            && f1.over1 == f2.over1 && f1.over4 == f2.over4 && f1.nonFinite == f2.nonFinite;
    }
    c.chk("场路径 == 老入口（DCR 的 rms/med/maskPx 五张掩膜全部逐位相同）", dcrSame);
    c.chk("场路径 == 老入口（块 std 的 mean/p99/max/blocks 五张掩膜全部逐位相同）", blockSame);
    c.chk("场路径 == 老入口（火点 p999/max/#>1/#>4/nonFinite 五张掩膜全部逐位相同）", ffSame);
    // 掩膜无关性：左半 + 右半（不重叠、并起来 = 全屏）**按定义合并**必须落在同一条带通上。
    // 合并要用 `rms = sqrt(mean band²) / (|mean base| + EPS)` 的两端：分子 `sqrt(mean band²)`
    // 由各块的 `rms × (|mean base| + EPS)` 还原后按像素数加权，分母同理（两块 mean base 加权）。
    // 谁要是让滤波吃掩膜（把带通做成「掩膜内自己算一遍」），这条会在**百分位**上分开 ——
    // 而上面那三条逐位断言照样绿（它们共用同一份实现，抓不到这类错）。
    const DcrResult all = dcrFromField(field, cv::Mat());
    const DcrResult l = dcrFromField(field, left);
    const DcrResult r = dcrFromField(field, right);
    const double nL = static_cast<double>(l.maskPx);
    const double nR = static_cast<double>(r.maskPx);
    const double mL = std::fabs(cv::mean(field.hi, left)[0]);
    const double mR = std::fabs(cv::mean(field.hi, right)[0]);
    const double numL = l.rms * (mL + kDcrEps);
    const double numR = r.rms * (mR + kDcrEps);
    const double merged = std::sqrt((nL * numL * numL + nR * numR * numR) / (nL + nR))
        / ((nL * mL + nR * mR) / (nL + nR) + kDcrEps);
    c.chk("滤波与掩膜无关（左半 + 右半按定义合并的带通 rms == 全屏 rms，≤1e-12 相对）⟹ 场**能**"
          "搬到区域循环外面；把带通改成「掩膜内自己算一遍」就会在百分位上分开",
        std::abs(merged - all.rms) <= 1e-12 * std::max(1.0, all.rms),
        std::to_string(merged) + " vs " + std::to_string(all.rms));
    c.chk("两条腿的掩膜不重叠且并起来 = 全屏（maskPx 相加 == 全屏 maskPx）——上一条合并算式的前提",
        l.maskPx + r.maskPx == all.maskPx && all.maskPx == static_cast<int64_t>(img.total()),
        std::to_string(l.maskPx) + "+" + std::to_string(r.maskPx) + " vs "
            + std::to_string(all.maskPx));
    c.chk("非法参数在建场时就响（半径 ≤0 / rSmall > rBig 都不许撑到第一个区域才抛）",
        throwsStd([&] { DcrParams bad; bad.rSmall = 0; bad.rBig = 4;
                         (void)makeDcrFieldFromLuma(img, bad); })
            && throwsStd([&] { DcrParams bad; bad.rSmall = 4; bad.rBig = 1;
                         (void)makeDcrFieldFromLuma(img, bad); }));
}

void checkRegionsAll(Checker& c)
{
    checkRegionsAnchorKnownBlur(c);
    checkRegionsNoiseInsensitive(c);
    checkRegionsDeterministic(c);
    checkRegionsUnmeasurable(c);
    checkRegionsGridAndParams(c);
    checkRegionsOidMapping(c);
    // `regions --capture` / `--labels` 新增的三层：`raw_view` / `region_bands` / `region_table`
    // 的闭式自检（含与 OpenCV half 解码的全量对拍），以及 `--motion dolly` 那条动态腿
    // （`selftest_region_motion.cpp`）。先例 = 同族的 `checkRtgiDollyAll` 由
    // `checkRtgiMotionAll` 调用：`cmdSelftest` 已正好 120 代码行上限，再加一条就出界。
    checkRegionGeomAll(c);
    checkRegionTableAll(c);
    checkRegionMotionAll(c);
    checkRegionCropsAll(c);  // 画法本体（上一批的差分图被用户否掉，此后画法也要有机器判据）
    // 采集名单装配（静态腿与 motion 腿共用那一层）：洞 1 / 洞 2 的判据全在这里，
    // 不靠起引擎撞 404（那种判据永远成不了常驻判据）。
    checkCaptureAttachmentsAll(c);
    checkRegionsFieldHoist(c);
}

}  // namespace Knodax::imgqa
