// rtgi_skynee.comp.slang —— 实时 RTGI 链的**天空亮格显式采样**（门 `rtgi.sky_nee`，方案 2：独立图内 pass）。
//
// ## 这一刀只回答一个问题
//
// **把天空表里最亮的那一格从余弦采样里拿掉、改成一根确定性阴影射线，水波纹压不压得住。**
// 机理（与 `rtgi_trace.comp.slang::kRaysPerPixel` 那条记的同一条，这里补的是它没治掉的那一半）：
// GI 的 L 是**重尾**量——同一个像素要么命中几何 L≈0.5、要么打到天空 L≈400（bistro 实测最大面均值
// 401.2 对全天空平均 0.78）。8 spp 的余弦采样把**平均**方差压下去了，但那一格亮天空的样本仍然只在
// 「这一帧恰好有几条射线朝天」时才进来，逐帧不同 ⟹ 时域 EMA 之后在大面积平墙上留下空间相干的低频
// 起伏，眼睛读成「流动的波纹」。把这一格变成**每像素一根确定性的射线**，它的逐帧方差就是 0。
//
// ## 无偏性：这是一次**划分**，不是「加一份光」
//
// 天空表被任意切成 A = 启动期挑出的那一格 / B = 其余：
//   · trace 绑的是 **B-only 表**（A 格的 meanRGB 被零掉，见 `rtgi_bake.cppm::makeSkyCellsNoSun`），
//     它的余弦估计量因此只覆盖 B；
//   · 本 pass 对 A 做单格求积 `E_A = L_A · max(0, N·dir_A) · Ω_A`，再 `toRadiance` 换成 L 加进去。
// 两边相加 = `∫_B L cosθ dω + L_A·cosθ_A·Ω_A ≈ ∫_全 L cosθ dω`，对**任意** A 的选择都无偏
// （挑错格只是不降方差）。判据 = `tests/test_rtgi_sky_nee.cppm` 的固定种子蒙特卡洛三条
// （亮格 / 均匀天空自动禁用 / 故意选错格）。
// 🔴 所以本文件与 trace 那侧是**一条契约的两半**：本 pass 加了 A，trace 就必须少算 A。任何一半
// 单独改都会双计或漏计，症状是整体偏亮/偏暗一个与内容成比例的常数——正是本刀主判据要抓的东西。
//
// ## π 契约（本文件出现 π 的唯一途径 = `rtgi_units::toRadiance`）
//
// 链上存的是**辐亮度 L**，π 的唯一乘处在消费者（`rtgi.slang::rtgiIrradiance`）。本 pass 算出来的
// `E_A` 是**辐照度**，必须过 `toRadiance` 才能进链——写 `E_A` 进去 = 亮 π 倍，写 `E_A/3.14159265`
// 的手抄式 = 第二个 π 出处（`rtgi_units.slang` 文件头那条 SSOT 红线）。本文件**不许**出现 π 字面量。
//
// ## 确定性（判据的前提，逐字同 trace）
//
// 射线方向 = 启动期算好的常量（push），原点 = 本像素深度重建的世界点 ⟹ 同输入逐位同，不读时钟、
// 不用随机。这一条比 trace 更强：trace 的样本随 frameIndex 走，本 pass **连帧号都不吃**，
// 所以它对「逐帧抖动」的贡献恒为 0（这正是本刀的存在理由）。
//
// ## 门关 = 这条 pass 不在图里
//
// 门 `rtgi.sky_nee`（默认 false）关 ⟹ 装饰器不插这条 pass、不落 `rtgi_signal_nee` 这张附件，
// trace 仍绑**原**天空表 ⟹ 出厂锚逐位不变（结构性旁路，不是运行时分支；理由逐字同
// `rtgi_realtime.cppm` 文件头那条与 `light.frag` 的 IZB_CONSUME 教训）。
//
// ## 半分辨率对齐口径（逐字照 trace，别改）
//
// `gpix = rtgiSignalFullPix(tid)` 取块左上纹素、uv 取**那个纹素自己的中心** `(gpix + 0.5) / full`。
// 本 pass 读 trace
// 本帧写的 `rtgi_signal`（半分辨率，逐 texel 对应）与全分辨率 depth/normal，两套坐标必须与 trace
// 完全一致，否则「signal 的这个 texel」与「我重建的这个表面点」不是同一个点——那种错不报错，
// 症状是亮斑贴错表面。
//
// ## 绑定面（避让 `scene.slang` 的 22 起整段号；号由反射接口表给，C++ 侧按**变量名**烘槽）
//
//   0 = TLAS（`rtgi.bake.tlas` 槽，烘焙持有，与 trace 同一枚，不另建）
//   1 = `rtgi_signal`（trace 本帧写的 L，**sampleRead**：本 pass 是它的读者）
//   2 = depth（全分辨率 eD32Sfloat，`Load` 直取不占 sampler）
//   3 = gbuffer_normal（RG16_SNORM oct 法线）
//   4 = `RWTexture2D<float4>` 输出 `rtgi_signal_nee`（半分辨率 RGBA16F，STORAGE usage）
//  22 = `scene.slang` 的 `sceneHeader`（`import scene` 带出，`worldFromDepth` 吃它的 skyInvVP）
//  35 = `scene.slang` 的 `rtgiParams`（`sceneToRtSpace` 吃 `rtgiGridShift.xyz`，债-210）
//
// 🔴 **为什么输入是 signal 而不是「重做一遍 trace 的活」**：本 pass 只补 A 那一格，其余全部照抄
// signal。它不重新采样、不读天空表 ⟹ 与 trace 的差别严格等于「加了一根射线的那一项」，
// A/B 读数才可归因。

import scene;       // worldFromDepth（binding 22 头区）+ octDecode（G-buffer 法线解码单一来源）
                    // + sceneToRtSpace（阴影射线起点搬进 TLAS 空间，binding 35）
import rtgi_units;  // toRadiance（E→L 的唯一换算点，π 的唯一出处）
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体（倍数不在本文件写死）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 13 个 4B 槽、零 padding、52B。
/// 🔴 **尺寸契约不在这里**：slang 没有 `static_assert`，布局契约的单一落点 = `rgl_reflect_compute_push`
/// 的生成物（`static_assert(sizeof(RtgiSkyNeePush) == 52)` + 逐字段 `offsetof`）。在 shader 里再手写
/// 一份 = 第二个真相源（教训原文 → cmake/RglReflection.cmake 的 rgl_reflect_compute_push 头注释）。
/// 方向与辐亮度**拆成标量**而不是 `float3`：`float3` 的尺寸/对齐是编译器口径而不是契约声明
/// （同 `rtgi_probe_grid.slang` 文件头那条「字段全标量、零 padding」）。
struct RtgiSkyNeePush
{
    uint  halfW;           // 输出图宽 = dispatch 覆盖的像素宽（越界守卫）
    uint  halfH;           // 输出图高
    uint  fullW;           // 渲染网格宽（半→全纹素换算与 uv 归一化）
    uint  fullH;           // 渲染网格高
    float tMax;            // 阴影射线远界。🔴 与 trace 的 push.tMax **同一个值**（同一个装配层常量），
                           //   否则「trace 认为远处没东西而 NEE 打到了」这类不一致会静默改能量。
    float sunDirX;         // A 格重心方向（单位向量）。启动期由天空表算好，逐帧常量。
    float sunDirY;
    float sunDirZ;
    float sunR;            // A 格 meanRGB（辐亮度 L，线性域）——**不是**辐照度，别在这里再乘 Ω
    float sunG;
    float sunB;
    float sunSolidAngle;   // A 格立体角（sr）。E_A = L·cosθ·Ω 里的那个 Ω
    uint  sunEnabled;      // 0 = 无集中亮源（均匀阴天）：本 pass 退化成 signal 的逐字节拷贝
};

[[vk::binding(0, 0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1, 0)]] Texture2D<float4> g_signal;
[[vk::binding(2, 0)]] Texture2D<float> g_depth;
[[vk::binding(3, 0)]] Texture2D<float2> g_normal;
[[vk::binding(4, 0)]] RWTexture2D<float4> g_out;

[[vk::push_constant]] RtgiSkyNeePush push;

// 天空判据与射线地板：**逐字同** `rtgi_trace.comp.slang` 的 kFarDepth / kTraceTMin。
// 🔴 两边必须同一个数：trace 按 kFarDepth 决定「这个 texel 写不写 L」，本 pass 按它决定「这个
// texel 是不是天空」。两个阈值不同 = 中间那条深度带里 trace 写了值而本 pass 当天空清零（或反之），
// 症状是「某些距离的平面突然少了一块光」，极难归因（temporal 那侧的同一对常数已有先例注释）。
static const float kFarDepth = 0.9999;
// 🔴 尺度裁决 = **米**（0.001 = 1 mm，本意如此；归一前实际是 10 cm）。判定全文与「为什么不改成 sceneRadius 比例」
//    → `rtgi_probe.comp.slang::kProbeTMin` 那条（本族 10 枚 tMin 的权威位）。
static const float kNeeTMin = 0.1;   // 本族 tMin = 0.1 m（权威位 rtgi_probe.comp.slang::kProbeTMin）

// VkRayFlagsKHR 的 NONE 位（恒 0 = 不赌绕序）。权威位图与出处只有一份 → rtgi_probe_impl 的
// kProbeRayFlagsNone 注释；trace/烘焙/本 pass 三家吃同一个约定，此处引用不重述。
static const uint kNeeRayFlagsNone = 0u;

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（同 trace/temporal）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。**必须**早退（越界写 storage image
    // 是内存破坏，VVL 未必抓到）。逐字同 trace 那条。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 gpix = rtgiSignalFullPix(int2(tid.xy));  // 信号格 → 渲染格：取块左上渲染纹素（倍数的唯一来源 = rtgi_signal_grid.slang）
    const float d = g_depth.Load(int3(gpix, 0));

    // 天空：没有表面就没有「入射辐照度」这个量，写**全零**（含 a = 0）——与 trace 的天空分支同值，
    // 也与 temporal 的天空分支同值 ⟹ 不产生「天空处累积出个非零值」的第三种状态。
    // 🔴 这里**不给**天空像素补 A 格：A 格是给「被看到的表面」的入射光，屏幕上朝天的是背景本身，
    // 它的亮度由 light.frag 的 skybox 分支负责，与 GI 是两条路（在这里加 = 双计）。
    if (d >= kFarDepth)
    {
        g_out[tid.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    // trace 本帧写的 B-only 信号（布局链 trace(eGeneral) → 本 pass 采样由图声明保证）。
    // a 通道**原样透传**：它是「本 texel 有没有表面样本」的标志，temporal 按它判有效性，
    // 本 pass 没有资格改它（改成常量 = 把 trace 的判据换掉，而那是另一个函数的红线）。
    const float4 signal = g_signal.Load(int3(tid.xy, 0));
    float3 L = signal.rgb;

    // ── A 格的显式贡献 ────────────────────────────────────────────────────────────────
    // 判据关掉时整段不进 ⟹ 输出 = signal 的逐字节拷贝（`L + 0` 不是「等价」而是**逐位相同**：
    // 加零不改任何有限浮点值，而 signal 里没有 NaN——trace 的三条分支只写有限值）。
    if (push.sunEnabled != 0u)
    {
        const float3 N = octDecode(g_normal.Load(int3(gpix, 0)).xy);
        const float3 sunDir = float3(push.sunDirX, push.sunDirY, push.sunDirZ);
        const float cosTheta = max(0.0, dot(N, sunDir));
        // 背向 A 格的表面收不到它（余弦侧同样一条射线都不会采到那个方向，两侧同判据 = 不漏不重）。
        if (cosTheta > 0.0)
        {
            // uv 取**所读 depth 纹素自己的中心**（不是半分辨率像素中心），逐字同 trace。
            const float2 uv = (float2(gpix) + 0.5) / float2(float(push.fullW), float(push.fullH));
            const float3 P = worldFromDepth(uv, d);

            RayDesc rd;
            // 渲染相对点 → 冻结 TLAS 所在的 RT 原点空间（债-210）；方向量不加平移。
            rd.Origin = sceneToRtSpace(P);      // 不自交地板靠 TMin（同 trace/烘焙），不靠沿法向抬原点
            rd.Direction = sunDir;              // 逐像素同一个方向 ⟹ 确定性是本 pass 的定义而非要求
            rd.TMin = kNeeTMin;
            rd.TMax = push.tMax;

            RayQuery<RAY_FLAG_NONE> q;
            q.TraceRayInline(g_tlas, kNeeRayFlagsNone, 0xFFu, rd);
            q.Proceed();

            // 命中 = A 格被挡住，贡献 0（**不是**打折：单格求积没有半影概念，那是阴影射线做
            // 软阴影的另一刀的事，与 GI 方差这条判据无关）。
            if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
            {
                // E_A = L_A · cosθ · Ω_A（辐照度）。/π 换成链上的 L 由 toRadiance 做——
                // 🔴 这一处是 A 格那一项**唯一**的 π 相关运算，别在外面再乘/除一次。
                const float3 E = float3(push.sunR, push.sunG, push.sunB)
                    * (cosTheta * push.sunSolidAngle);
                L += toRadiance(E);
            }
        }
    }

    // 每个**有效**像素必写（天空分支在上面已经写了零）。未初始化 texel 会被 temporal 当成
    // 「上一帧的某个值」读进来，逐字同 trace 那条理由。
    g_out[tid.xy] = float4(L, signal.a);
}
