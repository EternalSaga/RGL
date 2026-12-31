--!role schema shader
-- upscale_trainable_params_schema.lua
-- 阶段 3B-1：自家上采样可训练参数缓冲契约（`upscale_params.slang` 的
-- `UpscaleTrainableParams`，36B）经 C API 反射生成 C++
-- （generated/upscale_trainable_params_types_generated.cppm）；CPU 侧打包与 GPU 侧
-- `StructuredBuffer<UpscaleTrainableParams>` 共用一份布局。
--
-- 🔴 布局真相源 = `upscale_params.slang` 的字段声明序；本表是「提取清单 + 交叉校验期望值」，
-- 写错只会拒绝生成（validateSlangVertexLayout），不会生成错位结构体。偏移期望值由
-- tests/test_upscale_param_registry.cppm 独立钉住（不抄本表）。
--
-- 首期 6 项：5 旋钮 + `rcasConfig`（sharpness 的主机 `exp2` 单源结果，4 个 uint32；
-- `enableSharpening` 是宿主硬门不进缓冲；其余 71 项继续 push/编译期常量）。
return {
    vertexLayouts = {
        -- 36B = 5×float (0..20) + uint[4] (20..36)，4B 对齐零 padding（scalar layout）。
        {
            name = "UpscaleTrainableParams",
            stride = 36,
            attributes = {
                { name = "velocityFactor",             type = "float",   offset = 0 },
                { name = "reactivenessScale",          type = "float",   offset = 4 },
                { name = "shadingChangeScale",         type = "float",   offset = 8 },
                { name = "accumulationAddedPerFrame",  type = "float",   offset = 12 },
                { name = "minDisocclusionAccumulation",type = "float",   offset = 16 },
                { name = "rcasConfig",                 type = "uint[4]", offset = 20 },
            },
        },
        -- 阶段 3B-2b-1：GPU 消费值梯度契约（5 旋钮梯度 + rcasConfig[4] 梯度，float[4]）。
        -- sharpness 的语义梯度由主机链式法则换算（2*ln2*s），不进本结构。
        {
            name = "UpscaleTrainableParamGrads",
            stride = 36,
            attributes = {
                { name = "velocityFactor",             type = "float",    offset = 0 },
                { name = "reactivenessScale",          type = "float",    offset = 4 },
                { name = "shadingChangeScale",         type = "float",    offset = 8 },
                { name = "accumulationAddedPerFrame",  type = "float",    offset = 12 },
                { name = "minDisocclusionAccumulation",type = "float",    offset = 16 },
                { name = "rcasConfigGrad",             type = "float[4]", offset = 20 },
            },
        },
    },
}
