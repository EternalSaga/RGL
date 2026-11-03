// rtgi.slang — RTGI 静态烘焙 SH9 探针网格的**取样面**（deferred 不透明段与透明段共用的那一份）
//
// 2026-11-02 自 light.frag **搬字不改式**抽出（docs/rtgi_gt_参考路径追踪.md §3.3/§5）：
// 声明块与 `rtgiIrradiance` 连注释逐字保留，只把「取 E_GI 之后怎么用」的两个小函数
//（`rtgiGridReady` / `rtgiDiffuse`）放在同一模块，让 light.frag 与 transparent.frag 调同一个
// 符号。为什么必须共用而不是各写一份——本项目已实测过「两份实现 + 严格同源注释」的形态
//（AGENTS 项目哲学 1：注释不阻止漂移）；GI 的 1/π 口径、门判据、采样坐标换算只准有这一份。
//
// 🔴 **绑定号 36..44 / 45 的解释仍然有效**：light 条目自己的 binding 表里 4..16 被
// G-buffer/阴影/IZB 占用，22..35 是 scene data 子范围载体，故排在其后；透明条目虽然低段
// 占用不同（4/5=env、1/2/6/7/8=材质、12/13=阴影），36..45 同样空着 ⟹ 两个条目可复用同一组
// 声明（`ShaderRegistry::addModelEntry` / `addLightEntry` 都无条件追加这 10 条映射，SPV
// 未声明的由批 M 过滤）。阶段 3 追加的 48..51（表面探针消费）同族：46/47 被 AO/direct-GT
// 占用，48 起排在其后，两个条目同样复用同一组声明（`appendRtgiSurfaceSlots` 一处定义两处调）。
//
// ## 表面探针消费分支（阶段 3，门 `rtgi.surface_probes_consume`，默认关）
//
// `rtgiIrradiance` 的门开态先查「表面探针 + 最近 K」：均匀哈希格 3×3×3 邻域收集候选，
// 权重 `w = max(0, dot(n_probe, N))² / (d² + eps)`，`E = Σ w·sh9Irradiance(cell_i, N) / Σ w`；
// 距离 > maxDist 的候选丢弃。全部数值参数（格宽/容量/距离帽/候选上界/eps）住 CPU 侧
// `rtgi_surface_consume.cppm` 的 constexpr，经 `RtgiSurfaceGridMeta`（binding 50）流进来——
// **本文件一个参数都不写死**（单一来源 = CPU 那份，访问路径消费它；AGENTS 哲学第 1 条）。
//
// 🔴 **无候选回退体网格，为什么允许**：覆盖空洞（这块像素的 GI 退回出厂体网格）比漏光
// （把整幅图交给一条坏查找）是更小的恶——回退项本来就是今天的交付图，"看起来正常"是预期
// 行为。所以它**必须出声而不是让图说话**，两条独立读数：① 启动期 CPU 镜像自检（结构下界，
// `countSurfaceConsumeHoles`，进 `rtgi: surface consume` 汇总行）；② 运行期 fragment 原子
// 计数（binding 51，每个回退像素 +1，退出收口 `reportRtgiSurfaceFallback` 打印，上界口径）。
// 哈希格被清空 = 两条同时爆——这就是本分支的阳性锚点（回退图与体探针图逐位相同 + 计数非零）。
//
// 🔴 **门关 = 逐位不变**（红线）：`surfaceParams.x = 0` ⟹ 表面分支一次都不进，体网格路径
// 的算式与抽样次序一个 bit 不动（四枚截图锚 + 门开逐位锚钉住）。分支形态照 `readRtgiDirectGt`
// 先例（运行时 flag，源码差异不触碰既有算式的浮点序）。
//
// 后续阅读依赖：`scene.slang` 的 `RtgiParamsBlock`（binding 35，含 surfaceParams）+
// `sh9Irradiance`（与全局天空 IBL 同一个求值式）+ `rtgi_surface_probe.slang`（消费端四张
// buffer 的元素契约，反射生成物两侧同源）。

import scene;
import rtgi_surface_probe;  // RtgiSurfaceProbeRecord / CellEntry / GridMeta / FallbackStat

// ── RTGI 静态烘焙的 9 枚 SH9 系数 3D 纹理（每系数一枚 RGBA32F，texel.rgb = c_l.rgb）──
// 绑定号 36..44：light 条目自己的 binding 表里 4..16 已被 G-buffer/阴影/IZB 占用，22..35
// 是 scene data 子范围载体，故排在其后。门关（`RtgiParamsBlock::grid.x = 0`）= shader 早退，
// **一次采样都不发**——占位图只是让描述符合法，不参与像素。
// 采样器 = 共享 LINEAR sampler（binding 45），wrap 的 REPEAT 到不了这里：采样坐标在
// `rtgiIrradiance` 里已 saturate 到 [0,1]。
[[vk::binding(36, 0)]] Texture3D<float4> rtgiGrid0;
[[vk::binding(37, 0)]] Texture3D<float4> rtgiGrid1;
[[vk::binding(38, 0)]] Texture3D<float4> rtgiGrid2;
[[vk::binding(39, 0)]] Texture3D<float4> rtgiGrid3;
[[vk::binding(40, 0)]] Texture3D<float4> rtgiGrid4;
[[vk::binding(41, 0)]] Texture3D<float4> rtgiGrid5;
[[vk::binding(42, 0)]] Texture3D<float4> rtgiGrid6;
[[vk::binding(43, 0)]] Texture3D<float4> rtgiGrid7;
[[vk::binding(44, 0)]] Texture3D<float4> rtgiGrid8;
[[vk::binding(45, 0)]] SamplerState rtgiGridSampler;

// ── 表面探针消费端（阶段 3；binding 48..51，声明与门无关——门关 = fallback 零 buffer，
//    surfaceParams.x = 0 一次读都不发；VVL 静态活性 = 恒绑定，同 36..45 纪律）──
[[vk::binding(48, 0)]] StructuredBuffer<RtgiSurfaceProbeRecord> rtgiSurfaceProbes;
[[vk::binding(49, 0)]] StructuredBuffer<RtgiSurfaceCellEntry> rtgiSurfaceCells;
[[vk::binding(50, 0)]] StructuredBuffer<RtgiSurfaceGridMeta> rtgiSurfaceMeta;
[[vk::binding(51, 0)]] RWStructuredBuffer<RtgiSurfaceFallbackStat> rtgiSurfaceFallback;

/// 表面探针消费门（scene data `surfaceParams.x`，读取面只此一份，`readRtgiDirectGt` 同风格）：
/// > 0.5 ⟹ `rtgiIrradiance` 先走「表面探针 + 最近 K 查找」。CPU 侧真值 =
/// `rtgi.surface_probes_consume` **且**查找表已装进 binding 48..51（装配层 fail-fast 保证
/// 「开门必有表」，见 runtime_config.cppm `rtgiSurfaceProbesConsume` 声明处）。
float readRtgiSurfaceEnabled()
{
    return readRtgiParams().surfaceParams.x;
}

/**
 * 表面探针查找（哈希格 3×3×3 邻域 + 最近 K）→ 加权 SH9 辐照度。
 *
 * 扫描序 = 契约（z 最慢、y、x；格内 j 升序；候选到 `maxCandidates` 后**跳过**不 break——
 * 分支只依赖已定义数据，文件头确定性段），CPU 镜像 `surfaceConsumeQuery` 逐条同序同判据，
 * 启动期自检读数的意义建立在「两条实现算的是同一个集合」上。
 * 出格（查询点不在探针 AABB 内）= 无候选。**每条 return false 的路都 +1 计数**——
 * 「回退不静默」的机器形态（口径与理由 → 文件头 + RtgiSurfaceFallbackStat 声明处）。
 * @param P 查询点（**RT 原点空间**——调用点已加 surfaceParams.yzw 平移）
 * @param N 查询法向（单位）
 * @param E 出参：加权辐照度（仅返回 true 时有意义）
 */
bool rtgiSurfaceIrradiance(float3 P, float3 N, out float3 E)
{
    const RtgiSurfaceGridMeta m = rtgiSurfaceMeta[0];
    const float3 f = (P - float3(m.originX, m.originY, m.originZ)) / m.cellSize;
    const int3 c = int3(floor(f));
    if (c.x < 0 || c.y < 0 || c.z < 0
        || c.x >= int(m.dimsX) || c.y >= int(m.dimsY) || c.z >= int(m.dimsZ))
    {
        InterlockedAdd(rtgiSurfaceFallback[0].count, 1u);
        return false;
    }
    float sumW = 0.0;
    float3 sumE = float3(0.0, 0.0, 0.0);
    uint collected = 0u;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
            {
                const int3 g = c + int3(dx, dy, dz);
                if (g.x < 0 || g.y < 0 || g.z < 0
                    || g.x >= int(m.dimsX) || g.y >= int(m.dimsY) || g.z >= int(m.dimsZ))
                    continue;
                const uint cell = (uint(g.z) * m.dimsY + uint(g.y)) * m.dimsX + uint(g.x);
                for (uint j = 0u; j < m.cellStride; ++j)
                {
                    const uint idx = rtgiSurfaceCells[cell * m.cellStride + j].probeIndex;
                    if (idx == 0xFFFFFFFFu || collected >= m.maxCandidates)
                        continue;
                    const RtgiSurfaceProbeRecord r = rtgiSurfaceProbes[idx];
                    const float3 d = float3(r.posX, r.posY, r.posZ) - P;
                    const float d2 = dot(d, d);
                    if (d2 > m.maxDistSq)
                        continue;
                    const float nd = max(0.0, dot(float3(r.normalX, r.normalY, r.normalZ), N));
                    if (nd <= 0.0)
                        continue;
                    const float w = nd * nd / (d2 + m.weightEps);
                    ++collected;
                    sumW += w;
                    sumE += w * sh9Irradiance(
                        float3(r.sh[0], r.sh[1], r.sh[2]),
                        float3(r.sh[3], r.sh[4], r.sh[5]),
                        float3(r.sh[6], r.sh[7], r.sh[8]),
                        float3(r.sh[9], r.sh[10], r.sh[11]),
                        float3(r.sh[12], r.sh[13], r.sh[14]),
                        float3(r.sh[15], r.sh[16], r.sh[17]),
                        float3(r.sh[18], r.sh[19], r.sh[20]),
                        float3(r.sh[21], r.sh[22], r.sh[23]),
                        float3(r.sh[24], r.sh[25], r.sh[26]), N);
                }
            }
    if (sumW <= 0.0)
    {
        InterlockedAdd(rtgiSurfaceFallback[0].count, 1u);
        return false;
    }
    E = sumE / sumW;
    return true;
}

/**
 * 探针网格 → 该点的 SH9 辐照度 E_GI(N)（单次弹射的间接漫反射，**只含命中面**）。
 *
 * 口径（与 GT/烘焙同一份）：
 *  · P = G-buffer 世界位置（**相对渲染原点**）⟹ 与 scene data 里同步收窄过的 origin 配套，
 *    两侧都不含绝对原点；
 *  · 网格格点**含两端点** ⟹ 纹素中心在 (i+0.5)/n，见 scene.slang RtgiParamsBlock 的换算；
 *  · 卷积走 `scene.slang::sh9Irradiance`（与全局天空 IBL 同一个求值式，不另写一份）。
 * 门：`grid.x < 0.5`（未烘焙 / 设备不支持 32F 线性过滤）⟹ 直接返回 0，**不采样**。
 * @param P 世界位置（渲染相对空间）
 * @param N 世界法向（单位）
 * @return E_GI（辐照度，非出射 radiance——调用点再乘 albedo/π）
 */
float3 rtgiIrradiance(float3 P, float3 N)
{
    const RtgiParamsBlock g = readRtgiParams();
    if (g.grid.x < 0.5)
        return float3(0.0, 0.0, 0.0);
    // 表面探针分支（阶段 3，门 `readRtgiSurfaceEnabled`，默认关 = 下面一个 bit 不动）。
    // P 先平移进 **RT 原点空间**（yzw = 渲染原点 − RT 原点，CPU double 域做差后收窄——
    // 探针表是阶段 1 内存表的逐位拷贝，消费端零原点算术）。无候选 ⟹ 不 return，落进下面
    // 体网格三线性兜底（为什么允许回退 + 两条出声读数 → 文件头；CPU 侧保证门开时
    // grid.x 必为 1，见 runRtgiSurfaceConsume 的耦合守卫）。
    if (readRtgiSurfaceEnabled() > 0.5)  // 门的读取面只此一处（yzw 是平移量，不是门）
    {
        float3 Es;
        if (rtgiSurfaceIrradiance(P + g.surfaceParams.yzw, N, Es))
            return Es;
    }
    const float3 res = g.grid.yzw;
    const float3 t = saturate((P - g.origin.xyz) / max(g.extent.xyz, float3(1e-6, 1e-6, 1e-6)));
    const float3 uvw = (t * (res - float3(1.0, 1.0, 1.0)) + float3(0.5, 0.5, 0.5)) / res;
    const float3 c0 = rtgiGrid0.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c1 = rtgiGrid1.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c2 = rtgiGrid2.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c3 = rtgiGrid3.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c4 = rtgiGrid4.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c5 = rtgiGrid5.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c6 = rtgiGrid6.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c7 = rtgiGrid7.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c8 = rtgiGrid8.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    return sh9Irradiance(c0, c1, c2, c3, c4, c5, c6, c7, c8, N);
}

/// GI 网格是否可消费：`grid.x > 0.5`（= `rtgi.enabled` 且烘焙成功且设备支持 RGBA32F 线性过滤）。
/// 调用点用它同时决定两件事（必须成对，否则双计或漏计）：① 移除漫反射 IBL（`diffuseWeight=0`）；
/// ② 加 `rtgiDiffuse` 项。transparent.frag 与 light.frag 同一判据、同一行序。
bool rtgiGridReady()
{
    return readRtgiParams().grid.x > 0.5;
}

/**
 * 🔴 **debug-only** 门 `rtgi.direct_gt`（scene data `aoParams.y`，读取面只此一份）：
 * > 0.5 ⟹ light.frag 的 GI 项**不采 SH9 探针网格**，改采 binding 47 的屏幕空间逐像素
 * 直接辐照度（`/gt-direct` 在帧边界拷入的 RGBA32F 纹理）。2AFC「真 GT 渲染」的前置。
 *
 * 默认 0 = 出厂 bake（`just shot` 锚逐位不变）。门开但纹理还没被 `/gt-direct` 更新 ⟹
 * GI 项 = 0/旧值——**刻意不在 shader 里回落 SH9**：回落 = 2AFC 两臂混源，时序责任在工具侧
 * （先 /readback + /gt-direct 再截图）。语义 → runtime_config.cppm `rtgiDirectGt` 声明处。
 */
float readRtgiDirectGt()
{
    return readRtgiParams().aoParams.y;
}

/**
 * GI 的 Lambert 漫反射出射 = E_GI / π · albedo · (1 − metallic)。
 * 与 `pbr.shadeAmbient` 的漫反射项同一 1/π 口径（E 是真辐照度，出射 = E·albedo/π）；
 * 本函数就是 light.frag 2026-11-02 之前那一行 `giIrradiance / 3.14159265 * albedo *
 * (1.0 - metallic)` 的原式搬移。门关时 `rtgiIrradiance` 返回精确 0 ⟹ 本项恰为 +0。
 * @param P 世界位置（渲染相对空间）
 * @param N 世界法向（单位）
 * @param albedo 材质基色
 * @param metallic 金属度（0..1）
 * @return 间接漫反射 radiance（不含 SSAO——SSAO 只作用在未被 GI 记账的天空/环境光上）
 */
float3 rtgiDiffuse(float3 P, float3 N, float3 albedo, float metallic)
{
    return rtgiIrradiance(P, N) / 3.14159265 * albedo * (1.0 - metallic);
}
