module;
/**
 * test_rt_assembly —— [gpu] RTGI 批 1 刀 1：加速结构装配 + ray query 命中事实（Q1…Q7 的读数）
 *
 * ## 为什么这条测试先于任何引擎 RT 代码存在
 *
 * `docs/rtgi_plan.md` §8 把 ray query 定为三形式统一原语，整个阶梯 1→3→2 全压在这条路上。而仓库
 * 里此前关于它的**全部**证据只有一条：slang 能把它编成 SPIR-V（`tools/rt_probe/`）。至于"这台机器
 * 的驱动 + 这个引擎的 device 形态，能不能真建出加速结构并打到正确的三角形"——**没有任何读数**。
 * `docs/mdi_plan.md` P7 那句"设备能力实测 accelerationStructure / rayQuery 全 true"，本轮查过：
 * 出处是 `vulkaninfo --json` 落盘的快照，**引擎代码里零处查过这两个 bool**。
 *
 * 🔴 能力位为 true 与"装配路径跑得通"是两件事。后者要的是：AS 构建的 scratch / usage 位 / 对齐、
 * 3×4 行主序变换、instanceIndex 语义、背面剔除与绕序的约定——**其中三条属于"错了也可能看着像
 * 对的"**（转置错、下标语义错、绕序反，都可能仍然命中某个三角形，只是不是该命中的那个）。所以
 * 判据不许只断言"命中了"，必须逐条比对 instanceIndex / primitiveIndex / distance / barycentrics。
 *
 * ## 为什么本文件自己建 device（不用夹具那个）
 *
 * 夹具 `testing::gpu::Fixture` 用的是**引擎真** `DeviceContext`，而引擎的特性链没开
 * `accelerationStructure` / `rayQuery`（`features.cppm` 的清单里没有）。按 `rtgi_plan.md` §8 的
 * 红线「门关态不启用 RT 扩展」，引擎侧**也不该**无条件开。于是本测试从夹具的 physical device 上
 * **另建一个带 RT 能力的逻辑 device**：夹具只贡献"选哪张卡"，device 形态由本文件自己声明。
 * ⟹ 引擎侧零改动（交付路径零风险），且顺带把"刀 3 要造的那个 device 长什么样"先写出来验一遍。
 *
 * ## 场景（合成、确定性、零 RNG）
 *
 * 一枚 BLAS = 2 个三角形拼的单位 quad（z = −1 平面，x/y ∈ [−1,1]），顶点用**引擎真实的 48B 交错
 * `ModelVertex`** 布局（position@0，其余字段填而不读）⟹ 顺带量 Q6：BLAS 能不能直吃现有顶点 buffer
 * 而不必为 RT 另建一份 position-only。一枚 TLAS = 该 BLAS 的两个实例：实例 0 恒等，实例 1 =
 * 平移 (3,0,0) + 缩放 2（Q4 的靶）。两实例的 `instanceCustomIndex` 故意写成**与数组下标不同**的
 * 值（Q3 的靶：分不清"下标"与"customIndex"的测试，正好会在这两者上给出不同读数）。
 *
 * ## 期望值的出处（独立第二实现，不共享 shader 的任何东西）
 *
 * CPU 侧自己写一份 Möller–Trumbore（先乘实例变换再求交），与 GPU 命中事实逐条对拍。两侧唯一共享
 * 的量是 `kTMin`（写进 shader 与本文件的具名常数，注释互指）。重心坐标的约定不靠猜：断言的是
 * **「用 (t,u,v) 重建出的世界命中点 == 用射线方程算出的命中点」**——它把"哪个顶点对应哪一维"
 * 的排列错也照样抓出来，而单看 u/v 两个数看不出。
 *
 * ## 变异红线声明（五条，全部**实测**于本机 AMD 8060S / RADV STRIX_HALO / Mesa 26.2.4）
 *
 * 本文件的"被测对象"是**后端装配路径**，夹具（顶点数据 / 变换 / 实例数组 / 参考实现）本身就是被
 * 研究的东西，所以变异打在夹具上是合法的——它验的是"断言抓不抓得住这个量"，不是"引擎对不对"。
 * 每条还原后重跑基线并断言全绿。
 *
 *   A1 实例变换按**列主序**摆（`m[r][c]` 替 `m[c][r]`）  → 🔴 红（2 用例；第一条红的就是**距离**）
 *   A2 BLAS `vertexStride` 48 → 12                    → 🔴 红（**3 用例全红**，位置整体错）
 *   A3 shader 忽略传入的 rayFlags（恒 0）              → 🔴 红（TC2：背面射线仍命中）
 *   A4 TC3 其实没拿掉实例 1（抽走因果激励）            → 🔴 红（TC3：仍有射线报告命中实例 1）
 *   A5 CPU 参考实现不乘实例变换（退化成正面）          → 🔴 红（**辅助函数自己**也有判据）
 *
 * ⚠ A2 的第一版变异直接把步长换成常量，拿到的是 `BUILD FAILED`（`-Werror=unused-parameter`）
 *   而不是判据红。"编译失败"与"判据红"必须分开读——否则一条本该红的变异会被误记成"测试无效"。
 *   改成 `stride - 36u`（值错、参数仍在用）才拿到真读数。skill 里那条「谓词类变异要保留参数使用」
 *   说的就是这个，本轮又踩了一次。
 *
 * **A6 预期不红（登记为已知不覆盖，不是漏跑）**：把 `instanceCustomIndex` 改成与数组下标相同。
 *   实测 Q3 的读数是 **TLAS 数组下标**，所以这条本来就分不开 ⟹ 本文件对 customIndex 的依赖只有
 *   "把它写成 ≠ 下标"这一个方向；反过来"customIndex 会不会影响 instanceIndex"**没被测过**。
 *
 * ## 实测读数（本机；逐问的完整表 → `docs/rtgi批1_加速结构装配.md` §2）
 *
 * - **Q1** 2 三角形的 BLAS：`as=576B`、**`scratch=65848B`**；TLAS 2 实例 `704B` / 1 实例 `448B`。
 *   ⚠ scratch 是**每次构建**要的、不是每 AS 常驻 ⟹ 装配批的显存账要按"构建次数 × 64KB"记，
 *   只记 AS 本体会少一个量级。
 * - **Q2** ray query 在带 RT 能力的 device 上跑得通（10 条射线逐条与闭式一致）。
 * - **Q3** `CommittedInstanceIndex()` = **TLAS 数组下标**（不是 `instanceCustomIndex`）
 *   ⟹ `instanceIndex → objectSlot` 的映射可以直接用实例数组下标，不需要反查表。
 * - **Q4** `VkTransformMatrixKHR` 的摆法 = `matrix[r][c] = m[c][r]`（列主序 → 3×4 行主序转置）。
 *   担保方式不是"看着像对的"：实例 1 带 45° 旋转，于是 (2.7,0) 与 (1.8,1.8) 两条射线**方向相反**
 *   地钉住它——前者摆错会漏命中，后者摆错会多命中。
 * - **Q5** `CULL_BACK` 剔掉的正是 CPU 模型 `dot(cross(e1,e2),dir) > 0` 判出的那一面。
 * - **Q6** BLAS 直吃 48B 交错 stride（`pIndexData = nullptr`）⟹ **不需要为 RT 另建 position-only 池**
 *   （那是债-108 的形态，与 RT 无关，别把它当 RT 的前置）。
 * - **Q-heap** `vkGetAccelerationStructureDeviceAddressKHR` 返回的地址 **256 对齐** ⟹ 刀 2 那条
 *   "AS 设备地址塞进 `pAddressRange` 写进 descriptor heap"的编码形态在本机可用。
 *
 * 🔴 **两条环境事实，价值高于上面所有读数**：
 *
 * 1. `VK_RAY_FLAG_CULL_BACK_FACING_TRIANGLES = 0x10`，而 **`0x1` 是 `FORCE_OPAQUE`**。第一版按
 *    "枚举从 1 开始数"写 0x1，症状是**剔除完全没发生**——几何本来就是 OPAQUE，强制它不改变任何
 *    行为，于是**不报错、不出声，只是该被剔掉的那条背面射线照样命中**。位图常量的值必须从权威处取，
 *    不许按序号推。而本环境的 Vulkan 头文件（vcpkg 357 / 系统 363）**根本不声明 `VkRayFlagsKHR`**
 *    （`grep RAY_FLAG vulkan_core.h` 零命中）⟹ 抄不到也 `#include` 不到。权威值是从 slang 侧实测
 *    出来的：写一个把四个 `RAY_FLAG_*` 常量存进 buffer 的 shader，`spirv-dis` 读操作数 ⟹
 *    `NONE=0 / FORCE_OPAQUE=1 / CULL_FRONT=0x20 / CULL_BACK=0x10`。**别再去头文件里找第二遍。**
 * 2. **KHR 设备级入口不经本仓库链接的 `libvulkan.so` 导出**：`vkCreateAccelerationStructureKHR` /
 *    `vkGetAccelerationStructureBuildSizesKHR` / `vkCmdBuildAccelerationStructuresKHR` /
 *    `vkGetAccelerationStructureDeviceAddressKHR` 全部 `undefined reference`，必须
 *    `vkGetDeviceProcAddr` 取（core 1.2 的 `vkGetBufferDeviceAddress` 倒是导出的，所以引擎里那处
 *    直调没问题）。取到空指针要当场出声，不许留一个空指针进去段错误。
 *
 * 还有一条会咬每个照抄 pipeline 示例的人：AS 构建后的可见性 barrier，dst 阶段**不能**写
 * `RAY_TRACING_SHADER_BIT_KHR`——`VUID-VkMemoryBarrier2-dstStageMask-07946` 要求
 * `rayTracingPipeline` 特性，而本路线只开 ray **query**。ray query 是在**调用它的那个 shader** 里
 * 执行的 ⟹ 正确写法是 `COMPUTE_SHADER` 阶段。
 *
 * ## 已知不覆盖（写出来防"没测"被读成"测过"）
 *
 * - **descriptor heap + shader object 通路**：本文件走**经典 descriptor set**（测试侧例外，同
 *   `test_mip_gen_chain` 的「描述符红线」声明）。引擎真正要用的那条路（AS 描述符写进 heap 槽）由
 *   **刀 2** 覆盖。规范与驱动源码两侧已把编码形态定死（`data.pAddressRange` 装 AS 设备地址、256
 *   对齐；VUID-11454 + RADV `radv_WriteResourceDescriptorsEXT` 的 AS 分支，→
 *   `docs/rtgi批1_加速结构装配.md` §1），但**没跑过就是没跑过**。
 * - **引擎的 device 形态**：本文件自建 device，所以"引擎那堆扩展 + shader object 与 RT 共存"这件事
 *   **不在本判据射程内**（刀 3 的门关态三锚 + 门开冒烟才覆盖它）。
 * - **NV / ANV 驱动**：只在绑定的这台 RADV 上跑。三驱动能力门 clean no-op 是刀 3 的账。
 * - **索引化几何**：BLAS 走 `pIndexData = nullptr` + stride 48（glTF 加载期已去索引展开），
 *   索引路径未测。
 * - **退化三角形**（Q7）：本场景两三角形面积非零，**没有**测零面积输入的行为。要测得换输入
 *   ——注意这与 A6 是两种不同的缺口：Q7 是「没做」，A6 是「做了也不会红」，两者都别被读成
 *   「验过了」。
 */
#include <doctest/doctest.h>
#include <vulkan/vulkan.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import 带进来
#include <string>
#include <vector>

export module test_rt_assembly;

import rlstd;
import rlvk;
import model_types_generated;   // RGL::ModelVertex = 48B 交错布局的单一真相源（自带 static_assert）
import test_device_primitives;  // gpu::Fixture（只借它选卡、拿 physical device）

namespace RGL::testing::rtasm {

namespace {

using testing::gpu::Fixture;

// ── 契约常数（与 tests/shaders/rt_hit.comp.slang 头注释逐字对应）─────────────────
constexpr float kTMin = 0.001f;  ///< 🔴 两侧共享，改一端必须同步另一端
constexpr uint32_t kRayStride = 48;       ///< RayIn = 3×float4
constexpr uint32_t kHitStride = 32;       ///< HitOut = 8×4B 槽位
constexpr uint32_t kCustomIndexTag = 0xAAu;  ///< 与数组下标(0/1)刻意不同 → Q3 的分辨器
/**
 * `VK_RAY_FLAG_CULL_BACK_FACING_TRIANGLES_BIT` 的真值 = **0x10**。
 *
 * 🔴 记一笔踩坑：0x1 是 `FORCE_OPAQUE_BIT`。第一版按"枚举从 1 开始数"写成 0x1，症状是**剔除
 * 完全没发生**（几何本来就是 OPAQUE，所以强制它不改变任何行为）——不报错、不出声，只是那条
 * 该被剔掉的背面射线照样命中。位图常量的值**必须从头文件取，不许按序号推**。
 */
constexpr uint32_t kRayFlagCullBack = 0x00000010u;

/** 仿射变换到世界（glm 禁 vec4 → vec3 隐式收窄，这里显式取前三分量）。 */
inline glm::vec3 xform(const glm::mat4& m, const glm::vec3& p) {
    const glm::vec4 q = m * glm::vec4(p, 1.0f);
    return glm::vec3(q.x, q.y, q.z);
}

/// 单位 quad 在 z = −1 平面，两三角形共 6 顶点（去索引展开，与引擎 glTF 路同形）。
/// 绕序：a(−1,−1) → b(+1,−1) → c(+1,+1) 从 +z 侧看是**逆时针** ⟹ 面向 +z。
const std::array<glm::vec3, 6> kLocalPositions{{
    {-1.0f, -1.0f, -1.0f}, {1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, -1.0f},
    {-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, -1.0f}, {-1.0f, 1.0f, -1.0f},
}};

/// 实例变换（列主序 glm 表达，装配时转成 3×4 行主序）。
struct InstanceSpec {
    glm::mat4 transform;
    uint32_t customIndex;
};

/**
 * 实例 1 = 沿 z 平移 −1 · 缩放 2 · **绕 z 转 45°**。
 *
 * 为什么带旋转：不转的话实例 1 是轴对齐方块，"转置错/漏旋转"这类错**可能仍然命中**（只是命中
 * 另一个位置），Q4 就测不出来。转 45° 之后它变成一个菱形 |x|+|y| ≤ 2√2：
 *   · 射线 (2.7, 0) 在**菱形内**、在**外接方框外** → 摆对了才命中；
 *   · 射线 (1.8, 1.8) 在**菱形外**、在**外接方框内** → 摆错了才会命中。
 * 两条方向相反的判据同时钉住变换，这才是 Q4 该有的形状。
 */
std::vector<InstanceSpec> makeInstances() {
    const auto rot = glm::rotate(glm::mat4(1.0f), glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    const auto scaled = glm::scale(rot, glm::vec3(2.0f));
    const auto moved = glm::translate(scaled, glm::vec3(0.0f, 0.0f, -1.0f));
    return {
        InstanceSpec{glm::mat4(1.0f), kCustomIndexTag + 0u},
        InstanceSpec{moved, kCustomIndexTag + 1u},
    };
}

// ── CPU 闭式参考（Möller–Trumbore，独立实现；不读 shader、不共享样本）────────────
struct CpuHit {
    bool hit = false;
    int instance = -1;
    int primitive = -1;
    float t = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
};

/**
 * 逐实例、逐三角形求交，取最近命中。
 *
 * 背面判定用 `dot(cross(e1,e2), dir) > 0 ⟹ 背面`（几何法向与射线同向 = 从背面打进来）。
 * ⚠ 这条**就是 Q5 要量的东西**，不是先验事实：TC2 用两侧对照把它钉成读数，实测约定回填此处。
 */
CpuHit cpuTrace(const glm::vec3& o, const glm::vec3& dRaw, float tMax,
    const std::vector<InstanceSpec>& insts, bool cullBack) {
    const glm::vec3 d = glm::normalize(dRaw);
    CpuHit best;
    best.t = tMax;
    for (size_t i = 0; i < insts.size(); ++i) {
        const glm::mat4& m = insts[i].transform;
        for (int p = 0; p < 2; ++p) {
            const glm::vec3 v0 = xform(m, kLocalPositions[static_cast<size_t>(p * 3 + 0)]);
            const glm::vec3 v1 = xform(m, kLocalPositions[static_cast<size_t>(p * 3 + 1)]);
            const glm::vec3 v2 = xform(m, kLocalPositions[static_cast<size_t>(p * 3 + 2)]);
            const glm::vec3 e1 = v1 - v0;
            const glm::vec3 e2 = v2 - v0;
            if (cullBack && glm::dot(glm::cross(e1, e2), d) > 0.0f)
                continue;  // 背面
            const glm::vec3 pv = glm::cross(d, e2);
            const float det = glm::dot(e1, pv);
            if (std::abs(det) < 1e-8f)
                continue;  // 平行
            const float invDet = 1.0f / det;
            const glm::vec3 tv = o - v0;
            const float u = glm::dot(tv, pv) * invDet;
            if (u < 0.0f || u > 1.0f)
                continue;
            const glm::vec3 qv = glm::cross(tv, e1);
            const float v = glm::dot(d, qv) * invDet;
            if (v < 0.0f || u + v > 1.0f)
                continue;
            const float t = glm::dot(e2, qv) * invDet;
            if (t < kTMin || t >= best.t)
                continue;
            best = CpuHit{true, static_cast<int>(i), p, t, u, v};
        }
    }
    if (!best.hit)
        best.t = 0.0f;
    return best;
}

// ── 射线集（写死、确定性；每条注明它考什么）─────────────────────────────────────
struct RayCase {
    glm::vec3 origin;
    glm::vec3 dir;
    float tMax;
    const char* what;
};

const std::vector<RayCase>& rays() {
    static const std::vector<RayCase> r{
        {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "正面穿两实例，取最近（实例 0）"},
        {{-0.5f, 0.25f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "偏左上（重心坐标有区分度）"},
        {{0.9f, -0.9f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "近角（u+v 接近 1，考分界）"},
        {{2.7f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "菱形内、外接方框外（摆错→miss）"},
        {{1.8f, 1.8f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "菱形外、外接方框内（摆错→hit）"},
        {{0.0f, 2.7f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "实例 1 另一顶点附近"},
        {{-5.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 100.0f, "打空（两实例之外）"},
        {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 0.5f, "tMax 截在实例 0 之前"},
        {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 100.0f, "侧向打空"},
        {{0.0f, 0.0f, -5.0f}, {0.0f, 0.0f, 1.0f}, 100.0f, "从 −z 侧朝 +z 打（背面）"},
    };
    return r;
}

// ── GPU 侧读回形态（与 shader 头注释的布局契约对应）─────────────────────────────
struct GpuHit {
    float distanceT;
    uint32_t hitKind;
    uint32_t instanceIndex;
    uint32_t geometryIndex;
    uint32_t primitiveIndex;
    float baryU;
    float baryV;
    uint32_t echoFlags;
};
static_assert(sizeof(GpuHit) == kHitStride, "HitOut 布局漂了（shader 头注释是唯一声明点）");

struct GpuRay {
    glm::vec4 originW;   ///< xyz = 起点
    glm::vec4 dirW;      ///< xyz = 方向，w = tMax
    glm::vec4 tMaxFlags; ///< x 的位模式 = rayFlags
};
static_assert(sizeof(GpuRay) == kRayStride, "RayIn 布局漂了（shader 头注释是唯一声明点）");

// ── C API 小工具（AS 相关类型不在 rlvk 导出字典里；引擎先例 = ::vkCmdBlitImage）──
#define RGL_RT_CHECK(expr)                                                                          \
    do {                                                                                             \
        const VkResult _r = static_cast<VkResult>(expr);                                             \
        REQUIRE_MESSAGE(_r == VK_SUCCESS, #expr " → VkResult=" << static_cast<int>(_r));            \
    } while (0)

VkPhysicalDeviceMemoryProperties g_memProps{};

uint32_t findMemoryType(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g_memProps.memoryTypeCount; ++i)
        if ((bits & (1u << i)) != 0u
            && (g_memProps.memoryTypes[i].propertyFlags & want) == want)
            return i;
    REQUIRE_MESSAGE(false, "找不到满足属性的内存类型（device-local / host-visible 之一）");
    return 0;
}

/**
 * RT 相关入口的函数表。
 *
 * 🔴 **不是可选项**：`vkCreateAccelerationStructureKHR` 一类 **KHR 设备级**命令不经本仓库链接的
 * `libvulkan.so` 导出（core 1.2 的 `vkGetBufferDeviceAddress` 导，所以引擎里那处直调没问题）。
 * 取不到 = 扩展没真启起来，当场 REQUIRE 出声——**不许**留一个空指针进去段错误。
 */
struct RtApi {
    PFN_vkCreateAccelerationStructureKHR createAs = nullptr;
    PFN_vkGetAccelerationStructureBuildSizesKHR getBuildSizes = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR cmdBuild = nullptr;
    PFN_vkGetAccelerationStructureDeviceAddressKHR getAsAddress = nullptr;
    PFN_vkDestroyAccelerationStructureKHR destroyAs = nullptr;

    void load(VkDevice dev);
};

void RtApi::load(VkDevice dev) {
    auto get = [dev](const char* name) {
        void* p = reinterpret_cast<void*>(::vkGetDeviceProcAddr(dev, name));
        REQUIRE_MESSAGE(p != nullptr,
            "vkGetDeviceProcAddr(\"" << name << "\") 返回空 ⟹ 扩展没真启用");
        return p;
    };
    createAs = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(
        get("vkCreateAccelerationStructureKHR"));
    getBuildSizes = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(
        get("vkGetAccelerationStructureBuildSizesKHR"));
    cmdBuild = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(
        get("vkCmdBuildAccelerationStructuresKHR"));
    getAsAddress = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
        get("vkGetAccelerationStructureDeviceAddressKHR"));
    destroyAs = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(
        get("vkDestroyAccelerationStructureKHR"));
}

struct RawBuf {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceAddress addr = 0;
};

/**
 * 一个**带 RT 能力**的逻辑 device（夹具只贡献 physical device，理由见文件头）。
 *
 * 既不可拷贝也**不可移动**：析构会释放句柄，两份副本 = 双重释放。所以只作为成员原地构造
 * （`initRtDevice`），绝不经返回值传递——那需要移动语义。
 */
struct RtDevice {
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    RtApi rt;
    std::vector<RawBuf> owned;
    std::vector<VkAccelerationStructureKHR> createdAs;  // 析构时要逐个销毁（VVL 报 leaked）

    RtDevice() = default;
    RtDevice(const RtDevice&) = delete;
    RtDevice& operator=(const RtDevice&) = delete;
    RtDevice(RtDevice&&) = delete;
    RtDevice& operator=(RtDevice&&) = delete;
    ~RtDevice();

    RawBuf makeBuffer(VkDeviceSize bytes, VkBufferUsageFlags usage, bool hostVisible);
    void submit();
};

RtDevice::~RtDevice() {
    if (dev == VK_NULL_HANDLE)
        return;
    for (auto as : createdAs)
        rt.destroyAs(dev, as, nullptr);
    for (auto& b : owned) {
        if (b.mapped != nullptr)
            ::vkUnmapMemory(dev, b.mem);
        if (b.buf != VK_NULL_HANDLE)
            ::vkDestroyBuffer(dev, b.buf, nullptr);
        if (b.mem != VK_NULL_HANDLE)
            ::vkFreeMemory(dev, b.mem, nullptr);
    }
    if (pool != VK_NULL_HANDLE)
        ::vkDestroyCommandPool(dev, pool, nullptr);
    ::vkDestroyDevice(dev, nullptr);
}

RawBuf RtDevice::makeBuffer(VkDeviceSize bytes, VkBufferUsageFlags usage, bool hostVisible) {
    RawBuf b;
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = bytes;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    RGL_RT_CHECK(::vkCreateBuffer(dev, &bi, nullptr, &b.buf));
    VkMemoryRequirements req{};
    ::vkGetBufferMemoryRequirements(dev, b.buf, &req);
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;  // 🔴 取**需求**而非请求值（同 test_device_primitives_impl）
    ai.memoryTypeIndex = findMemoryType(req.memoryTypeBits, hostVisible
            ? static_cast<VkMemoryPropertyFlags>(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
            : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    RGL_RT_CHECK(::vkAllocateMemory(dev, &ai, nullptr, &b.mem));
    RGL_RT_CHECK(::vkBindBufferMemory(dev, b.buf, b.mem, 0));
    if (hostVisible)
        RGL_RT_CHECK(::vkMapMemory(dev, b.mem, 0, bytes, 0, &b.mapped));
    VkBufferDeviceAddressInfo dai{};
    dai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    dai.buffer = b.buf;
    b.addr = ::vkGetBufferDeviceAddress(dev, &dai);
    owned.push_back(b);
    return owned.back();
}

void RtDevice::submit() {
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    RGL_RT_CHECK(::vkQueueSubmit(queue, 1, &si, nullptr));
    RGL_RT_CHECK(::vkQueueWaitIdle(queue));
}

/// 缺能力 = **FAIL 不 SKIP**（gpu 套件纪律：静默跳过 = 假绿）
void requireRtSupport(VkPhysicalDevice phys) {
    static const std::array<const char*, 3> kNeed{
        VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
        VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
    uint32_t n = 0;
    ::vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> props(n);
    ::vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, props.data());
    for (const char* e : kNeed) {
        const bool found = std::any_of(props.begin(), props.end(),
            [&](const VkExtensionProperties& p) { return std::strcmp(p.extensionName, e) == 0; });
        CHECK_MESSAGE(found, "物理设备不 advertise " << e << " ⟹ 本判据无从谈起");
    }
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asf{};
    asf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    VkPhysicalDeviceRayQueryFeaturesKHR rqf{};
    rqf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    asf.pNext = &rqf;
    VkPhysicalDeviceFeatures2 f2{};
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &asf;
    ::vkGetPhysicalDeviceFeatures2(phys, &f2);
    CHECK_MESSAGE(asf.accelerationStructure, "accelerationStructure 特性位为 false");
    CHECK_MESSAGE(rqf.rayQuery, "rayQuery 特性位为 false");
}

void initRtDevice(RtDevice& d, const Fixture& fx) {
    d.phys = *fx.physical();  // raii → 句柄（解引用，不是 static_cast）
    ::vkGetPhysicalDeviceMemoryProperties(d.phys, &g_memProps);
    requireRtSupport(d.phys);

    uint32_t fn = 0;
    ::vkGetPhysicalDeviceQueueFamilyProperties(d.phys, &fn, nullptr);
    std::vector<VkQueueFamilyProperties> fps(fn);
    ::vkGetPhysicalDeviceQueueFamilyProperties(d.phys, &fn, fps.data());
    bool found = false;
    for (uint32_t i = 0; i < fn; ++i)
        if ((fps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0u) {
            d.family = i;
            found = true;
            break;
        }
    REQUIRE_MESSAGE(found, "找不到 graphics 队列族");

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = d.family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    static const char* exts[] = {
        VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
        VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asf{};
    asf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    asf.accelerationStructure = VK_TRUE;
    VkPhysicalDeviceRayQueryFeaturesKHR rqf{};
    rqf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    rqf.rayQuery = VK_TRUE;
    // 下面两条不是 RT 的要求，是**本文件的写法**要求的：BDA（AS 构建输入 / scratch / 实例数组全按
    // 设备地址喂）与 synchronization2（vkCmdPipelineBarrier2）。VVL 实测报
    // VUID-vkGetBufferDeviceAddress-bufferDeviceAddress-03324 与
    // VUID-vkCmdPipelineBarrier2-synchronization2-03848 —— 都是先报错才知道要开。
    VkPhysicalDeviceVulkan12Features vk12{};
    vk12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    vk12.bufferDeviceAddress = VK_TRUE;
    VkPhysicalDeviceVulkan13Features vk13{};
    vk13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    vk13.synchronization2 = VK_TRUE;
    asf.pNext = &rqf;
    rqf.pNext = &vk12;
    vk12.pNext = &vk13;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &asf;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 3;
    dci.ppEnabledExtensionNames = exts;
    RGL_RT_CHECK(::vkCreateDevice(d.phys, &dci, nullptr, &d.dev));

    VkCommandPoolCreateInfo cpi{};

    cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpi.queueFamilyIndex = d.family;
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    RGL_RT_CHECK(::vkCreateCommandPool(d.dev, &cpi, nullptr, &d.pool));
    VkCommandBufferAllocateInfo cai{};
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = d.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    RGL_RT_CHECK(::vkAllocateCommandBuffers(d.dev, &cai, &d.cmd));
    ::vkGetDeviceQueue(d.dev, d.family, 0, &d.queue);
    d.rt.load(d.dev);
}

// ── 加速结构装配 ────────────────────────────────────────────────────────────────
struct AsHandle {
    VkAccelerationStructureKHR as = VK_NULL_HANDLE;
};

VkDeviceAddress asDeviceAddress(const RtDevice& d, VkAccelerationStructureKHR as) {
    VkAccelerationStructureDeviceAddressInfoKHR dai{};
    dai.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    dai.accelerationStructure = as;
    const VkDeviceAddress a = d.rt.getAsAddress(d.dev, &dai);
    REQUIRE_MESSAGE(a != 0, "vkGetAccelerationStructureDeviceAddressKHR 返回 0");
    // VUID-VkResourceDescriptorInfoEXT-type-11454 要求 AS 设备地址是 256 的倍数（heap 写路径要用）。
    // 本文件走经典 descriptor set，不依赖它；但把它量出来 —— **刀 2 的可行性押在这条上**。
    MESSAGE("Q-heap 读数：AS 设备地址 = " << a << "，256 对齐 = "
                                         << ((a % 256u) == 0u ? "是" : "否"));
    return a;
}

/**
 * 构建 AS 后让结果对下一次使用可见（spec 要求，本文件自己发 barrier）。
 *
 * 🔴 dst 阶段**不能**写 `RAY_TRACING_SHADER_BIT_KHR`：VUID-VkMemoryBarrier2-dstStageMask-07946
 * 说该位要求 `rayTracingPipeline` 特性，而本路线只开 ray **query**（拍板⑤）。ray query 是在
 * **调用它的那个 shader** 里执行的 ⟹ 正确写法是 compute 阶段。
 */
void emitBuildBarrier(VkCommandBuffer cmd, VkPipelineStageFlags2 dstStage) {
    VkMemoryBarrier2 mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
    mb.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    mb.dstStageMask = static_cast<VkPipelineStageFlags2>(
        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | dstStage);
    mb.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &mb;
    ::vkCmdPipelineBarrier2(cmd, &dep);
}

/**
 * 建 AS 句柄。🔴 背身 buffer 的所有权进 `RtDevice::owned`（**不是**返回给调用方）——
 * `vkCreateAccelerationStructureKHR` 只是给一块已有 buffer 打上 AS 解释，buffer 先没 = 句柄变
 * 悬空引用（AGENTS「生命周期红线」同一类坑，只是这次背的是显存）。本文件所有 AS 活到 device
 * 析构为止，所以这条约束是隐式的，写在这里防后来人把 backing 改成局部量。
 */
VkAccelerationStructureKHR createAs(RtDevice& d, VkDeviceSize size,
    VkAccelerationStructureTypeKHR type, RawBuf& backingOut) {
    backingOut = d.makeBuffer(size,
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR
            | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        /*hostVisible=*/false);
    VkAccelerationStructureCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    ci.buffer = backingOut.buf;
    ci.size = size;
    ci.type = type;
    VkAccelerationStructureKHR as = VK_NULL_HANDLE;
    RGL_RT_CHECK(d.rt.createAs(d.dev, &ci, nullptr, &as));
    d.createdAs.push_back(as);
    return as;
}

/**
 * 建 BLAS：吃**交错 48B** 的顶点 buffer（Q6）。
 *
 * `pIndexData = nullptr` + `vertexStride = sizeof(ModelVertex)` + `vertexFormat = R32G32B32_SFLOAT`
 * ⟹ Vulkan 从每个 stride 里取前 12B 当 position，normal/uv/tangent 原样躺在 buffer 里不被读。
 * 这就是"BLAS 直吃引擎现有顶点池"的形态，不需要为 RT 另建一份 position-only。
 */
VkAccelerationStructureKHR buildBlas(RtDevice& d, VkDeviceAddress vertexAddr, uint32_t vertexCount,
    VkDeviceSize stride) {
    VkAccelerationStructureGeometryKHR geom{};
    geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    geom.geometry.triangles.sType =
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    geom.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    geom.geometry.triangles.vertexData.deviceAddress = vertexAddr;
    geom.geometry.triangles.vertexStride = stride;
    geom.geometry.triangles.maxVertex = vertexCount - 1u;
    geom.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
    geom.geometry.triangles.transformData.deviceAddress = 0;

    VkAccelerationStructureBuildGeometryInfoKHR bg{};

    bg.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    bg.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bg.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bg.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    bg.geometryCount = 1;
    bg.pGeometries = &geom;

    uint32_t primCount = vertexCount / 3u;
    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    d.rt.getBuildSizes(d.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bg, &primCount,
        &sizes);
    // 阳性锚点：构建器必须报出**非零**尺寸，否则后面全是"建了个空东西却看着能用"
    const bool sizesSane = sizes.accelerationStructureSize > 0 && sizes.buildScratchSize > 0;
    REQUIRE_MESSAGE(sizesSane, "vkGetAccelerationStructureBuildSizesKHR 报 0（as="
                              << sizes.accelerationStructureSize << " scratch="
                              << sizes.buildScratchSize << "）");
    MESSAGE("Q1 读数：BLAS as=" << sizes.accelerationStructureSize
                                << "B scratch=" << sizes.buildScratchSize << "B（2 三角形，stride "
                                << stride << "）");

    RawBuf backing{};
    const VkAccelerationStructureKHR as = createAs(d, sizes.accelerationStructureSize,
        VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, backing);
    RawBuf scratch = d.makeBuffer(sizes.buildScratchSize,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false);

    bg.dstAccelerationStructure = as;
    bg.scratchData.deviceAddress = scratch.addr;

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = primCount;
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;

        const VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    RGL_RT_CHECK(::vkBeginCommandBuffer(d.cmd, &beginInfo));
    d.rt.cmdBuild(d.cmd, 1, &bg, &ranges);
    emitBuildBarrier(d.cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    RGL_RT_CHECK(::vkEndCommandBuffer(d.cmd));
    d.submit();
    return as;
}

/**
 * 建 TLAS：实例数组在 CPU 侧拼好、写进一块 host-visible buffer，再一次构建。
 *
 * 🔴 变换是 **3×4 行主序**（`VkTransformMatrixKHR::matrix[3][4]`），而引擎的对象矩阵表是 4×vec4
 * 列主序 64B（`scene_data.cppm`）⟹ 必须逐实例转置，不能 memcpy。本函数是那次转置的**唯一**实现处，
 * 摆法错了 Q4 会红（A1 变异担保这件事）。
 */
VkAccelerationStructureKHR buildTlas(RtDevice& d, VkAccelerationStructureKHR blas,
    const std::vector<InstanceSpec>& insts) {
    REQUIRE_MESSAGE(!insts.empty(), "实例数组为空 ⟹ 后面的断言全在空集合上恒真");
    std::vector<VkAccelerationStructureInstanceKHR> arr(insts.size());
    for (size_t i = 0; i < insts.size(); ++i) {
        const glm::mat4& m = insts[i].transform;
        auto& out = arr[i];
        std::memset(&out, 0, sizeof(out));
        // glm 列主序：m[c][r] = 第 c 列第 r 行 ⟹ 行主序 matrix[r][c] = m[c][r]
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                out.transform.matrix[r][c] = m[c][r];
        out.instanceCustomIndex = insts[i].customIndex;  // ≠ 数组下标（Q3 的分辨器）
        out.mask = 0xFF;
        out.flags = 0;  // 不在实例级覆盖剔除 ⟹ Q5 只由射线 flags 决定，归因才干净
        out.accelerationStructureReference = asDeviceAddress(d, blas);
    }
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(sizeof(arr[0]) * arr.size());
    RawBuf ib = d.makeBuffer(bytes,
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR
            | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        /*hostVisible=*/true);
    std::memcpy(ib.mapped, arr.data(), static_cast<size_t>(bytes));

    VkAccelerationStructureGeometryKHR geom{};

    geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geom.geometry.instances.sType =
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    geom.geometry.instances.arrayOfPointers = VK_FALSE;
    geom.geometry.instances.data.deviceAddress = ib.addr;

    VkAccelerationStructureBuildGeometryInfoKHR bg{};

    bg.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    bg.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    bg.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bg.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    bg.geometryCount = 1;
    bg.pGeometries = &geom;

    uint32_t primCount = static_cast<uint32_t>(arr.size());
    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    d.rt.getBuildSizes(d.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bg, &primCount,
        &sizes);
    const bool tlasSizesSane = sizes.accelerationStructureSize > 0 && sizes.buildScratchSize > 0;
    REQUIRE_MESSAGE(tlasSizesSane, "TLAS 构建尺寸报 0");
    MESSAGE("TLAS 尺寸：" << sizes.accelerationStructureSize << "B / " << insts.size() << " 实例");

    RawBuf backing{};
    const VkAccelerationStructureKHR as = createAs(d, sizes.accelerationStructureSize,
        VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, backing);
    RawBuf scratch = d.makeBuffer(sizes.buildScratchSize,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false);
    bg.dstAccelerationStructure = as;
    bg.scratchData.deviceAddress = scratch.addr;

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = primCount;
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;

        const VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    RGL_RT_CHECK(::vkBeginCommandBuffer(d.cmd, &beginInfo));
    d.rt.cmdBuild(d.cmd, 1, &bg, &ranges);
    emitBuildBarrier(d.cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    RGL_RT_CHECK(::vkEndCommandBuffer(d.cmd));
    d.submit();
    return as;
}

/** 读 SPV 建 shader module（测试侧 spike 产物；缺文件 = 响亮失败，不 skip）。 */
VkShaderModule makeModule(const RtDevice& d, const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    REQUIRE_MESSAGE(f.is_open(), "打不开 " << path << "（产物缺失 = 失败，不 skip）");
    std::vector<char> raw(static_cast<size_t>(f.tellg()));
    f.seekg(0);
    f.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    const std::vector<uint32_t> code(reinterpret_cast<const uint32_t*>(raw.data()),
        reinterpret_cast<const uint32_t*>(raw.data()) + raw.size() / 4);
    VkShaderModuleCreateInfo mi{};
    mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mi.codeSize = code.size() * sizeof(uint32_t);
    mi.pCode = code.data();
    VkShaderModule m = VK_NULL_HANDLE;
    RGL_RT_CHECK(::vkCreateShaderModule(d.dev, &mi, nullptr, &m));
    return m;
}

std::vector<GpuRay> packRays(uint32_t rayFlags) {
    std::vector<GpuRay> out;
    out.reserve(rays().size());
    float flagBits = 0.0f;
    std::memcpy(&flagBits, &rayFlags, sizeof(flagBits));
    for (const auto& r : rays()) {
        GpuRay g{};
        g.originW = glm::vec4(r.origin, 0.0f);
        g.dirW = glm::vec4(r.dir, r.tMax);
        g.tMaxFlags = glm::vec4(flagBits, 0.0f, 0.0f, 0.0f);
        out.push_back(g);
    }
    return out;
}

/**
 * 一次完整的 ray query 往返：descriptor set + 传统 compute pipeline + dispatch + 回读。
 *
 * ⚠ 经典 descriptor set 是**测试侧例外**（同 `test_mip_gen_chain`）。引擎侧绝不允许这套：全项目
 *   零 pool，走 VmaDescriptorHeap 用户槽 + shader object。本文件用它是因为刀 1 只想孤立地量
 *   "RT 本身在这台机器上行不行"，把 heap / shader-object 两个变量一起引进来会让失败无法归因。
 */
std::vector<GpuHit> runTrace(RtDevice& d, VkAccelerationStructureKHR tlas,
    const std::vector<GpuRay>& inRays) {
    const VkDeviceSize rayBytes = sizeof(GpuRay) * inRays.size();
    const VkDeviceSize hitBytes = sizeof(GpuHit) * inRays.size();
    const VkBufferUsageFlags storage =
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    RawBuf rayBuf = d.makeBuffer(rayBytes, storage, /*hostVisible=*/true);
    std::memcpy(rayBuf.mapped, inRays.data(), static_cast<size_t>(rayBytes));
    RawBuf hitBuf = d.makeBuffer(hitBytes, storage, /*hostVisible=*/true);

    const std::array<VkDescriptorSetLayoutBinding, 3> bindings{{
        {0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    }};
    VkDescriptorSetLayoutCreateInfo dli{};
    dli.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dli.bindingCount = static_cast<uint32_t>(bindings.size());
    dli.pBindings = bindings.data();
    VkDescriptorSetLayout dsLayout = VK_NULL_HANDLE;
    RGL_RT_CHECK(::vkCreateDescriptorSetLayout(d.dev, &dli, nullptr, &dsLayout));

    const std::array<VkDescriptorPoolSize, 2> poolSizes{{
        {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2},
    }};
    VkDescriptorPoolCreateInfo dpi{};
    dpi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    dpi.maxSets = 1;
    dpi.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
    dpi.pPoolSizes = poolSizes.data();
    VkDescriptorPool pool = VK_NULL_HANDLE;
    RGL_RT_CHECK(::vkCreateDescriptorPool(d.dev, &dpi, nullptr, &pool));

    VkDescriptorSetAllocateInfo dsai{};

    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = pool;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &dsLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    RGL_RT_CHECK(::vkAllocateDescriptorSets(d.dev, &dsai, &set));

    const VkDescriptorBufferInfo rayInfo{rayBuf.buf, 0, rayBytes};
    const VkDescriptorBufferInfo hitInfo{hitBuf.buf, 0, hitBytes};
    std::array<VkWriteDescriptorSet, 3> writes{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = set;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    VkWriteDescriptorSetAccelerationStructureKHR asWrite{};
    asWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    asWrite.accelerationStructureCount = 1;
    asWrite.pAccelerationStructures = &tlas;
    writes[0].pNext = &asWrite;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = set;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[1].pBufferInfo = &rayInfo;
    writes[2] = writes[1];
    writes[2].dstBinding = 2;
    writes[2].pBufferInfo = &hitInfo;
    ::vkUpdateDescriptorSets(d.dev, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

    const VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo pli{};
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &dsLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    RGL_RT_CHECK(::vkCreatePipelineLayout(d.dev, &pli, nullptr, &pipeLayout));

    VkShaderModule mod = makeModule(d, RGL_TEST_SHADER_DIR "/rt_hit.comp.spv");
    VkPipelineShaderStageCreateInfo ssi{};
    ssi.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ssi.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ssi.module = mod;
    ssi.pName = "main";
    VkComputePipelineCreateInfo cpi{};
    cpi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpi.stage = ssi;
    cpi.layout = pipeLayout;
    VkPipeline pipe = VK_NULL_HANDLE;
    RGL_RT_CHECK(::vkCreateComputePipelines(d.dev, VK_NULL_HANDLE, 1, &cpi, nullptr, &pipe));

    const uint32_t rayCount = static_cast<uint32_t>(inRays.size());
        const VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    RGL_RT_CHECK(::vkBeginCommandBuffer(d.cmd, &beginInfo));
    ::vkCmdBindPipeline(d.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    ::vkCmdBindDescriptorSets(
        d.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeLayout, 0, 1, &set, 0, nullptr);
    ::vkCmdPushConstants(
        d.cmd, pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(rayCount), &rayCount);
    ::vkCmdDispatch(d.cmd, (rayCount + 31u) / 32u, 1, 1);
    // compute 写 → host 读
    VkMemoryBarrier2 toHost{};
    toHost.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    toHost.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    toHost.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
    toHost.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    toHost.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &toHost;
    ::vkCmdPipelineBarrier2(d.cmd, &dep);
    RGL_RT_CHECK(::vkEndCommandBuffer(d.cmd));
    d.submit();

    std::vector<GpuHit> out(rayCount);
    std::memcpy(out.data(), hitBuf.mapped, static_cast<size_t>(hitBytes));

    ::vkDestroyPipeline(d.dev, pipe, nullptr);
    ::vkDestroyShaderModule(d.dev, mod, nullptr);
    ::vkDestroyPipelineLayout(d.dev, pipeLayout, nullptr);
    ::vkDestroyDescriptorPool(d.dev, pool, nullptr);
    ::vkDestroyDescriptorSetLayout(d.dev, dsLayout, nullptr);
    return out;
}

/**
 * 装配一次、多档 flags 复用的现场（AS 构建不便宜，别每个用例重建）。
 *
 * ⚠ `stride` 参数只为变异 A2 存在（把 BLAS 的顶点步长改错）；正常路径恒传 `sizeof(ModelVertex)`。
 */
struct Scene {
    mutable RtDevice dev;
    RawBuf vertices;
    VkAccelerationStructureKHR blas = VK_NULL_HANDLE;
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    std::vector<InstanceSpec> insts;

    explicit Scene(const Fixture& fx, std::vector<InstanceSpec> instsIn = makeInstances(),
        VkDeviceSize stride = sizeof(ModelVertex));
    std::vector<GpuHit> trace(uint32_t rayFlags) const;
};

Scene::Scene(const Fixture& fx, std::vector<InstanceSpec> instsIn, VkDeviceSize stride)
    : insts(std::move(instsIn)) {
    initRtDevice(dev, fx);
    // 顶点用**引擎真实的 48B 交错 ModelVertex** 布局（Q6 的靶）：position@0，其余填而不读。
    std::vector<ModelVertex> v(kLocalPositions.size());
    for (size_t i = 0; i < kLocalPositions.size(); ++i) {
        v[i].position = kLocalPositions[i];
        v[i].normal = glm::vec3(0.0f, 0.0f, 1.0f);
        v[i].uv = glm::vec2(0.5f);
        v[i].tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
    }
    vertices = dev.makeBuffer(static_cast<VkDeviceSize>(sizeof(ModelVertex) * v.size()),
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR
            | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        /*hostVisible=*/true);
    std::memcpy(vertices.mapped, v.data(), sizeof(ModelVertex) * v.size());
    blas = buildBlas(dev, vertices.addr, static_cast<uint32_t>(v.size()), stride);
    tlas = buildTlas(dev, blas, insts);
}

std::vector<GpuHit> Scene::trace(uint32_t rayFlags) const {
    return runTrace(dev, tlas, packRays(rayFlags));
}

/**
 * 只比**命中事实**七个字段，不比 `echoFlags`。
 *
 * ⚠ 第一版直接 `memcmp(&a, &b, sizeof(GpuHit))`，把"本条用了哪档剔除标志"的回显字段也算进
 * 差异里 ⟹ 两档 dispatch 之间**每条**射线都"不同"，"其余射线逐位不变"这半边判据整个失效
 * （而且是以"全红"的方式失效，反而容易被误读成"装配彻底坏了"）。回显字段是诊断用的，
 * 不是命中事实的一部分。
 */
bool sameHitFacts(const GpuHit& a, const GpuHit& b) {
    return a.hitKind == b.hitKind && a.instanceIndex == b.instanceIndex
        && a.geometryIndex == b.geometryIndex && a.primitiveIndex == b.primitiveIndex
        && a.distanceT == b.distanceT && a.baryU == b.baryU && a.baryV == b.baryV;
}

/** 逐条把 GPU 命中事实与 CPU 闭式对拍；`cullBack` 决定参考实现剔不剔背面。 */
void compareWithClosedForm(const Scene& s, const std::vector<GpuHit>& hits, bool cullBack,
    const char* label) {
    REQUIRE(hits.size() == rays().size());
    for (size_t i = 0; i < rays().size(); ++i) {
        const RayCase& rc = rays()[i];
        const CpuHit want = cpuTrace(rc.origin, rc.dir, rc.tMax, s.insts, cullBack);
        const GpuHit got = hits[i];
        INFO(label << " #" << i << " " << rc.what);
        const uint32_t wantFlags = cullBack ? kRayFlagCullBack : 0u;
        REQUIRE_MESSAGE(got.echoFlags == wantFlags,
            "shader 回显的 flags 与本档不符（" << got.echoFlags
                              << " ≠ " << wantFlags << "）⟹ 输入没传到，两侧对照不成立");
        CHECK_MESSAGE(got.hitKind == (want.hit ? 1u : 0u), "命中与否不符：GPU=" << got.hitKind
                              << " 闭式=" << (want.hit ? 1u : 0u));
        if (!want.hit || got.hitKind == 0u)
            continue;
        CHECK(got.instanceIndex == static_cast<uint32_t>(want.instance));
        CHECK(got.primitiveIndex == static_cast<uint32_t>(want.primitive));
        CHECK_MESSAGE(got.distanceT == doctest::Approx(want.t).epsilon(1e-3),
            "距离不符：GPU=" << got.distanceT << " 闭式=" << want.t);
        // 重心坐标不单独比"u/v 两个数"，而是比**重建出的命中点**：那样连"哪一维对应哪个顶点"
        // 的排列错也抓得住（单看两个浮点数，排列错了也可能"看着挺像"）。
        const size_t inst = got.instanceIndex < s.insts.size() ? got.instanceIndex : 0;
        const glm::vec3 dir = glm::normalize(rc.dir);
        const glm::vec3 pRay = rc.origin + got.distanceT * dir;
        const glm::mat4& m = s.insts[inst].transform;
        const uint32_t p = got.primitiveIndex < 2u ? got.primitiveIndex : 0u;
        const glm::vec3 v0 = xform(m, kLocalPositions[p * 3u + 0u]);
        const glm::vec3 v1 = xform(m, kLocalPositions[p * 3u + 1u]);
        const glm::vec3 v2 = xform(m, kLocalPositions[p * 3u + 2u]);
        const glm::vec3 pBary =
            (1.0f - got.baryU - got.baryV) * v0 + got.baryU * v1 + got.baryV * v2;
        CHECK_MESSAGE(glm::length(pRay - pBary) < 1e-2f,
            "重心坐标重建点与射线点差 " << glm::length(pRay - pBary)
                                      << "（u=" << got.baryU << " v=" << got.baryV << "）");
    }
}

}  // namespace

// ── 判据本体（设备级）──────────────────────────────────────────────────────────

TEST_SUITE("gpu") {

TEST_CASE("rt_asm TC1：BLAS/TLAS 装配 + ray query 命中事实 vs CPU 闭式（不剔除）") {
    const Fixture fx;  // 无设备 / 缺 VVL 即抛（**不 skip**，gpu 套件纪律）
    const Scene s(fx);
    const auto hits = s.trace(0u);
    compareWithClosedForm(s, hits, /*cullBack=*/false, "TC1");

    // 阳性锚点（"从未生效"版）：这批射线必须**既有命中也有打空**。全命中或全打空都说明场景/装配
    // 是坏的，而那种情况下逐条对拍可能因两侧同错而假绿。
    size_t hitCount = 0;
    for (const auto& h : hits)
        hitCount += h.hitKind == 1u ? 1u : 0u;
    const bool mixed = hitCount > 0 && hitCount < hits.size();
    CHECK_MESSAGE(mixed, "命中数 = " << hitCount << "/" << hits.size()
                       << "（既不全中也不全空才算激励成立）");

    // Q3 的分辨器：customIndex 写的是 0xAA/0xAB。若读数落在 {0,1} ⟹ CommittedInstanceIndex()
    // 给的是 **TLAS 数组下标**；若落在 {0xAA,0xAB} ⟹ 给的是 customIndex。两种都"能用"，但
    // instanceIndex → objectSlot 的映射写法完全不同，所以必须钉住是哪一种。
    bool allArray = true;
    bool allCustom = true;
    for (const auto& h : hits) {
        if (h.hitKind != 1u)
            continue;
        allArray = allArray && h.instanceIndex < kCustomIndexTag;
        allCustom = allCustom
            && (h.instanceIndex == kCustomIndexTag || h.instanceIndex == kCustomIndexTag + 1u);
    }
    const std::string q3 = allArray ? "= TLAS 数组下标"
                       : (allCustom ? "= instanceCustomIndex" : "= 两者都不是");
    MESSAGE("Q3 读数：CommittedInstanceIndex() " << q3);
    // 不裁决"哪一种"（两种都能用，只是映射写法不同），但**裁决"是不是这两种之一"**：出现第三种
    // 取值 = 语义既不是下标也不是 customIndex，映射会整个写错。
    const bool knownSemantics = allArray || allCustom;
    CHECK_MESSAGE(knownSemantics,
        "instanceIndex 出现了既非数组下标(0/1)也非 customIndex(" << kCustomIndexTag << "/"
                              << (kCustomIndexTag + 1u) << ") 的取值 ⟹ Q3 的语义假设不成立");

    // Q6 的读数：本 BLAS 吃的是 48B 交错 stride。若它其实只认 12B 连续，位置会整体错、TC1 就红。
    MESSAGE("Q6 读数：BLAS 以 stride=" << sizeof(ModelVertex) << "B 交错布局装配，命中全部正确");
}

TEST_CASE("rt_asm TC2：背面剔除与顶点绕序的约定（Q5，两侧各一条）") {
    const Fixture fx;
    const Scene s(fx);
    const auto noCull = s.trace(0u);
    const auto cullBack = s.trace(kRayFlagCullBack);
    REQUIRE(noCull.size() == cullBack.size());

    // 正面（#0 沿 −z）与背面（#9 沿 +z）两条，是这一对的全部区别所在。
    constexpr size_t kFront = 0;
    constexpr size_t kBack = 9;
    INFO("正面射线 #" << kFront << "，背面射线 #" << kBack);
    // 半边一：不剔除时两条**都**命中（否则"剔除导致不命中"会被读成"那条本来就打空"）
    CHECK_MESSAGE(noCull[kFront].hitKind == 1u, "不剔除时正面射线没命中 ⟹ 场景装配就是坏的");
    CHECK_MESSAGE(noCull[kBack].hitKind == 1u, "不剔除时背面射线没命中 ⟹ 场景装配就是坏的");
    // 半边二：剔背面后，正面仍命中、背面必须掉
    CHECK_MESSAGE(cullBack[kFront].hitKind == 1u,
        "剔背面把**正面**也剔掉了 ⟹ 绕序/剔除的约定与假设相反，Q5 的读数要反过来记");
    CHECK_MESSAGE(cullBack[kBack].hitKind == 0u,
        "剔背面之后背面射线**仍命中** ⟹ 剔除标志没生效（A3 变异要抓的就是这个形态）");
    // 其余射线的命中事实必须与不剔除时**逐位相同**（剔除只该影响那一条背面射线）
    for (size_t i = 0; i < noCull.size(); ++i) {
        if (i == kBack || i == kFront)
            continue;
        INFO("第 " << i << " 条：" << rays()[i].what);
        CHECK_MESSAGE(sameHitFacts(noCull[i], cullBack[i]),
            "这一条的命中事实被剔除标志改变了（只该影响背面那一条）");
    }
    compareWithClosedForm(s, cullBack, /*cullBack=*/true, "TC2");
}

TEST_CASE("rt_asm TC3：从 TLAS 拿掉实例 1 —— 只准影响打它的那些射线（因果泄漏恒等式的 RT 版）") {
    const Fixture fx;
    const Scene both(fx);
    std::vector<InstanceSpec> one = makeInstances();
    one.pop_back();
    const Scene single(fx, std::move(one));

    const auto a = both.trace(0u);
    const auto b = single.trace(0u);
    REQUIRE(a.size() == b.size());

    size_t becameMiss = 0;
    size_t unchanged = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        INFO("第 " << i << " 条：" << rays()[i].what);
        // 🔴 第一版在这里断言"原本命中实例 1 的必须变 miss"，**断言写过头了**：拿掉实例 1 之后
        //    射线完全可以改命中实例 0（那正是"取次近"的正确行为，实测第 9 条就是这样）。
        //    正确的判据是**对拍缩减后场景的闭式解**，而不是我对"应该变 miss"的猜测。
        const CpuHit wantB = cpuTrace(rays()[i].origin, rays()[i].dir, rays()[i].tMax,
            single.insts, /*cullBack=*/false);
        CHECK_MESSAGE(b[i].hitKind == (wantB.hit ? 1u : 0u),
            "缩减场景下命中与否不符：GPU=" << b[i].hitKind << " 闭式=" << (wantB.hit ? 1u : 0u));
        if (wantB.hit && b[i].hitKind == 1u) {
            CHECK(b[i].instanceIndex == static_cast<uint32_t>(wantB.instance));
            CHECK(b[i].primitiveIndex == static_cast<uint32_t>(wantB.primitive));
        }
        // 因果这一半仍然严格：**任何**射线都不许还报告实例 1（它已经不在加速结构里了）
        if (b[i].hitKind == 1u)
            CHECK_MESSAGE(b[i].instanceIndex != 1u,
                "拿掉实例 1 之后仍有射线报告命中实例 1 ⟹ 实例边界泄漏，被删的几何仍在贡献命中");
        if (a[i].hitKind == 1u && a[i].instanceIndex == 1u)
            ++becameMiss;
        if (a[i].hitKind == 1u && a[i].instanceIndex == 0u) {
            // 原本命中实例 0 的：命中事实必须**逐位不变**——这是"该附件是交付差的唯一来源"
            // 那半句。实例 1 在实例 0 之后（z=−3 vs z=−1），删掉它不该动任何近处命中。
            CHECK_MESSAGE(sameHitFacts(a[i], b[i]),
                "拿掉实例 1 影响了原本命中实例 0 的射线（#" << i << "）⟹ 装配或 BVH 有跨实例污染");
            ++unchanged;
        }
    }
    // 阳性锚点：激励必须真的存在过——若没有任何一条原本命中实例 1，上面整段循环是空转（假绿）
    CHECK_MESSAGE(becameMiss > 0,
        "没有任何一条射线原本命中实例 1 ⟹ TC3 的判据在空集合上恒真，激励要重设");
    CHECK_MESSAGE(unchanged > 0, "所有射线都命中实例 1 ⟹「其余不变」这半边没测到东西");
}

}  // TEST_SUITE("gpu")

}  // namespace RGL::testing::rtasm
