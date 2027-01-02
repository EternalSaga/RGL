// lights.slang — 多灯数据契约（前向/透明/DI 元素/RTGI 命中着色共用）
//
// P2-I I1：灯数组不再住在 scene data 尾区固定 UBO 里（旧 kMaxLights=8 的 LightArrayBlock 已删）。
// 运行期容量 = Resources 按场景灯数分配的 storage buffer（binding 24，StructuredBuffer<GpuLight>）：
//   · 有效灯数 = scene data 头区 `SceneHeaderBlock::lightCount`（binding 22；由每帧 fillLightData
//     写入、Renderer staging 上传，count 随场景灯数走，不再有 8 槽硬上限）；
//   · 灯元素 = GpuLight（反射生成的 C++ 同源结构，stride 64，4×vec4）；
//   · 读端（pbr.shadeLights / point_shadow / restir_init / rtgi_hit_lighting）只经下面两个
//     函数读，消费端不碰任何槽位上限常量。
// GpuLight struct + kGpuLightStride 经反射管线生成 C++ struct（generated/lights_types_generated.cppm）。
// 绑定号仍为 24：对应的 heap 槽由 Resources::forwardLightSlot 提供（与旧 UBO 子范围槽同槽位契约）。

import scene;  // readSceneLightCount（binding 22 头区 lightCount）

// ---- 单灯（float4 对齐，stride=64）----
struct GpuLight
{
    float4 direction;  // dir 光：世界方向（归一化，照射向）；point 光未用
    float4 position;   // point 光：世界位置（xyz），.w = mobility（0.0 = Static，1.0 = Dynamic）；dir 光未用
    float4 color;      // 光色 × intensity（CPU 预乘，同 LightDataGpu.color 语义）
    float4 params;     // .x = point 衰减半径（dir 光 = 0 表示无衰减），.y = 类型（0=dir, 1=point），
                       // .z = 发光体半径（米；0 = 理想点光），.w = 自发光灯具所属实例槽 + 1
                       //      （0 = 普通灯；点光阴影跳过该实例，GI 命中着色跳过灯具点光防与 E_emissive 双计）
};

// 点光可见度打包元素（binding 63 的 storage buffer 元素；每 uint 打包 4 盏灯 8-bit 可见度）。
// 独立命名 struct 让 stride-check 有契约类型可对账（生成为 C++ PointShadowWord）。
struct PointShadowWord
{
    uint packed;
};

// Tiled 光源剔除列表元素（binding 81 的 storage buffer 元素；每 uint 一个 packed 字）。
// 独立命名 struct 让 stride-check 有契约类型可对账（生成为 C++ DiTileWord）。
// 布局与 kdx/base/render_math/di_tile_math.cppm 同一份：头部 4 字 + 每 tile 64 字（slot0=count, 63 槽灯下标）。
struct DiTileWord
{
    uint packed;
};

[[vk::binding(24, 0)]]
StructuredBuffer<GpuLight> lightArray;

[[vk::binding(81, 0)]]
StructuredBuffer<DiTileWord> diTileLightBuffer;

// Tiled 光源剔除的形态常量（与 kdx/base/render_math/di_tile_math.cppm 同值，改一侧必须同步另一侧）。
static const uint kDiTileSize = 16u;
static const uint kDiTileHeaderWords = 4u;
static const uint kDiTileMaxLights = 63u;
static const uint kDiTileStride = 64u;

// Tiled 列表是否生效：头部 [0] = enabled（0 = 退回全灯遍历，逐位兼容旧路径）。
bool diTileListActive()
{
    return diTileLightBuffer[0].packed != 0u;
}

// 像素所属 tile 的列表基址：header[1]=tileCountX / header[2]=tileCountY / header[3]=stride；
// 越界像素按 clamp 到最后一格（NPOT 右/下边缘）。
uint diTileBaseOffset(uint2 pixel)
{
    const uint tileCountX = diTileLightBuffer[1].packed;
    const uint tileCountY = diTileLightBuffer[2].packed;
    const uint stride = diTileLightBuffer[3].packed;
    const uint tx = min(pixel.x >> 4u, tileCountX - 1u);
    const uint ty = min(pixel.y >> 4u, tileCountY - 1u);
    return kDiTileHeaderWords + (ty * tileCountX + tx) * stride;
}

uint readDiTileWord(uint idx)
{
    return diTileLightBuffer[idx].packed;
}

uint readLightCount()
{
    return readSceneLightCount();
}

GpuLight readGpuLight(uint i)
{
    return lightArray[i];
}

// 光源移动性（position.w：0.0 = Static，1.0 = Dynamic；docs/raster_di_plan.md §2.2）。
// 静态点光走载入期烘焙阴影，动态点光走运行期预算槽；消费方只经本函数判，不手比 .w。
export bool isGpuLightDynamic(GpuLight gl)
{
    return gl.position.w > 0.5;
}
