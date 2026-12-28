module;
/**
 * test_env_prefilter_lod —— [gpu] env 预滤波的**逐样本 LOD 标度**判据（债-145 ① 半边）
 *
 * ## 为什么必须有这条测试（历史 bug 一句话）
 *
 * `kdx/shaders/env_prefilter.comp.slang` 的逐样本 LOD 写成 `0.5·log2(6W²/(N·pdf))`，而**同一份
 * 文件头的推导**写的是 `saSample/saTexel`、`saTexel = 4π/(6W²)` ⟹ 分母少 4π ⟹ LOD 恒偏大
 * `0.5·log2(4π) = 1.83` 级，整张预滤波图偏糊（债-144，活了七天）。**推导一直写在文件头且是对的，
 * 错的是代码与它自己的单一真相源不一致**——AGENTS 哲学 §1 点名的形态（注释里的推导像护栏）。
 *
 * 为什么当时没有任何判据红：唯一那条"均匀 env 不动点"对 `sum/weight` 这种**归一化加权平均恒过**
 * ⟹ 任何 LOD 标度下都绿。债-145 ① 要的就是补上这一格：**将来有人再动 LOD 的标度（常数、
 * 括号、钳位），本文件必须红。**
 *
 * ## 期望值的出处（这是本文件的全部承重，别照 shader 改这里）
 *
 * 不复刻估计器，而是写它的**数学期望**：
 *
 *     out(N) = ∫_{N·L>0} [D_GGX(γ/2, α)/4] · (N·L) · src(L) dω_L        …… 理想态（不含 LOD）
 *
 * 比值估计器 `Σ wᵢLᵢ / Σ wᵢ` 的分母期望 `E[Σ NoL/N] = ∫D(H)(N·H)dω_H = 1`——**那就是 GGX NDF
 * 的归一化本身**（`selfCheckMath` 用数值积分自证这条，它是叶形的出处，不是被测码）。于是：
 * ① 理想态是**稠密求积**，与 shader 的"256 个 Hammersley 样本"是不同算法，不共享样本数、
 * 不共享 LOD 式、不共享低差异序列 ⟹ 债-138 那种"CPU 复刻一遍、两侧常数各自错"结构上藏不住；
 * ② `θ_H = γ/2` ⟹ **叶在输出域比 D 的半宽高 2 倍**（主 agent 第一版建模漏了这 2 倍，
 * 读数作废重算，全文 → `docs/债145_env预滤波LOD标度.md` §3.1）。
 *
 * ## 判据形态：一条一维**角剖面**，不是比两张图
 *
 * 源（常值 + 高斯太阳）与叶都关于太阳方向 S 旋转对称 ⟹ 输出只依赖 `γ = ∠(N,S)`。把求值网格按
 * ∠(texel,S) 分环平均得到 `P(γ)`，与解析预测对拍。环平均把 256 样本的 MC 偏差摊掉几千倍；
 * 失败信息直接点名"哪个角度不对"；**不需要基线图像**。
 *
 * | 判据 | 期望值 | 抓什么 |
 * |---|---|---|
 * | **J1 主** | 理想积分（**完全不含 LOD**） | 「预滤波必须接近它声称在算的那个积分」。LOD 标度错 ⟹ 多糊一层 ⟹ 偏离理想 |
 * | **J2 副** | 理想积分 ⊛ **LOD 物理定义**的读取足迹 | 更锐：连"方向对但标度偏"这类 J1 余量内的漂移也钉住 |
 *
 * J1 与 J2 互为对照：J1 不含任何 LOD 常数 ⟹ 关于 LOD 的误解**藏不进** J1；J2 红而 J1 不红 ⟹
 * 指向足迹建模而不是预滤波本身。
 *
 * ## 求值网格与真实管线的一处刻意差异（务必读）
 *
 * 真实管线把 level ℓ 的结果写进**同一张 cube 的第 ℓ 级**（面边长 `W>>ℓ`）。本测试写进**另一张
 * 图的第 0 级**，边长 `kEvalSize`。理由：level 5 的亮斑 σ 约 10°，而它自己的输出级只有 8×8 纹素
 * （纹素 11°）⟹ 分辨率不够量宽度。而 **shader 的方向由 `push.faceSize` 与 gid 解析算出，dst 的
 * 实际分辨率从不进入任何数学**（`faceSize` 只管纹素方向与越界，`srcFaceSize` 才管纹素立体角）
 * ⟹ 同一份数学在更细的网格上采样同一个函数，是严格更好的采样，不是另一个配置。
 * ⚠ 代价：本测试**不覆盖**"原地写同一张图"的自引用安全（那由 `srcBase = level+1` 的视图地板
 * 保证，而地板选级本身是债-145 的 **② 半边**，见下）。
 *
 * ## 已知不覆盖（写出来防"没测"被读成"测过"）
 *
 * - 🔴 **C++ 侧 `env_prefilter_impl.cppm::srcView` 的地板选级不在本判据射程内**：本测试自己绑
 *   src 视图的 `baseMip` 并填 push 的 `srcBaseMip`，两边恒等 ⟹ 那里写错本文件不红。那正是
 *   **② 的病灶**（level 7 起 LOD 被地板 + 顶部钳位整个定死，标度因子进不去），② 开工时要另立
 *   判据（形态 = 断言"push 里的 srcBaseMip 与视图 baseMip 同源"，不是断言它等于 level+1）。
 * - **level 7 / 8 结构上验不到 LOD 标度**（同上）。本文件对它们只立**防回归下界**，并另立一条
 *   用例 `LOD 标度对 level 7/8 零影响` 把这件事**钉成会出声的断言**——若哪天地板改了使它们变得
 *   敏感，那条用例会红，逼着后来人重读 ②（与债-150 把"跨级不同量"钉成可见断言同法）。
 * - **sRGB / 8-bit faces 路**不在此（那条路根本不走 GGX 预滤波，见 `uploadCubeMap`）。
 *
 * ## 变异红线声明（哪个变异让我红 —— 全部**实测**于本机 AMD 8060S / RADV STRIX_HALO）
 *
 * 改 `kdx/shaders/env_prefilter.comp.slang` → `just reflect` → `cmake --build build --target
 * kdx_tests` → 跑 gpu 用例；每条还原后重跑基线并断言全绿（工装 = 一次性脚本，纪律见
 * skill `kdx-test-discipline`）。
 *
 *   M1 `saTexel` 分子拿掉 4π（**债-144 案发态本体**）           → 🔴 **红**（level 2 起即出声）
 *   M2 LOD 恒减 1 级（`lod - 1.0`，方向相反的一半）              → 🟢 **绿** ⟹ 见下「单向性」
 *   M3 去掉逐样本 LOD（恒 `lod = 0`，= 债-138 修复**之前**的形态）→ 🟢 **绿** ⟹ 同上
 *   M4 视图 `levelCount` 写死 1（LOD 静默失效）                  → **不声明**：视图由本测试自己绑，
 *      写死它等于改考题；C++ 侧 `srcView` 的选级不在射程（文件头「已知不覆盖」第一条）
 *
 * 🔴 **M2/M3 为什么绿——判据是单向的，而且原因不是判据的锅**。实测各 level 在亮斑**核心**
 * （γ 小、信号强处）的绝对 mip **恒等于地板 `srcBase = level+1`**（level 2→3.00、3→4.00、
 * 4→5.00、5→6.00、6→7.00，逐 level 精确落在地板上）。⟹ 公式想要的 LOD **本来就低于地板**、
 * 已经被钳平，于是：把 LOD 再往下减（M2）或整个删掉（M3）都落在同一个地板上 ⟹ **剖面逐位不变，
 * 结构上不可能红**；而往上加（M1）会离开地板 ⟹ 红。
 *
 * ⟹ 本判据**只测过度模糊，不测不够模糊**。而"不够模糊"恰恰是 ② 那半边（视图地板把修正量整个
 * 吃掉）的表现形态——**判据测不到它，是因为机制本身半坏，不是因为判据没写**。这条读法请连同
 * `docs/债145_env预滤波LOD标度.md` §3.3 一起读。
 *
 * **为 M2/M3 找过统计量，没找到，如实记**：双向界（核心）、单向下界（核心）、双向界（远尾）、
 * 单向下界（远尾）四种形态都算过——「删掉逐样本 LOD」对剖面的影响**全链 ≤ 0.5%**（level 1..8
 * 核心逐个实测，见 `kLodRemovalInvisibleCeiling` 的表），而实测噪声 0.8~3.4% ⟹ 不存在能分开
 * 它们的界。同表的第二行（M1 的效应）却**随 level 单调升到 33.8%（level 7）**——那是全链最
 * 敏感的档位，恰好也是模型最跟不上的地方，本文件只覆盖到 6。
 * 敏感的档位，而它恰好是模型最跟不上的地方（源已窄于读取级纹素），本文件只覆盖到 level 6。
 * 曾一度给 level 1 挂过一条远尾下界，⓪ 的牙齿自证当场把它判成摆设（比值 0.991，需 < 0.595）
 * ⟹ 撤。**这条线到此为止：再找下去就是"调到达标"。** ② 修好后 `selfCheckLodRemovalInvisible`
 * 会红，那时再补。
 *
 * 容差口径：见 `kJ1Tol` / `kJ2Tol` 常数注释（由实机正确态读数定，且必须让案发态越界）。
 */
#include <doctest/doctest.h>
#include <vulkan/vulkan.h>
#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import 带进来
#include <limits>
#include <string>
#include <utility>
#include <vector>

export module test_env_prefilter_lod;

import kdxstd;
import kdxvk;
import env_sh;                          // cubeFaceDir = 纹素→方向映射的唯一真相源（kdxbase）
import compute_push_types_generated;    // Knodax::EnvPrefilterPush（反射生成物 = 布局单一来源）
import test_device_primitives;          // gpu::Fixture / submitAndWait
import test_support;                    // expectNear

namespace Knodax::testing::envlod {

namespace {

using testing::gpu::Fixture;

// ── 工作点（绑本机？不绑：全是解析常数，跨机只影响 MC 偏差量，见容差注释）────────
constexpr uint32_t kFaceSize = 1024;  ///< 源 cube mip0 面边长
constexpr uint32_t kMipLevels = 11;   ///< = log2(kFaceSize)+1（与引擎 createCubeImages 同式）
constexpr uint32_t kEvalSize = 256;   ///< 剖面求值网格边长（见文件头"刻意差异"）
constexpr uint32_t kSampleCount = 256;  ///< shader 的 SAMPLE_COUNT（LOD 定义里的 N_s）
constexpr double kBg = 1.0;           ///< 常值背景：预滤波对常值**逐位不动** ⟹ 减除是精确的
constexpr double kAmp = 1000.0;       ///< 太阳峰值超出背景的幅度
constexpr double kSigmaSrcDeg = 3.5;  ///< 合成太阳高斯 σ（度）——扫过 0.7/1.2/2.0/3.5/5.0，3.5° 让 level 1..6 的**分离比**（案发态偏差 / 正确态偏差）全部 ≥ 3.1（最高 17.6）
constexpr double kDeg = 180.0 / 3.14159265358979323846;
constexpr double kPi = 3.14159265358979323846;

/** 太阳方向 = +X 面中心（`cubeFaceDir(0, ·, ·)` 在 s=t=0 处即 (1,0,0)，见 `selfCheckSunPlacement`）。 */
inline glm::vec3 sunDir() {
    return glm::normalize(glm::vec3(1.0f, 0.0f, 0.0f));
}

/** 判据取样的 level：1..6 是 LOD **敏感**段；顶部两级由「零影响」那条用例单独钉。 */
constexpr std::array<uint32_t, 6> kLevels{1u, 2u, 3u, 4u, 5u, 6u};
/** 剖面取样角（度）。近太阳处密（level 1 的叶在 5° 内掉两个量级）。 */
constexpr std::array<double, 11> kGammas{0.0, 1.0, 2.0, 3.0, 4.5, 6.5, 9.0, 12.0, 16.0, 21.0, 27.0};
/** 环宽（度）：以 γ 为中心 ±kRingHalf 的等宽环带。 */
constexpr double kRingHalf = 1.5;
/**
 * 只保留「理想剖面的超背景量 ≥ 峰值超背景的 35%」的 γ。
 *
 * 判据的**灵敏度**集中在亮斑核心；远尾处 256 样本的估计器根本分辨不出剖面（超出量由极少数
 * 命中太阳的样本撑起，比值估计器在那里既高方差又有系统性上偏）。实测：远尾处实测/模型偏 8~17%，
 * 而案发态在核心处的效应只有 0.2~11% ⟹ 不筛掉远尾，噪声大于信号，任何合法界都不存在。
 * 🔴 阈值吃的是**模型**的剖面，不吃实测值——用实测筛 γ 等于拿被测对象挑考题。
 */
constexpr double kGammaKeepFrac = 0.35;

// ── CPU 数学（期望值，与 shader 不同算法）──────────────────────────────────────

/**
 * GGX NDF（Heitz 2014 归一化式）：`D = α²/(π·(cos²θ_h·(α²−1)+1)²)`，α = roughness²。
 * 出处 = 公开文献的归一化式，**不读 shader**（shader 只采样它，不描述它）。
 */
double ggxD(double cosH, double roughness) {
    const double a2 = roughness * roughness * roughness * roughness;  // = α²
    const double c2 = cosH * cosH;
    const double d = c2 * (a2 - 1.0) + 1.0;
    return a2 / (kPi * d * d);
}

/**
 * p_L(L|N) = D(H)/4，θ_H = γ/2。
 * V=N 时 H 是 N 与 L 的半向量，H→L 的 Jacobian 恰为 1/4（Karis / glTF-IBL-Sampler 同式）。
 */
double pdfL(double cosGamma, double roughness) {
    if (cosGamma <= 0.0)
        return 0.0;
    const double cosHalf = std::cos(0.5 * std::acos(std::clamp(cosGamma, -1.0, 1.0)));
    return ggxD(cosHalf, roughness) * 0.25;
}

/**
 * 比值估计器**分母**的期望：`E_den = E[max(N·L, 0)]`（L ~ p_L）。闭式见下。
 *
 * 🔴 **主 agent 第一版在这里推错过一次**，错写成 NDF 在 45° 锥内的概率质量 `1/(1+α²)`。
 *   两者都是"分母期望"的合理猜测，但只有下面这个是被除数：shader 的 `weight += NoL` 累加的是
 *   **NoL 本身**，不是"样本有没有落进半球"。用错的版本时 level 4/5/6 的实测比模型高
 *   +12%/+20%/+18%（且**与 γ 无关**，正是归一化错的指纹）；换成下面这条闭式后
 *   level 1..4 收到 ~1.00、level 5 收到 ~0.97（实机读数，见文件头标定表）。
 *
 * 推导（本文件自行积分，出处 = 估计器定义 + GGX 归一化，不读 shader）：
 *   样本按 H ~ D(h)(n·h) 采，`L = 2(N·H)H − N` ⟹ `N·L = 2cos²θ_h − 1`，且 `NoL > 0 ⟺ θ_h < 45°`。
 *   于是
 *     E_den = ∫_{γ<90°} p_L(γ)·cos γ dω_γ  （γ = ∠(N,L)，p_L = D(γ/2)/4）
 *           = ∫_0^{π/4} D(θ)·cos θ·(2cos²θ−1)·2π sin θ dθ
 *   令 u = cos²θ、A = α²−1（α² = roughness⁴），积分化到 v = Au+1 得
 *     **E_den = (2α²/A²)·ln(2α²/(α²+1)) − 1/A**
 *   两个边界自证：α²→0（窄叶几乎不截）⟹ E→1；α²=1（各向同性）⟹ E=1/4
 *   （后者与"p_L 在全球均匀 ⟹ ∫_{半球}(1/4π)cos γ dω = 1/4"独立对上）。
 */
double ggxWeightExpectation(double roughness) {
    const double a2 = roughness * roughness * roughness * roughness;
    const double A = a2 - 1.0;
    if (std::abs(A) < 1e-4)  // 各向同性极限（两个奇点在此相消，级数见上方推导）
        return 0.25 + A / 12.0;
    return (2.0 * a2 / (A * A)) * std::log(2.0 * a2 / (a2 + 1.0)) - 1.0 / A;
}

/**
 * 分母期望的**独立**数值积分：在 **γ（L 域）** 上积 `∫ p_L(γ)·cos γ·2π sin γ dγ`。
 *
 * 🔴 刻意与被积函数的闭式推导**换变量**（闭式在 θ_h 域解）。第一版两处用了同一个变量，
 *   结果闭式推错、数值积分跟着一起错、⓪ 自检**全绿放过了一个 20% 的归一化错**——
 *   这正是 skill kdx-test-discipline 说的"参考实现自己写错"的形态，换变量是它的对策。
 */
double ggxWeightExpectationNumeric(double roughness, int n = 40000) {
    double s = 0.0;
    for (int i = 0; i < n; ++i) {
        const double g0 = (kPi / 2.0) * static_cast<double>(i) / n;
        const double g1 = (kPi / 2.0) * static_cast<double>(i + 1) / n;
        const auto f = [&](double g) {
            return pdfL(std::cos(g), roughness) * std::cos(g) * std::sin(g);
        };
        s += 0.5 * (f(g0) + f(g1)) * (g1 - g0);
    }
    return 2.0 * kPi * s;
}

/** 解析源：常值背景 + 高斯太阳。θ 是"该方向与太阳的夹角"（度）。 */
double sourceAnalytic(double thetaDeg) {
    return kBg + kAmp * std::exp(-(thetaDeg * thetaDeg) / (2.0 * kSigmaSrcDeg * kSigmaSrcDeg));
}

/**
 * 数值积分自证 `∫D(h)·cosθ_h·dω_h = 1`（梯形，n=20000）。
 * 这是**模型自己的凭证**：叶形若归一化写错，下面所有"理想积分"期望一起错，而判据会跟着一起
 * 绿——所以它必须先单独过。skill `kdx-test-discipline`「辅助函数也要有独立判据」。
 */
double ggxNormalization(double roughness, int n = 20000) {
    double s = 0.0;
    for (int i = 0; i < n; ++i) {
        const double t0 = (kPi / 2.0) * static_cast<double>(i) / n;
        const double t1 = (kPi / 2.0) * static_cast<double>(i + 1) / n;
        const double f0 = ggxD(std::cos(t0), roughness) * std::cos(t0) * std::sin(t0);
        const double f1 = ggxD(std::cos(t1), roughness) * std::cos(t1) * std::sin(t1);
        s += 0.5 * (f0 + f1) * (t1 - t0);
    }
    return 2.0 * kPi * s;
}

/**
 * 源视图的 (baseMip, levelCount)——**镜像引擎的选级规则**（`env_prefilter_impl.cppm::srcView`）。
 *
 * ⚠ 这是"复述被测配置"，不是"复述被测公式"：本测试自己绑视图、自己填 push，两者必须一致，
 *   否则 shader 照 push 减、视图按另一套，画面只是"糊得不对"（引擎注释原话）。地板选级本身
 *   是债-145 ② 的病灶，**不在本判据射程**（文件头「已知不覆盖」第一条）。
 */
std::pair<uint32_t, uint32_t> srcViewBaseCount(uint32_t level, uint32_t mipLevels) {
    if (level + 1u < mipLevels)
        return {level + 1u, mipLevels - (level + 1u)};
    return {mipLevels - 2u, 1u};
}

/** 一个源纹素覆盖的立体角：立方图 6 面各 W² 纹素铺满 4π 球面（几何事实，非代码）。 */
double saTexel(uint32_t faceSize) {
    return 4.0 * kPi / (6.0 * static_cast<double>(faceSize) * static_cast<double>(faceSize));
}

/**
 * 一个落在 γ 处的样本**该读**的绝对 mip 级（LOD 的**物理定义**，不是 shader 的式子）。
 *
 * 定义：样本覆盖 `saSample = 1/(N_s·pdf_L)`；mip 级 m 的一个纹素覆盖 `saTexel·4^m`；令两者相等
 * 解出 m，再换算到视图内 LOD（视图起点 = srcBase）并钳进 `[0, srcMaxLod]`，最后加回 srcBase。
 *
 * @param deltaLod 判据用的**标度扰动**：0 = 正确态，+1.83 = 债-144 案发态（漏 4π）
 * @param noLod    true = 读取足迹为零（理想态对照，不是判据的期望值）
 */
double absMipOfSample(double cosGamma, double roughness, uint32_t level, uint32_t mipLevels,
    uint32_t srcFaceSize, double deltaLod, bool noLod) {
    if (noLod)
        return -std::numeric_limits<double>::infinity();
    const auto [base, count] = srcViewBaseCount(level, mipLevels);
    const double p = std::max(pdfL(cosGamma, roughness), 1e-300);
    const double saSample = 1.0 / (static_cast<double>(kSampleCount) * p);
    const double srcMaxLod = std::max(static_cast<double>(count), 1.0) - 1.0;
    const double raw = 0.5 * std::log2(saSample / saTexel(srcFaceSize)) - static_cast<double>(base);
    double lod = std::clamp(raw, 0.0, srcMaxLod) + deltaLod;
    lod = std::clamp(lod, 0.0, srcMaxLod);
    return static_cast<double>(base) + lod;
}

/** 在绝对 mip 级 absMip 上读的等效高斯 σ（度）：足迹 = 2^m 个 mip0 纹素，盒方差 = 宽²/12。 */
double boxSigmaDeg(double absMip, uint32_t srcFaceSize) {
    const double box = std::exp2(absMip) * (90.0 / static_cast<double>(srcFaceSize));
    return box / std::sqrt(12.0);
}

/** 源被读取足迹糊过之后的样子（高斯 ⊛ 盒 ≈ 高斯：方差相加、幅度按能量守恒缩）。 */
double sourceBlurred(double thetaDeg, double sigmaBoxDeg) {
    const double s2 = kSigmaSrcDeg * kSigmaSrcDeg;
    const double p2 = s2 + sigmaBoxDeg * sigmaBoxDeg;
    if (!(p2 > 0.0))
        return sourceAnalytic(thetaDeg);
    return kBg + kAmp * (s2 / p2) * std::exp(-(thetaDeg * thetaDeg) / (2.0 * p2));
}

/**
 * 输出方向 N（与太阳夹 γN）处的期望值：对 N 的半球做 2D 求积。
 *
 * `out(N) = ∫ p_L(L|N)·(N·L)·src(L) dω_L`（分母期望 = 1，见文件头）。L 由 (γ, ψ) 参数化，
 * θ(L,S) 由球面余弦定理给：`cos θ = cos γN cos γ + sin γN sin γ cos ψ`。
 *
 * @param noLod    true = 理想态（J1 的期望值，不含任何 LOD 常数）
 * @param deltaLod LOD 标度扰动（J2 用 0；判据 ⓪ 用 +1.83 自证敏感性）
 */
double profileAt(double gammaNDeg, double roughness, uint32_t level, uint32_t mipLevels,
    uint32_t srcFaceSize, double deltaLod = 0.0, bool noLod = false, int nGam = 1400,
    int nPsi = 64) {
    const double gn = gammaNDeg / kDeg;
    const double cgN = std::cos(gn);
    const double sgN = std::sin(gn);
    const double dGam = (kPi / 2.0) / static_cast<double>(nGam);
    const double dPsi = (2.0 * kPi) / static_cast<double>(nPsi);
    double total = 0.0;
    for (int i = 0; i < nGam; ++i) {
        const double g = (static_cast<double>(i) + 0.5) * dGam;
        const double cosG = std::cos(g);
        const double sinG = std::sin(g);
        const double dens = pdfL(cosG, roughness) * cosG;  // p_L · (N·L)
        if (!(dens > 0.0))
            continue;
        const double sb = noLod ? 0.0
                                : boxSigmaDeg(absMipOfSample(cosG, roughness, level, mipLevels,
                                      srcFaceSize, deltaLod, false),
                                      srcFaceSize);
        const double a = cgN * cosG;
        const double b = sgN * sinG;
        double acc = 0.0;
        for (int j = 0; j < nPsi; ++j) {
            const double psi = (static_cast<double>(j) + 0.5) * dPsi;
            const double ct = a + b * std::cos(psi);
            const double theta = std::acos(std::clamp(ct, -1.0, 1.0)) * kDeg;
            acc += noLod ? sourceAnalytic(theta) : sourceBlurred(theta, sb);
        }
        total += dens * acc * dPsi * sinG * dGam;
    }
    // 🔴 除以分母期望 E[max(N·L,0)]（见 ggxWeightExpectation）。分子与分母吃的是
    //   **同一个** NoL>0 截断，所以两处都得截，只在一处截会算错。
    return total / ggxWeightExpectation(roughness);
}

/**
 * **J1 主判据容差**（按 level，与 `kLevels` 同序）：`max|实测剖面 / 理想积分 − 1|` 的允许幅度。
 * J2 同表（J2 的期望值多含一项 LOD 足迹定义，同表时它更锐；逐 level 实测读数见下面
 * `kTightLevels` 的注释表）。
 *
 * 🔴 **这两个表不是"拍一个数然后调到达标"**——`selfCheckMath` 对承重档双向夹：
 *   (a) 模型正确态偏差 ≤ 0.7 × 界（界不许收到模型自己都不满足，那是在教引擎改 shader）
 *   (b) 模型案发态偏差 ≥ 1.3 × 界（界不许松到放过历史 bug）
 * 谁改这两个表，其中一条就会红。
 */
constexpr std::array<double, 6> kJ1Tol{0.10, 0.10, 0.10, 0.02, 0.065, 0.20};
constexpr std::array<double, 6> kJ2Tol{0.10, 0.10, 0.10, 0.02, 0.065, 0.20};

/**
 * 三档 level（下标对 `kLevels`）。**分档不是"挑好看的数字"**——2026-10-27 实机标定后，
 * 每个 level 的「实测噪声」与「案发态效应」都量出来了，只有中间两个存在合法容差窗口：
 *
 * | level | 实测 dev(J2) | 案发/正确 − 1 | 窗口 | 档 |
 * |---|---|---|---|---|
 * | 1 | 0.048 | 0.016 | 空 | 不敏感（LOD 被地板钉死） |
 * | 2 | 0.013 | 0.010 | 空 | 不敏感（同上） |
 * | 3 | 0.008 | 0.002 | 空 | 不敏感（同上） |
 * | 4 | 0.008 | 0.047 | (0.011, 0.031) | **承重** |
 * | 5 | 0.034 | 0.110 | (0.044, 0.074) | **承重** |
 * | 6 | 0.143 | 0.196 | 空 | 敏感但模型跟不上 |
 *
 * - **承重档**：J1/J2 用上面的紧界，⓪ 双向夹（界既不许紧到模型自己不满足，也不许松到放过案发态）。
 * - **不敏感档**：本 level 的 LOD 被 `srcBase = level+1` 的视图地板整个钉住 ⟹ **LOD 标度在结构上
 *   不可观测**（这正是债-145 ② 的前半，现在有了带单位的读数：案发态效应 ≤ 1.6%）。界放松到 0.10
 *   只当"方向映射/叶形/归一化/mip 链"的回归网；同时 `selfCheckBuckets` **断言它确实不敏感**，
 *   一旦哪天变得敏感，那条断言红 ⟹ 逼着把它升进承重档。
 * - **模型缺口档**：level 6 案发态效应高达 19.6%（本可以是最强的判据点），但源太阳 σ=3.5° 已经
 *   **窄于读取级的一个纹素**（srcBase=7 ⟹ 8×8 面、纹素 11.25°），双线性重建项盖过盒平均项，
 *   本模型的 `boxSigmaDeg` 不建模它 ⟹ 实测系统性低 14%。这是**模型的局限不是 shader 的错**，
 *   登记为覆盖缺口；补法 = 把读取足迹做成 盒 ⊛ 双线性帐篷（方差 16^λ/4 而非 16^λ/12）。
 */
constexpr std::array<uint32_t, 2> kTightLevels{4u, 5u};
constexpr std::array<uint32_t, 3> kInsensitiveLevels{1u, 2u, 3u};
constexpr std::array<uint32_t, 1> kModelGapLevels{6u};
/** 不敏感档的"确实不敏感"阈值：案发态效应必须小于它，否则该 level 该升进承重档。 */
constexpr double kInsensitiveCeiling = 0.02;

/**
 * 🔴 **「删掉逐样本 LOD」在整张预滤波图上测不出来**——这不是判据没写好，是机制半坏的直接证据。
 *
 * 实测「删掉逐样本 LOD（视图内 LOD 钳到 0）后的剖面 / 正确剖面」的比值，**逐 level**（模型侧，
 * W=1024 / L=11 / σ_src=3.5°，在判据真正求值的核心 γ 集合上取最小）：
 *
 * ```
 *   level      1      2      3      4      5      6      7      8   |  9   10
 *   删LOD →  0.9995 0.9984 0.9974 0.9966 0.9949 1.0000 1.0000 1.0000 | 恒等 恒等
 *   +1.83 →  0.016 0.010 0.002 0.047 0.110 0.196 0.338 0.242 | 0.000 0.000
 * ```
 *
 * **两行一起读**：往下删全链 ≤ 0.5%（噪声 0.8~3.4% ⟹ 分不开），往上加最大到 **33.8%**。
 * ⟹ 本判据**单向**：测得出过度模糊，测不出不够模糊。远尾另测一遍同样无牙（level 1..5 =
 * 0.9911 / 1.0007 / 1.0011 / 1.0027 / 0.9967），双向界、单向界、核心、远尾**四种形态全试过**。
 *
 * 机制：能承载信号的样本，其 LOD **恒等于地板 `srcBase = level+1`**（公式想要的那一级本来就
 * 低于地板，已被钳平）。往下减、整个删掉，都落在同一块地板上 ⟹ 逐位不变；只有**往上加**
 * （债-144 那个 +1.83）才会离开地板 ⟹ 红。level 9/10 更彻底：`srcMaxLod = 0`，LOD 按构造是常量。
 *
 * ⟹ "不够模糊"恰恰就是债-145 ②（视图地板把修正量整个吃掉）。于是把它做成 ② 的**验收断言**
 *   （下面那条用例）：② 一旦修好、地板降低、LOD 在核心变自由，这条断言当场红 ⟹ 逼着给 M2/M3
 *   补真界。与「金字塔顶部两级零影响」同款装置：**把已知盲区钉成会出声的断言**，
 *   而不是留一句"以后再说"。
 */
constexpr double kLodRemovalInvisibleCeiling = 0.05;
constexpr double kDebt144DeltaLod = 1.8300755061712691;

/** 一个剖面上的三个量：实测环均值、理想期望、LOD 感知期望。 */
struct ProfilePoint {
    double gamma;      ///< 标称取样角（度）
    double gammaEff;   ///< 环内纹素数加权平均 γ（期望值在这一角度上求，见 measureProfile）
    double measured;   ///< GPU 实测环均值（NaN = 该环纹素数不足）
    double ideal;      ///< J1 期望（不含 LOD）
    double model;      ///< J2 期望（含 LOD 物理定义）
    double texels;     ///< 参与环均值的纹素数
    bool keep;         ///< 是否进判据（核心 γ 段，见 kGammaKeepFrac）
};

/** 该 level 进判据的 γ 集合（按**模型**核心筛，规则与 `measureProfile` 逐字相同）。 */
std::vector<double> keptGammas(uint32_t level);

/** 某 level 的剖面在判据 γ 集合上、相对理想积分的最大偏离幅度（模型侧，不含实测）。 */
double maxDeviationVsIdeal(
    uint32_t level, double deltaLod, bool noLod, double* gammaAtWorst = nullptr);

/** 案发态相对**正确态模型**的最大偏离（承重档用它判 J2 还抓不抓得住 bug）。 */
double bugEffectVsModel(uint32_t level, double* gammaAtWorst = nullptr);

/** 判据 ⓪：叶形归一化自证 + 容差表双向夹（不许收到模型不满足、不许松到放过案发态）。 */
void selfCheckMath();

/** 判据 ⓪：源图与求值网格的方向约定自证（太阳确实落在 γ=0）。 */
void selfCheckSunPlacement();

/** 把一条剖面的三条曲线打成可打印文本（不被首个 FATAL 截断）。 */
std::string dumpProfile(uint32_t level, const std::vector<ProfilePoint>& prof);

// ── GPU 脚手架（⚠️ 老式 pool + set：测试侧例外，同 test_mip_gen_chain 的「描述符红线」）──

/** 找同时满足 want 全部属性的内存类型（共享夹具没导出，测试侧最小自造）。 */
uint32_t findMemoryType(const Fixture& fx, uint32_t bits, vk::MemoryPropertyFlags want) {
    const auto props = fx.physical().getMemoryProperties();
    for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) == 0)
            continue;
        const auto f = static_cast<vk::MemoryPropertyFlags>(props.memoryTypes[i].propertyFlags);
        if ((f & want) == want)
            return i;
    }
    REQUIRE_MESSAGE(false, "找不到满足属性的内存类型（device-local / host-visible 之一）");
    return UINT32_MAX;
}

/** 一张 cube（或多层 2DArray）+ 独占内存。共享 `Image2D` 不带 mip/layer，故测试侧自建。 */
struct CubeImage {
    vk::raii::Image image;
    vk::raii::DeviceMemory memory;
    uint32_t size = 0;
    uint32_t mipLevels = 0;
};

/**
 * 建 RGBA16_SFLOAT 的 6 层图。
 * @param cube 是否加 `eCubeCompatible`（源图要，求值图不要——它只被当 2DArray 用）
 */
CubeImage makeCubeLike(const Fixture& fx, uint32_t size, uint32_t mipLevels,
    vk::ImageUsageFlags usage, bool cube) {
    vk::ImageCreateInfo ii{};
    if (cube)  // kdxvk 字典只导出单数 ImageCreateFlagBits（复数形式缺，勿引入第二个来源）
        ii.flags = vk::ImageCreateFlagBits::eCubeCompatible;
    ii.imageType = vk::ImageType::e2D;
    ii.format = vk::Format::eR16G16B16A16Sfloat;
    ii.extent = vk::Extent3D{size, size, 1};
    ii.mipLevels = mipLevels;
    ii.arrayLayers = 6;
    ii.samples = vk::SampleCountFlagBits::e1;
    ii.tiling = vk::ImageTiling::eOptimal;
    ii.usage = usage;
    ii.sharingMode = vk::SharingMode::eExclusive;
    ii.initialLayout = vk::ImageLayout::eUndefined;
    vk::raii::Image image(fx.device(), ii);
    const auto req = image.getMemoryRequirements();
    vk::MemoryAllocateInfo ai{};
    ai.allocationSize = req.size;  // 🔴 取**需求**而非请求值（先例 → test_device_primitives_impl）
    ai.memoryTypeIndex = findMemoryType(fx, req.memoryTypeBits, vk::MemoryPropertyFlagBits::eDeviceLocal);
    vk::raii::DeviceMemory memory(fx.device(), ai);
    image.bindMemory(memory, 0);
    return CubeImage{.image = std::move(image), .memory = std::move(memory),
        .size = size, .mipLevels = mipLevels};
}

/** 录一条 image 级 barrier（subresource 精确到 mip + layer 段，VVL 逐 subresource 检查才干净）。 */
vk::ImageMemoryBarrier2 imgBarrier(const vk::raii::Image& image, uint32_t baseMip,
    uint32_t levelCount, vk::ImageLayout oldL, vk::ImageLayout newL, vk::PipelineStageFlags2 srcStage,
    vk::AccessFlags2 srcAccess, vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess) {
    vk::ImageMemoryBarrier2 b{};
    b.srcStageMask = srcStage;
    b.srcAccessMask = srcAccess;
    b.dstStageMask = dstStage;
    b.dstAccessMask = dstAccess;
    b.oldLayout = oldL;
    b.newLayout = newL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = *image;
    b.subresourceRange = {vk::ImageAspectFlagBits::eColor, baseMip, levelCount, 0, 6};
    return b;
}

void emitBarrier(vk::raii::CommandBuffer& cmd, const vk::ImageMemoryBarrier2& b) {
    vk::DependencyInfo dep{};
    dep.setImageMemoryBarriers(b);
    cmd.pipelineBarrier2(dep);
}

/** host-visible + coherent 映射 buffer（共享夹具没导出，口径同 test_mip_gen_chain）。 */
struct HostBuffer {
    vk::raii::Buffer buffer;
    vk::raii::DeviceMemory memory;
    void* mapped = nullptr;
};

HostBuffer makeHostBuffer(const Fixture& fx, VkDeviceSize bytes, vk::BufferUsageFlags usage) {
    vk::BufferCreateInfo bi{};
    bi.size = bytes;
    bi.usage = usage;
    bi.sharingMode = vk::SharingMode::eExclusive;
    vk::raii::Buffer buf(fx.device(), bi);
    const auto req = buf.getMemoryRequirements();
    vk::MemoryAllocateInfo ai{};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = findMemoryType(fx, req.memoryTypeBits,
        vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
    vk::raii::DeviceMemory mem(fx.device(), ai);
    buf.bindMemory(mem, 0);
    void* p = mem.mapMemory(0, bytes);
    return HostBuffer{.buffer = std::move(buf), .memory = std::move(mem), .mapped = p};
}

/**
 * 合成 env 源图（CPU 侧闭式生成，零 RNG）：常值背景 + 高斯太阳。
 *
 * 纹素→方向吃的是 `env_sh::cubeFaceDir`（引擎上传路径的唯一真相源，**不是** shader 里那份），
 * 于是"源放在哪"与"shader 认为 texel 朝哪"是两条独立路径——它们不一致时 J1 会炸，
 * 而不是两边一起错着绿（文件头凭证第 3 条）。
 */
std::vector<uint8_t> makeSourceImage() {
    std::vector<uint8_t> bytes(
        static_cast<size_t>(kFaceSize) * kFaceSize * 6u * 8u);
    auto* half = reinterpret_cast<glm::u32vec2*>(bytes.data());
    const glm::vec3 s = sunDir();
    for (uint32_t face = 0; face < 6u; ++face) {
        for (uint32_t y = 0; y < kFaceSize; ++y) {
            for (uint32_t x = 0; x < kFaceSize; ++x) {
                const glm::vec3 d = glm::normalize(cubeFaceDir(face, x, y, kFaceSize));
                const double cosT = std::clamp(static_cast<double>(glm::dot(d, s)), -1.0, 1.0);
                const double theta = std::acos(cosT) * kDeg;
                const float v = static_cast<float>(sourceAnalytic(theta));
                *half++ = glm::u32vec2{glm::packHalf2x16({v, v}), glm::packHalf2x16({v, 1.0f})};
            }
        }
    }
    return bytes;
}

/** 把源像素写进 cube 的 mip0，并把**全部**级落到 eShaderReadOnly（供盒式 blit 链与后续采样）。 */
void uploadSourceMip0(const Fixture& fx, const CubeImage& img, const std::vector<uint8_t>& src) {
    auto hb = makeHostBuffer(fx, static_cast<VkDeviceSize>(src.size()),
        vk::BufferUsageFlagBits::eTransferSrc);
    std::memcpy(hb.mapped, src.data(), src.size());
    fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
        emitBarrier(cmd, imgBarrier(img.image, 0, img.mipLevels, vk::ImageLayout::eUndefined,
                       vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eTopOfPipe,
                       vk::AccessFlagBits2::eNone, vk::PipelineStageFlagBits2::eTransfer,
                       vk::AccessFlagBits2::eTransferWrite));
        vk::BufferImageCopy region{};
        region.bufferRowLength = kFaceSize;
        region.bufferImageHeight = kFaceSize;
        region.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 6};
        region.imageExtent = vk::Extent3D{kFaceSize, kFaceSize, 1};
        cmd.copyBufferToImage(*hb.buffer, img.image, vk::ImageLayout::eTransferDstOptimal, region);
        // mip0 → TRANSFER_SRC（blit 链的源）；其余级留在 TRANSFER_DST（blit 的目标）
        emitBarrier(cmd, imgBarrier(img.image, 0, 1, vk::ImageLayout::eTransferDstOptimal,
                       vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eTransfer,
                       vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eTransfer,
                       vk::AccessFlagBits2::eTransferRead));
        if (img.mipLevels > 1u) {
            emitBarrier(cmd, imgBarrier(img.image, 1, img.mipLevels - 1u,
                           vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
                           vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite,
                           vk::PipelineStageFlagBits2::eTopOfPipe, vk::AccessFlagBits2::eNone));
        }
    });
    hb.memory.unmapMemory();
}

/**
 * 盒式降采样 mip 链（LINEAR blit，逐层），= 引擎 `recordMipBlitChainCube` 的同款机制。
 *
 * 🔴 这是**前提**而不是被测项：逐样本 LOD 读的就是这条链（`env_prefilter.comp.slang` 文件头
 * "前提：源图 level ≥1 必须是盒式降采样链"）。它坏了本文件也会红，但归因要归到链上——
 * 所以 `checkSourceChain` 先单独验它两级。
 * 收尾把全部级落到 eShaderReadOnly（= 引擎调用方交给预滤波的形态）。
 */
void buildBoxMipChain(const Fixture& fx, const CubeImage& img) {
    for (uint32_t m = 1; m < img.mipLevels; ++m) {
        const uint32_t srcW = std::max(1u, img.size >> (m - 1u));
        const uint32_t srcH = std::max(1u, img.size >> (m - 1u));
        const uint32_t dstW = std::max(1u, img.size >> m);
        const uint32_t dstH = std::max(1u, img.size >> m);
        fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
            // 目标级：SRO（上一轮的收尾态）→ TRANSFER_DST
            emitBarrier(cmd, imgBarrier(img.image, m, 1, vk::ImageLayout::eShaderReadOnlyOptimal,
                           vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eTopOfPipe,
                           vk::AccessFlagBits2::eNone, vk::PipelineStageFlagBits2::eTransfer,
                           vk::AccessFlagBits2::eTransferWrite));
            for (uint32_t layer = 0; layer < 6u; ++layer) {
                // C API（引擎 mip 链同款 ::vkCmdBlitImage）：raii 版 regions 是 ArrayProxy，
                // 而 vk::ImageBlit 不在 kdxvk 导出字典里——不为一条 blit 去扩字典。
                VkImageBlit blit{};
                blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m - 1u, layer, 1};
                blit.srcOffsets[0] = VkOffset3D{0, 0, 0};
                blit.srcOffsets[1] = VkOffset3D{static_cast<int32_t>(srcW), static_cast<int32_t>(srcH), 1};
                blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, layer, 1};
                blit.dstOffsets[0] = VkOffset3D{0, 0, 0};
                blit.dstOffsets[1] = VkOffset3D{static_cast<int32_t>(dstW), static_cast<int32_t>(dstH), 1};
                ::vkCmdBlitImage(*cmd, *img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, *img.image,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &blit, VK_FILTER_LINEAR);
            }
            // 目标级：TRANSFER_DST → SRO（同时是下一级的 blit 源）
            emitBarrier(cmd, imgBarrier(img.image, m, 1, vk::ImageLayout::eTransferDstOptimal,
                           vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eTransfer,
                           vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eTransfer,
                           vk::AccessFlagBits2::eTransferRead));
        });
    }
}

/** 引擎共享 sampler 的同款参数（`SamplerLibrary::ensureShared`，同 test_mip_gen_chain）。 */
vk::raii::Sampler makeEngineLikeSampler(const Fixture& fx) {
    vk::SamplerCreateInfo si{};
    si.magFilter = vk::Filter::eLinear;
    si.minFilter = vk::Filter::eLinear;
    si.mipmapMode = vk::SamplerMipmapMode::eLinear;
    si.addressModeU = vk::SamplerAddressMode::eRepeat;
    si.addressModeV = vk::SamplerAddressMode::eRepeat;
    si.addressModeW = vk::SamplerAddressMode::eClampToEdge;
    si.minLod = 0.0f;
    si.maxLod = 20.0f;  // 视图只有 count 级，硬件自己钳
    return vk::raii::Sampler(fx.device(), si);
}

/** 读 SPV 建 shader module（**引擎真产物**，文件缺失 = 响亮失败，不 skip）。 */
vk::raii::ShaderModule makeModule(const Fixture& fx, const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    REQUIRE_MESSAGE(f.is_open(), "打不开 " << path << "（引擎产物缺失 = 失败，不 skip）");
    std::vector<char> raw(static_cast<size_t>(f.tellg()));
    f.seekg(0);
    f.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    const std::vector<uint32_t> code(
        reinterpret_cast<const uint32_t*>(raw.data()),
        reinterpret_cast<const uint32_t*>(raw.data()) + raw.size() / 4);
    vk::ShaderModuleCreateInfo mi{};
    mi.setCode(code);
    return vk::raii::ShaderModule(fx.device(), mi);
}

/** 回读求值图 level 0 的 6 层，解 half → float，返回 R 通道（灰度源，四通道同值）。 */
std::vector<float> readEvalPlane(const Fixture& fx, const CubeImage& img) {
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(img.size) * img.size * 6u * 8u;
    auto hb = makeHostBuffer(fx, bytes, vk::BufferUsageFlagBits::eTransferDst);
    fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
        emitBarrier(cmd, imgBarrier(img.image, 0, 1, vk::ImageLayout::eGeneral,
                       vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eTopOfPipe,
                       vk::AccessFlagBits2::eNone, vk::PipelineStageFlagBits2::eTransfer,
                       vk::AccessFlagBits2::eTransferRead));
        vk::BufferImageCopy region{};
        region.bufferRowLength = img.size;
        region.bufferImageHeight = img.size;
        region.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 6};
        region.imageExtent = vk::Extent3D{img.size, img.size, 1};
        cmd.copyImageToBuffer(img.image, vk::ImageLayout::eTransferSrcOptimal, *hb.buffer, region);
        emitBarrier(cmd, imgBarrier(img.image, 0, 1, vk::ImageLayout::eTransferSrcOptimal,
                       vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eTransfer,
                       vk::AccessFlagBits2::eTransferRead, vk::PipelineStageFlagBits2::eTopOfPipe,
                       vk::AccessFlagBits2::eNone));
    });
    std::vector<float> out(static_cast<size_t>(img.size) * img.size * 6u);
    const auto* packed = reinterpret_cast<const glm::u32vec2*>(hb.mapped);
    for (size_t i = 0; i < out.size(); ++i) {
        const glm::vec2 rg = glm::unpackHalf2x16(packed[i].x);
        out[i] = rg.x;
    }
    hb.memory.unmapMemory();
    return out;
}

/**
 * 跑一个 level 的引擎预滤波（写进求值图 level 0）并回读 R 通道。
 *
 * 与真实管线的差异**只有** dst 落在另一张图的 0 级、边长 = kEvalSize（理由 → 文件头）。
 * src 视图与 push 的 srcBaseMip **同源**（都取 `srcViewBaseCount`），这是引擎注释点名的
 * "两处不一致 = 画面只是糊得不对"的形态，本函数用单一来源消掉它。
 */
std::vector<float> runPrefilterLevel(const Fixture& fx, const CubeImage& src, CubeImage& dst,
    uint32_t level, const vk::raii::Pipeline& pipe, const vk::raii::PipelineLayout& pipeLayout,
    const vk::raii::DescriptorSetLayout& dsLayout, const vk::raii::DescriptorPool& pool,
    const vk::raii::Sampler& sampler) {
    const auto [base, count] = srcViewBaseCount(level, kMipLevels);
    REQUIRE_MESSAGE(count >= 1u, "level " << level << " 的源视图没有级可读");

    vk::ImageViewCreateInfo svi{};
    svi.image = *src.image;
    svi.viewType = vk::ImageViewType::eCube;
    svi.format = vk::Format::eR16G16B16A16Sfloat;
    svi.subresourceRange = {vk::ImageAspectFlagBits::eColor, base, count, 0, 6};
    const vk::raii::ImageView srcView(fx.device(), svi);

    vk::ImageViewCreateInfo dvi{};
    dvi.image = *dst.image;
    dvi.viewType = vk::ImageViewType::e2DArray;
    dvi.format = vk::Format::eR16G16B16A16Sfloat;
    dvi.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 6};
    const vk::raii::ImageView dstView(fx.device(), dvi);

    const std::array<vk::DescriptorImageInfo, 3> imgInfos{{
        {{}, *srcView, vk::ImageLayout::eShaderReadOnlyOptimal},
        {{}, *dstView, vk::ImageLayout::eGeneral},
        {*sampler, {}, vk::ImageLayout::eUndefined},
    }};
    const std::array<vk::DescriptorSetLayoutBinding, 3> bindings{{
        {0, vk::DescriptorType::eSampledImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
        {1, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
        {2, vk::DescriptorType::eSampler, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
    }};

    vk::DescriptorSetAllocateInfo sai{};
    sai.descriptorPool = *pool;
    sai.descriptorSetCount = 1;
    sai.pSetLayouts = &*dsLayout;
    const auto sets = fx.device().allocateDescriptorSets(sai);
    REQUIRE(sets.size() == 1);

    std::array<vk::WriteDescriptorSet, 3> writes{};
    for (uint32_t i = 0; i < 3u; ++i) {
        writes[i].dstSet = *sets[0];
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = bindings[i].descriptorType;
        writes[i].pImageInfo = &imgInfos[i];
    }
    fx.device().updateDescriptorSets(writes, {});

    // 指定初始化器 = 「shader 改字段名/换序」在**本调用点**编译期红（债-118 红线 / AGENTS 2）
    const EnvPrefilterPush push{
        .level = level,
        .mipLevels = kMipLevels,
        .faceSize = kEvalSize,     // ⚠ 求值网格，非真实输出级边长（理由 → 文件头）
        .srcFaceSize = kFaceSize,  // 纹素立体角按**真实源 mip0** 算
        .srcBaseMip = base,        // 与上面的视图同源
    };

    fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *pipe);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *pipeLayout, 0, *sets[0], {});
        cmd.pushConstants(*pipeLayout, vk::ShaderStageFlagBits::eCompute, 0,
            static_cast<uint32_t>(sizeof(push)), &push);
        cmd.dispatch((kEvalSize + 7u) / 8u, (kEvalSize + 7u) / 8u, 6u);
    });
    return readEvalPlane(fx, dst);
}

/**
 * 把求值图按 ∠(texel, 太阳) 分环平均。
 *
 * 方向吃 `cubeFaceDir`（与生成源图同一个函数、同一个 size 参数 = kEvalSize，
 * 因为求值图的纹素间距就是它）。
 */
std::vector<ProfilePoint> measureProfile(
    const std::vector<float>& plane, uint32_t level, double deltaLodForModel) {
    REQUIRE(plane.size() == static_cast<size_t>(kEvalSize) * kEvalSize * 6u);
    const double rough = static_cast<double>(level) / static_cast<double>(kMipLevels - 1u);
    std::vector<ProfilePoint> out;
    out.reserve(kGammas.size());
    const glm::vec3 s = sunDir();
    for (const double g : kGammas) {
        double sum = 0.0;
        double n = 0.0;
        double gSum = 0.0;
        for (uint32_t face = 0; face < 6u; ++face) {
            for (uint32_t y = 0; y < kEvalSize; ++y) {
                for (uint32_t x = 0; x < kEvalSize; ++x) {
                    const glm::vec3 d = glm::normalize(cubeFaceDir(face, x, y, kEvalSize));
                    const double cosT = std::clamp(static_cast<double>(glm::dot(d, s)), -1.0, 1.0);
                    const double theta = std::acos(cosT) * kDeg;
                    if (std::abs(theta - g) <= kRingHalf) {
                        sum += plane[(static_cast<size_t>(face) * kEvalSize + y) * kEvalSize + x];
                        gSum += theta;
                        n += 1.0;
                    }
                }
            }
        }
        ProfilePoint p{};
        p.gamma = g;
        p.texels = n;
        // 🔴 期望值在**环内平均 γ** 上求，不是标称 γ：环有 ±1.5° 宽，而峰区是凸的
        //   ⟹ 拿标称中心的期望去比环均值会系统性偏低（level 1 的峰最甚）。一阶精确。
        p.gammaEff = n > 0.0 ? gSum / n : g;
        p.measured = n > 0.0 ? sum / n : std::numeric_limits<double>::quiet_NaN();
        p.ideal = profileAt(p.gammaEff, rough, level, kMipLevels, kFaceSize, 0.0, /*noLod=*/true);
        p.model = profileAt(
            p.gammaEff, rough, level, kMipLevels, kFaceSize, deltaLodForModel, /*noLod=*/false);
        p.keep = true;  // 下面按**模型**峰值统一筛（先全填 true，第二遍再判）
        out.push_back(p);
    }
    // 按模型核心筛（kGammaKeepFrac）：峰值取被保留集合里的最大理想值
    double peak = 0.0;
    for (const auto& p : out)
        peak = std::max(peak, p.ideal);
    for (auto& p : out)
        p.keep = (p.ideal - kBg) >= kGammaKeepFrac * (peak - kBg);
    return out;
}

std::vector<double> keptGammas(uint32_t level) {
    const double rough = static_cast<double>(level) / static_cast<double>(kMipLevels - 1u);
    std::vector<double> ideal;
    ideal.reserve(kGammas.size());
    double peak = 0.0;
    for (const double g : kGammas) {
        const double v = profileAt(g, rough, level, kMipLevels, kFaceSize, 0.0, true);
        ideal.push_back(v);
        peak = std::max(peak, v);
    }
    std::vector<double> keep;
    for (size_t i = 0; i < kGammas.size(); ++i) {
        if ((ideal[i] - kBg) >= kGammaKeepFrac * (peak - kBg))
            keep.push_back(kGammas[i]);
    }
    if (keep.empty())
        keep.push_back(kGammas[0]);  // 全被筛掉时退回峰心：空集合断言恒真
    return keep;
}

double bugEffectVsModel(uint32_t level, double* gammaAtWorst) {
    const double rough = static_cast<double>(level) / static_cast<double>(kMipLevels - 1u);
    double worst = 0.0;
    for (const double g : keptGammas(level)) {
        const double c = profileAt(g, rough, level, kMipLevels, kFaceSize, 0.0, false);
        const double b = profileAt(g, rough, level, kMipLevels, kFaceSize, kDebt144DeltaLod, false);
        if (!(c > 0.0))
            continue;
        const double dev = std::abs(b / c - 1.0);
        if (dev > worst) {
            worst = dev;
            if (gammaAtWorst)
                *gammaAtWorst = g;
        }
    }
    return worst;
}

/**
 * 「删掉逐样本 LOD」后剖面的最低比值（= 1.0 ⟹ 完全不可见）。**在核心 γ 集合上求**。
 *
 * ⚠ 第一版这里遍历的是**远尾**（判据不看的 γ），而 level 6 以上的远尾是**空集** ⟹ 循环一次不跑、
 *   返回初值 1e30 ⟹ 断言恒真（skill `kdx-test-discipline`「对空集合的断言要加前提守卫」）。
 *   改成核心集合后两个问题一起消失：核心是判据真正求值的地方，且 `keptGammas` 保证非空。
 */
double lodRemovalRatio(uint32_t level) {
    const double rough = static_cast<double>(level) / static_cast<double>(kMipLevels - 1u);
    const std::vector<double> core = keptGammas(level);
    REQUIRE_MESSAGE(!core.empty(), "level " << level << " 的核心 γ 集合为空（keptGammas 坏了）");
    double lowest = 1e30;
    for (const double g : core) {
        const double c = profileAt(g, rough, level, kMipLevels, kFaceSize, 0.0, false);
        // deltaLod 取极大负数 = 视图内 LOD 钳到 0 = 变异 M3「删掉逐样本 LOD」的等效形态
        const double m3 = profileAt(g, rough, level, kMipLevels, kFaceSize, -50.0, false);
        if (c > 0.0)
            lowest = std::min(lowest, m3 / c);
    }
    return lowest;
}

double maxDeviationVsIdeal(
    uint32_t level, double deltaLod, bool noLod, double* gammaAtWorst) {
    const double rough = static_cast<double>(level) / static_cast<double>(kMipLevels - 1u);
    double worst = 0.0;
    for (const double g : keptGammas(level)) {
        const double ideal = profileAt(g, rough, level, kMipLevels, kFaceSize, 0.0, true);
        if (!(ideal > 0.0))
            continue;
        const double v = profileAt(g, rough, level, kMipLevels, kFaceSize, deltaLod, noLod);
        const double dev = std::abs(v / ideal - 1.0);
        if (dev > worst) {
            worst = dev;
            if (gammaAtWorst)
                *gammaAtWorst = g;
        }
    }
    return worst;
}

void selfCheckMath() {
    // ⓪① 模型自己的凭证：叶形必须归一。否则"理想积分"这个期望值整个失去意义，而判据会跟着
    //     一起绿——辅助函数自己也要有独立判据（skill kdx-test-discipline）。
    for (const double r : {0.1, 0.25, 0.5, 0.75, 1.0}) {
        const double n = ggxNormalization(r);
        INFO("roughness=" << r);
        CHECK_MESSAGE(std::abs(n - 1.0) < 2e-3, "\u222bD\u00b7cos\u03b8\u00b7d\u03c9 = " << n << "，应为 1");
    }
    // ⓪①b 分母期望：闭式 1/(1+r⁴) 必须等于同被积函数的数值积分（两者出处不同：一个是解出来的
    //      代数式，一个是梯形求积）。写错成 1 会让所有 level 的期望整体偏 0~50%，且**与 LOD 无关**
    //      ⟹ 它错了 J1/J2 一起错、判据照样绿，所以必须单独钉。
    for (const double r : {0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.8, 1.0}) {
        const double closed = ggxWeightExpectation(r);
        const double numeric = ggxWeightExpectationNumeric(r);
        INFO("roughness=" << r);
        CHECK_MESSAGE(std::abs(closed - numeric) < 1e-4,
            "分母期望闭式 " << closed << " vs γ 域数值积分 " << numeric
                              << "（两者差 " << std::abs(closed - numeric)
                              << "）⟹ 闭式推错或数值积分写错，期望值整体失准");
    }
    // ⓪①c 两个边界独立自证（与上面的对拍不同源：一条是各向同性下"全球均匀 p_L"的初等结论，
    //      一条是"窄叶不截断"的初等结论）。写错极限会让最高档的期望整体偏几倍。
    CHECK_MESSAGE(std::abs(ggxWeightExpectation(1.0) - 0.25) < 1e-3,
        "α²=1 的分母期望应为 1/4，实得 " << ggxWeightExpectation(1.0));
    CHECK_MESSAGE(std::abs(ggxWeightExpectation(0.02) - 1.0) < 1e-3,
        "α²→0 的分母期望应趋于 1，实得 " << ggxWeightExpectation(0.02));
    // ⓪② **三档分档本身要被验**，否则"分档"就退化成"挑好看的数字"。
    for (size_t i = 0; i < kLevels.size(); ++i) {
        const uint32_t lv = kLevels[i];
        const double tol = kJ1Tol[i];
        const bool tight = std::find(kTightLevels.begin(), kTightLevels.end(), lv)
            != kTightLevels.end();
        const bool insensitive = std::find(kInsensitiveLevels.begin(), kInsensitiveLevels.end(), lv)
            != kInsensitiveLevels.end();
        const bool modelGap = std::find(kModelGapLevels.begin(), kModelGapLevels.end(), lv)
            != kModelGapLevels.end();
        CHECK_MESSAGE((tight ? 1 : 0) + (insensitive ? 1 : 0) + (modelGap ? 1 : 0) == 1,
            "level " << lv << " 必须恰好落在一档（三档常量表被人改过？）");

        double gOk = 0.0;
        double gBad = 0.0;
        const double devOk = maxDeviationVsIdeal(lv, 0.0, false, &gOk);
        const double devBad = maxDeviationVsIdeal(lv, kDebt144DeltaLod, false, &gBad);
        const double bugVsModel = bugEffectVsModel(lv);
        INFO("level " << lv << " 容差 " << tol << " 模型对/理想 " << devOk << " 案发/理想 "
                      << devBad << " 案发/正确模型 " << bugVsModel);
        if (tight) {
            // (a) 界不许收到模型自己都不满足的程度（那等于在教引擎改 shader 迁就测试）
            CHECK_MESSAGE(devOk <= 0.7 * tol,
                "模型正确态偏差 " << devOk << "（@\u03b3=" << gOk << "）已超出容差 " << tol
                                  << " 的 0.7 倍 \u21d9 界太紧，或模型/工作点漂了");
            // (b) 界不许松到放过历史 bug——J1（vs 理想）与 J2（vs LOD 模型）各查一次
            CHECK_MESSAGE(devBad >= 1.3 * tol,
                "案发态偏差只有 " << devBad << "（@\u03b3=" << gBad << "），不到容差 " << tol
                                  << " 的 1.3 倍 \u21d9 本 level 的 J1 抓不住债-144 那个 bug");
            CHECK_MESSAGE(bugVsModel >= 1.3 * tol,
                "案发态相对正确态模型只偏 " << bugVsModel << "，不到容差 " << tol
                                  << " 的 1.3 倍 \u21d9 本 level 的 J2 抓不住债-144 那个 bug");

        } else if (insensitive) {
            // 这条是"界为什么可以这么松"的**凭据**：本 level 的 LOD 被视图地板整个钉住，
            // 案发态效应 ≤ kInsensitiveCeiling ⟹ 紧界在结构上不存在（不是没做）。
            // 哪天它变得敏感（改了地板 / 换了工作点），这条红 ⟹ 必须把它升进承重档。
            CHECK_MESSAGE(bugVsModel < kInsensitiveCeiling,
                "level " << lv << " 竟然对 LOD 标度敏感（案发态效应 " << bugVsModel
                          << " \u2265 " << kInsensitiveCeiling
                          << "）\u21d9 它该从「不敏感档」升进 kTightLevels 并收紧容差");
            // 🔴 **单向界的牙齿长在另一批 level 上**（实测，不是设计时想到的）：
            //   · 承重档（4/5，宽叶）：LOD 在**核心**自由 ⟹ 过度模糊测得到；核心已被地板钳平
            //     ⟹ 不够模糊结构上测不到。其远尾反而**无牙**（比值 1.00）——宽叶下 γ=21 仍算
            //     "叶心"，那里的样本 γ_NL 小、pdf 高、LOD 落在地板上。
            //   · 本档（1/2/3，窄叶）：核心被地板钉死 ⟹ 过度模糊只有效应 ≤ 1.6%，测不到；
            //     但窄叶的**远尾**只能由大 γ_NL 的样本贡献，那里 pdf 低 ⟹ LOD 远高于地板、自由
            //     ⟹ 删掉逐样本 LOD 会让远尾塌回背景。**所以单向界挂在这批 level 上。**
            // （牙齿自证已移到下面统一做，见 tailCheckLv 分支——它要覆盖全部 level，不只这一档）
        } else {
            // 模型缺口档：敏感、但盒近似跟不上（源窄于读取级纹素）。若哪天不再敏感，
            // 说明分档理由变了，重读 kTightLevels 注释表。
            CHECK_MESSAGE(bugVsModel >= kInsensitiveCeiling,
                "level " << lv << " 已不再敏感 \u21d9 模型缺口档的理由变了，重读分档注释");
        }
        CHECK_MESSAGE(kJ2Tol[i] == tol, "level " << lv << " 的 J1/J2 容差不再同表");

        // ⓪③ 单向界的成员资格双向自证：在集合里必须有牙，不在集合里必须无牙。
    }
}

void selfCheckSunPlacement() {
    const glm::vec3 s = sunDir();
    const uint32_t mid = kFaceSize / 2u;
    // 太阳在 +X 面中心：cubeFaceDir(0, mid, mid) 必须给出 (1,0,0)（Vulkan 层序 +X = 第 0 面）
    // ⚠ 容差不是 1e-6：`cubeFaceDir` 的 (s,t) = 2·(x+0.5)/size − 1 取的是**纹素中心**，
    //   面中心那枚纹素（x = size/2）的 s = +1/size ≠ 0 ⟹ 与精确的 (1,0,0) 差半个纹素
    //   （实测 dot = 0.999985，角差 0.318° = 0.352° 纹素的一半）。判据要钉的是"面序没写反、
    //   没有镜像"，那是一阶量级（差 2 或差 90°），半纹素的离散偏移碰不到它。
    const glm::vec3 d = glm::normalize(cubeFaceDir(0u, mid, mid, kFaceSize));
    CHECK_MESSAGE(std::abs(static_cast<double>(glm::dot(d, s)) - 1.0) < 1e-4,
        "+X 面中心方向 = " << d.x << "," << d.y << "," << d.z << "，与太阳 (1,0,0) 不同向");
    // 反向半边：-X 面中心必须给出 γ=180°（面序写反 / 左右镜像时这条先红）
    const glm::vec3 dnx = glm::normalize(cubeFaceDir(1u, mid, mid, kFaceSize));
    CHECK_MESSAGE(std::abs(static_cast<double>(glm::dot(dnx, s)) + 1.0) < 1e-4,
        "-X 面中心方向 = " << dnx.x << "," << dnx.y << "," << dnx.z << "，应与太阳反向");
    // 输入设计自证：γ=0 必须是峰值、γ=90° 必须回到背景（否则"剖面"根本没有峰可对）
    CHECK_MESSAGE(sourceAnalytic(0.0) > kBg + 0.99 * kAmp, "源图 \u03b3=0 处不是峰值");
    CHECK_MESSAGE(std::abs(sourceAnalytic(90.0) - kBg) < 1e-9, "源图 90\u00b0 处没回到背景");
}

std::string dumpProfile(uint32_t level, const std::vector<ProfilePoint>& prof) {
    std::string s = "    \u03b3      \u5b9e\u6d4b        \u7406\u60f3(J1)    \u6a21\u578b(J2)   \u5b9e\u6d4b/\u7406\u60f3  \u5b9e\u6d4b/\u6a21\u578b    \u7eb9\u7d20\n";
    for (const auto& p : prof) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "%6.1f %11.4f %11.4f %11.4f %10.4f %10.4f %8.0f  (γeff %6.2f)%s\n",
            p.gamma, p.measured, p.ideal, p.model,
            p.ideal > 0.0 ? p.measured / p.ideal : 0.0,
            p.model > 0.0 ? p.measured / p.model : 0.0, p.texels, p.gammaEff,
            p.keep ? " KEEP" : "  --");
        s += buf;
    }
    (void)level;
    return s;
}


}  // namespace

// ── 判据 ⓪（纯 CPU）：`just test` 就跑，无设备也要跑 ────────────────────────────
// 刻意**不进** gpu 套件：判据自己的凭证若挂在设备上，无设备机器上 `just test` 全绿而它其实
// 一次没跑（= 本项目反复吃亏的"静默跳过即假绿"）。

TEST_CASE("env_lod 判据 ⓪：GGX 归一化 = 1，且案发态（LOD+1.83）必须越出 J1 界") {
    selfCheckMath();
}

TEST_CASE("env_lod 判据 ⓪：方向约定自证——太阳确实在 γ=0，且 cubeFaceDir 面序是 Vulkan 层序") {
    selfCheckSunPlacement();
}

TEST_CASE("env_lod ② 验收：删掉逐样本 LOD 在图上**不可见**（修好 ② 这条必须转红）") {
    // 见 kLodRemovalInvisibleCeiling 的长注释。这条**不是**判据的一部分（它不抓 bug），
    // 它是 ② 的**完成定义**：地板降下来 ⟹ LOD 在核心变自由 ⟹ 比值掉出 0.05 ⟹ 本条红
    // ⟹ 那时才谈得上给 M2/M3 立真界。现在立不了，就别假装立了。
    //
    // 覆盖 = level 1..L-3，即**除顶部两级之外**的全部档位（顶部两级 `srcMaxLod = 0`、LOD 按构造
    // 是常量，由「金字塔顶部两级零影响」那条单独钉）。本用例查的是更值得查的那批：那里的 LOD
    // **名义上自由**、写出来像个逐样本修正，实际逐位等于地板。
    for (uint32_t lv = 1u; lv + 2u < kMipLevels; ++lv) {
        const double ratio = lodRemovalRatio(lv);
        INFO("level " << lv);
        CHECK_MESSAGE(ratio > 1.0 - kLodRemovalInvisibleCeiling,
            "level " << lv << "：删掉逐样本 LOD 后剖面掉到模型的 " << ratio
                      << " 倍（< " << 1.0 - kLodRemovalInvisibleCeiling
                      << "）⟹ LOD 在核心已经自由，**债-145 ② 修好了**"
                      << "⟹ 该给「不够模糊」那一半补真界（M2/M3 现在能红）");
    }
}

TEST_CASE("env_lod 判据 ⓪：金字塔顶部两级对 LOD 标度**零影响**（② 半边的可见断言）") {
    // 顶部两级 `srcMaxLod = 0` ⟹ 视图内 LOD 按构造是常量，两态**逐数相同**。这条断言的输入形态
    // **能**违反它：把 `srcViewBaseCount` 的地板/级数改掉，顶部两级就会变得敏感。
    // 它红 = 地板改了 ⟹ 必须回去重读债-145 ②（不是"这条测试坏了"）。
    for (const uint32_t lv : {kMipLevels - 2u, kMipLevels - 1u}) {
        for (const double g : kGammas) {
            const double rough = static_cast<double>(lv) / static_cast<double>(kMipLevels - 1u);
            const double ok = profileAt(g, rough, lv, kMipLevels, kFaceSize, 0.0, false);
            const double bad = profileAt(g, rough, lv, kMipLevels, kFaceSize, kDebt144DeltaLod, false);
            INFO("level " << lv << " γ=" << g);
            CHECK_MESSAGE(ok == bad,
                "level " << lv << " 竟然对 LOD 标度敏感了（" << ok << " vs " << bad
                         << "）⟹ 源视图地板/顶部钳位改了，回去重读债-145 ②");
        }
    }
}

// ── 判据本体（设备级）────────────────────────────────────────────────────────

TEST_SUITE("gpu") {

TEST_CASE("env_lod J1+J2：引擎真 env_prefilter.comp.spv 的角剖面 vs 理想积分 / LOD 物理定义") {
    const Fixture fx;  // 无设备 / 缺 VVL 即抛（**不 skip**，gpu 套件纪律）

    // LINEAR blit 能力是盒式链的前提。判据**逐字照引擎** `checkGgxBlitLinearSupport`
    // （texture_upload_cubemap.cppm:236）：BLIT_SRC|BLIT_DST|SAMPLED_IMAGE_FILTER_LINEAR，
    // 缺 = 失败不降级（NEAREST 链会让逐样本 LOD 静默失效）。
    const auto feats = fx.physical().getFormatProperties(vk::Format::eR16G16B16A16Sfloat);
    constexpr auto kNeed = vk::FormatFeatureFlagBits::eBlitSrc | vk::FormatFeatureFlagBits::eBlitDst
        | vk::FormatFeatureFlagBits::eSampledImageFilterLinear;
    REQUIRE_MESSAGE(
        (feats.optimalTilingFeatures & kNeed) == kNeed,
        "RGBA16F 缺 LINEAR blit 所需能力 ⟹ 盒式 mip 链建不起来，本判据无从谈起");

    selfCheckMath();
    selfCheckSunPlacement();

    auto src = makeCubeLike(fx, kFaceSize, kMipLevels,
        // 与引擎 createCubeImages 同集合（引擎不给 BLIT_SRC/DST 位，出厂路径 VVL 不拦）
        vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc
            | vk::ImageUsageFlagBits::eTransferDst,
        /*cube=*/true);
    uploadSourceMip0(fx, src, makeSourceImage());
    buildBoxMipChain(fx, src);
    // 链建完后把全部级落到 SRO（blit 收尾停在 TRANSFER_SRC，采样要 SRO）
    fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
        emitBarrier(cmd, imgBarrier(src.image, 0, src.mipLevels, vk::ImageLayout::eTransferSrcOptimal,
                       vk::ImageLayout::eShaderReadOnlyOptimal, vk::PipelineStageFlagBits2::eTransfer,
                       vk::AccessFlagBits2::eTransferRead, vk::PipelineStageFlagBits2::eTopOfPipe,
                       vk::AccessFlagBits2::eNone));
    });

    // 求值图：单级 6 层，先落到 GENERAL（storage image 描述符声明的布局）
    auto dst = makeCubeLike(fx, kEvalSize, 1u,
        vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc
            | vk::ImageUsageFlagBits::eTransferDst,
        /*cube=*/false);
    fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
        emitBarrier(cmd, imgBarrier(dst.image, 0, 1u, vk::ImageLayout::eUndefined,
                       vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eTopOfPipe,
                       vk::AccessFlagBits2::eNone, vk::PipelineStageFlagBits2::eTopOfPipe,
                       vk::AccessFlagBits2::eNone));
    });

    const std::array<vk::DescriptorSetLayoutBinding, 3> bindings{{
        {0, vk::DescriptorType::eSampledImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
        {1, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
        {2, vk::DescriptorType::eSampler, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
    }};
    vk::DescriptorSetLayoutCreateInfo li{};
    li.setBindings(bindings);
    const vk::raii::DescriptorSetLayout dsLayout(fx.device(), li);
    const std::array<vk::DescriptorPoolSize, 3> poolSizes{{
        vk::DescriptorPoolSize{vk::DescriptorType::eSampledImage, 8},
        vk::DescriptorPoolSize{vk::DescriptorType::eStorageImage, 8},
        vk::DescriptorPoolSize{vk::DescriptorType::eSampler, 8},
    }};
    vk::DescriptorPoolCreateInfo pi{};
    pi.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;
    pi.setPoolSizes(poolSizes);
    pi.setMaxSets(8);
    const vk::raii::DescriptorPool pool(fx.device(), pi);

    vk::PushConstantRange pcr{vk::ShaderStageFlagBits::eCompute, 0, sizeof(EnvPrefilterPush)};
    vk::PipelineLayoutCreateInfo plci{};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &*dsLayout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    const vk::raii::PipelineLayout pipeLayout(fx.device(), plci);

    const auto mod = makeModule(fx, KDX_ENGINE_SHADER_DIR "/env_prefilter.comp.spv");
    vk::PipelineShaderStageCreateInfo st{};
    st.stage = vk::ShaderStageFlagBits::eCompute;
    st.module = *mod;
    st.pName = "main";
    vk::ComputePipelineCreateInfo cpi{};
    cpi.stage = st;
    cpi.layout = *pipeLayout;
    const vk::raii::Pipeline pipe(fx.device(), nullptr, cpi);

    const auto sampler = makeEngineLikeSampler(fx);

    for (size_t i = 0; i < kLevels.size(); ++i) {
        const uint32_t lv = kLevels[i];
        const auto plane = runPrefilterLevel(fx, src, dst, lv, pipe, pipeLayout, dsLayout, pool, sampler);
        const auto prof = measureProfile(plane, lv, 0.0);
        MESSAGE("level " << lv << ":\n" << dumpProfile(lv, prof));

        // 阳性锚点：求值图必须**真的被写过**（全 0 = dispatch 没发 / 视图没绑上）。
        // 期望值恒不等于 0（背景 1 + 太阳），所以这条与下面的数值判据不会互相掩盖。
        double nonzero = 0.0;
        for (const float v : plane)
            nonzero += (v != 0.0f) ? 1.0 : 0.0;
        CHECK_MESSAGE(nonzero > 0.0, "level " << lv << " 求值图全 0 ⟹ compute 从未写目标");

        for (const auto& p : prof) {
            if (!p.keep)
                continue;  // 远尾：双向界在那里必假红（比值估计器上偏），只走上面的单向界
            INFO("level " << lv << " γ=" << p.gamma << " 环内纹素=" << p.texels << " on "
                          << fx.deviceName());
            REQUIRE_MESSAGE(!(p.measured != p.measured),
                "level " << lv << " γ=" << p.gamma << " 环内没有纹素（网格/太阳方向不对）");
            // J1 主判据：实测 vs **理想积分**（不含 LOD）
            Knodax::testing::expectNear(p.measured, p.ideal, kJ1Tol[i], 0.0);
            // J2 副判据：实测 vs LOD 物理定义（更锐，容差另给）
            Knodax::testing::expectNear(p.measured, p.model, kJ2Tol[i], 0.0);
        }
    }
}

}  // TEST_SUITE("gpu")

}  // namespace Knodax::testing::envlod
