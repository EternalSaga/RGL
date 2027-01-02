--!role schema shader
-- math_ops_schema.lua
-- 阶段 1 第 4 小步 + 阶段 3 P2（docs/数学视图_规范.md）：Slang 自由函数签名校验清单
-- （mathOps 段）。
--
-- ## 覆盖口径（阶段 3 P2 + 阶段 4 P4-A：rcas 试点 + pass5/6/7 扩面）
-- 首期 4 个函数验证「Slang 自由函数反射 → reflection_tool mathops →
-- kdx/generated/math_ops.json」端到端接线；P2 扩到 rcas 试点 pass（upscale_rcas）的
-- 7 个纯数学叶子（共 11 条）；P4-A 扩到 pass5/6/7 的 [Differentiable] 纯数学叶子：
-- reactivity 4 / instability 2 / accumulate_sharpen 新增 10 ⇒ 共 27 条；P5-1 扩到 GTAO
-- trace 的 2 条 nonDiff 纯数学双源叶子（`gtaoIntegrateArc` / `gtaoFalloff`，CPU 镜像 =
-- `kdx/base/render_math/gtao_math.cppm`）⇒ 共 29 条；P5-2 扩到 SSGI 三枚 pass 的 7 条 nonDiff 纯数学
-- 双源叶子（`ssgiCosineHemisphere` / `ssgiThicknessHit` / `ssgiMaxRayDistance` /
-- `ssgiTemporalAzimuthOffset` / `ssgiTemporalTapWeight` / `ssgiClampHistory` /
-- `ssgiSpatialEdgeWeight`，CPU 镜像 = `kdx/base/render_math/ssgi_math.cppm`）⇒ 共 36 条。可微 op 只收被
-- MathRecipe 引用的 op（`kdx/scene/math_recipe_catalog_*`），nonDiff 双源 op 只收
-- CPU↔shader 真两份同式的纯数学（不硬凑 CPU-only / shader-only：
--   · GTAO 残留 `gtaoSliceDirection`（CPU-only，shader 内联切片角公式、无同名函数）；
--   · SSGI CPU-only `ssgiThickness`（shader 内联 `max(sceneRadius*kSsgiThicknessRadii,...)`）、
--     `ssgiTemporalPhase`（shader 内联 `% 16u`）、`ssgiTemporalAccumulate`（shader 内联累积式）；
--   · SSGI shader-only `ssgiSpatialTapKernel` / `ssgiHashU32` / `ssgiRaySeed` /
--     `ssgiOrthonormalBasis` / `ssgiFallbackRadiance` / `ssgiMarchHiZ`（CPU 无同名对应物）；
-- 均不登记，残留记在 docs/数学视图_规范.md 阶段 5 / 实测数据 §20/§21）。
--
-- ## 双源纪律
-- 真相源 = 编译指定 shader 的 import 闭包里的 Slang 反射到自由函数签名；本表是
-- 「提取清单 + 交叉校验期望值」：
--   · params/returnType 与反射结果逐字比对（重载按签名选唯一），写错只会拒绝生成；
--   · sourceAnchor 必须逐字存在于 sourceModule 文本（唯一片段，含函数签名）；
--   · passState 用 kdx/base/core/pass_vocabulary.cppm 的实际 pass state 名；
--   · mirrorModule / mirrorAnchor（可选、成对：要么都空、要么都非空）标记 CPU 镜像
--     锚——`mirrorModule` 是 CPU 镜像模块（仓库相对路径），`mirrorAnchor` 必须逐字存在
--     于 mirrorModule 文本且唯一（与 sourceAnchor 同口径）；无镜像的 op 不写这两个字段
--     （JSON 产物同样只在非空时落地，既有 27 条形态不变）。
--
-- 编译 shader 名单（cmake/KdxReflection.cmake::kdx_reflect_mathops，工具端逐 shader 一台
-- SlangContext 跨上下文查名）：
--   · upscale_accumulate_sharpen.comp.slang → upscale_common + upscale_math_accumulate（pass 7）；
--   · upscale_rcas.comp.slang → upscale_common + upscale_math_rcas（pass 8）；
--   · upscale_prepare_reactivity.comp.slang → upscale_math_reactivity（pass 5）；
--   · upscale_luma_instability.comp.slang → upscale_math_instability（pass 6）；
--   · gtao_trace.comp.slang → GTAO trace 纯数学自由函数（pass `gtao_trace`，nonDiff）；
--   · ssgi_trace.comp.slang → SSGI trace 纯数学自由函数（pass `ssgi_trace`，nonDiff）；
--   · ssgi_temporal.comp.slang → SSGI 时域纯数学自由函数（pass `ssgi_temporal`，nonDiff）；
--   · ssgi_spatial.comp.slang → SSGI 空间滤波纯数学自由函数（pass `ssgi_spatial`，nonDiff）。
--
-- ## diff / adjointEntry / boundaryOpIds 口径（按 upscale_grad_manifest.lua）
-- 求导方式四档（与 `kdx/base/core/math_view.cppm` DiffMode 同词表）：
--   · `autoBwd`：无独立入口（`bwd_diff` 直接调叶子），`adjointEntry = ""`；
--   · `autoBwdThinWrapper`：该 op 的 `bwd_diff` 目标静态薄包装在伴随入口单元
--     （`adjointEntry` = 薄包装入口名，必须与引用 recipe 的 `adjoint.wrapperEntry` 一致；
--     同一薄包装可服务多个 op）；
--   · `manualAdjoint`：手写伴随入口（`adjointEntry` 必填）；
--   · `nonDiff`：不可微（无入口）。
-- 固定梯度代理（近似倒数中心差分载体、折点次梯度/所走分支、除法奇点 `finiteOrZero`、
-- 输出存储 STE、量化门 `no_diff(round)`）已**写在函数体里的 no_diff/straight-through
-- 或反向入口里**；BoundaryOpSpec 注册表由内建 `kdx/scene/math/math_recipe_catalog.cppm` /
-- `_impl.cppm` 的空白注册面承载，训练自持数据住
-- `kdx/app/subsystems/training/training_recipe_catalog_{rcas,mask,accum}.cppm`
-- （rcas 文件含 loss/reduction 声明），启动期经扩展注册面登记。
-- 例外：accum 的 13 条 ops 保持 `autoBwd` 空（`trainingAccumReplay` 是 pass 级重放薄包装，
-- 归 recipe 级 `adjoint.wrapperEntry`）；accum_lr 保持 recipe 级 `manualEntry` / `main`，
-- 不把 `main` 登记为 mathOp。
-- `boundaryOpIds` 只填**该 op 直接涉及的**边界适配器：`upscaleRcasRingLobe` 的奇点除法走
-- `rcas.finite_or_zero`；合成入口 `upscaleRcasFilterColors` 的调用面涉及 `rcas.store_ste` /
-- `rcas.bitcast_config` / `rcas.exposure_fallback`；`upscaleUpdateAccumulationPure` 的
-- 量化门走 `reactivity.quantize_gate`；`computeLumaInstabilityFactor` 的同号谓词走
-- `instability.sign_gate`；`computeAccumulationQuantizeGate` 的量化门走 `accum.quantize_gate`；
-- 固定顺序归约是 recipe 级适配（只进 `MathRecipe.boundaryOpIds`，不属某个纯函数 op）。
-- 首期 4 条仍空（其边界适配器未迁 recipe）。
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
            diff = "autoBwdThinWrapper",
            adjointEntry = "trainingRcasFilter",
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
        {
            name = "upscaleDisocclusionSaturate",
            passState = "upscale_prepare_reactivity",
            sourceModule = "kdx/shaders/upscale_math_reactivity.slang",
            entry = "upscaleDisocclusionSaturate",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float upscaleDisocclusionSaturate(float requiredDepthSeparation, float depthDifference)",
            returnType = "float",
            params = {
                { name = "requiredDepthSeparation", type = "float" },
                { name = "depthDifference", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "upscaleMotionDivergenceFactor",
            passState = "upscale_prepare_reactivity",
            sourceModule = "kdx/shaders/upscale_math_reactivity.slang",
            entry = "upscaleMotionDivergenceFactor",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float upscaleMotionDivergenceFactor(float nucleusDepthInMeters,",
            returnType = "float",
            params = {
                { name = "nucleusDepthInMeters", type = "float" },
                { name = "currentDepthInMeters", type = "float" },
                { name = "reprojectedVelocity", type = "float" },
                { name = "velocity4K", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "upscaleUpdateAccumulationPure",
            passState = "upscale_prepare_reactivity",
            sourceModule = "kdx/shaders/upscale_math_reactivity.slang",
            entry = "upscaleUpdateAccumulationPure",
            diff = "autoBwdThinWrapper",
            adjointEntry = "trainingReactivityReplay",
            sourceAnchor = "float2 upscaleUpdateAccumulationPure(float accumulation, float shadingChange,",
            returnType = "glm::vec2",
            params = {
                { name = "accumulation", type = "float" },
                { name = "shadingChange", type = "float" },
                { name = "disocclusion", type = "float" },
                { name = "accumulationAddedPerFrame", type = "float" },
                { name = "minDisocclusionAccumulation", type = "float" },
            },
            boundaryOpIds = { "reactivity.quantize_gate" },
        },
        {
            name = "upscaleReactiveShadingChange",
            passState = "upscale_prepare_reactivity",
            sourceModule = "kdx/shaders/upscale_math_reactivity.slang",
            entry = "upscaleReactiveShadingChange",
            diff = "autoBwdThinWrapper",
            adjointEntry = "trainingReactivityReplay",
            sourceAnchor = "float upscaleReactiveShadingChange(float dilatedRawReactive, float rawShadingChange,",
            returnType = "float",
            params = {
                { name = "dilatedRawReactive", type = "float" },
                { name = "rawShadingChange", type = "float" },
                { name = "reactivenessScale", type = "float" },
                { name = "shadingChangeScale", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "computeLumaInstabilityFactor",
            passState = "upscale_luma_instability",
            sourceModule = "kdx/shaders/upscale_math_instability.slang",
            entry = "computeLumaInstabilityFactor",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "UpscaleLumaInstabilityData computeLumaInstabilityFactor(UpscaleLumaInstabilityData data,",
            returnType = "UpscaleLumaInstabilityData",
            params = {
                { name = "data", type = "UpscaleLumaInstabilityData" },
                { name = "currentFrameLuma", type = "float" },
                { name = "exposureValue", type = "float" },
            },
            boundaryOpIds = { "instability.sign_gate" },
        },
        {
            name = "upscaleLumaInstabilityWeightedFactor",
            passState = "upscale_luma_instability",
            sourceModule = "kdx/shaders/upscale_math_instability.slang",
            entry = "upscaleLumaInstabilityWeightedFactor",
            diff = "autoBwdThinWrapper",
            adjointEntry = "trainingInstabilityWeightedReplay",
            sourceAnchor = "float upscaleLumaInstabilityWeightedFactor(float factor, float2 motionVector,",
            returnType = "float",
            params = {
                { name = "factor", type = "float" },
                { name = "motionVector", type = "glm::vec2" },
                { name = "disocclusion", type = "float" },
                { name = "reactiveMask", type = "float" },
                { name = "shadingChange", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "computeHrUv",
            passState = "upscale_accumulate_sharpen",
            sourceModule = "kdx/shaders/upscale_math_accumulate.slang",
            entry = "computeHrUv",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float2 computeHrUv(float2 pixelPos, float2 upscaleSize)",
            returnType = "glm::vec2",
            params = {
                { name = "pixelPos", type = "glm::vec2" },
                { name = "upscaleSize", type = "glm::vec2" },
            },
            boundaryOpIds = {},
        },
        {
            name = "computeLrUvJittered",
            passState = "upscale_accumulate_sharpen",
            sourceModule = "kdx/shaders/upscale_math_accumulate.slang",
            entry = "computeLrUvJittered",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float2 computeLrUvJittered(float2 hrUv, float2 jitterOffset, float2 renderSize)",
            returnType = "glm::vec2",
            params = {
                { name = "hrUv", type = "glm::vec2" },
                { name = "jitterOffset", type = "glm::vec2" },
                { name = "renderSize", type = "glm::vec2" },
            },
            boundaryOpIds = {},
        },
        {
            name = "computeReprojectedHrUv",
            passState = "upscale_accumulate_sharpen",
            sourceModule = "kdx/shaders/upscale_math_accumulate.slang",
            entry = "computeReprojectedHrUv",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float2 computeReprojectedHrUv(float2 hrUv, float2 motionVector)",
            returnType = "glm::vec2",
            params = {
                { name = "hrUv", type = "glm::vec2" },
                { name = "motionVector", type = "glm::vec2" },
            },
            boundaryOpIds = {},
        },
        {
            name = "computeKernelBiasWeight",
            passState = "upscale_accumulate_sharpen",
            sourceModule = "kdx/shaders/upscale_math_accumulate.slang",
            entry = "computeKernelBiasWeight",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float computeKernelBiasWeight(const AccumulatePassParams params, const AccumulatePassData data)",
            returnType = "float",
            params = {
                { name = "params", type = "AccumulatePassParams" },
                { name = "data",   type = "AccumulatePassData" },
            },
            boundaryOpIds = {},
        },
        {
            name = "computeKernelBias",
            passState = "upscale_accumulate_sharpen",
            sourceModule = "kdx/shaders/upscale_math_accumulate.slang",
            entry = "computeKernelBias",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float computeKernelBias(float downscaleFactorX, const AccumulatePassParams params,",
            returnType = "float",
            params = {
                { name = "downscaleFactorX", type = "float" },
                { name = "params",           type = "AccumulatePassParams" },
                { name = "data",             type = "AccumulatePassData" },
            },
            boundaryOpIds = {},
        },
        {
            name = "computeUpsampledBoxSampleWeight",
            passState = "upscale_accumulate_sharpen",
            sourceModule = "kdx/shaders/upscale_math_accumulate.slang",
            entry = "computeUpsampledBoxSampleWeight",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float computeUpsampledBoxSampleWeight(float2 srcSampleOffset, float onScreenFactor)",
            returnType = "float",
            params = {
                { name = "srcSampleOffset", type = "glm::vec2" },
                { name = "onScreenFactor",  type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "normalizeInitialUpsampleSample",
            passState = "upscale_accumulate_sharpen",
            sourceModule = "kdx/shaders/upscale_math_accumulate.slang",
            entry = "normalizeInitialUpsampleSample",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float3 normalizeInitialUpsampleSample(float3 sampleColor)",
            returnType = "glm::vec3",
            params = {
                { name = "sampleColor", type = "glm::vec3" },
            },
            boundaryOpIds = {},
        },
        {
            name = "computeAccumulationQuantizeGate",
            passState = "upscale_accumulate_sharpen",
            sourceModule = "kdx/shaders/upscale_math_accumulate.slang",
            entry = "computeAccumulationQuantizeGate",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float computeAccumulationQuantizeGate(float accumulation)",
            returnType = "float",
            params = {
                { name = "accumulation", type = "float" },
            },
            boundaryOpIds = { "accum.quantize_gate" },
        },
        {
            name = "unexposeHistoryColor",
            passState = "upscale_accumulate_sharpen",
            sourceModule = "kdx/shaders/upscale_math_accumulate.slang",
            entry = "unexposeHistoryColor",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float3 unexposeHistoryColor(float3 historyColor, float exposureValue)",
            returnType = "glm::vec3",
            params = {
                { name = "historyColor",  type = "glm::vec3" },
                { name = "exposureValue", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "rectifyReactiveFactor",
            passState = "upscale_accumulate_sharpen",
            sourceModule = "kdx/shaders/upscale_math_accumulate.slang",
            entry = "rectifyReactiveFactor",
            diff = "autoBwd",
            adjointEntry = "",
            sourceAnchor = "float rectifyReactiveFactor(float reactiveMask)",
            returnType = "float",
            params = {
                { name = "reactiveMask", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "gtaoIntegrateArc",
            passState = "gtao_trace",
            sourceModule = "kdx/shaders/gtao_trace.comp.slang",
            entry = "gtaoIntegrateArc",
            diff = "nonDiff",
            adjointEntry = "",
            sourceAnchor = "float gtaoIntegrateArc(float h1, float h2, float n)",
            mirrorModule = "kdx/base/render_math/gtao_math.cppm",
            mirrorAnchor = "float gtaoIntegrateArc(float h1, float h2, float n) {",
            returnType = "float",
            params = {
                { name = "h1", type = "float" },
                { name = "h2", type = "float" },
                { name = "n",  type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "gtaoFalloff",
            passState = "gtao_trace",
            sourceModule = "kdx/shaders/gtao_trace.comp.slang",
            entry = "gtaoFalloff",
            diff = "nonDiff",
            adjointEntry = "",
            sourceAnchor = "float gtaoFalloff(float dist, float radius)",
            mirrorModule = "kdx/base/render_math/gtao_math.cppm",
            mirrorAnchor = "float gtaoFalloff(float dist, float radius) {",
            returnType = "float",
            params = {
                { name = "dist",   type = "float" },
                { name = "radius", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "ssgiCosineHemisphere",
            passState = "ssgi_trace",
            sourceModule = "kdx/shaders/ssgi_trace.comp.slang",
            entry = "ssgiCosineHemisphere",
            diff = "nonDiff",
            adjointEntry = "",
            sourceAnchor = "float3 ssgiCosineHemisphere(float u1, float u2)",
            mirrorModule = "kdx/base/render_math/ssgi_math.cppm",
            mirrorAnchor = "std::array<float, 3> ssgiCosineHemisphere(float u1, float u2) {",
            returnType = "glm::vec3",
            params = {
                { name = "u1", type = "float" },
                { name = "u2", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "ssgiThicknessHit",
            passState = "ssgi_trace",
            sourceModule = "kdx/shaders/ssgi_trace.comp.slang",
            entry = "ssgiThicknessHit",
            diff = "nonDiff",
            adjointEntry = "",
            sourceAnchor = "bool ssgiThicknessHit(float rayViewZ, float sceneViewZ, float thickness)",
            mirrorModule = "kdx/base/render_math/ssgi_math.cppm",
            mirrorAnchor = "bool ssgiThicknessHit(float rayViewZ, float sceneViewZ, float thickness) {",
            returnType = "bool",
            params = {
                { name = "rayViewZ",   type = "float" },
                { name = "sceneViewZ", type = "float" },
                { name = "thickness",  type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "ssgiMaxRayDistance",
            passState = "ssgi_trace",
            sourceModule = "kdx/shaders/ssgi_trace.comp.slang",
            entry = "ssgiMaxRayDistance",
            diff = "nonDiff",
            adjointEntry = "",
            sourceAnchor = "float ssgiMaxRayDistance(float sceneRadius)",
            mirrorModule = "kdx/base/render_math/ssgi_math.cppm",
            mirrorAnchor = "float ssgiMaxRayDistance(float sceneRadius) {",
            returnType = "float",
            params = {
                { name = "sceneRadius", type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "ssgiTemporalAzimuthOffset",
            passState = "ssgi_trace",
            sourceModule = "kdx/shaders/ssgi_trace.comp.slang",
            entry = "ssgiTemporalAzimuthOffset",
            diff = "nonDiff",
            adjointEntry = "",
            sourceAnchor = "float ssgiTemporalAzimuthOffset(uint frameIndex)",
            mirrorModule = "kdx/base/render_math/ssgi_math.cppm",
            mirrorAnchor = "float ssgiTemporalAzimuthOffset(uint32_t frameIndex) {",
            returnType = "float",
            params = {
                { name = "frameIndex", type = "uint32_t" },
            },
            boundaryOpIds = {},
        },
        {
            name = "ssgiTemporalTapWeight",
            passState = "ssgi_temporal",
            sourceModule = "kdx/shaders/ssgi_temporal.comp.slang",
            entry = "ssgiTemporalTapWeight",
            diff = "nonDiff",
            adjointEntry = "",
            sourceAnchor = "float ssgiTemporalTapWeight(float3 curNormal, float expectedPrevDepth,",
            mirrorModule = "kdx/base/render_math/ssgi_math.cppm",
            mirrorAnchor = "float ssgiTemporalTapWeight(const glm::vec3& curNormal, float expectedPrevDepth,",
            returnType = "float",
            params = {
                { name = "curNormal",        type = "glm::vec3" },
                { name = "expectedPrevDepth", type = "float" },
                { name = "histNormal",       type = "glm::vec3" },
                { name = "histDepth",        type = "float" },
            },
            boundaryOpIds = {},
        },
        {
            name = "ssgiClampHistory",
            passState = "ssgi_temporal",
            sourceModule = "kdx/shaders/ssgi_temporal.comp.slang",
            entry = "ssgiClampHistory",
            diff = "nonDiff",
            adjointEntry = "",
            sourceAnchor = "float3 ssgiClampHistory(float3 histColor, float3 mean, float3 stddev)",
            mirrorModule = "kdx/base/render_math/ssgi_math.cppm",
            mirrorAnchor = "glm::vec3 ssgiClampHistory(const glm::vec3& histColor, const glm::vec3& mean,",
            returnType = "glm::vec3",
            params = {
                { name = "histColor", type = "glm::vec3" },
                { name = "mean",      type = "glm::vec3" },
                { name = "stddev",    type = "glm::vec3" },
            },
            boundaryOpIds = {},
        },
        {
            name = "ssgiSpatialEdgeWeight",
            passState = "ssgi_spatial",
            sourceModule = "kdx/shaders/ssgi_spatial.comp.slang",
            entry = "ssgiSpatialEdgeWeight",
            diff = "nonDiff",
            adjointEntry = "",
            sourceAnchor = "float ssgiSpatialEdgeWeight(float3 centerNormal, float centerDepth, float3 tapNormal,",
            mirrorModule = "kdx/base/render_math/ssgi_math.cppm",
            mirrorAnchor = "float ssgiSpatialEdgeWeight(const glm::vec3& centerNormal, float centerDepth,",
            returnType = "float",
            params = {
                { name = "centerNormal", type = "glm::vec3" },
                { name = "centerDepth",  type = "float" },
                { name = "tapNormal",    type = "glm::vec3" },
                { name = "tapDepth",     type = "float" },
            },
            boundaryOpIds = {},
        },
    },
}
