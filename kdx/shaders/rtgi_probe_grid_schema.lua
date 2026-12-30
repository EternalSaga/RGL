--!role schema shader
-- rtgi_probe_grid_schema.lua
-- RTGI 批 2 刀 5：世界空间 SH9 辐照度探针网格的两张 buffer 元素契约
-- （rtgi_probe_grid.slang 的 RtgiProbeGridCell / RtgiProbeGridColor）经 C API 反射生成 C++ struct
-- （generated/rtgi_probe_grid_types_generated.cppm），CPU 落盘/纹理拷贝与 GPU 写侧共用一份布局。
--
-- 🔴 **本表是「提取清单 + 交叉校验期望值」，布局真相源 = rtgi_probe_grid.slang 的字段声明序**。
-- reflection_tool slang 子命令拿编译器实查的 size/字段偏移/字段类型与本表逐项比对，不等即
-- [FAIL] 中止生成（tools/generator.cppm::validateSlangVertexLayout）。写错本表只会拒绝生成，
-- 不会生成出错位的结构体。
--
-- 期望值（108 = 27×4 与 16 = 3×4 + pad）的**独立**判据在 tests/test_rtgi_bake.cppm
-- ——那份不抄本表也不抄生成物，出处是"全标量、4B 对齐、零 padding"的闭式算术。
--
-- 为什么必须走反射管线（而不是手写字节 + static_assert）：R3 闸门要求 StructuredBuffer 的
-- 元素类型在反射生成契约集合内——完整理由 → rtgi_probe.slang / rtgi_probe_grid.slang 文件头。
return {
    vertexLayouts = {
        -- 一条探针 cell：9 个 radiance 投影系数 × rgb = 27 个标量 float，108B 零 padding。
        -- 系数含义 / 落盘布局 = rtgi_probe_grid.slang 文件头（两侧共同契约的原文）。
        {
            name = "RtgiProbeGridCell",
            stride = 108,
            attributes = {
                { name = "c0r", type = "float", offset = 0 },
                { name = "c0g", type = "float", offset = 4 },
                { name = "c0b", type = "float", offset = 8 },
                { name = "c1r", type = "float", offset = 12 },
                { name = "c1g", type = "float", offset = 16 },
                { name = "c1b", type = "float", offset = 20 },
                { name = "c2r", type = "float", offset = 24 },
                { name = "c2g", type = "float", offset = 28 },
                { name = "c2b", type = "float", offset = 32 },
                { name = "c3r", type = "float", offset = 36 },
                { name = "c3g", type = "float", offset = 40 },
                { name = "c3b", type = "float", offset = 44 },
                { name = "c4r", type = "float", offset = 48 },
                { name = "c4g", type = "float", offset = 52 },
                { name = "c4b", type = "float", offset = 56 },
                { name = "c5r", type = "float", offset = 60 },
                { name = "c5g", type = "float", offset = 64 },
                { name = "c5b", type = "float", offset = 68 },
                { name = "c6r", type = "float", offset = 72 },
                { name = "c6g", type = "float", offset = 76 },
                { name = "c6b", type = "float", offset = 80 },
                { name = "c7r", type = "float", offset = 84 },
                { name = "c7g", type = "float", offset = 88 },
                { name = "c7b", type = "float", offset = 92 },
                { name = "c8r", type = "float", offset = 96 },
                { name = "c8g", type = "float", offset = 100 },
                { name = "c8b", type = "float", offset = 104 },
            },
        },
        -- instanceIndex → 静态派生材质切片（r/g/b=baseColorFactor 兼容旧 GT；diffuse/spec/roughness
        -- = MaterialLobes；surfaceModel/behaviorFlags 显式行为差异；后 10 个 float = 命中处
        -- 采 ORM 后重派生所需的 canonical 因子 + 资产 wet_film 快照）。
        {
            name = "RtgiProbeGridColor",
            stride = 96,
            attributes = {
                { name = "r",             type = "float", offset = 0 },
                { name = "g",             type = "float", offset = 4 },
                { name = "b",             type = "float", offset = 8 },
                { name = "pad",           type = "float", offset = 12 },
                { name = "diffuseR",      type = "float", offset = 16 },
                { name = "diffuseG",      type = "float", offset = 20 },
                { name = "diffuseB",      type = "float", offset = 24 },
                { name = "specR",         type = "float", offset = 28 },
                { name = "specG",         type = "float", offset = 32 },
                { name = "specB",         type = "float", offset = 36 },
                { name = "roughness",     type = "float", offset = 40 },
                { name = "transmission",  type = "float", offset = 44 },
                { name = "surfaceModel",  type = "uint",  offset = 48 },
                { name = "behaviorFlags", type = "uint",  offset = 52 },
                { name = "metallicFactor", type = "float", offset = 56 },
                { name = "roughnessFactor",type = "float", offset = 60 },
                { name = "ior",            type = "float", offset = 64 },
                { name = "wetAmount",      type = "float", offset = 68 },
                { name = "wetThickness",   type = "float", offset = 72 },
                { name = "wetAbsorptionR", type = "float", offset = 76 },
                { name = "wetAbsorptionG", type = "float", offset = 80 },
                { name = "wetAbsorptionB", type = "float", offset = 84 },
                { name = "wetIor",         type = "float", offset = 88 },
                { name = "wetRoughness",   type = "float", offset = 92 },
            },
        },
        -- A3c 收尾：烘焙命中面湿面调制参数快照（`g_wet` binding 17，单元素 buffer）。
        -- 12 个标量 float = 48B 零 padding；字段序/偏移 = rtgi_probe_grid.slang 声明序。
        {
            name = "RtgiProbeGridWet",
            stride = 48,
            attributes = {
                { name = "strength",        type = "float", offset = 0 },
                { name = "dark",            type = "float", offset = 4 },
                { name = "roughLo",         type = "float", offset = 8 },
                { name = "roughHi",         type = "float", offset = 12 },
                { name = "rippleAmp",       type = "float", offset = 16 },
                { name = "puddleFreqRadii", type = "float", offset = 20 },
                { name = "rtToWetAnchorX",  type = "float", offset = 24 },
                { name = "rtToWetAnchorZ",  type = "float", offset = 28 },
                { name = "ssrGateLo",       type = "float", offset = 32 },
                { name = "ssrGateHi",       type = "float", offset = 36 },
                { name = "sceneRadius",     type = "float", offset = 40 },
                { name = "pad",             type = "float", offset = 44 },
            },
        },
        -- 自发光发射面采样（`rtgi_emissive_probe.comp.slang` 的输入；10 个标量 float = 40B 零 padding）。
        {
            name = "RtgiEmissiveSample",
            stride = 40,
            attributes = {
                { name = "posX",    type = "float", offset = 0 },
                { name = "posY",    type = "float", offset = 4 },
                { name = "posZ",    type = "float", offset = 8 },
                { name = "normalX", type = "float", offset = 12 },
                { name = "normalY", type = "float", offset = 16 },
                { name = "normalZ", type = "float", offset = 20 },
                { name = "colorR",  type = "float", offset = 24 },
                { name = "colorG",  type = "float", offset = 28 },
                { name = "colorB",  type = "float", offset = 32 },
                { name = "area",    type = "float", offset = 36 },
            },
        },
        -- 逐射线命中事实（0 = miss，k+1 = instanceIndex k）。落盘记录本体（两侧共同契约）。
        {
            name = "RtgiProbeGridHitRec",
            stride = 4,
            attributes = {
                { name = "instPlusOne", type = "uint", offset = 0 },
            },
        },
        -- MASK alpha-test 的实例几何表（顶点池 BDA 拆 lo/hi + 步长 + ObjectDraw 下标）。
        {
            name = "RtgiProbeGridInstance",
            stride = 16,
            attributes = {
                { name = "vertexAddressLo", type = "uint", offset = 0 },
                { name = "vertexAddressHi", type = "uint", offset = 4 },
                { name = "vertexStride",    type = "uint", offset = 8 },
                { name = "objectIndex",     type = "uint", offset = 12 },
            },
        },
        -- M1b：逐实例 MASK 判定输入（baseColor 纹理段 id / cutoff / 是否 MASK / ORM 纹理段 id）。
        {
            name = "RtgiProbeGridMask",
            stride = 16,
            attributes = {
                { name = "textureId",    type = "uint",  offset = 0 },
                { name = "alphaCutoff",  type = "float", offset = 4 },
                { name = "isMask",       type = "uint",  offset = 8 },
                { name = "ormTextureId", type = "uint",  offset = 12 },
            },
        },
        -- M1b 对拍：逐实例 alpha-test 记账（判定次数 / 拒绝次数）。
        {
            name = "RtgiProbeGridMaskStat",
            stride = 8,
            attributes = {
                { name = "evaluated", type = "uint", offset = 0 },
                { name = "rejected",  type = "uint", offset = 4 },
            },
        },
        -- 逐射线 UV 通路记录（M1a）：u/v + 重心重建残差 + 命中哨兵。
        {
            name = "RtgiProbeGridUV",
            stride = 16,
            attributes = {
                { name = "u",            type = "float", offset = 0 },
                { name = "v",            type = "float", offset = 4 },
                { name = "baryResidual", type = "float", offset = 8 },
                { name = "instPlusOne",  type = "uint",  offset = 12 },
            },
        },
        -- 命中计数（uint[2]：低档 / 高档各一格；整数原子和与次序无关）。
        {
            name = "RtgiProbeGridCounter",
            stride = 4,
            attributes = {
                { name = "hits", type = "uint", offset = 0 },
            },
        },
        -- 债-172：天空回落表的基面（20 条 × 三条边平面 = 9 个 float，36B 零 padding）。
        {
            name = "RtgiSkyBaseFace",
            stride = 36,
            attributes = {
                { name = "p0x", type = "float", offset = 0 },
                { name = "p0y", type = "float", offset = 4 },
                { name = "p0z", type = "float", offset = 8 },
                { name = "p1x", type = "float", offset = 12 },
                { name = "p1y", type = "float", offset = 16 },
                { name = "p1z", type = "float", offset = 20 },
                { name = "p2x", type = "float", offset = 24 },
                { name = "p2y", type = "float", offset = 28 },
                { name = "p2z", type = "float", offset = 32 },
            },
        },
        -- 债-172：天空回落表的细面（20·4^level 条 × 三条边平面 + 面均值 = 12 个 float，48B）。
        {
            name = "RtgiSkyCell",
            stride = 48,
            attributes = {
                { name = "p0x", type = "float", offset = 0 },
                { name = "p0y", type = "float", offset = 4 },
                { name = "p0z", type = "float", offset = 8 },
                { name = "p1x", type = "float", offset = 12 },
                { name = "p1y", type = "float", offset = 16 },
                { name = "p1z", type = "float", offset = 20 },
                { name = "p2x", type = "float", offset = 24 },
                { name = "p2y", type = "float", offset = 28 },
                { name = "p2z", type = "float", offset = 32 },
                { name = "meanR", type = "float", offset = 36 },
                { name = "meanG", type = "float", offset = 40 },
                { name = "meanB", type = "float", offset = 44 },
            },
        },
        -- 纹理平面暂存的一 texel（一个系数的 rgb + 恒 0 的 a；平面主序映射见 .slang 文件头）。
        {
            name = "RtgiProbeGridPlaneTexel",
            stride = 16,
            attributes = {
                { name = "r", type = "float", offset = 0 },
                { name = "g", type = "float", offset = 4 },
                { name = "b", type = "float", offset = 8 },
                { name = "a", type = "float", offset = 12 },
            },
        },
    },
}
