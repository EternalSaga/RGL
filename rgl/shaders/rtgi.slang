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
// ## 实时消费分支（门 `rtgi.realtime` → scene data `aoParams.z`）
//
// 门位 1 ⟹ `rtgiIrradiance` **最前面**改采 `rtgi_diffuse`（binding 52，半分辨率**时域累积 +
// à-trous 空间滤波后**的**辐亮度 L**），返回 `π · L`。四条必须记住的口径：
//
//  ① 🔴 **π 的唯一乘处就在本文件这一行**（`return 3.14159265 * L`）。生产者
//     `rtgi_trace.comp.slang` 刻意写 L 而不是 E（它的文件头那条 ⚠ 就是留给消费那一刀的），因为
//     余弦加权 1 spp 的**无偏**辐照度估计是 `E = π·mean(L)`，而 π 属于**合成公式**
//     （`color += E/π·albedo·(1−metallic)`）。线性域里两边各乘一次 = 亮 π 倍、都不乘 = 暗 π 倍；
//     🔴 但**别把这条推成「截图亮度比会等于 π」**——出图要过 ACES + sRGB 的压缩曲线，实测
//     （bistro、同机位同帧、8-bit 字节域 Rec.709 luma 均值比）：正确 = **0.9613**，删掉 π =
//     **0.8641**，π 乘两次 = **1.1138**。所以判据是**方向 + 幅度**（比值明显离开 1），不是
//     "比值等于某个闭式因子"。出处 = 单帧消费那一刀的三臂变异自检（一次性脚本，未沉淀成常驻量具）。
//     ⚠ **时域那一刀不改这条**：`rtgi_temporal` 做的是 `lerp(cur, hist, α)`，两端都是 L，
//     输出仍是 L（线性组合不引入常数因子），π 照旧只在本行乘。判据 = temporal 臂 / 探针臂的
//     亮度比仍 ≈ 1（读数 → 任务报告）。
//  ② 实时分支在 `g.grid.x < 0.5` 早退**之前**——实时路径不依赖体网格（烘焙没成功也能跑）。
//     它与体网格/表面探针两条是**三选一**的 GI 来源，不是叠加。
//  ③ 采样要 `pixel`（SV_Position）：`rtgi_diffuse` 是**屏幕空间**半分辨率图，与探针那种
//     「世界位置查表」不同轴，所以 `rtgiIrradiance` / `rtgiDiffuse` 的签名多一枚屏幕坐标。
//     门关路径不读它 ⟹ 算式与浮点序一个 bit 不动（同上面那条红线）。
//  ④ 🔴 **本分支只读 `.rgb`**，而 `rtgi_diffuse.a` 装的是"恒 1 = 有表面样本"（去噪第一刀起；
//     上一代 `rtgi_accum.a` 的历史长度只有一阶矩读，消费者从来只读 .rgb）。天空像素整个 texel
//     写 0（含 a = 0），所以本分支在天空处采到 0，与上一刀同值。
//
// 已知代价（本刀不修，见 §6 刀 4 后半/刀 5）：半分辨率双线性 = GI 糊半个像素块；重投影的遮挡
// 判据是**相对深度阈值**（远景放过、近景误读，见 `rtgi_temporal.comp.slang` 的 kDepthTol）；
// 跳切（传送相机）不改 generation ⟹ 靠逐像素深度判据拒，头几帧仍有旧 GI；全分辨率引导上采样
// 与 à-trous 去噪未做。半 texel 的存储点与名义网格差 0.5 个全分辨率纹素（trace 取左上纹素，
// 理由见 `rtgi_trace.comp.slang` 文件头，偏移的量化在 `rtgiIrradiance` 实时分支的注释 ②）。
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

// ── 实时 RTGI 的 `rtgi_diffuse`（binding 52，**SAMPLED_IMAGE** 槽）──
// 生产者 = `rtgi_atrous.comp`（第 3 轮 à-trous 输出，storage image 写 eGeneral），消费者 =
// 本文件的实时分支（ShaderReadOnly）。同一张图的两个 view 由 `RenderTargetCache` 的一条规格
// 同时给出（storageImage=true 自动追加 storage 项 + 显式给一个全图 sampled 项），两枚描述符
// 指向同一张图 ⟹ 采样侧拿到的就是 à-trous 刚写的那份内容。
// 🔴 **去噪第一刀起它指向 `rtgi_diffuse`（时域 + 空间滤波后的 L），不再是 `rtgi_accum`
//（只有时域的版本）**。数据产品的三个属性一个都没变：半分辨率、rgba16f、rgb = 辐亮度 L，
// 所以下面那条 π 的契约与 `pixel*scale` 的换算逐字不动（`a` 从"历史长度"换成"恒 1 = 有表面
// 样本"，而本分支只读 .rgb）。**稳定名**的意义 = 将来加轮次/换滤波形态/接 history-fix 只改
// 装饰器内部接线，本文件与烘槽零改动。
// 🔴 **恒绑定 —— 但"必须"与"不必须"各在哪一半，两条变异分别钉死（上一刀做的，结论跟着
// 这张图挪过来）**：
//  · **mapping 必须存在**：删掉条目的 binding 52 mapping ⟹ 启动期 `vkCreateShadersEXT` 直接失败
//    `VUID-VkShaderCreateInfoEXT-flags-11292`（"no mapping for [Set 0, Binding 52, variable
//    rtgiDiffuseTexture]"）。这是**创建期**硬约束、与门位无关——它看的是 SPV 的资源接口，
//    不看运行时走没走那条分支（与 36..45 / 48..51 同一条纪律的真正依据）。
//  · **内容不被观测**（门关时）：把门关 fallback 换成 0 号槽、甚至换成**越界**槽号，出厂锚
//    逐位不变、零 VVL。门位 0 ⟹ 一次采样都不发 ⟹ 那枚描述符根本没被读。
//  ⟹ 1×1 fallback 买的**不是**"防 VVL 红"（防红的是 mapping 本身），而是"这枚必须存在的
//     mapping 有个语义明确、尺寸已知、永不悬空的归属"，而不是悄悄指向某个不相关的资源——
//     后者在门开/门关切换、或将来有人无条件读它时会静默出错（画面错而不响）。
// 门关时它指向一枚 **1×1** 的 `rtgi_diffuse_fallback`（`ensureRtgiDiffuseSlot` 的关档分支）。
// 槽号由装配层经 `addModelEntry` / `addLightEntry` 烘进条目（mapping 烘后不能换槽）。
// 采样器复用 binding 45 的共享 LINEAR sampler（半→全的上采样就是双线性，本刀不做引导滤波）。
[[vk::binding(52, 0)]] Texture2D<float4> rtgiDiffuseTexture;

/// 表面探针消费门（scene data `surfaceParams.x`，读取面只此一份，`readRtgiDirectGt` 同风格）：
/// > 0.5 ⟹ `rtgiIrradiance` 先走「表面探针 + 最近 K 查找」。CPU 侧真值 =
/// `rtgi.surface_probes_consume` **且**查找表已装进 binding 48..51（装配层 fail-fast 保证
/// 「开门必有表」，见 runtime_config.cppm `rtgiSurfaceProbesConsume` 声明处）。
float readRtgiSurfaceEnabled()
{
    return readRtgiParams().surfaceParams.x;
}

/// 实时消费门（scene data `aoParams.z`，读取面只此一份，`readRtgiDirectGt` 同风格）：
/// > 0.5 ⟹ `rtgiIrradiance` 改采 `rtgi_diffuse`（binding 52）。CPU 侧真值 = **图事实**
/// `CompiledGraphResult::rtgiTraceDecorated`（不是配置意图 `rtgi.realtime`——装饰没落图而
/// shader 去采一张没人写的图 = 黑 GI 无声），装配层把它灌进 `RtgiGridTuning::realtimeConsume`
/// → `fillRtgiParams` → 本位。
/// ⚠ 名字里的 "Realtime" 指的是**整条实时链**（trace + temporal），不是"只采单帧信号"——
/// 本刀把那条链的产物从 `rtgi_signal` 换成 `rtgi_accum`，门位与读取面一个都没动（改名要动
/// scene data 的契约字段与反射生成物，收益只是措辞，代价是一条布局面）。
float readRtgiRealtime()
{
    return readRtgiParams().aoParams.z;
}

/// 半 → 全分辨率的 uv 换算常数（scene data `aoParams.w` = CPU 的 `kRtgiSignalScale`）。
/// 🔴 **不在这里写死 0.5**：那个数是实时链那**三张**半分辨率图共同的附件缩放（
/// `render_graph.cppm` 的 `kRtgiSignalScale`，signal / accum / hist 共用，装饰器建图与装配层
/// 领槽都吃它），shader 抄一份 = 第二个真相源，将来实时 GI 单独降档到四分之一
/// （`docs/rtgi_realtime_plan.md` §5）时只改 CPU 一处会静默错位。
float readRtgiRealtimeScale()
{
    return readRtgiParams().aoParams.w;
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
 * 🔴 例外：**实时分支在早退之前**（`readRtgiRealtime` > 0.5 ⟹ 采 `rtgi_signal` 后返回
 * `π·L`）。它不依赖体网格，被 grid.x 挡住 = 烘焙失败时实时 GI 也一起消失（无声）。
 * @param P 世界位置（渲染相对空间）
 * @param N 世界法向（单位）
 * @param pixel 屏幕像素坐标（SV_Position.xy）——只有实时分支用它换算半分辨率 uv；
 *              门关路径一次都不读（体网格/表面两条分支的算式与浮点序逐位不变）
 * @return E_GI（辐照度，非出射 radiance——调用点再乘 albedo/π）
 */
float3 rtgiIrradiance(float3 P, float3 N, float2 pixel)
{
    // 实时消费（门 `readRtgiRealtime`，默认关；采的是 `rtgi_diffuse` = 时域累积 + à-trous
    // 空间滤波后的 L）。四条口径：
    //  ① 🔴 **π 只在这一行乘**（文件头那条契约）。链上两个生产者（`rtgi_trace` 写本帧 L、
    //     `rtgi_temporal` 写累积后的 L）存的都是辐亮度 L，余弦加权 1 spp 的无偏辐照度估计
    //     E = π·mean(L)；`rtgiDiffuse` 随后除回 π，净效果 = L·albedo·(1−metallic)。
    //     线性域里两边各乘一次 = 亮 π 倍、都不乘 = 暗 π 倍 ⟹ 判据 = 三臂的「实时臂/探针臂
    //     亮度比」离开 1；⚠ 别按 π 倍读，出图过 ACES+sRGB，实测删 π = 0.8641、乘两次 = 1.1138。
    //  ② uv 公式 = **半分辨率网格的名义对齐**：`pixel` 是 SV_Position（像素中心 = 整数下标 + 0.5），
    //     `pixel·scale` 把全分辨率坐标折进半网格坐标，`+0.5` 换成「texel 0 的中心在 uv=0.5/dims」
    //     的采样坐标，除 dims 归一。展开即 uv = (p + 1.5)/full ⟹ 半 texel 坐标 h = p/2 + 0.25，
    //     也就是把半 texel tid 当作全像素块 [2·tid, 2·tid+2) 的代表。
    //     ⚠ **已知残余偏移**：trace 存进 tid 的其实是块**左**像素 2·tid 的中心（它的文件头「半分辨率
    //     对齐口径」= 逐字照 `ssr_trace.frag` 的取左上纹素，确定、无过滤），比块中心偏半个全分辨率
    //     纹素 ⟹ 本式与 trace 的存储点之间差 0.5 全像素，GI 相对真实表面点有个恒定的小平移。
    //     低频项 + 双线性把它摊平了，肉眼在 bistro 上不可见，但**几何边缘处会偏**；正确修法是下一刀
    //     做引导上采样时一并处理（那时采样坐标本来要换成深度/法向引导的联合双边的偏移量）。
    //  ③ **必须 saturate**：共享 sampler（binding 45）的 wrap 是 REPEAT（平铺 UV 定案），
    //     屏幕边缘的半像素越界会绕回采到**对侧** = 一条假边。钳到 [0,1] 等价 CLAMP_TO_EDGE，
    //     不改内部像素一个 bit（同 taa.frag / ao_apply.frag 那条纪律）。
    //  ④ 尺寸从纹理自己问（`GetDimensions`），不读 scene data 里的渲染 extent：半分辨率图的实际
    //     尺寸由 `resolvedRtExtent` 的 floor 决定，奇数窗口下 ≠ full·scale 的浮点积（同
    //     `ao_apply.frag` 用 GetDimensions 求 texel 的同一条理由）。
    if (readRtgiRealtime() > 0.5)
    {
        float2 dims;
        rtgiDiffuseTexture.GetDimensions(dims.x, dims.y);
        const float2 uv = saturate((pixel * readRtgiRealtimeScale() + 0.5) / dims);
        const float3 L = rtgiDiffuseTexture.SampleLevel(rtgiGridSampler, uv, 0.0).rgb;
        return 3.14159265 * L;   // E = π·mean(L)（余弦加权 1 spp 的无偏估计）
    }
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
 * 🔴 **这里的除 π 与 `rtgiIrradiance` 实时分支的乘 π 是一对**（E 存的是辐照度、出射要除回
 * π），两条都不许单独动——乘处在 `rtgiIrradiance` 里只有一行，理由见文件头那条契约。
 * @param P 世界位置（渲染相对空间）
 * @param N 世界法向（单位）
 * @param albedo 材质基色
 * @param metallic 金属度（0..1）
 * @param pixel 屏幕像素坐标（SV_Position.xy），透给 `rtgiIrradiance` 的实时分支
 * @return 间接漫反射 radiance（不含 SSAO——SSAO 只作用在未被 GI 记账的天空/环境光上）
 */
float3 rtgiDiffuse(float3 P, float3 N, float3 albedo, float metallic, float2 pixel)
{
    return rtgiIrradiance(P, N, pixel) / 3.14159265 * albedo * (1.0 - metallic);
}
