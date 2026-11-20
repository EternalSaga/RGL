// rtgi_nrd_temporal.comp.slang —— RELAX-like 去噪尾的**时域累积**（M2 起 = **双速历史**：长帽
// 慢历史 + 短帽快历史，慢历史混进来之前先按快历史的 μ±γσ 裁剪；简化 disocclusion；
// 第三刀起一阶矩与二阶矩**共用同一条递推与同一个 alpha**）。
//
// ## 这一刀回答的问题
//
// 第二刀问的是「把 pack 交出来的四张半分辨率图接成一条有时域的状态，画面会不会稳定下来、以及
// 哪些地方会错」。第三刀接着回答第二刀留下的那个反问：**只平滑一阶矩够不够。**
// 答案由读数给出：不够（低频 W8 变好、白墙逐像素 p99 反升，见下面「数据产品」那节）。
// M2（2026-11-15 全机制批次，`docs/denoiser_mechanism_spec.md` §4.1）回答的是**「混进来的那段
// 历史该由谁划界」**——界从"本帧空间邻域"换成"另一条短窗时域估计"，见下面「M2」那节。
//
// 形态 = **两条**线性累积 + 一次裁剪：慢历史 `C_s`（帧数 ≤ 12；M2 曾放到 32，M2b 收回）与快
// 历史 `C_f`（帧数 ≤ 6）吃
// **同一次重投影、同一组 disocclusion 判据、同一个本帧输入**，各自 `alpha = 1/(1+A)`；慢历史
// 在混进来之前先被钳进「快历史 3×3 邻域的 μ ± gamma·σ」。**二阶矩与慢历史共用同一个 alpha，
// 且不参与钳位**（那是本文件的契约，不是巧合）。历史按 motion 重投影到上一帧那一条没变，
// 两条 disocclusion 判据（深度相对差、法向夹角）也没变（M4 才动重投影，本批没做）。
//
// 🔴 重投影的**原点 = 样本点，不是半 texel 中心**（`nrdHalfSampleUv` + `nrdHalfTexelAt`；
// 2026-11-14 修掉的一处 0.5 全像素错位，口径与判据 → `rtgi_nrd_shape.slang`）。这一格错位
// 静态读不出来（mv=0 时两种写法逐位相同），所以它既不动静态读数也不动三枚锚。
//
// ## 🔴 这是**最小** RELAX-like temporal，不是标准 NRD，也不是标准 RELAX
//
// 下面每一条都是**今天已知没接**的东西，逐条写清"缺什么、症状是什么"，别把它们读成实现细节：
//
//   · **真 confidence 已接（P3，2026-11-18，**只在分通道档**）**：pack 在分通道档往 guides0 `.z`
//     写的是 `nrdHistoryConfidence` 的真值（纯几何：历史那一格的线性视深 vs 上一帧相机的预测 +
//     法向点积），门关/外部档仍是常数 1.0。M2 的 alpha 仍然**不乘** confidence（`alpha = 1/A`
//     这条一字未动，乘进 alpha 是被源树锚点禁掉的形态）；confidence 今天唯一的消费者是
//     **慢历史帽子的加成**（`slowCap = slowHistory + confidenceExtra · conf`，见「P3」那节）。
//   · **上一帧法向未接**：`nPrev` 取的是**当前帧** guides1 在 `prevPx` 处的法向，不是上一帧的法向。
//     标准做法要一张历史法向图（或从历史深度图重建）。本刀这条只用来**防重投影落到明显不同的
//     表面上**（同一条边的两侧、前后两个面），它**挡不住**"表面自己转过去了但位置没变"。
//     ⚠ pack 那边算 confidence 用的 `nPrev` 是同一条边界（本帧 gbuffer 在 `prevPx` 的法向），
//     两边共享这张"还没有的图"，将来接历史法向要**一起**换，不许只换一侧。
//   · **mvZ 已接（P3，同上）**：`g_motion.z` 现在是 `prevViewProj` 给的预测量，**分通道档的
//     diffuse 那一路**的深度判据吃的就是它；spec 那一路与门关档**都不读**它（spec 走"跨帧同
//     屏幕格"的线性视差检验，因为镜面反射视角相关 —— 见下面「P3」那节的三条判据）。
//   · **历史的界已接，来源换过两次**（2026-11-14 B 刀 = 本帧空间邻域盒 → 2026-11-15 M2 =
//     快历史的邻域统计）。为什么换、换掉的是哪条病，见下面「M2」那一节（那里也记着 A/A′ 两刀
//     拿矩方差去划界**两次都退掉**的账）。
//   · **pre-blur 裁决过不接**（M5）：ReSTIR 的时空复用本身就是一遍 pre-blur
//     （`docs/denoiser_mechanism_spec.md` §4.1）。火点靠 M1 的递归 + M2 的快历史裁剪处理。
//   · **颜色校正（history color correction）未接**：快历史的均值 μ_f 与 `cur` 的偏差没有拿去做
//     "把整段历史搬一格"的补偿，所以 M2 只回答"快历史能不能当慢历史的界"这一件事。
//
// ## 已接（M2，2026-11-15 全机制批次）：双速历史 + clamp-to-fast
//
// ### 这一节替换掉的是什么
//
// B 刀（2026-11-14）在混历史之前把重投影回来的那一格钳进**本帧** 5×5 邻域的 YCoCg 包围盒。
// `docs/denoiser_mechanism_spec.md` §1.3 判它是**设计性**错的：界取自"邻居现在长什么样" ⟹
// 每帧把历史拽向邻域 ⟹ 邻居的色度互相耦合 ⟹ **成片低频色块**，而那正是本链的主指标量的东西。
// M2 把界的**来源**换掉：慢历史向**快历史**（同一次重投影、同一个本帧输入、但只记 6 帧的一条
// 短窗线性累积）在 3×3 邻域里的 μ ± γσ 裁剪。快历史是**时域累积过**的，它的邻域散布量的是
// "信号自己在动"而不是单帧噪声 ⟹ "盒宽由噪声自己定"这条病根从结构上消失。
//
// ### 为什么快历史是必需的（而不是给慢历史找个更聪明的界）
//
// 慢历史的帽子从 10 帧放到 32 帧换的是等效支撑（噪声与色块一起降），代价是**滞后**——这不是
// 猜测，是 §6.1.0.14 量到的：光有 M1 递归时 `lag/signal` 湿面 +9.0%、门洞 +26.9%。快历史就是
// 那条"最近的真相"：它只记 6 帧 ⟹ 它先动；慢历史不许离它超过 γσ ⟹ 慢历史拖过头就被拽回来。
// **鬼影与滞后由这条界管，不再由 alpha 管**——这正是 M2 敢把稳态 alpha 从 0.1 放到 1/32 的理由。
// 🔴 上面那句的自信心已被 **M2b（2026-11-16）实测推翻**：帽子 32 那一档的滞后**没有**被这条界
//   拽回来（推拉 lag/signal 湿面 +31%、门洞 +73%，比只上 M1 时更差），而噪声余量大到离谱
//   （块 std p99 只剩 HEAD 的 0.12×）——三列一起说明**帽子过长**：噪声压过头，代价（细节 +
//   滞后）全付了。所以帽子收回 **12**。钳位照旧留着（它管鬼影方向的离群历史，与帽子长度是两件
//   事），但**不再声称**它能治相机运动的滞后：推拉时快慢两条历史吃同一次重投影、同一组判据
//   ⟹ 一起滞后 ⟹ 界无从分辨「滞后」与「运动」。
//
// ### 线性累积（`alpha = 1/(1+A)`）与第六刀那条 `max(alphaBase, 1/n)` 的区别
//
// 第六刀的稳态 alpha 被 confidence 钳位钉在 0.1（≈ 等效 10 帧窗口），爬坡只在前 10 帧有效。
// M2 之后 `A` = **存进历史的那一格里已经混了几帧**（含本帧，天空/无效格 = 0），
// `alpha = 1/A` ⟹ 慢历史稳态 = **1/12**（M2b；此前 1/32），快历史稳态 = **1/6**。
// ⚠ 1/12 **不是**二进制精确的 float（1/32 曾经是）：改档时别拿「两档逐位相等」当判据。
// 🔴 这是一次**真**的稳态改动（0.1 → 1/32 → M2b 的 1/12），所以 M2 的读数同时动了"混多少"与"混进来的是谁"
//    两件事。这是**授权**的复合（`§4.1`：双速 + 裁剪 + 线性权重是同一条机制的三半，拆开来测
//    任何一半都读不出它想治的那个症状），不是"顺手多改一个自由度"。
//
// ### 四条红线（每条各有一个源树锚点，`tests/test_restir_gi.cppm`）
//
// 🔴 **① 二阶矩那条不许跟着钳**（M2 换了界的来源，这条理由一个字没变）：`var = m2 − m1²` 会被
//    自己钳小，p99 的读数就掺两件事（A 刀那条红线；第三刀起两条矩共用递推也是这一条）。
// 🔴 **② 矩的 alpha 跟慢历史同一个**：两条矩不同口径 = §6.1.0.5 那笔账（白墙逐像素 p99
//    0.789→1.598）。**快历史不参与矩的递推**——它是颜色的一条支线，多接一条就多一处"两张图
//    说的不是同一件事"。
// 🔴 **③ 慢历史与快历史的来源不同，而且是刻意的**：慢历史 = à-trous 第 0 轮的输出（M1 递归），
//    快历史 = temporal 自己的输出（**没**经过任何空间滤波）。界必须来自"最近的原样估计"：
//    拿滤过的估计去当界，等于把模糊本身当"信号在变"，界会永远不响（= 退化成没接 M2）。
// 🔴 **④ 快历史的计数住在它自己的 `.a` 里**（`rtgi_nrd_fast` / `rtgi_nrd_hist_fast`）：那张图
//    跨帧之后唯一的读者就是本 pass，`.a` 没有第二个消费者，所以**不必**像慢历史那样把 `.a`
//    留给 viewZ（慢历史的 `.a` = viewZ 是 M1 那条跨环通道契约，别照抄到快历史上来）。
//    反过来，正因为"这一格有没有快历史"这件事只能从那张图自己读，`A_f = 0` 就是天空/无效格的
//    编码，而 3×3 统计的**有效位**吃的正是它——一格两处用途，改任何一处都要连另一处一起改。
//
// ## 已接（2026-11-19 噪点批）：**交付臂**的历史取格 = 2×2 双线性 + **支撑折减 α**
//
// ### 这一刀回答的问题（诊断来自用户机位的实测，不是猜想）
//
// yaw 旋转时每帧的屏幕位移约 **1–2 个半分辨率纹素**，而本 pass 的历史取格是 `nrdHalfTexelAt`
// （floor 单格最近邻）：量化落格 `prevPx` 的**代表点**与当前点在世界里最多差**一整格**，而
// `dot(nCur, nPrev)`（`nPrev` = 当前帧 guides1 在 `prevPx` 的法向）在鹅卵石法线贴图/灌木碎叶上
// 中位只有 **0.35 / 0.55**，判据阈值 0.9 ⟹ **频繁判死** ⟹ `historyLen` 每帧回到 1 ⟹ 本帧 4-spp
// 裸噪声全露（实测 yaw 下历史长度中位 = 8，静止饱和档 = 12）。也就是"一格都没混进来"。
//
// ### 为什么是双线性 + 折减，而不是"把阈值放宽"
//
// 放宽 `kNrdNormalThreshold` 是拿**接受率**换**取格误差**：跨面的历史会被接受进来（拖影），而
// 那正是 0.9 这个档守的东西。本刀不动任何阈值，只把"取哪一格"从**一个代表点**换成**样本点周围
// 的四格插值**（误差被摊开而不是消失），再按"四格里有多少格真能用"给信任打折。两条各治半边：
//   · 取格：`nrdBilinearTaps`（`rtgi_nrd_shape.slang`，对齐契约 `t = s − 0.5/D` 写在那一节）；
//   · 信任：`nrdSupportFoldedAlpha` = `alpha · Σw`，α = `1/historyLen` **一字未改**。
//
// 🔴 **`Σw` 只准折减 α，不准把历史值放大回满权重**（`docs/denoiser_mechanism_spec.md` §4.6 =
//    本刀的药方，也是 M4 那把刀的验尸报告）：M4 当年判死的根因是主档用 `1/Σw` 把幸存邻格放大成
//    满权重 ⟹ "支撑不足"被归一化读成"这就是我的历史" ⟹ lag 湿面 +14.4% / 门洞 +15.9%。本刀
//    走的是同一条处方的合法那支：**值**取幸存格的加权平均（`Σ w·h/Σw`，无偏），**信任**按支撑
//    打折（`alphaEff = alpha·Σw`）。把它们并成一个除法 = M4 原地复活，而画面上只表现为"拖一点"。
// 🔴 **只改交付臂**（`splitTail != 0` 一条完整路径，门关/legacy 那条从取格到 lerp **逐字保留**）：
//    与 `rtgi_wet_spec_filter.comp.slang` 文件头那条实测教训同一条纪律 —— 同一条路径上插门会让
//    门关档差出若干 ULP 而截图锚读不出来。门关 `93be0118` / legacy `7dc038e7` 两枚逐位锚的前提
//    就是**这一道分叉在取格之前**（变异 M4：把门拆掉 ⟹ 门关锚当场红）。
// 🔴 **clamp-to-fast 的 3×3 盒中心仍 = `prevPx`（floor 单格）**，不跟着双线性化：界是"上一帧快
//    历史在**那一块**的邻域统计"，取加权中心会把它再平滑一次（界变窄 = 慢历史被钉死，与半径 0
//    同一族病）；钳位仍在 lerp **之前**、二阶矩仍不吃钳（红线 ①③ 逐字保持）。
// ⚠ 真**历史法向**仍未接（本批只把"取格"变准，`nPrev` 仍是**当前帧**在 tap 格的法向）：
//    它挡不住"表面自己转过去了"，只挡"落点跑到另一个面上"。缺的那张图与 pack 的 confidence
//    共享，接的时候要**一起**换（上面那条 🔴「上一帧法向未接」一字未改，本刀不谎称已还）。
// ⚠ 帧数计数**不插值**（取权重最大的有效 tap 的计数）：`historyLen` 是"这一格混了几帧"的整数
//    语义，插值出来的 8.4 帧既进不了 fp16 精确整数的老账（`g_outLen` 那条精度契约），也让
//    `alpha = 1/A` 与"帽"的比较变成浮点对浮点。计数与信任的分离正是本刀的设计：插值给**值**，
//    折减给**信任**，计数保持**格**的身份。
//
// ## 已接（P3，2026-11-18）：真 mvZ 的深度判据 + **置信度驱动**的慢历史帽（门 `rtgi.nrd_split_tail`）
//
// ### 这一节改的是什么、为什么是这两件
//
// P2b 之后自研分通道尾的读数是「清晰/不糊、无斑块、无闪烁，静态噪点比 N0/NRD 略高」。M2b 已经量过
// **全局**把慢帽从 12 放到 32 的后果：块 std p99 只剩 0.12×（噪声余量根本没用完）、DCR −15%
// （纹理被抹平）、推拉 lag 湿面 +31% / 门洞 +73% ⟹ **全局抬帽这条已判死**（`runtime_config.cppm`
// 里 `slowHistory` 那条注释记的就是这笔账）。本刀要的是**逐像素**决定"这一格的历史能复用多少"，
// 所以两件事缺一不可：
//
//  ① **深度判据按档按路分三条**（分通道档 diffuse 换成 mvZ 预测；spec 只换测度不换形状）。
//     旧式（门关/外部档，**逐字保留**）`|prevZ − curZAtPrev| ≤ 0.1·max(curZAtPrev, eps)` 是
//     "上一帧那格的深度 vs **本帧**在同一屏幕格上的深度"——相机一动，同一个屏幕格说的就是两个
//     表面，这条判据**把相机自运动的正常视差当成遮挡**（这正是运动档 lag 的来源之一）。
//     新式（分通道档 diffuse）吃 pack 的真 mvZ：`prevViewZExpected = viewZCur + mvZ`（= 上一帧
//     相机看**本帧这个点**的深度），判的是"历史那一格的深度 vs 它**该**有的深度"，与相机怎么动无关。
//     🔴 mvZ 的来源必须是 `prevViewProj`（`rtgi_nrd_pack` 那一侧），**不是** `h.a − curZ`：
//     后者用历史去判历史 = 循环定义，任何"历史错了"的形态都被它自己抹平。
//     🔴 **spec 那一路不走新式**，走"①的形状 + 线性测度"（`prevZ` vs 本帧线性视深在 `prevPx`
//     那一格）。依据是**物理口径不是保守**：Lambertian 的 `diffuseDemod` = Λ·L **视角无关**
//     ⟹ 重投影对了历史就是同一个量，跨视角复用是对的；GGX 的 `specularDemod` **随 V 变**
//     ⟹ 同一个表面点的镜面反射本来就该随视角变，历史是"另一个视角的反射"，mvZ 预测把它接受
//     下来 = 把旧反射留在新视角上（湿润石面的白高光会拖）。P2b 之前那条"正常视差被读成遮挡"
//     的判据，在 spec 这一路上恰好在替我们拒掉这部分。
//     ⚠ 换测度是**必须**的而不是顺手：分通道档的历史 `.a` 已经是线性视深，再与欧氏 `curZAtPrev`
//       相减 = 两条测度互比（见下面「历史 `.a` 的测度按档分开」）。
//     ⚠ 这**不等于**"spec 的拖影被判据解决了"：spec 的拖影风险主要由 `confidence_extra_spec`
//       的默认 **0**（帽子仍是 slow_history）守着。若测量显示 spec 那条判据在 truck 下仍保住
//       历史（平地视差小），那是**已知残留**，别反过来去放宽 diffuse 那条。
//  ② **慢历史帽子加一项置信度加成**：`slowCap = push.slowHistory + push.confidenceExtra · conf`。
//     conf 是 pack 交的**几何**置信度（`nrdHistoryConfidence`，不读辐射）。`extra = 0` 时这一项
//     逐位为 0 ⟹ 帽 == `push.slowHistory`，与 P2b 逐字同（这一条就是本刀的**逐位判据**）。
//
// 🔴 **不改 alpha 的式子**：`alpha = 1/historyLen` 一个字没动（本文件那条红线），`max(alphaBase, …)`
//   与常数 0.1 那一族**不许回来**（源树锚点钉着）。本刀改的是**帽**——historyLen 的上界，
//   不是混进来的比例本身。为什么帽而不是 alpha：M2 之后"混多少"与"记了几帧"是同一个数
//   （`alpha = 1/A`），所以只有从**上界**这一侧改，才不会把 confidence 同时乘进两处。
// 🔴 **快历史帽子不动**（恒 `push.fastHistory`）：快历史是慢历史裁剪的**界来源**（红线 ③），
//   让它跟着置信度变长 = 界与被约束的那条历史共用一个自由度，"界管不住滞后"那条病会换个形态回来。
//
// ### 历史 `.a` 的**测度按档分开**（读这张图之前必须知道的事）
//
//   · **门关档 / 外部臂** = 欧氏 `length(P − eye)`（pack 的 guides0 `.x`）。这条**冻结**：
//     门关逐位锚 `93be0118` 与旧那批读数吃的都是它，本刀一个字不动（"清理成一种测度"= 锚红）。
//   · **分通道档** = **线性视深**（pack 写进 `rtgi_nrd_viewz`、本 pass 原样写进 `g_out .a`，
//     与 NRD 的 `IN_VIEWZ` 同测度）。mvZ 也是线性口径，两者相减才有意义。
//
// 结构门（`nrd_split_tail`）不会在运行中切换，图在启动时按档建好 ⟹ **不存在**"同一张图里两种
// 测度混在一起"的帧；但**换代**（resize / 相机跳切）那一帧历史作废 ⟹ 也不会跨档读到旧测度。
// 🔴 别把这段读成"一张图有两种语义所以随便读"：判据是**档**，跨档读只在"图没换代"时才有内容，
// 而那正是上面那条作废判据保证不会发生的。（源树锚点 = 两档各自的深度式各钉一次，见
// `tests/test_restir_gi.cppm` 的「P3 真 mvZ 与历史置信度源树契约」④。）
//
// ## 已接（M1，2026-11-15 第一刀）：递归历史 = 颜色历史读**上一帧 à-trous 第 0 轮的输出**
//
// 它落在**接线**上、不落在这份文件的算式上：本 pass 读的三枚通道一格没动（`g_history` 仍是
// 「上一帧的颜色 + `.a` 的 viewZ」、`g_history2` 仍是未滤波那条 `accum2` 的历史、`g_historyLen`
// 不变），换掉的是 `rtgi_nrd_hist` 那张图**由谁写**：帧末 `rtgi_nrd_commit` 的源从
// `rtgi_nrd_accum` 换成 à-trous 第 0 轮的输出（`rtgi_atrous_a`，"哪一轮"的单一真相源 =
// `render_graph.cppm::kRtgiNrdRecursionRound`）。
//
// **为什么它能与 M2 拼成一条机制**：空间滤波的结果进了历史 ⟹ 等效空间支撑随帧数累积 ⟹ 同样的
// 降噪量不必每帧重新付一遍空间足迹。第一刀单独跑时这条收益是**真**的（湿面块 std p99 在 256 帧
// 0.769→0.193 = 0.25×、火点 p99.9 0.30×），但它把跷跷板从"每帧空间核 vs 噪声"挪到了
// "跨帧支撑 vs 滞后 + 中频细节"（`lag/signal` 湿面 +9.0%、门洞 +26.9%，DCR −9.9%
// → `docs/nrd_shape_plan.md` §6.1.0.14）。**M2 的那条快历史界就是去治这两列的**，所以本批把
// 两件一起落（§4.1 的授权），而不是再单独跑一遍 M1。
// ⚠ 上面那句"本刀保持核不变"只对第一刀那一轮成立；本批 M2 在同一次改动里删掉了旧盒，
//   所以"读数只能归因到历史换了来源"这句话**已经不再适用**——归因靠的是消融表，不是靠隔离。
//
// 🔴 **矩历史不许跟着滤**：`g_history2` 仍读未滤波的 `accum2`（SVGF 的矩历史 = 未滤波积分矩）。
// 跟着滤的后果不是猜测而是重复踩坑：§1.2 记着「σ² = m2 − m1² 在相关输入上系统性失真」+ 第三刀
// 那条「`var = m2 − m1²` 两条矩口径不一致 ⟹ 白墙 p99 0.789→1.598」——把 m2 换成"滤过一遍再进
// 历史"就是再换一次口径。判据 = 源树锚「nrd 自研尾递归历史源树契约」④。
//
// 🔴 与本刀**同一条改动**里必须一起成立的一件事：第 0 轮输出的 `.a` 要透传 viewZ（见上面
// 「输出格式」那节）。少了它，本刀在画面上的表现不是"稍差"而是**完全没接历史**（实测块 std
// max 6.36 → 60.7，§6.1.0.14 的变异 M4）——而 M2 之后这条更毒：快历史的界用的是它自己那张图，
// 慢历史被判死时快历史还活着，画面会"有点降噪但完全不收敛"，比原来更难认。
//
// ## 数据产品：一阶矩 + 二阶矩 + 两条帧数计数，**四条**输出（第三刀起两矩、第六刀起慢历史
// 帧数、M2 起快历史那条支线）
//
// 🔴 本文件**永远不许出现 π**：输入 radiance 是 pack 交出来的入射 L，输出还是同一个量、同一个
// 单位。时域混合是**线性**运算，乘不乘 π 与它无关，但换算只能住一处（`rtgi_units.slang` 是 π 的
// 唯一出处、`rtgi_nrd_shape.slang::nrdToOutgoing` 是 demodulate 的唯一落点）。
//
// 第三刀起本 pass **同时累积二阶矩**（`g_moments` = 本帧 `rtgi_fixed2`、`g_history2` = 上一帧的
// `rtgi_nrd_accum2`、`g_out2` = `rtgi_nrd_accum2`）。存在理由不是"顺手做全"，而是一条实测读数：
// 第二刀只累积 m1 之后，用户机位 64 帧 burst 的低频 W8 从 0.726→0.260（变好），但白墙逐像素
// p99 从 0.789→**1.598**（变差）。à-trous 的方差项吃的是 `var = max(0, m2 − m1²)`
// （`rtgi_atrous.comp.slang`），m1 是**时域平滑过**的、m2 是**瞬时**的，两者不同口径 ⟹ 那个差
// 里混进了「本帧 L 相对其时域均值的偏离」这一项，白墙这种大面积低频面上就被系统性放大。
// 本刀把 m2 走**同一条 EMA、同一个 alpha、同一组 disocclusion 判据**，让两条矩同口径。
//
// 🔴 **不许**给 m2 单独立一个 alpha 或一条判据：那样「m1 混了多少帧」与「m2 混了多少帧」变成
// 两个独立自由度，p99 的读数就说不清是哪一条改的（本仓反复踩的"按下葫芦浮起瓢"）。两条矩共用
// 同一个 `if (mvOk && depthOk && normalOk)` 块与同一个 `alpha` 是本文件的**契约**，不是巧合。
//
// 🔴 **两条矩各自的精度档（这一条改过两次，写清楚）**：本 pass 的两条输出**与自己的源同档**——
// `g_out`（accum）= `kRtgiSignalFormat`（rgba16_sfloat），源是 pack 的 radiance（L 本身，fp16 够）；
// `g_out2`（accum2）= `kRtgiMomentFormat`（rgba32_sfloat），源是 `rtgi_fixed2`（**L²+var**）。
// 二阶矩**必须**是 fp32：本场景天空 L~400 ⟹ L² ≈ 1.6e5，而 fp16 上限是 65504 ⟹ 存 fp16 会直接
// 溢出成 inf（`docs/nrd_shape_plan.md` §1 记的「RELAX 内部 FP16 二阶矩，HDR 天空 L~400 有溢出
// 风险」就是同一条）。第三刀第一版曾按 rgba16f 存 accum2（理由是"与 nrd 尾其余各张同格式"），
// 复测 p99 前改回 rgba32f —— 否则 p99 的差里同时掺着「m2 是否累积」与「fp16 是否溢出」两件事，
// 读数无法归因。**格式住在图侧附件表里，本文件不声明它**（shader 两侧都是 `float4`，
// 精度由宿主图的 format 决定），所以这一条对本文件**没有**可钉的判据，只有可读的口径。
//
// ## 输出格式 = 历史图格式（ping-pong 同一张规格）
//
// 主输出 `g_out`（`rtgi_nrd_accum`）：
//   `.rgb` = 本帧混完的累积 L；`.a` = **本帧 viewZ**（不是 hitDist、不是 confidence、不是 alpha）。
// `.a` 存 viewZ 是为了让深度判据那句 `prevZ = g_history[prevPx].a` 成立——**这是本 pass 自己和自己
// 约定的通道**，别把这张图当 radiance 图喂给任何按 `.w` 读 hitDist 的消费者（那是 pack 的 radiance，
// 另一张）。
// 🔴 **但 `.a` 的消费者今天已经不在本 pass 的输出上了**：递归那一刀（2026-11-15）之后，
// 下一帧的 `g_history` = 上一帧 **à-trous 第 0 轮的输出**（`rtgi_atrous_a` 经帧末那条
// `rtgi_nrd_commit` 存档），不再是上一帧的 `g_out`。所以那条约定**跨到了 à-trous 那一环**：
// 第 0 轮必须把中心格的 viewZ（它自己的 `g_m1.a`，正是本 pass 写进去的数）透传进它输出的 `.a`，
// 否则深度判据读到一个常数、每帧都把历史判死。判据与口径 → `rtgi_atrous.comp.slang`
// 文件头「递归历史」那节 + 源树锚「nrd 自研尾递归历史源树契约」。
// 本 pass 自己的这张输出仍然每帧带 viewZ：第 0 轮的 `g_m1` 读的就是它。
// 第二输出 `g_out2`（`rtgi_nrd_accum2`）：**沿用 `rtgi_fixed2` 的通道约定**，`.rgb` = 逐通道的
// `L² + var`、`.a` = 0（写者 `restir_resolve` 就写 0，本 pass 的 lerp 两边都是 0 所以仍是 0）。
// 🔴 本 pass **不**把 viewZ 塞进 `g_out2.a`：那张图的历史只服务方差项，塞进去会让"这一格到底是
// 什么量"在两张图之间不一致，而 à-trous 是逐通道读 `.rgb` 的，多一个语义就多一处可错。
// 第三输出 `g_outLen`（`rtgi_nrd_len`，第六刀起；M2 改了它的**上限与语义**）：**只用 `.r`** =
// 本格历史里**已经混了几帧**（含本帧；慢历史 1..12，M2 曾 1..32），`.gba` 写 0。
// 它是本 pass 自己和自己的
// 第二个 ping-pong（`g_historyLen` = 上一帧的它），**没有任何图外的消费者**——à-trous /
// upsample / commit 之外的 pass 都不该读它。
// ⚠ 天空/无效像素写 **0** 而不是 1：那格连"这个像素的 GI"这个量都没有，写 1 会让下一帧把它当成
//   一格"有一帧历史"的活像素（虽然深度判据 `prevZ > 0` 也会拒掉它，但两个通道说反话本身就是债）。
//   0 存进 rgba16f 精确，`n ≤ 12` 的整数也**逐个精确**（fp16 能精确表示 2048 以内的全部整数），
//   所以这张图不需要 moment 档。⚠ M2 之前它的上限是 10、alpha 是 `max(0.1, 1/n)`，两者在稳态
//   恰好相等；M2 之后 alpha 就是 `1/n`，上限 12（M2b，曾 32）⟹ 稳态 alpha = 1/12（**这是改了稳态的**，
//   理由与代价见上面「M2」那节）。
// 第四输出 `g_outFast`（`rtgi_nrd_fast`，M2）：**`.rgb` = 快历史 C_f**（本帧混完的短窗累积 L）、
// **`.a` = 快历史的帧数 `A_f`**（1..6）。这张图是 M2 新加的一条**独立**历史：
//   · 它的**来源** = 本 pass 自己的输出（**不**经过 à-trous，与慢历史相反——见文件头红线 ③）；
//   · 它的**用途**有两个，都在本 pass 内：① 下一帧慢历史裁剪的界（3×3 邻域的 μ±γσ），
//     ② 下一帧它自己的递推；除本 pass 外没有任何读者（`rtgi_nrd_hist_fast` 的写者是帧末
//     `rtgi_nrd_commit_fast` 那条 blit）；
//   · 它的 `.a` **不是** viewZ（慢历史那个 `.a` 才是，那是 M1 的跨环通道契约）。帧数与颜色住在
//     同一张图的两侧通道、由同一条 `lerp`/同一次 commit 一起跨帧 ⟹ 不会出现"颜色新一帧、
//     计数旧一帧"的错位；这也让"这一格有没有快历史"能由这张图**自己**回答（`A_f = 0`），
//     不必拿本帧的可见性去判上一帧的格子（那是 §1.3 判死旧盒的那条路）。
//   · 精度：`A_f ≤ 6` 在 rgba16f 里逐个整数精确 ⟹ 与 `g_outLen` 同一条"不需要 moment 档"的理由。
//
// ## 绑定面（本 pass 不 import scene，0..13 全自由）
//
//   0 = radiance（pack 的半分辨率输出，`.rgb` = 入射 L）
//   1 = guides0（pack；`.x` = viewZ、`.y` = roughness、`.z` = confidence、`.w` = valid）
//   2 = guides1（pack；`.xyz` = 世界法向）
//   3 = motion（pack；`.xy` = UV 位移、`.w` = 有效位）
//   4 = history（**上一帧 à-trous 第 0 轮的输出**，半分辨率；`.rgb` = 已滤过一轮的颜色、
//       `.a` = 那一格的本帧 viewZ（由第 0 轮从 accum 透传）。递归历史那一刀（2026-11-15，
//       `docs/denoiser_mechanism_spec.md` §2）改的是**这张图从哪来**，本 pass 的读法一字未动：
//       `.a` 仍是 viewZ ⟹ 下面那两条 disocclusion 判据吃的数与换源之前逐位同）
//   5 = `RWTexture2D<float4>` 输出（半分辨率，格式见上一节）
//   6 = moments（**本帧**二阶矩 = `rtgi_fixed2`，`.rgb` = L²+var）
//   7 = history2（上一帧的 `g_out2`，半分辨率；🔴 **未滤波**那条照旧——矩历史不是递归的对象，
//       SVGF 的矩历史就是未滤波的积分矩，机制规格 §2 明写不动）
//   8 = `RWTexture2D<float4>` 输出二阶矩（`rtgi_nrd_accum2`）
//   9 = historyLen（上一帧的 `g_outLen`，`.r` = 上一帧的帧数；第六刀）
//   10 = `RWTexture2D<float4>` 输出历史长度（`rtgi_nrd_len`，`.r` = 本帧的帧数；第六刀）
//   11 = historyFast（上一帧的 `g_outFast`，半分辨率；`.rgb` = 快历史 C_f、`.a` = 它的帧数 A_f；
//        M2 新增。**它同时是慢历史裁剪的界来源**）
//   12 = `RWTexture2D<float4>` 输出快历史（`rtgi_nrd_fast`；M2 新增）
//   13 = viewZ（P3；pack 交的**本帧线性视深**，半分辨率，附件 `rtgi_nrd_viewz`）。
//        🔴 **只在分通道档读**：本 pass 不 import scene（不重建世界点），而分通道档的两条深度
//        判据都要"本帧这一族测度下的视深"——只能由 pack 换算好交过来。读**两处**：
//        `px`（写进 `g_out .a` 的历史载荷 + diffuse 那条 mvZ 式的一侧）与 `prevPx`
//        （spec 那条"跨帧同屏幕格"的式子的一侧）。门关/外部档这一枚描述符由节点体
//        **别名**到 `g_guides0` 的采样槽并一次都不读（与 `g_out3` / pack binding 10/11 同一手法）。
//        为什么不用 guides0 `.x`：那是**欧氏** `length(P − eye)`，与 mvZ（线性口径）相减没有意义，
//        而分通道档的历史 `.a` 已经是线性（见「历史 `.a` 的测度按档分开」那节）。
//
// 🔴 6/7/8 三枚**必须与 0/4/5 走同一条 if**（同一个 prevPx、同一组判据、同一个 alpha）；
//    9/10 与 11/12 四枚也走同一条 if——`A` 与 `alpha` 是**同一个判据算出来的同一个量**，把 9 或 11
//    的读取挪到那条 if 之外（哪怕只是"提前读好备用"）就会让"历史拒了但帧数还在涨"成为可写出的
//    形态，症状是去遮挡处仍然重信历史（拖影），而没有任何一条断言会红。
// 🔴 **11 不许与 4 互换**（快历史喂慢历史的递推、或慢历史去当界）：两边一个滤过一个没过
//    （文件头红线 ③），换上去画面照动、VVL 照静默，只有滞后与色块两列读数会同时漂。
// 少接一张的失效形态与 restir 那族逐字相同：那条通道指到别的图的 storage 槽，画面照动、
// compile 照过、VVL 照静默。
//
// 🔴 本 pass **不 import scene**：它不重建世界点（viewZ 由 pack 算好交过来），也不读上一帧矩阵
// （重投影吃的是 pack 已经换算成 UV 的位移）。少一份 import = 少一份绑定面：SPV 里没有
// sceneHeader(22)，节点体的 mapping 表就少一条，而"多映射一条没声明的描述符"是 VVL 会响的那类错。
//
// ## 确定性（这一条与同链其余 pass **不同**，写清楚）
//
// 本 pass **有跨帧状态**（history），所以它不像 pack / à-trous 那样"同输入逐位同"：同一份场景
// 跑两遍只有在"历史也逐位相同"时才逐位相同。⟹ 它的验收判据不是逐位锚，而是**统计读数**
// （时域方差、边缘保持、拖影长度）；门关（不在图里）时出厂锚仍逐位不变，那条保证来自
// 「门关 = 装饰器不插这条 pass」的结构性旁路，不来自本文件。

// 邻域一/二阶矩 + μ±γσ 裁剪的**算式**（`nrdChanStats*` 三条）+ YCoCg 正反变换与半分辨率对齐
// 口径的唯一出处。**零绑定**：这个 import 不给本 pass 添任何描述符（`rtgi_nrd_shape.slang`
// 里没有纹理/缓冲区声明），所以绑定面那张表不因它变长（`test_compute_bindings` 盯的是 0..13
// 那 14 条自己声明的）。
import rtgi_nrd_shape;

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 9 个 4B 槽、零 padding、36B；尺寸契约单一落点 = `rgl_reflect_compute_push` 生成物
/// （理由逐字同 `rtgi_trace.comp.slang` 那段，不在 shader 里手写 assert）。
/// 🔴 末三格（两条帽子 + γ）**不是本文件发明的字段**：它们是 `configs/runtime.lua` 的
///    `rtgi.denoise` 块（`slow_history` / `fast_history` / `clip_gamma`）经
///    `RuntimeConfig::rtgiDenoise` → `RtgiNrdTemporal::record` 填进来的，出厂值 12 / 6 / 2
///    与搬进配置之前逐字相同。本文件因此**没有**这三枚常量的第二份（哲学第 1 条：单一份
///    来源不承重，访问路径必须消费它才算 —— 常量留在文件里 while push 也在场 = 两份真相）。
/// ⚠ 原来第 4 格是 `pad0`（保留位），本刀升成三条**数值字段**：那一格装不下的说法仍然成立
///    且只对它自己成立 —— 第六刀的 history length 是逐像素量，只能住纹理
///    （`g_historyLen`/`g_outLen`），push 是整趟 dispatch 共享的一份，一格装不下一张图。
struct RtgiNrdTemporalPush
{
    uint  halfW;         // 输出图宽 = dispatch 覆盖的像素宽（越界守卫、UV 归一化）
    uint  halfH;         // 输出图高
    uint  historyValid;  // 0 = 没有可用历史（首帧 / resize / 门刚开）：退化成"只写本帧"
    float slowHistory;   // 慢历史帧数帽 `A_s`（配置 `rtgi.denoise.slow_history`，出厂 12.0）
    float fastHistory;   // 快历史帧数帽 `A_f`（配置 `rtgi.denoise.fast_history`，出厂 6.0）
    float clipGamma;     // clamp-to-fast 的宽窄档 γ（配置 `rtgi.denoise.clip_gamma`，出厂 2.0）
    /// P2a（门 `rtgi.nrd_split_tail`）：1 = **本档 `g_moments` 装的是纯方差**，二阶矩要在这里现拼
    /// `m2 = m1² + var`；0 = `g_moments` 已是二阶矩（门关档的 `rtgi_fixed2`），本位**不参与任何
    /// 算式**（那一条 `else` 与本步之前逐字同）。
    /// 🔴 唯一决定点 = `render_graph.cppm::rtgiNrdMomentsName(splitTail, specPath)`（图侧那条输入边
    ///   与节点体领哪枚槽都吃它的返回值）。**读哪张图**与**怎么解释它**必须是同一个决定：只改一侧
    ///   的现场是"图边指方差图、算式按二阶矩减"（σ_l 直接失真，而画面照动、VVL 照静默）。
    /// 🔴 P2b 起本位对**两条路同值**，而两路吃的**不是同一张图**（diffuse = `rtgi_fixed_variance`
    ///   / spec = `rtgi_fixed_variance_spec`，两路都是"本路交付域的纯方差"）⟹ 本位只解释载荷，
    ///   不解释路径；路径由**接的附件名**决定，shader 里没有、也不该有第二枚路径旗标
    ///   （有一份 = 两路的解释可以分叉，而它们用的是同一个 SPV）。
    /// 追加在**末尾**：前六格一格不许动（逐位判据，见 `test_compute_push_layout`）。
    uint  splitTail;
    /// P3（门 `rtgi.nrd_split_tail`）：**慢历史帽子的置信度加成**（帧数）。
    /// `slowCap = push.slowHistory + 本值 · conf`（`conf` = pack 交的几何置信度，∈ [0,1]），
    /// `historyLen = min(上一帧那一格的帧数 + 1, slowCap)`。
    /// 🔴 逐实例取值：diffuse 那一路吃配置 `rtgi.denoise.confidence_extra`、specular 那一路吃
    ///   `confidence_extra_spec`（spec 有自己的 `hist_len_spec`，所以这一格**就是**"spec 自己的
    ///   alpha"）。两枚的落点唯一 = `RtgiNrdTemporal::record`，本文件不留第二份默认数。
    /// 出厂 **0.0** = `slowCap` 逐位等于 `push.slowHistory`（`x + 0.0 · f` 在 IEEE 下逐位是 `x`，
    /// 只要 `f` 有限；`conf` 由 `nrdConfidenceOrZero` 保证落在 [0,1]）⟹ 本刀机制在场而画面不改，
    /// 逐位锚与 P2b 相同；测量臂用配置副本改这一格。
    /// ⚠ **不是**"把 confidence 乘进 alpha"：alpha 仍是 `1/historyLen`。那条形态（A2 / 第六刀
    ///   的 `max(alphaBase, 1/n)`）被读数否决过并被源树锚点禁着。
    float confidenceExtra;
    /// P3（2026-11-18）：**本实例是哪一路**（0 = diffuse，1 = specular）。它只决定**深度判据用哪条
    /// 式子**（三分支里的第二/第三条），不参与 confidence、不参与帽子、不参与 alpha。
    /// 🔴 为什么 spec 要单独一条判据（**物理口径**，不是"更保守"）：
    ///   · **diffuse GI 视角无关**（Lambertian，`diffuseDemod` = Λ·L）⟹ 相机横移时只要重投影对，
    ///     历史说的就是同一个表面点的同一个量，用 mvZ 预测（`prevViewZExpected = viewZ + mvZ`）
    ///     接受它是**对的**，还省掉"正常视差被读成遮挡"那笔噪声；
    ///   · **specular 视角相关**（GGX，`specularDemod` 仍随 V 变）⟹ 同一个表面点的镜面反射**本来
    ///     就该随视角变**，历史是"另一个视角的反射"。mvZ 预测会把这段历史**接受**下来 = 把旧反射
    ///     留在新视角上（湿润石面的白高光会拖）。所以 spec 这一路**沿用跨帧同屏幕格的视差检验**
    ///     （旧式那条的形状），只是测度换成线性（历史 `.a` 在分通道档已是线性，不能再与欧氏
    ///     `curZAtPrev` 混着比）。
    /// ⚠ 这条不是"spec 的拖影全靠判据治"：spec 的 `confidence_extra_spec` 默认 **0** ⟹ 帽子仍是
    ///   `slow_history`，拖影风险主要由那枚默认值守；判据只保证"不额外把视角相关的历史放进来"。
    /// 🔴 本格与 `specPath` **成员 / 图侧 pass 名 / 领哪一族 `_spec` 图**四处同源
    ///   （`RtgiNrdTemporal` 的构造期那一个 bool）；`splitTail` 管载荷解释、本格管判据分支，
    ///   两者不是一件事（两路同一个 SPV，靠这两格分别解释"载荷"与"哪一路"）。
    uint  specPath;
};

[[vk::binding(0, 0)]] Texture2D<float4> g_radiance;
[[vk::binding(1, 0)]] Texture2D<float4> g_guides0;
[[vk::binding(2, 0)]] Texture2D<float4> g_guides1;
[[vk::binding(3, 0)]] Texture2D<float4> g_motion;
[[vk::binding(4, 0)]] Texture2D<float4> g_history;
[[vk::binding(5, 0)]] RWTexture2D<float4> g_out;
// ── 第三刀新增：二阶矩那一条（6/7/8 与 0/4/5 一一对应，走同一条 if）──
[[vk::binding(6, 0)]] Texture2D<float4> g_moments;    // 门关 = `rtgi_fixed2`（.rgb = O²+var）；
    // 分通道档 = **本路**的方差图（.rgb = 本路交付域的 var）：diffuse 路 = `rtgi_fixed_variance`、
    // spec 路 = `rtgi_fixed_variance_spec`（P2b 起两路各一张，选哪张 = `rtgiNrdMomentsName`）
[[vk::binding(7, 0)]] Texture2D<float4> g_history2;   // 上一帧的 g_out2
[[vk::binding(8, 0)]] RWTexture2D<float4> g_out2;     // rtgi_nrd_accum2
// ── 第六刀新增：逐像素 history length 那一条（9/10 与 4/5 走同一条 if，见文件头绑定面那节）──
[[vk::binding(9, 0)]] Texture2D<float4> g_historyLen;  // 上一帧的 g_outLen（.r = 上一帧的帧数）
[[vk::binding(10, 0)]] RWTexture2D<float4> g_outLen;   // rtgi_nrd_len（.r = 本帧的帧数）
// ── M2 新增：快历史那一条（11/12 与 4/5 走同一条 if、同一组判据；`.a` = 它的帧数）──
[[vk::binding(11, 0)]] Texture2D<float4> g_historyFast;  // 上一帧的 g_outFast（.rgb=C_f、.a=A_f）
[[vk::binding(12, 0)]] RWTexture2D<float4> g_outFast;    // rtgi_nrd_fast
// ── P3 新增：本帧线性视深（分通道档专用；门关/外部档由节点体别名到 guides0 的采样槽）──
[[vk::binding(13, 0)]] Texture2D<float4> g_viewZ;       // rtgi_nrd_viewz（pack 写的 `.x`）

[[vk::push_constant]] RtgiNrdTemporalPush push;

// ── M2：两条历史的**帽子**（帧数上限）+ 裁剪的**宽窄档** γ —— 三枚都在 push 里，本文件零常数 ──
// `alpha` 不是常数而是 `1/帧数`（线性累积），所以"混多少"完全由这两顶帽子决定：
//   · 慢历史 `A_s ≤ push.slowHistory` ⟹ 稳态 alpha = 1/A_s；
//   · 快历史 `A_f ≤ push.fastHistory` ⟹ 稳态 alpha_f = 1/A_f。
// 🔴 **为什么这三枚数不住在本文件**（2026-11-17 本刀）：它们是这个尾上仅有的、可以脱离图拓扑
//   单独商量的数值（核形状 / 轮数 / step 序列 / 绑定布局是**结构**，改它们要连附件表与判据一起
//   动，不是旋钮）。留在 shader 里 = 每次扫档都要 `just reflect` + 重编译；搬进
//   `configs/runtime.lua` 的 `rtgi.denoise` 块之后 = 改一个键 + 重启。默认值与搬之前逐字相同
//   （12 / 6 / 2 ⟹ 三枚门关逐位锚不动，这条是硬验收）。
// 🔴 **取为什么是这个档**（M2b 把 32 收回 12 的三条读数、γ 先取 2 的理由、以及"界管不了相机
//   运动滞后"那条已被实测推翻的自信心）的唯一叙述处 = `rgl/base/runtime_config.cppm` 里
//   `RtgiDenoiseTuning` 那三枚字段的注释。这里不抄第二份：抄了就要负责同步，而同步靠注释
//   = 本项目哲学第 4 条点名的最后手段。
// ⚠ 三枚的**值域**（≥1、快 ≤ 慢、γ>0）在解析期点名拒绝（判点 = `runtime_config:failfast` 的
//   `readRtgiDenoiseBlock`），本文件**不**再夹一遍：夹了 = 同一个判据两份真相，而配置层那份
//   拦不住的那条路（RPC/直调）今天还不存在，将来出现时它必须撞的是解析期那一条响亮失败。
//   ⚠ 但 `A_f ≤ A_s` 这条**语义**上快历史才当得起"最近的真相"（文件头红线 ③ 的另一半），
//   所以它不是笔误面而是机制面：改档时两顶帽子一起想，别只拧一顶。
// ── M2：界从**哪些格**来（半径 1 ⟹ 3×3 = 9 格；裁剪的宽窄档 γ 在 push）──
// 为什么是 3×3 而旧盒是 5×5：界的来源换了以后，宽度不再靠"多抓几格邻居"来撑——σ 已经从
// 时域累积过的快历史里算出来了，5×5 只会把**另一个面**的格子卷进统计（半分辨率上 5×5 = 2.5
// 个全像素，掠射地面上正好跨得过一条棱）。3×3 是本仓第一档，**不是任何标准默认**。
// 🔴 它**必须 > 0**：半径 0 = 只有中心那一格 ⟹ σ = 0 ⟹ 慢历史每帧被钉到快历史那一个值上
//   ⟹ 长帽子直接作废（那与"没接 M2"的区别只在画面更糊，判据拦得住：源树锚 ⑤）。
//   ⚠ 与"空统计（count = 0）不钳"是两件事：见 `nrdChanStatsClip` 那两条 🔴。
static const int kFastClipRadius = 1;

// ── P3：深度判据与置信度的**阈值/幂**全部住在 `rtgi_nrd_shape.slang`（`kNrd*` 那四枚），
//   本文件零副本。理由与"为什么搬到那一层"→ 那里那段注释（一句话：pack 与 temporal 在分通道档
//   问的是**同一个问题**「这一格的历史能不能信」，两个阈值 = 两条判据可以在中间带上分叉，
//   而那种分叉画面上只表现为"历史响应得有点怪"，没有读数能归因）。
// ⚠ 数值与搬之前**逐字相同**（0.1 / 1e-3 / 0.9），因为门关档那条深度判据要逐字保留 ⟹ 门关
//   逐位锚（`93be0118` 一族）的前提就是"这一档一个数都没动"。
// ⚠ 与 `restir_temporal` 的 `kDepthThreshold = 0.1` / `kNormalThreshold = 0.6`（规格 §5.2 默认值）
//   **不共用判据**：两条链各自的接受率不可直接对比，改一处不要顺手改另一处。

// ── 2026-11-19 噪点批：**交付臂**那条完整路径（2×2 双线性取格 + 支撑折减）──────────────────
// 为什么单独一个函数（判据 = 职责，不是行数）：`main` 管"哪四张输出要写 / 天空怎么写零 /
// 两条臂各走哪条路径"；本函数只管"给定重投影点，混出四条结果"。它自带一条不变式（三条递推
// 共用同一次取格、同一组权、同一次折减），而这条不变式的**数值**半边住在 shape 的两个纯函数里
// （探针 op28 跑的就是那份），**形状**半边由源树锚 + 两枚逐位截图锚守。

/// 交付臂一次混合的四条输出（与 `main` 里那四条同名同形，调用点逐条搬回去）。
struct NrdTemporalMixed
{
    float4 accum;       ///< `.rgb` = 混完的颜色、`.a` = **本帧 viewZ**（不插值、不吃钳位）
    float4 accum2;      ///< 二阶矩：同一条 lerp、**同一个** alphaEff、不吃钳位（红线 ①）
    float  historyLen;  ///< 慢历史帧数（不插值：权重最大的有效 tap 的计数 +1，再上帽）
    float4 accumFast;   ///< 快历史 `.rgb` + `.a` = 它的帧数（**同**一枚 tap 的计数）
};

/// 交付臂的时域混合。语义与门关那条路径**逐条对得上**（默认支、三条判据、帽、钳位、lerp 方向），
/// 唯一的差别 = 历史值来自 `prevPx` 周围**四格**的双线性插值，且混合权重按"四格里有多少格真能
/// 用"折减。推导与红线 → 文件头「2026-11-19 噪点批」那一节与 `rtgi_nrd_shape.slang` 的
/// `nrdBilinearTaps` / `nrdSupportFoldedAlpha`（药方出处 = `docs/denoiser_mechanism_spec.md` §4.6）。
/// @param confRaw `g_guides0.z`（pack 的几何置信度**原始**值；钳制只准发生在唯一那处
///                `nrdConfidenceOrZero`，所以这里传未钳的值）
/// @param mvZ     `g_motion.z`（= `prevViewProj` 给的预测量。🔴 不许在调用点改成 `prevZ − viewZ`
///                现算：那是用历史判历史，本文件头点名的循环定义）
/// @param prevPx  floor 单格落点 —— **只**当 clamp-to-fast 那个 3×3 盒的中心用，不参与取格
NrdTemporalMixed nrdTemporalBilinear(int2 px, float3 cur, float4 m2Cur, float viewZCur,
    float confRaw, float mvZ, bool mvOk, float2 prevUv, int2 prevPx, float2 halfSize)
{
    // 默认形态 = 四条输出**同生同死**（与 main 里那四条逐字同形：纯本帧 + 帧数 1）。
    // 三种"用不上历史"（mv 无效 / 四格全画外 / 四格全被判据拒）都落在这里，与门关档的判死支
    // **同形**（`historyLen = 1` ⟹ `alpha = 1` ⟹ 逐位 = 纯本帧）。
    NrdTemporalMixed o;
    o.accum = float4(cur, viewZCur);
    o.accum2 = m2Cur;
    o.historyLen = 1.0;
    o.accumFast = float4(cur, 1.0);
    if (!mvOk)
        return o;

    // ── ① 取格：四格下标 + 双线性权（算式在 shape，`s` 已经吃过样本点口径的 `nrdHalfSampleUv`）──
    int2 i0;
    float4 tapW;
    nrdBilinearTaps(prevUv * halfSize, i0, tapW);

    // ── ② 逐格判有效：屏内 / 深度 / 法向，三条都是**否决票**（与门关档同一组阈值）──
    const float3 nCur = g_guides1.Load(int3(px, 0)).xyz;
    const int2 hiBound = int2(int(push.halfW), int(push.halfH));
    float sumW = 0.0;
    float3 hSum = float3(0.0, 0.0, 0.0);
    float4 m2Sum = float4(0.0, 0.0, 0.0, 0.0);
    float3 fastSum = float3(0.0, 0.0, 0.0);
    // 两条帧数计数**不插值**：记"权重最大的那枚有效格"的计数（并列取 k 最小者 ⟹ 与循环顺序无关，
    // 保持本 pass 的确定性；`bestW` 初值 −1 保证任何有效权 0<w 都能当选第一枚）。
    float bestW = -1.0;
    float slowLenSrc = 0.0;
    float fastLenSrc = 0.0;
    for (int k = 0; k < 4; ++k)
    {
        const int2 tap = i0 + int2(k & 1, k >> 1);  // 分量 k ↔ 偏移 (k&1, k>>1)，约定见 nrdBilinearTaps
        // 越界 = 这一格给不了任何支撑，**不钳边**（钳边 = 把画外那格当成边缘那一格的历史，凭空
        // 补一份满权重的支撑；症状 = 屏幕边缘一圈"历史比中间厚"）。
        if (!(all(tap >= int2(0, 0)) && all(tap < hiBound)))
            continue;
        const float4 hTap = g_history.Load(int3(tap, 0));
        const float prevZ = hTap.a;
        // 深度判据：**与门关档同一张三分支表**（`kNrd*` 阈值单一来源在 shape），只是"那一格"
        // 从 `prevPx` 换成当前 tap。🔴 三条**并存**、不是"新旧实现待清理"，也不是"新档只留两条"：
        //   ① 分通道档 **diffuse**（mvZ 预测）—— 本路径的默认支；
        //   ② 分通道档 **specular**（跨帧同屏幕格的视差检验，测度线性）；
        //   ③ 门关 / 外部档（欧氏 `guides0.x`）—— 在本路径**不可达**（调用点在 `splitTail != 0`
        //      的分支里），保留它的形状是为了"三条式子是一张表"：各写一半的话，改阈值/改测度时
        //      必然只改到一条（画面上只是"历史响应有点怪"，没有读数能归因）。
        bool depthOk = false;
        if (push.splitTail != 0u && push.specPath == 0u)
        {
            const float prevViewZExpected = viewZCur + mvZ;
            depthOk = prevZ > 0.0 && prevViewZExpected > 0.0
                && abs(prevZ - prevViewZExpected)
                    <= kNrdDepthRelTol * max(abs(prevViewZExpected), kNrdDepthEps);
        }
        else if (push.splitTail != 0u)
        {
            const float curLinearAtTap = g_viewZ.Load(int3(tap, 0)).x;
            depthOk = prevZ > 0.0
                && abs(prevZ - curLinearAtTap)
                    <= kNrdDepthRelTol * max(abs(curLinearAtTap), kNrdDepthEps);
        }
        else
        {
            // 不可达分支（见上面那条 ③）：形状与门关档逐字同，读的也是 tap 那一格。
            const float curZAtTap = g_guides0.Load(int3(tap, 0)).x;
            depthOk = prevZ > 0.0
                && abs(prevZ - curZAtTap) <= kNrdDepthRelTol * max(curZAtTap, kNrdDepthEps);
        }
        // 法向判据：两侧都是**当前帧**的 guides1（`nTap` 在 tap 格；真历史法向仍未接 → 文件头 ⚠）。
        const float3 nTap = g_guides1.Load(int3(tap, 0)).xyz;
        if (!depthOk || !(dot(nCur, nTap) >= kNrdNormalThreshold))
            continue;

        const float w = tapW[k];
        sumW += w;
        hSum += w * hTap.rgb;
        m2Sum += w * g_history2.Load(int3(tap, 0));
        const float4 fastTap = g_historyFast.Load(int3(tap, 0));
        fastSum += w * fastTap.rgb;
        if (w > bestW)
        {
            bestW = w;
            slowLenSrc = g_historyLen.Load(int3(tap, 0)).r;
            fastLenSrc = fastTap.a;
        }
    }
    // ── ③ 支撑为空 ⟹ 原样返回默认支。🔴 这里**不许**换成"alpha = 0 的 lerp"：那条会把二阶矩与
    //    两条帧数计数留在默认支之外（本文件头那两条"同生同死"红线），而画面照动、没有断言会红。
    if (sumW <= 0.0)
        return o;

    // ── ④ 帽与折减后的权重（α 的式子**一字未改**，只在最后乘一次支撑）──
    // 🔴 三条递推共用**同一次取格**与**同一次折减**：慢历史与二阶矩共用同一个 `alphaEff`
    //    （"两条矩同 alpha"这条红线不变），快历史按**自己**的帽子算 α（红线 ③：界必须比被约束的
    //    慢历史快），但同样吃这一个 `sumW`。实际语义 = 部分支撑时三条递推**一起更新更慢、
    //    更信历史**（α 变小 ⟹ 历史权重 1−α 变大）；不要读成"少信历史"
    //    （复核 → `docs/nrd_shape_math_review.md` F2）。
    const float confidence = nrdConfidenceOrZero(confRaw);
    const float slowCap = push.slowHistory + push.confidenceExtra * confidence;
    o.historyLen = min(slowLenSrc + 1.0, slowCap);
    const float fastLen = min(fastLenSrc + 1.0, push.fastHistory);
    // 🔴 **两条矩共用这一个** `alphaEff`（下面那两条 lerp 的第三个实参逐字同一个变量）：
    //    `var = max(0, m2 − m1²)` 要成立，两条矩必须是同一条递推混出来的（各自 α 的话，稳态下
    //    m2 与 m1² 的等效窗口长度不同，差里留下一个与窗口比有关的系统偏项 —— 第三刀那条红线，
    //    旧读数是白墙逐像素 p99 0.789→1.598）。判点 = 源树锚「噪点批」②b（数 `1.0 - alphaEff`
    //    在这条路径里恰两次，且 `1.0 / o.historyLen` 只出现一次）。
    const float alphaEff = nrdSupportFoldedAlpha(1.0 / o.historyLen, sumW);
    // 快历史按**自己**的帽子算 α（红线 ③：界必须比被约束的慢历史快；让它跟慢历史同 α = 界与
    // 被约束者共用一个自由度，M2 那套"快历史先动"的机制当场作废），但**同样**吃这一个 Σw 折减。
    // ⚠ 语义按实际式子写清（`docs/nrd_shape_math_review.md` F2）：`α_eff=α·Σw` 变小 ⟹ **历史权重
    //    `1−α_eff` 变大**，即部分支撑的像素**更新更慢、更信历史**（不是"少信历史"）；`Σw→0` 与
    //    默认支（A=1、纯本帧）之间因此有一条不连续缝。快历史同吃折减 ⟹ 作为钳位界的它也一起变慢，
    //    与红线 ③ 存在张力（本批实测 lag 聚合口径变好，未单独量去遮挡边界；待测项）。
    const float alphaFastEff = nrdSupportFoldedAlpha(1.0 / fastLen, sumW);

    // ── ⑤ clamp-to-fast：界的 3×3 盒中心**仍 = `prevPx`**（floor 单格），不跟着插值 ──
    // 界是"上一帧快历史在那一块的邻域散布"；再插值一次 = 把界自己抹平（界变窄 ⟹ 慢历史被钉到
    // 快历史上，与半径 0 同一族病）。坐标夹回图内、`nrdChanStatsAdd` 内部判有效位、钳在 lerp
    // **之前**、二阶矩不吃钳：四条与门关档逐字同一条（红线 ①②③④ 全在）。
    NrdChanStats fastStats = nrdChanStatsNew();
    const int2 clipHiBound = int2(int(push.halfW), int(push.halfH)) - 1;
    for (int dy = -kFastClipRadius; dy <= kFastClipRadius; ++dy)
    {
        for (int dx = -kFastClipRadius; dx <= kFastClipRadius; ++dx)
        {
            const int2 nb = clamp(prevPx + int2(dx, dy), int2(0, 0), clipHiBound);
            const float4 fs = g_historyFast.Load(int3(nb, 0));
            fastStats = nrdChanStatsAdd(fastStats, nrdLinearToYCoCg(fs.rgb), fs.a);
        }
    }
    // 历史值 = 幸存格的加权平均（**值**归一化），信任 = `alphaEff`（**α** 按 Σw 打折）。
    // 🔴 这两步分开是 §4.6 那条处方的本体：并成一个除法（`1/Σw` 之后再当满权重混）就是 M4。
    const float3 hClamped = nrdChanStatsClip(fastStats, hSum / sumW, push.clipGamma);
    o.accum.rgb = lerp(cur, hClamped, 1.0 - alphaEff);
    o.accum2 = lerp(m2Cur, m2Sum / sumW, 1.0 - alphaEff);
    o.accumFast = float4(lerp(cur, fastSum / sumW, 1.0 - alphaFastEff), fastLen);
    return o;
}

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（同链上其余 pass）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。**必须**早退（越界写 storage
    // image 是内存破坏）。同 pack / atrous / upsample 那条。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 px = int2(tid.xy);
    const float2 halfSize = float2(float(push.halfW), float(push.halfH));

    // 没有表面就没有"这个像素的 GI"这个量：写**全零**（含 `.a = 0`），逐字同 trace / skynee /
    // à-trous 的天空分支。`.a = 0` 还额外让下一帧的深度判据 `prevZ > 0` 自动拒掉这格历史，
    // 不产生"天空处累积出个非零值"的第三种状态。
    // 🔴 第三刀起**两张矩输出都要写**、第六刀起**三张都要写**（accum2 与 len 也写全零）：storage
    //   image 不逐帧清，天空那格若留着上一帧的 L²，下一帧 `g_history2` 就在一个 `.w = 0` 的格子上
    //   拿得到一个非零二阶矩——而本 pass 的天空早退只看 guides0.w，不看 history2，那条脏值会一路
    //   活到 à-trous。len 同理：留着上一帧的 n 就等于承认那格有历史（见文件头「输出格式」）。
    const float4 g0 = g_guides0.Load(int3(px, 0));
    if (g0.w <= 0.5)
    {
        g_out[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_out2[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_outLen[px] = float4(0.0, 0.0, 0.0, 0.0);
        // 🔴 M2 起第四条也要写零：快历史那格留着上一帧的 C_f/A_f，下一帧的 3×3 统计就会在
        //   一个 `.w = 0` 的天空格上读到"有 6 帧历史"的界（天空参与统计的排除判据当场失效），
        //   而 `.a = 0` 正是"那格没有快历史"的唯一编码（见 `nrdChanStatsAdd` 的 valid）。
        g_outFast[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    const float3 cur = g_radiance.Load(int3(px, 0)).rgb;
    // 二阶矩（本帧）：门关档 `.rgb` = 逐通道的 `O²+var`、`.a` = 0（写者 `restir_resolve` 就写 0）。
    // 整条 float4 一起 lerp 而不是只 lerp `.rgb`：`.a` 两边都是 0，lerp 之后仍是 0，
    // 少写一个分量选择器就少一处可错（而 `.a` 今天无人读，见文件头「输出格式」那节）。
    // 🔴 P2a 分通道档这一格换成了**纯方差**（写者换图 ⟹ 载荷也换，两边同一个判点
    //   `rtgiNrdMomentsName`），所以二阶矩在这里现拼：`m2 = m1² + var`，`m1` = 本路 radiance。
    //   为什么必须拼而不是直接把方差当 m2 往下传：下游 à-trous 只认 `var = max(0, m2 − m1²)`
    //   （`rtgi_atrous.comp.slang` 中心帧那三行），本 pass 的 `accum2` 是**被时域混过的二阶矩**，
    //   两条矩混的是同一条 alpha 递推（第三刀那条红线），混完再由 à-trous 减回方差；
    //   若这里传方差，à-trous 会把 `方差 − m1²` clamp 成 0 ⟹ σ_l 塌到 eps，画面糊成一片而无人红。
    //   两路各拼各的（`cur` 来自本路的 radiance）⟹ **方差共享、二阶矩不共享**，正是 §4 的近似。
    const float4 momentsSrc = g_moments.Load(int3(px, 0));
    const float4 m2Cur = push.splitTail != 0u
        ? float4(cur.rgb * cur.rgb + max(momentsSrc.rgb, float3(0.0, 0.0, 0.0)), 0.0)
        : momentsSrc;
    const float viewZ = g0.x;
    // ── P3：本档"这一格的本帧视深"用哪一个**测度**（深度判据与历史 `.a` 必须同一个）──
    // 分通道档 = pack 交的**线性**视深（binding 13；与 mvZ 同口径，也与 NRD 的 IN_VIEWZ 同口径）；
    // 门关/外部档 = guides0 `.x` 那个欧氏 `length(P − eye)`（**冻结**：门关逐位锚吃的就是它，
    // 而那一档的历史判据本来也是欧氏 vs 欧氏）。
    // 🔴 这一枚**同时**是深度判据的一侧与写进 `g_out .a` 的那个数 —— 分成两处各判一次门，
    //   现场是"按线性判、按欧氏存"，下一帧两条测度互相去比，接受率静默漂（不崩、不报错）。
    // ⚠ 门关档这一枚别名到 guides0 的采样槽且**一次都不读**（`push.splitTail == 0` ⟹ 三元取
    //   的是 `viewZ`；三元的另一支不执行 = 没有那次 Load）。
    const float viewZCur = push.splitTail != 0u ? g_viewZ.Load(int3(px, 0)).x : viewZ;
    // 默认形态 = 本帧原样透传（无历史 / 越界 / 判据不过，三种情况都落在这里）。
    // 🔴 两条矩的默认形态**必须同生同死**：一新一旧会让 var = m2 − m1² 混进"两条矩来自不同帧"
    //   这一项，那正是本刀要消掉的东西，只是换了个方向再犯一遍。
    float4 accum = float4(cur, viewZCur);
    float4 accum2 = m2Cur;
    // 第六刀：历史计数 `n` 的默认值 = **1**（本帧从头开始，无历史 / 越界 / 判据不过三种情况都落在这里）。
    // 🔴 它与上面两条透传默认形态**同生同死**：判据没过却把 n 记成"接着涨"，症状是去遮挡处
    //   仍然重信历史（拖影），而画面照动、没有任何断言会红。
    //   n = 1 ⟹ M2 的 `alpha = 1/1 = 1.0` ⟹ 本帧权重拉满，与那条透传分支**同形**（两种
    //   "不用历史"的形态同形，这不是巧合而是退化：见下面那条 lerp 的写法理由）。
    float historyLen = 1.0;
    // M2：快历史的默认形态与上面三条**同生同死**（纯本帧 + 帧数 1）。`.a` 就是它的帧数，
    // 所以"默认不用历史"这件事在两个通道里说的是同一句话：C_f = 本帧、A_f = 1。
    float4 accumFast = float4(cur, 1.0);

    if (push.historyValid != 0u)
    {
        // 重投影：pack 的 `.xy` 已是 **UV 位移**（prev−cur，已按全分辨率归一），所以这里直接加在
        // 当前 UV 上，不再除一次分辨率。半分辨率 UV 与全分辨率 UV 是**同一个无量纲量**，
        // 这一步不引入 2 倍误差；引入 2 倍的地方在 pack 除分辨率那一处。
        // 🔴 `.w` 是 `velocity.frag` 的有效位（第四刀起 pack 写真 MV 后才有意义）：上一帧相机
        // 背后 / 非有限兜底时 `.w = 0`，那些像素的位移是 0 —— 但"位移 0"不等于"没动"，直接按
        // 0 位移混历史会把本像素当前帧的值当成上一帧混一遍（拖影的一种隐蔽形态）。所以 `.w`
        // 和两条 disocclusion 判据一样是**否决票**，不是提示位。
        const float4 mvSample = g_motion.Load(int3(px, 0));
        const float2 mv = mvSample.xy;
        const bool mvOk = mvSample.w > 0.5;
        // 🔴 原点必须是**样本点**的 UV（`nrdHalfSampleUv`），不是半 texel 的中心：本格的 radiance
        //   / guides / velocity 说的全是「块左上全纹素 `px*2` 的中心」那**一个**世界点（口径与
        //   来龙去脉 → `rtgi_nrd_shape.slang` 的「半分辨率信号网格的对齐口径」那段）。旧写法
        //   `(px + 0.5)/halfSize` 是块中心假设 ⟹ 原点比数据所在的位置偏 0.25 半纹素（= 0.5 个
        //   全像素），`prevPx` 的换格阈值跟着偏（负向从 0.5 全像素推到 1.0）。静态 mv=0 时两条
        //   都回到 `px` ⟹ 静态读数不动，只有动的时候才有反应。落点量化同理走 `nrdHalfTexelAt`。
        const float2 prevUv = nrdHalfSampleUv(px, halfSize) + mv;
        const int2 prevPx = nrdHalfTexelAt(prevUv, halfSize);

        // 越界**必须**显式守卫，不是防御性写法：按 SPIR-V 附录（Image OOB access），Fetch 越界返回
        // **不存在的纹素 = (0,0,0,1)** ⟹ `.a = 1` 会被当成"上一帧这格的 viewZ = 1.0"，它**过**
        // `prevZ > 0` 这一条，只在相对深度那条上"恰好"被拒（而 curZAtPrev 真落在 1.0 附近时
        // 就拒不掉，症状是屏幕边缘混进一格凭空的"1 米历史"）。
        // 🔴 这条守卫今天**同时**护着四条历史（history / history2 / historyLen / historyFast）：
        //   它们同 extent、同 prevPx，所以不需要第二条守卫——但也就此**绑死**了「四张历史必须
        //   同 extent、同换代」，节点体那侧的 generation 判据因此是**四枚一起判**（任一代变都算
        //   换代；M2 加的这张快历史就是第四枚，见 `RtgiNrdTemporal::record`）。
        // ══ 两条**完整**路径（2026-11-19 噪点批）：交付臂走双线性 + 支撑折减，门关/legacy 臂
        //    下面那段从取格到 lerp **逐字未动**。为什么宁可复制一段也不在同一条路径上插门：
        //    `rtgi_wet_spec_filter.comp.slang` 文件头那条实测教训（合并路径让门关档与归档差出
        //    15 格 × 1 ULP，而两张 PNG 锚全绿）。变异 M4（把这道门拆掉）的红点 = 门关锚
        //    `93be0118`。两枚锚的口径 → `/tmp/opencode/noisefix/base/README.md` §3。
        if (push.splitTail != 0u)
        {
            const NrdTemporalMixed mixed = nrdTemporalBilinear(px, cur, m2Cur, viewZCur,
                g0.z, mvSample.z, mvOk, prevUv, prevPx, halfSize);
            // 四条输出**一起**搬回（同生同死：只搬两条 = 颜色混了新历史而帧数还停在 1，
            // 下一帧的 α 与钳位就对不上，而画面照动）。
            accum = mixed.accum;
            accum2 = mixed.accum2;
            historyLen = mixed.historyLen;
            accumFast = mixed.accumFast;
        }
        else if (all(prevPx >= int2(0, 0)) && prevPx.x < int(push.halfW) && prevPx.y < int(push.halfH))
        {
            const float4 h = g_history.Load(int3(prevPx, 0));
            const float prevZ = h.a;
            // ── 深度判据：**三条式子按档分叉**（门关 / 分通道-diffuse / 分通道-spec）──
            // 🔴 三条**并存**、不是"新旧实现待清理"：门关档那条逐位锚（`93be0118` 一族）的前提
            //   就是那一档一个数、一次运算都没动；清理成一条式子 = 当场红。三条共用同一组阈值
            //   （`kNrd*` 住在 `rtgi_nrd_shape.slang`）⟹ 换阈值时三条一起换，不会一条改了另两条没改。
            //
            // ① 门关 / 外部档（**逐字保留**的旧欧氏式）：`curZAtPrev` = **当前帧**在 prevPx 那格的
            //    viewZ（欧氏）。两条相减问的是"上一帧存在这格的那个表面，现在还在不在同一个深度
            //    上"——disocclusion 的定义。
            //    ⚠ 它的已知代价：相机自运动时**同一个屏幕格**说的就是两个表面，正常视差被它读成
            //    遮挡 ⟹ 运动处历史整片作废（lag 的来源之一）。门关档继续付这笔账（冻结）。
            //
            // ② 分通道档 **diffuse**（mvZ 预测）：`prevViewZExpected = viewZCur + mvSample.z`，问的是
            //    "上一帧相机看**本帧这个点**该看到多深 vs 历史那一格实际存的深度"——与相机怎么动
            //    无关，因为 mvZ 正是 pack 用 `prevViewProj` 算出来的那部分视差。
            //    🔴 依据 = **Lambertian 的视角无关性**：`diffuseDemod` = Λ·L 不随 V 变，重投影对
            //      了历史就是同一个量 ⟹ 接受它是物理正确的，不是"松一档"。
            //    🔴 mvZ 不许换成 `prevZ − viewZCur`（那是用历史判历史，循环定义，任何"历史错了"
            //      的形态都被它自己抹平）。
            //
            // ③ 分通道档 **specular**（= ①的形状，测度换成线性）：`curLinearAtPrev` = **本帧**线性
            //    视深在 prevPx 那一格（binding 13 那张图），判据仍是"跨帧同一个屏幕格"的视差检验。
            //    🔴 依据 = **GGX 的视角相关性**：`specularDemod` 仍随 V 变，同一个表面点的镜面反射
            //      **本来就该随视角变**，历史是"另一个视角的反射"。②那种"把视差扣掉再接受"的做法
            //      在 spec 这一路上会把旧反射留在新视角上（湿润石面的白高光会拖）⟹ spec 不领 ②
            //      的情。测度必须换线性是因为**历史 `.a` 在分通道档已经是线性视深**，再与欧氏
            //      `curZAtPrev` 相减 = 两条测度互比（本文件头「历史 `.a` 的测度按档分开」那条）。
            //    ⚠ 这条判据**不是**"spec 拖影的解药"：spec 的拖影风险主要由配置
            //      `confidence_extra_spec` 的默认 **0**（帽子仍是 slow_history）守着。若测量显示
            //      ③ 在 truck 下仍然保住历史（平地视差小），那是**已知残留**，不要反过来放宽 ②。
            bool depthOk = false;
            if (push.splitTail != 0u && push.specPath == 0u)
            {
                const float prevViewZExpected = viewZCur + mvSample.z;
                depthOk = prevZ > 0.0 && prevViewZExpected > 0.0
                    && abs(prevZ - prevViewZExpected)
                        <= kNrdDepthRelTol * max(abs(prevViewZExpected), kNrdDepthEps);
            }
            else if (push.splitTail != 0u)
            {
                const float curLinearAtPrev = g_viewZ.Load(int3(prevPx, 0)).x;
                depthOk = prevZ > 0.0
                    && abs(prevZ - curLinearAtPrev)
                        <= kNrdDepthRelTol * max(abs(curLinearAtPrev), kNrdDepthEps);
            }
            else
            {
                const float curZAtPrev = g_guides0.Load(int3(prevPx, 0)).x;
                depthOk = prevZ > 0.0
                    && abs(prevZ - curZAtPrev) <= kNrdDepthRelTol * max(curZAtPrev, kNrdDepthEps);
            }

            // 法向近似校验：**三条深度式子共用这一条**（同一组 `kNrd*` 阈值，按路不分支）。
            // 两侧都取**当前帧**的 guides1（`nPrev` 不是上一帧法向，缺的是历史法向图，
            // 见文件头 🔴 那一节）。它挡不住"表面自己转过去"，只挡"重投影落到了另一个面上"。
            const float3 nCur = g_guides1.Load(int3(px, 0)).xyz;
            const float3 nPrev = g_guides1.Load(int3(prevPx, 0)).xyz;
            const bool normalOk = dot(nCur, nPrev) >= kNrdNormalThreshold;

            // 🔴 这一个 if 块**同时**混两条矩、同时更新两条历史的帧数。别把它拆成两个（哪怕只是
            //   把 m2 那条挪出去配一个自己的判据）：拆了之后「m1 混了几帧」与「m2 混了几帧」变成
            //   两个独立自由度，p99 的读数就说不清是哪一条改的。帧数也住在这里——「混了几帧」
            //   这个数与「混的时候信多少」本来就是同一个量（M2 之后是**字面上**同一个数：
            //   alpha = 1/帧数），分成两处判就能对不上。
            if (mvOk && depthOk && normalOk)
            {
                // ── M2 第①步：快历史（短帽线性累积）。它排在慢历史之前，因为慢历史的**界**要从
                //     它取；但取的是**上一帧**那张图（`g_historyFast`），不是这一步刚算出来的值 ──
                // 帧数读 `prevPx` 那一格的 `.a`（与两条矩同一次重投影、同一个 prevPx）。
                const float4 fastPrev = g_historyFast.Load(int3(prevPx, 0));
                const float fastLen = min(fastPrev.a + 1.0, push.fastHistory);
                // `alpha = 1/A`（A = 含本帧的帧数）。🔴 **爬坡段**（A 每帧 +1）展开后才是"等权平均 A 帧"；
                // 帽子一旦饱和（A ≡ cap），递推变成 **α=1/cap 的真 EMA**，不是有限窗平均：
                // 平均滞后 = cap−1 帧、iid 等效噪声窗 = 2·cap−1、阶跃到 90% ≈ 2.3·cap 帧
                // （推导与数值复核 → `docs/nrd_shape_math_review.md` F1）。别把"帽 12"读成"12 帧窗"：
                // 它对应 ~23 帧等效窗与 11 帧平均滞后，M2b/P3 的窗长推理都按此重读。
                const float alphaFast = 1.0 / fastLen;

                // ── M2 第②步：慢历史的帧数与权重（同一把尺子，帽子换成 `slowCap`）──
                // 🔴 计数**只在三条判据全过时才接着涨**（任一条没过就留在上面的默认 1）。
                // ── P3：帽子的**上界**按逐像素置信度抬高（只在分通道档；门关档那条 `min(…, push
                //    .slowHistory)` 逐字保留在原处，见下面三元的第一支之外）──
                // 为什么是"帽"而不是"alpha"：M2 之后 alpha 就是 1/帧数，所以能从**上界**这一侧
                // 改的只有帧数；把 conf 乘进 alpha（A2 那版 `alphaBase = lerp(0.25, 0.1, conf)`）
                // 已经被读数否决，并被 `tests/test_restir_gi.cppm` 的源树锚点禁着。
                // 🔴 `extra = 0` 时 `push.confidenceExtra * conf` 逐位是 `0.0`（`conf` 由
                //   `nrdConfidenceOrZero` 保证有限且 ∈ [0,1]），而 `x + 0.0` 逐位是 `x`
                //   ⟹ 帽 == `push.slowHistory`，本刀的机制在场但画面逐位不变 = 验收第 3 条的根据。
                // ⚠ 逐实例：这一格由配置 `rtgi.denoise.confidence_extra`（diffuse）或
                //   `confidence_extra_spec`（spec）填，两路各一份 ⟹ spec 有**自己的**时域响应
                //   （它有独立的 `rtgi_nrd_len_spec`，所以不需要第二枚门位）。
                const float confidence = push.splitTail != 0u
                    ? nrdConfidenceOrZero(g0.z)
                    : 1.0;
                const float slowCap = push.splitTail != 0u
                    ? push.slowHistory + push.confidenceExtra * confidence
                    : push.slowHistory;
                historyLen = min(g_historyLen.Load(int3(prevPx, 0)).r + 1.0, slowCap);
                const float alpha = 1.0 / historyLen;

                // ── M2 第③步：clamp-to-fast —— 慢历史混进来**之前**先按快历史的邻域统计裁剪 ──
                // 三步：① 上一帧的快历史在 prevPx 的 3×3 里累加逐通道一/二阶矩（`.a = 0` 的格
                // 不参与）② 慢历史转 YCoCg 钳进 μ ± γσ ③ 转回线性。界与旧盒的**根本**差别：
                // 参与统计的是**上一帧的时域估计**，不是本帧的邻居（§1.3 判死旧盒的那条耦合
                // 从结构上没有了）。算式在 `rtgi_nrd_shape.slang`（探针 op22 吃同一份），这里
                // 只有采样形状。
                // 🔴 顺序红线：**裁剪必须在 lerp 之前**。挪到 lerp 之后就变成"钳一个已经混过
                //   历史的结果" = 第二条递推（每帧被界拽一次、又被累积拽一次）。判据 = 源树锚 ①②。
                // 🔴 中心落在 `prevPx`（界与它要约束的那个历史样本**同一格**）。⚠ 不要"顺手"改成
                //   `px`：`px` 是本帧屏幕系，而快历史住在上一个视图里 —— mv 非零时那等于拿
                //   另一个表面位置的估计去划界，而静态档（mv=0）两档逐位相同 ⟹ 读不出来。
                NrdChanStats fastStats = nrdChanStatsNew();
                // 🔴 越界坐标**夹回图内**，不是防御性写法：`Load` 越界按 SPIR-V 附录返回不存在的
                //   纹素 = (0,0,0,1) —— 那既不是天空（`.a` 反而是 1 = "有一帧快历史"！）也不是
                //   真值，会把一条凭空的 0 混进一阶矩、把 σ 撑大，与"天空不参与"那条恰好对撞
                //   （症状 = 屏幕边缘一圈的界形同虚设）。夹回 = 重复采边缘那一格，界只因此
                //   略微变宽，不会变黑。
                const int2 clipHiBound = int2(int(push.halfW), int(push.halfH)) - 1;
                for (int dy = -kFastClipRadius; dy <= kFastClipRadius; ++dy)
                {
                    for (int dx = -kFastClipRadius; dx <= kFastClipRadius; ++dx)
                    {
                        const int2 nb = clamp(prevPx + int2(dx, dy), int2(0, 0), clipHiBound);
                        const float4 fs = g_historyFast.Load(int3(nb, 0));
                        // 有效位 = 那一格**自己**的帧数（天空/无效写 0）。排除在
                        // `nrdChanStatsAdd` 内部，这里不许先 `continue`（见那枚函数的 🔴）。
                        fastStats = nrdChanStatsAdd(fastStats, nrdLinearToYCoCg(fs.rgb), fs.a);
                    }
                }
                // 慢历史 → YCoCg → 钳进 μ ± γσ → 回线性（`nrdChanStatsClip` 内部就是这几步）。
                // γ 从 push 来（配置 `rtgi.denoise.clip_gamma`）：界**算式**住
                // `rtgi_nrd_shape.slang`（探针 op22 吃同一份），而**取哪一档**是调参，住配置。
                // 钳完才进 lerp；`.a`（本帧 viewZ）不吃钳位——它不是颜色，被钳等于深度判据作废。
                const float3 hClamped = nrdChanStatsClip(fastStats, h.rgb, push.clipGamma);
                // lerp(cur, hist, 1−alpha) = alpha 的本帧 + (1−alpha) 的历史。写成这个方向而不是
                // `cur * alpha + hist * (1 − alpha)`：前者在 alpha = 0/1 两端逐位退化。M2 用得上
                // 退化到 1 那一端——上一帧那格 n = 0（天空/无效/换代）时本帧 n = 1 ⟹ alpha = 1
                // ⟹ 逐位等于"纯本帧"，与判据不过时走的那条透传分支同形。
                // 🔴 历史那一路吃的是 `hClamped`（被快历史钳过的），**二阶矩那条不吃**（下面那行
                //   仍是 `g_history2.Load(...)`）：m2 跟着钳会把 `var = m2 − m1²` 自己钳小，
                //   p99 的读数就掺两件事。判据 = 源树锚 ③。
                accum.rgb = lerp(cur, hClamped, 1.0 - alpha);
                // 二阶矩吃**同一个** alpha：`var = max(0, m2 − m1²)` 要成立，两条矩必须是
                // **同一条递推**混出来的（各自 alpha 的话，稳态下 m2 与 m1² 的等效窗口长度不同，
                // 差里就留下一个与窗口比有关的系统偏项）。M2 换的是 alpha 的**式子**，
                // "共用"这一条一字未动；快历史**不**参与矩的递推（文件头红线 ②）。
                accum2 = lerp(m2Cur, g_history2.Load(int3(prevPx, 0)), 1.0 - alpha);
                // 快历史自己：同一条 lerp 的形状、同一个 cur、帽子换成 6。它**不**吃钳位——
                // 它就是那条界，钳它等于自己给自己划界（被审的对象不参与划界，同旧盒那条理由）。
                accumFast = float4(lerp(cur, fastPrev.rgb, 1.0 - alphaFast), fastLen);
            }
        }
    }

    // 每个**有效**像素必写**四**条输出（天空分支在上面已写零）。
    g_out[px] = accum;
    g_out2[px] = accum2;
    // 第六刀：`.r` = 本帧的 n，`.gba` 写 0（这张图只有这一个量，别顺手塞第二个语义进去——
    // 它的唯一读者就是下一帧的自己，多一格就多一处"两张图说的不是同一件事"）。
    // ⚠ 快历史**不是**这样：它的帧数就住在 `.a`（那里没有"第二个量"的位置，也只有本 pass 读它）。
    //   两张图的编码方式不同是刻意的，见文件头「输出格式」那节红线 ④。
    g_outLen[px] = float4(historyLen, 0.0, 0.0, 0.0);
    // M2：`.rgb` = 混完的快历史、`.a` = 它的帧数（`.a` 不是 lerp 出来的，是直接记的整数）。
    g_outFast[px] = accumFast;
}
