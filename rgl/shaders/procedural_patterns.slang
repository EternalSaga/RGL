// procedural_patterns.slang —— 零贴图程序化材质的图案库。
//
// ## 形态
// 每个图案 = 一个实现 `IPattern` 的 struct；入口 `procedural_geometry.frag.slang` 是
// `void main<P : IPattern>(...)`，由 `rgl_shader_specialize` 用 `-specialize <图案类型>`
// 逐图案编一份 SPV（RGL shader 风格纪律：不用 `#define` wrapper 造变体）。
//
// ## 参数从哪来（不另造真相源）
// 图案只消费 glTF 材质本来就有的三样：baseColor、roughness、metallic（ObjectDraw 里那份，
// 由资产 sidecar / glb 材质带来）。图案自己只决定**空间结构**（砖缝、木纹、石斑…），
// 不写死颜色常量——换资产只换材质参数，不重编 shader。
//
// ## UV 口径
// 资产在 Blender 侧按**米**铺 UV（1 UV 单位 = 1 m，见 goldensun_assets 的建造脚本）⟹
// 图案里的频率直接是"每米多少周期"，与资产尺寸无关。
//
// ## 法线
// 高度场用 UV 空间中心差分求梯度（不用 ddx/ddy）：确定性、与分辨率无关、TAA 友好。
// 切线空间法线由 `normalFromHeightGrad` 组装，入口再用资产自带 TANGENT 基变换到世界。

import procedural_noise;

/** 图案求值产物：G-buffer 需要的四项。normalTs = 切线空间法线（未归一化也可，入口归一化）。 */
struct SurfaceSample
{
    float3 albedo;
    float roughness;
    float metallic;
    float3 normalTs;
};

/** 图案接口。uv 单位 = 米；baseColor/roughness/metallic = 材质参数。 */
interface IPattern
{
    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic);
}

/** 具名构造：Slang 不支持 C 风格聚合初始化（brace-init），统一走这个函数。 */
SurfaceSample makeSurface(float3 albedo, float roughness, float metallic, float3 normalTs)
{
    SurfaceSample s;
    s.albedo = albedo;
    s.roughness = roughness;
    s.metallic = metallic;
    s.normalTs = normalTs;
    return s;
}

/** 高度梯度 → 切线空间法线。strength = 高度以米计时想要的凹凸强度。 */
float3 normalFromHeightGrad(float2 grad, float strength)
{
    return normalize(float3(-grad.x * strength, -grad.y * strength, 1.0));
}

/** UV 中心差分步长：1 mm。小于它的是噪声，大于它的是图案本身。 */
static const float kHeightEps = 0.001;

// ─────────────────────────────────────────────────────────────────────────────
// 砖块：错缝砖墙。砖 200×95 mm、灰缝 10 mm。
// ─────────────────────────────────────────────────────────────────────────────
static const float2 kBrickSize = float2(0.20, 0.095);
static const float kBrickMortar = 0.010;

struct BrickPattern : IPattern
{
    /** 错缝：奇数行沿 x 错半块；返回砖块局部坐标（米）。 */
    float2 local(float2 uv)
    {
        float row = floor(uv.y / kBrickSize.y);
        return float2(uv.x + row * 0.5 * kBrickSize.x, uv.y);
    }

    /** 到砖块边缘的距离（米，砖面内为正）。 */
    float2 edgeDist(float2 uv)
    {
        float2 q = frac(local(uv) / kBrickSize) * kBrickSize;
        return min(q, kBrickSize - q);
    }

    /** 砖面 = 1，灰缝 = 0，边缘 4 mm 倒角。 */
    float faceMask(float2 uv)
    {
        float2 e = edgeDist(uv);
        return smoothstep(kBrickMortar, kBrickMortar + 0.004, min(e.x, e.y));
    }

    /** 高度场（米）：砖面高出灰缝 3 mm，面内带细微起伏。 */
    float height(float2 uv)
    {
        float m = faceMask(uv);
        return m * 0.003 + fbm(uv * 120.0, 3) * 0.0006;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float m = faceMask(uv);
        float2 cell = floor(local(uv) / kBrickSize);
        float perBrick = hash12(cell);
        float grain = fbm(uv * 90.0, 3);
        float3 brickColor = baseColor * (0.78 + 0.42 * perBrick) * (0.88 + 0.24 * grain);
        // 灰缝 = 砂浆：比砖暗、更钝，但保留一点同色相（不是纯黑）。
        float3 mortarColor = baseColor * 0.45 + float3(0.035, 0.033, 0.030);
        float3 albedo = lerp(mortarColor, brickColor, m);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(
            albedo,
            lerp(0.96, roughness * (0.88 + 0.20 * perBrick), m),
            metallic * m,
            normalFromHeightGrad(grad, 1.0));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 木材：沿 U 的年轮 + 顺纹拉伸的纤维噪声。
// ─────────────────────────────────────────────────────────────────────────────
struct WoodPattern : IPattern
{
    float rings(float2 uv, float grain)
    {
        return frac(uv.x * 14.0 + grain * 2.5 + fbm(uv * float2(4.0, 40.0), 2) * 1.2);
    }

    float height(float2 uv)
    {
        float grain = fbm(float2(uv.x * 6.0, uv.y * 90.0), 4);
        return rings(uv, grain) * 0.0012 + grain * 0.0004;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float grain = fbm(float2(uv.x * 6.0, uv.y * 90.0), 4);
        float ring = rings(uv, grain);
        float lateWood = smoothstep(0.55, 0.85, ring) * (1.0 - smoothstep(0.85, 1.0, ring));
        float3 albedo = baseColor * (0.72 + 0.42 * grain) * (1.0 - 0.28 * lateWood);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(
            albedo,
            clamp(roughness * (0.85 + 0.30 * grain), 0.0, 1.0),
            metallic,
            normalFromHeightGrad(grad, 1.0));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 石头：多倍频 fbm 斑驳 + Voronoi 裂缝。
// ─────────────────────────────────────────────────────────────────────────────
struct StonePattern : IPattern
{
    float crackMask(float2 uv)
    {
        float2 v = voronoi(uv * 9.0);
        return 1.0 - smoothstep(0.0, 0.09, v.x);
    }

    float height(float2 uv)
    {
        return fbm(uv * 22.0, 4) * 0.004 - crackMask(uv) * 0.003;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float n = fbm(uv * 22.0, 4);
        float n2 = fbm(uv * 75.0 + 3.1, 2);
        float crack = crackMask(uv);
        float3 albedo = baseColor * (0.70 + 0.55 * n) * (0.92 + 0.16 * n2) * (1.0 - 0.35 * crack);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(
            albedo,
            clamp(roughness * (0.90 + 0.20 * n), 0.0, 1.0),
            metallic,
            normalFromHeightGrad(grad, 1.0));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 草：沿高度的根→梢明度梯度 + 细条纹。
// ─────────────────────────────────────────────────────────────────────────────
struct GrassPattern : IPattern
{
    float height(float2 uv)
    {
        return fbm(float2(uv.x * 10.0, uv.y * 45.0), 2) * 0.0008;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        // 本仓草叶 UV：v 沿叶高（米，叶高 0.16..0.30），u 绕叶宽。
        float t = saturate(uv.y / 1.6);
        float stripe = 0.5 + 0.5 * sin(uv.x * 26.0 + fbm(uv * 18.0, 2) * 5.0);
        float3 albedo = baseColor * lerp(0.50, 1.30, t) * (0.85 + 0.30 * stripe);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(
            albedo,
            clamp(roughness, 0.0, 1.0),
            metallic,
            normalFromHeightGrad(grad, 0.6));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 树叶：主脉 + 侧脉 + 斑驳。
// ─────────────────────────────────────────────────────────────────────────────
struct LeafPattern : IPattern
{
    float height(float2 uv)
    {
        float vein = 1.0 - smoothstep(0.0, 0.012, abs(uv.x * 40.0));
        return fbm(uv * 55.0, 3) * 0.0006 + vein * 0.0004;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float mid = abs(uv.x * 40.0);
        float vein = 1.0 - smoothstep(0.0, 0.10, mid);
        float side = 0.5 + 0.5 * sin(uv.y * 160.0 + fbm(uv * 30.0, 2) * 6.0);
        float blotch = fbm(uv * 70.0, 3);
        float3 albedo = baseColor * (0.80 + 0.35 * blotch) * (1.0 + 0.45 * vein) * (0.92 + 0.12 * side);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(albedo, clamp(roughness * (0.9 + 0.2 * blotch), 0.0, 1.0), metallic,
                           normalFromHeightGrad(grad, 0.7));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 茅草：沿茎方向拉长的干草条纹 + 束内明暗。
// ─────────────────────────────────────────────────────────────────────────────
struct ThatchPattern : IPattern
{
    float height(float2 uv)
    {
        return fbm(float2(uv.x * 60.0, uv.y * 9.0), 3) * 0.0008;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float straw = fbm(float2(uv.x * 90.0, uv.y * 7.0), 3);
        float bundles = fbm(float2(uv.x * 12.0, uv.y * 4.0), 2);
        float3 albedo = baseColor * (0.65 + 0.55 * straw) * (0.85 + 0.30 * bundles);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(albedo, clamp(0.85 + 0.15 * straw, 0.0, 1.0), 0.0,
                           normalFromHeightGrad(grad, 1.2));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 皮革：Voronoi 粒面 + 细皱纹，边缘磨亮。
// ─────────────────────────────────────────────────────────────────────────────
struct LeatherPattern : IPattern
{
    float height(float2 uv)
    {
        float2 v = voronoi(uv * 55.0);
        return (1.0 - v.x) * 0.0009 + fbm(uv * 140.0, 2) * 0.0004;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float2 v = voronoi(uv * 55.0);
        float grain = 1.0 - smoothstep(0.0, 0.55, v.x);
        float wrinkle = fbm(uv * 26.0, 3);
        float3 albedo = baseColor * (0.72 + 0.40 * grain) * (0.88 + 0.24 * wrinkle);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(albedo, clamp(roughness * (0.85 + 0.30 * grain), 0.0, 1.0),
                           metallic, normalFromHeightGrad(grad, 0.9));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 金属：拉丝（沿 U 的各向异性条纹）+ 氧化斑，金属度保持材质值。
// ─────────────────────────────────────────────────────────────────────────────
struct MetalPattern : IPattern
{
    float height(float2 uv)
    {
        return fbm(float2(uv.x * 8.0, uv.y * 220.0), 3) * 0.0005;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float brush = fbm(float2(uv.x * 6.0, uv.y * 260.0), 3);
        float patina = smoothstep(0.58, 0.78, fbm(uv * 14.0, 4));
        float3 albedo = lerp(baseColor * (0.85 + 0.25 * brush), baseColor * 0.55, patina * 0.6);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(albedo, clamp(roughness + patina * 0.35 + brush * 0.10, 0.0, 1.0),
                           metallic, normalFromHeightGrad(grad, 0.5));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 油漆：漆面 + 剥落斑块（露出底漆/锈色），边缘有漆厚台阶。
// ─────────────────────────────────────────────────────────────────────────────
struct PaintPattern : IPattern
{
    float chipMask(float2 uv)
    {
        float2 v = voronoi(uv * 16.0 + fbm(uv * 9.0, 2) * 2.5);
        return smoothstep(0.22, 0.30, v.x);
    }

    float height(float2 uv)
    {
        return chipMask(uv) * 0.0012 + fbm(uv * 80.0, 2) * 0.0002;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float chip = chipMask(uv);
        float rust = smoothstep(0.35, 0.75, fbm(uv * 40.0, 3));
        float3 paint = baseColor * (0.92 + 0.14 * fbm(uv * 120.0, 2));
        float3 under = lerp(float3(0.16, 0.15, 0.14), float3(0.32, 0.14, 0.06), rust);
        float3 albedo = lerp(under, paint, chip);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(albedo, lerp(0.90, roughness, chip), metallic * chip,
                           normalFromHeightGrad(grad, 1.0));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 水面：两组交叉波 + fbm 细纹；法线幅度随距离不衰减（图案是 UV 空间的，资产自己定尺度）。
// ─────────────────────────────────────────────────────────────────────────────
struct WaterPattern : IPattern
{
    float height(float2 uv)
    {
        float w = sin(uv.x * 18.0 + uv.y * 7.0) * 0.0012
                + sin(uv.x * -9.0 + uv.y * 21.0) * 0.0009
                + fbm(uv * 30.0, 3) * 0.0008;
        return w;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float ripple = fbm(uv * 30.0, 3);
        float3 albedo = baseColor * (0.85 + 0.30 * ripple);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(albedo, clamp(roughness * (0.8 + 0.5 * ripple), 0.02, 1.0), metallic,
                           normalFromHeightGrad(grad, 2.2));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 水草：与草同族但更暗、更滑，沿长度的波状起伏。
// ─────────────────────────────────────────────────────────────────────────────
struct WaterweedPattern : IPattern
{
    float height(float2 uv)
    {
        return fbm(float2(uv.x * 14.0, uv.y * 30.0), 3) * 0.0007;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float t = saturate(uv.y / 2.2);
        float wave = 0.5 + 0.5 * sin(uv.y * 55.0 + uv.x * 18.0);
        float3 albedo = baseColor * lerp(0.55, 1.15, t) * (0.85 + 0.25 * wave);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(albedo, clamp(roughness * (0.8 + 0.2 * wave), 0.0, 1.0), metallic,
                           normalFromHeightGrad(grad, 0.8));
    }
};
