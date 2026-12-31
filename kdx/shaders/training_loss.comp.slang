// training_loss.comp.slang —— 阶段 3B-2a dev-only 训练 loss 段 pass 2/3：占位 L2 loss + dL/dout。
//
// ## 占位口径（与后续正式 loss 设计隔离，明确可替换）
//
// 当前是**线性 HDR RGB 的 L2 占位原语**，仅用 RGB 三通道（alpha 忽略，dL alpha 写 0）：
//
//   L = (1 / (3 * W * H)) * Σ_{像素 p, 通道 c∈{R,G,B}} (out(p,c) − gt(p,c))²
//
//   dL/dout(p,c) = 2 * (out(p,c) − gt(p,c)) / (3 * W * H)     （c∈{R,G,B}，alpha = 0）
//
// 这是可替换占位原语：正式 loss（天空掩膜 / 时域项 / 感知项等）后续替换本 shader 的
// 逐像素损失与梯度公式，图侧布局、GT/UPLOAD/归约骨架保持不变。
//
// ## 确定性块部分和（两段固定顺序归约的第一段）
//
// 线程组 16×16（dispatch = imageExtent，输出分辨率）：每线程处理一个像素，累加该像素
// RGB 平方误差；组内用 groupshared 固定树形归约（256→128→…→1，无 float 原子），
// thread 0 把本组部分和写到 `training_loss_partial` 的 (groupId.x, groupId.y) **固定槽位**。
// 第二段在 `training_loss_reduce.comp.slang` 按固定遍历顺序求和（无原子、两跑逐位可复现）。
//
// 绑定面：
//   0 = g_upscaleOut（Texture2D<float4>，upscale_out，sampleRead）
//   1 = g_gtImg（Texture2D<float4>，training_gt，sampleRead）
//   2 = g_dloss（RWTexture2D<float4>，training_dloss，storageImageWrite）
//   3 = g_lossPartial（RWTexture2D<float4>，training_loss_partial，storageImageWrite）
//
// 后续挂载钩子（本刀刻意不做）：
//   · 天空掩膜：按 GT alpha / 场景深度裁剪 loss 权重（进入逐像素 weight 因子）；
//   · 时域项：跨帧 GT 对齐与遮挡掩膜，需要上一帧 out/GT 的 history 附件；
//   · 正式 loss 公式替换：只换本文件逐像素项与梯度表达式，归约骨架不动。

struct TrainingLossPush
{
    uint width;
    uint height;
};

[[vk::push_constant]] TrainingLossPush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_upscaleOut;
[[vk::binding(1, 0)]] Texture2D<float4> g_gtImg;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_dloss;
[[vk::binding(3, 0)]] RWTexture2D<float4> g_lossPartial;

groupshared float s_partial[256];

[shader("compute")]
[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID, uint3 dtid : SV_DispatchThreadID)
{
    const uint groupIndex = tid.y * 16u + tid.x;
    const float invNormalizer = 1.0 / (3.0 * float(push.width) * float(push.height));
    float localSum = 0.0;

    if (dtid.x < push.width && dtid.y < push.height)
    {
        const int2 pix = int2(dtid.xy);
        const float3 outRgb = g_upscaleOut.Load(int3(pix, 0)).rgb;
        const float3 gtRgb = g_gtImg.Load(int3(pix, 0)).rgb;
        const float3 diff = outRgb - gtRgb;
        localSum = dot(diff, diff);
        const float3 dloss = 2.0 * invNormalizer * diff;
        g_dloss[pix] = float4(dloss, 0.0);
    }

    s_partial[groupIndex] = localSum;
    GroupMemoryBarrierWithGroupSync();

    // 固定顺序组内归约（无原子；步长与加法次序对每个 group 完全相同）。
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (groupIndex < stride)
            s_partial[groupIndex] += s_partial[groupIndex + stride];
        GroupMemoryBarrierWithGroupSync();
    }

    if (groupIndex == 0u)
        g_lossPartial[uint2(gid.x, gid.y)] = float4(s_partial[0], 0.0, 0.0, 0.0);
}
