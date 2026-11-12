// restir_gi.slang —— ReSTIR GI 的 **reservoir 数学 + 存储契约**（可 import 的叶子模块）。
//
// ## 规格出处
//
// 本文件是该子系统的代数与存储契约的唯一落点；规格见 `docs/restir_spec.md`：§2.1（GI
// reservoir 的逻辑字段与单位）、§2.2（本仓的逐像素浮点图存储形态）、§3.1–§3.5（Make /
// Combine / Finalize 在 init、temporal、spatial、resolve 四处的用法）。
//
// ## 为什么这是一条缝（三处消费同一份）
//
// reservoir 被 `restir_init`（写）与 `restir_resolve`（读）两条 pass 摸到，而它的**通道号**
// 在两处各出现一次。任何一处把 `weightSum` 从 img0.w 挪到 img1.w，得到的是「没有编译错、
// 没有 VVL 错、画面看起来还是 GI」的错 —— AGENTS 项目哲学第 1 条点名的正是这种形态。
// 所以通道号只住在本文件，两个消费者一律走 `restirGiPack* / restirGiUnpack`。
//
// ## 单位契约（本文件存在的最重要理由，读这段再读代码）
//
// 🔴 **2026-11-11 这一刀起：本链的线上数据产品是「出射 radiance」**，口径 = 规格 §3.4 的
// final shading（`radiance = reservoir.radiance·weightSum` → 乘 visibility → 乘 BRDF）。
// 消费者 `rtgi.slang::rtgiRealtimeRadiance` **直接消费**它，不再乘 albedo、不再乘 π。
//
// 这一刀**之前**（方案 B′）reservoir 存的也是裸入射 L，但 target 只吃 `lum(L)·cos/π`、
// final 只乘一个 p̂，出射口径那一乘留给消费者 `rtgi.slang::rtgiDiffuse`。那一版把"BRDF 不在
// 选择里"这件事同时写进了 target 与 final，代价是：① 选择密度与被估函数不匹配（金属面与
// 暗墙在重采样眼里一样重要）；② 消费者必须知道"这一张图是入射 L"，而探针 / DDGI / 旧路径
// 三条消费者要的口径各不相同。现在两侧都过同一条 `restirGiBrdfTimesNoL`，消费者只认一个数。
//
// reservoir 存的东西**没变**（还是裸入射 L），变的只有 target 与 final 两处怎么用它：
//
//   · 候选 i：入射 radiance `L_i`（裸的，不乘任何东西）；**真立体角密度**
//     `p_i = cosToSolidAnglePdf(max(0, N·dir_i)) = max(0, N·dir_i) / π`（单位 sr⁻¹，
//     换算的唯一出处 = `rtgi_units.slang`，本文件不出现 π 字面量）
//   · 存进 reservoir 的 `radiance` 字段 = **裸 L_i**（规格 §2.1 的 `radiance` 字段）
//   · `MakeGIReservoir`：`weightSum = 1/p_i`，`M = 1`
//   · 目标 PDF **在接收面上现算**：`t_i = luminance(BRDF_i · L_i · cos_i)`
//     （= 下面那条 `restirGiTargetPdf`，规格 §3.1 的 `t` 定义）
//   · `Combine`：`risWeight_i = t_i · (1/p_i) · 1 = t_i/p_i`
//     ⚠ p **不再消掉**（旧 B′ 的 `t = lum(L)·p` 才消）—— 这正是重要性采样该有的形状：
//     被选概率 ∝ 被估函数 `BRDF·L·cos`，而不是 ∝ 亮度。
//   · `Finalize`（basic 归一化）：`weightSum /= t̂ · M`
//   · final shading：`O = BRDF̂ · (reservoir.radiance · weightSum) · visibility`
//     （`restirGiShade` 只给中间那两项，BRDF 与 visibility 由 `restir_resolve` 乘 ——
//     只有它拿得到最终着色那个像素的 P/N/V 与材质）
//
// 把五步合起来（M = K、`t_i = lum(BRDF_i·L_i·cos_i)`）得到**闭式**：
//
//   **O = BRDF̂ · L̂ · ( Σ_i t_i/p_i ) / ( K · t̂ )**                     … (★std)
//
// 🔴 **它不再是「亮度 = 候选亮度均值」**（旧 (★) 的那条推论随 p 一起没了）。
// 但有一条**仍然精确成立**的推论，它是本链能量无偏的机器形式（`tests/test_restir_gi.cppm`
// 逐条钉住）：把 (★std) 两边点 `BRDF̂` 的亮度权重摊开看，当**所有候选同方向同材质**
// （`t_i` 全相等 ⟹ `t_i = t̂`）时 `Σ_i t_i/p_i = K·t̂/p̂` ⟹
//
//   **O = BRDF̂ · L̂ / p̂ = L̂ · (BRDF̂ · π / cosθ̂)**
//
// 对纯漫（`BRDF̂ = albedo·(1−metallic)/π · cosθ̂`）它退化成 **O = L̂ · albedo·(1−metallic)**
// —— 与旧消费者 `rtgiDiffuse` 给的那一个数**逐字相同**。这就是"切口径不改能量"的闭式根据：
// 常数辐射 + 纯漫材质下，新链的出射 radiance 恰等于旧链 `E/π·albedo` 的那一个数。
//
// 三条立刻可验的推论（`tests/test_restir_gi.cppm` 逐条钉住）：
//  ① 候选全同 + 纯漫材质 ⟹ O **等于 `L̂·albedo`**（到 float32 舍入），不是"期望等于"；
//  ② 色度取自**被选中的那一个**候选，而选中概率 ∝ `risWeight_i = t_i/p_i`
//     （旧 B′ 是 ∝ `lum(L_i)`，多出来的那一项就是 BRDF —— 这一条是这一刀的全部目的）；
//  ③ `weightSum = 1/p` 与 `restirGiJacobian` 的测度对账**不受本刀影响**（见下面那条红线）。
//
// 🔴 ② 就是旧 spike（`stash@{0}`）翻车的地方：它把「选中哪个」改成确定性「大者胜」，
// 而 (★std) 的色度无偏性**依赖选中概率 ∝ t**。那条 bug 让全图均匀压暗 9.5%。
// 本实现按规格 §3.1「选中判据必须是随机的」用随机数选（`restirGiCombine` 的 `random`
// 参数），不偷懒。
//
// ## 本刀**没有**做的两件事（别把它读成"全标准了"）
//
//  · **final MIS 不在本文件接**（规格 §3.4 的 `enableFinalMIS`，默认开）：它的组装在
//    `restir_resolve`，初始样本取 `restir_init` 本帧的四张（与规格单条 DI 初始样本的差别
//    见规格 §9 第 4 行）。本文件只提供 `restirGiMisWeight` 那一条启发式。
//  · **visibility 由调用点乘在 radiance 上**，不是乘在 BRDF 之后。BRDF 对 radiance 是
//    **线性**的（`O = BRDF·(v·L) = v·(BRDF·L)`），两者逐式等价；选前者是因为规格 §3.4
//    把 `radiance *= visibility` 写在 BRDF 之前，照它写免得将来对账时多一处差异。
//
// ## 为什么密度必须是**真立体角密度** `p = cos/π`（测度口径，不是"少乘一个常数"）
//
// 🔴 **本刀之后这条红线的地位变了，要说清**：旧 B′ 的 target 里含一个 p，所以任意**全局**
// 常数在 Make→Combine→Finalize 上完全相消（那是当时"改测度口径不动 no-spatial 读数"的根据）。
// 现在 target 里**没有 p** 了 ⟹ `risWeight = t/p` 里的 p **不再相消**，把 `1/p` 写成 `1/cos`
// 会让输出整体差一个 π 倍。所以：
//
//   · 旧的那条「全局常数因子完全相消」判据**随本刀作废**（`tests/test_restir_gi.cppm` 里
//     它已换成「p 的测度**现在**在输出面上可测」的正向判据）；
//   · 而"p 与 J 同测度"这条**更强**了：它现在既管跨接收面的量纲对账，又管绝对能量。
//
//   · 换接收面时，链上唯一的重加权因子是 `restirGiJacobian`
//     `J = [cos_new/d²_new] / [cos_orig/d²_orig]` —— 它是**立体角测度比**（`cos/d²` 正是
//     "接收面处每单位样本面积张的立体角"，sr·m⁻²），规格 §3.1 按 `p = cos/π`（sr⁻¹）定义它。
//   · 于是 `weightSum · J` 的量纲对账要求 `weightSum` 本身是 **sr**（= 1/真密度）。
//     存 `1/cos`（无量纲）时，`J` 里那个"每球面度"的含义没有承接者：两个接收面之间的
//     测度换算被**静默丢掉了一个常数**，而这一刀之后连"全局常数相消"这层遮羞布也没了
//     —— `J` 只乘在**历史/邻居那一项**上，fresh 项里没有它，比值结构不成立。
//   · ⟹ 口径统一成 `p = cos/π` 之后，`p`（sr⁻¹）与 `J`（无量纲测度比）**同源**，
//     与规格 §3.1 的 `overall_PDF = cos/π` + §3.2 的 `Jacobian` 逐字对齐。
//
// 🔴 **红线（本段唯一一条）**：
//
//   **链上所有"采样密度"的问法必须走 `cosToSolidAnglePdf`，所有"测度比"的问法必须走
//   `restirGiJacobian`。二者是同一个测度口径的两半，任何一半单独改口径 = 差一个 π。**
//
// 两处不一致（例如 init 的 `weightSum` 写 `π/cos` 而某条 pass 的 target 又顺手乘了一个 p）
// 实测最大差 **9.8**（候选亮度量级 0–3 的输入上），不是千分位的事。`tests/test_restir_gi.cppm`
// 的「两处 p 必须一致」用例是它的机器判据，而源树对账那条钉的是"没人绕过具名换算"。
//
// ⚠ 这条红线住在哪一处，要说清：`weightSum` 吃的 p 来自**射线方向**（`cosToSolidAnglePdf
// (max(0, N·rd.Direction))`，只有 init 拿得到），而 target 吃的是**方向本身**
// （`restirGiSampleDir` → `BRDF·L·cos`，任何接收面都算得出）。同一个量的**两次计算**，
// 差 float 舍入（相对 ~1e-7），不是两个口径 —— 之所以不共用一个变量，是因为 target 必须在
// **任意**接收面（历史帧的、邻居像素的）上现算，而那个场合根本没有"当初抽这条射线时的方向"。
// ⚠ 也别把这条读成"密度随便写"：p 的**形状**（∝ cosθ）决定候选集抽得对不对（重要性采样的
// 方差收益全在那儿），而它的**测度**（/π）决定跨接收面复用时的重加权对不对、以及绝对能量。

// π 的唯一出处 = `rtgi_units.slang`（叶子模块，零绑定、零依赖边 ⟹ import 它不给本模块
// 或它的四个消费者扩任何绑定面）。本文件**不许**出现 π 字面量：密度的测度只准经具名换算
// `cosToSolidAnglePdf` 进来、BRDF 的 π 只准经 `brdfPi` 进来，判据在 `tests/test_restir_gi.cppm`
// 的源树对账那条。
import rtgi_units;  // cosToSolidAnglePdf(cosθ) = cosθ/π（真立体角密度，sr⁻¹）+ brdfPi()

// Rec.709 亮度系数。⚠ 与 `rtgi_atrous.comp.slang::kLumaCoef`、`ddgi_blend_irradiance.comp.slang::
// kLuma` 同一组数（那两处已各自有一份，本文件是第三份 —— 收成一枚共享常数是**另一笔债**，
// 不在本刀范围，因为改那两个文件会动出厂锚的验证面）。三处必须同值：reservoir 的**选择权重**、
// à-trous 的**边缘停止**、验收**读数**三者要在同一个"亮度"定义上，否则判据互相看不见。
static const float3 kRestirGiLuma = float3(0.2126, 0.7152, 0.0722);

/// 亮度（选择权重与目标 PDF 的唯一口径）。
float restirGiLuminance(float3 v)
{
    return dot(v, kRestirGiLuma);
}

// ── BRDF（target 与 final shading **共用**的那一份；规格 §2.8 的 `BRDF·cos`）──
//
// ## 为什么它住在这个叶子模块，而不是 import `pbr.slang`
//
// `pbr.slang` 带着 scene / lights 的绑定（`import scene` 的 22 起整段号 + `lights` 的 24），
// 而 `restir_gi.slang` 是四条 pass（init / temporal / spatial / resolve）共同的**零绑定叶子面**
// （它只 import `rtgi_units`）。把 pbr 拉进来 = 四条 compute pass 全部要多绑一份 scene data 与
// 灯表（`makeMappedCompute` 的 mapping 表按 SPV 真声明的条目对账，多一条少一条都报错），
// 而 target 需要的只是**三个数 + 一段算式**。
//
// 🔴 **与 `pbr.slang::shadeLight` 同式**（GGX 的 Smith-Schlick：`a = roughness²`、`a2 = a²`、
// `d`、`D`、`F`、`k = a/2`、`G`、`specular = D·G·F/(4·NdotV·NdotL + 1e-4)`，两处 epsilon
// `1e-7·a2` / `1e-4` 逐字照它，**不是**另一种 GGX 变体）。等 pbr 拆出「无绑定的着色核」
// （那条债在 `docs/还债总账.md` 里挂着的形态：pbr = 核 + 绑定两半）再合并成一份。
// 两份的**判点差别**也要说清，免得后来人以为是同一行代码：shadeLight 返回
// `atten·radiance·NdotL·(diffuse+specular)`（含灯衰减），本文件返回 `brdfTimesNoL`
// （不含 radiance、不含衰减），radiance 由调用点乘。
//
// ## 为什么 target 与 final 必须吃**同一条** BRDF
//
// target = `lum(brdfTimesNoL · L)` 是「这个样本在这个接收面上有多重要」，final =
// `brdfTimesNoL · (radiance·weightSum)` 是「把它摊成出射 radiance」。两条用不同的 BRDF
// （例如 target 只看亮度、final 才乘 BRDF）= 选择密度与被估函数不匹配，方差收益全丢，
// 而画面照动、不报错。所以本文件只给一条 `restirGiBrdfTimesNoL`，两侧都走它。

/// ReSTIR GI 的 target/final 用的材质（G-buffer 的三条：albedo / metallic / roughness）。
/// 语义 = 规格 §2.8 的材质（`albedo.rgb` + `metallic` + `roughness`）；差别只在
/// 本仓 G-buffer 存的是 (albedo, metallic) 而不是直接存 `F0`——`F0` 的换算在下面。
struct RestirGiMaterial
{
    float3 albedo;
    float  metallic;
    float  roughness;
}

/// 规格 §2.8：`roughness` 在**构造点**钳到 `≥ 0.03`。
/// 🔴 钳在**构造点**而不是散在 GGX 里：`a = roughness²` 一旦取到 0，`D` 的分子 `a2` 与
/// 分母的 epsilon 同时归零 ⟹ 0/0，掠射 + 完美镜面的组合会产出 NaN 再被 `luminance` 折进
/// target（选择权重变 NaN ⟹ 整条 reservoir 被随机数判据丢掉，症状是"某些像素没有 GI"）。
static const float kRestirGiMinRoughness = 0.03;

/// 建材质（🔴 唯一入口：粗糙度下限只在这里钳，调用点**不许**自己 max）。
RestirGiMaterial restirGiMakeMaterial(float3 albedo, float metallic, float roughness)
{
    RestirGiMaterial m;
    m.albedo = albedo;
    m.metallic = metallic;
    m.roughness = max(roughness, kRestirGiMinRoughness);
    return m;
}

// ── 材质相似判据（规格 §2.8）───────────────────────────────────────────────────────────────
//
// 判据 = 规格 §2.8 的三条：roughness 相对差 ≤ 0.5、`lum(specularF0)` 差 ≤ 0.25、
// `lum(albedo)` 差 ≤ 0.25。判据本体的落点是下面
// `restirGiCompareRelativeDifference` 之后（它要调用后者），这里只放 F0 换算与阈值。
//
// 🔴 三枚阈值写成具名常量而不是散在判据里的字面量：判据的每一半在设备端 op18 里分别交回
//    （见 `tests/shaders/restir_gi_algebra.comp.slang`），具名常量让"改了一个数"与
//    "改了一条逻辑"在源码上分得开。
static const float kRestirGiMaterialRoughnessThreshold = 0.5;
static const float kRestirGiMaterialReflectivityThreshold = 0.25;
static const float kRestirGiMaterialAlbedoThreshold = 0.25;

/// 规格 §2.8 的 `specularF0` 换算：`lerp(float3(0.04), diffuseAlbedo, metallic)`。
/// 🔴 **唯一换算点**：BRDF（`restirGiBrdfSplit`）与材质相似判据（`restirGiAreMaterialsSimilar`）
///    都调这一条。两处各写一份 = "选择用的 F0"与"着色用的 F0"可以分叉，而画面照动、不报错。
float3 restirGiSpecularF0(RestirGiMaterial m)
{
    return lerp(float3(0.04), m.albedo, m.metallic);
}

/// BRDF 的拆分形态（规格 §3.4 的 `diffuse` / `specular` 两半）：`diffuse` 是**不含 albedo**
/// 的 Lambert×NdotL（= NdotL/π），`specular` 是 GGX×NdotL（含 F0）。final MIS 的
/// `restirGiMisWeight` 要分别拿这两半；`restirGiBrdfTimesNoL` 再把
/// `diffuse·albedo·(1−metallic) + specular` 合回去。
struct RestirGiBrdfSplit
{
    float3 diffuse;   ///< NdotL/π（不含 albedo）
    float3 specular;  ///< GGX×NdotL（含 F0）
};

/// 规格 §2.8 的 `BRDF·cos` 拆解版。`NdotL <= 0` 返回全零。
/// 🔴 `H = normalize(V + L)` 在 `L = -V` 时是 `normalize(0)` = NaN；NaN 会一路活到
/// `luminance` ⟹ target 变 NaN ⟹ `Combine` 的选中判据恒假。早退不是省算式。
RestirGiBrdfSplit restirGiBrdfSplit(float3 N, float3 V, float3 L, RestirGiMaterial m)
{
    RestirGiBrdfSplit out;
    out.diffuse = float3(0.0, 0.0, 0.0);
    out.specular = float3(0.0, 0.0, 0.0);
    const float NdotL = dot(N, L);
    if (NdotL <= 0.0)
        return out;
    const float3 F0 = restirGiSpecularF0(m);
    const float NdotV = max(dot(N, V), 1e-4);
    const float3 H = normalize(V + L);
    const float NdotH = saturate(dot(N, H));
    const float VdotH = saturate(dot(V, H));

    // 与 `pbr.slang::shadeLight` 逐字同式（含两处 epsilon）；π 走 `brdfPi()`。
    const float a = m.roughness * m.roughness;
    const float a2 = a * a;
    const float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    const float invPi = 1.0 / brdfPi();
    const float D = a2 / (brdfPi() * d * d + 1e-7 * a2);
    const float3 F = F0 + (1.0 - F0) * pow(1.0 - VdotH, 5.0);
    const float k = a * 0.5;
    const float G = (NdotV / (NdotV * (1.0 - k) + k)) * (NdotL / (NdotL * (1.0 - k) + k));
    out.diffuse = float3(NdotL * invPi, NdotL * invPi, NdotL * invPi);
    out.specular = D * G * F / (4.0 * NdotV * NdotL + 1e-4) * NdotL;
    return out;
}

/// `BRDF × cosθ`（规格 §2.8 的合并形态）。
float3 restirGiBrdfTimesNoL(float3 N, float3 V, float3 L, RestirGiMaterial m)
{
    const RestirGiBrdfSplit b = restirGiBrdfSplit(N, V, L, m);
    return b.diffuse * (m.albedo * (1.0 - m.metallic)) + b.specular;
}

/// 规格 §3.4 的 MIS 权重（三次方启发式）：
/// `combined = split.diffuse·albedo·(1−metallic) + split.specular`，
/// `w = saturate(lum(true)/(lum(true+rough)))^3`。
float restirGiMisWeight(RestirGiBrdfSplit rough, RestirGiBrdfSplit trueBrdf,
    float3 albedo, float metallic)
{
    const float3 diffuseScale = albedo * (1.0 - metallic);
    float3 combinedRough = rough.diffuse * diffuseScale + rough.specular;
    float3 combinedTrue = trueBrdf.diffuse * diffuseScale + trueBrdf.specular;
    combinedRough = clamp(combinedRough, 1e-4, 1e4);
    combinedTrue = clamp(combinedTrue, 0.0, 1e4);
    const float initWeight = saturate(restirGiLuminance(combinedTrue)
        / max(restirGiLuminance(combinedTrue + combinedRough), 1e-8));
    return initWeight * initWeight * initWeight;
}

/// 一个样本在**给定接收面**上的出射 radiance（= 规格 §3.4 的 `shade` 再乘 BRDF：
/// `incomingRadiance × brdfTimesNoL`）。target 与 final 共用它，只差"外面套不套 luminance"。
/// @param samplePos/sampleRadiance 样本的世界位置与**入射** radiance
/// @param storedNormal 样本存储法向（天空 = −dir，见 `restirGiSkyDir`）
/// @param sky 该样本是不是天空方向（元数据图 `.z`）
/// @param receiverPos/receiverNormal/receiverViewDir **要算的那个回答面**：当前像素、历史像素、
///        邻居像素都算 —— 这正是 B′ 相对旧方案 A 的全部好处（A 只能算当前面）
float3 restirGiBrdfReflectedRadiance(float3 samplePos, float3 sampleRadiance, float3 storedNormal,
    bool sky, float3 receiverPos, float3 receiverNormal, float3 receiverViewDir,
    RestirGiMaterial material)
{
    const float3 L = restirGiSampleDir(samplePos, storedNormal, sky, receiverPos);
    return sampleRadiance * restirGiBrdfTimesNoL(
        receiverNormal, receiverViewDir, L, material);
}

/// 一个 GI reservoir。字段语义 = 规格 §2.1 的 GI reservoir 表，
/// **逐字相同**（B′ 起 `radiance` 也回到裸入射 radiance，本链没有字段差异）。
struct RestirGiReservoir
{
    float3 position;  ///< 次级表面命中点（RT 原点空间）。第 1 段的着色**不读它**，为第 2 段存。
    float3 normal;    ///< 次级表面世界法向（已翻向射线来向）。同上，第 1 段不读。
    float3 radiance;  ///< **裸入射辐亮度 L**（🔴 不乘任何 pdf / 余弦因子）。final shading 读它。
    float  weightSum; ///< Finalize 后 = 逆 PDF 意义上的权重（"reservoir weight"）。
    uint   M;         ///< 参与合并的候选数（第 1 段恒 = K，天空像素 = 0）。
    uint   age;       ///< 选中样本存活帧数。第 1 段恒写 0；第 2 段 temporal 每接受一次历史
                      ///   `++age`，超过 `maxReservoirAge` 时丢历史（`restir_temporal.comp.slang`）。
                      ///   🔴 **boiling filter 不读它**：GI 版权重 = `lum(radiance)·weightSum`。
};

/// 空 reservoir（M = 0 = 无效）。天空像素写这一份，`restir_resolve` 按 M == 0 判并写零。
RestirGiReservoir restirGiEmpty()
{
    RestirGiReservoir r;
    r.position = float3(0.0, 0.0, 0.0);
    r.normal = float3(0.0, 0.0, 0.0);
    r.radiance = float3(0.0, 0.0, 0.0);
    r.weightSum = 0.0;
    r.M = 0u;
    r.age = 0u;
    return r;
}

/// 由**一个**候选建 reservoir（= 规格 §3.1 的 Make 步）。
/// @param radiance **裸入射辐亮度 L**（调用方**不许**预乘任何东西，本函数也不做任何单位换算）
/// @param pdf      **真立体角采样密度 p = cosθ/π**（sr⁻¹）。调用方必须走
///                 `rtgi_units::cosToSolidAnglePdf`，🔴 不许传无量纲的 `cosθ` —— 那样
///                 `weightSum` 就少了 sr 这一半量纲，而 `restirGiJacobian` 是按 sr⁻¹
///                 密度推的测度比（推导 → 文件头「为什么密度必须是真立体角密度」那条）。
///                 ≤ 0 的候选**权重记 0**（= 不参与选择、不贡献），按规格 §7 的退化规定
///                 `weightSum = pdf > 0 ? 1/pdf : 0` —— 它同时是 1/0 = inf 的护栏。
/// 🔴 `radiance` 与 `pdf` 是**两个独立入参**，正是 B′ 的形态：radiance 是样本的属性、
/// pdf 是"这个样本怎么抽出来的"。旧写法在这里传 `L·pdf`，于是同一个 q 被写进两个字段，
/// 换接收面时必须改写 radiance（文件头「单位契约」推论 ②）。
RestirGiReservoir restirGiMake(float3 position, float3 normal, float3 radiance, float pdf)
{
    RestirGiReservoir r = restirGiEmpty();
    r.position = position;
    r.normal = normal;
    r.radiance = radiance;
    r.weightSum = pdf > 0.0 ? 1.0 / pdf : 0.0;
    r.M = 1u;
    r.age = 0u;
    return r;
}

/// 把 `incoming` 合并进 `reservoir`（规格 §1.2 的 combine / §3.1 的合并步）。
///
/// 与规格同一条前提：`incoming` 是**未归一化**的初始 reservoir（第 1 段只有初始候选，
/// weightSum = 1/p、M = 1 ⟹ `risWeight = targetPdf/p`，正是 RIS 的 w·t）。第 2 段传进来的
/// 会是已 Finalize 的邻居 reservoir，那时 `weightSum · M` 恰好把归一化**还原**回 Σ(g/p)，
/// 同一个式子两种场合都对 —— 这就是规格里 `M` 也乘进去的原因，不是笔误。
/// @param random    ∈ [0,1) 的确定性随机数（调用点从整数哈希来，**不吃 GPU 随机数设备**）
/// @param targetPdf 该候选在**当前接收面**上的目标 PDF = `luminance(L) · p(receiver)`，
///                  p 是**真立体角密度** cosθ/π
///                  （现算入口 = 下面的 `restirGiTargetPdf`，🔴 不许再写 `luminance(radiance)`——
///                   B′ 的 radiance 里没有 p，那样算出来的 target 与接收面无关，
///                   时间/空间复用会退化成"谁亮选谁"而**不看朝向**）
/// @return true = 本次换成了 incoming 的样本
bool restirGiCombine(inout RestirGiReservoir reservoir, const RestirGiReservoir incoming,
    float random, float targetPdf)
{
    const float risWeight = targetPdf * incoming.weightSum * float(incoming.M);
    reservoir.M += incoming.M;
    reservoir.weightSum += risWeight;
    // 🔴 选中判据必须**随机**：(★) 的色度无偏性依赖「选中概率 ∝ risWeight」。
    // 判据写成 `random * weightSum <= risWeight`（乘完再比）而不是 `random <= risWeight/weightSum`：
    // 后者在 weightSum 很小时会把比值放大过 1，前者不会 —— 与规格 §1.2 的比较符口径逐字同形。
    const bool selected = (random * reservoir.weightSum <= risWeight);
    if (selected)
    {
        reservoir.position = incoming.position;
        reservoir.normal = incoming.normal;
        reservoir.radiance = incoming.radiance;
        reservoir.age = incoming.age;
    }
    return selected;
}

/// 流式合并结束后的归一化（规格 §1.2 的 finalize / §3.1 的 Finalize 步；**basic** 归一化，
/// 不做 bias correction）。
///
/// `normalizationNumerator = 1`、`normalizationDenominator = selectedTargetPdf · M`
/// （规格 §3.2 里关掉 bias correction 的那条式子：`weightSum = weightSum / (t̂ · M)`）。
/// 分母为 0（K 个候选全黑 / 全切向）时把 weightSum 归 0 而不是产出 inf/NaN：
/// 那 ⟹ L = radiance·0 = 0，与"这一像素没有任何贡献"逐位一致。
void restirGiFinalize(inout RestirGiReservoir reservoir, float selectedTargetPdf)
{
    const float denominator = selectedTargetPdf * float(reservoir.M);
    reservoir.weightSum = (denominator == 0.0) ? 0.0
        : (reservoir.weightSum * 1.0) / denominator;
}

/// 带**基本偏差修正**的归一化（规格 §3.2 的 basic bias correction 归一化）。
/// 与上面那条的关系：`restirGiFinalize(r, t̂)` ⟺ `numerator = 1`、`denominator = t̂·M`。
/// 第 2 段用它把「被选样本在**历史接收面**上的 target PDF」折进归一化常数（`pi` / `piSum`），
/// 算式与"为什么静态机位下它与上面那条逐位相同"的推导在 `restir_temporal.comp.slang` 文件头。
/// 分母为 0 的处理同上（归 0，不产 inf/NaN）。
void restirGiFinalizeBiasCorrected(inout RestirGiReservoir reservoir, float numerator,
    float denominator)
{
    reservoir.weightSum = (denominator == 0.0) ? 0.0
        : (reservoir.weightSum * numerator) / denominator;
}

/// final shading 的**被选中样本那一项**（= 规格 §3.4 的 `shade(r) = r.radiance · r.weightSum`）。
///
/// 🔴 **返回值既不是入射 L、也不是出射 radiance**，它就是规格 §3.4 的
/// `reservoir.radiance * reservoir.weightSum`（"逆 PDF 加权后的入射 radiance"）。
/// 2026-11-11 这一刀起，本链的 final 口径与规格一致：出射 radiance =
/// `BRDF̂ · 本函数 · visibility`，其中
///  · **BRDF 那一乘**在 `restirGiFinalReflectedRadiance`（本文件，与 target 共用
///    `restirGiBrdfTimesNoL` ⟹ 选择密度与被估函数结构上不可能分叉）；
///  · **visibility 那一乘**在调用点 `restir_resolve`（BRDF 对 radiance 线性，先乘后乘等价；
///    规格 §3.4 写成先乘 radiance）。
/// 调用点才有 P/N/V 与材质，所以这两乘都不在本函数里——本函数没有接收面入参，硬塞一个进去
/// 就是把"reservoir 的代数"和"像素的几何"重新焊在一起，而拆开正是 B′ 的目的。
float3 restirGiShade(const RestirGiReservoir reservoir)
{
    return reservoir.radiance * reservoir.weightSum;
}

/// final shading 的**拆分形态**（规格 §3.4 的两半各自乘入射 radiance）：
/// `diffuse` = `NdotL/π · radiance`（不含 albedo），`specular` = `GGX·NdotL · radiance`
/// （含 F0）。真 NRD 的 diffuse/specular 两路信号与 demodulation 都从这里取；
/// 合并口径仍是上面的 `restirGiFinalReflectedRadiance`，两者共用同一条
/// `restirGiSampleDir` / `restirGiBrdfSplit`，不会分叉。
RestirGiBrdfSplit restirGiFinalReflectedSplit(const RestirGiReservoir reservoir, float visibility,
    bool sky, float3 receiverPos, float3 receiverNormal, float3 receiverViewDir,
    RestirGiMaterial material)
{
    const float3 radiance = restirGiShade(reservoir) * visibility;
    const float3 L = restirGiSampleDir(reservoir.position, reservoir.normal, sky, receiverPos);
    RestirGiBrdfSplit split = restirGiBrdfSplit(receiverNormal, receiverViewDir, L, material);
    split.diffuse *= radiance;
    split.specular *= radiance;
    return split;
}

/// final shading 的**出射 radiance**（= 规格 §3.4 里
/// `diffuse = brdf.demodulatedDiffuse · radiance` + `specular = brdf.specular · radiance`
/// 合并成一条：`BRDF·NoL · radiance`）。
///
/// 🔴 它与 `restirGiTargetPdf` 吃的是**同一条** `restirGiBrdfReflectedRadiance`，
/// 只差外面套不套 `luminance`：target 要的是标量重要性，final 要的是那个 float3 本身。
/// 两侧共用一条 = "选择用的 BRDF"与"着色用的 BRDF"在结构上不可能写成两个数
/// （分开的失效形态是"画面看着更干净了，而方差收益全丢"，数值判据不响）。
/// @param reservoir 已 Finalize 的那一份（`radiance` = 裸入射 L）
/// @param visibility 被选样本的可见性（0/1 或分数）。🔴 乘在 **radiance** 上而不是乘在结果上：
///        BRDF 对 radiance 线性，两者逐式等价，而规格 §3.4 写的是 `radiance *= visibility`，
///        照它写免得将来对账时多一处差异。
/// @param sky 被选样本是不是天空方向（元数据图 `.z`，🔴 由调用点给，不许从 normal/position
///        反推 —— 那是第二个真相源，见「第 4 张图 = reservoir 的元数据图」那条字段契约）
/// @param receiverPos/receiverNormal/receiverViewDir **当前着色像素**的接收面
///        （不是历史/邻居那个面 —— 出射 radiance 是"从我这个方向看出去有多亮"）
float3 restirGiFinalReflectedRadiance(const RestirGiReservoir reservoir, float visibility, bool sky,
    float3 receiverPos, float3 receiverNormal, float3 receiverViewDir, RestirGiMaterial material)
{
    return restirGiBrdfReflectedRadiance(reservoir.position,
        restirGiShade(reservoir) * visibility, reservoir.normal, sky,
        receiverPos, receiverNormal, receiverViewDir, material);
}

// ── 存储契约（三张半分辨率 RGBA32F，通道号唯一真相源）────────────────────────────────────
//
// 🔴 **为什么是 storage image 而不是 structured buffer**（这是被机器逼出来的选择，不是偏好）：
// `render_graph_compute.cppm` 的 `precheckComputeOutputs` 要求**图内**每条 compute pass 至少写
// 一张 image —— "buffer-only production is off-graph work"（`ddgi_relocate` 正因为只写 buffer
// 而进不了图）。reservoir 若走 structured buffer，`restir_init` 就没有任何 image 输出 ⟹ 它
// 根本不能是图内 pass，也就拿不到图的 barrier / 位置 / 校验，而本刀要的就是"替换图里那三条"。
// 三张 RGBA32F 正好装下 12 个 float，不需要打包位运算，也不需要新引一套 buffer 附件。
//
// 🔴 **M / age 存成 float 而不是 `asfloat` 位模式**：两者都是小非负整数，float32 在 [0, 2^24]
// 内精确可表示，`float→uint` 走 `round` 还原。位模式会把 M=1 读成 1.4e-45 那一类"看着像
// 另一个量"的值，而通道错了不报错。
//
//   img0 = ( position.xyz , weightSum )
//   img1 = ( normal.xyz   , M         )
//   img2 = ( radiance.xyz , age       )

float4 restirGiPack0(const RestirGiReservoir r)
{
    return float4(r.position, r.weightSum);
}

float4 restirGiPack1(const RestirGiReservoir r)
{
    return float4(r.normal, float(r.M));
}

float4 restirGiPack2(const RestirGiReservoir r)
{
    return float4(r.radiance, float(r.age));
}

/// 三张图 → reservoir（读式唯一入口；两条 pass 都不许自己 .xyz/.w）。
RestirGiReservoir restirGiUnpack(float4 i0, float4 i1, float4 i2)
{
    RestirGiReservoir r;
    r.position = i0.xyz;
    r.weightSum = i0.w;
    r.normal = i1.xyz;
    r.M = uint(round(i1.w));
    r.radiance = i2.xyz;
    r.age = uint(round(i2.w));
    return r;
}

/// reservoir 是否有效（规格 §2.1：`M = 0` 即无效，`M != 0` 即有效）。
bool restirGiIsValid(const RestirGiReservoir r)
{
    return r.M != 0u;
}

// ── 第 2.5 段：**primary 接收面**的三张半分辨率图（上一帧 G-buffer 的原料）─────────────────
//
// ## 为什么需要它（一句话：第 2 段的表面匹配结构上看不见相机动了）
//
// 规格 §3.2 的 temporal resampling 要拿"上一帧那个屏幕位置是什么表面"与当前表面比。本仓此前**没有**
// 上一帧 G-buffer，只能拿**当前** G-buffer 在重投影像素处近似 ⟹ 静止场景下那两个 3D 点本来就是
// **同一块表面的两个点**，距离只有视差量级 ⟹ 判据永远通过（实测接受率 100%、M 钉上限、
// 切机位后也不拒），而 Jacobian 的旧接收面因此是**错的那个点** ⟹ `J·qr ≠ 1` 的偏置以
// `M_H/(K+M_H) = 83%` 的权重压进来（推拉瞬态 18.0 vs 现有 EMA 链 4.16；把历史权重归 0 后
// 同一条代码降到 2.95）。读数与推导 → `restir_temporal.comp.slang` 文件头。
//
// ## 通道契约（唯一真相源就是下面这一份）
//
//   surface0 = ( position.xyz , viewDepth )   viewDepth = **view-space z（= clip.w）**，天空写 0
//   surface1 = ( normal.xyz   , valid     )   valid = 1 非天空 / 0 天空
//   surface2 = ( albedo.rgb   , packedMetalRough )  材质；无效表面写 `-1.0` 哨兵
//
// 🔴 **`.w` 为什么存 view-space z 而不是深度缓冲值**：表面匹配要的是**线性视深**（规格 §2.3
// 的 `clipPos.w`）。深度缓冲值是 NDC 非线性量，两帧不能直接比；
// 而 `sceneViewDepth(P)` 与 `prevViewProj * P` 的 `.w` 同测度，temporal 的期望上一帧视深
// 直接取后者即可（见 `restirGiIsValidNeighbor`）。`viewDepth > 0` 同时兼作"有没有表面"的判据。
// 三张图的 `.w` 都存一份 valid 语义（surface0 用 viewDepth > 0、surface2 用 `>= 0` 表达），
// 是为了让**任一张单独**都能判有效——commit blit 是三条独立的拷贝，没有"要么都新要么都旧"
// 的原子性。有效性判据 = 三个条件**一起**成立（见 `restirGiUnpackSurface`）。
//
// ## 为什么 surface2 的 `.w` 是 12-bit + 12-bit 打包，而不是 metallic/roughness 各占一张图
//
// 材质相似判据（规格 §2.8）需要上一帧的 metallic 与 roughness，而这两枚
// 各只有 [0,1] 的精度需求。把它们各用 16-bit 拼进一个 32-bit 整数再塞进 float32 会**丢低位**
// （2^32 > 2^24，float32 只有 24 位尾数）；12+12 = 24 位，最大 `0xFFFFFF = 16777215 < 2^24`
// ⟹ float32 能**精确**表示每一个组合。量化步长 = 1/4095 ≈ 2.4e-4，远低于材质相似的两枚阈值
// （roughness 相对差 0.5、reflectivity/albedo 亮度差 0.25），而 `temporalP` 的 GGX 对这一
// 量级的 roughness 扰动不敏感。**不要**改成 16+16。
//
// ## 与 reservoir 的**同生同死但不同批**
//
// 它们是 init 的第 5/6/7 张输出、走自己的一对（现在是一组三条）history 附件与 commit blit。
// ⚠ 不要图省事把 position/normal/材质塞进 reservoir 的空闲通道：reservoir 的三张图 `.xyz`/`.w`
//   全部有主（position/weightSum、normal/M、radiance/age），而这里的 normal 是**primary 接收面**
//   的法向，reservoir 的 `.normal` 是**次级样本表面**的法向 —— 同名不同物，混在一行注释里
//   迟早有人拿错。
struct RestirGiSurface
{
    float3 pos;        ///< 世界位置（与 `worldFromDepth` 同一个空间）
    float3 nrm;        ///< 世界法向（与 `octDecode(gbuffer_normal)` 同一个空间）
    RestirGiMaterial material;  ///< 该接收面的材质（albedo + metallic + roughness；天空为零）
    float  viewDepth;  ///< 线性视深 length(P − eyePos)；0 = 无表面
    bool   valid;
};

/// 空表面（天空 / 越界）。
RestirGiSurface restirGiEmptySurface()
{
    RestirGiSurface s;
    s.pos = float3(0.0, 0.0, 0.0);
    s.nrm = float3(0.0, 0.0, 0.0);
    s.material = restirGiMakeMaterial(float3(0.0, 0.0, 0.0), 0.0, 0.0);
    s.viewDepth = 0.0;
    s.valid = false;
    return s;
}

/// metallic / roughness 的 12+12 bit 打包（写进 surface2 的 `.w`）。理由 → 上面通道契约那一段。
/// 🔴 12-bit 而不是两个 16-bit：32-bit 整数超过 2^24，塞进 float32 会丢低位。
float restirGiPackMetalRough(float metallic, float roughness)
{
    const uint m = uint(round(saturate(metallic) * 4095.0));
    const uint r = uint(round(saturate(roughness) * 4095.0));
    return float((m << 12) | r);
}

/// 12+12 bit 解包（只对有效表面调用；`packed < 0` 是哨兵，由 `restirGiUnpackSurface` 先判掉）。
/// 返回的是**量化后的原值**，不在这里钳 roughness 下限——那一条只在 `restirGiMakeMaterial`。
void restirGiUnpackMetalRough(float packed, out float metallic, out float roughness)
{
    const uint bits = uint(packed);
    metallic = float(bits >> 12) / 4095.0;
    roughness = float(bits & 0xFFFu) / 4095.0;
}

/// surface0/1 的打包（写者只有 `restir_init` 一处）。
float4 restirGiPackSurface0(const RestirGiSurface s)
{
    return float4(s.pos, s.valid ? s.viewDepth : 0.0);
}

float4 restirGiPackSurface1(const RestirGiSurface s)
{
    return float4(s.nrm, s.valid ? 1.0 : 0.0);
}

/// 第三张：材质。无效表面写 `-1.0` 哨兵（`.w < 0` 是有效性判据的一半）。
float4 restirGiPackSurface2(const RestirGiSurface s)
{
    if (!s.valid)
        return float4(0.0, 0.0, 0.0, -1.0);
    return float4(s.material.albedo,
        restirGiPackMetalRough(s.material.metallic, s.material.roughness));
}

/// 三张图 → 表面（读式唯一入口；init 与 temporal 都不许自己 .xyz/.w）。
/// 🔴 有效性取**三条**判据的与：viewDepth > 0、normal 的 valid != 0、材质哨兵 >= 0。三张图由
/// 三条独立 blit 提交，换代那一帧可能一张新一张旧，任一判据不过就当没有表面（宁可少一条历史，
/// 不要一条半新半旧的）。
RestirGiSurface restirGiUnpackSurface(float4 p, float4 n, float4 m)
{
    RestirGiSurface s;
    s.pos = p.xyz;
    s.nrm = n.xyz;
    s.viewDepth = p.w;
    s.valid = p.w > 0.0 && n.w > 0.5 && m.w >= 0.0;
    if (s.valid)
    {
        float metallic = 0.0;
        float roughness = 0.0;
        restirGiUnpackMetalRough(m.w, metallic, roughness);
        s.material = restirGiMakeMaterial(m.xyz, metallic, roughness);
    }
    else
    {
        s.material = restirGiMakeMaterial(float3(0.0, 0.0, 0.0), 0.0, 0.0);
    }
    return s;
}

// ── 第 2 段：temporal resampling 的三件代数 ─────────────────────────────────────────────
//
// 🔴 **单位推导（读这段再读代码；与文件头「单位契约」连读）**
//
// 记样本 s（次级表面点或天空方向）、接收面 r（法向 N_r）。本链的采样密度是**真立体角密度**
// `p_r(s) = cosToSolidAnglePdf(max(0, N_r · dir(s,r))) = max(0, N_r · dir(s,r)) / π`（sr⁻¹）。
// 规格 §3.1 里 Make 收的 `overall_PDF` 也是 `dot(dir,normal)/π`，**同一个测度**，
// 而 §3.2 的 target `t = lum(radiance · brdfTimesNoL)` 与本链 2026-11-11 起**逐字同形**
// （`restirGiTargetPdf`）—— 所以规格的 `weightSum *= jacobian` 在这里逐字成立，不是看起来像而已。
//
//   fresh：`weightSum = 1/p`、`M = 1` ⟹ `risWeight = t/p = lum(BRDF·L·cos)·π/cos`
//   历史（已 Finalize）：`weightSum_H = Σ(t_i/p_i) / (t̂_old·M_H)`
//   合并：`risWeight_H = t_new · (weightSum_H·J) · M_H`
//
// 其中 `t_new = lum(BRDF_cur · L(ŝ) · cos_cur)` —— 🔴 **只读样本自己存的裸 L 与当前接收面**，
// 没有任何"把 radiance 换算到新接收面"的步骤（`radiance` 是样本的属性，不是接收面的属性）。
// 而 `t_new/t̂_old` 那个比值**并没有消失**，它换了个载体：分母 `t̂_old` 已经烘在 `weightSum_H`
// 里（那条除的就是它），分子 `t_new` 由当前接收面现算。
// （旧写法把 q 折进 radiance，于是必须显式改写 `f_new = f_old·q_new/q_old`，并因此要跨帧存
//  q_old、要给掠射的 q_old 加数值下限。B′ 把这三样一起删了。）
//
// ⚠ **2026-11-11 之前这一段写的是**「`risWeight = t/p = lum(L)` ← 与接收面无关」与
// 「代进 `t = p·lum(L)` 得 `risWeight_H = M_H·mean_H(lum L)·J·(p_new/p_old)`」。
// 那两条**随 target 换口径一起作废**：target 里不再有 p，`t/p` 不再等于 `lum(L)`，
// `risWeight` 也不再与接收面无关（它现在**该**依赖接收面 —— 那正是 BRDF 进选择的意义）。
// 于是下面那两条"静态机位精确保持均值"的推论也要重新表述：
//
// 记 `w_i = t_i/p_i = lum(BRDF_i·L_i·cos_i)·π/cos_i`（fresh 项的 risWeight），则
// `risWeight_H = M_H · mean_H(w) · J · (t_new/t̂_old)`。两条推论，
// 都在 `tests/test_restir_gi.cppm` 里钉成了断言：
//
//  ① **静态机位 ⟹ J = 1 且 t_new = t̂_old**（同一个接收面、同一个材质）
//    ⟹ `risWeight_H = M_H·mean_H(w)`，与 fresh 项 **同形** ⟹ temporal 合并**精确保持
//      `mean(w)` 这个量**（常数天空 / 常数 baseColor / 变亮度三种输入都验）。
//     ⚠ 保持的是 `mean_i(t_i/p_i)`，**不再是** `mean_i lum(L_i)` —— 后者随 target 换口径
//       一起作废（旧 B′ 的 `t = lum(L)·p` 才让它俩相等）。静态判据的机器形式因此换了式子，
//       但它"没有把复用做成又一层平均"的论证一字不改。
//  ② 常数辐射 + 常数材质下，均值保持 ⟺ **`J · (t_new/t̂_old) = 1`**。⟹ 这两个因子是
//     **乘在一起**的一对，不是重复修正。它们**分别**住在两处：J 乘在 `weightSum` 上、
//     `t_new/t̂_old` 由"target 在哪个面上算"与"历史 weightSum 被哪个 t̂ 归一化过"自动给出
//      —— 少算一个因子就偏一个因子。
//     ⚠ 反过来：一般运动下 `J·(t_new/t̂_old) ≠ 1`，此时**算法本身就是有偏的**（ReSTIR GI
//     论文原话，bias correction 就是为它存在的）。本段照规格 §3.2 + 开 basic bias correction，
//     **不**为了让静态判据在运动下也绿而改公式；运动下的真实表现由推拉协议读数说话。
//     ⚠ 而 `J` 与 `p` 是**同一个测度口径的两半**：J 是 sr 测度比、p 是 sr⁻¹ 密度，
//       把 p 退回无量纲的 `cos` 不会让 ① 变红（静态机位两边都是 1），它坏的是**一般运动/
//       一般邻居**下那个乘积的量纲对账，以及（本刀起）绝对能量本身
//       （文件头「为什么密度必须是真立体角密度」）。
//
// 出处：规格 §3.2（Jacobian 的定义与 `ValidateJacobian` 判据）与 §2.9（射线）。下面三个函数
// 是那两节的可执行落点。

/// 接收面空间改变时的**立体角测度比**（规格 §3.2 的 Jacobian 定义）。
///
/// `J = [cos_new/d²_new] / [cos_orig/d²_orig]`，其中 cos 是**样本表面法向**与"样本→接收面"
/// 方向夹角的 clamp，d 是样本到接收面的距离。`cos/d²` 正是"接收面处每单位样本面积张的立体角"
/// ⟹ J = 两个接收面各自的立体角测度之比 = 把"按旧接收面的方向密度采样"换成"按新接收面"
/// 所需的测度修正（文件头推论 ② 的那一半）。
///
/// 🔴 **J 与 `cosToSolidAnglePdf` 是同一个测度口径的两半**：J 无量纲、把"每 sr"从一个接收面
/// 换算到另一个，而 `weightSum = 1/p` 必须**带 sr**这个乘法才成立。p 取无量纲 `cos` 时，
/// 这一乘就失去承接者（文件头「为什么密度必须是真立体角密度」那条是这件事的唯一论述处）。
///
/// @param currentPrimaryPos 当前帧主表面点（新接收面）
/// @param prevPrimaryPos    上一帧主表面点（旧接收面）。🔴 第 2.5 段起它**读自上一帧 G-buffer
///                          历史**（`restir_temporal.comp.slang::historySurfaceAt`），不再是
///                          "当前 G-buffer 在重投影像素处"那个近似 —— 后者让 J 拿到的是同一块
///                          表面的另一个点，`J·pr ≠ 1` 的偏置以 83% 权重压进来（读数留档
///                          → 那份文件头）。
/// @param samplePos         reservoir 里的次级表面点
/// @param sampleNormal      次级表面法向（天空样本存的是 `-dir`，见 `restirGiSkyDir`）
/// @return 测度比；**退化（分母 ≤ 0 / 结果 NaN 或 Inf）时返回 0**，与
///         规格 §3.2「J 非有限 ⟹ J = 0」同形。
///         🔴 这里**不**返回 1：返回 1 = "测度比没有定义"被读成"测度比是 1"，于是那条样本
///         带着**旧接收面的** `weightSum` 原封不动进当前像素 —— 而当前像素把它当成"按我的
///         密度抽出来的"，偏置直接进均值（旧版就是这么写的，读数见 `docs/restir_standard_adoption.md`）。
///         返回 0 会被下面的 `restirGiValidateJacobian`（阈值 `j < 1/10`）**丢弃**，
///         也就是"这条历史/邻居不可用"—— 那是退化时唯一诚实的答案：宁可少一条复用，
///         不要一条测度算不出来的复用。
float restirGiJacobian(float3 currentPrimaryPos, float3 prevPrimaryPos, float3 samplePos,
    float3 sampleNormal)
{
    // 逐接收面：cos(样本法向, 样本→接收面) 与 距离²。
    const float3 toCur = currentPrimaryPos - samplePos;
    const float3 toPrev = prevPrimaryPos - samplePos;
    const float dCur2 = max(dot(toCur, toCur), 1e-8);
    const float dPrev2 = max(dot(toPrev, toPrev), 1e-8);
    const float cosCur = saturate(dot(sampleNormal, toCur * rsqrt(dCur2)));
    const float cosPrev = saturate(dot(sampleNormal, toPrev * rsqrt(dPrev2)));
    const float numerator = cosCur * dPrev2;
    const float denominator = cosPrev * dCur2;
    // 旧接收面恰在样本切向（cosPrev = 0）：测度比没有定义 ⟹ 0 = 交给 validate 丢弃（见 @return）。
    if (denominator <= 0.0)
        return 0.0;
    const float j = numerator / denominator;
    // NaN/Inf 护栏同一条：给 0 而不是给 1（d² 已 clamp，但 cos 可能同为 0 ⟹ 0/0 = NaN）。
    return isfinite(j) ? j : 0.0;
}

/// Jacobian 合法性判据 + 钳制（规格 §3.2 的 `ValidateJacobian`）。
/// @return false = 两个接收面的立体角差得太远，**丢弃这条历史**（不钳：钳了就是把一个
///         可能来自完全不同表面的样本硬接进来，那是鬼影的直接来源）
/// @param j 就地钳到 [1/3, 3]（丢弃阈值 ±10 比钳制范围宽，留出"方向对但幅度大"的余量）
/// 🔴 下界 `j < 1/10` 同时就是 `restirGiJacobian` 退化时那个 **0** 的丢弃判据 —— 两条
/// 函数是**一对**（算 + 判），改任何一边的退化语义必须同时看另一边。
bool restirGiValidateJacobian(inout float j)
{
    if (j > 10.0 || j < 1.0 / 10.0)
        return false;
    j = clamp(j, 1.0 / 3.0, 3.0);
    return true;
}

/// 天空样本的**精确**方向。
///
/// 🔴 天空样本的 `position = P + dir·tMax` 是一个"足够远"的假点，**不是**表面点：
///  ① 拿 `normalize(position − P_new)` 当方向 = 用有限距离近似无穷远，相机一动就偏，
///     且 tMax=1000 米在本场景（scale 0.01）里是"几乎整个 BVH"的量级，偏差不可忽略；
///  ② 可见性射线打到那个假点会**穿过整条场景**，把本来可见的天空样本判成遮挡。
/// 而 init 给天空样本存的 `normal = −dir`（`restir_init.comp.slang` 的 miss 分支），
/// ⟹ 方向可以**逐字还原**：`dir = −normal`。距离则取 tMax（= 与 init 同一个远界）。
/// 这就是第 4 张图 `.z` 存 sky flag 的全部理由。
float3 restirGiSkyDir(float3 storedNormal)
{
    return -storedNormal;
}

/// 一个样本在**给定接收面**上的**入射方向**（全链唯一的方向判点）。
///
/// 🔴 天空样本的 `position` 是 `P + dir·tMax` 这个**假点**，拿它算
/// `normalize(position − P_new)` 是有限距离近似，相机一动就偏（`restirGiSkyDir` 那条写了偏在
/// 哪）。`sky = true` 时方向逐字还原自存储法向。
/// 这条函数是「方向」这一件事的**唯一**出口：余弦（`restirGiSamplePdf`）、target
/// （`restirGiTargetPdf`）、final（`restirGiBrdfReflectedRadiance`）三条都从它取方向，
/// 于是"哪一侧把天空样本当成了有限距离的点"这种错在结构上写不出来。
/// @param samplePos 样本的世界位置（天空时不参与方向计算，方向来自存储法向）
/// @param storedNormal reservoir 里的 normal（天空 = −dir，几何 = 命中面法向）
/// @param sky 该样本是不是天空方向（元数据图 `.z`）
float3 restirGiSampleDir(float3 samplePos, float3 storedNormal, bool sky, float3 primaryPos)
{
    return sky ? restirGiSkyDir(storedNormal)
               : normalize(samplePos - primaryPos);
}

/// 一个样本在**给定接收面**上的**余弦因子** `cosθ = max(0, dot(N, dir))`（无量纲，∈ [0,1]）。
///
/// 🔴 **生产链上已无调用点（2026-11-11 标准 BRDF target 那一刀之后）。** 唯一消费者 =
/// 设备端代数对拍的 `op14`（`tests/shaders/restir_gi_algebra.comp.slang`），它拿这条钉
/// "天空样本的方向必须还原自存储法向、而不是拿 tMax 假点做 normalize"——那个行为只有
/// `restirGiSampleDir` 一个出口，而本函数是它最薄的可断言包装。
/// 旧的两个调用点各自换了归宿：target 改吃 `restirGiBrdfReflectedRadiance`（它自己调
/// `restirGiSampleDir`），而 `resolve` 的 `p̂` 那一乘**整个删除**（final 改出射 radiance）。
/// ⚠ 所以**别把下面那句"要密度请再套 `cosToSolidAnglePdf`"读成"链上有人这么写"** ——
/// 那是这条口径的**定义**，不是现状；链上现在唯一算密度的地方是 `restir_init` 写
/// `weightSum` 那一处（它吃的是**射线方向**，不是这里反推的存储方向）。
/// 保留而不删的理由：它是「方向」与「测度」分家这条契约**唯一还在被机器检查的落点**；
/// 删了它，op14 就只能直接吃 `restirGiSampleDir`，而那条用例想钉的恰好是
/// "余弦 ≠ 密度"这一层包装没被写回成一个数。
///
/// 🔴 方向本体在 `restirGiSampleDir`（本函数只是它的一次点积）。
/// @param samplePos 样本的世界位置（天空时不参与方向计算，方向来自存储法向）
/// @param storedNormal reservoir 里的 normal（天空 = −dir，几何 = 命中面法向）
/// @param sky 该样本是不是天空方向（元数据图 `.z`）
/// @return **余弦因子** cosθ（不是密度）。要密度请再套 `cosToSolidAnglePdf`。
float restirGiSamplePdf(float3 samplePos, float3 storedNormal, bool sky, float3 primaryPos,
    float3 primaryNormal)
{
    return max(dot(primaryNormal, restirGiSampleDir(samplePos, storedNormal, sky, primaryPos)),
        0.0);
}

/// 一个样本在**给定接收面**上的目标 PDF
/// `t = luminance(BRDF · L · cosθ)`（= 规格 §3.1 的 `t` 定义）。
///
/// 🔴 **target 现算入口，全链唯一**。`radiance` 存裸 L 之后，"这个样本在这个面上有多重要"
/// 这件事只能在这里问 —— 一旦有人图省事改写回 `luminance(radiance)`（旧 B′ 的
/// `lum(L)·cos/π`，或更旧的 A 写法），target 就与**材质**无关，金属/粗糙/暗墙亮墙在
/// 重采样眼里一模一样，而画面照动、不崩、不 VVL 响。这条函数存在的意义就是把那个问法变成
/// **唯一可写的写法**。
///
/// 🔴 **target 里不再出现采样密度 `p`**（2026-11-11 这一刀改的）。旧 B′ 写的是
/// `lum(L)·cosToSolidAnglePdf(cos)`，那是"本链没有 BRDF"时的替身：它让 `Combine` 里
/// `risWeight = t/p = lum(L)`，p 整个消掉，于是**选择权重与接收面无关**（谁亮选哪个、
/// 只看余弦）。规格口径下 `risWeight = t/p = lum(BRDF·L·cos)·π/cos`，p 不消 ——
/// 这正是重要性采样该有的形状：被选概率 ∝ 被估函数（BRDF·L·cos），而不是 ∝ 亮度。
/// ⚠ 采样密度本身**照旧**是真立体角密度 `p = cos/π`（`restirGiMake` 的 `weightSum = 1/p`、
///   `restirGiJacobian` 的测度对账都靠它，见文件头「为什么密度必须是真立体角密度」）。
///   本刀删的是"target 顺手乘一个 p"，**不是** p 这个量。
/// @param samplePos    样本世界位置（天空时不参与方向，见 `restirGiSampleDir`）
/// @param sampleRadiance reservoir.radiance = **裸入射 L**
/// @param storedNormal 样本存储法向（天空 = −dir）
/// @param sky          样本是不是天空方向（元数据图 `.z`）
/// @param receiverPos/receiverNormal/receiverViewDir **要算 target 的那个接收面**：当前像素、
///                    历史像素、邻居像素都算
/// @param material     **该接收面**的材质（🔴 邻居/历史那条也要传**当前**接收面的材质 ——
///                    target 问的就是"这个样本对**我**有多重要"，传邻居的材质就是把邻居的
///                    重要性当自己的用，那是第二个偏置，规格 §3.2 同一条：target 吃的接收面
///                    就是当前表面）
float restirGiTargetPdf(float3 samplePos, float3 sampleRadiance, float3 storedNormal, bool sky,
    float3 receiverPos, float3 receiverNormal, float3 receiverViewDir, RestirGiMaterial material)
{
    return restirGiLuminance(restirGiBrdfReflectedRadiance(samplePos, sampleRadiance, storedNormal,
        sky, receiverPos, receiverNormal, receiverViewDir, material));
}

/// 相对差比较（规格 §3.2 的 `RelDiff`）：
/// `threshold <= 0` 时恒真（规格 §3.2：零/负阈值是"关掉这条判据"），
/// 否则 `|reference − candidate| <= threshold · max(reference, candidate)`。
/// 两个视深都是正数；无除法，所以 `depth = 0` 也不会炸（交给 `valid` 判据）。
bool restirGiCompareRelativeDifference(float reference, float candidate, float threshold)
{
    return (threshold <= 0.0)
        || abs(reference - candidate) <= threshold * max(reference, candidate);
}

/// 材质相似（规格 §2.8）：
/// ① roughness 走相对差（阈值 0.5）；
/// ② `specularF0` 的**亮度**绝对差 ≤ 0.25；
/// ③ `diffuseAlbedo` 的**亮度**绝对差 ≤ 0.25。
///
/// 🔴 两条彩色项比的是**亮度**，不是逐通道最大差：规格就是这么定义的，而逐通道近似会把
///    `{1,0,0}` 与 `{0,0,1}`（同亮度档的两种材质）判成不同材质 —— 设备端 op18 有一条
///    专门钉这个差别（旧的逐通道 0.1 近似会拒，规格判据会收）。
/// 阈值 → 上面三枚 `kRestirGiMaterial*Threshold`（出处 = 规格 §2.8）。
bool restirGiAreMaterialsSimilar(RestirGiMaterial a, RestirGiMaterial b)
{
    if (!restirGiCompareRelativeDifference(
            a.roughness, b.roughness, kRestirGiMaterialRoughnessThreshold))
        return false;
    if (abs(restirGiLuminance(restirGiSpecularF0(a))
            - restirGiLuminance(restirGiSpecularF0(b))) > kRestirGiMaterialReflectivityThreshold)
        return false;
    if (abs(restirGiLuminance(a.albedo) - restirGiLuminance(b.albedo))
        > kRestirGiMaterialAlbedoThreshold)
        return false;
    return true;
}

/// 表面匹配（规格 §3.2 的 `ValidNeighbor`：法向阈值 + **线性视深**相对差）。
///
/// 调用点给的两组 (normal, depth) 第 2.5 段起**确实来自两个不同帧**：`our*` = 当前帧本像素
/// （或同帧当前面），`their*` = 上一帧 G-buffer 在重投影像素处（或同帧邻居）。于是这一条
/// 就是**重投影遮挡校验**：去遮挡处上一帧那里是前面的遮挡物 ⟹ 视深差得远 ⟹ 拒。
///
/// ## 深度项的测度
///
/// `depth` 是 **view-space z**（`clip.w`，见 `scene.slang::sceneViewDepth`），不是径向距离。
/// 规格 §3.2 的期望值是 `currentLinearDepth + motion.z`；本仓没有 motion 向量，但
/// `prevViewProj * P` 的 `.w` 就是同一量（投影的 w 行 = 视深），所以调用点直接传它，
/// 不需要再合成 `motion.z`。spatial 两侧都是当前帧，直接各算一次 `sceneViewDepth`。
/// @param normalThreshold 法向点积下限（规格 §5.2 的默认 0.6）
/// @param depthThreshold  相对视深容差（规格 §5.2 的默认 0.1 = 10%）；`<= 0` 按规格恒真
bool restirGiIsValidNeighbor(float3 ourNormal, float3 theirNormal, float ourDepth, float theirDepth,
    float normalThreshold, float depthThreshold)
{
    return dot(ourNormal, theirNormal) >= normalThreshold
        && restirGiCompareRelativeDifference(ourDepth, theirDepth, depthThreshold);
}

/// 时域邻域搜索的偏移图案（规格 §3.2 的 `TemporalPattern`；语义等价，不含位技巧）。
///
/// 规格给的图案是：
/// ```
///  0 4 3
///  6 x 7
///  2 5 1
/// ```
/// 这里直接把它写成**显式表**：位技巧版本要读者自己展开 8 个值才知道它是不是那个图案，
/// 而表本身可逐字对照（AGENTS 项目哲学第 4 条：能写成"错了就看得见"的形态就别写成要推导的形态）。
/// ⚠ 表的**顺序**是判据的一部分：调用点用 `(startIdx + i) & 7` 轮转，图案的旋转对称性
///   （四角 + 四边中点）保证轮转后仍是同一圈，所以 startIdx 只改起点不改覆盖集。
int2 restirGiNeighborOffset(uint idx, int radius)
{
    //      0        1        2        3        4       5       6        7
    const int2 table[8] = {
        int2(-1, 1), int2(1, -1), int2(-1, -1), int2(1, 1),
        int2(0, 1), int2(0, -1), int2(-1, 0), int2(1, 0)};
    return table[idx & 7u] * radius;
}

// ── 第 3 段：**保守可见性射线**的线段本体（temporal 与 spatial 共用同一份语义）───────────────
//
// ## 为什么这段要从两条 pass 里提出来
//
// 「从接收面 P 看样本 s 可不可见」这件事，temporal（第 2 段）与 spatial（第 3 段）**必须**
// 是同一个判据，否则两条 pass 的接受率不可比、而 spatial 的全部论证（"同一条保守可见性，
// 只是邻居而非历史"）就不成立。两份各自实现的失效形态不是"某一处算错"，而是
// **两条 pass 对同一条样本给出相反的可见性** —— 画面照动、不崩、不 VVL 响。
//
// ## 为什么只提到"线段"而不是把整次 trace 提出来
//
// SPIR-V 里 `RaytracingAccelerationStructure` 与 `RayQuery` 都是不透明句柄，**不能**当函数
// 实参传（逻辑寻址下非法），所以"扣扳机"那三行必须留在各自 pass 里、各自绑自己的 TLAS。
// 而**真正会漂移的是判据不是扳机**：远界取多少、地板取多少、天空样本往哪儿打 ——
// 这三条全在下面这个纯函数里，它只吐一个 `RayDesc`。
//
// ## 三条判据（都是踩过的）
//
//  ① **天空样本走存储方向、远界取 tMax**：天空样本的 `position = P + dir·tMax` 是个
//    "足够远"的**假点**（`restirGiSkyDir` 那条写了它偏在哪）。拿它当射线终点 ⟹ 射线穿过
//    整条场景 ⟹ 本来可见的天空样本被判成遮挡 ⟹ 天空方向的样本永远复用不上。
//  ② **几何样本的 TMax 减一个地板**：命中"自己那块面"的边界面就白丢一条历史，
//    而漏掉一层薄遮挡的代价只是多留一条旧样本 —— 保守方向 = 宁可留，不可错杀。
//  ③ **退化区间返回 false**（样本几乎就在接收面上，没有可追的区间）：调用点把它读成
//    "可见"。写成"追一根 TMax < TMin 的射线"在 SPIR-V 里是未定义行为，不是"追不到"。
//
// @param tMin 自交地板（两条 pass 传同一个 1mm，见各自文件头）
// @param tMax 天空样本的远界（🔴 必须与 init 建那条样本时用的 tMax 同一个值，装配层给）
// @return false = 退化，没有可追的区间（调用点按可见处理）
bool restirGiSampleRay(float3 P, float3 samplePos, float3 storedNormal, bool sky,
    float tMin, float tMax, out RayDesc rd)
{
    rd.Origin = P;
    if (sky)
    {
        rd.Direction = restirGiSkyDir(storedNormal);
        rd.TMin = tMin;
        rd.TMax = tMax;
        return true;
    }
    const float3 to = samplePos - P;
    const float dist = length(to);
    if (dist <= tMin * 2.0)
    {
        rd.Direction = float3(0.0, 0.0, 0.0);
        rd.TMin = 0.0;
        rd.TMax = 0.0;
        return false;
    }
    rd.Direction = to / dist;
    rd.TMin = tMin;
    rd.TMax = dist - tMin * 2.0;
    return true;
}

// ── 候选集的**样本方差**（第 4 张图，`restir_variance`）─────────────────────────────────
//
// 🔴 **为什么它不住在 reservoir 里、也不塞进那三张图的某个通道**：
// 它是**估计量在这个像素上的不确定度**，不是被选中那个样本的属性 —— reservoir 的四个字段
// （position / normal / radiance / weightSum）描述的都是"那一个样本"，而方差描述的是"这一批
// 样本"。三张图的 .xyz 与 .w 全部有主（weightSum / M / age），抢任何一格都是把两个概念压进
// 一个 float；而 `age` 是第 2 段 temporal 的 `maxReservoirAge` 要读的，明确不能占。
// 单开一张图还有一条实打实的好处：reservoir 的三图布局对第 2 段保持**逐字不变**。
//
// 口径：逐通道样本方差 `var_c = 1/(K−1) · Σ_i (x_{i,c} − mean_c)²`，**不除 K**。
// 累加器本身是**通用的三通道方差**（它不知道 x 是什么量）；**域由调用点决定**。
// 当前唯一调用点 = `restir_init` 的候选循环，它传的是**出射域**的样本
// `x_i = BRDF_i·L_i`（接收面上按候选方向的出射辐亮度），与 m1（`rtgi_fixed` 的出射
// radiance）同域；`restir_resolve` 再乘 `weightSum²` 把方差搬到 `O` 的刻度（方差是二次量；
// 隔离读数与代价 → `restir_resolve.comp.slang` 文件头「二阶矩」段，本文件不重述）。
// ⚠ 不折 pdf：`f = L·pdf` 里的 pdf 逐候选不同，拿它算出来的是"加权和的散布"，不是辐亮度散布。
// ⚠ 为什么不除 K：`rtgi_atrous` 要的是"这个像素的样本有多不确定"，而它拿 var 开的是
//   `σ_l = K_sigma·sqrt(var) + eps` 这个**单样本**意义上的容差（对照臂喂它的是时域递推的
//   二阶矩，那里 `E[L²]−E[L]²` 本身就是单样本方差的量级）。除 K 会让 σ_l 小一倍，
//   在第 1 段"先让滤波器工作起来"的目标下是往错误方向偏。真要标定，等第 2 段有了时域
//   方差再对齐口径 —— 那时两边都有数，能比。
struct RestirGiVariance
{
    float3 sum;   ///< Σ_i x_i（建方差用，不落盘）
    float3 sumSq; ///< Σ_i x_i²（同上）
    uint   n;     ///< 参与统计的候选数（= 有效候选数，天空像素与几何像素都算）
};

/// 开一个方差累加器。
RestirGiVariance restirGiVarBegin()
{
    RestirGiVariance v;
    v.sum = float3(0.0, 0.0, 0.0);
    v.sumSq = float3(0.0, 0.0, 0.0);
    v.n = 0u;
    return v;
}

/// 累加一个候选样本 x（🔴 通用的三通道量，域由调用点决定；当前调用点传的是出射域
/// `BRDF·L`，**不是**折过 pdf 的 f）。
void restirGiVarAccum(inout RestirGiVariance v, float3 L)
{
    v.sum += L;
    v.sumSq += L * L;
    v.n += 1u;
}

/// 收尾成逐通道样本方差。**单遍**公式 `Σ x² − (Σ x)²/n` 再除 `n−1`（不重扫候选，
/// 而候选本来也只在线上一次）。
/// 两处退化都归 0 而不是产出 NaN：`n < 2`（K=1 时方差没有定义）、以及浮点相减把
/// 本应为 0 的结果压成负数（候选全同时的经典舍入形态，`max(0, ·)` 是这里的正解不是遮羞布：
/// 方差的定义域就是 ≥ 0）。
float3 restirGiVarFinish(const RestirGiVariance v)
{
    if (v.n < 2u)
        return float3(0.0, 0.0, 0.0);
    const float nf = float(v.n);
    const float3 mean = v.sum / nf;
    const float3 m2 = v.sumSq / nf;
    const float3 biased = max(float3(0.0, 0.0, 0.0), m2 - mean * mean);
    // 有偏 → 无偏的 Bessel 修正：·n/(n−1)
    return biased * (nf / (nf - 1.0));
}

// ── 第 4 张图 = reservoir 的**元数据图**（`restir_variance`）的字段契约 ─────────────────────
//
// 🔴 **逐通道唯一真相源就是下面这一份**（装饰器申报、init 写、temporal/resolve 读三处都指回这里）：
//
//   .x = 候选集的**样本方差的亮度**（第 1.5 段；à-trous 的 σ_l 吃 `dot(var, lumaCoef)`，
//        先折成标量省掉逐通道存储，没有信息损失）
//   .y = **未使用，恒 0**（B′ 起；曾经装过被选样本的 q̂，见下面那条）
//   .z = 被选中那个样本**是不是天空**（1 = 是，第 2 段）
//   .w = 未使用，恒 0
//
// ## `.y` 为什么在 B′ 之后恒 0（删掉一格元数据，而不是留着"以后可能用"）
//
// 旧写法（方案 A）把 q 折进 `radiance`，于是 temporal 换接收面时必须算 `f_new = f·q_new/q_old`，
// 而 **`q_old` 是上一帧那个接收面的属性**，本帧推不出来 —— 所以那时 `.y` 必须存。
// B′ 存**裸 L**，`q_new/q_old` 那个比值的分母已经烘在历史 reservoir 的 `weightSum` 里
// （它被 `t̂_old = lum(BRDF·L̂·cos)` 归一化过），分子由当前接收面现算
// ⟹ **没有任何地方需要读它**。
// 留着"写了没人读"的格子比删掉更糟：它会让下一个人以为跨帧 q 元数据是这条链的契约，
// 而它现在只是四个字节的全零填充。
//
// ## 为什么 `.z` 必须存（一个 flag 换掉一整类静默错误）
//
// 天空样本的 `position` 是 `P + dir·tMax` 这个**假点**，不是表面点。少了这个 flag，
// temporal 只能拿 `normalize(position − P_new)` 当方向：① 有限距离近似无穷远，相机一动就偏；
// ② 可见性射线会打到那个 1000 米外的假点、**穿过整条场景**，把本来可见的天空样本判成遮挡
// ⟹ 天空方向的样本永远复用不上，而画面"看着只是收敛慢"。有了 flag，方向可以**逐字还原**
// （init 给天空存 `normal = −dir`，见 `restirGiSkyDir`），距离取 tMax。
// ⚠ B′ 之后它**更**承重了：target 也要方向（`restirGiTargetPdf` 吃同一个 flag），
//   不再只有可见性射线吃它。
//
// ## 为什么这两格放在这张图、而不是 reservoir 三张图里
//
// 与第 1.5 段那条「方差不是 reservoir 的字段」同源：reservoir 的三张图 `.xyz`/`.w` 全部有主
// （position/weightSum、normal/M、radiance/age），`age` 是 temporal 的 `maxReservoirAge`
// 要读的；boiling filter 读的是权重，不是 age。
// 而这张图**与 reservoir 同生命周期**（同 extent、同换代路径、帧末一起 commit），
// 所以「第 4 张图」实际是「reservoir 的元数据面」—— 名字还叫 `restir_variance` 是历史原因，
// 🔴 改名要同时动装饰器/节点体/回读名单/测试锚，收益只是命名，本段不做。

/// 元数据图打包（`.x` 方差亮度、`.z` skyFlag；`.y`/`.w` 恒 0 = 保留位，见上面字段契约）。
float4 restirGiPackMeta(float3 var, float skyFlag)
{
    return float4(restirGiLuminance(var), 0.0, skyFlag, 0.0);
}

/// 元数据图的**透传**打包：`.x`（方差的亮度）原样搬，只换 `.z`。
///
/// 🔴 它与 `restirGiPackMeta` 的区别就一条：**不再对方差折一次亮度**。对方差再折一次
/// = 每帧乘 0.2126（Rec.709 的 R 系数），而它直接开 à-trous 的 σ_l
/// ⟹ 症状是"时域上 σ_l 逐帧衰减到 0、空间滤波慢慢停掉、火点又回来了"，
/// 且第 1 帧第 2 帧看不出差别。第 2 段把方差原样透传（口径见 `restir_temporal.comp.slang`），
/// 所以必须有这一条；调用点**不许**用 `restirGiPackMeta` 凑。
float4 restirGiRetainMeta(float4 srcMeta, float skyFlag)
{
    return float4(srcMeta.x, 0.0, skyFlag, 0.0);
}

/// `.x` = 候选集样本方差的亮度（à-trous 二阶矩用）。
float restirGiUnpackVariance(float4 v)
{
    return v.x;
}

/// `.z` = 被选中样本是不是天空方向（见上面那条字段契约）。
bool restirGiUnpackSkyFlag(float4 v)
{
    return v.z > 0.5;
}

// ── 沸腾过滤（boiling filter）的判据 ──────────────────────────────────────────────────────
//
// ## 它治什么病（规格 §1.2 的 boiling filter / §3.5 的判据）
//
// 一条**极不可能**的亮样本（典型 = 只对着很小立体角的高亮光源）被某个 reservoir 采中之后，
// 会经时域/空间复用把"我很亮"这件事传播到整片邻居 —— 现场是**闪点**（flash）。判据便宜而
// 有效：这种样本的权重显著高于同组邻居的权重，超过一个倍数就当它没采中过，**清空**这条
// reservoir（规格 §7：沸腾命中 ⟹ reservoir 清空，`M` 一起清）。
//
// ## 为什么判据是**纯函数**、而"组内平均"住在调用点（这条缝就是本段的全部结构）
//
// 规格把两件事描述成一个判据（§3.5：组内归约 + 阈值比较一起写）。本仓拆开：
//  · **判据**（阈值算式）= 下面这两条纯函数 ⟹ 它有 CPU 单测（`tests/test_restir_gi.cppm`）
//    与设备端探针（`tests/shaders/restir_gi_algebra.comp.slang` 的 op15）两条独立机器判据；
//  · **组内非零权重平均** = 住在 `restir_temporal.comp.slang`，因为它要 `groupshared` 与
//    barrier，而那是**pass 的线程布局**（workgroup 尺寸、越界线程怎么参与）而不是代数。
// 混在一起的代价实测过：归约那一半没有 CPU 镜像，判据那一半就只能靠"跑一次看画面"来验，
// 而 boiling 的失效形态恰好是"画面看着还是 GI，只是偶发闪点"——数值判据不响。
//
// ## 与规格的两处口径差（其余逐条对齐）
//
//  ① **归约策略**不同，**集合相同**。规格 §3.5 要求的是整个 workgroup 的**非零**权重平均
//    （workgroup 8×8 = 64 线程；§9 第 23 行记了"两级 wave 归约"与"一条线程扫 64 格"的等价性）。
//    本仓直接按整个 workgroup 归约（一条线程扫 64 格），所以**判据的集合与规格逐字相同**，
//    只有"怎么把 64 个数加起来"不同。
//    ⚠ 本条第一版写的是"规格按 32 线程 wavefront 分桶、本仓按 64，所以本仓更严一档" ——
//    **那是错的**（把"两级归约的中间层"读成了"分桶边界"）。留这句话在这里，是因为这类错
//    （把归约的中间层当成判据边界）比算式写错更难发现：算式错了单测会红，集合理解错了
//    两边都能自洽。
//  ② 规格 §3.5 规定 `avg` 用**非零计数**算，整组皆零 ⟹ `avg = 0` ⟹ 判据恒假。本仓把
//    "avg 必须 > 0"写成**显式**判据，不依赖"全零组里每条权重也是 0"那个巧合 —— 少写它，
//    "整组全空 + 某条权重恰好为负/为 NaN"这类现场就会变成静默清空。
//
// 默认档（规格 §5.2）：**启用** + `strength = 0.2` ⟹ 阈值 `10/0.2 − 9 = 41` 倍。位置 =
// **temporal resampling 之后**、spatial 读之前（规格 §3.5「位置」与 §6.1 的 pass 顺序），
// 本仓同一条位置，见 `restir_temporal.comp.slang` 文件头。

/// 沸腾过滤吃的**权重** `w = luminance(radiance) · weightSum`（= 规格 §3.5 的判据第一行）。
/// 🔴 它是"这条 reservoir 有多重要"的**唯一**口径：判据、组内平均、探针三处必须同一个式子，
/// 所以这里给一条具名函数而不是让调用点各写一遍乘法（两处各写 = 迟早有一处忘乘 `weightSum`，
/// 那时判据退化成"比亮度平均"，而天空像素的 weightSum 与几何像素差几个量级）。
/// 空 reservoir（`restirGiEmpty()`）给 0 —— 它**不进**非零平均（规格 §3.5：只统计非零权重）。
float restirGiBoilingWeight(const RestirGiReservoir r)
{
    return restirGiLuminance(r.radiance) * r.weightSum;
}

/// 沸腾过滤判据：这条 reservoir 的权重是不是高到该清空（= 规格 §3.5 的
/// `if avg > 0 && w > avg · (10/clamp(strength,1e-6,1) − 9)`）。
/// @param weight             `restirGiBoilingWeight(reservoir)`
/// @param averageNonzeroWeight **组内非零**权重的平均（🔴 分母是非零计数，不是线程数；
///                             全组皆零时传 0，本函数据此**不动**任何一条，见上面那条 ②）
/// @param strength           规格 §5.1/§5.2 的 `boilingFilterStrength`，合法域 (0,1]，
///                           默认 **0.2** ⟹ 41 倍。
///                           越界由 `clamp` 兜住（配置层刻意不校验，判点口径逐字同
///                           `rtgiRestirHistory`：配置层拦不住 RPC/直调那条路）。
///                           `strength = 0` ⟹ clamp 到 1e-6 ⟹ 阈值 1e7 倍 = 事实上不生效，
///                           但**关节点体那条路是 `enabled = false`**（见 push 的注释），
///                           不是靠这个下界凑出来的"关"。
/// @return true = 清空（调用点写 `restirGiEmpty()`，元数据一并清零）
bool restirGiShouldBoil(float weight, float averageNonzeroWeight, float strength)
{
    const float multiplier = 10.0 / clamp(strength, 1e-6, 1.0) - 9.0;
    return averageNonzeroWeight > 0.0 && weight > averageNonzeroWeight * multiplier;
}
