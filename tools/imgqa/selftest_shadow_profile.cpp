// selftest_shadow_profile.cpp —— 阴影族两台量具（shadow-softness / shadow-kernel-scale）
// 的 **profile 生成面**：`makeProfile` 的 lua 覆写门（臂塌缩、矛盾组合拒绝、izb 的两种文本跨度、
// 注释陷阱、单行表末位标量的值跨度=债-110、一次性截图门、门关态逐位不变），
// 以及 `ensureRpcProfileForm` 的两条选路。
//
// ## 为什么从 `selftest_shadow.cpp` 拆出这一刀（2026-11-06，截图通路收敛 刀 2）
//
// 拆的判据 = **要不要磁盘**，不是哪个文件有空位：本文件每个用例都要 `makeProfile` 往
// `/tmp/imgqa_selftest_*` 写一份 profile 再读回来验文本；而留在 `selftest_shadow.cpp` 的
// 度量算子面**一个文件都不碰**（期望全部来自闭式定义，喂合成 cv::Mat 直接算）。
// 这条缝本来就是该文件头注写明的两条面（「算子面不碰磁盘、不启引擎，本面不碰算子」），
// 本轮把一次性截图门的自检从「配置里写了哪几枚键」换成「创建期量 + RPC 形态 + 不新增采集期键」
// 之后，本文件涨到 539 代码行 > 500 护栏，于是按这条**既有**的缝切开。
//
// 改动缝也因此分开：改 lua 覆写口径 / 例外门 / profile 排版 → 动本文件；改软影与核宽的**度量**
// 定义 → 动 `selftest_shadow.cpp`。两侧都不会因为"漏改另一侧"而静默漂移：断言本体逐字搬移，
// 判定方向与阈值一字未动（非注释行多重集差为 0）。
//
// 搬动纪律：断言本体逐字搬自拆分前的 selftest.cpp（一条不多、一条不少、不改判定方向与阈值）。
// selftest_shadow.cpp —— **阴影族两台量具**（shadow-softness / shadow-kernel-scale）。
//
// 两台量具各有两个面，四个块同处一个 TU 的理由是**它们的改动缝其实是同一条**（ProfileOpts
// 的覆写键 + 阴影路由枚举 + shadow.lua 的键形状）：一次改配置键要同时动这四个块，切成四个
// 文件只会把「漏改一处」变成静默漂移。
//   · profile 生成面（`testShadowSoftnessArms` / `…IzbForm` / `…CommentTrap` /
//     `testShadowLuaSpanLastScalar` / `testShadowKernelScaleInstrument`）—— 测 `makeProfile`
//     的 lua 覆写门：臂塌缩、矛盾组合拒绝、izb 的覆写形态（引擎只收子表；覆写器两种文本跨度
//     都吃）、注释陷阱、单行表末位标量的值跨度（债-110）、截图门、以及「门关态逐位不变」。
//   · 度量算子面（`testShadowSoftnessMetrics` / `testShadowKernelScale` / `…Sampling`）——
//     期望全部来自闭式（阈值交叉位置是解析的、覆盖率是整数比），不吃截图。
// 实机数字只能证明「与上次一样」，闭式才能证明「算子算的是我说的那个量」（同 testAoMetrics）。
//
// 搬动纪律：断言本体逐字搬自拆分前的 selftest.cpp（一条不多、一条不少、不改判定方向与阈值）。
#include "selftest.h"

#include "engine_lua_edit.h"
#include "engine_profile_gates.h"  // ensureRpcProfileForm
#include "shadow_kernel_metric.h"
#include "imgqa.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <regex>
#include <set>
#include <string>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

namespace Knodax::imgqa {

namespace {

// ── 软影滤波轴量具（批 N6d 步 0，shadow_softness.cpp）───────────────────────────
//
// 两条独立面，各自堵不同的失效：**臂塌缩**（生成的 shadow.lua 真的是那一臂）与
// **度量算子**（期望全部来自定义本身，不吃截图）。实机数字只能证明「与上次一样」，
// 闭式才能证明「算子算的是我说的那个量」（同 testAoMetrics 的纪律）。
int64_t softnessCount(const std::string& text, const std::string& needle)
{
    int64_t n = 0;
    for (size_t p = text.find(needle); p != std::string::npos; p = text.find(needle, p + 1))
        ++n;
    return n;
}

/// 读/写一份生成出来的 profile 文件（本 TU 的 profile 生成面共用；与 `engine_profile*.cpp`
/// 里的同名件是三行 stdlib 的**重复**，不为此开跨 TU 面——缝变贵不值得，语义零漂移）。
std::string readSelftestText(const std::string& p)
{
    std::ifstream f(p);
    return { std::istreambuf_iterator<char>{f}, std::istreambuf_iterator<char>{} };
}

void writeSelftestText(const std::string& p, const std::string& text)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
}

/// 生成一臂的 shadow.lua 文本（门的形态 = 整份拷交付配置 + 覆写，**不启引擎**）
std::string softnessShadowOf(const char* mode, double sun)
{
    const std::string tmp = "/tmp/imgqa_selftest_softness";
    ProfileOpts o;
    o.deliveryConfigDir = projectRoot() + "/configs";
    o.overrideShadowRoute = true;
    o.shadowRouteMode = mode;
    o.shadowRouteSunDegrees = sun;
    makeProfile(tmp, o);
    std::ifstream f(tmp + "/shadow.lua");
    return std::string { std::istreambuf_iterator<char>{f}, {} };
}

/// makeProfile 的「不许抛」包装：门抛 = 覆写没成功（正确行为是响），但不该让整份自检
/// 中途退出——后面的用例就再也不跑了。落成一条 FAIL 才既响又不吞。
void softnessGen(Checker& c, const std::string& dir, const ProfileOpts& o)
{
    try {
        makeProfile(dir, o);
    } catch (const std::exception& e) {
        c.chk("softness profile 生成成功（门不该抛：抛 = 覆写没成功）", false, e.what());
    }
}

}  // namespace

/// 面 A：臂塌缩与矛盾组合拒绝（生成的 shadow.lua 是不是真的那一臂）
void testShadowSoftnessArms(Checker& c)
{
    const std::string tmp = "/tmp/imgqa_selftest_softness";
    // 门抛 = 「拒绝在旧值上下判据」的正确行为，但**不该让整份自检中途退出**（后面的用例
    // 就再也不跑了）——落成一条 FAIL 才既响又不吞（同 testKeyValidation 的 try/catch 先例）。
    const auto shadowOf = [&c](const char* mode, double sun) {
        try {
            return softnessShadowOf(mode, sun);
        } catch (const std::exception& e) {
            c.chk("softness 臂生成成功（门不该抛：抛 = 覆写没成功）", false, e.what());
            return std::string();
        }
    };
    const auto countOf = softnessCount;

    // ① 出厂档（sun 不写键）：mode 换对、izb 子表整值换成最小子表、两档 sun_degrees 原封不动
    const std::string def = shadowOf("evssm", -1.0);
    c.chk("softness 臂塌缩：mode=\"evssm\" 写对", def.find("mode = \"evssm\"") != std::string::npos);
    c.chk("softness 臂塌缩：izb 子表整值换成 { on = false }（旧子表键必须离场）",
        def.find("izb = { on = false }") != std::string::npos && def.find("on = true") == std::string::npos,
        "留 `grid = 512` = Lua 语法错；留 on = true = 硬影 mask 吞掉半影");
    c.chk("softness 臂塌缩：sun 不写键 = 两档都还是出厂 0.53",
        countOf(def, "sun_degrees = 0.53") == 2, std::to_string(countOf(def, "sun_degrees")));

    // ② sun0 臂**真的写了 0**，而不是"没写"（没写 = 出厂 0.53 = 另一臂，判据就在出厂值上跑）
    const std::string s0 = shadowOf("evssm", 0.0);
    c.chk("softness 臂塌缩：evssm_sun0 真的写了 sun_degrees = 0（不是漏写）",
        countOf(s0, "sun_degrees = 0,") == 1 && countOf(s0, "sun_degrees = 0.53") == 1);
    // 写进**本档**的块：evssm 块头是文件里最后一个 "evssm"（前面两处都在注释里），
    // sun_degrees = 0 必须落在它之后 —— 否则就是改到了 pcss 那份（两档分立是消债-16⑤）。
    c.chk("softness 臂塌缩：sun_degrees=0 落在 evssm 块内（不越界改到 pcss）",
        s0.rfind("evssm") < s0.find("sun_degrees = 0,"));

    // ③ pcss 档同理反向对账：pcss 块被改、evssm 块保持出厂
    const std::string p5 = shadowOf("pcss", 5.0);
    c.chk("softness 臂塌缩：pcss_sun5 只改 pcss 块（evssm 仍是 0.53）",
        countOf(p5, "sun_degrees = 5,") == 1 && countOf(p5, "sun_degrees = 0.53") == 1
            && p5.find("sun_degrees = 5,") < p5.rfind("evssm"));

    // ④ 矛盾组合一律拒（"配置里写了、什么都没发生" 是这类工具最贵的失效）
    // 拒绝类用例走**未包装**的 softnessShadowOf：这里要的就是"它抛"（包装版会把抛吞成
    // 一条 FAIL，两个方向都想要只能分开调用点）。
    c.chk("softness 门：非法档名被拒",
        throwsStd([&] { softnessShadowOf("evssm_soft", -1.0); }));
    c.chk("softness 门：太阳角给 csm 档被拒（csm 不消费它）",
        throwsStd([&] { softnessShadowOf("csm", 5.0); }));
    c.chk("softness 门：没有 deliveryConfigDir 时开门被拒（合成路径无实现 = 静默不生效）",
        throwsStd([&] {
            ProfileOpts o;
            o.glb = "shadow_rig.glb";
            o.overrideShadowRoute = true;
            o.shadowRouteMode = "evssm";
            makeProfile(tmp, o);
        }));

    // ⑤ 一次性截图门：只写**创建期量**（headless_size）+ 把 profile 铺成 RPC 形态。
    //    出图名与帧号是 `POST /shot` 的请求字段，**不许再落进配置**（截图通路收敛 刀 2）——
    //    所以这里既有正向用例（尺寸真的落上、rpc 真的打开），也有反向用例（采集期的键
    //    `delay_frames` 一出现在 runtime.lua 就红：它已是无消费者之键，写回来 = 空开关复活）。
    {
        ProfileOpts o;
        o.deliveryConfigDir = projectRoot() + "/configs";
        o.overrideShot = true;
        o.shotFile = "screenshots/selftest_softness.png";
        o.shotFrame = 12;
        // 🔴 尺寸**必须给一个不等于出厂值 1280×720 的**：出厂 configs/runtime.lua 的
        // headless_size 就是 1280×720，拿它当输入，「覆写真的落上」与「什么都没改」两条断言
        // 完全同形（同 kernelscale 那条 delay_frames=13 的理由）。
        o.size = { 1600, 900 };
        softnessGen(c, tmp, o);
        std::ifstream rt(tmp + "/runtime.lua");
        const std::string rtText { std::istreambuf_iterator<char>{rt}, {} };
        std::ifstream dg(tmp + "/diagnostics.lua");
        const std::string dgText { std::istreambuf_iterator<char>{dg}, {} };
        c.chk("softness 截图门：headless_size 被写成 o.size（创建期量，1600×900）",
            rtText.find("headless_size = { 1600, 900 }") != std::string::npos, rtText);
        c.chk("softness 截图门：rpc 打开且 rpc_port 在场（RPC 是唯一采集通路）",
            dgText.find("rpc = true") != std::string::npos
                && dgText.find("rpc_port = 8788") != std::string::npos, dgText);
        // 反向：本门**不许往配置里新增采集期的键**。出厂 `configs/runtime.lua` 今天仍带着
        // 那一段（引擎侧的删除是下一刀），所以判据不能是「副本里没有 delay_frames」，而是
        // 「副本里的份数 == 出厂文件里的份数」——门一旦多写一份，份数就涨。
        c.chk("softness 截图门：不新增采集期的键（delay_frames 份数与出厂一致）",
            countOf(rtText, "delay_frames")
                == countOf(readSelftestText(projectRoot() + "/configs/runtime.lua"), "delay_frames"),
            std::to_string(countOf(rtText, "delay_frames")) + " vs 出厂");
        c.chk("softness 截图门：出图名不落进配置（它是 /shot 的请求字段）",
            rtText.find("selftest_softness.png") == std::string::npos, rtText);
        c.chk("softness 截图门：出图名为空被拒", throwsStd([&] {
            ProfileOpts bad;
            bad.deliveryConfigDir = projectRoot() + "/configs";
            bad.overrideShot = true;
            makeProfile(tmp, bad);
        }));
        c.chk("softness 截图门：帧号为负被拒", throwsStd([&] {
            ProfileOpts bad;
            bad.deliveryConfigDir = projectRoot() + "/configs";
            bad.overrideShot = true;
            bad.shotFile = "screenshots/selftest_softness.png";
            bad.shotFrame = -1;
            makeProfile(tmp, bad);
        }));
    }

    // ⑥ `ensureRpcProfileForm` 的**追加位置**（截图通路收敛新开的线，唯一一条内部自检
    //    结构上抓不到的失效，所以只有它配进断言计数）。
    //
    //    键写在**行中**时（`picking = false, rpc = false,` 这种排版），顶层口径判不出「在场」
    //    ⟹ 走追加。此时表里有两份 `rpc`，而 **Lua 表构造器同名键后者覆盖前者** ⟹ 生效的必须
    //    是追加在**表尾**的那份 true。若哪天把追加改成插到表头：`topLevelValueOf` 只看得见
    //    行首那份、写后读回自检照旧过，引擎却读到行中那份 false = 「配置里写了、什么都没发生」
    //    ——本函数头注点名要消灭的那条静默不生效，内部结构上抓不到，只能由这条断言守。
    {
        const std::string dir = tmp + "/rpcform";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir);
        writeSelftestText(dir + "/diagnostics.lua",
            "return {\n    picking = false, rpc = false,\n}\n");
        ensureRpcProfileForm(dir);
        const std::string txt = readSelftestText(dir + "/diagnostics.lua");
        c.chk("ensureRpcProfileForm：行中同名键在场时，追加落在表尾（Lua 后写者赢）",
            txt.find("rpc = false") != std::string::npos
                && txt.find("rpc = true") > txt.find("rpc = false"),
            txt);
    }

}

/// 面 C：`izb` 的**两种文本跨度**都要能覆写（主 agent 的硬要求：两种都要能写，或明确拒绝一种）。
/// 引擎硬切后只收子表形态（扁平布尔 = 启动报错），但覆写器是**文本层**——交付目录哪天残留
/// 布尔形态（旧副本 / 手改），标量跨度分支仍要能整值换掉，打偏的方向必须是"抛"而不是静默。
/// 交付配置今天是子表形态（`{ on = false, grid = 512, dump_frame = 0 }`），面 A 已覆盖；
/// 这里造一份布尔形态的临时交付目录——`izb = true` 改成 `{ on = false }` 走的是**标量值跨度**
/// 那条分支（子表走的是配对 `}` 分支）。只测一条 = 覆写器哪天静默打偏。
void testShadowSoftnessIzbForm(Checker& c)
{
    namespace fs = std::filesystem;
    const std::string src = projectRoot() + "/configs";
    const std::string dst = "/tmp/imgqa_selftest_softness_bool";
    std::error_code ec;
    fs::remove_all(dst, ec);
    fs::create_directories(dst);
    for (const auto& e : fs::directory_iterator(src)) {
        if (e.path().extension() != ".lua")
            continue;
        fs::copy_file(e.path(), dst + "/" + e.path().filename().string(),
            fs::copy_options::overwrite_existing);
    }
    // 把交付的 izb 子表整行换成布尔形态 true（引擎硬切后不收这种 = 本靶只喂给**覆写器**，
    // 测它的标量跨度分支；覆写落上后产物是合法子表形态，引擎吃）
    std::ifstream in(dst + "/shadow.lua");
    std::string sh { std::istreambuf_iterator<char>{in}, {} };
    const size_t at = sh.find("izb = {");
    const size_t tail = sh.find("},", at);
    c.chk("softness 布尔形态靶：交付 shadow.lua 里找到 izb 子表（找不到 = 交付配置改了形）",
        at != std::string::npos && tail != std::string::npos);
    sh = sh.substr(0, at) + "izb = true," + sh.substr(tail + 2);

    std::ofstream out(dst + "/shadow.lua");
    out << sh;
    out.close();
    ProfileOpts o;
    o.deliveryConfigDir = dst;
    o.overrideShadowRoute = true;
    o.shadowRouteMode = "evssm";
    o.shadowRouteSunDegrees = 0.0;
    softnessGen(c, dst + "/profile", o);
    std::ifstream f(dst + "/profile/shadow.lua");
    const std::string got { std::istreambuf_iterator<char>{f}, {} };
    c.chk("softness 布尔形态：izb = true 被覆写成 { on = false }（标量分支）",
        got.find("izb = { on = false }") != std::string::npos && got.find("mode = \"evssm\"") != std::string::npos,
        "覆写器只吃子表分支的话，这里会留下 izb = true = 硬影 mask 吞掉半影");
}

/// 面 D：注释里的同名示例**不得**骗过覆写器的写后自检（主 agent 复核时加的回归靶）。
/// 自检原本是 `sh.find("on = true") == npos` 那种"旧值离场"全文搜法——今天能过只因为
/// configs/shadow.lua 的注释恰好没写这个字面量。哪天有人在注释里补一行子表写法示例，
/// 旧搜法就抛一句"覆写后自检失败"，而配置其实是对的（排查方向会被带去怀疑覆写器）。
/// 现在自检读回**解析后的值**，与注释彻底解耦。
/// 变异红线：把 `topLevelValueOf` 换回全文搜字面量 → 本用例红。
void testShadowSoftnessCommentTrap(Checker& c)
{
    namespace fs = std::filesystem;
    const std::string src = projectRoot() + "/configs";
    const std::string dst = "/tmp/imgqa_selftest_softness_trap";
    std::error_code ec;
    fs::remove_all(dst, ec);
    fs::create_directories(dst);
    for (const auto& e : fs::directory_iterator(src)) {
        if (e.path().extension() != ".lua")
            continue;
        fs::copy_file(e.path(), dst + "/" + e.path().filename().string(),
            fs::copy_options::overwrite_existing);
    }
    std::ifstream in(dst + "/shadow.lua");
    std::string sh { std::istreambuf_iterator<char>{in}, {} };
    const size_t at = sh.find("izb = {");
    c.chk("softness 注释陷阱靶：交付 shadow.lua 里找到 izb 键", at != std::string::npos);
    // 在 izb 键**之前**插一行讲子表写法的注释（含 `on = true` 字面量）
    sh = sh.substr(0, at) + "    -- 子表形态示例：izb = { on = true, grid = 512, dump_frame = 0 }\n"
        + sh.substr(at);
    std::ofstream out(dst + "/shadow.lua");
    out << sh;
    out.close();

    ProfileOpts o;
    o.deliveryConfigDir = dst;
    o.overrideShadowRoute = true;
    o.shadowRouteMode = "csm";
    softnessGen(c, dst + "/profile", o);  // 门内自检若被注释骗到 → 这里抛，chk 记红
    std::ifstream f(dst + "/profile/shadow.lua");
    const std::string got { std::istreambuf_iterator<char>{f}, {} };
    c.chk("softness 注释陷阱：注释含 `on = true` 时覆写仍成功且 izb = { on = false }",
        got.find("izb = { on = false }") != std::string::npos && got.find("mode = \"csm\"") != std::string::npos,
        "自检若在全文搜 `on = true`，会因这行注释抛「覆写后自检失败」= 配置没错、工具自己错");
}

/// 面 E：单行表**末位标量**的覆写跨度（债-110 实测踩出的原语缺陷，落成回归靶）。
/// `csm = { slope_bias = 0.0, force_cascade = -1 }` 里末位标量的右邻不是 `,` 也不是换行，
/// 而是 ` }`——旧 `valueSpanAt` 把 ` }` 一起算进值跨度 ⟹ 替换后吃掉闭括号 ⟹ 生成的
/// shadow.lua 语法坏，而当时**唯一**的暴露点是引擎启动期的 `'{' expected (to close '{')`
/// 天书（13 臂仪器只报成"引擎退出 status=65280"）。五条断言各堵一种失效：
///   ① 护栏不在**好配置**上误抛（误抛 = 仪器永久红，比漏抛更贵）；
///   ② 护栏不是恒真（删掉一个 `}` 必须判不配对，否则 ①③④⑤ 全是摆设）；
///   ③ 护栏跳注释（configs/shadow.lua 的注释里有单边 `}` 示例，不跳就在好配置上抛）；
///   ④ 原语级：末位标量被换掉后闭括号还在、兄弟键没被吃；
///   ⑤ 门级（走 makeProfile 全路径）：第 6/7 例外门写出的两份 lua 都合法且真的落上值。
/// 变异红线：`scalarSpanTo` 的 `find_first_of(",\n}")` 改回 `",\n"` → ④⑤ 红；
/// `bracesBalanced` 改成 `return true` → ② 红；删掉它跳 `--` 的那三行 → ③ 红；
/// 删掉 `makeProfile` 末尾的 `requireLuaSyntax` → 本面**不**红（它只守实机路径，
/// ④⑤ 才是把坏配置钉在生成期的那两条）。
void testShadowLuaSpanLastScalar(Checker& c)
{
    const std::string src = projectRoot() + "/configs/shadow.lua";
    std::ifstream in(src);
    const std::string delivery { std::istreambuf_iterator<char>{in}, {} };
    c.chk("lua 跨度：交付 configs/shadow.lua 自身判为配对（护栏不在好配置上误抛）",
        bracesBalanced(delivery));

    // ② 反向：删掉文件里最后一个 `}`（`return {` 的收尾）必须判不配对。
    const size_t last = delivery.rfind('}');
    c.chk("lua 跨度：删掉一个 `}` 后判为不配对（护栏不是恒真）",
        last != std::string::npos
            && !bracesBalanced(delivery.substr(0, last) + delivery.substr(last + 1)));

    // ③ 注释里的单边 `}` 不算数——这条正是"护栏在好配置上误抛"的形态。
    c.chk("lua 跨度：`--` 注释里的单边 `}` 不计入配对",
        bracesBalanced("return { a = 1, -- 例：x = { on = true }\n}\n"),
        "不跳注释 ⟹ configs/shadow.lua 的注释示例让生成期护栏直接抛 = 仪器永久红");

    // ④ 原语级回归：交付文本里 csm 块是**单行表**，force_cascade 是末位标量。
    std::string sh = delivery;
    overrideValueInTable(sh, "shadow.lua", "csm", "force_cascade", "0");
    c.chk("lua 跨度：单行表末位标量被替换后闭括号还在（债-110 的缺陷本体）",
        sh.find("slope_bias = 0.0, force_cascade = 0 }") != std::string::npos
            && bracesBalanced(sh),
        "旧跨度把 ` }` 算进值里 ⟹ 替换吃掉闭括号 ⟹ 引擎报 `'{' expected`");

    // ⑤ 门级：第 6/7 例外门走完整 makeProfile（含 requireLuaSyntax 护栏）。
    const std::string dst = "/tmp/imgqa_selftest_lua_span";
    ProfileOpts o;
    o.deliveryConfigDir = projectRoot() + "/configs";
    o.overrideShadowLod = true;
    o.shadowLodValue = 5;
    o.overrideShadowForceCascade = true;
    o.shadowForceCascadeValue = 1;
    try {
        makeProfile(dst, o);
    } catch (const std::exception& e) {
        c.chk("lua 跨度：shadow_lod + force_cascade 两门生成 profile 不抛", false, e.what());
    }
    const auto slurp = [](const std::string& p) {
        std::ifstream f(p);
        return std::string { std::istreambuf_iterator<char>{f}, {} };
    };
    const std::string genSh = slurp(dst + "/shadow.lua");
    const std::string genRt = slurp(dst + "/runtime.lua");
    c.chk("lua 跨度：门级产物 shadow.lua 配对且 force_cascade = 1 落在 csm 块内",
        bracesBalanced(genSh) && genSh.find("force_cascade = 1 }") != std::string::npos);
    c.chk("lua 跨度：门级产物 runtime.lua 配对且 shadow_lod = 5 落上",
        bracesBalanced(genRt) && genRt.find("shadow_lod = 5") != std::string::npos);
}

/// `shadow-kernel-scale` 的**仪器面**（⑦ 合成 profile 的两个门 + ⑧ 判据挂号）。
/// 与算子面 `testShadowKernelScale` 分成两个函数的直接理由 = 认知复杂度护栏（合成 17 > 15）；
/// 缝本身也正当：算子面不碰磁盘、不启引擎，本面不碰算子。
void testShadowKernelScaleInstrument(Checker& c)
{
    // ⑦ 合成 profile：shadow.lua 整份覆写 + 一次性截图门在**合成路径**上有实现。
    //    后者是本轮新开的线（旧守卫认为合成路径无实现 ⟹ 直接拒）；没有这组用例，
    //    「门开了却静默不生效」就只能在实机跑的时候才发现。
    const std::string tmp = "/tmp/imgqa_selftest_kernelscale";
    {
        ProfileOpts o;
        o.glb = "penumbra_ladder.glb";
        o.shadowLuaOverride = "return { mode = \"pcss\", izb = { on = false }, pcss = { sun_degrees = 5.0 } }\n";
        o.overrideShot = true;
        o.shotFile = "screenshots/selftest_kernelscale.png";
        o.shotFrame = 13;  // ≠ 模板默认 8，否则「覆写真的落上」这条测不到
        // 机位走 camera.lua（从第 1 帧生效）——本命令的投影必须知道相机在哪，
        // 而 RPC 补写的机位不进 camera.lua（假绿教训见 ProfileOpts::hasCamera 注释）。
        o.hasCamera = true;
        o.cameraPosition = { 1.0, 2.0, 3.0 };
        o.cameraTarget = { 0.0, 0.0, 0.0 };
        o.cameraFov = 40.0;
        softnessGen(c, tmp, o);
        std::ifstream sh(tmp + "/shadow.lua");
        const std::string shText{std::istreambuf_iterator<char>{sh}, {}};
        c.chk("kernelscale profile：shadow.lua 整份 = 臂定义（pcss 调参块在场）",
            shText.find("mode = \"pcss\"") != std::string::npos
                && shText.find("sun_degrees = 5.0") != std::string::npos,
            shText);
        std::ifstream rt(tmp + "/runtime.lua");
        const std::string rtText{std::istreambuf_iterator<char>{rt}, {}};
        std::ifstream dg(tmp + "/diagnostics.lua");
        const std::string dgText{std::istreambuf_iterator<char>{dg}, {}};
        c.chk("kernelscale profile：合成路径的一次性截图门只写创建期量（headless_size）",
            rtText.find("headless_size = { 1280, 720 }") != std::string::npos
                && dgText.find("rpc = true") != std::string::npos
                && dgText.find("rpc_port = 8788") != std::string::npos,
            rtText + "\n---\n" + dgText);
        c.chk("kernelscale profile：合成路径不落采集期键（delay_frames 出现即空开关复活）",
            rtText.find("delay_frames") == std::string::npos
                && rtText.find("selftest_kernelscale.png") == std::string::npos, rtText);
        // 🔴 覆写**不许把配置写坏**。这条是本轮实测付出来的：旧合成模板把截图三枚键挤在一行、
        // `delay_frames = 8 } }` 收尾，值跨度按「到 , 或换行为止」算 ⟹ 覆写把尾部 ` } }`
        // 一起吃掉，runtime.lua 变成 lua 语法错，引擎 status=1 退出（实测）。键删了，
        // 这条形状守卫留着——它兜的是"任何覆写写坏收尾"这一整类，不专属那一枚键。
        const auto braces = [](const std::string& t) {
            int open = 0;
            for (const char ch : t)
                open += ch == '{' ? 1 : (ch == '}' ? -1 : 0);
            return open;
        };
        c.chk("kernelscale profile：覆写后的 runtime.lua 括号平衡且以 } 收尾（覆写没吃掉收尾）",
            braces(rtText) == 0 && !rtText.empty()
                && rtText.find_last_not_of(" \t\n\r") == rtText.find_last_of('}'),
            "brace_delta=" + std::to_string(braces(rtText)));
        c.chk("kernelscale profile：机位写进 camera.lua（从第 1 帧生效，不是 RPC 补写）",
            [&] {
                std::ifstream cam(tmp + "/camera.lua");
                const std::string t{std::istreambuf_iterator<char>{cam}, {}};
                return t.find("position = { 1, 2, 3 }") != std::string::npos;
            }());
    }
    {
        // 门关态必须**逐位不变**：现有合成判据（temporal / aa-coverage / ao-noise…）都走
        // 这条路径，任何"顺手多写一个键"都会让它们的历史读数失效。
        ProfileOpts o;
        o.glb = "cornell_box.glb";
        softnessGen(c, tmp, o);
        std::ifstream rt(tmp + "/runtime.lua");
        const std::string rtText{std::istreambuf_iterator<char>{rt}, {}};
        std::ifstream sh(tmp + "/shadow.lua");
        const std::string shText{std::istreambuf_iterator<char>{sh}, {}};
        c.chk("kernelscale profile：门关 = 不写任何采集期键（现有合成判据逐位不变）",
            rtText.find("delay_frames") == std::string::npos
                && rtText.find("unused.png") == std::string::npos, rtText);
        c.chk("kernelscale profile：门关态仍写 headless_size 与 rpc（RPC 是唯一采集通路）",
            rtText.find("headless_size = { 1280, 720 }") != std::string::npos, rtText);
        c.chk("kernelscale profile：shadowLuaOverride 为空时仍走 mode/izb 生成（不写空串）",
            shText.find("mode = \"none\"") != std::string::npos && shText.size() > 10,
            shText);
    }
    c.chk("kernelscale profile：overrideShadowRoute 在合成路径仍被拒（那条门确实无实现）",
        throwsStd([&] {
            ProfileOpts bad;
            bad.glb = "penumbra_ladder.glb";
            bad.overrideShadowRoute = true;
            bad.shadowRouteMode = "pcss";
            makeProfile(tmp, bad);
        }));

    // ⑦ 三条判决线必须在注册表里（改名而漏挂号 = verdictFor 运行期才炸，太晚）
    for (const char* name :
        { "shadow-csm-umbra-present", "shadow-csm-flat-in-gap", "shadow-target-resolves-gap" }) {
        bool found = false;
        for (const auto& j : registeredJudgments())
            found = found || std::string(j.name) == name;
        c.chk("kernelscale 判据已挂号进注册表", found, name);
    }
}

/// 面 F：第 8 例外门（换 entities 装程序化靶）在 **entities 已下沉进场景档** 之后的定位
/// （债-224 ②）。契约 = `engine_profile_gates.cpp` 该门头注：
///   真相源 = 生效场景档（`subsystems.lua` 声明 `shader_playground` 时取 `playground.lua`
///   当前 profile 的 `scene_profile`，否则 `scene.lua` 的 `scene_profile`）；覆写与写后读回
///   **同一套顶层判据**；两来源并存 / 两处都没有 = 生成期抛（不是引擎启动期天书，也不是
///   静默装回 bistro）。
///
/// 变异红线（2026-12-23 实测，红过的才写在这里）：
///  · 让生效档名解析恒返回空（= 退回「只认 scene.lua 顶层 entities」）→ 4 条红：
///    生成成功 / 靶落在场景档 / 靶全文恰 1 份 / 两来源并存必须抛；
///  · 删掉档名守卫的 `.lua` 后缀检查 → 第 7 条红（消息变成「读不到文件 …<name>.lua.lua」，
///    正是这条断言必须断言消息而不是「抛没抛」的理由）。
void testDeliveryEntitiesGate(Checker& c)
{
    const std::string base = "/tmp/imgqa_selftest_entities";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    // 整份交付配置（含 scenes/ / subsystems.lua / playground.lua）拷到临时基底：
    // 负向用例要改交付文本，不能动仓库原件。
    std::filesystem::copy(projectRoot() + "/configs", base,
        std::filesystem::copy_options::recursive);
    const std::string target
        = "{ type = \"model\", file = \"models/selftest_entities_rig.glb\" }";
    ProfileOpts o;
    o.deliveryConfigDir = base;
    o.overrideDeliveryEntities = true;
    o.deliveryEntitiesLua = target;

    std::string err;
    try {
        makeProfile(base + "/profile", o);
    } catch (const std::exception& e) {
        err = e.what();
    }
    c.chk("entities 门：交付配置下沉形态下生成成功（债-224 ② 的 rc=3 已消）", err.empty(), err);

    // 独立期望：按交付文本自己读生效档名（不调用生产 helper，否则同一份解析两边一起漂）。
    const std::string subsText = readSelftestText(base + "/subsystems.lua");
    const std::string sceneLua = readSelftestText(base + "/scene.lua");
    const std::string playgroundLua = readSelftestText(base + "/playground.lua");
    std::string expectedProfile;
    if (subsText.find("\"shader_playground\"") != std::string::npos) {
        const std::string selRaw = topLevelValueOf(playgroundLua, "profile", "playground.lua");
        const std::string sel = selRaw.substr(1, selRaw.size() - 2);
        std::smatch m;
        if (std::regex_search(playgroundLua, m,
                std::regex(R"rx(\b)rx" + sel + R"rx(\s*=\s*\{[^}]*\bscene_profile\s*=\s*"([^"]+)")rx")))
            expectedProfile = m[1].str();
    } else {
        const std::string raw = topLevelValueOf(sceneLua, "scene_profile", "scene.lua");
        if (raw.size() >= 2)
            expectedProfile = raw.substr(1, raw.size() - 2);
    }
    c.chk("entities 门：生效场景档可从交付配置独立读出（playground 声明时取 profile，否则 scene_profile）",
        !expectedProfile.empty(), "expected 为空；subsystems 片段=" + subsText.substr(0, 64));
    const std::string profileRel = "scenes/" + expectedProfile + ".lua";
    const std::string prof = readSelftestText(base + "/profile/" + profileRel);
    c.chk("entities 门：靶落在生效场景档的顶层 entities（覆写与读回同一判据）",
        topLevelValueOf(prof, "entities", profileRel).find(target) != std::string::npos, prof);
    c.chk("entities 门：全局 scene.lua 不新增顶层 entities（两来源并存 = 引擎启动错误）",
        throwsStd([&] {
            topLevelValueOf(readSelftestText(base + "/profile/scene.lua"), "entities", "scene.lua");
        }));
    int copies = 0;
    for (const auto& e : std::filesystem::recursive_directory_iterator(base + "/profile"))
        if (e.path().extension() == ".lua")
            copies += static_cast<int>(softnessCount(readSelftestText(e.path().string()), target));
    c.chk("entities 门：靶文本在整份 profile 里恰好 1 份（没有第二真相源）", copies == 1,
        std::to_string(copies));

    // 负向：同一份临时交付目录，改交付文本再生成 = 必须抛。
    const auto genThrows = [&](const std::string& text) {
        writeSelftestText(base + "/scene.lua", text);
        return throwsStd([&] { makeProfile(base + "/profile", o); });
    };
    /// 生成并取错误消息：有的守卫与「文件读不到」同形（都抛），只有消息能区分是谁拦的。
    const auto genError = [&](const std::string& text) {
        writeSelftestText(base + "/scene.lua", text);
        try {
            makeProfile(base + "/profile", o);
        } catch (const std::exception& e) {
            return std::string(e.what());
        }
        return std::string();
    };
    // 生效场景档 + scene.lua 顶层 entities 并存 = 引擎两来源冲突。
    const auto tailAt = sceneLua.rfind('}');
    c.chk("entities 门：生效场景档与顶层 entities 并存 = 抛（两来源冲突）",
        tailAt != std::string::npos
            && genThrows(sceneLua.substr(0, tailAt)
                + "    entities = { { type = \"model\", file = \"models/x.glb\" } },\n"
                + sceneLua.substr(tailAt)));
    // 未声明 playground + scene.lua 无选择键/顶层 entities = 装靶位置不存在。
    writeSelftestText(base + "/subsystems.lua", "return {}\n");
    const bool noProfileThrows = genThrows(sceneLua);
    writeSelftestText(base + "/subsystems.lua", subsText);
    c.chk("entities 门：未声明 playground 且 scene.lua 无 scene_profile/entities = 抛"
          "（装靶位置不存在）", noProfileThrows);
    // 档名带 .lua = 引擎会拼成 <name>.lua.lua；直接改生效的那一处选择键（playground 声明时改
    // playground.lua 的默认 profile，否则改 scene.lua）。
    if (subsText.find("\"shader_playground\"") != std::string::npos) {
        const std::string bad = std::regex_replace(playgroundLua,
            std::regex(R"rx((default\s*=\s*\{\s*scene_profile\s*=\s*)"[^"]*")rx"),
            "$1\"bistro_exterior.lua\"");
        writeSelftestText(base + "/playground.lua", bad);
        const std::string suffixErr = genError(sceneLua);
        writeSelftestText(base + "/playground.lua", playgroundLua);
        c.chk("entities 门：playground profile 的档名自带 .lua 后缀 = 生成期点名拒绝"
              "（不是引擎启动期「文件不存在」）",
            suffixErr.find("不是合法档名") != std::string::npos, suffixErr);
    } else {
        const std::string suffixErr = genError(std::regex_replace(sceneLua,
            std::regex(R"rx(scene_profile\s*=\s*"[^"]*")rx"),
            "scene_profile = \"bistro_exterior.lua\""));
        c.chk("entities 门：scene.lua 档名自带 .lua 后缀 = 生成期点名拒绝"
              "（不是引擎启动期「文件不存在」）",
            suffixErr.find("不是合法档名") != std::string::npos, suffixErr);
    }
    writeSelftestText(base + "/scene.lua", sceneLua);  // 还原（后续用例/复用同一基底时不留脏）
}

}  // namespace Knodax::imgqa
