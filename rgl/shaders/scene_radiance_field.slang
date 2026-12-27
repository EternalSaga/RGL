// scene_radiance_field.slang —— 统一场景辐亮度场（SceneRadianceField）的**纯契约**：
// 头部元数据 + 镜面探针记录 + 场坐标/三线性抽头的唯一数学。
//
// 【这是哪一层】
// 本文件只有契约与纯函数：**零 binding、零 import**（不 import scene，也不 import
// rtgi_probe_grid）。布局真相源 = 本文件的字段声明序；C++ 侧只吃反射生成物
// `scene_radiance_field_types_generated`（schema = scene_radiance_field_schema.lua）。
// 烘焙（C2）与消费者（C3）在各自的模块里接线，不改本文件。
//
// 【单位：场存 L 的 SH 投影，不是辐照度 E】🔴
// 漫反射元素沿用 `rtgi_probe_grid.slang::RtgiProbeGridCell`（108B，不在此重定义）：
// `c_l = ∫_Ω L(ω)·Y_l(ω) dω`，即**辐亮度 L 的投影**。要 E(N) 的消费者自己做余弦卷积
// （`sh9.slang::sh9Irradiance`），要平均辐亮度的消费者用 `E/π`——**只选一个域，不许
// 重复乘除 π**。`units` 字段把这条写进数据：`0` = L 投影（唯一允许值）；`1` = 辐照度 E
// **保留禁写**（烘焙器若先把余弦卷积烘进去，消费者再卷积一次就是双计，且没有任何
// 运行期现象能把它和「场偏亮」区分开）。
//
// 【为什么 origin / extent / res 不在头部】
// 网格几何的单一真相源已经存在：GPU 侧 `scene.slang::RtgiParamsBlock`（origin.xyz /
// extent.xyz / grid.yzw），CPU 侧 `rtgi_bake.cppm::RtgiGridParams`，落盘序 =
// `gridProbeIndex`。在本头里再抄一份 = 第二个真相源：消费者读旧副本、烘焙用新值，
// 场「看起来对」但采样位置整体错一格，没有任何断言会响。所以 uvw / tap 把几何
// **当参数**收，每个调用点显式从那份唯一来源取。头部只放「烘了什么、怎么读」的元数据。
//
// 【sky / sun / envIntensity 的三个位（SH9 能量口径，docs/渲染共享底座_plan.md §9）】
//  · `skyFallbackMode`：场覆盖外/未烘时的**查找策略**（0 = 无兜底，调用方必须记账并出声；
//    1 = skybox env；2 = 天空表）。`flags` 里的 SkyFallback* 位记录烘焙时**有哪些**兜底
//    输入（缓存键/诊断用），模式是运行期策略，两者分工不同。
//  · `SunInSkySH`：置位 = 天空 SH（miss 边界）已含太阳盘；未置位 = 太阳只在直接光里，
//    天空 SH 不含它。🔴 任何消费者按这一位决定要不要再加太阳，绝不能两处都加。
//  · `envIntensity`：**单点乘法**。`EnvIntensityAtBake` 置位 = 该强度已乘进存储的辐射亮度，
//    消费者查表后**不再乘**；未置位 = 消费者在查表处乘一次。字段本身恒记录烘焙用的值
//    （缓存键要它），置位与否决定乘在哪。
//
// 【与 rtgi_probe_grid 的关系：复用，不重定义】
// 漫反射探针元素 = `RtgiProbeGridCell`，天空兜底几何 = `RtgiSkyBaseFace`/`RtgiSkyCell`，
// 镜面纹理容器 = 既有 RGBA32F 3D 图先例。本模块**不 import rtgi_probe_grid**：这里没有
// 任何函数/结构消费那些类型（uvw/tap 只吃标量与向量），import 只会平白把两份契约绑死。
// 独立性是元数据级的：谁将来同时需要两边，由那个消费者 import，不在本文件代劳。
//
// 【镜面探针层（C2c-0 裁决，version 2）】
//  · **几何**：第一版镜面探针复用漫反射的同一套 3D 格点几何（同 AABB / `RtgiParamsBlock`
//    分辨率 / `RtgiGridParams`），`specularProbeCount == diffuseProbeCount`；查找复用
//    `sceneRadianceFieldUvw/Tap/probeIndex` 三线性混合。`SceneSpecularProbe::radius` =
//    覆盖/有效性元数据（所在格点单元的半对角线，米），**不用于距离加权查找**；
//    `Header::bounceCount` 只表示漫反射 Neumann 轮数，镜面第一版固定单次命中出射、
//    不由此字段表达，也不借 `reserved0..3` 偷塞语义（需要时升 version）。
//  · **容器**：cube-compatible RGBA16F 2D 图像，`arrayLayers = 6 × specularProbeCount`，
//    每探针 6 个连续层，面序 = Vulkan cube 层序 `+X, −X, +Y, −Y, +Z, −Z`；`Header::
//    specularAtlasLayers == 6 × specularProbeCount`；`SceneSpecularProbe::atlasLayer` = 该
//    探针**首层**号 `probeIndex × 6`（不是单面层号）。`specularFaceSize` = mip0 面边长
//    （2 的幂），`specularMipCount ∈ [2, log2(faceSize)+1]`。mip0 = 原始射线辐亮度，
//    mip1..L−1 = GGX 预滤波（`roughness = level/(mips−1)`，采样
//    `lod = saturate(roughness)×(mips−1)`，与 env 预滤波同口径）。
//  · **能量/单位**：镜面场与漫反射场同存最终辐亮度 L（`units=0`）；`EnvIntensityAtBake`
//    置位 = `envIntensity` 已在烘焙时乘进存储值，消费者查场后**不再乘**；门关/未就绪/
//    覆盖外回落旧天空路径时按旧路径乘回 `env.intensity` 以保持同单位。`env.intensity==0`
//    仍关闭环境；运行时改 `envIntensity` 不自动刷新已烘场。太阳/天空双计属单独 A/B，
//    第一版沿用漫反射共享命中着色并如实记 `SunInSkySH`/`IncludesDirect` flags。
//  · **flags 语义**：`Valid` = 该探针 atlas 层已填充、可直接采样（正常烘焙与显式天空兜底
//    都置位）；`FellBackToSkybox` = 探针数据缺失/无法烘焙、已用预滤波天空填充，必须计数/
//    出声；**正常室外探针射线打空（命中天空背景）不是失败，不置该位**；两枚都无 = 无数据，
//    消费者须显式回落并计数（不许当黑或静默当天空）。

// ── 头部魔数 / 版本 ────────────────────────────────────────────────────────────────
/// 'SRF1' 的小端 uint32（字节序 S=0x53 R=0x52 F=0x46 1=0x31）。落盘/缓存文件头首字。
/// 🔴 字面量写十进制以进 `rules_reflection` 面 3 的对账（它只认 `const uint 名 = 数字u;`）；
/// 十六进制形态见行尾注释，两边必须同改。
static const uint kSceneRadianceFieldMagic = 826692179u;  // 0x31465253 'SRF1'
/// 布局 + 烘焙器语义的版本号。任何字段含义/烘焙口径变化都要 +1（缓存键必须含它）。
/// v2（C2c-0）：补齐镜面探针层语义（radius=覆盖元数据、atlasLayer=探针首层、flags 口径、
/// 单次命中边界），布局字节不变。
/// v3（C2c-3）：`reserved0` → `specularAtlasProbes`（每枚 atlas 的探针数；默认 2048 探针
/// ×6 面 = 12288 层超过 8060S 的 maxArrayLayers=8192，按设备容量拆成至多 2 枚 atlas）。
/// v4（2026-12-26）：`reserved1..3` → `specularResX/Y/Z`（镜面探针网格可与漫反射体场不同
/// 分辨率：同一 AABB 下按 atlas 容量上限 2730 探针放宽格距，避免密集漫反射网格把镜面场
/// 整体跳过而回落无遮挡 skybox）。
static const uint kSceneRadianceFieldVersion = 4u;

// ── 镜面探针容器几何常数 ─────────────────────────────────────────────────────────
/// 每枚镜面探针的 cube 面数（Vulkan cube 层序 +X,−X,+Y,−Y,+Z,−Z）：atlasLayers = 本值 × 探针数。
static const uint kSceneSpecularCubeFaceCount = 6u;

// ── flags 位（SceneRadianceFieldHeader::flags）────────────────────────────────────
/// 场里有漫反射 SH9 探针层。
static const uint kSceneRadianceFieldFlagDiffuse = 1u;
/// 场里有镜面 radiance probe 层。
static const uint kSceneRadianceFieldFlagSpecular = 2u;
/// 烘焙时天空兜底输入 = skybox env 可用。
static const uint kSceneRadianceFieldFlagSkyFallbackSkybox = 4u;
/// 烘焙时天空兜底输入 = 天空表可用。
static const uint kSceneRadianceFieldFlagSkyFallbackSkyTable = 8u;
/// 存储的辐射亮度**含直接光**（静态灯）。0 = 纯间接。
static const uint kSceneRadianceFieldFlagIncludesDirect = 16u;
/// 天空 SH（miss 边界）已含太阳盘；消费者不得再加一次太阳。
static const uint kSceneRadianceFieldFlagSunInSkySH = 32u;
/// `envIntensity` 已在烘焙时乘进存储值；消费者不得再乘。
static const uint kSceneRadianceFieldFlagEnvIntensityAtBake = 64u;

// ── skyFallbackMode 取值（覆盖外/未烘的查找策略）──────────────────────────────────
/// 无兜底：调用方拿到零并必须记账/出声（不许静默当黑）。
static const uint kSceneRadianceFieldSkyFallbackNone = 0u;
/// 回退 skybox env（相机背景之外唯一允许的显式兜底）。
static const uint kSceneRadianceFieldSkyFallbackSkybox = 1u;
/// 回退天空表（RtgiSkyBaseFace/RtgiSkyCell 的几何查询）。
static const uint kSceneRadianceFieldSkyFallbackSkyTable = 2u;

// ── units 取值（SceneRadianceFieldHeader::units）─────────────────────────────────
/// c_l 是辐亮度 L 的投影（唯一允许的域）。
static const uint kSceneRadianceFieldUnitsRadianceProjection = 0u;
/// 辐照度 E 预卷积——**保留禁写**：写它 = 消费者再卷积一次就双计 π。
static const uint kSceneRadianceFieldUnitsIrradianceReserved = 1u;

// ── 镜面探针 flags 位（SceneSpecularProbe::flags）─────────────────────────────────
/// 该探针 atlas 层已填充、可直接采样（正常烘焙与显式天空兜底都置位）。
static const uint kSceneSpecularProbeFlagValid = 1u;
/// 该探针数据缺失/无法烘焙，已用预滤波天空兜底填充（必须出声/计数，不许静默）；
/// 正常室外探针射线打空（命中天空背景）不是失败，不置此位。
static const uint kSceneSpecularProbeFlagFellBackToSkybox = 2u;

// ── 头部：16 × 4B = 64B，scalar layout 零 padding ─────────────────────────────────
// 字段全标量（同 rtgi_probe_grid.slang 的红线）：float3/vec4 的尺寸对齐是编译器口径，
// 不是契约声明；scalar layout flag 一掉就静默漂。
struct SceneRadianceFieldHeader
{
    uint magic;                // @0   = kSceneRadianceFieldMagic
    uint version;              // @4   = kSceneRadianceFieldVersion
    uint flags;                // @8   kSceneRadianceFieldFlag* 位集合
    uint bounceCount;          // @12  漫反射场已烘 Neumann 修正轮数（0 = 基准 F0）；镜面第一版固定单次命中，不由此字段表达
    uint diffuseProbeCount;    // @16  漫反射 SH9 探针数（几何不由本头承载，见文件头）
    uint specularProbeCount;   // @20  镜面探针数（第一版 == diffuseProbeCount，复用同一 3D 格点几何）
    uint specularFaceSize;     // @24  镜面 mip0 面边长（texel；2 的幂）
    uint specularMipCount;     // @28  GGX 预滤波总 mip 数（mip0 raw + 1..L−1；∈[2, log2(faceSize)+1]）
    uint specularAtlasLayers;  // @32  逻辑总层数 = kSceneSpecularCubeFaceCount × specularProbeCount（按设备 maxArrayLayers 拆 atlas）
    uint skyFallbackMode;      // @36  = kSceneRadianceFieldSkyFallback*（0/1/2）
    uint units;                // @40  = kSceneRadianceFieldUnits*（0 唯一允许；1 禁写）
    float envIntensity;        // @44  单点乘法；是否已烘进去看 EnvIntensityAtBake（置位 = 存储值已含，消费者不再乘）
    uint specularAtlasProbes;  // @48  atlas 0 的探针数（atlas 1 = 剩余；version >= 3）
    uint specularResX;         // @52  镜面探针网格每维格点数（padding；version >= 4）
    uint specularResY;         // @56
    uint specularResZ;         // @60
};                             // 64B = 16×4B

// ── 镜面探针记录：8 × 4B = 32B ────────────────────────────────────────────────────
// 位置在**渲染相对空间**（与探针网格/RT 射线同一空间，= RT 原点空间）；radius = 该探针的
// **覆盖/有效性元数据**（所在格点单元的半对角线，米）——不参与查找加权：查找复用同一套
// 三线性 sceneRadianceFieldUvw/Tap。atlasLayer = 该探针在镜面 atlas 的**首层号**（恒
// probeIndex × kSceneSpecularCubeFaceCount；该探针六面占连续 6 层，不是单面层号）。
// flags = kSceneSpecularProbeFlag*。pad 显式写 0：未初始化字节进缓存 = 读数噪声底不可复现。
struct SceneSpecularProbe
{
    float posX;       // @0
    float posY;       // @4
    float posZ;       // @8
    float radius;     // @12  覆盖半径（米）
    uint atlasLayer;  // @16
    uint flags;       // @20  kSceneSpecularProbeFlag* 位集合
    uint pad0;        // @24  恒 0
    uint pad1;        // @28  恒 0
};                    // 32B = 8×4B

// ── 逐镜面探针 flags 槽（烘焙器原子 OR Fallback 位；16B = minStorageBufferOffsetAlignment）──
// 16B 槽：atlas 描述符按探针数偏移后地址必须 16 字节对齐（4B 紧排时 atlas1 的 341×4 不齐）。
struct SceneSpecularProbeFlag
{
    uint flags;  // @0   kSceneSpecularProbeFlag* 位集合
    uint pad0;   // @4   恒 0（16B 槽对齐）
    uint pad1;   // @8   恒 0
    uint pad2;   // @12  恒 0
};               // 16B = 4×4B

// ── 镜面场运行时回退计数（binding 79；仿 rtgiSurfaceFallback 退出汇总）────────────
// 消费者在覆盖外/未就绪时回落旧 env 路径并原子累加对应计数；三枚有效位之外恒 0。
struct SceneRadianceFieldFallbackStat
{
    uint sampled;       // @0  本次查询命中场（覆盖内且 header 就绪）
    uint coverageMiss;  // @4  P 在 AABB 外（回落旧 env 并计数）
    uint notReady;      // @8  场未烘/门关/设备不支持（回落旧 env 并计数）
    uint reserved;      // @12 恒 0
};                      // 16B = 4×4B

// ── 场坐标与三线性抽头（纯数学，无 binding）──────────────────────────────────────

/// 世界位置 `P` → 探针场的归一化采样坐标 `uvw`。
///
/// 与 `rtgi_volume_field.slang::rtgiVolumeFieldUvw` **逐字同式**（那条是既有消费链的
/// 坐标口径唯一出处，本函数是它的无 binding 版本；文本一致性由测试钉住）：
///   uvw = saturate((P − origin) / max(extent, 1e-6))
/// 探针位于格单元中心（`gridProbePosition`：t = (i+0.5)/res），3D 纹理纹素中心同样是
/// `(i+0.5)/res` ⟹ 世界坐标归一化后直接就是纹理采样坐标。saturate 到 [0,1]：覆盖外贴边
/// （是否有数据由调用方按覆盖判据决定，这里不发明第二套边界语义）。
/// @param P 渲染相对空间的世界位置
/// @param origin 网格下角（RtgiParamsBlock::origin.xyz）
/// @param extent 网格尺寸（RtgiParamsBlock::extent.xyz）
float3 sceneRadianceFieldUvw(float3 P, float3 origin, float3 extent)
{
    return saturate((P - origin) / max(extent, float3(1e-6, 1e-6, 1e-6)));
}

/// 三线性抽头：低角格点 `base` + 8 个权重（按 x 最快、z 最慢的角序）。
/// **非 schema**：它是 shader 内的局部值（无跨侧字节布局），不是落盘记录。
struct SceneRadianceFieldTap
{
    int3 base;   // 低角格点（已钳到合法范围：每分量 ∈ [0, max(res-2, 0)]）
    float w000;  // base + (0,0,0)
    float w100;  // base + (1,0,0)  x 最快
    float w010;  // base + (0,1,0)
    float w110;  // base + (1,1,0)
    float w001;  // base + (0,0,1)
    float w101;  // base + (1,0,1)
    float w011;  // base + (0,1,1)
    float w111;  // base + (1,1,1)  z 最慢
};

/// `uvw` → 三线性抽头。权重在精确算术下 Σ = 1；任意 f 的浮点舍入不保证逐位 1
/// （判据用二进制可精确表示的 f 钉逐位）。
///
/// 角序与 `sceneRadianceFieldProbeIndex(base + 偏移, res)` 一致：x 最快、z 最慢。
/// `res` 各分量 ≥ 1；`res == 1` 的轴退化为单探针（base = 0、该轴 f = 0）。
/// 探针位于格单元中心（纹素中心 uvw=(i+0.5)/res），三线性权重按 uvw·res − 0.5 取相邻单元；
/// 覆盖外权重钳到首/末探针范围（不产生越界下标）。
SceneRadianceFieldTap sceneRadianceFieldTap(float3 uvw, uint3 res)
{
    SceneRadianceFieldTap tap;
    const float3 n = max(float3(res.x, res.y, res.z), float3(1.0, 1.0, 1.0));
    const float3 hi = n - float3(1.0, 1.0, 1.0);  // 上角（n = 1 → 0）
    const float3 g = clamp(uvw * n - float3(0.5, 0.5, 0.5), float3(0.0, 0.0, 0.0), hi);
    const float3 lo = min(floor(g), max(hi - float3(1.0, 1.0, 1.0), float3(0.0, 0.0, 0.0)));
    const float3 f = g - lo;
    tap.base = int3(int(lo.x), int(lo.y), int(lo.z));
    const float iu = 1.0 - f.x;
    const float iv = 1.0 - f.y;
    const float iw = 1.0 - f.z;
    tap.w000 = iu * iv * iw;
    tap.w100 = f.x * iv * iw;
    tap.w010 = iu * f.y * iw;
    tap.w110 = f.x * f.y * iw;
    tap.w001 = iu * iv * f.z;
    tap.w101 = f.x * iv * f.z;
    tap.w011 = iu * f.y * f.z;
    tap.w111 = f.x * f.y * f.z;
    return tap;
}

/// 格点 → 一维下标（**落盘顺序**，与 `rtgi_bake.cppm::gridProbeIndex` 同式）：
/// `index = (iz·resY + iy)·resX + ix`，即 x 最快、z 最慢。
/// 前置条件：`i` 各分量 ∈ [0, res)，`res` 各分量 ≥ 1（越界不在本函数职责内）。
uint sceneRadianceFieldProbeIndex(int3 i, uint3 res)
{
    const uint3 n = max(res, uint3(1u, 1u, 1u));
    return (uint(i.z) * n.y + uint(i.y)) * n.x + uint(i.x);
}

/// cube 面连续坐标 (s,t) ∈ [−1,1] → 方向（**未归一化**）。面序 = Vulkan cube 层序
/// `+X,−X,+Y,−Y,+Z,−Z`；face ≥ 6 走 −Z（同 CPU default）。表本体唯一住这里。
float3 sceneRadianceFieldCubeDirST(uint face, float s, float t)
{
    if (face == 0u) return float3(1.0, -t, -s);
    if (face == 1u) return float3(-1.0, -t, s);
    if (face == 2u) return float3(s, 1.0, t);
    if (face == 3u) return float3(s, -1.0, -t);
    if (face == 4u) return float3(s, -t, 1.0);
    return float3(-s, -t, -1.0);
}

/// cube 面 texel 中心 → 方向（**未归一化**；与 `env_sh.cppm::cubeFaceDir` 逐式同表，调用方
/// 自己 normalize）。面序 = Vulkan cube 层序 `+X,−X,+Y,−Y,+Z,−Z`；face ≥ 6 走 −Z（同 CPU
/// default）。`size` 为当前 mip 的面边长（≥ 1）。
///   s = 2·(x+0.5)/size − 1, t = 2·(y+0.5)/size − 1
///   +X:(1,−t,−s) −X:(−1,−t,s) +Y:(s,1,t) −Y:(s,−1,−t) +Z:(s,−t,1) −Z:(−s,−t,−1)
float3 sceneRadianceFieldCubeFaceDir(uint face, uint x, uint y, uint size)
{
    const float s = 2.0 * (float(x) + 0.5) / float(max(size, 1u)) - 1.0;
    const float t = 2.0 * (float(y) + 0.5) / float(max(size, 1u)) - 1.0;
    return sceneRadianceFieldCubeDirST(face, s, t);
}

/// 显式覆盖判据（闭区间 AABB）：P 在 `[origin, origin + extent]` 内（含边界）= true。
/// 与 `sceneRadianceFieldUvw` 的 saturate 分工：uvw 只负责坐标钳制，本函数负责“有没有
/// 数据/要不要回落”的判据（消费者在覆盖外走显式回落并计数，不许静默贴边采样）。
bool sceneRadianceFieldCovers(float3 P, float3 origin, float3 extent)
{
    const float3 hi = origin + extent;
    return P.x >= origin.x && P.y >= origin.y && P.z >= origin.z
        && P.x <= hi.x && P.y <= hi.y && P.z <= hi.z;
}

/// 镜面粗糙度 → 采样 mip LOD：`saturate(roughness) × (mipCount − 1)`（与 env 预滤波
/// `roughness = level/(mipCount−1)` 同口径；mipCount ≤ 1 退化返回 0）。
float sceneSpecularRoughnessToLod(float roughness, uint mipCount)
{
    const float m = float(max(mipCount, 1u) - 1u);
    return saturate(roughness) * m;
}

/// 镜面探针在 atlas 的**首层号**（该探针六面 = [base, base + 6)）。
uint sceneSpecularProbeBaseLayer(uint probeIndex)
{
    return probeIndex * kSceneSpecularCubeFaceCount;
}

/// 镜面探针第 `face` 面的 atlas 层号（face 按 Vulkan cube 层序 0..5 = +X,−X,+Y,−Y,+Z,−Z）。
uint sceneSpecularProbeFaceLayer(uint probeIndex, uint face)
{
    return sceneSpecularProbeBaseLayer(probeIndex) + face;
}
