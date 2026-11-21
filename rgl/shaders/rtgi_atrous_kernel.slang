// rtgi_atrous_kernel.slang —— à-trous 边缘停止权重的**共享纯函数层**（零绑定、叶子模块）。
//
// ## 为什么这是一条缝（判据 = 同一份判式有两个消费者，而它们必须逐位同）
//
// 深度 / 法向那两项边缘停止原本只住在 `rtgi_atrous.comp.slang` 的滤波循环体里。P4a
// （`docs/denoiser_replay_plan.md` §5.5「参数化尾 + 能力组」）要在 spec 那一路的三轮之后挂一条
// **独立的能力组 pass**（`rtgi_wet_spec_filter`，只作用在湿面），它的邻居权重**必须**与 à-trous
// 用的那一条是同一个式子，理由不是省代码：
//
//  · 对撞可比性。P2a 起两路（diffuse / specular）共用一个 SPV、`static_assert` 钉死逐轮 step
//  相同，为的就是"两路的差里不许掺进核之差"。P4a 的开档 vs 关档也是同一族对撞（同一帧、同一
//  历史、只差这一条 pass）；权重式子若另写一份，两条链的边缘停止强度不同 ⟹ "湿面变干净了"
//  与"用了另一种核"在读数上分不开。
//  · 抄本会漂。本仓对"两份真相"的判据从来没变过：`rtgi_signal_grid.slang`（半→全纹素换算）、
//  `rtgi_nrd_shape.slang`（pack/unpack 的通道语义）都是同一形态的解法。
//
// **不是**把整个滤波循环搬进来：à-trous 的循环还吃 m1/m2/方差引导的亮度项与逐像素 σ_l 尺度档
// （`push.lumaSigmaCalibrated`），而 P4a 那条 pass 今天**不**吃亮度项（spec 那一路的方差住在
// 另一张图上，接它 = 第二刀的裁决）。搬整个循环 = 把两个消费者的参数面强行并成一个，
// 而那正是"什么都能塞的公共工具文件"的起点。共享的边界 = **权重本身**。
//
// ## 逐位不变的前提（改这里的人必读）
//
// 抽取是**纯搬移**：表达式与运算顺序逐字照搬原 à-trous 循环体（`exp(-(dd*dd)/(2σ_d²))` 先算、
// 再 `*=` 法向那一项）。三个 `exp` 的相乘顺序承重（浮点乘法不满足结合律），别"顺手优化"成
// `exp(-(a+b))` —— 那一条改动的后果是三枚门关截图锚当场红，而红的位置离真正的改动很远。
// 判点 = `tests/test_restir_gi.cppm` 的「共享边缘停止核源树契约」（两个消费者各钉一条
// "必须调用本函数、不许在本地再写一份 exp"）。
//
// 🔴 本层的**法向那一项有两臂**（2026-11-20 B′ 立、2026-11-22 换成泛型特化）：逐位两档
//   （门关 / legacy 截图锚）吃 `EdgeStopBaseline` = 基线原文，交付臂吃 `EdgeStopRelative` /
//   `EdgeStopRoughAbsolute` = 粗糙度感知。理由不是风格：运行时门（push 位）挡不住"σ 从常量变
//   运行时值"带来的浮点重排，实测漏出 38 / 43 个 1-LSB 像素。全文 + 判点 → 下面那段
//   「边缘停止核：两臂 = 两个策略类型」。
//
// ## 生命周期
//
// 无状态、同帧、纯函数 ⟹ 与 `rtgi_signal_grid.slang` / `rtgi_units.slang` 同族的**叶子模块**：
// 不 import 任何其它 shader 模块（`octDecode` 由调用方解好再传进来，本层只吃 `float3` 法向），
// 任何着色器 import 它都不引入新的 binding / 依赖边。

// 深度项的 σ_d。**相对深度域**的绝对阈值（与 `rtgi_temporal.comp.slang` 的 `kDepthTol` 同量级
// 同口径）。🔴 已知不足照原样继承：相对深度在远景被投影压缩，同一个 σ 近处严远处松（远景该断
// 的边缘断不掉），正确形态是世界空间距离 —— 与 history-fix 一起还，不在本层修（原文理由 →
// `rtgi_atrous.comp.slang` 文件头「边缘停止的三项」）。
static const float kSigmaDepth = 0.001;

// 法向项的 σ_n（`nd = 1 − max(dot(nQ,nC),0)` 的域上）——**光滑面**那一端的下界。
// 🔴 它不是"整条链的法向容差"：粗糙面的 lobe 本来就横跨几十度，用一个光滑面的 σ 去判
//   粗糙面的邻居，等于把"该混的"判成"跨边"（2026-11-19 噪点批的实测：干鹅卵石邻域 nd 中位
//   0.65 / 灌木 0.45 ⟹ 旧式 w = exp(-(0.65²)/(2·0.05²)) = exp(-84.5) ≈ 0 ⟹ 邻居全部下溢，
//   à-trous 与上采样在这些区域退化成"只采中心" = 4 spp 裸噪声直漏到交付面）。
//   粗糙度怎么进这条 σ ⟹ 下面 `rtgiNormalEdgeSigma`（推导在那里；只有交付臂的
//   `rtgiRoughNormalWeight` 调它，逐位臂的 `rtgiFixedNormalWeight` 不调 —— 两臂的分界见文件
//   下方「边缘停止核：两臂 = 两个策略类型」）。
static const float kSigmaNormal = 0.05;

// Rec.709 亮度系数。**P4b（2026-11-19）从 `rtgi_atrous.comp.slang` 搬进来**（纯搬移、同一个数），
// 理由与 `rtgiAtrousEdgeWeight` 同一条：现在有两个消费者要在**同一个"亮度"定义**上比数——
// à-trous 的亮度边缘停止，与湿面后置滤波的**火点判式**（中心 luma ÷ 邻域 luma 中值）。两份系数
// 一旦不同，"这颗是火点"与"这轮该断边"就在两种亮度下各说各话。
// ⚠ `rgl/shaders/ddgi_blend_irradiance.comp.slang` 里还有一份同名系数（`kLuma`，DDGI 那条链
//   自己用）；本层不去"统一全仓"（那是另一刀的射程），只保证**本链**两个消费者同源。
static const float3 kLumaCoef = float3(0.2126, 0.7152, 0.0722);

/// Rec.709 亮度（与量具脚本 `rtgi_tools/rtgi_temporal_arm.py`（build 目录，未入库）的
/// `luma_bytes` 同一组数——方差、边缘停止、火点判式、验收读数四者必须在同一个亮度定义上）。
float rtgiLuma(float3 rgb)
{
    return dot(rgb, kLumaCoef);
}

/// 25 个标量里第 `k` 小（k 从 0 起）的**下标**，并列时取下标最小者。
///
/// 为什么用「数比我小的个数」而不是排序：① 排序要交换两份数组（luma 与它的 rgb 载荷），
/// 两份的并列顺序必须一致，而那正是"看起来对、实际会漂"的地方；② 计数法**不改数组**，
/// 调用方拿到的下标直接对应原始格子（中值要取那一格的 rgb，不能只取值）；
/// ③ 并列时按"同值者取最小下标"定序 ⟹ 与线程/加载顺序无关，仍是确定的（本 pass 的
///   逐位可比前提）。O(25²)=625 次比较，纯标量、无动态内存。
/// ⚠ NaN：所有比较都为 false ⟹ NaN 的 rank = 0 且没有任何格子判成"比它小"，因此
///   `k > 0` 的选择永远选不到 NaN 格（火点判式与截尾都因此不会把 NaN 当中值/成员）。
int rtgiKthSmallestIndex(float v[25], int k)
{
    for (int i = 0; i < 25; ++i)
    {
        int rank = 0;
        for (int j = 0; j < 25; ++j)
            if (v[j] < v[i])
                ++rank;
        for (int j = 0; j < i; ++j)
            if (v[j] == v[i])
                ++rank;
        if (rank == k)
            return i;
    }
    return 0;  // 不可达：25 个格子的 rank 恰好覆盖 0..24
}

// ═══════════════════════════════════════════════════════════════════════════
// 边缘停止核：**两臂 = 两个策略类型**（2026-11-22 从 `#ifdef RGL_NORMAL_ROUGH_OFF` 换成泛型）
//
// ## 两臂差什么
//   `EdgeStopBaseline`（门关 / legacy 两档，逐位截图锚）= 深度项吃**相对深度绝对差**、
//     法向项吃**拼死的编译期 σ_n**；调用点连粗糙度都不读。
//   `EdgeStopRelative`（交付档的 à-trous 三轮）= 深度项吃**世界距离相对差**（F10）、
//     法向项吃 `σ_eff = σ_n + r⁴`。
//   `EdgeStopRoughAbsolute`（交付档的湿面后置滤波 + 设备探针）= 法向项同上，深度项仍是绝对差。
//   三个结构体只有**体重**不同（每个 `weight()` 一个表达式），签名与 `rtgiEdgeWeight` 共用。
//
// ## 🔴 为什么必须按臂出两份编译产物（而不是一枚 push 位 / 一个运行时分叉）
// σ 一旦从编译期常量变成运行时值，`/(2σ²)` 就从"折成乘倒数（一次舍入）"变成"真除法（两次
// 舍入）"——ULP 级差被时域累积（`alpha = 1/n`，64 帧）放大成肉眼可查的像素差。2026-11-19
// 第一版就是吃运行时门（push 位）做的，门关锚差 38 个像素、legacy 锚差 43 个（各 1 LSB）。
// 2026-11-20 又试过"一份源 + 门关把粗糙度取成 0 + 显式两步写高斯 + `-fp-mode precise`"，
// 三种都不成立（读数 → `/tmp/opencode/noisefix/impl/P_attempt.md`）。**push 位门不住浮点重排**，
// 本仓已实测三次（`light.frag` 的 IZB、`meshlet.mesh` 的调试档、本批）。
//
// ## 🔴 为什么差异住在 `weight()` 的实现体里，不写成 `if (编译期布尔)`
// Slang **不折叠**后者（2026-11-22 实测：照样发 `OpBranchConditional %false`，还把被赋值的
// 局部升成函数级变量）⟹ 基线臂的产物里会平白多一条分支，且 σ 会被"升格"成运行时值——正是
// 上面那条要防的事。所以两臂的差异**只准**住在两个 `weight()` 体里，基线臂的体
// 逐字是 `2.0 * kSigmaNormal * kSigmaNormal`（全编译期常量 ⟹ 折成 `×(-199.999985)`）。
//
// ## 判点
// · 产物面（真判据）= `tests/test_compute_bindings.cppm` 的「B′ 产物面」：基线臂的 float 常量表
//   必须含折好的倒数、且 `OpFDiv` 数比交付臂少一枚。
// · 源树面 = `tests/test_restir_gi.cppm` 的「两臂各一份实现体」那组（基线臂的体里不许出现
//   `rtgiNormalEdgeSigma` / `rtgiDepthWeightRel`）。
// · 运行时面 = 门关 `93be0118` / legacy `7dc038e7` 两枚截图锚。
// ═══════════════════════════════════════════════════════════════════════════

/// 一项邻居的边缘停止**两项**（深度 + 法向；乘性组合由 `rtgiEdgeWeight` 负责，本接口只给因子）。
/// 差异全在实现体里 —— 见文件上方「两臂差什么」。
interface IEdgeStop
{
    /// 深度项（吃两个 raw 窗口深度，本层不做域换算是调用方的事）
    float depthWeight(float depthC, float depthQ);
    /// 法向项；`nd = 1 − max(dot(nQ,nC),0)`，`roughness` = 中心格 perceptual roughness
    float normalWeight(float nd, float roughness);
}

/// 深度项的**基线口径**：相对深度绝对差的 `exp(-Δd²/2σ_d²)`。
/// 🔴 表达式逐字 = 基线原文；改 σ_d 会同时改三臂（判点 = 源树锚「两支深度项逐字相同」）。
float rtgiAbsoluteDepthWeight(float depthC, float depthQ)
{
    const float dd = depthQ - depthC;
    return exp(-(dd * dd) / (2.0 * kSigmaDepth * kSigmaDepth));
}

/// 法向项的**基线口径**：拼死的编译期 σ_n。
/// 🔴 `2.0 * kSigmaNormal * kSigmaNormal` 必须全是编译期常量（理由见文件上方）：slang 因此把它
///    折成 `× (-199.999985)`（一次舍入）。任何运行时值（哪怕常量 0 的运行时表达式）都会变成
///    `OpFDiv`（两次舍入）⟹ 门关 / legacy 两枚逐位锚当场红。
float rtgiFixedNormalWeight(float nd, float roughness)
{
    return exp(-(nd * nd) / (2.0 * kSigmaNormal * kSigmaNormal));
}

/// 法向边缘停止项的**有效 σ**（粗糙度感知；2026-11-19 噪点批）。共享核与 `rtgi_upsample`
/// 各自那一项都吃它 —— 这条式子有**两个**消费者，第三份写法就是第二份真相（同本文件头那条判据）。
///
/// ## 推导（为什么加项是 `roughness⁴`，系数为什么取 1 = 不标定）
///
/// ① **判据所在的域**：法向项吃的是 `nd = 1 − cosθ ≈ θ²/2`，也就是**角偏差的平方**域，
///    不是角度域。所以"容差该有多大"要拿**角方差**去比，而不是拿角度去比。
/// ② **粗糙度与角方差的关系**：本引擎的 `roughness` 是 **perceptual**（r），下游 GGX 用
///    `α = r²`（Disney/Karis 惯例，见 `normalmap.slang` 文件头那句「域换算对齐 Filament：
///    本引擎 roughness = perceptual（下游 a = roughness²）」）。GGX lobe 的**角散布**与 α
///    同量级 ⟹ 它的**平方**（要落进 ① 那个平方域）就是 `α² = r⁴`。
/// ③ **同一个域、同一个惯例的先例**：`normalmap.slang::normalFiltering` 做微面 specular AA 时
///    把 kernel 方差加在 `a² = pr⁴` 上再开四次方回 perceptual（`r2*r2 + kernelRoughness`）。
///    本函数不是"另一种粗糙度感知"，是把**那条已定的惯例**用到边缘停止上；差别只在 ④。
/// ④ **系数取 1**（不引入新的标定常数）：加项与 σ_n 同量纲，`r = 1`（完全粗糙）时给 `+1`
///    ⟹ `nd ≤ 1` 全域几乎不断边（正确：一块完全粗糙的面上"法向差一点"本来不构成边缘）。
///    三档自检（无需拟合）：`r = 0` ⟹ `+0` **逐位**回到旧式（光滑面 / 门关位传 0 的退化）；
///    `r = 0.35`（湿面档）⟹ `+0.015` = 对 σ_n=0.05 的旧式近似 no-op（湿面那批读数不动）；
///    `r = 0.737`（干鹅卵石实测中位）⟹ `+0.295` ⟹ 旧式在此处 `w ≈ e^-42 ≈ 0`，新式
///    `nd = 0.65` 时 `w = exp(-0.65²/(2·0.345²)) = exp(-1.775) ≈ 0.17` —— 邻居不再是"下溢成 0"，
///    而是一条真权重（旧式那一侧按同一式是 `exp(-84.5) ≈ 0`；两个数在原注释里各错了一处算术，
///    2026-11-20 按 `docs/nrd_shape_math_review.md` §4.1 修正，结论不变）。
///    要不要更狠（`r²` 那档备选）是**实测之后**的裁决，见任务报告的"备选候选"；本刀不预设。
/// @param sigmaNormal 该消费者在光滑面端的 σ（共享核 = `kSigmaNormal`，upsample 用自己的
///                    `kSigmaNormalUpsample = 0.1`：它的空间支撑只有 2 个全像素，容差本就宽一档）
/// @param roughness   中心格 perceptual roughness（线性 G-buffer 值，非打包、非 γ）。
float rtgiNormalEdgeSigma(float sigmaNormal, float roughness)
{
    const float r2 = roughness * roughness;
    return sigmaNormal + r2 * r2;
}

/// 法向项的**交付口径**：`σ_eff = rtgiNormalEdgeSigma(σ_n, r)`。
/// 🔴 σ_eff 是**运行时值**（吃纹理）⟹ 本式的 `/(2σ²)` 是真除法（两次舍入）。这是交付臂独自
///    承担的代价：逐位两档走 `EdgeStopBaseline`。
float rtgiRoughNormalWeight(float nd, float roughness)
{
    const float sigmaN = rtgiNormalEdgeSigma(kSigmaNormal, roughness);
    return exp(-(nd * nd) / (2.0 * sigmaN * sigmaN));
}

// 世界距离相对差的 σ（= 2% 世界距离），取值 = upsample 的 `kSigmaRelDepth` **同一个数**。
// 🔴 名字必须带 `Atrous` 后缀：upsample 有一枚同名 `static const float kSigmaRelDepth = 0.02`
//    **它 import 本层** ⟹ 这里再建一枚同名的是 slang 的 ambiguous reference（编不过，响亮）。
// ⚠ 已知债（债-207）：`1/max(1−d,1e-4)` 这个代理与 σ_rel=0.02 此刻各有**两份声明**
//   （本层 / upsample）= 第二份真相。本层是叶子模块（文件头「生命周期」：不 import 任何其它
//   shader 模块），拿不到那边那份；正确收口 = 把 `viewDistanceProxy` + σ_rel 一起**搬进本层**、
//   让 upsample 反过来吃本层（它已经 import 本层取 `rtgiNormalEdgeSigma`，方向现成）。
//   本刀不做：那会动 upsample 的 OFF/legacy 逐位产物，需单独一次锚裁决。
static const float kSigmaRelDepthAtrous = 0.02;

/// 一项邻居的**深度**边缘停止权重（世界距离相对差口径；F10 落地）。
///
/// 与 `rtgi_upsample.comp.slang` 的 `viewDistanceProxy` + `exp(-rel² / 2σ_rel²)` **同一个式子**：
/// 除法与 `exp` 的写法照那边，**不手写近似**、不"顺手优化"（本层救浮点折叠救不回来的两次实测
/// → 上面「为什么必须按臂出两份编译产物」）。
/// @param dC 中心格 raw 窗口深度（与 4/5 参版同一份输入；本函数不做任何域换算）
/// @param dQ 邻居格 raw 窗口深度
/// @return ∈ (0,1]；中心格自己（dQ == dC ⟹ rel = 0）时 `exp(0)` 逐位 = 1
float rtgiDepthWeightRel(float dC, float dQ)
{
    const float pC = 1.0 / max(1.0 - dC, 1e-4);
    const float pQ = 1.0 / max(1.0 - dQ, 1e-4);
    const float rel = abs(pQ - pC) / max(pC, 1e-6);
    return exp(-(rel * rel) / (2.0 * kSigmaRelDepthAtrous * kSigmaRelDepthAtrous));
}

/// 一臂的边缘停止权重（乘性组合，未含亮度项）。**差异只在 `S` 的实现体里**。
/// @param roughness **中心格**的 perceptual roughness（邻居各自的粗糙度**不**参与：判据问的是
///                  "这块中心敢不敢混邻居"，与亮度项吃中心方差同一条口径）。
///                  `EdgeStopBaseline` 的实现体忽略它（调用点仍读纹理 —— 死值会被 DCE 掉，
///                  而"读不读"不再是编译期分叉，少一处 `#if`）。
/// @return ∈ (0,1] 的权重；中心格自己（dd=nd=0）时两个 `exp(0)` 逐位 = 1
float rtgiEdgeWeight<S : IEdgeStop>(float depthC, float depthQ, float3 normalC, float3 normalQ,
                                    float roughness)
{
    S stop;
    // 两个 `exp` 的**相乘顺序**承重（文件头「逐位不变的前提」）：深度项先、法向项后 `*=`。
    float w = stop.depthWeight(depthC, depthQ);
    const float nd = 1.0 - max(dot(normalQ, normalC), 0.0);
    w *= stop.normalWeight(nd, roughness);
    return w;
}

/// 基线臂：相对深度绝对差 + 拼死 σ_n。门关 / legacy 两档吃它（逐位截图锚）。
struct EdgeStopBaseline : IEdgeStop
{
    float depthWeight(float depthC, float depthQ) { return rtgiAbsoluteDepthWeight(depthC, depthQ); }
    float normalWeight(float nd, float roughness) { return rtgiFixedNormalWeight(nd, roughness); }
}

/// 交付臂 · à-trous 三轮：世界距离相对差 + 粗糙度感知 σ。
struct EdgeStopRelative : IEdgeStop
{
    float depthWeight(float depthC, float depthQ) { return rtgiDepthWeightRel(depthC, depthQ); }
    float normalWeight(float nd, float roughness) { return rtgiRoughNormalWeight(nd, roughness); }
}

/// 交付臂 · 湿面后置滤波与设备探针：绝对差 + 粗糙度感知 σ（= 改前 5 参版的语义）。
struct EdgeStopRoughAbsolute : IEdgeStop
{
    float depthWeight(float depthC, float depthQ) { return rtgiAbsoluteDepthWeight(depthC, depthQ); }
    float normalWeight(float nd, float roughness) { return rtgiRoughNormalWeight(nd, roughness); }
}

/// 5 参便捷版（交付语义）。**不是第二份实现**：它只把 `EdgeStopRoughAbsolute` 传下去。
/// 现存消费者 = `rtgi_wet_spec_filter.comp.slang`（两处）+ 设备探针
/// `tests/shaders/restir_gi_algebra.comp.slang` —— 它们要的是"交付语义"，不该各自拼策略类型。
float rtgiAtrousEdgeWeight(float depthC, float depthQ, float3 normalC, float3 normalQ, float roughness)
{
    return rtgiEdgeWeight<EdgeStopRoughAbsolute>(depthC, depthQ, normalC, normalQ, roughness);
}
