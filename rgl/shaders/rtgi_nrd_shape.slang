// rtgi_nrd_shape.slang —— NRD 形状去噪尾的**语义契约层**（纯函数，零绑定）。
//
// ## 这份文件是什么 / 不是什么
//
// **是**：把 NRD 去噪器需要的几个语义量（linear viewZ / normal+roughness / motion vector /
// radiance+hit distance / confidence / demodulation）定义成唯一一份纯函数，供
// `rtgi_nrd_pack` / `rtgi_nrd_unpack` 与测试 shader 共用。它先解决“数据面长什么样”，
// 不解决“用哪个滤波器”。
//
// **不是**：不是 NRD SDK 的兼容层。NRD v4.18 的真实编码还有：
//   · `IN_NORMAL_ROUGHNESS` 的 R10G10B10A2/OCT 打包；
//   · REBLUR 的 YCoCg radiance + 归一化 hitDist；
//   · `NRD_MaterialFactors` 的 `(1−Fenv)` demodulation；
//   · 两个 descriptor space + binding offset。
// 这些是**第二阶段接真 NRD 时**的 adapter 细节；本文件先把语义/通道/公式钉住。别把这里的
// `float4` 布局当成 NRD 的 ABI。
//
// ## 为什么单独一层
//
// 后面要把 `rtgi_atrous` 从“3 轮 5×5、无历史、只有入射 L”改成 RELAX-like 的
// “temporal + spatial + history + guides”。如果 packing 公式散在 pack pass / unpack pass /
// 测试三处，任何一处通道交换都只表现为“画面有点糊”，没有可归因的判据。本文件是这三处的
// 单一来源；测试 shader 直接 import 它（真模块，不是测试副本）。
//
// ## 单位口径（与本仓现有链一致）
//
// 本仓链上的产品是**入射辐亮度 L = E/π**（`rtgi_units.slang` 是 π 的唯一出处）。NRD 最终要
// 的是**已 demodulate 的出射 radiance**；本文件的 `nrdToOutgoing` / `nrdToIncident` 是这层
// 换算的语义占位：
//
//   outgoing = incidentL · diffFactor
//   incidentL = outgoing / diffFactor
//
// `diffFactor` 由调用方给（先可用 `albedo·(1−metallic)` 假数据；接真 NRD 时换成
// `NRD_MaterialFactors` 的 `(1−Fenv)` 口径）。π 不在这里出现：`incidentL` 已经是 E/π，
// 乘 `diffFactor` 后就是本仓消费者口径下的出射量；真 NRD 需要 E 时由调用方先过
// `rtgi_units::toIrradiance`，本文件不另写一个 π。

import rtgi_signal_grid;  // kRtgiSignalDownscale / rtgiSignalGridSampleUv（信号格 ↔ 渲染格的唯一来源）

/// 法向 + 线性粗糙度（NRD `IN_NORMAL_ROUGHNESS` 的语义，不是它的 ABI）。
struct NrdNormalRoughness
{
    float3 normal;
    float  roughness;
};

/// 去噪信号 + hit distance（NRD `IN_*_RADIANCE_HITDIST` 的语义）。
struct NrdRadianceHitDist
{
    float3 radiance;
    float  hitDist;
};

float nrdClamp01(float x)
{
    return clamp(x, 0.0, 1.0);
}

/// 法向 + roughness 打包。原型 = 线性 float4；真 NRD 的 R10G10B10A2/OCT 打包在 adapter 层做。
float4 nrdPackNormalRoughness(float3 normal, float roughness)
{
    return float4(normal, nrdClamp01(roughness));
}

NrdNormalRoughness nrdUnpackNormalRoughness(float4 packed)
{
    NrdNormalRoughness r;
    r.normal = packed.xyz;
    r.roughness = nrdClamp01(packed.w);
    return r;
}

/// radiance + hit distance 打包。原型 = 线性 float4；REBLUR 的 YCoCg/归一化 hitDist 在 adapter 层做。
/// @param hitDist 必须 ≥ 0；负值在这里归 0（NRD 的 guide 不允许负 hit distance）。
float4 nrdPackRadianceHitDist(float3 radiance, float hitDist)
{
    return float4(max(radiance, float3(0.0, 0.0, 0.0)), max(hitDist, 0.0));
}

NrdRadianceHitDist nrdUnpackRadianceHitDist(float4 packed)
{
    NrdRadianceHitDist r;
    r.radiance = packed.xyz;
    r.hitDist = max(packed.w, 0.0);
    return r;
}

/// 像素位移 → NRD 期望的 UV 位移（`prevUv − curUv`）。
/// 本仓 `velocity` 已经是 prev−cur（像素单位、y 向下），所以这里只除以分辨率。
/// @param extent 去噪分辨率（宽, 高）
float2 nrdMotionVectorUV(float2 mvPixels, float2 extent)
{
    return mvPixels / max(extent, float2(1.0, 1.0));
}

/// 2.5D 运动矢量的 z 分量：`viewZprev − viewZcur`。
float nrdMotionVectorZ(float viewZPrev, float viewZCur)
{
    return viewZPrev - viewZCur;
}

/// 运动矢量打包：`.xy` = UV 位移、`.z` = viewZ 差、`.w` = 有效位（1 = 有表面）。
float4 nrdPackMotion(float2 mvUV, float mvZ, float valid)
{
    return float4(mvUV, mvZ, valid > 0.5 ? 1.0 : 0.0);
}

// ── 信号网格的**对齐口径**（2026-11-14：重投影半像素错位的单一来源；2026-11-16 倍数下沉）───────
//
// 本链的信号样本**不住在 D×D 块中心**。生产侧（`rtgi_trace` / `rtgi_skynee` / `restir_init`
// / `restir_resolve` / `rtgi_nrd_pack`）的口径是「取块左上纹素」`gpix = rtgiSignalFullPix(tid)`
// （倍数 = `rtgi_signal_grid.slang::kRtgiSignalDownscale`，出厂档 2），且 uv 取那个纹素自己的中心
// ⟹ 信号纹素 `i` 的样本点在全分辨率里是 `D·i + 0.5`，换成信号纹素单位是 `i + 0.5/D`（D=2 时
// = `i + 0.25`；D=1 时自然退化回通常的纹素中心 `i + 0.5`，不需要第二条式子）。同一条事实本仓
// 已写过两次，两处都得对得上：
//   · `rtgi_upsample` 文件头「对齐契约」写成"样本位置 = `i`，查询像素 `p` 的位置 =
//     `p / downscale`"，并明确警告**不要**再退化成 `(p + 0.5) * scale` 那类纹理中心公式；
//   · `restir_temporal::reprojectToHalf` 写成"floor 而不是 round：半像素 h 的代表纹素是全像素
//     2h，其 uv 中心 = (h + 0.25)/halfW，floor(uv·halfW) 恰好回到 h"。
//
// 🔴 为什么收在这一层、而不是让消费者自己写这两行：`rtgi_nrd_temporal` 此前写的是
//   `(px + 0.5)/halfSize`（块中心假设）⟹ 重投影的原点比**自己那份 radiance/guides/velocity
//   所在的世界点**偏 0.25 半纹素（= 0.5 个全像素）。静态下 mv = 0，两种式子的 `floor` 都回到
//   `px` ⟹ 静态 burst 与三枚逐位锚一条都不会动；只有动起来才表现为"历史沿 +uv 方向系统性偏
//   一格"。数值判据 = `tests/shaders/restir_gi_algebra.comp.slang` 的 **op23**（import 的就是
//   这里）；接线判据（消费者真吃这两个函数、生产侧不许跟着挪）= `tests/test_restir_gi.cppm` 的
//   「nrd 自研尾半像素对齐源树契约」。两半缺一都有洞：只有探针 ⟹ 产品把式子抄回 pass 里照样绿；
//   只有源树 ⟹ 函数体本身写错没人知道。
//
// 🔴 **倍数不在这一层**（2026-11-16）：这一层留的是"口径"（样本点在块里的哪一角、取整用 floor
//   还是 round），而"倍数是几"只有一个来源 = `rtgi_signal_grid.slang`。所以
//   `nrdHalfSampleUv` 现在是一条**转发**而不是自带一份 `0.5/D` 的式子：自带 = 链上第二条真相源，
//   CPU 换档时它一个字都不会跟着改，症状与 2026-11-14 那处同族而量级从 0.5 全像素变成整格。
//   名字里的 "Half" 与保留这两个函数名的理由是**它们是接线判据的锚点**（`rtgi_nrd_temporal`
//   那两行、op23 探针、源树契约都点这个名），不是"这一档一定是半分辨率"。

/// 信号纹素 `px` 的**样本点** UV。🔴 不是这一格的中心（见上面那段口径）。
/// 转发 `rtgi_signal_grid.slang::rtgiSignalGridSampleUv`（与生产侧同一个倍数来源）。
float2 nrdHalfSampleUv(int2 px, float2 halfSize)
{
    return rtgiSignalGridSampleUv(px, halfSize);
}

/// 连续 UV → 信号纹素下标：上面那条口径的**反函数**。
/// 🔴 是 `floor` 而不是 `round`：信号纹素 `h` 覆盖渲染像素 `[D·h, D·h + D)`，`floor(uv·halfSize)`
///   恰好回到含住查询点的那一格，`round` 会在 `h` 与 `h+1` 的边界上偏一格（理由逐字同
///   `restir_temporal::reprojectToHalf`）。也不许写成裸 `int2(uv·halfSize)`：那是**向零截断**，
///   画外那一格（负 UV）会被截成 0 = 当成屏幕内的历史，消费者的 `prevPx >= 0` 守卫随之失效。
/// ⚠ 这条换算**与倍数无关**（UV 是无量纲的，除以信号网格尺寸就落到信号纹素下标），所以它不在
///   `rtgi_signal_grid.slang` 里——那里只收"需要知道 D"的换算（判据 = 那个文件的头注释）。
int2 nrdHalfTexelAt(float2 uv, float2 halfSize)
{
    return int2(floor(uv * halfSize));
}

// ── 2026-11-19 噪点批：历史取格从「floor 单格」换成 **2×2 双线性** + **支撑折减** ────────────
//
// ## 为什么这是一条缝（判据 = 设备探针要 import 同一份，而不是"又一份工具函数"）
//
// 取格的坐标/权重数学与"折减 α"这条信任规则都是**交付臂 temporal** 的机制本体。留在入口单元
// （`rtgi_nrd_temporal.comp.slang`）里 ⟹ 探针 import 不到它（Slang 没有"只编 import 的那一份再
// 链接"，入口单元不可被 import），那条数值判据就**结构性消失**（同 `nrdChanStats*` 与
// `nrdHalfSampleUv` 搬进本层的理由，见上面那两节）。收在本层之后：产品调用点只剩"喂坐标 +
// 收四格"，算式与探针跑的是**同一份**。
//
// ## 对齐契约（这套数学唯一容易写错的一格）
//
// 历史 texel `i` 的**样本点**在信号格单位下住在 `i + 0.5/D`（口径唯一来源 =
// `rtgi_signal_grid.slang`；出厂档 D=2 ⟹ `+0.25`）。因此给定连续坐标 `s = prevUv · halfSize`
// （它已经按那条口径算好），要按**样本点**插值必须先挪回"样本点落在整数"的坐标系：
//
//   `t = s − 0.5/D`，`i0 = floor(t)`，`f = t − i0`，四 tap = `i0 + {0,1}²`，
//   权重 = 双线性乘积 `(1−fx)(1−fy)` / `fx(1−fy)` / `(1−fx)fy` / `fx·fy`。
//
// 🔴 **不许**省掉那次 `− 0.5/D`（= 把样本点当格角）：静止档（mv=0 ⟹ `s = px + 0.25`）会变成
//   `w = (0.5625, 0.1875, 0.1875, 0.0625)` 而不是 `(1,0,0,0)` ⟹ **每帧**都把历史与右/下邻格混
//   起来，而相邻格法线点积中位只有 0.35/0.55（鹅卵石/灌木）⟹ 那正是本批要治的糊，只是换了个
//   方向再犯一遍。判点 = 探针 **op28 ①**（`s = i + 0.25` ⟹ 中心格权恰 1）+ 变异 M7。
// 🔴 **不许**在这里夹边界坐标（钳边 / 取模）：调用点按 `Σw` 判"支撑够不够"，把画外那格钳成边缘格
//   = 凭空给一次满权重，屏幕上会出现一条"历史比中间厚"的边。越界只准表现为**该格无效**。
// ⚠ 四格的权重和恒 = 1（这是纯几何事实，与有效性无关）；`Σw ≤ 1` 是**折减之后**的量，见
//   `nrdSupportFoldedAlpha`。

/// 连续坐标 `s`（= 样本点口径下的信号格坐标）→ 2×2 双线性四格下标与权重（**显式倍数档**，
/// 只有测试探针该用它；产品侧走下面不带 `At` 的包装，那样调用点没有"传错倍数"的能力）。
/// @param i0 左下角 tap 的下标（其余三格 = `i0 + (1,0)` / `i0 + (0,1)` / `i0 + (1,1)`）
/// @param w  四个权重，分量 `k` 对应偏移 `(k & 1, k >> 1)` ⟹ `w[0]`=`(0,0)`、`w[1]`=`(1,0)`、
///           `w[2]`=`(0,1)`、`w[3]`=`(1,1)`（调用点的两层循环按 `ox + 2·oy` 取，唯一约定）
void nrdBilinearTapsAt(float2 s, float downscale, out int2 i0, out float4 w)
{
    const float2 t = s - (0.5 / downscale);
    const float2 g0 = float2(floor(t));
    i0 = int2(g0);
    const float2 f = t - g0;
    w = float4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y),
               (1.0 - f.x) * f.y, f.x * f.y);
}

/// 产品侧入口：倍数取 `rtgi_signal_grid.slang` 的常量（与生产/消费两侧的格↔渲染格换算同一个来源）。
void nrdBilinearTaps(float2 s, out int2 i0, out float4 w)
{
    nrdBilinearTapsAt(s, float(kRtgiSignalDownscale), i0, w);
}

/// 按**支撑**折减混合权重：`alphaEff = alpha · Σw`（2026-11-19 噪点批）。
///
/// 🔴 处方出处 = `docs/denoiser_mechanism_spec.md` §4.6：M4（一致性加权 2×2）判死的根因是主档
///   把幸存的邻格用 `1/Σw` **放大成满权重** ⟹ "支撑不足"被归一化读成"这就是我的历史" ⟹ 跨面
///   尾巴变长（lag 湿面 +14.4% / 门洞 +15.9%）。§4.6 给的合法处置只有两种：本函数这种
///   「**按 Σw 折减 α、不折减 α 的那一侧不归一化**」，或中心格被拒时整格按去遮挡处理。
///   ⚠ 别把这句话读成"值也不许归一化"：历史值仍然取幸存格的加权平均 `Σ w·h_tap / Σw`（无偏估计），
///   折减的只是**信多少**。两件事分开是本函数存在的全部意义，把它们并成一个除法 = M4 复活。
/// ⚠ **方向必须按实际式子读**（复核 → `docs/nrd_shape_math_review.md` F2）：`α_eff=α·Σw` 变小 ⟹
///   历史权重 `1−α_eff` **变大** ⟹ 部分支撑的像素**更新更慢、更信历史**（不是"少信历史"）；而
///   `Σw→0` 与调用点默认支（`historyLen=1`、纯本帧）之间因此有一条不连续缝。这是本式的固有语义，
///   不是笔误；若将来要"支撑不足就少信历史"，得换方向（方面见同一节），别在注释上改口。
/// @param alpha 该条递推原本的权重（`1/historyLen`，本批**一字未改**）
/// @param sumW  四格里"有效"那部分的权重和 ∈ [0,1]（屏外 / 深度判不过 / 法向判不过的格子记 0）
/// ⚠ `sumW == 0` 时本函数给 `0`，而调用点**不许**靠"alpha = 0 的 lerp"表达"不用历史"：那条默认支
///   的形状是 `historyLen = 1` ⟹ `alpha = 1` ⟹ 逐位等于纯本帧（与判死支同形，见 temporal 文件头
///   那两条"同生同死"红线）。走 `alphaEff = 0` 会把二阶矩与两条帧数计数留在默认支之外。
float nrdSupportFoldedAlpha(float alpha, float sumW)
{
    return alpha * sumW;
}

/// 历史置信度钳到 [0,1]（NRD 的 `IN_*_CONFIDENCE` 语义）。
float nrdPackConfidence(float confidence)
{
    return nrdClamp01(confidence);
}

// ── P3（2026-11-18）：disocclusion 判据的阈值 + 历史置信度（**唯一来源**，pack 与 temporal 都吃它）──
//
// 🔴 **为什么这四枚数搬到这一层**（而不是留在 `rtgi_nrd_temporal` 里、pack 再抄一份）：
//   分通道档下"这一格的历史能不能信"这件事由**两处**各问一遍——`rtgi_nrd_pack` 要它算 confidence
//   （帽子的加成），`rtgi_nrd_temporal` 要它算 `depthOk`（混不混）。同一个问题两个阈值 = 两条
//   判据可以在中间带上分叉（conf 说"信"而 depthOk 说"拒"，或反之），而那种分叉在画面上只表现为
//   "历史响应得有点怪"，没有读数能归因。搬到本层之后它们用的是**同一个符号**，换档只需改一处。
//   搬走之后 temporal 里**不许**再留同名或同值的副本（源树锚点 = `tests/test_restir_gi.cppm` 的
//   「P3 真 mvZ 与历史置信度源树契约」②）。
//
// ⚠ 数值与原 `rtgi_nrd_temporal` 的 `kDepthRelTol = 0.1` / `kDepthEps = 1e-3` /
//   `kNormalThreshold = 0.9` **逐字相同**（P3 只搬不改），因为门关档那条深度判据要**逐字**保留，
//   三枚门关逐位锚（`93be0118` 一族）的前提就是"这一档一个数都没动"。
//   深度相对容差：`|prevZ − prevViewZExpected| ≤ 0.1 · max(prevViewZExpected, kNrdDepthEps)`。
//   用相对量纲（不是绝对米数）是因为 viewZ 的工作区间跨三个数量级（0.1m 桌面到 100m 远景），
//   绝对阈值只能在其中一档成立。
static const float kNrdDepthRelTol = 0.1;
static const float kNrdDepthEps = 1e-3;  // 防视深 → 0 时把判据退化成"prevZ 必须为 0"
// 法向夹角阈值 0.9（≈ 25.8°）。⚠ ReSTIR 两段已对齐规格默认 0.6（`restir_temporal` / `restir_spatial`），
// 本尾仍取 0.9，理由不是"更保守更好"，而是 `nPrev` 取的是**当前帧**法向（缺历史法向图）——
// 判据本身是近似的，近似判据配松阈值 = 两个方向的误差叠加到同一个读数上。
static const float kNrdNormalThreshold = 0.9;
/// 置信度的**硬度**（P3 新档，本仓第一档，不是任何标准默认）。`conf = (depthConf · normalConf)^本值`：
/// 幂 4 的效果是把"擦边通过"压到接近 0（半阈值 → 1/16），只有**几何上真对得上**的格子才拿到接近 1
/// 的加成。取 1 = 线性（那会奖励一切"没被拒"的格子，而"没被拒"与"完全对齐"差着一个数量级）。
static const float kNrdConfidencePower = 4.0;

/// 历史置信度（**几何量**，逐像素；P3）。语义 = 「上一帧那一格的历史，有多像同一个表面」。
///
/// 🔴 **它一个辐射量都不读**（这是这条链上被读数否决过两次的分界线，全文 →
///   `docs/nrd_shape_plan.md` §0.5「2026-11-14 自研补齐 A」与 §6.1.0.5）：
///   · 2026-11-12 那版吃**空间**辐射梯度 ⟹ 把"噪"读成"历史不可信"；
///   · 2026-11-14 A2 那版吃 `|hClamped − cur|`（时域梯度）⟹ 分子尺度天然 ≈ 1 个本帧 σ，与"历史对不对"
///     基本无关，静态下大部分格子 conf 恒 0。
///   本函数只吃三个几何量：两个线性视深 + 一个法向点积。静态且相机静止时它**恒 1**（这正是
///   `extra=0` 静态逐位锚能过的原因），动起来才掉下去。
/// @param prevZ            上一帧那一格的**线性视深**（分通道档历史 `.a` 的载荷）
/// @param prevViewZExpected 上一帧相机看**本帧这个世界点**的线性视深（`prevViewProj` 给的预测量）
/// @param normalDot        本帧法向与「本帧 gbuffer 在上一帧落点上的法向」的点积（不是历史法向，
///                         缺的那张图与 temporal 的已知边界同一条，别假装是上一帧法向）
/// 越界 / 非有限 / `prevZ ≤ 0` / `prevViewZExpected ≤ 0` 一律 **0**：这些形态都由
/// 「与 0 的大小比较」表达，而 NaN 参与比较恒 false ⟹ 走拒支，**不需要** `isfinite`，
/// 也不会出现 `saturate(NaN) = NaN` 一路污染到帽子（`slowCap = slow + extra·conf`，NaN 的 conf
/// 会让 `min(len+1, NaN)` 变成实现定义的值，进而把整个 accum 变成 NaN）。
float nrdHistoryConfidence(float prevZ, float prevViewZExpected, float normalDot)
{
    if (!(prevZ > 0.0) || !(prevViewZExpected > 0.0))
        return 0.0;
    if (!(normalDot >= kNrdNormalThreshold))
        return 0.0;  // NaN 在这里也一起拒掉（比较恒 false）
    const float depthDenom = kNrdDepthRelTol * max(abs(prevViewZExpected), kNrdDepthEps);
    const float depthConf = nrdClamp01(1.0 - abs(prevZ - prevViewZExpected) / max(depthDenom, kNrdDepthEps));
    const float normalConf = nrdClamp01(
        (normalDot - kNrdNormalThreshold) / (1.0 - kNrdNormalThreshold));
    return pow(nrdClamp01(depthConf * normalConf), kNrdConfidencePower);
}

/// 把读回来的置信度钳进 `[0,1]`，**NaN 一律降 0**（消费点 = temporal 的慢历史帽加成）。
/// 为什么不直接用 `nrdPackConfidence`（那是 `clamp(x,0,1)`）：`clamp` 对 NaN 的结果是实现定义的，
/// 而这里传进来的那一格来自**纹理**（分通道档 `guides0.z`），未初始化 / 越界读 / 上游任何一处
/// 出 NaN 都会顺着 `slowCap` 把整条累积变成 NaN。`!(conf > 0.0)` 这一条把 NaN 与负数一起拒掉，
/// 剩下的 `min(conf, 1.0)` 只夹上界，两条合起来 = "NaN→0 的 saturate"。
float nrdConfidenceOrZero(float conf)
{
    if (!(conf > 0.0))
        return 0.0;
    return min(conf, 1.0);
}

/// 入射 L → 去噪器要的出射量（语义占位，见文件头）。
float3 nrdToOutgoing(float3 incidentL, float3 diffFactor)
{
    return incidentL * max(diffFactor, float3(1e-4, 1e-4, 1e-4));
}

/// 去噪器回来的出射量 → 本链的入射 L（`nrdToOutgoing` 的逆）。
float3 nrdToIncident(float3 outgoing, float3 diffFactor)
{
    return outgoing / max(diffFactor, float3(1e-4, 1e-4, 1e-4));
}


// ── 真 NRD ABI 的编码层（2026-11-11，descriptor-set 后端接线用）──────────────────────────
// 下面四个函数把 NRD v4.18 的 front-end/back-end 公式搬进本仓的单一来源。它们**不是**
// `rtgi_nrd_shape` 之前那套「语义原型」的替代：语义原型仍服务自研尾；这四个只服务
// `rtgi_nrd_adapter` / `rtgi_nrd_external_unpack` 与 NRD 后端。
// 🔴 编码档必须与 NRD 的 CMake 档一致：`NRD_NORMAL_ENCODING=R10_G10_B10_A2_UNORM`、
//    `NRD_ROUGHNESS_ENCODING=LINEAR`。C++ 侧 `NrdBackend` 构造时会复核 `LibraryDesc`，
//    不一致直接拒启动（别把这里当成可以单独改的常量）。

/// 线性 RGB → YCoCg（REBLUR 的 `IN_DIFF_RADIANCE_HITDIST` 色空间）。
float3 nrdLinearToYCoCg(float3 color)
{
    float Y = dot(color, float3(0.25, 0.5, 0.25));
    float Co = dot(color, float3(0.5, 0.0, -0.5));
    float Cg = dot(color, float3(-0.25, 0.5, -0.25));
    return float3(Y, Co, Cg);
}

/// YCoCg → 线性 RGB（`OUT_DIFF_RADIANCE_HITDIST` 的 back-end 解码）。
float3 nrdYCoCgToLinear(float3 color)
{
    float t = color.x - color.z;
    float3 r;
    r.y = color.x + color.z;
    r.x = t + color.y;
    r.z = t - color.y;
    return max(r, float3(0.0, 0.0, 0.0));
}

/// NRD 的 R10G10B10A2/OCT normal+roughness 编码（0..1 三通道，未量化）。
/// 逐字照 `NRD.hlsli::_NRD_EncodeNormalRoughness101010`；roughness 下限 = 1.5/512。
float3 nrdEncodeNormalRoughness101010(float3 n, float roughness)
{
    float s = abs(n.x) + abs(n.y) + abs(n.z);
    n /= max(s, 1e-6);
    float3 r;
    r.y = n.y * 0.5 + 0.5;
    r.x = n.x * 0.5 + r.y;
    r.y -= n.x * 0.5;
    roughness = max(roughness, 1.5 / 512.0);
    r.z = (n.z < 0.0 ? -roughness : roughness) * 0.5 + 0.5;
    return r;
}

/// 写进 `R10G10B10A2_UNORM` 存储图的**归一化 float4**（typed UAV 的正确类型）。
/// 🔴 不要用 `uint` 打包后写：UNORM 存储图的 typed UAV 是 float，写 uint 会让驱动按
/// integer 图像解释，NRD 采到的 r/g/b 全错（画面表现 = 法向/粗糙度判据把所有历史都拒掉）。
float4 nrdNormalRoughness101010(float3 n, float roughness, uint materialId)
{
    const float3 r = saturate(nrdEncodeNormalRoughness101010(n, roughness));
    return float4(r, saturate(float(min(materialId, 3u)) / 3.0));
}

/// 把 normal+roughness 量化进一个 `R10G10B10A2_UNORM` 纹素的位型（CPU/测试对账用）。
/// @param materialId 0..3（NRD 的 2-bit material ID；0 = 不区分材质）
uint nrdPackNormalRoughness101010(float3 n, float roughness, uint materialId)
{
    const float3 r = saturate(nrdEncodeNormalRoughness101010(n, roughness));
    const uint r10 = uint(round(r.x * 1023.0));
    const uint g10 = uint(round(r.y * 1023.0));
    const uint b10 = uint(round(r.z * 1023.0));
    const uint a2 = min(materialId, 3u);
    return r10 | (g10 << 10) | (b10 << 20) | (a2 << 30);
}

/// NRD REBLUR 的命中距离归一化（`NRD.hlsli::_REBLUR_GetHitDistanceNormalization` +
/// `REBLUR_FrontEnd_GetNormHitDist`，默认 `ReblurHitDistanceParameters {A=3, B=0.1, C=20}`）。
/// `IN_DIFF/SPEC_RADIANCE_HITDIST.w` 必须是这个归一化值，不是原始世界距离。
///
/// ## 🔴 那三枚常数假设「1 单位 = 1 米、场景几十米深」，所以本函数多收一枚米刻度 s
///
/// 标准档是在**米**上写的：`h = t_m / ((A + B·z_m) · L(smc))`，`L = lerp(C, 1, smc)`。
/// 本链交给它的 `hitDist` 与 `viewZ` 都是**引擎单位**（= `length(...)` / `dot(...)` 的直接结果），
/// 两者之间只差一个常数 `s = 引擎单位 / 真实米`：`t_m = t_e / s`、`z_m = z_e / s`，代入并把分母的
/// `1/s` 吸进分子：
///
///     f_e = s · f_m = (A·s + B·z_e) · L(smc)          // A=3 被 s 缩放；B=0.1 **无量纲**，不乘 s
///     h   = saturate(t_e / max(f_e, 1e-6))            // C=20 在 L 里，同样不乘 s
///
/// `s = 1` 逐字回到旧式（`3·1 + 0.1·|z|`），而且 `3.0 * 1.0` 在 IEEE 下**逐位**是 3.0
/// ⟹ 「s=1 档与加这枚参数之前的构建逐位相同」是构造性的，不是又一次"应该差不多"。
/// 判点 = `tests/test_restir_gi_algebra.cppm` 的 op26：s=1 那批期望值**一条没改**、原样保留。
///
/// 出厂默认 `s = 1.0`（键 `rtgi.denoise.hitdist_meter_scale`）= **恒等**，因为**世界单位已经
/// 归一到米**（2026-11-17 落地，`docs/world_units_plan.md` §2/§6）：1 引擎单位 = 1 真实米
/// ⟹ s 的定义「引擎单位 / 真实米」自己就是 1 ⟹ `f` 逐字就是 NRD 标准档那把米尺，上面那条
/// "s=1 与加这枚参数之前的构建逐位相同"从此**就是出厂态**，不再是实验档。
/// 历史（**已作废的旧标定**，保留是为了防止有人把 1.0 当"没标定"改回 0.01）：世界还是 1:100
/// 微缩时（`asset.unitScale = 0.01` ⟹ glb 的 174×184 m 被缩成 1.74×1.84 个单位 ⟹ 1 单位 ≈
/// 100 真实米），默认取 **0.01** 去抵消那把被压扁的尺。当时 s=1 的实测后果：`h` 的 p50 只有
/// 1.6e-4 ~ 2.3e-3、W 机位 11.85% 落进 fp16 次正规区、f ≈ 60 引擎单位 = 整景（半径 1.16 单位）
/// 的 ~50 倍（三机位读数 → `docs/nrd_shape_plan.md` §6.1.0.21/22）。**那是世界被压扁的产物，
/// 不是 s=1 的毛病** ⟹ 压扁一撤，抵消项也必须撤：留着 0.01 = 同一件事抵消**两次**，分母反而
/// 小 100 倍、`h` 大面积顶到 1（饱和在旧档下已是 16~24%，再叠一次只会更糟）。
/// ⚠ 本文件对 `s` 语义的读法历史上写反过一次（初稿："0.01 不是从 unitScale 推来的、1 单位 ≈
///   1 米" —— 把 unitScale 读成 cm→m 修正，跟着 sidecar 那行旧注释走；数值对、推导反）。
///   如今两处的旧注释都已按实测改写，`unitScale` 的语义 = **每模型的逃生口**，不是全局比例。
/// 🔴 **耦合义务（当前状态 = 已履行）**：本键与 sidecar `asset.unitScale` 是**同一个事实的两次
///   声明**，不是两个独立旋钮。出厂 bistro 两者同为一（`unitScale = 1.0` ↔ `s = 1.0`）。
///   换**厘米资产**（`unitScale = 0.01`）时本键必须跟着 0.01，否则 `h` 又错 100 倍。
///   这条**没有机器判据**（一侧是资产元数据、一侧是运行配置，跨文件跨代次，债-118 同族）
///   ⟹ 已开债登记，见 `docs/world_units_plan.md` §6「未闭环」条。
/// 合法域 `> 0`，在解析期点名拒绝
/// （`runtime_config:failfast::readRtgiDenoiseBlock`；0 = 每格都判成"命中无穷远"）。
///
/// @param hitDist 引擎单位命中距离（天空候选 / 空 reservoir 的哨兵 = tMax）
/// @param viewZ 接收面**线性视深**（不是欧氏距离；与 adapter 的 IN_VIEWZ 同口径）
/// @param roughness 接收面线性粗糙度
/// @param meterScale 米刻度 s（引擎单位 / 真实米），见上面那段推导
float nrdNormHitDist(float hitDist, float viewZ, float roughness, float meterScale)
{
    // _NRD_GetSpecMagicCurve(roughness, 0.5)
    float smc = 1.0 - exp2(-200.0 * roughness * roughness);
    smc *= pow(saturate(roughness), 0.5);
    // (A·s + |viewZ|·B) · lerp(C, 1, smc)，A/B/C = NRD ReblurHitDistanceParameters 默认值，
    // s = meterScale（A 是唯一带长度量纲的那一项，所以只有它乘 s）。
    const float f = (3.0 * meterScale + abs(viewZ) * 0.1) * lerp(20.0, 1.0, smc);
    return saturate(hitDist / max(f, 1e-6));
}

// ── 邻域一阶/二阶矩 + μ±γσ 裁剪（2026-11-15 全机制批次 M2：慢历史向**快历史**裁剪）──────
//
// ## 这一节替换掉的是什么（写清楚免得第三个人再改回去）
//
// 2026-11-14 的 B 刀在这里放的是「本帧 5×5 邻域的 YCoCg 逐通道包围盒」，产品侧用它当历史的
// 否决票。**`docs/denoiser_mechanism_spec.md` §1.3 判它是设计性错的**：界取自**当前帧**的邻域
// ⟹ 每帧把历史钳进"邻居现在长什么样"的盒 ⟹ 邻居的色度互相耦合 ⟹ 成片低频色块（= 本链的主指标）。
// 所以盒被整条删掉，替换成**同一件事的另一种界**：慢历史向**快历史**（一条短帽的时域累积，
// 见 `rtgi_nrd_temporal` 文件头「M2」那节）的均值 ± γ×标准差 裁剪。界的来源从"本帧空间邻域"
// 换成"上一帧的时域估计"，邻居耦合这一条从结构上消失。
//
// ## 为什么算式住这一层、而「采哪 9 格」不住（与盒那一刀同一条分界）
//
//   · **算式**（逐通道累加 sum/sumSq/count、按 valid 排除、把值钳进 μ±γσ）= 零绑定的纯代数，
//     产品侧与设备探针（op22，被测就是这里）**必须吃同一份**，否则探针测的是测试自己抄的副本。
//   · **采样形状**（3×3、越界折回 `[0, half-1]`、中心落在重投影点上、哪一格算"没有快历史"）
//     = 只有那条 pass 知道（它吃 `g_historyFast` 与 `push.halfW`）⟹ 留在 temporal。
// 🔴 所以半径（`kFastClipRadius`）**不在**这里；γ 也**不在**这里（2026-11-17 改口径）：它由
//   **调用点**给 —— 产品侧传 push 的 `clipGamma`（配置 `rtgi.denoise.clip_gamma`，唯一声明处 =
//   `rgl/base/runtime_config.cppm` 的 `RtgiDenoiseTuning::clipGamma`），探针侧传它自己那份档
//   （`tests/shaders/restir_gi_algebra.comp.slang::kProbeClipGamma`）。两侧**各有一份具名档**、
//   不许并成一份（并 = 探针失去被测物，或产品的档变成 GPU 里的第二份真相），而把它们对在一起
//   （"出厂档 = 2"）的判据在 CPU 侧。半径是采样面的事，钉它的判据只能读源文件文本（源树锚点）。
//
// ## 为什么仍然在 YCoCg 里钳（色空间的选择跟着"逐通道区间"走，不是沿用旧代码的习惯）
//
// μ±γσ 是**逐通道**的区间，而区间只有在它想约束的那个量所在的色空间里才有意义：本尾要约束的是
// "历史的亮度/色度偏离局部估计多少"，Y 与 Co/Cg 近似正交 ⟹ 在 YCoCg 里钳 Co 不动 Y。
// 换成线性 RGB 逐通道钳会把亮度与色度搅在一起（一个亮邻居会同时把三个通道的区间一起撑开），
// 那与 §1.3 判掉的"邻居色度互相耦合"是同一族病。转回来才交给 lerp ⟹ 混合仍发生在线性域。

/// 邻域逐通道一阶/二阶矩 + 计数（clamp-to-fast 的界原料；YCoCg 里累加）。
struct NrdChanStats
{
    float3 sum;
    float3 sumSq;
    float  count;
};

/// 空统计（累加的起点）。count = 0 ⟹ `nrdChanStatsClip` **不钳**（见那枚函数的 🔴）。
NrdChanStats nrdChanStatsNew()
{
    NrdChanStats stats;
    stats.sum = float3(0.0, 0.0, 0.0);
    stats.sumSq = float3(0.0, 0.0, 0.0);
    stats.count = 0.0;
    return stats;
}

/// 并入一格邻域（YCoCg 值）。
/// 🔴 调用点传进来的 `valid` 在**这里**判，测试侧与采样侧都不许先 `continue`：闸门一旦没有执行者，
///    删掉它探针不会红（A′ 那轮"σ=0 时干脆不钳"的结构性失明是同一课）。
/// 🔴 产品侧的 valid = 快历史那一格**自己**的帧数 `A_f`（天空/无效格写 0 ⟹ 被排除）。**不**读
///    当前帧的 `guides0.w`：邻域取的是**上一帧屏幕系**里的格子，拿本帧的可见性去判上一帧的格子
///    = 又开一条"用本帧给历史划界"的路，而那正是 §1.3 判死旧盒的地方。
NrdChanStats nrdChanStatsAdd(NrdChanStats stats, float3 valueYCoCg, float valid)
{
    if (valid <= 0.5)
        return stats;
    stats.sum += valueYCoCg;
    stats.sumSq += valueYCoCg * valueYCoCg;
    stats.count += 1.0;
    return stats;
}

/// 把**线性 RGB** 值钳进「邻域均值 ± gamma×邻域标准差」（在 YCoCg 里逐通道钳，返回线性 RGB）。
/// @param stats  已按 valid 累加好的邻域矩（YCoCg）
/// @param valueLinear  要被钳的值（产品侧 = 重投影回来的**慢历史**；线性 RGB）
/// @param gamma  宽窄档；**由调用点给**（本函数不留档）：产品侧传 push 的 `clipGamma`
///    （配置 `rtgi.denoise.clip_gamma`，出厂 2.0），探针侧传它自己那份 `kProbeClipGamma`，
///    另有一档显式传 0 来钉「塌到 μ」。2026-11-17 之前产品侧传的是本文件里的
///    `kFastClipGamma`，那份常量**已删**（配置在 push、这里还留一份同值的数 = 同一物理量
///    两个数，而且"探针钉住了产品取的档"那句话会变成假话——探针钉的是自己那份）。
/// 🔴 **空统计（count = 0）原样返回，不钳**。空集的 μ/σ 只能是 0（或 ±inf），那会把历史钳成
///    纯黑 = 一种"看着像钳位的钳位"。产品侧 count 恒 ≥ 1（能走到这里说明上一帧那格有表面），
///    所以这条不是防御性写法而是**语义**：没有界可说的时候，宁可不钳。
/// 🔴 **总体标准差（÷count），不是 Bessel 修正（÷(count−1)）**：这里要的是「这 9 格彼此差多少」
///    的经验散布，不是"从样本反推总体"。count = 1 时 σ = 0 ⟹ 慢历史被钉到那一格的快历史值 ——
///    这是**要的行为**（没有局部散布可判时，信唯一那格短窗估计），探针有独立一档钉它。
float3 nrdChanStatsClip(NrdChanStats stats, float3 valueLinear, float gamma)
{
    if (stats.count <= 0.0)
        return valueLinear;
    const float3 mean = stats.sum / stats.count;
    // var = E[x²] − (E[x])²，钳到 0：两条累加各自舍入，常数区能让它差出 ~1e-7 的负值，
    // 负数开方 = NaN = 一路污染到交付图（与 `rtgi_atrous` 里 `m2 − m1²` 同一条 clamp 到 0 的理由）。
    const float3 var = max(float3(0.0, 0.0, 0.0), stats.sumSq / stats.count - mean * mean);
    const float3 sd = sqrt(var);
    // 🔴 与旧盒同一个"转 YCoCg → 逐通道 clamp → 转回线性"的一条式子（色空间选择的理由见上面
    //    那节）。拆成两条语句 = 探针失去唯一落点。
    return nrdYCoCgToLinear(clamp(nrdLinearToYCoCg(valueLinear), mean - gamma * sd,
        mean + gamma * sd));
}

// ── P4a（2026-11-19，能力组 `rtgi.denoise.wet_spec_filter`）：湿面权重 ──────────────────────
//
/// 🔴 **这是 Bistro 资产的标定，不是物理常数**（预飞行读数 → `docs/denoiser_replay_plan.md` §8.8）：
/// 那一步量到「湿面与非湿面在 roughness 上分开」的原因是**作者给的材质常数**——非湿面
/// （dry / foliage / wood / wall / other / metal）的 roughness 恒等字节 188（= 0.737），
/// 而湿面在字节 13…89（0.051…0.349，p50 = 0.322）。两个阈值就是照这条分布取的一条带：
///   · 0.20 = 湿面分布里"明显是湿地表"的那一段上沿（p05 = 0.051）；
///   · 0.45 = 湿面 p95（0.349）之上、非湿面最小值之下的留白。
/// ⚠ **换资产必须重测**：阈值一旦落在两种材质共用的 roughness 区间里，这一族格子的权重就与
///   "湿不湿"无关了。预飞行里已经有一例：`glass` 的 roughness 与湿面同格（字节 89 → 权重 ~0.2），
///   它会被这条判式当湿面处理 —— 本轮的评测口径是把 glass 单列成 imgqa 的一条 mask 报出来，
///   不是把权重公式改成"看起来更物理"的样子。
/// ⚠ 本文件**不留配置旋钮**（用户明确要求不要再加参数）：两个阈值是 shader 侧的标定常数，
///   配置里只有"这条能力组开不开"与"后置滤波的步长"两枚。
static const float kWetRoughnessLo = 0.20;   // smoothstep 下沿（≤ 此值 → 权重 1）
static const float kWetRoughnessHi = 0.45;   // smoothstep 上沿（≥ 此值 → 权重 0）
// P4a 第 2 档（2026-11-19）：**距离门控**。第 1 档（step 8、无距离门）量到 mid/far 的
// `dcr_rms` 掉 43–48%：步长 8 在远处覆盖的世界尺度太大，湿面被抹平。用户主视线是 W 的
// wet/near 带（相机欧氏距离 < 8.33 m，p33 切点），所以把权重按 `viewZ` 收到近处：
//   · ≤ 5 m → 1（近景全量）
//   · 8.3 m（near 带上沿）→ ~0.55
//   · ≥ 12 m（mid 带中部）→ 0（mid/far 不再被这条能力组碰）
// 两个端点是 Bistro W 机位的带切点标定，不是物理常数；换机位/资产要重看这两枚。
//   ⚠ 为什么用 `viewZ` 而不是 hitDist：本能力组要问的是"这块湿面在屏幕上的投影尺度"，
//     自变量的正确来源是**相机到表面的距离**；hitDist 量的是反射打到多远，它是"湿面反射源"
//     的距离，不是"这一格在屏幕上有多大"。P1.5 那条"radius-by-viewZ 换成真 hitDist"针对的是
//     **镜面反射核**（源的距离决定核半径），与这里的屏幕尺度不是同一件事，别混。
static const float kWetDistanceNear = 5.0;
static const float kWetDistanceFar = 12.0;
// 🔴 P4d（2026-11-19）**far 段的衰减终点从本文件收掉了**：它原先是 `kWetDistanceFarEdge = 30.0`，
// 现在是**配置键** `rtgi.denoise.wet_far_end`（热载），经 `rtgi_nrd_pack` 的 push 走形参进来。
// 为什么收：30 m 是按 W/SP 机位湿面 6–20 m 的范围标的，而用户机位（`poses/U`，路面铺到 ~30 m）
// 证明它对更远的取景**太短**（20 m 处 farFloor 只剩 0.09、25 m 剩 0.03）⟹ 它是"覆盖距离"，
// 不是画质常数，也不是强度（强度 = `wet_far_weight`，两枚正交）。默认值现在只有两处，且由
// `tests/test_scene_config.cppm` 的「出厂 lua == 成员默认」钉成一处语义：
// `RtgiDenoiseTuning::wetFarEnd = 30.0f` + `configs/runtime.lua` 的 `wet_far_end = 30.0`。
// ⚠ 本文件**不留**任何 30 的副本（留了就有两处可漂），下面的式子一律吃形参 `farEnd`。

/// 粗糙度因子 ∈ [0,1]：低 roughness（湿滑表面）拿 1，高 roughness 拿 0。
///
/// 🔴 `roughness` 必须是**线性 roughness**（`gbuffer_metalrough.g`，字节/255，不做 gamma），
/// 即 `rtgi_nrd_pack` 已经抄进 `guides0.y` 的同一枚数（同源，不另取一份材质）。
/// P4b 起它**单独**被消费一次（火点抑制，落 `rtgi_wet_weight.y`）：那颗亮点是不是火点与它在
/// 多远无关，所以这一路不许乘距离门。
float nrdWetRoughnessWeight(float roughness)
{
    return 1.0 - smoothstep(kWetRoughnessLo, kWetRoughnessHi, roughness);
}

/// 距离因子 ∈ [0,1] = `max(nearWeight, farFloor)`：近/中那条仍走 P4a 的 `1 − smoothstep(5,12,·)`，
/// `farFloor` 是一条**带衰减终点的地板**（高 `farWeight`，从 `kWetDistanceFar`(12 m) 向 `farEnd`
/// 平滑降到 0，`farEnd` 之外恒 0）。
///
/// 🔴 `viewZ` 必须是**欧氏距离** `length(P − eye)`（本仓 guides0.x 的口径），不是线性视深
/// `dot(P−eye, forward)`；两者差一个 cosθ，斜面上能差 2 倍，而 5/12 m 是按欧氏距离对着
/// W 机位的带切点标的。
///
/// P4c（2026-11-19）为什么要 far floor：P4a 把远处整条掐掉（远处只剩 P4b 的中值 clamp = 只治单格
/// 火点），**普通颗粒没人管** ⟹ 用户开着 firefly 的现场反馈是"近/中差不多，远景湿面噪点不够"。
/// 而把空间滤波直接铺回远处 = P4a 第 1 档那条被否决的路（mid/far 的 `dcr_rms` 掉 43–48%）
/// ⟹ 中间那一档 = **部分强度**的滤波。`farWeight` 是唯一旋钮（热载）；用 `max` 而不是相加，为的是
///   不许越过 1（相加在 `farWeight > 0.5` 时就会叫乘子出界，而 `.x` 是直接当 lerp 系数用的）。
/// 🔴 **实测语义 = 全距离抬底，不是"12 m 之外的平台"**（2026-11-19 p4c 按距离分段回查逐格变化，
///   读数 = `/home/robin/program/p4/p4c/tables/distance_profile_{W,SP}.txt`）：`smoothstep` 在区间**左端被 clamp 到 0**
///   ⟹ `farFloor` 在 d ≤ 12 m 处**也等于 `farWeight`**。于是 `distW` 从"nearW 掉到 farWeight
///   以下"那一米起就贴在地板上，**12 m 处没有台阶**（那儿 nearW=0、farFloor=farWeight，左右连续），
///   12→30 m 再平滑降到 0。实测起点与闭式解逐段吻合：0.25 档 = 9.72 m、0.5 档 = 8.50 m。
///   ⟹ `farWeight` 越高，**被顺带滤波的中景就越近**（0.5 档连 mid 带下沿都在地板之上）。这不是
///     bug，是本式的固有语义；要"只动 12 m 之外"得另加一支门（`step(kWetDistanceFar,·)` 那类），
///     而那会在 12 m 留下**真正的**台阶。未拍板，本刀不做。
///   · `farWeight ≤ 0.5` 时 near 带（≤ p33 = 8.33 m，nearW ≥ 0.55）**逐格不动**：实测 0/166303
///     格变化，`dcr_rms` 与 `block32_std` 到第四位全同（= 这条能力组对近景零代价的证据）；
///   · 13.9 m → `farWeight·(1 − smoothstep(12,farEnd,13.9))`；≥ `farEnd` → 0（默认 30 m 时
///     SP 机位 30–40 m 段那 13973 个湿面格里只有 5/9 格变 = 半分辨率块粒度那条传导路，不是本式漏出来）。
/// 🔴 P4d（2026-11-19）新增形参 `farEnd` = 上面那条衰减段的**终点**（配置
///   `rtgi.denoise.wet_far_end`，出厂 **30.0 m** = 与 P4c 逐位同的那一档）。为什么加它：
///   30 m 是按 W/SP 机位（湿面铺到 ~20 m）标的；更远的取景（湿面铺到 30–60 m）在 30 m 外拿不到
///   任何权重，需要一个范围旋钮。两枚键**正交**：`wet_far_weight` = 平台**高度**（强度）、
///   `wet_far_end` = 衰减**终点**（覆盖距离）。
/// ⚠ **它不是用户机位中景颗粒的出口**（P4d 实测，读数 → `/home/robin/program/p4/p4d/`）：
///   用户机位 U 的湿面 viewZ p10/p50/p67/p90 = 9.4/11.7/13.6/19.9 m，**79.5% ≤16 m**，
///   那里权重早就是 0.22–0.27；E100 相对 E30 只买到静态 mid −0.4% / yaw mid −2.0%
///   （16–30 m 只占 17.5%；40–60 m 的权重从 0 抬到 0.12）。那一档该动的是 `wet_far_weight`
///   或核，不是端点。
///   合法域 `farEnd > kWetDistanceFar`(12)：`smoothstep(12,12,·)` 是退化式
///   （分母 0），判点在解析期（`readRtgiDenoiseTuning`），本层不夹、不判（两处判 = 两处可判得不同）。
///   ⚠ 端点**不是强度**：把 `farEnd` 拉到 100 m 不会叫近处权重变大（d ≤ 12 处 farFloor 恒 =
///     `farWeight`，与 `farEnd` 无关 —— 这条由 P4d 的 W/SP 逐位判据钉住：`farEnd=30` 之外任何档
///     都不许动 W/SP 的 near 带），它只把衰减段拉长，代价落在**远处**那一段的纹理上。
/// 🔴 `farWeight = 0` = **出厂档**：`max(nearW, 0.0·x) == nearW`（farW 有限且非负 ⟹ 不涉 NaN，
///   也不会出 −0）⟹ "出厂逐位不变"由本式子保证，而 p4c/p4d 的逐位比对钉住它（codegen 级别的事
///   不能只信这条式子）。`farEnd` 出厂 30 时整个式子与 P4c 逐字同形 ⟹ P4c 的全部归档仍是 E30 的对照。
float nrdWetDistanceWeight(float viewZ, float farWeight, float farEnd)
{
    const float nearWeight = 1.0 - smoothstep(kWetDistanceNear, kWetDistanceFar, viewZ);
    const float farFloor = farWeight * (1.0 - smoothstep(kWetDistanceFar, farEnd, viewZ));
    return max(nearWeight, farFloor);
}

/// 湿面权重 ∈ [0,1]（P4a 能力组的近/中景驱动量；写者 = `rtgi_nrd_pack`，读者 =
/// `rtgi_wet_spec_filter`，落 `rtgi_wet_weight.x`）。
///
/// 式子 = 上面两枚之积。两个乘子都用 `smoothstep` 而不是硬阈值，因为**权重会直接当 lerp
/// 系数**——硬阈值在材质/距离边界上留 0↔1 的跳变，那条跳变在交付图上就是可见的接缝。
/// 天空 / 无效格由**调用方**写 0（本函数不知道有效位）。
///
/// P4b（2026-11-19）：两个因子各自可单取（火点抑制只吃 roughness 那枚，落 `.y`），因为"这颗
/// 亮点是不是火点"与它在远处还是近处无关。P4c（2026-11-19）：距离因子多一个形参 `farWeight`
/// = 平台高度（配置 `rtgi.denoise.wet_far_weight`，出厂 0）。P4d（2026-11-19）：再多一枚
/// `farEnd` = 衰减终点（配置 `rtgi.denoise.wet_far_end`，出厂 30.0 m）。🔴 两枚都**只进 `.x`**：
/// `.y`（火点强度）一条距离因子都不乘，所以调它们都不会动火点那条路。
/// 两个因子、四条阈值只有本文件这一处声明；far 端点自 P4d 起**不在**本文件（它住配置，见上）。
float nrdWetSpecWeight(float roughness, float viewZ, float farWeight, float farEnd)
{
    return nrdWetRoughnessWeight(roughness) * nrdWetDistanceWeight(viewZ, farWeight, farEnd);
}

/// NRD 的 2-bit 通道解码（只服务测试/对账；生产路径不读回自己写的图）。
void nrdUnpackNormalRoughness101010(uint packed, out float3 n, out float roughness)
{
    const float3 p = float3(float(packed & 1023u) / 1023.0,
        float((packed >> 10) & 1023u) / 1023.0,
        float((packed >> 20) & 1023u) / 1023.0);
    float t = p.z * 2.0 - 1.0;
    n.x = p.x - p.y;
    n.y = p.x + p.y - 1.0;
    n.z = (t < 0.0 ? -1.0 : 1.0) * (1.0 - abs(n.x) - abs(n.y));
    n = normalize(n);
    roughness = abs(t);
}
