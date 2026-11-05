// rtgi_units.slang —— RTGI 两条数据产品（辐亮度 L / 辐照度 E）之间的**唯一换算点**。
//
// ## 为什么需要这个模块（SSOT）
//
// 实时链的线上数据产品统一是**辐亮度 L**：trace 的 `E = π·mean(L)` 里 π 只在消费者乘一次，
// 链上（trace / temporal / à-trous / upsample）永远不出现 π。而**世界空间探针场**存的是
// **辐照度 E**（烘焙沿余弦加权半球积分的结果）。history-fix 要把探针场当"新露出像素的初值"
// 用，就必然有一次 E→L 的换算。
//
// 如果把 `3.14159265` 再写一份在 history-fix 里，链上就有两个 π 字面量，"两边各乘一次 =
// 亮 π 倍 / 都不乘 = 暗 π 倍"的失效形态会从"一个可乘点"变成"两个互相不知道的乘点"。
// 所以 π **只住在本文件**，对外只暴露两个**具名换算**：消费者用 `toIrradiance(L)`，
// history-fix 用 `toRadiance(E)`。契约从"π 的唯一乘处"升级为"π 的唯一出处 + 两个具名调用点"。
//
// 🔴 本文件是**叶子模块**：不 import 任何其它 shader 模块（不碰 scene / rtgi_probe_grid），
//    任何着色器 import 它都不会引入新的绑定/依赖边。
//
// ## 数值口径
//
// `E = π·L` 的 π 取 `3.14159265`（与旧消费者字面量逐字相同）——不是 `pi` 常量表达式：
// 换一个来源就换了最后一位的舍入，而出厂 GI 的四枚逐位锚吃的是这个确切值。

static const float kPi = 3.14159265;

/// 辐亮度 L → 辐照度 E（**消费者边界**：`rtgi.slang::rtgiIrradiance` 的实时分支）。
export float3 toIrradiance(float3 L)
{
    return kPi * L;
}

/// 辐照度 E → 辐亮度 L（**history-fix 边界**：探针先验进入实时链之前）。
export float3 toRadiance(float3 E)
{
    return E / kPi;
}

/// Lambert 漫反射出射 = E/π·albedo·(1−metallic)（**成片消费边界**：`rtgi.slang::rtgiDiffuse`）。
/// 这里的 `/π` 是 BRDF 的 1/π，与上面 GI 单位换算的 π 数值相同但语义不同；两者同住本文件
/// 是为了让"π 只有一个出处"在**字面量层面**也成立，而不是靠读者记得"那两个 π 不是一回事"。
export float3 lambertOutgoing(float3 E, float3 albedo, float metallic)
{
    return E / kPi * albedo * (1.0 - metallic);
}
