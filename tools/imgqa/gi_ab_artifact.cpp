// gi_ab_artifact.cpp —— 2AFC 交付物层实现（缝与两条硬约束 → gi_ab_artifact.h）。
#include "gi_ab_artifact.h"

#include "gi_ab_capture.h"  // kGiAbOutRoot（配对图与答案键都住在产物根下）
#include "gi_ab_math.h"     // kGiAbSeamPx
#include "imgqa.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace Knodax::imgqa {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

/// 两侧必须同尺寸同类型：不同就是配对错了（bake 与 gt 来自同一次 headless 启动的同一
/// `headless_size`，尺寸不同 ⟹ 两张图根本不是同一次采集的产物）。
void requireSameShape(const cv::Mat& a, const cv::Mat& b, const char* what)
{
    if (a.size() != b.size() || a.type() != b.type())
        throw std::runtime_error(std::string("gi-ab: ") + what + " 两侧尺寸/类型不一致（"
            + std::to_string(a.cols) + "x" + std::to_string(a.rows) + "/"
            + std::to_string(a.type()) + " vs " + std::to_string(b.cols) + "x"
            + std::to_string(b.rows) + "/" + std::to_string(b.type())
            + "）——配对本身错了，拿错位像素算差异只会给出一个看起来合理的百分比");
}

std::string underOutRoot(const char* rel)
{
    return (fs::path(buildKdxDir()) / kGiAbOutRoot / rel).string();
}

/// `pairs` 数组的一条 → 条目（字段缺/型错 = 抛，指到具体第几条）。
GiAbKeyEntry readKeyEntry(const json& e, size_t index)
{
    const auto needNumber = [&e, index](const char* key) {
        if (!e.contains(key) || !e.at(key).is_number_unsigned())
            throw std::runtime_error("gi-ab: key.json 的 pairs[" + std::to_string(index) + "] 缺 `"
                + key + "` 或它不是非负整数——答案键形状坏了，算分拒跑");
        return e.at(key).get<uint32_t>();
    };
    GiAbKeyEntry out;
    out.pair = needNumber("pair");
    out.pose = needNumber("pose");
    if (!e.contains("left") || !e.at("left").is_string())
        throw std::runtime_error("gi-ab: key.json 的 pairs[" + std::to_string(index)
            + "] 缺字符串字段 `left`——它唯一决定这一对的真值，缺了就没有答案可对");
    const std::string left = e.at("left").get<std::string>();
    if (left == "gt")
        out.gtOnLeft = true;
    else if (left == "bake")
        out.gtOnLeft = false;
    else
        throw std::runtime_error("gi-ab: key.json 的 pairs[" + std::to_string(index)
            + "].left = `" + left + "`，只认 `gt` / `bake`");
    out.diff.diffPixels = needNumber("diffPixels");
    out.diff.maxLsb = static_cast<int>(needNumber("maxLsb"));
    if (!e.contains("diffFraction") || !e.at("diffFraction").is_number())
        throw std::runtime_error("gi-ab: key.json 的 pairs[" + std::to_string(index)
            + "] 缺数值字段 `diffFraction`");
    out.diff.diffFraction = e.at("diffFraction").get<double>();
    return out;
}

}  // namespace

GiAbDiffStats giAbMeasureDiff(const cv::Mat& bake, const cv::Mat& gt)
{
    requireSameShape(bake, gt, "差异度量");
    GiAbDiffStats s;
    s.width = bake.cols;
    s.height = bake.rows;
    const cv::Mat any = anyChannelDiff(bake, gt);
    s.diffPixels = static_cast<uint64_t>(cv::countNonZero(any));
    cv::Mat d;
    cv::absdiff(bake, gt, d);
    double maxv = 0.0;
    cv::minMaxLoc(d, nullptr, &maxv);
    s.maxLsb = static_cast<int>(maxv);
    const double total = static_cast<double>(s.width) * static_cast<double>(s.height);
    s.diffFraction = total > 0.0 ? static_cast<double>(s.diffPixels) / total : 0.0;
    return s;
}

cv::Mat giAbSideBySide(const cv::Mat& left, const cv::Mat& right)
{
    requireSameShape(left, right, "并排图");
    // 全黑起画：缝就是「谁都没写」的那几列，两侧到缝的距离逐像素相同（对等性由构造保证，
    // 不靠"记得把两边都留白"）。
    cv::Mat canvas(left.rows, giAbPairCanvasWidth(left.cols), left.type(), cv::Scalar::all(0));
    left.copyTo(canvas.colRange(0, left.cols));
    right.copyTo(canvas.colRange(left.cols + kGiAbSeamPx, canvas.cols));
    return canvas;
}

std::string giAbKeyJson(const GiAbKeyFile& key)
{
    // `json` 的 object 默认按**键的字典序**序列化（nlohmann 的 std::map 后端）⟹ 同一份输入
    // 逐字节相同。刻意不用 ordered_json：那会把「写入顺序」变成契约的一部分，改代码顺序就漂。
    json root;
    root["tool"] = "imgqa gi-ab";
    root["seed"] = key.seed;
    root["poseCount"] = key.poseCount;
    root["gtLeftCount"] = key.gtLeftCount;
    root["sideWidth"] = key.sideWidth;
    root["sideHeight"] = key.sideHeight;
    root["seamPx"] = key.seamPx;
    root["answersFile"] = "build/kdx/" + std::string(kGiAbOutRoot) + "/answers.txt";
    root["judgment"] = "2AFC 盲选：判据由人答，本文件只是答案键；工具不算画质分、不设阈值";
    for (const auto& e : key.pairs) {
        json item;
        item["pair"] = e.pair;
        item["pose"] = e.pose;
        item["left"] = e.gtOnLeft ? "gt" : "bake";
        item["right"] = e.gtOnLeft ? "bake" : "gt";
        item["diffPixels"] = e.diff.diffPixels;
        item["diffFraction"] = e.diff.diffFraction;
        item["maxLsb"] = e.diff.maxLsb;
        char name[32];
        std::snprintf(name, sizeof name, "pair_%02u.png", e.pair);
        item["pairFile"] = name;
        std::snprintf(name, sizeof name, "pair_%02u_L.png", e.pair);
        item["leftFile"] = name;
        std::snprintf(name, sizeof name, "pair_%02u_R.png", e.pair);
        item["rightFile"] = name;
        root["pairs"].push_back(std::move(item));
    }
    return root.dump(2) + "\n";
}

GiAbKeyFile giAbReadKey(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("gi-ab: 读不到答案键 " + path
            + "——先跑 `just imgqa gi-ab` 出题（算分端只吃这份键与你的作答，不自己猜）");
    json root;
    try {
        root = json::parse(in);
    } catch (const std::exception& e) {
        throw std::runtime_error("gi-ab: 答案键 " + path + " 不是合法 JSON（" + e.what()
            + "）——它由 `gi-ab` 生成，手改坏了就重跑出题");
    }
    const auto needNumber = [&root](const char* key) {
        if (!root.contains(key) || !root.at(key).is_number_unsigned())
            throw std::runtime_error(std::string("gi-ab: key.json 缺非负整数字段 `") + key
                + "`——出题端与算分端的形状契约分家了，重跑 `just imgqa gi-ab`");
        return root.at(key).get<uint32_t>();
    };
    GiAbKeyFile out;
    out.seed = root.contains("seed") ? root.at("seed").get<uint64_t>() : 0;
    out.poseCount = needNumber("poseCount");
    out.gtLeftCount = needNumber("gtLeftCount");
    // 这三枚是**信息位**（算分端只吃 poseCount / gtLeftCount / pairs[].left 与差异统计）：
    // 缺键读 0 而不是抛，好让上面那些「坏键必须抛」的用例抛在真正致命的那一枚字段上，
    // 而不是抛在一个测试没写的可选字段上（指错人的报错会掩护真正的形状漂移）。
    const auto optNumber = [&root](const char* key) {
        return root.contains(key) && root.at(key).is_number_integer()
            ? root.at(key).get<int>()
            : 0;
    };
    out.sideWidth = optNumber("sideWidth");
    out.sideHeight = optNumber("sideHeight");
    out.seamPx = optNumber("seamPx");
    if (!root.contains("pairs") || !root.at("pairs").is_array())
        throw std::runtime_error("gi-ab: key.json 的 `pairs` 不是数组");
    if (root.at("pairs").size() != out.poseCount)
        throw std::runtime_error("gi-ab: key.json 的 pairs 有 " + std::to_string(root.at("pairs").size())
            + " 条，poseCount 写 " + std::to_string(out.poseCount) + "——两份不是同一次出题的产物");
    for (size_t i = 0; i < root.at("pairs").size(); ++i)
        out.pairs.push_back(readKeyEntry(root.at("pairs")[i], i));
    std::sort(out.pairs.begin(), out.pairs.end(),
        [](const GiAbKeyEntry& a, const GiAbKeyEntry& b) { return a.pair < b.pair; });
    return out;
}

std::string giAbReadmeText()
{
    // 🔴 无暗示性文字：不点名哪一边是什么、不给「更好看」的方向、不提种子与随机化细节之外的
    // 任何线索。左右各半这件事**必须**说（它排除了「猜多数」这条不经过眼睛的策略），
    // 但只说总量，不说具体哪几张。
    return R"(2AFC 盲选（共 12 张，每张一对）

每张图由同一机位、同一时刻的两幅画面并排组成，中间是一条纯黑缝；图上没有任何标记。
其中一幅是出厂交付画面，另一幅是参考渲染。请判断：哪一幅的间接光更自然？

只答 左(L) 或 右(R)。看不出差别就随便选一个，别猜左右规律——GT 在左恰好 6 张、在右恰好 6 张，
是随机安排的，「一直答左」的期望命中率就是 50%。

作答：把 12 行写进 build/kdx/gi_ab/answers.txt，一行一对，格式「<序号> <L|R>」，例如：
    1 L
    2 R
写完后跑：just imgqa gi-ab-score
)";
}

std::string giAbPairsDir()
{
    return underOutRoot("pairs");
}

std::string giAbKeyPath()
{
    return underOutRoot("key.json");
}

std::string giAbReadmePath()
{
    return underOutRoot("pairs/README.txt");
}

std::string giAbAnswersPath()
{
    return underOutRoot("answers.txt");
}

}  // namespace Knodax::imgqa
