// transmission.slang -- 标准透射的共享纯函数（transparent.frag 与 point_shadow.frag 共用）。
//
// 为什么单独一个模块：两个入口都要同一套「IOR → F0」与「体积透射率（Beer–Lambert）」算式。
// 各写一份 = 两份迟早漂（本项目反复踩的形态），而它们都是无绑定、无状态的纯函数，正好住一个
// helper 模块里，被 import 进各自的编译单元。

import scene;  // ObjectMaterialExt（scene.slang 的材质扩展表契约）
import material_lobes;  // iorToF0：IOR→F0 的唯一算式（本文件的 transmissionF0 只转发）

/// IOR → 法向入射 F0（标准 glTF 近似：`((ior − 1)/(ior + 1))²`）。
/// ior < 1 按 1 夹住（分母不会过零，结果 ∈ [0,1)）。
/// 🔴 算式单一来源 = `material_lobes.slang::iorToF0`；本函数只是既有调用面的转发，
/// 不要再把公式抄回来（`transparent.frag` / `point_shadow.frag` 的 import 面不变）。
float3 transmissionF0(float ior)
{
    return iorToF0(ior);
}

/// `KHR_materials_volume` 的 Beer–Lambert 透射率 = `attenuationColor^(thickness/attenuationDistance)`。
///
/// 退化档（全部返回 1 = 不衰减，也是 glTF 的默认语义）：
///   · thickness ≤ 0（规范默认 0 = 薄壳不染色）；
///   · attenuationDistance ≤ 0 或 inf（规范默认 inf = 不衰减）。
/// 🔴 防 `pow(0, 0)` 与 0/0 NaN：先判退化再除；底数 saturate（attenuationColor 是颜色，
/// 负值/超 1 不该进 pow）。指数 = 厚度/距离是标准的比值口径，单位互相约掉。
float3 volumeTransmittance(ObjectMaterialExt ext)
{
    const float thickness = max(ext.thickness, 0.0);
    const float distance = ext.attenuationDistance;
    if (thickness <= 0.0 || distance <= 0.0 || distance > 1e30)
        return float3(1.0);
    return pow(saturate(ext.attenuationColor.rgb), thickness / distance);
}
