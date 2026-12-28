// `imgqa ssim` 的仪器层：装载两侧图（PNG 或 `/readback` 的 raw `.bin`）→ 域与网格对账 →
// 调 `ssim_metric` 的算子 → 判据 + JSON + 台账。
//
// ## 这条缝在哪（判据 = 输入输出类型 + 改动原因，不是「哪个文件有空位」）
//
// 算术在 `ssim_metric.{h,cpp}`（纯函数，合成靶闭式自检），本文件只做**装载与口径选择**：
// 按扩展名分派 PNG / raw 容器、把两侧的域对上、动态范围 L 从哪来、网格不同要不要对齐、
// 阈值怎么落。改「SSIM 式子本身」不动这里；改「哪种图能进、L 取哪来的」不动那里。
//
// ## 三条守卫（每条都对应一种「照样能算出一个数」的错法）
//
//   1. **域不同不许比**。PNG 的亮度是 sRGB 解码后的**显示域**（有界 [0,1]），raw `.bin` 走
//      `rawViewLuma` = **线性辐亮度域**（天空 L~400，无上限）。两者互比会算出一个很「像」的
//      数——SSIM 只看局部统计量的比值，域差被窗内归一化吃掉大半。要跨域必须显式
//      `--allow-domain-mismatch` **且**显式给 `--range`（auto 在混合域下没有定义）。
//   2. **网格不同默认抛**。`--align nearest` 才按最近邻把 B 采样到 A 的网格，且 JSON 落下
//      `align{applied,method,from,to}`：静默重采样等于把「两边不是同一 extent」这件事从读数里
//      抹掉（同 `regions` 的「标签图与这一帧取景不符 = 抛」一条纪律）。
//   3. **L 必须落盘**。C1/C2 = (K·L)²，L 换个值 SSIM 就换个值；auto 的定义（PNG = 1.0；
//      线性域 = 两图并集的 p99.9）连同实际取值一起进 JSON，否则「0.9998」这句话不可复现。
//
// ## 与反模式登记表的关系（别把这台仪器读成「SSIM 解禁了」）
//
// `judge.cpp` 的 `ssim` 条目仍在（`imgqa refuse ssim`），作用域已收窄成「拿 SSIM 当**画质**
// 判据」；本仪器只占「**变化检测**」那一半：两图还是不是同一张图。阈值不是这里拍的——
// 标定依据（本机地板 + 灵敏度锚点）挂在判据契约表 `data/judgments.lua` 的 `ssim-similarity`。
#include "imgqa.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>

#include "raw_view.h"    // rawViewLuma（.bin → 线性域 Rec.709 luma 的唯一一份实现）
#include "readback.h"    // parseReadbackLayer（.bin 容器的唯一解析口，不在这里算头偏移）
#include "ssim_metric.h"

namespace Knodax::imgqa {
namespace {

/// 亮度域标签（进 JSON，也进「两侧同域」守卫）。
enum class LumaDomain { PngDisplay, LinearRadiance };

[[nodiscard]] const char* domainName(LumaDomain d)
{
    switch (d) {
        case LumaDomain::PngDisplay:  return "png-srgb-decoded";
        case LumaDomain::LinearRadiance:  return "linear-radiance";
    }
    return "?";
}

struct Loaded {
    cv::Mat luma;         ///< CV_64FC1（比较域）
    LumaDomain domain;
    uint32_t width = 0;
    uint32_t height = 0;
    std::string format;   ///< 进 JSON 的来源描述（PNG / raw 容器的 formatTag）
};

[[nodiscard]] bool endsWith(const std::string& s, const std::string& suffix)
{
    return s.size() >= suffix.size()
        && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

/// 整份读盘（.bin 的头解析交给 `parseReadbackLayer`，本文件不写第二份偏移算术）。
[[nodiscard]] std::vector<uint8_t> readAllBytes(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到图：" + path);
    return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

/// 按扩展名分派装载：`.bin` → raw 容器 + `rawViewLuma`（线性辐亮度域）；其余按 PNG（显示域）。
Loaded loadSide(const std::string& path)
{
    Loaded out;
    if (endsWith(path, ".bin")) {
        const std::vector<uint8_t> bytes = readAllBytes(path);
        const ReadbackLayer layer
            = parseReadbackLayer(std::span<const uint8_t>(bytes),
                std::filesystem::path(path).stem().string());
        const cv::Mat luma = rawViewLuma(layer);  // CV_32FC1，线性域；非有限原样保留
        luma.convertTo(out.luma, CV_64F);
        out.domain = LumaDomain::LinearRadiance;
        out.width = layer.width;
        out.height = layer.height;
        out.format = layer.formatTag;
        return out;
    }
    Frame f;
    f.bgr = readPngBgr(path);
    prepareLinear(f);  // sRGB 解码 + Rec.709 → 显示域线性亮度，天然有界 [0,1]
    out.luma = f.luma;
    out.domain = LumaDomain::PngDisplay;
    out.width = static_cast<uint32_t>(f.bgr.cols);
    out.height = static_cast<uint32_t>(f.bgr.rows);
    out.format = "png";
    return out;
}

/// 两图并集的 p99.9（只数有限值；`nth_element` 而不是全排序——两幅 1280×720 也要排队）。
[[nodiscard]] double unionHighPercentile(const cv::Mat& a, const cv::Mat& b)
{
    std::vector<double> v;
    v.reserve(static_cast<size_t>(a.total() + b.total()));
    for (const cv::Mat* m : { &a, &b })
        for (int y = 0; y < m->rows; ++y) {
            const double* row = m->ptr<double>(y);
            for (int x = 0; x < m->cols; ++x)
                if (std::isfinite(row[x]))
                    v.push_back(row[x]);
        }
    if (v.empty())
        throw std::runtime_error("两侧全图非有限 ⟹ 动态范围无从定义（这不是「图太暗」，是没有读数）");
    const size_t idx = static_cast<size_t>(0.999 * static_cast<double>(v.size() - 1));
    std::nth_element(v.begin(), v.begin() + static_cast<long>(idx), v.end());
    const double p = v[idx];
    if (!(p > 0.0))
        throw std::runtime_error("并集 p99.9 ≤ 0 ⟹ 动态范围非正（两张全黑图互比不出判据）");
    return p;
}

/// 非有限读数进 JSON 一律 **null**（`jnum`）：把 NaN 写成 0 会被下游读成「差异为 0」，
/// 写成字符串又会让验收脚本的类型分支炸掉（同 `diffblock` 的「无定义量出 null 不出 0」）。
[[nodiscard]] nlohmann::json jnum(double v)
{
    return std::isfinite(v) ? nlohmann::json(v) : nlohmann::json(nullptr);
}

[[nodiscard]] std::string num(double v, int prec = 6)
{
    if (!std::isfinite(v))
        return "无定义（非有限）";
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.*f", prec, v);
    return buf;
}

nlohmann::json toJson(const std::string& aPath, const std::string& bPath, const Loaded& a,
    const Loaded& b, const SsimStat& st, const std::string& alignMethod, bool aligned,
    const std::string& rangeHow, double minSsim, bool pass)
{
    return nlohmann::json{
        { "version", 1 },
        { "kind", "imgqa-ssim" },
        // 🔴 用途声明与读数同处一份文件：拿这张 JSON 当「画质分」的人第一行就会被挡住。
        { "purpose", "变化检测（两图是否仍是同一张图）；不是画质评判——它说不出哪块错、"
                     "也说不出错在亮度还是几何，那是 attribution / probe / switch 的活" },
        { "a", { { "path", aPath }, { "width", a.width }, { "height", a.height },
              { "domain", domainName(a.domain) }, { "format", a.format } } },
        { "b", { { "path", bPath }, { "width", b.width }, { "height", b.height },
              { "domain", domainName(b.domain) }, { "format", b.format } } },
        { "compare",
            { { "width", st.width }, { "height", st.height },
                { "domain", a.domain == b.domain ? domainName(a.domain) : "MIXED" },
                { "align", { { "applied", aligned }, { "method", alignMethod },
                                   { "from", { b.width, b.height } },
                                   { "to", { a.width, a.height } } } } } },
        { "window", { { "size", kSsimWindowSize }, { "sigma", kSsimSigma }, { "k1", kSsimK1 },
                           { "k2", kSsimK2 },
                           { "border", "constant-0 + 权重按图内有效像素重归一" } } },
        { "dynamicRange", { { "L", st.dynamicRange }, { "how", rangeHow } } },
        { "ssim", jnum(st.ssim) },
        { "min", minSsim },
        { "pass", pass },
        { "coverage",
            { { "pixels", st.pixels }, { "invalidPx", st.invalidPx },
                { "thinWindowPx", st.thinWindowPx },
                { "mapP01", jnum(st.mapP01) },
                { "mapP50", jnum(st.mapP50) } } },
        { "worstBlock",
            { { "x", st.worstX }, { "y", st.worstY }, { "size", st.worstSize },
                { "ssim", jnum(st.worstBlock) },
                { "note", "定位用；不是归因" } } },
    };
}

/**
 * 动态范围 L（进 C1/C2）怎么选，连**取法**一起返回——L 不落盘，「SSIM = 0.9998」这句话就不可
 * 复现（口径 → 本文件头注释第 3 条）。`--range auto` 的定义：PNG = 1.0（sRGB 解码亮度天然有界
 * 于 [0,1]）；线性辐亮度 = 两图并集的 p99.9（无上限，必须实测）。混合域下 auto 没有定义 ⟹ 抛。
 */
struct RangeChoice {
    double value = 0.0;
    std::string how;
};

[[nodiscard]] RangeChoice chooseRange(const Loaded& a, const Loaded& b, const std::string& arg)
{
    if (arg != "auto")
        return { std::stod(arg), "explicit --range" };
    if (a.domain != b.domain)
        throw std::runtime_error("混合域下 --range auto 没有定义：请显式给 --range <L>");
    if (a.domain == LumaDomain::PngDisplay)
        return { 1.0, "auto=1.0（PNG 的 sRGB 解码亮度天然有界于 [0,1]）" };
    return { unionHighPercentile(a.luma, b.luma),
        "auto=并集 p99.9（线性辐亮度无上限，L 不落盘则读数不可复现）" };
}

/// 两侧网格不一致时怎么办：`off`（默认）**抛**并点名两个尺寸；`nearest` 才把 B 采到 A 的网格。
/// 返回值 = 是否真的对齐过（JSON 的 `compare.align.applied` 吃这个，别靠"尺寸相等"反推）。
[[nodiscard]] bool alignOrThrow(Loaded& b, const Loaded& a, const std::string& align)
{
    if (a.luma.size() == b.luma.size())
        return false;
    if (align != "nearest")
        throw std::runtime_error("两侧网格不同: " + std::to_string(a.luma.cols) + "x"
            + std::to_string(a.luma.rows) + " vs " + std::to_string(b.luma.cols) + "x"
            + std::to_string(b.luma.rows) + "。跨 extent 先对齐要显式 `--align nearest`"
            "（最近邻），JSON 里落下 from/to——静默重采样等于把「不是同一 extent」抹掉");
    b.luma = ssimAlignNearest(b.luma, a.luma.size());
    return true;
}

/// stdout 报告面。打印的每个数都来自 `SsimStat`（与 JSON 同源），**不在这里现算任何量**。
void printSsimReport(const std::string& aPath, const std::string& bPath, const Loaded& a,
    const Loaded& b, const SsimStat& st, const RangeChoice& rc, bool aligned, double minSsim,
    bool pass)
{
    std::printf("imgqa ssim —— 变化检测（不是画质评判）\n");
    std::printf("\n── %s (%s %ux%u) ↔ %s (%s %ux%u)\n", aPath.c_str(), domainName(a.domain),
        a.width, a.height, bPath.c_str(), domainName(b.domain), b.width, b.height);
    std::printf("  比较尺寸 %dx%d%s ｜ 窗 %dx%d σ=%g ｜ L=%s（%s）\n", st.width, st.height,
        aligned ? "（B 已按最近邻对齐）" : "", kSsimWindowSize, kSsimWindowSize, kSsimSigma,
        num(rc.value).c_str(), rc.how.c_str());
    std::printf("  SSIM = %s（阈值 --min %s ⟹ %s）\n", num(st.ssim, 10).c_str(),
        num(minSsim, 6).c_str(), pass ? "PASS" : "FAIL");
    std::printf("  参与 %lld 格 ｜ 剔除非有限 %lld ｜ 剔除薄窗 %lld\n",
        static_cast<long long>(st.pixels), static_cast<long long>(st.invalidPx),
        static_cast<long long>(st.thinWindowPx));
    std::printf("  逐格分布 p01=%s p50=%s ｜ 最差 %dx%d 块 @(%d,%d) = %s\n",
        num(st.mapP01, 8).c_str(), num(st.mapP50, 8).c_str(), st.worstSize, st.worstSize,
        st.worstX, st.worstY, num(st.worstBlock, 8).c_str());
    std::printf("  ⚠ 本算子只回答「还是不是同一张图」。要问「哪块错、错在亮度还是几何」，"
                "请用 attribution / probe / switch（imgqa refuse ssim 是这条边界的原文）\n");
}

}  // namespace

int cmdSsim(const std::string& aPath, const std::string& bPath, double minSsim,
    const std::string& align, const std::string& rangeArg, const std::string& jsonPath,
    bool allowDomainMismatch)
{
    if (aPath.empty() || bPath.empty())
        throw std::runtime_error("ssim 需要 --a 与 --b（两张 PNG，或两份 /readback 的 raw .bin）");
    if (!(minSsim > 0.0) || minSsim > 1.0 + 1e-12)
        throw std::runtime_error("--min 必须落在 (0,1]（>1 的阈值恒假，等于把判据关掉）");
    if (align != "off" && align != "nearest")
        throw std::runtime_error("--align 只认 off | nearest（拼错的值不会静默按某种对齐跑）");

    const Loaded a = loadSide(aPath);
    Loaded b = loadSide(bPath);
    if (a.domain != b.domain && !allowDomainMismatch)
        throw std::runtime_error(std::string("两侧亮度域不同：a=") + domainName(a.domain)
            + " b=" + domainName(b.domain)
            + "（显示域与线性辐亮度域互比会算出一个「很像」的数：SSIM 只看局部统计量的比值，"
              "域差被窗内归一化吃掉大半）。要跨域请显式 --allow-domain-mismatch 并显式 --range");

    const bool aligned = alignOrThrow(b, a, align);
    const RangeChoice rc = chooseRange(a, b, rangeArg);

    const SsimStat st = ssimStat(a.luma, b.luma, cv::Mat(), rc.value);
    const bool pass = std::isfinite(st.ssim) && st.ssim >= minSsim;

    printSsimReport(aPath, bPath, a, b, st, rc, aligned, minSsim, pass);

    const Verdict verdict = verdictFor("ssim-similarity", pass,
        "SSIM = " + num(st.ssim, 10) + "（要求 ≥ " + num(minSsim, 6) + "）；L = " + num(rc.value)
            + "；参与 " + std::to_string(st.pixels) + " 格，剔除 非有限 "
            + std::to_string(st.invalidPx) + " / 薄窗 " + std::to_string(st.thinWindowPx));
    std::cout << "  " << verdict.line() << "\n";

    if (!jsonPath.empty()) {
        std::ofstream out(jsonPath);
        if (!out)
            throw std::runtime_error("写不出 --json 文件: " + jsonPath);
        out << toJson(aPath, bPath, a, b, st, align, aligned, rc.how, minSsim, pass).dump(2)
            << "\n";
    }
    logCall("ssim", { { "a", aPath }, { "b", bPath }, { "min", num(minSsim, 6) },
                         { "align", align }, { "range", rangeArg }, { "json", jsonPath } },
        { verdict });
    return pass ? 0 : 1;
}

}  // namespace Knodax::imgqa
