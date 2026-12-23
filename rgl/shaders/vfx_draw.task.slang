// vfx_draw.task.slang —— VFX 粒子绘制的 **task（amplification）入口**：按组剔除 + 发 mesh 组。
//
// ## 派发契约（直派，不用间接）
//
// CPU 从活动实例槽位表算 task 组数（每组覆盖 kVfxTaskGroupParticles = 16 个粒子上界），
// 用 `vkCmdDrawMeshTasksEXT` 直接派发（plan §4.2：不走 `vkCmdDrawMeshTasksIndirectEXT`，
// 故**没有** SV_DrawIndex 语义，组号只从 SV_GroupID.x 来）。粒子上界是 CPU 已知的，
// 不需要 GPU 计数回填间接参数。
//
// ## 它做什么
//
//   1. `groupBase = taskBase + gid.x * 16`，区间截到 `[taskBase, taskBase + particleCount)`；
//   2. 逐粒子做**死粒子 / 世代 / 尺寸 / 视锥（保守球）**剔除，任一枚活下来就
//      `DispatchMesh(1,1,1,payload)`；
//   3. **全组无存活粒子则不调 DispatchMesh（空组早退）**：mesh 阶段根本不会被启动，
//      这是 task 相对固定管线的真实收益（不发空组）。
//
// ## 视锥平面从哪来
//
// push 里带完整视图投影（列 c0..c3，列组合同 scene.slang 的 ObjectMatrix）。六个面由行组合
// 直接得到（Gribb–Hartmann）：left = c0+c3、right = -c0+c3、bottom = c1+c3、top = -c1+c3、
// near = c2（Vulkan clip 空间 z ≥ 0）、far = -c2+c3（z ≤ w）。判据保守：`dot(n, p) + d < -r`
// 才判不可见（跨界与内含一律可见）——误剔没有任何错误信号，宁可少剔。
//
// ## 为什么 push 只在本入口声明
//
// VfxDrawPush 是整条 draw 管线（task/mesh/frag）共用的**同一份** push 数据，但它只在 task
// 声明一次：mesh/frag 需要的量经 payload / varying 转交。跨阶段重复声明同一个 push 块
// （各 stage 自己写一份字段序）是"重排一位就静默读错"的典型来源，这里从结构上不存在。
// 类型本身住 vfx_particles.slang，C++ 侧 import 生成物对它做 static_assert。
//
// ## 绑定面
//
//   0 = particles     （只读，VfxParticle 池）
//   1 = emitterParams （只读，VfxEmitterGpu 表；世代比较用）
// push = VfxDrawPush（120B）。

import vfx_particles;

[[vk::binding(0, 0)]]
StructuredBuffer<VfxParticle> particles;
[[vk::binding(1, 0)]]
StructuredBuffer<VfxEmitterGpu> emitterParams;

[[vk::push_constant]] VfxDrawPush vfxDrawPush;

// 单次直派 task 组数上限（schema 常量 kVfxMaxTaskGroupsPerDraw 的 shader 拼写）。超过由 CPU
// 拆多次直派；这里越界早退 = 即使 CPU 多派了也不越界读粒子池（fail-closed）。
static const uint kVfxMaxTaskGroupsPerDraw = 4096u;

// 剔除半径保守系数：billboard 半对角线 = size×√2，shard 外接半径 ≈ size×1.5
// ⟹ 取 2.0 对两种形状都保守（多剔风险为 0，少剔只浪费 mesh 启动）。
static const float kVfxCullRadiusScale = 2.0;

// task → mesh 的 payload 契约（task 侧拼写）。
// 🔴 mesh 侧（vfx_draw.mesh.slang）有一份**逐字段同构**的第二份：跨模块无法共享声明
// （两份 .slang 各编各的，且 task/mesh 必须分开编译），字段序即契约，改一侧必须同改另一侧。
// 携带的都是本组一次性参数（每 mesh 组一份，≤120B，远低于 maxTaskPayloadSize）。
struct VfxTaskPayload
{
    float4 vpC0;          // 视图投影第 0 列（mesh 算 SV_Position 用）
    float4 vpC1;
    float4 vpC2;
    float4 vpC3;
    float4 cameraRight;   // 相机右向（billboard 基）
    float4 cameraUp;      // 相机上向
    float  nearZ;         // 近平面（frag 软粒子的视角深度线性化）
    float  farZ;          // 远平面
    uint   groupBase;     // 本组覆盖的粒子池起点
    uint   particleEnd;   // 本批粒子的池上界（不含）
    uint   emitterCount;  // emitter 表长度（mesh 侧越界守卫）
};

[shader("amplification")]
// 1 线程：本组的活是"扫 ≤16 个粒子 + 发一次"，多线程只增加同步面积；空组早退也由同一线程判。
[numthreads(1, 1, 1)]
void main(uint3 gid : SV_GroupID)
{
    if (gid.x >= kVfxMaxTaskGroupsPerDraw)
        return;
    const uint particleEnd = vfxDrawPush.taskBase + vfxDrawPush.particleCount;
    const uint groupBase = vfxDrawPush.taskBase + gid.x * kVfxTaskGroupParticles;
    if (groupBase >= particleEnd)
        return;
    const uint groupEnd = min(groupBase + kVfxTaskGroupParticles, particleEnd);

    // 视锥六面（行组合；见文件头）。inside = dot(plane.xyz, c) + plane.w >= -r。
    const float4 planeLeft = vfxDrawPush.vpC0 + vfxDrawPush.vpC3;
    const float4 planeRight = -vfxDrawPush.vpC0 + vfxDrawPush.vpC3;
    const float4 planeBottom = vfxDrawPush.vpC1 + vfxDrawPush.vpC3;
    const float4 planeTop = -vfxDrawPush.vpC1 + vfxDrawPush.vpC3;
    const float4 planeNear = vfxDrawPush.vpC2;
    const float4 planeFar = -vfxDrawPush.vpC2 + vfxDrawPush.vpC3;

    uint live = 0u;
    for (uint i = groupBase; i < groupEnd; ++i)
    {
        const VfxParticle p = particles[i];
        if (!vfxIsAlive(p.state))
            continue;
        if (p.emitterIndex >= vfxDrawPush.emitterCount)
            continue;
        if (!vfxParticleValid(p, emitterParams[p.emitterIndex]))
            continue;
        const float3 c = p.pos;
        const float r = p.size * kVfxCullRadiusScale;
        if (dot(planeLeft.xyz, c) + planeLeft.w < -r)
            continue;
        if (dot(planeRight.xyz, c) + planeRight.w < -r)
            continue;
        if (dot(planeBottom.xyz, c) + planeBottom.w < -r)
            continue;
        if (dot(planeTop.xyz, c) + planeTop.w < -r)
            continue;
        if (dot(planeNear.xyz, c) + planeNear.w < -r)
            continue;
        if (dot(planeFar.xyz, c) + planeFar.w < -r)
            continue;
        ++live;
    }

    // 空组早退：不调 DispatchMesh ⟹ mesh 阶段不启动（这是 task 的真实收益，别改成"发了再空转"）。
    if (live == 0u)
        return;

    VfxTaskPayload payload;
    payload.vpC0 = vfxDrawPush.vpC0;
    payload.vpC1 = vfxDrawPush.vpC1;
    payload.vpC2 = vfxDrawPush.vpC2;
    payload.vpC3 = vfxDrawPush.vpC3;
    payload.cameraRight = vfxDrawPush.cameraRight;
    payload.cameraUp = vfxDrawPush.cameraUp;
    payload.nearZ = vfxDrawPush.nearZ;
    payload.farZ = vfxDrawPush.farZ;
    payload.groupBase = groupBase;
    payload.particleEnd = groupEnd;
    payload.emitterCount = vfxDrawPush.emitterCount;
    DispatchMesh(1u, 1u, 1u, payload);
}
