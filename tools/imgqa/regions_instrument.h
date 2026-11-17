#pragma once
//
// regions_instrument.h —— `imgqa regions` 两个**采集/出表动作**（`--capture` / `--labels`）
// 的入口，加上它们必须共用、且一旦各抄一份就会让两个动作「看起来一样、其实不是同一件事」的
// 两枚解析件（路径展开、`--frames` 清单）。
//
// ## 这条缝在哪（判据 = 同一台仪器的共享入口件，不是「哪个文件有空位」）
//
// `regions` 命令族现在有四个动作，各自一个 TU，按**生命周期阶段**分：
//   · `--build-labels` → `regions.cpp`：采 object_id，出**掩膜的来源**（标签图 + 图例）；
//   · `--capture`      → `regions_capture.cpp`：起引擎按位姿采六件原始附件，落**臂目录**；
//   · `--labels`       → `regions_measure.cpp`：吃标签图 + 臂目录，出**区域画质表**；
//   · 无 flag          → `regions.cpp`：只做规则表 ↔ glb 的分类审计（不起引擎）。
// 三个跑引擎/读盘的动作之间必须一致的东西只有两样，就住这里：
//   1. **路径展开口径**（相对路径按工程根，绝对路径原样）——同一个 `--out` 在采集与出表两次
//      调用里必须指到**同一个目录**，否则「采在 A、量在 B」的错法连报错都不会报；
//   2. **帧清单解析**（`--frames 64,256`）——采集按它落盘、出表按它读回，两份实现一旦对
//      「重复」「非法」的处理不同，就会出现「采了却读不到」的孤儿帧目录。
// 档位表（哪三枚附件、各自的半径档与网格）不在这里：那是**测量口径**，唯一出处 =
// `region_table.h::regionDefaultLadder()`，两个动作都从它取（采集照它点名附件，出表照它排阶梯）。
//
// ## 退出码（与 `regions` 其余动作同一条线）
//   2 = 用法（参数不合法、`--frames` 写坏）；3 = 跑挂（读不到 manifest / 引擎侧失败 /
//   附件不齐）；1 = 产物在但结构线不成立（`--labels` 里没有这类判据，见该 TU 头注）。
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>

#include "cli.h"          // Args（默认值只准住在 cli_table_regions.cpp 那张表里）
#include "readback.h"      // ReadbackLayer（附件的唯一解析口 = `parseReadbackLayer`）
#include "regions_pose.h"  // RegionPose

namespace RGL::imgqa {

/// 相对路径按工程根展开（`--out` / `--labels` / `--arm` 的口径；绝对路径原样用）。
/// 语义与 `main.cpp::configDirOrRoot` 相同；那枚住在 dispatch 的匿名 namespace 里，拿不到。
[[nodiscard]] std::string regionPathUnderRoot(const std::string& path);

/// `--attachments` / `--tiers` 这类**名字清单**的解析：逗号分隔、只剥首尾空白、**空段抛**。
/// 与 `parseFrameList` 同一条纪律：静默丢掉一段 = 用户以为自己点上了、而产物里根本没有那样东西。
/// @param allowEmpty true = 空串/全空白 → 空列表（这两个 flag 的默认语义就是「不追加 / 不覆盖」）
[[nodiscard]] std::vector<std::string> parseNameList(const std::string& text,
    const std::string& flag, bool allowEmpty);

/// `--frames 64,256` → `{64,256}`（**升序去重**，全部 > 0）。
/// 非法（空、非数、≤0、有第三段之后的残留）= 抛 `UsageError` 并点名收到的原文：
/// 静默丢掉一个帧号 = 采出来的臂少一格，而表里那一格会**空缺而不是报错**。
[[nodiscard]] std::vector<uint32_t> parseFrameList(const std::string& text);

/**
 * 一个臂帧目录（`<arm>/frame<N>/`）的 manifest 判据所需字段。
 * 🔴 附件**按名字认，不按位置猜**：固定三项的下标契约（`kRawReadbackAttachments`）仍然成立，
 * 但末尾可以追加条件项（`ddgi_irradiance`，在不在由编译后的图决定）与点名的 debug 附件 ——
 * 按下标猜「第 4 个就是 rtgi_fixed」会在 DDGI 门开的配置上静默串道（把辐照度图集当 GI 链尾量）。
 */
struct FrameManifest {
    int64_t frame = -1;
    std::array<double, 3> renderOrigin{};     ///< 加到 position 上才是绝对层（`raw_view.h`）
    std::array<double, 3> cameraPosition{};   ///< 绝对层
    std::vector<std::string> names;           ///< 落盘顺序的附件名
    std::vector<std::string> files;           ///< 同序 .bin 路径（引擎回包给的，不自己拼）
    [[nodiscard]] int indexOf(const std::string& name) const;
};

/// 读 `<dir>/manifest.json`。缺键 / 形状不对 = 抛并点名文件与键（两个动作都要它，口径只一份）。
[[nodiscard]] FrameManifest readFrameManifest(const std::string& dir);

/// 帧目录里某一枚附件的 `.bin` 路径（没有 = 抛，点名目录与实到的附件清单）。
[[nodiscard]] std::string frameAttachment(const std::string& dir, const FrameManifest& manifest,
    const std::string& name);

/**
 * 标签产物（`.bin` + 图例 JSON）。两个**出表**动作（静态表 / 动态表）必须吃**同一套区域 id**
 * 与同一个取景守卫，所以读法只准有这一份：各写一份的话，「动态表的那一行」与「静态表的那一行」
 * 会不会是同一批像素，没有任何东西保证（而两张表并排读的人默认它们是）。
 */
struct RegionLabels {
    cv::Mat labels;            ///< CV_16UC1（尺寸取自图例 JSON，且校验 `.bin` 字节数）
    cv::Size size{0, 0};       ///< 图例 JSON 的 `size`（= 交付网格；所有尺寸对账的基准）
    std::vector<std::pair<uint16_t, std::string>> regions;  ///< (id, 名)，按 id 升序
    std::array<double, 3> posePosition{};   ///< 建标签那一次的取景（与帧目录对账用）
    std::array<double, 3> poseTarget{};
    std::string glbSha256;     ///< 图例里带的 glb 指纹（跨臂对账）
    std::string tag;
    std::string binPath;
    std::string legendPath;
};

/// 读标签产物。`--labels` 给目录 → `labels_<tag>.bin`（tag 取 `--tag`、再退到 `--arm` 目录名）；
/// 给 `.bin` → 直接用（tag 从文件名尾段取）。缺文件 / 字节数与尺寸不符 / 无区域 = 抛。
[[nodiscard]] RegionLabels loadRegionLabels(
    const std::string& labelsArg, const std::string& tagArg, const std::string& armRoot);

/// 帧目录里某一枚附件 → 已解析容器（读盘 + `parseReadbackLayer`；🔴 不写第二份头偏移算术）。
[[nodiscard]] ReadbackLayer loadFrameLayer(
    const std::string& dir, const FrameManifest& manifest, const std::string& name);

/// 标签图的取景与这一帧 manifest 的相机是否同幅（容差 `kPoseEchoTolM`）。不一致 = 抛：
/// 掩膜与图像来自两个取景 ⟹ 整表错位而数字照样好看。
void requireSameFraming(const RegionLabels& labels, const FrameManifest& manifest,
    const std::string& dir);

/// `--capture`：按位姿起一次引擎，把 `regionDefaultLadder()` 点名的 debug 附件 + 固定三项
/// 落到 `<out>/<tag>/frame<N>/`（manifest.json + `raw_*.bin`，= 既有臂目录的格式）。
/// 引擎只起**一次**跑完全部帧号（同一次进程内推进帧号 = 同一份时域历史的两个点，这正是要量的
/// 「历史深度」本身；起两次进程就变成「两台机器的差异」了）。
int runRegionsCapture(const Args& args, const RegionPose& pose, const std::string& configDir);

/// `--labels`（静态）：读标签图（`--labels <dir>` + `--tag`，或直接把 `.bin` 路径给它）与臂目录
/// （`--arm`，含 `frame<N>/`），逐帧逐区域（材质类 × 距离带）对三级阶梯出表：
/// stdout 三段 + JSON + 每个区域一张 2× 裁剪 PNG（裁剪自引擎自己写的那张可视化 PNG）。
/// `--motion dolly` 在场时转发到 `runRegionsMotionMeasure`（同一条 `--labels` 入口，两种阶梯）。
int runRegionsMeasure(const Args& args);

/// `--capture --motion dolly`：在指定位姿上跑**往返推拉**阶梯，逐行落
/// `raw_rtgi_diffuse_full.bin`（线性域，**三列唯一的原料**）+ 一次 `/shotburst` 的 PNG（只兑现
/// 绝对帧锚，不参与判定）+ `rows.json` 账本（机制照抄 `rtgi_dolly_metric`）。
int runRegionsMotionCapture(const Args& args, const RegionPose& pose, const std::string& configDir);

/// `--labels --motion dolly --arm <臂目录>`：读 `dolly/rows.json` 与逐行线性附件，逐区域出三列
/// （线性域的 `lag/signal` + 运动中的 DCR + 运动中的火点）；`--floor-json` 给地板臂同表（分母门
/// 用它，见 `regions_motion_measure.cpp` 头注口径 4）。不起引擎。
int runRegionsMotionMeasure(const Args& args);

/// `--motion` 的取值裁决：空 = 静态；`dolly` = 往返推拉；其它 = 抛 `UsageError`（点名可选值）。
/// 为什么不许「未知值就当静态」：那会让打错的 `--motion doly` 静默跑成另一条腿的口径。
void requireMotionKnown(const std::string& motion);

}  // namespace RGL::imgqa
