// training_contract.slang —— 阶段 3B-2a/阶段 4 切片 2 dev-only 训练 loss 段的 buffer 元素契约
// （可 import）。
//
// 【本文件存在 = R3 闸门 + 布局单一来源】
// `training_gt_upload.comp.slang` 与 `training_loss_reduce.comp.slang` 的
// `StructuredBuffer<T>` / `RWStructuredBuffer<T>` 元素类型必须住**可 import** 的契约单元：
// R3/R4 要求元素类型在反射契约集合内、且 SPV ArrayStride == 反射生成物 sizeof。
// 形态逐字照 `rt_gt_sky.slang` / `cull_tables.slang`：契约 struct 住这里 + schema 登记 +
// 两侧吃生成物（`training_contract_types_generated`）。
//
// 【为什么字段全是标量】
// 本仓全量 `-fvk-use-scalar-layout`；显式四个标量把 16B（4B 紧排、零 padding）写进声明本身，
// 掉 flag 时 schema 交叉校验 [FAIL]，而不是静默换步长。`TrainingPixel` 与 `training_gt_buffer`
// 的 raw rgba32_sfloat 字节（4×float/像素）逐字节同构；`TrainingScalar` 与
// `training_loss_scalar` 的 float4 标量槽同构。
struct TrainingPixel
{
    float r;  // @0
    float g;  // @4
    float b;  // @8
    float a;  // @12
};

/// 确定性 loss 标量槽：x = loss、y = spatialSumSq、z = 3*W*H（归一化分母）、
/// w = validPixels（l2_temporal 的有效像素数 N_valid；l2 / 首帧 = 0）。
struct TrainingScalar
{
    float loss;           // @0
    float sumSq;          // @4
    float normalizer;     // @8
    float validPixels;    // @12  l2_temporal = N_valid（l2 恒 0）
};
