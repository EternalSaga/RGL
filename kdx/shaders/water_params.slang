// water_params.slang —— 水面 v0 参数载体（**只被 water.comp import**）。
//
// 为什么不把 binding 53 声明在 scene.slang：`import scene` 的 compute shader 很多
// （rtgi à-trous / upsample / denoise / DI / restir ...），在 scene.slang 里加一条绑定会让
// 它们**全部**多一条 descriptor-table 项，compute binding 表与 push/绑定计数测试随之漂。
// 本文件只 import scene 拿契约 struct，再把 binding 53 与六个访问器收在这里；消费者只有
// water.comp。scene data 那边仍是同一块子范围描述符（kSceneDataWaterOffset，binding 53）。
//
// 字段语义/默认值 → scene.slang 的 WaterParamsBlock 注释 + WaterTuning（kdxbase）。

import scene;  // WaterParamsBlock（契约 struct 的唯一定义）

[[vk::binding(53, 0)]]
ConstantBuffer<WaterParamsBlock> sceneWater;

float4 readWaterView()
{
    return sceneWater.view;
}

float4 readWaterOptics()
{
    return sceneWater.optics;
}

float4 readWaterShallow()
{
    return sceneWater.shallow;
}

float4 readWaterDeep()
{
    return sceneWater.deep;
}

float4 readWaterAbsorption()
{
    return sceneWater.absorption;
}

float4 readWaterReflection()
{
    return sceneWater.reflection;
}

// ── 水体掩码（P1-E2）──
// 形状 = 世界 XZ 胶囊 (ax, az, bx, bz)（a == b = 圆盘）；半径前四个在 maskRadii、后三个在
// maskRadii2；maskParams = (扫描形状数, 软边宽度, 保留, 保留)。语义 → scene.slang 水面区注释。

float4 readWaterMaskShape(int i)
{
    return sceneWater.maskShapes[i];
}

float4 readWaterMaskParams()
{
    return sceneWater.maskParams;
}

/// 形状 i 的半径（容量 7 由契约 `WaterParamsBlock` 定）。
float readWaterMaskRadius(int i)
{
    return i < 4 ? sceneWater.maskRadii[i] : sceneWater.maskRadii2[i - 4];
}
