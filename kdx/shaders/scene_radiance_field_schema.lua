--!role schema shader
-- scene_radiance_field_schema.lua
-- 统一场景辐亮度场（SceneRadianceField）的提取清单 + 交叉校验期望值
-- （scene_radiance_field.slang 的 SceneRadianceFieldHeader / SceneSpecularProbe）。
--
-- 🔴 本表是「提取清单 + 交叉校验期望值」，布局真相源 = scene_radiance_field.slang 的
-- 字段声明序。reflection_tool slang 子命令拿编译器实查的 size/字段偏移/字段类型与本表
-- 逐项比对，不等即 [FAIL] 中止生成（tools/generator.cppm::validateSlangVertexLayout）。
-- 写错本表只会拒绝生成，不会生成出错位的结构体。
--
-- 期望值（64 = 16×4 与 32 = 8×4；C2c-3 起 offset48 = specularAtlasProbes）的**独立**判据在 tests/test_scene_radiance_field.cppm
-- ——那份不抄本表也不抄生成物，出处是"全标量、4B 对齐、零 padding"的闭式算术。
--
-- constants 段：反射端无对应数据，由本表直接生成 C++ constexpr（tools/generator.cppm）。
-- 同一批名字在 scene_radiance_field.slang 里是 `static const uint` 锚点，rules_reflection
-- 面 3 按名对账（它只解析十进制 `const uint 名 = 数字u;` ⟹ 魔数这里也写十进制，
-- 十六进制只在注释里）。
return {
    constants = {
        -- 'SRF1' 小端 = 0x31465253。
        { name = "kSceneRadianceFieldMagic", value = 826692179 },
        { name = "kSceneRadianceFieldVersion", value = 4 },
        -- 每探针 cube 面数（Vulkan cube 层序 +X,−X,+Y,−Y,+Z,−Z）；atlasLayers = 本值 × 探针数
        { name = "kSceneSpecularCubeFaceCount", value = 6 },
        -- flags 位
        { name = "kSceneRadianceFieldFlagDiffuse", value = 1 },
        { name = "kSceneRadianceFieldFlagSpecular", value = 2 },
        { name = "kSceneRadianceFieldFlagSkyFallbackSkybox", value = 4 },
        { name = "kSceneRadianceFieldFlagSkyFallbackSkyTable", value = 8 },
        { name = "kSceneRadianceFieldFlagIncludesDirect", value = 16 },
        { name = "kSceneRadianceFieldFlagSunInSkySH", value = 32 },
        { name = "kSceneRadianceFieldFlagEnvIntensityAtBake", value = 64 },
        -- skyFallbackMode（查找策略）
        { name = "kSceneRadianceFieldSkyFallbackNone", value = 0 },
        { name = "kSceneRadianceFieldSkyFallbackSkybox", value = 1 },
        { name = "kSceneRadianceFieldSkyFallbackSkyTable", value = 2 },
        -- units（0 = L 投影唯一允许；1 = 辐照度保留禁写）
        { name = "kSceneRadianceFieldUnitsRadianceProjection", value = 0 },
        { name = "kSceneRadianceFieldUnitsIrradianceReserved", value = 1 },
        -- 镜面探针 flags 位
        { name = "kSceneSpecularProbeFlagValid", value = 1 },
        { name = "kSceneSpecularProbeFlagFellBackToSkybox", value = 2 },
    },
    vertexLayouts = {
        -- 头部元数据：16 个 4B 标量，64B 零 padding。字段含义 / 单位口径 / 为什么网格几何
        -- 不在本头 → scene_radiance_field.slang 文件头。
        {
            name = "SceneRadianceFieldHeader",
            stride = 64,
            attributes = {
                { name = "magic",              type = "uint",  offset = 0 },
                { name = "version",            type = "uint",  offset = 4 },
                { name = "flags",              type = "uint",  offset = 8 },
                { name = "bounceCount",        type = "uint",  offset = 12 },
                { name = "diffuseProbeCount",  type = "uint",  offset = 16 },
                { name = "specularProbeCount", type = "uint",  offset = 20 },
                { name = "specularFaceSize",   type = "uint",  offset = 24 },
                { name = "specularMipCount",   type = "uint",  offset = 28 },
                { name = "specularAtlasLayers", type = "uint", offset = 32 },
                { name = "skyFallbackMode",    type = "uint",  offset = 36 },
                { name = "units",              type = "uint",  offset = 40 },
                { name = "envIntensity",       type = "float", offset = 44 },
                { name = "specularAtlasProbes", type = "uint", offset = 48 },
                { name = "specularResX",       type = "uint",  offset = 52 },
                { name = "specularResY",       type = "uint",  offset = 56 },
                { name = "specularResZ",       type = "uint",  offset = 60 },
            },
        },
        -- 镜面 radiance probe：位置/半径 + atlas 层号 + flags，pad 显式恒 0。
        {
            name = "SceneSpecularProbe",
            stride = 32,
            attributes = {
                { name = "posX",       type = "float", offset = 0 },
                { name = "posY",       type = "float", offset = 4 },
                { name = "posZ",       type = "float", offset = 8 },
                { name = "radius",     type = "float", offset = 12 },
                { name = "atlasLayer", type = "uint",  offset = 16 },
                { name = "flags",      type = "uint",  offset = 20 },
                { name = "pad0",       type = "uint",  offset = 24 },
                { name = "pad1",       type = "uint",  offset = 28 },
            },
        },
        -- 逐镜面探针 flags 槽（烘焙 compute 原子 OR Fallback；16B = storage buffer 偏移对齐）。
        {
            name = "SceneSpecularProbeFlag",
            stride = 16,
            attributes = {
                { name = "flags", type = "uint", offset = 0 },
                { name = "pad0",  type = "uint", offset = 4 },
                { name = "pad1",  type = "uint", offset = 8 },
                { name = "pad2",  type = "uint", offset = 12 },
            },
        },
        -- 镜面场运行时回退计数（binding 79）：四个 uint 标量，16B 零 padding。
        {
            name = "SceneRadianceFieldFallbackStat",
            stride = 16,
            attributes = {
                { name = "sampled",      type = "uint", offset = 0 },
                { name = "coverageMiss", type = "uint", offset = 4 },
                { name = "notReady",     type = "uint", offset = 8 },
                { name = "reserved",     type = "uint", offset = 12 },
            },
        },
    },
}
