#ifndef KDX_IMGQA_GI_AB_POSES_H
#define KDX_IMGQA_GI_AB_POSES_H
// gi_ab_poses.h —— 2AFC 盲选仪的**机位表**（量具的固定输入，不是 flag）。
//
// ## 为什么这张表住独立 TU（缝 = 生命周期，不是行数）
// 出题端（`gi_ab_capture.cpp`）、判据端（`gi_ab.cpp`）、算分端（`gi_ab_score.cpp`）、自检
// （`selftest_gi_ab.cpp`）四方都要读同一组机位号——`key.json` 里写的 `pose` 下标必须是四方
// 共用的同一个编号。复制第二份 = 两台仪器对「pair 7 是哪个机位」各说各话，而配对图与答案键
// 看着仍然自洽（AGENTS 哲学第 1 条）。
//
// ## 为什么表里存**字面量**而不是当场算 orbit
// 任务单给的机位是「逐字照抄、主 agent 已渲图确认取景」的冻结事实。若表里只存 (az, r, y)
// 再当场套公式，那么「取景被改」与「公式被改」在数据上不可区分——自检也就无从可红。
// 所以本表存**两套独立编码**：
//   · `position` / `target` = 渲图确认过的那份字面量（工具实际吃它）；
//   · `azDeg` / `radius` / `y` = 同一个机位的**闭式描述**（只有自检读它）。
// 自检断言两者在 1e-9 内一致（`testGiAbPoses`）。改字面量不改闭式描述 ⟹ 红；反之亦红。
// 1e-9 只吸收「十进制字面量 → 二进制」与 libm 最后一位的表示差，不吸收任何取景改动。
//
// ## fov 为什么也住这里
// `Engine::setCamera` 的 RPC **必带** `fovDegrees`（不带就拿到 `Camera` 结构体的 60），
// 而冻结配置 camera.lua 写的是 45。工具显式传 `kGiAbFovDegrees`，并在起跑前与 camera.lua
// 对账（`gi_ab_config.cpp`）——「配置默认 45」与「RPC 传 45」必须是同一个常量的两次引用，
// 不是两个各写一遍的 45。
#include <array>
#include <cstdint>
#include <vector>

namespace Knodax::imgqa {

/// 机位数（= 配对图张数 = 答案行数）。量具的组成部分，**不做 flag**。
inline constexpr uint32_t kGiAbPoseCount = 12;

/// 视场角（度）= 冻结配置 `camera.lua` 的 `fovDegrees`（见头注「fov 为什么也住这里」）。
inline constexpr double kGiAbFovDegrees = 45.0;

/// orbit 公式的圆心 C（场景中心）。
inline constexpr std::array<double, 3> kGiAbSceneCenter = {0.14, 0.12, 0.02};

/// 一个机位：相机位置 + 注视点 + 该位置的闭式描述（后者只被自检消费，见头注）。
struct GiAbPose {
    std::array<double, 3> position = {};
    std::array<double, 3> target = {};
    double azDeg = 0.0;   ///< orbit 的方位角（度）
    double radius = 0.0;  ///< orbit 的水平半径
    double y = 0.0;       ///< orbit 的相机高度
    double targetY = 0.0; ///< 注视点高度（target = (C.x, targetY, C.z)）
};

/// `orbit(az_deg, r, y) = (C.x + r·cos(az), y, C.z + r·sin(az))`（az 度 → 弧度）。
/// 独立第二实现住在 `selftest_gi_ab.cpp`（用 `long double` 与另一条求值路径重算），
/// 本函数是工具侧那一份。
[[nodiscard]] std::array<double, 3> giAbOrbit(double azDeg, double radius, double y);

/// 12 个机位（顺序 = pair 编号 = `key.json` 的 `pose`）。函数内 static，一次构造。
[[nodiscard]] const std::vector<GiAbPose>& giAbPoses();

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_GI_AB_POSES_H
