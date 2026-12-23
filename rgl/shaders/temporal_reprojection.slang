// temporal_reprojection.slang —— 时域重投影的**纯数学单一来源**（`TemporalReprojection`，阶段 A）。
//
// 只住几何/数学事实，没有 binding、不 import scene：测试探针 import 本模块时不该被拖进
// 场景绑定面。**不放进本模块**的东西（各自留在消费者里）：深度/法线/材质阈值、历史有效性/
// 置信度/年龄、采样网格与量化（TAA CR 4×4、ReSTIR 半分辨率 `floor` 左代表、denoise 样本点
// `denoiseHalfSampleUv`/`denoiseHalfTexelAt`）、motion 来源（解析 `prevViewProj` vs velocity
// 图 + mvZ）、历史载荷、reset 策略、滤波/clamp。
//
// 逐位纪律（阶段 A）：这里的每个式子都是消费者原式的**逐运算子搬移**，不许换结合序、
// 不许把 `mulM` 换成 `float4x4` 乘法、不许把 y 翻转写成另一种代数等价形（见 `reprojectionUv`）。

/// 列主序 4×4 的纯值载体。消费者从 `ObjectMatrix` 逐列拷贝（`m.c0` … `m.c3`，零算术）。
struct ReprojectionMatrix
{
    float4 c0, c1, c2, c3;
};

ReprojectionMatrix reprojectionMatrix(float4 c0, float4 c1, float4 c2, float4 c3)
{
    return ReprojectionMatrix(c0, c1, c2, c3);
}

/// 列组合乘法：与 `scene.slang::mulM` 逐运算子一致（`c0*v.x + c1*v.y + c2*v.z + c3*v.w`）。
/// 🔴 不要改写成 `float4x4` 乘法或点积形态：那是另一条 FP 形态，1-LSB 漂移就是这么来的。
float4 mulReprojection(ReprojectionMatrix m, float4 v)
{
    return m.c0 * v.x + m.c1 * v.y + m.c2 * v.z + m.c3 * v.w;
}

/// `motion · (P, 1)` 的世界坐标部分：把当前帧点搬到上一帧渲染空间（不除以 w，调用方自用）。
float3 prevWorldPos(ReprojectionMatrix motion, float3 worldPos)
{
    return mulReprojection(motion, float4(worldPos, 1.0)).xyz;
}

/// `prevViewProj · (P, 1)`（不施加 motion；调用方决定要不要 motion）。
float4 prevClipFromWorld(ReprojectionMatrix prevViewProj, float3 worldPos)
{
    return mulReprojection(prevViewProj, float4(worldPos, 1.0));
}

/// `prevViewProj · (motion · (P, 1))`：先 motion、后 prevViewProj（嵌套次序即乘法次序）。
float4 prevClipFromWorld(ReprojectionMatrix prevViewProj, ReprojectionMatrix motion,
    float3 worldPos)
{
    return mulReprojection(prevViewProj, mulReprojection(motion, float4(worldPos, 1.0)));
}

/// 上一帧裁剪空间 → framebuffer uv。
/// y 翻转与 `scene.slang::uvFromClip` 逐运算子一致：`ndc.y = 1 − uv.y·2` ⟹ `uv.y = (1 − ndc.y)·0.5`。
/// 🔴 `(1 − y)·0.5` 与 `0.5 − y·0.5` 在 round-to-nearest 下逐位相同（乘 2 的幂不改变舍入），
///    但本文件仍固定写前一种形态：换写法 = 换 FP 形态，阶段 A 不做。
float2 reprojectionUv(float4 prevClip)
{
    const float2 ndc = prevClip.xy / prevClip.w;
    return float2(ndc.x * 0.5 + 0.5, (1.0 - ndc.y) * 0.5);
}

/// 上一帧线性视深 = `prevClip.w`（与 `scene.slang::sceneViewDepth` 同测度）。
float prevViewDepth(float4 prevClip)
{
    return prevClip.w;
}

/// `prevClip.w > 0` ⟹ 点上一帧在相机前方，`prevViewDepth` 与落点才有参考意义。
bool depthRefUsable(float4 prevClip)
{
    return prevClip.w > 0.0;
}

/// 上一帧 uv 落在 [0,1]²（含端点；各消费者原判据就是这一条）。
bool prevUvInFrame(float2 prevUv)
{
    return prevUv.x >= 0.0 && prevUv.x <= 1.0 && prevUv.y >= 0.0 && prevUv.y <= 1.0;
}

/// 抖动网格 uv → 基空间历史网格 uv：减去上一帧内容位移 `c_{t−1}`（像素）乘纹素尺寸。
/// 与 `prevViewProj` 的「抖动后」口径**成对**：换未抖矩阵就必须删掉这一步（见 scene.slang 同段警告）。
float2 baseSpaceUv(float2 prevUv, float2 contentShiftPrevPx, float2 texel)
{
    return prevUv - contentShiftPrevPx * texel;
}

/// velocity / 降噪尾的屏幕运动路径：连续 uv 按 UV 位移搬到上一帧（`prevUv = sampleUv + mvUV`）。
/// 量化（`denoiseHalfTexelAt` 的 `floor`）与样本点口径（`denoiseHalfSampleUv`）仍留在消费者/形状层。
float2 prevUvFromMotion(float2 sampleUv, float2 motionUv)
{
    return sampleUv + motionUv;
}

/// 上一帧视深的预测量 = 本帧线性视深 + mvZ（`mvZ = prevViewZ − viewZ`，符号口径由生产者定）。
float prevViewDepthFromMotionZ(float viewZ, float mvZ)
{
    return viewZ + mvZ;
}

/// 世界点原始差量（上一帧位置 − 当前帧位置）：范数/容差判定留给消费者。
float3 worldPointDelta(float3 prevPos, float3 curPos)
{
    return prevPos - curPos;
}

/// 视深相对差 `|prev − cur| / max(cur, 1e-6)`：阈值判定留给消费者。
float viewDepthRel(float prevViewDepth, float curViewDepth)
{
    return abs(prevViewDepth - curViewDepth) / max(curViewDepth, 1e-6);
}

/// 法向点积：阈值判定（方向、容差）留给消费者。
float normalDot(float3 a, float3 b)
{
    return dot(a, b);
}
