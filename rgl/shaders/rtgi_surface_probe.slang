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

// ── 消费端契约（阶段 3，2026-11-03 追加）─────────────────────────────────────────────
//
// 「表面探针 + 最近 K 查找」的 GI 求值面（`rtgi.slang::rtgiIrradiance` 的表面分支）吃三张
// buffer + 一枚回退计数。字段序 = 内存序（全标量、零 padding 的纪律同 `RtgiSurfaceProbeHit`
// 上方【为什么字段全是标量】段）；布局两侧同源 = 本文件 + schema 登记 + 反射生成物，
// C++ 侧一个字节偏移都不手写（AGENTS 哲学第 2 条）。
//
// 【数据空间】pos 与哈希格 origin 都在 **RT 原点空间**（阶段 1 内存表的逐位拷贝，消费端
// 不存在任何原点加减法——债-164 红线同两侧文件头）。着色器手里的 P 是**渲染原点相对**的，
// 换算 P_rt = P + (渲染原点 − RT 原点) 由 scene data `RtgiParamsBlock::surfaceParams.yzw`
// 每帧供给（减法在 CPU 的 double 域做完才收窄，同 `fillRtgiParams` 的 origin 那条）。

/// 一枚「自包含」的表面探针记录：位置 + 几何法向 + SH9 辐照度投影系数。
/// 132B 不是 16 的倍数 ⟹ 补 3 个 float 到 **144B = 16×9**：StructuredBuffer 元素 stride
/// 144 ⟹ 每条记录起点 16B 对齐（相邻记录的 SH 读合并），且 scalar layout 下 stride 恰为
/// sizeof（R4 探针逐次构建对账有锚）。pad 由 CPU 显式写 0（未初始化字节进 GPU = 读数
/// 噪声底不可复现，先例 `SurfaceProbeRecord.pad`）。
/// SH 系数序 = `RtgiProbeGridCell` 同一份（c0.rgb c1.rgb … c8.rgb，radiance 投影，
/// 消费端余弦卷积走 `scene.slang::sh9Irradiance`，与体网格同一个求值式）。
struct RtgiSurfaceProbeRecord
{
    float posX;       // @0    命中点（**RT 原点空间**）
    float posY;       // @4
    float posZ;       // @8
    float normalX;    // @12   几何法向（单位长；权重 w = max(0, dot(n_probe, N))² / (d² + eps)）
    float normalY;    // @16
    float normalZ;    // @20
    float sh[27];     // @24   SH9 radiance 投影系数（9 系数 × rgb，系数主序）
    float pad[3];     // @132  恒 0（补齐 16B 对齐，见上方 144B 的理由）
};                    // 144B = 36×float = 16×9

/// 哈希格扁平表的一个槽：`cells[cell * cellStride + j]`（cell = (z·dimsY + y)·dimsX + x）。
/// CPU 按**探针下标序**先到先得填格（确定性：同一输入逐位同表），每格至多 cellStride 条，
/// 超出的探针**丢弃并计数**（汇总行出声）。空槽 = 0xFFFFFFFF 哨兵（shader 逐槽跳过）。
struct RtgiSurfaceCellEntry
{
    uint probeIndex;  // @0 `RtgiSurfaceProbeRecord` 下标；0xFFFFFFFF = 空槽
};                    // 4B

/// 哈希格全局参数（**单元素** StructuredBuffer，shader 只读 [0]；CPU 启动期一次构建）。
/// 为什么住独立 buffer 而不是 scene data：本块是**静态数据**（随探针表生灭，启动期一次
/// 写死），scene data 是每帧量的载体；且 RTGI 区既有 80B 里 grid/origin/extent 是体网格的
/// 事实、aoParams 另有三枚门——两种生命周期塞同一块 = 给"谁每帧写、谁启动写"分家留门。
/// 数值常量（格宽/容量/距离上限/候选上限）由 CPU 侧 `rtgi_surface_consume.cppm` 的
/// constexpr 经本块流进 shader——**shader 不写死这些数**（单一来源 = CPU 那份常量，
/// 访问路径消费它；AGENTS 哲学第 1 条）。
struct RtgiSurfaceGridMeta
{
    float originX;    // @0    格原点 = 探针集 AABB 下角（**RT 原点空间**）
    float originY;    // @4
    float originZ;    // @8
    float cellSize;   // @12   格宽（米）
    uint  dimsX;      // @16   每轴格数（≥ 1）
    uint  dimsY;      // @20
    uint  dimsZ;      // @24
    uint  cellStride; // @28   每格容量（= 扁平表行宽，kSurfaceConsumeMaxPerCell）
    float maxDistSq;  // @32   候选距离平方上限（(kSurfaceConsumeMaxDist)²，比较用 d² 免开方）
    float weightEps;  // @36   权重分母软化项（= 探针最小间距的平方：d→0 处自探针权重**有限**，
                      //       且不碾压 1 格内的邻探针——eps 取太小会把加权平均退化成最近邻采样）
    uint  maxCandidates; // @40 每像素候选硬上界（3×3×3 邻域按固定序扫描，超出**跳过**）
    uint  pad0;       // @44   恒 0
};                    // 48B = 8×float 宽度，4B 对齐零 padding

/// 回退计数（🔴 debug 读数，不是渲染特性）：表面查找**无候选**（3×3×3 邻域内没有权重非零的
/// 探针）⟹ 该像素回退体网格，本计数 +1。fragment 原子和 = 上界口径（多重采样/重绘可重复
/// 计数，debug 读数只问"有没有洞、洞多大"，不当逐像素精确账用）。启动期 CPU 镜像自检
/// （`countSurfaceConsumeHoles`）给的是**结构下界**，两者一起进日志才算"回退不静默"。
struct RtgiSurfaceFallbackStat
{
    uint count;       // @0 累计回退像素数（跨帧累加，退出收口打印后随进程归零）
};                    // 4B
