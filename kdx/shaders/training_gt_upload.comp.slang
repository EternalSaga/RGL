// training_gt_upload.comp.slang —— 阶段 3B-2a dev-only 训练 loss 段 pass 1/3：GT 上传。
//
// 把训练子系统宿主写入 `training_gt_buffer`（rgba32_sfloat 原始字节，输出分辨率）的
// GT 帧拷进图属附件 `training_gt`。GT 由 `training_dataset` 解析 `gt-dynamic-seq-v1`
// manifest + KDXRAW01 帧，构造期校验格式/尺寸/有限性后 fail-fast；本 pass 只做逐像素搬运。
//
// 绑定面：
//   0 = g_gtBuffer（StructuredBuffer<float4>，training_gt_buffer，storageRead）
//   1 = g_gtImage（RWTexture2D<float4>，training_gt，storageImageWrite）
// 线程组 8×8×1；dispatch 尺寸 = imageExtent（training_gt 输出分辨率）。
//
// 宿主写入 → 本 pass 读取的 hostWrite→computeRead buffer 屏障由图计划发出
// （`planTrainingGtBufferBarrier`，锚点 = 本 pass），节点体不私下发训练 buffer 屏障。

import training_contract;

struct TrainingGtUploadPush
{
    uint width;
    uint height;
};

[[vk::push_constant]] TrainingGtUploadPush push;

[[vk::binding(0, 0)]] StructuredBuffer<TrainingPixel> g_gtBuffer;
[[vk::binding(1, 0)]] RWTexture2D<float4> g_gtImage;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.width || tid.y >= push.height)
        return;
    const uint index = tid.y * push.width + tid.x;
    const TrainingPixel pixel = g_gtBuffer[index];
    g_gtImage[uint2(tid.x, tid.y)] = float4(pixel.r, pixel.g, pixel.b, pixel.a);
}
