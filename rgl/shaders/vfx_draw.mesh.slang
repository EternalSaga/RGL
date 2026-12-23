// vfx_draw.mesh.slang —— VFX 粒子几何发射（mesh stage）：从粒子 buffer 直接生成几何。
//
// ## 形态
//
// task 每组（≤16 粒子）发 1 个 mesh 组，本文件一组处理同一批粒子：
//   · billboard：每粒子 1 个面向相机的四边形 = 4 顶点 2 三角（屏幕基取 task 转交的
//     cameraRight/cameraUp，按粒子 spin 在平面内旋转）；
//   · proc:shard：每粒子一枚程序化四面体尖晶（4 三角、去索引 12 顶点），长轴沿速度方向、
//     按 spin 绕长轴转、按粒子 size 缩放。
//
// 输出上限是**声明常量**（schema 单源）：kVfxMeshMaxVerts = 16×12 = 192 ≤
// kVfxMaxOutputVertices（设备下限 256）、kVfxMeshMaxPrims = 16×4 = 64。
//
// ## 线程数与覆盖集**解耦**（同 meshlet.mesh.slang 的 strided 纪律）
//
// 本文件 `[numthreads(kVfxMeshThreads, …)]` 的 kVfxMeshThreads 只是"并行度"，
// **不是**"一组处理多少粒子"：两段循环都以 `i += kVfxMeshThreads` 跨步覆盖整个
// `[groupBase, particleEnd)`。于是以后调线程数（或 task 的每组粒子上界）不会静默少写粒子。
// 线程数 16 ≤ 设备 maxMeshWorkGroupInvocations 128（schema 常量 kVfxMeshThreads 的面 3 对账）。
//
// ## 为什么需要组内前缀和（而不是一线程一 if）
//
// 输出数组是**紧凑**的：不可见粒子不占槽。每个粒子占多少顶点取决于形状（4 或 12），
// 所以「本粒子的起点」= 前面所有可见粒子的顶点数之和。第一遍各线程算自己的数量与可见位，
// 一次 barrier，线程 0 做 16 项前缀和并写总计数，再一次 barrier，最后各线程按自己的起点
// 发射。SetMeshOutputCounts 由**全部线程**用同一份 groupshared 总计调用（不依赖
// "单线程调用是否合法"这种规范边角）。
//
// ## 不排序、不写深度
//
// 与 plan §4.2 一致：透明粒子首版不排序（加色无序；alpha 用软边+低不透明度），深度测试开、
// 深度写关由 C++ 管线状态负责；本文件只输出裁剪空间位置与插值量。
//
// ## 绑定面
//
//   0 = particles     （只读，VfxParticle 池）
//   1 = emitterParams （只读，VfxEmitterGpu 表；世代比较用）
// 无 push（VfxDrawPush 只在 task 声明，数据经 payload 转交）。
//
// ## 与 task 的 payload 契约
//
// 下面 VfxTaskPayload 与 vfx_draw.task.slang 的声明**逐字段同构**（跨模块无法共享声明，
// 字段序即契约，改一侧必须同改另一侧）。🔴 mesh 必须真读一次 payload：slang 会把没读过的
// payload 从入口接口整个裁掉，裁掉 = task 有输出、mesh 无输入，两侧不同向。

import vfx_particles;

[[vk::binding(0, 0)]]
StructuredBuffer<VfxParticle> particles;
[[vk::binding(1, 0)]]
StructuredBuffer<VfxEmitterGpu> emitterParams;

// task → mesh 的 payload（mesh 侧拼写；与 task 侧逐字段同构，见文件头）。
struct VfxTaskPayload
{
    float4 vpC0;
    float4 vpC1;
    float4 vpC2;
    float4 vpC3;
    float4 cameraRight;
    float4 cameraUp;
    float  nearZ;
    float  farZ;
    uint   groupBase;
    uint   particleEnd;
    uint   emitterCount;
};

// 顶点输出 = mesh → frag 的插值契约（frag 侧 In 结构逐字段同名同语义）。
struct VfxDrawVertex
{
    float4 position : SV_Position;    // 裁剪空间
    float4 color : COLOR0;            // 线性 RGBA（非预乘；frag 输出预乘）
    float2 uv : TEXCOORD0;            // billboard：旋转后的 [-1,1]²；shard：环绕坐标
    float3 localPos : TEXCOORD1;      // 粒子局部坐标（shard 棱面图案用；billboard = (uv,0)）
    nointerpolation uint material : TEXCOORD2;  // VfxMaterial
    nointerpolation uint shape : TEXCOORD3;     // VfxShape
    nointerpolation float4 viewInfo : TEXCOORD4;  // x = 中心线性视深（clip.w）y = near z = far w = 软粒子距离（0 = 关）
    nointerpolation uint flags : TEXCOORD5;     // VfxEmitterGpu.flags（frag 只用 alphaBlend 位分流输出）
};

// 设备下限（schema 常量 kVfxMaxOutputVertices 的 shader 拼写）。本文件不直接消费它，
// 声明在此让面 3 对账"声明的上限 ≤ 设备下限"这条事实的两端；运行期核对由 C++ checkVfxDeviceFit。
static const uint kVfxMaxOutputVertices = 256u;
// mesh 并行度（schema 常量；与 kVfxTaskGroupParticles **不是同一个量**：覆盖集靠下面两段
// strided 循环，与线程数无关）。取 16 = 每线程恰好一个粒子是当前的性能选择，不是契约。
static const uint kVfxMeshThreads = 16u;

static const float kVfxTwoPi = 6.2831853071795864769;

// 组内前缀和与可见位（线程数只是并行度，数组按每组粒子上界定长）。
groupshared uint gVertCount[kVfxTaskGroupParticles];
groupshared uint gPrimCount[kVfxTaskGroupParticles];
groupshared uint gVisible[kVfxTaskGroupParticles];
groupshared uint gVertBase[kVfxTaskGroupParticles];
groupshared uint gPrimBase[kVfxTaskGroupParticles];
groupshared uint gVertTotal;
groupshared uint gPrimTotal;

[shader("mesh")]
[numthreads(kVfxMeshThreads, 1, 1)]
[outputtopology("triangle")]
void main(
    uint ti : SV_GroupIndex,
    payload VfxTaskPayload vfxPayload,  // 🔴 必须真读（见文件头）
    out vertices VfxDrawVertex verts[kVfxMeshMaxVerts],
    out indices uint3 triangles[kVfxMeshMaxPrims])
{
    // 防御式截断：task 保证 groupBase < particleEnd，但 payload 是跨模块契约（另一侧可被手改 /
    // 未来换生产者）⟹ 回绕与超过每组上界都在这里钳住，循环上界永远 ≤ kVfxTaskGroupParticles。
    const uint rawCount = vfxPayload.particleEnd > vfxPayload.groupBase
        ? vfxPayload.particleEnd - vfxPayload.groupBase : 0u;
    const uint groupCount = min(rawCount, kVfxTaskGroupParticles);

    // ── 第一遍：可见性 + 每粒子输出元素数（strided，覆盖整个组）─────────────────
    for (uint i = ti; i < groupCount; i += kVfxMeshThreads)
    {
        const VfxParticle p = particles[vfxPayload.groupBase + i];
        bool visible = vfxIsAlive(p.state) && p.emitterIndex < vfxPayload.emitterCount;
        if (visible)
            visible = vfxParticleValid(p, emitterParams[p.emitterIndex]);
        const bool shard = visible && vfxShapeOf(p.state) == kVfxShapeShard;
        gVisible[i] = visible ? 1u : 0u;
        gVertCount[i] = visible ? (shard ? kVfxShardVerts : kVfxBillboardVerts) : 0u;
        gPrimCount[i] = visible ? (shard ? kVfxShardTris : kVfxBillboardTris) : 0u;
    }

    GroupMemoryBarrierWithGroupSync();

    // ── 第二遍：线程 0 原地做前缀和（≤16 项，代价可忽略）────────────────────────
    // 🔴 循环上界必须是 groupCount（不是 kVfxTaskGroupParticles）：超过 groupCount 的
    // groupshared 槽没被第一遍写过，读它们 = 未初始化值 → SetMeshOutputCounts 越界 → 越界写。
    if (ti == 0u)
    {
        uint vAcc = 0u;
        uint pAcc = 0u;
        for (uint i = 0u; i < groupCount; ++i)
        {
            const uint v = gVertCount[i];
            const uint pr = gPrimCount[i];
            gVertBase[i] = vAcc;
            gPrimBase[i] = pAcc;
            vAcc += v;
            pAcc += pr;
        }
        gVertTotal = vAcc;
        gPrimTotal = pAcc;
    }

    GroupMemoryBarrierWithGroupSync();

    // 全部线程同值调用（不依赖单线程调用的规范边角）。
    SetMeshOutputCounts(gVertTotal, gPrimTotal);

    // ── 第三遍：按各自起点发射（strided；不可见粒子已在第一遍记 0）──────────────
    for (uint i = ti; i < groupCount; i += kVfxMeshThreads)
    {
        if (gVisible[i] == 0u)
            continue;
        // 重读粒子属性（第一遍只留了可见位与数量；StructuredBuffer 读在组内同一元素上
        // 命中缓存，比重型 groupshared 结构更省）。
        const VfxParticle p = particles[vfxPayload.groupBase + i];
        const VfxEmitterGpu em = emitterParams[p.emitterIndex];
        const uint vb = gVertBase[i];
        const uint pb = gPrimBase[i];
        const bool shard = vfxShapeOf(p.state) == kVfxShapeShard;
        const float3 center = p.pos;
        const float4 clipCenter = vfxClipPos(vfxPayload.vpC0, vfxPayload.vpC1, vfxPayload.vpC2,
            vfxPayload.vpC3, center);
        // viewInfo：x = 中心线性视深（标准透视投影下 clip.w = 视角距离；正交下 w=1，
        // 软粒子退化为按 ndc 比较——本 pass 首版只用透视，口径写在 frag）。
        const float4 viewInfo = float4(clipCenter.w, vfxPayload.nearZ, vfxPayload.farZ,
            (em.flags & kVfxEmitterFlagSoft) != 0u ? em.softDistance : 0.0);

        if (!shard)
        {
            // ── billboard：4 顶点 2 三角；spin 在屏幕平面内旋转 ─────────────────
            const float2 corners[4] = { float2(-1.0, -1.0), float2(1.0, -1.0),
                                        float2(1.0, 1.0), float2(-1.0, 1.0) };
            const float cs = cos(p.spin);
            const float sn = sin(p.spin);
            const float halfSize = p.size * 0.5;
            const float3 right = vfxPayload.cameraRight.xyz * halfSize;
            const float3 up = vfxPayload.cameraUp.xyz * halfSize;
            for (uint k = 0u; k < kVfxBillboardVerts; ++k)
            {
                const float2 corner = corners[k];
                const float2 rc = float2(cs * corner.x - sn * corner.y,
                                         sn * corner.x + cs * corner.y);
                verts[vb + k].position = vfxClipPos(vfxPayload.vpC0, vfxPayload.vpC1,
                    vfxPayload.vpC2, vfxPayload.vpC3, center + right * rc.x + up * rc.y);
                verts[vb + k].color = p.color;
                verts[vb + k].uv = rc;
                verts[vb + k].localPos = float3(rc, 0.0);
                verts[vb + k].material = vfxMaterialOf(p.state);
                verts[vb + k].shape = kVfxShapeBillboard;
                verts[vb + k].viewInfo = viewInfo;
                verts[vb + k].flags = em.flags;
            }
            triangles[pb + 0u] = uint3(vb + 0u, vb + 1u, vb + 2u);
            triangles[pb + 1u] = uint3(vb + 0u, vb + 2u, vb + 3u);
        }
        else
        {
            // ── proc:shard：四面体尖晶（4 三角去索引 = 12 顶点）─────────────────
            // 模板（粒子局部，长轴 = +Z，尺寸 ~1）：尖顶 + 底面三角环。
            const float3 tip = float3(0.0, 0.0, 1.0);
            const float3 b0 = float3(0.35, 0.0, -0.35);
            const float3 b1 = float3(-0.175, 0.303, -0.35);
            const float3 b2 = float3(-0.175, -0.303, -0.35);
            const float3 tv[4] = { tip, b0, b1, b2 };
            // 4 个面（每面 3 角）；底面也发（双面材质，绕序不参与剔除）。
            const uint fv[12] = { 0u, 1u, 2u,  0u, 2u, 3u,  0u, 3u, 1u,  1u, 3u, 2u };

            // 长轴 = 速度方向（静止时回落相机前向的符号无关量：右×上）。
            const float speed = length(p.vel);
            const float3 axis = speed > 1e-6
                ? p.vel / speed
                : normalize(cross(vfxPayload.cameraRight.xyz, vfxPayload.cameraUp.xyz));
            float3 axisT;
            float3 axisB;
            vfxOrthonormalBasis(axis, axisT, axisB);
            const float cs = cos(p.spin);
            const float sn = sin(p.spin);
            for (uint j = 0u; j < kVfxShardVerts; ++j)
            {
                const float3 local = tv[fv[j]];
                // 绕长轴旋转（局部 xy 平面）后映射到 (axisT, axisB, axis)，再按 size 缩放。
                const float2 rot = float2(cs * local.x - sn * local.y,
                                          sn * local.x + cs * local.y);
                const float3 world = center
                    + (axisT * rot.x + axisB * rot.y + axis * local.z) * p.size;
                verts[vb + j].position = vfxClipPos(vfxPayload.vpC0, vfxPayload.vpC1,
                    vfxPayload.vpC2, vfxPayload.vpC3, world);
                verts[vb + j].color = p.color;
                // 环绕 uv + 轴向坐标：frag 的冰晶棱面图案用（atan2 在 mesh 里算，frag 不重复）。
                verts[vb + j].uv = float2(atan2(local.y, local.x) / kVfxTwoPi + 0.5, local.z);
                verts[vb + j].localPos = local;
                verts[vb + j].material = vfxMaterialOf(p.state);
                verts[vb + j].shape = kVfxShapeShard;
                verts[vb + j].viewInfo = viewInfo;
                verts[vb + j].flags = em.flags;
            }
            for (uint t = 0u; t < kVfxShardTris; ++t)
            {
                const uint base = vb + t * 3u;
                triangles[pb + t] = uint3(base, base + 1u, base + 2u);
            }
        }
    }
}
