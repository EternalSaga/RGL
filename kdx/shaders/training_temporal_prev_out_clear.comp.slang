// training_temporal_prev_out_clear.comp.slang —— 阶段 4 切片 3a dev-only 图内 compute：
// 时间维 warp 转置的定点累加缓冲清零（每帧在 scatter 之前全量覆写，无残留、无跨帧状态）。
//
// ## 口径/确定性
//
// 每个线程写一个 `TrainingAccumCell`（6×int32 = 24B，全 0）；pixel 由 16×16 网格覆盖，
// 节点体按输出分辨率发 bodyOwned dispatch（`ceil(W/16) × ceil(H/16)`），越界线程直接返回。
// 全量覆写 ⟹ 无需 host 清零、无原子；与 `training_temporal_prev_out_adjoint` 之间由
// `planTrainingGtBufferBarrier` 派生的 WAW barrier 保证顺序。
//
// 绑定面：
//   0 = g_accum（RWStructuredBuffer<TrainingAccumCell>，training_prev_out_dgrad_accum，
//       storageWrite）
// 无 clear/load 动作（buffer 不走图布局链）。
//
// 数学/量程推导 → `training_math_temporal.slang` 头注释。

import training_contract;

struct TrainingTemporalPrevOutClearPush
{
    uint width;
    uint height;
};

[[vk::push_constant]] TrainingTemporalPrevOutClearPush push;

[[vk::binding(0, 0)]] RWStructuredBuffer<TrainingAccumCell> g_accum;

[shader("compute")]
[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= push.width || dtid.y >= push.height)
        return;
    const uint index = dtid.y * push.width + dtid.x;
    const TrainingAccumCell zero = { 0, 0, 0, 0, 0, 0 };
    g_accum[index] = zero;
}
