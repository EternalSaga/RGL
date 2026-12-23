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

// ── 头部魔数 / 版本 ────────────────────────────────────────────────────────────────
/// 'SRF1' 的小端 uint32（字节序 S=0x53 R=0x52 F=0x46 1=0x31）。落盘/缓存文件头首字。
/// 🔴 字面量写十进制以进 `rules_reflection` 面 3 的对账（它只认 `const uint 名 = 数字u;`）；
/// 十六进制形态见行尾注释，两边必须同改。
static const uint kSceneRadianceFieldMagic = 826692179u;  // 0x31465253 'SRF1'
/// 布局 + 烘焙器语义的版本号。任何字段含义/烘焙口径变化都要 +1（缓存键必须含它）。
static const uint kSceneRadianceFieldVersion = 1u;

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
/// 该探针有有效烘焙数据。
static const uint kSceneSpecularProbeFlagValid = 1u;
/// 该探针烘失败/覆盖外，已显式回退 skybox（必须出声/计数，不许静默）。
static const uint kSceneSpecularProbeFlagFellBackToSkybox = 2u;

// ── 头部：16 × 4B = 64B，scalar layout 零 padding ─────────────────────────────────
// 字段全标量（同 rtgi_probe_grid.slang 的红线）：float3/vec4 的尺寸对齐是编译器口径，
// 不是契约声明；scalar layout flag 一掉就静默漂。
struct SceneRadianceFieldHeader
{
    uint magic;                // @0   = kSceneRadianceFieldMagic
    uint version;              // @4   = kSceneRadianceFieldVersion
    uint flags;                // @8   kSceneRadianceFieldFlag* 位集合
    uint bounceCount;          // @12  已烘弹射轮数（0 = 只有直接光/未烘；C2 目标 2–3）
    uint diffuseProbeCount;    // @16  漫反射 SH9 探针数（几何不由本头承载，见文件头）
    uint specularProbeCount;   // @20  镜面探针数
    uint specularFaceSize;     // @24  镜面面边长（texel）
    uint specularMipCount;     // @28  GGX 预滤波 mip 数（roughness 分级）
    uint specularAtlasLayers;  // @32  octahedral/cubemap atlas 层数
    uint skyFallbackMode;      // @36  = kSceneRadianceFieldSkyFallback*（0/1/2）
    uint units;                // @40  = kSceneRadianceFieldUnits*（0 唯一允许；1 禁写）
    float envIntensity;        // @44  单点乘法；是否已烘进去看 EnvIntensityAtBake
    uint reserved0;            // @48  恒 0
    uint reserved1;            // @52  恒 0
    uint reserved2;            // @56  恒 0
    uint reserved3;            // @60  恒 0
};                             // 64B = 16×4B

// ── 镜面探针记录：8 × 4B = 32B ────────────────────────────────────────────────────
// 位置在**渲染相对空间**（与探针网格/RT 射线同一空间）；radius = 该探针的覆盖半径
// （查找时按距离权重插值，覆盖外走 skyFallbackMode）。atlasLayer = 该探针在镜面 atlas
// 的层号（0..specularAtlasLayers-1）。pad 显式写 0：未初始化字节进缓存 = 读数噪声底不可复现。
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

// ── 场坐标与三线性抽头（纯数学，无 binding）──────────────────────────────────────

/// 世界位置 `P` → 探针场的归一化采样坐标 `uvw`。
///
/// 与 `rtgi_volume_field.slang::rtgiVolumeFieldUvw` **逐字同式**（那条是既有消费链的
/// 坐标口径唯一出处，本函数是它的无 binding 版本；文本一致性由测试钉住）：
///   t   = saturate((P − origin) / max(extent, 1e-6))
///   uvw = (t·(res − 1) + 0.5) / res
/// 格点**含两端点** ⟹ 纹素中心在 (i+0.5)/res。saturate 到 [0,1]：覆盖外贴边（是否真的
/// 有数据由调用方按覆盖判据决定，这里不发明第二套边界语义）。
/// @param P 渲染相对空间的世界位置
/// @param origin 网格下角（RtgiParamsBlock::origin.xyz）
/// @param extent 网格尺寸（RtgiParamsBlock::extent.xyz）
/// @param res 每维格点数（RtgiParamsBlock::grid.yzw，各分量 ≥ 1）
float3 sceneRadianceFieldUvw(float3 P, float3 origin, float3 extent, float3 res)
{
    const float3 t = saturate((P - origin) / max(extent, float3(1e-6, 1e-6, 1e-6)));
    return (t * (res - float3(1.0, 1.0, 1.0)) + float3(0.5, 0.5, 0.5)) / res;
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
/// 覆盖外 `uvw` 先钳到格点范围（与 uvw 的 saturate 配套，不产生越界下标）。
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
