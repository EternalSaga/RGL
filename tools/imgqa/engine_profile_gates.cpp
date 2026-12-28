// 交付/合成共用例外门（第 4..8 枚）——从 `engine_profile.cpp` 原样搬出（一字未改语义），
// 搬出理由与五条门的共同契约 = `engine_profile_gates.h` 头注。
#include "engine_profile_gates.h"
#include "fmt.h"  // 读数格式化单点（fx2/fx3/fx4/fx6/g17/fixedN）：本 TU 原地的同名格式化函数改成一行转发
#include "imgqa_io.h"  // 读写唯一口径层；本文件的 readFile / 写文件副本已全部并入它

#include "imgqa.h"
#include "engine_lua_edit.h"
#include "engine_profile_camera.h"  // deliverySceneProfileName：与机位写入共用一份档名解析

#include <filesystem>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace Knodax::imgqa {
namespace {

/**
 * 块内键的**写后读回**（第 6/7 例外门共用）。读回的是 `topLevelValueOf(表名)` 拿到的**整块
 * 值文本**，再在里面找 `键 = 值`。为什么不在全文里搜：
 *  ① 块内搜 = 只可能命中本块的那枚键（与 `overrideValueInTable` 的「表跨度内未命中 = 不越界
 *     去别的表找」同口径）——覆写与自检**必须同一套定位判据**，否则覆写打偏到别的块而自检说
 *     「没问题」，自检就成了摆设（`applyShadowRouteGate` 的注释把这条写在了顶层口径上）；
 *  ② 带 ` = ` 的形态顺带避开同前缀兄弟键（`shadow_lod_fallback` 不含 `shadow_lod = `）。
 * ⚠ 本自检**不是**「引擎读到的值」的终局证据，它只保证「我写进去的就是我要的那个值」。引擎
 * 是否真按这个值跑，由消费方的**引擎回显对账**钉（`shadow_cascade_seam.cpp` 查
 * `csm.force_cascade=` 与 `min(D=` 两条回显）。两层各管一段，缺任一段就有一段静默。
 */
void requireBlockKey(const std::string& text, const std::string& file,
    const std::string& table, const std::string& key, const std::string& value)
{
    const std::string block = topLevelValueOf(text, table, file);
    if (block.find(key + " = " + value) == std::string::npos
        && block.find(key + "=" + value) == std::string::npos)
        throw std::runtime_error(file + " 覆写后自检失败：`" + table + "." + key
            + "` 读回的不是 " + value + "（读回块 = " + block
            + "）——覆写打偏或被别处盖掉，拒绝在旧值上下判据");
}

}  // namespace

/**
 * 第 4 个例外门（批 N6d）：覆写交付配置 `shadow.lua` 的软影滤波轴。
 * 门闭 = 直接返回（一个键都不写 = 现有判据逐位不变）。
 * @throws 档名非法 / 键缺失 / 太阳角给了不消费它的档
 */
void applyShadowRouteGate(const std::string& dir, const ProfileOpts& o)
{
    if (!o.overrideShadowRoute)
        return;
    const std::string mode = o.shadowRouteMode;
    if (mode != "none" && mode != "csm" && mode != "pcss" && mode != "evssm")
        throw std::runtime_error("overrideShadowRoute=true 而 shadowRouteMode='" + mode
            + "' 不是 none|csm|pcss|evssm 之一（拼错的档名引擎只在启动期喊，本工具在生成期就拒）");
    std::string sh = readTextFile(dir + "/shadow.lua");
    overrideTopLevelValue(sh, "shadow.lua", "mode", "\"" + mode + "\"");
    // izb 强制关：整值换成**最小子表** `{ on = false }`（引擎硬切后只收子表形态，扁平
    // 布尔 = 启动报错）。留着它 = 硬影 mask 乘在软影之上 = 测的不是滤波轴（§4.1）。
    overrideTopLevelValue(sh, "shadow.lua", "izb", "{ on = false }");
    if (o.shadowRouteSunDegrees >= 0.0) {
        if (mode != "pcss" && mode != "evssm")
            throw std::runtime_error("shadowRouteSunDegrees="
                + std::to_string(o.shadowRouteSunDegrees) + " 而 mode='" + mode
                + "'：太阳角只有 pcss/evssm 两档消费，写进 none/csm = 配置里写了、什么都没发生");
        std::ostringstream v;
        v << std::setprecision(17) << o.shadowRouteSunDegrees;  // 17 位 = double 往返，同 engine_profile.cpp 头注
        overrideValueInTable(sh, "shadow.lua", mode, "sun_degrees", v.str());
    }
    // 写出后自检：读回**解析后的值**比对，而不是在文件里搜字面量。
    // "覆写了但没生效"是这类工具最贵的失效（键名打偏 = 静默拿出厂值下判据）。
    // ⚠ 刻意不用 `sh.find("on = true") == npos` 那种"旧值离场"搜法：它把判据耦合到
    //   **全文**（含注释）——configs/shadow.lua 的注释块正在讲子表形态怎么写，哪天补一行
    //   `-- izB = { on = true, ... }` 示例，旧搜法就抛一句看不懂的"自检失败"。
    const bool modeOk = topLevelValueOf(sh, "mode", "shadow.lua") == "\"" + mode + "\"";
    const bool izbOk = topLevelValueOf(sh, "izb", "shadow.lua") == "{ on = false }";
    if (!modeOk || !izbOk)
        throw std::runtime_error("shadow.lua 覆写后自检失败（mode=" + mode
            + " / izb = { on = false } 之一没真正落上，读回值 = \"" + topLevelValueOf(sh, "mode", "shadow.lua")
            + "\" / \"" + topLevelValueOf(sh, "izb", "shadow.lua")
            + "\"）——拒绝在旧值上下判据");
    writeTextFile(dir + "/shadow.lua", sh);
}

/**
 * 把已落盘的 profile 目录铺成「可被 RPC 驱动」的形态（幂等）。契约与两条选路理由见头注。
 *
 * 为什么放在门层而不是会话层（`engine.cpp`）：本函数认得 `diagnostics.lua` 这个文件名，而会话层
 * 的头注写明它「不认识任何一份 lua 文件的名字」——改超时/重试口径动那边，加一枚采集期的键动这里。
 */
void ensureRpcProfileForm(const std::string& dir, int port)
{
    const std::string file = "diagnostics.lua";
    std::string dg = readTextFile(dir + "/" + file);
    const std::string portText = std::to_string(port);
    for (const auto& [key, value] : std::vector<std::pair<std::string, std::string>>{
             {"rpc", "true"}, {"rpc_port", portText}}) {
        if (hasTopLevelKey(dg, key))
            overrideTopLevelValue(dg, file, key, value);
        else
            appendTopLevelKey(dg, file, key, value);
    }
    // 写后读回自检（与覆写同一套定位判据）：rpc 没落上 = 引擎根本不绑端口，后面每一条 RPC
    // 调用都会以「无响应」收场，而归因会绕到「引擎起不来」那条远路上去。
    if (topLevelValueOf(dg, "rpc", file) != "true")
        throw std::runtime_error(file + " 铺 RPC 形态后自检失败：`rpc` 读回的不是 true（读回 = "
            + topLevelValueOf(dg, "rpc", file) + "）——拒绝在没有采集通路的 profile 上跑判据");
    if (topLevelValueOf(dg, "rpc_port", file) != portText)
        throw std::runtime_error(file + " 铺 RPC 形态后自检失败：`rpc_port` 读回的不是 "
            + portText + "（读回 = " + topLevelValueOf(dg, "rpc_port", file) + "）");
    writeTextFile(dir + "/" + file, dg);
}

/**
 * 第 5 个例外门（批 N6d）：把 profile 切成**一次性截图**形态。门闭 = 直接返回 = 一个键都不写
 * = 现有判据逐位不变。
 *
 * 本门只写**创建期量** `headless_size`（截图尺寸 = 交换链 extent，改不了只能重启换档）+ 把
 * profile 铺成 RPC 形态。出图名与帧号是 `POST /shot` 的请求字段，不在配置里（口径与"为什么
 * 不许写回配置"见 `ProfileOpts::overrideShot` 的字段注释）。
 * @throws 出图名为空 / 帧号为负 / `headless_size` 不在或形状不认识 / 读回不是给定尺寸
 */
void applyShotGate(const std::string& dir, const ProfileOpts& o)
{
    if (!o.overrideShot)
        return;
    // 这两枚门开时必填，但**本门不消费**它们（消费方 = `runEngineOnce` 的 ShotOnce）。校验留在
    // 这里是合法的：门开而采集参数缺失 = 这台仪器连图落在哪里都不知道，必须在生成期就拒。
    if (o.shotFile.empty())
        throw std::runtime_error("overrideShot=true 而 shotFile 为空——截图落在哪里都不知道");
    if (o.shotFrame < 0)
        throw std::runtime_error("shotFrame 不能为负: " + std::to_string(o.shotFrame));
    const std::string want = std::to_string(o.size[0]) + ", " + std::to_string(o.size[1]);
    std::string rt = readTextFile(dir + "/runtime.lua");
    replaceTableValue(rt, "runtime.lua", "headless_size", want);
    // 写后读回：`replaceTableValue` 自带「扁平数值表」形状自检，但它证明不了**数值**是我们要的
    // 那一组（尺寸错 = 全部闭式取景错位，而判据可能照旧自洽地绿）。
    // ⚠ 读回必须与覆写**同一套定位判据**：`replaceTableValue` 是子串定位，而 `topLevelValueOf`
    // 是「键在行首」的顶层口径——合成 profile 的 runtime.lua 把 headless_size 写在
    // `return { headless = true, headless_size = { … }` 同一行（本轮实测：读回抛「命中 0 处」）。
    // 用行首口径去验子串口径写进去的东西 = 两条判据本来问的不是一个问题。
    if (const auto back = "headless_size = { " + want + " }"; rt.find(back) == std::string::npos)
        throw std::runtime_error("runtime.lua 覆写 headless_size 后自检失败：读回的不是 " + back
            + "——拒绝在别的画幅上量本量具");
    writeTextFile(dir + "/runtime.lua", rt);
    ensureRpcProfileForm(dir);
}

/**
 * 第 6 个例外门（`shadow-cascade-seam`，债-110）：覆写交付配置 `runtime.lua` 的
 * `meshlet.shadow_lod`（★18 远级簇 LOD 的 uniform 选级 D）。门闭 = 第一行返回 = 一个键都不
 * 多写 = 现有判据逐位不变。取值语义（-1 = 关 / 0 = 阳性对照 L0 臂 / N≥1 = 选级 D=N）的唯一
 * 真相源 = `configs/runtime.lua` 与 `kdx/runtime_config.cppm`，本函数只搬运不解释。
 * @throws 块/键不存在（`overrideValueInTable` 抛）/ 写后读回不是给定值
 */
void applyShadowLodGate(const std::string& dir, const ProfileOpts& o)
{
    if (!o.overrideShadowLod)
        return;
    std::string rt = readTextFile(dir + "/runtime.lua");
    const std::string v = std::to_string(o.shadowLodValue);
    overrideValueInTable(rt, "runtime.lua", "meshlet", "shadow_lod", v);
    requireBlockKey(rt, "runtime.lua", "meshlet", "shadow_lod", v);
    writeTextFile(dir + "/runtime.lua", rt);
}

/**
 * 第 7 个例外门（同上判据）：覆写交付配置 `shadow.lua` 的 `csm.force_cascade`（**强制选级
 * 诊断键**，不是画质旋钮）。为什么不并进第 4 枚（`overrideShadowRoute`）：那枚覆写的是**软影
 * 滤波轴**、且会连带把 `izb` 强制成 `{ on = false }`，与本键正交——两件事装一扇门，改一条
 * 必踩另一条（而这两条的改动缝本来就不同：一条是滤波档定案，一条是诊断仪器）。
 * 门闭 = 第一行返回 = 逐位不变。
 * @throws `csm` 块/键不存在 / 写后读回不是给定值
 */
void applyShadowForceCascadeGate(const std::string& dir, const ProfileOpts& o)
{
    if (!o.overrideShadowForceCascade)
        return;
    std::string sh = readTextFile(dir + "/shadow.lua");
    const std::string v = std::to_string(o.shadowForceCascadeValue);
    overrideValueInTable(sh, "shadow.lua", "csm", "force_cascade", v);
    requireBlockKey(sh, "shadow.lua", "csm", "force_cascade", v);
    writeTextFile(dir + "/shadow.lua", sh);
}

/**
 * 第 8 个例外门（`shadow-edge-ruler`）：把交付配置 scene.lua 的**顶层 entities 表**整值
 * 覆写成程序化靶（被测靶几何 = 实验自变量，交付场景 bistro 不是被测物；论证全文住
 * `imgqa.h` 的 ProfileOpts 字段注释）。覆写器 = `overrideTopLevelValue`（命中数 != 1 /
 * 形状不认识 = 抛）；写后读回**必须与覆写同一套定位判据**（`topLevelValueOf` 顶层口径），
 * 否则「打偏到别的表而自检说没问题」的形态又回来了（requireBlockKey 的同一条纪律，顶层版）。
 *
 * 🔴 2026-11-21 场景默认下沉后 entities 的真相源由**生效场景档**决定：
 *   · 声明 `shader_playground` 的交付配置（出厂 configs/）⇒ `playground.lua` 当前 profile 的
 *     `scene_profile`（本批起默认运行配置归 playground）；
 *   · 未声明的 qa/手写档 ⇒ `scene.lua` 的 `scene_profile`（空了则看顶层 entities）。
 * 解析口径共用 `deliveryEffectiveSceneProfileName`（与机位写入、闭式场景事实同一份）。
 * 两种形态，按同一套顶层判据裁决：
 *  A) 无生效 scene_profile：entities 住 `scene.lua` 顶层（qa 历史配置 / 手写档）→ 就地覆写；
 *  B) 有 `scene_profile = "<name>"`：entities 住 `scenes/<name>.lua` 顶层。此时**绝不能**
 *     写回 scene.lua：引擎对两来源同名键做冲突检查（`checkProfileConflicts`）⟹ 写进去不是
 *     「覆写生效」而是下一次启动直接报错。
 * 两处都没有 = 装靶的位置不存在（写进空气 = 判据照跑而场景没换）⟹ 抛。
 * 档名解析与机位写入（`writeCameraIntoSceneProfile`）共用同一份生效解析：
 * 两者写的是同一份场景档，各解析一次 = 两个「档名是什么」的判据会各自漂。
 * @throws entities 键不在/不唯一、两来源并存、档名拼不成路径、读回不含给定值
 */
void applyDeliveryEntitiesGate(const std::string& dir, const ProfileOpts& o)
{
    if (!o.overrideDeliveryEntities)
        return;
    if (o.deliveryEntitiesLua.empty())
        throw std::runtime_error("overrideDeliveryEntities=true 而 deliveryEntitiesLua 为空"
            "——装进场景的是哪个实体都不知道，拒绝生成");
    std::string file = "scene.lua";
    std::string text = readTextFile(dir + "/" + file);
    const std::string profileName = deliveryEffectiveSceneProfileName(dir);
    if (!profileName.empty()) {
        if (hasTopLevelKey(text, "entities"))
            throw std::runtime_error("scene.lua 同时写了顶层 `entities` 与生效场景档（"
                + profileName + "）"
                "——引擎判为两来源冲突（启动错误）。本门不替你猜哪份是真的，先删其中一份");
        file = "scenes/" + profileName + ".lua";
        text = readTextFile(dir + "/" + file);
    } else if (!hasTopLevelKey(text, "entities")) {
        throw std::runtime_error("scene.lua 既没有顶层 `entities` 也没有生效 `scene_profile`"
            "——装靶的位置不存在（写进空气 = 判据照跑而场景没换），拒绝生成");
    }
    overrideTopLevelValue(text, file, "entities", "{ " + o.deliveryEntitiesLua + " }");
    const std::string back = topLevelValueOf(text, "entities", file);
    if (back.find(o.deliveryEntitiesLua) == std::string::npos)
        throw std::runtime_error(file + " 覆写 entities 后自检失败：读回的不是 "
            + o.deliveryEntitiesLua + "（读回 = " + back
            + "）——覆写打偏或被别处盖掉，拒绝在交付场景上跑靶判据");
    // 同 requireLuaSyntax 的判据（它只看 profile 顶层目录，场景档在 scenes/ 子目录里），
    // 在这里对**被写的那一份**补上：值跨度算错时先炸在生成期，而不是引擎的 '{' expected。
    if (!bracesBalanced(text))
        throw std::runtime_error(file + " 覆写 entities 后花括号不配对"
            "——覆写原语吃掉了闭括号，拒绝把语法坏的配置交给引擎");
    writeTextFile(dir + "/" + file, text);
}
/**
 * 第 9 个例外门（`shadow-edge-rebase`，相对坐标批 5 第 2 刀）：覆写交付配置 `runtime.lua` 的
 * `coordinate.rebase`（渲染原点 rebase 总闸）。四格对拍的自变量**就是这一枚键**，
 * 与第 6/7 枚同族同判据；门闭 = 第一行返回 = 逐位不变。
 * ⚠ 本门只保证「写进去的是要的值」；引擎是否真按它跑由消费方查回显行
 * `coordinate.rebase = true`（写这行的理由与位置 → `kdx/main_impl.cppm` 的 wireTuningContexts）。
 */
void applyCoordinateRebaseGate(const std::string& dir, const ProfileOpts& o)
{
    if (!o.overrideCoordinateRebase)
        return;
    std::string rt = readTextFile(dir + "/runtime.lua");
    const std::string v = o.coordinateRebaseValue ? "true" : "false";
    overrideValueInTable(rt, "runtime.lua", "coordinate", "rebase", v);
    requireBlockKey(rt, "runtime.lua", "coordinate", "rebase", v);
    writeTextFile(dir + "/runtime.lua", rt);
}

namespace {

/// 从 `wet` 块的文本里取一枚数值键（第 10 枚门的**读**侧）。
/// 为什么要读而不是在工具里写死出厂值：出厂值住在 `configs/runtime.lua`，工具抄一份就是
/// 第二份真相（AGENTS 哲学第 1 条）——而本门要写的恰好是「出厂值 ± δ」，抄错了 δ 就白给。
/// 找不到键 = 抛（宁可不写，也不要「以为加了 δ、其实加在空气上」）。
double blockNumber(const std::string& block, const std::string& file, const std::string& table,
    const std::string& key)
{
    const size_t at = block.find(key);
    if (at == std::string::npos)
        throw std::runtime_error(file + " 的 `" + table + "` 块里没有键 `" + key
            + "` ⟹ 第 10 枚门（湿面对比度）无处可加 δ，拒绝在猜出来的出厂值上跑判据");
    const size_t eq = block.find('=', at + key.size());
    if (eq == std::string::npos)
        throw std::runtime_error(file + " 的 `" + table + "." + key + "` 不像 `键 = 值` 形态");
    return std::stod(block.substr(eq + 1));
}

/// 浮点字面量（17 位有效数字 = double 逐位往返）。
std::string luaDouble(double v)
{
    return g17(v);
}

}  // namespace

/**
 * 第 10 个例外门（`material-swim`，债-154）：把交付配置 `runtime.lua` 的 `wet` 块做一趟
 * **关于阈值的对称对比度展开**——`rough_lo −= δ`、`rough_hi += δ`。
 *
 * 🔴 为什么是「两端等量反向」而不是「整体加一个偏置」（这条必须写清，否则本门就是错的仪器）：
 * 材质场的二值阈值 = 全臂观测字节的 (min+max)/2，而湿面粗糙度 = `lerp(roughHi, roughLo, puddle)`
 * 是 `puddle` 的**线性**函数 ⟹ 阈值那条等值线**恰落在 `puddle = 0.5` 上，且只由两端点的
 * **中点**决定**。两端等量反向挪 ⟹ 中点不动 ⟹ `puddle = 0.5` 那条线一格都不跨阈值，
 * 而每一格的**数值**都按到那条线的距离被拉开 ⟹ **翻转率恒等于地板、连续量严格变大**。
 * 这就是债-154 要的「标签一张都不翻、但场确实动了」的注入本体。
 * ⚠ 单端挪（只动 rough_hi）会把中点也挪掉 ⟹ 阈值线平移 ⟹ 边界带上的格翻标签，
 *   注入就退化成「新旧判据都看得见」，本批的核心验收随之失效（实测见 material_swim.cpp 头注）。
 *
 * 与第 6/7/9 枚同族同判据（覆写的是 A/B 实验本身；门闭 = 第一行返回 = 逐位不变）；
 * 出厂值**从配置里读**（见 `blockNumber`），工具不抄第二份真相。
 * @throws wet 块/任一枚键不在、写后读回不是给定值
 */
void applyWetContrastGate(const std::string& dir, const ProfileOpts& o)
{
    if (!o.overrideWetContrast)
        return;
    std::string rt = readTextFile(dir + "/runtime.lua");
    const std::string block = topLevelValueOf(rt, "wet", "runtime.lua");
    const double d = o.wetContrastBias;
    const double lo = blockNumber(block, "runtime.lua", "wet", "rough_lo") - d;
    const double hi = blockNumber(block, "runtime.lua", "wet", "rough_hi") + d;
    if (!(lo > 0.0))
        throw std::runtime_error("第 10 枚门：rough_lo − δ = " + luaDouble(lo)
            + " 不是正数 ⟹ 粗糙度写负进 G-buffer 会被 clamp 成 0，注入形态就不是「对比度展开」了");
    const std::string slo = luaDouble(lo);
    const std::string shi = luaDouble(hi);
    overrideValueInTable(rt, "runtime.lua", "wet", "rough_lo", slo);
    requireBlockKey(rt, "runtime.lua", "wet", "rough_lo", slo);
    overrideValueInTable(rt, "runtime.lua", "wet", "rough_hi", shi);
    requireBlockKey(rt, "runtime.lua", "wet", "rough_hi", shi);
    writeTextFile(dir + "/runtime.lua", rt);
}

}  // namespace Knodax::imgqa
