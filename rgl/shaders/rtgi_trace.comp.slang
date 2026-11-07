// rtgi_trace.comp.slang —— 实时 RTGI 链的**第一刀：吞吐 spike**（docs/rtgi_realtime_plan.md §6 刀 2）。
//
// ## 这一刀只回答一个问题
//
// **半分辨率、kRaysPerPixel 条 ray/pixel 的 trace 一帧多少毫秒。** 烘焙的吞吐（4–8 M ray/s）不能外推到实时形状：
// 烘焙是「少量线程 × 每线程 1024 条串行射线」，实时是「每像素一个线程、1–2 条射线」，并行度差
// 几个量级（§0.5）。所以先测吞吐再写全链——如果这一条压不进预算（§5 建议 ≤ 1.5 ms），后面整条
// 时域/去噪链的预算都不成立，要先降分辨率或降采样数。
//
// 🔴 **消费者 = light / transparent 的 GI 项**（单帧消费这一刀起）：门 `rtgi.realtime` 开 ⟹
// `rtgi.slang::rtgiIrradiance` 采本 pass 的输出。门关（出厂默认）= 图里没有这条 pass，交付画面
// 与本 pass 在场与否**无关**（四枚截图锚逐位不变）。图侧的输入边由 `decorateRtgiTracePass` 声明
// （light / transparent 各追加一条 `rtgi_signal` 的 sampleRead ⟹ 布局链 trace(eGeneral)→SRO）。
//
// ## 数据产品：逐像素入射辐照度，不是出射颜色
//
// rgb = 接收点的入射**辐亮度 L**（不是辐照度），a = 1 表示「本 texel 有表面样本」、a = 0 表示
// 「天空，无样本」（时域累积与联合上采样拿它做有效性判据；单帧消费这一刀还没读它）。
// ⚠ **归一化契约**：余弦加权 k spp 的**无偏**辐照度估计是 `E ≈ π·mean(L)`，而 π **不在这里乘**
// （行内平均保留无偏性：`E[mean_r L_r] = E[L]`）
// ——它的唯一乘处 = 消费者 `rtgi.slang::rtgiIrradiance` 的实时分支（`return 3.14159265 * L`），
// 因为 π 属于**合成公式**（`color += E/π·albedo·(1−metallic)`，§2）。两边各乘一次 = 亮 π 倍，
// 都不乘 = 暗 π 倍；判据 = 三臂对比的「实时臂 / 探针臂平均亮度比」。**本文件永远不许出现 π。**
//
// ## 形态
//
// 一线程一半分辨率像素：从深度重建世界点、从 `gbuffer_normal` 重建法向，沿法向半球发
// **kRaysPerPixel 条**余弦加权射线追 TLAS（序号在 R2 序列上按 `frameIndex*R + r` 连续取，
// 跨帧互补；命中/天空照旧各自解析），最后行内平均。命中 = 被命中实例的 baseColor（决定 C 的常数发射面近似，与烘焙同源）；
// miss = 天空表的方向查表均值。
//
// 🔴 **确定性是判据的前提**（不是风格，同 rtgi_bake）：样本只依赖 `push.frameIndex` 与像素下标，
// 不读时钟、不用随机设备 ⟹ 同输入逐位同。这一条是下一刀时域累积能收敛、以及 `just regress burst`
// 能量周期的前提。
//
// ## 半分辨率对齐口径（逐字照 `ssr_trace.frag`，别改成过滤）
//
// 本 pass 的 viewport = 渲染网格 × `kRtgiSignalScale`（图侧 `RgAttachmentDesc::extentScale`）。
// 读**全分辨率**资源（depth / gbuffer_normal）一律取左上纹素 `int2(tid.xy) * 2`：确定、无过滤、
// 奇数窗口下 `2·floor(W/2) ≤ W` 恒不越界。重建用的 uv 取**那个纹素自己的中心**
// `(gpix + 0.5) / fullExtent`，而不是半分辨率像素中心 `(tid + 0.5) / halfExtent`——两者差半个
// 全分辨率纹素，而 uv 必须与所读的 depth 纹素**同一个点**，否则重建出的世界点不落在实际上找
// 到的那块表面上（自交判定随之偏半个纹素）。
//
// ## 绑定面（避让 `scene.slang` 的 22 起整段号）
//
//   0 = TLAS（`rtgi.bake.tlas` 槽，烘焙持有）
//   1 = `RtgiProbeGridColor` 颜色表（`rtgi.bake.colors`，烘焙持有）
//   2 = `RtgiSkyCell` 天空细面表（`rtgi.bake.skycells`）
//   3 = depth（全分辨率 eD32Sfloat，eDepth aspect，`Load` 直取不占 sampler）
//   4 = gbuffer_normal（RG16_SNORM oct 法线）
//   5 = `RWTexture2D<float4>` 输出 `rtgi_signal`（半分辨率 RGBA16F，STORAGE usage）
//   6 = `RtgiSkyBaseFace` 天空基面表（`rtgi.bake.skybase`，两级查表第一级）
//  22 = `scene.slang` 的 `sceneHeader`（`import scene` 带出，`worldFromDepth` 吃它的 skyInvVP）
//
// 🔴 **6 号是本刀对任务单的偏离**：任务单推荐「把 `skyCellOf` 抽成 `rtgi_probe_grid.slang` 的共享
// 纯函数给两家用」（而非在 trace 里抄第二份查表），而那张两级查表**必须**有基面表才能保持与
// 烘焙逐字同序——只给细面表就得扫满 1280 面，那是另一个算法、也就是第二份实现。故多绑一枚
// `g_skyBase`，并让 `RtgiTraceSlots` 多带一个 `skyBase` 槽。
//
// 表长（基面数 / 每基面细面数）走 push，**不在着色器里写常量**——同烘焙那条纪律（改细分级数只改
// CPU 侧 `env_sh.cppm::kSkyTableLevel` 一处）。任务单 push 布局里的 `pad0`/`pad1` 因此改成这两个
// 具名字段：**字节布局与 32B 尺寸逐字不变**。

import rtgi_probe_grid;  // RtgiProbeGridColor / RtgiSkyBaseFace / RtgiSkyCell / skyCellOf / kSkyLocateMiss
import scene;            // worldFromDepth（binding 22 头区）+ octDecode（G-buffer 法线解码单一来源）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 8 个 4B 槽、零 padding。
/// 🔴 **尺寸契约不在这里**：slang 没有 `static_assert`（实测 `sizeof(A)` 直接语法错），本项目
/// 的布局契约单一落点 = `rgl_reflect_compute_push` 的**生成物**——把本文件登记进那份名单后，
/// `compute_push_types_generated.cppm` 会带 `static_assert(sizeof(RtgiTracePush) == 32)` 与逐字段
/// `offsetof` assert（先例 = 上面 RtgiProbeGridPush 的 44B）。在 shader 里再手写一份 = 第二个真相源，
/// 而且是一份**量不到 shader** 的（手写的 C++ assert 在 shader 换序时照样全过——那条同义反复的
/// 教训逐字写在 cmake/RglReflection.cmake 的 rgl_reflect_compute_push 头注释里）。
struct RtgiTracePush
{
    uint  frameIndex;      // 帧号（样本序号的唯一时间输入——不读时钟，确定性前提）
    uint  halfW;           // 输出图宽 = dispatch 覆盖的像素宽（越界守卫）
    uint  halfH;           // 输出图高
    uint  fullW;           // 渲染网格宽（半→全纹素换算与 uv 归一化）
    uint  fullH;           // 渲染网格高
    float tMax;            // 射线远界。🔴 **占位值**（装配层给 1000 米）：既不是场景 AABB 也不是
                           //   相机 far——正确来源是场景包围半径（`SceneBounds.radius`，SSR 的
                           //   maxDistance 就是它导出的）或配置键。占位不影响本刀读数（远界只影响
                           //   追空射线的遍历深度，而 bistro 的 87% miss 是"朝天"而非"穿场景"），
                           //   但接消费者之前必须换成真值，否则大场景漏近处几何、小场景白遍历。
    uint  skyBaseCount;    // 天空表基面数（CPU 传 20 = env_sh::kSkyTableBaseFaces）
    uint  skyCellsPerBase; // 每基面细面数（CPU 传 4^level = env_sh::kSkyTableCellsPerBase）
};

[[vk::binding(0, 0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1, 0)]] StructuredBuffer<RtgiProbeGridColor> g_colors;
[[vk::binding(2, 0)]] StructuredBuffer<RtgiSkyCell> g_skyCells;
[[vk::binding(3, 0)]] Texture2D<float> g_depth;
[[vk::binding(4, 0)]] Texture2D<float2> g_normal;
[[vk::binding(5, 0)]] RWTexture2D<float4> g_out;
[[vk::binding(6, 0)]] StructuredBuffer<RtgiSkyBaseFace> g_skyBase;

[[vk::push_constant]] RtgiTracePush push;

// 天空判据与射线地板：`kFarDepth` 逐字同 `ssr_trace.frag`（那边 0.9999，深度 ≥ 它 = 没写上任何
// 几何）；`kTraceTMin` 逐字同 `rtgi_probe_grid.comp.slang` 的 kGridTMin（1mm 防自交地板，权威
// 位图与出处在 rtgi_probe.comp.slang 文件头）。
static const float kFarDepth = 0.9999;
static const float kTraceTMin = 0.001;

// VkRayFlagsKHR 的 NONE 位（恒 0 = 不赌绕序，与烘焙/探针同一条；权威位图 → rtgi_probe_impl 的
// kProbeRayFlagsNone 注释，唯一一份，此处引用同一个约定不重述）。
static const uint kTraceRayFlagsNone = 0u;

// ── 每像素每帧的射线数（**设计常量，不是配置旋钮**）──────────────────────────────
// 1 → 4（2026-11-06，转正后用户报「画面有随时间流动的水波纹」）。机理：GI 的 L 是重尾
// 二值量（同一个像素要么命中几何 L≈0.5、要么打到天空 L≈400），1 spp 的误差被时域 EMA
// 压到 ~16%（α 地板 0.05）后，在**大面积平墙**上仍是 3~5 LSB 的逐帧起伏；它的空间结构不是
// 白噪声（à-trous 把邻域混成低频带），所以眼睛读成「流动的波纹」而不是「颗粒」。
// 4 spp 的样本在**时间序列上铺开**（序号 = frameIndex*R + r，见 cosineHemiDir 的调用点）：
// 每帧多 3 条射线的同时保住「每像素遍历同一条低差异序列」这条时域收敛前提（不是把 4 条
// 同一帧内随机撒开——那会让相邻两帧的样本集不再互补）。
// 成本：trace pass 线性 ×8（1 spp 的 720p 半分辨率实测 0.594 ms ⟹ 8 spp ≈ 4.8 ms 量级；
// 出厂 800×600 窗的半分辨率是 400×300，按像素数折 ≈ 2.5 ms）；判据是目标帧率，不是写死的
// 毫秒（docs/rtgi_realtime_plan.md §5 的裁决）。
// ⚠ 为什么是 8 而不是 4：实测 4 spp + α 地板 0.03 只把静态逐像素时序 std 的 p99 从 3.48
// 压到 1.64 LSB（1.9×），p99 仍在「能看出缓慢起伏」的量级；8 spp 把同一读数再压一半到
// ≈0.9 才算越过目视门槛。这个门槛不是拍脑袋：std ≈ 1 LSB 时 EMA 的残余起伏小于 8-bit 的
// 量化步长，肉眼在平墙上读不到「流动」。
static const uint kRaysPerPixel = 8;

// R2 低差异序列（Roberts 2018，plastic constant ρ = 1.3247179572447460 的有理无关幂）：
// α = 1/ρ、β = 1/ρ²。与 `rtgi_bake.cppm::gridGoldenRay` 用的是**同一对无理数**——那边是 Kronecker
// 序列的二维版，两侧共用同一组常数意味着"烘焙的方向集"与"实时的方向集"在同一个序列上取点，
// 下一刀拿烘焙值做时域先验时不必再证一次两套方向的可比性。
static const float kR2Alpha = 0.75487766624669276f;
static const float kR2Beta  = 0.56984029099805323f;
static const float kTwoPi   = 6.283185307179586476925286766559;

/// 整数哈希 → [0,1)（Cranley–Patterson 旋转的每像素随机平移源）。
/// 纯整数运算 ⟹ 逐位确定（跨驱动/跨机器同值；浮点的 hash 会把确定性交给编译器的融合策略）。
uint hashU(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

/// uint → [0,1)。除以 2^32 而不是 4294967295：分子上界取不到，结果恒 < 1（frac 的输入域）。
float u01(uint h)
{
    return float(h) * (1.0 / 4294967296.0);
}

/// 法向半球上的**余弦加权**单位方向（Frisvad ONB + R2 + 每像素 Cranley–Patterson 旋转）。
///
/// 余弦加权采样下 pdf = cosθ/π，被积函数里的 cosθ 与之相消 ⟹ 1 spp 的估计量就是 L 本身
/// （再乘 π 才是辐照度，见文件头那条 ⚠）。
///
/// 确定性：输入只有 `frameIndex` 与像素下标。Cranley–Patterson = 给低差异点加一个每像素常量
/// 平移再取 frac——它保持序列的整体均匀性（每个像素各自遍历同一条 R2），只把像素之间的样本
/// **去相关**（不平移的话全图每帧取的是同一个方向，1 spp 的误差会呈现为整幅同色的系统偏置）。
float3 cosineHemiDir(float3 N, uint pixelIndex, uint frameIndex)
{
    const float2 rot = float2(
        u01(hashU(pixelIndex * 2u)),
        u01(hashU(pixelIndex * 2u + 1u)));
    // 帧号 + 0.5：第 f 帧取序列第 f 个点（1 spp）。0.5 偏移让 f = 0 不落在 rot 这个整值点上。
    const float n = float(frameIndex) + 0.5;
    const float2 xi = frac(float2(n * kR2Alpha, n * kR2Beta) + rot);

    // 余弦加权球面点（标准参数化）：r = √ξ2、z = √(1−ξ2)、φ = 2πξ1。
    const float r = sqrt(xi.y);
    const float z = sqrt(max(0.0, 1.0 - xi.y));
    const float s = sin(kTwoPi * xi.x);
    const float c = cos(kTwoPi * xi.x);

    // 分支无关正交基（Duff et al., "Building an Orthonormal Basis, Revisited"）：N 平行于 +z 时
    // 常见的 cross(N, (0,1,0)) 退化在这里不出现，而分支会让相邻像素走不同代码路径（波前发散）。
    const float sn = copysign(1.0, N.z);
    const float a = -1.0 / (sn + N.z);
    const float b = N.x * N.y * a;
    const float3 T = float3(1.0 + sn * N.x * N.x * a, sn * b, -sn * N.x);
    const float3 B = float3(b, sn + N.y * N.y * a, -N.y);

    return T * (r * c) + B * (r * s) + N * z;
}

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（8×8 = 本项目图像类 compute 的常用档）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。**必须**早退——越界写是内存破坏，
    // 而 `g_out` 是 storage image，VVL 未必抓到（写越界的 texel 坐标在 image 尺寸外才报，
    // 而这里恰好可能落在别的 mip/层上）。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    // 每个**有效**像素必写（下面三条路径：天空写零 / 命中写颜色 / miss 写天空）——
    // 未初始化 texel 会被下一刀的时域累积当成"上一帧的某个值"读进来。
    const int2 gpix = int2(tid.xy) * 2;  // 半分辨率 → 全分辨率左上纹素（口径见文件头）
    const float d = g_depth.Load(int3(gpix, 0));

    // 天空：没有表面就没有"入射辐照度"这个量，写零并标 a = 0（消费端按 a 判有效样本）。
    if (d >= kFarDepth)
    {
        g_out[tid.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    // uv 取**所读 depth 纹素自己的中心**（不是半分辨率像素中心，理由 → 文件头对齐口径）。
    const float2 uv = (float2(gpix) + 0.5) / float2(float(push.fullW), float(push.fullH));
    const float3 P = worldFromDepth(uv, d);
    // 🔴 法向解码走 `scene.slang::octDecode` **单一来源**（light.frag 与 ssr_trace.frag 都吃它）：
    // `gbuffer_normal` 存的是 octahedral 折叠后的 (x,y)（编码处 = deferred_geometry.frag 的
    // octEncode），z 与符号都在解码式的 `1 - |ex| - |ey|` 分支里——任务单提示的
    // "z = sqrt(saturate(1-dot(n,n)))" 是**另一套**（单位向量的 z 分量）编码，与本项目不符。
    // 自己猜一份 = 法向在半个球面上翻转，而 GI 是低频项，画面"看起来还行"。
    const float3 N = octDecode(g_normal.Load(int3(gpix, 0)).xy);

    // ── 每像素 kRaysPerPixel 条余弦加权射线，行内平均 ──
    // 🔴 序号必须读 `frameIndex * kRaysPerPixel + r`（不是 `frameIndex`）：这样第 f 帧用的是
    // R2 序列的第 4f..4f+3 个点，跨帧仍然互补；若改成同帧随机撒开、帧号照旧推进，序列会
    // 跳号，时域累积的方差降不下来（等于用 4 spp 换了一个更乱的 1 spp）。
    const uint pixelIndex = tid.y * push.halfW + tid.x;
    float3 L = float3(0.0, 0.0, 0.0);
    for (uint r = 0u; r < kRaysPerPixel; ++r)
    {
        RayDesc rd;
        rd.Origin = P;                    // 不自交地板靠 TMin（同烘焙），不靠沿法向抬原点
        rd.Direction = cosineHemiDir(N, pixelIndex,
            push.frameIndex * kRaysPerPixel + r);
        rd.TMin = kTraceTMin;
        rd.TMax = push.tMax;

        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(g_tlas, kTraceRayFlagsNone, 0xFFu, rd);
        q.Proceed();

        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            // 决定 C（与烘焙同源）：命中 = 被命中实例的 baseColor（常数发射面近似）。
            // 🔴 **不越界**这件事是构造性保证的，不需要 push 里再带一枚 instanceCount 上界（烘焙侧要带
            // 是因为它同时查三张同序表并要**记账**越界，本 pass 只查一张）：
            //   `CommittedInstanceIndex()` 的定义域 = 该 TLAS 的实例数组下标
            //   ⟂ `g_colors` 长度 = `RtgiBakeInput::instanceColors.size()`
            //   = `input.instanceCount`（`bakeInputIssue` 拒绝不等）= 建 TLAS 用的实例数
            //   （`RtAssembly::tlasWorldMatrices().size()`，烘焙输入的唯一来源）。
            // ⚠ 这条不变量在"动态实例进 TLAS"（形式 2 的另一笔账，docs/rtgi_plan.md §8.1 钩子 1）时
            // 会失效——届时颜色表要随 TLAS 重建，或这里补回上界。现在加一枚读不到的守卫 = 假防线。
            const uint idx = q.CommittedInstanceIndex();
            L += float3(g_colors[idx].r, g_colors[idx].g, g_colors[idx].b);
        }
        else
        {
            // miss = 天空。查表本体与烘焙**共用 `rtgi_probe_grid.slang::skyCellOf`**（搬移是纯的，
            // 判据 = rtgi-gate-on 逐位锚）；定位哨兵按 0 处理而不是静默跳过——烘焙侧那条
            // "哨兵非 0 就拒绝交付网格"的硬失败已经保证了表覆盖全部方向，实时侧再记一次哨兵
            // 需要一个跨帧 buffer，而本 pass 零消费者、没有读它的地方。
            const uint cell = skyCellOf(rd.Direction, push.skyBaseCount, push.skyCellsPerBase,
                g_skyBase, g_skyCells);
            if (cell != kSkyLocateMiss)
            {
                const RtgiSkyCell sc = g_skyCells[cell];
                L += float3(sc.meanR, sc.meanG, sc.meanB);
            }
        }
    }
    // 行内平均：E[mean] = E[L] ⟹ 估计量仍无偏，π 契约不变（本文件仍然不许出现 π）。
    L *= 1.0 / float(kRaysPerPixel);

    g_out[tid.xy] = float4(L, 1.0);
}
