// rtgi_gates.cpp —— 见 `rtgi_gates.h` 头注（构建门确认 + 「这一跑该出现哪几行日志」的指纹表）。
//
// 本 TU 只有两类东西：读 `build/CMakeCache.txt` 的那一枚 BOOL，与把「采集面 + 去噪尾」映射成
// 一份日志指纹清单。两者都没有 IO 之外的状态，也没有画质阈值。
//
// 🔴 这张表是两台 RTGI 仪器 G2 的判据原料，**表里每一条都要求真命中**（缺一条即红）。往表里
// 加条目永远安全（更严），从表里删条目 = 放松判据，必须先写清「那一行为什么不再能证明这件事」。
#include "rtgi_gates.h"

#include "imgqa.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>

namespace RGL::imgqa {
namespace {

namespace fs = std::filesystem;

/// 面指纹 = 「`<附件名> (`」。括号是**槽行形态**的判点：实时门关时打的
/// `rtgi_diffuse_full fallback: 1x1 …` 里也有附件名，但没有紧跟的左括号（先例与理由 →
/// `rtgi_gates.h` 头注「指纹的来源」）。
[[nodiscard]] std::string faceNeedle(const std::string& attachment)
{
    return attachment + " (";
}

}  // namespace

bool rtgiIsDeliveryFace(const std::string& cliAttachment)
{
    // 空串是 CLI 上的「约定空值」（`--attachment ""`），与 delivery / swapchain 同义。
    return cliAttachment.empty() || cliAttachment == kRtgiDeliveryFaceCli
        || cliAttachment == kRtgiSwapchainFaceCli;
}

std::string rtgiRpcAttachment(const std::string& cliAttachment)
{
    // 交付面 = **不传** attachment（引擎语义：空串 = 后缓冲）。图里没有叫 swapchain 的附件。
    return rtgiIsDeliveryFace(cliAttachment) ? std::string{} : cliAttachment;
}

std::string rtgiFaceLabel(const std::string& cliAttachment)
{
    if (cliAttachment.empty())
        return kRtgiAttachment;  // 没给 = 默认面（缺省档逐位兼容的那一枚）
    return rtgiIsDeliveryFace(cliAttachment) ? "交付面后缓冲（tonemap 后 8bit）" : cliAttachment;
}

std::vector<RtgiLogNeedle> rtgiRequiredLogNeedles(
    const std::string& cliAttachment, bool nrdTail)
{
    std::vector<RtgiLogNeedle> need;
    // ① 链在场：两档尾、任何面都要有。缺它 = 采的是探针 GI 或图里没这条链（`rtgi.realtime` 没开）。
    need.push_back({kRtgiLogUpsample,
        "实时 RTGI 链在图里（rtgi.realtime 开；门关时只有 1x1 fallback，不打这行）"});
    // ② 尾在场：按尾分岔（这正是「换尾之后要按新面重新成立」的那一格）。
    if (nrdTail) {
        need.push_back({kRtgiLogNrdExternal,
            "真 NRD 尾装了（rtgi.nrd_external；没有它 = 拿自研尾的数报「NRD 的运动态」）"});
        need.push_back(
            {kRtgiLogRestir, "ReSTIR 生产段在图里（nrd_external 蕴含 rtgi.restir）"});
    }
    else {
        need.push_back({kRtgiLogAtrousTail,
            "自研去噪尾（三轮 à-trous）在图里（真 NRD 尾不插 à-trous，那一档改查 nrd_external）"});
    }
    // ③ 面在场：具名附件查它自己的槽行；交付面查它**消费**的那张 GI 面（binding 52 指
    //    `rtgi_diffuse_full`），因为交付面自己没有槽行可查——少这一条，「交付面的亮度差」就
    //    可以是「GI 整个是门关 fallback」造出来的。
    if (rtgiIsDeliveryFace(cliAttachment)) {
        need.push_back({faceNeedle(kRtgiAttachment),
            "交付面消费的 GI 链尾（binding 52 那张 rtgi_diffuse_full）真的建出来了，不是 1x1 占位"});
    }
    else {
        need.push_back({faceNeedle(cliAttachment),
            "本次采集的那一面真的建出来了（槽行；1x1 fallback 行不带左括号，喂不饱这条）"});
    }
    return need;
}

/// `RGL_NRD` 那一枚开关在 `CMakeCache.txt` 里的**行首前缀**（CMake 缓存项形态 `名:类型=值`）。
constexpr const char* kRglNrdCacheKey = "RGL_NRD:";

NrdCacheVerdict nrdCacheVerdict(const std::string& cacheBody, const std::string& cachePath)
{
    // 只认**行首**：缓存里别的行（注释行、以它为子串的别的项）含同名文本但不是那一枚开关，
    // 用 find() 会把「没申报」读成「申报了 OFF」= 反向的假红。
    std::istringstream lines(cacheBody);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.rfind(kRglNrdCacheKey, 0) != 0)
            continue;
        if (line.find("=ON") != std::string::npos)
            return { NrdCacheRead::ConfirmedOn, {} };
        // 🔴 存在且非 ON ⟹ 只能硬失败，这里**不**返回一条 ⚠ 继续跑：继续跑的数是自研尾的数，
        // 而报告会写「NRD 臂」。抛与不抛留在外层 `nrdBuildNotice`（行为与拆分前一字未动），
        // 消息本体放在这里 ⟹ selftest 能闭式钉住这条处置建议。
        return { NrdCacheRead::Off,
            "--nrd 需要 `RGL_NRD=ON` 的构建，而 " + cachePath
            + " 里写的是 `" + line + "`。**不静默回落到自研去噪尾**（回落 = 拿着自研尾的数去报"
              "「NRD 的运动态」）。处置：`just config` 传 `-DRGL_NRD=ON` 重新构建，或去掉 --nrd" };
    }
    // 读到缓存但没有这一项：RGL_ROOT 可搬运 / 自建构建目录都可能这样，**不**判成 OFF。
    return { NrdCacheRead::Absent,
        "  ⚠ " + cachePath
        + " 里没有 RGL_NRD 这一行 ⟹ 起跑前确认不了；继续跑，由引擎侧硬失败 + 守卫 G2 兜住\n" };
}

std::string nrdBuildNotice()
{
    const fs::path cache = fs::path(buildRglDir()).parent_path() / "CMakeCache.txt";
    std::ifstream in(cache, std::ios::binary);
    if (!in)
        return "  ⚠ 读不到 " + cache.string()
            + " ⟹ 起跑前确认不了 RGL_NRD；继续跑，改由**引擎侧硬失败** + 守卫 G2（日志必须出现"
              " `rtgi: nrd_external` 行）兜住\n";
    const std::string body{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    const NrdCacheVerdict verdict = nrdCacheVerdict(body, cache.string());
    if (verdict.read == NrdCacheRead::Off)
        throw std::runtime_error(verdict.text);
    return verdict.text;
}

}  // namespace RGL::imgqa
