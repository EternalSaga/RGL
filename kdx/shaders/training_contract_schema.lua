--!role schema shader
-- training_contract_schema.lua
-- 阶段 3B-2a dev-only 训练 loss 段的 buffer 元素契约（training_contract.slang 的
-- TrainingPixel / TrainingScalar）经 C API 反射生成 C++ struct
-- （generated/training_contract_types_generated.cppm），两侧共用一份 16B 布局。
--
-- 🔴 本表是「提取清单 + 交叉校验期望值」，布局真相源 = training_contract.slang 的字段
-- 声明序；reflection_tool slang 子任务拿编译器实查的 size/字段偏移与本表逐项比对，写错
-- 只会拒绝生成。
return {
    vertexLayouts = {
        -- 4 个标量 float，16B 零 padding（= rgba32_sfloat 原始字节布局）。
        {
            name = "TrainingPixel",
            stride = 16,
            attributes = {
                { name = "r", type = "float", offset = 0 },
                { name = "g", type = "float", offset = 4 },
                { name = "b", type = "float", offset = 8 },
                { name = "a", type = "float", offset = 12 },
            },
        },
        -- 4 个标量 float，16B 零 padding（= training_loss_scalar 标量槽；w = N_valid）。
        {
            name = "TrainingScalar",
            stride = 16,
            attributes = {
                { name = "loss",        type = "float", offset = 0 },
                { name = "sumSq",       type = "float", offset = 4 },
                { name = "normalizer",  type = "float", offset = 8 },
                { name = "validPixels", type = "float", offset = 12 },
            },
        },
        -- 6 个标量 int，24B 零 padding（= 时间维 warp 转置的定点商/余数累加单元）。
        {
            name = "TrainingAccumCell",
            stride = 24,
            attributes = {
                { name = "hiR", type = "int", offset = 0 },
                { name = "loR", type = "int", offset = 4 },
                { name = "hiG", type = "int", offset = 8 },
                { name = "loG", type = "int", offset = 12 },
                { name = "hiB", type = "int", offset = 16 },
                { name = "loB", type = "int", offset = 20 },
            },
        },
    },
}
