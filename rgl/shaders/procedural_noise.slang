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
 * 距离是第一近邻距离；第二近邻没有消费者，不返回（需要时再开 out 参数）。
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
