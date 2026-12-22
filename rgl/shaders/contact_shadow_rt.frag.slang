// contact_shadow_rt.frag.slang —— **接触阴影**的**光追档**（configs/shadow.lua 顶层
// `contact_shadow = "rt"`，默认 `"off"`）：每个像素从表面点沿**太阳方向**追**一条短射线**，
// 写一张 R8 可见度附件（1 = 亮、0 = 被遮挡），由 `light.frag` 乘到**直接光**的阴影因子上。
//
// ## 三档门与两份实现（本文件是其中的 "rt"）
//
// `contact_shadow ∈ { "off", "ss", "rt" }`（枚举，不是布尔：几档互斥用枚举 + 未知值 fail-fast，
// 项目纪律同 `ShadowMode`）。`"ss"` = `contact_shadow_ss.frag.slang`（屏幕空间深度步进），
// `"rt"` = 本文件。**两档共用**同一条 pass（state = `contact_shadow`）、同一张 R8 附件、
// 同一个 `light.frag` 施加点（binding 17/18）——差别只在**这份 SPV 里的射线怎么来**。
// 选哪份在**装配期**定（`addContactShadowEntry` 按档查 spec），不是运行期分支：那条教训原文在
// `light.frag.slang` 的 IZB_CONSUME 注释（运行时 flag 挡不住 slang 对源码差异的浮点重排）。
//
// 本档相对 ss 档的**唯一画质优势**：射线打的是真三维 TLAS ⟹ **屏幕外的遮挡体也算遮挡**。
// ss 档在物体轮廓外那圈只能"不知道"（投出屏幕 = 按可见处理），本档能给出答案。
// 代价 = **蕴含 `rtgi.enabled`**（TLAS 只有一条来路，见下面绑定面那条），以及逐像素一条
// inline ray 的固定开销。两档的取舍表与帧时间读数 → `docs/contact_shadow_plan.md`。
//
// ## 治的是什么病（债-178，台账在 docs/还债总账.md）
//
// 阴影图在「物体与地面交界」那一圈**永远不暗**（peter-panning）。它不是 bug 而是抗痤疮手段的
// 代价：`kShadowDepthBiasWorld`（世界光深偏置）与 `kShadowNormalOffsetScale`（采样点沿法线偏移）
// 把每个片元的比较点从真实交点推开一段，推开的距离在掠射面上被放大成一条看得见的亮缝。
// 实测：两枚常数**同时**归零 ⟹ 影子贴到桩底、同臂全图 33.5% 像素变化而地面长出痤疮。
// ⟹ 深度比较必须偏置，调小只是换一种病 ⟹ 这条缝在阴影图这一侧补不回来，只能**另给一路遮挡**。
//
// ## 为什么 AO 补不了、为什么必须是一条独立 pass
//
// 出厂 `ao.in_lighting = true` 之后 SSAO/RTAO 只乘在 **IBL 漫反射**或 **GI 间接漫反射**上，
// **直接光那一项不过 AO**（施加点选路 → `light.frag` 的 AO 施加点段 + `readAoMode`）。
// 而这条亮缝正是**直接光**的缺陷 ⟹ 遮蔽必须乘在直接光上。裁决原文 =
// `docs/rtgi_plan.md` §4.3「按光照项分工」表里「直接光 | 阴影贴图（接触阴影缺）| 该 —— 补接触」
// 那一格，本文件是它的实现体。
//
// 为什么不塞进 `light.frag` 直接追射线（主 agent 定的形态，理由记在这里免得被推翻）：
//  ① `light.frag` 有 **六个 SPV 变体**（原版 / IZB / PCSS / EVSSM / 及其组合），在里面加一条
//     射线 = 六个变体全部重编、全部要重立锚；而本 pass 是一条**新 pass**，门关 = 图里根本没有
//     它 = 出厂形态**结构性**不变（与 velocity / ssr / rtao 同一条「门关 = 不调装饰器」的纪律）。
//  ② 施加点与代价不同轴：本 pass 的产物是一张可回读、可截图差分的**独立附件**，
//     「接触阴影有没有生效」不靠肉眼在成片里找一条缝。
//  ③ 门开时 `light.frag` 只多**一次纹理采样**（binding 17），不多一条射线 —— 逐像素的射线预算
//     与光照 pass 解耦，将来加第二条射线（半影软度）不动光照。
//
// ## 门关 = 逐位不变（本文件存在的红线）
//
// 门关（`contact_shadow = "off"`，出厂默认）时图里**没有**这条 pass，而 `light.frag` 的
// binding 17 指向 **1×1 白纹理**
// （`AssetTable::getTexture(0).heapSlot` = 纹理段首槽，契约在 `texture_pool`）
// ⟹ `SampleLevel` 恒返回 1.0 ⟹ `shadowFactor * 1.0` 是 **IEEE 精确**的（x·1.0 == x 逐位，
// 对有限值与 ±0 都成立，而 shadowFactor ∈ [0,1]）⟹ 出厂截图锚逐位不变。
// ⚠ 这条红线**与档无关**：`"ss"` 档同样靠「门关 = 不调装饰器」成立，两档各自还要各立一张
// 门开图（同一附件名、同一施加点 ⟹ 两档的图**可以**互相比对，见验收表）。
//
// ## 确定性（判据前提，逐字同 rtao.frag）
//
// 一条射线、方向 = 太阳方向、原点 = 像素自身的 G-buffer 量 ⟹ 输入只有像素下标与固定常量。
// **无帧号、无随机、无时域、无去噪** ⟹ 同输入逐位同图，且逐帧同图（比 RTAO 更强一档：
// RTAO 至少还有像素哈希做 Cranley–Patterson 平移，本 pass 连哈希都没有）。
//
// ## 绑定面（避让 `scene.slang` 的 22 起整号段）
//
//   6 = `gbuffer_position`（RGBA32F，**渲染相对空间**，`Load` 直取不占 sampler）
//   7 = `gbuffer_normal`（RG16_SNORM oct 法线，`Load` 直取）
//   8 = TLAS（`RtgiBake::traceSlots()->tlas` 槽，烘焙持有，与 RTAO / 点光阴影同一枚，**不另建**）
//  22 = `scene.slang` 的 `sceneHeader`（`import scene` 带出：`readSceneLight().direction`）
//  31 = `scene.slang` 的 `sceneSsr`（**只取 `.x` = `SceneBounds.radius` 这一枚尺度锚点**）
//  35 = `scene.slang` 的 `rtgiParams`（只取 `rtgiGridShift.xyz` = 渲染原点 → RT 原点的平移）
//
// 🔴 **6/7/8 这三个号是 ss 档与 rt 档的公共号段**（ss 档另用 4 = depth / 5 = point sampler，
// 本档两者都不声明）。为什么两档要共用 6/7：装配层 `addContactShadowEntry` 一次把**并集**
// （4/5/6/7/8）绑好、由 `bakeBindingMappings` 按 SPV 真声明的集合裁（批 M）——号若两档各立一套，
// 「并集一次绑好」这条就塌成「按档各写一份 binding」，而两份 binding 漂移不报错。
// 号不一致的后果**不是静默读错堆槽**：C++ 写 6 而 shader 声明 7 ⟹ 6 被裁掉、7 声明了却没有
// mapping ⟹ 启动期 `VUID-VkShaderCreateInfoEXT-flags-11292` **当场炸**（响亮），不是静默读错。
// 描述符类型也不在 C++ 侧表态：堆槽里躺着什么就是什么（TLAS 那枚由烘焙用
// `eAccelerationStructureKHR` + pAddressRange 写入，见 rtgi_bake_gpu::writeBakeDesc）。
//
// ## 未覆盖（写不出单测的部分与替代判据）
//
// 本文件是 GPU 侧代码，`just test` 那层（零设备）**跑不到** ⟹ 它没有单元测试。
// 替代判据三条，逐条都是实机跑的：
//  ① 门开/门关**截图差分**：亮圈必须变暗。亮圈的**位置不是猜的**——把 `depthBias`
//     （= `kShadowDepthBiasWorld` 逐级换算值）与 `shadowParams.x`（= `kShadowNormalOffsetScale`）
//     同时归零跑一张，与出厂图差分，**变暗处就是那条缝**（偏置把比较点推开多远，缝就有多宽）。量具
//     `build/rgl/contact_ring_probe.py`，读数 → docs/contact_shadow_plan.md §验收。
//     ⚠ 裁片坐标必须是**量出来的**：坐标一猜，「没效果」与「没压到位置」在差分里长得一模一样
//     （本刀第一版就栽在这里，两枚裁片 0 差异像素被读成了「pass 没生效」）。
//  ② VVL / VUID：门开跑 `--sync` 臂，**不许新增不同图的**错误（既有基线 = 门开门关各 10 条同图
//     的深度图 `WRITE_AFTER_WRITE`，不是本刀引入）；binding 号接错在这里以 11292 出声；
//  ③ 确定性：同命令同绝对帧跑两次逐位相同（本 pass 无时域 ⟹ 这条是**硬**判据，不是统计判据）。
// 纯算术对偶（「给定 hitT/tMax 该出多少可见度」）没有 CPU 版：那三行 smoothstep 的全部风险在
// **常量的物理含义**（抬升量会不会把要抓的缝一起抬掉），而那件事只有实机能答，CPU 对偶答不了
// 就等于给推测盖一个「实测」的章 —— 所以**不写**那种看起来有测试、实际什么也没验的对偶。

import scene;  // readSceneLight（binding 22 头区，取 direction）+ readSsrParams（binding 31，
              // 只取 .x = SceneBounds.radius 当尺度锚点）+ readRtgiParams（binding 35，只取
              // rtgiGridShift.xyz 做「渲染相对 → RT 原点」平移）+ octDecode（G-buffer 法线解码单一来源）

[[vk::binding(6, 0)]] Texture2D<float4> positionTex;
[[vk::binding(7, 0)]] Texture2D<float2> normalTex;
[[vk::binding(8, 0)]] RaytracingAccelerationStructure g_tlas;

// ---- 调参常量（口径见文件头；尺度锚点全部 = 本值 × SceneBounds.radius，同 rtao.frag）----
//
// 🔴 **为什么一律是「场景半径的比例」而不是米数**（逐字继承 rtao.frag 那条实测）：交付场景
// `models/bistro_exterior.glb` **不在真实米制下**（世界半径实测 1.176，1 世界单位 ≈ 30 m）。
// 写死「0.5 米」= 世界 0.5 = 场景半径的 43% ⟹ 每条射线都打中东西 ⟹ 整幅压黑。
// 尺度锚点 `readSsrParams().x` = `SceneBounds.radius` 是项目里既有的「尺度无关参数锚点」单一来源
// （SSR 的 maxDistance/thickness/bias、湿面 puddleFreq、RTAO 的三枚系数都吃同一颗球）。
// 写端每帧**无条件**填（`fillTuningTail` 不看 ssr 门）⟹ SSR 关着也有值。
// 空场景 radius = 0 ⟹ tMax = 0 ⟹ 下面显式早退 ⟹ 可见度 1（失效方向 = 「不压暗」，不是「压黑」）。

// 射线远界 = **本值 × 场景半径** ≈ 0.4% R ≈ 14 cm（按 1 单位 ≈ 30 m 折算）。
// 取值理由：peter-panning 那条缝的**实测宽度约 7 mm**（= 7 mm / 30 m ≈ 2.3e-4 世界单位），
// 本值给到它的 ~20 倍余量。为什么不留更小的一档：远界同时是「多远以内的遮挡才算接触」这个
// **语义**本身，收到 2× 缝宽会让斜面上被投影偏置推开的真遮挡漏掉；为什么不给更大：超过这个量级
// 就该由阴影图自己负责（它有级联分辨率），再远就不是「接触」了。
// ⚠ 与 RTAO 的 `kAoTRangeRadii = 0.0015` 差 ~2.7 倍是**有意的**：AO 要的是「贴着这个点的球内有
// 没有东西」（环境积分），本 pass 要的是「太阳方向上 14 cm 内有没有东西」（定向遮挡），两个量
// 本来不同轴，凑成同一个数才是巧合。
static const float kContactRangeRadii = 0.004;

// 自交抬升 = **本值 × 场景半径** ≈ 3.5 mm，沿法向把射线原点抬起。
// 🔴 **不许照抄 RTAO 的 0.003**（≈ 3.5 cm）：那一枚是给 AO 用的，RTAO 文件头记的实测是
// 「开阔地面的命中数 0.859/4 → 抬升后 0.186/4」——它抬掉的是**自遮挡**，代价是接触带也从
// 1.292 降到 1.105（只掉 14%，AO 是低频项，掉得起）。本 pass 要抓的缝**恰好就是**那条接触带，
// 抬 3.5 cm = 把 7 mm 的缝连同它要抓的遮挡一起抬过去 ⟹ 画面看起来「什么都没变」而日志一切正常，
// 正是本项目反复登记的那种「看起来已完工的半吊子」。取 1e-4 = RTAO 的 1/30，仍大于
// G-buffer 位置的 float32 量化噪声（渲染相对空间下 P 的量级 ~1e-1，ulp ~6e-9，差 5 个数量级）。
static const float kContactLiftRadii = 0.0001;

// 自交地板 = **本值 × 远界**（抬升之后仍留一道缝，防 P 恰好落在三角形上时的零距离命中）≈ 0.3 mm。
// 🔴 **不许照抄 RTAO 的 `kAoTMinFraction = 0.05`**：0.05 × 远界在 RTAO 那一档是 7 mm，
// 而 7 mm **正好等于**本 pass 要抓的缝宽 ⟹ 地板把要抓的东西整条划进「不算命中」区。
// 取 0.002（≈ 0.3 mm）：只挡「射线原点与三角形共面」这一种退化命中，不挡任何真实遮挡。
static const float kContactTMinFraction = 0.002;

// 淡出起点：命中距离超过远界的 **60%** 开始把遮挡淡出到 1.0。
// 存在的理由 = `tMax` 处有一条**硬边**：一条差 0.1 mm 的射线要么算命中（vis 直接掉到 0）
// 要么不算（vis = 1），而地面在世界里的深度噪声就有那个量级 ⟹ 桩底一圈变成椒盐。
// smoothstep 把「命中/未命中」的二值改成「越远的遮挡越弱」，同时保住近处（hitT ≪ tMax）
// 仍然是**全黑**（接触阴影该黑）。0.6 = 首版取值，未做扫描；改它前先跑
// docs/contact_shadow_plan.md §验收 里那两条裁片的 mean luma 读数。
static const float kContactFadeStart = 0.6;

// VkRayFlagsKHR 的 NONE 位（恒 0 = 不赌绕序），逐字同 rtao.frag / rtgi_trace
// （权威位图只有一份，在 rtgi_probe_impl 的 kProbeRayFlagsNone 注释）。
static const uint kContactRayFlagsNone = 0u;

// 天空判据阈值：G-buffer position 清 0 = 无几何。形态与 `light.frag` 的 sky 判据同款
// （那边是 `dot(P, P) < 1e-10`），阈值**刻意取更小的一档**：位置清的是精确 0，任何非零阈值
// 都判得对；而渲染相对空间里 |P| 小 = 表面离相机近，取 1e-10（|P| < 1e-5 个单位）会把
// 「真的贴在相机前」的表面误判成天空。误判成天空 = 该像素没有接触阴影（漏），比反过来好。
// 🔴 尺度裁决 = **无量纲数值零判据，不动**（2026-11-17 世界单位归一到米）。它是"清 0 与否"的
//    机器精度判据，不是世界长度：世界 ×100 后它对应的**物理**尺寸随单位一起变（旧 |P|<1e-5 单位
//    = 1 mm，现在 = 10 µm），而**判据本体不变**（清的是精确 0，两边都差着好几个数量级）。
//    ⚠ 旧注释在这里写过"≈ 0.3 mm"那种物理换算——那是把微缩世界的单位当米读出来的，已删；
//      再要物理读数就按"× 当前米每单位"现算，别抄。
static const float kSkySqEps = 1e-12;

struct ContactShadowInput
{
    float4 position : SV_Position;  // 像素中心（framebuffer 坐标，xy 可直接当像素号）
    float2 uv       : TEXCOORD0;   // light.mesh 透传的 framebuffer 对齐 uv（1:1）
};

[shader("fragment")]
float main(ContactShadowInput input) : SV_Target
{
    const int2 px = int2(input.position.xy);
    // 渲染相对空间（G-buffer 的原生空间）。天空像素 = 位置清 0，与 light.frag 同款判据。
    const float3 P = positionTex.Load(int3(px, 0)).xyz;
    if (dot(P, P) < kSkySqEps)
        return 1.0;

    // 射线要在 **RT 原点空间**追（TLAS 的实例矩阵住那个空间，烘焙时冻结的那枚原点），
    // 而 P 住**渲染相对**空间 ⟹ 平移 `rtgiGridShift.xyz`（= 渲染原点 − RT 原点）。
    // 🔴 用 `rtgiGridShift` 而**不是** `surfaceParams.yzw`：那三个分量装的是**同一个差**，
    // 但它的门是 `surfaceConsume`（门关**写 0** 是它有单测钉的既有契约，见
    // render_list_scene_tail.cppm 的 surfaceParams 段）；`rtgiGridShift.xyz` 是**无条件写**的
    // （同文件 :245）。拿 `surfaceParams.yzw` = 让接触阴影的正确性挂在别人家的门上。
    const float3 P_rt = P + readRtgiParams().rtgiGridShift.xyz;

    // 法向解码走 `scene.slang::octDecode` **单一来源**（light.frag / ssr_trace / rtgi_trace /
    // rtao 都吃它）。自己猜一份（例如 z = sqrt(1-dot(n,n))）在半个球面上是翻转的。
    const float3 N = octDecode(normalTex.Load(int3(px, 0)).xy);

    // 太阳：`SceneLight::direction` 是**照射方向**（光从太阳射向场景），射线要找的是遮挡物，
    // 遮挡在「朝着太阳去」的那一侧 ⟹ 取反。
    const float3 L = -normalize(readSceneLight().direction);

    // 背向太阳的面：太阳对它的光照贡献本来就是 0（Lambert 钳到 0），接触阴影乘不乘都不该改变
    // 成片。而**不判这一条**会让它去追一条「从背面抬起 3.5 mm、方向又指回自己所在平面」的射线
    // ——掠射时那条射线在远界内打中自己所在平面的概率不低，症状是**暗面**出现脏影。
    // 判它还有一个副作用要说清：本附件今天乘在**所有**直接光的阴影因子上（见 light.frag 的
    // 已知边界），所以这一格「背向太阳 ⟹ 1.0」对非太阳灯是**少遮**，不是多遮。
    if (dot(L, N) <= 0.0)
        return 1.0;

    // 三枚尺度量全部从场景包围球半径导出（理由 → 上面三枚常量的声明）。
    const float sceneRadius = readSsrParams().x;
    const float tMax = kContactRangeRadii * sceneRadius;
    // 空场景 / boundsSystem 本帧还没聚合 ⟹ radius = 0 ⟹ 远界 0。显式早退而不是让
    // TraceRayInline 去判 TMin == TMax：那会让下面 `hitT / tMax` 在实现差异里出 NaN。
    if (tMax <= 0.0)
        return 1.0;

    RayDesc rd;
    rd.Origin = P_rt + N * (kContactLiftRadii * sceneRadius);
    rd.Direction = L;
    rd.TMin = tMax * kContactTMinFraction;
    rd.TMax = tMax;

    RayQuery<kContactRayFlagsNone> q;
    q.TraceRayInline(g_tlas, kContactRayFlagsNone, 0xFFu, rd);
    q.Proceed();
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
        return 1.0;  // 远界内无遮挡 = 全亮

    // 命中 ⟹ 按**命中距离**淡出：越近的遮挡越实（近处仍是 0 = 全黑），越接近远界越弱，
    // 到 tMax 处恰好回到 1.0 ⟹ 远界不产生硬边（理由 → kContactFadeStart）。
    const float hitFraction = q.CommittedRayT() / tMax;
    return smoothstep(kContactFadeStart, 1.0, hitFraction);
}
