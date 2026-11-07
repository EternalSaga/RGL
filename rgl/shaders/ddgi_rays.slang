// ddgi_rays.slang —— DDGI 探针的**射线方向集**（纯函数，可 import，零绑定零状态）。
//
// ## 为什么这是一条缝（不是"顺手抽个函数"）
//
// 同一个方向集有**三个**消费者，且它们必须逐字同式：
//  · `ddgi_trace.comp.slang` 按方向追射线；
//  · `ddgi_blend_irradiance.comp.slang` 按方向做余弦加权；
//  · `ddgi_blend_distance.comp.slang` 同上。
// trace 与 blend 的方向一旦不同源，blend 就会把「A 方向的辐亮度」记到「B 方向的 texel」上——
// 画面照样有 GI，只是每个方向的能量被挪到了隔壁方向（本项目登记的无声形态，AGENTS 哲学第 1 条）。
// 抽成叶子模块（同 `ddgi_octahedral.slang` / `ddgi_volume.slang` 的立身之本）后，三份消费
// 拿到的是同一段码，而它不 import 任何别的 shader 模块 ⟹ 不引入新的依赖边。
//
// ## 与参考实现的对应
//
// `RTXGISphericalFibonacci` + `RTXGIQuaternionRotate` + `DDGIGetProbeRayDirection` 三件事的
// 本项目写法（规格读，不是 HLSL 移植）。CPU 对偶 = `ddgi_volume.cppm::ddgiSphericalFibonacci`
// （单测钉球面分布），旋转 = `ddgi_volume.cppm::ddgiRayRotation`（钉确定性：固定种子 + 帧号）。
//
// 🔴 尺寸类参数（每探针射线数、固定前缀长度）全部走参数，本文件不写常数。唯一的例外是黄金角
// `b` 与 `2π`——它们是**算法常数**（Spherical Fibonacci 的定义），不是可调参数。
//
// ## 未覆盖（写不出单测的部分与替代判据）
//
// 本文件是 GPU 侧代码，`just test` 跑不到；它的两份 CPU 对偶（`ddgiSphericalFibonacci` /
// `ddgiRayRotation`，同在 `rgl/ddgi_volume.cppm`）**有**单测（球面点互不重合、单位长、
// 同帧号逐位同、不同帧号不同）。但「GPU 上跑的那份与 CPU 这份逐式同形」这件事测不到
// ——三个消费者（trace + 两条 blend）共用本文件，所以它们**内部**不可能不一致，
// 不一致只会发生在"与 CPU 对偶漂移"这一侧。渲染级验收 = 换 GI 来源出图，能量同量级：
//   python3 tools/smoke.py shot --name ddgi_arm --start-frame 64 --set gi_source='"ddgi"'
// （方向集整个错了的画面形态是"GI 均匀但不对"，单帧看不出，靠的是与 sh9 臂的比值离开 1
//  再归因 → docs/ddgi_plan.md §8.1/§8.2）

static const float kDdgiTwoPi = 6.283185307179586476925286766559;

/// Spherical Fibonacci 球面均匀方向（第 `index` 个，共 `numSamples` 个）。
/// 黄金角 `b = (√5·0.5+0.5) − 1 = 1/φ`；`cosθ` 取每个样本区间的中点（`2i+1`）而不是端点，
/// 这样 `i = 0` 不落在极点、`i = n−1` 也不落在南极——两端点会让极点方向的余弦权重退化。
float3 ddgiSphericalFibonacci(int index, int numSamples)
{
    const float b = sqrt(5.0) * 0.5 + 0.5 - 1.0;
    const float phi = kDdgiTwoPi * frac(float(index) * b);
    const float cosTheta = 1.0 - (2.0 * float(index) + 1.0) / float(numSamples);
    const float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    return float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
}

/// 四元数旋转向量（`q = (x,y,z,w)`，`q·v·q⁻¹` 的展开形，不做第二次归一化）。
/// 调用方保证 `q` 是单位四元数（CPU 侧 `ddgiRayRotation` 由轴 + 角构造，构造性为单位长）。
float3 ddgiQuatRotate(float3 v, float4 q)
{
    const float3 b = q.xyz;
    const float b2 = dot(b, b);
    return v * (q.w * q.w - b2) + b * (2.0 * dot(v, b)) + cross(b, v) * (2.0 * q.w);
}

/// 射线号 → 单位方向。
///
/// 前 `numRaysFixed` 根 = **不旋转**的固定集（留给将来的 relocation/classification 做时序稳定
/// 的重估），其余 = 一枚独立的 `(raysPerProbe − numRaysFixed)` 点集再乘本帧旋转。
/// 🔴 两半各是一枚**独立**的 n 点集（不是「一枚 64 点集取前 32 / 后 32」）：同一枚点集切两段
/// 会让两半的极角分布互相错位，固定那半就不再是「旋转那半的稳态版本」。
/// @param rotation 本帧旋转（CPU 由固定种子 + 帧号算，**不读时钟** ⟹ 逐位确定）
float3 ddgiRayDirection(uint rayIndex, uint raysPerProbe, uint numRaysFixed, float4 rotation)
{
    if (rayIndex < numRaysFixed)
        return ddgiSphericalFibonacci(int(rayIndex), int(numRaysFixed));
    const int rotating = int(rayIndex - numRaysFixed);
    const int rotatingCount = int(raysPerProbe - numRaysFixed);
    // 退化档（固定射线占满全部）：调用点的循环根本不会进这条分支；兜 1 防除零把 NaN 扩散出去。
    if (rotatingCount <= 0)
        return ddgiSphericalFibonacci(rotating, 1);
    return normalize(ddgiQuatRotate(ddgiSphericalFibonacci(rotating, rotatingCount), rotation));
}
