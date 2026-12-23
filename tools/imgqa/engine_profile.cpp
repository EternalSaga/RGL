// 配置语义层：把 `ProfileOpts` 翻译成 lua（交付侧逐键覆写 / 合成侧整份写出）。
//
// 四层缝（B5 拆文件 + 第 8 枚门后二次拆，护栏 = 500 代码行）：本文件 = **配置生成/写盘**
// （认得 ProfileOpts 与 shadow.lua / scene.lua 这些文件名）；`engine_profile_gates.cpp` =
// **例外门**（写盘之后的 read-modify-write + 写后读回自检，共同契约见其头注）；
// `engine_lua_edit.cpp` = **lua 文本编辑原语**（不认识配置，只做定位与替换）；
// `engine.cpp` = **引擎会话**（profile 目录之外的一切：SPV 新鲜度守卫、子进程生命周期、RPC）。
// 缝的另一半理由：只有本文件吃 `engine_lua_edit.h`，改判据容差动那边、加诊断键动这里。
//
// 🔴 **写进 lua 的浮点 = 17 位有效数字**（流式那几处 = `setprecision(17)`；串接那几处 =
//    `fmt.h::g17`，两者同口径）。17 位是 double **逐位往返**的位数，9 位只保证 float 往返、
//    而原先的合成路径用 `std::to_string(double)` = 固定 6 位**小数**（更糟：`--ambient 1e-7`
//    直接打成 `0.000000` = 引擎读到 0）。2026-12-07 全文件收口：机位/激励/env/ao/spin、
//    taa 调参（`rewriteTaaBlock` 与合成段两处）、`render_scale`、合成的 light/ambient/exposure。
//    ⟹ 整数样值现在打成 `0` / `1` / `5`（原来是 `0.000000`）：引擎的 lua 读取层把整数与浮点
//    合并成一个 Number（`rgl/base/lua_config.cppm` 的 `LuaType`），所以这是文本形态变化、
//    不是值变化。剩下的 `std::to_string` 全在**整型**键上（size / dump_frame / rpc_port /
//    shadow_lod / force_cascade），别再往 double 上加。

#include "imgqa.h"
#include "fmt.h"  // 写进 lua 的浮点单点口径 = `g17`（17 位 = double 逐位往返，见本文件头注）
#include "engine_lua_edit.h"
#include "engine_profile_camera.h"
#include "engine_profile_copy.h"
#include "engine_profile_gates.h"
#include "imgqa_io.h"  // 读写唯一口径层；本文件的 readFile / 写文件副本已全部并入它

#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <vector>

import material_wiring;  // 合成 profile 的 styles 段从唯一数据档派生（不再硬编码第二份）

namespace fs = std::filesystem;

namespace RGL::imgqa {

namespace {

// 工程根下合成 profile 的模板目录（render_graph.lua / camera.lua 从这里拷）。
std::string profileTemplate() { return projectRoot() + "/qa/configs/analytic"; }

/// 从**引擎解析器源码**抽「配置解析器认识的根级键」。
/// 不手抄白名单：手抄的会和解析器一起漂移，最后变成"看起来在检查其实什么都没检查"
/// ——那比不检查更糟。两种读取形态都要覆盖（实测各配置模块用的不一样，只覆盖一种会
/// **误报**合法键，而误报的检查很快被当噪音绕过）：
///   diagnostics_impl：readBool("no_vvl", def) ／ scene_config_impl：readBool(root, "spin", def)
/// 🔴 第四种形态（透明混合管线刀1 的 `ac90a61` 加进来，当时**静默打断**了本校验器，见下）：
///   键名以**实参**传进解析 helper —— `parseStyleMap(root, "deferred_styles", …)`，helper 内部
///   写 `root[key]`（变量，前三种模式都抽不到）。漏掉它的后果不是"少一个键"而是**整条校验器
///   反向误报**：makeProfile 写出的 `deferred_styles` 被判成"解析器不认识的键" ⟹ 抛 ⟹
///   `imgqa selftest` 在 testKeyValidation 处**异常退出**，其后 26 条 testXxx 一条都不跑，
///   而 `just gates` 完全听不见（它不编 imgqa）。误报与静默失效在这里同样贵。
std::set<std::string> knownRootKeys(const std::string& implRel)
{
    const std::string src = readTextFile(fs::path(projectRoot()) / implRel);
    // raw string 用 rx 定界符：模式内容里有 `)"`（捕获组收尾紧跟引号），
    // 裸 R"(...)" 会被提前终止（实测踩过）。
    static const std::regex reRoot(R"rx(root\[\s*"([a-z_]{2,26})"\s*\])rx");
    static const std::regex reRead(R"rx(\bread\w*\([^"]*"([a-z_]{2,26})")rx");
    static const std::regex reGet(R"rx(\b(?:get|opt|has|contains|named)\(\s*"([a-z_]{2,26})")rx");
    // 只认「第一个实参是 root、第二个实参是键名字面量」这一种 helper 调用形态——再宽就成了
    // 「源文件里出现过的任何字符串字面量」，那等于没有校验。
    static const std::regex reHelper(R"rx(\b\w+\(\s*root\s*,\s*"([a-z_]{2,26})")rx");
    std::set<std::string> keys;
    for (auto* re : {&reRoot, &reRead, &reGet, &reHelper})
        for (std::sregex_iterator it(src.begin(), src.end(), *re), e; it != e; ++it)
            keys.insert((*it)[1].str());
    // 第五种形态（lua_cpp 迁移，2026-11-10）：解析器不再写 `root["key"]`，键名只住在
    // `constexpr std::string_view kXxxKeys[]{ "a.b", ... }` 这张表里。这里把每个键的**根段**
    // 收进来（`ao.strength` → `ao`、`entities.type` → `entities`），与 assertKeys 的顶层
    // 口径一致。只扫 `Keys[]{` 块、不扫整个源文件——否则所有错误消息里的字符串都会变成
    // "合法键"，校验器就退化成恒真。
    static const std::regex reKeyArray(R"rx("([a-z_][a-z0-9_.]*)"\s*,)rx");
    for (size_t pos = src.find("Keys[]{"); pos != std::string::npos;
         pos = src.find("Keys[]{", pos + 1)) {
        const size_t end = src.find("\n};", pos);
        if (end == std::string::npos)
            continue;
        for (std::sregex_iterator it(src.begin() + static_cast<long>(pos),
                 src.begin() + static_cast<long>(end), reKeyArray), e; it != e; ++it) {
            std::string k = (*it)[1].str();
            const size_t dot = k.find('.');
            keys.insert(dot == std::string::npos ? k : k.substr(0, dot));
        }
        pos = end;
    }
    return keys;
}

/// 写出的键必须在解析器里认得。**拼错键 = 静默用默认值**，是最坏的一类失效：
/// 配置看起来写了、引擎看起来读了、判据看起来在跑，而它跑在默认值上。
/// （真实事故：`shadowPass` 是 C++ 字段名，shadow.lua 的键实为 `mode`。）
void assertKeys(const std::string& fileName, const std::set<std::string>& emitted,
    const std::set<std::string>& known)
{
    std::string unknown;
    for (const auto& k : emitted)
        if (!known.count(k))
            unknown += (unknown.empty() ? "" : ", ") + k;
    if (!unknown.empty())
        throw std::runtime_error(fileName
            + " 写出了配置解析器不认识的键: " + unknown
            + "\n继续跑就等于在**默认值**上下判据——拒绝。");
}

const char* lb(bool v) { return v ? "true" : "false"; }

/**
 * 生成期语法护栏：profile 目录里**每份** `.lua` 的花括号必须配对（配对判据本体 =
 * `engine_lua_edit.cpp` 的 `bracesBalanced`，本函数只做读盘与点名）。
 *
 * 为什么必须有它（债-110 实测）：交付配置模式是「读回仓库配置 → 文本层逐键覆写」，而覆写原语
 * 一旦把值跨度算错（`valueSpanAt` 曾把单行表末位标量的 ` }` 吃进跨度），写出的就是**括号不配对
 * 的 Lua**。没有这条护栏时，唯一暴露点是引擎启动期的 `ConfigLoadFailed: '}' expected`——它只给
 * 行号，不给「是哪一门的覆写写坏的」，13 臂的仪器会报成"引擎退出 status=65280"。
 * 本护栏把失效搬回生成期并点名文件。**只查配对**，不查语义（语义由写后读回 + 引擎回显对账管）。
 */
void requireLuaSyntax(const std::string& dir)
{
    std::string bad;
    for (const auto& e : fs::directory_iterator(dir)) {
        if (e.path().extension() != ".lua" || bracesBalanced(readTextFile(e.path())))
            continue;
        if (!bad.empty())
            bad += ", ";
        bad += e.path().filename().string();
    }
    if (bad.empty())
        return;
    throw std::runtime_error("生成的 profile 里这些 lua 花括号不配对: " + bad
        + " —— 覆写原语把值跨度算错了（常见形态：单行表末位标量被替换时吃掉 `}`）。"
          "拒绝把语法坏的配置交给引擎");
}

/// 交付配置模式：整段替换 `scene.lua` 的 `taa = { ... },` 块为显式键。
/// 缺块就在 `return {` 之后插一段——**不静默跳过**（跳过 = 判据跑在「TAA 关」的配置上，
/// 恒等式会因「pass 根本不在图里」而平凡成立 = 最阴的假绿）。
/// ⚠ 入参曾是 11 个位置参数（批 13.11 加 clip 门时到 13 个）——**改成直传 ProfileOpts**：
///   诊断键越加越多，位置参数是「加一个键改三处 + 中间默认值可能被跳过」的漂移面。
/// 约定：**默认态 = 不写键**（写出的键越少，漂移面越小）。
/// 🔴 但「不写键 = 与交付配置相同」这条**只在引擎默认值等于交付值时成立**。批 13.13 把交付
/// 默认改成 `clip_mode = 11` 后它就不成立了（不写键 = 引擎默认 0 = 门关），见下方出声守卫。
/// 交付态的 `clip_mode` 会被这次整块替换丢掉 ⟹ **出声**。抽成独立函数的理由：判据自成一件事，
/// 而 `rewriteTaaBlock` 的认知复杂度上限很紧（早返回把三个守卫从调用点挪走）。
/// ⚠ 判据**不硬编码交付值**，而是从即将被替换掉的原文里读——交付档位再改也不会漂。
/// 从 `clip_mode` 命中处往后取那枚数字的**原文**（只为把提示写准，不做数值解析、不吃默认值）。
std::string luaNumberText(const std::string& text, std::string::size_type from)
{
    const auto b = text.find_first_of("-0123456789", from);
    if (b == std::string::npos)
        return "?";
    const auto e = text.find_first_not_of("-0123456789.", b);
    return e == std::string::npos ? text.substr(b) : text.substr(b, e - b);
}

/// 在 [begin, end) 内找 `clip_mode` **键行**，跳过注释里的同名提及。
/// 为什么不能直接 `find("clip_mode")`：交付 scene.lua 的 taa 段注释里就写着
/// 「默认 clip_mode=0 = 逐位今天」，而它**排在真键前面**——只取第一个命中会读出注释里的 0
/// （实测提示写成 "clip_mode = 0"）。旧代码只把它当"存不存在"用，所以这个坑没出声。
std::string::size_type findClipModeKey(const std::string& scene, std::string::size_type begin,
    std::string::size_type end)
{
    for (auto p = scene.find("clip_mode", begin); p != std::string::npos && p < end;
        p = scene.find("clip_mode", p + 1)) {
        const auto ls = scene.rfind('\n', p) + 1;
        const auto dash = scene.find("--", ls);
        if (dash != std::string::npos && dash < p)
            continue;  // 本行 `--` 之后的散文
        const auto eq = scene.find('=', p);
        if (eq == std::string::npos || eq >= end
            || scene.find_first_not_of(" \t", p + 9) != eq)
            continue;  // 不是 `clip_mode =` 形态（`clip_mode=0` 的注释形态已被上一条挡掉）
        return p;
    }
    return std::string::npos;
}

void warnIfDropsDeliveryClipMode(const std::string& scene, std::string::size_type begin,
    std::string::size_type blockEnd, double clipMode)
{
    static bool warned = false;
    if (warned || clipMode != 0.0 || blockEnd == std::string::npos)
        return;
    const auto hit = findClipModeKey(scene, begin, blockEnd);
    if (hit == std::string::npos)
        return;
    warned = true;
    // 🔴 提示里的档位**从即将被替换掉的原文里读**，不硬编码（原来硬写"请显式 `--clip 11`"，
    // 而批 14.5 已把交付转正到 13 ⟹ 那条指令会把人带去一个**既不是交付态也不是门关**的档位）。
    const std::string delivery = luaNumberText(scene, hit);
    std::printf("⚠ 本次**未指定 `--clip`** ⟹ 不写 `clip_mode` 键 ⟹ 回落引擎默认 **0**（门关硬盒），"
                "而交付配置 scene.lua 的 taa 段里写的是 **clip_mode = %s**（整块替换会把它丢掉）。"
                "**读数不是交付态**：要测交付态请显式 `--clip %s`，要测门关就接受它叫门关。"
                "（本行每次运行只打一次）\n",
        delivery.c_str(), delivery.c_str());
}

void rewriteTaaBlock(std::string& scene, const ProfileOpts& o)
{
    // 批 14.6：本块**不再写 `enabled`**（键已删）——「TAA 在不在图里」是 runtime.lua 的
    // aa 三态（由 `fsrKeyValues` 写），本块只剩调参。块本身仍整段重写：feedback /
    // jitter_scale / base_space 三枚是判据的工作点，缺省值与交付配置不同就必须覆写。
    std::ostringstream blk;
    // 🔴 整块只**在一处**定精度（17 位 = double 逐位往返，口径见本文件头注）：`ostringstream`
    // 的精度是**流状态**，原来 feedback / input_kernel / clip_mode / clip_soft 各写一遍同一个
    // 数，改的时候漏掉哪一处就留下两套口径（这批就是这么被抓出来的）。
    blk << std::setprecision(17) << "    taa = {\n        feedback = "
        << o.taaFeedback << ",\n        jitter_scale = "
        << o.taaJitterScale << ",\n        base_space = " << lb(o.taaBaseSpace);
    // 消融/诊断开关：默认态 = 不写键（键越少漂移面越小）。
    // motion_compensation 只关 prevSpin 场景旋转补偿（spin 模式 M3 用）；reprojection 关的是
    // prevViewProj 相机重投影本身（相机模式 M3 用）——两者在相机运动下**不等价**，
    // 语义 → rgl/scene_config.cppm 字段注释。
    if (!o.taaMotionCompensation)
        blk << ",\n        motion_compensation = false";
    if (!o.taaReprojection)
        blk << ",\n        reprojection = false";
    if (o.taaDiagReject)
        blk << ",\n        diag_reject = true";
    // 输入侧重建核（批 13.8）：0 = 双线性 = 引擎默认 = **不写键**（门关态与今天逐字相同）
    if (o.taaInputKernel != 0.0)
        blk << ",\n        input_kernel = " << o.taaInputKernel;
    // 历史裁剪消融门（批 13.11）：0 = 现行 = **不写键**。λ 只在 mode=4 有意义（一起写）。
    if (o.taaClipMode != 0.0)
        blk << ",\n        clip_mode = " << o.taaClipMode
            << ",\n        clip_soft = " << o.taaClipSoft;
    blk << ",\n    },\n";
    const auto begin = scene.find("\n    taa = {");
    if (begin != std::string::npos) {
        // 🔴 交付态的 clip_mode 会被这次整块替换丢掉 ⟹ 出声（理由见 helper 头注释）。
        warnIfDropsDeliveryClipMode(scene, begin, scene.find("\n    }", begin), o.taaClipMode);
        // 块收尾是 `\n    }` 再加**可选逗号**（交付配置里 taa 是 return 表最后一项，带逗号）。
        // 逗号必须一起吃掉——留一个孤零零的 `,` 在 `}` 前 = Lua 语法错（实测踩过：
        // `scene.lua:235: unexpected symbol near ','`）。
        const auto end = scene.find("\n    }", begin);
        if (end == std::string::npos)
            throw std::runtime_error("交付配置 scene.lua 的 taa 块没有收尾，无法覆写");
        std::string::size_type len = 6;  // == std::string_view("\n    }").size()
        if (end + len < scene.size() && scene[end + len] == ',')
            ++len;
        scene.replace(begin, end - begin + len, "\n" + blk.str());
        return;
    }
    const auto head = scene.find("return {");
    if (head == std::string::npos)
        throw std::runtime_error("交付配置 scene.lua 不是 `return {` 形状，无法注入 taa 块");
    scene.insert(head + 8, "\n" + blk.str());
}

/**
 * 合成 profile 的 shadow.lua（从 makeProfile **抽出**：`shadow-kernel-scale` 的 pcss 臂要写
 * 逐档调参块，往 makeProfile 里再加一个分支会把它的认知复杂度再往上推，而它已经是
 * 基线里的 61-ERROR）。抽出后语义一字未改，只多一条「整份覆写」的早返回。
 *
 * 三个 C++ 布尔塌成**一个 mode 轴 + 一个正交 izb**——旧世界 `shadow_pass`/`shadow_pcss`/
 * `shadow_evssm` 三个独立布尔能写出「EVSSM 开着但图集不画」这类自相矛盾的组合，枚举下它
 * 表达不出来，塌缩方向因此唯一：evssm 档 → "evssm"（swim 臂的语义就是"开 EVSSM"），否则
 * shadowPass → "csm"，全关 → "none"。唯一剩下的矛盾组合显式拒绝而不是替调用方猜：EVSSM 要图集。
 */
void writeSyntheticShadowLua(const std::string& outDir, const ProfileOpts& o)
{
    // 整份覆写 = 调用方给臂定义（见 ProfileOpts::shadowLuaOverride）。mode 打偏在 lua 侧
    // 是**静默**的，所以消费方另有守卫：`shadow_kernel_scale.cpp::requireShadowEcho` 拿引擎
    // 自己的门回显对账。
    if (!o.shadowLuaOverride.empty()) {
        writeTextFile(outDir + "/shadow.lua", o.shadowLuaOverride);
        return;
    }
    if (o.evssmShadow && !o.shadowPass)
        throw std::runtime_error("ProfileOpts: evssmShadow=true 而 shadowPass=false 是矛盾组合"
            "（EVSSM 的矩图建立在 CSM 图集上）；批 N6b 起 mode 是单轴枚举，拒绝替你猜一档");
    const std::string shadowMode
        = o.evssmShadow ? "evssm" : (o.shadowPass ? "csm" : "none");
    // izb 与 mode 正交（旧 izb_shadow）。izb 开而 mode=none 是 gate_lint 的启动期 error
    // （mask 无内容 = 一帧阴影也不产，债-32），这里同样不写出去。
    const bool izb = o.izbShadow && o.shadowPass;
    // izb 子表是**唯一形态**（硬切 2026-10-17：扁平布尔 = 引擎启动报错），dump_frame 才按需写。
    // ⚠ 只校验两个顶层键：izb 子表的 on/grid/dump_frame 在解析器里是 `t["…"]` 形态，
    //   knownRootKeys 的 `root["…"]` 正则抽不到，写进校验集会把校验器自己变成假阳性源。
    assertKeys("shadow.lua", {"mode", "izb"}, knownRootKeys("rgl/base/shadow_config_impl.cppm"));
    writeTextFile(outDir + "/shadow.lua",
        "return { mode = \"" + shadowMode + "\", izb = { on = " + lb(izb)
        + (o.izbDumpFrame > 0 ? ", dump_frame = " + std::to_string(o.izbDumpFrame) : "")
        + " } }\n");
}

/**
 * 把一枚**帧驱动激励**键写进 camera.lua 文本：`frame_yaw` 与 `frame_dolly` 共用它。
 *
 * 为什么两枚键共用而不是各写一遍：它们是同一族诊断激励、同一个注入面，抄两遍的下一种坏法
 * 是「改了一枚的选路、另一枚还留在坏的那条上」——那种坏**只在其中一档激励上出声**，另一档
 * 全绿，正是最难归因的形态（下面这条历史就是过一次）。
 *
 * ⚠ **有真键就原地替换，没有才插行**——两条分支都必需，缺一条就静默坏一次。
 * 【插行坏在哪】债-140 动机位批把交付 `configs/camera.lua` 的 `frame_yaw` 从"注释掉的示例"
 * 改成**真键 + 默认 0.0**（那文件自己的注释写着「键只存在于注释里 ⟹ 注入直接 FAIL」），而
 * 当时留的正是 `insertAfterKey`：插出的行在真键**之前**，Lua 表构造器同名键**后者覆盖前者**
 * ⟹ 注入静默失效、相机从第 0 帧就不动。抓它的 = `imgqa rtgi-motion` 的 G1（「实测 0.000000°/帧
 * vs 配置 0.200000°/帧」），当时 profile 的 camera.lua 里 `frame_yaw` 出现两次（0.00349066 与
 * 0.0）。旧注释那句"两份 camera.lua 里 frame_yaw 都只有注释行"在债-140 那天就过期了。
 * 【只替换又会坏在哪】`qa/configs/` 里 11 份 camera.lua 至今没有真键（含合成路径的模板
 * `qa/configs/analytic/camera.lua`）⟹ 一律 `subLuaLine` 会让 `temporal-flicker --target edge`
 * 那条合成靶路径当场抛「没有未注释的 frame_yaw 行」（它的 --sweep 恒 >0）。
 * @param cam camera.lua 全文（就地改）
 * @param key 激励键名（`frame_yaw` / `frame_dolly`）
 * @param value 每帧量（rad 或米；17 位 = double 逐位往返，口径见本文件头注）
 */
void injectFrameDriveKey(std::string& cam, const char* key, double value)
{
    std::ostringstream s;
    s << std::setprecision(17) << value;
    const std::string line = std::string("    ") + key + " = " + s.str() + ",\n";
    if (hasLuaKeyLine(cam, key))
        subLuaLine(cam, key, s.str(), "camera.lua");
    else
        insertAfterKey(cam, "camera.lua", "mode", line);
}

}  // namespace

/**
 * 机位 + 两枚帧驱动激励（`frame_yaw` / `frame_dolly`）写进配置（**两条路径共用一份实现**）。
 *
 * 2026-11-21 场景档迁移后：`configs/camera.lua` 只剩光学/速度，机位在 `scenes/<name>.lua`
 * 的 camera 块。因此机位写入分两路：camera.lua 有未注释 position/target（qa 合成档）就写它；
 * 没有就按 `scene.lua` 的 `scene_profile` 写进 `scenes/<name>.lua`。`fovDegrees` 恒在
 * camera.lua（场景档只拥有 mode/position/target）。
 *
 * 为什么必须共用：此前只有交付分支写，合成 profile 根本不产出 camera.lua
 * ⟹ `ProfileOpts::hasCamera` 在合成路径上**静默失效**——`temporal.cpp` 的注释一直声称
 * 「机位同时给两处」，实际只给了 RPC 一处，而 hasCamera 那条注释记的正是「RPC 之前的帧
 * 已经进了 TAA 历史」这条假绿教训。写出来的键仍然只在门开时出现（不写 = 引擎默认 = 逐位今天）。
 */
void applyCameraLua(const std::string& outDir, const ProfileOpts& o)
{
    if (!o.hasCamera && o.cameraFrameYaw == 0.0 && o.cameraFrameDolly == 0.0
        && o.cameraFrameDollyAmplitude == 0.0)
        return;  // 三处都没要求 ⟹ 不产出 camera.lua（保持既有合成判据的逐位行为）
    const std::string path = outDir + "/camera.lua";
    std::string cam = readTextFile(fs::exists(path) ? path : profileTemplate() + "/camera.lua");
    if (o.hasCamera) {
        const auto vec = [](const std::array<double, 3>& a) {
            std::ostringstream s;
            s.precision(17);
            s << "{ " << a[0] << ", " << a[1] << ", " << a[2] << " }";
            return s.str();
        };
        const std::string pos = vec(o.cameraPosition);
        const std::string target = vec(o.cameraTarget);
        std::ostringstream fov;
        fov.precision(17);
        fov << o.cameraFov;
        if (hasTopLevelKey(cam, "position") && hasTopLevelKey(cam, "target")) {
            subLuaLine(cam, "position", pos, "camera.lua");
            subLuaLine(cam, "target", target, "camera.lua");
        } else {
            writeCameraIntoSceneProfile(outDir, pos, target);
        }
        subLuaLine(cam, "fovDegrees", fov.str(), "camera.lua");
    }
    // 两枚帧驱动激励各写各的键（选路与历史 → `injectFrameDriveKey`）：值为 0 = 不写 = 引擎默认
    // = 逐位今天；只有被要求的那一枚进副本。
    if (o.cameraFrameYaw != 0.0)
        injectFrameDriveKey(cam, "frame_yaw", o.cameraFrameYaw);
    if (o.cameraFrameDollyAmplitude != 0.0) {
        // 往返门与线性门互斥（引擎 config 校验会拒启动）：先把线性门钉 0，再写往返两枚。
        injectFrameDriveKey(cam, "frame_dolly", 0.0);
        injectFrameDriveKey(cam, "frame_dolly_amplitude", o.cameraFrameDollyAmplitude);
        injectFrameDriveKey(cam, "frame_dolly_period", o.cameraFrameDollyPeriod);
    } else if (o.cameraFrameDolly != 0.0)
        injectFrameDriveKey(cam, "frame_dolly", o.cameraFrameDolly);
    writeTextFile(path, cam);
}

/**
 * 升频 / aa 的键表（批 14.5 引入，批 14.6 换轨三态）：只返回**非默认**的键，默认一律不写
 * （写出的键越少，与交付配置的分歧面越小，同 taa 诊断键纪律）。
 *
 * 🔴 **两条 profile 路径都必须经过它**，这是本函数存在的唯一理由：交付路径的键已存在于
 * `configs/runtime.lua`（走 `replaceValue`），而合成路径的 `runtime.lua` 是**从零写的**
 * （那些键根本不存在，`replaceValue` 会抛"键不存在"）。只改交付那条的后果很具体：
 * `temporal-flicker --target edge`（合成 aa_target ⟹ **闭式唯一适用**的靶）上三条 FSR 臂
 * 会被静默当原生分辨率跑，却标着 "@0.75" 报进表里 —— 静默换臂。
 *
 * ⚠ `aa == Fsr` 时两枚子调参**总是显式写**（哪怕值 = 出厂默认）：出厂 `fsr` 块是
 * true/true = 设计点，"不写键 = 拿出厂值"会让想量纯空间的臂静默跑成时域+抖动。
 * "默认不写键"的纪律只适用于**引擎默认 = 本工具默认**的键，这里两者相反，写才是诚实。
 * 合成路径的嵌套形状（`temporal`/`jitter` 归进 `fsr = { … }`）由 makeProfile 负责，
 * 本函数只给扁平的 (键, 值) 对——交付路径的块内键恰好也是逐行 replaceValue 的形态。
 */
std::vector<std::pair<std::string, std::string>> fsrKeyValues(const ProfileOpts& o)
{
    std::vector<std::pair<std::string, std::string>> kv;
    if (o.renderScale != 1.0)
        kv.emplace_back("render_scale", g17(o.renderScale));
    if (o.aa == Aa::Fsr) {
        kv.emplace_back("aa", "\"fsr\"");
        kv.emplace_back("temporal", lb(o.fsrTemporal));
        kv.emplace_back("jitter", lb(o.fsrJitter));
    } else if (o.aa == Aa::Taa) {
        kv.emplace_back("aa", "\"taa\"");
    }
    return kv;
}

/**
 * 升频 / aa 的守卫（批 14.6 三态化后从三条收成一条）。共同理由：这些错法**都不报错**，
 * 只是把臂悄悄换成另一条臂，然后读数被当成 FSR 读。判据工具最坏的失效不是崩，是
 * **静默换臂**（同 `requireJsonObject` 的教训：宁可在这里点名真因，也不要让下游抛一条
 * 指向错的一层的消息）。
 *
 * 删掉的两条旧守卫及理由：
 *  · 「fsrUpscaler 开了但 velocityField 没开」——aa=fsr 时 velocity 由**引擎解析期隐含
 *    打开**（单一来源在 applyAaKey），失效形态从根上消除；
 *  · 「fsrTemporal 与 taa 互斥」——aa 是一个槽位，非法组合**写不出来**（比运行期拒绝更强）。
 */
void checkFsrOpts(const ProfileOpts& o)
{
    if ((o.fsrTemporal || o.fsrJitter) && o.aa != Aa::Fsr)
        throw std::runtime_error(
            "fsrTemporal/fsrJitter 只在 aa == Fsr 时有意义（引擎只在 aa=fsr 时才接 FSR），"
            "其余态下开子选项 = 空开关（配置里写了、什么都没发生）。");
}

namespace {

// ── makeProfile 的按域切分（B5）─────────────────────────────────────────────────────
// 切法 = 配置域（一个域一个函数、一份 lua 文件一次写盘），不是按行数切。理由：这些函数
// 唯一的价值是「覆写顺序 + 默认态不写键」，按域切之后每个函数自己就能被读完，而
// `makeProfile` 退化成一张能一眼读完的顺序表。函数体逐字搬自原 `makeProfile`。

/// 交付配置模式 · runtime.lua 域：headless / 可选尺寸覆写 / 升频与 aa 键。
/// 从 `makeProfile` 原样搬出，覆写顺序一字未动。
/// ⚠ 这里**不**再改写一次性截图那两枚键（截图通路收敛，docs/截图通路收敛_plan.md 刀 2）：
/// 出图名与帧号是 `POST /shot` 的请求字段，尺寸走 `applyShotGate` 的 `headless_size`。
void applyDeliveryRuntimeLua(const std::string& outDir, const ProfileOpts& o)
{
    std::string rt = readTextFile(outDir + "/runtime.lua");
    // 🔴 用 subLuaLine（第一条**未注释**的键行）而不是 replaceValue（裸 find）：
    //    交付 runtime.lua 的头部注释里就写着 "`headless = false` 是这条配置存在的理由" 这样的句子，
    //    裸 find 会把覆写打进**注释**、真键留在 false —— 实测（village_fantasy 对齐档，2026-12-18）
    //    引擎因此以窗口模式跑在 2800×1575 上，而工具以为它是 headless 1280×720（边宽列当场不适用）。
    //    这与 camera.lua 的 frame_yaw 注释陷阱（债-140）是同一条教训：键的「第一处命中」不是「生效处」。
    subLuaLine(rt, "headless", "true", "runtime.lua");
    // 尺寸覆写是**可选**的（默认关：现有判据全部钉 1280×720，隐式改尺寸 = 换口径）。
    // 表值必须走 replaceTableValue，理由见其注释（replaceValue 会截在花括号里的逗号；
    // 而参数**不含花括号**——含了就写出嵌套表，缺陷 B 的根因，函数内有形状自检）。
    if (o.overrideHeadlessSize)
        replaceTableValue(rt, "runtime.lua", "headless_size",
            std::to_string(o.size[0]) + ", " + std::to_string(o.size[1]));

    // ── 升频 / FSR 臂（批 14.5 量「闪烁↔鬼影」跷跷板）──
    // 键表与守卫都在 `fsrKeyValues` / `checkFsrOpts`，合成路径共用同一份（理由见彼处）。
    for (const auto& fk : fsrKeyValues(o))
        replaceValue(rt, "runtime.lua", fk.first, fk.second);
    // ── 第 11/12 例外门（`rtgi-motion`）：rtgi.enabled / rtgi.realtime ──
    // 默认两枚门都关 = **不写键** = 交付配置原样 = 其他命令逐位不变。
    // 🔴 用 `overrideValueInTable` 而不是任务速记的 `replaceValueInBlock`，是实测挡下来的：
    // 交付 runtime.lua 的 rtgi 块里，真键 `enabled = true` **之前**的注释行（「上一版（滚回
    // 关闭）= `enabled = false`」）就含 `enabled = ` 字样，而 `replaceValueInBlock` 是**裸 find**
    // 不跳注释 ⟹ 它会改写注释、真键静默不动（同 `findClipModeKey` 记过的注释陷阱，方向从
    // 「读出注释里的数」变成「写进注释里」同样致命）。`overrideValueInTable` 走 `findKeyHits`
    // （行注释排除 + 表跨度限定 + 命中不唯一即抛），三种失效形态全部出声。
    if (o.overrideRtgiEnabled)
        overrideValueInTable(rt, "runtime.lua", "rtgi", "enabled",
            o.rtgiEnabledValue ? "true" : "false");
    if (o.overrideRtgiRealtime)
        overrideValueInTable(rt, "runtime.lua", "rtgi", "realtime",
            o.rtgiRealtimeValue ? "true" : "false");
    // 第 13/14 例外门（`temporal-tail --motion step --denoise`）：去噪鬼影量具的**自变量**。
    // ⚠ 交付配置自 2026-11-19 起 `restir` / `denoise_shape` / `denoise_split_tail` 默认 true ⟹ N0
    //   必须**显式写 false**，不能再靠"不写键 = 交付原值 false"（否则 N0 也带去噪尾，
    //   N0/N1 对比变成同一条臂）。`denoise_split_tail` 蕴含 `denoise_shape`，两扇门必须一起关。
    if (o.overrideRtgiDenoiseShapeOff)
        overrideValueInTable(rt, "runtime.lua", "rtgi", "denoise_shape", "false");
    if (o.overrideRtgiDenoiseShape)
        overrideValueInTable(rt, "runtime.lua", "rtgi", "denoise_shape", "true");
    if (o.overrideRtgiDenoiseSplitTailOff)
        overrideValueInTable(rt, "runtime.lua", "rtgi", "denoise_split_tail", "false");
    writeTextFile(outDir + "/runtime.lua", rt);
}

/// 交付配置模式 · diagnostics.lua 域：rpc / rpc_port 恒覆写，picking 只在门开时写。
/// 同一个 `dg` 上改完再一次性写盘（早写一次 = picking 覆写被丢掉）。
void applyDeliveryDiagnosticsLua(const std::string& outDir, const ProfileOpts& o)
{
    std::string dg = readTextFile(outDir + "/diagnostics.lua");
    replaceValue(dg, "diagnostics.lua", "rpc", "true");
    replaceValue(dg, "diagnostics.lua", "rpc_port", std::to_string(8788));
    // ⚠ picking 覆写门在下面（同一个 dg 上继续改），所以这里**不**提前 writeTextFile

    // 三个**显式门**（默认关 = 一个键都不多写）。开着的语义 = 这次跑的就是 A/B 的另一侧，
    // 或需要 object_id 观测通道。见 ProfileOpts 的注释。
    if (o.overridePicking)
        replaceValue(dg, "diagnostics.lua", "picking", o.picking ? "true" : "false");
    writeTextFile(outDir + "/diagnostics.lua", dg);
}

/// 交付配置模式 · scene.lua 域：env / ao 强度、整段重写 taa 块、帧驱动 spin 诊断键。
/// 四个门默认全关 = 只重写 taa 块 = 逐位今天（`rewriteTaaBlock` 的默认态约定）。
void applyDeliverySceneLua(const std::string& outDir, const ProfileOpts& o)
{
    std::string sc = readTextFile(outDir + "/scene.lua");
    if (o.overrideEnvIntensity) {
        std::ostringstream v;
        v << std::setprecision(17) << o.envIntensity;
        // ⚠ 表名是 `environment`，**不是** `env`（实测第一版按 "env = {" 找，直接抛
        //   「交付配置 scene.lua 里没有表 env」）。而键名在 shader/文档里一律叫 env，
        //   正是这种"配置里叫 environment、口头叫 env"的错位最容易让覆写静默打偏。
        // 🔴 2026-11-21 起走 `forceValueInTable`（缺席即插）而不是 `replaceValueInBlock`：
        //   出厂 scene.lua 的 `intensity` 已随场景默认下沉进资产 sidecar 的 `scene` 段，
        //   只替换旧值的写法会抛「表里没有键」。本门的语义本来就是"这次运行显式用这个值"
        //   ⟹ 写进全局配置正是它该做的事（引擎据此置 `environmentIntensityOverridden`：只压
        //   **强度单元**，天空来源照旧来自 sidecar —— 拆之前它会连来源一起压掉而拒启动），
        //   见该函数注释与 docs/场景配置下沉_plan.md §2。
        forceValueInTable(sc, "scene.lua", "environment", "intensity", v.str());
    }
    if (o.overrideAoStrength) {
        std::ostringstream v;
        v << std::setprecision(17) << o.aoStrength;
        forceValueInTable(sc, "scene.lua", "ao", "strength", v.str());  // 同上（ao 表整张缺席）
    }
    if (!o.preserveSceneTaa)
        rewriteTaaBlock(sc, o);
    // 帧驱动 spin（诊断激励门）。**只在门开时写**：不写 = 交付配置原样 = 逐位今天。
    // 键名拼错在这里是**静默**的（scene.lua 的未知键引擎不打警告），所以消费方
    // temporal-motion 另有在场性守卫：运动组的连拍若逐位相同 = 键没生效 = 立刻停下。
    if (o.spinFrameAngle != 0.0) {
        std::ostringstream spin;
        spin << std::setprecision(17)
             << "    spin_frame_angle = " << o.spinFrameAngle << ",\n"
             << "    spin_axis = { " << o.spinAxis[0] << ", " << o.spinAxis[1] << ", "
             << o.spinAxis[2] << " },\n";
        insertAfterKey(sc, "scene.lua", "spin", spin.str());
    }
    writeTextFile(outDir + "/scene.lua", sc);
}

/// 合成 profile 的 render_graph.lua：整份拷模板（模板 = qa/configs/analytic，
/// 刀② 后其内容为空表 = 内建 deferred；variant 键与重写机制已随 RgGraphVariant 删除，
/// git:docs/archive/图变体收敛_plan.md §6.1-2）。
void writeSyntheticRenderGraphLua(const std::string& outDir)
{
    // render_graph.lua 定义图本身，**必须整份拷**（缺文件虽回落内建 deferred，但合成
    // 路径保持"目录自足"的既有纪律：六份配置一个不缺，见 smoke.py CONFIG_FILES 同因）。
    fs::copy_file(profileTemplate() + "/render_graph.lua", outDir + "/render_graph.lua",
        fs::copy_options::overwrite_existing);
}

/// 合成 profile 的 runtime.lua（**从零写**，不是覆写）：尺寸 / 窗口与呈现模式 + 升频与 aa 键。
/// 嵌套形状适配（`temporal`/`jitter` 归进 `fsr = { … }`）只在这一侧需要，理由见函数内注释。
///
/// 🔴 这里**不写**一次性截图那几枚键（出图名 / 尺寸 / 帧号）：出图名与帧号是 `POST /shot` 的请求
/// 字段，尺寸就是上面那行 `headless_size`（创建期量，`applyShotGate` 覆写它）。旧模板为此留过
/// 一份「截图表必须自成一块、每键以 `,` 收尾」的排版地雷注释——键没了，地雷也一起没了，
/// 但**别把它加回来**：那份注释记的实测失效（覆写把尾部 ` } }` 吃掉 ⟹ lua 语法错）现在由
/// `requireLuaSyntax` 在生成期兜。
void writeSyntheticRuntimeLua(const std::string& outDir, const ProfileOpts& o)
{
    // 升频 / aa 键（批 14.5 引入，批 14.6 三态化）。合成路径的 runtime.lua 是**从零写的**、
    // 这些键根本不存在 ⟹ 必须在这里追加。只改交付那条路径的后果：`--target edge`（闭式唯一
    // 适用的靶）上的 FSR 臂静默跑成原生分辨率，却标着 "@0.75" 报进表里。
    // 键源与交付路径**同一个 fsrKeyValues**；这里只多做一步形状适配：`temporal`/`jitter`
    // 归进嵌套的 `fsr = { … }` 表（引擎只从块内读它们，扁平写出 = 静默读默认）。
    std::string fsrLua;
    std::string fsrBlock;
    for (const auto& fk : fsrKeyValues(o)) {
        if (fk.first == "temporal" || fk.first == "jitter") {
            fsrBlock += (fsrBlock.empty() ? "  fsr = { " : ", ") + fk.first + " = " + fk.second;
            continue;
        }
        fsrLua += "  " + fk.first + " = " + fk.second + ",\n";
    }
    if (!fsrBlock.empty())
        fsrLua += fsrBlock + " },\n";
    writeTextFile(outDir + "/runtime.lua",
        "return { headless = true, headless_size = { " + std::to_string(o.size[0]) + ", "
            + std::to_string(o.size[1]) + " },\n"
          "  win_size = { 800, 600 }, show_after = -1, present_mode = \"immediate\",\n"
          "  ui_font = \"\", ui_font_size = 18.0,\n"
          // 合成 profile 没有 rtgi 块 ⟹ 没有实时链；而 denoise_shape/denoise_split_tail 的
          // 代码默认是 true 且蕴含 gi.realtime ⟹ 不钉死就启动即失败（特性计划拒绝落图）。
          // 这与 qa/configs/analytic/runtime.lua 自己的选择同值同理由（2026-11-22 默认翻转后）。
          "  rtgi = { denoise_shape = false, denoise_split_tail = false },\n"
          + fsrLua
          + "}\n");
}

/// 合成 profile 的 diagnostics.lua：先拿解析器源码校验键名，再整份写出。
/// 🔴 诊断 lua 里**没有** G-buffer 直读键（截图通路收敛 §3：它随配置驱动自截一起删，
/// 通道改走 `/shot {"gbuf": N}`）。`assertKeys` 只查 emitted ⊆ known，先删 emitted 安全。
void writeSyntheticDiagnosticsLua(const std::string& outDir, const ProfileOpts& o)
{
    const std::set<std::string> diagKeys = {"no_vvl", "no_hdr", "no_present", "vtx_canary",
        "texel_canary", "style_dist", "tex_dist", "texture_force_size",
        "texture_force_white", "texture_force_unorm", "profiler", "imgui", "config_reload",
        "shader_reload", "picking", "rpc", "rpc_port"};
    assertKeys("diagnostics.lua", diagKeys, knownRootKeys("rgl/base/diagnostics_impl.cppm"));
    // 🔴 **一枚键一行、且键在行首**：`ensureRpcProfileForm` 的覆写与追加都走「顶层键」口径
    // （`findKeyHits` 要求键是行首第一个 token）。旧排版把 picking/rpc/rpc_port 挤在同一行，
    // 于是那枚口径找不到它们 ⟹ 追加出重复键（本轮实测：自检抛「顶层键 rpc 命中 0 处」）。
    // 同一条教训在 `writeSyntheticRuntimeLua` 的旧注释里记过一次（截图表必须自成一块）。
    writeTextFile(outDir + "/diagnostics.lua",
        std::string(
            "return {\n"
            "  no_vvl = false, no_hdr = false, no_present = false, vtx_canary = false,\n"
            "  texel_canary = -1, style_dist = false, tex_dist = false,\n"
            "  texture_force_size = 0, texture_force_white = false, texture_force_unorm = false,\n"
            "  profiler = 0, imgui = false, config_reload = false, shader_reload = false,\n"
            "  picking = ")
        + lb(o.picking) + ",\n  rpc = true,\n  rpc_port = 8788,\n}\n");
}

/// 合成 profile 的 scene.lua：entities / material_styles / deferred_styles /
/// environment / light / spin / ao（+ TAA 时的 taa 调参段）。原 styles 表随刀②.2 删除。
void writeSyntheticSceneLua(const std::string& outDir, const ProfileOpts& o)
{
    std::set<std::string> sceneKeys
        = {"entities", "material_styles", "deferred_styles", "transparent_styles",
           "environment", "light", "spin", "exposure", "ao"};
    if (o.aa == Aa::Taa)
        sceneKeys.insert("taa");  // 只在 TAA 真在图时写这段（批 14.6：开关在 runtime 的 aa，本块只剩调参）
    assertKeys("scene.lua", sceneKeys, knownRootKeys("rgl/base/scene_config_impl.cppm"));
    // 三枚 double 分量的文本（light 方向 / ambient）。🔴 原先是 `std::to_string` = **固定 6 位
    // 小数**（不是 6 位有效数字）：0.5 打成 "0.500000" 还无害，但 `--ambient 0.0000001` 会被
    // 打成 "0.000000" = 引擎静默读到 0，而工具以为写了那个值。改成与整张 lua 同一档 17 位往返。
    const auto j3 = [](std::array<double, 3> a) {
        return g17(a[0]) + ", " + g17(a[1]) + ", " + g17(a[2]);
    };
    // entities：默认一份 glb；entitiesLua 非空 = 整条由调用侧给（内建合成靶 aa_target
    // 没有 glb 文件）。拼错 type 不会静默——parseEntityItem 直接启动报错列合法值。
    const std::string entities = o.entitiesLua.empty()
        ? "    entities = { { type = \"model\", file = \"models/" + o.glb + "\" } },\n"
        : "    entities = { " + o.entitiesLua + " },\n";
    // TAA 调参段（批 12.6 引入；批 14.6：**不再写 enabled**——开关在 runtime 的 aa 三态）：
    // 其余走引擎默认（运动补偿开）——写出来的键越少，漂移面越小。两个消融开关各有用途：
    // jitter_scale=0 = 只留时域累积；feedback=1 = 只抖不滤（输出 = 本帧，temporal 的阳性
    // 锚点组。别写 0——0 是「只要裁剪后的历史、完全丢本帧」的退化反馈环，测出来的不是
    // 闪烁本体）。
    const std::string taa = o.aa == Aa::Taa
        ? "    taa = { feedback = " + g17(o.taaFeedback)
              + ", jitter_scale = " + g17(o.taaJitterScale)
              + ", base_space = " + lb(o.taaBaseSpace)
              // 输入侧重建核（批 13.8）：0 = 双线性 = 引擎默认 = 不写键
              + (o.taaInputKernel != 0.0
                     ? ", input_kernel = " + g17(o.taaInputKernel)
                     : "")
              // 历史裁剪消融门（批 13.11）：0 = 现行 = 不写键。合成靶也要能跑——
              // 「修法不得是 bistro 专用」这条护栏要求同一臂在合成靶上同向。
              + (o.taaClipMode != 0.0
                     ? ", clip_mode = " + g17(o.taaClipMode) + ", clip_soft = "
                           + g17(o.taaClipSoft)
                     : "")
              + " },\n"
        : "";
    // styles 段从唯一接线数据档 configs/material_wiring.lua 派生（材质接线收敛刀 1）：
    // 旧版这里硬编码着一份**已退役**的 pattern 表（Emissive→light / Foliage→vegetation，
    // 出厂 configs/scene.lua 债-161 批 B 已删）和 deferred_styles，与交付真相漂移多年无人发现。
    // 现在合成 profile 与工厂读同一张表、同一套 schema 校验；读不到/坏档 = 抛（拒绝在默认值上下判据）。
    auto wiring = loadMaterialWiring(projectRoot() + "/" + std::string(kWiringFileName));
    if (!wiring)
        throw std::runtime_error("合成 profile 读接线数据档失败: " + wiring.error().message);
    const std::string styles = syntheticStyleLua(*wiring);
    writeTextFile(outDir + "/scene.lua",
        "return {\n" + entities
          + styles
        // 环境（intensity 由 ProfileOpts 给；env 文件与交付配置同一张 .hdr）。
        // ⚠ 资产**恒发**保持既有口径：intensity=0 时 IBL 两路与天穹一起归零
        //   （light.frag 天穹分支门控 `mipRange>0 && intensity>0`，env 总闸语义，
        //   2026-10-18 探针重立定案，git:docs/archive/图变体收敛_plan.md §6.2）。原 skybox 标志
        //   （forward draw 侧 knob）已随刀②.2 删除，不再写出。
          + "    environment = { hdr = \"env/san_giuseppe_bridge_4k.hdr\", hdr_size = 2048,\n      intensity = "
            + g17(o.envIntensity) + " },\n"
          + "    light = { direction = { "
            + j3(o.lightDir) + " }, color = { 1.0, 1.0, 1.0 },\n      intensity = "
            + g17(o.lightIntensity) + ", ambient = { " + j3(o.ambient) + " } },\n"
            + "    spin = false, exposure = " + g17(o.exposure)
            + ",\n    ao = { strength = " + g17(o.aoStrength) + " },\n"
            + taa + "}\n");
}

}  // namespace

/**
 * 生成一份 profile 目录。**本函数只负责两件事**：先过两条路径共用的守卫，再按**固定顺序**
 * 调用各配置域的覆写/写出函数。顺序就是口径——后一条覆写踩在前一条的结果上，换序 = 换一台
 * 仪器，所以域函数怎么切都不许动这里的调用次序。
 *
 * 两条路径（`deliveryConfigDir` 有没有给）各自的域函数都在本文件：交付侧 = 读回仓库配置逐键
 * 覆写（`applyDelivery*Lua`），合成侧 = 从零写整份 lua（`writeSynthetic*Lua`）。
 */
std::string makeProfile(const std::string& outDir, const ProfileOpts& o)
{
    // 守卫放在**最前面**：两条 profile 路径（交付 / 合成）都必须过它，放后面会被早退路径绕掉。
    checkFsrOpts(o);
    // 第 4 例外门（覆写**交付** shadow.lua 的软影轴）只在交付配置路径里有实现。放在最前面
    // 的理由：门开了却走合成路径 = **静默不生效** = 在出厂值上下判据，必须在生成期就拒。
    // 第 5 例外门（一次性截图形态）**两条路径都有实现**——它只写 runtime.lua 的 headless_size
    // 与 diagnostics.lua 的 rpc 形态（`applyShotGate` 写后读回自检，键不在就抛），故不要求
    // deliveryConfigDir。
    if (o.deliveryConfigDir.empty() && o.overrideShadowRoute)
        throw std::runtime_error(
            "overrideShadowRoute 是交付配置模式的例外门（它覆写的是**交付** shadow.lua 的 "
            "mode/izb/sun_degrees），而本 opts 没给 deliveryConfigDir ⟹ 这个门根本没有实现路径"
            "（合成 profile 请直接写 shadowPass / shadowLuaOverride 等字段）。"
            "开着门却静默不生效 = 在出厂值上下判据，拒绝生成");
    // 第 6/7 例外门（shadow_lod / csm.force_cascade）同罪同判据：它们覆写的是**交付**配置里
    // 的两枚键，合成 profile 的 runtime.lua 里连 meshlet 块都没有（写了 = overrideValueInTable
    // 抛「没有表 meshlet」，但那是在一半生成状态下抛，排查成本更高），故同样在生成期就拒。
    if (o.deliveryConfigDir.empty() && (o.overrideShadowLod || o.overrideShadowForceCascade))
        throw std::runtime_error(
            "overrideShadowLod / overrideShadowForceCascade 是交付配置模式的例外门（覆写**交付** "
            "runtime.lua 的 meshlet.shadow_lod 与 shadow.lua 的 csm.force_cascade），而本 opts "
            "没给 deliveryConfigDir ⟹ 没有实现路径。开着门却静默不生效 = 在出厂值上下判据，拒绝生成");
    // 第 8 例外门（换 entities 装程序化靶）同罪同判据：合成路径的 scene.lua 是**从零写的**，
    // entities 由 glb / entitiesLua 两枚既有字段给，根本没有「覆写交付 entities」这回事。
    if (o.deliveryConfigDir.empty() && o.overrideDeliveryEntities)
        throw std::runtime_error(
            "overrideDeliveryEntities 是交付配置模式的例外门（它覆写的是**交付**里生效的那份 "
            "entities 表：无 scene_profile 时是 scene.lua 顶层，有则是对应场景档 scenes/<name>.lua），"
            "而本 opts 没给 deliveryConfigDir ⟹ 没有实现路径（合成 profile 请直接给 "
            "glb / entitiesLua）。开着门却静默不生效 = 场景里装的根本不是靶，拒绝生成");
    // 第 9 例外门（coordinate.rebase）同罪同判据：它覆写的是**交付** runtime.lua 里的键，
    // 合成 profile 的 runtime.lua 里没有 coordinate 块（overrideValueInTable 会抛「没有表
    // coordinate」，但那是在一半生成状态下抛，排查成本更高），故同样在生成期就拒。
    if (o.deliveryConfigDir.empty() && o.overrideCoordinateRebase)
        throw std::runtime_error(
            "overrideCoordinateRebase 是交付配置模式的例外门（覆写**交付** runtime.lua 的 "
            "coordinate.rebase），而本 opts 没给 deliveryConfigDir ⟹ 没有实现路径。开着门却静默"
            "不生效 = 四格对拍里两格跑在同一个开关态上，拒绝生成");
    // 第 11/12 例外门（rtgi.enabled / rtgi.realtime，`rtgi-motion`）同罪同判据：合成 profile
    // 的 runtime.lua 是从零写的、没有 rtgi 块（写了 = 静默不生效 = 采的是探针 GI 或门关图）。
    if (o.deliveryConfigDir.empty() && (o.overrideRtgiEnabled || o.overrideRtgiRealtime
            || o.overrideRtgiDenoiseShape || o.overrideRtgiDenoiseShapeOff
            || o.overrideRtgiDenoiseSplitTailOff))
        throw std::runtime_error(
            "overrideRtgiEnabled / overrideRtgiRealtime / "
            "overrideRtgiDenoiseShape / overrideRtgiDenoiseShapeOff / overrideRtgiDenoiseSplitTailOff "
            "是交付配置模式的例外门（覆写**交付** runtime.lua 的 rtgi 块），而本 opts 没给 "
            "deliveryConfigDir ⟹ 没有实现路径（合成 profile 的 runtime.lua 里根本没有 rtgi 块）。"
            "开着门却静默不生效 = 在门关态上量「实时链 / ReSTIR / 去噪的运动态」，拒绝生成");
    fs::create_directories(outDir);
    // ── 交付配置模式（批 13.1e）：基底 = 仓库 configs/，只覆写 headless / rpc / taa ──
    // 判据必须在**用户实际跑的那份配置**上求值（ProfileOpts::deliveryConfigDir 的注释里
    // 记着这条是怎么用一轮假绿换来的）。刻意**不**在这里重抄 env/ao/shadow/light：
    // 那些键的真相在交付配置里，工具再抄一份就是第二份真相，会漂移。
    if (!o.deliveryConfigDir.empty()) {
        copyDeliveryConfig(outDir, o);
        applyDeliveryRuntimeLua(outDir, o);
        applyDeliveryDiagnosticsLua(outDir, o);
        applyDeliverySceneLua(outDir, o);
        // 机位写进 camera.lua（**从第 1 帧生效**，理由见 ProfileOpts::hasCamera 的注释）
        applyCameraLua(outDir, o);
        // 第 4/5 例外门（批 N6d `shadow-softness`）：门闭 = 函数第一行返回 = 交付配置
        // 一个键都不多写 = 现有判据逐位不变。放在既有写盘**之后**、直接读写 profile 目录，
        // 是为了让 makeProfile 本体不掺这两个门的 if（护栏：认知复杂度；语义：
        // 「门闭 = 逐位不变」由门函数自己保证，不靠调用侧记得加 if）。
        applyShadowRouteGate(outDir, o);
        applyShotGate(outDir, o);
        // 第 6/7 例外门（`shadow-cascade-seam` 的两枚自变量）。放在两条既有门**之后**：
        // applyShadowRouteGate 会整值重写 shadow.lua 的 mode/izb、applyShotGate 会重写
        // runtime.lua 的 headless_size，本批两门各自 read-modify-write 同一份文件，顺序 = 后写的
        // 吃前写的结果（换序 = 前面的覆写被丢掉）。门闭 = 各自第一行返回 = 逐位不变。
        applyShadowLodGate(outDir, o);
        applyShadowForceCascadeGate(outDir, o);
        // 第 8 例外门（换 entities 装程序化靶）。放在 applyDeliverySceneLua **之后**：
        // 那枚函数是 scene.lua 的既有写者（env/ao/taa/spin 覆写 + 一次性写盘），本门在它
        // 落盘的文本上继续 read-modify-write——换序 = 本门的覆写被 applyDeliverySceneLua
        // 的写盘丢掉（场景装回 bistro 而判据照跑 = 静默换靶）。门闭 = 第一行返回 = 逐位不变。
        applyDeliveryEntitiesGate(outDir, o);
        // 第 9 例外门（coordinate.rebase）。放在第 8 枚之后：两枚门各自 read-modify-write
        // 同一批已落盘的 profile 文件，顺序 = 后写的吃前写的结果。门闭 = 第一行返回 = 逐位不变。
        applyCoordinateRebaseGate(outDir, o);
        // 第 10 例外门（wet 对比度，债-154 的亚阈值注入臂）。放在第 9 枚之后、requireLuaSyntax
        // 之前：同上一条——各门 read-modify-write 同一份 runtime.lua，后写的吃前写的结果。
        // 门闭 = 第一行返回 = 逐位不变（六臂里只有 offT 开这扇门）。
        applyWetContrastGate(outDir, o);
        // 所有覆写落盘后统一过一遍语法护栏（理由见该函数注释：坏配置必须在生成期点名文件，
        // 不能变成引擎的 `'{' expected` 天书）。
        requireLuaSyntax(outDir);
        return outDir;
    }
    // 合成路径：render_graph 整拷 → 三份 json/lua → runtime / diagnostics / shadow / scene 逐份写。
    writeSyntheticRenderGraphLua(outDir);
    for (const char* j : {"log_level.json", "shaderRefLogLevel.json"})
        fs::copy_file(profileTemplate() + "/" + j, outDir + "/" + j,
            fs::copy_options::overwrite_existing);
    // sim.lua：时间三键（fixed_hz / max_sub_steps / frame_delta_clamp_seconds）是**必填**，
    // 缺文件 = 引擎启动失败（2026-12-18 `imgqa swim --evssm` 实测：
    // `[ConfigLoadFailed] sim config … cannot open file`）。模板里有这份，整拷即可；
    // 本行之前合成 profile 一直缺它，凡是走合成路径且不带很短的运行窗口的命令都会撞。
    fs::copy_file(profileTemplate() + "/sim.lua", outDir + "/sim.lua",
        fs::copy_options::overwrite_existing);
    writeSyntheticRuntimeLua(outDir, o);
    writeSyntheticDiagnosticsLua(outDir, o);
    writeSyntheticShadowLua(outDir, o);  // 阴影门（整段实现见该函数注释）
    writeSyntheticSceneLua(outDir, o);
    applyCameraLua(outDir, o);  // 合成路径同样支持机位/帧驱动 yaw（见 applyCameraLua 注释）
    // 第 5 例外门（一次性截图形态：headless_size + RPC 形态）。门闭 = 函数第一行返回 = 现有合成判据逐位不变。
    applyShotGate(outDir, o);
    requireLuaSyntax(outDir);  // 同交付路径：合成串写坏也要在生成期出声
    return outDir;
}

}  // namespace RGL::imgqa
