//
// regions_fields.cpp —— `imgqa regions --fields --arm <目录>`：把一份**已采到的**产物里
// 点名的浮点附件逐枚、逐通道出描述统计（像素数 / 非零 / 去重值数 / 非有限 / mean / p50 / p99 /
// |max|）。不起引擎、不裁决画质。
//
// ## 这台量具补的是哪一格（读回通路批，2026-11-18）
//
// 区域表（`--labels`）回答的是「这块屏幕上的**画质**如何」，它只吃阶梯登记表里的档，而登记表
// 故意**不收** `rtgi_hitdist`：DCR / 带通 / 火点三族算子的阈值语义是**线性辐亮度**的数
// （火点阈值 1/2/4/16），对一张存米制距离的图不成立（16 m 不是火点）。
// 于是那两枚新读回通路（`rtgi_hitdist` = 原始米制命中距离、`rtgi_fixed2` = 送进去噪器的
// 归一化 hitDist 在 `.a`）此前**没有任何出口**能回答三个最基本的问题：
//   ① 这张图到底有没有被写（全零 = 附件在图里但这条臂不写它）；
//   ② 写的是不是常数（`distinct = 1` 而非零 > 0 = 接上了但算错，比全零更难发现）；
//   ③ 量级对不对（米制归一后应当是米，不是 1:100 微缩世界的 0.01 倍）。
// ①②③ 都是「仪器有效」层面的判据，不是画质判据 —— 所以它也不该长进区域表里。
//
// ## 为什么它住在这里而不是 /tmp 里的一段 Python
//
// `readback.h` 的容器解析、`raw_view.h` 的半/单精度解码与分位口径都是**仓库里已有**的算子；
// 在 /tmp 里另写一份 `struct.unpack('<e')` 的读数与这里的 `p50` 不是同一个刻度，两批评的数
// 就没法并排读（同 skill `kdx-diag`：要量新东西先给 imgqa 加子命令，别每批重写 Python）。
// 本 TU 因此**一个算子都不写**：读盘 = `loadFrameLayer`，解码与统计 = `rawViewFieldStats`，
// 名字→格式的对账 = `regionTierFormatError`（登记表是唯一主人）。
//
// ## 三条口径
//
//   1. **未采到的点名附件 = 最后抛，不是打一行「跳过」就完**。多目录里有采到、有的没采是常态
//      （逐行打印 `未采`），但**一次都没采到**说明名字打错或这一臂根本没有它 ⟹ 出一份
//      「看着完整」的空统计就是本批一直在修的那个病。
//   2. **格式与登记表对账在解码之前**：`rtgi_fixed2` 声明 `rgba32_sfloat`，读到 `rgba16_sfloat`
//      就抛（引擎换格式 / 读错名字都会红，而不是到解码那步报「字节数不符」那种看着像文件坏了的错）。
//      登记表外的名字（`rtgi_hitdist`）不做这条对账 —— 它不归登记表管，格式如实回显。
//   3. **NaN/Inf 原样计数，不当 0、也不进分位**（与 `raw_view.h` 承重口径 1 同一条）：
//      「这一片本来就没有反弹」与「反弹小到量不出来」在统计里必须长得不一样。
//
// ## 退出码
//   0 = 至少一枚点名的附件出了统计；2 = 用法（没给 `--arm`、`--fields` 与采集动作混给）；
//   3 = 跑挂（目录里没有 manifest / 容器解不开 / 格式与登记表不符 / **一次都没采到**）。
//   同样**不裁决画质**，所以没有 1。
//
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "raw_view.h"
#include "region_table.h"
#include "regions_instrument.h"

namespace fs = std::filesystem;
namespace Knodax::imgqa {
namespace {

[[noreturn]] void fail(const std::string& what)
{
    throw std::runtime_error("regions --fields：" + what);
}

/// 一个目录本身是不是帧目录（有 `manifest.json`）。发现产物边界只用这一个判据。
bool isFrameDir(const fs::path& dir)
{
    std::error_code ec;
    return fs::is_regular_file(dir / "manifest.json", ec);
}

/// 要统计的帧目录清单。`--arm` 直接给到帧目录（`row00` / `frame256`）就用它；否则
/// 递归找（两层以内）—— 三种产物布局都要能用：`<tag>/frame<N>`（静态臂）、
/// `<tag>/dolly/row<NN>`（阶梯行）、以及只给到 `<tag>` 这一层的情形。
/// 🔴 排序 = 字典序并**逐目录如实打印**，不做「取第一个当代表」那种省事的事。
std::vector<fs::path> discoverFrameDirs(const fs::path& root)
{
    if (isFrameDir(root))
        return { root };
    std::vector<fs::path> out;
    std::error_code ec;
    if (!fs::is_directory(root, ec))
        fail("目录不存在：" + root.string());
    for (const auto& top : fs::directory_iterator(root)) {
        if (!top.is_directory())
            continue;
        if (isFrameDir(top.path())) {
            out.push_back(top.path());
            continue;
        }
        for (const auto& sub : fs::directory_iterator(top.path()))
            if (sub.is_directory() && isFrameDir(sub.path()))
                out.push_back(sub.path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

/// 一个通道的统计打成一行（`nan` 由 `std::to_string` 原样打出来，不当 0 处理）。
std::string statLine(const RawFieldStats& st)
{
    return "px=" + std::to_string(st.pixels) + "  非零=" + std::to_string(st.nonZero)
        + "  distinct=" + std::to_string(st.distinct)
        + "  非有限=" + std::to_string(st.nonFinite) + "  mean=" + std::to_string(st.mean)
        + "  p50=" + std::to_string(st.p50) + "  p99=" + std::to_string(st.p99)
        + "  |max|=" + std::to_string(st.maxAbs);
}

/// 一帧里一枚附件：解容器 → （在登记表里的）对账格式 → 四个通道各一行。
/// @return true = 这枚在这个目录里**确有**产物
bool printAttachmentStats(const fs::path& dir, const FrameManifest& manifest,
    const std::string& name)
{
    if (std::find(manifest.names.begin(), manifest.names.end(), name) == manifest.names.end())
        return false;
    const ReadbackLayer layer = loadFrameLayer(dir.string(), manifest, name);
    if (const std::string why = regionTierFormatError(name, layer.formatTag); !why.empty())
        fail(why);
    std::printf("  %-20s %-16s %ux%u\n", name.c_str(), layer.formatTag.c_str(),
        static_cast<unsigned>(layer.width), static_cast<unsigned>(layer.height));
    static constexpr char kChannelNames[] = "RGBA";
    for (int channel = 0; channel < 4; ++channel)
        std::printf("    %c  %s\n", kChannelNames[channel],
            statLine(rawViewFieldStats(layer, channel)).c_str());
    return true;
}

/// 一个帧目录的全部点名附件。`found` 累加「至少采到过一次」的名字（最后一次都没采到 = 抛）。
void printDirStats(const fs::path& dir, const std::vector<std::string>& names,
    std::vector<std::string>& found)
{
    const FrameManifest manifest = readFrameManifest(dir.string());
    std::printf("\n── %s（manifest 回显落帧 %lld，附件 %zu 枚）──\n", dir.string().c_str(),
        static_cast<long long>(manifest.frame), manifest.names.size());
    for (const auto& name : names) {
        if (printAttachmentStats(dir, manifest, name)) {
            if (std::find(found.begin(), found.end(), name) == found.end())
                found.push_back(name);
            continue;
        }
        std::printf("  %-20s 未采（本目录的 manifest 里没有它）\n", name.c_str());
    }
}

}  // namespace

int runRegionsFields(const Args& args)
{
    const std::string armArg = regionPathUnderRoot(args.get("--arm"));
    if (armArg.empty()) {
        std::fprintf(stderr,
            "--fields 要给 `--arm <目录>`：可以是帧目录本身（`.../A/dolly/row00`、`.../A/frame256`）"
            "，也可以是它的上层（递归两层找 `manifest.json`）。本命令**不起引擎**、不裁决画质。\n");
        return 2;
    }
    // 名单 = 档位名单（空 = 默认阶梯三枚）+ 点名追加，与**采集侧同一份拼法**（同源才不会出现
    // 「采了三枚、这里要四枚」那种缺口；装配函数本身就是那一条洞的处置）。
    const std::vector<std::string> tierNames = parseNameList(args.get("--tiers"), "--tiers", true);
    const std::vector<std::string> extras
        = parseNameList(args.get("--attachments"), "--attachments", true);
    std::vector<std::string> names = tierNames;
    if (names.empty()) {
        for (const auto& tier : regionDefaultLadder())
            names.push_back(tier.name);
    }
    for (const auto& name : extras) {
        if (std::find(names.begin(), names.end(), name) == names.end())
            names.push_back(name);   // **不排序**：名单顺序就是打印顺序（与采集侧同一条口径）
    }

    const std::vector<fs::path> dirs = discoverFrameDirs(armArg);
    if (dirs.empty())
        fail("在 " + armArg + " 及其两层子目录里没找到任何带 `manifest.json` 的目录"
             "（`--capture` 的产物？还是路径给错了？）");
    std::printf("  读 %zu 个帧目录｜点名附件 %zu 枚：%s\n", dirs.size(), names.size(),
        joinNames(names, ' ').c_str());
    std::printf("  读法：`非零=0` = 这张图**没人写**；`distinct=1` 而非零>0 = 写的是**常数**"
                "（接上了但算错）；两者都是"
                "「附件在图里但这条臂不给数」的形态，不是画质读数。\n");

    std::vector<std::string> found;
    for (const auto& dir : dirs)
        printDirStats(dir, names, found);
    if (found.empty())
        fail("点名的附件在全部 " + std::to_string(dirs.size()) + " 个目录里**一次都没采到**："
             + joinNames(names, ' ')
             + "（名字打错？还是这一臂根本没有它？采集侧的 stdout 与 `capture.txt` / `rows.json` "
               "记着当时实际请求了哪几枚）");
    std::printf("\n  出了统计的附件 %zu 枚：%s（未采到的名字见各目录下的「未采」行）\n", found.size(),
        joinNames(found, ' ').c_str());
    return 0;
}

}  // namespace Knodax::imgqa
