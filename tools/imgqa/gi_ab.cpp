// gi_ab.cpp —— `imgqa gi-ab`：2AFC 盲选仪的**出题端**（四趟采集 → 配对 → 交付物 → 判据）。
//
// ## 这台仪器交付什么
// 12 张「出厂 bake vs 真 GT 渲染」的同机位并排图（左右随机、恰好 6 张 GT 在左）、一份答案键
// `key.json`、一份给被试看的 `README.txt`。**判据由人来答**：本命令不判断画质好坏，只保证
// 「出出来的题是可信的」。可信 = 下面三条，每条都红得出来：
//
//   ① **跨进程确定性**（J2 前半）：同一臂跑两遍，12 张 PNG 必须逐位相同。不同 ⟹ 配对图里混进
//      了「两次进程的环境差」，人分辨的就不是 GI 而是噪声 ⟹ **rc=3 出声**（不是判据红，是这次
//      出题作废——债-88 那条低频 nondeterminism 就长这样，发生率 1/9~1/20 每进程）。
//      ⚠ **本命令把它乘了 24 倍**（12 机位 × 2 臂），所以撞中是**常态而不是异常**：2026-11-03
//      首跑 5 次里 2 次撞，两次都是 1 像素 / 2 LSB @ (579,433)（机位 2）= 债-88 的形态
//      （读数 → `qa/log/` 里同日 5 条 `gi-ab`）。处置 = 重跑出题；
//      🔴 **刻意不做自动重拍**（`tools/cfgscan.py` 判据 ④ 那套「重拍到逐位相同为止」在这里
//      会让 J2 的「各遍逐位相同」变成恒真 = 本机有没有不确定性从此没人守）。要松这条口径
//      得 owner 拍，不是工具自己松。
//   ② **两臂真的不同**（J1 的一条）：同机位的 bake 与 gt 差异像素必须 > 0。等于 0 ⟹ `direct_gt`
//      门没生效 / 纹理没装，出的是两张一样的图 ⟹ rc=3。
//   ③ **交付物自洽**（J1）：12 张配对图齐全、画布 = 2W+缝、左右半与 `_L`/`_R` 单张逐像素相同、
//      GT 在左恰好 6 张。键与图错位是这台仪器**最贵**的失效：人答的是图，算分吃的是键。
//
// ## 为什么没有画质阈值（report-only 的另一半）
// 2AFC 的产物是「人的命中率」，那条线在 `gi-ab-score` 里也只是命中率 + 置信区间，**不给
// 通过/不通过**。这里若再挂一个「差异像素 ≥ x% 才算可辨」，就是拿像素差替人回答了他还没回答
// 的问题——而差异大不等于可辨（低频整体偏色的像素差很大，却可能完全看不出来）。
// 差异像素占比与最大 LSB 照样进表并进 key.json：它们是**讨论材料**（「哪几对本来就可辨」），
// 不是判据。
//
// ## 无 flag 是设计
// 配置目录、机位表、种子、缝宽、帧数全部写死在实现里（机位表 → `gi_ab_poses.cpp`，种子/缝宽 →
// `gi_ab_math.h`）。可调 = 可被调绿：换一枚种子就换一套题，而同一套题的命中率才是可讨论的量。
//
// ## 缝在哪里（本文件之外）
//   · `gi_ab_poses.*`    = 机位表（字面量 + 闭式描述两套编码，自检对账）
//   · `gi_ab_config.*`   = 冻结配置语义（按臂位要求 `direct_gt`）
//   · `gi_ab_capture.*`  = 配置副本 staging + 一臂一遍的引擎会话
//   · `gi_ab_artifact.*` = 差异度量 / 并排图 / 答案键 / README（无引擎，selftest 直打）
//   · `gi_ab_math.*`     = LCG / 平衡随机化 / Wilson / 精确二项（无引擎，selftest 直打）
//   · `gi_ab_score.*`    = 算分端（吃 answers.txt + key.json，不起引擎）
#include "gi_ab_artifact.h"
#include "gi_ab_capture.h"
#include "gi_ab_config.h"
#include "gi_ab_math.h"
#include "gi_ab_poses.h"
#include "imgqa.h"
#include "imgqa_io.h"  // 文件读写唯一口径层（readTextFile / readBinaryFile / writeTextFile）

#include <opencv2/imgcodecs.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace RGL::imgqa {
namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::steady_clock;

double secondsSince(Clock::time_point start)
{
    return std::chrono::duration<double>(Clock::now() - start).count();
}

/// 一臂各遍的采集结果（下标 = 遍号）。
struct GiAbArmShots {
    std::array<GiAbShots, kGiAbPassCount> pass;
};

/// 一次出题的全部状态。两侧图只在「配对 → 写盘」期间驻留（12×2 张 × 2.7 MB）。
struct GiAbSession {
    std::vector<cv::Mat> bake;
    std::vector<cv::Mat> gt;
    std::vector<bool> gtLeft;  ///< `gtLeft[k]` = 第 k 对的 GT 在左
    std::vector<GiAbKeyEntry> entries;
    int width = 0;
    int height = 0;
};

/// 报错文案前缀：点名本仪器（`imgqa_io.h` 头注解释了前缀为什么留在调用方而不是写死在层里）。
constexpr const char* kIoErr = "gi-ab: 读不到 ";

/**
 * FNV-1a 64（只用来数「互不相同」）。
 *
 * 🔴 为什么这里可以用摘要、而 `requireArmDeterminism` 逐字节比：本判据要的方向是
 * 「两张**相同** ⟹ 摘要相同」（恒真），所以「摘要不同」可靠地证明「图不同」，而漏报
 * （两张不同的图撞了 64 位摘要）在这里的后果只是「12 张互不相同」这条少报一张——概率
 * ~1e-15 且方向保守。确定性比对要的是**反方向**（摘要相同 ⟹ 图相同），那把哈希碰撞
 * 变成假绿，不值得赌，故那里逐字节比。
 */
uint64_t fnv1a(const std::vector<uint8_t>& bytes)
{
    uint64_t h = 14695981039346656037ULL;
    for (const uint8_t b : bytes) {
        h ^= b;
        h *= 1099511628211ULL;
    }
    return h;
}

/// 一臂（第一遍）里互不相同的张数。12 个机位拍不出 12 张不同的图 = 机位根本没动。
size_t distinctShotCount(const GiAbShots& shots)
{
    std::vector<uint64_t> hashes;
    hashes.reserve(shots.size());
    for (const auto& s : shots)
        hashes.push_back(fnv1a(readBinaryFile(s, kIoErr)));
    std::sort(hashes.begin(), hashes.end());
    return static_cast<size_t>(std::unique(hashes.begin(), hashes.end()) - hashes.begin());
}

/**
 * 同臂各遍逐位比对：任何一张不同 = 这次出题作废（抛 rc=3）。
 *
 * 一次性收集**全部**不一致的机位再报——只报第一条会把「整臂都在漂」读成「某个机位运气差」。
 *
 * 🔴 消息里带**差异幅度**（像素数 / 最大 LSB），因为两种失效的处置完全相反而 rc 相同：
 *  · 1–2 像素 / ≤ 4 LSB 且反复落在同一颗像素 = **债-88 的 run-to-run 逐位漂移**。
 *    2026-11-03 本仪器首跑实测（读数 → `qa/log/` 里同日 5 条 `gi-ab`）：
 *    **5 次出题里 2 次撞**（一次 bake、一次 gt），**两次都落在机位 2**，形态
 *    **1 像素 / 2 LSB @ (579,433)**。按债-88 的 1/7~1/20 每进程推算，本命令的 24 次两两
 *    比对（12 机位 × 2 臂）撞中一次的概率 ≈ 3~4 成，与实测同量级。⟹ 处置 = 重跑一次出题。
 *  · 几十像素以上 / 几十 LSB / 成片 = 配对本身坏了（机位没钉住 / 配置副本串了）⟹ 查采集。
 * 只报「逐位不同」而不报幅度，等于把这两种人混在一条消息里，让重跑的人去查配置、让查配置
 * 的人去重跑。**判据本身不因此放宽**：要拿到的仍然是逐位相同的那一遍——自动重拍直到逐位
 * 相同（`tools/cfgscan.py` 判据 ④ 那套）在这里**不适用**：那样 J2 的「各遍逐位相同」就变成
 * 恒真，本机有没有不确定性这件事从此没人守（要改这条口径得由 owner 拍，不是工具自己松）。
 */
void requireArmDeterminism(GiAbArm arm, const GiAbArmShots& shots)
{
    std::string bad;
    const auto note = [&bad](const std::string& what) {
        bad += (bad.empty() ? "" : "; ") + what;
    };
    const size_t n = shots.pass[0].size();
    for (uint32_t p = 1; p < shots.pass.size(); ++p) {
        if (shots.pass[p].size() != n)
            note("第 " + std::to_string(p) + " 遍张数 " + std::to_string(shots.pass[p].size())
                + " ≠ 第 0 遍 " + std::to_string(n));
        for (size_t k = 0; k < n && k < shots.pass[p].size(); ++k) {
            if (readBinaryFile(shots.pass[0][k], kIoErr)
                == readBinaryFile(shots.pass[p][k], kIoErr))
                continue;
            const GiAbDiffStats d = giAbMeasureDiff(
                readPngBgr(shots.pass[0][k]), readPngBgr(shots.pass[p][k]));
            note("机位 " + std::to_string(k) + " 的第 " + std::to_string(p) + " 遍 = "
                + std::to_string(d.diffPixels) + " 像素 / 最大 " + std::to_string(d.maxLsb)
                + " LSB");
        }
    }
    if (bad.empty())
        return;
    throw std::runtime_error(std::string("gi-ab: ") + giAbArmName(arm)
        + " 臂各遍的 PNG 逐位不同（" + bad + "）——**跨进程确定性破了，2AFC 的配对不可信**："
          "配对图里混进的是两次进程的环境差而不是被测项。按幅度分诊：1~2 像素 / ≤4 LSB 且"
          "反复落在同一颗像素 = 债-88 的 run-to-run 逐位漂移（本命令 24 次比对撞中一次的概率"
          "约 3~4 成，2026-11-03 实测 5 次里 2 次），**重跑一次出题**即可；成片或几十 LSB = "
          "采集本身坏了，先查机位与配置副本，别怀疑 GT 侧");
}

/// 跑一臂的全部遍数并做完确定性断言。
GiAbArmShots captureArmAllPasses(GiAbArm arm)
{
    GiAbArmShots shots;
    for (uint32_t p = 0; p < shots.pass.size(); ++p)
        shots.pass[p] = captureGiAbArm(arm, p);
    requireArmDeterminism(arm, shots);
    return shots;
}

/// 逐机位配对：读两侧图 + 差异度量。差异像素 = 0 的机位一次性收集后抛（rc=3）。
void buildPairs(GiAbSession& s)
{
    std::string zero;
    for (size_t k = 0; k < s.bake.size(); ++k) {
        GiAbKeyEntry e;
        e.pair = static_cast<uint32_t>(k + 1);
        e.pose = static_cast<uint32_t>(k);
        e.gtOnLeft = s.gtLeft[k];
        e.diff = giAbMeasureDiff(s.bake[k], s.gt[k]);  // 尺寸/类型不符在这里抛
        if (s.width == 0) {
            s.width = e.diff.width;
            s.height = e.diff.height;
        }
        if (e.diff.diffPixels == 0)
            zero += (zero.empty() ? "" : ", ") + std::to_string(k);
        s.entries.push_back(e);
    }
    if (!zero.empty())
        throw std::runtime_error("gi-ab: 机位 " + zero + " 的 bake 与 gt **逐位相同**（差异像素 0）"
            "——门没生效：direct_gt 没注入 / 纹理没装 / 两臂读的是同一份配置。出的是两张一样的图，"
            "配对没有意义");
}

/// 写一张配对图（并排 + 左右单张）。左右由 `gtOnLeft` 决定，**图上不留任何侧别标记**。
void writePairArtifacts(const GiAbSession& s, const GiAbKeyEntry& e)
{
    const cv::Mat& left = e.gtOnLeft ? s.gt[e.pose] : s.bake[e.pose];
    const cv::Mat& right = e.gtOnLeft ? s.bake[e.pose] : s.gt[e.pose];
    const fs::path dir = giAbPairsDir();
    std::error_code ec;
    fs::create_directories(dir, ec);
    const auto write = [&dir](const char* name, const cv::Mat& img) {
        if (!cv::imwrite((dir / name).string(), img))
            throw std::runtime_error("gi-ab: 写不出 " + (dir / name).string());
    };
    char name[64];
    std::snprintf(name, sizeof name, "pair_%02u.png", e.pair);
    write(name, giAbSideBySide(left, right));
    std::snprintf(name, sizeof name, "pair_%02u_L.png", e.pair);
    write(name, left);
    std::snprintf(name, sizeof name, "pair_%02u_R.png", e.pair);
    write(name, right);
}

/// 本仪器交付物（key.json / README）的写文件：失败抛且文案点名 `gi-ab`。
/// ⚠ 这是第 6 份写文件副本，**不在本批清单内**（任务只点名 5 份）。它原名 `writeTextFile`，与本批
///   新增的 `imgqa_io.h::writeTextFile` 同名 ⟹ 一个 TU 里两个同名写函数（本份住匿名 namespace
///   会遮住外层那份，编得过但没人会去看绑定的是谁）。先改名消除冲突，**行为一字未改**；
///   下一批合并时要带上前缀（本份文案 = "gi-ab: 写不出 "，与共用层的 "写不进文件: " 不同）。
void writeGiAbTextFile(const std::string& path, const std::string& text)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        throw std::runtime_error("gi-ab: 写不出 " + path);
    out << text;
}

void writeArtifacts(GiAbSession& s)
{
    for (const auto& e : s.entries)
        writePairArtifacts(s, e);
    GiAbKeyFile key;
    key.seed = kGiAbSeed;
    key.poseCount = static_cast<uint32_t>(s.entries.size());
    key.gtLeftCount = static_cast<uint32_t>(std::count(s.gtLeft.begin(), s.gtLeft.end(), true));
    key.sideWidth = s.width;
    key.sideHeight = s.height;
    key.seamPx = kGiAbSeamPx;
    key.pairs = s.entries;
    writeGiAbTextFile(giAbKeyPath(), giAbKeyJson(key));
    writeGiAbTextFile(giAbReadmePath(), giAbReadmeText());
}

/**
 * 交付物自洽（J1）：**从盘上重读**配对图与答案键，而不是相信内存里那一份。
 *
 * 键与图错位是这台仪器最贵的失效——人答的是图、算分吃的是键，两者错位时两边都「看起来正常」，
 * 而命中率会被系统地挪动（最坏形态：恰好全答反，读成「GT 明显更差」）。所以这里逐对验：
 * 画布尺寸 = 2W+缝、左半与 `_L` 逐像素相同、右半与 `_R` 逐像素相同、两侧不逐位相同、
 * GT 在左的张数 = 一半。
 */
[[nodiscard]] Verdict judgeArtifacts(const GiAbSession& s)
{
    const GiAbKeyFile key = giAbReadKey(giAbKeyPath());
    std::string bad;
    const auto note = [&bad](const std::string& what, uint32_t pair) {
        bad += (bad.empty() ? "" : "; ") + what + "#" + std::to_string(pair);
    };
    for (const auto& e : key.pairs) {
        const fs::path dir = giAbPairsDir();
        char name[64];
        std::snprintf(name, sizeof name, "pair_%02u.png", e.pair);
        const cv::Mat canvas = readPngBgr((dir / name).string());
        std::snprintf(name, sizeof name, "pair_%02u_L.png", e.pair);
        const cv::Mat left = readPngBgr((dir / name).string());
        std::snprintf(name, sizeof name, "pair_%02u_R.png", e.pair);
        const cv::Mat right = readPngBgr((dir / name).string());
        if (canvas.cols != giAbPairCanvasWidth(s.width) || canvas.rows != s.height)
            note("画布尺寸", e.pair);
        else if (cv::countNonZero(anyChannelDiff(canvas.colRange(0, s.width), left)) != 0)
            note("左半与 _L 不同", e.pair);
        else if (cv::countNonZero(
                     anyChannelDiff(canvas.colRange(s.width + kGiAbSeamPx, canvas.cols), right))
            != 0)
            note("右半与 _R 不同", e.pair);
        if (giAbMeasureDiff(left, right).diffPixels == 0)
            note("两侧逐位相同", e.pair);
    }
    const size_t leftCount = static_cast<size_t>(
        std::count_if(key.pairs.begin(), key.pairs.end(),
            [](const GiAbKeyEntry& e) { return e.gtOnLeft; }));
    const bool balanced = leftCount * 2 == key.pairs.size();
    const bool ok = bad.empty() && key.pairs.size() == s.entries.size() && balanced
        && key.gtLeftCount == leftCount;
    const std::string observed = (bad.empty()
            ? std::to_string(key.pairs.size()) + " 对齐全（画布 "
                + std::to_string(giAbPairCanvasWidth(s.width)) + "x" + std::to_string(s.height)
                + "，左右半与单张逐像素相同，每对差异像素 > 0）"
            : "交付物不自洽：" + bad)
        + "；GT 在左 " + std::to_string(leftCount) + "/" + std::to_string(key.pairs.size())
        + (balanced ? "（恰好一半）" : "（**不是**一半：随机化失衡，猜多数就能拿高分）");
    return verdictFor("gi-ab-pairs", ok, observed);
}

[[nodiscard]] Verdict judgeArms(const std::array<GiAbArmShots, 2>& arms, size_t posesPerArm)
{
    std::string obs;
    bool ok = true;
    const GiAbArm which[2] = {GiAbArm::Bake, GiAbArm::Gt};
    for (size_t a = 0; a < arms.size(); ++a) {
        const size_t distinct = distinctShotCount(arms[a].pass[0]);
        ok = ok && distinct == posesPerArm;
        obs += (a == 0 ? "" : "；") + std::string(giAbArmName(which[a])) + " 臂互不相同 "
            + std::to_string(distinct) + "/" + std::to_string(posesPerArm);
    }
    obs += "；各遍逐位相同（不同 ⟹ 已 rc=3 退出，走不到这条绿）";
    return verdictFor("gi-ab-arms", ok, obs);
}

void printPairTable(const GiAbSession& s)
{
    // 列宽用**显示列**（`giAbPadCells`）：表头是中文，`%-Ns` 数节宽会把表头与数据错开，
    // 而这张表是出题端唯一给人读的输出（左右两列的语义读错 = 把「哪边是 GT」读反）。
    std::printf("\n  %s%s%s%s%s\n", giAbPadCells("pair", 6).c_str(),
        giAbPadCells("pose", 6).c_str(), giAbPadCells("差异像素占比", 15).c_str(),
        giAbPadCells("最大LSB", 9).c_str(), giAbPadCells("左右已随机", 11).c_str());
    for (const auto& e : s.entries) {
        char pct[32];
        std::snprintf(pct, sizeof pct, "%.4f%%", 100.0 * e.diff.diffFraction);
        char lsb[16];
        std::snprintf(lsb, sizeof lsb, "%d", e.diff.maxLsb);
        std::printf("  %s%s%s%s%s\n", giAbPadCells(std::to_string(e.pair), 6).c_str(),
            giAbPadCells(std::to_string(e.pose), 6).c_str(), giAbPadCells(pct, 15).c_str(),
            giAbPadCells(lsb, 9).c_str(),
            // 🔴 最后一列只说「这一对参与过随机化」，**不打印哪边是 GT**：终端前看见的人
            //   也是被试。真值只在 key.json 里，等答完才由 `gi-ab-score` 揭示。
            giAbPadCells("✓", 11).c_str());
    }
    const size_t leftCount = static_cast<size_t>(
        std::count_if(s.gtLeft.begin(), s.gtLeft.end(), [](bool b) { return b; }));
    std::printf("  左右随机：seed = %llu，GT 在左 %zu/%zu（具体哪几张不打印）\n",
        static_cast<unsigned long long>(kGiAbSeed), leftCount, s.gtLeft.size());
}

/// 把一臂第一遍的 12 张 PNG 读进内存（确定性已验过，取哪一遍都一样；固定取第 0 遍）。
void loadArmImages(const GiAbArmShots& shots, std::vector<cv::Mat>& out)
{
    for (const auto& p : shots.pass[0])
        out.push_back(readPngBgr(p));
}

/// 四趟会话跑完之后必须没有残留的 rgl 进程（`/quit` 没走干净 = 下一次起跑被单实例守卫拒，
/// 而那条报错会指向「有残留」而不是「上一台没退干净」，指错人）。
void requireNoEngineLeft()
{
    if (std::system("pgrep -x rgl >/dev/null 2>&1") != 0)
        return;
    throw std::runtime_error("gi-ab: 采集跑完了但还有 rgl 进程活着——Engine 的 /quit 没走干净，"
        "先 pgrep -x rgl 看是谁（残留会让下一次起跑被单实例守卫拒跑）");
}

}  // namespace

int cmdGiAb()
{
    const auto t0 = Clock::now();
    std::printf("gi-ab —— 2AFC 盲选仪出题端：出厂 bake vs 真 GT 的同机位配对图（判据由人答）\n");
    std::printf("  冻结配置 = %s\n  （bake 臂原样；GT 臂 = 副本注入 direct_gt = true）\n",
        giAbFrozenConfigDir().c_str());

    // 前置自检先于跑引擎（「这次测量没有意义」不配报 PASS）。
    requireGiAbConfigSemantics(loadGiAbConfigFacts(giAbFrozenConfigDir()), GiAbArm::Bake,
        giAbFrozenConfigDir());
    std::printf("  ✓ 冻结配置语义成立（rpc / headless / rtgi.enabled / rtgi.reference 全开，"
        "direct_gt 缺省或 false，fov 与 camera.lua 对上）\n");

    clearGiAbStaleArtifacts();
    std::array<GiAbArmShots, 2> arms;
    arms[0] = captureArmAllPasses(GiAbArm::Bake);
    arms[1] = captureArmAllPasses(GiAbArm::Gt);
    requireNoEngineLeft();

    GiAbSession s;
    loadArmImages(arms[0], s.bake);
    loadArmImages(arms[1], s.gt);
    s.gtLeft = giAbBalancedLeft(kGiAbSeed, kGiAbPoseCount, kGiAbPoseCount / 2);
    buildPairs(s);
    writeArtifacts(s);
    printPairTable(s);

    std::vector<Verdict> vs;
    vs.push_back(judgeArtifacts(s));
    vs.push_back(judgeArms(arms, s.bake.size()));
    std::printf("\n");
    for (const auto& v : vs)
        std::printf("  %s\n", v.line().c_str());
    for (const auto& v : vs)
        std::printf("\n  [%s] 容差理由: %s\n", v.name.c_str(), v.whyTol.c_str());

    logCall("gi-ab", {{"seed", std::to_string(kGiAbSeed)},
        {"poses", std::to_string(kGiAbPoseCount)},
        {"pairs", std::to_string(s.entries.size())},
        {"gtLeft", std::to_string(std::count(s.gtLeft.begin(), s.gtLeft.end(), true))},
        {"side", std::to_string(s.width) + "x" + std::to_string(s.height)},
        {"secs", std::to_string(secondsSince(t0))}}, vs);
    const bool ok = std::all_of(vs.begin(), vs.end(), [](const Verdict& v) { return v.ok; });
    std::printf("\n%s\n  配对图：%s\n  答案键：%s\n  作答文件：%s（工具不写它，等人答）\n  总耗时 %.1f s\n",
        ok ? "全部判据绿" : "有判据红（正文点名先查哪一层）", giAbPairsDir().c_str(),
        giAbKeyPath().c_str(), giAbAnswersPath().c_str(), secondsSince(t0));
    return ok ? 0 : 1;
}

}  // namespace RGL::imgqa
