// vfx_spawn.comp.slang —— VFX 粒子生成（GPU 优先原则：CPU 只发指令，初态全在 GPU 算）。
//
// ## 它做什么
//
// 一条 VfxSpawnCommand = 一段连续目标槽 + 发射器世界变换 + seed。本 pass 按命令分组
// （一组一命令，组内线程沿 count 跨步），逐粒子用**确定性整数哈希链**生成：
//   · 位置 = 发射器变换（球内均匀偏移）：球半径 em.spreadRadius，方向均匀在球内；
//   · 方向 = em.spreadDir（发射器局部）周围半锥角 em.spreadAngleDeg 的均匀锥采样，
//     再经发射器线性部分旋转到世界并归一化；
//   · 初速 = 世界方向 × em.speed；寿命 = em.lifetime；自旋相位 = [0,2π) 随机；
//   · 颜色/尺寸 = overLife LUT 在 x=0 的取值（simulate 首帧会按真实 age 再求一次，
//     这里写的是"出生瞬间"的一致值，避免首帧前读到未初始化字段）；
//   · state = 打包的 generation/material/shape/alive（世代比较规则 → vfx_particles.slang 头）。
//
// ## 为什么不自己写 hash
//
// hashU/u01 的唯一实现 = rtgi_hemi.slang（DEP 已登）。再写一份 = 第二个 hash 真相源，
// 两侧序列一旦不同，"同一 seed 在 spawn 与 CPU 参考里不是同一颗粒子"这类偏差没有任何
// 判据能归因。
//
// ## 绑定面
//
//   0 = particles      （RW，VfxParticle 池）
//   1 = spawnCommands  （只读，VfxSpawnCommand 表）
//   2 = emitterParams  （只读，VfxEmitterGpu 表）
//   3 = curveLut       （只读，VfxLutKey 表）
// push = VfxSpawnPush（16B；由 compute-push 反射管线生成 C++ struct）。

import vfx_particles;  // VfxParticle / VfxSpawnCommand / VfxEmitterGpu / VfxLutKey / 规格常量
import rtgi_hemi;      // hashU / u01（确定性整数哈希的唯一实现，不造第二套）

[[vk::binding(0, 0)]]
RWStructuredBuffer<VfxParticle> particles;
[[vk::binding(1, 0)]]
StructuredBuffer<VfxSpawnCommand> spawnCommands;
[[vk::binding(2, 0)]]
StructuredBuffer<VfxEmitterGpu> emitterParams;
[[vk::binding(3, 0)]]
StructuredBuffer<VfxLutKey> curveLut;

[[vk::push_constant]] VfxSpawnPush vfxSpawnPush;

// 组内线程数（schema 常量 kVfxSpawnThreads 的 shader 拼写；一个线程跨步处理多粒子）。
static const uint kVfxSpawnThreads = 64u;

// 圆周常数（本文件自用；不是契约常量，刻意不进 schema）。
static const float kVfxTwoPi = 6.2831853071795864769;

// ─── per-particle 哈希链 ─────────────────────────────────────────────────────
//
// 每条随机量取链上下一个 hash 的输出：同一 (seed, 槽内序号) 恒出同一串 ⟹
// 播放同一效果、同一帧可复现（跨厂商浮点不保证逐位一致，但整数 hash 段是逐位一致的）。
// ⚠ 消费顺序即契约：改这里的取用顺序 = 改所有已录制的粒子外观（没有 golden 之前无所谓，
// 有 golden 之后要一起更新）。链长只按需要取，不要"顺手多取几个"。
uint vfxNextHash(inout uint h)
{
    h = hashU(h);
    return h;
}

[shader("compute")]
[numthreads(kVfxSpawnThreads, 1, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    // 尾组守卫（dispatch 按 commandCount 精确派发，这里是防御式口径：命令表短了也不越界）。
    if (gid.x >= vfxSpawnPush.commandCount)
        return;
    const VfxSpawnCommand cmd = spawnCommands[gid.x];
    // emitterIndex 是 CPU 写的表下标；越界 = 表与命令不同代，宁可这一条整条不生成，
    // 也不读越界内存（robustBufferAccess 只保证"丢弃或改写绑定内存内值"，不可依赖）。
    if (cmd.emitterIndex >= vfxSpawnPush.emitterCount)
        return;
    const VfxEmitterGpu em = emitterParams[cmd.emitterIndex];
    // 槽位上界 = 实例预留区间上界与契约池容量的较小者（CPU 给的 capacity 是区间上界，
    // kVfxMaxParticles 是全池硬上限；两者取小 = 越界写在最便宜的地方被挡住）。
    const uint capacity = min(vfxSpawnPush.particleCapacity, kVfxMaxParticles);

    // 锥轴：局部方向零长度时回落 +Z（descriptor 缺省 direction = {0,0,1}，这里只是防御）。
    const float axisLen = length(em.spreadDir);
    const float3 axis = axisLen > 1e-8 ? em.spreadDir / axisLen : float3(0.0, 0.0, 1.0);
    float3 axisT;
    float3 axisB;
    vfxOrthonormalBasis(axis, axisT, axisB);
    // 半锥角（度 → 弧度）与均匀立体角采样的 cos 下界（plan §3.3：angle 为绕方向的半锥角）。
    const float halfAngleRad = radians(clamp(em.spreadAngleDeg, 0.0, 180.0));
    const float cosMax = cos(halfAngleRad);

    for (uint i = gtid.x; i < cmd.count; i += kVfxSpawnThreads)
    {
        const uint slot = cmd.dstSlotBase + i;
        // 槽越界 = 池满（CPU 预算侧本应已截断）。按升序跨步，后面的只会更大 ⟹ break。
        if (slot >= capacity)
            break;

        // 哈希链：h 是流，vfxNextHash 逐次推进（消费顺序即契约，见上）。
        uint h = hashU(cmd.seed ^ hashU(i * 0x9E3779B9u));
        // ① 球内均匀位置：z 均匀、方位均匀、半径按 cube root（体积均匀）。
        const float zBall = 1.0 - 2.0 * u01(vfxNextHash(h));
        const float rBall = sqrt(max(0.0, 1.0 - zBall * zBall));
        const float phiBall = u01(vfxNextHash(h)) * kVfxTwoPi;
        const float radial = em.spreadRadius * pow(u01(vfxNextHash(h)), 1.0 / 3.0);
        const float3 localOffset = float3(rBall * cos(phiBall), rBall * sin(phiBall), zBall) * radial;
        // ② 锥内均匀方向：cosθ 在 [cosMax, 1] 上均匀 = 立体角均匀；方位均匀。
        const float cosT = lerp(cosMax, 1.0, u01(vfxNextHash(h)));
        const float sinT = sqrt(max(0.0, 1.0 - cosT * cosT));
        const float phiCone = u01(vfxNextHash(h)) * kVfxTwoPi;
        const float3 localDir = axisT * (sinT * cos(phiCone))
                              + axisB * (sinT * sin(phiCone))
                              + axis * cosT;
        // ③ 自旋初相（弧度）。
        const float spinPhase = u01(vfxNextHash(h)) * kVfxTwoPi;

        // 初态由只读表 + hash 决定；LUT 在 x=0 的取值（曲线缺省 → 中性值）。
        const float4 lutColor = vfxSampleLut(curveLut, em.colorLutOffset, em.colorLutCount,
            0.0, float4(1.0, 1.0, 1.0, 1.0));
        const float lutSize = vfxSampleLut(curveLut, em.sizeLutOffset, em.sizeLutCount,
            0.0, float4(1.0, 1.0, 1.0, 1.0)).x;

        VfxParticle p;
        p.pos = vfxTransformPoint(cmd.c0, cmd.c1, cmd.c2, cmd.c3, localOffset);
        p.age = 0.0;
        p.vel = vfxTransformDir(cmd.c0, cmd.c1, cmd.c2, localDir) * em.speed;
        // 寿命下限 1e-3：0 会让 simulate 的 x = age/lifetime 除零（CPU 校验本应拒绝 0）。
        p.lifetime = max(em.lifetime, 1e-3);
        p.color = lutColor;
        p.size = em.baseSize * lutSize;
        p.spin = spinPhase;
        p.emitterIndex = cmd.emitterIndex;
        p.state = vfxPackState(em.generation, em.material, em.shape, true);
        particles[slot] = p;
    }
}
