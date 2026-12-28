// procedural_noise.slang —— 零贴图程序化材质的噪声基元（确定性、无时间输入）。
//
// 只放**纯函数**：哈希 / 值噪声 / fbm / Voronoi。图案（Brick、Wood…）住
// procedural_patterns.slang；本文件不定义任何材质语义。
//
// 确定性：所有函数只吃坐标，不吃帧号 / 时间 / 随机数发生器 ⟹ 同一 UV 恒出同一值，
// TAA 与截图回归（regress burst 静止基线）不会被材质自己抖坏。

/** 2D → 1D 整数格点哈希（Wang hash 形态，与 deferred_geometry 的湿面调制同族）。 */
float hash12(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

/** 格点哈希的 2D 向量版（Voronoi 的抖动偏移）。 */
float2 hash22(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * float3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.xx + p3.yz) * p3.zy);
}

/** 双线性平滑值噪声，值域 [0,1)。 */
float valueNoise(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3.0 - 2.0 * f);
    float a = hash12(i);
    float b = hash12(i + float2(1.0, 0.0));
    float c = hash12(i + float2(0.0, 1.0));
    float d = hash12(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

/**
 * 一维平滑扭曲：t 加一层低频、小幅度的值噪声（振幅 amp，频率 freq 周期/单位，seed 错开相位）。
 * 用来打破规则格网（砌块行高、缝线走向）而不引入高频颗粒：函数单调、C1 连续。
 */
float warp1(float t, float freq, float amp, float seed)
{
    return t + amp * (valueNoise(float2(t * freq, seed)) - 0.5);
}

/** 分形叠加值噪声，值域 [0,1)。每层平移错开，避免各层同相。 */
float fbm(float2 p, int octaves)
{
    float sum = 0.0;
    float amp = 0.5;
    float norm = 0.0;
    for (int i = 0; i < octaves; ++i)
    {
        sum += amp * valueNoise(p);
        norm += amp;
        p = p * 2.0 + float2(17.3, 9.7);
        amp *= 0.5;
    }
    return sum / max(norm, 1e-6);
}

/**
 * Voronoi（F1）：返回 {到最近特征点的距离, 该特征点的格点哈希}。
 * 距离是第一近邻距离；第二近邻只在 voronoiBorder 里消费，本函数不返回。
 */
float2 voronoi(float2 p)
{
    float2 n = floor(p);
    float2 f = frac(p);
    float best = 8.0;
    float2 bestCell = float2(0.0, 0.0);
    for (int j = -1; j <= 1; ++j)
    {
        for (int i = -1; i <= 1; ++i)
        {
            float2 g = float2(float(i), float(j));
            float2 o = hash22(n + g);
            float d = length(g + o - f);
            if (d < best)
            {
                best = d;
                bestCell = n + g;
            }
        }
    }
    return float2(best, hash12(bestCell));
}

/**
 * Voronoi 边界距离（F2 − F1，胞单位）：0 = 恰在胞界上，越大越深入胞内。
 * 只返回距离；需要胞 hash（边界门控、胞内半径）时另行调用 voronoi。
 * 与 voronoi 分开而不是加 out 参数：F1 的消费者不付第二次近邻的代价。
 */
float voronoiBorder(float2 p)
{
    float2 n = floor(p);
    float2 f = frac(p);
    float f1 = 8.0;
    float f2 = 8.0;
    for (int j = -1; j <= 1; ++j)
    {
        for (int i = -1; i <= 1; ++i)
        {
            float2 g = float2(float(i), float(j));
            float2 o = hash22(n + g);
            float d = length(g + o - f);
            if (d < f1)
            {
                f2 = f1;
                f1 = d;
            }
            else if (d < f2)
            {
                f2 = d;
            }
        }
    }
    return f2 - f1;
}
