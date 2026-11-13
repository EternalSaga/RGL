// selftest_rtgi_gates.cpp —— **跨仪器共用件**的闭式自检：`rtgi_gates.cpp`（G2 的判据原料）+
// `rtgi_motion_ladder.cpp`（`--ladder` 的清单解析与目录命名）。
//
// 全部闭式：不读图、不启引擎、不碰磁盘。入口 `checkRtgiGatesAll` 挂在 `checkRtgiMotionAll` 体内
// （`cmdSelftest` 已正好 120 代码行上限；先例 = `checkRtgiDollyAll` / `checkGiAbAll`）。
//
// ## 断言与立命点
//   ① G2 清单按**采集口径整套分岔**，不是把条目摘几条：
//      · 默认档（链尾 + 自研尾）三条 = upsample + atrous 尾 + 「`rtgi_diffuse_full (`」；
//      · `--nrd` 把「自研尾」那条**换成** nrd_external + restir 两条（不是追加、也不是留着）；
//      · 交付面没有自己的槽行 ⟹ 查它**消费**的那张 GI 面（少这一条，「交付面两臂差 2 倍」就可以
//        是「GI 整个是门关 1×1 占位」造出来的）。
//   ② 🔴 **收紧本身要有反向用例**（这是本轮最容易只写半边的一格）：门关那条 fallback 行
//      （`rtgi_diffuse_full fallback: 1x1 …`）**不能**喂饱面指纹。断言 = 面指纹是
//      「`<附件名> (`」而不是裸名，且 fallback 行文本里找不到它。只断言「真槽行命中」而
//      不钉「fallback 行不命中」= 把这条判据收紧的理由留成注释，改回去没人红。
//   ③ 采集面 → RPC 字段：交付面的两个别名与空值都映射成**空串**（引擎语义：空 = 后缓冲）。
//      反向半边 = `swapchain` **原样发**会 404（实测原文在 `rtgi_dolly.cpp` 的头注里记着），
//      所以映射的输出必须是空串而不是 "swapchain"。
//   ④ `--ladder` 清单：空段跳过（人手抖的 `a,,b` 不编出一个空面名）、交付面的两个别名归一、
//      同名面去重（跑两遍 = 白付两次引擎进程，还会在逐级表里冒充两级）。
//   ⑤ 挂号：CLI 注册表里 `--attachment` 的默认值**必须**仍是 `rtgi_diffuse_full` —— 这条是
//      「缺省档逐位兼容」的机器形态（翻成别的 = 所有历史读数换口径，而命令名一个字没改）。
//   ⑥ `--nrd` 的构建门前置：三态各自处置 —— `=ON` 不产出文案 / 那一行存在但非 ON = **硬失败**
//      （不许回落到自研尾）/ 缓存里没这项 = ⚠ 继续跑。🔴 这块原来是**没网**的：判据本体住在带
//      `ifstream` 的 `nrdBuildNotice()` 里，selftest 碰不到磁盘 ⟹ 实测「把文案改坏、把映射改成
//      只认 delivery」全绿。修法是把判据拆成纯函数 `nrdCacheVerdict(缓存全文, 路径)`，I/O 留在外层。
//      含一条只认**行首**的反向用例（`//RGL_NRD:BOOL=OFF` 是注释行，判成 OFF = 假红）。
//
// ## 变异红线（哪个变异让我红；主 agent 复核按这条验红才入账）
//   · `rtgiRequiredLogNeedles` 里删掉尾那一支（或把 `nrdTail` 的分支反过来）→ ① 红。
//   · 面指纹从「`<附件名> (`」改回裸附件名 → ② 红（fallback 行喂得饱了）。
//   · `rtgiRpcAttachment` 把交付面映射成 "swapchain" → ③ 红。
//   · `rtgiMotionSplitFaces` 不再跳空段 / `rtgiMotionLadderLevels` 不去重不归一 → ④ 红。
//   · CLI 表里 `--attachment` 默认值被改 → ⑤ 红。
//   · `nrdCacheVerdict` 把 Off 那一支改成返回 ⚠ 继续跑（= 静默回落）→ ⑥ 两条红（态数 + 「不是
//     ⚠ 形态」）；把行首匹配换成 `find()` → ⑥ 末条红。
#include "selftest.h"

#include "cli.h"
#include "rtgi_gates.h"
#include "rtgi_motion.h"

#include <string>
#include <vector>

namespace RGL::imgqa {
namespace {

/// 清单里有没有这条 needle（按 needle 文本找，不按位置：位置是表的内部细节，不是契约）。
[[nodiscard]] bool hasNeedle(
    const std::vector<RtgiLogNeedle>& need, const std::string& needle)
{
    for (const auto& n : need)
        if (n.needle == needle)
            return true;
    return false;
}

/// ① 默认档：三条各是什么、为什么是这三条。
void checkGatesDefaultFace(Checker& c)
{
    const std::vector<RtgiLogNeedle> need = rtgiRequiredLogNeedles(kRtgiAttachment, false);
    c.chk("G2 清单·默认档 = 三条（链在场 + 自研尾在场 + 那一面的槽行）",
        need.size() == 3, "条数 = " + std::to_string(need.size()));
    c.chk("G2 清单·默认档含实时链指纹（rtgi.realtime 没开时只有 1x1 fallback，不打这行）",
        hasNeedle(need, kRtgiLogUpsample));
    c.chk("G2 清单·默认档含自研 à-trous 尾（真 NRD 尾不插 à-trous ⟹ 那一档改查另两条）",
        hasNeedle(need, kRtgiLogAtrousTail));
    c.chk("G2 清单·默认档含采集面本身的槽行形态（不是裸附件名）",
        hasNeedle(need, std::string(kRtgiAttachment) + " ("));
    c.chk("G2 清单·默认档**不**含 nrd_external（自研尾的跑里不该要求它，否则缺省档永远假红）",
        !hasNeedle(need, kRtgiLogNrdExternal) && !hasNeedle(need, kRtgiLogRestir));
}

/// ① 的另一边：换尾 = 换清单。
void checkGatesNrdTail(Checker& c)
{
    const std::vector<RtgiLogNeedle> need = rtgiRequiredLogNeedles(kRtgiAttachment, true);
    c.chk("G2 清单·--nrd = 四条（链 + nrd_external + restir 蕴含前置 + 面）",
        need.size() == 4, "条数 = " + std::to_string(need.size()));
    c.chk("G2 清单·--nrd 要求真 NRD 尾装配行（缺它 = 拿自研尾的数报「NRD 的运动态」）",
        hasNeedle(need, kRtgiLogNrdExternal));
    c.chk("G2 清单·--nrd 要求 ReSTIR 生产段行（nrd_external 蕴含 rtgi.restir，没它 = 蕴含没成立）",
        hasNeedle(need, kRtgiLogRestir));
    c.chk("G2 清单·--nrd **不**要求 à-trous 行（真 NRD 尾的图里没有那三轮；留着 = 恒红的假判据）",
        !hasNeedle(need, kRtgiLogAtrousTail));
}

/// ② 收紧的反向半边 + ① 的交付面分支。
void checkGatesFaceNeedleRejectsFallback(Checker& c)
{
    const std::vector<RtgiLogNeedle> need = rtgiRequiredLogNeedles(kRtgiAttachment, false);
    std::string face;
    for (const auto& n : need)
        if (n.needle.rfind(kRtgiAttachment, 0) == 0)
            face = n.needle;
    // 门关时引擎打的是这一行（原文见 `rgl/scene/render_graph_rtslot.cppm` 的 fallback 分支）。
    const std::string fallbackLine
        = "[info] [render_graph_rtslot.cppm:435] rtgi_diffuse_full fallback: 1x1 rgba16_f slot 8100";
    c.chk("G2 面指纹**不是**裸附件名（旧判据的形态：门关的 fallback 行也含裸名 = 全靠另一条兜住）",
        face != kRtgiAttachment && !face.empty(), "面指纹 = 「" + face + "」");
    c.chk("G2 面指纹喂不饱门关的 fallback 行（收紧的**理由**本体；删掉左括号这条就废了）",
        fallbackLine.find(face) == std::string::npos, "fallback 行里找不到 = 判据收紧成立");
    // 交付面没有自己的槽行 ⟹ 查它消费的那张 GI 面（binding 52）。
    const std::vector<RtgiLogNeedle> dlv = rtgiRequiredLogNeedles(kRtgiDeliveryFaceCli, false);
    c.chk("G2 清单·交付面也要求 GI 链尾的槽行（少它，「交付面两臂亮度差 2 倍」可以全是门关占位）",
        hasNeedle(dlv, std::string(kRtgiAttachment) + " ("));
    c.chk("G2 清单·交付面不查一个不存在的「delivery (」槽行（面名归一在清单这一侧也要成立）",
        !hasNeedle(dlv, "delivery (") && !hasNeedle(dlv, "swapchain ("));
}

/// ③ 采集面 → RPC 字段。
void checkGatesRpcAttachment(Checker& c)
{
    c.chk("采集面·delivery / swapchain / 空值 都映射成空串（引擎语义：空 = 后缓冲）",
        rtgiRpcAttachment("delivery").empty() && rtgiRpcAttachment("swapchain").empty()
            && rtgiRpcAttachment("").empty());
    c.chk("采集面·具名附件原样透传（rtgi_fixed / rtgi_atrous_a 这类逐级采集的面）",
        rtgiRpcAttachment("rtgi_fixed") == "rtgi_fixed"
            && rtgiRpcAttachment("rtgi_atrous_a") == "rtgi_atrous_a");
    c.chk("采集面·反向半边：`swapchain` **不许**原样发（图里没这个名字，直接 404；见 rtgi_dolly.cpp 头注"
          "的实测原文）",
        rtgiRpcAttachment("swapchain") != "swapchain");
    c.chk("采集面·空值算交付面（`--attachment \"\"` 是约定的「采交付面」写法，不是「用默认面」）",
        rtgiIsDeliveryFace("") && rtgiIsDeliveryFace("delivery")
            && !rtgiIsDeliveryFace(kRtgiAttachment));
}

/// ④ `--ladder` 清单解析（纯字符串，无引擎）。
void checkGatesLadderParsing(Checker& c)
{
    const std::vector<std::string> split = rtgiMotionSplitFaces(" rtgi_fixed , ,rtgi_atrous_a,, ");
    c.chk("ladder·空段跳过、去空白：`\" rtgi_fixed , ,rtgi_atrous_a,, \"` → 两项（不编出空面名）",
        split.size() == 2 && split[0] == "rtgi_fixed" && split[1] == "rtgi_atrous_a",
        "项数 = " + std::to_string(split.size()));
    const std::vector<std::string> lv = rtgiMotionLadderLevels(
        "swapchain,rtgi_fixed,delivery,rtgi_fixed");
    c.chk("ladder·交付面两个别名归一成一条 + 同名面去重（跑两遍 = 白付两次引擎进程，还会在逐级表里"
          "冒充两级）",
        lv.size() == 2 && lv[0] == kRtgiDeliveryFaceCli && lv[1] == "rtgi_fixed",
        "项数 = " + std::to_string(lv.size()));
    c.chk("ladder·目录名带序号（读者按采集序找目录，而不靠字母序猜哪一面先跑）",
        rtgiMotionLevelDir(0, "rtgi_fixed") == "1_rtgi_fixed"
            && rtgiMotionLevelDir(4, "delivery") == "5_delivery",
        rtgiMotionLevelDir(0, "rtgi_fixed"));
    c.chk("ladder·空清单 → 空表（由调用侧回落成「单面跑」，不在这里替调用侧决定用哪一面）",
        rtgiMotionLadderLevels("").empty());
}

/// ⑤ 挂号：CLI 注册表 = 默认值的唯一真相源。
void checkGatesRegistration(Checker& c)
{
    const SubcommandSpec* spec = findSubcommand("rtgi-motion");
    c.chk("挂号：CLI 注册表里有 rtgi-motion", spec != nullptr);
    if (spec == nullptr)
        return;
    const std::vector<std::string> noargs;
    const Args empty(noargs, *spec);
    // 🔴 这条钉的是「缺省档逐位兼容」：默认采集面一旦漂，所有历史读数换口径，而命令名一个字没改。
    c.chk("挂号：--attachment 默认 = **rtgi_diffuse_full**（= 加这个旋钮之前的唯一形态；翻面 = 换口径）",
        empty.get("--attachment") == kRtgiAttachment, empty.get("--attachment"));
    c.chk("挂号：--ladder 默认**空** = 单面跑（默认给清单 = 每条既有命令都变成 N 倍引擎进程）",
        empty.get("--ladder").empty(), empty.get("--ladder"));
    c.chk("挂号：--nrd 默认不存在（Bool 形态 = `has` 为假；默认开 = 所有既有跑法换去噪尾）",
        !empty.has("--nrd"));
}

/// ⑥ `--nrd` 的构建门前置（判据本体，纯函数不碰磁盘）。
void checkGatesNrdCacheVerdict(Checker& c)
{
    const NrdCacheVerdict on = nrdCacheVerdict("# comment\nRGL_NRD:BOOL=ON\n", "/b/CMakeCache.txt");
    c.chk("构建门·=ON ⟹ ConfirmedOn 且**不产出任何文案**（NRD 臂的报告里多一行噪音也会被读成警告）",
        on.read == NrdCacheRead::ConfirmedOn && on.text.empty());
    const NrdCacheVerdict off = nrdCacheVerdict("RGL_NRD:BOOL=OFF\nRGL_TORREY:BOOL=ON\n", "/b/CMakeCache.txt");
    c.chk("构建门·那一行不是 =ON ⟹ Off（**不**是 Absent：读到了缓存却不知道带没带 NRD，不能当没这回事）",
        off.read == NrdCacheRead::Off, std::to_string(static_cast<int>(off.read)));
    c.chk("构建门·Off 的处置建议点名重配命令（红的时候读者要能一步照着做）",
        off.text.find("-DRGL_NRD=ON") != std::string::npos
            && off.text.find("just config") != std::string::npos, off.text);
    c.chk("构建门·Off 的文案里带着缓存原文那一行（不带上机就查不出是哪一枚开关漂了）",
        off.text.find("RGL_NRD:BOOL=OFF") != std::string::npos);
    c.chk("构建门·Off **不**是「⚠ + 继续跑」那条形态（继续跑 = 拿自研尾的数报「NRD 臂」）",
        !off.text.empty() && off.text.find("⚠") == std::string::npos);
    const NrdCacheVerdict absent = nrdCacheVerdict("RGL_TORREY:BOOL=ON\n//RGL_NRD:BOOL=OFF\n", "/b/C");
    c.chk("构建门·缓存里没这一项 ⟹ Absent + 继续跑（搬运的构建目录本来就没这行，判红 = 假红）；"
          "🔴 只认**行首**：`//RGL_NRD:BOOL=OFF` 是注释行，拿它判 OFF 就是假红",
        absent.read == NrdCacheRead::Absent && absent.text.find("RGL_NRD") != std::string::npos,
        absent.text);
}

}  // namespace

void checkRtgiGatesAll(Checker& c)
{
    checkGatesDefaultFace(c);
    checkGatesNrdTail(c);
    checkGatesFaceNeedleRejectsFallback(c);
    checkGatesRpcAttachment(c);
    checkGatesLadderParsing(c);
    checkGatesRegistration(c);
    checkGatesNrdCacheVerdict(c);
}

}  // namespace RGL::imgqa
