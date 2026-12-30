--!role schema shader
-- scene_forward_schema.lua
-- scene data 头契约（单灯头 @0-48）：scene.slang 的 SceneLight struct 经 C API 反射
-- 生成 C++ struct（generated/scene_forward_types_generated.cppm），替换 vkresources.cppm
-- 原手写 LightDataGpu（双源消除，见 git:docs/archive/slang_api_reflection_research.md）。
-- SceneLight = scene data 头 @0-48（shader 端 readSceneLight 消费，取共享 eyePos/ambient）。
return {
    -- 前向头 struct（C API 实查布局，逐字段 offsetof static_assert；schema 降为提取清单 +
    -- 交叉校验期望值——shader 端 SceneLight 字段/顺序是布局真相源，本表须与其一致）
    vertexLayouts = {
        {
            name = "SceneLight",
            stride = 48,
            attributes = {
                { name = "direction", type = "vec3", offset = 0 },
                { name = "eyePos",    type = "vec3", offset = 12 },
                { name = "color",     type = "vec3", offset = 24 },
                { name = "ambient",   type = "vec3", offset = 36 },
            },
        },
        -- Phase 10 批 10.2a 单源化：per-object 材质/几何表条目（scene.slang ObjectDraw，
        -- 表基址 @525824 stride 52，见 scene_data.cppm kSceneDataDrawTableOffset）。
        -- 生成 C++ struct 替换手写 ObjectDrawGpu（双源消除）；字段声明序 = 内存序
        --（scalar layout 0/4/8/16/32 无 padding，shader 端 Load<ObjectDraw> 整读）。
        {
            name = "ObjectDraw",
            stride = 52,  -- 材质类别收敛刀 A：尾追加 MaterialClass（4B），既有偏移 0/4/8/16/32 不动
            attributes = {
                { name = "totalTriangles",    type = "uint", offset = 0 },
                { name = "vertexOffset",      type = "uint", offset = 4 },
                { name = "roughnessMetallic", type = "vec2", offset = 8 },
                { name = "baseColor",         type = "vec4", offset = 16 },
                { name = "emissive",          type = "vec4", offset = 32 },
                { name = "materialClass",     type = "MaterialClass", offset = 48 },
            },
        },
        -- 室内场景 P2a：per-object 材质扩展表条目（scene.slang ObjectMaterialExt，表基址 =
        -- scene_data_material.cppm kSceneDataObjectMaterialExtOffset，stride 96 × (4096 + 1 哨兵)，
        -- 读取面 = scene_tables.slang binding 54）。字段按使用方分组（transmission/ior/volume、
        -- clearcoat、sheen、法线约定、W-A3a 光瓣数据），零/中性值 = 无扩展。字段序 = 内存序
        -- （scalar layout 下 0/4/8/12/16/32/36/40/44/48/64/68/72/76/88/92 无 padding）。
        -- W-A3a 尾追加 32B：旧 10 字段的偏移 0..63 一个不动，stride 64→96。
        {
            name = "ObjectMaterialExt",
            stride = 96,
            attributes = {
                { name = "transmission",        type = "float", offset = 0 },
                { name = "ior",                 type = "float", offset = 4 },
                { name = "thickness",           type = "float", offset = 8 },
                { name = "attenuationDistance", type = "float", offset = 12 },
                { name = "attenuationColor",    type = "vec4",  offset = 16 },
                { name = "clearcoat",           type = "float", offset = 32 },
                { name = "clearcoatRoughness",  type = "float", offset = 36 },
                { name = "sheenRoughness",      type = "float", offset = 40 },
                { name = "normalYSign",         type = "float", offset = 44 },
                { name = "sheenColor",          type = "vec4",  offset = 48 },
                -- W-A3a：MaterialLobes GPU 数据面（surfaceModel = CPU 解析好的 0..4 tag；
                -- wet* = WetFilmParams 展开，无 wet_film = 全零）。语义 → scene.slang 注释。
                { name = "surfaceModel",       type = "uint",   offset = 64 },
                { name = "wetAmount",          type = "float", offset = 68 },
                { name = "wetThickness",       type = "float", offset = 72 },
                { name = "wetAbsorption",      type = "vec3",  offset = 76 },
                { name = "wetIor",             type = "float", offset = 88 },
                { name = "wetRoughness",       type = "float", offset = 92 },
            },
        },
        -- 室内场景 P2b：透射参数区（scene.slang TransmissionParamsBlock，binding 56，区基址 =
        -- scene_data_transmission.cppm kSceneDataTransmissionOffset，16B = 1×vec4）。
        -- viewport = (渲染宽, 渲染高, 1/宽, 1/高)：透明段把 SV_Position.xy 折成屏幕 uv 的
        -- 唯一分辨率来源（RenderExtent → SceneFrameData → 本块，不手抄第二份）。
        {
            name = "TransmissionParamsBlock",
            stride = 16,
            attributes = {
                { name = "viewport", type = "vec4", offset = 0 },
            },
        },
        -- I2 Phase 1b：点光阴影策略区（scene.slang PointShadowPolicyBlock，binding 73，
        -- 区基址 = scene_data kSceneDataPointShadowPolicyOffset）。12×vec4 = 192B：
        -- selection/rt/evssm/flags 各一 + overrides[8]（数组字段形态同 IrradianceBlock 的
        -- vec4[9]）。字段语义与编码 → scene.slang 该 struct 注释；决策函数 →
        -- point_shadow_policy.slang。
        {
            name = "PointShadowPolicyBlock",
            stride = 192,
            attributes = {
                { name = "selection", type = "vec4",    offset = 0 },
                { name = "rt",        type = "vec4",    offset = 16 },
                { name = "evssm",     type = "vec4",    offset = 32 },
                { name = "flags",     type = "vec4",    offset = 48 },
                { name = "overrides", type = "vec4[8]", offset = 64 },
            },
        },
        -- 骨骼动画 B1a：per-object 蒙皮表条目（scene.slang ObjectSkin，表基址由
        -- scene_data.cppm kSceneDataObjectSkinOffset 承载，stride 16 = 4×uint），
        -- 容量 4096 + 1 毒化哨兵。本批零消费者（jointCount 恒 0），B1b 才接读取面。
        {
            name = "ObjectSkin",
            stride = 16,
            attributes = {
                { name = "skinVertexAddressLo", type = "uint", offset = 0 },
                { name = "skinVertexAddressHi", type = "uint", offset = 4 },
                { name = "paletteOffset",       type = "uint", offset = 8 },
                { name = "jointCount",          type = "uint", offset = 12 },
            },
        },
        -- 簇化轴 ★1-a1i：per-object 簇区间表条目（scene.slang ObjectClusterRange，
        -- 表基址 @724224 stride 16，见 scene_data.cppm kSceneDataClusterRangeOffset）。
        -- 方案 B（docs/mdi_plan.md §10.1）：**新增独立表**而非给 ObjectDraw 加字段——
        -- 现有结构逐字节不动 ⟹「门关逐位不变」是构造性成立，不是靠"没人读新字段"。
        -- ★1-a2-i：第 4 字段由补齐位 `reserved` 转正为 `cullBase`（逐簇剔除标志数组的
        -- 本 object 首项下标）——口径与「为什么不能用 base+簇内序 当下标」见 scene.slang。
        {
            name = "ObjectClusterRange",
            stride = 16,
            attributes = {
                { name = "base",      type = "uint", offset = 0 },
                { name = "count",     type = "uint", offset = 4 },
                { name = "l0Count",   type = "uint", offset = 8 },
                { name = "cullBase",  type = "uint", offset = 12 },
            },
        },
        -- 迁移批 1（§9.5 binding 32）：湿面区类型化载体（scene.slang WetParamsBlock，
        -- ConstantBuffer<WetParamsBlock> 经子范围描述符指向 scene data 湿面区
        -- kSceneDataWetOffset，32B = 2×vec4）。字段语义 → scene.slang 湿面区注释。
        {
            name = "WetParamsBlock",
            stride = 32,
            attributes = {
                { name = "params",  type = "vec4", offset = 0 },
                { name = "spatial", type = "vec4", offset = 16 },
            },
        },
        -- 水面 v0 参数区（binding 53，scene data 尾区 256B = 16×vec4）：scene.slang 的
        -- WaterParamsBlock 经子范围描述符指向 kSceneDataWaterOffset。字段语义 → scene.slang
        -- 水面区注释；CPU 默认值唯一真相源 = WaterTuning（kdxbase）。
        -- P1-E2 起 256B（9 个掩码 vec4 追加）：恰好填满 256B 对齐间隙 ⟹ 后续区基址不动。
        {
            name = "WaterParamsBlock",
            stride = 256,
            attributes = {
                { name = "view",       type = "vec4", offset = 0 },
                { name = "optics",     type = "vec4", offset = 16 },
                { name = "shallow",    type = "vec4", offset = 32 },
                { name = "deep",       type = "vec4", offset = 48 },
                { name = "absorption", type = "vec4", offset = 64 },
                { name = "reflection", type = "vec4", offset = 80 },
                -- 水体掩码（E2）：7 个胶囊/圆盘 + 半径 + (数量, 软边)。
                { name = "maskShapes", type = "vec4[7]", offset = 96 },
                { name = "maskRadii",  type = "vec4", offset = 208 },
                { name = "maskRadii2", type = "vec4", offset = 224 },
                { name = "maskParams", type = "vec4", offset = 240 },
            },
        },
        -- RTGI 探针网格参数（binding 35，scene data 尾区 160B = 10×vec4）：
        -- light.frag 的 GI 项消费；字段语义 → scene.slang RtgiParamsBlock 注释。
        {
            name = "RtgiParamsBlock",
            stride = 160,
            attributes = {
                { name = "grid",     type = "vec4", offset = 0 },
                { name = "origin",   type = "vec4", offset = 16 },
                { name = "extent",   type = "vec4", offset = 32 },
                { name = "aoParams", type = "vec4", offset = 48 },
                -- 阶段 3（表面探针消费）：x = 消费门、yzw = 渲染原点 − RT 原点（每帧收窄）。
                -- 字段语义 → scene.slang RtgiParamsBlock::surfaceParams 注释。
                { name = "surfaceParams", type = "vec4", offset = 64 },
                -- 布局占位：探针 GI 删除后保留的两格（恒 0、无消费者），不动原布局。
                { name = "reservedGi0", type = "vec4", offset = 80 },
                { name = "reservedGi1", type = "vec4", offset = 96 },
                -- 共享坐标数学：渲染原点 − RT 原点；消费者 = 接触阴影 rt / RTAO / 点光阴影 / RTGI。
                { name = "rtgiGridShift", type = "vec4", offset = 112 },
                -- ReSTIR final 口径门（2026-11-11 标准 BRDF final）：x = 出射 radiance 门。
                -- 加这一格把本区从 128B 撑到 144B ⟹ kSceneDataRtgiBytes / kSceneDataBytes
                -- 与 tests/test_rtgi_params 的偏移镜像同步跟改。字段语义 → scene.slang 注释。
                { name = "finalParams", type = "vec4", offset = 128 },
                -- 上一帧的坐标平移（债-211）：上一帧渲染原点 − RT 原点。把 144B 撑到 160B。
                -- 字段语义 → scene.slang 注释；读取面 = prevSceneToScene。
                { name = "prevRtgiGridShift", type = "vec4", offset = 144 },
            },
        },
        -- 批 R（§9.4 推论）：ObjectMatrix 惯用法登记为**契约类型**（scene.slang struct，
        -- 列主序 4×float4，stride 64）。此前它只是 shader-local——契约里的矩阵禁止
        -- float4x4 字段（Slang 对 float4x4 成员发 RowMajor，m[0] ≠ 内存列 0，§9.4 实测），
        -- 矩阵进 UBO 契约只能靠它**作为字段嵌进**别的契约 struct（SceneHeader.skyInvVP /
        -- TAA 两份矩阵 / SSR.viewProj / 阴影 VP 数组），前提是它是可反射的契约类型。
        -- 副产品：R3 契约集合机械取自生成物 ⟹ 本 struct 一进，StructuredBuffer<ObjectMatrix>
        -- 自动放行（后续 MVP 表/对象矩阵表批直接受益）。
        {
            name = "ObjectMatrix",
            stride = 64,
            attributes = {
                { name = "c0", type = "vec4", offset = 0 },
                { name = "c1", type = "vec4", offset = 16 },
                { name = "c2", type = "vec4", offset = 32 },
                { name = "c3", type = "vec4", offset = 48 },
            },
        },
        -- I2 Phase 3a：点光 EVSSM face 数据区（scene.slang PointShadowFaceBlock，binding 74，
        -- 区基址 = scene_data_point_shadow kSceneDataPointShadowFaceOffset）。4352B =
        -- 48×ObjectMatrix（3072）+ 48×vec4 nearRange（768）+ 4×8×vec4（灯位置/参数/图集/tile 映射）。
        -- 固定容量：灯 8（kPointShadowEvssmMaxLights）/ 面 48 / 场景灯下标映射 32。
        -- 依赖方向：排在 ObjectMatrix 之后（数组元素是契约 struct，发射顺序 = 本表书写顺序）。
        {
            name = "PointShadowFaceBlock",
            stride = 4352,
            attributes = {
                { name = "viewProj",           type = "ObjectMatrix[48]", offset = 0 },
                { name = "nearRange",          type = "vec4[48]",         offset = 3072 },
                { name = "lightPositionRange", type = "vec4[8]",          offset = 3840 },
                { name = "lightParams",        type = "vec4[8]",          offset = 3968 },
                { name = "lightAtlas",         type = "vec4[8]",          offset = 4096 },
                { name = "lightTileBase",      type = "vec4[8]",          offset = 4224 },
            },
        },
        -- 迁移批 2（§9.5 binding 27）：辐照度区类型化载体（scene.slang IrradianceBlock，
        -- ConstantBuffer<IrradianceBlock> 经子范围描述符指向 scene data 辐照度区
        -- kSceneDataIrradianceOffset，144B = 9×vec4，.xyz=系数 .w 留白）。
        -- 数组字段形态首个消费者：typeToCppType 的 Kind::Array 分支产出 std::array<glm::vec4, 9>。
        {
            name = "IrradianceBlock",
            stride = 144,
            attributes = {
                { name = "sh", type = "vec4[9]", offset = 0 },
            },
        },
        -- 迁移批 S-1（§9.5 binding 28）：阴影光空间 VP 区类型化载体（scene.slang
        -- ShadowViewProjBlock，ConstantBuffer<ShadowViewProjBlock> 经子范围描述符指向 scene
        -- data 阴影 VP 区 kSceneDataShadowMatrixOffset，256B = 4 槽 × ObjectMatrix）。
        -- **契约 struct 的数组字段**首个消费者（批 R 登记的 ObjectMatrix 在此被嵌进契约，
        -- 上面那条注释列的四个用途之一）：typeToCppType 的 Kind::Array 分支取元素 struct 名
        -- → std::array<ObjectMatrix, 4>，与 schema 侧 vertexAttrCppType 的 "T[N]" 分支同源。
        -- 依赖方向：必须排在 ObjectMatrix 之后（发射顺序 = 本表书写顺序，见
        -- generator.cppm::generateCppmFromSlang 的 [FAIL]）。
        {
            name = "ShadowViewProjBlock",
            stride = 256,
            attributes = {
                { name = "viewProj", type = "ObjectMatrix[4]", offset = 0 },
            },
        },
        -- 迁移批 S-2（§9.5 binding 29）：阴影采样参数区类型化载体（scene.slang
        -- ShadowParamsBlock，ConstantBuffer<ShadowParamsBlock> 经子范围描述符指向 scene
        -- data 阴影参数区 kSceneDataShadowParamsOffset，144B = 9×vec4）。
        -- **合并原 7 个各 16B 的独立小区**（splits/texel/params/atlas 连排 + IZB/PCSS/
        -- EVSSM/EVSSM 常量各占一个 256 台阶 = 1024B → 128B），字段序 = 合并前的物理序
        --（前四段本就同区连排，逐字节同；后三段搬家，写端按本 struct 整块 memcpy）。
        -- 债-157 尾追加 depthBias（逐级 NDC 深度偏置，索引 = cascade）：144B，参数区
        -- 256 对齐 ⟹ 其后 TAA 区基址不动（scene_data.cppm 的区注释）。
        {
            name = "ShadowParamsBlock",
            stride = 144,
            attributes = {
                { name = "splits",      type = "vec4", offset = 0 },
                { name = "texelSizes",  type = "vec4", offset = 16 },
                { name = "params",      type = "vec4", offset = 32 },
                { name = "atlas",       type = "vec4", offset = 48 },
                { name = "izb",         type = "vec4", offset = 64 },
                { name = "pcss",        type = "vec4", offset = 80 },
                { name = "evssm",       type = "vec4", offset = 96 },
                { name = "evssmConst",  type = "vec4", offset = 112 },
                { name = "depthBias",   type = "vec4", offset = 128 },
            },
        },
        -- 迁移批 S-3（§9.5 binding 31）：SSR 区类型化载体（scene.slang SsrParamsBlock，
        -- ConstantBuffer<SsrParamsBlock> 经子范围描述符指向 scene data SSR 区
        -- kSceneDataSsrOffset，96B = mat4 + 2×vec4）。三段本就同区连排 ⟹ **零布局变更**
        --（区容量与合并前逐字节同，其后各区不动）。
        -- 「契约 struct 嵌契约 struct」的**非数组**形态消费者（ObjectMatrix 直接当字段，
        -- 批 R 那条注释列的四个用途之二）。
        {
            name = "SsrParamsBlock",
            stride = 96,
            attributes = {
                { name = "viewProj", type = "ObjectMatrix", offset = 0 },
                { name = "params",   type = "vec4", offset = 64 },
                { name = "gate",     type = "vec4", offset = 80 },
            },
        },
        -- 迁移批 S-5（§9.5 binding 22）：场景**头区**类型化载体（scene.slang
        -- SceneHeaderBlock，ConstantBuffer<SceneHeaderBlock> 经子范围描述符指向 scene data
        -- 头区 kSceneDataHeaderOffset = 0，144B = kSceneDataHeaderBytes）。
        -- 字段序 = 头区物理序：主光 @0（sizeof(SceneLight) = 48）、env 参数 @48
        -- （= kSceneDataEnvOffset 的派生式，本处把它变成**声明**）、skyInvVP @64
        -- （= kSceneDataSkyOffset）；P2-I I1 尾追加运行期灯元数据 @128..143（灯数/点光可见度
        -- 每像素 uint 数/渲染宽高）——前三字段偏移逐字节不变。
        {
            name = "SceneHeaderBlock",
            stride = 144,
            attributes = {
                { name = "light",           type = "SceneLight",   offset = 0 },
                { name = "envParams",       type = "vec4",         offset = 48 },
                { name = "skyInvVP",        type = "ObjectMatrix", offset = 64 },
                { name = "lightCount",      type = "uint",         offset = 128 },
                { name = "pointShadowWords", type = "uint",        offset = 132 },
                { name = "renderWidth",     type = "uint",         offset = 136 },
                { name = "renderHeight",    type = "uint",         offset = 140 },
            },
        },
        -- 迁移批 S-4（§9.5 binding 30）：TAA 区类型化载体（scene.slang TaaParamsBlock，
        -- ConstantBuffer<TaaParamsBlock> 经子范围描述符指向 scene data TAA 区
        -- kSceneDataTaaOffset，192B = 2×ObjectMatrix + 4×vec4）。六段自批 13.11 起本就同区
        -- 连排 ⟹ **零布局变更**（区容量与合并前逐字节同，其后 SSR/湿面/簇区间不动）。
        -- 「契约 struct 嵌契约 struct」非数组形态的第二个消费者（两份矩阵 = §9.4 定案：
        -- 契约里的矩阵一律 ObjectMatrix，禁 float4x4 字段）。依赖方向：排在 ObjectMatrix 之后。
        {
            name = "TaaParamsBlock",
            stride = 192,
            attributes = {
                { name = "prevViewProj",     type = "ObjectMatrix", offset = 0 },
                { name = "motion",           type = "ObjectMatrix", offset = 64 },
                { name = "params",           type = "vec4", offset = 128 },
                { name = "prevContentShift", type = "vec4", offset = 144 },
                { name = "inputKernel",      type = "vec4", offset = 160 },
                { name = "clipControl",      type = "vec4", offset = 176 },
            },
        },
    },
    -- 契约 enum（材质类别收敛刀 A）：MaterialClass 的 case 值真相源。shader 侧
    -- material_class.slang 用同名 static const uint 锚点，反射面 3 对账二者相等
    -- （constants 段就是面 3 的对账面：schema 声明 = 唯一真相源，C++ 生成物吃这一份）。
    constants = {
        { name = "kMaterialClassPbr",        value = 0 },
        { name = "kMaterialClassVegetation", value = 1 },
        { name = "kMaterialClassLight",      value = 2 },
        { name = "kMaterialClassUnlit",      value = 3 },
        -- I2 Phase 1b：点光阴影策略块的线上编码（scene.slang PointShadowPolicyBlock）。
        -- shader 侧同名 `static const uint` 锚点住 point_shadow_policy.slang（对账面 3）；
        -- C++ 侧由本段生成 scene_forward_types_generated 的 constexpr（映射函数与测试吃它）。
        { name = "kPointShadowBackendOff",         value = 0 },
        { name = "kPointShadowBackendRtSsp",       value = 1 },
        { name = "kPointShadowBackendEvssm",       value = 2 },
        { name = "kPointShadowLayerMetricViewDepth", value = 0 },
        { name = "kPointShadowPolicyModeLegacy",   value = 0 },
        { name = "kPointShadowPolicyModeRtSsp",    value = 1 },
        { name = "kPointShadowPolicyModeEvssm",    value = 2 },
        { name = "kPointShadowPolicyModeHybrid",   value = 3 },
        { name = "kPointShadowOverrideCapacity",   value = 8 },
        -- I2 Phase 3a：点光 EVSSM face 数据契约的固定容量（scene.slang PointShadowFaceBlock）。
        -- C++ 侧 shadow_config::kPointShadowEvssmMaxLights 与之同值（配置上限校验读那份）。
        { name = "kPointShadowEvssmMaxLights",         value = 8 },
        { name = "kPointShadowEvssmFaceCapacity",      value = 48 },
        { name = "kPointShadowEvssmLightIndexCapacity", value = 32 },
        { name = "kPointShadowEvssmFaceCount",         value = 6 },
    },
    enums = {
        { name = "MaterialClass", cases = {
            { name = "Pbr",        value = 0 },
            { name = "Vegetation", value = 1 },
            { name = "Light",      value = 2 },
            { name = "Unlit",      value = 3 },
        } },
    },
}
