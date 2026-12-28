#pragma once
//
// regions_pose.h —— `imgqa regions` 三个子动作共用的**位姿层**（读 manifest / 预设 → 位姿，
// 以及「引擎回显必须等于请求」那条对账）。
//
// ## 这条缝在哪（判据 = 三个调用点共用同一份口径，不是「regions.cpp 放不下了」）
//
// `regions` 现在有三种动作，全都要求**同一个取景**：
//   · `--build-labels`（采 object_id 出标签图）——`regions.cpp`
//   · `--capture`（按位姿起引擎、把六件附件落到帧目录）——`regions_capture.cpp`
//   · `--labels`（出区域画质表时把位姿回显进 JSON）——`regions_measure.cpp`
// 三处各抄一份「manifest 的 camera 块怎么读、缺字段怎么办、回显容差多少」，漂移的表现不是报错
// 而是**三份产物来自三个不同取景**——跨臂对账当场失效，而每张表自己看起来都没问题。
//
// 三条口径在这里只有一份：
//   1. **位姿只从 manifest 或仓库预设来，绝不从肉眼来**；缺 `camera` 块 / 非三元素数组 /
//      非数 = **抛**并点名键（「读不懂就回落默认机位」在本工具是禁区）。
//   2. 坐标是**绝对层**：manifest 的 `camera.*` 直接来自 `Camera::position`（引擎
//      `debug_rpc_readback.cppm` 写的那份），喂 `/camera` 之前不做任何换算。
//      ⚠ 这与 `raw_gbuffer_position.bin` 的**渲染相对**空间是两回事——那个要 + renderOrigin，
//      归 `raw_view.h` 管；两边混用 = 距离场整体平移一个常量。
//   3. **写完机位必须读回对账**（`requireEchoedPose`，容差 1e-4 m）。理由不是"保险"：交付
//      `camera.lua` 自己写着「target 仅 trackball 消费」（fps 模式朝向走 yaw/pitch 状态）
//      ⟹ 只写 lua 那份只钉住位置、朝向仍是出厂默认，不读回就会拿一幅错取景的图出一张看起来
//      正常的表。`rtgi-dolly` 的 G1 是同一条纪律。
#include <array>
#include <cstdint>
#include <string>

#include "imgqa.h"  // EngineCamPos（引擎回显的形状）

namespace Knodax::imgqa {

/// 位姿 + 溯源（manifest 与预设两条路的共同出口）。
struct RegionPose {
    std::array<double, 3> position{};
    std::array<double, 3> target{};
    double fovDegrees = 45.0;
    std::string source;   ///< 回显与 JSON 里的"这组数从哪来"
    std::string tagHint;  ///< 未给 `--tag` 时的产物名（= 机位目录名 / 预设名）
    int64_t frame = -1;   ///< manifest 的 frame（无 = -1；只回显，不进锚点，理由见仪器层头注）
};

/// 机位回显的对账容差（米）。引擎的 Camera 是 float32，回显 = float 的 double 化，本数量级
/// （~0.3 m）下的舍入 < 1e-7；1e-4 是**放过 float、抓住"根本没写进去"**（那类误差是 0.01 起）。
inline constexpr double kPoseEchoTolM = 1e-4;

/**
 * `manifest.json`（或它所在目录）→ 位姿。字段名 = 引擎 `capture_sink_impl.cppm::writeRawCapture`
 * 写的那份（version 1）。
 * @throws 读不到文件 / 不是 JSON 对象 / 缺 `camera` 块或其三个字段不是数（消息点名文件与键）
 */
[[nodiscard]] RegionPose regionPoseFromManifest(const std::string& arg);

/// 仓库机位预设名（`kBistroCams`）→ 位姿。找不到 = 抛 `UsageError` 并点名可选名单。
[[nodiscard]] RegionPose regionPoseFromPreset(const std::string& name, int64_t frame);

/**
 * 「引擎回显的机位 == 请求的机位」这条对账（不成立 = 抛）。
 * @param who 报错文案里的仪器名（三个调用点的归因要分得开）
 */
void requireEchoedPose(const EngineCamPos& echo, const RegionPose& pose, const char* who);

}  // namespace Knodax::imgqa
