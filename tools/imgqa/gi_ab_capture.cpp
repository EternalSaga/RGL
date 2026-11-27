// gi_ab_capture.cpp —— 2AFC 采集层实现（缝与红线 → gi_ab_capture.h）。
#include "gi_ab_capture.h"

#include "engine_lua_edit.h"  // insertAfterKey
#include "gi_ab_poses.h"
#include "imgqa.h"
#include "readback.h"         // ReadbackBundle（`Engine::readback` 的返回型在 imgqa.h 里只是前置声明）
#include "imgqa_lua_data.h"  // parseLuaFile（插入前的锚点计数）

#include <chrono>
#include <cstdio>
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

/// 读文本 / 写字本（失败即抛，消息点名文件）。
/// 🔴 为什么不复用 `gi_gt_capture.cpp` 的 `readGiGtFileText`：那份的报错写死
/// 「gi-gt: 读不到文件 …」，2AFC 用它会把排查者送到另一台仪器那里去（归因指错人）。
/// 两份都是 6 行 I/O 样板，**判据口径**没有任何一份住在里面——复制的是样板，不是口径。
std::string readText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("gi-ab: 读不到文件 " + p.string());
    return {std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

void writeText(const fs::path& p, const std::string& text)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out)
        throw std::runtime_error("gi-ab: 写不进文件 " + p.string());
    out << text;
}

/// `rtgi` 表里某枚键出现了几次。表不在 = 抛。
///
/// 🔴 **必须数文本**：真 Lua 会把同名键折叠成最后一条，`LuaValue::names` 上「两枚 reference」
/// 永远只看见 1 枚——那会让「锚不唯一则拒注入」这条守卫静默失效（2026-11-12 从子集解析器
/// 换到 lua_cpp 时实测）。`countTableKeyHits` 与覆写器同一套表跨度/注释口径。
uint32_t countRtgiKey(const fs::path& runtimeLua, const char* key)
{
    const LuaValue root = parseLuaFile(runtimeLua.string());
    const LuaValue* rtgi = root.find("rtgi");
    if (rtgi == nullptr || rtgi->kind != LuaValue::Kind::Table)
        throw std::runtime_error("gi-ab: 副本 runtime.lua 里没有 `rtgi` 表——注入的锚点"
            "（`reference = true,`）根本不存在，插进去的键不会属于这张表："
            + runtimeLua.string());
    return static_cast<uint32_t>(
        countTableKeyHits(readText(runtimeLua), "rtgi", key, "runtime.lua"));
}

/// 整份复制冻结目录到副本目录（先删旧的：上一轮 GT 臂注入的 `direct_gt` 留在 bake 臂副本里
/// = bake 臂静默变成 GT 臂，而两臂的图逐位相同是唯一暴露途径）。
void copyFrozenInto(const fs::path& dst)
{
    const fs::path src = giAbFrozenConfigDir();
    if (!fs::is_directory(src))
        throw std::runtime_error("gi-ab: 找不到冻结配置目录 " + src.string()
            + "——两臂的配置都从它复制，没有它无从可测");
    std::error_code ec;
    fs::remove_all(dst, ec);
    fs::create_directories(dst, ec);
    fs::copy(src, dst, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec)
        throw std::runtime_error("gi-ab: 复制冻结配置到 " + dst.string() + " 失败: " + ec.message());
}

/// GT 臂的注入：在 `rtgi` 表的 `reference = true,` 之后插一行 `direct_gt = true,`。
/// 插入**前**数锚（命中 ≠ 1 即 FAIL）：`insertAfterKey` 取的是全文件第一条未注释的同名行，
/// 锚不唯一时"插到哪"就不是我们能决定的事了。插入**后**的读回验在调用侧（stageGiAbConfig）。
void injectDirectGt(const fs::path& runtimeLua)
{
    const uint32_t anchors = countRtgiKey(runtimeLua, "reference");
    if (anchors != 1)
        throw std::runtime_error("gi-ab: 副本 runtime.lua 的 `rtgi` 表里 `reference` 命中 "
            + std::to_string(anchors) + " 次（期望恰 1）——它是 direct_gt 注入行的锚，"
              "锚不唯一时插入位置由不了我们，两臂的差异也就无从保证");
    std::string text = readText(runtimeLua);
    insertAfterKey(text, "runtime.lua", "reference", "        direct_gt = true,\n");
    writeText(runtimeLua, text);
}

/// 一个机位的一次采集（GT 臂多两步：`/readback` 缓存 + `/gt-direct` 安装纹理）。
/// 出图名 = `gi_ab/<arm>_p<pass>/pose_<k>`（`Engine::shot` 再加 `screenshots/imgqa_` 前缀）：
/// 臂、遍、机位三段全在路径里，两遍逐位比对与配对两侧都靠它寻图，不靠调用顺序记状态。
void captureOnePose(Engine& eng, GiAbArm arm, uint32_t pass, size_t poseIndex,
    const GiAbPose& pose, std::vector<std::string>& shots)
{
    Engine::Camera cam;
    cam.position = pose.position;
    cam.target = pose.target;
    cam.fovDegrees = kGiAbFovDegrees;  // 与 camera.lua 对账过（gi_ab_config.cpp）
    eng.setCamera(cam);
    eng.advanceFrames(kGiAbWarmFrames);
    if (arm == GiAbArm::Gt) {
        // 目录名带机位号：`/gt-direct` 吃的是**最近一次** `/readback` 的缓存，同机位配对
        // 要求这两次请求之间没有别的 readback 插进来。
        // 🔴 这里只要它的**副作用**（把这一帧的 position/normal 缓存进引擎），回包不消费：
        //   2AFC 出的是后缓冲 PNG，不是逐像素数值对拍（那是 `gi-gt` 的口径）。刻意不写
        //   `auto rb = ...` 再 (void)rb：留一个用不到的名字，下一个人会以为它被检查过。
        (void)eng.readback(std::string(kGiAbOutRoot) + "/rb_" + giAbArmName(arm) + "_"
            + std::to_string(poseIndex));
        const GtDirectBundle gd = eng.gtDirect();
        if (!gd.directGtInstalled)
            throw std::runtime_error(std::string("gi-ab: /gt-direct 回包 directGtInstalled=false")
                + "（机位 " + std::to_string(poseIndex) + "）——GT 文件落盘了但没装进 "
                  "light.frag binding 47 的屏幕纹理 ⟹ 这一帧的 GI 项不是真 GT，两臂同源。"
                  "先查是否非 deferred 装配（那张纹理只在 deferred 图里建）");
        eng.advanceFrames(kGiAbGtSettleFrames);
    }
    shots.push_back(eng.shot(std::string(kGiAbOutRoot) + "/" + giAbArmName(arm) + "_p"
        + std::to_string(pass) + "/pose_" + std::to_string(poseIndex)));
}

}  // namespace

std::string giAbStagedConfigDir(GiAbArm arm)
{
    // path 在Windows 的 string_type 是 wstring，不能隐式转成 std::string；
    // generic_string() 还顺手固定正斜杠（配置目录的对外口径）。
    return (fs::path(buildRglDir()) / kGiAbOutRoot
        / (arm == GiAbArm::Gt ? kGiAbCfgOnDir : kGiAbCfgOffDir)).generic_string();
}

std::string stageGiAbConfig(GiAbArm arm)
{
    const fs::path dst = giAbStagedConfigDir(arm);
    copyFrozenInto(dst);
    if (arm == GiAbArm::Gt)
        injectDirectGt(dst / "runtime.lua");
    // 🔴 写后读回自检（不是"写了就信"）：重新按语义读这份**副本**，期望它正是该臂该有的样子。
    // 插入没落进 `rtgi` / 落成了同名两枚 / 副本没写进去 —— 三种失效都在这里抛，而不是
    // 跑到引擎里去出两张一样的图。
    requireGiAbConfigSemantics(loadGiAbConfigFacts(dst.string()), arm, dst.string());
    return dst.string();
}

GiAbShots captureGiAbArm(GiAbArm arm, uint32_t pass)
{
    const std::string cfg = stageGiAbConfig(arm);
    const auto t0 = Clock::now();
    std::printf("  跑 %s 臂 第 %u 遍（%s）\n", giAbArmName(arm), pass, cfg.c_str());
    std::fflush(stdout);
    GiAbShots shots;
    {
        Engine eng(cfg);  // 作用域结束 = /quit（一臂一遍 = 一个进程，跨进程确定性测的就是它）
        const auto& poses = giAbPoses();
        for (size_t k = 0; k < poses.size(); ++k)
            captureOnePose(eng, arm, pass, k, poses[k], shots);
    }
    std::printf("  ✓ %s 臂 第 %u 遍：%zu 张，%.1f s\n", giAbArmName(arm), pass, shots.size(),
        secondsSince(t0));
    std::fflush(stdout);
    return shots;
}

void clearGiAbStaleArtifacts()
{
    std::error_code ec;
    // 产物根（配置副本 + readback 目录 + 配对图 + key.json + README 都在它下面）。
    fs::remove_all(fs::path(buildRglDir()) / kGiAbOutRoot, ec);
    // 截图单独在 screenshots/ 下（`Engine::shot` 的前缀写死在那），必须一起删：
    // 陈旧 PNG 在场时，本轮一帧没截出来也读得到图 = 拿上一轮的图给这一轮发绿。
    fs::remove_all(fs::path(buildRglDir()) / "screenshots" / "imgqa_gi_ab", ec);
}

}  // namespace RGL::imgqa
