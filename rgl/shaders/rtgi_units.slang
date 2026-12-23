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

/// Lambert 漫反射出射 = E/π·diffuseBase（**成片消费边界**：`rtgi.slang::rtgiDiffuse`）。
/// 这里的 `/π` 是 BRDF 的 1/π，与上面 GI 单位换算的 π 数值相同但语义不同；两者同住本文件
/// 是为了让"π 只有一个出处"在**字面量层面**也成立，而不是靠读者记得"那两个 π 不是一回事"。
///
/// W-A3b：第二参从 `albedo + metallic` 收成 `MaterialLobes.diffuseBase`（派生点已乘过
/// `(1−metallic)(1−transmission)`）——本文件不再知道 metallic 的存在，金属/玻璃的漫反射
/// 归零由单点派生负责，不是在这里再乘一次。
export float3 lambertOutgoing(float3 E, float3 diffuseBase)
{
    return E / kPi * diffuseBase;
}

/// BRDF 侧取 π 的**读取面**（`restir_gi.slang` 的 GGX `D` 项与 Lambert 的 `1/π`）。
///
/// 🔴 **为什么是一条函数而不是把 `kPi` 直接 `export`**：本文件的契约是「π 只有一个**字面量**
/// 出处」，而导出裸常量会让下游写成 `kPi * x` 这种**看不出在做什么换算**的式子（四个具名换算
/// 的存在理由逐字见文件头）。函数形态还多买到一条：`tests/test_restir_gi.cppm` 的源树对账
/// 可以判「`restir_gi.slang` 里出现了 `brdfPi()`」而不是「出现了某个数」。
/// 值与 `pbr.slang::shadeLight` 里那个 `3.14159265` **逐字相同**（同一个 `kPi`），
/// 所以 ReSTIR 的 BRDF 与成片直接光的 GGX 在最后一位舍入上也一致。
export float brdfPi()
{
    return kPi;
}

/// 余弦 → **真立体角采样密度**（cosine-weighted hemisphere 的 PDF = cosθ/π，单位 sr⁻¹）。
///
/// 🔴 **为什么这是一条契约而不是一个除法**：ReSTIR 的 reservoir 里 `weightSum = 1/p`，而
/// Jacobian `J = [cos_new/d²_new]/[cos_orig/d²_orig]` 是**立体角测度比**（规格 §3.2
/// 的同一式子）。两者必须吃**同一个测度**：`p` 取无量纲的 `cosθ` 而 `J` 按 `cosθ/π` 推，
/// 就是"密度与测度比不同源"——换接收面时那个 π 不会自己出现，也不会自己消掉。
/// 所以密度换算必须**具名、单点**，而不是在各 pass 里各写一遍 `/ 3.14159`。
///
/// @param cosTheta 接收面法向与样本方向的点积，调用方负责 clamp 到 ≥ 0（掠射给 0）
/// @return 该方向上的立体角采样密度（sr⁻¹）。cosθ = 1 时 = 1/π ≈ 0.3183。
export float cosToSolidAnglePdf(float cosTheta)
{
    return cosTheta / kPi;
}
