// restir_gi.slang —— ReSTIR GI 的 **reservoir 数学 + 存储契约**（可 import 的叶子模块）。
//
// ## 规格出处
//
// 本文件是该子系统的代数与存储契约的唯一落点；规格见 `docs/restir_spec.md`：§2.1（GI
// reservoir 的逻辑字段与单位）、§2.2（本仓的逐像素浮点图存储形态）、§3.1–§3.5（规格把候选
// 合并写成 Make / 合并 / 归一化三步，本文件的落点是 `RestirGiStream` 的 `Push` /
// `PushNormalized` / `Close`，四条 pass 都只经这三个动作改累加状态）。
//
// ## 为什么这是一条缝（三处消费同一份）
//
// reservoir 被 `restir_init`（写）与 `restir_resolve`（读）两条 pass 摸到，而它的**通道号**
// 在两处各出现一次。任何一处把 `weightSum` 从 img0.w 挪到 img1.w，得到的是「没有编译错、
// 没有 VVL 错、画面看起来还是 GI」的错 —— AGENTS 项目哲学第 1 条点名的正是这种形态。
// 所以通道号只住在本文件，两个消费者一律走 `restirGiPackPoint / PackFacing / PackIncidence`
// 与 `restirGiUnpack`。
//
// ## 空间契约（债-210，2026-11-23；全族必须一致，逐站点对账）
//
// 两套坐标各住一处，**只在混算的那一侧转换**，转换函数唯一 = `scene.slang::sceneToRtSpace`：
//  · **射线几何与 reservoir 样本位置住 RT 空间**（启动期冻结的 `rtOrigin`）：`rd.Origin`、
//    `rd.Origin + T·dir` 的 TLAS 命中点、天空假点 `P_rt + dir·tMax` 全在这个空间。TLAS 实例
//    矩阵就住这里，所以射线起点不搬会随相机平移整片滑走；命中样本天然是 RT 空间。
//  · **primary 接收面（surface0/1/2 的 `RestirGiSurface::pos`）保持渲染相对空间**：它来自
//    `worldFromDepth`，而 `sceneViewDepth` / `prevViewProj` 重投影 / `readSceneEyePos` 的视线
//    方向全是渲染空间口径。重投影那件事绝不吃 RT 点（两种空间两帧原点不同）。
//  · 本文件的纯函数（`restirGiSampleDir` / `restirGiJacobian` / `restirGiTargetPdf` /
//    `restirGiSampleRay` / `restirGiFinal*`）约定 **samplePos 与 receiverPos 同空间**；调用点
//    传进来的接收面是渲染空间的，所以调用前必须过 `sceneToRtSpace(receiverPos)` 把接收面搬到
//    RT，再与 reservoir 里的 RT 样本相减。方向/距离是纯平移不变量，两侧同搬一次结果不变。
//  · 🔴 **历史接收面（surface 历史里的 pos）住上一帧渲染空间**（债-211）：它写于上一帧，原点
//    可能在这一帧之间换过格点 ⟹ 进本帧任何渲染空间 / RT 空间算式前必须先过
//    `scene.slang::prevSceneToScene(pos)` 搬回本帧渲染空间，再照常 `sceneToRtSpace`。直接用
//    `sceneToRtSpace(histPos)` 会差一个 ΔO（跳点帧 = 一个吸附步长，本场景 6.25 cm）。
//
// 存/取站点逐点清单（每个存点一个取点，禁止跨空间直连）：
//  ① init `rd.Origin` = `sceneToRtSpace(P)`；② init 天空假点 = `rd.Origin + dir·tMax`（RT）、
//     命中点 `rd.Origin + dir·T`（RT）；③ init `stream.Push(hitPos, …)` 存 RT 样本；
//  ④ init 写 `g_outSurfacePos` = **渲染空间** P（surface 历史，不搬）；
//  ⑤ temporal `historySurfaceAt` / `currentSurfaceAt` 读渲染空间 surface（重投影照旧）；
//    历史点在**上一帧**渲染空间 ⟹ 用时先 `prevSceneToScene` 搬回本帧（Jacobian/target/视线）；
//  ⑥ temporal/spatial 的 Jacobian / target 取样本时把 receiver 过 `sceneToRtSpace`；
//  ⑦ resolve 的 visibility 射线 / final 方向取样本时同样把 P 过 `sceneToRtSpace`；
//  ⑧ spatial 不追射线，只做上面的 ⑥（Basic 档）。本文件保持纯数学、不 import scene，
//     否则所有 import 它的 pass（含 DI 族）都会被动声明 binding 35。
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
// 暗墙在重采样眼里一样重要）；② 消费者必须知道"这一张图是入射 L"，而探针 / 旧路径
// 三条消费者要的口径各不相同。现在两侧都过同一条 `restirGiBrdfTimesNoL`，消费者只认一个数。
//
// reservoir 存的东西**没变**（还是裸入射 L），变的只有 target 与 final 两处怎么用它：
//
//   · 候选 i：入射 radiance `L_i`（裸的，不乘任何东西）；**真立体角密度**
//     `p_i = cosToSolidAnglePdf(max(0, N·dir_i)) = max(0, N·dir_i) / π`（单位 sr⁻¹，
//     换算的唯一出处 = `rtgi_units.slang`，本文件不出现 π 字面量）
//   · 存进 reservoir 的 `est.incidence` 一栏 = **裸 L_i**（规格 §2.1 的 `radiance` 字段）
//   · `RestirGiStream::Push`（收一条原始候选）：`est.weight = 1/p_i`，`est.pooled = 1`
//   · 目标 PDF **在接收面上现算**：`t_i = luminance(BRDF_i · L_i · cos_i)`
//     （= 下面那条 `restirGiTargetPdf`，规格 §3.1 的 `t` 定义）
//   · 合并（`PushNormalized`）：`risWeight_i = t_i · (1/p_i) · 1 = t_i/p_i`
//     ⚠ p **不再消掉**（旧 B′ 的 `t = lum(L)·p` 才消）—— 这正是重要性采样该有的形状：
//     被选概率 ∝ 被估函数 `BRDF·L·cos`，而不是 ∝ 亮度。
//   · 收尾（`Close` 的 basic 档）：`est.weight /= t̂ · pooled`
//   · final shading：`O = BRDF̂ · (est.incidence · est.weight) · visibility`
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
// 本实现按规格 §3.1「选中判据必须是随机的」用随机数选（`RestirGiStream` 的 `random`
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
//     ⚠ 它**算**的时候由两条失配轴合成（距离 `d²_orig/d²_new` × 朝向 `cos_new/cos_orig`），
//     两条轴的丢弃/钳制界各自独立（规格 §3.2）；**乘进 `weightSum` 的仍是那一个合成数**，
//     所以下面几句关于"J 是一个测度比"的论证不受影响。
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

// Rec.709 亮度系数。⚠ 与 `rtgi_atrous.comp.slang::kLumaCoef` 同一组数（两份各自持有，
// 收成一枚共享常数是**另一笔债**，不在本刀范围）。两处必须同值：reservoir 的**选择权重**、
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

// ── 复用判据的两块地基：**相对容差**基元 + **表面键**比较（规格 §2.8 / §3.2）────────────────
//
// 这两条是整个复用链的"能不能复用"的入口（temporal / spatial / DI 两条链都吃它们），
// 所以它们的**边界**要切在"问什么问题"上，而不是切在"用了哪几个数"上：
//  · 相对容差是一条**算术判点**，被"距离对不对"和"粗糙度像不像"两处共用 ⟹ 一处一份就迟早分叉；
//  · 材质相似问的其实是"这两块表面在复用判据眼里是不是**同一类**"⟹ 先把材质折成一枚可比较的
//    键、再比键（键的三个坐标还能被设备端逐条交回，红的时候说得出是哪一栏）。
// 表面匹配（法向 + 视深）的另一半在下面「第 2 段」那节，因为它要与 `restirGiSampleDir` 的
// 测度口径同处一节才被读得懂。
//
// 材质键的三条阈值 = 规格 §2.8：roughness 相对差 ≤ 0.5、`lum(specularF0)` 差 ≤ 0.25、
// `lum(albedo)` 差 ≤ 0.25。
//
// 🔴 三枚阈值写成具名常量而不是散在判据里的字面量：判据的每一半在设备端 op18 里分别交回
//    （见 `tests/shaders/restir_gi_algebra.comp.slang`），具名常量让"改了一个数"与
//    "改了一条逻辑"在源码上分得开。
static const float kRestirGiMaterialRoughnessThreshold = 0.5;
static const float kRestirGiMaterialReflectivityThreshold = 0.25;
static const float kRestirGiMaterialAlbedoThreshold = 0.25;

/// 规格 §2.8 的 `specularF0` 换算：`lerp(float3(0.04), diffuseAlbedo, metallic)`。
/// 🔴 **唯一换算点**：BRDF（`restirGiBrdfSplit`）与表面键（`restirGiSurfaceKeyOf`）
///    都调这一条。两处各写一份 = "选择用的 F0"与"着色用的 F0"可以分叉，而画面照动、不报错。
float3 restirGiSpecularF0(RestirGiMaterial m)
{
    return lerp(float3(0.04), m.albedo, m.metallic);
}

/// 相对容差判点（规格 §3.2 的深度判据定义；本链两条判据共用这一条算术）：
/// `tolerance <= 0` **恒真**（规格 §3.2：零/负阈值是"关掉这条判据"），否则要求
/// `|reference − candidate| <= tolerance · max(reference, candidate)`。
/// 两个视深都是正数；式子里**没有除法**，所以 `depth = 0` 也不会炸（有效性由别的判据管）。
/// ⚠ 写成"先判阈值、再比较"两条 return，而不是一条 `||` 表达式：这条判点在两条链上被复用，
///   读的人要一眼看到"阈值 ≤ 0 时后面的 abs/max 根本没被求值"。
bool restirGiWithinRelativeTolerance(float reference, float candidate, float tolerance)
{
    if (tolerance <= 0.0)
        return true;
    return abs(reference - candidate) <= tolerance * max(reference, candidate);
}

/// 一块表面的**键**：材质相似判据真正比较的那三个坐标（由材质折出来）。
/// 为什么先折成键、而不是在判据里三条各比各的：折出来之后"同一类表面"是一个**可交回、可打印**
/// 的三元组（设备端 op18 逐条交回 [4..7]），而"三条 if"形态只能交回一个 bool，
/// 红的时候说不出是粗糙度还是亮度。
/// 🔴 两条彩色项是**亮度**，不是逐通道最大差：规格 §2.8 就是这么定义的，而逐通道近似会把
///    `{1,0,0}` 与 `{0,0,1}`（同亮度档的两种材质）判成不同材质 —— 设备端 op18 有一条
///    专门钉这个差别（旧的逐通道 0.1 近似会拒，规格判据会收）。
struct RestirGiSurfaceKey
{
    float roughness;    ///< 构造点钳过下限的粗糙度（下限只在 `restirGiMakeMaterial` 钳）
    float reflectivity; ///< `lum(specularF0)`（F0 换算的唯一出处 = `restirGiSpecularF0`）
    float albedoLuma;   ///< `lum(albedo)`
};

/// 材质 → 表面键（规格 §2.8 的三条判据所依赖的三个量，折一次算一份）。
RestirGiSurfaceKey restirGiSurfaceKeyOf(RestirGiMaterial m)
{
    RestirGiSurfaceKey key;
    key.roughness = m.roughness;
    key.reflectivity = restirGiLuminance(restirGiSpecularF0(m));
    key.albedoLuma = restirGiLuminance(m.albedo);
    return key;
}

/// 两块表面是不是**同一类材质**（= 上面那枚键的三条比较）。阈值 → 上面三枚
/// `kRestirGiMaterial*Threshold`（出处 = 规格 §2.8）。
/// 🔴 比较方向不许"顺手统一"：粗糙度走**相对**差（绝对差对 0.03 下限附近那档太严），
///   两条彩色项走**绝对**亮度差（相对差对暗材质太松，`0.0` 与 `0.2` 的墙会被判成同一类）。
bool restirGiSameSurfaceKey(const RestirGiSurfaceKey a, const RestirGiSurfaceKey b)
{
    if (!restirGiWithinRelativeTolerance(
            a.roughness, b.roughness, kRestirGiMaterialRoughnessThreshold))
        return false;
    if (abs(a.reflectivity - b.reflectivity) > kRestirGiMaterialReflectivityThreshold)
        return false;
    if (abs(a.albedoLuma - b.albedoLuma) > kRestirGiMaterialAlbedoThreshold)
        return false;
    return true;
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

/// 一条候选的**样本身份**：这一格里存的到底是哪一次命中。对应规格 §2.1 的 `position` +
/// `normal` 两栏。
///
/// 🔴 两栏为什么必须捆在一起传：定住一条样本要同时问"打在哪"（几何样本的方向 =
/// `normalize(point − 接收面)`）与"朝哪儿"（天空样本的方向 = `−facing`，那个 point 是假点），
/// 分开的形态是"某一处只拿 point 反推方向" —— 天空样本恰好在这一步悄悄变错（`restirGiSampleDir`
/// 那条写了偏在哪），而函数签名看起来没少参数。
struct RestirGiSampleHit
{
    float3 point;   ///< 次级表面命中点（RT 原点空间）。第 1 段的着色**不读它**，为第 2 段存。
    float3 facing;  ///< 样本朝向：几何 = 次级表面世界法向（已翻向射线来向）；天空 = −dir。
};

/// reservoir 的**估计量**：这一格代表多少入射辐亮度。对应规格 §2.1 的 `radiance` /
/// `weightSum` / `M` / `age` 四栏。
///
/// ⚠ 四栏里 `incidence` 的单位与其余三栏**不同类**（辐亮度 vs sr 与两个计数），所以它与
/// 样本身份分栏、而不是和"权重"混成一组同名词汇；`weight` 一栏在 `Close` 前后单位也换
/// （Σ t/p → sr），换的时点由本文件唯一决定（见 `RestirGiStream::Close`）。
struct RestirGiEstimate
{
    float3 incidence;  ///< 选中样本的**裸入射辐亮度 L**（🔴 不乘任何 pdf / 余弦因子）。final shading 读它。
    float  weight;     ///< `Close` 之前 = 原始权重和 Σ t_i/p_i；之后 = 逆密度意义上的权重（"reservoir weight"）。
    uint   pooled;     ///< 已合并进来的候选条数（规格 §2.1 的 `M`）。第 1 段恒 = K，天空像素 = 0。
    uint   tenure;     ///< 选中样本存活帧数（规格 §2.1 的 `age`）。第 1 段恒写 0；第 2 段 temporal 每接受一次
                       ///   历史 `++tenure`，超过 `maxReservoirAge` 时丢历史（`restir_temporal.comp.slang`）。
};

/// 一个 GI reservoir = **样本身份 + 估计量**。
///
/// 分栏的判据只有一条，就是"换接收面时动不动它"（规格 §2.1 的硬性禁止那一行）：
///  · `hit` 与 `est.incidence` 是**样本的属性** ⟹ 任何 pass 都不许多帧改写、也不许多接收面改写；
///  · `est.weight` / `est.pooled` 是**这一批候选的记账** ⟹ temporal 只乘 `weight`（乘 `J`）、
///    只加 `pooled`（规格 §3.2 的两处），spatial 同理；
///  · `est.tenure` 是跨帧血统，只有 temporal 加一。
/// 所以"哪些字段能被哪条 pass 写"这件事在代码里看得见，而不是靠每条 pass 的文件头各说一遍。
struct RestirGiReservoir
{
    RestirGiSampleHit hit;
    RestirGiEstimate  est;
};

/// reservoir 的**流式累加器**（规格 §1.2 的 RIS 流式合并，即 §3.1 的 Make + 合并步 + 收尾
/// 归一化三步的可执行形态）。
///
/// ## 为什么它是一个对象、而不是"建一份 + 合并 N 次 + 收尾"三条自由函数
///
/// 三个动作吃的是**同一份累加状态**，而自由函数形态下这份状态由调用点自己声明、自己保证
/// "没人只调其中两步"。收进一个对象之后：状态只能经这三个动作变，而"还没收尾的 reservoir"
/// 与"已归一化、可以被别的像素当输入合并的 reservoir"在代码里分得开（前者住在 `acc` 里、
/// 后者是 `PushNormalized` 的入参）。第 1 段（K 条原始候选）与第 2/3 段（本帧/历史/邻居的
/// 已归一化 reservoir）走的因此是**同一条**选中判据，不可能一处随机一处不随机。
///
/// ## 空状态 = 零初始化
///
/// 没有 `Empty()` 那样的构造函数：`pooled == 0` 就是空（规格 §2.1 的 `M = 0` 即无效），
/// 而它恰好是 `= {}` 的零初始化结果。写一条专门填零的函数 = 给"空的定义"开第二个落点。
struct RestirGiStream
{
    RestirGiReservoir acc;

    /// 把**一个上游 reservoir** 流式合并进来（规格 §3.2 / §3.3 的合并步：本帧 init 的输出、
    /// 上一帧的历史、或同帧邻居的那一份）。
    ///
    /// 入参可以是**未归一化**的（第 1 段的初始候选：`weight = 1/p`、`pooled = 1`
    /// ⟹ `risWeight = target/p`，正是 RIS 的 w·t），也可以是**已 `Close` 过**的上游 reservoir
    /// （那时 `weight · pooled` 恰好把归一化**还原**回它自己的 Σ(g/p)）—— 同一个式子两种场合
    /// 都对，这就是规格里 `M` 也要乘进去的原因，不是笔误。
    /// @param random ∈ [0,1) 的确定性随机数（调用点从整数哈希来，**不吃 GPU 随机数设备**）
    /// @param target 该候选在**当前接收面**上的目标 PDF
    ///               （现算入口 = 下面的 `restirGiTargetPdf`，🔴 不许再写 `luminance(incidence)`——
    ///                入射 L 里没有密度与 BRDF，那样算出来的 target 与接收面无关，
    ///                时间/空间复用会退化成"谁亮选谁"而**不看朝向**）
    /// @return true = 本次换成了 `src` 的样本
    [mutating] bool PushNormalized(const RestirGiReservoir src, float target, float random)
    {
        const float risWeight = target * src.est.weight * float(src.est.pooled);
        acc.est.pooled += src.est.pooled;
        acc.est.weight += risWeight;
        // 🔴 选中判据必须**随机**：文件头 (★std) 的色度无偏性依赖「选中概率 ∝ risWeight」。
        // 判据写成 `random * weight < risWeight`（乘完再比）而不是 `random <= risWeight/weight`：
        // 后者在 weight 很小时会把比值放大过 1，前者不会 —— 与规格 §1.2 的比较符口径一致。
        // 🔴 **边界相等不换样本（两条链同一条规定）**：比较符用严格小于，与 DI 的
        //    `DiReservoirStream::Absorb` 逐字同一位。它只影响"乘出来恰好等于边界"这一格
        //    （权重为 0 的候选 + `random == 0` 是唯一可达的并列点：`<=` 会让一条零权重候选把
        //    已选中的样本换成它）。2026-11-14 拍板把 GI 这一侧从 `<=` 统一成 `<`。
        const bool selected = (random * acc.est.weight < risWeight);
        if (selected)
        {
            acc.hit = src.hit;
            acc.est.incidence = src.est.incidence;
            acc.est.tenure = src.est.tenure;
        }
        return selected;
    }

    /// 把**一条本帧刚抽出来的原始候选**收进来（规格 §3.1 的 Make 步 + 合并步，一步做完）。
    /// @param incidence **裸入射辐亮度 L**（调用方**不许**预乘任何东西，这里也不做任何单位换算）
    /// @param pdf       **真立体角采样密度 p = cosθ/π**（sr⁻¹）。调用方必须走
    ///                  `rtgi_units::cosToSolidAnglePdf`，🔴 不许传无量纲的 `cosθ` —— 那样
    ///                  `est.weight` 就少了 sr 这一半量纲，而 `restirGiJacobian` 是按 sr⁻¹
    ///                  密度推的测度比（推导 → 文件头「为什么密度必须是真立体角密度」那条）。
    ///                  ≤ 0 的候选**权重记 0**（= 不参与选择、不贡献），按规格 §7 的退化规定
    ///                  `weight = pdf > 0 ? 1/pdf : 0` —— 它同时是 1/0 = inf 的护栏。
    /// 🔴 `incidence` 与 `pdf` 是**两个独立入参**：L 是样本的属性、pdf 是"这个样本怎么抽出来的"。
    /// 旧写法在这里传 `L·pdf`，于是同一个 q 被写进两栏，换接收面时必须改写 L（文件头「单位契约」
    /// 推论 ②）。判据 = `tests/test_restir_gi.cppm` 的源树对账钉着调用点不许乘。
    [mutating] bool Push(float3 point, float3 facing, float3 incidence, float pdf,
        float target, float random)
    {
        RestirGiReservoir fresh = {};
        fresh.hit.point = point;
        fresh.hit.facing = facing;
        fresh.est.incidence = incidence;
        fresh.est.weight = pdf > 0.0 ? 1.0 / pdf : 0.0;
        fresh.est.pooled = 1u;
        // est.tenure 留在零初始化给的 0：本帧新生成的样本没有跨帧血统（规格 §2.1 的
        // `age = 0` ⟺ 本帧新生成），显式再赋一次 0 只会让下一个人以为这里有别的取值路径。
        return PushNormalized(fresh, target, random);
    }

    /// 收尾归一化（规格 §1.2 的 finalize）：`est.weight ← est.weight · numerator / denominator`，
    /// 把"权重和"变成"逆密度"，使 `incidence · weight` 可直接被 final shading 乘。
    ///
    /// 两档各由调用点用一次，🔴 同一个像素里不许混用（混 = 归一化两次）：
    ///  · **basic**（规格 §3.2 里关掉 bias correction 的那条式子 `weight / (t̂ · M)`）
    ///    = `Close(1.0, t̂ · float(pooled))`；第 1 段用它（没有邻居可 bias）。
    ///  · **basic bias correction**（规格 §3.2 / §3.3 的默认档）= `Close(pi, piSum · t̂)`，
    ///    `pi` / `piSum` 的组装与"为什么静态机位下它与 basic 同值"的推导在
    ///    `restir_temporal.comp.slang` 文件头。
    /// 分母为 0（候选全黑 / 全切向）时把 weight 归 0 而不是产出 inf/NaN：那 ⟹
    /// `incidence · weight = 0`，与"这一像素没有任何贡献"逐位一致。
    [mutating] void Close(float numerator, float denominator)
    {
        acc.est.weight = (denominator == 0.0) ? 0.0
            : (acc.est.weight * numerator) / denominator;
    }
};

/// final shading 的**被选中样本那一项**（= 规格 §3.4 的 `shade(r) = r.radiance · r.weightSum`，
/// 本仓字段 = `est.incidence · est.weight`）。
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
    return reservoir.est.incidence * reservoir.est.weight;
}

/// final shading 的**拆分形态**（规格 §3.4 的两半各自乘入射 radiance）：
/// `diffuse` = `NdotL/π · radiance`（不含 albedo），`specular` = `GGX·NdotL · radiance`
/// （含 F0）。厂商去噪器的 diffuse/specular 两路信号与 demodulation 都从这里取；
/// 合并口径仍是上面的 `restirGiFinalReflectedRadiance`，两者共用同一条
/// `restirGiSampleDir` / `restirGiBrdfSplit`，不会分叉。
RestirGiBrdfSplit restirGiFinalReflectedSplit(const RestirGiReservoir reservoir, float visibility,
    bool sky, float3 receiverPos, float3 receiverNormal, float3 receiverViewDir,
    RestirGiMaterial material)
{
    const float3 radiance = restirGiShade(reservoir) * visibility;
    const float3 L = restirGiSampleDir(reservoir.hit.point, reservoir.hit.facing, sky, receiverPos);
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
/// @param reservoir 已收尾（`Close`）的那一份（`est.incidence` = 裸入射 L）
/// @param visibility 被选样本的可见性（0/1 或分数）。🔴 乘在 **radiance** 上而不是乘在结果上：
///        BRDF 对 radiance 线性，两者逐式等价，而规格 §3.4 写的是 `radiance *= visibility`，
///        照它写免得将来对账时多一处差异。
/// @param sky 被选样本是不是天空方向（元数据图 `.z`，🔴 由调用点给，不许从 `hit.facing` /
///        `hit.point` 反推 —— 那是第二个真相源，见「第 4 张图 = reservoir 的元数据图」那条字段契约）
/// @param receiverPos/receiverNormal/receiverViewDir **当前着色像素**的接收面
///        （不是历史/邻居那个面 —— 出射 radiance 是"从我这个方向看出去有多亮"）
float3 restirGiFinalReflectedRadiance(const RestirGiReservoir reservoir, float visibility, bool sky,
    float3 receiverPos, float3 receiverNormal, float3 receiverViewDir, RestirGiMaterial material)
{
    return restirGiBrdfReflectedRadiance(reservoir.hit.point,
        restirGiShade(reservoir) * visibility, reservoir.hit.facing, sky,
        receiverPos, receiverNormal, receiverViewDir, material);
}

// ── 存储契约（三张半分辨率 RGBA32F，通道号唯一真相源）────────────────────────────────────
//
// 🔴 **为什么是 storage image 而不是 structured buffer**（这是被机器逼出来的选择，不是偏好）：
// `render_graph_compute.cppm` 的 `precheckComputeOutputs` 要求**图内**每条 compute pass 至少写
// 一张 image —— "buffer-only production is off-graph work"（启动期探针重定位正因为只写 buffer
// 而进不了图）。reservoir 若走 structured buffer，`restir_init` 就没有任何 image 输出 ⟹ 它
// 根本不能是图内 pass，也就拿不到图的 barrier / 位置 / 校验，而本刀要的就是"替换图里那三条"。
// 三张 RGBA32F 正好装下 12 个 float，不需要打包位运算，也不需要新引一套 buffer 附件。
//
// 🔴 **pooled / tenure（规格 §2.1 的 `M` / `age`）存成 float 而不是 `asfloat` 位模式**：两者都
// 是小非负整数，float32 在 [0, 2^24] 内精确可表示，`float→uint` 走 `round` 还原。位模式会把
// 1 读成 1.4e-45 那一类"看着像另一个量"的值，而通道错了不报错。
//
// 三张图的通道**物理含义与顺序是契约**（规格 §2.2 的第二种形态；装饰器申报、init 写、
// temporal/spatial/resolve 读四处都指回这一份）。按"哪一栏住在哪张图"读它：
//
//   img0 = ( hit.point.xyz    , est.weight )   ← 规格 §2.2 的 position / weightSum
//   img1 = ( hit.facing.xyz   , est.pooled )   ← normal / M
//   img2 = ( est.incidence.xyz, est.tenure )   ← radiance / age
//
// ⚠ 每张图的 `.xyz` 与 `.w` **来自不同栏**（身份 + 记账混排），这是规格 §2.2 的既有布局，
// 本仓照它排而没有重排：重排三张图的通道 = 同时改装饰器申报、回读名单、imgqa 探针与逐位锚，
// 而它不解决任何问题（分栏解决的是"代码里谁有权写哪一栏"，不是"字节落在哪个通道"）。

/// 第 0 张：命中点 + 权重（`est.weight` 在 `Close` 前后单位不同，同一通道）。
float4 restirGiPackPoint(const RestirGiReservoir r)
{
    return float4(r.hit.point, r.est.weight);
}

/// 第 1 张：样本朝向 + 已合并的候选条数。
float4 restirGiPackFacing(const RestirGiReservoir r)
{
    return float4(r.hit.facing, float(r.est.pooled));
}

/// 第 2 张：裸入射辐亮度 + 样本存活帧数。
float4 restirGiPackIncidence(const RestirGiReservoir r)
{
    return float4(r.est.incidence, float(r.est.tenure));
}

/// 三张图 → reservoir（读式唯一入口；两条 pass 都不许自己 .xyz/.w）。
RestirGiReservoir restirGiUnpack(float4 i0, float4 i1, float4 i2)
{
    RestirGiReservoir r;
    r.hit.point = i0.xyz;
    r.est.weight = i0.w;
    r.hit.facing = i1.xyz;
    r.est.pooled = uint(round(i1.w));
    r.est.incidence = i2.xyz;
    r.est.tenure = uint(round(i2.w));
    return r;
}

/// reservoir 是否有效（规格 §2.1：`M = 0` 即无效，`M != 0` 即有效）。
/// ⟹ "空"与"无效"是同一件事，所以 `RestirGiStream` 的零初始化状态天然就是"还没有候选"。
bool restirGiIsValid(const RestirGiReservoir r)
{
    return r.est.pooled != 0u;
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
// 直接取后者即可（见 `restirGiSameReceiverSurface`）。`viewDepth > 0` 同时兼作"有没有表面"的判据。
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
// ⚠ 不要图省事把位置/法向/材质塞进 reservoir 的空闲通道：reservoir 的三张图 `.xyz`/`.w`
//   全部有主（`hit.point`/`est.weight`、`hit.facing`/`est.pooled`、
//   `est.incidence`/`est.tenure`），而这里的 `nrm` 是**primary 接收面**
//   的法向，reservoir 的 `hit.facing` 是**次级样本表面**的朝向 —— 同名不同物，混在一行注释里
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
//   历史（已收尾）：`weightSum_H = Σ(t_i/p_i) / (t̂_old·M_H)`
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

// ── Jacobian 的两条失配轴：四条界（规格 §3.2「两条失配轴各自定界」）───────────────────────
// 距离轴的单位是**立体角比**（两个 d² 之比），所以「两个接收面离样本远近差 3 倍」在这里是 9。
// 朝向轴没有平方，比值的分子分母就是两个余弦。四条界各自独立成常量：两条轴判的是两种病，
// 任何一条想单独挪动都不该被迫改动另一条（数值 → 几何情形的对照，规格 §3.2 那节逐条给了）。
static const float kJacobianDistDiscard = 9.0;  // 距离比 3 倍 = 立体角差 9 倍
static const float kJacobianDistClamp = 3.0;    // 立体角差 3 倍以内照实修正
static const float kJacobianCosDiscard = 9.0;   // 另一侧 cos < 1/9 ⟺ 离样本法向 > 83.6°
static const float kJacobianCosClamp = 3.0;     // 另一侧最多离样本法向 70.5°

/// 一条历史/邻居样本相对**两个接收面**的失配两因子（规格 §3.2）。
///
/// 🔴 **为什么拆成两个数而不是一个乘积**：乘积把两种性质不同的失配读成同一个数。距离差 3 倍
///   （大概率不是同一块表面 ⟹ 该丢）在这条轴上是 9，朝向差 3 倍（掠射，常常完全合法 ⟹ 该留、
///   至多钳）在这条轴上是 3 —— 而它们**混进同一个乘积**之后，一个 9 倍的 `J` 既可能全部来自
///   距离（9 × 1），也可能来自距离 3 倍 × 朝向 3 倍（3 × 3），一条判据对这两种给同一个判决。
///   拆开后每条轴只回答一个问题，而"为什么是这个数"能落到一句几何话上
///   （见上面四枚常量的注释与规格 §3.2）。
/// 🔴 **乘积仍是同一个 J**（`dist · cos` 逐项展开就是 `[cos_cur/d²_cur]/[cos_prev/d²_prev]`），
///   换的是**处置策略**，不是测度口径 —— 与 `cosToSolidAnglePdf` 的同源关系一个字没动。
struct RestirGiJacobian
{
    float dist;   ///< 距离（立体角）因子 `d²_prev / d²_cur`；> 1 = 样本离当前面更近
    float cos;    ///< 朝向因子 `cos_cur / cos_prev`；> 1 = 样本更正面地朝向当前面
    float value;  ///< 合成测度比 `dist · cos`；🔴 退化 = **0**（不是 1，见 `restirGiJacobian`）
};

/// 失配**两因子**本体（只算，不判不钳；判与钳在 `restirGiKeepJacobian`）。
///
/// `dist = d²_prev/d²_cur`、`cos = cos_cur/cos_prev`，两者无量纲，合成
/// `value = dist · cos = [cos_cur/d²_cur] / [cos_prev/d²_prev]` —— 规格 §3.2 的那个**立体角
/// 测度比**，逐式同一个量，只是分开算。其中 cos 是**样本表面法向**与"样本→接收面"方向夹角
/// 的余弦，d 是样本到接收面的距离；`cos/d²` 正是"接收面处每单位样本面积张的立体角"
/// ⟹ 合成值 = 两个接收面各自的立体角测度之比 = 把"按旧接收面的方向密度采样"换成
/// "按新接收面"所需的测度修正（文件头推论 ② 的那一半）。
///
/// 🔴 **`value` 与 `cosToSolidAnglePdf` 是同一个测度口径的两半**：`value` 无量纲、把"每 sr"
/// 从一个接收面换算到另一个，而 `weightSum = 1/p` 必须**带 sr**这个乘法才成立。p 取无量纲
/// `cos` 时，这一乘就失去承接者（文件头「为什么密度必须是真立体角密度」那条是这件事的唯一论述处）。
///
/// @param currentPrimaryPos 当前帧主表面点（新接收面），🔴 RT 空间（调用点过 `sceneToRtSpace`）
/// @param prevPrimaryPos    上一帧主表面点（旧接收面，同样过 `sceneToRtSpace`）。🔴 第 2.5 段起它**读自上一帧 G-buffer
///                          历史**（`restir_temporal.comp.slang::historySurfaceAt`），不再是
///                          "当前 G-buffer 在重投影像素处"那个近似 —— 后者让 J 拿到的是同一块
///                          表面的另一个点，`J·pr ≠ 1` 的偏置以 83% 权重压进来（读数留档
///                          → 那份文件头）。
/// @param samplePos         reservoir 里的次级表面点（**RT 空间**，TLAS 命中点）
/// @param sampleNormal      次级表面法向（天空样本存的是 `-dir`，见 `restirGiSkyDir`）
/// @return 两因子 + 合成值。**退化时三个字段全 0**：退化 = 至少一侧的 cos ≤ 0（该接收面在样本
///         法向的**背面**或恰在切平面里）/ 任何一步算出 NaN 或 Inf，与规格 §3.2「J 非有限
///         ⟹ J = 0」同形。
///         🔴 这里**不**返回 1：返回 1 = "测度比没有定义"被读成"测度比是 1"，于是那条样本
///         带着**旧接收面的** `weightSum` 原封不动进当前像素 —— 而当前像素把它当成"按我的
///         密度抽出来的"，偏置直接进均值（旧版就是这么写的，读数见 `docs/restir_standard_adoption.md`）。
///         给 0 会被下面的 `restirGiKeepJacobian`（两条带都不含 0）**丢弃**，也就是"这条历史/
///         邻居不可用"—— 那是退化时唯一诚实的答案：宁可少一条复用，不要一条测度算不出来的复用。
RestirGiJacobian restirGiJacobian(float3 currentPrimaryPos, float3 prevPrimaryPos,
    float3 samplePos, float3 sampleNormal)
{
    // 退化答案：三个字段一起 0（0 不是"权重为零的修正"，是**丢弃哨兵**，见 @return）。
    RestirGiJacobian dropped;
    dropped.dist = 0.0;
    dropped.cos = 0.0;
    dropped.value = 0.0;

    // 逐接收面：cos(样本法向, 样本→接收面) 与 距离²。
    const float3 toCur = currentPrimaryPos - samplePos;
    const float3 toPrev = prevPrimaryPos - samplePos;
    const float dCur2 = max(dot(toCur, toCur), 1e-8);
    const float dPrev2 = max(dot(toPrev, toPrev), 1e-8);
    // 🔴 两侧的 cos 都**必须 > 0**：这是"该不该复用"的**物理前提**（两侧都看得见这个样本，
    //   它的测度比才有意义），不是一次数值保护。旧写法在这里 saturate，把"背对"与"恰切向"
    //   压成 0、再靠合成值的下界把它们丢掉 —— 判决结果一字不变，但那句前提被藏进了一次
    //   clamp，读代码的人看不出它是判点。本刀显式化。
    // ⚠ 判式写 `!(x > 0.0)` 而不是 `x <= 0.0`：后者对 NaN 恒假 ⟹ 非有限方向会漏过去。
    const float cosCur = dot(sampleNormal, toCur * rsqrt(dCur2));
    const float cosPrev = dot(sampleNormal, toPrev * rsqrt(dPrev2));
    if (!(cosCur > 0.0) || !(cosPrev > 0.0))
        return dropped;

    RestirGiJacobian j;
    j.dist = dPrev2 / dCur2;
    j.cos = cosCur / cosPrev;
    if (!isfinite(j.dist) || !isfinite(j.cos))
        return dropped;
    j.value = j.dist * j.cos;
    // d² 已 clamp，但两个 cos 同为极小值时 `cosCur/cosPrev` 仍可能给出 Inf/NaN ⟹ 同一条
    // 退化答案（给 0 而不是给 1）。
    return isfinite(j.value) ? j : dropped;
}

/// 一个失配因子是否落在 `[1/上界, 上界]` 这条**关于 1 乘法对称**的带里。
/// 🔴 判式必须是「两个方向都成立」，不许写成 `f < a || f > b` 的取反形态：后者对 NaN 恒
///    假 ⟹ NaN 被放行（NaN 与任何数比较都是 false）。旧口径的 NaN 是靠**上游算子**的
///    isfinite 护栏兜住的（跨函数依赖），现在这条带自己就堵得住。
bool restirGiWithinFactorBand(float factor, float limit)
{
    return factor >= 1.0 / limit && factor <= limit;
}

/// 两条失配轴的**合法性判点 + 就地钳制**，并把钳制后的合成值写回 `j.value`
/// （规格 §3.2 里跟着 Jacobian 的那条判据）。
/// @return false = 任一条轴超出自己的丢弃带 ⟹ **丢弃这条历史/邻居**（不钳：钳了就是把一个
///         可能来自完全不同表面的样本硬接进来，那是鬼影的直接来源）
/// @param j 只在返回 true 时才被就地钳制（三条字段同时更新：两条因子 + 由它们重新合成的
///         `value`）；返回 false 时调用点直接丢掉它，不读这些值
/// 🔴 **两条轴各自判、各自钳**，不许合并成对乘积的一次判断：距离轴的病是"这大概不是同一块
///    面"，朝向轴的病是"掠射处测度比发散"，同一条带喂不了两种病；而分开判之后，"这条被拒"
///    才归得清因（拒在哪条轴 = 哪一种几何）。每条轴的**丢弃带比钳制带宽**，留出"方向对但
///    幅度大"的余量（超出钳制界的照收，只是不再让它继续放大权重）。
/// 🔴 它与 `restirGiJacobian` 是**一对**（算 + 判）：退化给的那三个 **0** 必须由这里的两条带
///    丢掉（0 落在 `[1/9, 9]` 之外）。改任何一边的退化语义必须同时看另一边。
bool restirGiKeepJacobian(inout RestirGiJacobian j)
{
    if (!restirGiWithinFactorBand(j.dist, kJacobianDistDiscard))
        return false;
    if (!restirGiWithinFactorBand(j.cos, kJacobianCosDiscard))
        return false;
    j.dist = clamp(j.dist, 1.0 / kJacobianDistClamp, kJacobianDistClamp);
    j.cos = clamp(j.cos, 1.0 / kJacobianCosClamp, kJacobianCosClamp);
    j.value = j.dist * j.cos;
    return isfinite(j.value);
}

/// 天空样本的**精确**方向。
///
/// 🔴 天空样本的 `position = P + dir·tMax` 是一个"足够远"的假点，**不是**表面点：
///  ① 拿 `normalize(position − P_new)` 当方向 = 用有限距离近似无穷远，相机一动就偏，
///     且 tMax=1000 米在本场景（scale 0.01）里是"几乎整个 BVH"的量级，偏差不可忽略；
///  ② 可见性射线打到那个假点会**穿过整条场景**，把本来可见的天空样本判成遮挡。
/// 而 init 给天空样本存的 `hit.facing = −dir`（`restir_init.comp.slang` 的 miss 分支），
/// ⟹ 方向可以**逐字还原**：`dir = −facing`。距离则取 tMax（= 与 init 同一个远界）。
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
/// @param samplePos 样本的 **RT 空间**位置（TLAS 命中点；天空时不参与方向，方向来自存储法向）
/// @param storedNormal reservoir 的 `hit.facing`（天空 = −dir，几何 = 命中面法向）
/// @param sky 该样本是不是天空方向（元数据图 `.z`）
/// @param primaryPos 接收面位置，🔴 **必须与 samplePos 同空间**（调用点过 `sceneToRtSpace`，债-210）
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
/// @param storedNormal reservoir 的 `hit.facing`（天空 = −dir，几何 = 命中面法向）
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
/// ⚠ 采样密度本身**照旧**是真立体角密度 `p = cos/π`（`RestirGiStream::Push` 的 `est.weight = 1/p`、
///   `restirGiJacobian` 的测度对账都靠它，见文件头「为什么密度必须是真立体角密度」）。
///   本刀删的是"target 顺手乘一个 p"，**不是** p 这个量。
/// @param samplePos    样本世界位置（天空时不参与方向，见 `restirGiSampleDir`）
/// @param sampleRadiance reservoir 的 `est.incidence` = **裸入射 L**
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

/// 两个接收面是不是**同一块表面**（规格 §3.2 的表面匹配）。
///
/// 一条判据问两件互相独立的事，所以先各问一次、任一不过就拒（而不是把两个条件乘成一个数）：
///  ① 朝向对不对：`dot(ourNormal, theirNormal) >= normalTolerance`（点积越**大**越像同一个面，
///     比较方向照规格；NaN 在这里就被拒 —— `>=` 对 NaN 为假，后面的深度判据不会被求值）；
///  ② 距离对不对：**线性视深**的相对差（走上面那条共用的 `restirGiWithinRelativeTolerance`）。
/// 自己把这两条抄进调用点 = 第二个判据，而两条链的"同一个表面"该同松紧（temporal 与 spatial
/// 的接受率要可比，DI 链也吃这一条）。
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
/// @param normalTolerance 法向点积下限（规格 §5.2 的默认 0.6）
/// @param depthTolerance  相对视深容差（规格 §5.2 的默认 0.1 = 10%）；`<= 0` 按规格恒真
bool restirGiSameReceiverSurface(float3 ourNormal, float3 theirNormal, float ourDepth,
    float theirDepth, float normalTolerance, float depthTolerance)
{
    const bool sameOrientation = dot(ourNormal, theirNormal) >= normalTolerance;
    if (!sameOrientation)
        return false;
    return restirGiWithinRelativeTolerance(ourDepth, theirDepth, depthTolerance);
}

/// 时域邻域搜索的偏移图案 —— **已删除（2026-11-13，净室第四阶段 W5）**。
///
/// 这里原来是一张 8 项 3×3 环表（四角 + 四边中点）配 `(startIdx + i) & 7` 的环形轮转。
/// 它唯一的消费者是 `restir_temporal.comp.slang`，而那张表有三个可核对的毛病（"5 邻域"
/// 实际只扫 4 条 / `startIdx == 7` 时一条距离 1 的边中点都不试 / 半径序列先远后近），
/// 换成该文件里的 `temporalDiscOffset`（低差异圆盘：面积分层半径 + 黄金角推进）。
/// 空间那条（规格 §2.7 的 8192 项圆盘表）不受影响，图案与阈值语义两条链各自独立。
/// ⚠ 不许把它"顺手改小"回来：`tests/test_restir_gi.cppm` 有一组反向锚点（这五个名字与
///   那张 3×3 图案的任何一种写法一旦重新出现就红），而它判的是"图案换了"这件事在输出面
///   上**测不出来**的唯一理由 —— 静止机位下这条搜索整条不被行使。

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
// 🔴 空间契约（债-210）：`P` 与 `samplePos` **都必须是 RT 空间**的点。samplePos 来自 TLAS
//   命中（天然 RT），调用点的接收面 P 本来是渲染空间，必须先过 `sceneToRtSpace(P)` 再传进来；
//   否则 `samplePos − P` 混两个空间，射线起点也偏一个 rtgiGridShift（相机一动整片错）。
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
// 它是**估计量在这个像素上的不确定度**，不是被选中那个样本的属性 —— reservoir 的样本身份与
// `est.incidence` 描述的都是"那一个样本"，`est.weight` / `est.pooled` 描述"这一批候选的记账"，
// 而方差描述的是"这一批样本的散布"。三张图的 .xyz 与 .w 全部有主（`est.weight` /
// `est.pooled` / `est.tenure`），抢任何一格都是把两个概念压进
// 一个 float；而 `est.tenure`（规格 §2.1 的 `age`）是第 2 段 temporal 的 `maxReservoirAge`
// 要读的，明确不能占。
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
// （`hit.point`/`est.weight`、`hit.facing`/`est.pooled`、`est.incidence`/`est.tenure`），
// 而 `est.tenure`（规格 §2.1 的 `age`）是 temporal 的 `maxReservoirAge` 要读的。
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
