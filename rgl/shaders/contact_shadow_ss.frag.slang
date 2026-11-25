// contact_shadow_ss.frag.slang —— **接触阴影**的**屏幕空间档**（configs/shadow.lua 顶层
// `contact_shadow = "ss"`，默认 `"off"`）：每个像素从表面点沿**太阳方向**做**深度缓冲步进**
// （depth-buffer ray march），写一张 R8 可见度附件（1 = 亮、0 = 被遮挡），由 `light.frag`
// 乘到**直接光**的阴影因子上。
//
// ## 三档门与两份实现（本文件是其中的 "ss"）
//
// `contact_shadow ∈ { "off", "ss", "rt" }`（枚举，不是布尔：几档互斥用枚举 + 未知值 fail-fast，
// 项目纪律同 `ShadowMode`）。`"rt"` = `contact_shadow_rt.frag.slang`（沿太阳方向追一条 TLAS
// 短射线），`"ss"` = 本文件。**两档共用**同一条 pass（state = `contact_shadow`）、同一张 R8
// 附件、同一个 `light.frag` 施加点（binding 17/18）——差别只在**这份 SPV 里的射线怎么来**。
// 选哪份在**装配期**定（`addContactShadowEntry` 按档查 spec），不是运行期分支：那条教训原文在
// `light.frag.slang` 的 IZB_CONSUME 注释（运行时 flag 挡不住 slang 对源码差异的浮点重排）。
//
// 本档相对 rt 档的**唯一优势是不依赖 RT**：遮挡信息全部来自**本帧深度缓冲**，所以
// `rtgi.enabled = false` 也照样出活（rt 档蕴含那扇门，判点在
// `main:shadow_slots::contactTlasSlotOrThrow`）。画质上它**严格弱于** rt 档（下面两条已知边界），
// 换的是帧时间与依赖面。取舍表 → `docs/contact_shadow_plan.md`。
//
// 病是什么病（peter-panning 那条亮缝从哪来、为什么调小偏置只是换一种病）、为什么 AO 补不了、
// 为什么必须是**一条独立 pass** 而不是 `light.frag` 的第七个变体 —— 三段的完整版在
// `contact_shadow_rt.frag.slang` 文件头与 `docs/contact_shadow_plan.md`，此处不重抄一份
// （抄一份 = 给"改一处忘另一处"开第二个真相源）。
//
// ## 🔴 屏幕空间法的两条已知边界（不是 bug，是这一档的**定义**）
//
//  ① **屏幕外的遮挡体不产生接触阴影**。射线每一步都要把世界点投回屏幕去查深度，投出去
//     （`uv ∉ [0,1]` 或 `clip.w ≤ 0`）就**不知道**那里有没有东西。本实现选择「按可见处理」
//     （早退 = 1.0，方向是**少遮**不是多遮）。症状：贴着屏幕边缘的物体，其根部亮圈**在屏幕
//     内侧那一半**补得上、**朝屏幕外的那一半**补不上；物体轮廓之外、相机背后的遮挡体完全不算。
//     rt 档没有这条边界（它打真三维 TLAS）——这正是 rt 档存在的理由。
//  ② **深度不连续处靠 `thickness` 抑制假遮挡**。步进点 `Rw` 落在 A 物体前方、而它投影到的
//     屏幕位置的深度属于**背后很远**的 B 物体时，比较会判成「B 挡住了太阳」——那是**假遮挡**，
//     症状是物体轮廓外一圈脏边。`thickness` 是给比较留的容差（见下面那枚常量的实测理由），
//     它把「近处薄物体」与「远处背景」分开，但**分不开**「两个都薄的相邻面」。
//     反向的漏（真遮挡比 thickness 还厚）方向是**少遮**，不会画脏。
//
// ## 门关 = 逐位不变（本文件存在的红线）
//
// 门关（`contact_shadow = "off"`，出厂默认）时图里**没有**这条 pass，而 `light.frag` 的
// binding 17 指向 **1×1 白纹理**（`AssetTable::getTexture(0).heapSlot` = 纹理段首槽，契约在
// `texture_pool`）⟹ `SampleLevel` 恒返回 1.0 ⟹ `shadowFactor * 1.0` 是 **IEEE 精确**的
// （x·1.0 == x 逐位，对有限值与 ±0 都成立，而 shadowFactor ∈ [0,1]）⟹ 出厂截图锚逐位不变。
//
// ## 确定性（判据前提）
//
// 输入 = 像素自身的 G-buffer 量 + 本帧深度图 + 固定常量矩阵。**无帧号、无随机、无时域、
// 无去噪、无历史** ⟹ 同输入逐位同图，且逐帧同图。⚠ 与 rt 档同一条：本 pass 的确定性**依赖
// 深度缓冲自身确定**（TAA 抖动开着时深度内容随抖动变，但本 pass 与 light 吃**同一帧同一张**
// 深度 ⟹ 单帧内自洽，跨帧比较才需要关抖动）。
//
// ## 绑定面（避让 `scene.slang` 的 22 起整号段）
//
//   4 = depth（eD32Sfloat 的 eDepth aspect，`SampleLevel` + point sampler）
//   5 = point sampler（深度图**不可过滤**，与 SSAO / RTAO / light 共用
//       `SamplerLibrary::ensurePointSampler` 那枚）
//   6 = `gbuffer_position`（RGBA32F，**渲染相对空间**，`Load` 直取）
//   7 = `gbuffer_normal`（RG16_SNORM oct 法线，`Load` 直取）
//  22 = `scene.slang` 的 `sceneHeader`（`import scene` 带出：`readSceneLight` 的 direction /
//       eyePos，以及 `worldFromDepth` 吃的 `skyInvVP`）
//  31 = `scene.slang` 的 `sceneSsr`（`.viewProj` = 步进点投回屏幕的正向矩阵；
//       `.params.x` = `SceneBounds.radius` = 尺度锚点。**一个调参系数都不读**）
//
// 🔴 **6/7 与 rt 档同号、4/5 是本档独有**：装配层 `addContactShadowEntry` 一次把**并集**
// （4/5/6/7/8）绑好、由 `bakeBindingMappings` 按 SPV 真声明的集合裁（批 M）——号若两档各立一套，
// 「并集一次绑好」这条就塌成「按档各写一份 binding」，而两份 binding 漂移不报错。
// 号不一致的后果**不是静默读错堆槽**：C++ 写 4 而 shader 声明 5 ⟹ 4 被裁掉、5 声明了却没有
// mapping ⟹ 启动期 `VUID-VkShaderCreateInfoEXT-flags-11292` **当场炸**（响亮），不是静默读错。
// 🔴 图侧前提 = `decorateContactShadowPass(desc, /*wantsDepthInput=*/true)` 给这条 pass 声明了
// depth 的 sampleRead。少了那条声明，布局保证就来自「没人中途写它」的巧合而不是图
// （`decorateSsrPass` 记的「延迟引信」同因），VVL 直接报布局不符。
// 🔴 本档**不**读 `rtgiGridShift`：屏幕空间法全程住**渲染相对空间**（G-buffer 与深度缓冲的原生
// 空间），不做「渲染原点 → RT 原点」那次平移——那是 rt 档追 TLAS 才需要的事。

import scene;  // readSceneLight（binding 22 头区，取 direction 与 eyePos）+ worldFromDepth
              // （binding 22 的 skyInvVP，抖动后口径）+ uvFromClip / mulM（列组合惯例）
              // + readSsrViewProj / readSsrParams（binding 31）+ octDecode（法线解码单一来源）

[[vk::binding(4, 0)]] Texture2D<float> depthTex;
[[vk::binding(5, 0)]] SamplerState pointSampler;
[[vk::binding(6, 0)]] Texture2D<float4> positionTex;
[[vk::binding(7, 0)]] Texture2D<float2> normalTex;

// ---- 调参常量（口径见文件头；尺度锚点全部 = 本值 × SceneBounds.radius，同两条 AO 通道）----
//
// 🔴 **为什么一律是「场景半径的比例」而不是米数**（逐字继承 rtao.frag 那条实测）：交付场景
// `models/bistro_exterior.glb` **不在真实米制下**（世界半径实测 1.176，1 世界单位 ≈ 30 m）。
// 写死「0.5 米」= 世界 0.5 = 场景半径的 43% ⟹ 每一步都判成被挡 ⟹ 整幅压黑。
// 尺度锚点 `readSsrParams().x` = `SceneBounds.radius` 是项目里既有的「尺度无关参数锚点」单一来源
// （SSR 的 maxDistance/thickness/bias、湿面 puddleFreq、RTAO 的三枚系数都吃同一颗球）。
// 写端每帧**无条件**填（`fillTuningTail` 不看 ssr 门）⟹ SSR 关着也有值。
// 空场景 radius = 0 ⟹ tMax = 0 ⟹ 下面显式早退 ⟹ 可见度 1（失效方向 = 「不压暗」，不是「压黑」）。
//
// 下面四枚（range / lift / tMin / fade）**与 rt 档逐字同值**：两档要抓的是**同一条缝**，
// 语义不同的只有 `thickness` 这一枚（rt 档没有深度可量，用不上它）。改一枚就两档一起改，
// 否则「ss vs rt 差分」测到的会是两套参数而不是两种算法。

// 射线远界 = **本值 × 场景半径** ≈ 0.4% R ≈ 14 cm（按 1 单位 ≈ 30 m 折算）。
// 取值理由：peter-panning 那条缝的**实测宽度约 7 mm**（= 7 mm / 30 m ≈ 2.3e-4 世界单位），
// 本值给到它的 ~20 倍余量。为什么不留更小的一档：远界同时是「多远以内的遮挡才算接触」这个
// **语义**本身，收到 2× 缝宽会让斜面上被投影偏置推开的真遮挡漏掉；为什么不给更大：超过这个量级
// 就该由阴影图自己负责（它有级联分辨率），再远就不是「接触」了。
static const float kContactRangeRadii = 0.004;

// 自交抬升 = **本值 × 场景半径** ≈ 3.5 mm，沿法向把步进原点抬起。
// 🔴 **不许照抄 RTAO 的 0.003**（≈ 3.5 cm）：那一枚是给 AO 用的，而本 pass 要抓的缝**恰好就是**
// 那条接触带，抬 3.5 cm = 把 7 mm 的缝连同它要抓的遮挡一起抬过去。屏幕空间档还多一条理由：
// 原点抬出去以后**更容易投出屏幕**（边界 ① 被放大），所以这一枚只能比 rt 档更保守，不能更松。
static const float kContactLiftRadii = 0.0001;

// 自交地板 = **本值 × 远界**（抬升之后仍留一道缝，防 P 恰好落在三角形上时的零距离命中）≈ 0.3 mm。
// 🔴 **不许照抄 RTAO 的 `kAoTMinFraction = 0.05`**：0.05 × 远界在 RTAO 那一档是 7 mm，
// 而 7 mm **正好等于**本 pass 要抓的缝宽 ⟹ 地板把要抓的东西整条划进「不算命中」区。
static const float kContactTMinFraction = 0.002;

// 淡出起点：命中距离超过远界的 **60%** 开始把遮挡淡出到 1.0。
// 存在的理由 = `tMax` 处有一条**硬边**：一条差 0.1 mm 的射线要么算命中（vis 直接掉到 0）
// 要么不算（vis = 1），而地面在世界里的深度噪声就有那个量级 ⟹ 桩底一圈变成椒盐。
// 0.6 = 与 rt 档同值（两档的淡出曲线必须一致，否则 ss/rt 差分混进参数差）。
static const float kContactFadeStart = 0.6;

// 遮挡厚度容差 = **本值 × 场景半径** ≈ 7 mm。**本档独有的一枚**（rt 档无深度可量）。
//
// 比较式是「深度缓冲反解出的那个世界点，比本步的采样点**更靠近相机**吗」。两件事同时发生：
//  · 深度缓冲是 **D32**、且在渲染相对空间里反解（|P| 量级 1e-1），远平面附近的**非线性**分布
//    让远处同一像素差对应的世界距离暴涨 ⟹ 没有容差时，远处地面会成片判成「被自己挡住」。
//  · 反过来，容差就是「多厚的东西才算遮挡」——本值 ≈ 7 mm，而画面里最近的遮挡体（黑桩）直径
//    实测约 2 cm ⟹ 桩挡得住；背景墙在桩后面 **≫** 7 mm，被轮廓处的深度跳变采到时判成
//    「背景比采样点远」⟹ 不产生假遮挡（边界 ② 的那一侧）。
//  ⚠ 0.0002 是**首版取值，未做扫描**。它的失效方向要说清：调**大** = 薄物体整体不再产生接触
//  阴影（漏，画面回到出厂），调**小** = 轮廓外脏边（多遮，肉眼先看到的是桩两侧的黑牙）。
//  改它前先跑 `build/rgl/contact_ab.py` 的量出来的那两条裁片（配方 → docs/contact_shadow_plan.md
//  §验收），别拿「看起来差不多」定档。
static const float kContactThicknessRadii = 0.0002;

// 步数。平方分布（下面 `f*f`）把样本压向近处：16 步的实际落点（**闭式算术，不是实测**，
// 按 t/tMax = ((i+0.5)/16)²、tMax ≈ 14 cm 折算成毫米）是
//   i=0 → 0.14 mm   i=1 → 1.2 mm   i=2 → 3.5 mm   i=3 → 6.9 mm   i=4 → 12 mm
//   i=7 → 43 mm     i=11 → 111 mm  i=15 → 138 mm
// ⟹ 前四步就覆盖 0–7 mm 这条**要抓的缝**（这就是平方分布而不是均匀分布的全部理由：均匀分布
// 第一步在 8.8 mm，缝宽的一半都踩不到），而远端稀疏只损失淡出的平滑度（有 fade 兜着）。
// 16 = 首版取值：与 RTAO 的 4 条射线相比本 pass 每像素 16 次**屏幕采样**（无 BVH 遍历），
// 每次 = 一次投影 + 一次 `SampleLevel` + 一次反解。帧时间读数 → docs/contact_shadow_plan.md。
static const uint kContactSteps = 16u;

// 天空判据阈值（G-buffer position 清 0 = 无几何）。形态与 rt 档同款，阈值取 1e-12 的理由
// 逐字同那边（位置清的是精确 0；渲染相对空间里 |P| 小 = 表面离相机近，取 1e-10 那一档会把
// 「真的贴在相机前」的表面误判成天空 = 漏，比反过来好）。
// 🔴 尺度裁决 = **无量纲数值零判据，不动**（判定全文 → `contact_shadow_rt.frag.slang::kSkySqEps`）。
static const float kSkySqEps = 1e-12;

// 远平面判据：深度 = 远平面清值 ⟹ 该屏幕位置无几何 ⟹ 谈不上遮挡。0.9999 而非 ==1.0
// （clear 值位级未必精确是 1），逐字同 ao.frag / rtao.frag。
static const float kFarDepth = 0.9999;

struct ContactShadowInput
{
    float4 position : SV_Position;  // 像素中心（framebuffer 坐标，xy 可直接当像素号）
    float2 uv       : TEXCOORD0;   // light.mesh 透传的 framebuffer 对齐 uv（本 shader 不读它：
                                   // 步进点的 uv 是**每步现算**的，不是像素 uv）
};

/// 沿太阳方向做定长屏幕空间步进。命中 ⟹ 返回按距离淡出的可见度；未命中 / 步出屏幕 ⟹ 1.0。
/// 拆成函数而不是写在 main 里：main 因此只负责「取输入 + 早退」，循环体单独可读、
/// 认知复杂度也过 `tools/checks` 那道闸（阈值按函数 extent 算）。
/// @param origin  步进起点（渲染相对空间，已沿法向抬升）
/// @param L       单位太阳方向（**指向**太阳）
/// @param eyePos  相机眼点（渲染相对空间，`readSceneLight().eyePos`，与 P 同空间）
/// @param tMin    自交地板
/// @param tMax    远界（> 0，由调用方保证）
/// @param thickness 遮挡厚度容差（世界单位，**最小**视深差）
/// @param vp      本帧**抖动后** proj·view（与深度缓冲配套的那一枚，见文件头绑定面 31 号）
float marchContact(float3 origin, float3 L, float3 eyePos, float tMin, float tMax,
	float thickness, ObjectMatrix vp)
{
    [unroll]
    for (uint i = 0u; i < kContactSteps; ++i)
    {
        // 平方分布：近处密、远处疏（落点表 → kContactSteps 的注释）。
        const float f = (float(i) + 0.5) / float(kContactSteps);
        const float t = tMin + (tMax - tMin) * (f * f);
        const float3 Rw = origin + L * t;

        // 投回屏幕。`clip.w <= 0` = 采样点跑到相机**背后**，此时 uv 无意义（`uvFromClip` 的
        // 段头明写「调用方须自行判」）；t 单调递增 ⟹ 一旦到背后就不会再回前面，break 而非 continue。
        const float4 clip = mulM(vp, float4(Rw, 1.0));
        if (clip.w <= 0.0)
            break;
        const float2 uv = uvFromClip(clip);
        // 屏幕外 = **不知道**（边界 ①）。按可见处理并 break：继续往外走只会更不知道。
        if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0)
            break;

        const float d = depthTex.SampleLevel(pointSampler, uv, 0.0).r;
        if (d >= kFarDepth)
            continue;  // 该屏幕位置是天空：没有几何，也就没有遮挡，**下一步**照走
        const float3 Qw = worldFromDepth(uv, d);

        // 比较用**视距**而不是世界 z：射线是斜的，比世界坐标的某个分量会随太阳仰角漂。
        // 只判**下界**（`thickness`）：缓冲里的几何确实更靠近相机（不是自交/量化噪声）就是遮挡。
        // ⚠ 刻意**不加**「视深差上限」那道护栏（2026-11-07 撤掉，理由记在这）：它当时被当成
        // 「路缘竖直端面的假遮挡」的修法，但根因其实是 rt 档的 `rtOrigin` 零值（债-187），
        // 而 ss 档被它删掉的 992 px 里 93% 落在偏置归零影响域内 = **真实缝隙**（读数 →
        // docs/contact_shadow_plan.md §7.2b）。轮廓处的深度跳变由 `thickness` 单条件负责。
        const float viewDelta = length(Rw - eyePos) - length(Qw - eyePos);
        if (viewDelta > thickness)
            return smoothstep(kContactFadeStart, 1.0, t / tMax);
    }
    return 1.0;
}

[shader("fragment")]
float main(ContactShadowInput input) : SV_Target
{
    const int2 px = int2(input.position.xy);
    // 渲染相对空间（G-buffer 与深度缓冲的原生空间）。天空像素 = 位置清 0，与 light.frag 同款判据。
    const float3 P = positionTex.Load(int3(px, 0)).xyz;
    if (dot(P, P) < kSkySqEps)
        return 1.0;

    // 法向解码走 `scene.slang::octDecode` **单一来源**（light.frag / ssr_trace / rtgi_trace /
    // rtao 都吃它）。自己猜一份（例如 z = sqrt(1-dot(n,n))）在半个球面上是翻转的。
    const float3 N = octDecode(normalTex.Load(int3(px, 0)).xy);

    // 太阳：`SceneLight::direction` 是**照射方向**（光从太阳射向场景），步进要找的是遮挡物，
    // 遮挡在「朝着太阳去」的那一侧 ⟹ 取反。
    const float3 L = -normalize(readSceneLight().direction);

    // 背向太阳的面：太阳对它的光照贡献本来就是 0（Lambert 钳到 0），接触阴影乘不乘都不该改变
    // 成片。而**不判这一条**会让它去走一条「从背面抬起 3.5 mm、方向又指回自己所在平面」的步进
    // ——掠射时那条线在远界内打中自己所在平面的概率不低，症状是**暗面**出现脏影。
    // 判它还有一个副作用要说清：本附件今天乘在**所有**直接光的阴影因子上（见 light.frag 的
    // 已知边界），所以这一格「背向太阳 ⟹ 1.0」对非太阳灯是**少遮**，不是多遮。
    if (dot(L, N) <= 0.0)
        return 1.0;

    // 三枚尺度量全部从场景包围球半径导出（理由 → 上面几枚常量的声明）。
    const float sceneRadius = readSsrParams().x;
    const float tMax = kContactRangeRadii * sceneRadius;
    // 空场景 / boundsSystem 本帧还没聚合 ⟹ radius = 0 ⟹ 远界 0。显式早退：一是让
    // `smoothstep(..., t / tMax)` 不在实现差异里出 NaN，二是 `thickness` 同乘本值、
    // 为 0 时比较退化成「严格更近就算挡」。
    if (tMax <= 0.0)
        return 1.0;

    return marchContact(P + N * (kContactLiftRadii * sceneRadius), L,
        readSceneLight().eyePos, tMax * kContactTMinFraction, tMax,
        kContactThicknessRadii * sceneRadius, readSsrViewProj());
}
