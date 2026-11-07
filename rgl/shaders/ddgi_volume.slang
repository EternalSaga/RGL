// ddgi_volume.slang —— DDGI **体积**的世界↔网格映射与单张 2D 图集的铺法（纯函数，可 import）。
//
// ## 用途与契约（DDGI 移植 M1-A，规格 = docs/ddgi_plan.md §2 / §3）
//
// 体积 = 一根轴对齐的均匀探针网格（本刀无旋转、无滚动）。四件事：
//
//  · `ddgiProbeWorldPos`  网格坐标 → 世界位置（trace pass 的射线原点）
//  · `ddgiBaseProbeCoords` 世界位置 → 三线性插值的**左下角**探针坐标 + 三线性权重 `alpha`
//  · `ddgiProbeTileOrigin` 网格坐标 → 单张 2D 图集里那枚 tile 的左上角（texel）
//  · `ddgiProbeUv`         网格坐标 + 八面体坐标 → 图集 UV（采样点只落在 interior 区）
//
// 🔴 **叶子模块**：零 `[[vk::binding]]`、零全局状态、不 import 其它 shader 模块（同
// `ddgi_octahedral.slang` / `rtgi_units.slang` 的立身之本）。八面体那三个函数在
// `ddgi_octahedral.slang`，本文件**不重复**它们——两份铺法事实分家了就要靠注释同步，而
// 「注释同步」在本项目里从来不是防线（AGENTS 项目哲学第 4 条）。
//
// ## 🔴 一切尺寸走参数，shader 里零常数
//
// `numTexels` / `interiorTexels` / 三个方向的网格计数全部由调用方传。真相源 =
// `rgl/ddgi_volume.cppm`（CPU 侧唯一真相源：`kIrradianceTexels` / `kDistanceTexels` /
// `kIrradianceInterior` / `kDistanceInterior` 与从 `rtgi.grid` 推出的 `origin`/`spacing`/`counts`）。
// 这里写死任何一个数 = 反射算得出、`static_assert` 也在，而访问路径吃的是抄下来的常数
// ——AGENTS 项目哲学第 1 条点名的正是这种「看起来已完工」。
//
// ## 单张 2D 图集的铺法（**唯一定义**，CPU 镜像与单测共用这一份口径）
//
// 参考实现用 6 张 `Texture2DArray`（slice = 探针的 y 层）。本项目改**单张 2D 图集**
// （docs/ddgi_plan.md §1 的差异表），铺法定义为：
//
//   tile 列号 = coord.z                      ⟹ 图集**宽度** = countsZ · numTexels
//   tile 行号 = coord.x + coord.y · countsX  ⟹ 图集**高度** = countsX · countsY · numTexels
//
// 读法：一枚探针先在「x 行、z 列」的平面里占一格（z 是横向的列、x 是纵向的行），
// 然后 `countsX·countsZ` 枚 tile 铺成**一带**（一个水平面），`countsY` 带沿 V 轴**依次往下堆**。
// 出厂 16×8×16 + 辐照度 8 texel tile ⟹ 128 × 1024（与 ddgi_plan.md §3 表逐字相同）。
//
// ⚠ **这是参考实现的转置**（参考：U←x、V←z、slice←y）。出厂 `countsX == countsZ == 16` 时
// 两种铺法的图集**尺寸与形状完全相同**，转置错位在出厂配置下**看不出来**——这正是本项目
// 反复登记的「看起来对」的形态。⟹ `tests/test_ddgi_volume.cppm` 用**非对称**网格
// （countsX ≠ countsZ）钉住轴向，改铺法必须连测试一起改。
//
// ## interior 与 border（为什么采样点落在 interior 而不是整张 tile）
//
// 每枚 tile 是 `numTexels = interiorTexels + 2`：外圈 1 texel 是 **border**，由 blend pass 在
// 同一次 dispatch 内从 interior 复制过去（docs/ddgi_plan.md §4 第 2/3 条）。采样用**双线性**
// 过滤，落在 interior 边缘的采样点会读到 border —— 那正是 border 存在的理由（读到的是**同一枚
// 探针**自己的边缘值，而不是隔壁探针）。所以八面体坐标 `[-1,1]` 映射到的是 **interior 的跨度**
// （`interiorTexels` 个 texel），不是整张 tile 的跨度：见 `ddgiProbeUv` 里两处不同的乘数。
// 写成 `numTexels` 会把 border 当数据区，相邻探针的 tile 互相污染，而画面只是「稍微糊一点」。

/// 网格坐标 → 世界位置（公式 = docs/ddgi_plan.md §2：`coord·spacing − spacing·(counts−1)/2 + origin`）。
/// 网格**含两端点**：`coord = 0` 与 `coord = counts−1` 分别落在 AABB 的两个角上。
/// @param coord 网格坐标（合法域 `[0, counts−1]`；本函数不钳制——越界要由调用方的采样域判据出声）
/// @param origin 体积中心（= AABB 中心，CPU 侧算好传进来）
/// @param spacing 相邻探针间距（= `(aabbMax − aabbMin) / (counts − 1)`，含两端点口径）
/// @param counts 三个方向的探针计数
float3 ddgiProbeWorldPos(int3 coord, float3 origin, float3 spacing, int3 counts)
{
    const float3 f = float3(coord);
    return f * spacing - spacing * float3(counts - int3(1, 1, 1)) * 0.5 + origin;
}

/// 世界位置 → 三线性插值的**左下角**探针坐标，出参给三线性权重。
///
/// 与参考实现的 `DDGIGetBaseProbeGridCoords` 同式（去掉旋转与滚动两项——本刀的体积轴对齐、
/// 不滚动，那两项是恒等的），差别只有一处，且是**刻意**的：参考把 base 钳到 `[0, counts−1]`，
/// 本函数钳到 `[0, counts−2]`。理由：三线性要吃 `base` 与 `base+1` 两枚探针，base 落在
/// `counts−1` 会让 `base+1` 越界读到**下一带**的第一枚探针（图集上就是往下绕一格），
/// 而钳到 `counts−2` 配 `alpha` 钳到 `[0,1]` 把体积外的点**逐位**退化成最近角探针——
/// 越界不报错，只把 GI 换成隔壁的值，正是本项目登记的无声形态。
/// @param worldPos 世界位置（渲染相对空间；体积外的点被钳到边界，不返回哨兵）
/// @param origin 体积中心
/// @param spacing 探针间距
/// @param counts 三个方向的探针计数（每维 ≥ 2，由 CPU 侧 `makeDdgiVolumeDesc` 拒非法）
/// @param alpha 出参：三线性权重，逐分量 `[0,1]`（**不是** `frac(grid)`——base 被钳过时它会跟着饱和）
/// @return 左下角探针坐标，逐维 `[0, counts−2]`
int3 ddgiBaseProbeCoords(float3 worldPos, float3 origin, float3 spacing, int3 counts,
    out float3 alpha)
{
    // 世界 → 网格空间：先把 origin 移到零点、除以间距，再把「中心在原点」换成「左下角在 0」。
    const float3 grid = (worldPos - origin) / spacing + float3(counts - int3(1, 1, 1)) * 0.5;
    const float3 basef = floor(grid);
    const int3 base = clamp(int3(basef), int3(0, 0, 0), counts - int3(2, 2, 2));
    alpha = clamp(grid - float3(base), float3(0.0, 0.0, 0.0), float3(1.0, 1.0, 1.0));
    return base;
}

/// 网格坐标 → 单张 2D 图集里 tile 的**左上角**（texel 下标）。铺法定义见文件头。
///
/// 只需要 `countsX`（它是一带的行数 = 带与带之间的行间距）。`countsY`/`countsZ` **不进**本式：
/// 它们只决定图集的总尺寸（见 `ddgiProbeUv`），不参与单枚 tile 的定位——任务书给的形状里
/// 多一枚 `countsY` 会被读成「它参与定位」，故此处按实际用量收参数。
/// @param coord 网格坐标
/// @param numTexels tile 边长（含 border）
/// @param countsX 一带的 tile 行数（= 网格 x 方向计数）
/// @return tile 左上角的图集 texel 下标（U = z 列、V = x 行 + y 带偏移）
int2 ddgiProbeTileOrigin(int3 coord, int numTexels, int countsX)
{
    const int2 tile = int2(coord.z, coord.x + coord.y * countsX);
    return tile * int2(numTexels, numTexels);
}

/// tile 内 texel 下标 → **若它是 border**，应从 tile 内哪个 interior texel 复制。
///
/// 两条 pass（`ddgi_blend_irradiance` / `ddgi_blend_distance`）共用这一份取源规则：它们只差
/// tile 边长（8 / 16）与数据类型，border 的几何是**同一件事**，抄两份就是两个真相源。
///
/// 🔴 **对边镜像**（与参考实现 `UpdateBorderTexel` 同式）：八面体正方形是**自粘**的 —— 它的边界
/// 不是"某张贴图的边"，而是同一个球面被折进一张方块后**自己贴自己**的地方：越过 `u = +1` 再回来
/// 的方向，与从 `u = +1` 另一侧进去的方向是同一批（赤道那一圈）。所以"越过边界"的语义是
/// **反射到对边**，不是把本边的值复制出去。
///
/// 三类取源（`last = numTexels − 1`，逐条对得上参考实现的 corner / row / column 三支）：
///  · **角**（两轴都在边界上）：两轴各取**对侧**的 interior 边缘 —— `(0,0) → (interior, interior)`、
///    `(last,last) → (1,1)`（参考实现 `x += gx > 0 ? 1 : INTERIOR`，0 那一侧给 INTERIOR 而不是 1）；
///  · **行**（x 在 interior、y 在边界）：y 取紧邻的 interior 行，**x 沿 tile 中心翻** `last − x`；
///  · **列**（y 在 interior、x 在边界）：x 取紧邻的 interior 列，**y 沿 tile 中心翻** `last − y`。
///
/// 三条都把取源**留在 interior 区内**（`last − x` 把 `[1, interior]` 映到自身），所以 border
/// 永远读不到隔壁探针。⚠ 少翻那根轴（退化成"复制本边"）不会崩、不会响：辐照度是低频量，
/// 后果只是赤道那一圈略糊/略跳 —— 判据在 `tests/test_ddgi_volume` 的「对边镜像」那条用例里
/// （单点非零的合成 tile ⟹ 复制本边读到 0，镜像读到 1）。
///
/// @param localTexel tile 内下标 `[0, numTexels)`
/// @param numTexels tile 边长（含 border）
/// @param interiorTexels 有效区边长（= numTexels − 2，interior 占下标 `[1, interiorTexels]`）
/// @return interior texel 下标；**若本 texel 不是 border 则返回 (-1,-1)**（调用方据此跳过）
int2 ddgiBorderSourceTexel(int2 localTexel, int numTexels, int interiorTexels)
{
    const int last = numTexels - 1;
    const bool edgeX = localTexel.x == 0 || localTexel.x == last;
    const bool edgeY = localTexel.y == 0 || localTexel.y == last;
    if (!edgeX && !edgeY)
        return int2(-1, -1);
    // 角：两轴都反射到对侧的 interior 边缘（参考实现的 isCornerTexel 支）。
    if (edgeX && edgeY)
        return int2(localTexel.x > 0 ? 1 : interiorTexels,
                    localTexel.y > 0 ? 1 : interiorTexels);
    // 行：越界的是 y，于是 y 取紧邻的 interior 行，而**沿边的 x 翻到对侧**。
    if (!edgeX)
        return int2(last - localTexel.x,
                    localTexel.y > 0 ? interiorTexels : 1);
    // 列：对偶（越界的是 x，翻的是 y）。
    return int2(localTexel.x > 0 ? interiorTexels : 1,
                last - localTexel.y);
}

/// 网格坐标 + 八面体坐标 → 图集 UV（八面体 `[-1,1]` 映射到 **interior** 区，见文件头）。
///
/// 与参考实现 `DDGIGetProbeUV` 同式（tile 中心 + 八面体 × interior/2，再除图集尺寸），差别只在
/// V 轴多了一项带偏移（单张 2D 图集 vs `Texture2DArray` 的 slice）。
/// @param coord 网格坐标
/// @param octant 八面体坐标 `[-1,1]²`（`ddgiOctEncode` 的输出）
/// @param numTexels tile 边长（含 border）
/// @param interiorTexels tile 内有效边长（= numTexels − 2）
/// @param countsX 一带的 tile 行数（带间距）
/// @param countsY 带数（体积 y 方向计数）
/// @param countsZ tile 列数（体积 z 方向计数）
/// @return 图集 UV（**未**钳制到 `[0,1]`：越界 = 采样域外的探针，由调用方的体积包含判据负责）
float2 ddgiProbeUv(int3 coord, float2 octant, int numTexels, int interiorTexels,
    int countsX, int countsY, int countsZ)
{
    const float tile = float(numTexels);
    const float2 originTexel = float2(ddgiProbeTileOrigin(coord, numTexels, countsX));
    // tile 中心 + 八面体偏移（偏移的幅度是 **interior** 的一半，不是 tile 的一半——见文件头）
    float2 uv = originTexel + 0.5 * tile + octant * (0.5 * float(interiorTexels));
    return uv / float2(tile * float(countsZ), tile * float(countsX) * float(countsY));
}

/// 辐照度**存储值 / 返回值的合法性兜底**：非有限（NaN/Inf）→ 0，负值 → 0（债-189）。
///
/// 为什么需要它：`ddgi_blend_irradiance` 的更新式 `old + (1−h)·delta` 在 `old`、`sum` 都非负时
/// **数学上不可能**为负（h ∈ {0, 0.22, 0.97} ⊂ [0,1]，`sum` 的权重全是 `max(0, dot(·))`），
/// 所以线上读到的负值/NaN 只能来自**存进去之前就已经脏的值**（未初始化显存、fp16 溢出）。
/// 本函数不是"把负数藏起来"：它把「不合法」变成一个**可数的**读数（判据 = docs/ddgi_plan.md
/// §8.13 的掩码探针配方），并让脏值不再经 hysteresis 0.97 被钉住、经递归 ePrev 回灌整条链。
///
/// 🔴 **两步的顺序是承重的**，不许合并成 `max(linearE, 0.0)`：HLSL/Slang 的 `max(a, b)` 按
/// `b > a ? b : a` 展开，`a` 为 NaN 时 `0 > NaN` 为假 ⟹ 返回的是 **NaN 而不是 0**（规范对 NaN
/// 排序本就不保证，所以两种实现都"合法"）。先 `select` 掉非有限值，第二步的 `max` 才在
/// 一个有限域上工作。哪一步都不能省：只 `max` 挡不住 NaN，只 `select` 挡不住负值。
/// CPU 镜像 = `rgl/ddgi_volume.cppm::ddgiSanitizeIrradiance`（判据 = tests/test_ddgi_volume.cppm）。
float3 ddgiSanitizeIrradiance(float3 linearE)
{
    const float3 finite = select(isfinite(linearE), linearE, float3(0.0, 0.0, 0.0));
    return max(finite, float3(0.0, 0.0, 0.0));
}
