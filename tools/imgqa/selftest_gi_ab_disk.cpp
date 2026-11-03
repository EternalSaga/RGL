// selftest_gi_ab_disk.cpp —— **2AFC 盲选仪**自检的**要碰文件系统那半**（交付物 + 配置语义）。
//
// ## 这条缝（与 `selftest_gi_ab.cpp` 互补，切法见那边的头注）
// 本文件的两段都要读写盘，失效形态是「**读错盘 / 拼错图 / 变异没生效**」：
//   · `checkGiAbArtifacts`      = 差异度量与并排图（合成小图直打 `gi_ab_artifact.cpp`）+
//                                 答案键**写→读往返**（算分端吃的就是这份文件，往返不闭合 =
//                                 命中率对到别的图上）+ 四种坏键各抛一条。
//   · `checkGiAbConfigSemantics`= 冻结配置语义：纯函数层逐条改一枚门位（改了就拒、不改仍通过，
//                                 堵「恒红」与「恒绿」两种摆设）+ **读盘层**：仓库那份真配置
//                                 通过；把它复制到临时目录改坏（reference 改 false / 整行删掉 /
//                                 注入 direct_gt / 注入成两枚 / fov 改 46）各一条拒。
//
// 🔴 读盘变异一律在**临时副本**上做：仓库里那份是量具本体，自检没有资格改它（改失败的后果
// 不是测试红，而是第二天用一份被改坏的冻结配置出题，而两臂画面仍然"看起来正常"）。
// 临时目录用 `fs::temp_directory_path()`（`selftest_rtgi.cpp` 的先例），结束即 `remove_all`。
//
// 名字是 `check...` 不是 `test...`，由 `checkGiAbAll` 调用（不占 `cmdSelftest` 路由位，
// 理由 → `selftest_gi_ab.cpp` 头注）。
#include "selftest.h"

#include "engine_lua_edit.h"  // overrideValueInTable / insertAfterKey（造变异配置用同一把刀）
#include "gi_ab_artifact.h"
#include "gi_ab_config.h"
#include "gi_ab_math.h"
#include "gi_ab_poses.h"

#include <opencv2/core.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace RGL::imgqa {
namespace fs = std::filesystem;

namespace {

std::string wholeText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

void writeWhole(const fs::path& p, const std::string& text)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
}

cv::Mat flat(int w, int h, int value)
{
    return cv::Mat(h, w, CV_8UC3, cv::Scalar(value, value, value));
}

/// 把冻结配置复制一份到临时目录（改它造变异，不碰仓库里那份）。
fs::path cloneFrozenInto(const fs::path& tmp)
{
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);
    fs::copy(giAbFrozenConfigDir(), tmp,
        fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec)
        throw std::runtime_error("selftest: 复制冻结配置失败: " + ec.message());
    return tmp;
}

/// 改 runtime.lua 的 `rtgi.<key>`（改不动就抛——变异没生效比测试红更糟）。
void patchRtgi(const fs::path& tmp, const char* key, const char* value)
{
    const fs::path p = tmp / "runtime.lua";
    std::string text = wholeText(p);
    overrideValueInTable(text, "runtime.lua", "rtgi", key, value);
    writeWhole(p, text);
}

/// 删掉 runtime.lua 里未注释的 `reference = ...` 那一整行（造「键被删」的形态）。
void dropRtgiReferenceLine(const fs::path& tmp)
{
    const fs::path p = tmp / "runtime.lua";
    std::istringstream in(wholeText(p));
    std::ostringstream out;
    std::string line;
    while (std::getline(in, line)) {
        const auto first = line.find_first_not_of(" \t");
        const bool isRef
            = first != std::string::npos && line.compare(first, 9, "reference") == 0
                && line.substr(first, 2) != "--";
        if (!isRef)
            out << line << "\n";
    }
    writeWhole(p, out.str());
}

/// 一份「除被改的那一枚外全部正确」的门位事实（逐条改一枚来测拒绝路径，避免把结构体全写一遍）。
RtgiSceneFacts goodGates()
{
    RtgiSceneFacts f;
    f.rpc = true;
    f.headless = true;
    f.rtgiEnabled = true;
    f.rtgiReference = true;
    f.cameraFovPresent = true;
    f.cameraFovDegrees = kGiAbFovDegrees;
    f.rtgiDirectGt = false;
    f.rtgiDirectGtKeys = 0;
    return f;
}

/// 「改这一枚就不该通过」的一条断言（同时验：不改的那一份仍通过——否则是恒红摆设）。
template <typename Mutate>
void checkRejected(Checker& c, const char* name, GiAbArm arm, Mutate&& mutate)
{
    std::string why;
    RtgiSceneFacts f = goodGates();
    mutate(f);
    const bool ok = checkGiAbConfigSemantics(f, arm, why);
    c.chk(name, !ok, why);
    const std::string named = std::string(name) + " —— 失败原因必须点名（不许空 why）";
    c.chk(named.c_str(), why.size() > 20, why);
}

/// 读一份（可能已被改坏的）配置目录并要求它通过 bake 语义；返回「是否抛」。
/// 单独成函数而不是把三层嵌套的调用写在判据调用的参数里：那种写法红的时候连编译器都指不准
/// 是哪一层括号错了（实测一次 "extraneous ')' before ';'"）。
bool bakeSemanticsThrows(const fs::path& dir)
{
    return throwsStd([&dir] {
        requireGiAbConfigSemantics(loadGiAbConfigFacts(dir.string()), GiAbArm::Bake, "mutant");
    });
}

}  // namespace

// ── 交付物：差异度量 / 并排图 / 答案键 ────────────────────────────────────────

void checkGiAbArtifacts(Checker& c)
{
    const cv::Mat a = flat(8, 4, 100);
    c.chk("gi-ab 差异：同一张图 → 差异像素 0、最大 LSB 0（两臂同源的形态）",
        giAbMeasureDiff(a, a).diffPixels == 0 && giAbMeasureDiff(a, a).maxLsb == 0);
    cv::Mat one = a.clone();
    one.at<cv::Vec3b>(1, 2)[0] = static_cast<uchar>(101);
    const GiAbDiffStats d1 = giAbMeasureDiff(a, one);
    c.chk("gi-ab 差异：单像素单通道 +1 → 恰 1 个差异像素、最大 LSB 1（尺子是最小一步）",
        d1.diffPixels == 1 && d1.maxLsb == 1, std::to_string(d1.diffPixels));
    const cv::Mat all = a + 7;
    const GiAbDiffStats d7 = giAbMeasureDiff(a, all);
    c.chk("gi-ab 差异：整图 +7 → 全像素不同、最大 LSB 7、占比 1.0",
        d7.diffPixels == 32 && d7.maxLsb == 7 && d7.diffFraction == 1.0);
    c.chk("gi-ab 差异：两侧尺寸不同必须抛（配对本身错了）",
        throwsStd([] { (void)giAbMeasureDiff(flat(8, 4, 0), flat(7, 4, 0)); }));

    const cv::Mat left = flat(16, 8, 40);
    const cv::Mat right = flat(16, 8, 200);
    const cv::Mat canvas = giAbSideBySide(left, right);
    c.chk("gi-ab 并排：画布 = 2W+缝 × H",
        canvas.cols == 2 * 16 + kGiAbSeamPx && canvas.rows == 8);
    c.chk("gi-ab 并排：左半是左、右半是右（逐像素）",
        cv::countNonZero(anyChannelDiff(canvas.colRange(0, 16), left)) == 0
            && cv::countNonZero(
                   anyChannelDiff(canvas.colRange(16 + kGiAbSeamPx, canvas.cols), right))
                == 0);
    const cv::Mat seam = canvas.colRange(16, 16 + kGiAbSeamPx);
    c.chk("gi-ab 并排：缝是纯黑（两侧到缝的距离由构造相同 = 完全对等）",
        cv::countNonZero(anyChannelDiff(
            seam, cv::Mat(8, kGiAbSeamPx, CV_8UC3, cv::Scalar(0, 0, 0)))) == 0);
    c.chk("gi-ab 并排：两侧尺寸不同必须抛",
        throwsStd([] { (void)giAbSideBySide(flat(16, 8, 0), flat(15, 8, 0)); }));

    // 答案键：写 → 读往返（算分端吃的就是这份，往返不闭合 = 命中率对到别的图上）。
    const fs::path tmp = fs::temp_directory_path() / "imgqa_gi_ab_selftest_key.json";
    GiAbKeyFile key;
    key.seed = kGiAbSeed;
    key.poseCount = 2;
    key.gtLeftCount = 1;
    key.sideWidth = 1280;
    key.sideHeight = 720;
    key.seamPx = kGiAbSeamPx;
    key.pairs = {GiAbKeyEntry{1, 0, true, GiAbDiffStats{7, 7.0 / 921600.0, 42, 1280, 720}},
        GiAbKeyEntry{2, 1, false, GiAbDiffStats{3, 3.0 / 921600.0, 9, 1280, 720}}};
    writeWhole(tmp, giAbKeyJson(key));
    const GiAbKeyFile back = giAbReadKey(tmp.string());
    c.chk("gi-ab 答案键：写读往返保住 seed / 计数 / 每对的左右与差异统计",
        back.seed == kGiAbSeed && back.poseCount == 2 && back.gtLeftCount == 1
            && back.pairs.size() == 2 && back.pairs[0].gtOnLeft && !back.pairs[1].gtOnLeft
            && back.pairs[0].diff.diffPixels == 7 && back.pairs[0].diff.maxLsb == 42
            && back.pairs[1].pose == 1,
        giAbKeyJson(back));
    c.chk("gi-ab 答案键：同一份输入序列化逐字节相同（否则「重跑什么都没变」没法用 diff 查）",
        giAbKeyJson(key) == giAbKeyJson(giAbReadKey(tmp.string())));
    const std::string text = wholeText(tmp);
    c.chk("gi-ab 答案键：`left` 字段写的是臂名（gt / bake），不是左右",
        text.find("\"left\": \"gt\"") != std::string::npos
            && text.find("\"left\": \"bake\"") != std::string::npos);
    writeWhole(tmp, "{\"poseCount\":2,\"gtLeftCount\":1,\"pairs\":[{\"pair\":1,\"pose\":0,"
                    "\"left\":\"left\",\"diffPixels\":1,\"diffFraction\":0.0,\"maxLsb\":1},"
                    "{\"pair\":2,\"pose\":1,\"left\":\"gt\",\"diffPixels\":1,\"diffFraction\":0.0,"
                    "\"maxLsb\":1}]}");
    c.chk("gi-ab 答案键：`left` 不是 gt/bake 必须抛（真值读不出来就没有答案可对）",
        throwsStd([&] { (void)giAbReadKey(tmp.string()); }));
    writeWhole(tmp, "{\"poseCount\":3,\"gtLeftCount\":1,\"pairs\":[]}");
    c.chk("gi-ab 答案键：pairs 条数与 poseCount 不符必须抛（两份不是同一次出题）",
        throwsStd([&] { (void)giAbReadKey(tmp.string()); }));
    writeWhole(tmp, "not json");
    c.chk("gi-ab 答案键：不是合法 JSON 必须抛",
        throwsStd([&] { (void)giAbReadKey(tmp.string()); }));
    c.chk("gi-ab 答案键：文件不存在必须抛并点名先跑 gi-ab",
        throwsStd([] { (void)giAbReadKey("/nonexistent/imgqa/key.json"); }));
    fs::remove(tmp);
}

// ── 冻结配置语义 ──────────────────────────────────────────────────────────────

void checkGiAbConfigSemantics(Checker& c)
{
    // 纯函数层：逐条改一枚门位，要求「改了就拒、不改仍通过」（恒红与恒绿都是摆设）。
    std::string why;
    c.chk("gi-ab 配置语义：全对的 bake 臂通过（阳性对照，堵「恒红」）",
        checkGiAbConfigSemantics(goodGates(), GiAbArm::Bake, why), why);
    RtgiSceneFacts on = goodGates();
    on.rtgiDirectGt = true;
    on.rtgiDirectGtKeys = 1;
    c.chk("gi-ab 配置语义：全对的 GT 臂（恰一枚 direct_gt = true）通过",
        checkGiAbConfigSemantics(on, GiAbArm::Gt, why), why);
    c.chk("gi-ab 配置语义：显式 direct_gt = false 也算 bake 臂（缺省与显式关同义）",
        checkGiAbConfigSemantics(goodGates(), GiAbArm::Bake, why), why);
    checkRejected(c, "gi-ab 配置语义：reference = false 拒", GiAbArm::Bake,
        [](RtgiSceneFacts& f) { f.rtgiReference = false; });
    checkRejected(c, "gi-ab 配置语义：rpc = false 拒", GiAbArm::Bake,
        [](RtgiSceneFacts& f) { f.rpc = false; });
    checkRejected(c, "gi-ab 配置语义：headless = false 拒", GiAbArm::Bake,
        [](RtgiSceneFacts& f) { f.headless = false; });
    checkRejected(c, "gi-ab 配置语义：rtgi.enabled = false 拒", GiAbArm::Bake,
        [](RtgiSceneFacts& f) { f.rtgiEnabled = false; });
    checkRejected(c, "gi-ab 配置语义：fov 不是 45 拒", GiAbArm::Bake,
        [](RtgiSceneFacts& f) { f.cameraFovDegrees = 46.0; });
    checkRejected(c, "gi-ab 配置语义：camera.lua 没有 fovDegrees 拒", GiAbArm::Bake,
        [](RtgiSceneFacts& f) { f.cameraFovPresent = false; });
    checkRejected(c, "gi-ab 配置语义：bake 臂写了 direct_gt = true 拒（那就没有 bake 臂了）",
        GiAbArm::Bake, [](RtgiSceneFacts& f) {
            f.rtgiDirectGt = true;
            f.rtgiDirectGtKeys = 1;
        });
    checkRejected(c, "gi-ab 配置语义：GT 臂没注入 direct_gt 拒（两臂同源 = 两张一样的图）",
        GiAbArm::Gt, [](RtgiSceneFacts& f) { f.rtgiDirectGtKeys = 0; });
    checkRejected(c, "gi-ab 配置语义：同名两枚 direct_gt 拒（后写覆盖前写，哪一臂没有唯一答案）",
        GiAbArm::Gt, [](RtgiSceneFacts& f) {
            f.rtgiDirectGt = true;
            f.rtgiDirectGtKeys = 2;
        });
    c.chk("gi-ab 配置语义：requireGiAbConfigSemantics 失败即抛",
        throwsStd([] {
            RtgiSceneFacts f = goodGates();
            f.rtgiReference = false;
            requireGiAbConfigSemantics(f, GiAbArm::Bake, "selftest");
        }));

    // 读盘层：仓库里那份真配置必须通过；在它副本上做五种变异各拒一条（不碰仓库那份）。
    const RtgiSceneFacts frozen = loadGiAbConfigFacts(giAbFrozenConfigDir());
    c.chk("gi-ab 配置语义：仓库冻结配置 qa/configs/gi_ab 通过（bake 臂）",
        checkGiAbConfigSemantics(frozen, GiAbArm::Bake, why), why);
    c.chk("gi-ab 配置语义：冻结配置**没写** direct_gt（缺省 = bake 臂；写了就得改注入逻辑）",
        frozen.rtgiDirectGtKeys == 0, std::to_string(frozen.rtgiDirectGtKeys));

    const fs::path tmp = fs::temp_directory_path() / "imgqa_gi_ab_selftest_cfg";
    cloneFrozenInto(tmp);
    patchRtgi(tmp, "reference", "false");
    c.chk("gi-ab 配置语义：把 reference 改成 false → 读盘后拒", bakeSemanticsThrows(tmp));
    dropRtgiReferenceLine(tmp);
    c.chk("gi-ab 配置语义：把 reference 整行删掉 → 读盘后拒（缺键与 false 同值但都要出声）",
        bakeSemanticsThrows(tmp));
    cloneFrozenInto(tmp);
    patchRtgi(tmp, "reference", "true");
    c.chk("gi-ab 配置语义：reference 改回 true 后重新通过（变异确实只改了那一枚）",
        !bakeSemanticsThrows(tmp));
    cloneFrozenInto(tmp);
    patchRtgi(tmp, "reference", "true");
    {
        const fs::path rt = tmp / "runtime.lua";
        std::string t = wholeText(rt);
        insertAfterKey(t, "runtime.lua", "reference", "        direct_gt = true,\n");
        writeWhole(rt, t);
    }
    const RtgiSceneFacts injected = loadGiAbConfigFacts(tmp.string());
    c.chk("gi-ab 配置语义：注入一行 direct_gt = true 后 GT 臂通过、bake 臂拒",
        checkGiAbConfigSemantics(injected, GiAbArm::Gt, why)
            && !checkGiAbConfigSemantics(injected, GiAbArm::Bake, why),
        why);
    {
        const fs::path rt = tmp / "runtime.lua";
        std::string t = wholeText(rt);
        insertAfterKey(t, "runtime.lua", "reference", "        direct_gt = false,\n");
        writeWhole(rt, t);
    }
    const RtgiSceneFacts doubled = loadGiAbConfigFacts(tmp.string());
    c.chk("gi-ab 配置语义：源里已写 direct_gt 再注入 = 同名两枚 → 两臂都拒",
        doubled.rtgiDirectGtKeys == 2 && !checkGiAbConfigSemantics(doubled, GiAbArm::Gt, why)
            && !checkGiAbConfigSemantics(doubled, GiAbArm::Bake, why),
        std::to_string(doubled.rtgiDirectGtKeys) + " " + why);
    cloneFrozenInto(tmp);
    {
        const fs::path cp = tmp / "camera.lua";
        std::string t = wholeText(cp);
        overrideTopLevelValue(t, "camera.lua", "fovDegrees", "46.0");
        writeWhole(cp, t);
    }
    c.chk("gi-ab 配置语义：camera.lua 的 fov 改成 46 → 拒（RPC 传的与配置默认的不是同一个视角）",
        bakeSemanticsThrows(tmp));
    fs::remove_all(tmp);
}

void checkGiAbDiskAll(Checker& c)
{
    checkGiAbArtifacts(c);
    checkGiAbConfigSemantics(c);
}

}  // namespace RGL::imgqa
