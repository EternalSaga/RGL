// rtgi_surface_probe.slang —— RTGI 表面探针（阶段 1）：播种 pass 的**命中记录契约**（可 import）。
//
// 【形态】逐字照 `rtgi_probe.slang` / `rtgi_probe_grid.slang` 的先例：契约 struct 住可 import 的
// `.slang` + schema 登记 + 两侧吃反射生成物（R3 闸门要求 `StructuredBuffer<T>` 的元素类型在
// 反射契约集合内，入口单元里的类型被放行面刻意排除——完整理由 → rtgi_probe.slang 文件头）。
// 字段全标量、零 padding：`float3` 的尺寸/对齐是编译器口径而不是契约声明，scalar layout flag
// 一掉就静默漂（同先例文件的【为什么字段全是标量】段）。
//
// 【为什么输入复用 `RtgiProbeRay`、实例表复用 `RtgiProbeGridInstance` 而不另造】
// 射线元素形态（origin+dir 六标量）与实例几何访问表（顶点池 BDA 拆 lo/hi + 步长）都已有
// 两侧同源契约（刀 4 / 刀 5 M1），造第二个同形 struct = 第二个真相源（AGENTS 哲学第 1 条）。
// 只有"命中点 + 几何法向 + 实例下标"这条输出是**本 pass 私有**的新契约——它的消费方（落盘
// .bin + CPU 去重）与刀 4 的 `RtgiProbeHit`（只有命中事实、无法向）不同，才值得单独一条。
//
// 【布局期望值的独立判据】
// 32 = 6×float + 2×uint，全部 4B 对齐零 padding——期望值由 `tests/test_rtgi_surface_probe.cppm`
// 独立钉住（不抄 schema 也不抄生成物），出处是"全标量、4B 对齐、零 padding"的闭式算术。
// schema 只是提取清单 + 交叉校验：写错不会生成出错位的结构体，只会拒绝生成。

/// 一条播种射线的**命中记录**（32B）。pos 与 normal 都在 **RT 原点空间**（与 TLAS 同一空间，
/// 债-164）；落盘那份由 C++ 边界把 pos 加回绝对空间（与 `rtgi_grid_probes.bin` /
/// `rt_gt_sky_probes.bin` 同一契约）。miss 形态 = pos/normal 全 0 + 两个 uint 全 0xFFFFFFFF
/// （哨兵住在 shader 侧，CPU 按 hitKind 过滤，miss 记录不进落盘文件）。
struct RtgiSurfaceProbeHit
{
    float posX;       // @0  命中点 = origin + t·dir（RT 原点空间；dir 归一化 ⟹ t 就是米）
    float posY;       // @4
    float posZ;       // @8
    float normalX;    // @12 几何法向（RT 原点空间、单位长；由命中三角形三顶点叉积解出，
                      //     再乘 CommittedObjectToWorld 的线性部分——场景 scale 均匀，法向
                      //     不需 inverse-transpose；朝向 = 翻向射线来向，见入口文件注释）
    float normalY;    // @16
    float normalZ;    // @20
    uint  instance;   // @24 TLAS **实例数组下标**（决定 A：= objectSlot；miss = 0xFFFFFFFF）
    uint  hitKind;    // @28 0 = miss，1 = 三角形命中
};                    // 32B = 6×float + 2×uint，4B 对齐零 padding
