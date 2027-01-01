// training_math_temporal.slang —— dev-only 训练时域项（阶段 4 切片 2）的**速度采样/双线性
// warp 纯数学叶子模块**（零 binding、零 push，importable）。
//
// ## 为什么单独拆成 .slang（判据 = 职责边界 + 可 import）
//
//  · 职责边界：velocity 网格映射 / 双线性权重 / 有效位判定的口径是**时域 loss 独有的共享
//    数学**，被 `training_loss_temporal.comp.slang` 消费；`training_temporal_dloss` 不重采样
//    （只消费逐像素 diff 图），所以这里只有一份实现。
//  · 可 import：入口 `*.comp.slang` 不可被 import，纯数学必须住无点 `.slang` 模块。
//
// ## 口径单一来源 = `tools/imgqa/seq_metrics.cpp`（makeTap / sampleRgb / sampleVelocity）
//
// 与 seq-metrics 的时域 warp **同口径**（逐式对照，改这里必须同步改那边并跑两侧夹具）：
//   · 速度采样：输出像素中心映射到 velocity 网格
//       u = (x + 0.5) * velW / outW - 0.5, v = (y + 0.5) * velH / outH - 0.5
//     再 clamp 到 [0, velSize-1]；`.xy` 双线性取；有效性取**最近邻**像素 `.z >= 0.5`；
//     `.xy` 乘 `outRes / velRes` 缩放到输出像素。
//   · `xy = prev − cur`，所以上一帧采样点 = 当前 + v。
//   · warp 双线性 tap：`x0 = floor(sx)`、`x1 = min(x0+1, W-1)`、权重 `(1-wx)(1-wy)` 等；
//     出帧判定 = `sx < 0 || sx > W-1 || sy < 0 || sy > H-1`（与 seq-metrics 的 disocc 判据
//     同一条，闭区间端点视为帧内）。
//
// 非可导 / 整数点（floor / 最近邻 / clamp / 谓词）在训练里只是**几何常数**：K=1 loss 的
// 前向与 dL/dout 只吃这里的坐标/权重（prev-out detach，梯度只对当前 out_t）。
//
// ## 阶段 4 切片 3a：时间维 warp 转置 adjoint 的共享数学
//
// K>1 TBPTT 时 `loss_t` 对 `prev_out_{t−1}` 的梯度 = 前向 warp 采样算子的精确转置：
//
//   Δp(q) = out_t(q) − warp(prev_out)(q)      （training_loss_temporal 前向）
//   L_t   = λ_T · Σ_valid,c |Δp−Δg| / (3·N_valid)
//   g_norm(q) = sign(Δp(q)−Δg(q))             （λ/(3N) 在 finalize 里乘）
//   dL/dprev_out[p] = − Σ_q w_{q→p} · g_norm(q) · λ_T / (3·N_valid)
//
// 负号来自 Δp = out_t − warp(prev_out)：`training_temporal_dloss` 的 dL/dout 带 +，
// 而 dL/dwarp(prev_out) = −sign(diff)·λ/(3N)（再转置到 prev_out 像素）。
// 有效位/双线性 tap/出帧/速度采样与上面的前向口径**逐式相同**（复用本文件函数）。
//
// ### 确定性定点累加（无浮点原子；两跑逐位）
//
// 转置的 scatter 有不规则重叠（多个 q 落同一 p、clamp-to-edge 合并），所以用**整数**
// 原子累加商/余数两枚 int32；整数加法交换/结合 ⟹ 线程调度顺序无关，两跑逐位一致。
// 量程/精度推导（n = N_valid ≥ 1，K ≤ 4n 次角落写入同一 p）：
//   · 归一化贡献 s = sign·w ∈ [−1,1]，每个 q 对全部 p 的权重和 = 1 ⟹ |Σ s| ≤ n。
//   · 取 splitBase B = 最大 2 的幂且 4n·B ≤ 2^30（故 B ≤ 2^28，n≤2^28 的图内尺寸全覆盖），
//     放大尺度 S = 2^30·B/n；整数贡献 c = round(s·S)，拆 hi = trunc(c/B)、lo = c − hi·B
//     （|lo| < B）。
//   · 商和 |Σ hi| ≤ |Σ s|·S/B = |Σ s|·2^30/n ≤ 2^30；
//     余数和 |Σ lo| < 4n·B ≤ 2^30（两侧都留 2× int32 余量，不溢出）。
//   · 量化误差 ≤ 0.5/S = n/(2^31·B) 每贡献（n=57600/B=4096 时 ~7e-9 归一化量级，
//     远小于 fp32 相对误差；1280×720 全有效 n=921600/B=256 时 ~1.7e-6）。
//   · 非有限守卫只在入口做一次：temporalActive==0 / temporalWeight 非有限或 0 /
//     N_valid 非有限或 ≤0 / diff 非有限 → 整段 0（与 `training_temporal_dloss` 同条）。
//   · clamp-to-edge：`x1/y1` 已夹到 size-1；同一 p 多次落 tap 时逐 tap 各加一次（权重按
//     角点叠加），不丢也不额外乘系数（端点处重复角点的另一权重为 0，仍按同式计入）。
//   · n 来自 readout 的 float 整数计数（精确到 2^24 像素；引擎图分辨率在训练语境内）。

/// 有效像素计数 n = round(N_valid) 夹到 [0, W·H]（scatter/finalize 同一式）。
uint temporalAccumValidCount(float nRaw, uint width, uint height)
{
    if (width == 0u || height == 0u)
        return 0u;
    const float capped = min(nRaw + 0.5, float(width) * float(height));
    return uint(max(capped, 0.0));
}

/// 定点拆分基数 B：最大 2 的幂且 4n·B ≤ 2^30（n≥1；n=0 由调用方 guard）。
uint temporalAccumSplitBase(uint n)
{
    const uint safeN = max(n, 1u);
    const uint limit = (1u << 30) / (4u * safeN);
    uint b = 1u;
    [MaxIters(28)]
    for (int i = 0; i < 28; ++i)
    {
        if ((b << 1) <= limit)
            b <<= 1;
    }
    return b;
}

/// 归一化贡献（sign·w）的定点放大尺度 S = 2^30·B/n。
float temporalAccumScale(uint n, uint splitBase)
{
    const uint safeN = max(n, 1u);
    return (1073741824.0 * float(splitBase)) / float(safeN);
}

/// 定点舍入（最近、远离 0；|x| 大到 float 分辨率以下时加 0.5 为 no-op，仍逐位确定）。
int64_t temporalAccumRound(float x)
{
    return int64_t(x >= 0.0 ? x + 0.5 : x - 0.5);
}

/// 把一个归一化贡献拆成商/余数两枚 int32（|lo| < splitBase；两字分别原子加）。
void temporalAccumSplit(float normalized, float scale, uint splitBase, out int hi, out int lo)
{
    const int64_t c = temporalAccumRound(normalized * scale);
    const int64_t base = int64_t(splitBase);
    const int64_t hi64 = c / base;
    hi = int(hi64);
    lo = int(c - hi64 * base);
}

// 一次预滤波/双线性采样用的 4 个整数 texel 坐标与权重（同 seq_metrics::BilinearTap）。
struct TemporalTap
{
    int2 p00;   // (x0, y0)
    int2 p10;   // (x1, y0)
    int2 p01;   // (x0, y1)
    int2 p11;   // (x1, y1)
    float4 w;   // (w00, w10, w01, w11)
};

/// `makeTap(sx, sy, w, h)` 同式：`x1/y1` 末行/末列夹到 `size-1`（clamp-to-edge）。
TemporalTap temporalBilinearTap(float sx, float sy, int2 size)
{
    const int x0 = int(floor(sx));
    const int y0 = int(floor(sy));
    const float wx = sx - float(x0);
    const float wy = sy - float(y0);
    const int x1 = min(x0 + 1, size.x - 1);
    const int y1 = min(y0 + 1, size.y - 1);
    TemporalTap t;
    t.p00 = int2(x0, y0);
    t.p10 = int2(x1, y0);
    t.p01 = int2(x0, y1);
    t.p11 = int2(x1, y1);
    t.w = float4((1.0 - wx) * (1.0 - wy), wx * (1.0 - wy), (1.0 - wx) * wy, wx * wy);
    return t;
}

/// 按 tap 做四点双线性（同 seq_metrics::sampleRgb 的加权序：w00->w10->w01->w11）。
float4 temporalSampleBilinear(Texture2D<float4> tex, TemporalTap t)
{
    return t.w.x * tex.Load(int3(t.p00, 0)) + t.w.y * tex.Load(int3(t.p10, 0))
        + t.w.z * tex.Load(int3(t.p01, 0)) + t.w.w * tex.Load(int3(t.p11, 0));
}

/// 当前输出像素处的速度采样结果（口径同 seq_metrics::VelSample）。
struct TemporalVelocitySample
{
    bool valid;          ///< 最近邻 `.z >= 0.5`
    float2 offsetOutPx;  ///< `.xy = prev − cur` 已乘 `outRes / velRes` 缩放到输出像素
};

TemporalVelocitySample temporalSampleVelocity(Texture2D<float4> velocity, int2 outPix,
    int2 outSize, int2 velSize)
{
    const float outW = float(outSize.x);
    const float outH = float(outSize.y);
    const float velW = float(velSize.x);
    const float velH = float(velSize.y);
    const float u = (float(outPix.x) + 0.5) * velW / outW - 0.5;
    const float v = (float(outPix.y) + 0.5) * velH / outH - 0.5;
    const float cu = clamp(u, 0.0, velW - 1.0);
    const float cv = clamp(v, 0.0, velH - 1.0);
    const TemporalTap t = temporalBilinearTap(cu, cv, velSize);
    const int nx = clamp(int(floor(cu + 0.5)), 0, velSize.x - 1);
    const int ny = clamp(int(floor(cv + 0.5)), 0, velSize.y - 1);
    const float z = velocity.Load(int3(int2(nx, ny), 0)).z;
    const float4 xy = temporalSampleBilinear(velocity, t);
    TemporalVelocitySample out;
    out.valid = z >= 0.5;
    out.offsetOutPx = float2(xy.x * outW / velW, xy.y * outH / velH);
    return out;
}
