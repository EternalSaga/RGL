--!role schema shader
-- math_ops_schema.lua
-- 阶段 1 第 4 小步 + 阶段 3 P2（docs/数学视图_plan.md）：Slang 自由函数签名校验清单
-- （mathOps 段）。
--
-- ## 覆盖口径（阶段 3 P2：rcas 试点扩面）
-- 首期 4 个函数验证「Slang 自由函数反射 → reflection_tool mathops →
-- kdx/generated/math_ops.json」端到端接线；P2 扩到 rcas 试点 pass（upscale_rcas）的
-- 7 个纯数学叶子 ⇒ 共 11 条。后续阶段按 8 pass 数学 op 与固定梯度表对应函数的实际
-- 需要扩充；本表不预写未来条数。
--
-- ## 双源纪律
-- 真相源 = 编译指定 shader 的 import 闭包里的 Slang 反射到自由函数签名；本表是
-- 「提取清单 + 交叉校验期望值」：
--   · params/returnType 与反射结果逐字比对（重载按签名选唯一），写错只会拒绝生成；
--   · sourceAnchor 必须逐字存在于 sourceModule 文本（唯一片段，含函数签名）；
--   · passState 用 kdx/base/pass_vocabulary.cppm 的实际 pass state 名。
--
-- 编译 shader 名单（cmake/KdxReflection.cmake::kdx_reflect_mathops，工具端逐 shader 一台
-- SlangContext 跨上下文查名）：
--   · upscale_accumulate_sharpen.comp.slang → upscale_common + upscale_math_accumulate：
--     lanczos2Resample / upscalePrepareColor / computeMaxKernelWeight（pass 7）；
--     upscaleRgbToLuma（共享叶子，直接消费点 = prepare_inputs）；
--   · upscale_rcas.comp.slang → upscale_common + upscale_math_rcas：
--     upscaleApproxReciprocalDeriv / upscaleRcasLuma2 / upscaleRcasNoiseResidual /
--     upscaleRcasNoiseFactor / upscaleRcasRingLobe / upscaleRcasResolve /
--     upscaleRcasFilterColors（pass 8 rcas 纯数学叶子）。
--
-- ## diff / adjointEntry / boundaryOpIds 口径（阶段 3 P2，按 upscale_grad_manifest.lua）
-- rcas 7 个函数均标 [Differentiable] 且被手写反向 `training_rcas_adjoint` 的
-- `bwd_diff(trainingRcasFilter)` 直接自动求导：固定梯度代理（近似倒数中心差分载体、
-- 折点次梯度/所走分支、除法奇点 `finiteOrZero`、输出存储 STE）已**写在函数体里的
-- no_diff/straight-through 或反向入口里**，没有单独命名的 manual adjoint 入口（所以
-- `diff = "autoBwd"`、`adjointEntry = ""`）；BoundaryOpSpec 注册表随阶段 3 P3 的
-- MathRecipe 落地（`kdx/scene/math_recipe_catalog_impl.cppm`，5 个 rcas 边界适配器 id）。
-- `boundaryOpIds` 只填**该 op 直接涉及的**边界适配器：`upscaleRcasRingLobe` 的奇点除法走
-- `rcas.finite_or_zero`；合成入口 `upscaleRcasFilterColors` 的调用面涉及 `rcas.store_ste` /
-- `rcas.bitcast_config` / `rcas.exposure_fallback`；固定顺序归约是 recipe 级适配（只进
-- `MathRecipe.boundaryOpIds`，不属某个纯函数 op）。首期 4 条仍空（其边界适配器未迁 recipe）。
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
        {
            name = "upscaleApproxReciprocalDeriv",
            passState = "upscale_rcas",
            sourceModule = "kdx/shaders/upscale_math_rcas.slang",
            entry = "upscaleApproxReciprocalDeriv",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float upscaleApproxReciprocalDeriv(float value)",
            returnType = "float",
            params = {
                { name = "value", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "upscaleRcasLuma2",
            passState = "upscale_rcas",
            sourceModule = "kdx/shaders/upscale_math_rcas.slang",
            entry = "upscaleRcasLuma2",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float upscaleRcasLuma2(float3 color)",
            returnType = "float",
            params = {
                { name = "color", type = "glm::vec3" },
            },
            boundaryOpIds = {},
        },
        {
            name = "upscaleRcasNoiseResidual",
            passState = "upscale_rcas",
            sourceModule = "kdx/shaders/upscale_math_rcas.slang",
            entry = "upscaleRcasNoiseResidual",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float upscaleRcasNoiseResidual(float bL, float dL, float eL, float fL, float hL)",
            returnType = "float",
            params = {
                { name = "bL", type = "float" },
                { name = "dL", type = "float" },
                { name = "eL", type = "float" },
                { name = "fL", type = "float" },
                { name = "hL", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "upscaleRcasNoiseFactor",
            passState = "upscale_rcas",
            sourceModule = "kdx/shaders/upscale_math_rcas.slang",
            entry = "upscaleRcasNoiseFactor",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float upscaleRcasNoiseFactor(float bL, float dL, float eL, float fL, float hL)",
            returnType = "float",
            params = {
                { name = "bL", type = "float" },
                { name = "dL", type = "float" },
                { name = "eL", type = "float" },
                { name = "fL", type = "float" },
                { name = "hL", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "upscaleRcasRingLobe",
            passState = "upscale_rcas",
            sourceModule = "kdx/shaders/upscale_math_rcas.slang",
            entry = "upscaleRcasRingLobe",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float upscaleRcasRingLobe(float3 b, float3 d, float3 f, float3 h, float rcasConfig,",
            returnType = "float",
            params = {
                { name = "b",          type = "glm::vec3" },
                { name = "d",          type = "glm::vec3" },
                { name = "f",          type = "glm::vec3" },
                { name = "h",          type = "glm::vec3" },
                { name = "rcasConfig", type = "float" },
                { name = "nz",         type = "float" },
            },
            boundaryOpIds = { "rcas.finite_or_zero" },
        },
        {
            name = "upscaleRcasResolve",
            passState = "upscale_rcas",
            sourceModule = "kdx/shaders/upscale_math_rcas.slang",
            entry = "upscaleRcasResolve",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float3 upscaleRcasResolve(float3 b, float3 d, float3 e, float3 f, float3 h, float lobe)",
            returnType = "glm::vec3",
            params = {
                { name = "b",    type = "glm::vec3" },
                { name = "d",    type = "glm::vec3" },
                { name = "e",    type = "glm::vec3" },
                { name = "f",    type = "glm::vec3" },
                { name = "h",    type = "glm::vec3" },
                { name = "lobe", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "upscaleRcasFilterColors",
            passState = "upscale_rcas",
            sourceModule = "kdx/shaders/upscale_math_rcas.slang",
            entry = "upscaleRcasFilterColors",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float3 upscaleRcasFilterColors(float3 b, float3 d, float3 e, float3 f, float3 h,",
            returnType = "glm::vec3",
            params = {
                { name = "b",          type = "glm::vec3" },
                { name = "d",          type = "glm::vec3" },
                { name = "e",          type = "glm::vec3" },
                { name = "f",          type = "glm::vec3" },
                { name = "h",          type = "glm::vec3" },
                { name = "rcasConfig", type = "float" },
            },
            boundaryOpIds = { "rcas.store_ste", "rcas.bitcast_config", "rcas.exposure_fallback" },
        },
    },
}
