// ddgi_blend_distance.comp.slang —— DDGI 第三条 pass：射线命中距离 → 探针**过滤距离**图集。
//
// ## 它是什么、为什么要它
//
// 距离图集存的是「这枚探针沿某个方向，多近会被挡住」的**统计量**：R = mean、G = mean²。
// 采样面（`ddgi_sample.slang`）拿它做单侧切比雪夫可见性判据：着色点到探针的距离超过 mean 时，
// 用 `variance/(variance+v²)` 打折而不是硬 0/1 —— 于是探针边界不会切出一条硬阴影边。
// 没有这张图，DDGI 就退化成「8 角探针直接平均」，墙两侧会互相漏光（画面只是「不真实」= 无声）。
//
// ## 形态
//
// 一组 = 一枚探针的一枚 16×16 tile（256 线程）。与辐照度那条同构（interior 累加 + hysteresis，
// border 从 groupshared 复制），差别只有三处，逐条在下面「与辐照度那条的差别」里写。
//
// ## 🔴 历史走 `ddgi_distance_hist`，不读 storage image
//
// 与 `ddgi_blend_irradiance.comp.slang` 文件头那条完全同一条理由（本机 RGBA16F/RG16F/RGBA32F
// 均不报 `VK_FORMAT_FEATURE_2_GENERAL_READ_BIT`，2026-11-06 实测）。两份文件各写一份理由，
// 是因为它们各自会被单独读到；**机制**只有一处实现：border 取源 = `ddgi_volume.slang::
// ddgiBorderSourceTexel`，方向集 = `ddgi_rays.slang`。
//
// ## 与辐照度那条的三处差别（其余逐字同）
//
//  ① **权重指数**：`w = pow(max(0, dot), distanceExponent)`（50 次方）。辐照度用一次方的余弦
//     权重（它要的是积分），距离要的是「这个方向上**最近**的遮挡有多远」，所以把权重压到极窄
//     ——50 次方等价于只让夹角 ~8° 内的射线说话，接近一个方向锥内的 min 滤波。
//  ② **不除 2**：参考实现为了与辐照度共用同一段归一化代码，距离也除了 2，然后在采样侧再乘回
//     2（`Irradiance.hlsl` 那句 `2.f * SampleLevel(...)`）。本项目**两头都不做**：存原始
//     mean/mean²、读原始 mean/mean²（docs/ddgi_plan.md §1 差异表）。少一对「两边各一次、
//     改一边就悄悄偏 2 倍」的常数。
//  ③ **背面样本不剔除**，取绝对值后参与统计（参考实现同：`abs(RayDistance[...])`）。
//     距离图不区分正反面——它要的是「这个方向上有多近有东西」，背面也是东西。辐照度那条
//     的背面剔除是**能量**层面的（背面的辐射属于另一侧），与这里不同轴。
//     距离截断 `min(|hitT|, maxRayDistance)`，`maxRayDistance = 1.5·|spacing|`（CPU 算好传进来）。
//     miss 的哨兵 1e27 正是被这条截断吸收成「该方向上没有近处遮挡」。
//
// ## 绑定面
//
//   0 = `ddgi_ray_data`（SAMPLED_IMAGE 槽）
//   1 = 探针数据（state 字段，契约见 ddgi_probe_data.slang）
//   2 = `ddgi_distance_hist`（SAMPLED_IMAGE 槽，上一帧的距离图集）
//   3 = `ddgi_distance`（`RWTexture2D<float4>`，STORAGE 槽；格式 RG16F，只用 .rg）
//  35 = `scene.slang` 的 `rtgiParams`
//
// ## 未覆盖
//
// 同辐照度那条：纯算术对偶（tile 铺法 / border 取源 / texel→方向 / 距离截断上限）全部住在
// `rgl/ddgi_volume.cppm` 并有单测；本文件独有的只有「pow 权重 + 两个矩的累加 + hysteresis」。
// 渲染级验收（一条命令出图，探针漏光会直接体现在两臂成片的亮度差上）：
//   python3 tools/smoke.py shot --name ddgi_arm --start-frame 64 --set gi_source='"ddgi"'
// 读数与区域口径 → docs/ddgi_plan.md §8.1/§8.2；连拍那条为什么本刀还不可用 → 同文档 §8.10。

import scene;            // RtgiParamsBlock（binding 35）
import ddgi_octahedral;  // ddgiOctTileUv / ddgiOctDecode
import ddgi_volume;      // ddgiBorderSourceTexel
import ddgi_rays;        // ddgiRayDirection（与 trace 同一份方向集）
import ddgi_probe_data;  // DdgiProbeData / kDdgiProbeStateActive

/// push constant。布局契约 = 反射生成物自带的 sizeof/offsetof assert。
struct DdgiBlendDistancePush
{
    uint  atlasW;              // 距离图集宽（越界守卫）
    uint  atlasH;
    uint  raysPerProbe;        // 每探针射线数（累加上界，**从 0 开始**，见文件头差别 ③ 旁注）
    uint  numRaysFixed;        // 方向集分段点（必须与 trace 同值）
    uint  numTexels;           // 距离 tile 边长（含 border）
    uint  interiorTexels;
    uint  probeCount;
    uint  historyValid;        // 0 = 首帧 / 换代 ⟹ 丢弃历史
    float hysteresis;
    float distanceExponent;    // 权重指数（50）
    float maxRayDistance;      // 距离截断 = 1.5·|spacing|（CPU 由体积描述算，本文件不写死）
    float pad0;
    float rotationX, rotationY, rotationZ, rotationW;
};

[[vk::binding(0, 0)]] Texture2D<float4> g_rays;
[[vk::binding(1, 0)]] StructuredBuffer<DdgiProbeData> g_probeData;
[[vk::binding(2, 0)]] Texture2D<float4> g_hist;
[[vk::binding(3, 0)]] RWTexture2D<float4> g_out;

[[vk::push_constant]] DdgiBlendDistancePush push;


/// 组内共享：本 tile 全部 interior texel 本帧写出的值（border 从它取源）。16×16×16B = 4 KB。
groupshared float4 g_tile[16][16];

[shader("compute")]
[numthreads(16, 16, 1)]  // = 距离 tile 边长（与装饰器申报的 workgroup 逐字一致）
void main(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID,
    uint3 gid : SV_GroupID)
{
    // 图集两维都是 numTexels(16) 的整数倍 ⟹ workgroup 整体在场或整体缺席，barrier 不会半组卡
    // （逐字同辐照度那条，换 tile 尺寸时两条前提一起看）。
    if (tid.x >= push.atlasW || tid.y >= push.atlasH)
        return;

    const int2 local = int2(int(gtid.x), int(gtid.y));
    const int last = int(push.numTexels) - 1;
    const bool isBorder = local.x == 0 || local.x == last || local.y == 0 || local.y == last;
    const int3 counts = int3(readRtgiParams().grid.yzw);
    const int probeIndex = int(gid.y) + int(gid.x) * counts.x * counts.y;
    const bool inside = probeIndex < int(push.probeCount);

    if (!isBorder)
    {
        // 🔴 **首帧/换代不读 hist**（债-189 确定性半边，逐字同 `ddgi_blend_irradiance`）：
        //   距离图集与它的历史图都是 `initialLayout = eUndefined` 创建、从不清零 ⟹ 第 0 帧
        //   这次 Load 读的是未初始化显存。下面 `old` 那行用 `historyValid` 挡住了自己，
        //   `value` 这一路没挡 ⟹ 垃圾经 `g_tile`（border 取源）与帧末 commit blit 扩散，
        //   第 1 帧起再也分不出「历史」与「垃圾」。
        //   首帧取 0 = 「距离图集空」，与 §8.12 登记的已知热身行为一致（距离 0 ⟹ 切比雪夫
        //   可见性权重贴 `kVisibilityFloor` 0.05 保底 ⟹ GI 偏暗后回升），**不是**新行为。
        float4 value = push.historyValid != 0u
            ? g_hist.Load(int3(int(tid.x), int(tid.y), 0))
            : float4(0.0, 0.0, 0.0, 1.0);
        const bool active = inside && g_probeData[probeIndex].state == kDdgiProbeStateActive;
        if (active)
        {
            const float4 rotation = float4(push.rotationX, push.rotationY, push.rotationZ,
                push.rotationW);
            const float3 texelDir = ddgiOctDecode(
                ddgiOctTileUv(int2(int(tid.x), int(tid.y)), int(push.numTexels)));
            float sumDist = 0.0;
            float sumDistSq = 0.0;
            float sumW = 0.0;
            for (uint r = 0u; r < push.raysPerProbe; ++r)
            {
                const float4 ray = g_rays.Load(int3(int(r), probeIndex, 0));
                // 背面命中在 trace 侧被打成负 hitT，这里取绝对值（差别 ③）。
                const float hitT = min(abs(ray.a), push.maxRayDistance);
                const float c = max(0.0, dot(texelDir,
                    ddgiRayDirection(r, push.raysPerProbe, push.numRaysFixed, rotation)));
                const float w = pow(c, push.distanceExponent);
                sumDist += hitT * w;
                sumDistSq += hitT * hitT * w;
                sumW += w;
            }
            // 归一化：除 Σw（**不除 2**，见文件头差别 ②）。零权重时保持上一帧的值——
            // 写 0 会让采样面把该方向判成「贴脸被遮」，整枚探针变黑（无声）。
            if (sumW > 0.0)
            {
                float2 meanMeanSq = float2(sumDist, sumDistSq) / sumW;
                float2 old = push.historyValid != 0u ? value.rg : float2(0.0, 0.0);
                float h = push.hysteresis;
                if (dot(old, old) == 0.0)
                    h = 0.0;
                value = float4(lerp(meanMeanSq, old, h), 0.0, 1.0);
            }
        }
        g_tile[local.y][local.x] = value;
        // 🔴 **无条件写**（债-189 确定性半边，逐字同 `ddgi_blend_irradiance`）：原来只有
        //   `sumW > 0` 这一条路径写 g_out，非 active 与零权重两条**留空** ⟹ 那些 texel 永久
        //   保持图集的创建期内容（未初始化显存），并被帧末 commit blit 整张拷进 hist。
        //   改成写 `value` 之后，「零权重时保持上一帧的值」这条既有语义**不变**（首帧没有
        //   上一帧，取 0 = 「距离图集空」，见上面 §8.12 那段），只是「保持」第一次有了定义。
        g_out[int2(int(tid.x), int(tid.y))] = value;
    }

    // 🔴 全组统一 barrier（参考实现只在 border 分支里调 = 非一致执行，不照抄）。
    GroupMemoryBarrierWithGroupSync();

    if (isBorder && inside)
    {
        const int2 src = ddgiBorderSourceTexel(local, int(push.numTexels),
            int(push.interiorTexels));
        g_out[int2(int(tid.x), int(tid.y))] = g_tile[src.y][src.x];
    }
}
