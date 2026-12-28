//
// regions_motion_floor.cpp —— 见 `regions_motion_floor.h`（地板臂同口径表的读入与可比性裁决）。
//
// 组织方式 = 一段一条守卫：`requireFloorCaliber` 是总闸，其余是它逐条调用的分项。
// 「先裁尺子、**再**去读 33 张共 ~250 MB 附件」那条**顺序**约束住在调用方
// （`regions_motion_measure.cpp`）；本层只保证「调用即裁决」：任何一条不符都抛，
// 绝不返回一份「部分可用」的表。
//
#include "regions_motion_floor.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "regions_instrument.h"  // motionMeasureFail（动态出表侧失败前缀的唯一出处）

namespace fs = std::filesystem;
namespace Knodax::imgqa {
namespace {

using nlohmann::json;

// ─────────────────────────── 地板臂那张表（口径 4）───────────────────────────

// 两个类型（`MotionCaliber` / `MotionFloorTable`）的声明与逐字段注释只在
// `regions_motion_floor.h` 有一份：这里再写一遍就是第二份真相，而匿名 namespace 里那份
// 会与头文件那份直接歧义（编译器先报的就是它）。

/// 两个切点是否同一把尺子（同静态帧同几何 ⟹ 本应逐位相同，这里只放 1e-9 的相对容差给
/// JSON 的十进制往返；再大就是「不同一帧」，而那必须红）。
bool sameCut(double a, double b)
{
    if (!std::isfinite(a) || !std::isfinite(b))
        return std::isnan(a) && std::isnan(b);
    const double scale = std::max(1.0, std::max(std::abs(a), std::abs(b)));
    return std::abs(a - b) <= 1e-9 * scale;
}

/// JSON 里的带名 → `Band`（三枚字面量的唯一出处仍是 `bandName`，本函数不抄第二份）。
bool bandFromJson(const std::string& text, Band& out)
{
    for (const Band b : allBands())
        if (text == bandName(b)) {
            out = b;
            return true;
        }
    return false;
}

/// 距离带切点必须逐位相同（同一静态帧 ⟹ 同一个几何分布）。不同 = 地板臂与本臂量的
/// 「同一行」根本不是同一批像素（near/mid/far 的边界挪了，整列的归因就换了）。
void requireSameBands(const json& bands, const MotionCaliber& cal, const std::string& who)
{
    const double p33 = bands.value("p33", kMotionNaN);
    const double p67 = bands.value("p67", kMotionNaN);
    if (sameCut(p33, cal.cuts.p33) && sameCut(p67, cal.cuts.p67))
        return;
    motionMeasureFail(who + " 的距离带切点是 " + std::to_string(p33) + " / " + std::to_string(p67) + "，本臂是 "
         + std::to_string(cal.cuts.p33) + " / " + std::to_string(cal.cuts.p67)
         + "（同一静态帧本该逐位相同）");
}

/// 阶梯形状必须相同：hops / dwell / stride / 行数任一条不同 ⟹ 两条阶梯的「同位姿残差」不是
/// 同一件事（每行的历史帧数与档位数都换了）。`step_m` **必须不同**（地板臂就是靠 step ≈ 0 造
/// 地板），所以只回显、不比对。
void requireSameLadder(const json& lad, const MotionCaliber& cal, const std::string& who)
{
    const int hops = lad.value("hops", -1);
    const auto dwell = static_cast<uint32_t>(lad.value("dwell_frames", 0));
    const auto stride = static_cast<uint32_t>(lad.value("stride_frames", 0));
    const int64_t rows = lad.value("rows", -1);
    // 腿也要一致（缺 `motion` 的旧地板表：只有本次也是 dolly 才放过，理由见读回处那条）
    const std::string floorMotion = lad.value("motion", std::string("dolly"));
    if (hops == cal.hops && dwell == cal.dwell && stride == cal.stride && rows == cal.ladderRows
        && floorMotion == cal.motion)
        return;
    if (floorMotion != cal.motion)
        motionMeasureFail(who + " 的腿是 `" + floorMotion + "`，本臂是 `" + cal.motion
             + "` —— dolly 的地板配 truck 的表 ⟹ 分母量的是另一个方向的位移，而三列数字照样出");
    motionMeasureFail(who + " 的阶梯是 hops=" + std::to_string(hops) + " dwell=" + std::to_string(dwell)
         + " stride=" + std::to_string(stride) + " rows=" + std::to_string(rows) + "，本臂是 hops="
         + std::to_string(cal.hops) + " dwell=" + std::to_string(cal.dwell) + " stride="
         + std::to_string(cal.stride) + " rows=" + std::to_string(cal.ladderRows)
         + "（每行的历史帧数不同 ⟹ 两条阶梯的「同位姿残差」不是同一件事）");
}

/// 五件事必须一致（头注口径 4 的理由）：标签 `tag`、网格尺寸、`--static-frame`、距离带切点、
/// 阶梯形状。缺段 = 那压根不是本命令出的表（手改过的 / 别的子命令的），也拒。
void requireFloorCaliber(const json& j, const MotionCaliber& cal, const std::string& who)
{
    if (j.value("tag", std::string()) != cal.tag)
        motionMeasureFail(who + " 的 tag 是 `" + j.value("tag", std::string()) + "`，本臂是 `" + cal.tag
             + "`（标签不同 ⟹ 每一行不是同一批像素）");
    if (!j.contains("grid") || !j.contains("ladder") || !j.contains("staticRef")
        || !j.contains("bands") || !j["rows"].is_array())
        motionMeasureFail(who + " 缺 `grid` / `ladder` / `staticRef` / `bands` / `rows` 之一（不是本命令出的表）");
    const auto& grid = j["grid"];
    if (grid.value("width", 0) != cal.size.width || grid.value("height", 0) != cal.size.height)
        motionMeasureFail(who + " 的网格是 " + std::to_string(grid.value("width", 0)) + "x"
             + std::to_string(grid.value("height", 0)) + "，本臂是 " + std::to_string(cal.size.width)
             + "x" + std::to_string(cal.size.height));
    const int64_t floorFrame = j["staticRef"].value("frame", -1);
    if (floorFrame != cal.staticFrame)
        motionMeasureFail(who + " 的 --static-frame 是 " + std::to_string(floorFrame) + "，本臂是 "
             + std::to_string(cal.staticFrame) + "（距离带与区域 id 的几何都由它给）");
    requireSameBands(j["bands"], cal, who);
    requireSameLadder(j["ladder"], cal, who);
}

/// 逐区域行读 lag 两枚（p50 当分母门、p99 供落盘）。缺键 / null = **NaN 而不是 0**：
/// 「地板臂那一格量不了」与「地板是 0（= 完美）」是两件事，后者会让下一行的 ratio 全开。
void readFloorRow(const json& r, const std::string& who, std::vector<MotionFloorRow>& out)
{
    MotionFloorRow f;
    f.id = static_cast<uint16_t>(r.value("region_id", 0));
    const std::string bandText = r.value("band", std::string());
    if (!bandFromJson(bandText, f.band))
        motionMeasureFail(who + " 里有一条行的 band 是 `" + bandText + "`（不认识的名 ⟹ 对不上号）");
    const auto& cell = r["cell"];
    const auto pick = [&cell](const char* key) {
        return cell.contains(key) && cell[key].is_number() ? cell[key].get<double>() : kMotionNaN;
    };
    f.lagP50 = pick("lag_linear_p50");
    f.lagP99 = pick("lag_linear_p99");
    out.push_back(f);
}

std::vector<MotionFloorRow> readFloorRows(const json& j, const std::string& who)
{
    std::vector<MotionFloorRow> out;
    for (const auto& r : j["rows"]) {
        if (!r.contains("cell") || !r["cell"].is_object())
            continue;  // 本命令的每一行都带 cell；不带 = 别处手改过的表，那格当「没有地板」
        readFloorRow(r, who, out);
    }
    if (out.empty())
        motionMeasureFail(who + " 里一行区域都没有（那张表本身就没出数，不能当门）");
    return out;
}

/**
 * 读地板臂的结果 JSON（同一台量具上一次 `--labels --motion dolly` 的产物）。
 * 版本必须是 2：version 1 = **旧口径**（滞后比在 8-bit 字节域）出的表，它的 lag 与现在的线性域
 * lag 不是同一个量纲，拿它当门 = 用一个别的单位的数去挡分母。
 */
}  // namespace

MotionFloorTable loadMotionFloorTable(const fs::path& path, const MotionCaliber& cal)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        motionMeasureFail("读不到地板臂的结果 JSON " + path.string()
             + "（地板臂 = 同机位再跑一次 `--capture --motion dolly --step 1e-11`，"
               "它出的 `frame<N>_motion.json` 就是本列的来源）");
    const json j = json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        motionMeasureFail("地板 JSON 不是合法对象: " + path.string());
    const int version = j.value("version", 0);
    if (version != 2)
        motionMeasureFail("地板 JSON 的 version = " + std::to_string(version)
             + "，本工具写的是 2 ⟹ 那是**旧口径**（滞后比在 8-bit 字节域）出的表，它的 lag 与现在的"
               "线性域 lag 不是同一个量纲，不能当门。重跑地板臂。");
    const std::string who = "地板臂 " + path.string();
    requireFloorCaliber(j, cal, who);
    MotionFloorTable out;
    out.arm = j.value("arm", std::string());
    out.staticFrame = j["staticRef"].value("frame", -1);
    out.step = j["ladder"].value("step_m", kMotionNaN);
    out.rows = readFloorRows(j, who);
    return out;
}

}  // namespace Knodax::imgqa
