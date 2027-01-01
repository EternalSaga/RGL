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
// 非可导 / 整数点（floor / 最近邻 / clamp / 谓词）在训练里只是**几何常数**：本文件只被
// 前向 loss 与 CSV 镜像的坐标计算消费，不进任何 adjoint（K=1 prev-out detach：warp 后
// 的 prev-out / prev-gt 都是常数，梯度只对当前 out_t）。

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
