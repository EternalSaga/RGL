// vfx_simulate.comp.slang —— VFX 粒子模拟（积分 + 年龄推进 + overLife LUT 求值 + 死亡标记）。
//
// ## 它做什么
//
// 一线程一粒子（`particleBase + local`），只碰本批区间：
//   1. 空槽 / 死粒子直接退（state 的 alive 位 = 0 ⟹ 不读 emitter 表、不写回）；
//   2. 世代不匹配（实例已结束/槽位被复用）或 `age >= lifetime` ⟹ **清 alive 位**并写回
//      （draw 侧因此不画；不清的话旧粒子会带着 alive 位一直在池里被 task 反复筛）；
//   3. emitterIndex 越界（表与粒子不同代）同样清 alive（不读越界内存）；
//   4. 积分：`vel += gravity*dt` → `vel /= (1 + drag*dt)` → `pos += vel*dt` → `age += dt`。
//
// ## 阻力公式为什么是隐式欧拉 `1/(1+drag·dt)`（与 CPU 侧文档口径对齐）
//
// 解析解是 `vel *= exp(-drag·dt)`；隐式欧拉是它的一阶近似，但**无条件稳定**（任意 drag·dt
// 都不翻号/发散），且 dt=0 时恒等 1（不用特判）。exp 形式在 drag·dt 很大时仍然正确但更贵。
// 首版取隐式欧拉；CPU 参考实现/文档若要复刻必须用同一条式子，不许各写一套。
//
// ## dt 口径
//
// `dt` 由 CPU 传入（展示帧时间差，plan §4.1 第 3 条），**上限/子步已在 CPU 做**；本 shader
// 只再做一次 `max(dt, 0)` 防御。dt=0 = 完全不动（写回原值），空粒子 = 空循环，两者都安全。
//
// ## 绑定面
//
//   0 = particles     （RW，VfxParticle 池）
//   1 = emitterParams （只读，VfxEmitterGpu 表）
//   2 = curveLut      （只读，VfxLutKey 表）
// push = VfxSimPush（16B；compute-push 反射管线生成 C++ struct）。

import vfx_particles;

[[vk::binding(0, 0)]]
RWStructuredBuffer<VfxParticle> particles;
[[vk::binding(1, 0)]]
StructuredBuffer<VfxEmitterGpu> emitterParams;
[[vk::binding(2, 0)]]
StructuredBuffer<VfxLutKey> curveLut;

[[vk::push_constant]] VfxSimPush vfxSimPush;

// 组内线程数（schema 常量 kVfxSimThreads 的 shader 拼写）。
static const uint kVfxSimThreads = 64u;

[shader("compute")]
[numthreads(kVfxSimThreads, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    // 尾线程守卫：dispatch 按 64 上取整，尾线程越过 particleCount 即返回。
    if (tid.x >= vfxSimPush.particleCount)
        return;
    const uint slot = vfxSimPush.particleBase + tid.x;
    VfxParticle p = particles[slot];

    // 空槽 / 已死：state 的 alive 位是唯一入口判据。不写回（无谓的带宽）。
    if (!vfxIsAlive(p.state))
        return;

    // 表与粒子不同代（emitterIndex 越界）：清 alive，别读越界。
    if (p.emitterIndex >= vfxSimPush.emitterCount)
    {
        p.state = vfxClearAlive(p.state);
        particles[slot] = p;
        return;
    }
    const VfxEmitterGpu em = emitterParams[p.emitterIndex];

    // 世代不匹配（实例结束/槽位复用）或已超寿命：清 alive 并写回（见文件头第 2 条）。
    if (!vfxGenerationMatches(p.state, em) || p.age >= p.lifetime)
    {
        p.state = vfxClearAlive(p.state);
        particles[slot] = p;
        return;
    }

    const float dt = max(vfxSimPush.dt, 0.0);
    // 半隐式积分：先加速度、再阻力（隐式欧拉）、最后位置。dt=0 时三步全恒等。
    p.vel += em.gravity * dt;
    p.vel *= 1.0 / (1.0 + max(em.drag, 0.0) * dt);
    p.pos += p.vel * dt;
    p.age += dt;

    // overLife 在 x = age/lifetime 处求值（clamp 到 [0,1]；曲线缺省 → 中性值）。
    const float x = saturate(p.age / p.lifetime);
    p.size = em.baseSize
        * vfxSampleLut(curveLut, em.sizeLutOffset, em.sizeLutCount, x, float4(1.0, 1.0, 1.0, 1.0)).x;
    p.color = vfxSampleLut(curveLut, em.colorLutOffset, em.colorLutCount, x,
        float4(1.0, 1.0, 1.0, 1.0));
    // spin LUT 是**角速度**（度/秒），积成角度（弧度）。
    p.spin += radians(vfxSampleLut(curveLut, em.spinLutOffset, em.spinLutCount, x,
        float4(0.0, 0.0, 0.0, 0.0)).x) * dt;

    // 本帧刚过寿命：写回最终属性（末帧状态便于调试/统计），但清 alive ⟹ draw 不再选它。
    if (p.age >= p.lifetime)
        p.state = vfxClearAlive(p.state);
    particles[slot] = p;
}
