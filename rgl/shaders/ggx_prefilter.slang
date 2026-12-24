// ggx_prefilter.slang —— GGX 预滤波共享纯函数模块（零 binding、零 import 叶子）。
//
// ## 为什么抽成可 import 的零 binding 模块（唯一实现点）
//
// 同一套 GGX 重要性采样 + 逐样本滤波 LOD 现在有两个消费者，必须逐式等价：
//   ① `env_prefilter.comp.slang`：启动期 env cubemap 的 GGX 预滤波（本刀迁出）；
//   ② C2c-3 镜面探针 atlas 预滤波（`docs/渲染共享底座_plan.md` §5.4「预滤波单源」：
//      mip0 为原始射线辐亮度，mip1..L-1 先盒式链再 GGX filtered importance sampling，
//      roughness = level/(mips−1) 与 env 同口径）。
// 若两边各抄一份，标度常数（尤其 saTexel 里的 4π）、a2 计算、钳位顺序任何一处分叉都是
// 静默错图（债-144：漏 4π 让整张 env 预滤波图糊了七天）。故唯一实现住本文件，消费者
// 只准调 `ggxPrefilterSample`（采样循环与源图 binding 留在各消费者）。
//
// ## 零 binding / 零 import 纪律
//
// 本模块不声明任何 `[[vk::binding]]`、不 import 任何其它 shader 模块：它只吃形参，不给
// 消费者引入新的绑定面或依赖边（同 `wet_surface.slang` / `rtgi_units.slang` 的待遇）。
//
// ## 公式 / 常数出处
//
// - `radicalInverseVdC` / `hammersley` / `importanceSampleGGX`：Karis《Moving Frostbite to PBR》
//   与 glTF-IBL-Sampler 标准 GGX 半球重要性采样（a = roughness²、a2 = a⁴，TBN 绕 N）。
// - 逐样本 filtered importance sampling：Karis / GPU Gems 3 §20.4——每个样本按它自己覆盖的
//   立体角 `saSample = 1/(N·pdf)` 去读源图对应模糊级；`pdf = D_GGX(NoH)/4`（V=N 时 H→L 的
//   Jacobian 为 1/4）；一个源纹素立体角 `saTexel = 4π/(6·W²)`（cube 6 面各 W² 纹素铺满 4π）；
//   `lod = clamp(0.5·log2(saSample/saTexel) − srcBaseMip, 0, srcMaxLod)`。
// - 🔴 `saTexel` 分子上的 4π **不是可约掉的常数**（债-144）：分母漏 4π ⟹ LOD 恒定偏大
//   0.5·log2(4π) = 1.83 级 ⟹ 每个样本都去读比它自己足迹糊近两级的源，整张图偏糊。推导全文
//   → `env_prefilter.comp.slang` 文件头 + `docs/还债总账.md` 债-144/145。
// - LOD 先减 `srcBaseMip` 再钳进 `[0, mipLevels − srcBaseMip − 1]`：源视图只覆盖
//   `[srcBaseMip, mipLevels)`（视图地板是结构性防自引用，见 env_prefilter 文件头）。
// - `kGgxPi` 字面量与 env_prefilter 原 `kPi` **逐字符相同**（`3.14159265358979323846`）：
//   换一个来源就换了最后一位舍入，旧预滤波数值不变是迁移的验收口径。

static const float kGgxPi = 3.14159265358979323846;

// 低差异序列：radical inverse base 2（Van der Corput，位反转，Karis/GGX 标准，非 rand()）。
float radicalInverseVdC(uint bits)
{
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;  // / 0x100000000
}

// Hammersley 2D 低差异点集：Xi.x = radicalInverse（喂 cosTheta）、Xi.y = i/N（喂 phi）——
// 与 importanceSampleGGX 内的分量约定一一对应（任务指定）。
float2 hammersley(uint i, uint n)
{
    return float2(radicalInverseVdC(i), float(i) / float(n));
}

// GGX 半球重要性采样半向量 H（Karis importanceSampleGGX）：a = roughness²、a2 = a⁴，
// cosThetaH = sqrt((1−Xi.x)/((a2−1)·Xi.x + 1))，phi = 2π·Xi.y；绕 N 建 TBN 后返回世界半向量。
float3 importanceSampleGGX(float2 Xi, float3 N, float roughness)
{
    float a = roughness * roughness;
    float a2 = a * a;
    float phi = 2.0 * kGgxPi * Xi.y;
    float cosTheta = sqrt((1.0 - Xi.x) / ((a2 - 1.0) * Xi.x + 1.0));
    float sinTheta = sqrt(saturate(1.0 - cosTheta * cosTheta));
    // 以 +Z 为轴的半球半向量
    float3 Hh = float3(sinTheta * cos(phi), sinTheta * sin(phi), cosTheta);
    // N→世界 TBN（up 退化保护：N 近 ±Z 时切换 up）
    float3 up = abs(N.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 tangent = normalize(cross(up, N));
    float3 bitangent = cross(N, tangent);
    return normalize(tangent * Hh.x + bitangent * Hh.y + N * Hh.z);
}

/// 一个 GGX 预滤波样本：反射方向 L、`N·L`、以及该样本应读的**视图内** LOD。
struct GgxPrefilterSample
{
    float3 L;
    float NoL;
    float lod;
};

/// 逐样本 GGX 预滤波数学（Low-discrepancy 样本 i → (L, NoL, lod)）。
///
/// 调用方约定：只在 `NoL > 0.0` 时按 `lod` 采样并累加 `color * NoL / weight(NoL)`；
/// `NoL <= 0.0` 时返回原 `NoL`/`L` 且 `lod = 0.0`（不参与采样，保持原分支语义）。
/// 全部算术与字面量/操作顺序与旧 env_prefilter 主循环逐式相同（迁移口径 = 旧图数值不变）。
///
/// @param i 样本下标（Hammersley 的第 i 个点）
/// @param sampleCount 样本总数 N（= SAMPLE_COUNT，LOD 里 `1/(N·pdf)` 的 N）
/// @param N 预滤波方向 / 法线（单位；env 预滤波里 V=N）
/// @param V 视向（单位；env 预滤波里 V=N）
/// @param roughness 目标粗糙度（0..1；a2 = roughness⁴）
/// @param srcFaceSize 源 mip0 面边长（一个源纹素立体角的归一化）
/// @param mipLevels 源图总级数
/// @param srcBaseMip 源视图起始 mip（视图内 LOD 0 对应的绝对级）
/// @return L / NoL / 视图内 LOD
GgxPrefilterSample ggxPrefilterSample(uint i, uint sampleCount, float3 N, float3 V,
    float roughness, float srcFaceSize, uint mipLevels, uint srcBaseMip)
{
    GgxPrefilterSample s;
    float2 Xi = hammersley(i, sampleCount);
    float3 H = importanceSampleGGX(Xi, N, roughness);
    float3 L = normalize(reflect(-V, H));
    float NoL = dot(N, L);
    s.L = L;
    s.NoL = NoL;
    s.lod = 0.0;
    if (NoL > 0.0)
    {
        // Heitz D_GGX（与样本分布同一 a2 = roughness⁴）
        const float r2 = roughness * roughness;
        const float a2 = r2 * r2;
        const float saTexel =
            4.0 * kGgxPi / (6.0 * float(srcFaceSize) * float(srcFaceSize));
        // 源视图只覆盖 [srcBaseMip, mipLevels)，故 LOD 先减 baseMip 再钳到视图内
        const float srcBase = float(srcBaseMip);
        const float srcMaxLod = float(mipLevels - srcBaseMip) - 1.0;
        float NoH = max(dot(N, H), 0.0);
        float d = NoH * NoH * (a2 - 1.0) + 1.0;
        float D = a2 / (kGgxPi * d * d);
        float pdf = max(D * 0.25, 1e-20);
        float saSample = 1.0 / (float(sampleCount) * pdf);
        float lod = clamp(0.5 * log2(saSample / saTexel) - srcBase, 0.0, srcMaxLod);
        s.lod = lod;
    }
    return s;
}
