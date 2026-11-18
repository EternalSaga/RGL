// imgqa CLI 注册表 · **regions 段**（按材质分割的标签图 + 区域清单）。
//
// 另立 TU 的理由与 `cli_table_material.cpp` 逐字相同：主表撞「单文件 < 500 代码行」，缝按
// **仪器**切。规矩与主表一致：默认值只准写在这里（`-h` 的 synopsis、`imgqa args regions` 的回显
// 与 dispatch 拿到的值全部从这张表来）；notes 只从既有权威散文（`regions.cpp` /
// `region_labels.h` 的头注释、`material_attribution.h` 的 objectID 语义）里摘，**不许新写事实**。
#include "cli.h"

#include <iterator>
#include <utility>
#include <vector>

namespace RGL::imgqa {

namespace {

/// flags 按**动作**分四段（缝 = 谁读这些值，不是「哪个位置有空」）：
///   · `Framing` = 机位 / 配置 / 产物落点（三种动作都要）；
///   · `Table`   = 出表链两条腿共用的「臂目录 + 标签图 + 帧清单」；
///   · `Dolly`   = 只有 `--motion dolly` 读（阶梯形状与锚点节奏）；
///   · `Bands`   = 距离带切点覆盖档（两条腿的出表都读，但只有它）。
/// 拼接序 = 原 `-h` 打印序（一条都没挪，只是分四段写）。先例 = `cli_table_rtgi.cpp` 的
/// `rtgiMotionFlags()` / `rtgiDollyFlags()`。

/// 机位与产物落点段（`--build-labels` / 采集 / 出表三种动作共用）。
std::vector<FlagSpec> regionFlagsFraming()
{
    return {
            FlagSpec{ "--build-labels", nullptr,
                "起引擎采 object_id 并出三件产物（labels_<tag>.bin / .json / .png）；不给 = "
                "只把规则表与 glb 的 132 条材质做一次分类审计（便宜两个量级，改表先跑这条）",
                FlagKind::Bool },
            FlagSpec{ "--pose-from", "",
                "已有臂的 manifest.json **或它所在目录**：读 camera.position/target/"
                "fovDegrees 与 frame，用**同一位姿**重采集（与 --camera 二选一；缺 camera 块"
                "直接抛，不猜位姿）",
                FlagKind::String },
            FlagSpec{ "--camera", "",
                "仓库机位预设名（doorframe / wetground / doorpanel / brickfence / report1 /"
                " report2，真相源 = temporal_residual.h 的 kBistroCams），与 --pose-from"
                " 二选一",
                FlagKind::String },
            FlagSpec{ "--frame", "64",
                "只配 --camera 那条路：写进 JSON 溯源的帧号（**不进锚点**，见 notes 的帧号"
                "口径）",
                FlagKind::Number },
            FlagSpec{ "--config", "configs",
                "配置基底（相对路径按工程根展开）。object_id 附件由 picking 门装饰，走"
                " ProfileOpts::overridePicking 这枚既有例外门，配置里的其余一切不动",
                FlagKind::String },
            FlagSpec{ "--glb", "bistro_exterior.glb",
                "材质名的唯一真相源（objectID → primitive → materials[].name），按"
                " build/rgl/models/ 解析；图例 JSON 里带它的路径、字节数与 sha256",
                FlagKind::String },
            FlagSpec{ "--rules", "tools/imgqa/data/regions.lua",
                "区域规则表（条目只有 name + match 两个键，未知键直接点名）",
                FlagKind::String },
            FlagSpec{ "--out", "/tmp/opencode/regions",
                "产物目录（相对路径按工程根展开；跨臂共用同一份标签就放同一个目录）",
                FlagKind::String },
            FlagSpec{ "--tag", "",
                "产物名里的 <tag>；留空 = 取机位名（--pose-from 时取 manifest 上两级的目录名）",
                FlagKind::String },
            FlagSpec{ "--clip", "0",
                "透传 `taa.clip_mode`（scene.lua 的 taa 段是整块重写的，不写键 = 交付值被丢掉 ⟹ "
                "makeProfile 当场出声提示）。测**交付态**要给交付配置里那一档，现值从提示里读、"
                "不在这里抄常量；先例 = 主表 `temporal-residual` 的同名透传",
                FlagKind::Number },
            FlagSpec{ "--clip-soft", "1",
                "`taa.clip_soft`（只在 clip_mode 生效时有意义）。默认 1 = 交付配置里该键注释掉时的"
                "引擎默认值",
                FlagKind::Number },
            FlagSpec{ "--passes", "2",
                "同一位姿起**几次独立引擎进程**做确定性自证（第 1↔2 遍比 object_id 像素、"
                "labels .bin 字节、非零标签像素数三样；不同就 rc=1）",
                FlagKind::Number },
    };
}

/// 出表链两条腿共用的臂目录 / 标签图 / 帧清单。
std::vector<FlagSpec> regionFlagsTable()
{
    return {
            FlagSpec{ "--capture", nullptr,
                "按位姿起**一次**引擎、把三级阶梯要的原始附件按臂目录格式落到 "
                "`<out>/<tag>/frame<N>/`（manifest.json + raw_*.bin + 同帧可视化 PNG）。"
                "配置 = 交付副本 + `rtgi.enabled`/`rtgi.realtime` 两枚门，其余一律不动；"
                "要点名的三枚 debug 附件由 `region_table.h::regionDefaultLadder()` 给"
                "（采集与出表共用同一张表）。与 --build-labels 互斥",
                FlagKind::Bool },
            FlagSpec{ "--labels", "",
                "**出表模式**（不起引擎）：标签图 `.bin` 的路径，或它所在的目录（那时按 "
                "`labels_<tag>.bin` 找，tag 取 --tag、没有就取 --arm 的目录名）。与 --arm 成对",
                FlagKind::String },
            FlagSpec{ "--arm", "",
                "出表模式的**臂目录**（含 `frame<N>/`，即 --capture 的产物）。每一帧读 "
                "gbuffer_position（距离带）+ 三档 luma + 交付可视化 PNG（裁剪图来源）",
                FlagKind::String },
            FlagSpec{ "--fields", nullptr,
                "**第五个动作**：只读 `--arm` 指到的产物，把 `--tiers`/`--attachments` 点名的浮点"
                "附件**逐枚逐通道**出描述统计（px / 非零 / distinct / 非有限 / mean / p50 / p99 / |max|）。"
                "不起引擎、**不裁决画质**。\n"
                "    为什么要有它：`rtgi_hitdist`（原始米制距离）**故意不在**阶梯登记表里 —— "
                "DCR / 带通 / 火点的阈值是线性辐亮度域的数，对距离场不成立（16 m 不是火点），"
                "给它出一列假数比不出更坏。于是它此前没有任何出口能回答三问：这张图**有没有被写**"
                "（非零=0）、写的是不是**常数**（distinct=1 而非零>0）、**量级**是不是米。"
                "这三问是「仪器有效」层面的，不是画质层面的。\n"
                "    `--arm` 可给到帧目录本身（`row00` / `frame256`）也可给上层（递归两层找 "
                "`manifest.json`）。**点名的附件一次都没采到 = 抛 rc=3**（逐目录打「未采」但"
                "整体出一份空统计，就是本批一直在修的那个病）。算子全在 `raw_view.h`"
                "（`rawViewFieldStats`），本命令一个算子都不写。",
                FlagKind::Bool },
            FlagSpec{ "--delivery-shot", "0",
                "在**同一个引擎进程**里，于该绝对帧号补采一张交付外观 PNG（`/shotburst` 无附件 = "
                "用户真正看到的那一帧，落到 `<out>/<tag>/delivery/` + `delivery.json`）。0 = 不采。"
                "给某个已在 --frames 里的帧号（推荐 256 = 静态收敛档）：该帧的采集顺序变成"
                "「先钉死锚点出交付图 → 再发 /readback」，于是判据附件与交付图属于**同一次收敛**、"
                "同一机位；⚠ 但 /readback 没有锚点闸门，burst 自己又要烧 ~10 帧 ⟹ 附件的实况落帧"
                "会比交付图晚 10 余帧（两个帧号各自进 delivery.json 与帧目录 manifest，不混谈）。"
                "🔴 为什么 dolly 行不出交付图：每行多发一次 burst 会把后续所有行的落帧整体推走 "
                "⟹ 与基准臂不再是同一批像素（宁可少出图，不静默换口径）",
                FlagKind::Number },
            FlagSpec{ "--frames", "64,256",
                "帧号清单（逗号分隔正整数，升序去重）。--capture 按它落盘、--labels 按它读回；"
                "`frame<N>` 读作「N 帧时域历史的采样点」，真实落帧在帧目录 manifest 与 capture.txt",
                FlagKind::String },
            FlagSpec{ "--tiers", "",
                "覆盖阶梯（逗号分隔，默认空 = 现行三档 `rtgi_fixed rtgi_diffuse "
                "rtgi_diffuse_full`，一字不变）。🔴 **采集侧与出表侧都吃它**（2026-11-18 读回通路批）："
                "采集侧拿它当**必请求集**（此前那三枚不可覆盖），出表侧拿它当档位名单 —— 两处同源，"
                "才不会出现「采了三枚、表要四枚」那种缺口。\n"
                "    为什么必须让采集侧也吃：`nrd_external` 臂的图里**没有** `rtgi_diffuse`，"
                "旧的必请求三项不可覆盖 ⟹ 这台仪器量不了外部臂（整次 `/readback` 被 404）。"
                "现在：**默认档**缺 = 在 stdout 与账本里响亮点名后跳过；**你点过名**的缺 = 当场抛"
                "并说清它依赖哪枚门。\n"
                "    合法名字只有一个来源 = "
                "`region_table.h::regionTierRegistry()`（另含 `rtgi_signal` / `rtgi_fixed2` / "
                "`rtgi_nrd_radiance` / `rtgi_nrd_accum`）；不在表里的名字**抛并列出认识的**，"
                "而不是跳过那一档——少一列的表看起来仍然完整。为什么半径不开放给命令行：半径档 + "
                "半/全网格决定的是尺子（`region_metric.h`「域与网格」），能填 = 能填出一把不可比的尺子。"
                "⚠ 只有**采过**的档才读得到（没采 = 抛，不空列）。JSON 的 `tiers` 顺序 = 这里给的顺序。"
                "登记表还多声明一格**格式**（`rtgi_fixed2` = rgba32_sfloat）：读回时与容器头逐字对账，"
                "引擎换格式或读错名字都会红，而不是到解码那步报「字节数不符」。",
                FlagKind::String },
            FlagSpec{ "--attachments", "",
                "**在阶梯之外点名追加**的 debug 附件（逗号分隔；默认空 = 产物与今天一字不差）。"
                "🔴 静态采集**与 motion 每一行**都吃它（此前只喂静态 ⟹ 运动档永远搭不出 ①②③"
                "四级阶梯，问「方斑在哪一级出现」没有原料）。不多发一次 RPC：同一根 `/readback` "
                "线，多几枚只是多几个落盘 ⟹ 落帧口径一字不变。\n"
                "    例：外部 NRD 臂点 `rtgi_fixed2`（= 送进 NRD 的那份归一化 hitDist，rgba32f）、"
                "自研臂点 `rtgi_hitdist`（= 原始米制距离，rgba16f；它**故意不在**阶梯登记表里 —— "
                "区域的 DCR/带通/火点阈值是线性辐亮度域的数，对距离场不成立，只走"
                "`rawViewFieldStats` 那条统计）。\n"
                "    名单缺档的两种处置（装配在 `regions_instrument.cpp::planCaptureAttachments`）："
                "默认档而图里没有 = 响亮跳过后继续（那是该臂的正常形态）；点过名的而图里没有 = "
                "**抛**（`rtgi_signal` 只在对照臂在场就是这一类）。名字不在引擎白名单里 = 引擎 400 "
                "并点名那一项，本命令不复述名单（避免第二份真相）。",
                FlagKind::String },
    };
}

/// `--motion dolly` 专属：阶梯形状（hops / step）+ 锚点节奏（dwell / stride / warm）+ 静态参考帧。
std::vector<FlagSpec> regionFlagsDolly()
{
    return {
            FlagSpec{ "--motion", "",
                "阶梯形态：留空 = 静态（三级阶梯）；`dolly` = **往返推拉**（沿相机前向纯平移，"
                "进场 0..hops 再出场 hops−1..0，同档位两条腿位姿逐位相同 ⟹ 那里的差是纯时域量）。"
                "机制吃 `rtgi_dolly_metric` 既有件（阶梯/位移乘出来/锚点表/滞后比），一条公式都不另写。"
                "其它值直接拒（打错的 `doly` 静默当静态 = 用另一条腿的口径出一张表）",
                FlagKind::String },
            FlagSpec{ "--hops", "16",
                "dolly：每腿跳数（默认 16 ⟹ 16 进 + 16 出 = 33 行采集，档 0 与最后一行都回到"
                "原位姿）。阶梯档位数 = hops + 1，档位序列由 `rtgiDollyLadder` 给",
                FlagKind::Number },
            FlagSpec{ "--step", "0",
                "dolly：每档位移（世界单位）。**0 = 自动** = 「全帧高 1 像素当量的世界距离」×0.5，"
                "换算复用 `rtgiHopPixels`（取倒数）：帧高问 `GET /state` 的 renderHeight、"
                "fov 问 manifest 位姿、视线深度 = |target−position|，都不抄常量。"
                "`--step 1e-11` 是**跑地板臂**那一档（机位实际上不动，同阶梯再跑一遍 ⟹ 它的 lag 列"
                "就是「同位姿、两个不同帧、时域链自己的抖动」= 出表时 `--floor-json` 吃的那张表）",
                FlagKind::Number },
            FlagSpec{ "--dwell", "8",
                "dolly：写完机位到采集之间至少渲染几帧（= 这一行有几帧历史）。下界 = "
                "kRtgiDollyPostMargin(8)：请求要赶在锚点之前被引擎 drain 到",
                FlagKind::Number },
            FlagSpec{ "--stride", "32",
                "dolly：相邻锚点的计划帧距（必须 ≥ --dwell + 2；比 dwell 多出来的那几帧是给"
                "「写入落帧 + 两次往返」的余量，`rtgiDollySchedule` 对此非法即抛）",
                FlagKind::Number },
            FlagSpec{ "--warm", "256",
                "dolly：起跑前的热身帧数（第一行锚点 = kBurstAnchorBase + warm），与 rtgi-dolly"
                " 同名同义；时域链要长够历史，否则第 0 档本身还在瞬态里",
                FlagKind::Number },
            FlagSpec{ "--static-frame", "256",
                "dolly 出表：拿**哪一个静态帧目录**当几何与静态收敛参考（距离带 + 区域 id + "
                "「回到原位姿 vs 静态收敛」那一列都由它给）。区域固定住，运动才是唯一变量。"
                "🔴 跨臂比这张表的**唯一前提**就是它 + 同一套标签：两条任一不同 ⟹ 每一行指的不是"
                "同一批像素",
                FlagKind::Number },
            FlagSpec{ "--floor-json", "",
                "dolly 出表：**地板臂**的结果 JSON（`frame<N>_motion.json`，由同机位 / 同标签 / 同"
                "静态帧、`--step 1e-11` 那一跑产出）。逐区域的 `lag_linear_p50` 进表当两件事：① 分母"
                "门（signal ≤ 本格地板 ⟹ ratio = NaN，不是 0）；② 每行落盘 `floor_linear_p50/p99`。"
                "**线性域没有天然的 1 LSB 刻度，所以门用实测、不用常数**；不给 = 表照出、门退化成"
                "只挡「两档逐位相同」并在 stdout 出声。tag / 网格 / 静态帧 / 切点 / 阶梯任一不同 = "
                "**当场拒跑**（那不是同一把尺子）",
                FlagKind::String },
    };
}

/// 距离带切点覆盖档（静态表与动态表都读它）。
std::vector<FlagSpec> regionFlagsBands()
{
    return {
            FlagSpec{ "--crop-dir", "",
                "配合 `--crop-rows`：图与清单落盘的目录（默认 `<arm>/dollycrops`）。给**地板臂**"
                "（`--step 1e-11` 那一跑）出同一套差分图时**必须**换目录 —— 两侧图名逐字相同，"
                "同目录就互相覆盖；而「地板臂的 lagdiff 与主阶梯的 lagdiff 并排」正是把差分图从"
                "「变没变」读成「变化比自身抖动大几倍」的唯一办法",
                FlagKind::String },
            FlagSpec{ "--crop-rows", "",
                "dolly 出表：**从动态行**出 2× 裁剪图（逗号分隔的阶梯 slot，例 `0,16,24`；slot 0 = "
                "起点档、16 = 进场最远点、24 = 出场中途）。像素来自**同一行**的 "
                "raw_rtgi_diffuse_full.png（与 .bin 同一帧，判据仍吃 .bin，图只给肉眼/多模态定位）。"
                "区域 = 占屏前 5 类 + 三个指标各最差一行（口径 `region_motion.h::selectMotionCropRows`）；"
                "区域内原亮度、区域外压暗到 25%，**不描边界线**；同一区域跨臂跨行**同一个窗口**"
                "（bbox 外扩 8 px，窗口逐张进清单 JSON）。不给 = 不出图",
                FlagKind::String },
            FlagSpec{ "--crop-shared-start", nullptr,
                "dolly 出图：起点档（slot 0）**不在本臂重复生成**，清单里写 `startRowReference` 指到"
                "同机位 N0 那一叠（六臂各画一张同样的起点参考 = 六份重复图，而它们之间没有可比差别）",
                FlagKind::Bool },
            FlagSpec{ "--band-thresholds", "",
                "覆盖距离带切点：`a,b` 两枚**米制**阈值（要求 a < b）。缺省 = 逐帧按本帧有效"
                "几何像素实算三分位。给了覆盖档时 JSON 的 `bands.overridden` = true —— 跨机位"
                "比表时那是「同一把尺子」的唯一证据",
                FlagKind::String },
    };
}
}  // namespace

std::vector<SubcommandSpec> regionSpecs()
{
    std::vector<FlagSpec> flags = regionFlagsFraming();
    const auto append = [&flags](std::vector<FlagSpec> more) {
        flags.insert(flags.end(), std::make_move_iterator(more.begin()),
            std::make_move_iterator(more.end()));
    };
    append(regionFlagsTable());
    append(regionFlagsDolly());
    append(regionFlagsBands());
    return {
        /* regions */
        SubcommandSpec{
            "regions",
            "按材质分割的标签图 + 区域清单（objectID → glb 材质名 → 规则表），并可按臂目录出"
            "「材质类 × 距离带 × 三级阶梯」的区域画质表（`--capture` 采附件 / `--labels` 出表）",
            std::move(flags),
            {
                "补的是哪一格：`region_metric.{h,cpp}` 能按掩膜量面内细节 / 低频斑驳 / 火点，但"
                "**不生产掩膜**——此前每批都要在 /tmp 里现写一份 Python 去圈「湿面那块」「门洞"
                "那块」。本命令把掩膜的生产收进仓库：objectID 附件 → glb 材质名 → 规则表 →"
                " CV_16UC1 标签图 + JSON 图例 + 彩色 PNG。",
                "分类**只按材质**：bistro_exterior.glb 的 132 条材质里湿/干本来就是不同的材质"
                "（`Pavement_Cobblestone_Wet_*` / `Pavement_Ground_Wet` vs 其余 `Pavement_*`），"
                "所以不需要读 roughness。规则表顺序承重 = 优先级，第一条命中即定类（wet 必须排在"
                " `Pavement_` 之前）；`match` 是大小写敏感的**子串**集合，刻意不给正则——正则会把"
                "「规则漏了这条材质」与「正则写错了」混成同一种读法。",
                "不命中任何规则的材质自动进 `other`（图例里带 `*` 的正式一行，不是「剩下不管」），"
                "并且每次都要打「other 里像素最多的 10 个材质」+ glb 里没规则收留的材质条数——"
                "那就是这张规则表的缺口清单。",
                "帧号口径：采集落在 `kBurstAnchorBase + 64` 这个**跨进程确定的绝对帧号**上"
                "（`shotBurstAt` 三闸门），而不是 manifest 里的 frame——后者是那一跑的落帧，"
                "直接拿它当锚在别的机器上可能「锚已过」当场抛。manifest 的 frame 只回显与进 JSON"
                " 做溯源。「帧号对 object_id 不承重」不靠说法：交付 `aa = \"off\"` ⟹ object_id "
                "没有时间输入，而这条由「两遍独立进程逐字节相同」自证。",
                "结构线（**不是**画质阈值，只判这张表能不能读）：图例像素合计 = 标签非零像素 ="
                " objectID 像素，且 id 越界 = 0。越界非零 ⟹ objectID 序与 glb 摊平序不一致 ⟹"
                " 材质名整片不可信（`material_attribution.h` 同一条警报），此时表照打但 rc≠0。",
                "机位对账：`POST /camera` 写完后**读回**引擎侧的 position/target 与请求比"
                "（容差 1e-4 m）。理由同 `rtgi-dolly`：交付 camera.lua 自己写着「target 仅"
                " trackball 消费」，fps 模式下 lua 那份只钉住位置、朝向仍是出厂默认——不读回就会"
                " 拿一幅错取景的图出一张看起来正常的区域表。",
                "`--capture` 采的是**臂目录**：`<out>/<tag>/frame<N>/{manifest.json, raw_*.bin, "
                "raw_*.png}`（默认六件 = 固定三项 ao/gbuffer_position/gbuffer_normal + 阶梯三枚；"
                "`--tiers` 换档位名单、`--attachments` 再点名追加，例：外部臂 `rtgi_fixed2` / "
                "自研臂 `rtgi_hitdist`）。实际请求集与跳过项都打在 stdout 与 `capture.txt` 上。"
                "配置 = 交付副本 + `rtgi.enabled`"
                "/`rtgi.realtime` 两枚门，其余一律不动（**不是**夜景档，也不是合成 profile）。"
                "`/readback` 没有 `start_frame` 闸门 ⟹ 落帧是实况值：目录名 `frame<N>` 读作「N 帧"
                "时域历史的采样点」，真实落帧落在 manifest 的 `frame` 与 `capture.txt`；落帧早于"
                "或晚于请求帧号超过 64 帧都**抛**，不静默改目录名（口径全文 → `regions_capture.cpp`"
                " 头注）。",
                "`--crop-rows` 出四类图（清单 = `frame<N>_motion_crops.json`，逐张带窗口与量程）："
                "`dollyNN_*` 单帧 = GI 附件的 log2 可视化（判「糊不糊」的中间面）；`beauty_*` = "
                "交付外观（判「糊不糊 / 噪不噪」的最终画面，要 `--capture --delivery-shot` 先采）；"
                "`lagdiff_p99_*` / `lagdiff_p50_*` = 同位姿 |出场 − 进场| 的 viridis 色带图（满量程 = "
                "该区域该带的分位，数值画在图上的色标里）；`lagtriplet_*` = [进场 | 出场 | |Δ|] 三联。"
                "🔴 差分图只回答「哪里变了」，不回答「好不好」，也不区分滞后与噪声抖动——分开读要靠"
                "地板（`--floor-json` 那一列 floor_linear_p50）。",
                "`--labels` 出的表 = 材质类 × 距离带（near/mid/far）× 三级阶梯：每行给 mask_px、"
                "share、mean_luma、DCR_rms/med、块 32 std 的 mean/p99/max、火点 p99.9/max/#>1/#>2"
                "/#>4/over_top，三档并排。距离带按**本帧** gbuffer_position 的有效几何像素取三分位"
                "（相机到像素世界坐标的欧氏距离，先加 renderOrigin 搬回绝对层），三档共用一份切点，"
                "阈值写进 JSON 的 `bands` 段；区域行只出占屏 ≥0.5% 的，其余照算照落 JSON 并标 "
                "`below_floor`。半分辨率那两列的半径是 (1,2)、交付列是 (1,4)——**两列绝对值不可比**，"
                "跨表衔接要先重采样（`region_metric.h`「域与网格」）。",
                "`--motion dolly|truck` 出的**动态**表（`--capture --motion truck` 采 / "
                "`--labels --motion truck` 出；两本的产物在 `<tag>/dolly/` 与 `<tag>/truck/`，"
                "账本里的 `motion` 与请求核对不上就抛）：三列**同一量纲** = 线性辐亮度域的 Rec.709 luma（逐行读 "
                "`raw_rtgi_diffuse_full.bin`）。旧口径是 8-bit PNG 字节域 LSB，已删——交付面平均亮度"
                "0.056 那一档下字节域把大部分像素压进 0–14，同位姿两帧之差的地板（实测 0.004–1.18 "
                "LSB）与滞后本身同量级。`/shotburst` 的 PNG 仍在采集路径上，但它只是绝对帧锚的兑现物"
                "（`/readback` 没有闸门），**没有一列吃它的像素**。分母门不吃常数：给 `--floor-json`"
                "（同机位、`--step 1e-11` 再跑一臂所得的 lag 列）才扣地板，没给就在 stdout 出声。",
                "退出码：2 = 用法（--pose-from 与 --camera 没二选一 / --labels 与 --arm 缺一 / "
                "--band-thresholds / --frames / --attachments 写坏）；3 = 读不到 manifest、缺帧目录、点名的附件不齐、"
                "标签图与这一帧的取景或尺寸对不上、地板臂的表与本臂不是同一把尺子、引擎侧失败；"
                "1 = `--build-labels` 的确定性或结构线不成立（出表模式**不裁决画质**，所以没有 1）。",
            },
            false,
            "",
        },
    };
}

}  // namespace RGL::imgqa
