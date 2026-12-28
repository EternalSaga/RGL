// procedural_patterns.slang —— 零贴图程序化材质的图案库。
//
// ## 形态
// 每个图案 = 一个实现 `IPattern` 的 struct；入口 `procedural_geometry.frag.slang` 是
// `void main<P : IPattern>(...)`，由 `kdx_shader_specialize` 用 `-specialize <图案类型>`
// 逐图案编一份 SPV（Knodax shader 风格纪律：不用 `#define` wrapper 造变体）。
//
// ## 对比预算（三层，主次分明）
// 资产 UV 是米制的，村庄以半米网格搭建、取景距离在几米量级 ⟹ 认材质靠**结构色块**，不靠噪声：
//   ① albedo 结构（最响）：砌块/板缝/叶簇这类 5–50 cm 的色块与明度档；
//   ② 粗糙度（第二层，只准平滑低频）：缝比块面哑、晚材段比早材粗、完整漆面比剥落处光滑；
//   ③ 法线（最弱）：只给缝/槽/块界这类大结构，不给颗粒。
// 为什么：入口用**几何法线**做 specular AA（normalFiltering），细噪法线会把有效粗糙度顶高、
// 画面发灰发糊；细颗粒法线在 TAA 下还会闪。2 cm 以下的内容只做 ≤±5% 的 albedo 弱调制，
// 不进法线、不进粗糙度；最细一档噪声再用 footprintFade 按像素 UV 跨度淡出（无贴图就没有
// mip 链，抗锯齿只能靠「高频项幅度随 footprint 衰减」）。
// 历史：此前每个图案都在 22–260 周期/米的 fbm 上叠 ±20–40% 明度噪声，在村庄取景距离上
// 全部糊成均匀麻子，石/叶/木彼此的差别被淹没。
//
// ## 参数从哪来（不另造真相源）
// 图案只消费 glTF 材质本来就有的三样：baseColor、roughness、metallic（ObjectDraw 里那份，
// 由资产 sidecar / glb 材质带来）。图案自己只决定**空间结构**（砖缝、木纹、石斑…），
// 不写死颜色常量（机器判据：`just checks` 的 procedural_pattern_checks——eval 必须用满
// 三因子、底色禁绝对颜色三元组）——换资产只换材质参数，不重编 shader。
//
// ## UV 口径
// 资产在 Blender 侧按**米**铺 UV（1 UV 单位 = 1 m，见 goldensun_assets 的建造脚本）⟹
// 图案里的频率直接是"每米多少周期"，与资产尺寸无关。所有结构都以 UV 为自变量：
// 资产有摆放旋转与缩放，UV 米制才是资产本地尺度，绝不用世界坐标。
//
// ## 法线
// 高度场用 UV 空间中心差分求梯度（不用 ddx/ddy）：确定性、与分辨率无关、TAA 友好。
// 切线空间法线由 `normalFromHeightGrad` 组装，入口再用资产自带 TANGENT 基变换到世界。
// 高度场只收大结构（缝/槽/块界），梯度口径与步长不变。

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

/**
 * 最细一档噪声的足迹淡出：像素覆盖的 UV 跨度（米）逼近特征周期时，把该档调制收到 0。
 * 无贴图 = 没有 mip 链，抗锯齿只能靠幅度随 footprint 衰减；featurePeriod = 该档的最短周期（米）。
 * 返回 [0,1]：1 = 全幅保留，0 = 已完全淡出。
 */
float footprintFade(float2 uv, float featurePeriod)
{
    float footprint = max(fwidth(uv.x), fwidth(uv.y));
    return 1.0 - smoothstep(0.25 * featurePeriod, 0.75 * featurePeriod, footprint);
}

/** 一档细噪声的弱调制：均值 1、幅度 ±amplitude，按 footprint 淡出回均值。 */
float fineModulation(float2 uv, float noise, float amplitude, float featurePeriod)
{
    return 1.0 + amplitude * (noise * 2.0 - 1.0) * footprintFade(uv, featurePeriod);
}

/**
 * 高度场梯度的足迹衰减：近景满强度，远景收到 25% 下限（更远只剩几何法线，
 * 结构由 albedo 的缝色对比承担）。transitionWidth = 该结构边缘的过渡宽度（米）。
 */
float2 fadedGrad(float2 uv, float2 grad, float transitionWidth)
{
    return grad * max(footprintFade(uv, transitionWidth), 0.25);
}

// ─────────────────────────────────────────────────────────────────────────────
// 砖块：错缝砖墙。砖 200×95 mm、灰缝 10 mm。结构本来就认得出来，只收颗粒：
// 逐砖 ±12% 色差（均值 1.0），fbm 颗粒 ±2.5% 并按足迹淡出，灰缝微提亮（纯黑细线在远处会碎成噪点）。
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

    /** 砖面 = 1，灰缝 = 0，边缘 8 mm 倒角。 */
    float faceMask(float2 uv)
    {
        float2 e = edgeDist(uv);
        return smoothstep(kBrickMortar, kBrickMortar + 0.008, min(e.x, e.y));
    }

    /** 高度场（米）：只有砖面高出灰缝 3 mm 这一层大结构。 */
    float height(float2 uv)
    {
        return faceMask(uv) * 0.003;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float m = faceMask(uv);
        float2 cell = floor(local(uv) / kBrickSize);
        float perBrick = hash12(cell);
        float grain = fbm(uv * 90.0, 3);
        float3 brickColor = baseColor * (0.88 + 0.24 * perBrick)
                          * fineModulation(uv, grain, 0.025, 1.0 / 90.0);
        // 灰缝 = 砂浆：比砖暗、更钝、低饱和，但不压成纯黑（远处才不会碎成噪点）。
        // 加色项由 baseColor 亮度派生（相对形式，系数 0.21 ≈ 旧绝对加色在砖块底材上的等效值）：
        // 写死绝对色会在别的砖色上露出不属于它的色相（§1 第四条）。
        float mortarLuma = dot(baseColor, float3(0.299, 0.587, 0.114));
        float3 mortarColor = baseColor * 0.55 + float3(mortarLuma * 0.21) * float3(1.04, 1.00, 0.92);
        float3 albedo = lerp(mortarColor, brickColor, m);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(
            albedo,
            lerp(0.96, clamp(roughness * (0.88 + 0.20 * perBrick), 0.0, 1.0), m),
            metallic * m,
            normalFromHeightGrad(fadedGrad(uv, grad, 0.008), 1.5));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 木材：顺纹板条。板宽 0.14 m：板缝 = 深色细线 + 高度凹槽，逐板色调 ±8%，
// 纹理 = 沿长向（u）拉伸的纤维 fbm(u*2.5, v*45) ±5% + 低频弯曲；粗糙度跟晚材段（低频）。
// 没有横跨纹理的等距年轮条带（旧的 rings(frac(u*14)) 已删）。
// ─────────────────────────────────────────────────────────────────────────────
static const float kPlankWidth = 0.14;

struct WoodPattern : IPattern
{
    float plankIndex(float2 uv) { return floor(uv.y / kPlankWidth); }

    /** 板缝：板界两侧各约 8 mm 的深色线，中心线 = 1。 */
    float seamMask(float2 uv)
    {
        float py = frac(uv.y / kPlankWidth);
        return 1.0 - smoothstep(0.0, 0.06, min(py, 1.0 - py));
    }

    /** 顺纹纤维：u 向 2.5 周期/米、v 向 45 周期/米（沿长向拉长约 18 倍），逐板换相位。 */
    float fiber(float2 uv)
    {
        float plank = plankIndex(uv);
        float bend = fbm(float2(uv.x * 1.5, uv.y * 8.0), 2);
        return fbm(float2(uv.x * 2.5 + plank * 7.1, uv.y * 45.0 + bend * 5.0), 3);
    }

    /** 晚材段（低频，~10 cm 一道）：粗糙度只跟它，不跟细纤维。 */
    float lateWood(float2 uv)
    {
        return fbm(float2(uv.x * 1.2, uv.y * 9.0), 2);
    }

    /** 高度场（米）：只有板缝凹槽这一层结构。 */
    float height(float2 uv)
    {
        return -seamMask(uv) * 0.0025;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float tint = 0.92 + 0.16 * hash12(float2(plankIndex(uv), 2.3));  // 逐板 ±8%
        float grain = fiber(uv);
        float seam = seamMask(uv);
        float3 albedo = baseColor * tint
                      * fineModulation(uv, grain, 0.05, 1.0 / 45.0)
                      * (1.0 - 0.45 * seam);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(
            albedo,
            clamp(roughness * (0.85 + 0.30 * lateWood(uv)), 0.0, 1.0),
            metallic,
            normalFromHeightGrad(fadedGrad(uv, grad, 0.0084), 1.5));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 石头：乱石砌块墙。行高名义 0.26 m（坐标先经低频扭曲 ⟹ 行高在 0.22–0.30 m 间变），
// 每行沿 u 分块 0.40–0.70 m（宽度与错缝量按行 hash），缝宽 12 mm 的石灰缝。
// 块面 = 逐块色调 ±7%（块 id hash）+ 低频云斑 ±4%（fbm 2.5 周期/米）；
// 高度：块面比缝高 5 mm、块内平 ⟹ 法线只在 10 mm 缝边倒角上，没有细噪闪点。
// ─────────────────────────────────────────────────────────────────────────────
static const float kStoneRowH = 0.26;
static const float kStoneJointHalf = 0.006;  // 缝半宽（米）⟹ 缝宽 12 mm
static const float kStoneFaceLift = 0.005;    // 块面高出缝（米）

/** 砌块局部坐标：块 id、块内坐标（米）、到块上下左右界的最近距离（米）。 */
struct MasonryBlock
{
    float2 id;
    float2 local;
    float2 edge;
};

struct StonePattern : IPattern
{
    /** 行/列格坐标：先低频扭曲，行高与缝线因此不是直尺格。 */
    float2 cellCoord(float2 uv)
    {
        return float2(warp1(uv.x, 7.0, 0.010, 11.3),
                      warp1(uv.y, 9.0, 0.012, 5.1));
    }

    MasonryBlock blockAt(float2 uv)
    {
        float2 c = cellCoord(uv);
        float row = floor(c.y / kStoneRowH);
        float rowLocal = c.y - row * kStoneRowH;
        float width = 0.40 + 0.30 * hash12(float2(row, 7.3));  // 块宽 0.40–0.70 m
        float offset = hash12(float2(row, 4.1));               // 行内错缝
        float colCoord = c.x / width + offset;
        float col = floor(colCoord);
        MasonryBlock b;
        b.id = float2(col, row);
        b.local = float2((colCoord - col) * width, rowLocal);
        b.edge = float2(min(b.local.x, width - b.local.x),
                        min(rowLocal, kStoneRowH - rowLocal));
        return b;
    }

    /** 块面 = 1，缝 = 0；缝边 10 mm 倒角。 */
    float faceMask(MasonryBlock b)
    {
        return smoothstep(kStoneJointHalf, kStoneJointHalf + 0.010, min(b.edge.x, b.edge.y));
    }

    float height(float2 uv)
    {
        return faceMask(blockAt(uv)) * kStoneFaceLift;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        MasonryBlock b = blockAt(uv);
        float face = faceMask(b);
        float perBlock = hash12(b.id * 1.7 + 3.1);
        float cloud = fbm(uv * 2.5, 3);
        // 缝 = 石灰浆：由 baseColor 的亮度去饱和得到，比块面暗且不带色相。
        float luma = dot(baseColor, float3(0.299, 0.587, 0.114));
        float3 mortar = float3(luma * 0.42) * float3(1.03, 1.00, 0.95);
        float3 stone = baseColor * (0.93 + 0.14 * perBlock) * (0.96 + 0.08 * cloud);
        float3 albedo = lerp(mortar, stone, face);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        // 粗糙度第二层：缝恒为最哑（0.95），块面在它之下逐块变（0.78–1.0 × 材质粗糙度）⟹
        // 高光里读到的顺序永远是「缝暗、块面亮」，而不是两者交错。
        return makeSurface(
            albedo,
            lerp(0.95, clamp(roughness * (0.78 + 0.22 * perBlock), 0.0, 1.0), face),
            metallic * face,
            normalFromHeightGrad(fadedGrad(uv, grad, 0.010), 1.5));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 岩石：有机疙瘩石，给巨石/散石这类没有砌筑语义的曲面。没有任何行/列/砌块结构。
// 底色：大面积斑驳 fbm(uv*2.6) ±10%（约 0.4 m 波长）+ 极低频色调漂移 fbm(uv*1.1)
//   ±4.5%（R/B 反向、三通道和恒 3 ⟹ 均值 1）+ 细颗粒 fbm(uv*45) ±5%（2.2 cm 特征，
//   按足迹淡出；skill §2 的 2 cm 地板条款：只进底色，不进法线、不进粗糙度）。
// 裂缝：胞约 19 cm 的 Voronoi 边界（voronoiBorder = F2−F1），边界 1.2 cm 内压暗至 ×0.56、
//   粗糙度 +0.05；逐胞 hash 门控只放行约 55% 的边界（全放行 = 整张网纹裂成格子，
//   skill §3 第一案），宽度按足迹淡出（特征 1.2 cm）。
// 高度：40 cm 疙瘩 3 cm（4 层 fbm）+ 10 cm 中尺度 8 mm（按足迹淡出）+ 裂缝凹槽 4 mm
//   （1.5 cm 过渡）；法线由 kHeightEps 中心差分 → normalFromHeightGrad，strength 1.0。
// 粗糙度：只跟大疙瘩低频，clamp(roughness*(0.92+0.16*lump) + 0.05*crack, 0.04, 1)；金属度原样透传。
// ─────────────────────────────────────────────────────────────────────────────
static const float kRockCellScale = 5.2;       // 每米 5.2 胞 ⟹ 胞约 19 cm
static const float kRockCrackWidth = 0.012;    // 裂缝半宽（米）
static const float kRockLumpAmp = 0.030;       // 大疙瘩高度幅度（米）
static const float kRockMidAmp = 0.008;        // 中尺度高度幅度（米）
static const float kRockCrackDepth = 0.004;    // 裂缝凹槽深度（米）

struct RockPattern : IPattern
{
    /** 大疙瘩（约 0.4 m 波长，4 层）：高度与粗糙度共用同一低频。 */
    float lump(float2 uv) { return fbm(uv * 2.6, 4); }

    /**
     * 裂缝形（0..1）：Voronoi 边界 halfWidth 米内为 1。逐胞 hash 门控（约 55% 边界放行，
     * 其余边界不裂 ⟹ 读不成网格），整体再按足迹淡出。
     */
    float crack(float2 uv, float halfWidth)
    {
        float2 p = uv * kRockCellScale;
        float border = voronoiBorder(p);                          // 胞单位：0 = 边界
        // 门控：hash 均匀时 mean(smoothstep(0.48,0.62)) ≈ 0.45 ⟹ 约 55% 边界放行。
        float gate = 1.0 - smoothstep(0.48, 0.62, voronoi(p).y);
        float line = 1.0 - smoothstep(0.0, halfWidth * kRockCellScale, border);
        return line * gate * footprintFade(uv, kRockCrackWidth);
    }

    /** 高度场（米）：两层疙瘩 + 裂缝凹槽。中尺度与裂缝按足迹退场，远景只剩大疙瘩。 */
    float height(float2 uv)
    {
        float mid = fbm(uv * 9.0, 3) * kRockMidAmp * footprintFade(uv, 1.0 / 9.0);
        return lump(uv) * kRockLumpAmp + mid - crack(uv, 0.015) * kRockCrackDepth;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float crackMask = crack(uv, kRockCrackWidth);
        float mottle = fbm(uv * 2.6, 3);
        float tone = fbm(uv * 1.1, 2);
        float fine = fbm(uv * 45.0, 2);
        // 斑驳 ±10%（均值 1）；色调漂移 R/B 反向 ±4.5%：三分量和恒为 3、均值 1
        // ⟹ 两层大乘子的逐通道峰值 = 1.10 × 1.045 = 1.1495 ≤ 1.15。
        // 细颗粒 ±5% 是 skill §2 的 2 cm 地板档（只进底色、按足迹淡出），近景另加。
        float3 tint = float3(1.0 + 0.045 * (tone * 2.0 - 1.0), 1.0,
                             1.0 - 0.045 * (tone * 2.0 - 1.0));
        float3 albedo = baseColor * (1.0 + 0.10 * (mottle * 2.0 - 1.0)) * tint
                      * fineModulation(uv, fine, 0.05, 1.0 / 45.0)
                      * (1.0 - 0.44 * crackMask);   // 裂缝 ×0.56
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(
            albedo,
            clamp(roughness * (0.92 + 0.16 * lump(uv)) + 0.05 * crackMask, 0.04, 1.0),
            metallic,
            normalFromHeightGrad(fadedGrad(uv, grad, 0.015), 1.0));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 草：叶高梯度（根暗梢亮）保留 + 低频斑驳与干草暖偏；细须噪声只留 ±2% 并按足迹淡出。
// 去掉 sin 高对比条纹（它在远处就是一片噪点）；法线 = 大尺度地面起伏（见下），
// 高频项一律不进法线（细须只进底色，§2 第三层：法线只给大结构）。
// ─────────────────────────────────────────────────────────────────────────────
// 大尺度起伏（地面在掠射光下的明暗来源）：波长 ~1.43 m 的低频高度场，只喂法线。
// 振幅由斜率反推：fbm(·, 2 层) 的 |∇h| 中位 ≈ 0.29（每 1 m 振幅），A = 0.35 m 给
// 中位斜率 ≈ 0.10、p90 ≈ 0.19 —— 落在「斜率量级 0.1–0.2」内（离线复算：同一份
// hash12/valueNoise/fbm 公式在 20k 随机 UV 上按 kHeightEps 中心差分取分布，
// 只作一次性验收，不做长久判据）。最细一层 0.7×2 = 1.4 周期/米（波长 0.71 m）
// 仍是米级：**禁止把更细的噪声加进这里**，否则远景又成麻点。
static const float kGrassUndulationFreq = 0.7;   // 周期/米
static const float kGrassUndulationAmp = 0.35;   // 米（高度振幅，按斜率上限反推）

struct GrassPattern : IPattern
{
    /** 大尺度高度场（米）：只有一层低频 fbm，无高频项。 */
    float undulation(float2 uv)
    {
        return kGrassUndulationAmp * fbm(uv * kGrassUndulationFreq, 2);
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        // 本仓草叶 UV：v 沿叶高（米，叶高 0.16..0.30），u 绕叶宽。
        float t = saturate(uv.y / 1.6);
        float mottle = fbm(uv * 2.0, 3);                                // 低频斑驳 ±4%
        float dry = smoothstep(0.40, 0.70, fbm(uv * 1.1 + float2(3.7, 8.1), 2));  // 干草斑
        float fine = fbm(float2(uv.x * 35.0, uv.y * 130.0), 2);          // 细须
        float3 albedo = baseColor * lerp(0.94, 1.06, t)
                      * (0.96 + 0.08 * mottle)
                      * fineModulation(uv, fine, 0.02, 1.0 / 130.0);
        albedo = lerp(albedo, albedo * float3(1.03, 1.00, 0.90), dry * 0.45);
        // 法线只吃米级起伏；足迹衰减的特征宽取波长量级（fadedGrad 的常规口径，下限 0.25），
        // strength = 1.0：上面的斜率就是最终法线倾角，不再放大。
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(undulation(uv + e.xy) - undulation(uv - e.xy),
                             undulation(uv + e.yx) - undulation(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(albedo, clamp(roughness, 0.0, 1.0), metallic,
                           normalFromHeightGrad(fadedGrad(uv, grad, 1.0 / kGrassUndulationFreq), 1.0));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 树叶：宽叶簇斑驳为主。同一图案服务两种 UV 口径：村庄树冠 = 按面主导轴投影的米制
// 坐标，小资产 leaf_cluster = 按叶面铺的米制坐标。7 周期/米的 fbm 分三档软带
// （baseColor × 0.80 / 1.0 / 1.15），主脉只做 −5% 压暗；不再有 uv.x*40 那种在整冠
// 尺度上退化成 2.5 cm 等距条的硬纹。
// ─────────────────────────────────────────────────────────────────────────────
struct LeafPattern : IPattern
{
    /** 三档软带：返回 baseColor 的明度倍数（0.80 / 1.0 / 1.15）。 */
    float shade(float blotch)
    {
        float lo = smoothstep(0.36, 0.46, blotch);
        float hi = smoothstep(0.58, 0.68, blotch);
        return lerp(lerp(0.80, 1.0, lo), 1.15, hi);
    }

    /** 主脉：u = 0 处约 1 cm 宽的软带（米制，两种 UV 口径同宽）。 */
    float midrib(float2 uv)
    {
        return 1.0 - smoothstep(0.002, 0.007, abs(uv.x));
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float blotch = fbm(uv * 7.0, 3);
        // 主脉只做 albedo 调制：0.1 mm 的高度、约 5 mm 过渡 ⟹ 斜率 ~0.02，法线上本就不可见。
        float3 albedo = baseColor * shade(blotch) * (1.0 - 0.05 * midrib(uv));
        return makeSurface(albedo, clamp(roughness * (0.90 + 0.20 * blotch), 0.0, 1.0), metallic,
                           float3(0.0, 0.0, 1.0));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 茅草：束行结构。沿 v 每 0.28 m 一道束底阴影线（窄带压暗 + 高度浅槽），束内顺向
// 草秆条纹 ±6%（50 周期/米 = 2 cm 周期，按足迹淡出），整体低频明度云 ±6%。
// ─────────────────────────────────────────────────────────────────────────────
static const float kThatchBundleH = 0.28;

struct ThatchPattern : IPattern
{
    float bundleFrac(float2 uv) { return frac(uv.y / kThatchBundleH); }

    /** 束底阴影：束起点处 1，向上很快收到 0（albedo 用宽带，高度用窄槽）。 */
    float bundleShadow(float2 uv, float width)
    {
        return 1.0 - smoothstep(0.0, width, bundleFrac(uv));
    }

    float height(float2 uv)
    {
        return -bundleShadow(uv, 0.04) * 0.0012;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float straw = fbm(float2(uv.x * 50.0, uv.y * 5.0), 3);  // 束内顺向草秆
        float cloud = fbm(uv * 2.5, 2);                         // 整体明度云
        float shadow = bundleShadow(uv, 0.10);
        float3 albedo = baseColor
                      * (0.94 + 0.12 * straw)
                      * (0.94 + 0.12 * cloud)
                      * (1.0 - 0.40 * shadow);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(albedo, clamp(roughness * (0.88 + 0.24 * cloud), 0.04, 1.0), metallic,
                           normalFromHeightGrad(grad, 1.2));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 皮革：Voronoi 粒面（~2.2 cm 胞 = 材料结构）保留，皱纹减半，细颗粒噪声删除。
// ─────────────────────────────────────────────────────────────────────────────
struct LeatherPattern : IPattern
{
    float height(float2 uv)
    {
        float2 v = voronoi(uv * 45.0);
        return (1.0 - v.x) * 0.0009;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float2 v = voronoi(uv * 45.0);
        float grain = 1.0 - smoothstep(0.0, 0.55, v.x);
        float wrinkle = fbm(uv * 26.0, 3);
        float3 albedo = baseColor * (0.85 + 0.24 * grain) * (0.95 + 0.10 * wrinkle);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(albedo, clamp(roughness * (0.85 + 0.30 * grain), 0.0, 1.0),
                           metallic, normalFromHeightGrad(grad, 0.9));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 金属：拉丝方向靠各向异性频率保留，幅度收到 ±5%；氧化斑（低频）保持并抬粗糙度。
// 拉丝是亚厘米级细节 ⟹ 不进高度场（法线只给大结构）。
// ─────────────────────────────────────────────────────────────────────────────
struct MetalPattern : IPattern
{
    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float brush = fbm(float2(uv.x * 6.0, uv.y * 260.0), 3);
        float patina = smoothstep(0.58, 0.78, fbm(uv * 14.0, 4));
        float3 brushed = baseColor * fineModulation(uv, brush, 0.05, 1.0 / 260.0);
        float3 albedo = lerp(brushed, baseColor * 0.55, patina * 0.6);
        // 氧化层是电介质：patina 处金属度同步降（F0 不再保持金属色）。
        return makeSurface(albedo, clamp(roughness + patina * 0.35, 0.0, 1.0),
                           metallic * (1.0 - 0.85 * patina), float3(0.0, 0.0, 1.0));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 油漆：大面积完整漆面 + 稀疏剥落斑。
// 斑的位置由 Voronoi 胞决定，但**不是每胞必有**：胞 hash 只让 80% 的胞有资格，有资格的
// 胞半径再由第二个随机数派生（2–6 cm）⟹ 斑有疏有密、有大有小；再乘一层低频聚集掩膜，
// 斑成片出现在受潮/泛碱带，而不是均匀点阵。
// 露出的底材是「这块漆的底」：baseColor 压暗并向自身亮度去饱和，红漆露红褐底、
// 蓝漆露灰蓝底；锈色也从底材红移派生，不写死任何绝对色。
// 粗糙度只在材质因子周围小幅调制：完整漆面围绕因子保均值，斑内 +0.06、锈环 +0.11。
// ─────────────────────────────────────────────────────────────────────────────
static const float kPaintCellScale = 5.0;   // 每米 5 胞 ⟹ 胞 20 cm
static const float kPaintEdgeWidth = 0.04;  // 斑界过渡 0.04 胞 = 8 mm

struct PaintPattern : IPattern
{
    /** Voronoi：x = F1 距离（胞单位，1 胞 = 0.2 m），y = 最近胞的 hash。 */
    float2 cellAt(float2 uv) { return voronoi(uv * kPaintCellScale); }

    /** 胞内斑半径（胞单位）：0.10–0.30 胞 = 2–6 cm，由胞 hash 派生。 */
    float chipRadius(float cellHash) { return lerp(0.10, 0.30, hash12(float2(cellHash, 17.0))); }

    /** 该胞是否长斑：hash < 0.80 才有（门控在胞内恒定，斑远小于胞，不会在胞界撕裂）。 */
    float cellActive(float cellHash) { return 1.0 - step(0.80, cellHash); }

    /** 斑形（0 = 漆面，1 = 露底）；边缘 8 mm 过渡。 */
    float chipShape(float2 uv)
    {
        float2 c = cellAt(uv);
        float r = chipRadius(c.y);
        return cellActive(c.y) * (1.0 - smoothstep(r - kPaintEdgeWidth, r, c.x));
    }

    /** 成片掩膜：斑只出现在低频 fbm 的高值带（受潮/泛碱），不是均匀点阵。 */
    float cluster(float2 uv) { return smoothstep(0.55, 0.75, fbm(uv * 1.5, 3)); }

    /** 锈环：斑界内侧约 1 cm 的环带；第三个随机数 > 0.6 的胞才有锈。 */
    float rustRing(float2 uv)
    {
        float2 c = cellAt(uv);
        float r = chipRadius(c.y);
        float hasRust = step(0.6, hash12(float2(c.y, 43.7)));
        float ring = 1.0 - smoothstep(0.0, 0.05, abs(c.x - (r - 0.03)));
        return cellActive(c.y) * hasRust * ring;
    }

    /** 斑的可见强度：形状 × 聚集 × 距离淡出（村庄全景距离上斑整个消失）。 */
    float chipMask(float2 uv)
    {
        return chipShape(uv) * cluster(uv) * footprintFade(uv, 0.06);
    }

    /** 高度（米）：只有斑界 ≤0.8 mm 的台阶；过渡宽 ≥8 mm 由 chipShape 的边缘保证。 */
    float height(float2 uv) { return chipMask(uv) * 0.0008; }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float chip = chipMask(uv);
        float rust = rustRing(uv) * chipShape(uv) * cluster(uv) * footprintFade(uv, 0.06);
        float cloud = fbm(uv * 2.5, 2);
        float3 paint = baseColor * fineModulation(uv, fbm(uv * 120.0, 2), 0.05, 1.0 / 120.0);
        // 底材 = 这块漆自己的底：压暗 0.72，向自身亮度去饱和 55%，再带一点暖灰偏移。
        float luma = dot(baseColor, float3(0.2126, 0.7152, 0.0722));
        float3 substrate = lerp(baseColor, float3(luma), 0.55) * 0.72 * float3(1.02, 0.98, 0.90);
        // 锈 = 底材红移压暗（相对派生，无绝对色常量）。
        float3 rustColor = substrate * float3(1.05, 0.60, 0.38) * 0.85;
        float3 under = lerp(substrate, rustColor, saturate(rust));
        float3 albedo = lerp(paint, under, chip);
        // 粗糙度第二层：完整漆面绕因子保均值小幅起伏；斑内更粗、锈环再粗一点。
        float paintRough = roughness * (0.95 + 0.10 * cloud);
        float rough = lerp(paintRough, roughness + 0.06, chip);
        rough = lerp(rough, roughness + 0.11, saturate(rust));
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        // 金属度：露底与锈都是电介质，斑内恒 0，边缘随 chip 窄过渡。
        return makeSurface(albedo, clamp(rough, 0.04, 1.0), metallic * (1.0 - chip),
                           normalFromHeightGrad(fadedGrad(uv, grad, 2.0 * kPaintEdgeWidth), 1.0));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 屋瓦：行沿 v、列沿 u 的搭接瓦面。
// 每行高 0.20 m：行下沿 18% 是上一行压出的阴影带（albedo ×0.78），行界处 6 mm 高度台阶；
// 列宽 0.24 m、逐行错缝（行 hash 在半列内偏移）；列缝只压暗 12%，不进高度场。
// 逐瓦色调 0.90 + 0.20 × hash（均值 1.0）；粗糙度随瓦 hash 在材质因子周围小幅调制。
// UV 朝向：行必须沿坡面下坡方向（等高线横贯）——由村庄裁剪核对，行向不对就交换 uv。
// ─────────────────────────────────────────────────────────────────────────────
static const float kTileRowH = 0.20;
static const float kTileColW = 0.24;

struct TilePattern : IPattern
{
    /** 行号（沿 v）。 */
    float rowIndex(float2 uv) { return floor(uv.y / kTileRowH); }

    /** 逐行错缝：行 hash 在半列内偏移。 */
    float rowOffset(float row) { return (hash12(float2(row, 3.7)) - 0.5) * kTileColW; }

    /** 瓦片 id：列号（含错缝）+ 行号。 */
    float2 tileId(float2 uv)
    {
        float row = rowIndex(uv);
        return float2(floor((uv.x + rowOffset(row)) / kTileColW), row);
    }

    /** 行内高度（米）：0 = 行下沿，kTileRowH = 行上界。 */
    float rowLocal(float2 uv) { return frac(uv.y / kTileRowH) * kTileRowH; }

    /** 到最近列缝的距离（米）。 */
    float colLocal(float2 uv)
    {
        float x = frac((uv.x + rowOffset(rowIndex(uv))) / kTileColW) * kTileColW;
        return min(x, kTileColW - x);
    }

    /** 行下沿压叠阴影：行界处 1，向上 18% 行高内收到 0。 */
    float overlapShadow(float2 uv)
    {
        return 1.0 - smoothstep(0.0, 0.18 * kTileRowH, rowLocal(uv));
    }

    /** 列缝：只压暗，不进高度场。 */
    float columnSeam(float2 uv) { return 1.0 - smoothstep(0.004, 0.010, colLocal(uv)); }

    /** 高度场（米）：每行下沿抬起 6 mm（上瓦压住下瓦），上行内再缓缓落到下一行界；
     *  两段各约 10 mm 过渡，行界处连续（否则中心差分会在界上炸出一个 77° 的尖刺）。 */
    float height(float2 uv)
    {
        float t = rowLocal(uv);
        float rise = smoothstep(0.0, 0.010, t);
        float fall = smoothstep(kTileRowH - 0.010, kTileRowH, t);
        return (rise - fall) * 0.006;
    }

    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float perTile = hash12(tileId(uv));
        float shadow = overlapShadow(uv);
        float seam = columnSeam(uv);
        float3 albedo = baseColor * (0.90 + 0.20 * perTile)
                      * (1.0 - 0.22 * shadow)
                      * (1.0 - 0.12 * seam);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(albedo, clamp(roughness * (0.92 + 0.16 * perTile), 0.04, 1.0), metallic,
                           normalFromHeightGrad(fadedGrad(uv, grad, 0.010), 1.5));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 水面：两组交叉波 + fbm 细纹；法线幅度随距离不衰减（图案是 UV 空间的，资产自己定尺度）。
// 波纹（分米级）保留在高度场；albedo 斑驳只 ±8%。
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
        float3 albedo = baseColor * (0.92 + 0.16 * ripple);
        float2 e = float2(kHeightEps, 0.0);
        float2 grad = float2(height(uv + e.xy) - height(uv - e.xy),
                            height(uv + e.yx) - height(uv - e.yx)) / (2.0 * kHeightEps);
        return makeSurface(albedo, clamp(roughness * (0.90 + 0.20 * ripple), 0.02, 1.0), metallic,
                           normalFromHeightGrad(grad, 2.2));
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 水草：与草同族但更暗、更滑，沿长度的波状起伏只做 ±3% albedo 弱调制（<2 cm 周期），
// 高度场与粗糙度保持大结构（叶高梯度）。
// ─────────────────────────────────────────────────────────────────────────────
struct WaterweedPattern : IPattern
{
    SurfaceSample eval(float2 uv, float3 baseColor, float roughness, float metallic)
    {
        float t = saturate(uv.y / 2.2);
        float wave = 0.5 + 0.5 * sin(uv.y * 55.0 + uv.x * 18.0);
        float3 albedo = baseColor * lerp(0.60, 1.10, t) * (0.97 + 0.06 * wave);
        return makeSurface(albedo, clamp(roughness, 0.0, 1.0), metallic, float3(0.0, 0.0, 1.0));
    }
};
