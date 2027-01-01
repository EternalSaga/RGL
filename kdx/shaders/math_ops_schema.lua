--!role schema shader
-- math_ops_schema.lua
-- 阶段 1 第 4 小步（docs/数学视图_plan.md）：Slang 自由函数签名校验清单（mathOps 段）。
--
-- ## 覆盖口径（首期最小接线验证，不是全量承诺）
-- 首期只收 4 个真实纯数学函数，用来验证「Slang 自由函数反射 → reflection_tool mathops →
-- kdx/generated/math_ops.json」这条接线端到端成立。后续阶段再按 8 pass 数学 op 与固定梯度表
-- 对应函数的实际需要扩充；扩多少由那时决定，本表不预写未来条数。
--
-- ## 双源纪律
-- 真相源 = 编译指定 shader（kdx/shaders/upscale_accumulate_sharpen.comp.slang）的 import
-- 闭包里 Slang 反射到的自由函数签名；本表是「提取清单 + 交叉校验期望值」：
--   · params/returnType 与反射结果逐字比对（重载按签名选唯一），写错只会拒绝生成；
--   · sourceAnchor 必须逐字存在于 sourceModule 文本（唯一片段，含函数签名）；
--   · passState 用 kdx/base/pass_vocabulary.cppm 的实际 pass state 名。
--
-- 4 个函数（来自 upscale_accumulate_sharpen 的 import 闭包 = upscale_common +
-- upscale_math_accumulate）：
--   · lanczos2Resample / upscalePrepareColor / computeMaxKernelWeight ——
--     upscale_math_accumulate.slang（pass 7 accumulate_sharpen 的纯数学叶子）；
--   · upscaleRgbToLuma —— upscale_common.slang（共享叶子；直接消费点 = prepare_inputs）。
return {
    mathOps = {
        {
            name = "lanczos2Resample",
            passState = "upscale_accumulate_sharpen",
            sourceModule = "kdx/shaders/upscale_math_accumulate.slang",
            entry = "lanczos2Resample",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float4 lanczos2Resample(float4 c0, float4 c1, float4 c2, float4 c3, float t)",
            returnType = "glm::vec4",
            params = {
                { name = "c0", type = "glm::vec4" },
                { name = "c1", type = "glm::vec4" },
                { name = "c2", type = "glm::vec4" },
                { name = "c3", type = "glm::vec4" },
                { name = "t",  type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "upscalePrepareColor",
            passState = "upscale_accumulate_sharpen",
            sourceModule = "kdx/shaders/upscale_math_accumulate.slang",
            entry = "upscalePrepareColor",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float3 upscalePrepareColor(float3 inputColor, float exposureValue)",
            returnType = "glm::vec3",
            params = {
                { name = "inputColor",    type = "glm::vec3" },
                { name = "exposureValue", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "computeMaxKernelWeight",
            passState = "upscale_accumulate_sharpen",
            sourceModule = "kdx/shaders/upscale_math_accumulate.slang",
            entry = "computeMaxKernelWeight",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float computeMaxKernelWeight(float downscaleFactorX)",
            returnType = "float",
            params = {
                { name = "downscaleFactorX", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "upscaleRgbToLuma",
            passState = "upscale_prepare_inputs",
            sourceModule = "kdx/shaders/upscale_common.slang",
            entry = "upscaleRgbToLuma",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float upscaleRgbToLuma(float3 linearRgb)",
            returnType = "float",
            params = {
                { name = "linearRgb", type = "glm::vec3" },
            },
            boundaryOpIds = {},
        },
    },
}
