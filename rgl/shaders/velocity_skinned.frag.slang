// D 批（债-35 ②）：蒙皮对象速度 prepass 的 fragment stage。
//
// 口径与 `velocity.frag` **逐式一致**（渲染分辨率像素 · prev − cur · y 向下 · 基空间），差别只在
// prevClip 来自 mesh varying（上一帧调色板 + 上一帧对象矩阵算出的真·上一帧位置），而不是
// 「本帧深度重建 + readTaaMotion」那种只含相机/自旋的重建。全屏 velocity.frag 保留不动。
//
// 🔴 `.w` 保持 0（与全屏 velocity.frag 一致，不往生产附件里塞诊断标记）。掩膜分区走
//    object_id（`/shot {"attachment":"object_id"}`，picking pass 的 r32_uint），不是速度附件的
//    某个通道——那会给"假设 w==0"的下游埋一条没人维护的隐式契约。
//
// 深度：`depthTest = EQUAL` / `depthWrite = false`（StateKit::velocitySkinnedState）。
// EQUAL 只覆盖可见蒙皮像素；不写深度 ⟹ IZB / EVSM / 接触阴影读到的深度逐位不变。
// 附件 loadOp = load（不是 clear）⟹ 非蒙皮像素保留全屏 pass 写下的相机/自旋速度。

import scene;  // readTaaParams / readTaaPrevContentShift / uvFromClip

struct VelocitySkinnedInput
{
    float4 position : SV_Position;
    float4 prevClip : TEXCOORD0;
    float2 uv       : TEXCOORD1;
};

[shader("fragment")]
float4 main(VelocitySkinnedInput input) : SV_Target
{
    // 与 velocity.frag 同款免分辨率技巧：fwidth(uv) = (1/W, 1/H)（渲染网格，renderScale 无关）。
    const float2 texel = fwidth(input.uv);
    const float2 cCur = readTaaParams().zw;              // 本帧内容位移 c_t
    const float2 cPrev = readTaaPrevContentShift().xy;   // 上一帧内容位移 c_{t−1}
    const float2 baseUv = input.uv + cCur * texel;       // 与 velocity.frag 同式（un-jitter）

    // 上一帧相机背后：没有定义，写零速度（.w 恒 0，与全屏 pass 同口径）。
    if (input.prevClip.w <= 0.0)
        return float4(0.0, 0.0, 0.0, 0.0);

    const float2 prevUv = uvFromClip(input.prevClip);
    const float2 velocityJitteredPx = (prevUv - baseUv) / texel;
    const float2 velocityBasePx = velocityJitteredPx + (cCur - cPrev);  // → 基空间
    if (any(abs(velocityBasePx) > 1.0e6))
        return float4(0.0, 0.0, 0.0, 0.0);
    return float4(velocityBasePx, 1.0, 0.0);  // .z = 有效位（同 velocity.frag），.w = 0
}
