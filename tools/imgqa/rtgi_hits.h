#ifndef KDX_IMGQA_RTGI_HITS_H
#define KDX_IMGQA_RTGI_HITS_H
// rtgi_hits.h —— `imgqa rtgi-hits`（RTGI 批 2 刀 4b-1：逐像素闭式对拍）的跨 TU 共享层。
//
// ## 这台仪器判什么（brief = git:docs/rtgi批2_场景TLAS.md §1.10，三条设计决定 A/B/C 照做）
//
// 引擎开着 RT 起跑 → 读探针落盘的 `rtgi_probe_rays.bin` + `rtgi_probe_hits.bin` →
// **独立第二实现**算出每条射线该打中什么 → 逐像素对拍 `(hitKind, instanceIndex, distanceT)`。
// 不比 primitiveIndex（决定 B：那是将生成器内部结构抄成第二真相源；只作合法区间信息位）。
//
// ## 缝按职责切在四个 TU（每层失效形态不同，混在一起红了分不清是谁坏）
//
//   · `rtgi_scene_facts.cpp` = **数据消费层**：lua 子集解析器 + 两份数据档
//     （kdx/data/presets/procedural_presets.lua + <config>/scene.lua + <config>/camera.lua）→
//     带类型的场景事实。失效形态 = 「把数据档读错」（解析/校验/继承规则）。
//   · `rtgi_closed_form.cpp` = **闭式追交层**（纯函数，selftest 直接打）：射线 → 期望命中 +
//     逐像素容差（盒 = float32 舍入；球 = 由网格参数推导的界，决定 C）。失效形态 = 「算错」。
//   · `rtgi_hits_inject.cpp` = **反半注入器**（纯函数）：在 hits 的字节上造错值。失效形态 =
//     「注入器坏了 ⟹ 反半一路绿灯」——所以每条注入都自带「判据必须红且红在那一格」的断言。
//   · `rtgi_hits.cpp`        = **仪器编排**：冻结配置目录改写 + Engine 会话 + bin 读盘 +
//     前提守卫 + 正半/反半编排 + Verdict + logCall 台账。
//
// 🔴 闭式侧**不 import 引擎**（`tools/imgqa/CMakeLists.txt` 明写：闭式解的价值是独立第二
// 实现）。场景事实全部来自两份数据档（刀 4b-0 铺的路），一个数值都不手抄。
//
// ## 文件布局的读法（不写死字节数——记录尺寸由 static_assert + 文件长度互推）
//
// rays.bin / hits.bin 是探针结构体的逐字节 dump（布局由反射生成物在引擎侧钉死：
// RtgiProbeRay = 6×float32 = 24B，RtgiProbeHit = float32 + 3×uint32 = 16B，
// 出处 kdx/generated/rtgi_probe_types_generated.cppm 的 static_assert）。本头按**字段偏移**
// 读（小端 float32/uint32，x86-64/ARM 均为 LE），像素网格 W×H 从同一次 run 落的
// rtgi_probe_instance.ppm 头读——记录数 × 尺寸 == W·H 是读盘守卫（对不上 = 两份文件不是
// 同一次 run 的产物，拒跑）。

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace Knodax::imgqa {

// ── 数据消费层（rtgi_scene_facts.cpp）─────────────────────────────────────────

/// 一枚可闭式建模的形状：盒（含墙/地，三个半轴可不同）或球。
struct RtgiShape {
    bool sphere = false;       ///< false = 盒（OBB），true = 球
    double hx = 0.0, hy = 0.0, hz = 0.0;  ///< 盒半轴（局部系，x/y/z）
    double radius = 0.0;       ///< 球半径（局部系）
    uint32_t stacks = 0;       ///< 球网格纬线带数（决定 C 的推导输入）
    uint32_t slices = 0;       ///< 球网格经线份数（决定 C 的推导输入）
};

/// 探针网格参数（刀 5，决定 F）：显式 `rtgi.grid.aabb_min/aabb_max` 优先；缺省时由与引擎
/// **同一份** `rtgi_grid_bounds::resolveRtgiGridBounds` 从场景实体 + sidecar `asset.aabb`
/// 推导 AABB 与有效分辨率（闭式侧不另写第二套包围盒/密度公式）。
struct RtgiGridParams {
    bool present = false;      ///< 配置里没有 rtgi.grid 子表 = false（rtgi-hits 不吃它，不炸）
    bool aabbExplicit = true;  ///< true = runtime.lua 显式 aabb_min/max；false = 由资产 aabb 推导/默认
    double aabbMin[3] = {0, 0, 0};
    double aabbMax[3] = {0, 0, 0};
    uint32_t res[3] = {0, 0, 0};
    uint32_t raysPerProbe = 0;
};

/// 一枚实例（= 一个 scene.lua entity = 一枚 TLAS 实例 = 一个 objectSlot）。
struct RtgiInstance {
    std::string type;          ///< proc_box / proc_sphere / proc_wall / proc_ground
    std::string role;          ///< "ground" / "wall" / ""（预设里的判据角色，可缺省）
    uint32_t slot = 0;         ///< 🔴 实例数组下标 = objectSlot（决定 A 的兑现点）
    RtgiShape shape;
    // 位姿 = scene.lua 的 position/scale/rotation（度，X→Y→Z，均匀缩放）。
    double px = 0.0, py = 0.0, pz = 0.0;
    double rx = 0.0, ry = 0.0, rz = 0.0;
    double scale = 1.0;
    // 🔴 命中辐照度 = 预设 baseColor（刀 5 决定 C；**线性域**，与引擎 MaterialAsset::baseColor
    // 同域——两侧都从 procedural_presets.lua 取，一个数值不手抄）。
    double cr = 0.0, cg = 0.0, cb = 0.0;
};

/// 一份配置目录的闭式侧场景事实。
struct RtgiSceneFacts {
    std::vector<RtgiInstance> instances;  ///< 按 slot 升序（= scene.lua 声明序，见装载侧注释）
    double tMax = 0.0;                    ///< 射线远界 = camera.lua 的 far（探针 push 的 tMax）
    bool fullyModeled = false;            ///< 全部 entity 都是 proc 预设且无 glb ⟹ 全量对拍
    std::string weakReason;               ///< 非全量时的原因（点名第一条不可建模的 entity）
    RtgiGridParams grid;                  ///< 刀 5 的网格参数（缺子表 = present false）
    /// 债-172：`scene.lua environment.hdr`（空 = 场景没有环境贴图 ⟹ 天空项判据拒跑，
    /// 不许把"没天空"读成"天空项对"）。
    std::string envHdr;
    /// 配置里几枚**门位**的语义读数（`imgqa gi-gt` 的冻结配置自检消费；别的仪器不看）。
    /// 默认 false = 键缺省/拼错——与「显式关」同值但语义不同，故另设 `aoStrengthPresent`。
    bool rtgiReference = false;  ///< runtime.lua `rtgi.reference`
    /// runtime.lua `rtgi.surface_probes`（表面探针两档 pass 的门，嵌在 enabled 之内）。
    /// `gi-gt` bistro 段拿它做冻结配置语义自检：表面档 direct 与表面 cells 只在它开时落盘，
    /// 「门在配置里显式开」与「文件缺 = 接线坏了」因此可对账（缺键 = false，与显式关同值）。
    bool rtgiSurfaceProbes = false;
    bool headless = false;       ///< runtime.lua `headless`
    bool rpc = false;            ///< diagnostics.lua `rpc`
    bool aoStrengthPresent = false;  ///< scene.lua `ao.strength` 键**在场**（拼错键靠它抓）
    double aoStrength = 0.0;         ///< scene.lua `ao.strength`
    /// 债-175 的 2AFC 出题端（`imgqa gi-ab`）专用两枚：`rtgi.direct_gt` 的**值**与**同名键
    /// 计数**。计数不是洁癖——配置里预先写了 `direct_gt = false,` 而工具又在同表插一行
    /// `direct_gt = true,` 时，lua 不报错、后写覆盖前写，而「哪一臂」这件事从此没有唯一答案。
    /// 读它必须住在本层（与上面几枚门同一个解析器），别在仪器侧再开一份 lua 读法。
    bool rtgiDirectGt = false;      ///< runtime.lua `rtgi.direct_gt`（缺省 = false）
    uint32_t rtgiDirectGtKeys = 0;  ///< `rtgi` 表里 `direct_gt` 出现的次数（0 = 缺省）
    /// camera.lua 的 `fovDegrees`（在场才置 `present`）。`gi-ab` 拿它与工具写死的
    /// `kGiAbFovDegrees` 对账：`/camera` 的 RPC **必带** fov，「配置默认 45」与「RPC 传 45」
    /// 必须是同一个常量的两次引用，不是两个各写一遍的 45。
    bool cameraFovPresent = false;
    double cameraFovDegrees = 0.0;
};

/// 读一份配置目录的场景事实（scene.lua + camera.lua + runtime.lua 的 rtgi.grid）+ 预设数据档。
/// 数据档路径 = `<projectRoot>/kdx/data/presets/procedural_presets.lua`（与引擎读同一份文件本体）；
/// `presetPathOverride` 非空 = 改读该文件（刀 5 输入敏感性判据读**引擎实际吃的** build 副本——
/// 引擎按 CWD 相对 `data/presets/procedural_presets.lua` 装载，那份才是它的真相源）。
/// 解析失败 / 必填键缺失 / 值域非法 ⟹ **抛**（带文件与键名；「读错数据档」不许静默）。
RtgiSceneFacts loadRtgiSceneFacts(const std::string& configDir,
    const std::string& presetPathOverride = "");

// ── 闭式追交层（rtgi_closed_form.cpp，纯函数）────────────────────────────────

/// 一条射线（rays.bin 的六个 float32 原值，收窄前不混入任何闭式侧算术）。
struct RtgiRay {
    float ox = 0.0f, oy = 0.0f, oz = 0.0f;
    float dx = 0.0f, dy = 0.0f, dz = 0.0f;
};

/// 一条 GPU 命中（hits.bin 的原始四元组）。
struct RtgiGpuHit {
    float distanceT = -1.0f;
    uint32_t hitKind = 0;        ///< 1 = 命中（探针 shader 的哨兵约定）
    uint32_t instanceIndex = 0xFFFFFFFFu;
    uint32_t primitiveIndex = 0xFFFFFFFFu;
};

/// 球网格 vs 理想球的**最大径向弦高**（米，局部系 × 均匀缩放后为世界值）：
/// 逐三角形枚举生成器（makeUVSphere 的参数化：θ = π·i/stacks，φ = 2π·j/slices）算
/// 面平面到球心的距离，G = max(r − d_face)。推导与「为什么不是弦的矢高」的注释在实现处。
/// 独立小判据（selftest）：G ≥ 经度/纬度弦矢高，且 G ≤ 面对角半弦矢高（外接圆上界）。
double rtgiSphereMaxGap(double radius, uint32_t stacks, uint32_t slices);

/// 一枚实例的闭式预计算（世界球心/世界半径/世界 G；盒 = 位姿本身）。
struct RtgiInstanceGeom {
    const RtgiInstance* inst = nullptr;
    double gap = 0.0;  ///< 球：世界最大径向弦高 G；盒：0
};

/// 场景事实 → 解析几何视图（每实例一条；球的 gap = 世界最大径向弦高，盒 = 0）。
///
/// 这是 `rtgi-grid` 与 `gi-gt` 直接积分臂**共用的一份装配**：两份各建一次会让「同一条射线
/// 在两边判出不同的可见性」变成可能，而两边的读数恰好都叫「辐照度」。生命周期：返回的
/// `inst` 指针指向 `facts.instances`，调用方必须保证 `facts` 比视图活得久。
[[nodiscard]] std::vector<RtgiInstanceGeom> rtgiBuildGeomView(const RtgiSceneFacts& facts);

/// 判据分类（逐类统计的桶；= 期望命中的**类别**，不是 GPU 报的）。
enum RtgiHitClass : uint8_t {
    kClassMiss = 0,
    kClassGround = 1,
    kClassWall = 2,
    kClassBox = 3,
    kClassSphere = 4,      ///< 确定命中（射线穿过内接球 ⟹ 网格必中）
    kClassSphereGap = 5,   ///< 缝隙带（网可能漏 ⟹ hitKind 不做硬断言）
};

/// 一条射线的**全部**解析候选（并列规则要用「GPU 打中的那一枚自己的交点」）。
struct RtgiCand {
    uint32_t slot = 0xFFFFFFFFu;
    double t = 0.0;        ///< 盒 = 精确进入距离；球 = **理想球**进入距离（网格只会更晚）
    bool sphere = false;
    bool uncertain = false;  ///< 球：b ∈ (R−G, R) ⟹ 网格打不打得中未定
    double bound = 0.0;    ///< 球：逐像素距离界 Δ ≤ bound（确定命中时有效）；盒：float 容差
    double shell = 0.0;    ///< 缝隙带球：Δ 的弦长上限 2Rc（打中时距离必须落进 [t, t+shell]）
    uint8_t hitClass = kClassMiss;
};

/// 逐像素期望命中（候选按 t 升序；`cands[0]` = 期望）。
struct RtgiExpected {
    std::vector<RtgiCand> cands;
    bool hasGuaranteed = false;  ///< 存在「网格必中」候选（盒，或确定球）——miss 判据的分母
};

/// 算一条射线的期望命中（决定 A：吃引擎 dump 的射线；决定 C：界逐像素推导）。
/// `geom` 按 slot 升序；tMax 与探针 push 的远界一致；kProbeTMin 地板见实现注释。
RtgiExpected rtgiExpectHit(const RtgiRay& ray, const std::vector<RtgiInstanceGeom>& geom,
    double tMax);

/// float32 舍入容差（**只给盒/墙/地面**，决定 C 末段：球有自己逐像素推导的界，两类不混）。
/// 形态与理由在实现处（2⁻¹⁶ 相对 + 1m 地板），不许在这里出现手调小数。
double rtgiFloatTol(double t);

/// 弱模式的格式计数（纯函数，selftest 直接打三臂：全中 / 全空 / 哨兵坏）。
struct RtgiWeakCounts {
    uint64_t badKind = 0;     ///< hitKind ∉ {0,1}
    uint64_t badRange = 0;    ///< 命中但距离 ∉ (0, tMax + float 容差]
    uint64_t badSentinel = 0; ///< miss 但四元组 ≠ 探针 shader 的哨兵常数
    uint64_t outOfRange = 0;  ///< 命中但 instanceIndex ≥ TLAS 实例数
    uint64_t hits = 0, miss = 0;
};
RtgiWeakCounts rtgiWeakFormatCheck(const std::vector<RtgiGpuHit>& hits,
    uint64_t instanceCount, double tMax);

/// 对拍一格的结论（正半与反半共用同一个算子——反半红的位置与理由必须逐格可读）。
struct RtgiPixelVerdict {
    bool ok = true;
    const char* reason = "";      ///< 失败原因类（"kind" / "instance" / "distance" / "miss"）
    double deviation = 0.0;       ///< 距离偏差（米）
    double ratio = 0.0;           ///< 球：偏差 / 逐像素界（> 1 才是红）；盒：偏差 / float 容差
    bool tie = false;             ///< 两表面贴合处的并列（见实现注释：共面/相切的事实）
    bool uncertain = false;       ///< 缝隙带像素（hitKind 不做硬断言）
    uint8_t shapeClass = 0;       ///< 0=miss 1=ground 2=wall 3=box 4=sphere 5=uncertain-sphere
    // 失败归因的取证位（红行必须能一眼看出「GPU 说了什么 vs 闭式期望什么」，
    // 否则「红在哪一格」只回答了一半）。
    uint32_t wantSlot = 0xFFFFFFFFu;  ///< 闭式期望的实例（无候选 = 哨兵）
    double wantT = 0.0;               ///< 闭式期望距离
    uint32_t gotSlot = 0xFFFFFFFFu;   ///< GPU 报的实例（miss = 哨兵）
    double gotT = -1.0;               ///< GPU 报的距离
};

/// 逐像素对拍（纯函数）。`exp` 来自 rtgiExpectHit，`gpu` 来自 hits.bin。
RtgiPixelVerdict rtgiComparePixel(const RtgiRay& ray, const RtgiGpuHit& gpu,
    const RtgiExpected& exp);

// ── 反半注入器（rtgi_hits_inject.cpp，纯函数）────────────────────────────────

/// 注入种类（§1.10.4 的三条 + 球距离一条）。每条都必须在**恰好一格**制造违规。
enum class RtgiInjectKind {
    InstanceSwap,   ///< 把一个盒命中像素的 instanceIndex 改成另一个合法实例的 slot
    DistanceShift,  ///< 把一个盒命中像素的 distanceT 挪出 float 容差（+5cm）
    HitToMiss,      ///< 把一个确定命中像素改成 miss（哨兵四元组）
    SphereShift,    ///< 把一个球命中像素的 distanceT 挪出**逐像素推导界**（3× 弦矢高/|dot|，
                    ///<    由独立的弦公式推导，不调用被判据的界函数——见实现注释）
};

/// 注入产物：改过的完整 hits 字节 + 目标像素下标（判据必须红在这一格）。
struct RtgiInjection {
    std::vector<uint8_t> bytes;
    size_t pixel = 0;
    uint32_t wantSlot = 0xFFFFFFFFu;  ///< InstanceSwap：改成的合法 slot（信息位）
    double shift = 0.0;               ///< SphereShift：注入的 Δ（独立推导，供读数）
};

/// 在 hits 字节上做一次注入（rays 用来选格与推界）。选格 = 光栅序第一条满足谓词的像素
/// （确定性，无随机）。找不到可注入的格 ⟹ 抛（场景不满足反半前提 = 大声失败，不静默跳过）。
RtgiInjection rtgiInject(RtgiInjectKind kind, const std::vector<uint8_t>& hitsBytes,
    const std::vector<RtgiRay>& rays, const std::vector<RtgiInstanceGeom>& geom, double tMax);

/// 注入器自检的「停用」形态（变异 ⑤ 的常驻等价物由 selftest 直接喂恒等注入验）：
/// 恒等注入 = bytes 与输入逐字节相同，此时反半必须报「注入没有改变判据结果」。
[[nodiscard]] bool rtgiInjectionChanged(const RtgiInjection& inj,
    const std::vector<uint8_t>& originalBytes);

// ── 仪器编排（rtgi_hits.cpp）─────────────────────────────────────────────────

/// 子命令本体（声明集中惯例 → imgqa.h；这里只给内部共享的读盘面）。

/// 读一份 bin 成记录数组（尺寸守卫在调用侧做：rays 24B/条、hits 16B/条）。
std::vector<RtgiRay> rtgiReadRays(const std::vector<uint8_t>& bytes);
std::vector<RtgiGpuHit> rtgiReadHits(const std::vector<uint8_t>& bytes);

/// 逐类统计（正半读数：盒/墙/地面/球各多少像素、最大偏差、球最大比值）。
struct RtgiClassStats {
    uint64_t pixels = 0;        ///< 期望类别的像素数（ground/wall/box/sphere/miss/uncertain）
    double maxDeviation = 0.0;  ///< 最大距离偏差（米）
    double maxRatio = 0.0;      ///< 最大 偏差/界 比值（球 = 逐像素推导界；盒 = float 容差比）
    size_t maxRatioPixel = 0;   ///< 比值最大格的像素下标（读数可复核）
    uint64_t ties = 0;          ///< 并列格数（信息位）
};

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_RTGI_HITS_H
