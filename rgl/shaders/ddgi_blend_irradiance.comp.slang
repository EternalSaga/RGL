// ddgi_blend_irradiance.comp.slang —— DDGI 第二条 pass：射线辐亮度 → 探针辐照度图集（含 border）。
//
// ## 形态（docs/ddgi_plan.md §4 第 2 条）
//
// 一组 = 一枚探针的一枚 8×8 tile（64 线程）。线程做两件事：
//  · **interior**（1..6）：把本 texel 代表的八面体方向与 64 根探针射线做余弦加权累加 → 归一化
//    → 与上一帧的值做 hysteresis 混合 → 写图集；
//  · **border**（外圈 1 texel）：从同组 interior 复制（组内 barrier 之后），供消费者的双线性过滤
//    在 interior 边缘读到**同一枚探针**自己的边缘值。
//
// ## 🔴 为什么读历史要走 `ddgi_irradiance_hist`，而不是像参考实现那样读 `Output[DispatchThreadID]`
//
// 参考实现是 UAV 读（`RWTexture2DArray` 自己读自己）。那要求格式的
// `VK_FORMAT_FEATURE_2_GENERAL_READ_BIT`，而**本机（AMD Radeon 8060S / RADV STRIX_HALO）对
// RGBA16F / RG16F / RGBA32F 全都不报这一位**（2026-11-06 用 `vkGetPhysicalDeviceFormatProperties2`
// 实测：optimalTilingFeatures = 0x1dd83，GENERAL_READ 未置位）。不报还去读 = 规范下的未定义行为，
// 而它的现场是「hysteresis 读到垃圾 → GI 抖或糊」，正是本项目登记的「画面只是不太对」的无声形态。
// ⟹ 历史走**图属 history 附件**（`ddgi_irradiance_hist`，帧末 `ddgi_commit_irradiance` blit 提交），
// 与 `rtgi_accum`/`rtgi_hist`/`rtgi_commit` 同一条既有形态；border 复制走 **groupshared**，
// 同样不碰 UAV 读。
//
// ## 与参考实现的四处刻意差别（前两处 = docs/ddgi_plan.md §1 差异表，第三处 = 上面的格式实测，
// ## 第四处 = 下面那条「比较在编码域、存储在域」）
//
//  ① 图集是 RGBA16F **线性**，没有 gamma(5) 编码 → 这里不做 `pow(x, 1/gamma)` 的色调曲线，
//     消费者也不做配对的解码（§1 差异表第 1 条）；
//  ② 不做参考实现「变暗时至少步进 1/1024」那一步——它是 10bit/通道格式**防收敛卡住**的补偿，
//     线性 fp16 不需要（留着反而给 fp16 的尾数强行注入一个 1e-3 量级的台阶）。
//     🔴 本文件**从来没有**这一步（不是"改掉了"，是 M1-B 落地时就没写）⟹ 任何"把 1/1024
//     搬到编码域"的说法对的是参考实现，不是这份代码；别照着找一个不存在的常量。
//  ③ 历史与 border 都不读 storage image（见上）。
//  ④ 🔴 **两枚阈值的比较搬到 gamma 编码域，存储与累加留在线性域**（机理、修法与"没修好什么"
//     → docs/ddgi_plan.md §8.11）。参考实现在 `ProbeBlendingCS.hlsl:514` 先做
//     `result.rgb = pow(result.rgb, 1/gamma)` **再**比 `probeIrradianceThreshold` /
//     `probeBrightnessThreshold`，而且它**存的就是编码后的值** ⟹ 那两枚常数（0.25 / 0.10）
//     是在 `[0,1]` 的编码域里调出来的。§1 把存储改成线性之后比较跟着落进线性域，同一个数的
//     含义就变了 ⟹ 比较语义与参考实现不对齐（这是**改之前**确实存在的错）。
//     🔴 但要说清它**不是**什么：静止场景那套"每十几帧跳一级 +0.7~1.0 LSB"的阶梯，
//     搬完比较域之后**一位没降**（跨级只是被推迟一帧，幅度 0.765→0.773、0.869→0.869，
//     逐帧对照表在 §8.11）。别把这段注释读成"阶梯已修好"。
//     **为什么不连 lerp 一起搬进编码域**（参考实现是搬的）：那等于把 §1 那条差异撤销一半——
//     写回时要多一次 `pow`，而 fp16 在编码域的**相对**精度反而更差（编码把小值抬上来、
//     把大值压下去，正是 §1 选线性存储的理由）。阈值是两枚绝对量纲的常数，
//     只有它们需要域；累积路径不需要。
//
// ## 余弦累加**跳过固定射线**（任务书口径，与参考实现 relocation 开时同形）
//
// `[0, blendStartRay)` 那 32 根方向恒定，若参与累加会把探针**钉死**在固定方向的采样上（时域
// 旋转就白做了）。跳过之后归一化的除数也跟着变：`epsilon = (raysPerProbe − blendStartRay)·1e-9`
// 与参考实现同式。
//
// ## 背面命中（trace 侧把 hitT 打成负数）
//
// 背面样本**不进**辐照度累加（它的法向朝向反了，能量属于另一侧）。同时按参考实现的比例判据
// 统计：**背面比例超过阈值的探针判定为「在几何体内」，本帧整枚不更新**（保留上一帧的值）。
// 这就是任务书说的「blend 侧统计背面比例」——统计发生在 blend 侧、判据也在 blend 侧生效。
// ⚠ 本段**没有**把背面比例回读到 host 的仪器（那要一条 GPU→host 计数 + 退出 reporter，
// 先例是表面探针的 `rtgiSurfaceFallback`；M1-B 未做，已记进 docs/ddgi_plan.md 的已知边界）。
//
// ## 绑定面
//
//   0 = `ddgi_ray_data`（**SAMPLED_IMAGE** 槽，`Load` 直取；写者是 ddgi_trace，图声明布局链）
//   1 = 探针数据（`StructuredBuffer<DdgiProbeData>`，state 字段；契约见 ddgi_probe_data.slang）
//   2 = `ddgi_irradiance_hist`（**SAMPLED_IMAGE** 槽，上一帧的图集）
//   3 = `ddgi_irradiance`（`RWTexture2D<float4>`，STORAGE 槽，本 pass 写）
//  35 = `scene.slang` 的 `rtgiParams`（网格计数，唯一尺寸来源）
//
// ## 未覆盖
//
// GPU 侧代码，`just test` 跑不到。它的**纯算术对偶**（tile 铺法、border 取源、八面体 texel→方向、
// 探针线性号）住在 `rgl/ddgi_volume.cppm` 并有单测。渲染级验收（一条命令出图，与 sh9 臂比能量、
// 与自身连拍看逐帧漂）：
//   python3 tools/smoke.py shot --name ddgi_arm --start-frame 64 --set gi_source='"ddgi"'
// 读数与口径（含"对照臂为什么要带 `--set realtime=false`"）→ docs/ddgi_plan.md §8.1/§8.2。
// 🔴 hysteresis 若接反方向，画面会**逐帧漂**——单帧截图看不见，必须连拍
// （`python3 tools/regress.py burst --n 8 --warmup 64 --set gi_source='"ddgi"'`；
//  本刀实测这条在 32 帧窗口内**还没收敛**，读数不可当判据用 → 同文档 §8.10）。

import scene;            // RtgiParamsBlock（binding 35）
import ddgi_octahedral;  // ddgiOctTileUv / ddgiOctDecode
import ddgi_volume;      // ddgiBorderSourceTexel
import ddgi_rays;        // ddgiRayDirection（与 trace **同一份**方向集）
import ddgi_probe_data;  // DdgiProbeData / kDdgiProbeStateActive

/// push constant。布局契约 = `rgl_reflect_compute_push` 生成物自带的 sizeof/offsetof assert。
struct DdgiBlendIrradiancePush
{
    uint  atlasW;              // 辐照度图集宽（越界守卫；dispatch 尺寸来源就是这张图）
    uint  atlasH;
    uint  raysPerProbe;        // 每探针射线数（累加上界）
    uint  blendStartRay;       // 从第几根开始累加（= 固定射线数，见文件头）
    uint  numRaysFixed;        // 方向集的分段点（必须与 trace 同值，否则方向对不上）
    uint  numTexels;           // 每探针 tile 边长（含 border）
    uint  interiorTexels;      // tile 有效边长
    uint  probeCount;          // 探针总数（tile 数上界）
    uint  historyValid;        // 0 = 首帧 / 历史图换代 ⟹ 丢弃历史（hysteresis 恒 0）
    uint  pad0;
    float hysteresis;          // 历史权重（0.97 档）
    float irradianceThreshold; // 「大变化」阈值：超过它就把 hysteresis 拉低，快速跟上新光照
    float brightnessThreshold; // 「亮度突变」阈值：超过它就把单帧步长削到 1/4，防脉冲
    float hysteresisDrop;      // 大变化时 hysteresis 的下降量
    float deltaScale;          // 亮度突变时的步长缩放
    // gamma 编码指数（参考实现 `probeIrradianceEncodingGamma` 默认 5）。🔴 上面两枚阈值的
    // **比较域**由它定义（`thresholdDomain`，见文件头差别④），数值出处 = CPU 侧
    // `ddgi_volume.cppm::kIrradianceEncodingGamma`，本文件不写死（调参一律走 push）。
    // 占的是原来 `pad1` 那格（把 rotation 那枚 vec4 对齐到 16B），结构体尺寸 80B 不变。
    float irradianceGamma;
    float rotationX, rotationY, rotationZ, rotationW;  // 本帧方向旋转（与 trace 同一枚）
};

[[vk::binding(0, 0)]] Texture2D<float4> g_rays;
[[vk::binding(1, 0)]] StructuredBuffer<DdgiProbeData> g_probeData;
[[vk::binding(2, 0)]] Texture2D<float4> g_hist;
[[vk::binding(3, 0)]] RWTexture2D<float4> g_out;

[[vk::push_constant]] DdgiBlendIrradiancePush push;

/// 背面比例阈值（结构常数，与参考实现 `probeRandomRayBackfaceThreshold` 默认同值 0.1）：
/// 背面样本数 ≥ 本组参与累加的射线数 × 0.1 ⟹ 判定探针在几何体内，整枚不更新。
static const float kBackfaceRatio = 0.1;
/// Rec.709 亮度权重（与参考实现 `RTXGILinearRGBToLuminance` 同一组系数）。
static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);

/// 线性辐照度 → **阈值比较用的编码域**（`pow(E, 1/gamma)`，与参考实现
/// `ProbeBlendingCS.hlsl:514` 那一步同式同域）。
///
/// 🔴 只服务两枚阈值的比较，**不是**存储编码：图集存的仍是线性 E（§1 差异表第 1 条），
/// 消费者也仍按线性读（`ddgi_sample.slang` 头注释那条换算链）。两个入参（上一帧的 `old` 与
/// 本帧的 `sum`）**各自**编码之后再相减 —— 与参考实现同式（它是先编码 `result` 再减已编码的
/// `probeIrradianceMean`）。为什么需要这个域、以及为什么连 lerp 一起搬过去是错的
/// → 文件头差别④。
/// `max(x, 0)` 不是防御性废话：`old` 是从图集读回来的**上一帧结果**，而那条结果是
/// `old + (1−h)·delta` 且 delta 可为负 ⟹ 存储值可以过冲到负数，而负数的 `pow` 是 NaN；
/// NaN 不进 VVL、画面只是黑（本项目登记的无声形态）。
float3 thresholdDomain(float3 linearE)
{
    return pow(max(linearE, float3(0.0, 0.0, 0.0)), 1.0 / push.irradianceGamma);
}

/// 组内共享：本 tile 全部 interior texel 本帧写出的值。border 线程从它取源，
/// **不走 storage image 回读**（理由 → 文件头那条 🔴）。8×8×16B = 1 KB。
groupshared float4 g_tile[8][8];

[shader("compute")]
[numthreads(8, 8, 1)]  // = 辐照度 tile 边长（与装饰器申报的 workgroup 逐字一致）
void main(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID,
    uint3 gid : SV_GroupID)
{
    // 越界守卫。图集两维都是 numTexels(8) 的整数倍（CPU 侧 `ddgiAtlasTexels` 的定义）⟹ 一个
    // workgroup 要么整体在场、要么整体缺席，**不存在**「半组早退、剩下半组卡在 barrier 上」
    // 的形态。换 tile 尺寸时这条前提要一起看。
    if (tid.x >= push.atlasW || tid.y >= push.atlasH)
        return;

    const int2 local = int2(int(gtid.x), int(gtid.y));
    const int last = int(push.numTexels) - 1;
    const bool isBorder = local.x == 0 || local.x == last || local.y == 0 || local.y == last;
    // 探针线性号 = tile 行号 + tile 列号 × 一带的 tile 数（列 = z、行 = x + y·countsX，
    // 与 `ddgi_volume.slang` 的铺法同轴；CPU 对偶 = `ddgiProbeIndex`）。
    const int3 counts = int3(readRtgiParams().grid.yzw);
    const int probeIndex = int(gid.y) + int(gid.x) * counts.x * counts.y;
    const bool inside = probeIndex < int(push.probeCount);

    if (!isBorder)
    {
        // 默认值 = 上一帧，供「本帧不更新」的路径（非 active / 探针在几何体内）与 border 回读。
        // 🔴 **首帧/换代必须显式取零，不许回读 hist**（债-189 的确定性半边；消费侧最小兜底，
        //   不是「创建期清零」本身）：两张图集与两张历史图都由 `RenderTargetCache` 以
        //   `initialLayout = eUndefined` 创建且**从不清零**（全仓唯一一处 `clearColorImage` 在
        //   `vkresources_impl.cppm` 的 rtgiGridDummy，与 DDGI 无关）⟹ 第 0 帧这次 Load 读的是
        //   **未初始化显存**的任意位模式。下面 `old` 那行本来就用 `historyValid` 挡住了自己，
        //   但 `value` 这一路没挡 ⟹ 垃圾经 `g_tile`（border 取源）与帧末 commit blit（图集→hist）
        //   扩散，第 1 帧起 `historyValid=1` 就再也分不出「历史」与「垃圾」，再被
        //   `kHysteresis = 0.97` 每帧只换 3% 地钉住 ⟹ 跨进程不可复现。
        //   `historyValid` 的判据本体 = `ddgi_passes_impl.cppm`（`frameIndex > 0 && 同代`）。
        // ⚠ 本改动与「负值」那条判据无关（上一轮为那条判据撤过它，理由是零贡献）；本轮重新引入
        //   是为了**确定性**，判据不同。读数 → docs/ddgi_plan.md §8.13 之后的重跑记录。
        float4 value = push.historyValid != 0u
            ? g_hist.Load(int3(int(tid.x), int(tid.y), 0))
            : float4(0.0, 0.0, 0.0, 1.0);
        const bool active = inside && g_probeData[probeIndex].state == kDdgiProbeStateActive;
        if (active)
        {
            const float4 rotation = float4(push.rotationX, push.rotationY, push.rotationZ,
                push.rotationW);
            // 本 texel 代表的方向 = 八面体坐标解出来的单位向量（tile 内下标取模即得，
            // `ddgiOctTileUv` 那条）。
            const float3 texelDir = ddgiOctDecode(
                ddgiOctTileUv(int2(int(tid.x), int(tid.y)), int(push.numTexels)));
            float3 sum = float3(0.0, 0.0, 0.0);
            float sumW = 0.0;
            uint backfaces = 0u;
            const int sampleCount = int(push.raysPerProbe - push.blendStartRay);
            const uint maxBackfaces = uint(kBackfaceRatio * float(sampleCount));
            bool probeInGeometry = false;
            for (uint r = push.blendStartRay; r < push.raysPerProbe; ++r)
            {
                const float4 ray = g_rays.Load(int3(int(r), probeIndex, 0));
                if (ray.a < 0.0)
                {
                    ++backfaces;
                    if (backfaces >= maxBackfaces)
                    {
                        probeInGeometry = true;
                        break;
                    }
                    continue;
                }
                const float w = max(0.0, dot(texelDir,
                    ddgiRayDirection(r, push.raysPerProbe, push.numRaysFixed, rotation)));
                sum += ray.rgb * w;
                sumW += w;
            }
            if (!probeInGeometry)
            {
                // 归一化：除 `2·Σw`。那个 2 与消费者侧的 `×2π` 是一对（净效果 = π·加权均值(L) = E），
                // 两边各改一处 = 亮暗差 π 倍（同 rtgi 链那条 π 契约的判据方向）。
                const float eps = float(sampleCount) * 1e-9;
                sum *= 1.0 / (2.0 * max(sumW, eps));

                float3 old = push.historyValid != 0u ? value.rgb : float3(0.0, 0.0, 0.0);
                float h = push.hysteresis;
                // 历史全黑 = 这枚 texel 从没被写过（首帧 / 换代后的新图）⟹ 没有可信历史。
                if (dot(old, old) == 0.0)
                    h = 0.0;
                // 🔴 两枚阈值的比较在 **gamma 编码域**做（`thresholdDomain`，理由与现场读数
                // → 文件头差别④ / docs/ddgi_plan.md §8.11）。参考实现存的就是编码值，
                // 那两枚常数是它在那个域里调的；本项目存储留在线性（§1），只有比较需要域。
                const float3 oldE = thresholdDomain(old);
                const float3 newE = thresholdDomain(sum);
                // 大变化（旧值明显高于新值）⟹ 拉低 hysteresis，让探针快速跟上新光照。
                if (max(max(oldE.r - newE.r, oldE.g - newE.g), oldE.b - newE.b)
                    > push.irradianceThreshold)
                    h = max(0.0, h - push.hysteresisDrop);
                // 步长本身仍在**线性域**算与施加（差别④最后那条：搬 lerp = 撤销 §1）。
                float3 delta = sum - old;
                // 亮度突变 ⟹ 单帧步长削到 1/4（防一根 firefly 把整枚探针点亮）。
                // 参考实现这条吃的是编码域的 delta（`Luminance(result_enc − mean_enc)`）
                // ⟹ 这里同样用 `newE − oldE`，别"顺手"换成线性 delta（换了就等于换回旧行为）。
                if (dot(newE - oldE, kLuma) > push.brightnessThreshold)
                    delta *= push.deltaScale;
                // 🔴 写回前过 `ddgiSanitizeIrradiance`（债-189，**本症状的根因侧护栏**）：
                // 本式在 old/sum 都非负时数学上不可能为负（h ∈ {0, 0.22, 0.97} ⊂ [0,1]，
                // `sum` 的权重全是 `max(0, dot(·))`），所以线上读到负值只能是**存进来的东西已经脏**。
                // 来源已实测定位到 trace 的**递归项**：在 HEAD 态上只钳一处候选，
                //   钳 `recursive` 的 `ePrev` → 帧 64 均值 38.0402 → **81.6783**（判据转绿）
                //   钳 `direct` → 38.0402（无变化）；钳 miss 的天空 → 38.0402（无变化）
                // ⟹ 脏值经「上一帧图集 → `ePrev` → 射线数据 → `sum` → 图集」自我维持，
                //    而**种子尚未定位**（候选剩：距离图集喂给 `chebyshev`/`weight` 的未初始化值、
                //    fp16 溢出）。修种子不在本刀（任务书口径），本行只保证脏值不再被 hysteresis
                //    0.97 钉住并回灌。判据 = `docs/ddgi_plan.md` §8.13。
                value = float4(ddgiSanitizeIrradiance(old + (1.0 - h) * delta), 1.0);
            }
        }
        g_tile[local.y][local.x] = value;
        // 🔴 **无条件写**（债-189 确定性半边，与上面「首帧不读 hist」是一对）：原来只有
        //   「本帧更新」这一条路径写 g_out，另外两条（非 active / 探针在几何体内）**留空**，
        //   于是那些 texel 永久保持图集的创建期内容——而图集是 `initialLayout = eUndefined`
        //   且从不清零的 storage image ⟹ 「留空」= 永久保留未初始化显存，且帧末 commit blit
        //   把它整张拷进 hist。改成写 `value`（= 上一帧的值，首帧为 0）语义不变（仍是
        //   「本帧不更新」），但**有定义**、且与 hist 同值，于是「不更新」这条路径第一次真的
        //   可由 `historyValid` 解释。
        //   出厂 16×8×16 下「探针在几何体内」不是边角：`kBackfaceRatio = 0.1` 只要 256 条射线
        //   里 26 条背面命中就成立。
        //   ⚠ 本改动会把均值从 94.13 推走（上一轮单点实测 96.4472），那是**预期**，
        //     本轮判据是确定性，不拿均值当判据、也不为保住旧均值回退它。
        g_out[int2(int(tid.x), int(tid.y))] = value;
    }

    // 🔴 **全组统一** barrier（参考实现只在 border 分支里调 `AllMemoryBarrierWithGroupSync`，
    // 那是「非一致执行下的 workgroup 同步」= 规范未定义，任务书点名不照抄）。
    GroupMemoryBarrierWithGroupSync();

    if (isBorder && inside)
    {
        const int2 src = ddgiBorderSourceTexel(local, int(push.numTexels),
            int(push.interiorTexels));
        g_out[int2(int(tid.x), int(tid.y))] = g_tile[src.y][src.x];
    }
}
