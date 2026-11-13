// imgqa CLI 注册表 · **rtgi 段**（rtgi-hits：RTGI 批 2 刀 4b-1；rtgi-motion：运动态 RTGI 量具）。
//
// 从 cli_table.cpp 另立 TU 的理由与 cli_table_diffstruct.cpp 等先例同一条：主表 491 代码行
// （上限 500），加本条必撞护栏；缝按**仪器**切。-h 里的位置 = 表尾（各段的既有惯例：追加、
// 不挪既有条目，理由见 cli_table.cpp 的 allSpecs() 注）。
#include "cli.h"

#include <vector>

namespace RGL::imgqa {

std::vector<SubcommandSpec> rtgiHitsSpecs()
{
    return {
        /* rtgi-hits */
        SubcommandSpec{
            "rtgi-hits",
            "逐像素闭式对拍：引擎 dump 的射线 × 独立第二实现（RTGI 批 2 刀 4b-1）",
            {
                FlagSpec{"--config", "qa/configs/proc_scene",
                    "冻结配置目录（全量对拍 = proc_scene；含 glb 的目录自动走弱判据）。"
                    "工具复制副本只改 rpc/rpc_port/rtgi 三枚回读键，渲染门一个不碰",
                    FlagKind::String},
            },
            {
                "判什么：引擎开着 rtgi.enabled 起跑 → 读探针落盘的 rtgi_probe_rays.bin + "
                "rtgi_probe_hits.bin → 闭式侧（场景事实只来自 rgl/data/procedural_presets.lua "
                "+ <config>/scene.lua，一个数值不手抄）算出每条射线该打中什么 → 逐像素比 "
                "(hitKind, instanceIndex, distanceT)。决定 A：射线吃引擎 dump 的，闭式侧不算"
                "相机；决定 B：primitiveIndex 只作合法区间信息位；决定 C：球的容差由网格参数"
                "逐像素推导（弦高闭合根式），盒/墙/地面只吃 float32 舍入——两类容差不共享。",
                "判据成对：正半 = 真实 9 万条射线逐像素全过；反半 = 在 hits 的字节上注入错值"
                "（换实例/挪距离/改 miss/球挪出推导界），断言必须恰红在注入格且 reason 对号。"
                "注入不走引擎（那是改被测方）；注入器停用会被常驻自检识破。",
                "弱模式边界（🔴 不许读成「两个场景都全量过了」）：scene.lua 含 glb/cube 时闭式"
                "侧没有模型，只判格式一致性 + 非平凡性（hits>0 且 miss>0），**不判**每条射线"
                "该打中什么，也不跑反半。出厂 bistro 走这条。",
            },
            false,
            "",
        },
    };
}

/// `rtgi-motion` 的 flag 表（从 `rtgiMotionSpecs` 拆出：加完 `--attachment` / `--nrd` /
/// `--ladder` 三枚后该函数 148 代码行 > 120 红线，而表本身是**口径**——拆走的是排版不是语义。
/// 先例 = 同文件的 `rtgiDollyFlags()` / `rtgiDollyHelp()`）。
std::vector<FlagSpec> rtgiMotionFlags()
{
    return {
                FlagSpec{"--config", "configs",
                    "A 臂配置基底（相对路径按工程根展开）。副本**强制** runtime.lua headless=true "
                    "+ rtgi.enabled=true + rtgi.realtime=true、diagnostics.lua rpc=true，并写入选中"
                    "那一档的激励键（camera.lua `frame_yaw`=--yaw 或 `frame_dolly`=--dolly，另一档"
                    "不写 = 引擎默认 0 = 门关）；其余键原样",
                    FlagKind::String},
                FlagSpec{"--config-b", "",
                    "B 臂配置基底；**缺省 = A = A/A 仪器自检模式**（同配置两臂必须逐位相同，"
                    "不为 0 = 锚点或确定性坏了，报清归因）。A/B 变体（history-fix 探针先验等）传"
                    "第二份配置目录；B 键必须**不影响相机姿态**（G3 守卫会当场抓不对齐）",
                    FlagKind::String},
                FlagSpec{"--warm", "1288",
                    "热身帧数（锚点 = kBurstAnchorBase + warm，两臂同一个绝对帧号）。默认 1288 ⟹ 锚点 "
                    "1800 = 默认 --yaw 的**一整圈**：`frame_yaw` 是「基准 + 每帧角 × 帧号」的纯函数，"
                    "本量具零 RPC 写相机（债-182）⟹ 基准 = 启动机位，锚点转不到整圈时机位就背对场景、"
                    "GI 附件全黑（G6 当场红并给建议 warm）。"
                    "🔴 **推拉档必须调小**：位移没有「整圈」可回，锚点帧 1800 × 0.002 m = 3.6 m 会把"
                    "相机推穿整个 Bistro 世界球（半径 ≈1.17 m）⟹ 表头打出累计位移，G6 红时同条建议",
                    FlagKind::Number},
                FlagSpec{"--burst", "16", "连拍帧数（≥2：temporalResidual 要相邻帧对）", FlagKind::Number},
                FlagSpec{"--yaw", "0.00349066", "每帧偏航（rad/帧，默认 0.2°/帧 = temporal-motion 同档激励）。"
                    "**原地**绕 up 轴转 ⟹ 像素位移与深度无关、**无视差、无去遮挡**。与 --dolly 互斥；"
                    "给了非零 --dolly 就不消费它（存在性也被读，故 args 回显多一行 (bool)）",
                    FlagKind::Number, true},
                FlagSpec{"--dolly", "0.0", "每帧推拉（**米/帧**，>0 = 沿当前视线推进，<0 = 拉远）。"
                    "position 与 target 同步平移 ⟹ 朝向不变；**有视差 = 有去遮挡**（新露出的表面没有"
                    "历史 = 时域 GI 闪烁与水波纹的主激励）。非零即选推拉档，此时 --yaw 不被消费；"
                    "与非零的显式 --yaw 同时给 = 拒绝（一台仪器不跑两套时序前提）。"
                    "⚠ 两条量级账：① 逐帧视差 ∝ 1/深度（交付机位竖向焦距 869 px，0.001 m/帧在近面"
                    "≈2.6 px、远面 ≈0.4 px）；② **累计位移 = 每帧量 × 锚点帧号**才是穿墙的那笔账，"
                    "上限 ≲ 0.3 m（见 --warm）。",
                    FlagKind::Number},
                FlagSpec{"--edge-pct", "0.90", "边缘带 = 当前帧梯度幅值 ≥ 该分位（0.90 = 梯度最高的 10%）",
                    FlagKind::Number},
                FlagSpec{"--attachment", "rtgi_diffuse_full",
                    "**采集面**。缺省 = `rtgi_diffuse_full`（GI 链尾，= 加这个旋钮之前的唯一形态 ⟹"
                    " 缺省档逐位兼容）｜`delivery` / `swapchain` / 空值 = **交付面后缓冲**（RPC 不传"
                    " attachment，走 `capture_sink.cppm::writeCapturePng` 的 fallback 那条路）｜其它"
                    "值 = 具名附件，逐级采集用得上：`rtgi_accum`（时域累积后，**只有对照臂的图里有**，"
                    "ReSTIR 臂不申报那五张）→ `rtgi_fixed`（两臂共同的第一格：对照臂 = history_fix 的"
                    " 输出，ReSTIR 臂 = `restir_resolve` 的输出）→ `rtgi_atrous_a` → `rtgi_atrous_b`"
                    " → `rtgi_diffuse` → `rtgi_diffuse_full` → `delivery`。⚠ 半分辨率那几级采出来是"
                    " 640×360（不是 1280×720），空间噪声类读数跨级不可比，亮度分布类可以。"
                    "🔴 **同名附件在两臂里不一定是同一个量**（见 notes 的「两臂不同域」那条）",
                    FlagKind::String, true},
                FlagSpec{"--nrd", nullptr,
                    "注入 `rtgi.nrd_external = true`（蕴含 `rtgi.restir` + `rtgi.nrd_shape`）跑**真"
                    " NRD** 尾，与默认的自研 à-trous 尾对照。需 `RGL_NRD=ON` 的构建：起跑前读"
                    " `build/CMakeCache.txt` 确认，不满足就**当场报错**、**不静默回落到自研尾**"
                    "（回落 = 拿自研尾的数去报「NRD 的运动态」）。守卫 G2 随之改查 `rtgi: nrd_external`"
                    " + `rtgi restir:` 两行。可与 `--dolly` / `--attachment` 同时用",
                    FlagKind::Bool},
                FlagSpec{"--ladder", "",
                    "**逐级采集**：逗号分隔的采集面清单（例 `rtgi_fixed,rtgi_atrous_a,rtgi_atrous_b,"
                    "rtgi_diffuse_full,delivery`）。每一面各起一次引擎，但**共用同一张锚点/激励表**"
                    "（激励 = 帧号纯函数 ⟹ 同一个绝对锚点就是同一台相机、同一串抖动相位），末尾并出"
                    "一张逐级汇总表：mean/p50/p95/削顶/压黑 + B/A 比值 + 两臂的时域残差尖峰突出度"
                    "——回答「两臂的差异从**哪一级**开始出现」。与 `--attachment` 互斥（两个采集口径）；"
                    "某一面在某臂的图里不存在时那一行按「**缺**」出并保留引擎原文，其余面照跑",
                    FlagKind::String},
                FlagSpec{"--out", "build/rgl/rtgi_motion",
                    "输出目录：result.txt（逐帧表 + 汇总 + 守卫结论）+ arm_a/ arm_b/ 两个 PNG burst"
                    "（逐级模式改成每面一个子目录 `1_<面名>/`、`2_<面名>/`…）",
                    FlagKind::String},
    };
}

/// `rtgi-motion` 的长帮助段（同上：口径正文与 flag 表分开，两个函数各自可读；
/// `--attachment` / `--nrd` / `--ladder` 三枚旋钮的口径全文都在这里）。
std::vector<const char*> rtgiMotionHelp()
{
    return {
                "**只出数**：没有任何画质阈值，读数的「好/坏」不归本命令判。非零退出的唯一途径 = "
                "六道仪器守卫红（G1 激励在场：**判据与激励匹配**——偏航档 Δyaw/Δframe ≈ --yaw（容差 "
                "5%+0.01°），推拉档 = 引擎回显 position 的**沿视线**分量速率 ≈ --dolly（带符号比，"
                "反号也红）+ **侧向残差 ≈ 0** + yaw/pitch 前后差 < 1e-3 度（= 证明全程只平移，口径同 "
                "rtgi-dolly 的 G1）；相机没动 = 激励键没生效（lua 侧拼错键是静默的）= 整张表作废。"
                "G2 **被测链 + 采集面 + 去噪尾三者都在场**：判据原料 = `rtgi_gates.cpp` 那张「这一跑"
                "该出现哪几行引擎日志」的清单（纯函数、selftest 闭式直测），本条只判「清单里每一条都"
                "真出现过」并逐条打印命中行数与首行原文。缺一条即红。默认档要求三行：`rtgi: realtime "
                "upsample`（实时链在图里）+ `rtgi: realtime atrous`（自研尾装了）+ "
                "`\"rtgi_diffuse_full (\"`（**这一面的槽行**）。`--nrd` 时第二行换成 "
                "`rtgi: nrd_external` + `rtgi restir:`。🔴 这一条是**收紧**不是放松：旧版认的是"
                "**裸附件名**，而门关时那条 `rtgi_diffuse_full fallback: 1x1 …` 也含它（全靠另一条"
                "兜住）；新版按面查「`<附件名> (`」这个槽行形态，fallback 行喂不饱。G3 两臂对齐："
                "中点帧 yaw 差 < 0.01°（**两档都判**），推拉档**再加**一条中点位置对齐（≤ 2 帧的推拉"
                "量 + 1e-6 m），否则 A/B 无意义；G4 两臂日志 [error]=0 且 VVL=0；G5 A/A 模式两臂 PNG "
                "逐位相同；G6 画面非退化：meanLuma>0 且 spatialNoise>0，全黑/全平在表里也是一片 "
                "0.0000 = 假绿的图像形态。加推拉档/换面/换尾时**一条都没放松**（G3 是加了条件）。",
                "**🔴 两臂的 `rtgi_diffuse_full` 不是同一个量**（读到「两臂 meanLuma 差 2 倍」这类数"
                "之前先读这段，否则一定解释错）。工具在两臂的生产段不同时会自己打一段「两臂不同域」"
                "（事实来源 = 引擎日志里只有一臂有 `rtgi restir:`，不是命令行猜的）。口径链条：写"
                " `rtgi_diffuse_full` 的 pass **同一个**（`rtgi_upsample`），但喂进去的量不同域 —— "
                "对照臂的 `rtgi_fixed` 由 `rtgi_history_fix` 写（**入射辐亮度 L**），ReSTIR 臂的 "
                "`rtgi_fixed` 由 `restir_resolve` 写（**出射 radiance**，已乘 BRDF·visibility；见 "
                "`rgl/shaders/restir_resolve.comp.slang` 文件头）。消费者靠 scene data 一个位选路："
                "`rgl/shaders/scene.slang` 的 `RtgiParamsBlock::finalParams.x`（CPU 真值 = "
                "`rgl/app/main_impl.cppm` 的 `tuning.restirFinalBrdf = rtgiTraceDecorated && "
                "rtgi.restir`），读取面 = `rgl/shaders/rtgi.slang`：对照臂 `rtgiIrradiance` 返回 "
                "`π·L` 再由 `rtgiDiffuse` 除 π 乘 albedo/π，ReSTIR 臂 `rtgiRealtimeRadiance` **原样"
                "加**。⟹ 链上任何一级的亮度比值天然差 ≈ albedo 倍（净效果 = 少乘 π、多乘 albedo），"
                "**不是**「谁丢了能量」。可比的两格 = **交付面**（`--attachment delivery`，两条臂在那"
                "里同域）与**同域内的相对量**（尖峰突出度、逐帧残差比、比值随帧号的变化）。",
                "**为什么三臂对照不比均值**（用户判断 + 实测）：时域闪烁是**少数几帧的边缘尖峰**，"
                "均值把它摊平了，上一轮的均值方向与肉眼相反。本命令因此另出一列 `尖峰突出度`：本底 = "
                "边缘带时域残差的**中位数**、`max/median` = 突出度、以及「≥1.8× 本底的帧数」。口径"
                "本体 = `rtgi_motion_metric.h::rtgiMotionSpikeProminence`（纯函数、selftest 闭式直测）；"
                "本底 ≤ 0 时两条读数一律「—」，不做 0÷0 的粉饰。仍是 **report-only**，不进守卫。",
                "**边宽列（10–90% 上升宽度）= 压在尖峰那一列对面的秤砣**：尖峰突出度奖励「相邻帧差小」，"
                "而**把画面糊掉**同样能做到 ⟹ 只报尖峰时「改动变好了」可以被「去噪更狠」伪造。边宽只认"
                "「跨过一条真实边缘时电平要走过几个像素」，方向与它相反，所以 🔴 **两列必须并排读**（只看"
                "尖峰 → 糊，只看边宽 → 利但闪）。两列都 report-only，不进守卫。窗口（数值唯一出处 = "
                "`RtgiMotionSharpWindow` 的默认值；表头同句回显；selftest 逐枚对账 `-h` 与这些常量）= "
                "屏幕列 **712**（半窗 **18** ⟹ x ∈ [694,730]，37 个采样）× 行 **[320,600)**，每 **8** "
                "行沿边（y）平均成一条剖面 ⟹ **35 条/帧**。列与行写死、不随相机激励漂 = 两臂量的确实是"
                "同一条边（门框的竖直长边）。剖面沿 **x**（垂直于那条竖直边）取；平均只做在 y 上——在剖面"
                "轴上平滑 = 把被测量自己摊开，量出来的是平滑核不是边。算子 = `edgeRiseWidth`"
                "（`edge_profile_metric.h`；与 `shadow-edge-ruler` **共用同一套数值本体**：最大梯度 → 走行"
                " 0.5·gmax 定过渡区 → 两侧平台中位数 → 10% 与 90% 阈值各在**走廊**（过渡区 ±3 样本）内恰"
                "一个过零 → 亚像素线性插值；宽度 = x(90%) − x(10%)）。闭式锚两条：线性斜坡宽度 = 0.8·W、"
                "高斯边 = 2.5631·σ（走廊为什么必须外扩、不在 0.5·gmax 核心里扫，答案在那个头注，带 1.1774σ "
                "vs 1.2816σ 的推导）。四类不可测**各自计数、绝不给 0**（0 宽与没测到在读者眼里是同一种"
                "粉饰）：平台窗退化 / 过渡过浅（平台差 < 12 LSB）/ 过零点不唯一 / **触量化端点**（8-bit "
                "交付链上平台中位数 ≤ 0 是压黑、≥ 254 是削顶，而平台差正是 10–90% 的分母，那种分母算出来"
                "的宽度是假数）。⚠ **数据源是 PNG 字节域，不是线性 raw**：`/readback` 只认引擎侧常量名单 "
                "`kRawReadbackCandidates`（ao / gbuffer_position / gbuffer_normal + 条件 ddgi_irradiance），"
                "`rtgi_diffuse_full` 不在名单里，且 raw 通路一次一帧、与 `/shotburst` 抢同一个回读槽——本"
                "量具的复现性全押在绝对帧锚连拍上，逐帧发 `/readback` 等于换一条采集时序去对一张锚点表；"
                "补 raw 要改引擎与 RPC 协议，不在「只做工具」这一轮。sRGB 编码单调 ⟹ 过零**次序**不变但"
                "**宽度值**会变（同一根线性斜坡：线性域 0.8·W、字节域 0.777·W，差 3%）⟹ 同列跨臂可比（两臂"
                "走同一条编码），跨到线性光域文献里的 10–90 数字不可比。跨臂**只读配对那几格**：同帧、同"
                "剖面序号一一配对，Δ = B − A（>0 = **B 更糊**）；各报各的中位数掺幸存者偏差（更糊的一臂有"
                "更多剖面被守卫剔除，中位数只从活下来的那批取；本轮实跑见过方向被读反），所以表里同时打"
                "「只 A 可测 / 只 B 可测」两格计数 = 偏差的规模。采集面尺寸 ≠ 1280×720（例如半分辨率那一"
                "族 `--attachment rtgi_atrous_a` ⟹ 640×360）时整列**不给数**、打一行「本采集面不适用」——"
                "按比例缩放窗口 = 用同一个名字（边宽 px）装两个刻度，跨臂与逐级读数会静默失去可比性。",
                "**两档量的不是同一件事**（别读成「更准的那一次」）：偏航 = 刚体原地转动 ⟹ 像素位移与"
                "深度无关 ⟹ **结构上不产生去遮挡**，它量的是「普通运动边缘上的时域行为」；推拉 = 沿视线"
                "平移 ⟹ 有视差、有去遮挡，正是 ReSTIR 这类时域 GI 的闪烁/水波纹激励。代价：推拉档的位移"
                "∝ 1/深度 且随离主点的半径变化 ⟹ 帧序列不是均匀位移，**只能同位对比、不能配准后再比**。"
                "两档各跑一次才凑齐两格。",
                "**A/A 是仪器自检**：--config-b 缺省时两臂是同一份配置的两次进程，changed 必须为 "
                "0（绝对帧锚 + 引擎确定性）。不为 0 时命令点名归因（锚点回显已被 shotBurstAt 闸门 "
                "兑现，剩下看 G3：姿态没对齐 = 启动路径/键问题；对齐而图不同 = 引擎非确定性）——"
                "处置永远是修仪器，不是改判据。",
                "口径：8-bit PNG 字节域 luma（Rec.709 权重直接吃字节，不做 sRGB 解码，与 "
                "rtgi_tools/rtgi_denoise_arm.py 同口径）。已知局限随输出回显：字节域削顶/暗部量化"
                "会**低估**贴 0/255 像素的噪声；边缘带定在被采帧自身梯度上（无参考图），两臂同式的"
                "对比才作数；采的是 GI 链尾 L，不是交付面（交付面归 temporal-* 族）。",
                "复现：`just imgqa rtgi-motion`（默认偏航档、A/A 自检）；推拉档的可用档（本机实测）："
                "`just imgqa rtgi-motion --dolly 0.001 --burst 16 --warm 0`（交付机位，锚点 512 ⟹ "
                "累计推进 0.512 m，画面仍是整簇建筑；六条守卫全绿）与 `--dolly -0.001 --warm 0`"
                "（拉远 0.512 m，最安全）。⚠ 速度上限由**锚点处的累计位移**定：交付机位离世界球近面"
                "只有 0.373 m（|p0−target| 1.543 − r 1.17），所以 |dolly| × 锚点帧号 ≲ 0.3 m；"
                "默认 warm=1288（锚点 1800）配 --dolly 0.002 = 3.6 m ⟹ 穿到球的另一面、画面全黑"
                "（2026-11-13 实测，G6 红并给同一条建议）。`--config-b <第二份配置>` 换成 A/B"
                "（B 键不许动相机）。守卫全绿 = 读数可用；红 = 先修仪器再谈数。",
                "**逐级 + 三臂的一条命令**（本轮定位「两臂亮度差从哪一级开始出现」用的就是它）："
                "`just imgqa rtgi-motion --dolly 0.001 --burst 16 --warm 0 --config-b <restir 配置> "
                "--ladder rtgi_fixed,rtgi_atrous_a,rtgi_atrous_b,rtgi_diffuse_full,delivery "
                "--out build/rgl/rtgi_motion_ladder`。`rtgi_accum` **不进**这份清单：它是对照臂独有"
                "的五张附件之一（`render_graph_decorate_rtgi.cppm` 只在 `!restir` 时申报），ReSTIR 臂"
                "采它会拿到引擎的 `not in the compiled render graph`——那一格要用单面跑补"
                "（`--attachment rtgi_accum --config configs`）。第三臂 = `--nrd`（自研尾 vs 真 NRD 尾"
                "在同一张锚点表上的对照），它**不与** --config-b 混用：两臂都装 NRD 尾，A/A 自检照跑。"
                "逐级表每面一行的比值只在**两臂同域**时可读（见上面那段），跨域的那几行只说明口径差。",
    };
}

std::vector<SubcommandSpec> rtgiMotionSpecs()
{
    return {
        /* rtgi-motion */
        SubcommandSpec{
            "rtgi-motion",
            "**运动态 RTGI 量具**：相机做帧号纯函数的匀速运动（`--yaw` 偏航 / `--dolly` 推拉，两档"
            "互斥）下连拍**指定采集面**（`--attachment`，缺省 GI 链尾 rtgi_diffuse_full；`delivery`"
            " = 交付面；`--ladder` = 逐级采集多面并出一张横表），出逐帧噪声/时域残差/亮度分布/"
            "尖峰突出度 + **边宽（10–90% 上升宽度，防「糊出来的改善」）** 与 A/B 配对对比"
            "（🔴 只出数、无 GT、无画质阈值；A/A = 仪器自检）",
            rtgiMotionFlags(),
            rtgiMotionHelp(),
            false,
            "",
        },
    };
}

/// `rtgi-dolly` 的 flag 表（从 `rtgiDollySpecs` 拆出：一个函数搬 14 枚 flag 会超代码行红线，
/// 而表本身是**口径**，拆走的是排版不是语义）。
std::vector<FlagSpec> rtgiDollyFlags()
{
    return {
            FlagSpec{"--config", "configs",
                "A 臂配置基底（相对路径按工程根展开）。副本**强制** runtime.lua headless=true"
                " + rtgi.enabled=true + rtgi.realtime=true、diagnostics.lua rpc=true，并把"
                "--camera 的机位写进 camera.lua（从第 1 帧生效，避开「RPC 落帧前那几帧已经"
                "进了历史」的实测污染）；frame_yaw 恒 0（不注入旋转）。其余键原样",
                FlagKind::String},
            FlagSpec{"--config-b", "",
                "B 臂配置基底；**缺省 = A = A/A 仪器自检模式**（守卫 G7 判「两臂是不是同一个"
                "实验」）。A/B 变体（去噪尾档位、`--nrd` 对非 `--nrd` 等）传第二份配置目录",
                FlagKind::String},
            FlagSpec{"--camera", "doorframe",
                "起点机位（仓库资产 kBistroCams：doorframe / wetground / doorpanel /"
                " brickfence / report1 / report2）。门洞机位 = 用户报障机位",
                FlagKind::String},
            FlagSpec{"--step", "0.002",
                "**每跳位移**（世界单位）。任务单原写作「世界单位/帧」，但每行一次 RPC 往返的"
                "下界是附件 PNG 编码（实测 ≈150ms ≈ 10 个渲染帧），「一帧一步」在 RPC 驱动的"
                " dolly 下**不可达**；这里定的是一步一跳，速度 = step ÷ 实测帧距（表里逐行打印）。"
                "引擎的跳切判据吃的正是这一枚（每帧位移 = step），守卫 G6 判的就是它",
                FlagKind::Number},
            FlagSpec{"--stride", "32",
                "相邻两行锚点的帧距计划值（帧）。必须 ≥ --dwell + 2。守卫 G3 要求**实况落帧逐行"
                "等于** firstAnchor + k·stride，所以「PNG 编码慢一点就把锚点后移」在这里不是"
                "容忍项而是红：帧号表一旦漂移，两臂就不是同一张表，A/A 的 Δ 会凭空变大。"
                "默认 32 是照实测算的：一行采集的实际墙钟 ≈ 一次 /camera(5–18ms) + 一次 "
                "/shotburst n=1(≈150–190ms ≈ 10–12 帧@62fps) + 读图 ⟹ 下一行的 fWritten 已"
                "≈ 上一行锚点 + 12；再留 --dwell(8) 只剩 4 帧余量，所以取 32 留 12 帧。"
                "首跑实测用过 24，最小帧距读出 22（= 有一行锚点被抬后把下一行压短），那批"
                "G3 红",
                FlagKind::Number},
            FlagSpec{"--dwell", "8",
                "动态腿每行的计划停留：写完机位 → 采集之间至少渲染几帧。它就是「这一行有几帧"
                "历史」，Δ(a) 与滞后比读的都是它。分辨率 = ±1 帧（RPC 写入落帧只能界定到帧计数"
                "上界），这句话在 result.txt 顶部也回显",
                FlagKind::Number},
            FlagSpec{"--frames", "8",
                "每腿跳数（阶梯档位数 = frames + 1；往返 ⟹ 动态腿行数 = 2·frames + 1）",
                FlagKind::Number},
            FlagSpec{"--warm", "256",
                "动态腿第一行之前的热身帧数（锚点 = kBurstAnchorBase + warm，两臂同一张表）。"
                "GI 时域链要长够历史，否则第 0 档的静态参考本身还在瞬态里",
                FlagKind::Number},
            FlagSpec{"--ref-warm", "48",
                "静态参考腿每个档位的沉降帧数（口径 (a) 的参考）。0 = **不跑**这条腿 ⟹ Δ(a) 与"
                "守卫 G6 的静态端都没有数（G6 会自己说「判不了」，不会假装绿）",
                FlagKind::Number},
            FlagSpec{"--probe", "-1.0",
                "探针腿的大跳位移（世界单位，**带符号**：负 = 沿视线拉远，正 = 推进）。这一腿"
                "**不是**被测量，绝对值不进任何结论。原设计 = 给 G6 造出「历史没了」那一端；"
                "🔴 实测（2026-11-11，doorframe）`-1` 与 `-40` 都判不了：大跳首帧的 spN 与"
                "同位姿沉降差 <0.07（探针换了位姿，spN 被内容差异主导）⟹ G6 只作顾问、不红，"
                "加大绝对值不是有效处置。默认取负：门洞机位向前跳 1.0 会穿进几何里（首跑实测"
                "那一帧全屏 0.00 = 纯黑 ⟹ 探针端退化成「没画面」而不是「没历史」）",
                FlagKind::Number},
            FlagSpec{"--edge-pct", "0.90",
                "边缘带 = 当前行梯度幅值 ≥ 该分位（0.90 = 梯度最高的 10%），口径逐字同 rtgi-motion",
                FlagKind::Number},
            FlagSpec{"--attachment", "swapchain",
                "采集面：`swapchain`（默认，**交付面后缓冲** = 用户实际看到的 tonemap 后 8-bit"
                " 图；RPC 里不传 attachment，走 `capture_sink.cppm::writeCapturePng` 的"
                " fallback）｜其它值 = 具名 GBuffer 附件（如 `rtgi_diffuse_full` = GI 链尾，"
                "不掺材质与 tonemap）。默认换成交付面的理由：首跑实测 GI 链尾在门洞机位上整幅"
                "贴 254（G5 的削顶比会红），那张图不代表交付形态",
                FlagKind::String},
            FlagSpec{"--nrd", nullptr,
                "覆写 rtgi.restir / rtgi.nrd_shape / rtgi.nrd_external = true，跑**真 NRD** 尾"
                "（需 RGL_NRD=ON 的构建；不满足则起跑前报错，**不静默回落到自研尾**）。"
                "默认 = 普通实时 GI 臂",
                FlagKind::Bool},
            FlagSpec{"--no-roundtrip", nullptr,
                "只跑进场腿（省一半动态行采集），代价 = 口径 (b) 的往返差没数。**默认跑往返**"
                "——同档位两腿位姿逐位相同，那是本命令唯一不含几何成分的时域读数",
                FlagKind::Bool},
            FlagSpec{"--out", "build/rgl/rtgi_dolly",
                "输出目录：result.txt（逐行表 + summary + 守卫结论）+ arm_a/ arm_b/ 两套 PNG",
                FlagKind::String},
    };
}

/// `rtgi-dolly` 的长帮助段（同上：口径正文与 flag 表分开，两个函数各自可读）。
std::vector<const char*> rtgiDollyHelp()
{
    return {
                "**只出数**：没有任何画质阈值，读数的好坏不归本命令判。非零退出的唯一途径 = 七道"
                "仪器守卫红（G1 激励在场：逐行**引擎回显**的 position 相邻位移 == --step，且动态腿"
                "前后 yaw/pitch/fov 差 < 1e-3 度 = 证明全程只平移；G2 被测链在场：日志必须有"
                " `rtgi: realtime upsample` 与 `rtgi_diffuse_full`（两枚都是**链在场**指纹，与"
                " --attachment 采哪面无关：门关时的 fallback 行也含附件名，所以两枚都要在）；"
                "--nrd 时还要 `rtgi: nrd_external` 与 `rtgi restir:`；G3 帧时序兑现：落帧**逐行等于**"
                "计划锚点 firstAnchor + k·stride（失配即红：两臂的帧号表必须同源）且 dwell ≥"
                " --dwell；G4 两臂日志 [error]=0 且 VVL=0；G5 画面非退化（含整幅削顶/压黑比超阈）；"
                "G6 历史在场性；G7 两臂同源）。",
                "**「dolly 本身会让亮度真的变」怎么拆开**：沿视线推进时可见面积 ∝ 1/depth²，"
                "透视与去遮挡都在变，所以相邻帧的 meanLuma 差里混着「本该变的」与「时域链没跟上"
                "的」两笔账——只看相邻帧差会把前者读成闪烁。本命令**两种口径都出**：(a) 每档再沉降"
                " --ref-warm 帧采一张静态参考，Δ(a) = 动态 − 同档参考（有绝对参考，但分不开「滞后」"
                "与「新露出的内容」）；(b) 往返 dolly，同一档位的进场−出场（位姿逐位相同 ⟹ 几何"
                "同构 ⟹ 差只剩时域账，但它只是相对量，系统性偏亮/偏暗看不见）。两者各自漏掉的失效"
                "不重叠，所以默认都跑。滞后比 lag/signal = Δ(a) 的归一化版：分母是一档的静态台阶，"
                "于是它读「这一行离它的收敛态有几档远」，跨 --step 可比。",
                "**cameraJumps 坑**：引擎的跳切判据（`rgl/taa_jitter.cppm`）在单帧位移 >"
                " 0.25·sceneRadius 时把历史作废；两处消费它——TAA 历史，以及**真 NRD 尾**的"
                " nrdHistoryValid（`rgl/ecs_impl.cppm` 用同一个纯函数以 enabled=true 再调一次，"
                "注释写明「NRD 尾在 aa=off 下也跑」）。阈值里的 sceneRadius 是 CPU 侧 SceneBounds"
                ".radius，imgqa 不链 rgl **拿不到**（temporal_step 记过同一课），所以 G6 原设计"
                "是同一次运行内两点标定：静态参考的 spN（历史活着且已收敛）↔ --probe 大跳后首帧的"
                " spN（历史死了）。🔴 **实测（2026-11-11，doorframe）这个标定不成立**：`--probe -1`"
                " 与 `-40` 都判不了——大跳首帧的 spN 与同位姿沉降只差 <0.07，spN 被「探针换了"
                "位姿」的内容差异主导，不随历史被切而抬。所以 G6 **只打印三态+三个数、不红**，"
                "不能当「历史在场」的证明，加大 --probe 也不是有效处置。⚠ 口径边界：默认采的交付"
                "面后缓冲，其 GI 成分的时域是 rtgi_temporal 的 EMA（判据是世界距离遮挡，**不经**"
                " cameraJumps），而交付配置 aa=off ⟹ 本命令**不覆盖**「TAA 被跳切」那一格；"
                "真 NRD 尾那一格确实消费 cameraJumps，但 G6 的探针量不到它（见上）。本命令的"
                "硬证据是 G1（只平移）与 G3（锚点逐行兑现）。",
                "**为什么两臂不承诺逐位相同**（A/A 的口径）：`rtgi_trace` 的样本序号 = frameIndex ×"
                " kRaysPerPixel + r（那份文件头的确定性契约）。锚点表本身是帧号的纯函数，G3 又"
                "要求两臂逐行兑现同一张表，所以**测量帧的样本序列相同**（实测 17/17 行同帧号）；"
                "剩下的差来自 `POST /camera` 的写入落在两臂差 1–2 帧（同一位姿的历史多/少一帧"
                "EMA），静态参考腿沉降 `--ref-warm` 帧后收敛。RPC 落帧时刻不是帧号纯函数，所以"
                "「逐位相同」仍不承诺；G7 只判「两臂是不是同一个实验」（尺子 = 本批动态相邻差"
                "中位数 ×2，不借外部画质线），并逐行打印两臂帧号。要逐位可复现的运动态采集请用"
                " `imgqa rtgi-motion`（零 RPC 写相机，代价 = 只有旋转、无视差）。",
                "复现：`just imgqa rtgi-dolly`（默认 doorframe、A/A 自检、普通实时 GI 臂）；"
                "`just imgqa rtgi-dolly --nrd`（真 NRD 尾）；`just imgqa rtgi-dolly --step 0.006`"
                "（把每跳位移抬到 3 倍，看 G6 是否翻成「被切」；--stride 保持默认，G3 才不红）；"
                "`just imgqa rtgi-dolly --attachment rtgi_diffuse_full`（只看 GI 链尾，不掺材质与"
                " tonemap）；`just imgqa rtgi-dolly --no-roundtrip --ref-warm 0`（只留相邻帧差的"
                "省钱跑）。守卫全绿 = 读数可用；红 = 先修仪器再谈数。",

    };
}

std::vector<SubcommandSpec> rtgiDollySpecs()
{
    return {
        /* rtgi-dolly */
        SubcommandSpec{
            "rtgi-dolly",
            "**RPC 推拉机位的运动态 RTGI 量具**：沿相机前向逐档平移（position/target 同步、朝向"
            "不变），每档一次 `POST /camera` + 一次绝对帧锚采集，出逐行 meanLuma / 相邻行"
            "|Δluma| / 静态参考差 Δ(a) / 往返差 Δ(b)（🔴 只出数、无 GT、无画质阈值）",
            rtgiDollyFlags(),
            rtgiDollyHelp(),
            false,
            "",
        },
    };
}

}  // namespace RGL::imgqa
