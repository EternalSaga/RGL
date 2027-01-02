// vfx_particles.slang —— VFX（粒子特效）CPU↔GPU 共享契约的**唯一布局真相源**。
//
// 本文件经 C API 反射生成 kdx/generated/vfx_particles_types_generated.cppm；C++ 侧只准
// import 生成物，🔴 禁止手抄任何字段偏移（AGENTS 项目哲学第 2 条「人不算偏移」）。
// 入口 shader：vfx_spawn.comp / vfx_simulate.comp / vfx_draw.task / vfx_draw.mesh /
// vfx_draw.frag，全部 `import vfx_particles;` 取类型。
//
// ## 数据流（CPU↔GPU 分工；GPU 优先原则 → docs/粒子特效_plan.md §4.2b）
//
//   CPU（时间轴层，每帧一次，不逐粒子）:
//     · 对每条 emitter 的活动实例做时间轴求值 → 本帧生成数（rate 积分 + 小数余数）与
//       burst 计数，写 VfxSpawnCommand（一条命令 = 一段连续目标槽 + 发射器变换 + seed）；
//     · 把本帧的逐 emitter 参数（spread/speed/lifetime、重力/阻力、材质/形状、曲线 LUT
//       段偏移、世代号）写进 VfxEmitterGpu 表；
//     · 实例启动时把 overLife 曲线按同一采样规则烘成 VfxLutKey 表（不逐帧重烘）；
//     · 填 push（命令数 / 粒子区间 / dt / 相机矩阵）与每帧粒子池区间。
//   GPU:
//     · vfx_spawn.comp   = 按命令生成粒子初态（位置/方向/速度/寿命/hash 随机相位）；
//     · vfx_simulate.comp= 积分（重力/阻力）、年龄推进、overLife LUT 求值、死亡标记；
//     · vfx_draw.task    = 每组固定上界粒子数，做死粒子/世代/视锥剔除，空组不发 mesh；
//     · vfx_draw.mesh    = 从粒子 buffer 直取属性发 billboard 四边形或 proc:shard 碎片；
//     · vfx_draw.frag    = 程序化材质（SDF + 噪声 + 色带，零贴图）。
//   **零回读**：GPU 从不把结果写回 CPU；CPU 也不维护逐粒子数组（它只发指令）。
//
// ## 世代（generation）比较规则（实例结束/槽位复用）
//
//   VfxEmitterGpu.generation 是**该 emitter 槽当前实例的世代号**（CPU 每次回收/复用槽位时递增）。
//   spawn 把它写进 VfxParticle.state 的 generation 段；simulate / task / mesh 三方共用
//   vfxParticleValid()：`generation 段 == emitter.generation & kVfxGenerationMask` 才算存活。
//   于是实例结束/取消后，旧粒子即使还带着 alive 位，也会在下一帧被三方一致丢弃
//   （不需要 CPU 逐粒子清零，也不等自然消亡）。
//   generation 是 16 位、65536 次复用后回绕：首版接受（实例寿命远短于回绕周期，且槽位复用时
//   旧粒子会被 spawn 直接覆写；真出现观感问题再扩位）。
//
// ## 布局口径
//
// Scalar Block Layout（全仓统一 -fvk-use-scalar-layout）⟹ 所有类型对齐 4、零 padding：
// VfxParticle = 64B、VfxSpawnCommand = 80B、VfxEmitterGpu = 96B、VfxLutKey = 20B、
// VfxDrawPush = 120B。逐字段偏移由生成的 static_assert(offsetof(...)) 钉死。

// ─── 规格常量 ────────────────────────────────────────────────────────────────
//
// 🔴 数值唯一声明点 = vfx_particles_schema.lua 的 constants（C++ 侧吃生成常量）；本节是同名
// 字的 shader 拼写，两侧由 tools/checks/rules_reflection.py 面 3 钉成**相等**。
//
// 尺寸关系（设备上限处写的是三机最小值 256，不是本机读数；运行期由 C++ 侧核对）：
//   kVfxTaskGroupParticles × kVfxBillboardVerts = 64  ≤ kVfxMaxOutputVertices
//   kVfxTaskGroupParticles × kVfxShardVerts     = 192 = kVfxMeshMaxVerts ≤ kVfxMaxOutputVertices
//   kVfxTaskGroupParticles × kVfxShardTris      = 64  = kVfxMeshMaxPrims
//   mesh 的 [numthreads] = kVfxMeshThreads（只是并行度：两段循环按它跨步覆盖整组，
//   覆盖集与线程数解耦，见 vfx_draw.mesh.slang）。
static const uint kVfxMaxParticles = 32768u;        // 全局粒子池容量
static const uint kVfxLutSamples = 16u;             // 每条 overLife 曲线的采样数
static const uint kVfxTaskGroupParticles = 16u;     // 一个 task 组覆盖的粒子上界
static const uint kVfxBillboardVerts = 4u;          // 每粒子 billboard 顶点数
static const uint kVfxBillboardTris = 2u;           // 每粒子 billboard 三角数
static const uint kVfxShardVerts = 12u;             // 每粒子 shard 去索引顶点数（4 三角 × 3）
static const uint kVfxShardTris = 4u;               // 每粒子 shard 三角数
static const uint kVfxMeshMaxVerts = 192u;          // mesh 输出顶点声明上限 = 16 × 12
static const uint kVfxMeshMaxPrims = 64u;           // mesh 输出三角声明上限 = 16 × 4

// ─── 粒子池元素 ───────────────────────────────────────────────────────────────

/// 持久粒子池的一个元素（GPU 唯一持有逐粒子状态；CPU 从不读写它）。
///
/// 颜色口径：**线性空间、非预乘** RGBA（rgb = 辐射亮度，a = 覆盖度）。预乘/加色在绘制端
/// 决定：frag 统一输出**预乘**色（rgb×a），所以 `add` = (ONE, ONE)、`alpha` =
/// (ONE, ONE_MINUS_SRC_ALPHA) 两种混合状态都对同一输出成立（C++ 侧混合状态契约见
/// vfx_draw.frag.slang 头注释）。
struct VfxParticle
{
    float3 pos;          // @0  世界空间位置（**渲染原点相对**空间，米；与 scene data 同口径）
    float  age;          // @12 年龄（秒，≥0）
    float3 vel;          // @16 速度（米/秒，世界空间）
    float  lifetime;     // @28 寿命（秒，>0；age ≥ lifetime 即死亡）
    float4 color;        // @32 当前颜色（线性 RGBA，非预乘；由 overLife color LUT 求得）
    float  size;         // @48 当前尺寸（米；billboard 直径 / shard 缩放基准，由 size LUT × baseSize）
    float  spin;         // @52 自旋角（**弧度**；绕速度轴/视线轴，frag/几何用 sin/cos）
    uint   emitterIndex; // @56 VfxEmitterGpu 表下标（本粒子属于哪条 emitter）
    uint   state;        // @60 位域：generation | material | shape | alive，见下
};

// state 位域（32 位；写入方只有 spawn，读方 simulate/task/mesh 一律经下面的具名函数）：
//   [0..15]  generation（16 位，与 VfxEmitterGpu.generation 低 16 位比较）
//   [16..19] material（VfxMaterial，0..15；首版 6 档见 kVfxMaterial*）
//   [20..23] shape（VfxShape，0..15；首版 2 档见 kVfxShape*）
//   [24]     alive（1 = 存活；0 = 死/空槽）
//   [25..31] 保留（必须写 0）
// 为什么打包而不是独立字段：64B 是每粒子的开销预算（32768 粒子上限 × 64B = 2MiB），
// 而 generation/material/shape 各自只需要几位。规则只在 vfxIsAlive/vfxGenerationOf 等
// 具名函数里拼写一次，别在入口 shader 里重写位运算。
static const uint kVfxGenerationShift = 0u;
static const uint kVfxGenerationMask = 0xFFFFu;
static const uint kVfxMaterialShift = 16u;
static const uint kVfxMaterialMask = 0xFu;
static const uint kVfxShapeShift = 20u;
static const uint kVfxShapeMask = 0xFu;
static const uint kVfxAliveBit = 24u;

/// 组装 state（spawn 唯一调用点）。参数越界由掩码截断（调用方保证在自己的值域内）。
uint vfxPackState(uint generation, uint material, uint shape, bool alive)
{
    return ((generation & kVfxGenerationMask) << kVfxGenerationShift)
        | ((material & kVfxMaterialMask) << kVfxMaterialShift)
        | ((shape & kVfxShapeMask) << kVfxShapeShift)
        | (alive ? (1u << kVfxAliveBit) : 0u);
}

uint vfxGenerationOf(uint state) { return (state >> kVfxGenerationShift) & kVfxGenerationMask; }
uint vfxMaterialOf(uint state)   { return (state >> kVfxMaterialShift) & kVfxMaterialMask; }
uint vfxShapeOf(uint state)      { return (state >> kVfxShapeShift) & kVfxShapeMask; }
bool vfxIsAlive(uint state)      { return (state & (1u << kVfxAliveBit)) != 0u; }

/// 只清 alive 位的 state（simulate 的死亡标记；generation/material/shape 原样保留，
/// 便于调试时看出"这条是哪个世代的谁死的"）。
uint vfxClearAlive(uint state) { return state & ~(1u << kVfxAliveBit); }

// ─── 材质 / 形状枚举（与 C++ vfx_descriptor 的 VfxMaterial / VfxShape 一一对应）──────
//
// 语义单源在 C++（kdx/base/vfx/vfx_descriptor.cppm 的白名单解析）；这里只是 GPU 侧判据用的
// 数值拼写。数值进 schema constants（vfx_particles_schema.lua）⟹ C++ 与 shader 两侧同名
// 常量由 tools/checks/rules_reflection.py 面 3 钉成相等，改一侧不改另一侧即构建期点名。
// 首版 6 档材质白名单（docs/粒子特效_plan.md §3.3）：
static const uint kVfxMaterialSpark = 0u;       // 火星：小亮核 + 软边
static const uint kVfxMaterialFireCore = 1u;    // 火核：亮芯 + 火焰色带
static const uint kVfxMaterialEmber = 2u;       // 余烬：暗橙、噪声斑点
static const uint kVfxMaterialSmoke = 3u;       // 烟：低频噪声软团、低不透明度
static const uint kVfxMaterialFrostMist = 4u;   // 霜雾：冷色噪声软团
static const uint kVfxMaterialIceCrystal = 5u;  // 冰晶：棱面高对比
// 形状（descriptor 的 shape="billboard" / shape="mesh" + mesh="proc:shard"）：
static const uint kVfxShapeBillboard = 0u;      // 面向相机的四边形（4 顶点 2 三角）
static const uint kVfxShapeShard = 1u;          // 程序化低模碎片（四面体尖晶，12 顶点 4 三角去索引）

// ─── 逐 emitter GPU 参数表元素 ────────────────────────────────────────────────

/// 每帧上传的 emitter 参数（一实例一元素）。CPU 每帧写；spawn/simulate/task/mesh 经
/// 粒子的 `emitterIndex` 读它。**不是** descriptor schema 的整份拷贝：只放 GPU 真需要的量，
/// Lua 解析类型（曲线表、track、marker 名等）一个都不上来。
///
/// 时间变化量（speed/lifetime/spread/baseSize）在 CPU 时间轴求值后每帧写一次——
/// 这是"每 emitter 每帧一个值"，不是逐粒子状态，符合 GPU 优先原则。
struct VfxEmitterGpu
{
    float3 gravity;        // @0  世界加速度（米/秒²；引擎 Y-up，缺省 0）
    float  drag;           // @12 每秒速度衰减系数（0 = 无阻力；simulate 用隐式欧拉，见该 shader）
    float3 spreadDir;      // @16 发射方向（**发射器局部**空间，单位向量；零向量由 spawn 回落 +Z）
    float  spreadAngleDeg; // @28 半锥角（**度**，0..180；180 = 全向）
    float  spreadRadius;   // @32 生成球半径（米；位置偏移在球内均匀采样）
    float  speed;          // @36 初速（米/秒）
    float  lifetime;       // @40 寿命（秒，>0）
    float  baseSize;       // @44 尺寸基准（米；粒子 size = baseSize × size LUT）
    float  softDistance;   // @48 软粒子衰减距离（米；soft 标志开时 frag 用，0 = 硬边）
    uint   material;       // @52 VfxMaterial（kVfxMaterial*）
    uint   shape;          // @56 VfxShape（kVfxShape*）
    uint   generation;     // @60 当前实例世代号（只有低 16 位参与比较，见文件头规则）
    uint   sizeLutOffset;  // @64 size 曲线在 VfxLutKey 表里的起始下标
    uint   sizeLutCount;   // @68 size 曲线采样数（0 = 曲线缺省 → 恒 1）
    uint   colorLutOffset; // @72 color 曲线起始下标
    uint   colorLutCount;  // @76
    uint   spinLutOffset;  // @80 spin（角速度，度/秒）曲线起始下标
    uint   spinLutCount;   // @84
    uint   flags;          // @88 位域：bit0 = soft（frag 采场景深度做边缘衰减）；其余保留
    uint   pad0;           // @92 保留（保持 96B；写 0）
};

static const uint kVfxEmitterFlagSoft = 1u;  // flags bit0：软粒子（frag 采场景深度做边缘衰减）
// flags bit1：alpha 混合（descriptor 的 blend 显式覆盖材质缺省时由 CPU 写）。
// 语义 = frag 的输出 alpha 位：add 档输出 alpha = 0（配固定混合 ONE, ONE_MINUS_SRC_ALPHA
// 恰好退化成纯加色）；alpha 档输出真实覆盖度。管线只有一种混合状态、两种材质靠这一位分流。
static const uint kVfxEmitterFlagAlphaBlend = 1u << 1;

// ─── 曲线 LUT ────────────────────────────────────────────────────────────────

/// overLife 曲线的采样元素（线性插值查表；x = 归一化寿命 [0,1]）。
/// 统一成 vec4 载体：size / spin 只读 `v.x`，color 读整个 `v`。
///
/// `x` 是**自描述**字段：采样器只用首尾两个 key 的 x 求步长（x0/x1），中间 key 的 x 只供
/// CPU 侧校验与调试读数（GPU 不做关键帧搜索——那正是 LUT 存在的理由）。CPU 必须写严格升序。
struct VfxLutKey
{
    float  x;  // @0  归一化寿命（0..1，严格升序；0 = 第 0 个采样）
    float4 v;  // @4  曲线值（size/spin 用 x 分量；color 用整个向量）
};

// ─── 生成指令 ────────────────────────────────────────────────────────────────

/// CPU 每帧写的发射指令（每 emitter 每帧一条，或 burst 一条）。**CPU 不传粒子位置/速度**：
/// 只给槽区间、发射器变换与随机种子，初态由 spawn 在 GPU 上用 per-particle hash 生成。
struct VfxSpawnCommand
{
    uint   dstSlotBase;  // @0  目标槽区间起点（粒子池全局下标）
    uint   count;        // @4  本命令生成粒子数（spawn 的 grid 按命令分组的线程跨步覆盖）
    uint   emitterIndex; // @8  读 VfxEmitterGpu 的下标
    uint   seed;         // @12 本命令随机种子（CPU 每帧递推；per-particle = hash(seed, 槽内序号)）
    float4 c0;           // @16 发射器世界变换第 0 列（xyz = 局部 X 轴基向量，w = 0）
    float4 c1;           // @32 第 1 列（xyz = 局部 Y 轴）
    float4 c2;           // @48 第 2 列（xyz = 局部 Z 轴）
    float4 c3;           // @64 第 3 列（xyz = 世界位置平移，w = 1）
};
// 变换口径与 scene.slang 的 ObjectMatrix 相同：world = c0*x + c1*y + c2*z + c3（列组合，
// 无行/列主序歧义）。基向量可含非均匀缩放；spawn 取归一化后的方向。

// ─── push constant ──────────────────────────────────────────────────────────

/// spawn 的 push（compute 入口，compute-push 反射管线提取 → compute_push_types_generated）。
struct VfxSpawnPush
{
    uint commandCount;     // @0  本帧命令数（= spawn dispatch 的组数，一组一命令）
    uint particleCapacity; // @4  实例预留区间上界（spawn 再与 kVfxMaxParticles 取小 = 硬上限）
    uint emitterCount;     // @8  emitter 参数表长度（emitterIndex 越界守卫）
    uint pad0;             // @12 保持 16B
};

/// simulate 的 push（compute 入口，同上）。
struct VfxSimPush
{
    uint  particleBase;  // @0  本次模拟的粒子池区间起点（活动实例槽位）
    uint  particleCount; // @4  区间粒子数（dispatch 按 kVfxSimThreads 上取整）
    float dt;            // @8  展示帧时间差（秒，CPU 已做上限/子步；0 = 不动，安全）
    uint  emitterCount;  // @12 emitter 参数表长度（emitterIndex 越界守卫）
};

/// draw 的 push（**只由 task 入口声明**；mesh/frag 经 payload/varying 取同一份数据，
/// 所以全管线只有一处 push 声明 = 无跨阶段重排漂移）。
///
/// 它登记在 vfx_particles_schema.lua 的 vertexLayouts 里（不是 pushConstants）：schema 的
/// pushConstants 段要求 push 全局声明**住在本契约文件内**，而本文件被 spawn/simulate 同时
/// import（它们各自有 push 块，同一模块两个 push constant 块编不过）。故 VfxDrawPush 以
/// "类型提取清单"的身份走 vertexLayouts，由 task shader 的 `[[vk::push_constant]]` 消费；
/// C++ 侧 import 生成物拿字段偏移，task 的全局声明是唯一拼写。
///
/// 矩阵口径同 ObjectMatrix：clip = vpC0*x + vpC1*y + vpC2*z + vpC3（列组合）。
struct VfxDrawPush
{
    float4 vpC0;          // @0   视图投影第 0 列
    float4 vpC1;          // @16
    float4 vpC2;          // @32
    float4 vpC3;          // @48
    float4 cameraRight;   // @64  相机右向（世界单位向量，xyz；w = 0）
    float4 cameraUp;      // @80  相机上向（xyz；w = 0）
    float  nearZ;         // @96  近平面（视角深度线性化用，见 frag 的软粒子）
    float  farZ;          // @100 远平面
    uint   taskBase;      // @104 本批第 0 个 task 组覆盖的粒子池起点
    uint   particleCount; // @108 本批粒子数（task 组数 = ceil(particleCount / kVfxTaskGroupParticles)）
    uint   emitterCount;  // @112 emitter 参数表长度（task/mesh 的 emitterIndex 越界守卫）
    uint   pad0;          // @116 保持 4B 对齐（写 0）
};

// ── 共享几何小工具（多个入口 shader 消费，避免各写一份）──────────────────────────

/// 局部点经发射器仿射变换到世界（列组合同 ObjectMatrix 的 worldPos，但本文件不依赖 scene）。
float3 vfxTransformPoint(float4 c0, float4 c1, float4 c2, float4 c3, float3 p)
{
    return c0.xyz * p.x + c1.xyz * p.y + c2.xyz * p.z + c3.xyz;
}

/// 列组合视图投影（与 scene.slang 的 clipPos 同式；矩阵由调用方以四列传入）。
float4 vfxClipPos(float4 c0, float4 c1, float4 c2, float4 c3, float3 p)
{
    return c0 * p.x + c1 * p.y + c2 * p.z + c3;
}

/// 原始深度（Vulkan [0,1]，ZO）→ 正的线性视角距离（米）。
///
/// 推导（标准透视投影，GLM_FORCE_DEPTH_ZERO_TO_ONE 口径）：z_ndc = f/(f−n) + (f·n/(f−n))/z_view，
/// z_view = −viewDist ⟹ viewDist = n·f / (f − z_ndc·(f−n))。d=0 → n，d=1 → f。
/// 软粒子在**同一测度**下比较：粒子中心线性视深 = 它的 clip.w（透视投影下 w = viewDist）。
float vfxLinearViewDepth(float rawDepth, float nearZ, float farZ)
{
    const float denom = farZ - rawDepth * (farZ - nearZ);
    return abs(denom) > 1e-8 ? (nearZ * farZ) / denom : farZ;
}

/// 局部方向经发射器变换到世界并归一化（只取线性部分；零向量回落 +Z）。
float3 vfxTransformDir(float4 c0, float4 c1, float4 c2, float3 d)
{
    const float3 w = c0.xyz * d.x + c1.xyz * d.y + c2.xyz * d.z;
    const float len = length(w);
    return len > 1e-8 ? w / len : float3(0.0, 0.0, 1.0);
}

/// 单位轴周围的正交基（分支无关，Duff et al. "Building an Orthonormal Basis, Revisited"；
/// 与 rtgi_hemi.slang 在余弦半球里内联的是同一个公式，这里只把它用于锥形方向采样）。
void vfxOrthonormalBasis(float3 n, out float3 t, out float3 b)
{
    const float sn = copysign(1.0, n.z);
    const float a = -1.0 / (sn + n.z);
    const float bb = n.x * n.y * a;
    t = float3(1.0 + sn * n.x * n.x * a, sn * bb, -sn * n.x);
    b = float3(bb, sn + n.y * n.y * a, -n.y);
}

/// 世代比较（实例结束/槽位复用的判定）：粒子携带的世代 == emitter 当前世代。
/// simulate（杀旧粒子）与 task/mesh（跳过不画）共用这一条，规则只拼一次。
bool vfxGenerationMatches(uint state, VfxEmitterGpu em)
{
    return vfxGenerationOf(state) == (em.generation & kVfxGenerationMask);
}

/// 可绘制谓词——task / mesh 共用：存活、世代匹配、未超寿命、尺寸非零。
/// （simulate **不**用它判生死：size 为 0 只是本帧不可见，曲线之后可能再长回来，
/// 不能据此清 alive 位。）
/// @param p  粒子
/// @param em 它所属的 emitter 参数（调用方保证 emitterIndex 已做越界守卫）
bool vfxParticleValid(VfxParticle p, VfxEmitterGpu em)
{
    return vfxIsAlive(p.state)
        && vfxGenerationMatches(p.state, em)
        && p.age < p.lifetime
        && p.size > 0.0;
}

/// 线性查表：offset/count 指向本曲线在 VfxLutKey 表里的段，x = 归一化寿命。
/// count == 0 → 返回 fallback（曲线缺省）；count == 1 → 唯一 key 的 v。
/// `count` 先按 kVfxLutSamples 钳制：段长是 CPU 写进 emitter 表的索引量，越界读在这里
/// 是静默取到隔壁曲线的数据（robustBufferAccess 只保证不崩，不保证对）⟹ 契约上限当守卫。
/// 段内按**均匀间距**假设插值，步长由首尾 key 的 x 求（x 因此是承重字段，不是装饰）。
float4 vfxSampleLut(StructuredBuffer<VfxLutKey> lut, uint offset, uint count, float x,
                    float4 fallback)
{
    const uint n = min(count, kVfxLutSamples);
    if (n == 0u)
        return fallback;
    const VfxLutKey first = lut[offset];
    if (n == 1u)
        return first.v;
    const VfxLutKey last = lut[offset + n - 1u];
    const float x0 = first.x;
    const float span = last.x - x0;
    const float f = saturate((saturate(x) - x0) / (span > 1e-8 ? span : 1.0)) * float(n - 1u);
    const uint i0 = min(uint(floor(f)), n - 2u);
    return lerp(lut[offset + i0].v, lut[offset + i0 + 1u].v, f - float(i0));
}
