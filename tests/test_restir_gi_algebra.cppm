module;
/**
 * test_restir_gi_algebra —— [gpu] **真 `restir_gi.slang`** 的累加器（Push / PushNormalized /
 * Close）+ Shade / Pack / 三条复用判据的代数
 *
 * ## 与 `test_restir_gi.cppm` 的分工（别把两条读成重复）
 *
 * `tests/test_restir_gi.cppm` 是**纯 CPU** 的估计量判据：它在 C++ 里把同一套公式再写一遍，
 * 用固定种子跑 4000 组随机输入验 `(★)`。那条线守的是“这套数学本身对不对”，但它**不会**
 * 因为 `rgl/shaders/restir_gi.slang` 改错而变红 —— C++ 副本与 shader 是两份实现。
 *
 * 本文件补的就是这一格：把**引擎真模块** import 进一个测试 compute shader（经
 * `compile_slang_imports` 的 `-I rgl/shaders`），在设备上跑闭式输入，逐槽位对拍。它守的是
 * “shader 里那四则运算与分支有没有被写歪”，例如：
 *   · `pdf > 0 ? 1/pdf : 0` 的负半支被删（pdf=0 时出 inf/NaN）；
 *   · Combine 的 `risWeight` 少乘 `incoming.M`；
 *   · Finalize 用“当前候选的 t”而不是“被选中样本的 t”；
 *   · pack/unpack 的通道交换（`position` 读到 `normal`）。
 *
 * ⚠ 本文件**不是**引擎 SPV 的消费者：`restir_gi.slang` 是没有入口的模块，引擎把它编进
 * `restir_init/temporal/spatial/resolve` 四条 shader。测试侧用同一个源文件、同一组
 * `SLANG_FLAGS` 另编一份测试入口（`tests/shaders/restir_gi_algebra.comp.slang`）——
 * 与 `test_mip_gen_chain` 读引擎 `mip_gen.comp.spv` 的差别只在“被测物是纯模块而非入口”。
 *
 * ## 判据结构（按 op 分组，各自独立可归因；合成、确定性、零 RNG、零墙钟）
 *
 *   ① Make：pdf > 0 / = 0 / < 0 三态（`weightSum = 1/pdf` 或 0，M 恒 1，age 恒 0），
 *      外加一档 **pdf = 1/π**（cosθ=1 的真立体角密度）⟹ weightSum = π，把测度口径钉成数值；
 *   ② Combine：选中 / 不选中两条路径 + `weightSum`/`M` 累加与随机无关；
 *   ③ Finalize：basic 闭式 / bias-corrected 闭式 / 分母为 0 归 0（不是 inf/NaN）；
 *   ④ Shade + Empty：`radiance·weightSum`、空 reservoir 的 M=0 与全零；
 *   ⑤ Pack/Unpack：**两个方向分别**对拍，12 个字段两两不同（通道交换必红）；
 *   ⑥ op13 Jacobian：两条失配轴（距离 / 朝向）**各自**成界 —— 各自 `[1/9,9]` 丢弃、`[1/3,3]`
 *     钳制；三档"与乘积口径的判决/数值不同"的解析档 + 一档"两轴都在带内 ⟹ 一点不钳"
 *     + **退化返回 0 且被丢** + 两侧都在背面的那档；
 *   ⑦ op14 TargetPdf：一次交回「余弦 / 真密度 / target」三格，钉住
 *      `t = lum(L)·cosθ/π` 与「余弦 ≠ 密度」（本刀改的测度口径）。
 *   ⑧ op16 ValidNeighbor：规格 §3.2 的「法向点积 + 线性视深相对差」，
 *      含 10% 边界两侧、零/负阈值恒真（`RelDiff` 的语义同上）。
 *
 * 期望值出处 = `restir_gi.slang` 函数注释里的闭式（`Push` 的 1/pdf、`PushNormalized` 的
 * `t·w·pooled`、`Close` 的 `w/(t̂·pooled)`、Shade 的 `rad·w`），**不是**调用被测函数算出来的。
 *
 * ## 判据 ⓪：哨兵机制自检（每条用例都先跑）
 *
 * 输出图先铺 `kSentinel`（一个与所有期望值都不相等的数）并**回读逐槽 REQUIRE**，然后才
 * dispatch。跑完再断言“一个哨兵都不剩”。缺这一步时，“compute 从未写目标”与“代数算对了”
 * 在回读里长得一模一样（先例 → `test_mip_gen_chain.cppm` 文件头判据 ⓪④）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *
 *   M1 `RestirGiStream::Push` 的 `pdf > 0 ? 1.0/pdf : 0.0` 改成 `1.0/pdf`（去掉负半支）→ ① 的
 *      pdf=0 / pdf<0 两条红（inf/NaN，且哨兵断言之前的数值断言就出声）。
 *   M2 `PushNormalized` 的 `risWeight = target * src.est.weight * float(src.est.pooled)`
 *      删掉 `* incoming.M`（本用例 M 恒 1，结构上不可观测）→ **不声明**；要钉它必须让
 *      incoming.M > 1，那需要一条“已 Finalize 的邻居”输入路径，属下一刀。
 *   M3 `Close` 的分母改成 `selectedTargetPdf`（漏乘 pooled）→ ③ 的 basic 档用例红。
 *   M4 `Close` 的 `denominator == 0 ? 0 : …` 改成直接除 → ③ 的零分母用例红。
 *   M5 `PushNormalized` 的选中判据 `<` 改成 `>=`（或把 random 丢掉、**改回 `<=`**）→ ② 的
 *      “选中/不选中”两条必有一条红。
 *   M5b **改回 `<=`（= 2026-11-14 之前的口径）** → 专抓"边界相等不换样本"这一条规定，实测
 *      三条用例 27 条断言红（Combine 边界并列 11 条 + Make pdf=0 8 条 + Make pdf<0 8 条；
 *      读数 2026-11-14，AMD Radeon 8060S / RADV STRIX_HALO，`rgl_tests --test-suite=gpu
 *      -tc="restir gi shader 代数*"` = 14 例 / 6609 断言 / **27 failed**，还原后 14/14 全绿）。
 *      后两条是顺带发现的既有锚点：零权重候选**不该**进累加器（`pdf<=0` 的候选权重记 0 =
 *      不参与选择），`<=` 配 `random = 0` 会让它把身份栏写进去。
 *      ⚠ 下面那行 "M5 = 22 条红" 是 M5 那条旧变异（改 `>=`）在**这批新用例之前**的读数。
 *   M6 `restirGiPackPoint / PackFacing / PackIncidence` 的任一通道交换
 *      （例如 `hit.point.xyz` 与 `hit.facing.xyz` 对调）→
 *      ⑤ 的 Pack 用例红（12 个字段两两不同）。
 *   M7 `restirGiUnpack` 的通道交换 → ⑤ 的 Unpack 用例红（它按语义字段手工展开，不经过 pack）。
 *   M8 测试自己把 `kSentinel` 写成某个期望值（例如 0）→ `runCases` 开头的
 *      “哨兵与每个期望值都不同”断言先红（只回读哨兵铺上了不够：它得与期望值可分）。
 *
 * 实测（2026-11-10，AMD Radeon 8060S / RADV STRIX_HALO）：M1/M3/M4/M5/M6/M7 全部 TEST=1
 * （分别 8/8/4/22/14/12 条断言红），M8 TEST=1（哨兵-期望值互斥断言 5 条红）；每条还原后
 * 重建并重跑基线 = 全绿。
 *
 * ## NRD 形状契约（同一文件新增 op 8..12）的变异红线
 *
 *   M9  `denoisePackNormalRoughness` 交换 normal.x / normal.z → NRD 形状用例红（实测 2 条断言）。
 *   M10 `denoiseMotionVectorUV` 用 `extent.yx` 代替 `extent` → NRD 形状用例红（实测 2 条）。
 *   M11 `denoisePackConfidence` 去掉 `clamp(0,1)` → NRD 形状用例红（实测 2 条）。
 *   三条还原后基线 456 断言全绿（RADV STRIX_HALO，2026-11-10）。
 *   ⚠ 这一层只验**语义/通道/往返**；NRD 的 R10G10B10A2/OCT、YCoCg、归一化 hitDist 与
 *     两个 descriptor space 是接真库时的 adapter，不能拿本用例当“NRD 已兼容”的证据。
 *
 * ⚠ M2 刻意**不声明为已测**：本文件第一条用例只有 `M=1` 的 incoming，乘不乘 M 在数值上
 * 不可区分。写出来是为了防止后来人把"Combine 测过了"读成"M 那一项也测过了"。
 *
 * ## 邻域 μ±γσ 裁剪（op22，M2 2026-11-15；替换 B 刀的邻域包围盒）的红点预期
 *
 * 全部按**逐位**判（`relTol = absTol = 0`）。与旧盒那批唯一的区别：新算式里有 `sqrt`，
 * 所以取值额外要求**每通道的 var 是二进分数的平方**（四格配成"两个不同档、各两次"，
 * 或全相等、或只剩一格）⟹ σ 也精确 ⟹ 仍不需要容差。
 * ⚠ 改成不对称的三格取值会让 √2 进来、逐位判据随即失效；用容差把它捂过去 = 把这批锚点养掉。
 *
 * 用例编号（本文件下方 op22 用例）：① 上界与两条色度边同时咬｜② 只越 Co 下界｜③ 界内不变
 * ｜④ γ=0 塌到 μ｜⑤ 产品档 γ=2｜⑥ 单格参与（count=1 ⟹ σ=0）｜⑦ 四格同值（count=4 ⟹ σ=0）
 * ｜⑧ 空统计（count=0）｜⑨ 无裁剪往返｜⑩ 未知子模式哨兵。
 *
 *   M12 `denoiseChanStatsClip` 去掉那条 `clamp(…, mean - gamma*sd, mean + gamma*sd)`（原样往返）
 *       → ①②④⑤⑥⑦ 全红（③ 界内值本来就钳不住，天然看不见这一手 —— 所以 ③ 不能单独当判据）。
 *   M13 统计起点从**空**改成"待钳值自己"（把 value 也并进 add）→ ①–⑦ 全红；⑧ 的 [0..2]
 *       恰好仍是原样（钳到 value 自己），但回显的 count/sum 立刻从 0 变成非 0 ⟹ 红在回显格。
 *   M14 方差写成 Bessel（除 `(count - 1)`）→ ⑥ 红（1÷0 = inf/NaN，逐位比 NaN 必红）、
 *       ①②④⑤⑦ 红（σ 变大 ⟹ 两条边外扩）、⑧ 不红（count=0 走早退分支，压根不做除法）。
 *   M15 去掉 var 的 `max(0, …)` 负方差保护 → **本批取值下不红**（只有常数区的舍入差才触发）。
 *       ⚠ 这一条的红点在**源树锚点**（`tests/test_restir_gi.cppm` 的 M2 锚 ②），不在本文件。
 *       把它写成"探针守着"就是给推测盖"实测"的章。
 *   M16 `denoiseChanStatsAdd` 去掉 `valid <= 0.5` 闸门（零帧数格照样参与）→ ⑥⑧ 红
 *       （⑥ 的四格全并 ⟹ μ 不再等于 P、结果离开"钉到那一格"；⑧ 从"空"变成 count=4）。
 *       ①–⑤ 用的四格本来就全有效，天然看不见这一手 ⟹ 闸门的判据只能落在 ⑥⑧ 这两档；
 *       "永远排除"那半边同理由 ⑥ 红（全排除会给 count=0、原样返回，与"钉到 P"逐位不同）。
 *   M17 下界那条写成 `mean + gamma * sd`（符号写反、两条边重合）→ ①② 红
 *       （② 的 Co 会被抬到 1/2 而不是 0；① 的 Cg 会被抬到 1/4 而不是 −1/4）。
 *   M18 `kFastClipGamma` 从 2.0 改成 1.0 → ⑤ 红（生效档回显与 `kTestFastClipGammaDefault`
 *       不符，且钳后值与 ① 重合）。这就是"γ 写错 → 探针红"。
 *   M19 `denoiseLinearToYCoCg` 的 Co 与 Cg 两条 dot 互换 → ⑨（无裁剪往返）与 ①②③ 红。
 *       ⚠ **单独**互换**逆变换**的 Co/Cg 符号：往返档 ⑨ 会绿（正反一致地对消），红点是
 *       sum/sumSq 那几格（[3..8]）—— 它们由正向算出、又被 C++ 侧的独立转写比着。
 *       （与"断言独立于实现"同一条理由：正反两份都钉，才不会被"一致地错"绕过。）
 *   M20 两条边只写一条（比如只钳上界）→ ② 红（下界那格不再被牵住，逐位不等）。
 *
 * 🔴 上面 M12–M20 是**预登记的红点预期**，本批（M1+M2）**没跑变异测试**（变异被推迟到后续
 *   批次，见任务书）——目前唯一的实测是"当前用例全绿"。把这段读成"红点已验"就是本仓反复抓到的
 *   那种半吊子形态；下一批跑变异时逐条对着打勾。
 *   本仓反复抓到的那种半吊子形态；下一批跑变异时逐条对着打勾。
 *
 * ## 半分辨率重投影对齐（op23，2026-11-14 那一刀）的变异红线
 *
 * 同样全按**逐位**判（`relTol = absTol = 0`），取值 dyadic（halfSize = 512×256，mv = 整数/2ᵏ）。
 * 每条红点在用例里都有**自证的阳性锚点**：期望值与"被变异的那份写法"会给出的数**必须不同**
 * （`REQUIRE` 当场判），否则该条对那个变异天然失明，却会被人读成"已覆盖"。
 *
 *   M20 `denoiseHalfSampleUv` 的偏移改回块中心（`+ 0.5`，= 本刀修掉的那个错）→ ① 的三条样本点用例
 *       全红，且 ② 组合档里 mv≠0 的五条落点各差一格（pB/pC/pD/pF/pG）。
 *   M21 倍数档改错（2026-11-16 起这里**不再是**变异：`rtgi_signal_grid.slang` 的 D 从 2 换成 1
 *       = 满分辨率实验档，是合法档位）。原来那条红点拆成两条：
 *       · 换算**算式**在别的档上写错 → ⑥ 组按档红（D=1 的两条、D=4 的那条各自红，不牵连 D=2）；
 *       · 产品**取错档**（shader 的 D ≠ CPU 的 `RGL::kRtgiSignalDownscale`，或某个 pass 自己写死数字）
 *         → op23 全不红（它按显式入参跑），红的是 `tests/test_restir_gi.cppm` 的源树锚。
 *   M22 `denoiseHalfTexelAt` 的 `floor` 改成 `round` → ② 的 pB/pC/pE 红 + ③ 的两条红（.5 那两格）。
 *   M23 `floor` 改成裸 `int2(...)` 截断（本地看着"正数一样"）→ ② 的 pG 与 ③ 的 t2 红：画外那格
 *       本应得到 −1（消费者的 `prevPx >= 0` 守卫据此拒历史），截断给 0 = 把它当屏幕内的历史混进来。
 *   M24 产品调用点改回手抄式子（不走这两个函数）→ **op23 不红**（它测的是 shape），红的是
 *       `tests/test_restir_gi.cppm` 的源树锚点 ①。数值在这里、接线在那里，缺一半就有
 *       "探针绿、产品错"的洞（A/A′ 两刀的实测教训）。
 *   M25 `rtgiSignalFullPixAt` 写成 `gridPix * int(d) + 1`（"顺手挪到块中心"）→ ⑥ 四条的
 *       `[0][1]` 与 `[4][5]`（往返恒等）一起红；产品侧 ①..③ 也红（样本点 UV 与落点都跟着偏）。
 *   M26 `rtgiSignalGridSampleUvAt` 的 `0.5 / downscale` 改成 `0.5`（= 把倍数从式子里摘掉）→
 *       ① 的三条与 ⑥ 的 D=2/D=4 红，而 **D=1 的两条不红**（那一档两种写法逐位同 = 退化档本来
 *       就同形，不是失明）；这条括号为什么要写：读表的人会把"D=1 也过"当成"这条没测到"。
 */
#include <doctest/doctest.h>
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import 带进来
#include <string>
#include <utility>
#include <vector>

export module test_restir_gi_algebra;

import rlstd;
import rlvk;
import test_device_primitives;  // Fixture / Image2D / makeImage / writeImage / readImage
import test_support;            // expectNear（实际值/期望值/容差全打出来）
import render_graph;            // RGL::kRtgiSignalDownscale（⑦ 组的期望值从 **CPU 侧**档位派生）
import runtime_config;          // RtgiDenoiseTuning（op22 ⑤ 的 CPU 侧对账：探针档 == 出厂配置档）

namespace RGL::testing::restir_gi_algebra {

namespace {

using testing::expectNear;
using testing::gpu::Fixture;
using testing::gpu::Image2D;
using testing::gpu::makeImage;
using testing::gpu::readImage;
using testing::gpu::writeImage;

constexpr uint32_t kInFloats = 32;   ///< 每个 case 的输入 float 数（槽位表 → 测试 shader 文件头）
constexpr uint32_t kOutFloats = 16;  ///< 每个 case 的输出 float 数（同上）
constexpr float kSentinel = -777.25f;  ///< 与所有期望值都不相等（含 0 与负数用例）

constexpr uint32_t kOpMake = 0;
constexpr uint32_t kOpCombine = 1;
constexpr uint32_t kOpFinalize = 2;
constexpr uint32_t kOpFinalizeBias = 3;
constexpr uint32_t kOpShade = 4;
constexpr uint32_t kOpPack = 5;
constexpr uint32_t kOpUnpack = 6;
constexpr uint32_t kOpEmpty = 7;
// NRD 形状契约用例（与 tests/shaders/restir_gi_algebra.comp.slang 的 kOpDenoise* 同步）
constexpr uint32_t kOpDenoiseNormal = 8;
constexpr uint32_t kOpDenoiseRadiance = 9;
constexpr uint32_t kOpDenoiseMotion = 10;
constexpr uint32_t kOpDenoiseConfidence = 11;
constexpr uint32_t kOpDenoiseDemod = 12;
// 测度口径用例（与 tests/shaders/restir_gi_algebra.comp.slang 的 kOp* 同步）
constexpr uint32_t kOpJacobian = 13;
constexpr uint32_t kOpTargetPdf = 14;
// op15 = **保留空槽**（原"沸腾过滤判据"）。2026-11-13 沸腾过滤整条删除（公开论文没有这条
// 机制；规格 §9 第 30 行）⟹ 被测的两条纯函数已不在 `restir_gi.slang` 里，本 op 与测试 shader
// 的同名分支一起变成"不适用"（恒写 0，只留 [15]=1 的跑到标记）。
// 🔴 **编号不复用**（与 op21 的 8/9 号槽同一条纪律）：旧日志/旧案号指到 15 时不该打到别的 op 上。
constexpr uint32_t kOpBoiling = 15;
// 表面匹配判据（restirGiSameReceiverSurface / restirGiWithinRelativeTolerance）
constexpr uint32_t kOpValidNeighbor = 16;
// BRDF 单方向闭式（restirGiBrdfTimesNoL，2026-11-11 标准 BRDF final 那一刀新增）
constexpr uint32_t kOpBrdfTimesNoL = 17;
// 材质相似（restirGiSurfaceKeyOf + restirGiSameSurfaceKey，规格 §2.8 的三条判据）
constexpr uint32_t kOpMaterialSimilar = 18;
// surface2 的 12+12 bit 打包/解包往返（restirGiPackSurface2 / restirGiUnpackSurface）
constexpr uint32_t kOpSurfaceMaterial = 19;
// DI 灯采样纯函数契约（rtgi_di_light.slang；Stage 1）
constexpr uint32_t kOpDiLight = 20;
// DI reservoir（rtgi_di_reservoir.slang；Stage 4c-2）：规格 §2.4 的位打包 + §4.1–§4.3 的累加代数
constexpr uint32_t kOpDiReservoir = 21;
// op21 的子模式（选择子 = [3] selectedTargetPdf 槽；与 shader 的 kDiRes* 同步）。
// 🔴 编号是协议：改名可以，**换号不行**（旧日志/旧案号指到某号时必须还打到同一个子模式）。
constexpr uint32_t kDiResPack = 0;
constexpr uint32_t kDiResUnpack = 1;
constexpr uint32_t kDiResMergeUpstream = 2;
constexpr uint32_t kDiResClose = 3;
// 空间自证：空累加器 → 同一条已收尾的上游连吃两次 → `Close`（与 spatial 同一序列）。
constexpr uint32_t kDiResSpatialSame = 4;
constexpr uint32_t kDiResStoreVisibility = 5;
constexpr uint32_t kDiResReuseVisibility = 6;
// bias-corrected 收尾：`weightSum·pi/(targetPdf·piSum)`（pi 走 [1]、piSum 走 [2]）。
constexpr uint32_t kDiResCloseBias = 7;
// 8 号槽位原为 permutation sampling，随"换回论文口径的单像素重投影"删除（规格 §9）；
// 编号不复用，免得旧日志指到别的子模式。
// 9 号槽位原为 DI 沸腾判据，随同一刀删除（2026-11-13）；编号**不复用**，分支恒走"不适用"。
constexpr uint32_t kDiResBoiling = 9;
constexpr uint32_t kDiResBiasSame = 10;
constexpr uint32_t kDiResShrink = 11;       // 候选数因子（规格 §4.3 的 8 次方饱和）
constexpr uint32_t kDiResShare = 12;        // 平衡份额（规格 §4.3 的 balance heuristic）
constexpr uint32_t kDiResMergeRaw = 13;     // 流进一条原始候选（规格 §4.1）
constexpr uint32_t kDiResPairwiseSeq = 14;  // 中心样本 + 0/1 个合格邻居的 pairwise 序列（§4.3）
// temporal 的合并序列（规格 §4.2 第 ⑤ 步）。🔴 2026-11-14 新增：本档的 A 侧允许是
// 「只有候选数」那一档（规格 §4.1 的 initial 遮挡产物），它是那条状态唯一的数值落点。
constexpr uint32_t kDiResTemporalSeq = 15;

// 邻域一/二阶矩 + μ±γσ 裁剪（`rtgi_denoise_shape.slang` 的 `denoiseChanStats*` + YCoCg 对；M2 2026-11-15）。
// 被测的是**产品真函数**：`rtgi_denoise_temporal` 那条 3×3 循环跑的就是这三个 + 那对色空间变换。
constexpr uint32_t kOpDenoiseChanStats = 22;   ///< 号留给 B 刀的邻域盒（协议号不复用），语义已换成 M2 的 μ±γσ
constexpr uint32_t kStatsSubGammaInput = 0;     ///< 用输入 [1] 的 gamma 钳
constexpr uint32_t kStatsSubGammaDefault = 1;   ///< 用探针自带档 `kProbeClipGamma`(=2) 钳
constexpr uint32_t kStatsSubNoClipRoundtrip = 2;  ///< 无裁剪：只测 YCoCg 正反这一对（逐位档）
constexpr uint32_t kStatsSubUnknown = 9;        ///< 未知子模式：恒 0（协议哨兵）
/// op22 探针档 `kProbeClipGamma` 的**测试侧期望值**（§4.1 的"1..3 可调，先取 2"）。
/// 🔴 2026-11-17 之前这一档叫"产品常量档"（产品的 γ 与探针的 γ 同住 shape 里那枚
///    `kFastClipGamma`）；产品的 γ 搬进配置（`rtgi.denoise.clip_gamma` → push）之后，
///    GPU 侧再也拿不到它 ⟹ 本枚钉的只是「γ=2 这一档算出来是什么」。
///    **"出厂档就是 2"由下面那条 `kTestFastClipGammaDefault == RuntimeConfig{}.rtgiDenoise
///    .clipGamma` 的 CPU 侧对账接上**（缺它则探针绿、出厂档被人改成 5 也没人知道）。
///    （先例 = op18 的三枚阈值；期望值不抄生成物、也不抄记忆。）
constexpr float kTestFastClipGammaDefault = 2.0f;

// 半分辨率重投影的对齐口径（`rtgi_denoise_shape.slang` 的 `denoiseHalfSampleUv` / `denoiseHalfTexelAt`；
// 2026-11-14 修掉的那处 0.5 全像素错位）。被测的是**产品真函数**：`rtgi_denoise_temporal` 重投影
// 那两行吃的就是这两个 ⟹ 探针红的地方就是产品错的方。
constexpr uint32_t kOpDenoiseReproject = 23;
constexpr uint32_t kReprSubSampleUv = 0;    ///< 只算样本点 UV（钉「样本住在全像素 2px」）
constexpr uint32_t kReprSubTexelAt = 1;     ///< 只算 UV → 下标（钉 floor 而不是 round / 截断）
constexpr uint32_t kReprSubProduct = 2;     ///< 组合 = 产品那两行的形状（样本点 + mv 再量化）
constexpr uint32_t kReprSubTiered = 3;      ///< 显式倍数 D（[10]；2026-11-16 分辨率实验刀的 ⑥ 组）
constexpr uint32_t kReprSubWrapper = 4;     ///< 产品**无参**包装（档位不变式；2026-11-16 的 ⑦ 组）
constexpr uint32_t kReprSubUnknown = 9;     ///< 未知子模式：恒 0（协议哨兵）
/// 探针用的信号网格尺寸：两枚都是 2 的幂 ⟹ `(px + 0.5/D)/half` 与 `uv*half` 每一步在 fp32 里精确。
/// 全网格 = D·half（`rtgi_signal_grid.slang::RGL::kRtgiSignalDownscale` 的前提），把 uv 换回渲染纹素
/// 坐标时用它。
constexpr float kReprHalfX = 512.0f, kReprHalfY = 256.0f;
constexpr float kReprFullX = 1024.0f, kReprFullY = 512.0f;
/// ①② 两组字面量表的**假定倍数**（401/2048 那一族是按 D=2 手工推的）。2026-11-16 起探针把
/// 倍数从 [10] 槽**显式**收进去，所以这张表不再随产品常量漂：产品换档时本表照样绿，
/// 而产品的实际档位由 ⑦（无参包装 + CPU 常量派生的不变式）钉。
constexpr float kReprTableTier = 2.0f;

// NRD 的命中距离归一化（`rtgi_denoise_shape.slang::denoiseNormHitDist`；P1 2026-11-17 真 hitDist）。
// 被测的是**产品真函数**：pack 的 `radiance.w` 与 resolve 的 external 臂两个调用点吃的就是它
// ⟹ 探针红的地方就是产品交付面错的地方。24/25 两个 op 号位是已整件回退的那两刀的**保留槽**
// （§6.1.0.19 / §6.1.0.20），编号不复用，所以这里取 26。
constexpr uint32_t kOpDenoiseNormHitDist = 26;

/// 历史置信度（`rtgi_denoise_shape.slang::denoiseHistoryConfidence`；P3 2026-11-18）。
/// 27 这个号位是**新开**的（24/25 = 已整件回退那两刀的保留槽，编号不复用）。
constexpr uint32_t kOpDenoiseHistoryConfidence = 27;

// ── 2026-11-19 噪点批：交付臂的 2×2 双线性取格 + 支撑折减（op28）与粗糙度感知法向门（op29）──
// 28/29 都是**新开**号位（24/25 仍是已整件回退那两刀的保留槽，编号不复用）。
// 被测的是**产品真函数**：`rtgi_denoise_temporal` 交付臂那条路径调的就是 `denoiseBilinearTaps` /
// `denoiseSupportFoldedAlpha`，三轮 à-trous / 湿面后置滤波 / 上采样调的就是
// `rtgiAtrousEdgeWeight` / `rtgiNormalEdgeSigma` ⟹ 探针红的地方就是交付面错的地方。
constexpr uint32_t kOpDenoiseBilinearFold = 28;
constexpr uint32_t kFoldSubTapsTiered = 0;   ///< 取格 + 显式倍数 D（[8]）
constexpr uint32_t kFoldSubTapsProduct = 1;  ///< 取格 + 产品**无参**包装（倍数取模块常量）
constexpr uint32_t kFoldSubAlpha = 2;        ///< 支撑折减 alphaEff = alpha · Σw
constexpr uint32_t kFoldSubUnknown = 9;      ///< 未知子模式：恒 0（协议哨兵）
constexpr uint32_t kOpAtrousEdgeWeight = 29;
constexpr uint32_t kEdgeSubSigma = 0;        ///< σ_eff 的 r⁴ 律（[6]=base σ、[7]=roughness）
constexpr uint32_t kEdgeSubWeight = 1;       ///< 核权重（[6]=cosθ、[7]=roughness）
/// 探针侧**假定**的共享核 σ_n（光滑面那一端）。⚠ 它只是期望值算式里的一个数，真正的对账在
/// `tests/test_restir_gi.cppm` 的源树锚（`slangNum(kernel,"kSigmaNormal") == 0.05`）：少了那条，
/// 本文件改常数会绿、产品换档会静默分叉（先例 = op22 的 `kTestFastClipGammaDefault` 与配置档对账）。
constexpr float kProbeSigmaNormal = 0.05f;

/// CPU 侧独立转写（**不调用**被测函数）：线性 RGB → YCoCg。公式出处 = `rtgi_denoise_shape.slang`
/// 那三条 dot；期望值的独立第二实现。
struct Ycc3 { float y; float co; float cg; };

Ycc3 cpuYcc(const std::array<float, 3>& c) {
    return {c[0] * 0.25f + c[1] * 0.5f + c[2] * 0.25f,
        c[0] * 0.5f - c[2] * 0.5f,
        -c[0] * 0.25f + c[1] * 0.5f - c[2] * 0.25f};
}

/// CPU 侧独立转写：YCoCg → 线性 RGB（含产品那条 `max(…, 0)` —— 越界的 Co/Cg 会让某个通道变负）。
std::array<float, 3> cpuLinear(const Ycc3& v) {
    const float t = v.y - v.cg;
    return {std::max(t + v.co, 0.0f), std::max(v.y + v.cg, 0.0f), std::max(t - v.co, 0.0f)};
}

/**
 * op22（M2 双速历史的界）的期望输出（16 槽），按 `tests/shaders/restir_gi_algebra.comp.slang`
 * 文件头那张表摆：
 *   [0..2] 钳后的值（线性）｜[3..5] 累加和 sum（YCoCg）｜[6..8] sumSq｜[9..10] 生效 gamma
 *   [11] 参与统计的格数 count｜[12..14] 待钳值的 YCoCg（钳之前）｜[15] = 1（跑到本分支）
 * `taps`/`frames` 的顺序 = shader 里四次 `denoiseChanStatsAdd` 的顺序。
 *
 * 🔴 **[3..8]/[11] 是"原始累加态"的期望，不是 μ/σ**：探针那侧也只交原始态（它若自己算
 *    mean/sqrt 就是抄一份被测物，"一起错"失明）。μ、σ、两条边只在**这里**算，用来推 [0..2]。
 *    ⟹ 累加写坏（漏一格、把被拒的格也算进 count、平方漏一次）会在 [3..8]/[11] 直接红，
 *    而钳位写坏（符号、γ、色空间）在 [0..2] 红 —— 两类错分得开。
 * 🔴 `frames[t] <= 0.5` 的格**不参与**（这条判断本身就是被测项，M16）。这里再写一遍不是重复：
 *    期望值必须是独立第二实现，不许调用被测函数。
 * 🔴 `count == 0` 时**不钳**（原样返回）：这一档是 M2 新算式的**语义**，不是防御性写法；
 *    它有自己的用例 ⑧，别与 ⑥（count=1 ⟹ σ=0）合并 —— 两者在画面上都是"钉住"，但成因不同。
 * ⚠ 精度：取值保证每通道的 var 是**二进分数的平方**（格值只取"对称成对 / 全相等 / 单格"三种）
 *    ⟹ sqrt 精确 ⟹ 全程可按逐位判。改取值前先想清楚这一点（不对称的三格会引入 √2）。
 */
std::array<float, kOutFloats> clipExpected(const std::array<float, 3>& value,
    const std::array<std::array<float, 3>, 4>& taps,
    const std::array<float, 4>& frames, float gamma) {
    // 累加用**分量逐个**的 float（与 shader 的 float3 逐分量算术同口径；改成 double 会漂最后一位，
    // 而本用例是逐位判 —— 那种漂会伪装成"产品错了"）。
    float sum[3] = {0.0f, 0.0f, 0.0f};
    float sumSq[3] = {0.0f, 0.0f, 0.0f};
    float count = 0.0f;
    for (int t = 0; t < 4; ++t) {
        if (frames[static_cast<size_t>(t)] <= 0.5f)
            continue;  // 🔴 零帧数 / 边界值 0.5 的格不参与统计（M16 的红点就在这条线上）
        const Ycc3 v = cpuYcc(taps[static_cast<size_t>(t)]);
        const float c[3] = {v.y, v.co, v.cg};
        for (int i = 0; i < 3; ++i) {
            sum[i] = sum[i] + c[i];
            sumSq[i] = sumSq[i] + c[i] * c[i];
        }
        count = count + 1.0f;
    }
    const Ycc3 h = cpuYcc(value);
    std::array<float, kOutFloats> e{};
    e[3] = sum[0];  e[4] = sum[1];  e[5] = sum[2];
    e[6] = sumSq[0]; e[7] = sumSq[1]; e[8] = sumSq[2];
    e[9] = gamma;   e[10] = gamma;   e[11] = count;
    e[12] = h.y;    e[13] = h.co;    e[14] = h.cg;
    e[15] = 1.0f;
    if (count <= 0.0f) {
        // 空统计：原样返回（不钳）。[0..2] = 输入本身，一个色空间往返都不做。
        e[0] = value[0];
        e[1] = value[1];
        e[2] = value[2];
        return e;
    }
    float mean[3];
    float sd[3];
    for (int i = 0; i < 3; ++i) {
        mean[i] = sum[i] / count;
        // 总体方差（÷ count）+ 钳到 0：口径与 `denoiseChanStatsClip` 逐字同（写成 Bessel 会让本文件的
        // 逐位期望与实机分叉，那正是 M14 要红的形态）。
        const float var = std::max(0.0f, sumSq[i] / count - mean[i] * mean[i]);
        sd[i] = std::sqrt(var);
    }
    const float hv[3] = {h.y, h.co, h.cg};
    float clampedYcc[3];
    for (int i = 0; i < 3; ++i)
        clampedYcc[i] = std::clamp(hv[i], mean[i] - gamma * sd[i], mean[i] + gamma * sd[i]);
    const auto outLinear = cpuLinear({clampedYcc[0], clampedYcc[1], clampedYcc[2]});
    e[0] = outLinear[0];
    e[1] = outLinear[1];
    e[2] = outLinear[2];
    return e;
}

/// op13/op14/op17 的输出**不是** reservoir 语义（那几条 op 没有 reservoir），按测试 shader
/// 文件头那张表逐槽摆：[0..3]（或 [0..4]）是各自的量 + "跑过了"标记，其余恒 0，[15] = 1。
/// 🔴 未用槽必须**显式写 0**（shader 里也显式写了）：否则判据 ⓪ 的"一个哨兵都不剩"会红在
///    一些与代数无关的槽上，把真失败混进噪声里。
std::array<float, kOutFloats> scalarExpected(float a, float b, float c) {
    std::array<float, kOutFloats> e{};
    e[0] = a;
    e[1] = b;
    e[2] = c;
    e[3] = 1.0f;
    e[15] = 1.0f;
    return e;
}

/// 同上，但本 op 交回**四个**量（[0..3]）+ [4] = "跑过了"标记（op14 标准 BRDF 口径用的就是它：
/// target / 余弦 / BRDF 亮度 / 真密度）。
std::array<float, kOutFloats> scalarExpected4(float a, float b, float c, float d) {
    std::array<float, kOutFloats> e{};
    e[0] = a;
    e[1] = b;
    e[2] = c;
    e[3] = d;
    e[4] = 1.0f;
    e[15] = 1.0f;
    return e;
}

/// 同上，但本 op 交回**七个**量（[0..6]）+ [7] = "跑过了"标记（op13 的两条失配轴用的就是它：
/// 两条轴的原始值 / 原始合成 / kept / 判定后的合成与两条轴）。
std::array<float, kOutFloats> jacobianExpected(float distRaw, float cosRaw, float valueRaw,
    bool kept, float valueFinal, float distFinal, float cosFinal) {
    std::array<float, kOutFloats> e{};
    e[0] = distRaw;
    e[1] = cosRaw;
    e[2] = valueRaw;
    e[3] = kept ? 1.0f : 0.0f;
    e[4] = valueFinal;
    e[5] = distFinal;
    e[6] = cosFinal;
    e[7] = 1.0f;
    e[15] = 1.0f;
    return e;
}

// ── op13 的 CPU 侧第二实现（期望值出处）───────────────────────────────────────────────
//
// 🔴 **不是把 `restir_gi.slang` 的式子抄过来对抄**：这里按规格 §3.2「两条失配轴各自定界」
// 的**契约文字**独立写：两侧各自的 `d²` 与 `cos`（点积 + 归一化，与着色器求值顺序无关，容差
// 1e-5 覆盖 float 差），两条轴各自过 `[1/limit, limit]` 的带并各自钳制，最后相乘。
// 带口的**数值**在这里是手打的（9 / 3 / 9 / 3），与 shader 那四枚 `static const` 同源**于规格**
// 而不同源于代码 —— 谁把 shader 的界挪走，这几档期望立刻红（GPU 对拍），而挪走规格里那几个数
// 则由 `tools/checks/restir_spec_checks.py` 的常量双向覆盖拦下。
struct JacobianExpect {
    float distRaw = 0.0f;
    float cosRaw = 0.0f;
    float valueRaw = 0.0f;
    bool kept = false;
    float valueFinal = 0.0f;
    float distFinal = 0.0f;
    float cosFinal = 0.0f;
};

/// 规格 §3.2 的四条界（手打的期望值，与被测实现无关）。
constexpr float kCpuDistDiscardLimit = 9.0f;   ///< 距离轴丢弃带上界（下界 = 其倒数）
constexpr float kCpuDistClampLimit = 3.0f;     ///< 距离轴钳制上界
constexpr float kCpuCosDiscardLimit = 9.0f;    ///< 朝向轴丢弃带上界
constexpr float kCpuCosClampLimit = 3.0f;      ///< 朝向轴钳制上界

JacobianExpect cpuJacobian(const std::array<float, 3>& curPos, const std::array<float, 3>& prevPos,
    const std::array<float, 3>& samplePos, const std::array<float, 3>& sampleNrm) {
    JacobianExpect e;
    auto side = [&](const std::array<float, 3>& p, double& d2, double& cosine) {
        const double to0 = p[0] - samplePos[0];
        const double to1 = p[1] - samplePos[1];
        const double to2 = p[2] - samplePos[2];
        d2 = std::max(1e-8, to0 * to0 + to1 * to1 + to2 * to2);
        cosine = (sampleNrm[0] * to0 + sampleNrm[1] * to1 + sampleNrm[2] * to2) / std::sqrt(d2);
    };
    double d2Cur = 0.0;
    double d2Prev = 0.0;
    double cosCur = 0.0;
    double cosPrev = 0.0;
    side(curPos, d2Cur, cosCur);
    side(prevPos, d2Prev, cosPrev);
    // 两条轴都必须**两侧各自朝向样本**（cos > 0）：只判乘积的符号会把"两侧都在背面"
    // （两个负号相消）读成合法比值（M20 的红点）。
    if (!(cosCur > 0.0) || !(cosPrev > 0.0))
        return e;   // 退化 = 全 0 + kept=false（丢弃哨兵）
    e.distRaw = static_cast<float>(d2Prev / d2Cur);
    e.cosRaw = static_cast<float>(cosCur / cosPrev);
    e.valueRaw = e.distRaw * e.cosRaw;
    const bool inBand = e.distRaw >= 1.0f / kCpuDistDiscardLimit
        && e.distRaw <= kCpuDistDiscardLimit
        && e.cosRaw >= 1.0f / kCpuCosDiscardLimit && e.cosRaw <= kCpuCosDiscardLimit;
    if (!inBand)
        return e;   // 丢弃：本 op 交回的判定后三格恒 0
    e.kept = true;
    e.distFinal = std::clamp(e.distRaw, 1.0f / kCpuDistClampLimit, kCpuDistClampLimit);
    e.cosFinal = std::clamp(e.cosRaw, 1.0f / kCpuCosClampLimit, kCpuCosClampLimit);
    e.valueFinal = e.distFinal * e.cosFinal;
    return e;
}

// ── CPU 侧的 BRDF 镜像（op14 / op17 的**期望值出处**）───────────────────────────────────
//
// 🔴 它是**独立第二实现**，不是把 `restir_gi.slang` 的式子复制过来对抄：
//  · π 这里取 double 常量收窄（`3.14159265358979323846f`），shader 取 `rtgi_units::kPi`
//    = `3.14159265`，两者相对差 ~1e-8；
//  · 其余算式（`a = r²`、`a2 = a²`、`d`、`D`、`F`、`k = a/2`、`G`、`specular` 的 epsilon）
//    与 `pbr.slang::shadeLight` 同式，是**亮度定义与 GGX 的标准形式**，不是本实现的选择。
// 容差因此取 1e-5 相对（远大于两条的舍入差，又足以咬住"少乘 NdotL""F0 没混 metallic"
// 这类量级错误 —— 那些错的偏差是 1e-1 起步，不是千分位）。
constexpr float kPiCpu = 3.14159265358979323846f;
constexpr float kMinRoughness = 0.03f;  ///< ↔ `kRestirGiMinRoughness`（标准 kMinRoughness）

using Vec3f = std::array<float, 3>;

float dot3(const Vec3f& a, const Vec3f& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
float len3(const Vec3f& a) { return std::sqrt(dot3(a, a)); }
Vec3f norm3(const Vec3f& a) {
    const float l = len3(a);
    return {a[0] / l, a[1] / l, a[2] / l};
}
Vec3f mul3(const Vec3f& a, const Vec3f& b) { return {a[0] * b[0], a[1] * b[1], a[2] * b[2]}; }
Vec3f scale3(const Vec3f& a, float s) { return {a[0] * s, a[1] * s, a[2] * s}; }
Vec3f sub3(const Vec3f& a, const Vec3f& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec3f add3(const Vec3f& a, const Vec3f& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
float lum3(const Vec3f& v) { return v[0] * 0.2126f + v[1] * 0.7152f + v[2] * 0.0722f; }

/// ↔ `restirGiBrdfTimesNoL`（BRDF × cosθ，Lambert 漫反射 + GGX 镜面）。
/// @param roughness **未钳**的粗糙度（钳在 makeMaterial 那一步，与 shader 同一条分工）
Vec3f cpuBrdfTimesNoL(const Vec3f& n, const Vec3f& v, const Vec3f& l,
    const Vec3f& albedo, float metallic, float roughness) {
    const float ndotl = dot3(n, l);
    if (ndotl <= 0.0f)
        return {0.0f, 0.0f, 0.0f};  // ↔ shader 的早退（也挡住 normalize(v+l) 的 NaN）
    const float r = std::max(roughness, kMinRoughness);
    const Vec3f f0{0.04f + (albedo[0] - 0.04f) * metallic,
        0.04f + (albedo[1] - 0.04f) * metallic, 0.04f + (albedo[2] - 0.04f) * metallic};
    const float ndotv = std::max(dot3(n, v), 1e-4f);
    const Vec3f h = norm3(add3(v, l));
    const float ndoth = std::clamp(dot3(n, h), 0.0f, 1.0f);
    const float vdoth = std::clamp(dot3(v, h), 0.0f, 1.0f);

    const float a = r * r;
    const float a2 = a * a;
    const float d = ndoth * ndoth * (a2 - 1.0f) + 1.0f;
    const float dd = a2 / (kPiCpu * d * d + 1e-7f * a2);
    const float powTerm = std::pow(1.0f - vdoth, 5.0f);
    const Vec3f fres{f0[0] + (1.0f - f0[0]) * powTerm, f0[1] + (1.0f - f0[1]) * powTerm,
        f0[2] + (1.0f - f0[2]) * powTerm};
    const float k = a * 0.5f;
    const float g = (ndotv / (ndotv * (1.0f - k) + k)) * (ndotl / (ndotl * (1.0f - k) + k));
    const float denom = 4.0f * ndotv * ndotl + 1e-4f;
    const Vec3f spec = scale3(fres, dd * g / denom);
    const Vec3f diff = scale3(albedo, (1.0f - metallic) / kPiCpu);
    return scale3(add3(diff, spec), ndotl);
}

// ── CPU 侧的材质相似镜像（op18 的**期望值出处**）─────────────────────────────────────────
//
// 🔴 独立第二实现，不是把 `restir_gi.slang` 的判据复制过来对抄：这里按规格 §2.8 的三条判据
// 与 §3.2 的 `RelDiff` **契约**手写，用本文件已有的 `lum3` / `kMinRoughness`。
//  · roughness：相对差（阈值 0.5），阈值 <= 0 恒真；
//  · specularF0：`lerp(0.04, albedo, metallic)` 的**亮度**绝对差 <= 0.25；
//  · diffuseAlbedo：**亮度**绝对差 <= 0.25。
// 粗糙度下限与产品同一条构造点（`kMinRoughness`），所以期望值也要先钳再比。
constexpr float kMaterialRoughnessThreshold = 0.5f;
constexpr float kMaterialReflectivityThreshold = 0.25f;
constexpr float kMaterialAlbedoThreshold = 0.25f;

bool cpuCompareRelativeDifference(float reference, float candidate, float threshold) {
    return threshold <= 0.0f
        || std::abs(reference - candidate) <= threshold * std::max(reference, candidate);
}

Vec3f cpuSpecularF0(const Vec3f& albedo, float metallic) {
    return {0.04f + (albedo[0] - 0.04f) * metallic,
        0.04f + (albedo[1] - 0.04f) * metallic, 0.04f + (albedo[2] - 0.04f) * metallic};
}

struct MaterialSimilarExpect {
    bool similar = false;
    bool roughness = false;
    bool reflectivity = false;
    bool albedo = false;
    float lumF0a = 0.0f;
    float lumF0b = 0.0f;
    float lumAlbedoA = 0.0f;
    float lumAlbedoB = 0.0f;
};

MaterialSimilarExpect cpuAreMaterialsSimilar(const Vec3f& albedoA, float metallicA,
    float roughnessA, const Vec3f& albedoB, float metallicB, float roughnessB) {
    MaterialSimilarExpect e;
    const float roughA = std::max(roughnessA, kMinRoughness);
    const float roughB = std::max(roughnessB, kMinRoughness);
    const Vec3f f0a = cpuSpecularF0(albedoA, metallicA);
    const Vec3f f0b = cpuSpecularF0(albedoB, metallicB);
    e.lumF0a = lum3(f0a);
    e.lumF0b = lum3(f0b);
    e.lumAlbedoA = lum3(albedoA);
    e.lumAlbedoB = lum3(albedoB);
    e.roughness = cpuCompareRelativeDifference(roughA, roughB, kMaterialRoughnessThreshold);
    e.reflectivity = std::abs(e.lumF0a - e.lumF0b) <= kMaterialReflectivityThreshold;
    e.albedo = std::abs(e.lumAlbedoA - e.lumAlbedoB) <= kMaterialAlbedoThreshold;
    e.similar = e.roughness && e.reflectivity && e.albedo;
    return e;
}

/// op18 的 16 槽期望（槽位见测试 shader 文件头 op18 那条）。
std::array<float, kOutFloats> materialSimilarExpected(const MaterialSimilarExpect& e) {
    std::array<float, kOutFloats> out{};
    out[0] = e.similar ? 1.0f : 0.0f;
    out[1] = e.roughness ? 1.0f : 0.0f;
    out[2] = e.reflectivity ? 1.0f : 0.0f;
    out[3] = e.albedo ? 1.0f : 0.0f;
    out[4] = e.lumF0a;
    out[5] = e.lumF0b;
    out[6] = e.lumAlbedoA;
    out[7] = e.lumAlbedoB;
    out[8] = 1.0f;  // 跑到本分支的哨兵
    out[15] = 1.0f;
    return out;
}

// ── CPU 侧的 surface2 12+12 bit 打包镜像（op19 的**期望值出处**）────────────────────────────
//
// 🔴 独立第二实现，按 `restir_gi.slang` 通道契约手写（不是抄 shader）：metallic/roughness 各
// 量化到 12 bit，`packed = (m << 12) | r`；解包再除 4095。浮点只有 24 位尾数 ⟹ 12+12 是能
// **精确**塞进 float32 的上界（16+16 会丢低位，那是设计红线，不是风格）。
constexpr float kPackChannelMax = 4095.0f;  ///< 12-bit 量化的分母（下限 0 / 上限 1 → 0 / 4095）
constexpr float kPackQuantum = 1.0f / kPackChannelMax;  ///< ≈ 2.44e-4
constexpr float kPackTolerance = 3.0e-4;  ///< expectNear 的绝对容差（> 半格；不拿 1e-5 卡量化）

uint32_t cpuPackChannel(float v) {
    return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * kPackChannelMax));
}

float cpuUnpackChannel(uint32_t bits) {
    return static_cast<float>(bits) / kPackChannelMax;
}

struct SurfaceMaterialExpect {
    Vec3f albedo{};
    float metallic = 0.0f;
    float roughness = 0.0f;
    bool valid = false;
};

/// 与 `packSurface0/1/2 → unpackSurface` 同语义的 CPU 侧往返：`valid=false` 走 `-1` 哨兵分支，
/// 解出的材质与 `restirGiMakeMaterial` 同一条下限（roughness 钳到 `kMinRoughness`）。
SurfaceMaterialExpect cpuSurfaceMaterialRoundtrip(
    const Vec3f& albedo, float metallic, float roughness, bool valid) {
    SurfaceMaterialExpect e;
    if (!valid) {
        // invalid：packSurface2 写 -1 ⟹ unpack 出零材质，再经 makeMaterial（roughness 0.03）。
        e.albedo = {0.0f, 0.0f, 0.0f};
        e.metallic = 0.0f;
        e.roughness = std::max(0.0f, kMinRoughness);
        e.valid = false;
        return e;
    }
    const float rClamped = std::max(roughness, kMinRoughness);  // 先过构造点，再打包
    const uint32_t packed = (cpuPackChannel(metallic) << 12) | cpuPackChannel(rClamped);
    e.albedo = albedo;
    e.metallic = cpuUnpackChannel(packed >> 12);
    e.roughness = std::max(cpuUnpackChannel(packed & 0xFFFu), kMinRoughness);
    e.valid = true;
    return e;
}

/// op19 的 16 槽期望（槽位见测试 shader 文件头 op19 那条）。
std::array<float, kOutFloats> surfaceMaterialExpected(const SurfaceMaterialExpect& e) {
    std::array<float, kOutFloats> out{};
    out[0] = e.albedo[0];
    out[1] = e.albedo[1];
    out[2] = e.albedo[2];
    out[3] = e.metallic;
    out[4] = e.roughness;
    out[5] = e.valid ? 1.0f : 0.0f;
    out[6] = 1.0f;  // 跑到本分支的哨兵
    out[15] = 1.0f;
    return out;
}

// ── CPU 侧的 DI 灯采样镜像（op20 的**期望值出处**）────────────────────────────────────────
//
// 独立第二实现，按 `docs/restir_di_plan.md` §2.1 的本仓灯模型手写：
//   · 点光：radiance = color·intensity · max(0, 1 − dist/range)，normal = normalize(P − position)；
//   · 方向光：position = P + (−dir)·1e7，normal = dir，radiance = color·intensity；
//   · target = lum(radiance ⊙ BRDF·cos)（规格 §4.1 写的是 `… / solidAnglePdf`，而本仓只送
//     delta 灯 ⟹ 那枚分母恒 1，shader 与本镜像 2026-11-14 同批把恒等除法去掉）。
// 🔴 点光**不是**常见的 flux/d²（规格 §2.6 刻意不同，见 `docs/restir_di_plan.md` 的偏差表）；这条镜像就是为了防它被抄错。

constexpr float kCpuDiDistantLightDistance = 1.0e7f;

struct CpuDiLight {
    Vec3f position{};
    Vec3f direction{};
    Vec3f radiance{};
    float range = 0.0f;
    uint32_t type = 0;
};

struct CpuDiSample {
    Vec3f position{};
    Vec3f normal{};
    Vec3f radiance{};
    float solidAnglePdf = 0.0f;
};

CpuDiSample cpuDiSamplePoint(const CpuDiLight& light, const Vec3f& p) {
    const Vec3f toLight = sub3(light.position, p);
    const float dist = len3(toLight);
    CpuDiSample s;
    s.position = light.position;
    s.normal = dist > 1e-8f ? scale3(sub3(p, light.position), 1.0f / dist) : Vec3f{};
    s.radiance = scale3(light.radiance, std::max(0.0f, 1.0f - dist / std::max(light.range, 1e-6f)));
    s.solidAnglePdf = 1.0f;
    return s;
}

CpuDiSample cpuDiSampleDirectional(const CpuDiLight& light, const Vec3f& p) {
    const Vec3f dir = norm3(light.direction);
    const Vec3f toLight = scale3(dir, -1.0f);
    CpuDiSample s;
    s.position = add3(p, scale3(toLight, kCpuDiDistantLightDistance));
    s.normal = dir;
    s.radiance = light.radiance;
    s.solidAnglePdf = 1.0f;
    return s;
}

float cpuDiTarget(const CpuDiSample& s, const Vec3f& p, const Vec3f& n, const Vec3f& v,
    const Vec3f& albedo, float metallic, float roughness) {
    const Vec3f L = norm3(sub3(s.position, p));
    const float cosTheta = std::max(0.0f, dot3(n, L));
    if (cosTheta <= 0.0f)
        return 0.0f;
    const Vec3f b = cpuBrdfTimesNoL(n, v, L, albedo, metallic, roughness);
    // 除法与 shader 同一处一起去掉：三条构造路径的 `solidAnglePdf` 恒 1（下面两条采样镜像
    // 各自写死 1.0f），`x / max(1.0f, 1e-8f)` 与 `x` 在 IEEE 下逐位相同。
    return lum3(mul3(s.radiance, b));
}

/// op20 的 16 槽期望（槽位见测试 shader 文件头 op20）。
std::array<float, kOutFloats> diLightExpected(const CpuDiSample& s, float target) {
    std::array<float, kOutFloats> out{};
    out[0] = s.position[0];
    out[1] = s.position[1];
    out[2] = s.position[2];
    out[3] = s.normal[0];
    out[4] = s.normal[1];
    out[5] = s.normal[2];
    out[6] = s.radiance[0];
    out[7] = s.radiance[1];
    out[8] = s.radiance[2];
    out[9] = s.solidAnglePdf;
    out[10] = target;
    out[11] = 1.0f;  // 跑到本分支的哨兵
    out[15] = 1.0f;
    return out;
}

// ── CPU 侧的 DI reservoir 镜像（op21 的**期望值出处**，2026-11-13 = 规格 §2.4 的六字段布局）──
//
// 🔴 独立第二实现：通道布局对着规格 §2.4 的**通道表**手写（第一张 = 样本身份与权重、
// 第二张 = `(M, age, 0, 0)`），合并与收尾的式子对着规格 §4.1–§4.3 手写，不是把
// `rtgi_di_reservoir.slang` 抄一遍。
// 🔴 **本轮换了引擎侧的分解**（自由函数 → 持状态的累加器 + "乘数计算 / 收下增量"分家），这份
// 镜像的**每个算式都没跟着改**（只有函数名与中间变量的名字跟着换）。它是"只改形状"那条判据
// 的落点：期望值的出处不变 ⟹ 引擎侧无论怎么分解，都必须仍然交出同一批数；对不上就是红。
struct DiResSpec {
    uint32_t lightIndex = 0;
    float u = 0.0f;
    float v = 0.0f;
    float weightSum = 0.0f;
    float M = 0.0f;
    float targetPdf = 0.0f;
    uint32_t age = 0;
    /// pairwise 的过权记账。🔴 它**不是 reservoir 的字段**：引擎侧住在累加器
    /// (`DiReservoirStream::canonicalCredit`) 里、不进那两张 UINT 图。本镜像把"reservoir"与
    /// "累加器状态"合成一个结构（省得每个用例摆两个对象），所以这一栏挂在这里。
    float canonicalCredit = 0.0f;
};

/// op21 的 pack 子模式给 `diReservoirIsValid` 的测试上界（够大 ⟹ 只测前三条判据）。
constexpr uint32_t kDiTestMaxLights = 0xffffu;

/// 一次流入的结果（合并后的状态 + 这次有没有换样本）。
struct DiStreamResult {
    DiResSpec r{};
    bool selected = false;
};

/// `DiReservoirStream::Absorb` 的镜像 = 四个流入动作共用的那一步。
/// 🔴 选中判据是**严格小于**（2026-11-14 起两条链同一条规定：边界相等不换样本，GI 的
/// `RestirGiStream::PushNormalized` 也是 `<`）。
DiStreamResult cpuDiAbsorb(const DiResSpec& state, const DiResSpec& src, float random, float target,
    float weightDelta, float candidates) {
    DiResSpec r = state;
    r.M += candidates;
    r.weightSum += weightDelta;
    const bool selected = random * r.weightSum < weightDelta;
    if (selected) {
        r.lightIndex = src.lightIndex;
        r.u = src.u;
        r.v = src.v;
        r.targetPdf = target;
        r.age = src.age;
        // canonicalCredit 刻意不动：它是**本条流**的记账，不属于样本。
    }
    return {r, selected};
}

/// `MergeUpstream` 的镜像（规格 §4.2 / §4.3：流进一条**已收尾**的上游）。
/// `targetNew · incoming.weightSum · incoming.M` 是把 inverse PDF **还原**回原始权重和。
DiStreamResult cpuDiMergeUpstream(const DiResSpec& state, const DiResSpec& incoming, float random,
    float targetNew) {
    return cpuDiAbsorb(state, incoming, random, targetNew,
        targetNew * incoming.weightSum * incoming.M, incoming.M);
}

/// `MergeRaw` 的镜像（规格 §4.1：流进一条**本帧刚抽出来**的候选，权重 = target ÷ 源密度）。
DiStreamResult cpuDiMergeRaw(const DiResSpec& state, const DiResSpec& src, float random,
    float target, float sourcePdf, float candidates) {
    return cpuDiAbsorb(state, src, random, target, target / std::max(sourcePdf, 1e-8f),
        candidates);
}

/// `Close` 的镜像（朴素收尾）。
DiResSpec cpuDiClose(DiResSpec r) {
    r.weightSum = r.weightSum / std::max(r.targetPdf * r.M, 1e-6f);
    return r;
}

/// `CloseBiasCorrected` 的镜像（Basic 两轮的收尾）。
DiResSpec cpuDiCloseBiasCorrected(DiResSpec r, float pi, float piSum) {
    const float denominator = r.targetPdf * piSum;
    r.weightSum = (denominator == 0.0f) ? 0.0f : (r.weightSum * pi) / denominator;
    return r;
}

/// spatial 的自证序列（空累加器 → 同一条已收尾的 upstream 连吃两次 → `Close`）。
DiResSpec cpuDiSpatialSame(const DiResSpec& base) {
    const auto [s1, ignored1] = cpuDiMergeUpstream(DiResSpec{}, base, 0.5f, base.targetPdf);
    (void)ignored1;
    const auto [s2, ignored2] = cpuDiMergeUpstream(s1, base, 0.5f, base.targetPdf);
    (void)ignored2;
    return cpuDiClose(s2);
}

/// `diCandidateShrink` 的镜像（规格 §4.3 的候选数因子：比值饱和到 8 次方）。
float cpuDiCandidateShrink(float reference, float other) {
    return (reference <= 0.0f)
        ? 1.0f
        : std::clamp(std::pow(std::min(other / reference, 1.0f), 8.0f), 0.0f, 1.0f);
}

/// `diBalanceShare` 的镜像（规格 §4.3 的 balance heuristic）。
/// `own`/`other` 的先后就是式子的先后（`m0·w0 + m1·w1`），与 shader 同口径。
float cpuDiBalanceShare(float ownTarget, float otherTarget, float ownCandidates,
    float otherCandidates) {
    const float pool = ownCandidates * ownTarget + otherCandidates * otherTarget;
    return (pool <= 0.0f) ? 0.0f : std::max(0.0f, ownCandidates * ownTarget) / pool;
}

/// pairwise 一步的四格 target（两条样本 × 两块接收面）。
struct DiPairwiseTargetsSpec {
    float neighborOnNeighbor = 0.0f;   ///< 邻居样本在邻居面上
    float neighborOnCenter = 0.0f;     ///< 邻居样本在当前面上
    float canonicalOnNeighbor = 0.0f;  ///< 中心样本在邻居面上
    float canonicalOnCenter = 0.0f;    ///< 中心样本在当前面上
};

/// `diPairwiseMergePlan` 的镜像（四格 target → 三个乘数）。
struct DiPairwiseMergeSpec {
    float neighborWeight = 0.0f;   ///< 邻居 weightSum 要乘的平衡份额
    float candidates = 0.0f;       ///< 计入候选池的 M
    float centerOvercount = 0.0f;  ///< 中心样本被这一对重复计入的部分
};

DiPairwiseMergeSpec cpuDiPairwiseMergePlan(const DiResSpec& neighbor, const DiResSpec& canonical,
    const DiPairwiseTargetsSpec& targets, uint32_t numNeighbors) {
    const float neighborPool = neighbor.M * static_cast<float>(numNeighbors);
    DiPairwiseMergeSpec plan;
    plan.neighborWeight = cpuDiBalanceShare(targets.neighborOnNeighbor, targets.neighborOnCenter,
        neighborPool, canonical.M);
    const float centerShare = cpuDiBalanceShare(targets.canonicalOnNeighbor,
        targets.canonicalOnCenter, neighborPool, canonical.M);
    plan.centerOvercount = 1.0f - centerShare;
    plan.candidates = neighbor.M * std::min(cpuDiCandidateShrink(targets.neighborOnNeighbor,
        targets.neighborOnCenter), cpuDiCandidateShrink(targets.canonicalOnNeighbor,
        targets.canonicalOnCenter));
    return plan;
}

/// `MergePairwiseNeighbor` 的镜像（记账先加、再把邻居流进来）。
DiStreamResult cpuDiMergePairwiseNeighbor(const DiResSpec& state, const DiResSpec& neighbor,
    const DiPairwiseMergeSpec& plan, float target, float random) {
    DiResSpec booked = state;
    booked.canonicalCredit += plan.centerOvercount;
    // 🔴 权重 = `target · (neighbor.weightSum · 份额)`，括号不能少：份额先折进邻居自己的权重和，
    // 再乘它落到当前面上的 target。少乘 target ⟹ 整轮 pairwise 的尺度全错，而这一档**画面看不出来**
    //（当时 `rtgi_di_out` 无消费者；现在有 light.frag binding 57），本轮就是靠 SPIR-V 的 FMul
    // 计数抓到漏乘的。
    return cpuDiAbsorb(booked, neighbor, random, target,
        target * (neighbor.weightSum * plan.neighborWeight), plan.candidates);
}

/// `ReweightCenter` 的镜像（收尾前补一次中心样本；一个邻居都没计上时补流权重归 1）。
DiStreamResult cpuDiReweightCenter(const DiResSpec& state, const DiResSpec& canonical,
    float random, uint32_t countedNeighbors) {
    const float credit = (countedNeighbors == 0u) ? 1.0f : state.canonicalCredit;
    return cpuDiAbsorb(state, canonical, random, canonical.targetPdf,
        canonical.targetPdf * (canonical.weightSum * credit), canonical.M);
}

/// `ClosePairwise` 的镜像（分母 = `targetPdf · max(1, 合格邻居数)`，不是 M）。
DiResSpec cpuDiClosePairwise(DiResSpec r, uint32_t countedNeighbors) {
    r.weightSum = r.weightSum
        / std::max(r.targetPdf * static_cast<float>(std::max(1u, countedNeighbors)), 1e-6f);
    return r;
}

/// temporal 的合并序列镜像（规格 §4.2 的第 ⑤ 步；op21 sub 15 的期望值出处）。
/// 顺序与生产逐字同：空累加器 → 先吃本帧那一条（首条随机数 = `firstRandom`）→ 再吃历史
/// （随机数 = `histRandom`、在当前面上的 target = `tHist`）→ 组装 `pi` / `piSum` → 收尾。
/// `prevM` = **钳制后**的历史候选数（生产里由 `historyLimit = 窗长 · cur.M` 算出来，这里当输入；
/// 本镜像不重算那条 `min`，那是上面 ③ 的事）。
struct DiTemporalSeqResult {
    DiResSpec r{};
    bool selectedCur = false;
    bool selectedHist = false;
    float pi = 0.0f;
    float piSum = 0.0f;
};

DiTemporalSeqResult cpuDiTemporalSeq(const DiResSpec& cur, const DiResSpec& hist,
    float firstRandom, float histRandom, float tHist, float temporalP, float prevM) {
    const auto stepCur = cpuDiMergeUpstream(DiResSpec{}, cur, firstRandom, cur.targetPdf);
    const auto stepHist = cpuDiMergeUpstream(stepCur.r, hist, histRandom, tHist);
    DiTemporalSeqResult out;
    out.selectedCur = stepCur.selected;
    out.selectedHist = stepHist.selected;
    // `piSum` = 当前面贡献（被选样本的 t̂ · cur.M）+ 上一帧面贡献（temporalP · prevM）；
    // 两条各乘完再相加（与生产同一结合顺序）。
    out.pi = out.selectedHist ? temporalP : stepHist.r.targetPdf;
    out.piSum = stepHist.r.targetPdf * cur.M + temporalP * prevM;
    out.r = cpuDiCloseBiasCorrected(stepHist.r, out.pi, out.piSum);
    return out;
}

/// `diReservoirEncode` 的观测分量（op21 的 pack 子模式逐个交回；按 §2.4 的通道表手算）。
struct DiPackedBits {
    float weightSum = 0.0f;         ///< res0.x（asuint 往返无损）
    float targetPdf = 0.0f;         ///< res0.y
    uint32_t lightIndex = 0;        ///< res0.z（纯下标）
    uint32_t lightIndexHighBit = 0; ///< res0.z 的 bit31：**必须恒 0**（没有有效位）
    uint32_t uvLow = 0;             ///< res0.w 低半（u）
    uint32_t uvHigh = 0;            ///< res0.w 高半（v）
    uint32_t M = 0;                 ///< res1.x（uint32，不压位）
    uint32_t age = 0;               ///< res1.y（uint32，不压位）
    uint32_t reservedZ = 0;         ///< res1.z：保留槽，**必须恒 0**
    uint32_t reservedW = 0;         ///< res1.w：保留槽，**必须恒 0**
    bool valid = false;             ///< 解码后**现算**的判据（不是位）
};

DiPackedBits cpuDiPackBits(const DiResSpec& r) {
    DiPackedBits b;
    b.weightSum = r.weightSum;
    b.targetPdf = r.targetPdf;
    b.lightIndex = r.lightIndex;  // 纯下标：不掩码、不塞位
    b.lightIndexHighBit = (r.lightIndex >> 31) & 1u;
    b.uvLow = static_cast<uint32_t>(std::clamp(r.u, 0.0f, 1.0f) * 65535.0f);
    b.uvHigh = static_cast<uint32_t>(std::clamp(r.v, 0.0f, 1.0f) * 65535.0f);
    b.M = static_cast<uint32_t>(r.M);  // 候选数：不压 14 位（pairwise 的小数按截断，与 shader 同）
    b.age = r.age;                     // 不压 8 位
    b.reservedZ = 0;                   // res1.z 恒 0
    b.reservedW = 0;                   // res1.w 恒 0
    // 有效性四条里的前三条（上界那条在 shader 侧吃 maxLights，本测试用 kDiTestMaxLights）。
    b.valid = r.M > 0.0f && r.targetPdf > 0.0f && r.weightSum > 0.0f
        && r.lightIndex < kDiTestMaxLights;
    return b;
}

/// `diReservoirDecode` 的期望：由**手工给的字面分量**解回语义。
struct DiUnpackInput {
    uint32_t uvLow = 0;
    uint32_t uvHigh = 0;
    uint32_t lightIndex = 0;
    float weightSum = 0.0f;
    float targetPdf = 0.0f;
    uint32_t M = 0;
    uint32_t age = 0;
};

DiResSpec cpuDiUnpack(const DiUnpackInput& in) {
    DiResSpec r;
    r.lightIndex = in.lightIndex;  // 纯下标：解码不做掩码（没有有效位可剥）
    r.u = static_cast<float>(in.uvLow) / 65535.0f;
    r.v = static_cast<float>(in.uvHigh) / 65535.0f;
    r.weightSum = in.weightSum;
    r.targetPdf = in.targetPdf;
    r.M = static_cast<float>(in.M);
    r.age = in.age;
    return r;
}

/// 一个 reservoir 的输入/期望字段（**测试协议**的字段名，按规格 §2.1 的逻辑字段命名）。
/// 引擎侧的 struct 已按栏目重排：`pos`/`nrm` ↔ `hit.point`/`hit.facing`、
/// `rad` ↔ `est.incidence`、`weightSum` ↔ `est.weight`、`M` ↔ `est.pooled`、
/// `age` ↔ `est.tenure`。协议名不跟着改：那要连动 21 个 op 的期望表，
/// 而它只是测试协议、不是引擎契约（改它只会让「两边都抄同一份」更难看出来）。
struct Fields {
    std::array<float, 3> pos{};
    std::array<float, 3> nrm{};
    std::array<float, 3> rad{};
    float pdf = 0.0f;        ///< Make 的**真立体角采样密度** p = cosθ/π（sr⁻¹）；op14 复用为 sky flag；op17 复用为 metallic
    float weightSum = 0.0f;  ///< 覆盖值（Finalize/Pack/Shade 用例）；op14/17 复用为 roughness
    float M = 0.0f;          ///< 覆盖值；op14 复用为 roughness
    float age = 0.0f;        ///< 覆盖值
    /// 输入槽 [30]（此前恒 0 的"保留"格）。op14 拿它装 albedo 的 z 分量。
    /// ⚠ 槽 [29] 已经是 `weightSum`（op16 拿它装 depthThreshold），所以 op14 的 albedo
    ///   拆成 `b.pdf` = x、`b.weightSum` = y、本字段 = z —— 协议写在测试 shader 文件头。
    float reserved30 = 0.0f;
};

/// 一个设备端 case（输入 + 期望输出）。
struct Case {
    std::string name;
    uint32_t op = kOpMake;
    float random = 0.0f;
    float targetPdf = 0.0f;
    float selectedTargetPdf = 0.0f;
    float numerator = 0.0f;
    float denominator = 0.0f;
    Fields a{};
    Fields b{};
    std::array<float, kOutFloats> expected{};
    /// `expectNear` 的成对容差。默认 = 逐位口径（既有用例的强度不变）；
    /// op19（12-bit 量化）单独放宽到 1/4095 量级 —— 量化是设计的一部分，不是误差预算。
    double relTol = 1e-5;
    double absTol = 1e-6;
};

void putVec3(std::array<float, kInFloats>& v, uint32_t at, const std::array<float, 3>& x) {
    v[at + 0] = x[0];
    v[at + 1] = x[1];
    v[at + 2] = x[2];
}

/// Case → 测试 shader 的 32 槽输入（槽位表 → `tests/shaders/restir_gi_algebra.comp.slang`）。
std::array<float, kInFloats> encode(const Case& c) {
    std::array<float, kInFloats> v{};
    v[0] = static_cast<float>(c.op);
    v[1] = c.random;
    v[2] = c.targetPdf;
    v[3] = c.selectedTargetPdf;
    v[4] = c.numerator;
    v[5] = c.denominator;
    putVec3(v, 6, c.a.pos);
    putVec3(v, 9, c.a.nrm);
    putVec3(v, 12, c.a.rad);
    v[15] = c.a.pdf;
    v[16] = c.a.weightSum;
    v[17] = c.a.M;
    v[18] = c.a.age;
    putVec3(v, 19, c.b.pos);
    putVec3(v, 22, c.b.nrm);
    putVec3(v, 25, c.b.rad);
    v[28] = c.b.pdf;
    v[29] = c.b.weightSum;  // op16 复用为 depthThreshold；op14 复用为 albedo.y；其余 op 默认 0
    v[30] = c.b.reserved30;  // op14 复用为 albedo.z；其余 op 恒 0
    // [31] 保留：显式留在 0（std::array 值初始化已经保证，这里写出来是给读者看的）。
    v[31] = 0.0f;
    return v;
}

std::array<float, kOutFloats> packExpected(const Fields& f, bool valid) {
    const float shadeR = f.rad[0] * f.weightSum;
    const float shadeG = f.rad[1] * f.weightSum;
    const float shadeB = f.rad[2] * f.weightSum;
    return {f.pos[0], f.pos[1], f.pos[2], f.weightSum,
        f.nrm[0], f.nrm[1], f.nrm[2], f.M,
        f.rad[0], f.rad[1], f.rad[2], f.age,
        shadeR, shadeG, shadeB, valid ? 1.0f : 0.0f};
}

/// Unpack 用例的**手工展开**输出（语义字段顺序，不是 pack 回去）。
std::array<float, kOutFloats> unpackExpected(const Fields& f, bool valid) {
    const float shadeR = f.rad[0] * f.weightSum;
    const float shadeG = f.rad[1] * f.weightSum;
    const float shadeB = f.rad[2] * f.weightSum;
    return {f.pos[0], f.pos[1], f.pos[2], f.weightSum,
        f.nrm[0], f.nrm[1], f.nrm[2], f.M,
        f.rad[0], f.rad[1], f.rad[2], f.age,
        shadeR, shadeG, shadeB, valid ? 1.0f : 0.0f};
}

/// Make 步的期望值（独立闭式：`weightSum = pdf>0 ? 1/pdf : 0`，M=1，age=0）。
/// 被测侧走 `Push`（target 取 1 ⟹ `est.weight` 恰等于这条候选自己的 1/pdf），
/// 所以测试**不**自己写那条 `1/pdf`。
Fields makeFields(const std::array<float, 3>& pos, const std::array<float, 3>& nrm,
    const std::array<float, 3>& rad, float pdf) {
    Fields f;
    f.pos = pos;
    f.nrm = nrm;
    f.rad = rad;
    f.pdf = pdf;
    f.weightSum = pdf > 0.0f ? 1.0f / pdf : 0.0f;
    f.M = 1.0f;
    f.age = 0.0f;
    return f;
}

/**
 * 5 个 case 一次 dispatch 的脚手架（输入/输出都用 R32_SFLOAT storage image）。
 * @return 逐 case×16 的输出 float（行紧凑）
 */
std::vector<float> runCases(const std::vector<Case>& cases) {
    REQUIRE_MESSAGE(!cases.empty(), "runCases 收到空 case 集（哨兵断言会恒真）");
    const Fixture fx;
    const uint32_t n = static_cast<uint32_t>(cases.size());

    // ── 输入：32 float/case，按槽位表铺成一列 ─────────────────────────────────
    std::vector<float> input(static_cast<size_t>(n) * kInFloats);
    for (uint32_t i = 0; i < n; ++i) {
        const auto encoded = encode(cases[i]);
        std::memcpy(input.data() + static_cast<size_t>(i) * kInFloats, encoded.data(),
            kInFloats * sizeof(float));
    }
    const auto inBytes = [&] {
        std::vector<uint8_t> bytes(input.size() * sizeof(float));
        std::memcpy(bytes.data(), input.data(), bytes.size());
        return bytes;
    }();

    // ── 输出：先铺哨兵（判据 ⓪：回读自证，然后才 dispatch）────────────────────
    std::vector<float> sentinel(static_cast<size_t>(n) * kOutFloats, kSentinel);
    const auto outBytes = [&] {
        std::vector<uint8_t> bytes(sentinel.size() * sizeof(float));
        std::memcpy(bytes.data(), sentinel.data(), bytes.size());
        return bytes;
    }();

    auto inImg = makeImage(fx, vk::Format::eR32Sfloat, n * kInFloats, 1,
        vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferDst
            | vk::ImageUsageFlagBits::eTransferSrc);
    auto outImg = makeImage(fx, vk::Format::eR32Sfloat, n * kOutFloats, 1,
        vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferDst
            | vk::ImageUsageFlagBits::eTransferSrc);
    writeImage(fx, inImg, inBytes);
    writeImage(fx, outImg, outBytes);

    // 判据 ⓪ 的前半：哨兵必须与**每一个**期望值都不同。只做“回读确认铺上了”不够——
    // 若哨兵恰好等于某个期望值，那个槽位即使 compute 从没写过也会绿（M8 的机器判据）。
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t slot = 0; slot < kOutFloats; ++slot)
            REQUIRE_MESSAGE(cases[i].expected[slot] != kSentinel,
                "case[" << i << "] " << cases[i].name << " 的期望槽 " << slot
                        << " 与哨兵同值（" << kSentinel << "）⟹ 该槽的“未写”锚点会静默失效");

    const auto primedBytes = readImage(fx, outImg);
    REQUIRE(primedBytes.size() == outBytes.size());
    for (size_t i = 0; i < sentinel.size(); ++i) {
        float got = 0.0f;
        std::memcpy(&got, primedBytes.data() + i * sizeof(float), sizeof(float));
        REQUIRE_MESSAGE(got == kSentinel,
            "哨兵未生效：输出槽 " << i << " 读到 " << got << "（应为 " << kSentinel
                                 << "）⟹「compute 从未写目标」锚点会静默失效");
    }

    // ── 视图 / 描述符（⚠️ 老式 pool + set：测试侧例外，引擎侧零 pool，见 mip 测试文件头）──
    vk::ImageViewCreateInfo vi{};
    vi.image = *inImg.image;
    vi.viewType = vk::ImageViewType::e2D;
    vi.format = vk::Format::eR32Sfloat;
    vi.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
    const vk::raii::ImageView inView(fx.device(), vi);
    vi.image = *outImg.image;
    const vk::raii::ImageView outView(fx.device(), vi);

    const std::array<vk::DescriptorSetLayoutBinding, 2> bindings{{
        {0, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
        {1, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
    }};
    vk::DescriptorSetLayoutCreateInfo li{};
    li.setBindings(bindings);
    const vk::raii::DescriptorSetLayout dsLayout(fx.device(), li);
    const std::array<vk::DescriptorPoolSize, 1> poolSizes{
        vk::DescriptorPoolSize{vk::DescriptorType::eStorageImage, 2}};
    vk::DescriptorPoolCreateInfo pi{};
    pi.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;
    pi.setPoolSizes(poolSizes);
    pi.setMaxSets(1);
    const vk::raii::DescriptorPool pool(fx.device(), pi);
    vk::DescriptorSetAllocateInfo sai{};
    sai.descriptorPool = *pool;
    sai.descriptorSetCount = 1;
    sai.pSetLayouts = &*dsLayout;
    const auto sets = fx.device().allocateDescriptorSets(sai);
    REQUIRE(sets.size() == 1);

    const std::array<vk::DescriptorImageInfo, 2> imgInfos{{
        {{}, *inView, vk::ImageLayout::eGeneral},
        {{}, *outView, vk::ImageLayout::eGeneral},
    }};
    std::array<vk::WriteDescriptorSet, 2> writes{};
    for (uint32_t i = 0; i < 2u; ++i) {
        writes[i].dstSet = *sets[0];
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = vk::DescriptorType::eStorageImage;
        writes[i].pImageInfo = &imgInfos[i];
    }
    fx.device().updateDescriptorSets(writes, {});

    vk::PipelineLayoutCreateInfo plci{};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &*dsLayout;
    const vk::raii::PipelineLayout pipeLayout(fx.device(), plci);

    // 测试侧产物目录（tests/CMakeLists.txt 的 compile_slang_imports；缺失 = 响亮失败）
    std::ifstream f(RGL_TEST_SHADER_DIR "/restir_gi_algebra.comp.spv", std::ios::binary | std::ios::ate);
    REQUIRE_MESSAGE(f.is_open(), "打不开 restir_gi_algebra.comp.spv（测试 SPV 缺失 = 失败，不 skip）");
    std::vector<char> spvBytes(static_cast<size_t>(f.tellg()));
    f.seekg(0);
    f.read(spvBytes.data(), static_cast<std::streamsize>(spvBytes.size()));
    vk::ShaderModuleCreateInfo mi{};
    const std::vector<uint32_t> code(
        reinterpret_cast<const uint32_t*>(spvBytes.data()),
        reinterpret_cast<const uint32_t*>(spvBytes.data()) + spvBytes.size() / 4);
    mi.setCode(code);  // ArrayProxyNoTemporaries：必须具名左值
    const vk::raii::ShaderModule mod(fx.device(), mi);

    vk::PipelineShaderStageCreateInfo st{};
    st.stage = vk::ShaderStageFlagBits::eCompute;
    st.module = *mod;
    st.pName = "main";
    vk::ComputePipelineCreateInfo ci{};
    ci.stage = st;
    ci.layout = *pipeLayout;
    const vk::raii::Pipeline pipe(fx.device(), nullptr, ci);

    const auto imageBarrier = [](const vk::raii::Image& image, vk::PipelineStageFlags2 srcStage,
                                  vk::AccessFlags2 srcAccess, vk::PipelineStageFlags2 dstStage,
                                  vk::AccessFlags2 dstAccess) {
        vk::ImageMemoryBarrier2 b{};
        b.srcStageMask = srcStage;
        b.srcAccessMask = srcAccess;
        b.dstStageMask = dstStage;
        b.dstAccessMask = dstAccess;
        b.oldLayout = vk::ImageLayout::eGeneral;
        b.newLayout = vk::ImageLayout::eGeneral;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = *image;
        b.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
        return b;
    };

    fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
        // writeImage 的最后一次写是 transfer；queue.waitIdle 分隔了 submission，但
        // 显式的 src=Transfer/TransferWrite → dst=Compute/StorageRead|Write 仍要录，
        // 否则 syncval 会把“跨 submission 的可见性”当成未定义。
        std::array pre{
            imageBarrier(inImg.image, vk::PipelineStageFlagBits2::eTransfer,
                vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eComputeShader,
                vk::AccessFlagBits2::eShaderStorageRead),
            imageBarrier(outImg.image, vk::PipelineStageFlagBits2::eTransfer,
                vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eComputeShader,
                vk::AccessFlagBits2::eShaderStorageWrite),
        };
        vk::DependencyInfo dep0{};
        dep0.setImageMemoryBarriers(pre);
        cmd.pipelineBarrier2(dep0);

        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *pipe);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *pipeLayout, 0, *sets[0], {});
        cmd.dispatch(n, 1, 1);  // [numthreads(1,1,1)]：每个 case 一个线程

        const auto post = imageBarrier(outImg.image, vk::PipelineStageFlagBits2::eComputeShader,
            vk::AccessFlagBits2::eShaderStorageWrite, vk::PipelineStageFlagBits2::eTransfer,
            vk::AccessFlagBits2::eTransferRead);
        vk::DependencyInfo dep1{};
        dep1.setImageMemoryBarriers(post);
        cmd.pipelineBarrier2(dep1);
    });

    const auto out = readImage(fx, outImg);  // 内部会从 eGeneral 转进转出
    REQUIRE(out.size() == sentinel.size() * sizeof(float));
    std::vector<float> result(sentinel.size());
    std::memcpy(result.data(), out.data(), out.size());

    // 阳性锚点：一个哨兵都不该留（与逐槽数值判据分开归因）。
    int unwritten = 0;
    for (const float v : result)
        if (v == kSentinel)
            ++unwritten;
    CHECK_MESSAGE(unwritten == 0,
        n << " 个 case 仍有 " << unwritten << " 个输出槽 = 哨兵 ⟹ compute 未写目标"
          << "（dispatch 忘发 / 线程索引算错 / 绑定写错）");

    MESSAGE("设备 " << fx.deviceName() << "，case 数 " << n);
    for (uint32_t i = 0; i < n; ++i) {
        INFO("case[" << i << "] " << cases[i].name);
        for (uint32_t slot = 0; slot < kOutFloats; ++slot) {
            const float got = result[static_cast<size_t>(i) * kOutFloats + slot];
            const float want = cases[i].expected[slot];
            INFO("output slot " << slot);
            CHECK_MESSAGE(got != kSentinel, "该槽仍是哨兵 ⟹ shader 没写它");
            expectNear(static_cast<double>(got), static_cast<double>(want),
                cases[i].relTol, cases[i].absTol);
        }
    }
    return result;
}

// 标准输入（A 与 B 的每个分量都不同；Combine 的两条分支靠 radiance 区分色度）。
constexpr std::array<float, 3> kPosA{1.25f, -2.5f, 3.75f};
constexpr std::array<float, 3> kNrmA{0.0f, 0.6f, 0.8f};
constexpr std::array<float, 3> kRadA{0.25f, 0.5f, 0.75f};
constexpr std::array<float, 3> kPosB{-4.5f, 5.25f, -6.0f};
constexpr std::array<float, 3> kNrmB{0.8f, 0.0f, 0.6f};
constexpr std::array<float, 3> kRadB{1.0f, 0.5f, 0.25f};

}  // namespace

}  // namespace RGL::testing::restir_gi_algebra

TEST_SUITE("gpu") {

using namespace RGL::testing::restir_gi_algebra;

TEST_CASE("restir gi shader 代数：Make 的 pdf 正/零/负三态") {
    std::vector<Case> cases;

    {
        Case c;
        c.name = "Make pdf=0.25 → weightSum=4, M=1, age=0";
        c.op = kOpMake;
        c.a = makeFields(kPosA, kNrmA, kRadA, 0.25f);
        c.expected = packExpected(c.a, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Make pdf=2 → weightSum=0.5";
        c.op = kOpMake;
        c.a = makeFields(kPosA, kNrmA, kRadA, 2.0f);
        c.expected = packExpected(c.a, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Make pdf=0 → weightSum=0（不是 inf/NaN）";
        c.op = kOpMake;
        c.a = makeFields(kPosA, kNrmA, kRadA, 0.0f);
        REQUIRE(c.a.weightSum == 0.0f);  // 前提：这条的期望不是“恰好也是 0”的空断言
        // 🔴 2026-11-14 两条链统一成严格小于（边界相等不换样本）⟹ **零权重的候选不进累加器**：
        // `risWeight = target · 0 · 1 = 0`，而判据左边 `random · weightSum` 也是 0 ⟹ `<` 不成立
        // ⟹ 身份栏（pos / nrm / rad）留在零初始化，只有 `est.pooled` 加到 1。本条钉的仍是它
        // 点名的那件事（weightSum 归 0 而不是 inf/NaN、M 恒 1 ⟹ isValid 为真），不是"零权重
        // 候选也该留下样本身份"——后者恰恰是这条规定要排除的形态（选中概率 ∝ w，w=0 的候选
        // 被选中过 = 色度无偏性的漏洞）。"身份随样本走"由上面两档（pdf = 0.25 / 2）钉。
        Fields notAdopted{};      // 累加器没被这条候选写过 ⟹ 只有 pooled 变
        notAdopted.M = 1.0f;
        c.expected = packExpected(notAdopted, true);
        // 前提自证：期望的身份栏**确实**是零，而 A 的身份栏不是零 ⟹ 本条在钉"没被采纳"，
        // 不是碰巧两边同值（把判据换回 `<=` 时这几条先红，见文件头 M5）。
        REQUIRE(c.expected[0] == 0.0f);
        REQUIRE(c.expected[8] == 0.0f);
        REQUIRE(c.expected[7] == 1.0f);
        REQUIRE(kPosA[0] != 0.0f);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Make pdf<0 → weightSum=0（负半支同一条守卫）";
        c.op = kOpMake;
        c.a = makeFields(kPosA, kNrmA, kRadA, -1.0f);
        REQUIRE(c.a.weightSum == 0.0f);
        Fields notAdopted{};   // 负 pdf 走的是同一条 `pdf > 0 ? 1/pdf : 0` 守卫，理由同上一条
        notAdopted.M = 1.0f;
        c.expected = packExpected(notAdopted, true);
        REQUIRE(c.expected[0] == 0.0f);
        REQUIRE(c.expected[7] == 1.0f);
        cases.push_back(c);
    }
    {
        // 🔴 **真密度口径**的数值锚：cosθ = 1 ⟹ p = 1/π ⟹ weightSum = π。
        // 上面几档的 pdf 是任意数（Make 的四则与"这个数怎么来的"无关，所以表示无关、数值不变），
        // 而这一档把**现行换算**钉成一个可核对的数：把 `cosToSolidAnglePdf` 撤掉，本档的
        // weightSum 从 π 变成 1（差 3.14 倍）⟹ 本条红。
        // 期望值出处 = 余弦加权半球 PDF 的定义（归一化常数 1/π），不是从 shader 抄的。
        Case c;
        c.name = "Make pdf=1/π（cosθ=1 的真立体角密度）→ weightSum=π";
        c.op = kOpMake;
        constexpr float kPiF = 3.14159265358979323846f;
        c.a = makeFields(kPosA, kNrmA, kRadA, 1.0f / kPiF);
        c.expected = packExpected(c.a, true);
        REQUIRE(c.expected[3] > 3.1f);   // 前提：期望的 weightSum 确实是 π 量级而不是 1
        REQUIRE(c.expected[3] < 3.2f);
        cases.push_back(c);
    }

    // 反向半边：pdf>0 的用例必须给出非零权重，否则“pdf<=0 时归 0”会被读成“Make 永远写 0”。
    REQUIRE(cases[0].expected[3] != 0.0f);
    REQUIRE(cases[1].expected[3] != 0.0f);

    runCases(cases);
}

TEST_CASE("restir gi shader 代数：Combine 的选中/不选中两条路径 + 权重累加") {
    // A: pdf=0.25 ⟹ weightSum=4、M=1；B: pdf=0.5 ⟹ weightSum=2、M=1。
    // targetPdf=0.75 ⟹ risWeight = 0.75·2·1 = 1.5；合并后 weightSum = 5.5。
    // 选中阈值 = risWeight/weightSum = 1.5/5.5 ≈ 0.2727 ⟹ random=0.1 必选中、0.9 必不选中。
    const Fields a = makeFields(kPosA, kNrmA, kRadA, 0.25f);
    const Fields b = makeFields(kPosB, kNrmB, kRadB, 0.5f);
    const float targetPdf = 0.75f;
    const float risWeight = targetPdf * b.weightSum * b.M;
    const float totalWeight = a.weightSum + risWeight;
    const float selectThreshold = risWeight / totalWeight;
    REQUIRE(selectThreshold > 0.2f);
    REQUIRE(selectThreshold < 0.35f);

    std::vector<Case> cases;
    {
        Case c;
        c.name = "Combine random=0.1 → 选中 incoming（字段换成 B）";
        c.op = kOpCombine;
        c.random = 0.1f;
        c.targetPdf = targetPdf;
        c.a = a;
        c.b = b;
        Fields merged = b;
        merged.weightSum = totalWeight;
        merged.M = a.M + b.M;
        merged.age = b.age;
        c.expected = packExpected(merged, true);
        c.expected[15] = 1.0f;  // op1 的第 16 槽 = Combine 的 selected 标志（不是 isValid）
        REQUIRE(c.expected[15] == 1.0f);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Combine random=0.9 → 不选中（字段保留 A，但权重仍累加）";
        c.op = kOpCombine;
        c.random = 0.9f;
        c.targetPdf = targetPdf;
        c.a = a;
        c.b = b;
        Fields merged = a;
        merged.weightSum = totalWeight;
        merged.M = a.M + b.M;
        c.expected = packExpected(merged, true);
        c.expected[15] = 0.0f;  // 未选中也写 0（与 selected 标志对齐）
        REQUIRE(c.expected[15] == 0.0f);
        cases.push_back(c);
    }

    // 🔴 **边界相等不换样本**（2026-11-14：GI 这一侧从 `<=` 统一成 `<`，与 DI 的
    // `DiReservoirStream::Absorb` 同一条规定）。并列点是可构造的：`target = 0` ⟹
    // `risWeight = 0`，取 `random = 0` ⟹ 判据左边 `random · weightSum = 0` **恰等于**右边。
    // 旧的 `<=` 会让这条"对当前面贡献为零"的候选把已选中的 A 换成 B（色度整个换掉、M 照加）；
    // `<` 不换，只把权重和与候选数加上去。这一档是本条规定**唯一**可判别的输入。
    {
        Case c;
        c.name = "Combine 边界并列（target=0、random=0）→ **不**换样本（两条链同一条 `<`）";
        c.op = kOpCombine;
        c.random = 0.0f;
        c.targetPdf = 0.0f;
        c.a = a;
        c.b = b;
        Fields merged = a;           // 不换 ⟹ 样本身份/色度/age 都还是 A
        merged.weightSum = a.weightSum;  // risWeight = 0 ⟹ 累加不改值
        merged.M = a.M + b.M;
        c.expected = packExpected(merged, true);
        c.expected[15] = 0.0f;
        cases.push_back(c);
        // 前提自证 ①：A 与 B 的色度不同 ⟹ "换了样本"与"没换"在这一档里数值上可区分
        // （否则这条用例只钉住了"权重不变"，换样本这件事它看不见）。
        REQUIRE(cases[2].expected[8] == a.rad[0]);
        REQUIRE(cases[2].expected[8] != b.rad[0]);
        // 前提自证 ②：这一档**确实**落在边界上 —— `risWeight` 恰为 0，而判据左边 `random ·
        // 累加后的权重和` 也恰为 0 ⟹ 两边同值，`<=` 会选、`<` 不选。少了这两条，"并列"这个
        // 前提只是我说的，不是量出来的。
        const float tieRisWeight = c.targetPdf * b.weightSum * b.M;
        REQUIRE(tieRisWeight == 0.0f);
        REQUIRE(0.0f * (a.weightSum + tieRisWeight) == tieRisWeight);
    }

    // 前提自证：两条分支的输出色度必须不同，否则“选中/不选中”在数值上不可区分。
    REQUIRE(cases[0].expected[8] != cases[1].expected[8]);
    REQUIRE(cases[0].expected[0] != cases[1].expected[0]);

    runCases(cases);
}

TEST_CASE("restir gi shader 代数：Finalize basic / bias-corrected / 零分母") {
    std::vector<Case> cases;
    const Fields a = makeFields(kPosA, kNrmA, kRadA, 0.25f);

    {
        Case c;
        c.name = "Finalize basic：weightSum=4, M=4, t̂=0.5 → 2";
        c.op = kOpFinalize;
        c.a = a;
        c.a.weightSum = 4.0f;
        c.a.M = 4.0f;
        c.a.age = 2.0f;
        c.selectedTargetPdf = 0.5f;
        Fields out = c.a;
        out.weightSum = c.a.weightSum / (c.selectedTargetPdf * c.a.M);
        c.expected = packExpected(out, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Finalize basic：weightSum=6, M=3, t̂=2 → 1";
        c.op = kOpFinalize;
        c.a = a;
        c.a.weightSum = 6.0f;
        c.a.M = 3.0f;
        c.a.age = 1.0f;
        c.selectedTargetPdf = 2.0f;
        Fields out = c.a;
        out.weightSum = c.a.weightSum / (c.selectedTargetPdf * c.a.M);
        c.expected = packExpected(out, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Finalize basic：t̂=0 → 0（不是 inf/NaN）";
        c.op = kOpFinalize;
        c.a = a;
        c.a.weightSum = 4.0f;
        c.a.M = 4.0f;
        c.a.age = 2.0f;
        c.selectedTargetPdf = 0.0f;
        Fields out = c.a;
        out.weightSum = 0.0f;
        c.expected = packExpected(out, true);
        REQUIRE(c.a.weightSum != 0.0f);  // 前提：输入非零，输出归零才有信息量
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "FinalizeBiasCorrected：w=4, num=0.5, den=8 → 0.25";
        c.op = kOpFinalizeBias;
        c.a = a;
        c.a.weightSum = 4.0f;
        c.a.M = 2.0f;
        c.a.age = 1.0f;
        c.numerator = 0.5f;
        c.denominator = 8.0f;
        Fields out = c.a;
        out.weightSum = (c.a.weightSum * c.numerator) / c.denominator;
        c.expected = packExpected(out, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "FinalizeBiasCorrected：den=0 → 0";
        c.op = kOpFinalizeBias;
        c.a = a;
        c.a.weightSum = 3.0f;
        c.a.M = 2.0f;
        c.a.age = 1.0f;
        c.numerator = 0.5f;
        c.denominator = 0.0f;
        Fields out = c.a;
        out.weightSum = 0.0f;
        c.expected = packExpected(out, true);
        REQUIRE(c.a.weightSum != 0.0f);
        cases.push_back(c);
    }

    runCases(cases);
}

TEST_CASE("restir gi shader 代数：Shade / Empty / isValid") {
    std::vector<Case> cases;
    const Fields a = makeFields(kPosA, kNrmA, kRadA, 0.25f);

    {
        Case c;
        c.name = "Shade：radiance·2.5";
        c.op = kOpShade;
        c.a = a;
        c.a.weightSum = 2.5f;
        c.a.M = 2.0f;
        c.a.age = 1.0f;
        Fields out = c.a;
        c.expected = packExpected(out, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Shade：weightSum=0 → 0（反向半边）";
        c.op = kOpShade;
        c.a = a;
        c.a.weightSum = 0.0f;
        c.a.M = 2.0f;
        Fields out = c.a;
        c.expected = packExpected(out, true);
        REQUIRE(cases[0].expected[12] != c.expected[12]);  // 与上一条区分
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Empty：M=0，isValid=false，全零";
        c.op = kOpEmpty;
        c.expected = packExpected(Fields{}, false);
        cases.push_back(c);
    }

    runCases(cases);
}

TEST_CASE("restir gi shader 代数：Pack / Unpack 通道映射（两个方向分别对拍）") {
    // 12 个语义字段**两两不同**：任何通道交换都会让至少一个槽位读到隔壁字段。
    Fields f;
    f.pos = {1.0f, 2.0f, 3.0f};
    f.weightSum = 4.0f;
    f.nrm = {5.0f, 6.0f, 7.0f};
    f.M = 8.0f;
    f.rad = {9.0f, 10.0f, 11.0f};
    f.age = 12.0f;
    // 🔴 `pdf` 必须 > 0：Pack 侧的 reservoir 是 `makeA` = **真** `stream.Push(...)` 建出来的
    // （见测试 shader 的 op5：`makeA` + `overrideWeightFields`），而 2026-11-14 两条链统一成
    // 严格小于之后，**零权重候选不进累加器** ⟹ pdf=0 会让身份栏全留在零初始化，本枚要核对的
    // 12 个字段就退化成 9 个零 + 3 个覆盖值。取 1.0 让权重 = 1/pdf = 1 > 0 ⟹ 身份栏真的写进去。
    // ⚠ 这一格不进 12 字段的对账（weightSum / M / age 三格由 `overrideWeightFields` 覆盖）。
    f.pdf = 1.0f;
    // 前提自证：两两不同（否则交换两个同值字段不会被发现）
    const std::array<float, 12> fields{f.pos[0], f.pos[1], f.pos[2], f.weightSum,
        f.nrm[0], f.nrm[1], f.nrm[2], f.M, f.rad[0], f.rad[1], f.rad[2], f.age};
    for (size_t i = 0; i < fields.size(); ++i)
        for (size_t j = i + 1; j < fields.size(); ++j)
            REQUIRE(fields[i] != fields[j]);

    std::vector<Case> cases;
    {
        Case c;
        c.name = "Pack：12 字段 → 三个 float4 的语义槽位";
        c.op = kOpPack;
        c.a = f;
        c.expected = packExpected(f, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Unpack：三个 float4 → 12 字段（手工展开，不经 pack）";
        c.op = kOpUnpack;
        c.a = f;
        c.expected = unpackExpected(f, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Unpack：M=0 → isValid=false";
        c.op = kOpUnpack;
        c.a = f;
        c.a.M = 0.0f;
        c.expected = unpackExpected(c.a, false);
        REQUIRE(c.expected[15] == 0.0f);
        cases.push_back(c);
    }

    runCases(cases);
}


TEST_CASE("NRD 形状契约：normal/roughness、radiance/hitDist、motion、confidence、demod 往返") {
    // 这组用例只验**语义层**（rtgi_denoise_shape.slang 的纯函数），不验 NRD 的真实 ABI：
    // 真 NRD 的 R10G10B10A2/OCT、YCoCg、归一化 hitDist、两个 descriptor space 是接库时的
    // adapter 细节。这里先把“通道/单位/往返”钉住，后面生产 pass 与测试共用同一份函数。
    std::vector<Case> cases;

    // ① normal + roughness 往返（线性原型；roughness 两两不同才看得出通道交换）
    {
        Case c;
        c.name = "NRD normal/roughness 往返";
        c.op = kOpDenoiseNormal;
        c.a.pos = {0.267f, 0.535f, 0.802f};
        c.a.pdf = 0.35f;
        Fields out;
        out.pos = c.a.pos;
        out.weightSum = c.a.pdf;
        c.expected = packExpected(out, /*valid=*/false);
        cases.push_back(c);
    }

    // ② radiance + hitDist 往返：两个 hitDist 档必须让输出不同（证明 .w 真的被读）
    const std::array<float, 3> radiance{0.4f, 0.5f, 0.6f};
    for (const float hitDist : {0.5f, 0.05f}) {
        Case c;
        c.name = std::string{"NRD radiance/hitDist 往返 hitDist="} + std::to_string(hitDist);
        c.op = kOpDenoiseRadiance;
        c.a.rad = radiance;
        c.a.pdf = hitDist;
        Fields out;
        out.pos = radiance;
        out.weightSum = hitDist;
        c.expected = packExpected(out, /*valid=*/false);
        cases.push_back(c);
    }

    // ③ motion：像素位移 → UV、viewZ 差；extent 用非方形，防 x/y 写反
    {
        Case c;
        c.name = "NRD motion：像素位移→UV + viewZ 差";
        c.op = kOpDenoiseMotion;
        c.a.pos = {4.0f, -2.0f, 0.0f};
        c.a.pdf = 5.0f;       // viewZPrev
        c.a.weightSum = 4.5f; // viewZCur
        c.a.M = 1600.0f;      // extentW
        c.a.age = 900.0f;     // extentH
        Fields out;
        out.pos = {4.0f / 1600.0f, -2.0f / 900.0f, 5.0f - 4.5f};
        out.weightSum = 1.0f;  // valid
        c.expected = packExpected(out, /*valid=*/false);
        cases.push_back(c);
    }

    // ④ confidence 钳制：上界/下界各一条反向半边
    for (const float conf : {1.5f, -0.5f}) {
        Case c;
        c.name = std::string{"NRD confidence 钳制 input="} + std::to_string(conf);
        c.op = kOpDenoiseConfidence;
        c.a.pdf = conf;
        Fields out;
        out.pos = {conf > 1.0f ? 1.0f : (conf < 0.0f ? 0.0f : conf), 0.0f, 0.0f};
        c.expected = packExpected(out, /*valid=*/false);
        cases.push_back(c);
    }

    // ⑤ demodulation 往返：outgoing = L·diffFactor，再除回去必须回到 L
    {
        Case c;
        c.name = "NRD demod：toOutgoing → toIncident 往返";
        c.op = kOpDenoiseDemod;
        c.a.rad = {0.3f, 0.4f, 0.5f};
        c.a.nrm = {0.2f, 0.3f, 0.4f};
        Fields out;
        out.pos = c.a.rad;
        out.nrm = {0.3f * 0.2f, 0.4f * 0.3f, 0.5f * 0.4f};
        c.expected = packExpected(out, /*valid=*/false);
        cases.push_back(c);
    }

    // 前提自证：两个 hitDist 档的输出必须不同，否则“.w 被读了”这条是空话。
    REQUIRE(cases[1].expected[3] != cases[2].expected[3]);
    // 两个 confidence 档必须不同（1.0 vs 0.0），否则钳制用例对输入不敏感。
    REQUIRE(cases[4].expected[0] != cases[5].expected[0]);

    runCases(cases);
}

// ── op13 / op14：**测度口径**的设备端判据（本刀新增）─────────────────────────────────────
//
// ## 为什么这两条必须在 GPU 上跑
//
// `tests/test_restir_gi.cppm` 是 CPU 副本，它**不会**因为 `restir_gi.slang` 改错而变红。
// 本刀改掉的正是那份文件里的两条语义：
//   · `restirGiJacobian` 退化时 `return 1` → **`return 0`**（0 落在两条带的下界之外 ⟹ 被丢，
//     对齐规格 §3.2 的 `J` 退化 ⟹ 0 + 同节的两条失配带）；
//   · `restirGiTargetPdf` 现在过 `cosToSolidAnglePdf`（真立体角密度 cos/π）。
// 源树对账能钉"写法"，钉不了"算出来的数"。这两条 op 打的是**引擎真模块**编出来的 SPV。
//
// ## op13 这一轮又加了一格：两条失配轴分别交回（规格 §3.2「两条失配轴各自定界」）
//
// 乘积形式的判据（旧的 `J > 10 丢弃 / [1/3,3] 钳制`）把"离两个接收面远近差很多"与"两个接收面
// 看它的角度差很多"读成同一个数，于是一批几何上完全不同的输入会得到同一个判决。本 op 现在把
// **两条轴的原始值与钳后值分别交回**，所以下面 rows[] 里有四档专门钉这件事：两轴各自在带内而
// 乘积早已超 10（新留旧丢）、单轴超界而乘积看着没事（新丢旧留 ×2，一条栽在距离轴、一条栽在
// 朝向轴）、以及**两轴都在带内就一点都不钳**（x=1/2 那档：新与旧都给 1.3975，但只有分开交回
// 才说得出"这 1.3975 是 1.25 × 1.118"）。**判决不同的那三档在乘积口径下写不出来** ——
// 它们就是本轮改动的机器判据：谁把两条带退回成一条乘积带，那三档同时红。
//
// ## 变异红线（哪个变异让我红）
//
//   M12 `restirGiJacobian` 退化改回 `return 1.0`（或把三条 0 里漏掉一条）→ 「Jacobian 退化」
//       那条红（期望 raw=0 / kept=0 / final=0，错版给非零）。
//   M13 两条带的下界从 `1/9` 挪到 `0`（= 退化给的那个 0 被放行）→ 同一条红（kept 期望 0 变 1）。
//       🔴 **算与判是一对**，这就是"成对判"的意义。
//   M19 把两条轴退回成对**乘积**判（`J > 10 / <1/10` + 钳 `[1/3,3]`）→ (x=2,δ=1)、(x=0.25,
//       δ=−0.85)、(x=0.99,δ=−0.9) 三档同时红（前两档判决翻转、第三档朝向轴单轴超界而乘积看着
//       没事）。另有一档 (x=1/2,δ=0) 在两口径下同值，它钉的是"两轴都在带内 ⟹ 一点不钳"。
//   M20 朝向判点从「两侧各自 `> 0`」放宽成「两侧**同号**」（`cosCur·cosPrev > 0`）→
//       「两侧都在样本背面」那档红：错版算出 dist=4 / cos=1 的正数比值并把它**留下**。
//       这条几何在乘积口径下也是 J=4 被留，所以它同时是本轮"显式化"的阳性锚点。
//   M14 `cosToSolidAnglePdf` 退化成 `return cosTheta` → 「TargetPdf 的测度口径」那条红
//       （[0] 与 [2] 同时差 π 倍；[1] 余弦不动，正好暴露"少除的那个常数"）。
//   M15 `restirGiTargetPdf` 整个漏掉密度（`t = lum(L)`）→ 同一条红（[0] 差一个 p̂ 倍）。
//   M16/M17/M18 原为沸腾过滤判据的三条变异（阈值符号 / `avg > 0` 半边 / 权重口径）。
//       2026-11-13 该机制整条删除（规格 §9 第 30 行）⟹ op15 变成**保留空槽**，
//       本条改成"旧判据的输入摆位进来必须恒 0"（把判据接回来 ⟹ [0] 从 0 变 1 ⟹ 红）。
TEST_CASE("restir gi shader 代数：Jacobian 两条失配轴各自成界（退化返回 0 且被丢，成对判）") {
    // 几何（全部解析）：样本在 (0,1,0)、样本法向 −y（指向接收面那侧，否则 cos = 0 直接退化）；
    // **当前**接收面固定在原点；**旧**接收面摆在 `(x, −δ, 0)`。记 D² = x² + (1+δ)²，则
    //
    //   dist = d²_prev/d²_cur = D²                 （当前面到样本的距离恒为 1）
    //   cos  = cos_cur/cos_prev = D/(1+δ)          （cos_cur ≡ 1，cos_prev = (1+δ)/D）
    //   raw  = dist · cos = D³/(1+δ)
    //
    // ⟹ x 只管"把旧接收面横着挪"（同时抬高两条轴），δ 只管"沿样本法向拉远近"（只动距离轴）。
    // 两轴能分开摆，才有下面那批"新口径与乘积口径判决/数值不同"的用例。
    struct Row {
        float x;            ///< 旧接收面的横向偏移
        float delta;        ///< 旧接收面沿样本法向的平移（δ = 0 ⟹ 与当前面重合）
        float wantDist;     ///< 原始距离因子
        float wantCos;      ///< 原始朝向因子
        float wantRaw;      ///< 原始合成 J
        bool kept;          ///< 两条带都过？
        float wantFinal;    ///< 判定后的 J（丢弃时本 op 写 0）
        float wantDistC;    ///< 判定后的距离因子（丢弃时 0）
        float wantCosC;     ///< 判定后的朝向因子（丢弃时 0）
        const char* why;    ///< 这一档在钉什么（失败信息里直接打出来）
    };
    // 前三档与旧口径的几何一字不差（δ=0/1/2 的 1、4、9），后面四档才是本轮新增的形状判据。
    const Row rows[] = {
        // ── 带内 / 钳制 / 丢弃三态（距离轴单独动，朝向轴恒 1）────────────────────────
        {0.0f, 0.0f, 1.0f, 1.0f, 1.0f, true, 1.0f, 1.0f, 1.0f,
            "δ=0：两个接收面重合 ⟹ 两轴都恰为 1（静态机位判据的几何半边）"},
        {0.0f, 1.0f, 4.0f, 1.0f, 4.0f, true, 3.0f, 3.0f, 1.0f,
            "δ=1：dist=4 落在「钳制带外、丢弃带内」⟹ 留，但只按 3 倍修（朝向轴不动）"},
        {0.0f, 2.0f, 9.0f, 1.0f, 9.0f, true, 3.0f, 3.0f, 1.0f,
            "δ=2：dist=9 **恰在**距离丢弃带上（带是闭的）⟹ 留并钳到 3"},
        {0.0f, 4.0f, 25.0f, 1.0f, 25.0f, false, 0.0f, 0.0f, 0.0f,
            "δ=4：dist=25 > 9 ⟹ 丢（与旧口径同判决：25 > 10 也丢）"},
        // ── 两轴合起来才看得出"分开定界"买了什么（这四档是本轮的机器判据，M19 的落点）─────
        {0.5f, 0.0f, 1.25f, 1.1180339887f, 1.3975424859f, true, 1.3975424859f, 1.25f,
            1.1180339887f, "x=1/2：两轴都带内 ⟹ 照实修正，**不吃任何钳制**（钳后逐字等于原始）"},
        {2.0f, 1.0f, 8.0f, 1.4142135624f, 11.3137084990f, true, 4.2426406871f, 3.0f,
            1.4142135624f,
            "x=2,δ=1：乘积 11.31 **在旧口径里被丢**，而两条轴各自都没超 ⟹ 本轮留（钳后 4.24）"},
        {0.25f, -0.85f, 0.085f, 1.9436506316f, 0.1652103037f, false, 0.0f, 0.0f, 0.0f,
            "x=1/4,δ=−0.85：距离轴 0.085 < 1/9 单轴超界 ⟹ 丢（乘积 0.165 在旧口径里**被留**并钳到 1/3）"},
        {0.99f, -0.9f, 0.9901f, 9.9503768773f, 9.8518681462f, false, 0.0f, 0.0f, 0.0f,
            "x=0.99,δ=−0.9：朝向轴 9.95 > 9（旧接收面离样本切平面只剩 5.7°）单轴超界 ⟹ 丢"
            "（乘积 9.85 在旧口径里**被留**并钳到 3）"},
        // ── 退化 = 三个 0，且必须被两条带丢掉（与上面"成对判"的 M12/M13 同一条）──────────
        // 旧接收面落在样本的**切平面**上（同高、横挪 1）⟹ cos_prev = 0。
        {-1.0f, -1.0f, 0.0f, 0.0f, 0.0f, false, 0.0f, 0.0f, 0.0f,
            "x=−1,δ=−1（旧接收面落在样本的切平面里）：cos_prev = 0 ⟹ 退化给 0 并被丢弃"},
    };
    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = std::string("Jacobian x=") + std::to_string(r.x) + " delta="
            + std::to_string(r.delta) + " ｜" + r.why;
        c.op = kOpJacobian;
        c.a.pos = {0.0f, 0.0f, 0.0f};                              // 当前接收面
        c.a.nrm = {0.0f, 1.0f, 0.0f};                              // 样本位置
        c.a.rad = {0.0f, -1.0f, 0.0f};                             // 样本法向
        c.b.pos = {r.x, -r.delta, 0.0f};                           // 旧接收面
        // 期望值出处 = **两条轴的闭式定义**（上面那个 D² 推导，手算）+ 规格 §3.2 的两条带；
        // 🔴 不是把 shader 的式子抄一份：抄来的期望与实现同错时本条恒绿。
        c.expected = jacobianExpected(r.wantDist, r.wantCos, r.wantRaw, r.kept, r.wantFinal,
            r.wantDistC, r.wantCosC);
        // 🔴 **两条期望值出处互相核对**（手打闭式 ↔ CPU 第二实现）：任一条自己算错，GPU 对拍
        //    就退化成"两个错一起绿"或"谁也说不清是谁错"。先要求这两条同意，再拿它们去比真模块。
        //    口径与 GPU 比对同一条（相对 1e-5、以 1 兜底），免得这里比 GPU 严、那边比这里松。
        const JacobianExpect cpu = cpuJacobian(c.a.pos, c.b.pos, c.a.nrm, c.a.rad);
        const std::array<float, 7> hand = {r.wantDist, r.wantCos, r.wantRaw,
            r.kept ? 1.0f : 0.0f, r.wantFinal, r.wantDistC, r.wantCosC};
        const std::array<float, 7> mirror = {cpu.distRaw, cpu.cosRaw, cpu.valueRaw,
            cpu.kept ? 1.0f : 0.0f, cpu.valueFinal, cpu.distFinal, cpu.cosFinal};
        const char* slotName[7] = {"dist", "cos", "raw", "kept", "final", "distC", "cosC"};
        for (size_t slot = 0; slot < hand.size(); ++slot) {
            const float a = mirror[slot];
            const float b = hand[slot];
            CHECK_MESSAGE(std::abs(a - b) <= 1e-5f * std::max(1.0f, std::max(std::abs(a), std::abs(b))),
                c.name << " ｜槽 " << slotName[slot] << "：手打闭式 " << b << " 与 CPU 第二实现 "
                    << a << " 不同意");
        }
        cases.push_back(c);
    }
    // 🔴 退化还有第二种形态，而且它**只在**本轮的显式判点上红：两个接收面**都在样本法向的
    // 背面**（样本法向摆成 +y，两个接收面都在它下方）。⚠ 旧实现靠 `saturate` 把两侧的负 cos 都
    // 压成 0，这条**也是丢**（判决相同）—— 本档钉的不是"旧代码漏了"，而是"这条前提现在写在
    // 明处、并且能被红"：只要朝向判点被"简化"成只判一个符号，两个负号相消就给出**正数** 4 与
    // 朝向轴 1 ⟹ 完全在带内 ⟹ 会被"合法地"复用。期望：三个 0 + kept=0。
    // 变异红线 M20：判点若写成「两侧同号」（`cosCur*cosPrev > 0`）或只判一侧，本档给
    // dist=4 / cos=1 / kept=1 ⟹ 红。
    {
        Case c;
        c.name = "Jacobian 退化（两侧都在样本背面）→ 0 且被丢";
        c.op = kOpJacobian;
        c.a.pos = {0.0f, 0.0f, 0.0f};
        c.a.nrm = {0.0f, 1.0f, 0.0f};
        c.a.rad = {0.0f, 1.0f, 0.0f};          // 样本法向 +y：两个接收面都在背面
        c.b.pos = {0.0f, -1.0f, 0.0f};         // 旧接收面（同样在背面）
        c.expected = jacobianExpected(0.0f, 0.0f, 0.0f, false, 0.0f, 0.0f, 0.0f);
        // 前提自证（阳性锚点）：**同一条几何**只把样本翻面（法向 −y）就必须被留 —— 那正是
        // rows[1]（x=0,δ=1）那一档：dist=4 / cos=1 / kept=1 / final=3。⟹ 本档的红只能来自
        // "朝向判点"本身，而不是别的判据顺带把它挡住了（那种情况下本条会假绿）。
        REQUIRE(cases[1].expected[0] == 4.0f);
        REQUIRE(cases[1].expected[3] == 1.0f);
        cases.push_back(c);
    }
    // 阳性锚点：上面那些档必须**彼此不同**，否则"kept 恒 1 / 因子恒 0"这类整体失效看不出来。
    REQUIRE(cases[0].expected[0] != cases[1].expected[0]);
    REQUIRE(cases[1].expected[1] != cases[6].expected[1]);   // 朝向轴确实动过
    REQUIRE(cases[2].expected[3] != cases[3].expected[3]);   // 留/丢两种判决都在
    REQUIRE(cases[1].expected[4] != cases[6].expected[4]);   // 钳后合成值确实分档
    REQUIRE(cases[6].expected[3] == 0.0f);   // doctest 不收 `a && b`（Expression Too Complex）
    REQUIRE(cases[7].expected[3] == 0.0f);   // 两条"新丢旧留"的档都必须真的在丢
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：TargetPdf = lum(BRDF·L·cos)（标准 BRDF 口径，不含采样密度）") {
    // 期望值出处 = `cpuBrdfTimesNoL`（本文件上面的独立第二实现）+ 定义式
    // `t = luminance(L ⊙ brdfTimesNoL)`。🔴 **不再含 `cos/π`**：2026-11-11 之前这条 op 钉的是
    // B′ 的替身 `lum(L)·cos/π`，那一版 target 与材质无关，金属面与暗墙在重采样眼里一样重要。
    // 接收面固定在原点、法向 +y、视线方向 +y（与样本方向分开取，否则 GGX 的 H 退化）。
    const Vec3f rad{0.731f, 0.214f, 0.556f};
    const Vec3f recvNrm{0.0f, 1.0f, 0.0f};
    const Vec3f recvView{0.371f, 0.812f, 0.449f};  // 不归一：shader 侧也不归一（调用点负责单位化）
    const Vec3f viewUnit = norm3(recvView);

    struct Row {
        Vec3f samplePos;
        Vec3f storedNrm;
        float sky;
        Vec3f albedo;
        float metallic;
        float roughness;
        float wantCos;
    };
    // 四档几何 + 三档材质：前两条与旧口径同几何（cos = 1 / 0.8），材质取**纯漫非灰**；
    // 第三条切向（cos = 0 ⟹ BRDF 早退归零）；第四条天空（方向 = −存储法向）。
    const Row rows[] = {
        {{0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 0.0f, {0.72f, 0.31f, 0.18f}, 0.0f, 0.5f, 1.0f},
        {{3.0f, 4.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 0.0f, {0.72f, 0.31f, 0.18f}, 0.0f, 0.5f, 0.8f},
        {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 0.0f, {0.72f, 0.31f, 0.18f}, 0.0f, 0.5f, 0.0f},
        {{0.0f, 1.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 1.0f, {0.11f, 0.62f, 0.93f}, 0.85f, 0.12f, 1.0f},
    };
    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = "TargetPdf cos=" + std::to_string(r.wantCos) + (r.sky > 0.5f ? " (sky)" : "");
        c.op = kOpTargetPdf;
        c.a.pos = r.samplePos;
        c.a.nrm = r.storedNrm;
        c.a.rad = rad;
        c.a.pdf = r.sky;
        c.a.weightSum = r.metallic;   // ↔ 槽 [16]
        c.a.M = r.roughness;          // ↔ 槽 [17]
        c.b.pos = {0.0f, 0.0f, 0.0f};
        c.b.nrm = recvNrm;
        c.b.rad = viewUnit;           // ↔ 槽 [25..27] = 接收面视线方向
        c.b.pdf = r.albedo[0];        // ↔ 槽 [28] = albedo.x
        c.b.weightSum = r.albedo[1];  // ↔ 槽 [29] = albedo.y
        c.b.reserved30 = r.albedo[2]; // ↔ 槽 [30] = albedo.z

        // ── 四条期望值，各自独立算 ──
        const Vec3f L = r.sky > 0.5f
            ? Vec3f{-r.storedNrm[0], -r.storedNrm[1], -r.storedNrm[2]}
            : norm3(r.samplePos);  // 接收面在原点
        const float cosTheta = std::max(0.0f, dot3(recvNrm, L));
        const Vec3f b = cpuBrdfTimesNoL(recvNrm, viewUnit, L, r.albedo, r.metallic, r.roughness);
        const float wantP = cosTheta / kPiCpu;
        c.expected = scalarExpected4(lum3(mul3(rad, b)), cosTheta, lum3(b), wantP);
        // 前提自证（阳性锚点的**可分辨性**半边，逐条对应一条变异）：
        //  · [1] 与 [3] 必须分开 ⟹ 否则 M14（`cosToSolidAnglePdf` 撤掉 /π）不可见；
        //  · [0] 必须不等于 `lum(rad)·[3]`（旧 B′ 口径）⟹ 否则"target 忘了换 BRDF"不可见；
        //  · [0] 必须不等于 `lum(rad)` ⟹ 否则"target 整个不看接收面"不可见。
        if (r.wantCos > 0.5f) {
            REQUIRE(std::abs(c.expected[1] - c.expected[3]) > 0.1f);
            REQUIRE(std::abs(c.expected[0] - lum3(rad) * c.expected[3]) > 1e-3f);
            REQUIRE(std::abs(c.expected[0] - lum3(rad)) > 1e-3f);
        }
        cases.push_back(c);
    }
    // 🔴 材质必须真的改变 target：同几何两档、只换 roughness，[0] 与 [2] 都要动。
    // 少了这一对，"BRDF 里把 metallic/roughness 全忽略"（退化成 `lum(L)·cos`）在上面的
    // 逐档期望里**也可能**被 cpuBrdfTimesNoL 的同一处错掩盖 —— 这里判的是两档互不相同。
    {
        Case base;
        base.name = "TargetPdf roughness 敏感性";
        base.op = kOpTargetPdf;
        base.a.pos = {3.0f, 4.0f, 0.0f};
        base.a.nrm = {0.0f, 1.0f, 0.0f};
        base.a.rad = rad;
        base.b.pos = {0.0f, 0.0f, 0.0f};
        base.b.nrm = recvNrm;
        base.b.rad = viewUnit;
        base.b.pdf = 0.72f;
        base.b.weightSum = 0.31f;
        base.b.reserved30 = 0.18f;
        base.a.weightSum = 0.0f;
        const Vec3f L = norm3(base.a.pos);
        auto expectFor = [&](float rough) {
            const Vec3f b = cpuBrdfTimesNoL(recvNrm, viewUnit, L, {0.72f, 0.31f, 0.18f}, 0.0f, rough);
            return lum3(mul3(rad, b));
        };
        const float rough02 = expectFor(0.2f);
        const float rough09 = expectFor(0.9f);
        // 前提自证：两档的期望**必须**不同（否则本条对"材质不进 BRDF"是瞎的）。
        REQUIRE(std::abs(rough02 - rough09) > 1e-3f);
        base.a.M = 0.2f;
        base.expected = scalarExpected4(rough02, 0.8f, lum3(cpuBrdfTimesNoL(
            recvNrm, viewUnit, L, {0.72f, 0.31f, 0.18f}, 0.0f, 0.2f)), 0.8f / kPiCpu);
        cases.push_back(base);
        Case alt = base;
        alt.name = "TargetPdf roughness 敏感性（粗档）";
        alt.a.M = 0.9f;
        alt.expected = scalarExpected4(rough09, 0.8f, lum3(cpuBrdfTimesNoL(
            recvNrm, viewUnit, L, {0.72f, 0.31f, 0.18f}, 0.0f, 0.9f)), 0.8f / kPiCpu);
        cases.push_back(alt);
    }
    runCases(cases);
}

// ── op17：BRDF 单方向闭式（把 `brdfTimesNoL` 从 target 里**单独摘出来**钉）──────────────────
//
// ## 为什么 op14 不够、必须再来一条
//
// op14 交回的 [0] 是 `lum(L ⊙ b)` —— 一个标量。`b` 写错与"L 的乘法写错"在那里混成一个数，
// 归因不了。本条直接交回 float3 的 `b` 本体，于是三类错各有独立红点：
//   M19 忘了乘 NdotL（`return diffuse + specular`）→ 四档全红（差一个 cos 倍）
//   M20 F0 没用 metallic 混（写成常数 0.04）→ 金属那档红，纯漫档**不红**（这就是分档的意义）
//   M21 GGX 的两处 epsilon 丢了 → 掠射/粗糙档红（`d = 0` 时 0/0）
//   M22 NdotL <= 0 没早退 → 背面那档给 NaN/负数而不是 0
// 期望值出处 = `cpuBrdfTimesNoL`（本文件的独立第二实现，见它上面那段）。
TEST_CASE("restir gi shader 代数：BRDF 单方向闭式（NdotL / F0 / GGX / 背面归零）") {
    const Vec3f n{0.0f, 1.0f, 0.0f};
    const Vec3f v{0.0f, 0.928477f, 0.371391f};  // 与 +y 夹 22°，单位向量

    struct Row {
        const char* name;
        Vec3f v;
        Vec3f l;
        Vec3f albedo;
        float metallic;
        float roughness;
    };
    const Row rows[] = {
        // 正对（L = N = V 附近）：GGX 的 D 项吃满，F0 的差别最明显。
        {"正面 纯漫 中粗糙", {0.0f, 0.928477f, 0.371391f}, {0.0f, 1.0f, 0.0f},
            {0.72f, 0.31f, 0.18f}, 0.0f, 0.5f},
        // 金属档：F0 = albedo，与 M20（F0 不混 metallic）直接对撞。
        {"正面 金属 中粗糙", {0.0f, 0.928477f, 0.371391f}, {0.0f, 1.0f, 0.0f},
            {0.72f, 0.31f, 0.18f}, 1.0f, 0.5f},
        // 掠射 + 极粗：`d` 接近 0，epsilon 在这一档才承重（M21）。
        {"掠射 纯漫 极粗", {0.0f, 0.928477f, 0.371391f}, {0.906f, 0.4227f, 0.0f},
            {0.72f, 0.31f, 0.18f}, 0.0f, 1.0f},
        // 粗糙度**低于** kMinRoughness：验钳制真的发生在构造点（不钳则 a2 = 0 ⟹ D = 0/0）。
        {"正面 纯漫 粗糙归零", {0.0f, 0.928477f, 0.371391f}, {0.0f, 1.0f, 0.0f},
            {0.11f, 0.62f, 0.93f}, 0.0f, 0.0f},
        // 🔴 背面（L 与 N 反向）：必须整条归零，而不是给负数或 NaN。
        // 这一档故意取 **L = −V**（`{0, −0.928477, −0.371391}` = 上面那个 V 取反）：
        // 它同时踩中两件事 —— `NdotL = −0.928 < 0` 要早退，而**没有早退时**
        // `H = normalize(V + L) = normalize(0)` = NaN。取别的背面方向（例如 `{0,−1,0}`）
        // 只满足第一条，NaN 护栏就变成一条没人走的分支。
        {"背面 归零（NaN 护栏）", {0.0f, 0.928477f, 0.371391f}, {0.0f, -0.928477f, -0.371391f},
            {0.72f, 0.31f, 0.18f}, 0.5f, 0.4f},
    };
    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = r.name;
        c.op = kOpBrdfTimesNoL;
        c.a.nrm = n;
        c.b.nrm = r.v;
        c.b.pos = r.l;
        c.a.rad = r.albedo;
        c.a.pdf = r.metallic;
        c.a.weightSum = r.roughness;
        const Vec3f ln = norm3(r.l);
        const Vec3f vn = norm3(r.v);
        const Vec3f want = cpuBrdfTimesNoL(n, vn, ln, r.albedo, r.metallic, r.roughness);
        c.expected = scalarExpected4(want[0], want[1], want[2], dot3(n, ln));
        // 阳性锚点：非背面的三档必须给出**非零**且**互不相同**的 b.x，否则"BRDF 恒 0"
        // 这种整体失效能让上面所有逐档期望恒真。
        if (dot3(n, ln) > 0.0f && std::string(r.name).find("归零") == std::string::npos)
            REQUIRE(want[0] > 0.0f);
        cases.push_back(c);
    }
    // 🔴 反向锚点（M22 的独立红点）：背面那档的期望**必须**恰为 0，而它的 NdotL **必须**为负。
    // 只判"输出 0"会被"实现里也写了早退所以恒 0"糊过去；把 NdotL 一起交回，
    // 就同时钉住了"早退的条件是 NdotL <= 0"而不是"某个别的原因让它为 0"。
    {
        // `back = -v`：既让 `dot(N, L) = -0.928 < 0`（真背面，不是掠射的 0），
        // 又让 `normalize(V + L) = normalize(0)` —— 早退删掉时这一档给 NaN 而不是 0。
        const Vec3f back = norm3(Vec3f{0.0f, -0.928477f, -0.371391f});
        REQUIRE(dot3(n, back) < 0.0f);
        REQUIRE(dot3(v, back) < -0.99f);  // 前提自证：它确实是 V 的反向（NaN 护栏才踩得到）
        REQUIRE(cpuBrdfTimesNoL(n, norm3(v), back, {0.72f, 0.31f, 0.18f}, 0.5f, 0.4f)[0] == 0.0f);
    }
    // 🔴 金属/粗糙的**方向性**判据（不是"互不相同"那么弱）：
    //  · 金属度拉满 ⟹ 漫反射项消失，b 的色度必须**等于 F0 = albedo** 的方向；
    //  · 同一几何下，金属档的 b 与纯漫档的 b **必须**不同（M20 的红点）。
    {
        const Vec3f albedo{0.72f, 0.31f, 0.18f};
        const Vec3f l{0.0f, 1.0f, 0.0f};
        const Vec3f die = cpuBrdfTimesNoL(n, norm3(v), l, albedo, 0.0f, 0.5f);
        const Vec3f metal = cpuBrdfTimesNoL(n, norm3(v), l, albedo, 1.0f, 0.5f);
        REQUIRE(die[0] > 0.0f);
        REQUIRE(metal[0] > 0.0f);
        // 金属面没有漫反射项 ⟹ 逐通道比例应当由 GGX 决定，与 dielectric 的比例**不同**。
        const float ratioDie = die[1] / die[0];
        const float ratioMetal = metal[1] / metal[0];
        REQUIRE(std::abs(ratioDie - ratioMetal) > 1e-3f);
    }
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：材质相似 = 规格 §2.8 的三条判据（三个子判据分别钉）") {
    // 被测 = `restirGiSurfaceKeyOf` + `restirGiSameSurfaceKey`
    //（+ `restirGiSpecularF0`、`restirGiWithinRelativeTolerance`）
    // （引擎真模块）。期望值出处 = `cpuAreMaterialsSimilar`（本文件的独立第二实现，按规格契约手写）。
    // 🔴 三条子判据在 op18 里**分别**交回，所以"整体恒真/恒假"与"某一半写反"分得开；
    //    [4..7] 的亮度输出又钉住 `restirGiSpecularF0` 的 `lerp(0.04, albedo, metallic)` 真的算了。
    struct Row {
        const char* name;
        Vec3f albedoA;
        float metallicA;
        float roughnessA;
        Vec3f albedoB;
        float metallicB;
        float roughnessB;
    };
    const Row rows[] = {
        // 1. 两侧材质完全相同 → 全真。
        {"完全相同", {0.5f, 0.4f, 0.3f}, 0.3f, 0.4f, {0.5f, 0.4f, 0.3f}, 0.3f, 0.4f},
        // 2. roughness 0.2 vs 0.8（同 albedo、同 metallic）→ 只有 roughness 假。
        //    |0.2−0.8| = 0.6 > 0.5·0.8 = 0.4
        {"粗糙度 0.2 vs 0.8", {0.5f, 0.4f, 0.3f}, 0.0f, 0.2f, {0.5f, 0.4f, 0.3f}, 0.0f, 0.8f},
        // 3. roughness 0.4 vs 0.6 → 相对差在 0.5 内（|0.2| ≤ 0.5·0.6 = 0.3）→ 全真。
        {"粗糙度 0.4 vs 0.6", {0.5f, 0.4f, 0.3f}, 0.0f, 0.4f, {0.5f, 0.4f, 0.3f}, 0.0f, 0.6f},
        // 4. 同 albedo {1,1,1}、同 roughness、metallic 0 vs 1 → 只有 specularF0 假。
        //    F0 = 0.04 vs 1.0，亮度差 0.96 > 0.25
        {"金属度 0 vs 1（F0 差 0.96）", {1.0f, 1.0f, 1.0f}, 0.0f, 0.4f,
            {1.0f, 1.0f, 1.0f}, 1.0f, 0.4f},
        // 5. albedo {0.2}、同 roughness、metallic 0 vs 1 → specularF0 真。
        //    F0 = 0.04 vs 0.2，亮度差 0.16 ≤ 0.25
        {"金属度 0 vs 1（F0 差 0.16）", {0.2f, 0.2f, 0.2f}, 0.0f, 0.4f,
            {0.2f, 0.2f, 0.2f}, 1.0f, 0.4f},
        // 6. 同 roughness、metallic=0，albedo 亮度 0.1 vs 0.5 → 只有 albedo 假（0.4 > 0.25）。
        {"albedo 亮度 0.1 vs 0.5", {0.1f, 0.1f, 0.1f}, 0.0f, 0.4f,
            {0.5f, 0.5f, 0.5f}, 0.0f, 0.4f},
        // 7. 同 roughness、metallic=0，albedo 亮度 0.1 vs 0.3 → albedo 真（0.2 ≤ 0.25）。
        {"albedo 亮度 0.1 vs 0.3", {0.1f, 0.1f, 0.1f}, 0.0f, 0.4f,
            {0.3f, 0.3f, 0.3f}, 0.0f, 0.4f},
        // 8. 🔴 **标准比亮度，不比逐通道**：{1,0,0} vs {0,0,1}，metallic=0、同 roughness。
        //    亮度 0.2126 vs 0.0722，差 0.1404 ≤ 0.25 ⟹ 相似。旧的逐通道 0.1 近似会拒
        //    （|1−0| > 0.1），这一档就是它回来的回归锚点。
        {"红 vs 蓝（亮度 0.2126 vs 0.0722）", {1.0f, 0.0f, 0.0f}, 0.0f, 0.4f,
            {0.0f, 0.0f, 1.0f}, 0.0f, 0.4f},
    };

    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = r.name;
        c.op = kOpMaterialSimilar;
        c.a.rad = r.albedoA;   // 本 op 复用为 albedo
        c.a.pdf = r.metallicA; // 本 op 复用为 metallic
        c.a.weightSum = r.roughnessA;
        c.b.rad = r.albedoB;
        c.b.pdf = r.metallicB;
        c.b.weightSum = r.roughnessB;
        c.expected = materialSimilarExpected(cpuAreMaterialsSimilar(
            r.albedoA, r.metallicA, r.roughnessA, r.albedoB, r.metallicB, r.roughnessB));
        cases.push_back(c);
    }

    // 🔴 阳性锚点 + 可分辨性自证：整体恒真 / 整体恒假都必须在中间档露馅，
    //    且三个子判据**各自**至少出现一次 true 和一次 false。
    REQUIRE(cases[0].expected[0] == 1.0f);   // 至少一条 similar=true
    REQUIRE(cases[1].expected[0] == 0.0f);   // 至少一条 similar=false
    // roughness：case0 真 / case1 假
    REQUIRE(cases[0].expected[1] == 1.0f);
    REQUIRE(cases[1].expected[1] == 0.0f);
    REQUIRE(cases[2].expected[1] == 1.0f);   // 0.4 vs 0.6 在相对差内
    // specularF0：case0 真 / case3 假 / case4 真
    REQUIRE(cases[0].expected[2] == 1.0f);
    REQUIRE(cases[3].expected[2] == 0.0f);
    REQUIRE(cases[4].expected[2] == 1.0f);
    // albedo：case0 真 / case5 假 / case6 真
    REQUIRE(cases[0].expected[3] == 1.0f);
    REQUIRE(cases[5].expected[3] == 0.0f);
    REQUIRE(cases[6].expected[3] == 1.0f);
    // 🔴 case7 的回归锚点自证：旧逐通道近似**确实会拒**这一对，而标准亮度判据收。
    REQUIRE(std::abs(1.0f - 0.0f) > kMaterialAlbedoThreshold);  // 逐通道：拒
    REQUIRE(cases[7].expected[3] == 1.0f);                     // 亮度：收
    REQUIRE(cases[7].expected[0] == 1.0f);
    // [4..7] 的期望必须真的随输入变（否则"只判 bool、F0 helper 根本没被调用"也能全绿）。
    REQUIRE(std::abs(cases[3].expected[4] - 0.04f) < 1e-6f);  // metallic=0 ⟹ F0 = 0.04
    REQUIRE(std::abs(cases[3].expected[5] - 1.0f) < 1e-6f);   // metallic=1、albedo=1 ⟹ F0 = 1
    REQUIRE(std::abs(cases[5].expected[6] - 0.1f) < 1e-6f);
    REQUIRE(std::abs(cases[5].expected[7] - 0.5f) < 1e-6f);
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：surface2 的 12+12 bit 材质往返（有效/哨兵/金属度/粗糙度边界）") {
    // 被测 = `restirGiPackSurface0/1/2` + `restirGiUnpackSurface` + `restirGiPackMetalRough`
    // 的真设备侧实现（CPU 期望出处 = `cpuSurfaceMaterialRoundtrip`，按通道契约手写）。
    // 🔴 量化是设计的一部分：容差 = 3e-4（> 半格 1.22e-4），不是 1e-5。拿 1e-5 卡会让
    //    "12-bit 打包"这件事本身变成失败原因，那不是被测对象的缺陷。
    struct Row {
        const char* name;
        Vec3f albedo;
        float metallic;
        float roughness;
        bool valid;
    };
    const Row rows[] = {
        {"valid 往返", {0.72f, 0.31f, 0.18f}, 0.6f, 0.42f, true},
        // invalid：packSurface2 写 `-1.0` 哨兵 ⟹ unpack 出 valid=0 与零材质
        // （albedo/metallic 为 0，roughness 经构造点下限 = 0.03）。
        {"invalid 哨兵", {0.9f, 0.8f, 0.7f}, 0.9f, 0.9f, false},
        {"metallic=0", {0.5f, 0.4f, 0.3f}, 0.0f, 0.5f, true},
        {"metallic=1", {0.5f, 0.4f, 0.3f}, 1.0f, 0.5f, true},
        {"roughness=0.03 下限", {0.5f, 0.4f, 0.3f}, 0.2f, 0.03f, true},
        {"roughness=1.0 上限", {0.5f, 0.4f, 0.3f}, 0.2f, 1.0f, true},
    };
    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = r.name;
        c.op = kOpSurfaceMaterial;
        c.a.rad = r.albedo;      // 本 op 复用为 albedo
        c.a.pdf = r.metallic;    // 本 op 复用为 metallic
        c.a.weightSum = r.roughness;
        c.a.M = r.valid ? 1.0f : 0.0f;  // 本 op 复用为 valid
        c.expected = surfaceMaterialExpected(cpuSurfaceMaterialRoundtrip(
            r.albedo, r.metallic, r.roughness, r.valid));
        c.absTol = kPackTolerance;
        cases.push_back(c);
    }
    // 🔴 阳性锚点 + 可分辨性自证：valid/invalid、金属度两端、粗糙度两端各自都有正反两档，
    //    否则"整体恒 0 / 整体恒 1"或"打包通道全错"也能全绿。
    REQUIRE(cases[0].expected[5] == 1.0f);   // 至少一条 valid
    REQUIRE(cases[1].expected[5] == 0.0f);   // 至少一条 invalid
    REQUIRE(cases[1].expected[0] == 0.0f);   // 无效表面的 albedo = 0（哨兵解出来）
    REQUIRE(cases[1].expected[3] == 0.0f);   // 无效表面的 metallic = 0
    REQUIRE(std::abs(cases[1].expected[4] - kMinRoughness) < 1e-6f);  // roughness 下限
    REQUIRE(cases[0].expected[6] == 1.0f);   // 跑到本分支（同一哨兵每一档都写）
    REQUIRE(cases[2].expected[3] == 0.0f);   // metallic=0 档
    REQUIRE(cases[3].expected[3] == 1.0f);   // metallic=1 档
    REQUIRE(std::abs(cases[4].expected[4] - kMinRoughness) < kPackQuantum);  // 0.03 档
    REQUIRE(cases[5].expected[4] == 1.0f);   // 1.0 档逐位可表示
    // 量化误差必须在一格以内（这条把"pack 其实没做 / unpack 直接返回原值"与"量化正常"分开：
    // 前者误差是 0 但通道语义错，后者落在半格；真正的通道错（高低 12 位互换）差 1 量级）。
    REQUIRE(std::abs(cases[0].expected[3] - 0.6f) < 0.5f * kPackQuantum + 1e-6f);
    REQUIRE(std::abs(cases[0].expected[4] - 0.42f) < 0.5f * kPackQuantum + 1e-6f);
    // albedo 不量化：原样回来（与上面量化项形成对照，防止"连 albedo 也被塞进 12-bit"）。
    REQUIRE(cases[0].expected[0] == 0.72f);
    REQUIRE(cases[0].expected[1] == 0.31f);
    REQUIRE(cases[0].expected[2] == 0.18f);
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：DI 灯采样契约（点光线性衰减 / 方向光远处点 / target 过 BRDF）") {
    // 被测 = `rtgi_di_light.slang` 的三条纯函数（引擎真模块）。期望值出处 =
    // `cpuDiSamplePoint` / `cpuDiSampleDirectional` / `cpuDiTarget`（独立第二实现）。
    // 🔴 Stage 1 只测纯函数；不接图、不读灯 buffer。
    struct Row {
        const char* name;
        CpuDiLight light;
        Vec3f P;
        Vec3f N;
        Vec3f V;
        Vec3f albedo;
        float metallic;
        float roughness;
    };
    const Row rows[] = {
        // 点光：dist=2 / range=10 ⟹ atten = 0.8 ⟹ radiance = 10·0.8 = 8。
        {"点光 range 内", {{0.0f, 2.0f, 0.0f}, {}, {10.0f, 10.0f, 10.0f}, 10.0f, 1u},
            {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
            {0.8f, 0.8f, 0.8f}, 0.0f, 0.5f},
        // 点光：dist=20 / range=5 ⟹ atten = 0 ⟹ radiance = 0，target 也 0。
        {"点光 range 外", {{0.0f, 20.0f, 0.0f}, {}, {10.0f, 10.0f, 10.0f}, 5.0f, 1u},
            {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
            {0.8f, 0.8f, 0.8f}, 0.0f, 0.5f},
        // 点光：dist == range ⟹ max(0, 0) = 0（边界归零，不是负值）。
        {"点光 range 边界", {{0.0f, 5.0f, 0.0f}, {}, {10.0f, 10.0f, 10.0f}, 5.0f, 1u},
            {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
            {0.8f, 0.8f, 0.8f}, 0.0f, 0.5f},
        // 方向光：position = P + (0,1,0)·1e7，normal = dir（照射向），radiance 原样。
        {"方向光", {{}, {0.0f, -1.0f, 0.0f}, {3.0f, 2.0f, 1.0f}, 0.0f, 0u},
            {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
            {0.5f, 0.5f, 0.5f}, 0.0f, 0.5f},
        // target 背面：灯在接收面下方、N 朝上 ⟹ cos = 0 ⟹ target = 0，
        // 而 sample.radiance 仍非零（区分“目标为 0”与“样本为 0”）。
        {"点光背面 target=0", {{0.0f, -2.0f, 0.0f}, {}, {10.0f, 10.0f, 10.0f}, 10.0f, 1u},
            {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
            {0.8f, 0.8f, 0.8f}, 0.0f, 0.5f},
        // 点光距离变化：dist=8 / range=10 ⟹ atten = 0.2（与第 1 档同方向、同 BRDF）。
        {"点光远距离（线性衰减）", {{0.0f, 8.0f, 0.0f}, {}, {10.0f, 10.0f, 10.0f}, 10.0f, 1u},
            {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
            {0.8f, 0.8f, 0.8f}, 0.0f, 0.5f},
    };
    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = r.name;
        c.op = kOpDiLight;
        c.a.pos = r.light.position;
        c.a.nrm = r.light.direction;
        c.a.rad = r.light.radiance;
        c.a.pdf = r.light.range;
        c.a.weightSum = static_cast<float>(r.light.type);
        c.b.pos = r.P;
        c.b.nrm = r.N;
        c.b.rad = r.V;
        c.b.pdf = r.albedo[0];
        c.b.weightSum = r.albedo[1];
        c.b.reserved30 = r.albedo[2];
        c.a.M = r.metallic;
        c.a.age = r.roughness;
        const CpuDiSample sample = r.light.type == 0u
            ? cpuDiSampleDirectional(r.light, r.P)
            : cpuDiSamplePoint(r.light, r.P);
        const float target = cpuDiTarget(sample, r.P, norm3(r.N), norm3(r.V),
            r.albedo, r.metallic, r.roughness);
        c.expected = diLightExpected(sample, target);
        cases.push_back(c);
    }
    // 🔴 阳性锚点 + 可分辨性：点光/方向光各至少一条非零；range 外与背面各一条 target=0；
    //    所有档 solidAnglePdf 必须是 1（两条都是 delta 光）。
    REQUIRE(cases[0].expected[6] > 0.0f);   // 点光 radiance 非零
    REQUIRE(cases[3].expected[6] > 0.0f);   // 方向光 radiance 非零
    REQUIRE(cases[1].expected[10] == 0.0f); // range 外 target = 0
    REQUIRE(cases[2].expected[10] == 0.0f); // range 边界 target = 0
    REQUIRE(cases[4].expected[6] > 0.0f);   // 背面：样本非零……
    REQUIRE(cases[4].expected[10] == 0.0f); // ……但 target = 0（cos 判据在承重）
    for (const Case& c : cases)
        REQUIRE(c.expected[9] == 1.0f);
    // 方向光的远处点与法向：position = P + (0,1,0)·1e7、normal = dir。
    REQUIRE(std::abs(cases[3].expected[0] - 1.0f) < 1e-3f);
    REQUIRE(std::abs(cases[3].expected[1] - 1.0e7f) < 1.0f);
    REQUIRE(std::abs(cases[3].expected[4] + 1.0f) < 1e-6f);
    // 点光法向指向接收面：灯在 +y，normal = (0,-1,0)。
    REQUIRE(std::abs(cases[0].expected[4] + 1.0f) < 1e-6f);
    // 距离变化必须是**线性衰减**：第 1 档 atten 0.8、第 6 档 0.2 ⟹ target 比 = 4。
    // 若误抄成 flux/d²，这个比会是 16（8²/2²）。这条就是灯模型的回归锚点。
    REQUIRE(cases[0].expected[10] > 0.0f);
    const float ratio = cases[0].expected[10] / cases[5].expected[10];
    REQUIRE(std::abs(ratio - 4.0f) < 1e-3f);
    // [11] = “跑到本分支”的哨兵。
    for (const Case& c : cases)
        REQUIRE(c.expected[11] == 1.0f);
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：DI reservoir 按规格 §2.4 的六字段布局编码（**真模块** 2026-11-13）") {
    // 被测 = `rtgi_di_reservoir.slang` 的 encode/decode/combine/finalize/stream（引擎真模块）。
    // 期望值出处 = 上面 `DiResSpec` 一族（按规格 §2.4 的通道表手写，不抄 shader）。
    // 🔴 这一条钉三件事：① 两张 RGBA32_UINT 的通道布局（第一张 = 样本身份与权重、
    //    第二张 = `(M, age, 0, 0)`）；② 两个**本仓自己定**的口径——M/age 不压位、
    //    **没有有效位**（有效性解码后现算）；③ 可见性复用已删除 ⟹ store/reuse 两个子模式
    //    是"不适用"空槽（编号不复用，规格 §9 第 31 行）。
    const DiResSpec base{/*lightIndex=*/3u, /*u=*/0.25f, /*v=*/0.75f, /*weightSum=*/2.5f,
        /*M=*/16.0f, /*targetPdf=*/0.4f, /*age=*/3u};

    const auto setBase = [](Case& c, const DiResSpec& r) {
        c.a.pdf = static_cast<float>(r.lightIndex);
        c.a.pos = {r.u, r.v, 0.0f};
        c.a.weightSum = r.weightSum;
        c.a.M = r.M;
        c.a.nrm = {r.targetPdf, 0.0f, 0.0f};
        c.a.rad = {0.0f, 0.0f, 0.0f};
        c.a.age = static_cast<float>(r.age);
    };
    const auto setIncoming = [](Case& c, const DiResSpec& r) {
        c.b.pdf = static_cast<float>(r.lightIndex);
        c.b.pos = {r.u, r.v, r.M};
        c.b.weightSum = r.weightSum;
        c.b.nrm = {r.targetPdf, 0.0f, 0.0f};
        c.b.rad = {0.0f, 0.0f, 0.0f};
        c.b.reserved30 = static_cast<float>(r.age);
    };
    // pack 子模式的期望向量（槽序见测试 shader 文件头 op21）：重量 / 目标密度落在第一张的
    // x、y（无损位），样本身份落在 z、w，第二张只装 M/age（后两格保留恒 0）。
    const auto packExpected = [](const DiPackedBits& b) {
        return std::array<float, kOutFloats>{static_cast<float>(b.lightIndex),
            static_cast<float>(b.lightIndexHighBit), static_cast<float>(b.uvLow),
            static_cast<float>(b.uvHigh), b.weightSum, b.targetPdf, static_cast<float>(b.M),
            static_cast<float>(b.age), static_cast<float>(b.reservedZ),
            static_cast<float>(b.reservedW), 0.0f, 0.0f, 0.0f, 1.0f,
            b.valid ? 1.0f : 0.0f, 1.0f};
    };

    std::vector<Case> cases;
    // ── sub 0：pack 的通道布局（C++ 按 §2.4 的通道表独立算）──
    {
        Case c;
        c.name = "pack 通道布局（六字段 / 灯下标无有效位 / res1 后两格恒 0）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResPack);
        setBase(c, base);
        const DiPackedBits b = cpuDiPackBits(base);
        c.expected = packExpected(b);
        cases.push_back(c);
    }
    {
        // **不压位**：M 20000（旧 14 位口径会变 16383）、age 1000（旧 8 位口径变 255）。
        DiResSpec wide = base;
        wide.M = 20000.0f;
        wide.age = 1000u;
        Case c;
        c.name = "pack 不压位（M/age 都按 32 位）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResPack);
        setBase(c, wide);
        const DiPackedBits b = cpuDiPackBits(wide);
        c.expected = packExpected(b);
        cases.push_back(c);
    }
    {
        // 无效 reservoir（weightSum = 0）：有效性是**现算**的判据 ⟹ [14] = 0。
        DiResSpec killed = base;
        killed.weightSum = 0.0f;
        Case c;
        c.name = "pack 现算有效性（weightSum=0 ⟹ 无效）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResPack);
        setBase(c, killed);
        const DiPackedBits b = cpuDiPackBits(killed);
        c.expected = packExpected(b);
        cases.push_back(c);
    }
    // ── sub 1：unpack（手工组装两张字）──
    {
        const DiUnpackInput in{/*uvLow=*/0x1234u, /*uvHigh=*/0xABCDu, /*lightIndex=*/5u,
            /*weightSum=*/1.25f, /*targetPdf=*/0.5f, /*M=*/400u, /*age=*/200u};
        const DiResSpec u = cpuDiUnpack(in);
        Case c;
        c.name = "unpack（uint32 M/age 原值 + uv 定点）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResUnpack);
        c.a.pos = {static_cast<float>(in.uvLow), static_cast<float>(in.uvHigh),
            static_cast<float>(in.lightIndex)};
        c.a.nrm = {in.weightSum, in.targetPdf, 0.0f};
        c.a.rad = {static_cast<float>(in.M), static_cast<float>(in.age), 0.0f};
        c.a.pdf = 0.0f;
        c.a.weightSum = 0.0f;
        c.a.M = 0.0f;
        c.a.age = 0.0f;
        c.expected = {static_cast<float>(u.lightIndex), u.u, u.v, u.weightSum, u.M, u.targetPdf,
            static_cast<float>(u.age), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    }
    // ── sub 2：流进一条已收尾的上游（不选中 / 选中；age 跟着样本走；不碰 pairwise 记账）──
    {
        const DiResSpec inc{/*lightIndex=*/11u, 0.0f, 0.0f, /*weightSum=*/0.05f, /*M=*/1.0f,
            /*targetPdf=*/9.0f, /*age=*/7u};
        const auto [r, selected] = cpuDiMergeUpstream(base, inc, 0.99f, 0.01f);
        Case c;
        c.name = "上游不选中（两条账累加，age 不动，记账不动）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResMergeUpstream);
        c.random = 0.99f;
        c.targetPdf = 0.01f;
        setBase(c, base);
        setIncoming(c, inc);
        c.expected = {static_cast<float>(r.lightIndex), r.weightSum, r.M, r.targetPdf,
            static_cast<float>(r.age), selected ? 1.0f : 0.0f, r.canonicalCredit, 1.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    }
    {
        const DiResSpec inc{/*lightIndex=*/11u, /*u=*/0.5f, /*v=*/0.25f, /*weightSum=*/1.5f,
            /*M=*/8.0f, /*targetPdf=*/2.0f, /*age=*/7u};
        const auto [r, selected] = cpuDiMergeUpstream(base, inc, 0.0f, 3.5f);
        Case c;
        c.name = "上游选中（age 跟着样本拷）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResMergeUpstream);
        c.random = 0.0f;
        c.targetPdf = 3.5f;
        setBase(c, base);
        setIncoming(c, inc);
        c.expected = {static_cast<float>(r.lightIndex), r.weightSum, r.M, r.targetPdf,
            static_cast<float>(r.age), selected ? 1.0f : 0.0f, r.canonicalCredit, 1.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    }
    // ── sub 3：朴素 finalize ──
    {
        const DiResSpec r = cpuDiClose(base);
        Case c;
        c.name = "finalize 闭式";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResClose);
        setBase(c, base);
        c.expected = {r.weightSum, r.M, r.targetPdf, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    }
    // ── sub 4：spatial 自证（同一 finalized reservoir 合并两次 → weightSum 回到原值、M 翻倍）──
    {
        const DiResSpec r = cpuDiSpatialSame(base);
        Case c;
        c.name = "spatial 自证：同一 finalized reservoir 合并两次";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResSpatialSame);
        setBase(c, base);
        c.expected = {r.weightSum, r.M, r.targetPdf, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        REQUIRE(std::abs(r.weightSum - base.weightSum) < 1e-5f);
        REQUIRE(std::abs(r.M - 2.0f * base.M) < 1e-5f);
        cases.push_back(c);
    }
    // ── sub 5/6：storeVisibility / reuseVisibility **已删除**（2026-11-13，可见性复用整体下线）。
    // 编号保留、分支"不适用"：设备侧全部槽写 0（只有 [15]=1），期望值同样全 0。
    // 🔴 这就是"编号保留但不复用"的机器形式：旧日志/旧案号指到 5/6 时不该打到别的子模式。
    for (const uint32_t retired : {kDiResStoreVisibility, kDiResReuseVisibility}) {
        Case c;
        c.name = retired == kDiResStoreVisibility
            ? "sub5 保留槽：storeVisibility 已删除（不适用）"
            : "sub6 保留槽：reuseVisibility 已删除（不适用）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(retired);
        setBase(c, base);
        std::array<float, kOutFloats> e{};
        e[15] = 1.0f;  // 跑到本分支的标记（其余恒 0）
        c.expected = e;
        cases.push_back(c);
        REQUIRE(c.expected[0] == 0.0f);
    }
    // ── sub 7：bias-corrected finalize（选中/不选中/piSum=0/pi=0）──
    {
        const float piSum0 = base.targetPdf * base.M + 0.3f * 8.0f;
        const auto addBiasCase = [&](const char* name, float pi, float piSum) {
            const DiResSpec r = cpuDiCloseBiasCorrected(base, pi, piSum);
            Case c;
            c.name = name;
            c.op = kOpDiReservoir;
            c.selectedTargetPdf = static_cast<float>(kDiResCloseBias);
            c.random = pi;
            c.targetPdf = piSum;
            setBase(c, base);
            c.expected = {r.weightSum, r.M, r.targetPdf, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
            cases.push_back(c);
        };
        addBiasCase("bias-corrected 不选中", base.targetPdf, piSum0);
        addBiasCase("bias-corrected 选中（pi=temporalP）", 0.3f, piSum0);
        addBiasCase("bias-corrected piSum=0", 0.3f, 0.0f);
        addBiasCase("bias-corrected pi=0", 0.0f, piSum0);
    }

    // 🔴 阳性锚点 + 可分辨性（索引按上面 push 顺序）：
    //   [0]=pack 通道布局、[1]=pack 不压位、[2]=pack 现算有效性、[3]=unpack、
    //   [4]=combine 不选中、[5]=combine 选中、[6]=finalize、[7]=spatial、
    //   [8]=store（已删，空槽）、[9]=reuse（已删，空槽）、[10..13]=bias、[14]=boiling 空槽。
    // ── 三条"本仓自己定的口径"各有一条**能真红**的锚点（旧布局的读法写在括号里）──
    REQUIRE(cases[0].expected[1] == 0.0f);    // 灯下标字的 bit31 恒 0：**没有有效位**
                                             // （旧布局对有效 reservoir 恒 1 ⟹ 塞回位就红）
    REQUIRE(cases[0].expected[6] == base.M);  // M 在 res1.x（原值，不压位）
    REQUIRE(cases[0].expected[7] == static_cast<float>(base.age));  // age 在 res1.y（原值）
    REQUIRE(cases[0].expected[8] == 0.0f);    // res1.z 保留槽恒 0（原屏幕距离位）
    REQUIRE(cases[0].expected[9] == 0.0f);    // res1.w 保留槽恒 0
    REQUIRE(cases[1].expected[6] == 20000.0f);  // **M 不压 14 位**（旧口径 16383）
    REQUIRE(cases[1].expected[7] == 1000.0f);   // age 不压 8 位（旧口径 255）
    // 有效性 = 解码后**现算**的判据：同一条 pack 路径，[14] 跟着三条判据走（没有位可查）。
    REQUIRE(cases[0].expected[14] == 1.0f);
    REQUIRE(cases[2].expected[14] == 0.0f);   // weightSum=0 ⟹ 无效
    // unpack：uv 定点 + uint32 的 M/age 各自原值回来。
    REQUIRE(cases[3].expected[0] == 5.0f);      // lightIndex
    REQUIRE(cases[3].expected[3] == 1.25f);     // weightSum
    REQUIRE(cases[3].expected[4] == 400.0f);    // M
    REQUIRE(cases[3].expected[5] == 0.5f);      // targetPdf
    REQUIRE(cases[3].expected[6] == 200.0f);    // age
    // combine / finalize / spatial /（已删的 store/reuse 空槽）/ bias。
    REQUIRE(cases[5].expected[5] == 1.0f);   // combine 选中
    REQUIRE(cases[4].expected[5] == 0.0f);   // combine 不选中
    REQUIRE(cases[5].expected[0] == 11.0f);  // 选中 ⟹ lightIndex 拷 incoming
    REQUIRE(cases[5].expected[4] == 7.0f);   // age 跟着样本拷
    REQUIRE(cases[4].expected[4] == static_cast<float>(base.age));  // 不选中 ⟹ age 保留 base
    // 🔴 保留槽 8/9（storeVisibility / reuseVisibility 已删除）：输入摆位进来也必须恒 0。
    REQUIRE(cases[8].expected[0] == 0.0f);
    REQUIRE(cases[9].expected[0] == 0.0f);
    REQUIRE(cases[10].expected[0] > 0.0f);   // bias 不选中
    REQUIRE(cases[11].expected[0] > 0.0f);   // bias 选中
    REQUIRE(std::abs(cases[10].expected[0] - cases[11].expected[0]) > 1e-4f);
    REQUIRE(cases[12].expected[0] == 0.0f);  // piSum=0
    REQUIRE(cases[13].expected[0] == 0.0f);  // pi=0

    // ── sub 9（保留槽）：旧判据的输入摆位进来，**不许**再产生判据 ──
    // 2026-11-13 删除沸腾过滤之后，`rtgi_di_reservoir.slang` 里已经没有 `diReservoirShouldBoil`
    // ⟹ 该子模式 = "不适用"，全部槽写 0，只留 [15]=1。
    // 🔴 摆位刻意取**旧判据会判 true 的那组**（weight 远高于 average、strength = 0.2 ⟹ 41×）：
    //   若有人把判据接回来，[0] 会从 0 变 1 ⟹ 本条红。这就是"编号保留但不复用"的机器形式。
    {
        Case c;
        c.name = "sub9 保留槽：旧判据输入恒 0（不适用）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResBoiling);
        c.random = 1.0e6f;      // 原语义 = weight
        c.targetPdf = 1.0f;     // 原语义 = average（1e6 ≫ 41·1）
        c.a.pdf = 0.2f;         // 原语义 = strength
        std::array<float, kOutFloats> e{};
        e[15] = 1.0f;           // 跑到本分支的标记（其余恒 0）
        c.expected = e;
        cases.push_back(c);
        REQUIRE(c.expected[0] == 0.0f);
    }
    // ── sub 10：bias-corrected 同值自证（pi = targetPdf、piSum = targetPdf·M）──
    {
        DiResSpec naive = cpuDiClose(base);
        DiResSpec bc = cpuDiCloseBiasCorrected(base, base.targetPdf, base.targetPdf * base.M);
        REQUIRE(std::abs(naive.weightSum - bc.weightSum)
            <= 1e-6f * std::max(1.0f, std::abs(naive.weightSum)));
        Case c;
        c.name = "bias 同值自证（与朴素 finalize 相等）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResBiasSame);
        setBase(c, base);
        c.expected = {naive.weightSum, bc.weightSum, 1.0f, naive.M, 1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    }

    // ── sub 11：diMFactor（= 规格 §4.3 的 `MFactor`）──
    {
        struct Row {
            const char* name;
            float q0, q1;
        };
        const Row rows[] = {
            {"MFactor q0=0 → 1", 0.0f, 5.0f},
            {"MFactor q1==q0 → 1", 2.0f, 2.0f},
            {"MFactor q1=0 → 0", 2.0f, 0.0f},
            {"MFactor ratio=0.5 → 0.5^8", 2.0f, 1.0f},
            {"MFactor q0<0 → 1", -1.0f, 5.0f},
        };
        for (const Row& row : rows) {
            Case c;
            c.name = row.name;
            c.op = kOpDiReservoir;
            c.selectedTargetPdf = static_cast<float>(kDiResShrink);
            c.random = row.q0;
            c.targetPdf = row.q1;
            c.expected = {cpuDiCandidateShrink(row.q0, row.q1), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
            cases.push_back(c);
        }
    }
    // ── sub 12：diPairwiseMisWeight（= 规格 §4.3 的 `Balance`）──
    {
        struct Row {
            const char* name;
            float w0, w1, m0, m1;
        };
        const Row rows[] = {
            {"pairwise balance=0 → 0", 0.0f, 0.0f, 1.0f, 1.0f},
            {"pairwise m0·w0=0 → 0", 1.0f, 0.0f, 0.0f, 1.0f},
            {"pairwise 对称 → 0.5", 1.0f, 1.0f, 1.0f, 1.0f},
            {"pairwise 非对称 (6/7)", 2.0f, 1.0f, 3.0f, 1.0f},
        };
        for (const Row& row : rows) {
            Case c;
            c.name = row.name;
            c.op = kOpDiReservoir;
            c.selectedTargetPdf = static_cast<float>(kDiResShare);
            c.random = row.w0;
            c.targetPdf = row.w1;
            c.numerator = row.m0;
            c.a.pdf = row.m1;
            c.expected = {cpuDiBalanceShare(row.w0, row.w1, row.m0, row.m1), 1.0f, 0.0f,
                0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
            cases.push_back(c);
        }
    }
    // ── sub 13：流进一条原始候选（选中/不选中；M 记 candidates、不碰 pairwise 记账）──
    {
        const DiResSpec inc{/*lightIndex=*/11u, /*u=*/0.5f, /*v=*/0.25f,
            /*weightSum=*/1.5f, /*M=*/8.0f, /*targetPdf=*/2.0f, /*age=*/7u};
        const auto addRaw = [&](const char* name, float random, float target,
                                float sourcePdf, float candidates) {
            const auto st = cpuDiMergeRaw(base, inc, random, target, sourcePdf, candidates);
            Case c;
            c.name = name;
            c.op = kOpDiReservoir;
            c.selectedTargetPdf = static_cast<float>(kDiResMergeRaw);
            c.random = random;
            c.targetPdf = target;
            c.numerator = sourcePdf;
            c.denominator = candidates;
            setBase(c, base);
            setIncoming(c, inc);
            c.expected = {static_cast<float>(st.r.lightIndex), st.r.weightSum, st.r.M,
                st.r.targetPdf, static_cast<float>(st.r.age), st.selected ? 1.0f : 0.0f,
                st.r.canonicalCredit, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
            cases.push_back(c);
        };
        // 🔴 输入取**二进制可精确表示**的比值（3.5 ÷ 0.5 = 7.0）：CPU 的 `pow` / `clamp` 与 GPU
        // 不同源（`kDiResShrink` / `kDiResShare` 两档就是靠 1e-5 容差过的），这一档不该再叠一层
        // 舍入差 —— 它要钉的是"M 记的是 candidates、不是 incoming.M"这条**记账口径**。
        // 选中：random=0 ⟹ 选中 incoming；M 增 += candidates(3)，不是 incoming.M(8)。
        addRaw("raw 候选选中（M 用 candidates，不是 incoming.M）", 0.0f, 3.5f, 0.5f, 3.0f);
        // 不选中：两条账仍累加，样本属性保留 base。
        addRaw("raw 候选不选中（两条账仍累加）", 0.99f, 1.0f, 2.0f, 1.0f);
        REQUIRE(std::abs(cases[cases.size() - 2].expected[1] - (base.weightSum + 7.0f)) < 1e-6f);
        REQUIRE(std::abs(cases[cases.size() - 2].expected[2] - (base.M + 3.0f)) < 1e-6f);
        REQUIRE(cases[cases.size() - 2].expected[5] == 1.0f);
        REQUIRE(cases[cases.size() - 1].expected[5] == 0.0f);
        REQUIRE(cases[cases.size() - 2].expected[6] == 0.0f);  // 流入动作不碰 pairwise 记账
        REQUIRE(cases[cases.size() - 2].expected[4] == 7.0f);  // age 跟着 incoming 拷
    }
    // ── sub 14：pairwise 序列（中心样本 + 0 或 1 个合格邻居）──
    {
        const DiResSpec inc{/*lightIndex=*/11u, /*u=*/0.5f, /*v=*/0.25f,
            /*weightSum=*/1.5f, /*M=*/8.0f, /*targetPdf=*/2.0f, /*age=*/7u};
        const auto addPairwise = [&](const char* name, float nn, float nc, float cn, float cc,
                                     uint32_t counted, float random) {
            DiResSpec state{};
            // 🔴 与引擎侧同形：**没有**合格邻居时根本不存在合并步。旧探针在这里无条件合一次再把
            // 记账覆盖成 1 —— 那是生产里走不到的序列（计数为 0 就意味着循环一次都没走到合并）。
            if (counted > 0u) {
                const DiPairwiseTargetsSpec targets{nn, nc, cn, cc};
                const auto plan = cpuDiPairwiseMergePlan(inc, base, targets, counted);
                state = cpuDiMergePairwiseNeighbor(state, inc, plan, targets.neighborOnCenter,
                    random).r;
            }
            // 与 shader 同一派生：`frac(random * 0.6180339887 + 0.5)`（< 1 ⟹ frac 即本体）。
            const float secondRandom = random * 0.6180339887f + 0.5f;
            const auto canon = cpuDiReweightCenter(state, base, secondRandom, counted);
            const DiResSpec out = cpuDiClosePairwise(canon.r, counted);
            Case c;
            c.name = name;
            c.op = kOpDiReservoir;
            c.selectedTargetPdf = static_cast<float>(kDiResPairwiseSeq);
            c.random = random;
            c.targetPdf = nn;
            c.numerator = nc;
            c.denominator = cn;
            setBase(c, base);
            setIncoming(c, inc);
            c.a.pos = {cc, static_cast<float>(counted), 0.0f};
            c.expected = {static_cast<float>(out.lightIndex), out.weightSum, out.M, out.targetPdf,
                static_cast<float>(out.age), out.canonicalCredit, 1.0f, 0.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
            cases.push_back(c);
            return out;
        };
        const DiResSpec a = addPairwise("pairwise（中心 + 1 个合格邻居）", 3.0f, 2.5f,
            1.5f, 0.4f, 1u, 0.3f);
        const DiResSpec b = addPairwise("pairwise 两步（换 nn ⟹ 结果不同）", 30.0f, 2.5f,
            1.5f, 0.4f, 1u, 0.3f);
        // 阳性锚点 + 可分辨性：canonicalCredit 确实被累加；换 nn 结果必须变。
        REQUIRE(a.canonicalCredit > 0.0f);
        REQUIRE(std::abs(a.weightSum - b.weightSum) > 1e-6f);
    }

    // ── sub 15：temporal 的合并序列（规格 §4.2 第 ⑤ 步）──
    // 🔴 这一档是「只有候选数」那条流（initial 的遮挡产物，规格 §4.1）**唯一**的数值落点：
    //   initial 本体要 TLAS + G-buffer，探针进不去，那边只有源树判据；这里能吃真模块的代数，
    //   所以下面四档把那条流的全部后果各钉一件事：
    //     ① 它自己不占选中位（选中判据是严格小于 ⟹ 权重增量 0 永远不比赢），
    //     ② 它把 `M` 交进候选池（`historyLimit` / `piSum` 因此拿到 16 而不是 0 —— 本刀的目的），
    //     ③ 首条候选的随机数换值（0 / 0.5 / 0.999）交出**同一张**结果 ⟹ `kFirstCandidateRandom`
    //       是"必选中"的写法而不是调参（规格 §4.2），
    //     ④ 两边都没选中时，输出**仍然**过不了 `diReservoirIsValid`、只过 `diReservoirHasCandidates`
    //       ⟹ spatial / final 照旧拒它（放宽的只有 temporal 的入口，不是有效性本身）。
    {
        // 手算全部用二进制可精确表示的数（权重增量 75、piSum 274、分母 411 都是整数），
        // 这样期望值是**算出来的**而不是拟合出来的。
        const DiResSpec countOnly{/*lightIndex=*/0u, /*u=*/0.0f, /*v=*/0.0f, /*weightSum=*/0.0f,
            /*M=*/16.0f, /*targetPdf=*/0.0f, /*age=*/0u};
        const DiResSpec curValid{/*lightIndex=*/7u, 0.0f, 0.0f, /*weightSum=*/0.2f,
            /*M=*/16.0f, /*targetPdf=*/0.5f, /*age=*/0u};
        const DiResSpec hist{/*lightIndex=*/3u, 0.0f, 0.0f, /*weightSum=*/0.25f, /*M=*/200.0f,
            /*targetPdf=*/2.0f, /*age=*/6u};   // age = 6：生产里 temporal 已把它 +1 过
        const auto addTemporal = [&](const char* name, const DiResSpec& cur, const DiResSpec& h,
                                     float firstRandom, float histRandom, float tHist,
                                     float temporalP, float prevM) {
            const auto st = cpuDiTemporalSeq(cur, h, firstRandom, histRandom, tHist, temporalP,
                prevM);
            Case c;
            c.name = name;
            c.op = kOpDiReservoir;
            c.selectedTargetPdf = static_cast<float>(kDiResTemporalSeq);
            c.random = histRandom;
            c.targetPdf = tHist;
            c.numerator = temporalP;
            c.denominator = prevM;
            setBase(c, cur);
            c.a.pos = {cur.u, cur.v, firstRandom};  // A.pos.z = 首条候选的随机数
            setIncoming(c, h);
            const bool valid = st.r.M > 0.0f && st.r.targetPdf > 0.0f && st.r.weightSum > 0.0f
                && st.r.lightIndex < kDiTestMaxLights;
            c.expected = {static_cast<float>(st.r.lightIndex), st.r.weightSum, st.r.M,
                st.r.targetPdf, static_cast<float>(st.r.age), st.selectedCur ? 1.0f : 0.0f,
                st.selectedHist ? 1.0f : 0.0f, valid ? 1.0f : 0.0f,
                st.r.M > 0.0f ? 1.0f : 0.0f, st.pi, st.piSum, 0.0f, 0.0f, 0.5f, 0.0f, 1.0f};
            cases.push_back(c);
            return st;
        };
        // ①② 本帧被遮挡（count-only）而历史可用 ⟹ **接到历史**：身份 = 历史那条灯（3）、
        //    M = 16 + 200、pi = temporalP（上一帧那个面上的 target）。
        const auto occluded = addTemporal("temporal 序列（本帧只有候选数 + 历史可用）",
            countOnly, hist, 0.5f, 0.4f, 1.5f, 1.25f, 200.0f);
        REQUIRE(occluded.selectedCur == false);            // ① 它自己不占选中位
        REQUIRE(occluded.selectedHist == true);
        REQUIRE(occluded.r.lightIndex == 3u);              // 样本身份来自历史
        REQUIRE(occluded.r.targetPdf == 1.5f);             // 在当前面上现算的那个 t̂
        REQUIRE(occluded.r.M == 216.0f);                   // ② 本帧的 16 条候选进了池子
        REQUIRE(occluded.pi == 1.25f);
        REQUIRE(occluded.piSum == 274.0f);
        REQUIRE(std::abs(occluded.r.weightSum - 93.75f / 411.0f) <= 1e-6f);
        // ③ 首条候选的随机数换值 ⟹ 逐槽同值（`kFirstCandidateRandom` 不是旋钮）。
        const auto first0 = addTemporal("temporal 序列（首条随机数 0）",
            countOnly, hist, 0.0f, 0.4f, 1.5f, 1.25f, 200.0f);
        const auto first999 = addTemporal("temporal 序列（首条随机数 0.999）",
            countOnly, hist, 0.999f, 0.4f, 1.5f, 1.25f, 200.0f);
        for (const auto& other : {first0, first999}) {
            REQUIRE(other.selectedCur == occluded.selectedCur);
            REQUIRE(other.selectedHist == occluded.selectedHist);
            REQUIRE(other.r.lightIndex == occluded.r.lightIndex);
            REQUIRE(other.r.weightSum == occluded.r.weightSum);   // 位相同（同一条式子）
            REQUIRE(other.r.M == occluded.r.M);
            REQUIRE(other.piSum == occluded.piSum);
        }
        // 对照档：本帧**有**样本时首条必选中（selectedCur = true），而权重和里带着它自己那一份
        // ⟹ 上面那条"不占选中位"不是本档恒真的（真随机数换 0.4 之外也会改结果）。
        const auto withSample = addTemporal("temporal 序列（本帧有样本 ⟹ 首条选中）",
            curValid, hist, 0.5f, 0.4f, 1.5f, 1.25f, 200.0f);
        REQUIRE(withSample.selectedCur == true);
        REQUIRE(withSample.r.M == occluded.r.M);                  // M 与档无关
        REQUIRE(std::abs(withSample.r.weightSum - occluded.r.weightSum) > 1e-4f);
        // ④ 两边都给不出权重（历史的样本在当前面上 target = 0）⟹ 谁都没选中：输出仍是
        //    "只有候选数"（M = 216），`isValid` 假、`hasCandidates` 真。
        const auto nothing = addTemporal("temporal 序列（两侧权重都是 0 ⟹ 只留候选数）",
            countOnly, hist, 0.5f, 0.4f, 0.0f, 1.25f, 200.0f);
        REQUIRE(nothing.selectedCur == false);
        REQUIRE(nothing.selectedHist == false);
        REQUIRE(nothing.r.lightIndex == 0u);
        REQUIRE(nothing.r.weightSum == 0.0f);   // 收尾的"分母 0 ⟹ 恰为 0"那一支（§9 第 16 行）
        REQUIRE(nothing.pi == 0.0f);
        REQUIRE(nothing.piSum == 250.0f);        // 只剩上一帧面那一格（1.25 · 200）
        REQUIRE(cases[cases.size() - 1].expected[7] == 0.0f);  // diReservoirIsValid ⟹ 假
        REQUIRE(cases[cases.size() - 1].expected[8] == 1.0f);  // diReservoirHasCandidates ⟹ 真
        // 本档必须把具名常量的值原样交回（[13] = 0.5）：改 leaf 里那个字 ⟹ 五条期望一起红。
        // 范围按**本档实际加的条数**取（写死条数 = 加一条用例就把别人家的槽位卷进来判，
        // 本轮第一次跑就是这么红的：sub 14 的期望向量 [13] 是 0）。
        const size_t firstTemporalSeq = cases.size() - 5;
        for (size_t i = firstTemporalSeq; i < cases.size(); ++i) {
            // 先确认"这几条确实是我这一档"（写死条数会把别人家的期望向量卷进来判 —— 本轮第一次
            // 跑就是这么红的：sub 14 的 [13] 是 0，多算一条就把它的向量拖进来了）。
            REQUIRE(cases[i].op == kOpDiReservoir);
            REQUIRE(cases[i].selectedTargetPdf == static_cast<float>(kDiResTemporalSeq));
            REQUIRE(cases[i].expected[13] == 0.5f);
        }
    }

    for (const Case& c : cases)
        REQUIRE(c.expected[15] == 1.0f);
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：表面匹配 = 规格 §3.2 的线性视深相对差（法向 / 深度 / 零阈值）") {
    // 被测 = `restirGiSameReceiverSurface` + `restirGiWithinRelativeTolerance`（引擎真模块）。
    // 期望值出处 = 规格 §3.2 的两条式：
    //   `dot(theirNorm, ourNorm) >= normalThreshold`
    //   `threshold <= 0 || |ref − cand| <= threshold · max(ref, cand)`
    // 🔴 这里钉的是**规格口径**，不是旧的世界距离代理：视深是 view-space z（clip.w），
    //    两帧之间用 `prevViewProj * P` 的 `.w` 作为 expectedPrevLinearDepth。
    constexpr float kNormalThresholdDefault = 0.6f;
    constexpr float kDepthThresholdDefault = 0.1f;

    struct Row {
        const char* name;
        std::array<float, 3> ourNrm;
        std::array<float, 3> theirNrm;
        float ourDepth;
        float theirDepth;
        float normalThreshold;
        float depthThreshold;
        bool wantRelative;
        bool wantValid;
    };
    const Row rows[] = {
        {"法向/深度全同", {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 10.0f, 10.0f,
            kNormalThresholdDefault, kDepthThresholdDefault, true, true},
        // 不用恰好 0.6 的向量：归一化后的浮点误差会让 `>=` 在边界上随机翻面。
        // 标准是 `>=`，这里取 0.61 明确在阈值之上；边界语义由 `below` 那条反向锚点守。
        {"法向高于阈值（0.61）", {1.0f, 0.0f, 0.0f}, {0.61f, 0.792401f, 0.0f}, 10.0f, 10.0f,
            kNormalThresholdDefault, kDepthThresholdDefault, true, true},
        {"法向低于阈值", {1.0f, 0.0f, 0.0f}, {0.5f, 0.8660254f, 0.0f}, 10.0f, 10.0f,
            kNormalThresholdDefault, kDepthThresholdDefault, true, false},
        {"视深在 10% 内", {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 10.0f, 10.9f,
            kNormalThresholdDefault, kDepthThresholdDefault, true, true},
        {"视深超 10%", {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 10.0f, 12.0f,
            kNormalThresholdDefault, kDepthThresholdDefault, false, false},
        {"零阈值 = 关判据", {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 10.0f, 1000.0f,
            kNormalThresholdDefault, 0.0f, true, true},
        {"负阈值 = 关判据", {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 10.0f, 1000.0f,
            kNormalThresholdDefault, -0.5f, true, true},
    };

    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = r.name;
        c.op = kOpValidNeighbor;
        c.a.nrm = r.ourNrm;
        c.b.nrm = r.theirNrm;
        c.a.pdf = r.ourDepth;      // 本 op 复用为 ourDepth
        c.b.pdf = r.theirDepth;    // 本 op 复用为 theirDepth
        c.a.weightSum = r.normalThreshold;
        c.b.weightSum = r.depthThreshold;
        const float dotN = r.ourNrm[0] * r.theirNrm[0] + r.ourNrm[1] * r.theirNrm[1]
            + r.ourNrm[2] * r.theirNrm[2];
        c.expected = scalarExpected(r.wantValid ? 1.0f : 0.0f, r.wantRelative ? 1.0f : 0.0f, dotN);
        cases.push_back(c);
    }
    // 阳性锚点 + 可分辨性自证：all-true / all-false 两种整体失效都必须在中间档露馅。
    REQUIRE(cases[0].expected[0] == 1.0f);
    REQUIRE(cases[2].expected[0] == 0.0f);
    REQUIRE(cases[3].expected[0] == 1.0f);
    REQUIRE(cases[4].expected[0] == 0.0f);
    REQUIRE(cases[3].expected[1] == 1.0f);
    REQUIRE(cases[4].expected[1] == 0.0f);
    REQUIRE(cases[5].expected[1] == 1.0f);  // 零阈值那条 = 标准"恒真"
    REQUIRE(cases[6].expected[1] == 1.0f);  // 负阈值同上
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：op15 是保留空槽——旧沸腾判据的输入摆位进来必须恒 0") {
    // 2026-11-13 删除沸腾过滤（参考实现特有、公开论文没有；判决 = scope cut，规格 §9 第 30 行）
    // ⟹ `restirGiBoilingWeight` / `restirGiShouldBoil` 已不在 `restir_gi.slang` 里，测试 shader 的
    // op15 分支变成"不适用"（全槽写 0，只留 [15]=1）。
    // 🔴 这条**不是**装饰：它钉住"op 编号不复用"这件事的设备侧半边——
    //   · 输入摆位刻意取**旧判据会判 true 的那组**（w = 1e6、avg = 1、strength = 0.2 ⟹ 阈值 41×
    //     ⟹ 旧代码 [0] = 1）：谁把判据接回来，[0] 就从 0 变 1 ⟹ 本条红。
    //   · 反过来，谁把 15 号槽"复用"成别的东西（比如让 slot0 吐别的量），同样红。
    // ⚠ 这里的期望是**全 0 + 跑到标记**，所以它对"判据算错了"没有判别力——那种情况已经不可能
    //   发生（函数不存在，抄回去会先撞 `tests/test_restir_gi.cppm` 的源树反向锚点）。两条一起
    //   才是完整的守卫：源树那条挡"接回来"，本条挡"槽位被悄悄改用途"。
    std::vector<Case> cases;
    {
        Case c;
        c.name = "op15 保留槽：旧判据输入恒 0（不适用）";
        c.op = kOpBoiling;
        c.a.rad = {1.0f, 1.0f, 1.0f};   // 旧语义：lum(radiance) = 1
        c.a.weightSum = 1.0e6f;         // 旧语义：w = 1e6
        c.a.pdf = 1.0f;                 // 旧语义：averageNonzeroWeight
        c.a.M = 0.2f;                   // 旧语义：strength
        std::array<float, kOutFloats> e{};
        e[15] = 1.0f;                   // 只留"跑到本分支"
        c.expected = e;
        cases.push_back(c);
        REQUIRE(cases[0].expected[0] == 0.0f);   // 阳性锚点：本条的靶就是这一格
    }
    runCases(cases);
}

// ── op22：邻域 μ±γσ 裁剪（M2 2026-11-15，**真模块** `rtgi_denoise_shape.slang`）───────────────
// 替掉的是 B 刀（2026-11-14）的邻域包围盒那组用例：`denoiseYccBox*` 整族已随 M2 删除
// （`docs/denoiser_mechanism_spec.md` §1.3 判"界取自本帧空间邻域"是设计性错：每帧把历史钳进
// "邻居现在长什么样"的盒 ⟹ 邻居色度互相耦合 ⟹ 成片低频色块，而色块正是本链的主指标）。
// 被测换成新算式 `denoiseChanStatsNew/Add/Clip`，**仍然是产品的真函数** —— `rtgi_denoise_temporal`
// 那条 3×3 循环调的就是这三个，本 op 用同一份 ⟹ 探针红的地方就是产品错的地方。
TEST_CASE("NRD 邻域 μ±γσ：三条边各自钳住 / γ=0 塌到 μ / 帧数闸门与格数 / 单格 σ=0 钉住 / 空统计不钳") {
    // 🔴 **取值全取 dyadic**（二进分数、有效位极短），且四格邻域按"每通道取值只出现两个不同档、
    //    各两次"来配 ⟹ 每通道的 var 恰为二进分数的平方 ⟹ `sqrt` 也是精确的二进分数 ⟹ 连同色空间
    //    往返全程在 fp32 里**逐步精确**，于是可按**逐位**判（`relTol = absTol = 0` ⟹ `expectNear`
    //    退化成"差必须恰为 0"）。通道交换、符号写反、少除一次这类错都会当场红，而不是被 1e-5 吃掉。
    //    ⚠ 改成不对称的三格取值会把 √2 引进来、逐位判据当场失效 —— 别拿容差去捂它。
    // 期望值出处 = `cpuYcc` / `cpuLinear` / `clipExpected`（CPU 侧独立转写，**不调用**被测函数），
    // 并在每条 case 后 `REQUIRE` 一次**手推的字面量**（防止镜像自己写错还自洽地全绿）。
    //
    // 四格邻域（线性 → YCoCg，全部手推可验）：
    //   P = (1,   1,   0  ) ⟹ (3/4,  1/2,  1/4)     Q = (1/2, 0,   1/2) ⟹ (1/4, 0,   −1/4)
    //   R = (0,   1/2, 0  ) ⟹ (1/4,  0,    1/4)     S = (3/2, 1/2, 1/2) ⟹ (3/4, 1/2, −1/4)
    // 四格全参与 ⟹ μ = (1/2, 1/4, 0)、σ = (1/4, 1/4, 1/4)（逐通道 {3/4,1/4} 各两次）。
    // γ=1 时三条界 = Y∈[1/4,3/4]、Co∈[0,1/2]、Cg∈[−1/4,1/4] —— 三条通道都**有限宽**且中心互不相同，
    // 所以"通道交换""只钳一条边""色空间写错"这三族错各自会红。
    const std::array<std::array<float, 3>, 4> taps{{
        {1.0f, 1.0f, 0.0f}, {0.5f, 0.0f, 0.5f}, {0.0f, 0.5f, 0.0f}, {1.5f, 0.5f, 0.5f},
    }};
    const std::array<float, 4> allFrames{{1.0f, 1.0f, 1.0f, 1.0f}};
    const std::array<float, 4> firstOnly{{1.0f, 0.0f, 0.0f, 0.0f}};  // 单格 ⟹ σ=0
    const std::array<float, 4> noFrames{{0.0f, 0.0f, 0.0f, 0.0f}};   // 空统计 ⟹ 不钳
    // 待钳值（线性）与其 YCoCg（手推，逐条 REQUIRE 用）：
    const std::array<float, 3> hotVal{2.0f, 0.0f, 0.0f};   // YCoCg (1/2, 1, −1/2) Co 越上界、Cg 越下界
    const std::array<float, 3> coolVal{0.0f, 0.5f, 1.0f};  // YCoCg (1/2, −1/2, 0) 只 Co 越下界
    const std::array<float, 3> midVal{0.5f, 0.5f, 0.5f};   // YCoCg (1/2, 0, 0)    三条界内

    std::vector<Case> cases;
    // ⚠ `tapSet` 必须**逐条显式传**：lambda 的默认实参不许引用同一函数里的局部量（`taps`），
    //    那直接编不过（`default argument references local variable`）。这里只有 ⑦ 用别的邻域，
    //    其余都传 `taps` —— 少传一次会编不过，而不是悄悄用错一份邻域。
    auto add = [&](const char* name, const std::array<float, 3>& value, float gamma,
                   uint32_t submode, const std::array<float, 4>& frames,
                   const std::array<std::array<float, 3>, 4>& tapSet) {
        Case c;
        c.name = name;
        c.op = kOpDenoiseChanStats;
        c.random = gamma;                                   // [1]
        c.targetPdf = 4.0f;                                 // [2] 四格全交给 add（闸门在被测函数里）
        c.selectedTargetPdf = static_cast<float>(submode);  // [3]
        c.a.pos = value;                                    // [6..8] 待钳值（线性）
        c.a.rad = tapSet[0];  c.a.pdf = frames[0];
        c.b.pos = tapSet[1];  c.b.pdf = frames[1];
        c.b.nrm = tapSet[2];  c.b.weightSum = frames[2];
        c.b.rad = tapSet[3];  c.b.reserved30 = frames[3];
        // 子模式 1 的 shader 吃**探针自带档** `kProbeClipGamma`，期望按测试侧那一份写：两边
        // 不等就红 ⟹ 这就是"把档写错"必须红的那条（先例 = op18 的阈值各写一份）。
        // ⚠ 它**不再**代表"产品取的档"（2026-11-17 起产品的 γ 是配置键），出厂档与本枚相等由
        //   下面那条 CPU 侧对账钉（`RuntimeConfig{}.rtgiDenoise.clipGamma`）。
        const float gammaWanted =
            submode == kStatsSubGammaDefault ? kTestFastClipGammaDefault : gamma;
        c.expected = clipExpected(value, tapSet, frames, gammaWanted);
        c.relTol = 0.0;  c.absTol = 0.0;   // 🔴 逐位档：dyadic + 精确 σ ⟹ 没有舍入预算可谈
        cases.push_back(c);
    };

    // ① **上界与两条色度边同时咬**：hist = (2,0,0) 的 Co=1 高于 Co 上界 1/2、Cg=−1/2 低于 Cg
    //    下界 −1/4，而 Y=1/2 在 Y 的区间内不动 ⟹ 钳成 (1/2, 1/2, −1/4) ⟹ 回线性 (5/4,1/4,1/4)。
    //    三条通道"两钳一不钳"是这一档的形状：它排除了"整体恒等"和"整体全钉"两种假好的写法。
    add("①Co 越上界、Cg 越下界、Y 不动", hotVal, 1.0f, kStatsSubGammaInput, allFrames, taps);
    REQUIRE(cases[0].expected[0] == 1.25f);
    REQUIRE(cases[0].expected[1] == 0.25f);
    REQUIRE(cases[0].expected[2] == 0.25f);
    // 累加态回显（[3..8] + [11]）：四格 = P,Q,R,S ⟹ sum = (2, 1, 0)、sumSq = (5/4, 1/2, 1/4)、
    // count = 4。🔴 这几格是**独立判据**：[0..2] 只反映"有没有越界"，而 sum/sumSq/count 直接
    // 反映两条矩与计数算得对不对（漏一格、把被拒的格也算进 count、平方漏一次，只在这里红）。
    REQUIRE(cases[0].expected[3] == 2.0f);
    REQUIRE(cases[0].expected[8] == 0.25f);
    REQUIRE(cases[0].expected[11] == 4.0f);
    // ② **只有 Co 的下界咬**：hist = (0,1/2,1) 的 YCoCg = (1/2,−1/2,0) ⟹ Co 抬到 0，另两条不动
    //    ⟹ (1/2,0,0) ⟹ 回线性 (1/2,1/2,1/2)。与 ① 合起来把"两条边"分别钉住（M20：只钳一条边
    //    时本条会原样返回 (0,1/2,1)，逐位不等）。
    add("②只越过 Co 下界 ⟹ 另两通道逐位不动", coolVal, 1.0f, kStatsSubGammaInput, allFrames, taps);
    REQUIRE(cases[1].expected[0] == 0.5f);
    REQUIRE(cases[1].expected[1] == 0.5f);
    REQUIRE(cases[1].expected[2] == 0.5f);
    REQUIRE(cases[1].expected[13] == -0.5f);   // 钳之前的 Co 回显：证明"是钳动了它，不是没算它"
    // ③ **三条界内 ⟹ 逐位不变**（= YCoCg 往返在本仓取值下精确）。这条钉的是"裁剪不伤害正常
    //    像素"；它与 ⑧（无裁剪往返）合起来才是"色空间只在钳那一句里存在"的正反两半。
    add("③界内值逐位不变（= YCoCg 往返精确）", midVal, 1.0f, kStatsSubGammaInput, allFrames, taps);
    REQUIRE(cases[2].expected[0] == 0.5f);     // 期望 = 输入本身
    REQUIRE(cases[2].expected[1] == 0.5f);
    REQUIRE(cases[2].expected[2] == 0.5f);
    // ④ **γ = 0 ⟹ 三条通道全塌到 μ**（历史被钉成邻域均值 (1/2,1/4,0) ⟹ 线性 (3/4,1/2,1/4)）。
    //    这一档同时钉"塌缩中心是 μ、不是待钳值自己"：锚在 hist 上会原样返回 (0,1/2,1)。
    //    也是"下界那条写成 `mean + gamma*sd`（符号写反、两条边重合）"的红点：那种写法在 γ=0
    //    与正确写法同值，但在 ①② 会给出别的结果 —— 所以 ④ 必须与 ①② **同批**存在。
    add("④γ=0 ⟹ 塌到 μ", coolVal, 0.0f, kStatsSubGammaInput, allFrames, taps);
    REQUIRE(cases[3].expected[0] == 0.75f);
    REQUIRE(cases[3].expected[1] == 0.5f);
    REQUIRE(cases[3].expected[2] == 0.25f);
    REQUIRE(cases[3].expected[0] != cases[1].expected[0]);  // 本档真的动了值（不是②的重复）
    // ⑤ **探针档 = 2**（子模式 1 吃探针自带 `kProbeClipGamma`）。与 ① 同输入、同邻域：
    //    γ=1 给 (5/4,1/4,1/4)、γ=2 给 (7/4,0,1/4) ⟹ 两档**必须**分得开，否则本档对"档写死 1"
    //    天然失明。谁把探针那枚档改掉，[9..10] 的生效档回显与 [0..2] 同时红（M18）。
    // 🔴 这一档**不再**代表"产品取的档"（2026-11-17 起产品的 γ = 配置 `rtgi.denoise.clip_gamma`
    //    → push，GPU 拿不到）。所以本档只与下面那条 CPU 侧对账**合起来**才承重：
    //    「γ=2 算出来是这样」+「出厂配置档就是 2」= 「出厂画面吃的界宽 = 2」。缺任一半都是半吊子。
    add("⑤探针档 2（kProbeClipGamma=2）", hotVal, 42.0f, kStatsSubGammaDefault, allFrames, taps);
    REQUIRE(cases[4].expected[9] == kTestFastClipGammaDefault);
    REQUIRE(cases[4].expected[10] == kTestFastClipGammaDefault);
    // 🔴 上面那两条只把**探针自己**钉在 2 上；这一条把探针档与**出厂配置档**对上（两个数来自
    //    两处：`tests/shaders/…::kProbeClipGamma` 与 `RtgiDenoiseTuning::clipGamma`）。
    //    反向半边：有人把配置的 clip_gamma 默认改成 3 ⟹ 本条红；只改探针那枚 ⟹ 上面两条红。
    // ⚠ 先落 bool 再交给 CHECK：doctest 的表达式分解不吃带 `{}` 的聚合量（"Expression Too
    //   Complex"，本文件上面几处同款注意事项）。
    const float shippedClipGamma = RGL::RuntimeConfig{}.rtgiDenoise.clipGamma;
    CHECK(kTestFastClipGammaDefault == shippedClipGamma);
    REQUIRE(cases[4].expected[0] == 1.75f);
    REQUIRE(cases[4].expected[1] == 0.0f);
    // 🔴 "两档分得开"**不许**写成"三条通道逐条不等"——本档的输入恰好踩到一处抵消：Co 的上界与
    //   Cg 的下界**同时**被咬，两处位移在 `B = Y − Co − Cg` 上正好对消。手推闭式（μ 与 σ 见 ①）：
    //     γ=1 → Co 钳到 1/2、Cg 钳到 −1/4 ⟹ B = 1/2 − 1/2 + 1/4 = **1/4**
    //     γ=2 → Co 钳到 3/4、Cg 钳到 −1/2 ⟹ B = 1/2 − 3/4 + 1/2 = **1/4**  ← 同一个数，不是没钳
    //   （Y 两档都不动 = μ = 1/2，所以 R、G 两通道照常分开：1.25→1.75、0.25→0）。
    //   2026-11-16 首次真跑 `just test-gpu` 时这一条就是在这里红的（前两批只编过、没执行过），
    //   红的是**这条自守卫的断言口径**，不是算式：算式给出的 1/4 与 ①②的闭式解完全一致。
    REQUIRE(cases[4].expected[2] == 0.25f);   // 上面那条手推
    const bool gammaTwoSeparable = cases[4].expected[0] != cases[0].expected[0]
        && cases[4].expected[1] != cases[0].expected[1];
    REQUIRE(gammaTwoSeparable);   // R 与 G 两条必须分开（"γ 写死 1"靠这两条抓，不靠 B）
    // ⑥ **只剩一格参与 ⟹ σ = 0 ⟹ 慢历史被钉到那一格**（不是 NaN）。产品侧真会遇到：上一帧邻域
    //    里只有一格有快历史（其余天空/换代），此时"信唯一那格短窗估计"是**要的行为**。
    //    回显的 count=1 是闸门真的在执行端的证据；⚠ 写成 Bessel（÷(count−1)）会给 0÷0 = NaN
    //    并一路污染到交付图（M14）。
    add("⑥单格参与 ⟹ σ=0 并钉到那一格", hotVal, 1.0f, kStatsSubGammaInput, firstOnly, taps);
    REQUIRE(cases[5].expected[11] == 1.0f);
    REQUIRE(cases[5].expected[0] == 1.0f);     // = P 自己（逐位等于那一格）
    REQUIRE(cases[5].expected[1] == 1.0f);
    REQUIRE(cases[5].expected[2] == 0.0f);
    REQUIRE(cases[5].expected[0] != cases[0].expected[0]);   // 与四格参与的结果不同 ⟹ 格数在起作用
    // ⑦ **四格同值 ⟹ σ=0（与⑥成对）**：把邻域换成 P,P,P,P 后 count 仍是 4、而 σ 仍是 0。
    //    这一档排掉的是"σ 其实与邻域无关、只是恒 0 的装饰"这种写法：它与 ① 共用 count=4，
    //    差别全在 sum/sumSq 上（(3,2,1) 与 (9/4,1,1/4)），而 ① 的 σ≠0。
    add("⑦四格同值 ⟹ σ=0 但 count 仍为 4", hotVal, 1.0f, kStatsSubGammaInput, allFrames,
        {{taps[0], taps[0], taps[0], taps[0]}});
    REQUIRE(cases[6].expected[11] == 4.0f);
    REQUIRE(cases[6].expected[3] == 3.0f);
    REQUIRE(cases[6].expected[0] == 1.0f);
    // ⑧ **空统计（count=0）⟹ 原样返回、不钳**（这一档是**语义**不是防御：没有界可说的时候
    //    宁可不钳）。若有人把统计起点从"空"改成"待钳值自己"（M13），本档 count 变 1、μ 被待钳值
    //    拉走 ⟹ [0..2] 仍是原样，但 [3..8]/[11] 的回显不再是 0 ⟹ 这里红。
    add("⑧无一格参与 ⟹ 不钳、累加态回显全零", hotVal, 1.0f, kStatsSubGammaInput, noFrames, taps);
    REQUIRE(cases[7].expected[0] == hotVal[0]);      // 原样返回
    REQUIRE(cases[7].expected[1] == hotVal[1]);
    REQUIRE(cases[7].expected[2] == hotVal[2]);
    REQUIRE(cases[7].expected[3] == 0.0f);           // 空集不许谎称自己算出了界
    REQUIRE(cases[7].expected[6] == 0.0f);
    REQUIRE(cases[7].expected[11] == 0.0f);
    // ⑨ **无裁剪往返**（子模式 2）：只过 YCoCg 这一对正反变换，裁剪不参与。与 ③ 合起来才是
    //    "色空间只在钳那一句里存在"的正反两半：③ 说界内不变，本条说**没有界时也逐位不变**
    //    ⟹ 写歪任一变换的符号会先在这里红，而不是伪装成"界的问题"。
    {
        Case c;
        c.name = "⑨无裁剪：YCoCg 正反变换逐位";
        c.op = kOpDenoiseChanStats;
        c.selectedTargetPdf = static_cast<float>(kStatsSubNoClipRoundtrip);
        c.a.pos = {0.25f, 0.5f, 0.75f};      // 与③不同的一三元组（防"恰好等于 μ"蒙过）
        std::array<float, kOutFloats> e{};
        const auto rt = cpuLinear(cpuYcc(c.a.pos));
        e[0] = rt[0];  e[1] = rt[1];  e[2] = rt[2];
        const Ycc3 h = cpuYcc(c.a.pos);      // (1/2, −1/4, 0)：手推
        e[12] = h.y;  e[13] = h.co;  e[14] = h.cg;
        e[15] = 1.0f;
        c.expected = e;
        c.relTol = 0.0;  c.absTol = 0.0;
        cases.push_back(c);
        REQUIRE(cases[8].expected[12] == 0.5f);
        REQUIRE(cases[8].expected[13] == -0.25f);
    }
    // ⑩ **未知子模式 = 协议哨兵**：不许悄悄落到任何一条算式上（编号不复用那条纪律的执行端）。
    {
        Case c;
        c.name = "⑩未知子模式：全零 + 跑到位";
        c.op = kOpDenoiseChanStats;
        c.selectedTargetPdf = static_cast<float>(kStatsSubUnknown);
        std::array<float, kOutFloats> e{};
        e[15] = 1.0f;
        c.expected = e;
        c.relTol = 0.0;  c.absTol = 0.0;
        cases.push_back(c);
        REQUIRE(cases[9].expected[0] == 0.0f);
    }
    runCases(cases);
}

// ── op23：半分辨率重投影的对齐口径（2026-11-14 那一刀，**真模块** `rtgi_denoise_shape.slang`）──────
//
// ## 这一档在钉什么
// 本链的信号 texel `i` 的样本**住在**渲染像素 `D·i`（生产侧 `gpix = rtgiSignalFullPix(tid)`，
// 出厂档 D=2 ⟹ `2i`），其中心在全分辨率里是
// `2i + 0.5` ⟹ 换成半纹素单位是 `i + 0.25`（= 0.5 ÷ downscale）。消费者若按"块中心"理解
// （`i + 0.5`），重投影原点就比**自己那份 radiance/guides/velocity 所在的世界点**偏 0.5 个全像素。
//
// ## 为什么静态量具抓不到它（所以必须有这条数值判据）
// mv = 0 时 `(i+0.5)/half*half` 与 `(i+0.25)/half*half` 的 `floor` **都**是 `i` ⟹ 落点逐格相同
// ⟹ 静态 burst 与三枚逐位锚一条都不会动。动起来才有差：换格阈值从「|mv| > 1.0 全像素」变成
// 「|mv| > 0.5」（这个阈值的闭式核算 → `/tmp/opencode/denoise_mv/align_calc.py` 的 ②③ 段）。
//
// ## 期望值出处
// 手工推的**二进分数比值**（逐条写成 `整数/2ᵏ`），不是把被测函数再跑一遍；⑤ 另加一档把 uv 换回
// 全纹素坐标后 REQUIRE「恰为 `2·px`」——那是"样本在全像素 2px 的中心"这条性质的直接表达。
TEST_CASE("NRD 半分辨率重投影对齐：样本点 = 块左上全纹素中心 / 取整是 floor 不是 round") {
    std::vector<Case> cases;

    // ── ① 样本点 UV（只钉「原点在哪」这一件事）──
    // halfSize 取 512×256（2 的幂）：(px + 0.25)/half 对任何整数 px 都是二进制精确的。
    // `blockX/Y` = **块中心**写法会给的数（= 被变异掉的那一份）；期望值必须与它不同，否则本条
    // 对 M20 失明，而"看起来有期望表"会把它读成已覆盖（阳性锚点自证）。
    const auto addSampleUv = [&](const char* name, float px, float py, float wantUx, float wantUy) {
        const float blockX = (px + 0.5f) / kReprHalfX;
        const float blockY = (py + 0.5f) / kReprHalfY;
        const bool xDiffers = blockX != wantUx;
        const bool yDiffers = blockY != wantUy;
        const bool bothDiffer = xDiffers && yDiffers;   // 复合条件先落 bool：doctest 只吃单个二元比较
        REQUIRE_MESSAGE(bothDiffer,
            "case「" << name << "」的期望值与块中心写法给的**相同**（x " << blockX
                     << " y " << blockY << "）⟹ 本条对 M20 失明");
        Case c;
        c.name = name;
        c.op = kOpDenoiseReproject;
        c.selectedTargetPdf = static_cast<float>(kReprSubSampleUv);   // [3]
        c.a.pos = {px, py, kReprHalfX};                               // [6][7][8]
        c.a.nrm = {kReprHalfY, kReprTableTier, 0.0f};                 // [9][10]（[10] = 显式 D）
        std::array<float, kOutFloats> e{};
        e[2] = wantUx;  e[3] = wantUy;  e[15] = 1.0f;
        c.expected = e;
        c.relTol = 0.0;  c.absTol = 0.0;
        cases.push_back(c);
        return cases.size() - 1;
    };
    // px=(0,0) ⟹ 样本在全像素 0 的中心 = 0.25/512 = **1/2048**（块中心会给 0.5/512 = 1/1024）。
    const size_t i00 = addSampleUv("①px=(0,0) 样本 uv = 1/2048, 1/1024", 0.0f, 0.0f,
        1.0f / 2048.0f, 1.0f / 1024.0f);
    // px=(7,5) ⟹ 7.25/512 = 29/2048；5.25/256 = 21/1024。
    const size_t i75 = addSampleUv("①px=(7,5) 样本 uv = 29/2048, 21/1024", 7.0f, 5.0f,
        29.0f / 2048.0f, 21.0f / 1024.0f);
    // px=(100,50) ⟹ 100.25/512 = 401/2048；50.25/256 = 201/1024。
    const size_t iAB = addSampleUv("①px=(100,50) 样本 uv = 401/2048, 201/1024", 100.0f, 50.0f,
        401.0f / 2048.0f, 201.0f / 1024.0f);

    // ── ② 组合档：与产品那两行同一条式子（样本点 + mv，再量化）──
    // px = (100,50)、half = (512,256) ⟹ 样本点的半纹素坐标 = (100.25, 50.25)。
    // mv 用 **UV** 单位（与产品一致），全像素位移 = mv·full = mv·2·half。
    // catchesBias/catchesRound = 本条**必须**能区分那两种写法（lambda 里当场验，见上）。
    const auto addProduct = [&](const char* name, float mvx, float mvy,
                                float wantX, float wantY, float wantUx, float wantUy,
                                bool catchesBias, bool catchesRound) {
        // 两种"错法"各自会给的落点（**测试侧**算，用来验本条真的可区分；不参与期望表）
        const float biasX = std::floor(100.0f + 0.5f + mvx * kReprHalfX);
        const float biasY = std::floor(50.0f + 0.5f + mvy * kReprHalfY);
        const float roundX = std::round(100.0f + 0.25f + mvx * kReprHalfX);
        const float roundY = std::round(50.0f + 0.25f + mvy * kReprHalfY);
        const bool biasDiffers = (biasX != wantX) || (biasY != wantY);
        const bool roundDiffers = (roundX != wantX) || (roundY != wantY);
        const bool biasCaught = !catchesBias || biasDiffers;
        const bool roundCaught = !catchesRound || roundDiffers;
        REQUIRE_MESSAGE(biasCaught,
            "case「" << name << "」区分不了块中心写法（它也给 (" << biasX << ", " << biasY
                     << ")）⟹ 本条对 M20 失明");
        REQUIRE_MESSAGE(roundCaught,
            "case「" << name << "」区分不了 round（它会给 (" << roundX << ", " << roundY
                     << ")）⟹ 本条对 M22 失明");
        Case c;
        c.name = name;
        c.op = kOpDenoiseReproject;
        c.selectedTargetPdf = static_cast<float>(kReprSubProduct);   // [3]
        c.a.pos = {100.0f, 50.0f, kReprHalfX};                        // [6][7][8]
        c.a.nrm = {kReprHalfY, kReprTableTier, 0.0f};                // [9][10]（[10] = 显式 D）
        c.a.rad = {mvx, mvy, 0.0f};                                   // [12][13]
        std::array<float, kOutFloats> e{};
        e[0] = wantX;  e[1] = wantY;  e[2] = wantUx;  e[3] = wantUy;  e[15] = 1.0f;
        c.expected = e;
        c.relTol = 0.0;  c.absTol = 0.0;
        cases.push_back(c);
        return cases.size() - 1;
    };
    // (a) mv = 0 ⟹ 落回本格。**故意不标任何 catches**：块中心写法在这一档也给 (100,50) ⟹
    //     它就是"静态为什么看不见这格错位"的数值证据，同时钉住"改了口径也不许把静止档改坏"。
    const size_t pA = addProduct("②(a) mv=0 ⟹ 落回本格（静态不动）", 0.0f, 0.0f,
        100.0f, 50.0f, 401.0f / 2048.0f, 201.0f / 1024.0f, false, false);
    // (b) 向左 **1 个全**像素：mv.x = −1/1024（UV）⟹ 100.25 − 0.5 = 99.75 ⟹ 落 **99**。
    const size_t pB = addProduct("②(b) 向左 1 全像素 ⟹ 换到 99", -1.0f / 1024.0f, 0.0f,
        99.0f, 50.0f, 399.0f / 2048.0f, 201.0f / 1024.0f, true, true);
    // (c) 向右 1 全像素：100.75 ⟹ **不**换格（本格含住全像素 200..201）。round 会给 101。
    const size_t pC = addProduct("②(c) 向右 1 全像素 ⟹ 仍在 100（2×2 块内）", 1.0f / 1024.0f, 0.0f,
        100.0f, 50.0f, 403.0f / 2048.0f, 201.0f / 1024.0f, true, true);
    // (d) y 轴同款（向下 1 全像素）：49.75 ⟹ 49。🔴 只做 x 不做 y 的写法在这一档红
    //     （对称判据的每一半边各一条，不然会被后来人读成"整条已验"）。
    const size_t pD = addProduct("②(d) 向下 1 全像素 ⟹ y 换到 49", 0.0f, -1.0f / 512.0f,
        100.0f, 49.0f, 401.0f / 2048.0f, 199.0f / 1024.0f, true, true);
    // (e) 向左 1.5 全像素：99.5 —— **正好压在 .5 上** ⟹ floor 给 99、round 给 100。
    //     这一档只区分取整口径（块中心写法在这里也给 99 ⟹ 故意不标 catchesBias）。
    const size_t pE = addProduct("②(e) 向左 1.5 全像素 ⟹ .5 边界上 floor 给 99",
        -3.0f / 2048.0f, 0.0f, 99.0f, 50.0f, 199.0f / 1024.0f, 201.0f / 1024.0f, false, true);
    // (f) 向左 3 全像素：100.25 − 1.5 = 98.75 ⟹ 98。
    const size_t pF = addProduct("②(f) 向左 3 全像素 ⟹ 落到 98", -6.0f / 2048.0f, 0.0f,
        98.0f, 50.0f, 395.0f / 2048.0f, 201.0f / 1024.0f, true, true);
    // 手推的字面量逐条 REQUIRE（防止期望表自己写错还自洽地全绿；先例 = op22 用例同一条纪律）：
    REQUIRE(cases[pC].expected[0] == 100.0f);   // 右移 1 全像素**不该**换格（本格含全像素 200..201）
    REQUIRE(cases[pD].expected[1] == 49.0f);    // y 轴那一半单独钉（只做 x 的写法在这里红）
    REQUIRE(cases[pE].expected[0] == 99.0f);    // .5 边界：floor 取下一格（round 会给 100）
    REQUIRE(cases[pE].expected[2] == 199.0f / 1024.0f);
    REQUIRE(cases[pF].expected[0] == 98.0f);
    REQUIRE(cases[pF].expected[2] == 395.0f / 2048.0f);
    // (g) 投到**画外**：mv.x = −100.5/512 ⟹ −0.25 ⟹ floor 给 **−1**（消费者的 `prevPx >= 0`
    //     守卫据此拒历史）。块中心给 0.0、裸 `int2()` 截断也给 0 ⟹ 两者都把"上一帧最左那一格"
    //     当成合法历史混进来。这一条同时是 M20 与 M23 的红点。
    const size_t pG = addProduct("②(g) 投到画外 ⟹ −1（越界守卫有料）", -100.5f / 512.0f, 0.0f,
        -1.0f, 50.0f, -1.0f / 2048.0f, 201.0f / 1024.0f, true, true);
    REQUIRE(cases[pB].expected[0] == 99.0f);    // 阳性锚点：本条的靶就是这一格
    REQUIRE(cases[pG].expected[0] == -1.0f);
    REQUIRE(cases[pG].expected[0] != cases[pA].expected[0]);

    // ── ③ 取整口径单独钉（子模式 1：直接喂 uv，与原点无关）──
    const auto addTexelAt = [&](const char* name, float ux, float uy, float wantX, float wantY,
                                float truncX, bool catchesTrunc) {
        const float roundX = std::round(ux * kReprHalfX), roundY = std::round(uy * kReprHalfY);
        const bool roundDiffers = (roundX != wantX) || (roundY != wantY);
        const bool truncDiffers = truncX != wantX;
        const bool roundCaught = roundDiffers;
        const bool truncCaught = !catchesTrunc || truncDiffers;
        REQUIRE_MESSAGE(roundCaught,
            "case「" << name << "」区分不了 round（它会给 (" << roundX << ", " << roundY
                     << ")）⟹ 本条对 M22 失明");
        REQUIRE_MESSAGE(truncCaught,
            "case「" << name << "」区分不了向零截断（它会给 x = " << truncX << "）⟹ 本条对 M23 失明");
        Case c;
        c.name = name;
        c.op = kOpDenoiseReproject;
        c.selectedTargetPdf = static_cast<float>(kReprSubTexelAt);   // [3]
        c.a.pos = {ux, uy, kReprHalfX};                              // [6][7][8]
        c.a.nrm = {kReprHalfY, 0.0f, 0.0f};                          // [9]
        std::array<float, kOutFloats> e{};
        e[0] = wantX;  e[1] = wantY;  e[2] = ux;  e[3] = uy;  e[15] = 1.0f;
        c.expected = e;
        c.relTol = 0.0;  c.absTol = 0.0;
        cases.push_back(c);
        return cases.size() - 1;
    };
    // (100.5, 49.75)：floor ⟹ (100, 49)；round ⟹ (101, 50)（两轴各反一格）；截断 ⟹ (100, 49)…
    //     ⚠ 这一档截断**与 floor 相同**（正数），所以它只验 round；把截断也标上会自我矛盾 ⟹
    //     本条只要求 round 可区分，截断的可区分由下面那条负 UV 承担（各管半边）。
    const size_t t1 = addTexelAt("③uv·half = (100.5, 49.75) ⟹ (100, 49)",
        100.5f / 512.0f, 49.75f / 256.0f, 100.0f, 49.0f, 100.0f, false);
    // (−0.25, 50.5)：floor ⟹ (−1, 50)；round ⟹ (0, 51)；向零截断 ⟹ (0, 50) —— 三档全不同。
    const size_t t2 = addTexelAt("③uv·half = (−0.25, 50.5) ⟹ (−1, 50)",
        -0.25f / 512.0f, 50.5f / 256.0f, -1.0f, 50.0f, 0.0f, true);
    REQUIRE(cases[t2].expected[0] == -1.0f);   // 阳性锚点：画外那一格必须是 −1
    REQUIRE(cases[t2].expected[1] == 50.0f);
    REQUIRE(cases[t1].expected[0] != cases[t1].expected[1]);

    // ── ④ 未知子模式恒 0（协议哨兵；op/子模式编号不复用）──
    {
        Case c;
        c.name = "④未知子模式恒 0";
        c.op = kOpDenoiseReproject;
        c.selectedTargetPdf = static_cast<float>(kReprSubUnknown);
        c.a.pos = {100.0f, 50.0f, kReprHalfX};
        c.a.nrm = {kReprHalfY, 0.0f, 0.0f};
        c.expected = [] { std::array<float, kOutFloats> e{}; e[15] = 1.0f; return e; }();
        c.relTol = 0.0;  c.absTol = 0.0;
        cases.push_back(c);
        REQUIRE(cases.back().expected[0] == 0.0f);   // 阳性锚点：本条的靶就是这一格
    }

    // ── ⑥ 显式倍数档（2026-11-16 分辨率实验刀）：同一个换算在 D = 1 / 2 / 4 下各自算得对不对 ──
    //
    // 为什么要有这一组：本刀的**全部**判据都建立在"格↔格换算只有一个倍数来源"上，而 ①..③ 只
    // 跑产品那一档（D=2）。换到满渲染网格（D=1）或降级档（D=4）时，链上 13 处换算吃的是同一个
    // 函数的不同入参——那些入参此前**一格都没被测过**。
    // 🔴 本组**不**钉"产品实际用哪一档"（产品调的是无 d 参数的包装，探针拿不到那枚常量的值）：
    //    那一半 = `tests/test_restir_gi.cppm` 的源树锚（shader 字面量 == CPU 常量，
    //    且换算行必须吃包装）。分工写死在那份文件里。
    // 期望值仍是手工推的二进分数（halfSize 取 2 的幂 ⟹ 每一步在 fp32 里精确 ⟹ 逐位判）。
    const auto addTiered = [&](const char* name, float px, float py, float d,
                               float wantFullX, float wantFullY, float wantUx, float wantUy) {
        Case c;
        c.name = name;
        c.op = kOpDenoiseReproject;
        c.selectedTargetPdf = static_cast<float>(kReprSubTiered);   // [3]
        c.a.pos = {px, py, kReprHalfX};                             // [6][7][8]
        c.a.nrm = {kReprHalfY, d, 0.0f};                            // [9][10]（[10] = 显式 D）
        std::array<float, kOutFloats> e{};
        e[0] = wantFullX;  e[1] = wantFullY;
        e[2] = wantUx;     e[3] = wantUy;
        e[4] = px;         e[5] = py;      // 往返恒等：渲染格 → 信号格回到原格
        e[15] = 1.0f;
        c.expected = e;
        c.relTol = 0.0;  c.absTol = 0.0;
        cases.push_back(c);
        return cases.size() - 1;
    };
    // D=2 那一档必须与 ① 的 (100,50) **逐位同**（同一个式子的两条入口；不同 = 两条真相源）。
    const size_t tD2 = addTiered("⑥D=2 px=(100,50) ⟹ full=(200,100) uv=(401/2048, 201/1024)",
        100.0f, 50.0f, 2.0f, 200.0f, 100.0f, 401.0f / 2048.0f, 201.0f / 1024.0f);
    // D=1（满渲染网格）：倍数退化 ⟹ 样本回到通常的纹素中心 (px + 0.5)/half，**不需要**第二条式子。
    const size_t tD1 = addTiered("⑥D=1 px=(100,50) ⟹ full=(100,50) uv=(201/1024, 101/512)",
        100.0f, 50.0f, 1.0f, 100.0f, 50.0f, 201.0f / 1024.0f, 101.0f / 512.0f);
    const size_t tD10 = addTiered("⑥D=1 px=(0,0) ⟹ full=(0,0) uv=(1/1024, 1/512)",
        0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f / 1024.0f, 1.0f / 512.0f);
    // D=4（§5 的降级档）：偏移 0.5/4 = 1/8。
    const size_t tD4 = addTiered("⑥D=4 px=(7,5) ⟹ full=(28,20) uv=(57/4096, 41/2048)",
        7.0f, 5.0f, 4.0f, 28.0f, 20.0f, 57.0f / 4096.0f, 41.0f / 2048.0f);
    // 阳性锚点（写不成立的读数会被这四条当场抓住）：三档之间必须两两可区分，
    // 否则"三档用例"只是把同一个数抄三遍（M21 那一轮的同款失明）。
    REQUIRE(cases[tD2].expected[0] != cases[tD1].expected[0]);           // 200 vs 100
    REQUIRE(cases[tD2].expected[2] != cases[tD1].expected[2]);           // 401/2048 vs 201/1024
    REQUIRE(cases[tD4].expected[2] != cases[tD2].expected[2]);           // 57/4096 vs 58/4096
    REQUIRE(cases[tD4].expected[0] != cases[tD1].expected[0]);           // 28 vs 100

    // ── ⑦ 产品**无参**包装 + 档位不变式（2026-11-16）：产品实际在哪一档，就按哪一档判 ──
    // 与 ①② 的分工：那两组按 D=2 手推字面量、显式喂倍数（钉"算术写对没有"）；本组喂不进倍数
    // （产品自己取模块常量），期望值改由 **CPU 侧的** `RGL::kRtgiSignalDownscale` 派生。
    // ⟹ 两侧各算各的再逐位比：shader 常量与 CPU 常量不一致时本组当场红（跨侧对账的数值形态，
    //   比只比字面量的源树锚多一层——它连"式子怎么吃这个数"一起比）。
    // 🔴 为什么这里**不**要求"与块中心写法不同"：D=1 档下两种写法逐位同（`0.5/1 = 0.5`），
    //   那条对比判据在满分辨率档结构性失明 —— 这是档位的性质，不是覆盖漏洞。
    //   能要求的是**档位不变式**：样本点换回渲染纹素坐标后必须恰为 `D·px`（对所有 D 成立）。
    const float cpuTier = static_cast<float>(RGL::kRtgiSignalDownscale);
    const auto addWrapper = [&](const char* name, float px, float py) {
        Case c;
        c.name = name;
        c.op = kOpDenoiseReproject;
        c.selectedTargetPdf = static_cast<float>(kReprSubWrapper);   // [3]
        c.a.pos = {px, py, kReprHalfX};                              // [6][7][8]
        c.a.nrm = {kReprHalfY, 0.0f, 0.0f};                          // 本档不读 [10]
        std::array<float, kOutFloats> e{};
        e[0] = px;   // mv = 0 ⟹ 落点必须回到本格（**每条档位**都得成立；不成立就是取整口径错）
        e[1] = py;
        e[2] = (px + 0.5f / cpuTier) / kReprHalfX;
        e[3] = (py + 0.5f / cpuTier) / kReprHalfY;
        e[15] = 1.0f;
        c.expected = e;
        c.relTol = 0.0;  c.absTol = 0.0;
        cases.push_back(c);
        return cases.size() - 1;
    };
    const size_t w00 = addWrapper("⑦产品包装 px=(0,0)", 0.0f, 0.0f);
    const size_t wAB = addWrapper("⑦产品包装 px=(100,50)", 100.0f, 50.0f);
    const size_t w75 = addWrapper("⑦产品包装 px=(7,5)", 7.0f, 5.0f);
    // 阳性锚点：倍数 ≥2 时 ⑦ 的样本点 UV 必须与"块中心"不同（与 ① 同一把尺子，但按当前档派生）
    if (RGL::kRtgiSignalDownscale >= 2u) {
        const bool differs = (100.0f + 0.5f) / kReprHalfX != cases[wAB].expected[2];
        REQUIRE_MESSAGE(differs, "⑦ 在 D=" << RGL::kRtgiSignalDownscale << " 档下与块中心写法同值 ⟹ 失明");
    }

    const auto got = runCases(cases);

    // 档位不变式（实机值上判，不是判期望表自己）：uv·(D·half) − 0.5 == D·px
    const auto invariantOff = [&](size_t caseIdx, uint32_t slot, float grid) {
        const float uv = got[caseIdx * kOutFloats + slot];
        return uv * (cpuTier * grid) - 0.5f;
    };
    CHECK_MESSAGE(invariantOff(wAB, 2, kReprHalfX) == 100.0f * cpuTier,
        "px=100 的样本不在渲染纹素 " << (100.0f * cpuTier) << " 的中心："
        << invariantOff(wAB, 2, kReprHalfX));
    CHECK_MESSAGE(invariantOff(wAB, 3, kReprHalfY) == 50.0f * cpuTier,
        "py=50 的样本不在渲染纹素 " << (50.0f * cpuTier) << " 的中心："
        << invariantOff(wAB, 3, kReprHalfY));
    CHECK_MESSAGE(invariantOff(w75, 2, kReprHalfX) == 7.0f * cpuTier,
        "px=7 的样本不在渲染纹素 " << (7.0f * cpuTier) << " 的中心："
        << invariantOff(w75, 2, kReprHalfX));
    CHECK_MESSAGE(invariantOff(w00, 2, kReprHalfX) == 0.0f,
        "px=0 的样本不在渲染纹素 0 的中心：" << invariantOff(w00, 2, kReprHalfX));

    const bool tieredMatchesSampleUv
        = got[tD2 * kOutFloats + 2] == got[iAB * kOutFloats + 2]
        && got[tD2 * kOutFloats + 3] == got[iAB * kOutFloats + 3];   // doctest 只吃单个二元比较
    CHECK_MESSAGE(tieredMatchesSampleUv,
        "⑥ 的 D=2 与 ① 的样本点 UV 不再是同一个数 ⟹ 同一条口径有了两条实现");
    // D=1 档的往返：full(=px) → grid 必须回到 px（expected[4][5] 已含；这里读实机值再判一次，
    // 因为"expected 写对、实机算错"才是被测对象，写 expected 时顺手抄对不算证据）。
    const bool d1RoundTrip
        = got[tD1 * kOutFloats + 4] == 100.0f && got[tD1 * kOutFloats + 5] == 50.0f;
    CHECK_MESSAGE(d1RoundTrip,
        "D=1 的往返不恒等：" << got[tD1 * kOutFloats + 4] << "," << got[tD1 * kOutFloats + 5]);
    const bool d4RoundTrip = got[tD4 * kOutFloats + 4] == 7.0f && got[tD4 * kOutFloats + 5] == 5.0f;
    CHECK_MESSAGE(d4RoundTrip,
        "D=4 的往返不恒等：" << got[tD4 * kOutFloats + 4] << "," << got[tD4 * kOutFloats + 5]);
    const bool d1Origin = got[tD10 * kOutFloats + 0] == 0.0f
        && got[tD10 * kOutFloats + 2] == 1.0f / 1024.0f;
    CHECK_MESSAGE(d1Origin,
        "D=1 的 (0,0) 样本不在渲染像素 0 的中心：" << got[tD10 * kOutFloats + 2]);

    // ── ⑤ 性质断言（与被测算子写法无关的第二判据）：样本点换回**全纹素**坐标后必须恰为 `2·px`。
    //    这就是"半 texel px 的样本 = 全像素 2px 的中心"的直接数值表达；块中心写法会给 `2px + 0.5`。
    //    uv·full − 0.5 在 dyadic 输入下每一步精确 ⟹ 仍按逐位判。
    const auto fullCoord = [&](size_t caseIdx, uint32_t slot, float full) {
        const float uv = got[caseIdx * kOutFloats + slot];
        return uv * full - 0.5f;
    };
    CHECK_MESSAGE(fullCoord(i00, 2, kReprFullX) == 0.0f,
        "px=0 的样本不在全像素 0 的中心：" << fullCoord(i00, 2, kReprFullX));
    CHECK_MESSAGE(fullCoord(i75, 2, kReprFullX) == 14.0f,
        "px=7 的样本不在全像素 14 的中心：" << fullCoord(i75, 2, kReprFullX));
    CHECK_MESSAGE(fullCoord(iAB, 2, kReprFullX) == 200.0f,
        "px=100 的样本不在全像素 200 的中心：" << fullCoord(iAB, 2, kReprFullX));
    CHECK_MESSAGE(fullCoord(i75, 3, kReprFullY) == 10.0f,   // py=5 ⟹ 全像素 2·5 = 10
        "py=5 的样本不在全像素 10 的中心：" << fullCoord(i75, 3, kReprFullY));
}


// ── op26：NRD 命中距离归一化（P1 真 hitDist，**真函数** `rtgi_denoise_shape.slang::denoiseNormHitDist`）──
//
// ## 这一档补的是什么空洞
// 产品式子（`rtgi_denoise_shape.slang`，注释里点明「`IN_DIFF/SPEC_RADIANCE_HITDIST.w` **必须**是这个
// 归一化值，不是原始世界距离」）：
//     smc = (1 − exp2(−200·r²)) · pow(saturate(r), 0.5)      // NRD 的 spec magic curve
//     f   = (3 + |viewZ|·0.1) · lerp(20, 1, smc)             // 归一化长度（米），随视深变长、随粗糙度变短
//     h   = saturate(t / max(f, 1e-6))                        // 交付值 ∈ [0,1]
// P1 之前它**一个判据都没有**：两个调用点都在门后进图（`just test` 摸不到设备），而 pack 侧写的是
// 假常数 0.5 —— 连"调用"都没有。今天它成了 NRD 合同的 `.w`，写反 / 忘 `abs` / 量纲错（把欧氏距离
// 当线性视深传进来）全都不响亮，只在画面上表现为"远处糊成一片/近处不降噪"。
//
// ## 期望值出处（不抄被测函数）
// 全部挑**闭式可手推**的输入：r ∈ {0,1} 时 `smc` 落在 0 / 1（`exp2(-200)` 在 fp32 下溢到 0），
// `lerp(20,1,smc)` 因此落在**端点** = 20 / 1；|viewZ| 只取 0/10/370/500 四档，f 相应是
// 60 / 80 / 800 / 1060；t 取 f 的四分之一 / 二分之一 / 恰等 / 两倍，于是 t/f 是 0.25 / 0.5 / 1 /
// 1 这类**手推得出**的数（⑧ 那条闭式 = 分数 50/53）。期望值一个都不是从被测函数跑出来的。
// 判据档 = 相对 1e-6（**不是**逐位），为什么不逐位与实测的 1 ULP 地板 → 下面 `add` 那条注释。
TEST_CASE("NRD 命中距离归一化：t=0 恰 0 / 很远夹到 1 / 粗糙度与视深各自缩短与拉长 f / 符号与值域") {
    std::vector<Case> cases;
    // 一条 case = (名字, t 引擎单位, viewZ, rough, 期望 h, 米刻度 s)。s **默认 1.0** ⟹ 下面
    // ①–⑨ 那批 s=1 的期望值与 P1（加这枚参数之前）**逐字一条没改**：这比"另写一条 s=1 的对照"
    // 强，因为它量的就是原来那批期望本身——公式若被改动（比如把 s 错乘到 0.1 或 20 上），
    // 原样保留的那批当场红。序号一律**取 add() 的返回值**，
    // 不手写常量（第一版手写过一次，多加了一条 ⑥(c) 就把 ⑦(a)(b) 的序号顶偏一位，
    // 交叉判据当场比错人 —— 那种红看起来像"产品的 abs 掉了"，其实是夹具的号）。
    const auto add = [&](const char* name, float t, float viewZ, float rough, float want,
                        float meterScale = 1.0f) {
        Case c;
        c.name = name;
        c.op = kOpDenoiseNormHitDist;
        c.a.pdf = t;            // [15] 命中距离（米）
        c.a.weightSum = viewZ;  // [16] 线性视深
        c.b.pdf = rough;        // [28] 线性粗糙度
        c.b.weightSum = meterScale;  // [29] 米刻度 s（P1.5；默认 1.0 = NRD 标准档）
        std::array<float, kOutFloats> e{};
        e[0] = want;
        e[15] = 1.0f;  // 跑到本分支
        c.expected = e;
        // 🔴 判据档 = **相对 1e-6 / 绝对 1e-9**，不是逐位。档不许现调，所以把读数摆在这：
        //   实测（本机 RADV STRIX_HALO，2026-11-17 首跑，日志 `/home/robin/program/denoise_run/log/
        //   p1_testgpu2.txt`）：期望 0.25 / 0.5 / 1.0 的**五条**（②③⑤(a)⑥(a)⑥(b)）各差
        //   **相对 5.96e-8 = 2⁻²⁴ = 1 ULP**，而 ①(0)、④(夹到 1)、⑦(a)(40/80)、⑧、⑨ 逐位相同。
        //   期望值本身没算错（`actual` 打出来仍是 0.25/0.5/1，差在第 24 位）。
        //   ⟂ 推测（**不是**结论）：`t == f` 也给 `1 − 6e-8` 而不是 1，这个形状与"除法被
        //     lowering 成 `t·rcp(f)`"一致；本刀不追它，追它是另一件事。
        //   为什么不能因此改成逐位：逐位在这里量的是**这一台驱动的算术**，不是本刀的契约，
        //   换驱动就可能翻脸；而 1e-6 与这条地板之间还有 16 倍余量，下面每一条真错
        //   （abs 掉 / 端点写反 / 欧氏当线性 / tMax 换值）量级都在 **1e-2 ~ 1e0**，判据不失明。
        c.relTol = 1e-6;  c.absTol = 1e-9;
        cases.push_back(c);
        return cases.size() - 1;
    };

    // ── ①②③④ 任务书钉的那两极（0 = 命中在表面、1 = 很远），在 r=0 / viewZ=0 这一档 ──
    // r=0 ⟹ smc = (1−exp2(0))·pow(0,0.5) = 0 ⟹ f = (3+0)·lerp(20,1,0) = 3·20 = **60**。
    const size_t iZero = add("① t=0 ⟹ 恰 0（命中就在接收面上）", 0.0f, 0.0f, 0.0f, 0.0f);
    const size_t iQuarter = add("② t=15 = f/4 ⟹ 0.25", 15.0f, 0.0f, 0.0f, 0.25f);
    const size_t iHalf = add("③ t=30 = f/2 ⟹ 0.5（式子的中点）", 30.0f, 0.0f, 0.0f, 0.5f);
    const size_t iFar = add("④ t=120 = 2f ⟹ 夹到 1.0（很远）", 120.0f, 0.0f, 0.0f, 1.0f);

    // ── ⑤ 边界与退化输入（都是"值域不许破"的形状，不是"算得对"）──
    add("⑤(a) t=f 恰等 ⟹ 1.0（60/60）", 60.0f, 0.0f, 0.0f, 1.0f);
    const size_t iBig = add("⑤(b) t=1e9（哨兵级大数）⟹ 1.0", 1.0e9f, 0.0f, 0.0f, 1.0f);
    add("⑤(c) t=+∞ ⟹ 1.0 而不是 NaN", std::numeric_limits<float>::infinity(), 0.0f, 0.0f, 1.0f);
    // 负 t 不是本链会产出的输入（resolve 写的是 `length(...)` ≥ 0），但 `saturate` 的下界在这里
    // 才有唯一一次被钉到：只夹上界（= `clamp(x,0,1)` 写成 `min(x,1)`）在这一条红，而那种错
    // 会一路进 NRD 的 `.w`（REBLUR 拿负数当"表面后面的命中"）。
    add("⑤(d) t=−3 ⟹ 夹到 0（saturate 的下界也承重）", -3.0f, 0.0f, 0.0f, 0.0f);

    // ── ⑥ 粗糙度那一条轴：r=1 ⟹ smc=1 ⟹ f = 3·lerp(20,1,1) = 3·1 = **3** ──
    // 🔴 与 ② **同一个 t=15** 对比才有意义：r=0 给 0.25、r=1 给 1.0（15/3=5 ⟹ 夹到 1）。
    //    只钉"它变短"而不钉同一个 t 的两个读数，"把 lerp 的两个端点写反"这种改法照样能过。
    add("⑥(a) r=1、t=1.5 = f/2 ⟹ 0.5（f 缩到 3）", 1.5f, 0.0f, 1.0f, 0.5f);
    add("⑥(b) r=1、t=3 = f ⟹ 1.0", 3.0f, 0.0f, 1.0f, 1.0f);
    add("⑥(c) r=1、t=15（与 ② 同一个 t）⟹ 1.0", 15.0f, 0.0f, 1.0f, 1.0f);

    // ── ⑦ 视深那一条轴：f 随 |viewZ| **拉长**（远处一个面要更长的命中才到同一个 h）──
    // viewZ=−10 ⟹ |v|·0.1 = 1 ⟹ f = 4·20 = 80 ⟹ t=40 = f/2 ⟹ 0.5。
    const size_t iNeg = add("⑦(a) viewZ=−10、r=0、t=40 = f/2 ⟹ 0.5（f 拉到 80）",
        40.0f, -10.0f, 0.0f, 0.5f);
    const size_t iPos = add("⑦(b) viewZ=+10（与 ⑦(a) 同号对称）⟹ 同一个 0.5",
        40.0f, 10.0f, 0.0f, 0.5f);
    // viewZ=−370 ⟹ |v|·0.1 = 37 ⟹ f = 40·20 = 800 ⟹ t=400 = f/2 ⟹ 0.5。
    // 🔴 这一条**不夹到 1** 才是重点：⑦(a) 的 t=40 在这一档只给 40/800 = 0.05，
    //    所以"把 viewZ 当常量传/拿欧氏距离冒充"这类改法在两档之间给出的数不同。
    add("⑦(c) viewZ=−370、t=400 = f/2 ⟹ 0.5（f 拉到 800）", 400.0f, -370.0f, 0.0f, 0.5f);

    // ── ⑧ **出厂 miss 哨兵的实际读数**（本条是"事实"，不是"该如此"）──
    // resolve 对天空/空 reservoir 写 `push.tMax` = 1000 m（装配层那枚占位远界）。在**远景**接收面
    // （viewZ=−500）上 f = (3+50)·20 = 1060 > 1000 ⟹ h = 1000/1060 = **50/53 ≈ 0.9434**，
    // **不是** 1.0。这一条把它钉成读数：将来有人把 tMax 改小、或把哨兵换成别的值，这里会红，
    // 而"miss 一定是 1"那种想当然的说法当场被自己这张表推翻（写报告时的口径与代码对账全靠它）。
    add("⑧ miss 哨兵 t=1000 在 viewZ=−500 上 = 50/53 ≈ 0.943（**不是** 1）", 1000.0f, -500.0f,
        0.0f, 50.0f / 53.0f);
    // 同一个 t=1000 在近处（viewZ=−10，f=80）⟹ 12.5 ⟹ 夹到 1：miss 只在 |viewZ| ≳ 9970 m 才不满 1。
    add("⑨ 同 ⑧ 的 t=1000 在近处（f=80）⟹ 夹到 1.0", 1000.0f, -10.0f, 0.0f, 1.0f);

    // ── ⑩ P1.5 米刻度档：s = 0.01（出厂默认）──
    // 同一个"公式"在 s=0.01 下 f = 3·0.01·20 = **0.6**（r=0 / viewZ=0），所以 t 也要跟着缩 100 倍
    // 才落在同样的 h 上 —— 期望值因此照抄 ①②③⑤(a)④ 的比值，只是 t 换了量级（手推，非被测码）。
    add("⑩(a) s=0.01、t=0 ⟹ 恰 0（两极不随 s 漂）", 0.0f, 0.0f, 0.0f, 0.0f, 0.01f);
    add("⑩(b) s=0.01、t=0.15 = f/4 ⟹ 0.25", 0.15f, 0.0f, 0.0f, 0.25f, 0.01f);
    const size_t s001Half = add("⑩(c) s=0.01、t=0.30 = f/2 ⟹ 0.5", 0.30f, 0.0f, 0.0f, 0.5f, 0.01f);
    add("⑩(d) s=0.01、t=0.60 = f ⟹ 1.0", 0.60f, 0.0f, 0.0f, 1.0f, 0.01f);
    const size_t s001Far = add("⑩(e) s=0.01、t=1.20 = 2f ⟹ 夹到 1.0", 1.20f, 0.0f, 0.0f, 1.0f, 0.01f);
    // 粗糙度那一支同样跟着 s 走：r=1 ⟹ f = 3·0.01·1 = 0.03 ⟹ t=0.015 = f/2 ⟹ 0.5。
    add("⑩(f) s=0.01、r=1、t=0.015 = f/2 ⟹ 0.5", 0.015f, 0.0f, 1.0f, 0.5f, 0.01f);
    // 视深那一支**不**乘 s（B=0.1 无量纲）：viewZ=−10 ⟹ f = (0.03 + 1)·20 = 20.6 ⟹ t=10.3 = f/2。
    // 非 dyadic（0.03 不是二进制精确值）⟹ 默认容差；这条存在的理由 = 钉住"只有 A=3 乘 s"，
    // 把 s 错乘到 0.1 上的写法会给 f = (0.03 + 0.001)·20 = 0.62 ⟹ h = 16.3 ⟹ 夹到 1.0，红。
    const size_t s001ViewZ = add("⑩(g) s=0.01、viewZ=−10、t=10.3 ⟹ 0.5（B 不乘 s）",
        10.3f, -10.0f, 0.0f, 0.5f, 0.01f);
    // 🔴 退化档 s=0 的**后果**留在这里当读数（配置层把它拒了，解析期判点在
    // `runtime_config:failfast::readRtgiDenoiseBlock`）：f 塌到 max(0,1e-6) ⟹ 任何正命中都=1。
    // 记这条不是为了"允许 0"，而是为了让"为什么必须在解析期拒"有一句实测话，而不是形容词。
    add("⑩(h) s=0（**解析期已拒**，本条只记后果）：t=0.3 ⟹ 1.0", 0.3f, 0.0f, 0.0f, 1.0f, 0.0f);

    // ── ⑪ 同一个 (t, viewZ, r) 在两档 s 下的对照（把"100 倍"这件事钉成关系判据）──
    // t=0.3：s=1 给 0.005（0.3/60），s=0.01 给 0.5（0.3/0.6）——差 **100 倍**，正是"分母比整景
    // 大 ~50 倍"那个量级的直接表达。s 变小 ⟹ f 变小 ⟹ h 变大，在未饱和处严格单调。
    const size_t s1Half = add("⑪(a) s=1、t=0.3 ⟹ 0.005（旧档：被压扁的那个值）",
        0.3f, 0.0f, 0.0f, 0.005f);

    const auto got = runCases(cases);

    // ── 性质断言（与被测算子写法无关的第二判据）──
    // 🔴 下面几条**不**再算一遍式子：量的是"值域 / 单调 / 符号对称"这三条与写法无关的性质。
    const auto at = [&](size_t idx) { return got[idx * kOutFloats + 0]; };
    // (i) 值域：每一条（含 +∞、1e9、负 t 那三条）都必须落在 [0,1] 且非 NaN。
    for (size_t i = 0; i < cases.size(); ++i) {
        const float v = at(i);
        // doctest 只吃单个二元比较（本文件那条老规矩），值域判据因此拆成上下界两条。
        CHECK_MESSAGE(v >= 0.0f, "case " << i << "「" << cases[i].name << "」的输出为负：" << v);
        CHECK_MESSAGE(v <= 1.0f, "case " << i << "「" << cases[i].name << "」的输出大于 1：" << v);
        CHECK_MESSAGE(v == v, "case " << i << "「" << cases[i].name << "」输出 NaN");
    }
    // (ii) 对 t 单调不减（①→②→③→④，同一条 r/viewZ 档）。
    CHECK(at(iZero) <= at(iQuarter));
    CHECK(at(iQuarter) <= at(iHalf));
    CHECK(at(iHalf) <= at(iFar));
    // (iii) 对 viewZ 的**符号**不变：abs 掉了的话 ±10 两档分家（−10 ⟹ f = (3−1)·20 = 40 ⟹
    //       40/40 = 1.0，与 +10 的 0.5 差 **2 倍**）。这一条**不**用上面那张表的 1e-6 档：
    //       两档经 `abs` 之后喂进算式的是**同一个位型** ⟹ 差应当恰为 0，取 1e-9 只是给
    //       "abs 在两档上走了不同指令"这类病留一点余地；真错（2 倍分家）在这个档之上 8 个数量级。
    const float asym = std::abs(at(iNeg) - at(iPos));
    CHECK_MESSAGE(asym <= 1e-9f,
        "viewZ 的 ± 两档不再同号（abs 掉了？）：" << at(iNeg) << " vs " << at(iPos));
    // (iv) "很远"那一极必须真的是 1（任务书的 1 = 很远），且与 ⑤(b) 的 1e9 同值。
    CHECK(at(iFar) == 1.0f);
    CHECK(at(iBig) == 1.0f);
    // (v) **s 的关系判据**（不重述公式，只量两档之间的大小与倍数关系）：
    //     · 未饱和处 s 越小 h 越大，且比值 = 两档 f 之比 = 100（0.3/0.6 vs 0.3/60）。
    //     · 两极不随 s 漂：t=0 在两档都必须是 0；"足够远"在两档都必须是 1。
    const float h1 = at(s1Half), h001 = at(s001Half);
    CHECK_MESSAGE(h001 > h1, "s 变小而 h 没变大（0.01 档 " << h001 << " ≤ 1.0 档 " << h1 << "）");
    const float ratio = h001 / h1;
    CHECK_MESSAGE(std::abs(ratio - 100.0f) <= 1e-3f * 100.0f,
        "两档 h 的比值不是 100（实际 " << ratio << "）⟹ 米刻度乘错了对象（应只乘 A=3）");
    CHECK_MESSAGE(at(s001Far) == 1.0f, "s=0.01 档的「很远」那一极不是 1");
    // ⑩(g) 与 ⑦(a) 是**同一个 t=10.3**（viewZ=−10）在两档下的对照：s=1 时 f=80 ⟹ h≈0.129，
    // s=0.01 时 f=20.6 ⟹ h=0.5 ⟹ 比值 3.88（=(3+1)/(0.03+1)，**不是** 100）——这条钉的是
    // "viewZ 那一项不乘 s"：若连它一起乘了，两档 f 会同比例缩 ⟹ 比值恰好=100，这里当场红。
    const float hView1 = 10.3f / 80.0f;
    CHECK_MESSAGE(std::abs(at(s001ViewZ) / hView1 - 3.88f) <= 0.02f,
        "s 疑似连 viewZ 项一起乘了（比值应 3.88，实际 " << at(s001ViewZ) / hView1 << "）");
}

// ── op27：NRD 历史置信度（P3 真 mvZ，**真函数** `rtgi_denoise_shape.slang::denoiseHistoryConfidence`）──
//
// ## 为什么这条只能上设备（而 P3 其余的判据都留在源树文本）
// 本 op 的全部判点都在**数值边界**上：界上该 0、界内该 4 次幂、NaN 该降 0、eps 该兜住。
// 源树文本对这些形状一律失明（比较符号反 / 少一层 max / 幂指数错，都是"合法的一行代码"），
// 而画面上只表现为"历史响应有点怪"——P2b 那批运动档读数已经证明这类漂移端到端量不出来。
//
// ## 变异红线（按本文件既有口径：预期红条数，未逐条注入实测的都标"未注入"）
//   · 把 `kDenoiseDepthRelTol` 改成 0.2 → ②③④ 三条一起红（界上的点落进带内）
//   · 删掉外层 `max(depthDenom, kDenoiseDepthEps)` → ⑨ 红（0.0625 → 0）
//   · 删掉内层 `max(abs(prevZExp), kDenoiseDepthEps)` → ⑨ 红（同上，另一个原因）
//   · `pow(…, kDenoiseConfidencePower)` 的指数改 1 → ⑤(d)(e) ⑥(a)(b)(c) ⑦ ⑩ 全红（中间带全抬起来）
//   · 守卫 `!(prevZ > 0.0)` 改成 `prevZ == 0.0` → ⑧(b)(e) 红（负数与 NaN 被放行）
//   · 法向阈值判式 `>=` 改 `>` → ⑤(b) 红；把 `normalDot >= thr` 那整条守卫删掉 → ⑤(a)(c) 红
//   · 探针自己把式子重述一遍（不调产品函数）→ 本 op 对产品的错全盲（本文件反复那条）
TEST_CASE("NRD 历史置信度：完美=1 / 阈值=0 / 法向反向=0 / 守卫与两条轴的单调 / NaN 降 0") {
    // 被测 = 产品真函数 `denoiseHistoryConfidence(prevZ, prevViewZExpected, normalDot)`
    //   （`rtgi_denoise_shape.slang`，P3 起同时是 pack 写 `guides0.z` 与 temporal 读它做慢历史帽加成
    //    的**唯一**式子来源）。为什么必须上设备：它的两个消费点都在门后进图（`just test` 只钉得到
    //    源树文本），而它的失效全在**数值边界**上 —— 比较符号反、少一层 clamp、幂指数错、
    //    eps 那一层 max 丢一个，画面上都只是"历史响应有点怪"，没有任何端到端读数能归因。
    // 期望值 = 本文件测试侧**手工推**的 dyadic 数（0.5 的整数次幂），不是被测码算出来的。
    std::vector<Case> cases;
    // 一条 case = (名字, prevZ, prevViewZExpected, normalDot, 期望 conf)。
    // 🔴 判据档与 op26 同一族（相对 1e-6 / 绝对 1e-9）：`pow(x, 4.0)` 在驱动里可能 lower 成
    //   `exp2(4·log2(x))`（本文件 op26 那批读数记过 1 ULP），所以不拿逐位卡它；而下面每一条
    //   真错的量级都在 **1e-2 ~ 1e0**，档不失明。档不许现调。
    const auto add = [&](const char* name, float prevZ, float prevZExp, float normalDot,
                        float want) {
        Case c;
        c.name = name;
        c.op = kOpDenoiseHistoryConfidence;
        c.a.pdf = prevZ;        // [15] prevZ（历史那一格的线性视深）
        c.a.weightSum = prevZExp;  // [16] prevViewZExpected（上一帧相机的预测）
        c.a.M = normalDot;        // [17] dot(n, nPrev)
        std::array<float, kOutFloats> e{};
        e[0] = want;
        e[15] = 1.0f;
        c.expected = e;
        c.relTol = 1e-5;  c.absTol = 1e-9;
        cases.push_back(c);
        return cases.size() - 1;
    };

    // ── ① 两极：完美对齐必须恰 1，界外必须恰 0 ──
    // prevZ = prevZExp = 10 ⟹ Δ=0 ⟹ depthConf=1；nd=1 ⟹ normalConf=(1−0.9)/0.1=1（float 里
    // 是 1.0000002 ⟹ 被 denoiseClamp01 夹回 1）⟹ pow(1,4)=1。**这条是阳性锚点**：式子任何一处
    // 整体错（少一项 / 阈值搬丢）都先把 1 弄没，后面那些 0 就成了"一起错出来的绿"。
    const size_t iPerfect = add("① 完美对齐（Δ=0、nd=1）⟹ 恰 1", 10.0f, 10.0f, 1.0f, 1.0f);
    // 阈值**恰在界上**：Δ = 0.1·10 = 1 ⟹ depthConf = 1 − 1 = 0 ⟹ 0。
    // 🔴 这一条钉的是"≤ 还是 <"与"阈值搬没搬对"：把 0.1 写成 0.2 或把判式改成严格小于，
    //   边界点上会给非零（或该 1 的相邻点变 0，见 ①）。
    const size_t iAtTol = add("② Δ 恰等于容差 0.1·prevZExp=1 ⟹ 恰 0（界上）", 11.0f, 10.0f, 1.0f, 0.0f);
    add("③ Δ 超界（Δ=5 ≫ 1）⟹ 0（clamp01 的下界承重）", 15.0f, 10.0f, 1.0f, 0.0f);
    // 反向同样拒：Δ 的符号不该影响判据（abs 掉了就是恒 1，本条红）。
    add("④ Δ=−1（界内边界、另一侧）⟹ 恰 0", 9.0f, 10.0f, 1.0f, 0.0f);

    // ── ⑤ 法向那一条轴：反向必须 0，阈值以下必须 0 ──
    add("⑤(a) 法向**反向**（nd=−1）⟹ 0（视角相关的错误历史，不领情）", 10.0f, 10.0f, -1.0f, 0.0f);
    add("⑤(b) nd 恰在阈值 0.9 ⟹ 0（normalConf=(0.9−0.9)/0.1）", 10.0f, 10.0f, 0.9f, 0.0f);
    add("⑤(c) nd 略低于阈值 0.899 ⟹ 0（判式是 `>=` 不是 `>`，改反就漏）", 10.0f, 10.0f, 0.899f, 0.0f);
    // 深度完美、只有法向半程：normalConf = (0.95−0.9)/0.1 = 0.5 ⟹ pow(0.5,4) = 1/16。
    const size_t iHalfNormal = add("⑤(d) Δ=0、nd=0.95 ⟹ 0.5⁴ = 0.0625", 10.0f, 10.0f, 0.95f, 0.0625f);
    // nd=0.975 ⟹ normalConf=0.75 ⟹ 0.75⁴ = 81/256 = 0.31640625。
    const size_t iThreeQuarterNormal
        = add("⑤(e) Δ=0、nd=0.975 ⟹ 0.75⁴ = 0.31640625", 10.0f, 10.0f, 0.975f, 0.31640625f);

    // ── ⑥ 深度轴的中间带（把 4 次幂这件事钉成"比线性快得多"的形状）──
    const size_t iQuarterDepth = add("⑥(a) Δ=0.25（= 容差的 1/4）⟹ 0.75⁴ = 0.31640625",
        10.25f, 10.0f, 1.0f, 0.31640625f);
    const size_t iHalfDepth = add("⑥(b) Δ=0.5（= 容差的一半）⟹ 0.5⁴ = 0.0625",
        10.5f, 10.0f, 1.0f, 0.0625f);
    const size_t iThreeQuarterDepth = add("⑥(c) Δ=0.75 ⟹ 0.25⁴ = 0.00390625",
        10.75f, 10.0f, 1.0f, 0.00390625f);
    // 两轴同时半程：0.5·0.5 = 0.25 ⟹ 0.25⁴ = 1/256。这一条**只有**在两项先相乘再取幂时成立；
    // 若有人把 pow 分别作用到两项再相乘（pow(a⁴)·pow(b⁴) = 同样结果，其实等价），换成
    // 把两项各加一次幂的写法（a⁴·b⁴ 与 (ab)⁴ 数学同值 ⟹ 这条不分辨那条），但它钉的是
    // **"乘完只夹一次、再取一次幂"** 这个形状：漏掉 denoiseClamp01 时 0.25⁴ 不变，而把 conf 直接
    // 当 0.25 交出去（幂丢了）就给 0.25 —— 差 **64 倍**。
    add("⑦ 两轴同时半程 ⟹ (0.5·0.5)⁴ = 1/256", 10.5f, 10.0f, 0.95f, 0.00390625f);

    // ── ⑧ 守卫三枚：prevZ≤0 / prevZExp≤0 / NaN（三条各钉一次）──
    // 为什么这三条比"算得对"更重要：pack 里 prevZ 读的是**跨帧纹理**，换代帧可能读到未初始化
    // 内容（含 NaN / 负 / 0），而 conf 顺着 slowCap 直接进 EMA —— 一个 NaN 会污染整张历史。
    add("⑧(a) prevZ = 0（无历史格）⟹ 0", 0.0f, 10.0f, 1.0f, 0.0f);
    add("⑧(b) prevZ < 0（测度被搞错的形态）⟹ 0", -3.0f, 10.0f, 1.0f, 0.0f);
    add("⑧(c) prevZExp = 0（天空 / 重建失败）⟹ 0", 10.0f, 0.0f, 1.0f, 0.0f);
    add("⑧(d) prevZExp < 0 ⟹ 0", 10.0f, -10.0f, 1.0f, 0.0f);
    const size_t iPrevNa
        = add("⑧(e) prevZ = NaN ⟹ 0（**不许**把 NaN 交出去）", std::numeric_limits<float>::quiet_NaN(),
            10.0f, 1.0f, 0.0f);
    const size_t iExpNaN
        = add("⑧(f) prevZExp = NaN ⟹ 0", 10.0f, std::numeric_limits<float>::quiet_NaN(), 1.0f, 0.0f);
    const size_t iNdNaN
        = add("⑧(g) nd = NaN ⟹ 0（`!(nd >= thr)` 把 NaN 与反向一起拒）", 10.0f, 10.0f,
            std::numeric_limits<float>::quiet_NaN(), 0.0f);
    add("⑧(h) nd = +∞ ⟹ 夹到 1（normalConf 的 denoiseClamp01 承重）", 10.0f, 10.0f,
        std::numeric_limits<float>::infinity(), 1.0f);

    // ── ⑨ 视深 → 0 时 eps 兜底（两条 max 各钉一次）──
    // prevZExp = 5e-4 ⟹ max(5e-4, 1e-3) = 1e-3 ⟹ denom = 0.1·1e-3 = 1e-4 ⟹ 外层 max(1e-4, 1e-3)
    // = **1e-3** ⟹ Δ=5e-4 ⟹ 1 − 0.5 = 0.5 ⟹ 0.0625。
    // 🔴 这条是"两条 max 少一条"的唯一抓法：外层 max 没了 → denom=1e-4 → 比值 5 → 夹 0；
    //   内层 max 没了 → denom=0.1·5e-4=5e-5 → 比值 10 → 夹 0。两者都给 0，与 0.0625 差在**极性与量级**。
    const size_t iEpsFloor = add("⑨ 视深 5e-4 处由 eps=1e-3 兜底 ⟹ 0.5⁴ = 0.0625",
        1.0e-3f, 5.0e-4f, 1.0f, 0.0625f);
    // 大视深：容差**跟着视深长**（相对量纲）。|Δ| = 1 在 100 m 处只吃掉容差(10)的 1/10。
    add("⑩ 远场 prevZExp=100、Δ=1（= 容差的 1/10）⟹ 0.9⁴ = 0.6561", 101.0f, 100.0f, 1.0f,
        0.6561f);

    const auto got = runCases(cases);
    const auto at = [&](size_t idx) { return got[idx * kOutFloats + 0]; };

    // ── 性质断言（与写法无关的第二判据）──
    // (i) 值域与非 NaN：含三枚 NaN 输入在内，任何输入都不许把 NaN 交出去。
    for (size_t i = 0; i < cases.size(); ++i) {
        const float v = at(i);
        // doctest 只吃单个二元比较（本文件那条老规矩）。
        CHECK_MESSAGE(v >= 0.0f, "case " << i << "「" << cases[i].name << "」的输出为负：" << v);
        CHECK_MESSAGE(v <= 1.0f, "case " << i << "「" << cases[i].name << "」的输出大于 1：" << v);
        CHECK_MESSAGE(v == v, "case " << i << "「" << cases[i].name << "」输出 NaN（守卫漏了）");
    }
    // (ii) 深度轴单调不增：Δ 越大 conf 越小（① ≥ ⑥(a) ≥ ⑥(b) ≥ ⑥(c) ≥ ②）。
    CHECK(at(iPerfect) >= at(iQuarterDepth));
    CHECK(at(iQuarterDepth) > at(iHalfDepth));
    CHECK(at(iHalfDepth) > at(iThreeQuarterDepth));
    CHECK(at(iThreeQuarterDepth) > at(iAtTol));
    // (iii) 法向轴单调不增：nd 越接近 1 conf 越大（1 > 0.975 > 0.95）。
    CHECK(at(iPerfect) > at(iThreeQuarterNormal));
    CHECK(at(iThreeQuarterNormal) > at(iHalfNormal));
    // (iv) 三枚 NaN 输入的读数**彼此相同且为 0**（只判"每条都 0"的话，若将来改成"NaN 传下去"，
    //      三条会一起变 NaN 而上面那条 NaN 判据会红 —— 这条是它的配对：0 的**一致性**）。
    CHECK(at(iPrevNa) == at(iExpNaN));
    CHECK(at(iExpNaN) == at(iNdNaN));
    // (v) 幂确实作用了一次而不是两次：0.5 的 4 次幂 = 0.0625，而 8 次幂 = 0.00390625 =
    //     ⑥(c) 的读数 ⟹ "⑥(b) 与 ⑥(c) 不相等"这条已经排除了"指数写 8 又同时写 2"的巧合。
    CHECK_MESSAGE(std::abs(at(iHalfDepth) - 0.0625f) <= 1e-6f,
        "深度轴中点不是 0.5⁴（幂或阈值错了）：" << at(iHalfDepth));
    // (vi) eps 兜底那条与"远场相对容差"那条**同时**成立才说明容差是 `0.1·max(|z|,eps)` 而不是
    //      常量：常量档下 ⑨/⑩ 不会各给 0.0625 / 0.6561。
    CHECK_MESSAGE(std::abs(at(iEpsFloor) - 0.0625f) <= 1e-6f,
        "eps 兜底失效（两条 max 少了一条？）：" << at(iEpsFloor));
}

// ── 2026-11-19 噪点批（交付臂时域取格 + 粗糙度感知法向门）的两条设备判据 ──────────────────
//
// 与源树锚的分工：`tests/test_restir_gi.cppm` 的「2026-11-19 噪点批源树契约」钉**接线与门**
// （谁调了谁、门关那条腿里一个新符号都不许有、两侧门位吃同一个 bool）；这里钉**数值**：
// 双线性坐标/权重的对齐口径、折减式只在 α 上、σ_eff 的 r⁴ 律、以及"粗糙面不再下溢成 0"。
//
// ## 为什么数值这半只能上设备
// 三个被测函数都在入口单元之外（`rtgi_denoise_shape.slang` / `rtgi_atrous_kernel.slang`），
// `just test` 那层拿不到它们；而本批改的恰恰是**只在动的时候才有后果**的东西
// （2026-11-14 那条"静态 mv=0 时两种写法逐位相同"的教训在这里同形：对齐错了静止档读不出来）。
//
// ## 变异红线（读数 → `/tmp/opencode/noisefix/impl/README.md`，全部真跑验红）
//   M1 核里去掉 r⁴ 项（σ_eff = σ_n）        → op29 的 σ 组 [2]/[0] 红 + 权重组 0.169 那条红
//   M2 双线性换回 floor 单格（不减 0.5/D）  → op28 ①/② 的权重与落点红（w0 从 1 变 0.5625）
//   M3 折减换成归一化满权重（alphaEff=alpha）→ op28 ③ 的 fold 组三条全红
//   M7 对齐项写成 `s - 0.5`（漏除 D）        → op28 ① 的 ①(D=2) 与 ⑤(D=1) 各红一边
TEST_CASE("NRD 交付臂 2×2 双线性取格与支撑折减：样本点对齐 / 权和恒 1 / D=1 退化 / floor 不是截断 / α 按 Σw 打折") {
    std::vector<Case> cases;
    // 取值全取 dyadic（1/4、1/8、1/16、1/32）⟹ `f` 与四个乘积在 fp32 里**逐步精确** ⟹
    // 逐位判（relTol = absTol = 0）。这不是洁癖：`0.5625` 这类数一旦进容差，
    // "少减 0.25"这种整档错位就会被 1e-6 的相对容差吃掉一半的分辨力。
    const auto addTaps = [&](const char* name, float sx, float sy, float downscale,
                             float wI0x, float wI0y, float w0, float w1, float w2, float w3) {
        Case c;
        c.name = name;
        c.op = kOpDenoiseBilinearFold;
        c.selectedTargetPdf = static_cast<float>(kFoldSubTapsTiered);   // [3]
        c.a.pos = {sx, sy, downscale};                                  // [6][7][8]
        std::array<float, kOutFloats> e{};
        e[0] = wI0x;  e[1] = wI0y;
        e[2] = w0;    e[3] = w1;    e[4] = w2;    e[5] = w3;
        e[6] = 1.0f;                        // 🔴 四格权重和恒 = 1（纯几何事实，与有效性无关）
        e[7] = downscale;
        e[15] = 1.0f;
        c.expected = e;
        c.relTol = 0.0;  c.absTol = 0.0;
        cases.push_back(c);
        return cases.size() - 1;
    };
    // ① **对齐锚（本刀最要紧的一格）**：样本点在 `i + 0.5/D` ⟹ D=2 时 `s = i + 0.25` 必须
    //    回到 tap `i` 且权恰 1。少减那 0.25 会给 `f = (0.25, 0.25)` ⟹ `w0 = 0.5625`，
    //    而静止档（mv=0）里 `s` **正是** `px + 0.25` ⟹ 每帧都把历史与右/下邻格混起来。
    const size_t tAligned = addTaps("①D=2 s=(10.25,20.25) ⟹ i0=(10,20) 权 (1,0,0,0)",
        10.25f, 20.25f, 2.0f, 10.0f, 20.0f, 1.0f, 0.0f, 0.0f, 0.0f);
    // 自证本条**确实**能区分"不减 0.5/D"（否则"看起来有期望表"会把它读成已覆盖）：
    {
        const float fxNoAlign = 10.25f - std::floor(10.25f);   // 不减 ⟹ f = 0.25
        const float w0NoAlign = (1.0f - fxNoAlign) * (1.0f - fxNoAlign);
        const bool differs = w0NoAlign != cases[tAligned].expected[2];
        REQUIRE_MESSAGE(differs,
            "① 与『不减 0.5/D』的写法同值（" << w0NoAlign << "）⟹ 本条对 M7 失明");
    }
    // ② 单轴跨格：`s = i + 0.75` ⟹ `t = i + 0.5` ⟹ `i` 与 `i+1` 各 0.5（任务书那条锚点）。
    const size_t tHalf = addTaps("②D=2 s=(10.75,20.25) ⟹ x 轴两格各 0.5",
        10.75f, 20.25f, 2.0f, 10.0f, 20.0f, 0.5f, 0.5f, 0.0f, 0.0f);
    REQUIRE(cases[tHalf].expected[3] == 0.5f);
    // ③ 双轴都不对齐 ⟹ 四格乘积（逐位精确），同时验 y 轴那一半（只做 x 的写法在这里红）。
    const size_t tBoth = addTaps("③D=2 s=(7.875,3.625) ⟹ 四格 (0.234375,0.390625,0.140625,0.234375)",
        7.875f, 3.625f, 2.0f, 7.0f, 3.0f, 0.234375f, 0.390625f, 0.140625f, 0.234375f);
    REQUIRE(cases[tBoth].expected[4] == 0.140625f);   // y 那一半单独钉（对称判据的每一半边）
    // ④ D=1 **退化档**：样本点回到通常的纹素中心 `i + 0.5` ⟹ `s = i + 0.5` 权恰 1。
    //    这一条与 ① 合起来才排除"M7 的另一半"：把偏移写成常量 `0.5`（不除 D）在 D=2 时
    //    给 t=(9.75,19.75)、在 D=1 时**恰好正确** ⟹ 只有两档都在表里才红得了一边。
    const size_t tOne = addTaps("④D=1 s=(10.5,20.5) ⟹ 退化回中心（权 1）",
        10.5f, 20.5f, 1.0f, 10.0f, 20.0f, 1.0f, 0.0f, 0.0f, 0.0f);
    REQUIRE(cases[tOne].expected[2] == 1.0f);   // 手推：D=1 时 0.5/1 = 0.5 ⟹ 样本点仍是纹素中心
    {
        // 先自证 **D=1 这一档本身区分不了**"偏移写成常量 0.5"（两种写法在 D=1 上逐位同值）：
        // 它不是失明，是退化档本来同形（与 op23/M26 那条同一口径）。真正把它救回来的是 ①。
        const float tWrongX = 10.5f - 0.5f;                      // 写成常量 0.5（漏除 D）
        const float i0Wrong = std::floor(tWrongX);                // = 10（与正确写法同值）
        const float fWrong = tWrongX - i0Wrong;                   // = 0
        REQUIRE_MESSAGE(fWrong == 0.0f,
            "④ 的构造变了（本条要靠『与 ① 合看』排除 M7 的另一半）");
        // D=2 时"常量 0.5"那版会把 t 推到**前一格**：s=(10.25) ⟹ t=9.75 ⟹ i0=9 ≠ 10。
        const float i0AtD2 = std::floor(10.25f - 0.5f);
        const bool wrongTierRed = i0AtD2 != cases[tAligned].expected[0];
        REQUIRE_MESSAGE(wrongTierRed,
            "①/④ 两档合看仍区分不了『偏移写成常量 0.5』（它在 D=2 会给 i0="
            << i0AtD2 << "，正确值 " << cases[tAligned].expected[0] << "）⟹ 对齐锚对 M7 失明");
    }
    // ⑤ 负侧（画外）：`floor` 而不是向零截断。截断会把 t=-0.125 读成 i0=0（**画内**），
    //    而消费者的 `tap >= 0` 守卫正是靠 i0=-1 才拒掉那一格的支撑（少这一格 = 屏幕边缘白借一格）。
    const size_t tNeg = addTaps("⑤D=2 s=(0.125,0.25) ⟹ i0=(-1,0)（floor 不是截断）",
        0.125f, 0.25f, 2.0f, -1.0f, 0.0f, 0.125f, 0.875f, 0.0f, 0.0f);
    REQUIRE_MESSAGE(cases[tNeg].expected[0] == -1.0f, "⑤ 的期望本身必须把画外那格算成 -1");
    // ⑥ D=4（降级档）：偏移 = 0.5/4 = 0.125；y 轴单独跨格。
    addTaps("⑥D=4 s=(3.125,7.625) ⟹ i0=(3,7) 权 (0.5,0,0.5,0)",
        3.125f, 7.625f, 4.0f, 3.0f, 7.0f, 0.5f, 0.0f, 0.5f, 0.0f);

    // ⑦ 产品**无参**包装：倍数由 `rtgi_signal_grid.slang` 的常量给，测试喂不进去 ⟹ 期望值
    //    改由 **CPU 侧的** `RGL::kRtgiSignalDownscale` 派生（两侧各派一份再比 = 跨侧对账）。
    //    s 取"样本点那一格"（`i + 0.5/D_cpu`）⟹ 无论产品在哪一档，落点都该是 `i`、权恰 1。
    {
        const float tier = static_cast<float>(RGL::kRtgiSignalDownscale);
        Case c;
        c.name = "⑦无参包装：s = i + 0.5/D(cpu) ⟹ 落回 i（档位不变式）";
        c.op = kOpDenoiseBilinearFold;
        c.selectedTargetPdf = static_cast<float>(kFoldSubTapsProduct);   // [3]
        c.a.pos = {100.0f + 0.5f / tier, 50.0f + 0.5f / tier, 0.0f};     // [8] 不被本档读
        std::array<float, kOutFloats> e{};
        e[0] = 100.0f;  e[1] = 50.0f;
        e[2] = 1.0f;    e[3] = 0.0f;  e[4] = 0.0f;  e[5] = 0.0f;
        e[6] = 1.0f;    e[7] = tier;   // [7] 回显生效倍数：与 CPU 那份对上才是"产品取对了档"
        e[15] = 1.0f;
        c.expected = e;
        c.relTol = 0.0;  c.absTol = 0.0;
        cases.push_back(c);
    }
    // ⑧ 支撑折减 `alphaEff = alpha · Σw`：满支撑**逐位不折减**、半支撑打对折、零支撑归零。
    const auto addFold = [&](const char* name, float alpha, float sumW, float want) {
        Case c;
        c.name = name;
        c.op = kOpDenoiseBilinearFold;
        c.selectedTargetPdf = static_cast<float>(kFoldSubAlpha);        // [3]
        c.a.pos = {alpha, sumW, 0.0f};                                  // [6]=alpha [7]=sumW
        std::array<float, kOutFloats> e{};
        e[0] = want;  e[1] = sumW;  e[15] = 1.0f;
        c.expected = e;
        c.relTol = 0.0;  c.absTol = 0.0;
        cases.push_back(c);
        return cases.size() - 1;
    };
    const size_t fFull = addFold("⑧(a) α=1/4、Σw=1 ⟹ 1/4（满支撑逐位不折减）", 0.25f, 1.0f, 0.25f);
    const size_t fHalf = addFold("⑧(b) α=1/4、Σw=1/2 ⟹ 1/8（打对折）", 0.25f, 0.5f, 0.125f);
    const size_t fZero = addFold("⑧(c) α=1/4、Σw=0 ⟹ 0（调用点须另走默认支）", 0.25f, 0.0f, 0.0f);
    const size_t fThreeQuarter = addFold("⑧(d) α=1/2、Σw=3/4 ⟹ 3/8", 0.5f, 0.75f, 0.375f);
    // 🔴 阳性锚点自证：⑧(b)/(d) 与"α 原样返回"（M3 那版）必须不同值，否则整个 fold 组对 M3 失明。
    const bool foldReducesHalf = cases[fHalf].expected[0] != 0.25f;
    const bool foldReducesThreeQuarter = cases[fThreeQuarter].expected[0] != 0.5f;
    REQUIRE_MESSAGE(foldReducesHalf,
        "⑧(b) 的期望等于『不折减』那版（半支撑仍给满 α）⟹ 折减组对 M3 失明");
    REQUIRE_MESSAGE(foldReducesThreeQuarter,
        "⑧(d) 的期望等于『不折减』那版 ⟹ 同上（3/4 支撑必须把 α 打折）");
    REQUIRE_MESSAGE(cases[fFull].expected[0] == 0.25f, "⑧(a) 的满支撑退化必须逐位等于 α 本身");
    REQUIRE_MESSAGE(cases[fZero].expected[0] == 0.0f, "⑧(c) 零支撑必须给 0");
    // ⑨ 未知子模式：恒 0（协议编号不复用；与 op23 的 kReprSubUnknown 同一条纪律）。
    {
        Case c;
        c.name = "⑨未知子模式 ⟹ 恒 0";
        c.op = kOpDenoiseBilinearFold;
        c.selectedTargetPdf = static_cast<float>(kFoldSubUnknown);
        c.a.pos = {10.25f, 20.25f, 2.0f};
        std::array<float, kOutFloats> e{};
        e[15] = 1.0f;
        c.expected = e;
        c.relTol = 0.0;  c.absTol = 0.0;
        cases.push_back(c);
    }

    const auto out = runCases(cases);
    const auto at = [&](size_t i, uint32_t slot) {
        return out[static_cast<size_t>(i) * kOutFloats + slot];
    };
    // ⑩ 性质判据（不重述式子，只判形状）：**同一 α 之下** α_eff 随 Σw 严格单调增，
    //    且满支撑那一端逐位等于 α 本身。🔴 单调性只能在同 α 的族里判（⑧ 四条里 Σw 与 α 同时变，
    //    跨族比大小比的是 α 而不是支撑 —— 这条一开始写错过一次，读数当场替我纠了回来）。
    CHECK(at(fZero, 0u) < at(fHalf, 0u));          // α=1/4：Σw 0 → 1/2
    CHECK(at(fHalf, 0u) < at(fFull, 0u));          // α=1/4：Σw 1/2 → 1（满支撑逐位回 α）
    CHECK(at(fFull, 0u) == 0.25f);
    // 跨族只判"两端夹住"这一条弱形状：α=1/2、Σw=3/4 落在 (α=1/4 满支撑, α=1/2 满支撑) 之间。
    CHECK(at(fFull, 0u) < at(fThreeQuarter, 0u));
    CHECK(at(fThreeQuarter, 0u) < 0.5f);
    // ⑪ 四组取格的权重和**逐位** = 1（"Σw ≤ 1 只在折减之后出现"这条契约的正面：几何权本身和为 1）。
    for (size_t i = 0; i + 1 < cases.size(); ++i) {
        if (cases[i].op != kOpDenoiseBilinearFold)
            continue;
        const float sub = cases[i].selectedTargetPdf;
        if (sub != static_cast<float>(kFoldSubTapsTiered)
			&& sub != static_cast<float>(kFoldSubTapsProduct))
            continue;
        CHECK_MESSAGE(at(i, 6u) == 1.0f, "case " << i << "「" << cases[i].name
            << "」的四格权重和不是 1：" << at(i, 6u));
    }
}

TEST_CASE("à-trous 共享核的粗糙度感知法向门：r=0 逐位回旧式 / 加项恰为 r⁴ / 干石邻域不再下溢为 0 / w 随 r 单调") {
    std::vector<Case> cases;
    const auto addSigma = [&](const char* name, float base, float rough,
                              float wantEff, float wantAtZero, float wantTerm,
                              double relTol = 0.0, double absTol = 0.0) {
        Case c;
        c.name = name;
        c.op = kOpAtrousEdgeWeight;
        c.selectedTargetPdf = static_cast<float>(kEdgeSubSigma);        // [3]
        c.a.pos = {base, rough, 0.0f};                                  // [6]=base [7]=r
        std::array<float, kOutFloats> e{};
        e[0] = wantEff;      // σ_eff(base, r)
        e[1] = wantAtZero;   // σ_eff(base, 0) —— 🔴 必须逐位等于 base（门关/legacy 的退化契约）
        e[2] = wantTerm;     // σ_eff(0, r) —— 把**加项本身**孤立出来（= r⁴）
        e[15] = 1.0f;
        c.expected = e;
        c.relTol = relTol;  c.absTol = absTol;
        cases.push_back(c);
        return cases.size() - 1;
    };
    // ① **退化契约**：r=0 ⟹ σ_eff 逐位回 base。两个下界各钉一次（共享核 0.05、上采样 0.1）：
    //    两枚位为 0 的档走的就是这两条 ⟹ 门关/legacy 逐位锚的数值根据在它们身上。
    const size_t sZeroA = addSigma("①(a) base=0.05、r=0 ⟹ 逐位 = 0.05", kProbeSigmaNormal, 0.0f,
        kProbeSigmaNormal, kProbeSigmaNormal, 0.0f);
    const size_t sZeroB = addSigma("①(b) base=0.1、r=0 ⟹ 逐位 = 0.1（上采样那一端）", 0.1f, 0.0f,
        0.1f, 0.1f, 0.0f);
    REQUIRE(cases[sZeroB].expected[0] == 0.1f);
    // ② **加项 = r⁴（逐位）**：取 dyadic 的 r 与 base ⟹ 连加法都是精确的。
    //    r=0.5 ⟹ r⁴=1/16；r=0.75 ⟹ (3/4)⁴=81/256；r=0.25 ⟹ 1/256。
    const size_t sHalf = addSigma("②(a) base=0.125、r=0.5 ⟹ 0.1875（加项 1/16）",
        0.125f, 0.5f, 0.1875f, 0.125f, 0.0625f);
    addSigma("②(b) base=0.0、r=0.75 ⟹ 81/256", 0.0f, 0.75f, 0.31640625f, 0.0f, 0.31640625f);
    addSigma("②(c) base=0.125、r=0.25 ⟹ 0.12890625（加项 1/256）",
        0.125f, 0.25f, 0.12890625f, 0.125f, 0.00390625f);
    // ③ **实测那一档**（干鹅卵石 roughness 中位 0.737）：加项 ≈ 0.295（期望值出处 = 数学契约
    //    `pow(r,4)` 的 double 计算，不是抄被测式子），容差给 fp32 的舍入预算。
    const double r737 = 0.737;
    const double r4 = r737 * r737 * r737 * r737;
    const size_t sReal = addSigma("③ base=0、r=0.737 ⟹ r⁴ ≈ 0.295",
        0.0f, 0.737f, static_cast<float>(r4), 0.0f, static_cast<float>(r4), 1e-6, 1e-9);
    // 🔴 阳性锚点：加项必须落在 0.29~0.30（= σ_n 的 ~5.9 倍，正是"干石邻域不再断边"的量级）。
    //    若有人把加项写成 r²（≈0.543）或 r（0.737），本条与 ② 的 dyadic 组一起红。
    REQUIRE_MESSAGE(std::abs(r4 - 0.295030) < 1e-4,
        "r⁴ 的期望本身算错了（" << r4 << "）⟹ ③ 是一条会骗人的期望表");
    REQUIRE_MESSAGE(r4 > 5.0 * kProbeSigmaNormal,
        "③ 的加项与 σ_n 之比过小 ⟹ 对『门没打开』这种失败不敏感");

    const auto addWeight = [&](const char* name, float cosT, float rough,
                              float wantRough, float wantZero, double relTol, double absTol) {
        Case c;
        c.name = name;
        c.op = kOpAtrousEdgeWeight;
        c.selectedTargetPdf = static_cast<float>(kEdgeSubWeight);       // [3]
        c.a.pos = {cosT, rough, 0.0f};                                  // [6]=cosθ [7]=r
        std::array<float, kOutFloats> e{};
        e[0] = wantRough;   // w(σ_eff(base, r))
        e[1] = wantZero;    // 同一格在 r=0 下的 w（= 本批之前的旧式，同一个被测函数取的对照）
        e[2] = cosT;        // dot 回显（探针自己的输入摆位自证）
        e[15] = 1.0f;
        c.expected = e;
        c.relTol = relTol;  c.absTol = absTol;
        cases.push_back(c);
        return cases.size() - 1;
    };
    // ④ **反向用例**：dd=0 且 nd=0（中心格自己 / 等法向邻居）⟹ w 恒恰 1，与 σ 开多大**无关**。
    //    这条守的是"打开门不等于把边缘停止整条关掉"：若有人把法向项整条删掉，本条仍绿，
    //    但 ⑤ 与 σ 组会红 —— 两条合起来才封住两个方向。
    const size_t wSame = addWeight("④ cos=1（nd=0）、r=0.737 ⟹ w 逐位 = 1", 1.0f, 0.737f,
        1.0f, 1.0f, 0.0, 0.0);
    REQUIRE(cases[wSame].expected[0] == 1.0f);
    // ⑤ **阳性锚点（本刀的效果本身）**：干石邻域 nd=0.65（cos=0.35）
    //    · r=0        ⟹ w = exp(-0.4225/0.005) ≈ 2e-37 ⟹ 实际"邻居下溢成 0"（旧症状）
    //    · r=0.737    ⟹ σ_eff ≈ 0.345 ⟹ w ≈ 0.169    ⟹ 邻居成为一条真权重
    //    期望值出处 = 闭式 `exp(-nd²/(2σ²))` 的 double 计算（独立第二实现，不调被测码）。
    const double nd = 1.0 - 0.35;
    const double sigOld = kProbeSigmaNormal;
    const double sigNew = kProbeSigmaNormal + r4;
    const double wOld = std::exp(-(nd * nd) / (2.0 * sigOld * sigOld));
    const double wNew = std::exp(-(nd * nd) / (2.0 * sigNew * sigNew));
    const bool oldUnderflows = wOld < 1e-6;    // 旧式在这一档实际就是"邻居下溢成 0"
    const bool newAdmits = wNew > 0.1;          // 新式把同一格抬成一条真权重
    REQUIRE_MESSAGE(oldUnderflows,
        "⑤ 的旧式期望不再接近 0（" << wOld << "）⟹ 本条对『门没打开』不敏感，对 M1 失明");
    REQUIRE_MESSAGE(newAdmits,
        "⑤ 的新式期望过小（" << wNew << "）⟹ 同上（期望表自己失去区分力）");
    const size_t wDry = addWeight("⑤ cos=0.35（nd=0.65）：r=0 ⟹ ~0，r=0.737 ⟹ ~0.169",
        0.35f, 0.737f, static_cast<float>(wNew), static_cast<float>(wOld), 1e-4, 1e-9);
    // ⑥ **单调性**（弱化变异的判据：把 r⁴ 换成 r²/系数减半这类"本地正确的另一半"只会让 w 变小）：
    //    同一 nd 下 r 递增 ⟹ w 严格递增。逐位期望没法写（exp 的 fp32 误差），改为跑完后判形状。
    const size_t wR0 = addWeight("⑥(a) cos=0.35、r=0", 0.35f, 0.0f,
        static_cast<float>(wOld), static_cast<float>(wOld), 1e-4, 1e-9);
    const size_t wR25 = addWeight("⑥(b) cos=0.35、r=0.25", 0.35f, 0.25f,
        static_cast<float>(std::exp(-(nd * nd) / (2.0 * std::pow(kProbeSigmaNormal + std::pow(0.25, 4), 2.0)))),
        static_cast<float>(wOld), 1e-4, 1e-9);
    const size_t wR50 = addWeight("⑥(c) cos=0.35、r=0.5", 0.35f, 0.5f,
        static_cast<float>(std::exp(-(nd * nd) / (2.0 * std::pow(kProbeSigmaNormal + 0.0625, 2.0)))),
        static_cast<float>(wOld), 1e-4, 1e-9);
    // ⑦ 未知子模式：恒 0。
    {
        Case c;
        c.name = "⑦未知子模式 ⟹ 恒 0";
        c.op = kOpAtrousEdgeWeight;
        c.selectedTargetPdf = 9.0f;
        c.a.pos = {0.35f, 0.737f, 0.0f};
        std::array<float, kOutFloats> e{};
        e[15] = 1.0f;
        c.expected = e;
        c.relTol = 0.0;  c.absTol = 0.0;
        cases.push_back(c);
    }

    const auto out = runCases(cases);
    const auto at = [&](size_t i, uint32_t slot) {
        return out[static_cast<size_t>(i) * kOutFloats + slot];
    };
    // ⑧ 形状判据：σ_eff 随 r 严格增、且 r=0 那端逐位回 base；权重同理。
    CHECK(at(sZeroA, 1u) == kProbeSigmaNormal);          // 逐位（容差 0 已由期望表判过，这里再取实机值）
    CHECK(at(sZeroB, 1u) == 0.1f);
    CHECK(at(sZeroA, 2u) == 0.0f);                       // 加项在 r=0 端恰 0
    CHECK(at(sHalf, 2u) == 0.0625f);                     // 加项 = r⁴（dyadic 档逐位）
    CHECK(at(sZeroA, 0u) < at(sHalf, 0u));
    CHECK(at(sHalf, 0u) < at(sReal, 0u));
    CHECK(at(wR0, 0u) <= at(wR25, 0u));                  // 端点上 r=0 与 r=0.25 都可能贴 0，用 ≤
    CHECK(at(wR25, 0u) < at(wR50, 0u));
    CHECK(at(wR50, 0u) < at(wDry, 0u));
    // ⑨ 对照臂自证：[1]（同一格在 r=0 下的读数，同一个被测函数）与 [0] 在 ⑤ 上差出十几个量级，
    //    而在 ④ 上两者都是 1（打开 σ 不影响 nd=0）——两条同时成立才说明改的是 σ 而不是权重结构。
    CHECK(at(wDry, 1u) < 1e-6f);
    CHECK(at(wDry, 0u) > 0.1f);
    CHECK(at(wSame, 0u) == at(wSame, 1u));
}

}  // TEST_SUITE("gpu")
