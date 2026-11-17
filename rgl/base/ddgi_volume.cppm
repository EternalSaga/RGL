module;
// GMF 只放第三方头（STL 走 import rlstd，Vulkan 类型一个都不出现在本接口里——先例 rtgi_bake）。
#include <glm/glm.hpp>   // dvec3 / ivec3 / vec2（体积格点与八面体的纯算术）
#include <fmt/format.h>  // 校验失败的可归因消息（点名是哪一项）
export module ddgi_volume;

/**
 * ddgi_volume —— DDGI 体积的 **CPU 侧唯一真相源**（rlbase，纯算术零设备）。
 * 规格 = `docs/ddgi_plan.md` §2/§3；着色器侧的对偶 = `shaders/ddgi_volume.slang` +
 * `shaders/ddgi_octahedral.slang`（M1-A 只落地这两份纯函数面，**不接渲染管线**）。
 *
 * ## 本模块装了两件事，判据是同一条（为什么不是两个模块）
 *
 *  ① **资源与参数的推导 + 校验**：从 `rtgi.grid`（aabb / res）推出 `origin`、`spacing`、`counts`、
 *     `probeCount`、两类图集尺寸、射线数据条数；非法输入 = 抛并点名。
 *  ② **着色器纯函数的 CPU 对账伙伴**：八面体编解码、tile 铺法、三线性系数的逐式同形镜像。
 *
 * 两者的判据**完全相同**：都是「这段算术错了会不会有人红」，而答案在两侧都是「不会，它只让画面
 * 悄悄变样」。本仓同类先例 = `meshlet_cull.cppm` / `meshlet_hand.cppm`（文件头自称「GPU 版的
 * 对账伙伴」）——CPU 参考实现 + 它的判据住一个模块，拆开会变成「一半有测试一半没有」。
 * 🔴 反过来，**为什么不并进 `rtgi_bake.cppm`**（它也管探针网格）：bake 的判据是「一次性的烘焙
 * 产物对不对」，本模块的判据是「逐帧的存储布局对不对」，两者的失效形态、消费者、验收命令都不同；
 * 而 bake 那份文件已带自己的输入/落盘契约，再叠一套 = 两种网格语义塞进同一家（先例：
 * `rtgi_bake` 与 `rtgi_surface_bake` 当年就是为此拆开的，理由写在 rgl/CMakeLists.txt 那行）。
 *
 * ## 分层判据（为什么在 rlbase 而不是 rlgfx）
 *
 * 只有一个问题：**这段逻辑需不需要一个 VkDevice 才能跑**——不需要。本模块零 Vulkan 类型、零
 * 描述符、零资源句柄，图集尺寸只是个 `ivec2` 而不是 `VkImage`。资源**分配**（要设备）属 M1-B
 * 的消费者模块，届时它 import 本模块拿尺寸，而不是自己再算一份（AGENTS 项目哲学第 1 条）。
 *
 * ## 单一来源的方向（谁吃谁）
 *
 * 尺寸/铺法的**事实**住这里，着色器侧**一个常数都不写**（`ddgi_volume.slang` 文件头那条）。
 * 两侧同式的对应关系逐条写在下面每个函数上；`tests/test_ddgi_volume.cppm` 的期望值全部来自
 * 解析事实（八面体几何、AABB 角点、tile 覆盖计数），**不是**把本模块的公式再抄一遍。
 *
 * ## 🔴 与参考实现（RTXGI-DDGI v1.3）的常数对照
 *
 * | 常数 | 本模块 | 参考实现 | 差异 |
 * |---|---|---|---|
 * | 辐照度 tile / interior | 8 / 6 | 8 / 6 | 一致 |
 * | 距离 tile / interior | 16 / 14 | 16 / 14 | 一致 |
 * | 每探针射线数 | 64 | 64（默认档） | 一致 |
 * | 其中固定方向 | 32 | 32 | 一致（本刀不做 relocation，先按这个形状取方向） |
 *
 * 「一致」不是抄来的安慰话：8/6 与 16/14 的差都是 **2**（四边各 1 texel 的 border），这条等式
 * 由 `static_assert` 钉住——border 是 blend pass 复制出来的，interior 才是数据区，两者一旦写不
 * 同，采样会读到隔壁探针而画面只是「稍微糊一点」（无声）。
 */

import rlstd;

namespace RGL {

// ─── ① 命名常量（DDGI 语义常量，**不是**配置键）───────────────────────────────

/**
 * 辐照度图集每探针 tile 的边长（texel，**含** border）。与参考实现同值（见文件头对照表）。
 * 与 `kIrradianceInterior` 的差 = 四边各 1 texel 的 border，由 blend pass 复制 interior 边缘填。
 */
export inline constexpr int32_t kIrradianceTexels = 8;

/** 辐照度 tile 的有效区边长（= `kIrradianceTexels − 2`；八面体坐标 `[-1,1]` 映射到这一段）。 */
export inline constexpr int32_t kIrradianceInterior = 6;

/** 距离图集每探针 tile 的边长（texel，含 border）。与参考实现同值。 */
export inline constexpr int32_t kDistanceTexels = 16;

/** 距离 tile 的有效区边长（= `kDistanceTexels − 2`）。 */
export inline constexpr int32_t kDistanceInterior = 14;

/**
 * 每探针每帧射线数。**64 → 256 是实测逼出来的**（2026-11-06，M1-B 收尾）：
 *
 * 64 射线时静止机位 96 帧连拍里有稀疏的**整幅跨级**（f50→51 +1.016、f72→73 +0.773、
 * f89→90 +0.869、f116→117 +0.729 LSB，每次改 ~8% 像素）。逐项排查过：不是场景在动
 * （同窗口 sh9 臂最大单帧 0.009）、不是历史换代/barrier（同绝对帧跨进程逐位相同）、
 * 也不是把阈值比较搬到编码域能解决的（换了之后跨级只是推迟一帧、幅度一位不变）。
 * 成因 = 逐帧旋转的 32 条蒙特卡洛方向噪声把「大变化」判据（任一通道 > 阈值）成片触发，
 * hysteresis 从 0.97 掉到 0.22 ⟹ 一批 texel 一起跳到新值。
 * 256 射线把单帧估计的标准差压掉一半，同一窗口 **0 次跨级**（>0.2 LSB 的事件为零），
 * 收敛变成平滑单调（每 8 帧增量 0.17 → 0.03 → 0.01，约 90 帧到位）。
 * 成本 2048×256 = 52.4 万条射线/帧，仍低于实时屏幕空间链的 8 spp 半分辨率（184 万）。
 *
 * 🔴 与 `rtgi.grid.rays_per_probe`（烘焙用的 256）**无关**：那是「一次性烘 SH9 要多少条」，
 * 本常数是「逐帧更新探针要多少条」，两者不同形也不互相钳制（数值碰巧都是 256）。
 */
export inline constexpr int32_t kRaysPerProbe = 256;

/**
 * 其中**固定方向**的条数（其余 `kRaysPerProbe − kFixedRays` 条每帧旋转）。
 * 参考实现把射线分成 fixed/rotating 两半，是为了让 relocation/classification 能只按固定那半
 * 重估探针质量。本刀不做 relocation，但**先按这个形状取方向**（docs/ddgi_plan.md §2），
 * 换参数时不至于整套方向重来。
 */
export inline constexpr int32_t kFixedRays = 32;

/**
 * 辐照度累加**从第几根射线开始**（= 跳过固定方向那一段）。
 *
 * 固定方向逐帧恒定，若参与余弦累加就把探针**钉死**在固定那半的采样上，每帧旋转就白做了
 * （旋转的全部意义是让误差随帧 decorrelate，好让 hysteresis 收敛到无偏值）。
 * 与参考实现 `probeRelocationEnabled || probeClassificationEnabled` 时的 `rayIndex` 起点同形。
 * 🔴 距离累加**不**跳过（`ddgi_blend_distance` 从 0 开始）：距离图要的是「这个方向多近有东西」，
 * 固定方向在那件事上没有偏置。两条起点不同，故各是一个具名常量而不是一个数被两处吃。
 */
export inline constexpr int32_t kIrradianceBlendStartRay = kFixedRays;

// ─── ①′ 调参常量（M1-B 起有消费者；数值出处就是这里，shader 侧一个都不写死）──────────
//
// 与参考实现 `DDGIVolumeDesc` 的默认值逐条对照（**同名同值**，抄的是数值不是代码）：
// hysteresis 0.97 / irradianceThreshold 0.25 / brightnessThreshold 0.10 /
// distanceExponent 50 / normalBias 0.1 / viewBias(=本项目的 surfaceBias) 0.1。
// 刻意**不**做成配置键：M1-B 的验收是「与 sh9 臂能量同量级 + 静止稳定」，调参没有判据支撑
// 就开旋钮 = 让下一次读数有四个可以自由移动的自由度。要调参先补判据（→ docs/ddgi_plan.md §7 M2）。

/// 历史权重（越大越信历史）。0.97 = 参考实现默认，等效时间窗 ~33 帧。
export inline constexpr float kHysteresis = 0.97f;
/// 「大变化」阈值：`max(oldE − newE)`（**编码域**，见 `kIrradianceEncodingGamma`）超过它就把
/// hysteresis 拉低，让探针快速跟上新光照。0.25 = 参考实现默认，但它是在编码域里调的
/// —— 本项目图集存线性值，比较必须先过 `thresholdDomain` 才配得上这个数
/// （现场读数与机理 → docs/ddgi_plan.md §8.11）。
export inline constexpr float kIrradianceThreshold = 0.25f;
/// hysteresis 在大变化时的下降量（参考实现同值 0.75）。
export inline constexpr float kHysteresisDrop = 0.75f;
/// 「亮度突变」阈值：Rec.709 亮度差（**编码域**，同上）超过它就把单帧步长削成 `kDeltaScale`
/// （防 firefly 点亮整枚探针）。
export inline constexpr float kBrightnessThreshold = 0.10f;
/// 亮度突变时的步长缩放。
export inline constexpr float kDeltaScale = 0.25f;
/// 🔴 **阈值比较域**的 gamma 指数（参考实现 `DDGIVolume::probeIrradianceEncodingGamma` 默认 5）。
///
/// 它定义的是 `ddgi_blend_irradiance.comp.slang::thresholdDomain` 那一步：
/// `编码值 = pow(线性 E, 1/本值)`。上面两枚阈值（0.25 / 0.10）都是**绝对量纲**的常数，
/// 参考实现是在 `[0,1]` 的编码域里调它们的，而 `docs/ddgi_plan.md §1` 把存储改成了线性
/// RGBA16F ⟹ 比较若留在线性域，同一个数的含义就变了。
/// ⚠ **别把它读成"阶梯跨级的解"**：搬完之后静止场景那套每十几帧 +0.7~1.0 LSB 的跨级
/// 只是被推迟一帧、幅度一位没降（逐帧对照与两条被排除的假设 → docs/ddgi_plan.md §8.11）。
/// 这一处改的是**与参考实现的比较语义对齐**，不是性能/收敛修复。
///
/// ⚠ 本值**只**管比较，不管存储：图集里存的仍是线性 E，消费者不做配对解码（那是 §1 差异表
/// 第 1 条，与「参考实现存编码值 + 消费者 `pow(x, gamma·0.5)` 再平方」是两处刻意差别）。
/// 所以改本值 = 改两枚阈值的含义，**不会**改任何一侧的字节解释。
export inline constexpr float kIrradianceEncodingGamma = 5.0f;
/// 距离权重的指数。50 次方将余弦权重压成约 8° 的方向锥，接近「该方向锥内的 min 滤波」。
export inline constexpr float kDistanceExponent = 50.0f;
/// 距离截断系数：`maxRayDistance = |spacing|₂ × 本值`。1.5 = 参考实现同值；
/// 它同时是 miss 哨兵（1e27）的吸收器——没有它，一根朝天射线会把该方向的 mean 拉到 1e27。
export inline constexpr float kDistanceTruncationScale = 1.5f;
/// 采样时沿法向的偏移（避免可见性判据在贴面处抖动）。参考实现 `probeNormalBias` 同值。
export inline constexpr float kNormalBias = 10.0f;   // 世界 ×100 后保留旧物理值（旧 0.1 单位 = 10 m；DDGI 出厂关）
/// 采样时沿「相机→表面」方向的偏移（同上，治的是自遮挡）。参考实现 `probeViewBias` 同值。
export inline constexpr float kSurfaceBias = 10.0f;  // 同上（旧 0.1 单位 = 10 m）
/// 探针旋转的**固定种子**。判据是「不读时钟」：同一次构建、同一帧号必须给出同一个四元数，
/// 否则 `just regress` 的逐位口径当场失效。换种子 = 换一整套噪声图案，画质不变。
export inline constexpr uint32_t kRayRotationSeed = 0x9E3779B9u;

// ─── ①″ M1-C 命中着色的三枚常数（直接光 + 递归；数值出处在这里，shader 侧不写死）──────────
//
// 与上面那组的分工只有一条：**这三枚服务的是「命中点怎么着色」而不是「探针怎么摆/图集怎么读」**。
// 刻意不做成配置键（与 M1-B 同一条裁决）：本刀的验收是「直接光确实进了探针」，没有支撑
// 这三枚数值的判据，开旋钮 = 让下一次读数多三个可以自由移动的自由度（→ docs/ddgi_plan.md §7 M2）。

/**
 * 阴影射线起点沿命中面法向的抬升（米）。
 *
 * 两头都不能靠：太小 ⟹ 命中点**就在**几何表面上，射线打到自己（自阴影条纹，acne）；
 * 太大 ⟹ 薄几何（桌面、栏杆、树叶冠）不再挡光（peter-panning，阴影漏）。
 * 取 **1.0 m = 主射线自交地板 `kShadowRayTMin`（0.1 m）的 10 倍**——「显著大于地板」保证抬得开。
 * 🔴 **尺度裁决 = 米，值 = 旧世界物理值的 ×100**（2026-11-17 世界归一到米，
 *    `docs/world_units_plan.md` §6.3）。旧 1:100 微缩世界里 `0.01 单位` 的实际长度就是 **1 m**，
 *    与当时 10 cm 的 tMin 恰好 10×；归一后若把本值留 0.01 m，它会**小于** tMin（0.1 m）⟹
 *    抬升被 tMin 完全吞掉，这一枚变成死参数（原本的关系不成立）。
 *    ⚠ DDGI 不在出厂路径（`gi_source = "sh9"`），本批没有 ddgi 判据臂；这次改的是**关系**
 *      （bias > tMin 的 10×），不是画质调参。接 ddgi 时按米制重标，判据 = 探针命中点的
 *      自阴影条纹（acne）与薄几何漏光。
 * 🔴 它与采样面的 `kNormalBias`（0.1）**不是同一个数、也不该是**：那枚治的是「成片像素贴面
 * 自遮挡」，本枚治的是「射线贴面自交」，两者量纲相同但病因不同（复用一枚 = 改一个病动另一个）。
 */
export inline constexpr float kShadowNormalBias = 1.0f;

/** 阴影射线的自交地板（与烘焙 `kGridTMin`、实时链 `kTraceTMin` 同一个 **10 cm** 口径）。
 *  🔴 尺度裁决 = **米，0.1 m**（旧 1:100 微缩世界里 0.001 单位的实际物理长度就是 10 cm；
 *  归一后按 1 mm 留 0.001 实测自交、GI 细节 −76% ⟹ 必须按物理值恢复）。判定全文与
 *  「为什么这族地板不改成 sceneRadius 比例」→ `rgl/shaders/rtgi_probe.comp.slang::kProbeTMin`
 *  （本族 10 枚 tMin 的权威位）。 */
export inline constexpr float kShadowRayTMin = 0.1f;

/**
 * 递归项的反照率能量上限（逐通道夹）。参考实现 `RtgiShading` 对探针入射反照率夹的就是 0.9。
 *
 * 为什么必须有它：递归是 `L += albedo/π · E_prev`，而 `E_prev` 本身又是上一帧同一式的结果。
 * `albedo = 1` 时每一帧的能量**不衰减**（Lambert 的半球积分恰好守恒），数值误差只进不出
 * ⟹ 图集单调爬升。夹到 0.9 = 每弹一次损失 10%，能量守恒变成收敛的压缩映射。
 * 出厂 bistro 的 baseColor 全白（债-169）⟹ 本场景**每一枚探针都吃这个夹**，不是边缘情况。
 */
export inline constexpr float kAlbedoEnergyCap = 0.9f;


/**
 * 探针总数上限。判据是**内存**而不是画质：射线数据 = `probeCount · kRaysPerProbe · 16B`，
 * 到 2^18 枚就是 256 MiB——那时该做的是拆体积/滚动体积（M4），不是把上限抬高。
 * 出厂 16×8×16 = 2048 枚，离上限两个数量级；本条只挡「res 写成 128³」这类配置事故。
 */
export inline constexpr int64_t kMaxProbeCount = 1 << 18;

// border 与 interior 的关系：等式错了 = 采样读到隔壁探针（无声），故编译期钉死。
static_assert(kIrradianceTexels - kIrradianceInterior == 2,
              "辐照度 tile 与 interior 之差必须是四边各 1 texel 的 border");
static_assert(kDistanceTexels - kDistanceInterior == 2,
              "距离 tile 与 interior 之差必须是四边各 1 texel 的 border");
static_assert(kFixedRays <= kRaysPerProbe, "固定方向不可能多于每探针射线总数");
// 比较域指数必须是**有限正数**：它是 `1/gamma` 的分母，0 会让 shader 里 `pow(E, inf)` 恒
// 0/NaN（两枚阈值静默失效），负数会把大小关系整个反过来。两者都不进 VVL、画面只是"GI 不对"。
static_assert(kIrradianceEncodingGamma > 0.0f && kIrradianceEncodingGamma < 1e30f,
	"kIrradianceEncodingGamma 必须是有限正数（thresholdDomain 的分母）");

// ─── ② 体积描述（从 rtgi.grid 推出，CPU 侧唯一一份）─────────────────────────

/**
 * 一枚 DDGI 体积的全部尺寸事实（**值类型**，无生命周期、无资源句柄）。
 *
 * 出厂 16×8×16 + `configs/runtime.lua` 的实测 AABB 下的期望值全部由
 * `tests/test_ddgi_volume.cppm` 钉住（含「两类图集尺寸 = 解析期望」那条——docs/ddgi_plan.md §3
 * 表里距离图集的宽度那一格写的是 128，按本铺法应为 `countsZ · 16 = 256`，见
 * `makeDdgiVolumeDesc` 的头注；测试吃公式不吃文档抄数）。
 */
export struct DdgiVolumeDesc {
	glm::dvec3 origin{0.0};   ///< 体积中心 = AABB 中心（渲染相对空间，与 rtgi 网格同一份原点口径）
	glm::dvec3 spacing{0.0};  ///< 相邻探针间距 = (aabbMax − aabbMin) / (res − 1)（**含两端点**）
	glm::ivec3 counts{0};     ///< 三个方向的探针计数（= rtgi.grid.res，每维 ≥ 2）
	int64_t probeCount = 0;   ///< = counts.x · counts.y · counts.z
	glm::ivec2 irradianceAtlas{0};  ///< 辐照度图集尺寸（texel）= (countsZ·8, countsX·countsY·8)
	glm::ivec2 distanceAtlas{0};    ///< 距离图集尺寸（texel）= (countsZ·16, countsX·countsY·16)
	int64_t rayDataCount = 0;       ///< 射线数据条数 = probeCount · kRaysPerProbe（每条一个 float4）
};

/**
 * 单张 2D 图集的尺寸（texel）。铺法定义在 `shaders/ddgi_volume.slang` 文件头，逐字同一条：
 * **U 轴 = 探针 z**（列）、**V 轴 = 探针 x**（行）且**探针 y 沿 V 轴分带堆叠**。
 *
 * @param counts 网格计数
 * @param numTexels tile 边长（`kIrradianceTexels` 或 `kDistanceTexels`）
 * @return 图集宽高（宽 = countsZ·numTexels，高 = countsX·countsY·numTexels）
 */
export inline glm::ivec2 ddgiAtlasTexels(const glm::ivec3& counts, int32_t numTexels) {
	return glm::ivec2{counts.z * numTexels, counts.x * counts.y * numTexels};
}

/**
 * 由 `rtgi.grid` 的三份参数造出体积描述，**非法输入即抛**。
 *
 * 参数源只有 `rtgi.grid`（docs/ddgi_plan.md §2：不新增网格参数）。`origin`/`spacing` 的口径与
 * 现有烘焙/闭式侧**同一份事实**：`origin` = AABB 中心、`spacing` = 跨度 /(res−1)（含两端点，
 * 对偶 = `rtgi_bake.cppm::gridProbePosition` 的 `t = i/(n−1)`），🔴 不许再算第二份。
 *
 * ## 三条校验各自挡什么（消息点名到具体哪一项，不写「参数非法」这种读不出根因的话）
 *  · `res` 每维 ≥ 2 —— 一维只有 1 枚探针时 `spacing` 要除以 0；三线性也退化（`counts−2 < 0`）。
 *  · `aabbMax > aabbMin` 逐分量 —— 反向的盒子会算出负 spacing，探针阵**镜像**而画面照样有 GI。
 *  · `probeCount ≤ kMaxProbeCount` —— 见该常量的判据（内存事故在启动期出声，不在分配期炸）。
 *
 * ⚠ docs/ddgi_plan.md §3 的资源表把距离图集写成 `128×2048`，按本铺法应为
 * `countsZ·16 × countsX·countsY·16 = 256×2048`（表里那一格沿用了辐照度行的 128）。本函数是
 * 公式的实现处，**以公式为准**；差异已随 M1-A 交付上报，不在此悄悄改文档。
 *
 * @throw std::invalid_argument 三条校验任一不过（消息含键名 `rtgi.grid.*` 与出错的那个值）
 */
export inline DdgiVolumeDesc makeDdgiVolumeDesc(const glm::dvec3& aabbMin, const glm::dvec3& aabbMax,
	const glm::ivec3& res) {
	const char* kAxis[] = {"x", "y", "z"};
	for (int i = 0; i < 3; ++i) {
		if (res[i] < 2)
			throw std::invalid_argument(fmt::format(
				"ddgi volume: rtgi.grid.res.{} = {} 非法（每维至少 2 枚探针：spacing 要除以 res−1，"
				"三线性还要 counts−2 ≥ 0）",
				kAxis[i], res[i]));
		if (!(aabbMax[i] > aabbMin[i]))
			throw std::invalid_argument(fmt::format(
				"ddgi volume: rtgi.grid.aabb_max.{} = {} 必须严格大于 aabb_min.{} = {}"
				"（反向或退化的盒子会算出非正 spacing ⟹ 探针阵镜像，而画面照样有 GI）",
				kAxis[i], aabbMax[i], kAxis[i], aabbMin[i]));
	}
	DdgiVolumeDesc d;
	d.counts = res;
	d.probeCount = static_cast<int64_t>(res.x) * static_cast<int64_t>(res.y) * static_cast<int64_t>(res.z);
	if (d.probeCount > kMaxProbeCount)
		throw std::invalid_argument(fmt::format(
			"ddgi volume: 探针总数 {} 超上限 {}（res = {}×{}×{}）——这个量级的射线数据要 "
			"{:.1f} MiB，该拆体积/滚动体积（M4）而不是抬上限",
			d.probeCount, kMaxProbeCount, res.x, res.y, res.z,
			static_cast<double>(d.probeCount) * kRaysPerProbe * 16.0 / (1024.0 * 1024.0)));

	d.origin = (aabbMin + aabbMax) * 0.5;
	const glm::dvec3 extent = aabbMax - aabbMin;
	const glm::dvec3 divisors(static_cast<double>(res.x - 1), static_cast<double>(res.y - 1),
		static_cast<double>(res.z - 1));
	d.spacing = extent / divisors;
	d.irradianceAtlas = ddgiAtlasTexels(d.counts, kIrradianceTexels);
	d.distanceAtlas = ddgiAtlasTexels(d.counts, kDistanceTexels);
	d.rayDataCount = d.probeCount * kRaysPerProbe;
	return d;
}

// ─── ③ 着色器纯函数的 CPU 对账伙伴（逐式同形，期望值出处见各条 tests）────────

/**
 * 网格坐标 → 世界位置。对偶 = `ddgi_volume.slang::ddgiProbeWorldPos`（逐字同式）。
 *
 * double 域：本函数是**布局事实**（探针在哪），不是逐帧着色算术，故与 `rtgi_bake::gridProbePosition`
 * 同用 double；着色器那份吃 float 是消费侧收窄，不参与任何对账锚。
 * @param d 体积描述
 * @param coord 网格坐标（合法域 `[0, counts−1]`；不钳制，越界由调用方出声）
 */
export inline glm::dvec3 ddgiProbeWorldPos(const DdgiVolumeDesc& d, const glm::ivec3& coord) {
	const glm::dvec3 f(static_cast<double>(coord.x), static_cast<double>(coord.y),
		static_cast<double>(coord.z));
	const glm::dvec3 c(static_cast<double>(d.counts.x), static_cast<double>(d.counts.y),
		static_cast<double>(d.counts.z));
	return f * d.spacing - d.spacing * (c - glm::dvec3(1.0)) * 0.5 + d.origin;
}

/**
 * 网格坐标 → 单张 2D 图集里 tile 的左上角（texel）。
 * 对偶 = `ddgi_volume.slang::ddgiProbeTileOrigin`（逐字同式：U = z 列、V = x 行 + y 带偏移）。
 */
export inline glm::ivec2 ddgiProbeTileOrigin(const glm::ivec3& coord, int32_t numTexels,
	int32_t countsX) {
	return glm::ivec2{coord.z, coord.x + coord.y * countsX} * numTexels;
}

/**
 * 方向 → 八面体坐标 `[-1,1]²`。对偶 = `ddgi_octahedral.slang::ddgiOctEncode`（逐字同式）。
 *
 * 公式来源 = JCGT 2019 论文与参考实现 `ProbeOctahedral.hlsl`（规格，非移植）：L1 归一化 +
 * `z < 0` 半锥折叠，折叠乘子用 **SignNotZero**（0 记正号）——写成 `sign(0)=0` 会把赤道与
 * `-z` 轴上的方向折到对侧（`scene.slang::octDecode` 那条 2026-09-15 勘误记的就是同一种错）。
 * @param dir 待编码方向（不必归一化：L1 归一化对正缩放不变）
 */
export inline glm::vec2 ddgiOctEncode(const glm::vec3& dir) {
	const float l1 = std::abs(dir.x) + std::abs(dir.y) + std::abs(dir.z);
	// 🔴 花括号是必需的，不是风格：`glm::vec2 uv(a, b) * k;` 会被解析成**声明** `uv(a)` 再乘
	// （most vexing parse），clang 报 "expected ';' at end of declaration"（本行实测踩过一次）。
	glm::vec2 uv{glm::vec2(dir.x, dir.y) * (1.0f / l1)};
	if (dir.z < 0.0f)
		uv = glm::vec2(1.0f - std::abs(uv.y), 1.0f - std::abs(uv.x))
		   * glm::vec2(uv.x >= 0.0f ? 1.0f : -1.0f, uv.y >= 0.0f ? 1.0f : -1.0f);
	return uv;
}

/**
 * 八面体坐标 → 单位方向。对偶 = `ddgi_octahedral.slang::ddgiOctDecode`（逐字同式）。
 *
 * ⚠ 与 `scene.slang::octDecode`（G-buffer 法向那份）**同形但不同契约**——两份都在，且各自的
 * 消费者不同（那一份的码面口径由四枚截图锚钉，这一份由 tile 铺法钉）。着色器侧刻意给本函数
 * 加 `ddgi` 前缀：同时 import 两份再调裸名 `octDecode` 会被 slang 判 `ambiguous call`（实测）。
 */
export inline glm::vec3 ddgiOctDecode(const glm::vec2& c) {
	glm::vec3 dir(c.x, c.y, 1.0f - std::abs(c.x) - std::abs(c.y));
	if (dir.z < 0.0f) {
		const float sx = dir.x >= 0.0f ? 1.0f : -1.0f;
		const float sy = dir.y >= 0.0f ? 1.0f : -1.0f;
		dir = glm::vec3((1.0f - std::abs(dir.y)) * sx, (1.0f - std::abs(dir.x)) * sy, dir.z);
	}
	return glm::normalize(dir);
}

/**
 * tile 内 texel 下标 → 八面体坐标 `[-1,1)`（texel **中心**）。
 * 对偶 = `ddgi_octahedral.slang::ddgiOctTileUv`（逐字同式，含「两轴各取模 numTexels」——
 * blend pass 吃的是图集全局下标，取模即 tile 内下标）。
 */
export inline glm::vec2 ddgiOctTileUv(const glm::ivec2& texel, int32_t numTexels) {
	const glm::vec2 local(static_cast<float>(texel.x % numTexels) + 0.5f,
		static_cast<float>(texel.y % numTexels) + 0.5f);
	return local / static_cast<float>(numTexels) * 2.0f - glm::vec2(1.0f);
}

/**
 * 网格坐标 + 八面体坐标 → 图集 UV。对偶 = `ddgi_volume.slang::ddgiProbeUv`（逐字同式）。
 *
 * 八面体 `[-1,1]` 映射到的是 **interior** 的跨度（`interiorTexels`），不是整张 tile——写成
 * `numTexels` 会把 border 当数据区，相邻探针的 tile 互相污染，而画面只是「稍微糊一点」。
 * 这条区分由 `tests/test_ddgi_volume.cppm` 的「采样点永不跨进隔壁 tile」钉住。
 */
export inline glm::vec2 ddgiProbeUv(const glm::ivec3& coord, const glm::vec2& octant,
	int32_t numTexels, int32_t interiorTexels, int32_t countsX, int32_t countsY, int32_t countsZ) {
	const float tile = static_cast<float>(numTexels);
	const glm::ivec2 o = ddgiProbeTileOrigin(coord, numTexels, countsX);
	const glm::vec2 uv(static_cast<float>(o.x), static_cast<float>(o.y));
	const glm::vec2 centered = uv + 0.5f * tile + octant * (0.5f * static_cast<float>(interiorTexels));
	return centered / glm::vec2(tile * static_cast<float>(countsZ),
		tile * static_cast<float>(countsX) * static_cast<float>(countsY));
}

/**
 * 世界位置 → 三线性插值的左下角探针坐标 + 权重。
 * 对偶 = `ddgi_volume.slang::ddgiBaseProbeCoords`（逐字同式，含「base 钳到 `[0, counts−2]`、
 * alpha 钳到 `[0,1]`」——参考实现钳到 `counts−1`，那会让 `base+1` 越到下一带的第一枚探针）。
 */
export inline glm::ivec3 ddgiBaseProbeCoords(const DdgiVolumeDesc& d, const glm::dvec3& worldPos,
	glm::dvec3& alpha) {
	const glm::dvec3 grid = (worldPos - d.origin) / d.spacing
		+ glm::dvec3(static_cast<double>(d.counts.x - 1), static_cast<double>(d.counts.y - 1),
			   static_cast<double>(d.counts.z - 1)) * 0.5;
	const glm::ivec3 floored(static_cast<int32_t>(std::floor(grid.x)),
		static_cast<int32_t>(std::floor(grid.y)), static_cast<int32_t>(std::floor(grid.z)));
	// 🔴 与 shader 侧同一条：base 钳到 counts−2（不是参考实现的 counts−1），alpha 跟着饱和
	const glm::ivec3 hi(d.counts.x - 2, d.counts.y - 2, d.counts.z - 2);
	const glm::ivec3 base = glm::max(glm::min(floored, hi), glm::ivec3(0));
	const glm::dvec3 b(static_cast<double>(base.x), static_cast<double>(base.y),
		static_cast<double>(base.z));
	alpha = glm::min(glm::max(grid - b, glm::dvec3(0.0)), glm::dvec3(1.0));
	return base;
}

/**
 * tile 内 texel 下标 → border 的取源 texel。对偶 = `ddgi_volume.slang::ddgiBorderSourceTexel`
 * （逐字同式；**为什么是对边镜像**（八面体正方形自粘）的权威理由写在那份 shader 文件的函数头上，
 * 此处不重述——两处各写一遍理由，改理由时就只会改一处）。
 * @return interior texel 下标；本 texel 不是 border 时返回 (-1,-1)
 */
export inline glm::ivec2 ddgiBorderSourceTexel(const glm::ivec2& localTexel, int32_t numTexels,
	int32_t interiorTexels) {
	const int32_t last = numTexels - 1;
	const bool edgeX = localTexel.x == 0 || localTexel.x == last;
	const bool edgeY = localTexel.y == 0 || localTexel.y == last;
	if (!edgeX && !edgeY)
		return glm::ivec2(-1, -1);
	if (edgeX && edgeY)
		return glm::ivec2(localTexel.x > 0 ? 1 : interiorTexels,
			localTexel.y > 0 ? 1 : interiorTexels);
	if (!edgeX)
		return glm::ivec2(last - localTexel.x, localTexel.y > 0 ? interiorTexels : 1);
	return glm::ivec2(localTexel.x > 0 ? interiorTexels : 1, last - localTexel.y);
}

/**
 * 辐照度存储值 / 返回值的合法性兜底。对偶 = `ddgi_volume.slang::ddgiSanitizeIrradiance`
 * （逐字同式；**为什么两步不能合并成 `max(E, 0)`** 的权威理由写在那份 shader 文件的函数头上，
 * 此处不重述）。债-189。
 *
 * ## 这份 CPU 镜像覆盖到哪、覆盖不到哪（🔴 别把它读成「GPU 侧也被测了」）
 *
 * 被测的是**这条式子本身的性质**（非负、有限、幂等、正数不动），判据 =
 * `tests/test_ddgi_volume.cppm`。GPU 那份是手写孪生，`just test` **碰不到它**——
 * 孪生漂移（改了 shader 没改这里，或反之）本模块测不出来，这是 `ddgi_volume.cppm` 里
 * 所有 ③ 段孪生函数共有的已知缺口（同文件头那条「对账伙伴」纪律）。
 * 🔴 GPU 侧的替代判据**不是**「数 E 的负值个数」——8-bit 回读看不到符号，而把返回值改画成
 * 掩码的探针实测不成立（它的「好」值并没有把画面刷黑，报出的百分比不是符号占比，已撤回）。
 * 用的判据是**贡献方向**：DDGI 臂帧 64 均值必须 > 「把 DDGI 采样强制归零」的参照 67.1083。
 * 配方与全部读数 → `docs/ddgi_plan.md` §8.13。
 * @param linearE 线性域辐照度（可为任意位模式，含 NaN/Inf）
 * @return 逐分量：非有限 → 0，负 → 0，其余原值
 */
export inline glm::vec3 ddgiSanitizeIrradiance(const glm::vec3& linearE) {
	const glm::vec3 finite = glm::vec3(
		std::isfinite(linearE.x) ? linearE.x : 0.0f,
		std::isfinite(linearE.y) ? linearE.y : 0.0f,
		std::isfinite(linearE.z) ? linearE.z : 0.0f);
	return glm::max(finite, glm::vec3(0.0f));
}

// ─── ④ 探针线性号（trace 的 dispatch 轴 / blend 的 tile 定位 / 探针数据 buffer 共用）────
//
// 🔴 三条 pass 与探针数据 buffer 吃的是**同一个**线性号，而它必须与图集的 tile 铺法同轴：
// 铺法是「U = z 列、V = x 行 + y 带偏移」⟹ 线性号 = 行号 + 列号 × 一带的行数。
// 两条函数互逆由 `tests/test_ddgi_volume.cppm` 在**非对称**网格上逐枚验（对称网格验不出转置，
// 与 `ddgiAtlasTexels` 那条同一个道理）。

/** 网格坐标 → 探针线性号。对偶 = `ddgi_sample.slang::ddgiSampleProbeIndex`（逐字同式）。 */
export inline int64_t ddgiProbeIndex(const glm::ivec3& coord, const glm::ivec3& counts) {
	return static_cast<int64_t>(coord.x) + static_cast<int64_t>(coord.y) * counts.x
		+ static_cast<int64_t>(coord.z) * static_cast<int64_t>(counts.x) * counts.y;
}

/**
 * 探针线性号 → 网格坐标（`ddgiProbeIndex` 的逆）。
 * 对偶 = `ddgi_trace.comp.slang` 里从 `tid.y` 反解坐标那三行（逐字同式）。
 */
export inline glm::ivec3 ddgiProbeCoord(int64_t index, const glm::ivec3& counts) {
	const int64_t band = static_cast<int64_t>(counts.x) * counts.y;
	const glm::ivec3 coord(static_cast<int32_t>(index % counts.x),
		static_cast<int32_t>((index / counts.x) % counts.y),
		static_cast<int32_t>(index / band));
	return coord;
}

/**
 * 射线数据的**存储图**尺寸（texel）。
 *
 * 🔴 这里是 M1-B 对 docs/ddgi_plan.md §3 那张表的一处**容器**偏离（元素契约不变）：表里写的是
 * `StructuredBuffer<float4>`，落地是 `rgba32_sfloat` 的 2D storage image，宽 = 每探针射线数、
 * 高 = 探针数。原因不是省事：渲染图对 compute pass 的预检有一条硬规则
 * （`precheckComputeOutputs`：「图里的 compute pass 必须至少写一张图，纯 buffer 生产属图外工作」），
 * 而 `ddgi_trace` 的唯一产物就是射线数据——它要进图（任务书红线：三条 pass 都在图里、要逐 pass
 * 计时），容器就必须是图属图像。元素语义逐字不变（float4：rgb = L、a = hitT、miss = 1e27），
 * 字节数也不变（16B/元素，出厂 2 MiB）。
 */
export inline glm::ivec2 ddgiRayDataTexels(const DdgiVolumeDesc& d) {
	return glm::ivec2{kRaysPerProbe, static_cast<int32_t>(d.probeCount)};
}

/**
 * 距离累加的截断上限 = `|spacing|₂ × kDistanceTruncationScale`。
 * 对偶 = `ddgi_blend_distance.comp.slang` 的 `push.maxRayDistance`（走 push，shader 里不写死）。
 * 它同时是 miss 哨兵（1e27）的吸收器，所以必须是**有限**值——spacing 非正时它就是 0，
 * 那条由 `makeDdgiVolumeDesc` 的「aabbMax 严格大于 aabbMin」挡在前面。
 */
export inline double ddgiMaxRayDistance(const DdgiVolumeDesc& d) {
	return glm::length(d.spacing) * static_cast<double>(kDistanceTruncationScale);
}

/**
 * **定向光**阴影射线的远界 = 体积 AABB 的**体对角线**（M1-C）。
 *
 * 为什么是这个数（任务书点名「别写 1e27 这种」）：
 *  · 定向光没有"到灯的距离"可给，远界只能由**场景尺度**推；
 *  · 体对角线是「盒内任意两点距离」的上界 ⟹ 盒内命中点朝任意方向都能追到盒边界之外，
 *    不会出现「该挡的没挡」是因为射线在半路就停了；
 *  · 拿哨兵（1e27）当远界是**另一种错**：`TMax` 与 `TMin` 同域，1e27 会让驱动的
 *    包围盒遍历退化（`tMax−tMin` 参与层级剔除的数值比较），而实时链那条已经为这个
 *    占位值记过一笔债（`rtgi_realtime_impl.cppm` 的「大场景漏近处几何、小场景白遍历」）。
 *
 * ⚠ **已知不彻底**：命中点不一定在盒内（屋顶之上、地面之下），那种点到灯的距离可以超过
 * 本值 ⟹ 该挡的光没挡，表现为「阴影比应有位置短一截」。彻底的做法是按场景包围半径给
 * （`SceneBounds.radius`），与 `kDdgiTraceTMaxPlaceholder` 那条债同源，M2 一起定。
 * 出厂网格（±1.1626 × y∈[−0.1,1.1626]）下本值 = **3.523**，而场景世界半径 1.1626
 * ⟹ 盒内任意两点的真实距离 ≤ 2.325 < 3.523，出厂档是**够的**。
 * @param d 体积描述
 * @return 体对角线长度（`|extent|₂`，extent = spacing·(counts−1)）
 */
export inline double ddgiShadowRayTMaxDir(const DdgiVolumeDesc& d) {
	const glm::dvec3 fcounts(static_cast<double>(d.counts.x), static_cast<double>(d.counts.y),
		static_cast<double>(d.counts.z));
	const glm::dvec3 extent = d.spacing * (fcounts - glm::dvec3(1.0));
	return glm::length(extent);
}

/**
 * Spherical Fibonacci 球面均匀方向。对偶 = `ddgi_rays.slang::ddgiSphericalFibonacci`（逐字同式）。
 * double 域：本函数只用于**单测**钉分布性质（单位长、极角覆盖、不重复），产品路径吃的是 shader
 * 那份 float。两侧同式不同精度是刻意的——把 CPU 的 double 结果当锚去比 GPU 的 float 结果，
 * 量到的会是收窄误差而不是算法差。
 */
export inline glm::dvec3 ddgiSphericalFibonacci(int32_t index, int32_t numSamples) {
	const double b = std::sqrt(5.0) * 0.5 + 0.5 - 1.0;
	const double twoPi = 2.0 * 3.14159265358979323846;
	const double phi = twoPi * std::floor(static_cast<double>(index) * b
		- std::floor(static_cast<double>(index) * b));
	const double cosTheta = 1.0 - (2.0 * static_cast<double>(index) + 1.0)
		/ static_cast<double>(numSamples);
	const double sinTheta = std::sqrt(std::max(0.0, 1.0 - cosTheta * cosTheta));
	return glm::dvec3(std::cos(phi) * sinTheta, std::sin(phi) * sinTheta, cosTheta);
}

/**
 * 帧号 → 本帧的探针射线旋转四元数（`glm::vec4 = (x, y, z, w)`）。
 *
 * 🔴 **确定性契约**（任务书红线「旋转由固定种子 + 帧号生成，不读时钟」）：输入只有
 * `frameIndex` 与 `kRayRotationSeed`，全部整数哈希 + 无状态 ⟹ 同帧号恒同值，两次独立进程
 * 逐位同。这条是 `just regress` 与静止连拍读数能成立的前提；一旦这里读了时钟，DDGI 臂的
 * 每一帧都不再可复现，而现场只是「截图哈希每次都变」。
 * 轴 = 球面均匀点（同一枚 Spherical Fibonacci 的连续参数化），角 = 另一路哈希。
 * 帧号的三个哈希槽用 `f*4 + {1,2,3} + seed` 隔开：`+0` 留给 seed=0 的退化，避免相邻帧之间
 * 出现「上一帧的轴正好是本帧的角」这类跨槽相关（整数哈希本身不保证，隔开是便宜的保守）。
 */
export inline glm::vec4 ddgiRayRotation(uint32_t frameIndex) {
	const auto hash = [](uint32_t x) {
		x ^= x >> 16;
		x *= 0x7feb3525u;
		x ^= x >> 15;
		x *= 0x846ca68bu;
		x ^= x >> 16;
		return x;
	};
	const auto u01 = [](uint32_t h) {
		return static_cast<double>(h) * (1.0 / 4294967296.0);
	};
	const double twoPi = 2.0 * 3.14159265358979323846;
	const uint32_t f = frameIndex * 4u + kRayRotationSeed;
	const double z = 1.0 - 2.0 * u01(hash(f + 1u));
	const double phi = twoPi * u01(hash(f + 2u));
	const double angle = twoPi * u01(hash(f + 3u));
	const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
	const glm::dvec3 axis(r * std::cos(phi), r * std::sin(phi), z);
	const glm::dvec4 q(axis * std::sin(angle * 0.5), std::cos(angle * 0.5));
	const glm::dvec4 n = glm::length(q) > 0.0 ? q / glm::length(q) : glm::dvec4(0.0, 0.0, 0.0, 1.0);
	return glm::vec4(n);
}

/**
 * DDGI 的**启用判据 + 蕴含关系**（装配层用它，配置层判不了——它看不见设备）。
 *
 * 三条判据各挡什么（返回拒绝理由而不是 bool：装配层要**点名**缺哪一条，
 * 「静默回落成 sh9」正是 `rtgi.gi_source` 立 fail-fast 时要消灭的那个形态）：
 *  · `giSource != ddgi` —— 没选 DDGI，本模块整条不装配（**不是**错误，返回 enabled=false 且无理由）；
 *  · `!rtgiEnabled` —— 网格参数（AABB/res）与烘焙持有的 TLAS 都不在场，探针摆在哪都不知道；
 *  · `!tlasPresent` —— `rtgi.enabled=true` 但烘焙没跑成 / TLAS 地址为 0：射线无处可追。
 * 后两条与 `rtgi.realtime` 的蕴含关系同族（判点分工也逐字相同：装饰器只管图形态，
 * 「烘焙在不在场」是装配事实 → `docs/rtgi_realtime_plan.md` §3.1）。
 */
export struct DdgiEnableResult {
	bool enabled = false;     ///< true = 三条判据全过，可以装配
	const char* refusal = ""; ///< 非空 = 被拒的理由（点名缺哪一条）；enabled 为真时恒空
};

/**
 * DDGI 启用判据的实现（契约与三条判据各挡什么 → 上方 `DdgiEnableResult` 的注释块）。
 * @param giSourceIsDdgi 配置选路位（`RuntimeConfig::giSource == GiSource::ddgi`）
 * @param rtgiEnabled    门 `rtgi.enabled`（网格参数与 TLAS 的蕴含前提）
 * @param tlasPresent    烘焙是否给出了 trace 槽（TLAS / 颜色表 / 天空表在场）
 */
export inline DdgiEnableResult ddgiCheckEnabled(bool giSourceIsDdgi, bool rtgiEnabled,
	bool tlasPresent) {
	if (!giSourceIsDdgi)
		return DdgiEnableResult{false, ""};  // 没选它 = 不装配，不是错误（出厂默认走这条）
	if (!rtgiEnabled)
		return DdgiEnableResult{false,
			"rtgi.gi_source = \"ddgi\" 蕴含 rtgi.enabled = true（探针网格的 AABB/分辨率参数与"
			"射线要追的那枚 TLAS 都由 rtgi 烘焙持有，不另建第二份）"};
	if (!tlasPresent)
		return DdgiEnableResult{false,
			"rtgi.gi_source = \"ddgi\" 而 RtgiBake 没给出 trace 槽（TLAS/颜色表/天空表）——"
			"烘焙没跑成或 buildSceneTlas 没跑，射线无处可追"};
	return DdgiEnableResult{true, ""};
}

}  // namespace RGL
