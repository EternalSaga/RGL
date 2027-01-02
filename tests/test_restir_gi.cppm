module;
#include <doctest/doctest.h>
#include <algorithm>  // std::max（宏/自由函数不经 BMI 保证传递，GMF 自带）
#include <array>
#include <bit>  // std::bit_cast（邻居偏移表那条确定性判据要按位比 float）
#include <cmath>
#include <cstdint>
#include <iomanip>  // std::hex（B′ 的 OFF 态文本指纹漂了要把**实际值**打出来，不许让人再跑一遍才知道）
#include <limits>  // std::numeric_limits（邻居图案合法域那两条 NaN / inf 用例）
#include <tuple>  // std::tuple（B′ 用例里"三对切片跑同一条判据"的遍历载体）
#include <sstream>
#include <stdexcept>  // std::runtime_error（合法域判据的抛出类型）
#include <string>
#include <vector>

/**
 * test_restir_gi —— ReSTIR GI 第 1 段（门 `rtgi.realtime`）的 **reservoir 估计量代数面**判据。
 *
 * ## 本文件测什么（与图侧测试的分界）
 *
 * 拆分的判据是**被测对象属于哪一层**，不是"哪个文件有空位"：
 *  - **本文件 = 那笔账本身**：`Make → Combine → Finalize → Shade` 四步合起来到底等于什么。
 *    被测的是**估计量**，不是某个 C++ 函数（本段没有 C++ 侧的 reservoir 实现 —— 数学全在
 *    `shaders/restir_gi.slang`）。先例逐字 = `test_rtgi_sky_nee_estimator.cppm`。
 *  - **`test_render_graph.cppm` = 图形态**（两条臂各插哪些 pass、接哪些附件、门开时那五张
 *    对照臂附件是否**真的不申报**、三条准入互斥是否真的抛）。
 *
 * ## 为什么这一刀最值钱的东西只能在这里测
 *
 * 本段的完整主张是「标准 ReSTIR 的 reservoir 接进本链后，输出的 L 与现有 trace 的 L 同单位、
 * 同能量」。这句话里能被 GPU 测到的只有「画面变没变」，而**偏 3% 能量在眼睛看来毫无破绽**，
 * 四枚逐位锚在门关态也照绿（旧 spike 实测：全图均匀压暗 9.5%，画面"看起来还是 GI"）。
 * 真正能钉住无偏性的只有固定种子的对拍：拿**闭式可算**的候选集，把 reservoir 展开的结果与
 * 独立算出的均值对拍。
 *
 * ## 主定理（本文件所有断言的期望值出处，逐条独立于被测实现）
 *
 * 2026-11-11 起本链吃**标准 BRDF target/final**，记候选 i 的入射辐亮度 `L_i`、接收面上的
 * `b_i = BRDF·cosθ_i`（灰 Lambert 特化 = `albedo·cosθ_i/π`，见下面 `brdfTimesNoL`）、
 * **真立体角采样密度** `p_i = cosθ_i/π`（sr⁻¹，换算唯一出处 =
 * `rtgi_units.slang::cosToSolidAnglePdf`）、`t_i = lum(L_i ⊙ b_i)`、被选中候选的 `t̂`、
 * 被选候选在**着色那个接收面**上的 `b̂`：
 *
 *   Make：`radiance = L_i`（**裸 L**）、`weightSum = 1/p_i`、`M = 1`
 *   Combine：`risWeight_i = t_i·(1/p_i)·1 = t_i/p_i`，`weightSum += risWeight_i`，`M += 1`
 *   Finalize：`weightSum /= t̂·M`
 *   Final：`O = radiance·weightSum ⊙ b̂`（🔴 最后那个 `⊙ b̂` = BRDF，由 `restir_resolve` 乘）
 *
 * 四步合并（`t_i/p_i = lum(L_i ⊙ b_i)/p_i`，灰 Lambert 下 = `albedo·lum(L_i)`；
 * 而 `t̂ = lum(L̂ ⊙ b̂)` 里含**同一个** b̂ ⟹ 它与 Final 乘的那个 b̂ 约掉）得到闭式：
 *
 *   **lum(O) = albedo · mean_i lum(L_i)**                          … (★std)
 *
 * 🔴 **`p` 不再相消**（这一条与 2026-11-11 之前**正好相反**，别照旧直觉读）。
 * 旧 B′ 的 target 是 `lum(L)·p`，于是 `risWeight = t/p = lum(L)`，p 在分子分母各出现一次 ⟹
 * 任意**全局常数**（π、2π、少除一个 π）完全相消，本链因此**没有**、也**不可能有**一条能抓
 * "少除一个 π"的输出面判据。换成 BRDF target 之后 `t` 里**没有** p，p 只在 `weightSum = 1/p`
 * 出现一次 ⟹ 把密度整体乘 s，输出按 `1/s` 缩放。
 * ⟹ **本文件因此新增一条正向判据**（「采样密度的全局常数**不再**相消」那条）：它把旧那条
 *   「完全相消」用例**反过来**，同时是"target 里到底有没有偷偷乘 p"的机器形式——
 *   有人把 target 改回 `lum(L)·p`（旧 B′ 形态），本条当场红，而 (★std) 在 albedo=1 那一档
 *   照样绿（两条闭式在 `b = p` 特化下重合，这正是本文件既有用例能原样保留的原因）。
 * ⚠ 真密度口径的**原始**理由仍是跨接收面那一步（`J` 是立体角测度比，`weightSum` 必须带 sr
 *   才乘得对），那条判据在「spatial 合成锚」，与本条互补、不互相替代。
 *
 * 三条立刻可验的推论 = 下面三个 TEST_CASE：
 *  ① `lum(O) = albedo · mean_i lum(L_i)` **逐像素精确成立** —— albedo = 1 时就是「与现有
 *     trace 的 L 同单位、同口径」（trace 写的正是 `mean_i L_i`）；albedo 一般值那一档
 *     是**能量守恒**的机器形式（BRDF 乘了一次、且只乘一次）；
 *  ② 候选全相同（常数天空 / 全命中同一 baseColor）⟹ O **等于那个常数 × albedo**（到 float32
 *     舍入），不是"期望等于"；
 *  ③ 色度取自**被选中的那一个**候选，而选中概率 ∝ `risWeight_i = t_i/p_i`
 *     （灰 Lambert 下 ∝ `albedo·lum(L_i)`）。
 *
 * 🔴 ③ 就是旧 spike（`stash@{0}`）翻车的地方：它把「选中哪个」改成确定性「大者胜」，而闭式的
 * 色度无偏性**依赖选中概率 ∝ t**。那条 bug 让全图均匀压暗 9.5%。本文件为此专门有一条
 * 「选中判据必须随机」的反向用例（不是装饰：它同时是"为什么不许偷懒改成确定性比较"的机器表述）。
 *
 * ## 🔴 变异红线声明（哪个变异让我红）
 *
 *  ① **Finalize 用「最后一个候选的 t」而不是「被选中那个的 t」**（这类代码最典型的错，不崩不
 *     NaN，只是归一化常数错）→ 「亮度 = 候选亮度均值」红（变亮度用例：K=4 随机 L，
 *     错版给 `L̂·mean/t_last`，与 `mean` 差一个随机比例）。
 *  ② **选中判据改成确定性「大者胜」**（`risWeight >= 当前最优`）→ 「选中判据必须随机」红
 *     （色度均值系统性偏向最亮候选），而 ①② 两条**互相独立**：常数用例对两者都钝（所有 t 相同），
 *     所以「常数天空 = 1」这一条**不足以**守住本文件，必须配变亮度用例。
 *  ③ **target 里的 BRDF 与 final 乘的 BRDF 不是同一条 / 采样密度写错测度** → 两条反向用例红
 *     （「两处测度必须一致」的 `weightSum` 侧变异、「target 整个漏掉 BRDF」）。
 *     ⚠ 2026-11-11 这一刀把这条的**形态**换了两次，说清免得后来人按旧直觉改测试：
 *     · 旧 A：「radiance 折 `L·2p` 而 weightSum 写 `1/p`」偏 **2 倍**（实测最大差 9.8）；
 *     · 旧 B′（target = `lum(L)·p`）：**只在 target 侧**乘一个全局常数 s 反而**完全相消**
 *       （`risWeight = s·lum(L)`、`t̂ = s·lum(L̂)·p̂`）⟹ 那一档构造在 B′ 上测不出东西；
 *     · 现行（target = `lum(L⊙b)`）：**两侧各自乘一个全局常数都测得出**（target 侧偏 s、
 *       weightSum 侧偏 `1/s`），因为 b 与 p 是两个独立量、不再共享那个 s。
 *       ⟹ 本文件把旧那条「全局常数因子完全相消」用例**反过来**写成「密度整体乘 s ⟹ 输出偏 1/s」，
 *         它同时是"target 有没有偷偷乘 p"的判据（偷偷乘回去 → 又相消 → 本条红）。
 *     🔴 别把它读成"p 随便写"：p 的**形状**（∝ cosθ）决定候选集抽得对不对（方差收益全在那儿），
 *     而它的**测度**（/π）决定跨接收面复用时 `J` 乘得对不对——后者由「spatial 合成锚」那条钉。
 *  ④ **shader 里出现第二个 π 字面量**，或**绕过具名换算 `cosToSolidAnglePdf`** 直接写余弦
 *     当密度 → 源树对账红。⚠ 现在扫到 **spatial**（此前只扫 gi/init/resolve/temporal 四份，
 *     spatial 不在面上），且反向钉了 `rtgi_units` 里那个换算**必须真的除 π**
 *     （只钉"别处没有 π"会被"根本没人在除 π"这种整体失效恒真通过）。
 *  ⑤ **`restir_init` 不再 import `rtgi_hemi`**（自己抄一份 `cosineHemiDir`）→ 源树对账红。
 *     这条守的是 A/B 可归因性：两条链各一份采样 = 「ReSTIR vs trace」的读数差里混着
 *     「换了方向集」这一项。
 *  ⑥ **`restir_resolve` 的天空 NEE 不走共享实现**（自己解法向 / 自己写 E→L / 自己造世界点）
 *     → 源树对账红。⚠ 本条第 5 刀**换向**：原来钉的是"resolve 不许 import `scene`"
 *     （那时它只做 final shading，色度已在 radiance 里，多一份 import = 多一条没映射的描述符）。
 *     第 5 刀给它加了天空亮格的确定性 NEE，那一项**必须**重建世界点才能发阴影射线 ⟹
 *     "不许 import"从正确性变成了障碍。判据因此换成三条更窄的：
 *       · 法向必须走 `octDecode`（G-buffer 解码的单一来源），不许自己 unpack；
 *       · E→L 必须走 `toRadiance`（π 的唯一出处），不许出现 π 字面量（红线 ④ 同时守）；
 *       · 世界点必须走 `worldFromDepth` 且 uv 取**所读 depth 纹素自己的中心**
 *         （拿半分辨率像素中心 = 阴影射线打在隔壁表面上，不报错）。
 *     绑定面从 7 条长到 10 条是**有意的**扩大，`tests/test_compute_bindings.cppm` 里那张
 *     逐格钉号的表是它的守卫（号写死而**不查生成物**，查生成物就是恒真断言）。
 *  ⑦ **本文件自己的量具坏了**（`lum` 系数写错 / Lcg 退化）→ 「量具自检」先红，
 *     于是「无偏」的结论永远不会建立在一个坏量具上。
 *  ⑧ **B′ 删掉的三样东西回来**（跨帧 `qOld`、掠射下限 `kMinBiasPdf`、比值式重加权
 *     `f_new = f_old·q_new/q_old`，以及为它们存在的 `restirGiUnpackPdfOld`）→ 源树对账红。
 *     反向半边同样钉：`restirGiTargetPdf` 必须在 init / temporal / spatial **三份里都出现**
 *     —— 只在一份里 = 另外两份还在拿 `lum(radiance)` 当 target，而 B′ 的 radiance 里没有 q，
 *     那样算出的 target **与接收面无关**，复用退化成"哪个亮选哪个、不看朝向"。
 *     这一类错的现场是"编译得过、VVL 静默、画面看着还是 GI"，数值判据抓不到，只能钉源码。
 *  ⑨ **`restirGiJacobian` 退化时返回 1**（本刀改掉的旧行为）→ 「Jacobian 两条失配轴各自成界」与
 *     「spatial 合成锚 ③」两条同时红。返回 1 = 把"测度比算不出来"当成"测度比是 1"，
 *     那条邻居/历史带着**旧接收面的** `weightSum` 进当前像素的均值，不崩不 NaN。
 *     规格 §3.2 的 `J` 定义是退化给 0（非有限、以及"两侧至少一侧没朝向样本"都归进同一支），
 *     而 0 被 `restirGiKeepJacobian` 的**两条带**（各自 `[1/9, 9]`，0 落在带外）丢弃
 *     —— **两条函数是一对**，所以本文件还单独钉了"0 确实被丢"这一条。
 *  ⑩ **spatial 的 `weightSum *= J` 被删**（= 邻居不做测度换算）→ 「spatial 合成锚 ②④」红
 *     （J = 9/4 时输出偏 1.83 倍）。这条是本刀新增的**合成锚**，也是本文件里唯一一条
 *     能看见 `J` 的判据 —— 前面所有静态用例都在 J = 1 处，结构上对它失明。
 *
 * ## 本文件测的是**「radiance = 裸 L + 两侧共用一条 BRDF」**，并钉住"与旧方案 A 等价"
 *
 * 旧方案 A 把 BRDF 折进 `radiance`（`f = L⊙b`）、final 不再乘 b̂。两条路线给出**同一条闭式**，
 * 差别只在 float 结合顺序，以及"换接收面要不要改写 radiance"。本文件为此有两条专用锚：
 *  · 「B′ 与旧 A 逐通道相等」= **等价性锚**（变异红线：删掉 `⊙ b̂`、或 target 里漏 `b` → 红）；
 *  · 「radiance 是样本属性」= 同一样本放两个不同 b 的接收面，`radiance` **逐位不变**、
 *    只有 target 变（变异红线：把 BRDF 折回 radiance → 红）。
 * 第二条**不验数值**，它验"这条链的 radiance 与接收面无关"这件事本身 —— 而那正是删掉
 * `f_new`/`q_old`/掠射下限三样东西的唯一根据；它要是软了，那三样就该加回来。
 *
 * ⚠ **本文件全部闭式走的是「灰 Lambert」这一条特化**（`b = albedo·cosθ/π`，无 GGX、
 *   visibility = 1）。理由与判据分工：
 *    · 走这条特化，是因为 reservoir 那笔账只吃 `t = lum(L⊙b)` 这个**形状**，而 `albedo = 1`
 *      那一档与 2026-11-11 **之前**的旧 B′ 闭式**逐位相同** ⟹ 既有的那些定理不用重推，
 *      本刀改的是"b 从哪来"，不是"reservoir 算什么"；
 *    · GGX / 金属度 / `NdotL ≤ 0 早退` / 粗糙度下限**不在这里测**，在设备侧
 *      `tests/test_restir_gi_algebra.cppm`（op17 与 CPU 侧逐式对拍）。CPU 再实现一遍 GGX
 *      = 给"两条独立实现"加第三个容易自己错自己的副本。
 *
 * ## 本文件实测改掉的两条错误结论（留记录，因为两条都是"测试/推导反过来修文档"的实例）
 *
 * ① 第一版的「逐候选重标定 pdf 必须改变结果」是从**文档**（`restir_gi.slang` 文件头那句 caveat）
 *    抄来的期望，而不是独立推出来的 —— 正是 skill 说的"断言要照源码写，不照记忆写"的镜像错误
 *    （照**散文**写）。它红了之后先怀疑的是测试，把代数摊开才发现**散文**是错的。
 *    ⟹ 结论：caveat 改弱为「两处 p 必须一致」，反向用例改测不一致（上面红线 ③）。
 * ② 第二版的文档写「q 是无量纲的，π 不进链」，理由是"全局常数相消"。那句话**在只有第 1 段时
 *    成立**，接上 temporal/spatial 之后**结论对、理由错**：相消确实成立（本文件当时的
 *    「全局常数因子完全相消」那条就是它的机器形式），但它推出的是"**π 无所谓**"，
 *    而不是"所以不必与 Jacobian 的测度对齐"。2026-11-10 把口径改成真密度 `p = cos/π` 之后
 *    实测：no-spatial 与 spatial 两档读数**几乎逐项不变**（p99 2.1067→2.1069、30.3045→30.3027）
 *    ⟹ **相消是真的，所以"差一个 π"不可能是 spatial 噪声的根因**。
 *    🔴 **2026-11-11 起"相消"这一半已经不再成立**（target 换成 BRDF 之后 p 只在 `1/p` 出现
 *    一次）。上面那条**实测结论仍然有效**（它是旧口径下测出来的历史读数，记的是"当时为什么
 *    不坏"），但它**不能再被读成"今天改 π 也无所谓"** —— 今天的判据是「密度整体乘 s ⟹ 输出
 *    偏 1/s」那条，方向与旧的那条**相反**。
 *
 * ## ⚠ 本文件的覆盖边界（说清，免得后来人把它当成 shader 的防线）
 *
 * 上面 ①②③ 打的是**这份 CPU 副本**，它**不能**红于 `restir_gi.slang` 的改动 —— 着色器不在
 * 单测的链接面上（`just test` 无 GPU 无窗口）。shader 侧那条防线是 ④⑤⑥ 的**源树对账**
 * （结构性质：谁 import 谁、有没有第二个 π 出处、有没有人绕过 pack/unpack 摸通道）
 * + **`tests/test_restir_gi_algebra.cppm` 的设备端对拍**（真模块编成 SPV，op13/op14 钉
 * Jacobian 退化与 target 的测度口径）+ 实机的 **analytic 探针 / A/B 能量读数**（数值性质）。
 * 本文件的角色 = 把闭式 (★) 与 spatial 的合成代数变成可执行断言，让「改数学前先跑一遍」
 * 有东西可跑，并让「哪一类错在输出面上**根本测不出来**」也有一条会响的判据。
 *
 * ⚠ 跑 shader 侧变异**必须** `just reflect && just test-gpu`（或 `just gates`）：`tests/` 是
 *   `EXCLUDE_FROM_ALL`，测试 SPV 不在 `just build` 里 ⟹ 只 `just build` 会拿**过期代数**跑，
 *   变异全绿（实测踩过一次，差点把"红线不咬"写成"红线已验"）。
 *
 * ## 「denoise 自研尾双速历史源树契约」那批锚点的变异红线（M2，2026-11-15）
 *
 * 这批只读源文件文本 ⟹ **不需要重新编译**就能看到红（与设备探针 op22 互补：文本锚钉接线次序与
 * 界的来源，探针钉算出来的数；缺一个就有洞 = A/A′ 两刀的实测教训，→ git:docs/denoise_shape_plan.md §0.5）。
 * 锚点编号 ①–⑨ 见那条用例本体（同文件下方）。
 *
 *   · 删掉 `denoiseChanStatsClip(...)` 那一行 / 把 lerp 改回吃未钳的 `h.rgb` → ① 红（界失去消费点）
 *   · 把统计或钳位挪到 `lerp` **之后** → ① 红（两个下标比较都吃这个次序）
 *   · 把钳位改在线性域（`clamp(valueLinear…)`）或忘了转回线性 → ② 红
 *   · 方差改 Bessel（÷(count−1)）或去掉 `max(0, …)` → ② 红（前者 count=1 时 0÷0 = NaN，
 *     后者负方差开方 = NaN；两条都是"一路污染到交付图"的形态）
 *   · 空统计改成"照钳"（count=0 时把历史钳成 0）→ ② 红（那条早退是**语义**不是防御）
 *   · 界的邻域中心从 `prevPx` 改成 `px` → ③ 红（= 拿本帧屏幕系的格子给上一帧的历史划界；
 *     ⚠ 这一手**静态读数读不出来**（mv=0 时两档逐位相同），只有这条源树锚看得见）
 *   · 统计段里掺进本帧的任何东西（radiance / guides / motion / 二阶矩）→ ③ 红
 *     （§1 第 3 条 判死的邻居耦合复发 —— 旧盒那一族病的来源就是"界取自当前帧"）
 *   · 邻域坐标去掉 `clamp`（越界交给 `Load` 兜）或把上界写成 `halfW` 而不是 `halfW-1` → ③ 红
 *   · 有效位改吃本帧的 `g0.w` / 用带采样器的 `Sample` 代替邻域 `Load` → ④ 红
 *   · 闸门从 `denoiseChanStatsAdd` 内部挪到调用点的 `continue` → ④ 红（删掉判断时探针不会红）
 *   · `kFastClipRadius` 写 0 / 写死循环的一个界 / 改成裸字面量 / 改档不重测 → ⑤ 红
 *   · 产品侧的 γ 想变回**编译期常量**（temporal 里出现具名 γ 常量、或 shape 里重新出现
 *     `kFastClipGamma`）→ ⑤ 红（2026-11-17 起产品的 γ 只有一个来源 = 配置 → push；
 *     shape 里那份同值的数是第二份真相，而"探针钉住产品档"那句话会跟着变成假话）
 *   · 二阶矩那条 lerp 改吃 `hClamped` → ⑥ 红（m2 被自己钳小 ⟹ p99 掺两件事）
 *   · 只有一条历史在跑（快历史那条递推被删 / `alphaFast` 写成常数）→ ⑦ 红
 *     （删掉递推 ⟹ 快历史每帧 = cur ⟹ 界回到"本帧 3×3 邻域统计"= 精确复发旧盒，而绑定面全绿）
 *   · alpha 回到 `max(alphaBase, 1/n)`，或 `kAlphaScale`/`kAlphaMin`/`kAlphaMax` 任一残留
 *     → ⑦ 红（稳态被钳回 0.1 ⟹ 32 帧帽子作废，只剩"多一张图"的成本）
 *   · 界顺手长进 `rtgi_atrous` / `rtgi_upsample` → ⑧ 红（M2 只改 temporal 一条 pass）
 *   · 旧邻域盒以任何形式回来（`denoiseYccBox` / `DenoiseYccBox` / `kAabbGamma` / `kAabbRadius` 留在
 *     任一 shader 里）→ ⑨ 红。**这条是本批最承重的反向半边**：留在 shape 里而无人调用时，
 *     探针 op22 会照旧全绿（它测的就是那三条函数），于是"看起来有数值判据"其实没有。
 *
 * ⚠ 与 B 刀那批不同：本批（M1+M2）**没跑变异测试**（用户把变异推迟到后续批次），所以上面每条
 *   都是**预登记的红点预期**，不是实测。目前唯一的实测是"当前 1257 条用例全绿"（`just test`，
 *   2026-11-16）。下一批跑变异时逐条对着打勾，别把这段读成"红线已验"。
 *
 * ## 「denoise 自研尾历史判据源树契约」那批锚点的变异红线（2026-11-14 相机跳切那一刀）
 *
 * 被测那一行住在 `RtgiDenoiseTemporal::record`（要 VkDevice 才跑得起来 ⟹ `just test` 拿不到函数本体），
 * 所以判据打在源文本上；**没有**抽纯函数配真值表——真值表测的是 `a && b && c` 的语义（编译器的活），
 * 而本刀的实际失效形态是**调用点少喂一个操作数**，真值表对它全绿。算子本身用 `countAll("&&") == 2`
 * 钉住，否则 `&& cameraOk` 写成 `|| cameraOk` 时"三个操作数都在"会全绿。
 *
 *   · 把 `.historyValid` 改回 `(frameIndex > 0u && histSameImage && cameraOk)` → ① 的
 *     `histChanged` 那条红**且**反向那条红（旧名 `histSameImage` 不许回来）
 *   · 把 `&& cameraOk` 换成 `|| cameraOk` → ① 的算子条红（`&&` 只剩一枚 + 出现 `||`）
 *   · 把 `cameraOk` 写成常量 / 另造一份阈值 → ② 红（取值行不再含
 *     `invalidatesTemporalHistory(` / `sceneData` / `historyEvents()`）
 *   · 顺手给 temporal 的 bindings 表加 `sceneHeader`（"接相机位"走成"绑描述符"）→ ③ 红，
 *     外加 `tests/test_compute_bindings.cppm` 那条「temporal 不该 import scene」
 *   · 端到端跳切的**图像**读数：今天**没有**（`temporal-tail --motion step` 的超阈值跳切被工具守卫
 *     拒跑）⟹ 这批锚证明的是"接线在、操作数齐、算子对、没多绑描述符"，不证明"跳切画面变好了"。
 */
export module test_restir_gi;

import kdxstd;
import file_io;
import runtime_config;  // 第 6 刀：默认档对账要吃 RuntimeConfig{}
// 邻居偏移表的 CPU 生成器（纯函数零设备 ⟹ 本文件测得到它）。import kdxvk/vk_device 只是
// **编译期**依赖（AGENTS「引擎四库分层」那条：需不需要一个 VkDevice 才是运行期判据），
// 本用例一个设备调用都不发，仍在 `just test` 的无设备子集里跑。
import rtgi_restir_offsets;
import kdxvk;        // vk::Extent2D（② 那组尺寸换算要现构渲染网格）
import render_graph;  // kRtgiSignalScale / kRtgiSignalDownscale / scaleRtExtent（信号档的 CPU 侧真相源）
import render_graph_rt_slots;  // 运行期 RT 槽装配（ensure*Slot；阶段 4c 拆出）
import test_support;  // Lcg（固定种子采样器，本文件的确定性来源）

namespace Knodax {
namespace {

using testing::Lcg;

using Vec3 = std::array<float, 3>;

/// Rec.709 亮度系数。**期望值出处** = ITU-R BT.709 的定义（与 `rtgi_atrous.comp.slang::kLumaCoef`
/// 同一组数，那里是链上另一处消费者）。⚠ 三处必须同值：reservoir 的**选择权重**、à-trous 的
/// **边缘停止**、验收**读数**要在同一个"亮度"定义上，否则判据互相看不见。
constexpr std::array<float, 3> kLuma{0.2126f, 0.7152f, 0.0722f};

float lum(const Vec3& v) {
	return (v[0] * kLuma[0] + v[1] * kLuma[1]) + v[2] * kLuma[2];
}

/// ↔ `rtgi_units.slang::kPi`。**期望值出处** = 余弦加权半球 PDF 的定义（归一化常数是 1/π），
/// 与 shader 那份字面量的**末位舍入不同**（shader 写 `3.14159265`，这里给的是 float32 最接近值）
/// —— 这是刻意的：本文件是**独立第二实现**，抄过来就成了"两边一致"的恒真对账。
/// 两边相对差 ~1e-8，远小于本文件任何一条容差（最紧的是 1e-6 相对）。
constexpr float kPi = 3.14159265358979323846f;

/// ↔ `rtgi_units.slang::cosToSolidAnglePdf`：余弦 → **真立体角密度** `p = cosθ/π`（sr⁻¹）。
///
/// 🔴 **本文件全部密度口径的唯一落点**。链上的红线不是"两处 q 相同"，而是
/// 「`weightSum = 1/p`、`target = lum(L)·p`、final `· p̂` 三处吃的是**同一个测度**，
/// 且那个测度与 `restirGiJacobian`（立体角测度比）同源」。把本函数改成 `return cosTheta;`
/// （= 退回无量纲 cos）会当场让下面每一条**数值**判据保持绿（全局常数相消），但让
/// 「Make 的 weightSum 恰等于 π/cos」与「target 恰等于 lum·cos/π」两条**接口**断言变红
/// —— 那两条就是这条口径的机器判据（推导 → `restir_gi.slang` 文件头）。
float cosToSolidAnglePdf(float cosTheta) {
	return cosTheta / kPi;
}

/// 一个 reservoir（字段语义 → `restir_gi.slang`）。第 2 段起用到 age（历史血统）。
/// 🔴 `radiance` = **裸入射 L**（B′）。它**不**随接收面变 —— 这条性质由
/// 「radiance 是样本的属性」那条用例逐位钉住，它是删掉 `f_new`/`q_old`/掠射下限的根据。
/// 🔴 `age` 排**最后**：既有那四处 `Res{radiance, weightSum, M, has}` 聚合初始化靠这个顺序
/// 保持原样（把它插到 M 前面会静默换掉 has 的位置，而 bool 与 uint32_t 都能从 int 隐式构造，
/// 编译器一声不响）。
/// 🔴 `pos`/`nrm` 排在 `age` **之后**（同一条理由：只准往尾部加）。它们是**次级样本表面**的
/// 几何，第 3 段的 spatial 合成锚要用（bias correction 拿**被选样本**去邻居面上求值），
/// 前两段的所有用例不读它们。`combine` 选中时必须与 radiance **一起**搬 —— shader 里
/// `RestirGiStream::PushNormalized` 就是把 `hit` 整栏 + `est.incidence` + `est.tenure`
/// 一起搬，少搬一个就是
/// "权重是 A 的、几何是 B 的"，而它不报错。
struct Res {
	Vec3 radiance{};
	float weightSum = 0.0f;
	uint32_t M = 0u;
	bool has = false;
	uint32_t age = 0u;
	Vec3 pos{};   ///< 次级表面命中点（仅第 3 段合成锚读）
	Vec3 nrm{};   ///< 次级表面法向（同上）
};

Res empty() {
	return {};
}

/// = 规格 §3.1 的 `Make`（`weightSum = 1/p`、`M = 1`、`age = 0`）。
/// @param radiance **裸 L**（B′：调用方**不许**预乘 q）
/// @param pdf      **真立体角密度 p = cosθ/π**（sr⁻¹）；`weightSum = 1/p`（单位 sr）
/// 🔴 两个入参**各自独立**正是 B′ 的形态：radiance 是样本属性、pdf 是"这个样本怎么抽的"。
/// 🔴 而 pdf 的**测度**不是自由的：`restirGiJacobian` 是按 sr⁻¹ 密度推的立体角测度比，
///    `weightSum` 必须带 sr 才乘得对。这条口径的接口判据在「真密度口径的三处落点」那条用例。
Res makeRes(const Vec3& radiance, float pdf) {
	Res r;
	r.radiance = radiance;
	r.weightSum = pdf > 0.0f ? 1.0f / pdf : 0.0f;
	r.M = 1u;
	r.has = true;
	return r;
}

/// 灰度 Lambert 的 `BRDF × cosθ`（↔ `restir_gi.slang::restirGiBrdfTimesNoL` 的**漫反射半边**）。
///
/// Lambert 的 BRDF = `albedo/π`，乘 cosθ 得 `albedo·cosθ/π = albedo · cosToSolidAnglePdf(cosθ)`。
/// 🔴 **本镜像只走这一条特化**（无 GGX、无金属度、visibility = 1）：CPU 侧要再实现一遍 GGX
/// 就是给"两条独立实现"引入第三个容易自己错自己的副本，而 GGX 本体的判据在设备侧
/// （`tests/shaders/restir_gi_algebra.comp.slang` 的 op17 + `test_restir_gi_algebra.cppm` 的
/// CPU 镜像，那条才是逐式对拍）。本文件要钉的是 **reservoir 代数在 BRDF target 下仍然成立**，
/// 而那条定理只吃"t = lum(L⊙b)"这个形状，不吃 b 的具体形式。
/// ⚠ 它同时是"target 与 final 共用同一条 BRDF"这条红线的**镜像形态**：下面 `targetPdf` 与
/// `shadeOutgoing` 吃的是**同一个** `b`，两侧分叉在这份镜像里写不出来。
float brdfTimesNoL(float cosTheta, float albedo) {
	return albedo * cosToSolidAnglePdf(cosTheta);
}

/// = `restirGiTargetPdf`：`t = luminance(L ⊙ brdfTimesNoL)`。
/// @param b 接收面上的 `BRDF·cosθ`（**不是**采样密度！见下面 `runChain` 里两条分开的理由）
/// 🔴 2026-11-11 之前本函数的第二参是密度 `p`（旧 B′ 的 `t = lum(L)·p`）。换成 `b` 之后
/// 两者在 `b = p`（albedo = 1 的灰 Lambert）这一**特化**下逐位相同 —— 本文件既有的那些
/// 闭式全部靠这条特化保持原样，而 `albedo` 参数把它们推广开。
float targetPdf(const Vec3& L, float b) {
	return lum(L) * b;
}

/// = 规格 §3.1 的 `Combine`。`targetPdf` 必须是**本候选**的 t。
/// 🔴 选中时身份（`hit.point`/`hit.facing`）与 `est.incidence`/`est.tenure` 必须**一起**搬
/// （↔ `RestirGiStream::PushNormalized`）：
///    漏搬几何 ⟹ "权重来自 A、几何来自 B"，而 bias correction 与 Jacobian 吃的就是几何。
bool combine(Res& reservoir, const Res& incoming, float random, float targetPdf) {
	const float risWeight = targetPdf * incoming.weightSum * static_cast<float>(incoming.M);
	reservoir.M += incoming.M;
	reservoir.weightSum += risWeight;
	// 🔴 比较符与 shader 同一位（2026-11-14 两条链统一成 `<` ⟹ 边界相等**不换**样本）。
	// 镜像与 shader 唯一可辨的差别在 `random == 0` 且 `risWeight == 0` 那一格（零权重候选会把
	// 已选中的样本换掉）。⚠ 这一格在本文件的闭式用例里**没有专门的读数**（改符后 1249 例全绿
	// 只说明没有用例踩到它，不等于逐条证明不可达）；专门钉它的是 gpu 套件那条"边界并列"用例。
	const bool selected = (random * reservoir.weightSum < risWeight);
	// 🔴 选中时 `age` 必须跟着**样本**走（= incoming 的），不是留旧值：它是"这条历史被连续
	// 复用了多少帧"的血统计数，第 2 段的 age 上限判的就是它。
	if (selected)
		reservoir = Res{incoming.radiance, reservoir.weightSum, reservoir.M, true, incoming.age,
			incoming.pos, incoming.nrm};
	return selected;
}

/// = 规格 §3.1 的 `Finalize`（分子 1，分母 `selectedTargetPdf · M`）。
void finalize(Res& r, float selectedTargetPdf) {
	const float denominator = selectedTargetPdf * static_cast<float>(r.M);
	r.weightSum = (denominator == 0.0f) ? 0.0f : r.weightSum / denominator;
}

/// = `RestirGiStream::Close` 的 bias-corrected 档（分子 `pi`、分母 `piSum · t̂`）。
/// 与上面那条的关系：`finalize(r, t̂)` ⟺ `numerator = 1`、`denominator = t̂·M`。
/// 分母为 0 的处理同上（归 0，不产 inf/NaN）。
void finalizeBiasCorrected(Res& r, float numerator, float denominator) {
	r.weightSum = (denominator == 0.0f) ? 0.0f : r.weightSum * numerator / denominator;
}

/// = `restirGiShade`：`radiance · weightSum`。
/// 🔴 这一项**不是入射 L、也不是出射 radiance**，它就是标准的 `radiance·weightSum`
///    （"逆 PDF 加权后的入射 radiance"）。出射口径在下面的 `shadeOutgoing`。
Vec3 shade(const Res& r) {
	return {r.radiance[0] * r.weightSum, r.radiance[1] * r.weightSum,
		r.radiance[2] * r.weightSum};
}

/// = `restirGiFinalReflectedRadiance`（2026-11-11 标准 BRDF final）：`O = shade(r) ⊙ b̂`。
/// @param bHat 被选样本在**着色那个接收面**上的 `BRDF·cosθ`（↔ `restirGiBrdfTimesNoL`）。
///        传 `1.0f` = 旧 B′ 的 `shade` 本身；传 `cosToSolidAnglePdf(cos)` = 旧 B′ 的
///        `shade·p̂`（albedo = 1 的灰 Lambert 特化，本文件既有闭式走的就是这一档）。
/// 🔴 这一乘是本链"输出**出射** radiance"的**唯一**落点。删掉它（= 直接 `return shade(r)`）
/// ⟹ 掠射像素按 `1/b̂` 飞出去，而消费者已经不再乘 albedo/π ⟹ 整幅 GI 少乘一个 BRDF。
/// 变异红线：`shadeOutgoing(r, b)` 改成 `shade(r)` ⟹ 「输出 = albedo·候选亮度均值」那条锚当场红。
/// ⚠ 名字仍叫 `shadeIncident` 的旧版本已在 2026-11-11 改名；调用点若还写 `shadeIncident`
///   说明那一处没跟着换向（编译器会直接出声，不是靠注释）。
Vec3 shadeOutgoing(const Res& r, float bHat) {
	const Vec3 s = shade(r);
	return {s[0] * bHat, s[1] * bHat, s[2] * bHat};
}

/// 一条像素的完整流程（**标准 BRDF final**）：K 个候选 → 一个 reservoir → **出射** radiance。
/// @param pdfScale 采样密度的**全局**常数因子（1 = 现行口径 `p = cosθ/π`；π = 故意少除一个 π，
///        即退回无量纲 cosθ）。🔴 **2026-11-11 起它不再相消**：target 里含的是 BRDF 而不是 p，
///        `risWeight = t/p` 只剩分母那一个 p ⟹ 输出按 `1/pdfScale` 缩放。旧口径下"改测度口径
///        不动 no-spatial 读数"这条**不再成立**，取而代之的判据见「p 不再相消」那条用例。
/// @param albedo 灰 Lambert 的 albedo（`b = albedo·cosθ/π`）。1 = **逐位复现旧 B′** 的
///        `t = lum(L)·p` + `final = shade·p̂`（本文件既有的那些闭式全走这一档）；
///        一般值的闭式是 `lum(O) = (albedo/pdfScale)·mean_i lum(L_i)`。
/// @param largerWins 🔴 旧 spike 的错法（确定性取最大 target），只给反向锚点用。
Vec3 runChain(const std::vector<Vec3>& Ls, const std::vector<float>& cosines,
	const std::vector<float>& randoms, float pdfScale, float albedo = 1.0f,
	bool largerWins = false) {
	Res res = empty();
	float selectedTargetPdf = 0.0f;
	// 🔴 与 `selectedTargetPdf` **同一条 if 里**更新：两者必须描述同一个候选，否则 final 乘的
	// b̂ 不是 t̂ 里那个 b̂ ⟹ 闭式的约分断掉。这是 B′ 那类记账错在 BRDF 口径下的同一形态
	// （旧口径记的是 p̂，新口径记的是 b̂ —— 换的是量，不是这条记账要求）。
	float selectedBrdf = 0.0f;
	float bestTarget = -1.0f;
	for (size_t i = 0; i < Ls.size(); ++i) {
		// 🔴 **两条分开的旋钮**：密度 p 吃 pdfScale，BRDF 的 b **不**吃。
		// 写成 `b = albedo·cosToSolidAnglePdf(cos)·pdfScale` 就把两个量重新焊成一个，
		// 「p 不再相消」那条判据当场失去区分力（而它正是本刀换来的那条新可观察性）。
		const float p = cosToSolidAnglePdf(cosines[i]) * pdfScale;
		const float b = brdfTimesNoL(cosines[i], albedo);
		const float t = targetPdf(Ls[i], b);
		const bool sel = largerWins
			? (t > bestTarget)                                    // 🔴 旧 spike 的错法（反向锚点用）
			: combine(res, makeRes(Ls[i], p), randoms[i], t);
		if (largerWins) {
			// 复刻 combine 的记账，只把"选中"换成确定性比较（否则两条路径的 M/weightSum 不可比）。
			const Res c = makeRes(Ls[i], p);
			res.M += c.M;
			res.weightSum += t * c.weightSum * static_cast<float>(c.M);
			if (sel) {
				res.radiance = Ls[i];
				res.has = true;
				selectedTargetPdf = t;
				selectedBrdf = b;
				bestTarget = t;
			}
			continue;
		}
		if (sel) {
			selectedTargetPdf = t;
			selectedBrdf = b;
		}
	}
	finalize(res, selectedTargetPdf);
	return shadeOutgoing(res, selectedBrdf);
}

/// **旧方案 A** 的同一条流程：BRDF **折进 radiance**（`f = L⊙b`）、final **不**再乘 b̂。
///
/// 🔴 它**不是**当前实现，别拿它当规格去改 shader。它唯一的用途 = 给「B′ 与 A 等价」那条锚
/// 当**独立参照**：两条路线各自算一边、互不共享 radiance/final 那两步，所以"删掉 `⊙ b̂`"或
/// "target 里漏 b"这类单边变异只会让现行那一侧动，锚就红。
/// ⚠ 本用例同时断言 A 自己满足闭式（阳性锚点）—— 否则"把 A 也写成错版"能让锚恒真。
Vec3 runChainA(const std::vector<Vec3>& Ls, const std::vector<float>& cosines,
	const std::vector<float>& randoms, float pdfScale, float albedo = 1.0f) {
	Res res = empty();
	float selectedTargetPdf = 0.0f;
	for (size_t i = 0; i < Ls.size(); ++i) {
		const float p = cosToSolidAnglePdf(cosines[i]) * pdfScale;
		const float b = brdfTimesNoL(cosines[i], albedo);
		const Vec3 f{Ls[i][0] * b, Ls[i][1] * b, Ls[i][2] * b};
		const float t = lum(f);  // = lum(L⊙b)，与现行的 lum(L)·b 只差 float 结合顺序
		if (combine(res, makeRes(f, p), randoms[i], t))
			selectedTargetPdf = t;
	}
	finalize(res, selectedTargetPdf);
	return shade(res);  // A 的 radiance 自带 b̂，final 什么都不乘
}

/// 与 `runChain` 同一条流程，但**只有 `weightSum` 侧的 p 少乘一个全局常数 s**（target 侧不动）。
/// 唯一的用途 = 给「两处测度必须一致」那条反向用例当被测变异体（它不是任何一种合法实现）。
/// 🔴 在 BRDF 口径下它偏 `1/s`：`risWeight = t/(p/s)` 分子多一个 s，而 `t̂` 里没有 s。
/// （旧 B′ 口径下"target 侧乘一个全局 s"会完全相消、拿它当变异体测不出东西；那一档已随
///  口径一起作废，现在**两侧各自乘 s 都测得出**，见「p 不再相消」那条。）
Vec3 runChainInconsistentWeightSum(const std::vector<Vec3>& Ls, const std::vector<float>& cosines,
	const std::vector<float>& randoms, float weightScale, float albedo = 1.0f) {
	Res res = empty();
	float selectedTargetPdf = 0.0f;
	float selectedBrdf = 0.0f;
	for (size_t i = 0; i < Ls.size(); ++i) {
		const float p = cosToSolidAnglePdf(cosines[i]);
		Res c = makeRes(Ls[i], p);
		c.weightSum /= weightScale;  // 🔴 只有 weightSum 侧跟着改（= 它吃的是 p/weightScale）
		const float b = brdfTimesNoL(cosines[i], albedo);
		const float t = targetPdf(Ls[i], b);  // target 侧**没**跟着改
		if (combine(res, c, randoms[i], t)) {
			selectedTargetPdf = t;
			selectedBrdf = b;
		}
	}
	finalize(res, selectedTargetPdf);
	return shadeOutgoing(res, selectedBrdf);
}

/// 与 `runChain` 同一条流程，但 **target 整个漏掉 BRDF**（`t = lum(L)`），而 final 照乘 b̂。
/// 第二个被测变异体：它是这一刀之后最自然的那一种"顺手简化"（radiance 已经是裸 L，
/// `lum(radiance)` 看着就是 target），而它让 target 与**材质和朝向都无关**
/// ⟹ 复用退化成"哪个亮选哪个"，金属/粗糙/暗墙亮墙在重采样眼里一模一样。
Vec3 runChainTargetWithoutBrdf(const std::vector<Vec3>& Ls, const std::vector<float>& cosines,
	const std::vector<float>& randoms) {
	Res res = empty();
	float selectedTargetPdf = 0.0f;
	float selectedBrdf = 0.0f;
	for (size_t i = 0; i < Ls.size(); ++i) {
		const float p = cosToSolidAnglePdf(cosines[i]);
		const float t = lum(Ls[i]);  // 🔴 漏了 `* b`
		if (combine(res, makeRes(Ls[i], p), randoms[i], t)) {
			selectedTargetPdf = t;
			selectedBrdf = brdfTimesNoL(cosines[i], 1.0f);
		}
	}
	finalize(res, selectedTargetPdf);
	return shadeOutgoing(res, selectedBrdf);
}

/// 独立算出的期望亮度：`mean_i lum(L_i)`。**不经过 reservoir 的任何一步** —— 这是
/// 「期望值出处独立于被测实现」的落点（断言的是定理，不是实现的自述）。
float meanLuminance(const std::vector<Vec3>& Ls) {
	double acc = 0.0;
	for (const auto& L : Ls)
		acc += lum(L);
	return static_cast<float>(acc / static_cast<double>(Ls.size()));
}

constexpr size_t kK = 4;  ///< 与 `restir_init.comp.slang::kInitialCandidates` 同一个 K。

/// 剥掉 `//` 行注释与 `/* */` 块注释（源树对账只准管**代码**，不准管散文——本项目的 shader
/// 文件头大量拿"第二个 π 出处"举反面例子，不剥就会把散文判成代码。先例 =
/// `test_rtgi_sky_nee_estimator.cppm` 的同名 helper）。
std::string stripComments(const std::string& text) {
	std::string out;
	out.reserve(text.size());
	for (size_t i = 0; i < text.size();) {
		if (text.compare(i, 2, "//") == 0) {
			while (i < text.size() && text[i] != '\n')
				++i;
			continue;
		}
		if (text.compare(i, 2, "/*") == 0) {
			const size_t end = text.find("*/", i + 2);
			i = (end == std::string::npos) ? text.size() : end + 2;
			continue;
		}
		out.push_back(text[i++]);
	}
	return out;
}

/// 一行里还有**乘除意义上的字面数字**吗（信号档扫描用）。
/// 先把 `int2` / `int3` / `int4` 这类向量构造摘掉（它们的数字是**分量个数**，不是倍数），
/// 再找 `* 数字` / `/ 数字`：`px * 2`、`q / 2` 会被抓，而 `min(rtgiSignalFullPix(px),
/// int2(int(push.fullW) - 1, ...))`（减法里的 `- 1` 是 clamp 边界）与
/// `clamp(i * int(push.downscale), ...)`（乘的是运行时值）都不会。
bool hasAnyLiteralTier(std::string line) {
	for (const auto* vec : {"int2", "int3", "int4"}) {
		for (size_t pos = line.find(vec); pos != std::string::npos; pos = line.find(vec, pos))
			line.replace(pos, 4, "____");
	}
	for (size_t i = 0; i + 1 < line.size(); ++i) {
		const auto nextChar = [&](size_t at) {
			return at < line.size() && line[at] >= '0' && line[at] <= '9';
		};
		if (line[i] != '*' && line[i] != '/')
			continue;
		if (nextChar(i + 1) || nextChar(i + 2))
			return true;
	}
	return false;
}

/// 把源文件按行切开（只用于"逐行找某个变量的声明行"，不做语法分析）。
std::vector<std::string> splitLines(const std::string& text) {
	std::vector<std::string> out;
	std::stringstream ss(text);
	for (std::string line; std::getline(ss, line);)
		out.push_back(line);
	return out;
}

/// 读 shader 源文件（源树对账用；`KDX_SHADER_SRC_DIR` 由 tests/CMakeLists.txt 注入）。
std::string readShader(const std::string& file) {
	return Knodax::file_io::readText(std::string(KDX_SHADER_SRC_DIR) + "/" + file).value_or("");
}

/// 源树路径解析：字面路径在就直接用；不在则**按基名在 `kdx/` 下递归找，要求唯一命中**。
/// 为什么要有第二层：2026-11-12 引擎四库把 `kdx/` 根下的模块按层搬进
/// `kdx/{base,gfx,scene,frame,app}/`，而本文件的判据是"读源码文本数命中"——路径拼空时
/// `ifstream` 静默给回空串，于是"必须含 X"红（能发现），"必须不含 Y"**恒真**（发现不了）。
/// 所以这里对**零命中与多命中一律 CHECK 红**：把"读空"从静默降级变成出声失败；多命中
/// （同名两份）按基名读到的可能是另一个文件，同样不许蒙。
/// 非 `kdx/` 的引用（`configs/runtime.lua`）不兜——那些路径不随分层搬迁变。
std::filesystem::path repoPath(const std::string& rel) {
	const std::filesystem::path root = std::string(KDX_MODULE_SRC_DIR) + "/..";
	std::filesystem::path lit = root / rel;
	if (std::filesystem::exists(lit))
		return lit;
	if (rel.rfind("kdx/", 0) != 0)
		return lit;  // 让它空下去，由调用侧的 REQUIRE/MESSAGE 点名
	const std::string name = rel.substr(rel.find_last_of('/') + 1);
	std::vector<std::string> hits;
	for (const auto& e : std::filesystem::recursive_directory_iterator(root / "kdx"))
		if (e.is_regular_file() && e.path().filename().string() == name)
			hits.push_back(e.path().string());
	CHECK_MESSAGE(hits.size() == 1, "源树定位 " << name << " 在 kdx/ 下命中 " << hits.size()
		<< " 枚（须恰好 1 枚：0 = 判据在读空文件，≥2 = 名字有歧义）");
	return hits.size() == 1 ? std::filesystem::path{hits[0]} : std::filesystem::path{};
}

/// 读**源树里任意**文件（`KDX_MODULE_SRC_DIR` = <root>/kdx，其父目录 = 仓库根）。
/// 与 `readShader` 的区别只是基准目录：本文件要读 `configs/runtime.lua` 与 `kdx/*.cppm`。
std::string readRepoFile(const std::string& rel) {
	return Knodax::file_io::readText(repoPath(rel)).value_or("");
}

/// 读 `render_graph` 的**整个接口面**（主接口 + `:model` 接口分区）并拼接。
///
/// 为什么要两份一起读：2026-12-08 的 `:model` 拆分（长程计划 §4 P1-b / §7 T2）把类型与
/// 纯 inline 名字函数（`restirResolveImageNames` / `rtgiDenoiseSignalNames`
/// / `kRtgiDenoiseAtrousRounds` / `rtgiAtrousLenName` / `rtgiHitDistName`
/// / `rtgiFixedVarianceName` …）搬进接口分区，而另一些锚点要找的东西（装饰器与图事实谓词的
/// **声明**）仍住主接口。只读一份 = 覆盖面静默减半：「必须含 X」会红（能发现），
/// 「必须不含 Y」**恒真**（发现不了）——正是 `repoPath` 那条注释登记的同一类假绿。
///
/// 拼接**不放宽任何一条判据**：本文件对这两份文本用的每个 needle 在拼接后的计数与拆分前
/// 逐条相等（`countAll(...) == 1` 那几条在两份里各只命中 1 处），而 `== 0` 那几条从此同时
/// 覆盖两份文件（把已搬走的符号抄回主接口也会红）。分隔线本身是 `//` 注释 ⟹ 调用侧
/// `stripComments` 之后不残留。
std::string readRenderGraphSource() {
	return readRepoFile("kdx/scene/render_graph/render_graph.cppm")
		+ "\n// ── 上 = render_graph 主接口｜下 = render_graph:model 分区 ──\n"
		+ readRepoFile("kdx/scene/render_graph/render_graph_model.cppm");
}

/// 从 lua 文本里取 `key = value` 那一行的值（去尾逗号、去空白）。
/// 🔴 **跳过注释行**：本仓的注释里满是键名与**旧值**（"默认 **0** = k4n" 这种历史论证），
/// 不跳注释就会读到被推翻的那个数 —— 那正是"测试跟着注释漂"的形态。
std::string luaValue(const std::string& lua, std::string_view key) {
	std::string out;
	std::istringstream in(lua);
	for (std::string line; std::getline(in, line);) {
		const size_t b = line.find_first_not_of(" \t");
		if (b == std::string::npos)
			continue;
		if (line.compare(b, 2, "--") == 0)
			continue;  // 整行注释
		if (line.compare(b, key.size(), key) != 0)
			continue;
		size_t c = b + key.size();
		while (c < line.size() && (line[c] == ' ' || line[c] == '\t'))
			++c;
		if (c >= line.size() || line[c] != '=')
			continue;  // `restir` 是 `restir_history` 的前缀 ⟹ 必须验等号
		++c;
		while (c < line.size() && (line[c] == ' ' || line[c] == '\t'))
			++c;
		const size_t e = line.find_first_of(",--", c);
		out = line.substr(c, (e == std::string::npos ? line.size() : e) - c);
		while (!out.empty() && (out.back() == ' ' || out.back() == '\t' || out.back() == '\r'))
			out.pop_back();
	}
	return out;
}

int countAll(const std::string& text, const std::string& needle) {
	int n = 0;
	for (size_t pos = text.find(needle); pos != std::string::npos; pos = text.find(needle, pos + 1))
		++n;
	return n;
}

/// 取源文本里**第一条**含 `token` 的行（已剥注释，去行首尾空白）。
/// 为什么要它而不是 `find(needle)`：钉"某一行里的值"要先把那一行切出来（⑤ 的档位判据），
/// 而反向判据"这一行里不许出现别的名字"必须有行边界——全文 `find` 会把隔壁行的在场算成违规。
/// 找不到返回空串 —— 调用点必须 REQUIRE/MESSAGE 非空：`find` 在空串上恒假、"不许出现 X"恒真，
/// 后者正是本项目反复抓到的静默降级形态。
std::string lineWithToken(const std::string& text, std::string_view token) {
	std::istringstream in(text);
	for (std::string line; std::getline(in, line);) {
		if (line.find(token) == std::string::npos)
			continue;
		const size_t b = line.find_first_not_of(" \t\r");
		const size_t e = line.find_last_not_of(" \t\r");
		return b == std::string::npos ? std::string{} : line.substr(b, e - b + 1);
	}
	return {};
}

/// 切出**剥掉注释之后**的源码里某个函数的函数体（从签名后的第一个 `{` 起、到大括号配平）。
/// 签名找不到时返回空串 —— 调用点必须 `REQUIRE` 它非空，否则"函数体里不许出现 X"这类判据
/// 会因为切到一个空串而恒真（本项目反复撞到的那种假绿形态）。
std::string functionBody(const std::string& text, const std::string& signature) {
	const size_t at = text.find(signature);
	if (at == std::string::npos)
		return {};
	const size_t body = text.find('{', at);
	if (body == std::string::npos)
		return {};
	int depth = 0;
	for (size_t i = body; i < text.size(); ++i) {
		if (text[i] == '{')
			++depth;
		else if (text[i] == '}' && --depth == 0)
			return text.substr(body, i - body + 1);
	}
	return {};
}

/// 门关 / legacy 那条时域路径（2026-11-19 噪点批起 `rtgi_denoise_temporal` 有**两条完整路径**：
/// 交付臂走 `denoiseTemporalBilinear`，门关/legacy 留在 `main` 的 else 支）。返回从 `else if (all(prevPx
/// ...` 起到文件末的那段。
/// 🔴 判"一条路径之内"的次序与"每档恰几处"时必须先切到这里：整文件 find 会先撞上交付臂那个
/// 函数（它排在 `main` 之前）⟹ 次序判据退化成"两条路径之间"的次序（假绿），而计数判据整体
/// 翻倍（假红）。两条路径**各自**过同一条判据，比"整文件一次"更强。
std::string denoiseLegacyPath(const std::string& temporal) {
	const size_t at = temporal.find("else if (all(prevPx >= int2(0, 0))");
	return at == std::string::npos ? std::string{} : temporal.substr(at);
}

/// 交付臂那条时域路径的函数体。函数签名改了要**同步这里**，不许把判据删掉了事。
std::string denoiseBilinearPath(const std::string& temporal) {
	return functionBody(temporal,
		"DenoiseTemporalMixed denoiseTemporalBilinear(int2 px, float3 cur, float4 m2Cur, float viewZCur,");
}

/// 剥注释后的文本里**还有内容的行**（去空白行）；用来做"这一态的文本长什么样"的指纹。
/// 指纹为什么够：B′ 钉的是"OFF 态的文本不许动"，而"动了"必然反映到行数 / 行内容上；
/// 期望指纹在 2026-11-20 由当时的基线原文实测得到（口径 = `stripComments` 之后逐行去空白、
/// 非空行以 `|` 连接）。**要换值必须同时换两枚逐位截图锚的判定**，见那条 TEST_CASE 的红线声明。
std::string nonBlankLines(const std::string& text) {
	std::string out;
	std::istringstream in(text);
	for (std::string line; std::getline(in, line);) {
		const size_t b = line.find_first_not_of(" \t\r");
		if (b == std::string::npos)
			continue;
		const size_t e = line.find_last_not_of(" \t\r");
		if (!out.empty())
			out += "|";
		out += line.substr(b, e - b + 1);
	}
	return out;
}

/// 在文本里找**整词**（前后不是标识符字符）出现次数。
/// 🔴 为什么不用 `find`：2026-11-20 实测「门关臂不许含 `rC`」这条判据用 `find` 是【假红】——
///   基线原文里 `rC` 作为 `varC` 的子串就出现 2 处（`rtgi_atrous.comp.slang` 的方差行）。
///   短符号名（两三个字符）当禁词时必须整词匹配，否则禁词表里每一个短名字都是一颗定时假红。
int countToken(const std::string& text, std::string_view token) {
	auto isNameChar = [](char c) {
		return c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
	};
	int n = 0;
	for (size_t at = text.find(token); at != std::string::npos; at = text.find(token, at + 1)) {
		const bool leftOk = at == 0 || !isNameChar(text[at - 1]);
		const size_t end = at + token.size();
		const bool rightOk = end >= text.size() || !isNameChar(text[end]);
		if (leftOk && rightOk)
			++n;
	}
	return n;
}

/// 取 shader 文本里 `<name> = <数>;` 那一行的数（`static const` 声明的常数）。
/// 🔴 为什么要有它：本文件一度把图案的三个常数**手抄**成镜像参数（注释里写"↔ kTemporalDisc…"
/// 表示"我对应手抄的那份"）—— 手抄的副本不承重：2026-11-13 变异实测「shader 半径 2→1」时，
/// 镜像那批绑在 R=2 上的性质期望**一条都不红**（可达纹素、退化率各算各的），只有源树锚点红。
/// 项目哲学第 1 条说的就是这个：单一来源不承重，**访问路径吃掉那个来源**才承重。
/// **跳过注释行**（理由同 `luaValue`：注释里满是被推翻的旧值），并验等号、验整词 —— 否则
/// `k <= kTemporalDiscSamples` 这种比较式会被当成赋值。取不到返回 false，由调用侧点名，
/// 不许在这里代一个默认值（那等于把"读空"重新变回静默降级）。
bool slangNum(const std::string& src, std::string_view name, double& out) {
	std::istringstream in(src);
	for (std::string line; std::getline(in, line);) {
		const size_t b = line.find_first_not_of(" \t");
		if (b == std::string::npos)
			continue;
		if (line.compare(b, 2, "//") == 0)
			continue;  // 整行注释
		const size_t k = line.find(name, b);
		if (k == std::string::npos)
			continue;
		if (k > b) {
			const char prev = line[k - 1];
			const bool glued = (prev >= 'a' && prev <= 'z') || (prev >= 'A' && prev <= 'Z')
				|| (prev >= '0' && prev <= '9') || prev == '_';
			if (glued)
				continue;  // 前缀撞上更长的名字（`kDiscSamples` 不许吃 `kDiscSamplesExtra`）
		}
		size_t c = k + name.size();
		while (c < line.size() && (line[c] == ' ' || line[c] == '\t'))
			++c;
		if (c >= line.size() || line[c] != '=')
			continue;  // 比较式里没有等号
		++c;
		while (c < line.size() && (line[c] == ' ' || line[c] == '\t'))
			++c;
		const size_t e = line.find_first_of(";,\r", c);
		const std::string tok = line.substr(c, (e == std::string::npos ? line.size() : e) - c);
		try {
			out = std::stod(tok);
		} catch (...) {
			continue;
		}
		return true;
	}
	return false;
}

}  // namespace

// ── 量具自检（变异红线 ⑦）──────────────────────────────────────────────────────────────
// 本文件的每一条结论都建立在「lum 是那个亮度」「Lcg 给的数确实在 [0,1) 且逐位可重」上。
// 测试代码的 bug 和被测代码的 bug 症状一模一样 ⟹ 先把量具自己钉一遍。
TEST_CASE("restir gi 量具自检：亮度定义与采样器") {
	// 亮度系数的定义性判据：Rec.709 对纯红/绿/蓝给各自的系数，且和为 1（白 = 1）。
	const float lumaR = lum(Vec3{1.0f, 0.0f, 0.0f});
	const float lumaG = lum(Vec3{0.0f, 1.0f, 0.0f});
	const float lumaB = lum(Vec3{0.0f, 0.0f, 1.0f});
	const float lumaWhite = lum(Vec3{1.0f, 1.0f, 1.0f});
	CHECK(lumaR == doctest::Approx(0.2126).epsilon(1e-6));
	CHECK(lumaG == doctest::Approx(0.7152).epsilon(1e-6));
	CHECK(lumaB == doctest::Approx(0.0722).epsilon(1e-6));
	CHECK(lumaWhite == doctest::Approx(1.0).epsilon(1e-6));
	// 齐次性（lum 是线性泛函）：(★) 的推导吃这一条。
	const Vec3 v{0.3f, 0.7f, 0.5f};
	const Vec3 v2{2.0f * v[0], 2.0f * v[1], 2.0f * v[2]};
	const float scaled = lum(v2);
	const float expect2 = 2.0f * lum(v);
	CHECK(scaled == doctest::Approx(expect2).epsilon(1e-6));

	// Lcg 逐位可重 + 落在 [0,1)。写死种子 = 本文件全部判据的确定性来源。
	Lcg a(20261108u);
	Lcg b(20261108u);
	std::array<double, 8> xs{};
	for (auto& x : xs)
		x = a.uniform01();
	for (const double x : xs) {
		CHECK(x >= 0.0);
		CHECK(x < 1.0);
		CHECK(b.uniform01() == x);  // 🔴 逐位相等（不是 Approx）：确定性判据不许有容差
	}
	// 反向锚点：换种子必须给出**不同**的序列 —— 否则上面那条"逐位可重"是常数函数的可重。
	Lcg c(20261109u);
	CHECK(c.uniform01() != xs[0]);
}

// ── 推论 ②：常数天空 L=1、无几何 ⟹ 输出 L **等于** 1（任务书点名的解析用例）────────────
TEST_CASE("restir gi 常数天空 L=1 输出恰为 1") {
	// 候选全同（全 miss 到常数天空）⟹ (★) 里 L̂ = L̄ = 1，分母分子同一个数。
	// 🔴 这条**只**验"常数输入下归一化不自欺"：它对变异红线 ①② 是钝的（所有 t 相同，
	// 拿哪个 t 归一化都一样、选中谁都一样）。所以它必须与下面两条变亮度用例并列，
	// 不能单独作为"reservoir 数学已验"的依据 —— 这正是旧 spike 看起来已完工的地方。
	const std::vector<Vec3> Ls(kK, Vec3{1.0f, 1.0f, 1.0f});
	Lcg rng(777u);
	float worst = 0.0f;
	for (int trial = 0; trial < 4000; ++trial) {
		std::vector<float> cosines(kK), randoms(kK);
		for (size_t i = 0; i < kK; ++i) {
			// 余弦加权采样的 cosθ ∈ (0,1]（0 会让 1/pdf 溢出，真采样器给不出 0）。
			cosines[i] = static_cast<float>(rng.uniform(1e-3, 1.0));
			randoms[i] = static_cast<float>(rng.uniform01());
		}
		const Vec3 L = runChain(Ls, cosines, randoms, 1.0f);
		for (size_t c = 0; c < 3; ++c)
			worst = std::max(worst, std::abs(L[c] - 1.0f));
	}
	CHECK(worst < 1e-5f);  // float32 舍入量级（实测 1.2e-7），不是"统计上接近"
}

// ── 推论 ②：几何-only 已知 baseColor ⟹ 输出恰为该颜色（任务书点名的第二个解析用例）────
TEST_CASE("restir gi 常数 baseColor 输出恰为该颜色") {
	// 与上一条同一条定理、**不同**的色度（上一条是全 1，本条故意用非灰：色度错在灰场上
	// 会被"亮度对"掩盖，非灰场才暴露"色度取自哪个候选"）。
	const Vec3 C{0.731f, 0.214f, 0.556f};
	const std::vector<Vec3> Ls(kK, C);
	Lcg rng(31337u);
	float worst = 0.0f;
	for (int trial = 0; trial < 4000; ++trial) {
		std::vector<float> cosines(kK), randoms(kK);
		for (size_t i = 0; i < kK; ++i) {
			cosines[i] = static_cast<float>(rng.uniform(1e-3, 1.0));
			randoms[i] = static_cast<float>(rng.uniform01());
		}
		const Vec3 L = runChain(Ls, cosines, randoms, 1.0f);
		for (size_t c = 0; c < 3; ++c)
			worst = std::max(worst, std::abs(L[c] - C[c]));
	}
	CHECK(worst < 1e-5f);
}

// ── 推论 ①：lum(L_out) = mean_i lum(L_i) 逐像素精确（本段的**主判据**）─────────────────
TEST_CASE("restir gi 输出亮度等于候选亮度均值") {
	// 变亮度、变色度的候选集 ⟹ 变异红线 ①（Finalize 拿错 t）在这里红：错版给
	// `L̂·mean/t_last`，与 `mean` 差一个随机比例（不是千分位的事）。
	Lcg rng(20261108u);
	float worstRel = 0.0f;
	int nonTrivial = 0;  // 前提守卫：全零候选集会让"相对误差"变成 0/0 恒真
	for (int trial = 0; trial < 4000; ++trial) {
		std::vector<Vec3> Ls(kK);
		std::vector<float> cosines(kK), randoms(kK);
		for (size_t i = 0; i < kK; ++i) {
			Ls[i] = {static_cast<float>(rng.uniform(0.0, 3.0)),
				static_cast<float>(rng.uniform(0.0, 3.0)),
				static_cast<float>(rng.uniform(0.0, 3.0))};
			cosines[i] = static_cast<float>(rng.uniform(1e-3, 1.0));
			randoms[i] = static_cast<float>(rng.uniform01());
		}
		const float expect = meanLuminance(Ls);
		if (expect <= 1e-3f)
			continue;  // 亮度接近 0 的样本对"相对误差"没有信息量，跳过而不是放宽容差
		++nonTrivial;
		const Vec3 L = runChain(Ls, cosines, randoms, 1.0f);
		worstRel = std::max(worstRel, std::abs(lum(L) - expect) / expect);
	}
	// 🔴 前提守卫（skill kdx-test-discipline：对空集合的断言要加前提守卫）。
	CHECK(nonTrivial > 3000);
	CHECK(worstRel < 1e-4f);  // float32 相对舍入量级（实测 4.8e-7 绝对）
}

// ── 契约核对 A：**采样密度的全局常数不再相消**（2026-11-11 标准 BRDF target 换来的判据）─────
//
// 🔴 **本条与它替代的那条方向相反**，读代码时别顺着旧直觉走。
// 旧 B′（target = `lum(L)·p`）下，p 在 `risWeight = t/p` 的分子分母各出现一次 ⟹ 任意全局常数
// 完全相消，本文件**当时**只能断言"改 π 口径不动输出"。
// 现行（target = `lum(L⊙b)`）下，p **只**在 `weightSum = 1/p` 出现一次 ⟹ 密度整体乘 s 让输出
// 按 `1/s` 缩放。这不是回归，是**新增的可观察性**：测度口径写错从"只能在源树上钉"变成
// "输出面上就看得见"。
//
// 三条断言各钉一件事：
//  ① 密度乘 s ⟹ 输出恰为 `1/s` 倍（**逐通道**，不是亮度层）。选中判据两边同步缩放
//    （`risWeight` 与 `weightSum` 都含同一个 `1/s`）⟹ 选中的是**同一个候选**，
//    所以这个 `1/s` 是精确比例而不是统计比例。
//  ② BRDF 乘 a ⟹ 输出恰为 `a` 倍。这是**能量守恒**的机器形式：BRDF 在 target 里进、在 final
//    里再进，而 `t̂` 把它约掉一次 ⟹ 净效果恰好一次（多乘 = `a²`，漏乘 = 常数）。
//  ③ `albedo = 0` ⟹ 输出恰为 0（反向半边：target 与 final 都吃 b，b=0 时整条链归零）。
//    这一条同时是"final 有没有偷偷乘一个与 b 无关的常数"的判据。
//
// 变异红线：
//  · 有人把 target 改回 `lum(L)·p`（旧 B′ 形态）→ ①当场绿不了（又相消了）。
//  · 有人把 final 的 b̂ 换成 p̂（两者在 albedo=1 时**数值不同**：b = cos/π = p，所以这一条
//    在 albedo=1 分不开 —— ②的 albedo≠1 那一档才是它的判据）。
//  · 把 `RestirGiStream::Push` 的 `1.0/pdf` 改成 `1.0` → ①红（`1/s` 这个比例整个消失）。
TEST_CASE("restir gi 采样密度的全局常数**不再**相消：密度乘 s ⟹ 输出偏 1/s；BRDF 乘 a ⟹ 输出乘 a") {
	// ── ① 密度侧 ──
	Lcg rng(555u);
	float worstScale = 0.0f;
	float worstAbs = 0.0f;
	for (int trial = 0; trial < 3000; ++trial) {
		std::vector<Vec3> Ls(kK);
		std::vector<float> cosines(kK), randoms(kK);
		for (size_t i = 0; i < kK; ++i) {
			Ls[i] = {static_cast<float>(rng.uniform(0.0, 3.0)),
				static_cast<float>(rng.uniform(0.0, 3.0)),
				static_cast<float>(rng.uniform(0.0, 3.0))};
			cosines[i] = static_cast<float>(rng.uniform(1e-2, 1.0));
			randoms[i] = static_cast<float>(rng.uniform01());
		}
		// s = π = "把 /π 撤掉、退回无量纲 cos"那个变异。旧口径下它与 s=1 **逐位相同**，
		// 现行口径下它必须把输出整体缩小 π 倍。
		const Vec3 scaled = runChain(Ls, cosines, randoms, kPi);
		const Vec3 plain = runChain(Ls, cosines, randoms, 1.0f);
		for (size_t c = 0; c < 3; ++c) {
			worstAbs = std::max(worstAbs, std::abs(plain[c]));
			if (std::abs(plain[c]) < 1e-3f)
				continue;  // 前提守卫：0 附近"比例对不对"没有信息量
			worstScale = std::max(worstScale,
				std::abs(scaled[c] * kPi - plain[c]) / std::abs(plain[c]));
		}
	}
	CHECK(worstScale < 1e-4f);  // 实测 float32 舍入量级（选中同一个候选 ⟹ 是精确比例）
	// 🔴 阳性锚点：上面那条是**相对**误差，若两条同时归零它恒真。这里判"输出确实非零"。
	CHECK(worstAbs > 1.0f);
	MESSAGE("【读数】密度整体乘 π 后输出与正确版的最大相对差 = " << worstScale
		<< "（判据 1e-4 —— 偏 1/π，而不是相消）；正确版最大通道值 = " << worstAbs);

	// ── ② BRDF 侧（能量守恒）──
	Lcg rng2(558u);
	float worstAlbedo = 0.0f;
	float worstAlbedoAbs = 0.0f;
	for (int trial = 0; trial < 3000; ++trial) {
		std::vector<Vec3> Ls(kK);
		std::vector<float> cosines(kK), randoms(kK);
		for (size_t i = 0; i < kK; ++i) {
			Ls[i] = {static_cast<float>(rng2.uniform(0.0, 3.0)),
				static_cast<float>(rng2.uniform(0.0, 3.0)),
				static_cast<float>(rng2.uniform(0.0, 3.0))};
			cosines[i] = static_cast<float>(rng2.uniform(1e-2, 1.0));
			randoms[i] = static_cast<float>(rng2.uniform01());
		}
		constexpr float kA = 0.317f;  // 任取一个非 1、非 0 的 albedo（1 分不出乘没乘）
		const Vec3 a1 = runChain(Ls, cosines, randoms, 1.0f, 1.0f);
		const Vec3 a2 = runChain(Ls, cosines, randoms, 1.0f, kA);
		for (size_t c = 0; c < 3; ++c) {
			worstAlbedoAbs = std::max(worstAlbedoAbs, std::abs(a1[c]));
			if (std::abs(a1[c]) < 1e-3f)
				continue;
			worstAlbedo = std::max(worstAlbedo,
				std::abs(a2[c] - kA * a1[c]) / std::abs(a1[c]));
		}
	}
	CHECK(worstAlbedo < 1e-4f);
	CHECK(worstAlbedoAbs > 1.0f);  // 阳性锚点（同上）
	// 亮度层的闭式（独立出处，不经任何一步实现）：`lum(O) = albedo · mean_i lum(L_i)`。
	// 与上面那条**不重复**：上面判"两条实现成比例"，这条判"比例的绝对刻度对不对"
	// —— 只有它能把"两侧各乘一次 albedo"（成比例但刻度错）分开。
	Lcg rng3(559u);
	float worstEnergy = 0.0f;
	int nonTrivialEnergy = 0;
	for (int trial = 0; trial < 3000; ++trial) {
		std::vector<Vec3> Ls(kK);
		std::vector<float> cosines(kK), randoms(kK);
		for (size_t i = 0; i < kK; ++i) {
			Ls[i] = {static_cast<float>(rng3.uniform(0.0, 3.0)),
				static_cast<float>(rng3.uniform(0.0, 3.0)),
				static_cast<float>(rng3.uniform(0.0, 3.0))};
			cosines[i] = static_cast<float>(rng3.uniform(1e-2, 1.0));
			randoms[i] = static_cast<float>(rng3.uniform01());
		}
		constexpr float kA = 0.317f;
		const float mean = meanLuminance(Ls);
		if (mean <= 1e-3f)
			continue;
		++nonTrivialEnergy;
		const Vec3 O = runChain(Ls, cosines, randoms, 1.0f, kA);
		worstEnergy = std::max(worstEnergy, std::abs(lum(O) - kA * mean) / (kA * mean));
	}
	CHECK(nonTrivialEnergy > 2000);
	CHECK(worstEnergy < 1e-4f);
	MESSAGE("【读数】lum(O) vs albedo·mean_i lum(L_i) 最大相对差 = " << worstEnergy
		<< "（判据 1e-4，(★std) 的能量守恒半边）");

	// ── ③ albedo = 0 ⟹ 输出恰为 0（反向半边，且判的是**逐位** 0 不是"接近 0"）──
	{
		std::vector<Vec3> Ls = {Vec3{1.0f, 2.0f, 3.0f}, Vec3{0.5f, 0.25f, 1.5f},
			Vec3{2.0f, 1.0f, 0.125f}, Vec3{0.75f, 3.0f, 2.0f}};
		std::vector<float> cosines = {0.9f, 0.4f, 0.75f, 0.02f};
		std::vector<float> randoms = {0.1f, 0.9f, 0.5f, 0.3f};
		// 前提自证：同一个输入在 albedo=1 时输出**非零**，否则"albedo=0 给 0"是空集上的真。
		const Vec3 lit = runChain(Ls, cosines, randoms, 1.0f, 1.0f);
		REQUIRE(lum(lit) > 1.0f);
		const Vec3 dark = runChain(Ls, cosines, randoms, 1.0f, 0.0f);
		CHECK(dark[0] == 0.0f);
		CHECK(dark[1] == 0.0f);
		CHECK(dark[2] == 0.0f);
	}

	// 🔴 反向用例：**两处测度不一致 ⟹ 结果必须改变**。
	// 变异做在 **weightSum 侧**（`1/(p·s)`）而 target 侧不动。做法：weightSum 写 `1/(p·2)`
	// 而 target 仍吃同一个 b ⟹ 偏 1/2（`risWeight` 分子多一个 2，而 `t̂` 里没有）。
	// ⚠ 旧口径下"只在 target 侧乘常数"会完全相消、拿它当变异体测不出东西；现行口径下
	//   **两侧各自乘都测得出**（target 侧偏 s、weightSum 侧偏 1/s），本条只钉后者，
	//   前者由上面 ① 钉。
	Lcg rng4(556u);
	float worstIncons = 0.0f;
	for (int trial = 0; trial < 2000; ++trial) {
		std::vector<Vec3> Ls(kK);
		std::vector<float> cosines(kK), randoms(kK);
		for (size_t i = 0; i < kK; ++i) {
			Ls[i] = {static_cast<float>(rng4.uniform(0.0, 3.0)),
				static_cast<float>(rng4.uniform(0.0, 3.0)),
				static_cast<float>(rng4.uniform(0.0, 3.0))};
			cosines[i] = static_cast<float>(rng4.uniform(1e-2, 1.0));
			randoms[i] = static_cast<float>(rng4.uniform01());
		}
		const Vec3 a = runChain(Ls, cosines, randoms, 1.0f);
		const Vec3 b = runChainInconsistentWeightSum(Ls, cosines, randoms, 2.0f);
		for (size_t c = 0; c < 3; ++c)
			worstIncons = std::max(worstIncons, std::abs(a[c] - b[c]));
	}
	// 偏 1/s = 1/2，而候选亮度量级 0..3 ⟹ 绝对差是个位数（读数见下面 MESSAGE），不是千分位的事。
	CHECK(worstIncons > 1.0f);
	MESSAGE("【读数】两处测度不一致（weightSum 侧少乘 2）最大绝对差 = " << worstIncons
		<< "（判据 >1）");

	// 🔴 第二个变异体：**target 整个漏掉 BRDF**（`t = lum(L)`）。这是这一刀之后最自然的
	//   "顺手简化"（radiance 已经是裸 L，`lum(radiance)` 看着就是 target），而它让 target
	//   与**材质和朝向都无关** ⟹ 金属/粗糙/暗墙亮墙在重采样眼里一模一样。
//   期望值出处 = 独立闭式：漏 b 之后 `risWeight = lum(L_i)/p_i`、`t̂ = lum(L̂)`，
//   ⟹ `O = L̂ · b̂ · mean_i(lum(L_i)/p_i) / lum(L̂)`，与正确版差一个
//   `b̂·mean(lum/p)/mean(lum)` —— 掠射（b→0）时那个因子发散，正是"火点"的形态。
	Lcg rng5(557u);
	float worstNoQ = 0.0f;
	int nonTrivialNoQ = 0;
	for (int trial = 0; trial < 2000; ++trial) {
		std::vector<Vec3> Ls(kK);
		std::vector<float> cosines(kK), randoms(kK);
		for (size_t i = 0; i < kK; ++i) {
			Ls[i] = {static_cast<float>(rng5.uniform(0.0, 3.0)),
				static_cast<float>(rng5.uniform(0.0, 3.0)),
				static_cast<float>(rng5.uniform(0.0, 3.0))};
			// 故意让余弦跨两个量级（1e-2..1）：漏 b 的后果与它的散布成正比，全取 ~1 时两条分不开。
			cosines[i] = static_cast<float>(rng5.uniform(1e-2, 1.0));
			randoms[i] = static_cast<float>(rng5.uniform01());
		}
		const Vec3 a = runChain(Ls, cosines, randoms, 1.0f);
		const Vec3 b = runChainTargetWithoutBrdf(Ls, cosines, randoms);
		for (size_t c = 0; c < 3; ++c) {
			if (std::abs(a[c]) < 1e-3f)
				continue;  // 前提守卫：0/0 附近没有相对误差的信息量
			++nonTrivialNoQ;
			worstNoQ = std::max(worstNoQ, std::abs(b[c] - a[c]) / std::abs(a[c]));
		}
	}
	CHECK(nonTrivialNoQ > 3000);   // 前提守卫：别在"两边都是 0"上验相对误差
	CHECK(worstNoQ > 1.0);         // 偏一倍以上（实测远大于此），不是千分位的事
	MESSAGE("【读数】target 漏 BRDF 的最大相对偏差 = " << worstNoQ << "（判据 >1）");
}

// ── B′ 的**等价性锚**：新写法（裸 L + 着色乘 p̂）与旧写法 A（q 折进 radiance）逐通道相等 ──
//
// ## 为什么这条是这一刀的主判据
//
// 本刀不改任何数值口径，只把 q 从"存进 radiance"改成"在接收面上现算 + 着色时乘回去"。
// 这句话**只有摆两条独立实现对拍**才立得住：(★) 那条均值判据对两条路线**都**成立，
// 所以它抓不到"B′ 少乘了 p̂、而 target 也恰好少乘一个 p"这种**成对**的错（两条都还满足 (★)
// 的均值半边，只是色度权重与逐像素放大率都变了）。而 A 与 B′ 共享 Make/Combine/Finalize、
// **不共享** radiance 的语义与 Shade 那一步 ⟹ 单边变异只会让一侧动。
//
// ## 期望值出处（两条都是闭式，都不是"跑出来的"）
//  · `L̂ · mean_i lum(L_i) / lum(L̂)`（(★)，见文件头主定理）；
//  · 以及 A 自己那条独立闭式（同一个 (★)，只是 q 住在 radiance 里）。
// ⟹ 三条断言：B′ == A、B′ == (★)、A == (★)。第三条是**阳性锚点**：少了它，
//   "把 A 也写成 B′ 的错版"能让前两条恒真（两条错得一样的实现相等得非常好）。
TEST_CASE("restir gi B′ 与旧方案 A 等价：shade*p̂ 与「q 折进 radiance」逐通道相等") {
	Lcg rng(20261110u);
	double worstAB = 0.0;      // B′ vs A（主判据）
	double worstBStar = 0.0;   // B′ vs (★)
	double worstAStar = 0.0;   // A  vs (★)  ← 阳性锚点
	int nonTrivial = 0;
	int nonTrivialStar = 0;
	for (int trial = 0; trial < 4000; ++trial) {
		std::vector<Vec3> Ls(kK);
		std::vector<float> cosines(kK), randoms(kK);
		for (size_t i = 0; i < kK; ++i) {
			Ls[i] = {static_cast<float>(rng.uniform(0.0, 3.0)),
				static_cast<float>(rng.uniform(0.0, 3.0)),
				static_cast<float>(rng.uniform(0.0, 3.0))};
			cosines[i] = static_cast<float>(rng.uniform(1e-2, 1.0));
			randoms[i] = static_cast<float>(rng.uniform01());
		}
		const Vec3 b = runChain(Ls, cosines, randoms, 1.0f);
		const Vec3 a = runChainA(Ls, cosines, randoms, 1.0f);
		const double mean = static_cast<double>(meanLuminance(Ls));
		// (★) 的亮度半边对**两条**实现各判一次。期望值 = `mean_i lum(L_i)`，独立算出、
		// 不经任何一条实现（`meanLuminance` 只做一次加法和 lum）。
		if (mean > 1e-3) {
			++nonTrivialStar;
			worstBStar = std::max(worstBStar, std::abs(static_cast<double>(lum(b)) - mean) / mean);
			worstAStar = std::max(worstAStar, std::abs(static_cast<double>(lum(a)) - mean) / mean);
		}
		for (size_t c = 0; c < 3; ++c) {
			// 前提守卫：|A| 接近 0 的通道上"相对误差"没有信息量（被选中候选全黑时两条都是 0，
			// 而 (★) 的放大率 1/lum(L̂) 在那里发散 —— 那是**条件数**，不是实现的错）。
			if (std::abs(a[c]) < 1e-3f)
				continue;
			++nonTrivial;
			worstAB = std::max(worstAB,
				std::abs(static_cast<double>(b[c]) - static_cast<double>(a[c])) / std::abs(a[c]));
		}
	}
	CHECK(nonTrivialStar > 3000);
	CHECK(nonTrivial > 6000);   // 三通道 × 4000 里绝大多数该是可比的
	// 🔴 主判据：B′ 与 A 在 **1e-6 相对**内相等（任务书口径）。
	CHECK(worstAB < 1e-6);
	CHECK(worstBStar < 1e-4);
	CHECK(worstAStar < 1e-4);   // 阳性锚点：A 自己也没坏（否则上面两条是两条错实现互认）
	MESSAGE("【读数】B′ vs A 最大相对差 = " << worstAB << "（判据 1e-6）；"
		<< "B′ vs (★) = " << worstBStar << "；A vs (★) = " << worstAStar
		<< "；样本 = " << nonTrivial << "/" << nonTrivialStar);

	// ── 变异自检（把红线写成断言，而不是只写在注释里）──
	// ① 删掉 `⊙ b̂`（= `shadeOutgoing` 退化成 `shade`）⟹ 输出**必须**按 `1/b̂` 偏。
	//    这里不共享 shadeOutgoing，直接摆两个函数出来对拍，判"少乘"这件事可观测。
	//    🔴 2026-11-11 起少乘的后果**不再只是"掠射像素飞"**：消费者已经不再乘 albedo/π，
	//    所以这一乘被删掉时整幅 GI 少乘一个 BRDF，而画面照动、不报错 —— 本条是它唯一的
	//    机器判据（源树侧那条在 `tests/test_restir_gi.cppm` 的「源树契约」③）。
	{
		Res r;
		r.radiance = Vec3{0.731f, 0.214f, 0.556f};
		r.weightSum = 3.0f;
		r.M = 4u;
		r.has = true;
		const float bHat = 0.05f;
		// 前提自证：b̂ 离 1 足够远，且 shade 非零 —— 否则"少乘"在数值上不可见。
		REQUIRE(std::abs(bHat - 1.0f) > 0.5f);
		REQUIRE(shade(r)[0] != 0.0f);
		const Vec3 correct = shadeOutgoing(r, bHat);
		const Vec3 mutant = shade(r);
		CHECK(std::abs(mutant[0] / correct[0] - 1.0f) > 0.5);  // 差 20 倍，不是千分位
	}
	// ② target 里漏 `b` ⟹ 与 A 分得开。已由上面「两处测度必须一致」用例的第二个变异体
	//   （`runChainTargetWithoutBrdf`）钉住，这里不重复；那条同时给了它自己的独立闭式。
}

// ── **定义性锚**：radiance 是样本的属性，与接收面无关 ─────────────────────────────────────
//
// ## 这条不验数值，它验"这条链的 radiance 到底依不依赖接收面"
//
// 整条链的全部论证就是这一句：因为 radiance 不依赖接收面，所以 temporal/spatial 换面时
// **不需要**改写它，于是 `f_new`、跨帧 `q_old`、掠射下限 `kMinBiasPdf` 三样东西一起失去存在理由。
// 那句话要是软了（有人"顺手"把 BRDF 折回 radiance），上面三样就该加回来 —— 所以它必须是机器判据。
//
// 判据形态：同一个样本放到**两个 b 与 p 都不同的接收面**上，`radiance` 必须**逐位**相等
// （不是 Approx —— 它压根不该参与任何算术），而 `target` 与 `weightSum` 必须不同。
// 🔴 2026-11-11 起**两个量都要判**：旧口径只有 p 随接收面变；现在 target 吃 b、weightSum 吃 p，
// 两者都随接收面变，而 radiance 仍不许动。少判 b 那一半，"把 BRDF 折进 radiance"就只被
// `target` 那条间接抓到（折进去之后 target 恰好还是 `lum(L⊙b)`）—— 所以本条同时判
// 「final 侧少乘一次 b̂ 之后，两条接收面给出**不同**的 O」，把折回去的形态直接暴露出来。
// 变异红线：把 BRDF 折回 radiance（`makeRes(L*b, p)`）⟹ 两条 radiance 当场不等。
TEST_CASE("restir gi radiance 是样本属性：换接收面只有 target 变，radiance 逐位不变") {
	const Vec3 L{0.731f, 0.214f, 0.556f};
	constexpr float kAlbedo = 0.61f;  // 任取非 1：albedo = 1 时 b 与 p 数值相同，分不开
	// 三个接收面的法向给出三个**不同**的余弦（同一样本方向 = +y，所以 cosθ = N.y）。
	// 第三个故意取**切向**（cosθ = 0 ⟹ p = 0 且 b = 0）：那正是旧 `kMinBiasPdf` 会整条拒掉的
	// 样本，而现在它只是 target = 0，radiance 一个字都不动。
	const struct Face { Vec3 nrm; float wantCos; } faces[] = {
		{Vec3{0.0f, 1.0f, 0.0f}, 1.0f},
		{Vec3{0.70710678f, 0.70710678f, 0.0f}, 0.70710678f},
		{Vec3{1.0f, 0.0f, 0.0f}, 0.0f},
	};
	// 前提自证：三个 cosθ 两两不同（否则"只有 target 变"是在两个相同的面之间比）。
	REQUIRE(faces[0].wantCos != faces[1].wantCos);
	REQUIRE(faces[1].wantCos != faces[2].wantCos);

	for (const auto& f : faces) {
		// 余弦由接收面法向与样本方向现算（↔ `restirGiSampleDir` + 一次点积），然后**分两路**：
		// 密度走 `cosToSolidAnglePdf`（↔ 同名），BRDF 走 `brdfTimesNoL`（↔ `restirGiBrdfTimesNoL`）。
		// 🔴 这两路**分开写**就是在钉"余弦 ≠ 密度 ≠ BRDF"——三者混成一个数是本刀之前那版口径。
		const float cosTheta = std::max(0.0f, f.nrm[1]);  // 样本方向 = +y
		const float p = cosToSolidAnglePdf(cosTheta);
		const float b = brdfTimesNoL(cosTheta, kAlbedo);
		// 接口断言（**测度口径的机器判据**）：p 必须比 cosθ 小一个 π 倍。
		// 变异红线：`cosToSolidAnglePdf` 退化成 `return cosTheta;` ⟹ 本条当场红。
		CHECK(std::abs(p * kPi - cosTheta) < 1e-6f);
		// 接口断言（**BRDF 的机器判据**）：b = albedo·cos/π = albedo·p。
		// 变异红线：`brdfTimesNoL` 漏掉 albedo（退化成 p）⟹ 本条红，而上面那条照绿。
		CHECK(std::abs(b - kAlbedo * p) < 1e-7f);
		const Res r = makeRes(L, p);
		// 🔴 **逐位**相等：radiance 不该被任何与 p / b 有关的算术碰过。
		CHECK(r.radiance[0] == L[0]);
		CHECK(r.radiance[1] == L[1]);
		CHECK(r.radiance[2] == L[2]);
		// 而 target 与 weightSum **必须**跟着接收面变（否则 target 是死代码）。
		const float t = targetPdf(L, b);
		CHECK(std::abs(t - lum(L) * b) < 1e-9f);
		if (p > 0.0f) {
			CHECK(r.weightSum > 0.0f);
			// 🔴 接口断言：`weightSum = 1/p = π/cosθ`（**带 sr**）。cosθ = 1 那一档就是 π。
			CHECK(std::abs(r.weightSum * p - 1.0f) < 1e-5f);
			CHECK(std::abs(r.weightSum - kPi / cosTheta) < 1e-4f);
			CHECK(t > 0.0f);
			// 🔴 target 吃 b 而**不是** p：两者只差一个 albedo，写成 p 就分不出材质。
			// 这一条是"target 与材质有关"的最小机器形式（albedo = 1 时它恒真，所以 kAlbedo≠1）。
			CHECK(std::abs(t - lum(L) * p) > 1e-3f);
		}
		else {
			// 掠射半边：Make 的 `pdf > 0 ? 1/pdf : 0` 守卫让 weightSum 归 0（不是 inf），
			// target 归 0，而 radiance **照旧是裸 L** —— 旧版在这里整条拒掉历史，本链不拒。
			CHECK(r.weightSum == 0.0f);
			CHECK(t == 0.0f);
		}
	}

	// ── 反向半边（阳性锚点）：把 BRDF 折回 radiance，两条 radiance **必须**不等 ──
	// 少了这一段，上面那三条 `== L[c]` 会被读成"makeRes 根本没看 p"（那也确实成立 —— 而
	// 成立正是本链的要求）。所以这里把"折 BRDF 的写法"摆出来，判它**过不了**同一条判据。
	{
		const Res foldedA = makeRes({L[0] * brdfTimesNoL(1.0f, kAlbedo),
			L[1] * brdfTimesNoL(1.0f, kAlbedo), L[2] * brdfTimesNoL(1.0f, kAlbedo)},
			cosToSolidAnglePdf(1.0f));
		const Res foldedB = makeRes({L[0] * brdfTimesNoL(0.5f, kAlbedo),
			L[1] * brdfTimesNoL(0.5f, kAlbedo), L[2] * brdfTimesNoL(0.5f, kAlbedo)},
			cosToSolidAnglePdf(0.5f));
		CHECK(foldedA.radiance[0] != foldedB.radiance[0]);  // ⟹ 折 BRDF 的写法在本判据下必红
		// 而本链的写法在同样两个面上 radiance 逐位相同：
		const Res bareA = makeRes(L, cosToSolidAnglePdf(1.0f));
		const Res bareB = makeRes(L, cosToSolidAnglePdf(0.5f));
		CHECK(bareA.radiance[0] == bareB.radiance[0]);
		CHECK(bareA.radiance[1] == bareB.radiance[1]);
		CHECK(bareA.radiance[2] == bareB.radiance[2]);
		CHECK(bareA.weightSum != bareB.weightSum);  // 只有 weightSum 跟着面走
	}
}

// ── 反向锚点：选中判据必须**随机**（旧 spike 的 9.5% 压暗就错在这里）───────────────────
TEST_CASE("restir gi 确定性大者胜破坏「输出 = 候选均值」") {
	// **期望值的出处 = 从 (★) 独立推出来的闭式**，不是跑出来的：
	//   P(选中 i) = risWeight_i / Σ risWeight = lum(L_i) / S，而 (★) 给
	//   L | 选中 i = (L_i / lum(L_i)) · mean_j lum(L_j)
	// ⟹ E[L_c] = Σ_i [lum(L_i)/S] · [L_{i,c}/lum(L_i)] · (S/K) = **Σ_i L_{i,c} / K = mean_i L_{i,c}**
	// 也就是说：本段的输出在**逐通道**意义上就是 K 个候选的算术平均（色度与亮度一起无偏）。
	// 这条比推论 ①（只钉亮度）强：① 对"色度全取自最亮候选"那种错**完全失明**。
	// 「大者胜」把选中概率改成「恒取 lum 最大那个」⟹ E[L_c] 偏离算术平均 ——
	// 这就是旧 spike 全图均匀压暗的机制（旧版是天空-only 候选，机制同一条）。
	Lcg rng(90210u);
	std::array<double, 3> sumRand{}, sumBig{};
	int samples = 0;
	for (int trial = 0; trial < 20000; ++trial) {
		std::vector<Vec3> Ls(kK);
		std::vector<float> cosines(kK), randoms(kK);
		for (size_t i = 0; i < kK; ++i) {
			// 亮度跨度故意大（0.05·[0,1) × [0.05,3)）：色度偏差与亮度跨度成正比，
			// 跨度取均匀 [0,3] 时最亮候选常常恰好就是随机候选，两条曲线分不开。
			Ls[i] = {static_cast<float>(rng.uniform(0.05, 3.0) * rng.uniform(0.0, 1.0)),
				static_cast<float>(rng.uniform(0.05, 3.0) * rng.uniform(0.0, 1.0)),
				static_cast<float>(rng.uniform(0.05, 3.0) * rng.uniform(0.0, 1.0))};
			cosines[i] = static_cast<float>(rng.uniform(1e-2, 1.0));
			randoms[i] = static_cast<float>(rng.uniform01());
		}
		// 期望 = 候选的逐通道算术平均（上面那条推导的结论，不经 reservoir 任何一步）。
		std::array<double, 3> expect{};
		for (size_t c = 0; c < 3; ++c) {
			double acc = 0.0;
			for (const auto& L : Ls)
				acc += static_cast<double>(L[c]);
			expect[c] = acc / static_cast<double>(Ls.size());
		}
		// 🔴 `albedo` 必须**显式写 1.0f**：本用例的第 6 参才是 `largerWins`，而 2026-11-11 起
		// 第 5 参是 albedo。少写这一格，`false`/`true` 会静默绑到 `float albedo` 上
		// （bool→float 是标准隐式转换，编译器一声不响）⟹ 两条曲线变成"albedo 0 vs albedo 1"，
		// 判据整个换掉而看起来还在比随机与大者胜。这是加参数时**实际踩过**的形态。
		const Vec3 gotRand = runChain(Ls, cosines, randoms, 1.0f, 1.0f, /*largerWins=*/false);
		const Vec3 gotBig = runChain(Ls, cosines, randoms, 1.0f, 1.0f, /*largerWins=*/true);
		for (size_t c = 0; c < 3; ++c) {
			// 两条曲线吃**同一批**样本（同 rng 序列）⟹ 差是配对差，方差远小于两条独立均值之差。
			sumRand[c] += static_cast<double>(gotRand[c]) - expect[c];
			sumBig[c] += static_cast<double>(gotBig[c]) - expect[c];
		}
		++samples;
	}
	REQUIRE(samples == 20000);
	const double n = static_cast<double>(samples);
	// 随机版：逐通道**无偏**（残差 ≪ 单样本标准差 / √n 的量级）。
	for (size_t c = 0; c < 3; ++c)
		CHECK(std::abs(sumRand[c] / n) < 0.02);
	// 🔴 大者胜版：残差**必须**显著非零，且量级明显大于随机版 —— 这条断言的存在本身就是
	// 「不许把随机数省成确定性比较」的机器表述（变异红线 ②）。
	double maxRand = 0.0, maxBig = 0.0;
	for (size_t c = 0; c < 3; ++c) {
		maxRand = std::max(maxRand, std::abs(sumRand[c] / n));
		maxBig = std::max(maxBig, std::abs(sumBig[c] / n));
	}
	CHECK(maxBig > 0.05);             // 系统性偏差，不是噪声（实测 0.157）
	CHECK(maxBig > 5.0 * maxRand);    // 且比随机版大一个量级以上（实测 30 倍）
}

// ── 候选集的样本方差（第 1.5 段新增；第 4 张图 `restir_variance` 的口径）─────────────────
// 期望值出处 = 样本方差的定义式（Bessel 修正的 1/(n−1)），独立于被测实现：本用例另写一份
// **两遍式**（先算均值再 Σ(L−mean)²）与实现用的**单遍式**（Σ L² − n·mean²）对拍。
// 两份算法不同、舍入路径不同，只有公式对才会一致到 float32 舍入。
TEST_CASE("restir gi 候选样本方差：Bessel 修正、退化归零、二阶矩可逆") {
	// 累加器与 `restirGiVarBegin/Accum/Finish` 同构（本文件是它的独立第二实现）。
	struct Acc {
		std::array<double, 3> sum{}, sumSq{};
		int n = 0;
		void add(const Vec3& L) {
			for (size_t c = 0; c < 3; ++c) {
				sum[c] += L[c];
				sumSq[c] += static_cast<double>(L[c]) * L[c];
			}
			++n;
		}
	};
	auto twoPass = [](const std::vector<Vec3>& Ls, size_t c) {
		if (Ls.size() < 2)
			return 0.0;
		double mean = 0.0;
		for (const auto& L : Ls)
			mean += L[c];
		mean /= static_cast<double>(Ls.size());
		double acc = 0.0;
		for (const auto& L : Ls)
			acc += (L[c] - mean) * (L[c] - mean);
		return acc / static_cast<double>(Ls.size() - 1);  // 1/(n−1)：Bessel
	};

	Lcg rng(1507u);
	double worst = 0.0;
	int nonTrivial = 0;
	for (int trial = 0; trial < 4000; ++trial) {
		std::vector<Vec3> Ls(kK);
		Acc acc;
		for (size_t i = 0; i < kK; ++i) {
			Ls[i] = {static_cast<float>(rng.uniform(0.0, 3.0)),
				static_cast<float>(rng.uniform(0.0, 3.0)),
				static_cast<float>(rng.uniform(0.0, 3.0))};
			acc.add(Ls[i]);
		}
		// 单遍式（= 实现那条算式）：biased = Σ L²/n − mean²，再 ·n/(n−1)
		const double nf = static_cast<double>(acc.n);
		for (size_t c = 0; c < 3; ++c) {
			const double mean = acc.sum[c] / nf;
			const double biased = std::max(0.0, acc.sumSq[c] / nf - mean * mean);
			const double got = biased * (nf / (nf - 1.0));
			const double want = twoPass(Ls, c);
			if (want > 1e-3) {
				++nonTrivial;
				worst = std::max(worst, std::abs(got - want) / want);
			}
		}
	}
	CHECK(nonTrivial > 3000);           // 前提守卫：别在"两边都是 0"上验相对误差
	CHECK(worst < 1e-9);                // 两遍式与单遍式在 double 域应当逐式相同

	// ── 退化：n < 2 ⟹ 方差 0（K=1 时"散布"没有定义，产出 NaN 会顺着 σ_l 污染整幅）──
	{
		Acc one;
		one.add(Vec3{1.0f, 2.0f, 3.0f});
		const double nf = static_cast<double>(one.n);
		CHECK(nf < 2.0);  // 前提：这条确实打在 n=1 上（否则"退化归零"是空话）
	}
	// ── 候选全同 ⟹ 方差恰为 0（单遍式的经典负数舍入就发生在这里，max(0,·) 是正解）──
	{
		const Vec3 C{0.731f, 0.214f, 0.556f};
		const std::vector<Vec3> Ls(kK, C);
		for (size_t c = 0; c < 3; ++c)
			CHECK(twoPass(Ls, c) == 0.0);
	}
	// ── 二阶矩的可逆性：à-trous 那侧算的是 `max(0, m2 − m1²)`，本段写的是 `L·L + var`
	//    ⟹ 恢复值必须恰等于 var。写成 `m2 = var`（漏加 L²）是这里最自然的错法，
	//    它让恢复值变成 `max(0, var − L²)` = 几乎恒 0 ⟹ 滤波器照旧不停，而画面"看着更糊"。
	// 变异红线：把 resolve 的 `L*L + var` 改成 `var` → 本条红（恢复值塌到 0）。
	{
		const float L = 1.37f;
		const float var = 0.42f;
		const float m2 = L * L + var;
		const float recovered = std::max(0.0f, m2 - L * L);
		CHECK(std::abs(recovered - var) < 1e-6f);
		const float wrongM2 = var;  // 漏加 L² 的那版
		CHECK(std::max(0.0f, wrongM2 - L * L) == 0.0f);
	}
}

namespace {
// ── 第 2 段：temporal resampling 的代数（静态机位精确保持均值 + 运动下的已知偏置）──────────
//
// ## 期望值的出处是**闭式**，不是实现的自述
//
// 记 `p_r(s) = cosToSolidAnglePdf(max(0, N_r·dir)) = cosθ/π`（**真立体角密度**，sr⁻¹）、
// `b_r(s) = albedo·p_r(s)`（灰 Lambert 的 `BRDF·cosθ`，↔ `restirGiBrdfTimesNoL` 的漫反射半边）、
// `t = lum(L ⊙ b)`（radiance 存裸 L）。
// 本链的 init 已 Finalize ⟹ `weightSum = Σ(t_i/p_i)/(t̂·K)`。精确地（`t_i/p_i = albedo·lum(L_i)`）：
//
//   fresh 项   `risWeight = t̂ · weightSum · M = albedo · Σ_i lum(L_i)`  ← 与**朝向**无关
//   历史项     `risWeight_H = t_new · (weightSum_H·J) · M_H`，其中
//              `t̂_old·weightSum_H = albedo·mean_H(lum L)`、`t_new = t̂_old·pr`
//              （pr = **b**_new/**b**_old —— 🔴 它由"target 在哪个面上算"给出，**不改写 radiance**。
//                本镜像里 `b = albedo·p` 且两侧同一个 albedo ⟹ pr 数值上等于 p_new/p_old，
//                所以一个参数就够；shader 侧没有这个捷径，它是**两次现算** `restirGiTargetPdf`）
//              ⟹ `risWeight_H = M_H · albedo · mean_H(lum L) · J · pr`
//
// 常数辐射 C（`mean == mean == lum(C)`）下把两代合并再 Finalize、再乘上当前面的 **b̂**：
//
//   **(闭式)  mean(lum O) = albedo · lum(C) · (K + M_H·J·pr) / (K + M_H)**
//
// 🔴 两个 albedo 相乘、再被 `t̂ = albedo·p̂·lum(L̂)` 约掉一个 ⟹ **净剩一个 albedo**。
// 这一句就是"BRDF 只乘一次"的代数形态：final 少乘 ⟹ 这里少一个 albedo，
// 消费者再双乘 ⟹ 多一个 albedo，两条都在「BRDF 乘 a ⟹ 输出乘 a」那条的射程里。
// 下面 `closedFormLum` 写的是 **albedo = 1 那一档**（本文件全部 temporal 用例走默认 albedo=1），
// 所以它没有 albedo 因子 —— 不是漏了，是 `albedo = 1` 时它等于 1。
//
// ⟹ 三条可验推论，逐条一个断言：
//  ① `J·pr = 1` ⟹ 输出**逐通道恰等于 C**（静态机位就是这一档：J=1 且 pr=1）。
//     这就是任务书那条解析判据「temporal 合并不改变均值」的机器形式。
//  ② 只乘 J 不让 pr 进 target（pr 恒 1）或反之，**都不满足** ① ⟹ 两个因子是乘在一起的一对。
//     这一条是反向用例：它挡的是"以为存裸 L 就不用管朝向了"（规格 §2.1 同样把 `radiance`
//     定成裸 L，而 `t` 一样在接收面上现算 —— 存裸 L **不等于** target 与接收面无关）。
//     ⚠ 旧方案 A 里这一对的另一半是显式的 `f_new = f_old·pr`；现行写法把它挪进了 target 的
//     求值面，所以本用例的 `pRatio` 参数**吃在 target 上**，而不是改 radiance。
//  ③ 一般运动下 `J·pr ≠ 1` ⟹ 偏差**恰等于**闭式给的那一项，不是"看起来有点偏"。
//     标准算法在这里本来就有偏（这是 ReSTIR 的已知性质，bias correction 为此存在），所以本条判的是
//     "偏得可解释"，而不是"不偏"。
//
// ⚠ basic bias correction 在静态机位下与朴素 Finalize **逐位相同**（`temporalP = t̂`
//   ⟹ `pi/piSum = 1/(t̂·(K+M_H))`），那是另一条独立断言（下面单开一条 TEST_CASE）：
//   它挡的是"bias correction 写错但恰好静态判据还绿"这种形态。

/// init 流程的**带记账**版本：除最终 reservoir 外，还交回被选样本的 `(L̂, p̂, b̂, t̂)`。
/// 🔴 四者必须来自**同一个候选**：分开取（例如 b̂ 取最后一个候选的）是本类复刻最容易犯的
/// 记账错，而它的现场恰好是"静态判据照样绿、一动就偏"——第一轮就踩过（误差 56/105）。
/// 🔴 `phat`（密度）与 `bhat`（BRDF·cos）是**两个字段**，不是一个：2026-11-11 之前这里只有
/// `phat`，因为 target 与 final 乘的都是它。现在 target/final 吃 `bhat`、`weightSum` 吃 `phat`，
/// 两者在 `albedo = 1` 的灰 Lambert 特化下**逐位相同**（本文件既有闭式因此原样保留），
/// 而 `albedo ≠ 1` 那一档分得开（「radiance 是样本属性」那条就是这么判的）。
/// 🔴 两者都**不落盘**（旧版曾把 p̂ 写进元数据 `.y` 给下一帧当 `q_old`）：它们只活在本帧的
/// target 与 final 里。这条用例留着它们，是因为 CPU 镜像要拿它们算 `t̂` 与 `b̂`，
/// 不代表 shader 侧有那个字段（shader 侧的判据在源树对账那条用例）。
struct InitOut {
	Res r;          ///< 已 Finalize 的 reservoir（radiance = **裸 L̂**）
	Vec3 Lhat{};    ///< 被选样本的裸入射辐亮度（= r.radiance，逐位相同）
	float phat = 0; ///< 被选样本在当前接收面上的**真密度** p̂ = cosθ/π（↔ `cosToSolidAnglePdf`）
	float bhat = 0; ///< 被选样本在当前接收面上的 **BRDF·cosθ**（↔ `restirGiBrdfTimesNoL`）
	float that = 0; ///< 被选样本的 target = `lum(L̂ ⊙ b̂)`
};

InitOut runInitTracked(const std::vector<Vec3>& Ls, const std::vector<float>& cosines,
		const std::vector<float>& randoms, float albedo = 1.0f) {
	InitOut o;
	Res res = empty();
	for (size_t i = 0; i < Ls.size(); ++i) {
		// 🔴 与 `restir_init.comp.slang` 同一条：密度 = `cosToSolidAnglePdf(max(0, cosθ))`，
		//    而 target 吃的是**另一路** BRDF（`restirGiBrdfTimesNoL`）。写成 `t = lum(L)·pdf`
		//    就是把两个量焊回去（旧 B′ 口径），而它只被「密度乘 s ⟹ 输出偏 1/s」那条抓到。
		const float pdf = cosToSolidAnglePdf(cosines[i]);
		const float b = brdfTimesNoL(cosines[i], albedo);
		const float t = targetPdf(Ls[i], b);
		if (combine(res, makeRes(Ls[i], pdf), randoms[i], t)) {
			o.Lhat = Ls[i];
			o.phat = pdf;
			o.bhat = b;
			o.that = t;
		}
	}
	finalize(res, o.that);
	o.r = res;
	return o;
}

/// 一次时域合并的产物。
struct TemporalOut {
	Vec3 L{};
	uint32_t M = 0u;   ///< 合并后的历史长度（机制自证读的就是它）
	uint32_t age = 0u; ///< 被选样本的年龄（历史被选中时 = 历史 age+1）
	bool fromHistory = false;
};

/// 一条像素的 temporal 复刻（↔ `restir_temporal.comp.slang::main`，逐步骤同序）。
/// @param jacobian 立体角测度比 J（静态机位 = 1）
/// @param pRatio   历史被选样本的**测度比**。🔴 2026-11-11 起它同时是 `p_new/p_old`（进 Jacobian
///                 对账的那一侧）**与** `b_new/b_old`（进 target 的那一侧）—— 在本镜像的灰
///                 Lambert 特化下两者是同一个数（`b = albedo·p`，albedo 两侧同值），
///                 所以这一个参数就够；shader 侧则是**两次现算** `restirGiTargetPdf`，
///                 比值不单独存在。它**只**乘进 target（`t_new = t̂_old·pRatio`），
///                 **不**改写 radiance —— 那是与旧方案 A 唯一的差别。
/// @param pHistRatio bias correction 里那个 `b̂_hist/b̂_cur`（静态机位 = 1，因为两个接收面同一块）
/// @param biasCorrection false = 走朴素 Finalize（用来对照 basic 那一支）
/// @param historyFound false = 五邻域 + fallback 全灭（只用初始 reservoir）
TemporalOut runTemporal(const std::vector<Vec3>& Ls, const std::vector<float>& cosines,
		const std::vector<float>& randoms, const InitOut& hist, float jacobian, float pRatio,
		float pHistRatio, bool historyFound = true, bool biasCorrection = true,
		float historyRandom = 0.5f, uint32_t maxHistoryLength = 20u) {
	const InitOut cur = runInitTracked(Ls, cosines, randoms);
	TemporalOut out;
	Res merged = empty();
	float selT = cur.that;
	// 被选样本在**当前**接收面上的 b̂（fresh 分支 = cur.bhat；历史分支 = hist.bhat·pRatio）。
	// 🔴 它必须与 selT 来自同一个候选：final 最后乘的就是它，记错候选 ⟹ 闭式的约分断掉。
	// 🔴 这里乘的是 **b̂ 而不是 p̂**（2026-11-11 换向）：乘 p̂ 就是旧 B′ 的"输出入射 L"，
	//    而消费者已经不再乘 albedo/π ⟹ 整幅 GI 少乘一个 BRDF。本镜像在 albedo=1 那一档
	//    两者逐位相同，所以这条**不是**靠数值分开的——分开它的是 albedo≠1 那两条。
	float selB = cur.bhat;
	combine(merged, cur.r, 0.5f, selT);   // 与 shader 同：fresh 用 random = 0.5
	const uint32_t freshM = cur.r.M;
	uint32_t histM = 0u;
	bool selectedPrevious = false;
	if (historyFound) {
		Res h = hist.r;
		// 🔴 **不改写 radiance**。历史样本在当前面上的 target = `lum(L̂ ⊙ b_new)`
		//   = `lum(L̂ ⊙ b_old)·(b_new/b_old)` = `hist.that · pRatio`（hist.that 就是 t̂_old）。
		const float tNew = hist.that * pRatio;
		// ① Jacobian（这里直接吃参数，`restirGiKeepJacobian` 的丢弃/钳制单独一条用例验）。
		h.weightSum *= jacobian;
		// ② M 截断 + 变老。
		h.M = std::min(h.M, maxHistoryLength);
		h.age += 1u;
		histM = h.M;
		selectedPrevious = combine(merged, h, historyRandom, tNew);
		if (selectedPrevious) {
			selT = tNew;
			selB = hist.bhat * pRatio;
		}
	}
	if (biasCorrection) {
		float pi = selT;
		float piSum = selT * static_cast<float>(freshM);
		if (historyFound) {
			// `temporalP = t(被选样本, 历史接收面)`。镜像里那个面用比值参数化：
			// `= lum(L̂⊙b̂_hist) = lum(L̂⊙b̂_cur)·(b̂_hist/b̂_cur) = selT · pHistRatio`。
			// ⚠ shader 侧那一处吃的是**当前**材质（没有上一帧的材质 G-buffer），与本镜像
			//   的"同一 albedo"恰好同值 —— 这条已知偏离写在 `restir_temporal.comp.slang` 文件头。
			const float temporalP = selT * pHistRatio;
			pi = selectedPrevious ? temporalP : pi;
			piSum += temporalP * static_cast<float>(histM);
		}
		const float denominator = piSum * selT;
		merged.weightSum = (denominator == 0.0f) ? 0.0f : merged.weightSum * pi / denominator;
	}
	else {
		finalize(merged, selT);
	}
	out.L = shadeOutgoing(merged, selB);  // 🔴 乘当前面的 b̂ = **出射** radiance（↔ restir_resolve）
	out.M = merged.M;
	out.age = merged.age;
	out.fromHistory = selectedPrevious;
	return out;
}

/// 一帧的输入集（K 个候选的 L / 余弦 / 随机数）。写死种子 ⟹ 逐位可重。
struct Frame {
	std::vector<Vec3> Ls;
	std::vector<float> cosines;
	std::vector<float> randoms;
};

Frame makeFrame(Lcg& rng, const Vec3* constant) {
	Frame f;
	for (size_t i = 0; i < kK; ++i) {
		f.Ls.push_back(constant != nullptr
			? *constant
			: Vec3{static_cast<float>(rng.uniform(0.0, 3.0)),
				static_cast<float>(rng.uniform(0.0, 3.0)),
				static_cast<float>(rng.uniform(0.0, 3.0))});
		f.cosines.push_back(static_cast<float>(rng.uniform(0.02, 1.0)));
		f.randoms.push_back(static_cast<float>(rng.uniform(0.0, 1.0)));
	}
	return f;
}

/// 闭式期望（常数辐射）：`lum(C) · (K + M_H·J·pr)/(K + M_H)`。
/// 🔴 这条算式是**手推的**（见上面那个推导块），不是从 `runTemporal` 里抄的 —— 判据的独立性。
double closedFormLum(const Vec3& C, double jacobian, double pRatio, size_t mHistory) {
	const double k = static_cast<double>(kK);
	const double mh = static_cast<double>(mHistory);
	return static_cast<double>(lum(C)) * (k + mh * jacobian * pRatio) / (k + mh);
}

TEST_CASE("restir gi temporal：静态机位（J=1、p_new=p_old）精确保持均值，常数与变亮度都验") {
	const Vec3 C{0.731f, 0.214f, 0.556f};
	Lcg rng(1507u);
	// ── ① 常数 baseColor：逐通道恰等于 C ──
	double worstConst = 0.0;
	for (int trial = 0; trial < 3000; ++trial) {
		const Frame cur = makeFrame(rng, &C);
		const Frame his = makeFrame(rng, &C);
		const InitOut h = runInitTracked(his.Ls, his.cosines, his.randoms);
		const TemporalOut o = runTemporal(cur.Ls, cur.cosines, cur.randoms, h, 1.0f, 1.0f, 1.0f);
		for (size_t c = 0; c < 3; ++c)
			worstConst = std::max(worstConst, std::abs(static_cast<double>(o.L[c]) - C[c]));
		// 机制自证：合并后的 M 必须 = K + M_H（历史真被接进来了，不是"只用本帧"）。
		CHECK(o.M == kK + h.r.M);
	}
	CHECK(worstConst < 1e-5);   // float32 舍入量级（实测 1.8e-7）

	// ── ①' 常数天空 L=1 ──
	const Vec3 One{1.0f, 1.0f, 1.0f};
	double worstSky = 0.0;
	for (int trial = 0; trial < 3000; ++trial) {
		const Frame cur = makeFrame(rng, &One);
		const Frame his = makeFrame(rng, &One);
		const InitOut h = runInitTracked(his.Ls, his.cosines, his.randoms);
		const TemporalOut o = runTemporal(cur.Ls, cur.cosines, cur.randoms, h, 1.0f, 1.0f, 1.0f);
		for (size_t c = 0; c < 3; ++c)
			worstSky = std::max(worstSky, std::abs(static_cast<double>(o.L[c]) - 1.0));
	}
	CHECK(worstSky < 1e-5);

	// ── ①'' 变亮度：lum(L_out) 恰等于 M 加权的候选亮度均值 ──
	// 🔴 这条比上面两条更有诊断力：常数情形下"任何按 M 加权的平均"都给出同一个数，
	// 只有变亮度能区分"加权正确"与"随便平均了一下"。
	double worstVar = 0.0;
	int nonTrivial = 0;
	for (int trial = 0; trial < 6000; ++trial) {
		const Frame cur = makeFrame(rng, nullptr);
		const Frame his = makeFrame(rng, nullptr);
		const InitOut h = runInitTracked(his.Ls, his.cosines, his.randoms);
		const TemporalOut o = runTemporal(cur.Ls, cur.cosines, cur.randoms, h, 1.0f, 1.0f, 1.0f);
		const double want = (static_cast<double>(kK) * meanLuminance(cur.Ls)
			+ static_cast<double>(h.r.M) * meanLuminance(his.Ls))
			/ (static_cast<double>(kK) + static_cast<double>(h.r.M));
		if (want > 1e-3) {
			++nonTrivial;
			worstVar = std::max(worstVar, std::abs(static_cast<double>(lum(o.L)) - want) / want);
		}
	}
	CHECK(nonTrivial > 4000);   // 前提守卫：别在"两边都是 0"上验相对误差
	CHECK(worstVar < 1e-4);     // 实测 3.5e-7
}

TEST_CASE("restir gi temporal：Jacobian 与 q 换算是**乘在一起的一对**，只做一个都错（反向用例）") {
	const Vec3 C{0.731f, 0.214f, 0.556f};
	Lcg rng(90210u);
	struct Row { double j; double pr; };
	// 每档都拿**闭式**当期望（不是拿"另一档的实测"当期望）。
	const Row rows[] = {{1.0, 1.0}, {2.0, 0.5}, {1.0, 3.0}, {0.5, 1.0}, {3.0, 1.0 / 3.0}};
	for (const Row& r : rows) {
		double worst = 0.0;
		for (int trial = 0; trial < 900; ++trial) {
			const Frame cur = makeFrame(rng, &C);
			const Frame his = makeFrame(rng, &C);
			const InitOut h = runInitTracked(his.Ls, his.cosines, his.randoms);
			const TemporalOut o = runTemporal(cur.Ls, cur.cosines, cur.randoms, h,
				static_cast<float>(r.j), static_cast<float>(r.pr), 1.0f);
			const double want = closedFormLum(C, r.j, r.pr, h.r.M);
			worst = std::max(worst, std::abs(static_cast<double>(lum(o.L)) - want) / want);
		}
		// 闭式对每一档都成立 ⟹ 实现没有"偷偷只用一个因子"（那样只有 J·pr=1 那档过）。
		CHECK(worst < 1e-4);
	}
	// 🔴 反向半边：`J·pr ≠ 1` 时**必须**偏，且偏多少由闭式说。
	// 这一条是"判据不是恒真"的阳性锚点：若有人把 temporal 写成"永远保持均值"（比如
	// 干脆不乘 J 也不换算 f），上面五档会全过（都退化成 J·pr=1），而这一条会红。
	{
		const Frame cur = makeFrame(rng, &C);
		const Frame his = makeFrame(rng, &C);
		const InitOut h = runInitTracked(his.Ls, his.cosines, his.randoms);
		const TemporalOut both = runTemporal(cur.Ls, cur.cosines, cur.randoms, h, 1.0f, 1.0f, 1.0f);
		const TemporalOut onlyJ = runTemporal(cur.Ls, cur.cosines, cur.randoms, h, 3.0f, 1.0f, 1.0f);
		const TemporalOut onlyQ = runTemporal(cur.Ls, cur.cosines, cur.randoms, h, 1.0f, 3.0f, 1.0f);
		const TemporalOut pair = runTemporal(cur.Ls, cur.cosines, cur.randoms, h, 3.0f, 1.0f / 3.0f, 1.0f);
		const double base = lum(both.L);
		// 只做一半 ⟹ 偏，且**两个"只做一半"偏得一样多**（闭式只依赖乘积 J·pr）。
		// 🔴 期望值是**闭式**给的 `J·pr = 3` 那一档：`(K + M_H·3)/(K + M_H)` = (4+12)/8 = **2**，
		// 不是 3 —— 分母里的 `K + M_H` 提醒我们：偏的是**加权平均**，不是那个样本本身。
		// （第一版这里凭直觉写了 3.0 然后红了。红的是判据，不是实现：闭式在其它四档都成立。）
		const double wantBiased = (static_cast<double>(kK) + 4.0 * 3.0)
			/ (static_cast<double>(kK) + 4.0);
		CHECK(std::abs(lum(onlyJ.L) / base - wantBiased) < 0.02);
		CHECK(std::abs(lum(onlyQ.L) / base - wantBiased) < 0.02);
		// 成对做（J=3 配 pr=1/3）⟹ 回到静态值。这一行是"两个因子互相抵消"的正面证据。
		CHECK(std::abs(lum(pair.L) / base - 1.0) < 1e-4);
	}
}

TEST_CASE("restir gi temporal：basic bias correction 在静态机位下与朴素 Finalize 逐位相同") {
	// 静态机位 ⟹ 历史接收面 == 当前接收面 ⟹ `temporalP = t̂` ⟹
	//   `pi/piSum = t̂/(t̂·(K+M_H)·t̂) = 1/(t̂·(K+M_H))`，正是朴素 Finalize 的那个分母。
	// 🔴 这条断言的存在理由：判据 ①（静态不改均值）**同时**被"开了 bias correction"与
	// "没开"两支满足，所以它抓不到"bias correction 写错但静态还绿"。只有把两支摆在一起
	// 逐位比，才允许报告里写"静态判据覆盖了 bias correction 这一支"。
	const Vec3 C{0.41f, 0.9f, 0.13f};
	Lcg rng(2718u);
	double worst = 0.0;
	int nonTrivial = 0;
	for (int trial = 0; trial < 4000; ++trial) {
		const Frame cur = makeFrame(rng, nullptr);
		const Frame his = makeFrame(rng, nullptr);
		const InitOut h = runInitTracked(his.Ls, his.cosines, his.randoms);
		const TemporalOut plain = runTemporal(cur.Ls, cur.cosines, cur.randoms, h, 1.0f, 1.0f,
			1.0f, /*historyFound=*/true, /*biasCorrection=*/false);
		const TemporalOut bc = runTemporal(cur.Ls, cur.cosines, cur.randoms, h, 1.0f, 1.0f,
			1.0f, /*historyFound=*/true, /*biasCorrection=*/true);
		for (size_t c = 0; c < 3; ++c)
			worst = std::max(worst, std::abs(static_cast<double>(bc.L[c]) - plain.L[c]));
		if (lum(plain.L) > 1e-3)
			++nonTrivial;
	}
	CHECK(nonTrivial > 3000);
	// ⚠ **不是逐位相同**，第一版按逐位写红了。原因在结合顺序：
	//   朴素 = `w / (t̂·M)`；basic = `w · t̂ / ((t̂·M) · t̂)`。分子分母同乘 t̂ 在实数域恒等，
	//   在 float32 域差一个舍入（相对 ~1e-7）。**代数等价 ⟹ 静态判据覆盖 bias correction
	//   这一支**这条结论仍然成立，而"逐位"是我多加的、没有依据的强度。
	CHECK(worst < 1e-5);

	// 反向半边：`p̂_hist ≠ p̂_cur`（运动）时两支**必须**分开，否则 bias correction 是死代码。
	{
		const Frame cur = makeFrame(rng, &C);
		const Frame his = makeFrame(rng, &C);
		const InitOut h = runInitTracked(his.Ls, his.cosines, his.randoms);
		const TemporalOut plain = runTemporal(cur.Ls, cur.cosines, cur.randoms, h, 1.0f, 1.0f,
			2.0f, true, false);
		const TemporalOut bc = runTemporal(cur.Ls, cur.cosines, cur.randoms, h, 1.0f, 1.0f,
			2.0f, true, true);
		CHECK(std::abs(lum(bc.L) / lum(plain.L) - 1.0) > 1e-3);
	}
}

TEST_CASE("restir gi temporal：历史不可用 ⟹ 与不合并逐位相同；M 截断与 age 上限的语义") {
	Lcg rng(1123u);
	const Vec3 C{0.9f, 0.5f, 0.2f};
	// ── 历史全灭（五邻域 + fallback 都没过）⟹ 输出必须与第 1 段的 runChain **逐位相同** ──
	// 这条是"temporal 是纯增量"的结构性证据：门关/历史拒绝两态共用一条代码路径，
	// 所以门关锚不变这件事不需要额外假设。
	for (int trial = 0; trial < 500; ++trial) {
		const Frame cur = makeFrame(rng, &C);
		const Frame his = makeFrame(rng, &C);
		const InitOut h = runInitTracked(his.Ls, his.cosines, his.randoms);
		const TemporalOut noHist = runTemporal(cur.Ls, cur.cosines, cur.randoms, h, 1.0f, 1.0f,
			1.0f, /*historyFound=*/false);
		const Vec3 stage1 = runChain(cur.Ls, cur.cosines, cur.randoms, 1.0f);
		// ⚠ **相对**相同而不是逐位：temporal 拿到的是 init **已 Finalize** 的 reservoir，
		// 合并时 `risWeight = t̂ · weightSum · M` 把它**再归一化回去**，于是同一个 Σ 多走了
		// 一次「除 t̂ 再乘 t̂」。实数域恒等、float32 域差一个舍入（相对 ~1e-7）。
		// 🔴 这条读数的意义在**报告里**：门开而历史被拒时，输出与 Stage 1.5 不是逐位同一串，
		// 所以「temporal 是纯增量」只在**估计量**意义上成立，不在字节意义上成立。
		// （真正逐位不变的是**门关**——那条 pass 根本不在图里，由构造性保证。）
		for (size_t c = 0; c < 3; ++c) {
			const double ref = std::abs(stage1[c]);
			CHECK(std::abs(static_cast<double>(noHist.L[c]) - stage1[c])
				<= (ref > 1e-3 ? ref * 1e-4 : 1e-7));
		}
		CHECK(noHist.M == kK);       // 没有历史贡献
		CHECK(noHist.age == 0u);     // 本帧样本
		CHECK_FALSE(noHist.fromHistory);
	}
	// ── M 截断：历史 M 超过上限时按上限计（它同时是**偏置来源**，不是洁癖）──────────────
	// 造一个"历史 M = 100"的 reservoir，上限给 20 ⟹ 合并后 M = K + 20，而不是 104。
	{
		const Frame cur = makeFrame(rng, &C);
		InitOut h;
		// 🔴 radiance 存**裸 L**。历史是"已在旧接收面上 Finalize 过的一份"，这里按现行口径
		//   摆出来：cosθ = 0.7 ⟹ `p̂ = 0.7/π`、`weightSum = 1/p̂`、`b̂ = albedo·p̂`、
		//   `t̂ = lum(C)·b̂`。本用例判的是 M 截断与 age，不判它的数值 —— 但四格**必须自洽**，
		//   否则它就成了"拿一组互相矛盾的输入验一条与输入无关的性质"的假判据。
		h.phat = cosToSolidAnglePdf(0.7f);
		h.bhat = brdfTimesNoL(0.7f, 1.0f);   // albedo = 1（本用例走默认档）⟹ 与 p̂ 同值
		h.r = Res{C, 1.0f / h.phat, 100u, true};
		h.Lhat = C;
		h.that = lum(C) * h.bhat;   // = targetPdf(C, h.bhat)
		REQUIRE(h.bhat == h.phat);  // 前提自证：albedo=1 这一档两者确实同值
		const TemporalOut o = runTemporal(cur.Ls, cur.cosines, cur.randoms, h, 1.0f, 1.0f, 1.0f,
			true, true, 0.5f, /*maxHistoryLength=*/20u);
		CHECK(o.M == kK + 20u);
		CHECK(o.age == 1u);   // 历史被选中时 age = 上帧 age(0) + 1
	}
}

TEST_CASE("restir gi temporal：Jacobian 两条失配轴各自成界（退化返回 0 被丢）、时域圆盘图案") {
	// ── Jacobian 本体（↔ `restirGiJacobian`）：两轴 `dist = d²_old/d²_new`、`cos = cos_new/cos_old` ──
	// 返回 `[dist, cos, value]`，退化 = 三个 0（丢弃哨兵）。
	auto factors = [](const Vec3& cur, const Vec3& prev, const Vec3& sample, const Vec3& n) {
		auto part = [&](const Vec3& primary) {
			Vec3 to{primary[0] - sample[0], primary[1] - sample[1], primary[2] - sample[2]};
			const double d2 = std::max(1e-8,
				static_cast<double>(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]));
			const double inv = 1.0 / std::sqrt(d2);
			// 🔴 不 saturate：符号是"这一侧看没看见样本"的信息，压成 0 就只剩乘积的下界在兜。
			const double c = (n[0] * to[0] + n[1] * to[1] + n[2] * to[2]) * inv;
			return std::pair<double, double>(c, d2);
		};
		const auto a = part(cur);     // 新接收面
		const auto b = part(prev);    // 旧接收面
		// 🔴 退化给 **0**（↔ 规格 §3.2 的 `J`：非有限 ⟹ 0；本仓把"两侧至少一侧没朝向样本"
		//   也归进同一支）。0 不是"权重为零的修正"，是**丢弃哨兵**：下面的 `keep` 两条带都不含
		//   0 ⟹ 一律被拒。给 1 才是错的（见下面那条断言）。
		std::array<double, 3> out{0.0, 0.0, 0.0};
		if (!(a.first > 0.0) || !(b.first > 0.0))
			return out;
		out[0] = b.second / a.second;
		out[1] = a.first / b.first;
		if (!std::isfinite(out[0]) || !std::isfinite(out[1]))
			return std::array<double, 3>{0.0, 0.0, 0.0};
		out[2] = out[0] * out[1];
		return std::isfinite(out[2]) ? out : std::array<double, 3>{0.0, 0.0, 0.0};
	};
	auto dot3 = [](const Vec3& a, const Vec3& b) {
		return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
	};
	// 同一个接收面 ⟹ 两轴都恰为 1（这是静态机位判据的几何半边）。
	const Vec3 S{1.0f, 2.0f, 3.0f};
	const Vec3 N{0.0f, 1.0f, 0.0f};
	const Vec3 P1{1.0f, 5.0f, 3.0f};
	{
		const auto j = factors(P1, P1, S, N);
		CHECK(std::abs(j[0] - 1.0) < 1e-9);
		CHECK(std::abs(j[1] - 1.0) < 1e-9);
	}
	// 手算对照（只动距离轴）：样本在原点、法向 +z；旧接收面在 (0,0,2)（cos=1、d²=4）、
	// 新接收面在 (0,0,4)（cos=1、d²=16）⟹ dist = 4/16 = 0.25、cos = 1、J = 0.25。
	{
		const auto j = factors(Vec3{0, 0, 4}, Vec3{0, 0, 2}, Vec3{0, 0, 0}, Vec3{0, 0, 1});
		CHECK(std::abs(j[0] - 0.25) < 1e-9);
		CHECK(std::abs(j[1] - 1.0) < 1e-9);
		CHECK(std::abs(j[2] - 0.25) < 1e-9);
	}
	// 手算对照（只动朝向轴）：两个接收面到样本**等距**（d² 都 = 1），但旧那个偏离样本法向，
	// 使 cos_old = 1/2 ⟹ dist = 1、cos = 2。⟹ "乘积 = 2"这件事全部由朝向轴贡献。
	{
		const auto j = factors(Vec3{0, 0, 1}, Vec3{0.8660254f, 0, 0.5f}, Vec3{0, 0, 0},
			Vec3{0, 0, 1});
		CHECK(std::abs(j[0] - 1.0) < 1e-5);
		CHECK(std::abs(j[1] - 2.0) < 1e-5);
		CHECK(std::abs(j[2] - 2.0) < 1e-5);
	}
	// 退化：旧接收面在样本切向（cos_old = 0）⟹ **返回三个 0**。
	// 🔴 变异红线：改回 1 ⟹ 本条红，而**下面那条"0 被丢弃"跟着红**。
	// 为什么 0 而不是 1：返回 1 = 把"测度比算不出来"当成"测度比是 1"，于是那条样本带着
	// **旧接收面的** weightSum 原封不动进当前像素，而当前像素把它当成按自己的密度抽出来的
	// —— 偏置直接进均值，且不报错（旧版就是这么写的）。返回 0 走"丢弃"这条诚实的路。
	const Vec3 tangent{0.0f, 0.0f, 1.0f};
	CHECK(factors(Vec3{2, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 0}, tangent)[2] == 0.0);
	// 样本恰在接收面上（两侧同时 d²→0、cos 同为 0）：0/0 没有定义 ⟹ 同样返回 0（不是 1）。
	CHECK(factors(P1, P1, P1, N)[2] == 0.0);
	// 🔴 **本轮显式化的退化分支**：两个接收面**都在样本法向的背面**（cos_new = cos_old = −1）。
	// ⚠ 旧写法（`saturate` 把两侧的负 cos 都压成 0 ⟹ 分母 ≤ 0）在这一条上**也是丢**，判决相同；
	//    本条钉的是"前提写在明处、并且能被红"——只要有人把朝向判点"简化"成只判一个符号，两个
	//    负号相消就给出 cos 比值 +1、dist = 4（距离 1 与 2）⟹ J = 4 完全在带内 ⟹ 被"合法地"复用。
	// 变异对照 M20：判点写成「两侧同号」或只判一侧 ⟹ 本条红（会给出 4 / 1 / 4）。
	{
		const auto j = factors(Vec3{0, 0, -1}, Vec3{0, 0, -2}, Vec3{0, 0, 0}, Vec3{0, 0, 1});
		CHECK(j[0] == 0.0);
		CHECK(j[1] == 0.0);
		CHECK(j[2] == 0.0);
	}
	// 法向与方向垂直时 cos 恰为 0（不是负数）——上面那条切向用例吃的就是这个。
	CHECK(dot3(N, Vec3{1, 0, 0}) == 0.0f);

	// ── 合法性判据（↔ `restirGiKeepJacobian`）：两条轴**各自** `[1/9,9]` 丢弃、`[1/3,3]` 钳制 ──
	// 就地钳制后把合成值写回 `j[2]`（与 shader 同一条：乘进 weightSum 的是**钳过之后**的乘积）。
	auto keep = [](std::array<double, 3>& j) {
		if (!(j[0] >= 1.0 / 9.0 && j[0] <= 9.0))
			return false;
		if (!(j[1] >= 1.0 / 9.0 && j[1] <= 9.0))
			return false;
		j[0] = std::clamp(j[0], 1.0 / 3.0, 3.0);
		j[1] = std::clamp(j[1], 1.0 / 3.0, 3.0);
		j[2] = j[0] * j[1];
		return true;
	};
	// 对照口径（**本轮换掉的那一版**，只用来让"形状变了"这件事机器可见）：对乘积一次判界。
	auto keepProductOld = [](double j) {
		if (j > 10.0 || j < 1.0 / 10.0)
			return std::pair<bool, double>{false, j};
		return std::pair<bool, double>{true, std::clamp(j, 1.0 / 3.0, 3.0)};
	};
	std::array<double, 3> j{0.0, 0.0, 0.0};
	// 单轴越界：距离轴 10.5 > 9 ⟹ 丢。
	j = {10.5, 1.0, 10.5};
	CHECK_FALSE(keep(j));
	// 单轴越界（下界那一侧）：朝向轴 0.09 < 1/9 ⟹ 丢。
	j = {1.0, 0.09, 0.09};
	CHECK_FALSE(keep(j));
	// 🔴 **两条函数是一对**：`restirGiJacobian` 退化时给的 0，两条带的下界必须把它丢掉。
	// 少了这条对账，"退化返回 0"就只是一句注释——0 若被放行，它会被钳到 1/3 再乘进
	// weightSum，那条样本**带着三分之一的权重**混进均值，而画面只是"糊了一点"。
	j = {0.0, 0.0, 0.0};
	CHECK_FALSE(keep(j));
	// 负因子（算子不该给出，护栏）同样落带外。
	j = {-1.0, -1.0, 1.0};
	CHECK_FALSE(keep(j));
	// 非有限同样落带外（NaN 与任何比较都是 false ⟹ 带口自己就拒；旧写法要靠上游 isfinite 兜）。
	j = {std::numeric_limits<double>::quiet_NaN(), 1.0, 1.0};
	CHECK_FALSE(keep(j));
	// doctest 不收 `a && b == c` 这种复合式（「Expression Too Complex」），逐条拆开写。
	j = {9.0, 1.0, 9.0};
	CHECK(keep(j));                       // 边界值本身**留**（带是闭的）
	CHECK(j[0] == 3.0);                   // 留 ≠ 照实：超出钳制带的那部分按 3 倍算
	CHECK(j[2] == 3.0);
	j = {1.0, 1.0 / 9.0, 1.0 / 9.0};
	CHECK(keep(j));
	CHECK(j[1] == 1.0 / 3.0);
	CHECK(j[2] == 1.0 / 3.0);
	j = {2.0, 2.0, 4.0};
	CHECK(keep(j));                       // 两轴都带内 ⟹ 都不动
	CHECK(j[2] == 4.0);
	// 🔴 形状判据（M19 的落点）：同样这批输入在**乘积口径**下的判决与新口径**不同**，
	// 而新口径的每一格都是"两条轴各自留、各自钳、再相乘"。三条各自对应一种几何：
	//  ① dist=6 · cos=2（乘积 12）：旧**丢**（12 > 10），新留 → 钳后 3×2 = 6。
	//     几何 = 距离比 √6 ≈ 2.45 且朝向比 2（两块面离样本差 2.45 倍、看它差 2 倍）。
	//  ② dist=0.2 · cos=6（乘积 1.2）：旧留并钳到 1.2，新留但按 1/3 × 3 = 1 算。
	//     几何 = 旧接收面离样本近 2.24 倍、而当前面看它更接近正面 6 倍（两侧都还看得见样本）。
	//  ③ dist=0.05 · cos=12（乘积 0.6）：旧**留**且照实用 0.6（0.6 本就在 `[1/3,3]` 里），
	//     新**丢**（两轴各自超界）。
	//     几何 = 距离比 0.224（样本几乎贴在旧接收面上）+ 朝向比 12（当前面侧对样本）。
	// 少了这三条，"两条带"会被读成"把旧的 10 改成 9"这种纯数值挪位。
	{
		std::array<double, 3> a{6.0, 2.0, 12.0};
		CHECK(keep(a));
		CHECK(a[2] == 6.0);
		CHECK_FALSE(keepProductOld(12.0).first);      // 对照：旧口径在这一格是"丢"
		std::array<double, 3> b{0.2, 6.0, 1.2};
		CHECK(keep(b));
		CHECK(b[2] == 1.0);
		CHECK(keepProductOld(1.2).first);             // 对照：旧口径留，但给的是 1.2
		CHECK(keepProductOld(1.2).second == 1.2);
		std::array<double, 3> c{0.05, 12.0, 0.6};
		CHECK_FALSE(keep(c));
		CHECK(keepProductOld(0.6).first);             // 对照：旧口径留，且照实用 0.6（不吃钳制）
		CHECK(keepProductOld(0.6).second == 0.6);
	}
	// 丢弃阈值（[1/9,9]）比钳制带（[1/3,3]）**宽** ⟹ "方向对但幅度大"的轴被钳住留下而不是丢掉。
	j = {4.0, 1.0, 4.0};
	CHECK(keep(j));
	CHECK(j[0] == 3.0);

	// ── 时域候选图案（↔ `restir_temporal.comp.slang::temporalDiscOffset`）：独立镜像 + 性质 ──
	//
	// ## 被测对象与射程
	// 图案住在 **入口单元**（`*.comp.slang`），而 slang 的 `import` 把 `.` 当路径分隔符 ⟹
	// 入口单元结构性不可 import（同一句理由逐字见 `restir_gi_offsets.slang` 文件头）⟹ 本用例
	// **不能**像 §2.7 那张偏移表那样直接调被测函数，只能走「独立第二实现 + 性质断言」，
	// 再配一组源树锚点（下面「源树契约」用例的 ②d 那组）钉住公式本体没被换掉。
	//
	// ## 期望值出处
	// 一次性 Python 脚本（标准库重跑同一条公式；`double` 与**逐操作折回 float32** 两版在同一张
	// 4096 点相位网格上给出**完全相同**的读数，所以下面这些整数期望对两种精度都成立）。
	// 良态相位 = 每条候选的分量距 `.5` 取整界的余度 > 0.02（实测最小的那枚 0.0336，
	// 而 float32 的 cos/sin 误差 ~1e-7 量级）——余度不够的相位不许拿来钉整数。
	//
	// ## 阳性锚点（钉的是图案"真的展开了"，不是"判据写严也能过"）
	//  ① 连续半径随 k **严格单调不减**、全部 ∈ (0.5, R] ⟹ "首条命中即停"拿到的就是最近的那条；
	//  ② 跨 4096 个相位可走到的纹素 = **21** 个（旧图案恒为 8，且每帧只用其中连续 4 个）；
	//  ③ 落回圆心只发生在**最内环**（k=1），占全部候选 3.203% ⟹ 调用点那条"跳过 (0,0)"的
	//     去重规则有活干（不是装饰）；候选之间互撞 **0**（一次扫描不会重复探测同一纹素）；
	//  ④ 9 个良态相位的逐条落点 = 脚本逐字给出的整数（sqrt 面积分层 / 黄金角增量 / 就近取整 /
	//     索引从 1 起，四个部件换掉任一个都分叉）。
	//
	// ## 🔴 变异红线声明（哪个变异让我红）
	//  ① 面积分层去掉 `sqrt`（写成 `r = k/N`）→ 逐条落点全分叉 + 单调性那两条仍然绿，
	//     所以**必须**靠 ④ 才抓得住（这就是"只钉性质不钉值"的漏洞，别删 ④）。
	//  ② 角度增量换成有理性的数（例 `0.5` = 半圈）→ ④ 红，且 ② 的可达纹素从 21 塌到 ≤ 8。
	//  ③ 索引从 0 起（`k` 不减 0.5）→ 第 1 条恒落圆心 ⟹ ③ 的"只有 k=1 会退化 / 3.203%"红。
	//  ④ 取整改成向零截断（照抄 §2.7 的口径）→ ④ 里 `−1` 变 `0`、`−2` 变 `−1` 各若干条红。
	//  ⑤ 半径常量 2 → 1 → ② 的可达纹素红（21 → 8）+ ③ 的退化率跳到 20% + ④ 的逐条落点分叉。
	//     🔴 这条**第一次实测时不成立**（只红源树锚点那 1 条）：那时 N/R 是手抄进镜像的字面量。
	//     改成 `slangNum` 从 shader 读之后才真红 —— 所以别把这三个常数抄回本地字面量。
	// 🔴 三个图案常数**从 shader 里读出来**当镜像的输入，不在这里抄第二份（抄了就是我改 shader
	// 的参数、镜像的性质期望不跟着红 —— 上面 ⑤ 那条红线就会静默失效）。读不到就红，不代默认值。
	// 下面三条 CHECK 钉的是"设计值就是这两个数"：镜像里所有整数期望（45 条逐条落点、可达 21、
	// 退化 3.2%）都绑在 N=5 / R=2 / 黄金角增量上，改它们 ⟹ 必须重跑脚本重新逐字给期望。
	const std::string discSrc = stripComments(readShader("restir_temporal.comp.slang"));
	double nRaw = -1.0, rRaw = -1.0, turnRaw = -1.0;
	CHECK_MESSAGE(slangNum(discSrc, "kTemporalDiscSamples", nRaw),
		"shader 里读不到 kTemporalDiscSamples（镜像没有输入了）");
	CHECK_MESSAGE(slangNum(discSrc, "kTemporalDiscRadius", rRaw),
		"shader 里读不到 kTemporalDiscRadius（镜像没有输入了）");
	CHECK_MESSAGE(slangNum(discSrc, "kGoldenTurn", turnRaw),
		"shader 里读不到 kGoldenTurn（镜像没有输入了）");
	const uint32_t kDiscSamples = nRaw > 0.0 ? uint32_t(nRaw) : 0u;
	const float kDiscRadius = float(rRaw);            // 单位 = 半分辨率纹素
	const float kDiscGoldenTurn = float(turnRaw);     // = (3 − √5)/2
	CHECK(kDiscSamples == 5u);
	CHECK(kDiscRadius == 2.0f);
	CHECK(kDiscGoldenTurn == 0.38196601125010515f);
	const float kDiscTwoPi = 6.283185307179586476925286766559f;   // ↔ `rtgi_hemi.slang::kTwoPi`
	// 独立镜像：全程单精度（与 shader 的 `float` 同口径），`round` = .5 远离零。
	auto discOffset = [&](float phase, uint32_t k) {
		const float r = std::sqrt((float(k) - 0.5f) / float(kDiscSamples)) * kDiscRadius;
		float turns = phase + float(k) * kDiscGoldenTurn;
		turns -= std::floor(turns);                     // frac
		const float angle = turns * kDiscTwoPi;
		const auto rnd = [](float v) {
			return v >= 0.0f ? std::floor(v + 0.5f) : std::ceil(v - 0.5f);
		};
		return std::pair<int, int>{int(rnd(std::cos(angle) * r)), int(rnd(std::sin(angle) * r))};
	};
	// ① 连续半径单调不减 + 上界（"由近及远"的前提）。
	{
		float prev = 0.0f;
		for (uint32_t k = 1u; k <= kDiscSamples; ++k) {
			const float r = std::sqrt((float(k) - 0.5f) / float(kDiscSamples)) * kDiscRadius;
			CHECK(r > prev);                       // 严格单调（k=1 起，故 prev 从 0 起）
			CHECK(r <= kDiscRadius);               // 恒在单位圆盘内（乘 R 后 ≤ R）
			prev = r;
		}
		CHECK(std::abs(std::sqrt(0.5f / 5.0f) * 2.0f - 0.632456f) < 1e-5f);   // r_1
		CHECK(std::abs(std::sqrt(4.5f / 5.0f) * 2.0f - 1.897367f) < 1e-5f);   // r_5
	}
	// ④ 逐条落点（9 个良态相位，期望值 = 上面那个脚本）。
	{
		struct Want { float phase; std::pair<int, int> off[5]; };
		const Want want[9] = {
			{0.0f,            {{0, 0}, {0, -1}, {1, 1}, {-2, 0}, {2, -1}}},
			{0.1f,            {{-1, 0}, {1, -1}, {0, 1}, {-1, -1}, {2, 0}}},
			{0.25f,           {{0, 0}, {1, 0}, {-1, 1}, {0, -2}, {1, 2}}},
			{1.0f / 3.0f,     {{0, -1}, {1, 1}, {-1, 0}, {1, -1}, {0, 2}}},
			{0.5f,            {{0, 0}, {0, 1}, {-1, -1}, {2, 0}, {-2, 1}}},
			{0.618034f,       {{1, 0}, {-1, 1}, {0, -1}, {1, 1}, {-2, 0}}},
			{0.75f,           {{0, 0}, {-1, 0}, {1, -1}, {0, 2}, {-1, -2}}},
			{0.9f,            {{0, 1}, {-1, -1}, {1, 0}, {-2, 1}, {1, -2}}},
			{0.999f,          {{0, 0}, {0, -1}, {1, 1}, {-2, 0}, {2, -1}}},
		};
		for (const auto& w : want) {
			for (uint32_t k = 1u; k <= kDiscSamples; ++k) {
				const auto got = discOffset(w.phase, k);
				CHECK_MESSAGE(got == w.off[k - 1],
					"相位 " << w.phase << " 第 " << k << " 条：图案公式被改动");
			}
		}
	}
	// ②③ 相位全域：可达纹素 / 退化只发生在最内环 / 互撞为零 / 分量不出切比雪夫半径 2。
	{
		// 可达集与"同一次扫描内是否重复"都用 5×5 布尔网格（分量 ∈ [−2,2]，偏移 +2 落格），
		// 不引 <set>：本文件 GMF 没有它，为一处判据加头文件不如用一个更小的数据结构。
		std::array<bool, 25> reach{};
		std::array<bool, 25> nonCenter{};   // 可达集里剔掉"(0,0) 那一档"（与旧图案的 8 同口径比）
		uint32_t reachCount = 0, nonCenterCount = 0, collapse = 0, dupe = 0, maxAbs = 0, outOfBox = 0;
		std::array<uint32_t, 6> collapseByK{};      // 下标 = k（1..5）
		const auto cell = [](const std::pair<int, int>& o) {
			return (o.second + 2) * 5 + (o.first + 2);
		};
		for (uint32_t i = 0; i < 4096u; ++i) {
			const float phase = float(i) / 4096.0f;
			std::array<bool, 25> seen{};
			for (uint32_t k = 1u; k <= kDiscSamples; ++k) {
				const auto o = discOffset(phase, k);
				// 越界先自己数，**不**在此处发断言（一条候选一发断言会把全域扫描的断言数
				// 灌到四万条，把台账里"断言数变化"这个信号彻底淹掉 —— 见下面 outOfBox 那条）。
				if (std::abs(o.first) > 2 || std::abs(o.second) > 2) {
					++outOfBox;
					continue;
				}
				const size_t c = size_t(cell(o));
				if (!reach[c]) { reach[c] = true; ++reachCount; }
				if (!(o.first == 0 && o.second == 0)) nonCenter[c] = true;
				maxAbs = std::max(maxAbs, uint32_t(std::abs(o.first)));
				maxAbs = std::max(maxAbs, uint32_t(std::abs(o.second)));
				if (o.first == 0 && o.second == 0) {
					++collapse;
					++collapseByK[k];
				} else if (seen[c]) {
					++dupe;                 // 同一次扫描里两条撞在同一纹素
				}
				seen[c] = true;
			}
		}
		for (size_t c = 0; c < nonCenter.size(); ++c)
			if (nonCenter[c])
				++nonCenterCount;
		// 上界判据先于一切：分量跑出 ±2 = 半径被改大，`cell()` 的 5×5 网格就装不下它了。
		CHECK(outOfBox == 0u);           // 全部候选都在切比雪夫半径 2 = kTemporalDiscRadius 内
		CHECK(reachCount == 21u);        // 21 = 20 个非零偏移 + 舍回圆心的那一格
		CHECK(nonCenterCount == 20u);    // ← 与旧图案同口径可比：那张 8 项环表恒为 8 个
		CHECK(maxAbs == 2u);             // 半径**确实**被用到（退回 1 的话这里会是 1 ⟹ 变异 ⑤ 红）
		CHECK(dupe == 0u);               // 一次扫描 5 条互不重复（除下面那条 (0,0)）
		CHECK(collapseByK[1] == collapse);   // 退化**只**发生在最内环
		// 3.203%（4096 点网格）：去重规则的"工作量"。判区间而不是判等值——它随相位网格的
		// 取点方式漂 ±0.2 个百分点，而它要挡的是"跳到 20%（半径退回 1）/ 掉到 0（分层被改平）"
		// 那一类结构性变化。30..34 = 千分比上下界。
		const uint32_t probes = 4096u * kDiscSamples;
		CHECK(collapse * 1000u > probes * 30u);
		CHECK(collapse * 1000u < probes * 34u);
	}
}

// ── 时域年龄上限的**逐像素分层图案**（↔ `restir_temporal.comp.slang::ageLimitAtPixel`）──────
//
// ## 被测对象与射程
// 图案住在**入口单元**（`*.comp.slang`）⟹ 与上面那条圆盘用例同样不能 import，只能走
// 「独立第二实现 + 性质断言」+ 一组源树锚点（「restir gi 源树契约」用例的 ⑤b 那组）。
//
// ## 这条用例存在的**唯一理由**：把上限从"每帧重掷"改成"每像素固定"之后，承重的那件事
// 不再是"分布均匀"，而是**"任何一小片里各档都有"**。每像素只抽一次 ⟹ 一片像素如果共享
// 同一个短上限，它们就**永久**一起扔历史（旧口径每帧重掷，同一片共享的坏运气每帧换一批）。
// 分布形状本身（15 档 / 15..29 / 均值 21.97）是**抄过来的旧值**，本轮不动（净室计划 §10.2），
// 所以钉死形状不是本用例的重点；重点全在下面那三条空间性质。
//
// ## 期望值出处
// 一次性 Python 脚本 `/tmp/opencode/w6/final_numbers.py`（标准库重跑同一条整数公式，
// 与被测实现无共享代码）。下面每个整数都是它给出的，不是从 shader 抄的。
//
// ## 阳性锚点（钉"分层真的成立"，不是"判据写严也能过"）
//  ① **每个对齐 16×16 块内 256 个槽两两不同、且 15 档全齐**（880 个完整块，0 例外）
//     ⟹ "整片同时死出历史"的上界被压到一个块的大小，而不是"碰运气不撞上"。
//  ② **任一对齐 2×2 子块的 4 个像素落在 4 个不同四分位**（56320/56320 = 100.000%）
//     ⟹ 最小的四邻域就已经把值域铺满，不是靠大样本摊平的。
//  ③ 相邻同值率 水平 0.403% / 垂直 0.432%，而同分布的逐像素白噪声是 **6.6%**（= 1/15）
//     ⟹ 同档像素几乎不粘连；同值最大连通块 3 个纹素（对照：白噪声 7、旧的每帧重掷 9）。
//  ④ 跨一块的同值率 6.343%（≈ 白噪声水平）⟹ 块与块之间**不相关**（数字网本身对滑窗是
//     有周期的，去周期全靠那个块级平移）。
//
// ## 🔴 变异红线声明（哪个变异让我红）
// 🔴 **先分清两件事**：镜像用例钉的是「镜像 ↔ 常量表 ↔ 逐点期望」，它**看不见 shader**；
//    源树锚点（「restir gi 源树契约」⑤b 那组）才把 shader 的**位序与盐值**钉在镜像所建模的
//    那一式上。两边都必须在，缺一边就是假绿 —— 这条不是推测：实测「`shift = 0u`」和
//    「盐值 19→21」两个变异在补源树锚点**之前**全绿（镜像与常量表谁都没变）。
//
// **红在源树锚点**（shader 侧改动）：
//  ① 删掉块级平移（`shift = 0u`）/ 换盐值 / 交换 Morton 的两个轴参数 / 把位反序的宽度写成
//     `kAgeLimitTileBits` / 档位算式改形式 ⟹ ⑤b 反向半边 4 的那 6 条逐字锚红。
//  ② 重新吃帧号（`+ push.frameIndex * 13u`）→ `countAll(temporal, "push.frameIndex") == 1` 红
//     （镜像测不出跨帧性，红的是这里；后来人别以为性质用例覆盖了它）。
//
// **红在镜像用例**（构造本身被等价改写或换掉时，下面这些数会跟着塌）：
//  ③ 删掉块级平移（镜像里 `withShift=false`）→ ④ 那格「跨一块同值率」从 6.343% 跳到
//     **100.000%** 红；用例内已把这条对照**自己算一遍并钉住**（`crossSameNoShift > 0.99`），
//     所以判据失效时会当场出声，而不是安静地恒真。
//  ④ 去掉 Morton 交织、改 `(位反序(x) << 4 | 位反序(y))`（Hammersley 拼法）→ 垂直相邻同值率
//     从 0.432% 涨到 **52.868%**、最大连通块 3 → 48 ⟹ ③ 那组红（两个轴的位不再交替进高位）。
//  ⑤ 去掉位反序（直接拿 Morton 码）→ 相邻同值率 水平 **72.618%** / 垂直 **61.015%** ⟹ 红。
//  ⑥ 换成逐像素白噪声 → 相邻同值率 6.72% / 最大连通块 7 ⟹ 红（用例内的白噪声对照钉着）。
//  ⑦ 块位宽 4 → 3（8×8 块）→ 逐点期望全分叉 +「每档占比 ∈ [6.6%, 7.1%]」红（64 槽摊 15 档
//     会摊成 6.25%/7.81%）。⚠ 三条空间性质**都还绿** ⟹ 位宽只能靠逐点期望与占比带钉住。
//  ⑧ 把上限整体加一档（`span + 1`）→ 逐点期望与"值域 = [15, 30)"红（本轮不许动数值）。
TEST_CASE("restir gi 时域年龄上限：逐像素 15 档数字网（块内双射 / 2×2 铺满四分位 / 块间去相关）") {
	// 🔴 两个形状常数**从 shader 读**，不抄第二份（手抄的副本不承重 → 上面 ⑤ 那条红线就会
	// 静默失效）。读不到就红，不代默认值。
	const std::string ageSrc = stripComments(readShader("restir_temporal.comp.slang"));
	double ageMaxRaw = -1.0, bitsRaw = -1.0;
	CHECK_MESSAGE(slangNum(ageSrc, "kMaxReservoirAge", ageMaxRaw),
		"shader 里读不到 kMaxReservoirAge（镜像没有输入了）");
	CHECK_MESSAGE(slangNum(ageSrc, "kAgeLimitTileBits", bitsRaw),
		"shader 里读不到 kAgeLimitTileBits（镜像没有输入了）");
	const uint32_t kAgeMax = ageMaxRaw > 0.0 ? uint32_t(ageMaxRaw) : 0u;
	const uint32_t kAgeBits = bitsRaw > 0.0 ? uint32_t(bitsRaw) : 0u;
	// 形状 = 抄来的旧值，本轮不动（净室计划 §10.2）；改它们 = 一次独立的扫参，要重跑
	// `/tmp/opencode/w6/final_numbers.py` 重新逐字给下面所有期望。
	CHECK(kAgeMax == 30u);
	CHECK(kAgeBits == 4u);

	const uint32_t span = kAgeMax / 2u;              // 15 档，上限取 [15, 30)
	const uint32_t side = 1u << kAgeBits;            // 分层块边长（半分辨率纹素）
	const uint32_t slots = side * side;              // 每块槽数 = 2^(2·bits)
	// 独立镜像：位反序走**查表**（8 位反序 = 两个 4 位 nibble 各自反序再交换），被测那版是逐位
	// 循环；两条路只在公式等价时同值，下面第 0 段把等价性在全部 256 个输入上对拍掉。
	const uint32_t revTab[16] = { 0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15 };
	auto hashU = [](uint32_t x) {
		x ^= x >> 16; x *= 0x7feb352du;
		x ^= x >> 15; x *= 0x846ca68bu;
		x ^= x >> 16;
		return x;
	};
	auto morton = [&](uint32_t ix, uint32_t iy) {
		uint32_t m = 0u;
		for (uint32_t i = 0u; i < kAgeBits; ++i)
			m |= (((ix >> i) & 1u) << (2u * i)) | (((iy >> i) & 1u) << (2u * i + 1u));
		return m;
	};
	auto slot = [&](uint32_t x, uint32_t y, uint32_t tilesX, bool withShift) {
		const uint32_t m = morton(x & (side - 1u), y & (side - 1u));
		const uint32_t net = (revTab[m & 15u] << 4u) | revTab[(m >> 4u) & 15u];
		const uint32_t sh = withShift
			? hashU(((y >> kAgeBits) * tilesX + (x >> kAgeBits)) * 19u + 5u) & (slots - 1u) : 0u;
		return (net + sh) & (slots - 1u);
	};
	auto limitAt = [&](uint32_t x, uint32_t y, uint32_t tilesX, bool withShift = true) {
		return span + slot(x, y, tilesX, withShift) * span / slots;
	};

	constexpr uint32_t halfW = 640u, halfH = 360u;   // 交付档半分辨率网格
	const uint32_t tilesX = (halfW + side - 1u) / side;
	CHECK(tilesX == 40u);

	// 数字网的代数身份：**交织与位反序可交换，代价是交换两个轴**
	//（`位反序(Morton(x,y)) == Morton(反序(y), 反序(x))`）。它就是"各向同性"的出处：
	// 两个轴的位被**交替**塞进码的高位，所以沿 x 或沿 y 挪一格都会把值掀翻半个量程；
	// 而 Hammersley 拼法 `(反序(x) << bits) | 反序(y)` 把 y 全塞进低位 ⟹ 垂直方向跨不过
	// 档位边界（实测垂直同值率 52.9%，下面 ③ 的反向对照）。
	for (uint32_t x = 0u; x < side; ++x)
		for (uint32_t y = 0u; y < side; ++y) {
			const uint32_t m = morton(x, y);
			const uint32_t viaTable = (revTab[m & 15u] << 4u) | revTab[(m >> 4u) & 15u];
			CHECK(viaTable == morton(revTab[y], revTab[x]));
		}

	// ── ①② 形状与三条空间性质（全域 230 400 个半分辨率纹素）────────────────────────────
	{
		std::vector<uint32_t> hist(kAgeMax + 1u, 0u);
		uint32_t lo = 0xffffffffu, hi = 0u;
		double sum = 0.0, adjSameH = 0.0, adjSameV = 0.0, adjTotH = 0.0, adjTotV = 0.0;
		std::vector<std::vector<uint32_t>> lim(halfH, std::vector<uint32_t>(halfW, 0u));
		for (uint32_t y = 0u; y < halfH; ++y)
			for (uint32_t x = 0u; x < halfW; ++x) {
				const uint32_t v = limitAt(x, y, tilesX);
				lim[y][x] = v;
				hist[v]++;
				lo = std::min(lo, v); hi = std::max(hi, v);
				sum += static_cast<double>(v);
				if (x + 1u < halfW) { adjTotH += 1.0; adjSameH += (v == limitAt(x + 1u, y, tilesX)); }
				if (y + 1u < halfH) { adjTotV += 1.0; adjSameV += (v == limitAt(x, y + 1u, tilesX)); }
			}
		const double tot = static_cast<double>(halfW) * static_cast<double>(halfH);
		CHECK_MESSAGE(lo == span, "值域下界不再是 kMaxReservoirAge/2（本轮不动数值）");
		CHECK_MESSAGE(hi == kAgeMax - 1u, "值域上界不再是 kMaxReservoirAge-1（本轮不动数值）");
		const double mean = sum / tot;
		CHECK_MESSAGE(mean > 21.9, "均值掉出带下界：上限被整体调小");
		CHECK_MESSAGE(mean < 22.1, "均值掉出带上界：上限被整体调大");
		uint32_t bands = 0u;
		double bandMin = 1.0, bandMax = 0.0;
		for (uint32_t v = span; v < kAgeMax; ++v)
			if (hist[v] != 0u) {
				++bands;
				const double share = static_cast<double>(hist[v]) / tot;
				bandMin = std::min(bandMin, share); bandMax = std::max(bandMax, share);
			}
		CHECK(bands == span);                       // 15 档全出现
		// 每档占比 ∈ [6.6%, 7.1%]（理想 1/15 = 6.667%；64 槽那档会摊成 6.25..7.81 ⟹ 变异 ⑤ 红）
		CHECK(bandMin > 0.065);
		CHECK(bandMax < 0.071);
		// ③ 相邻同值率：分层要求 < 1%，而同分布白噪声 = 1/15 = 6.67%（下面反向用例给数）
		CHECK(adjSameH / adjTotH < 0.01);
		CHECK(adjSameV / adjTotV < 0.01);

		// ① 每个完整 16×16 块：256 个槽两两不同（双射）且覆盖全部 15 档。
		uint32_t badBij = 0u, badCover = 0u, blocks = 0u;
		std::vector<uint8_t> seenSlot(slots, 0u);
		for (uint32_t by = 0u; by + side <= halfH; by += side)
			for (uint32_t bx = 0u; bx + side <= halfW; bx += side) {
				++blocks;
				std::fill(seenSlot.begin(), seenSlot.end(), 0u);
				std::vector<uint8_t> seenBand(kAgeMax + 1u, 0u);
				for (uint32_t j = 0u; j < side; ++j)
					for (uint32_t i = 0u; i < side; ++i) {
						const uint32_t s = slot(bx + i, by + j, tilesX, true);
						if (seenSlot[s]++ != 0u) ++badBij;
						seenBand[limitAt(bx + i, by + j, tilesX)] = 1u;
					}
				uint32_t cover = 0u;
				for (uint32_t v = span; v < kAgeMax; ++v) cover += seenBand[v];
				if (cover != span) ++badCover;
			}
		CHECK(blocks == (halfH / side) * tilesX);    // 22 × 40 = 880 个完整块
		CHECK_MESSAGE(badBij == 0u, "块内槽不双射：分层塌了，同档开始成团");
		CHECK_MESSAGE(badCover == 0u, "有块没铺满 15 档：那片像素会一起扔历史");
		// ② 任一对齐 2×2 子块四点落四个不同四分位（这是**硬**保证，不是统计）。
		uint32_t quad = 0u, quadOk = 0u;
		for (uint32_t by = 0u; by + side <= halfH; by += side)
			for (uint32_t bx = 0u; bx + side <= halfW; bx += side)
				for (uint32_t j = 0u; j < side; j += 2u)
					for (uint32_t i = 0u; i < side; i += 2u) {
						const uint32_t q0 = slot(bx + i, by + j, tilesX, true) >> (2u * kAgeBits - 2u);
						const uint32_t q1 = slot(bx + i + 1u, by + j, tilesX, true) >> (2u * kAgeBits - 2u);
						const uint32_t q2 = slot(bx + i, by + j + 1u, tilesX, true) >> (2u * kAgeBits - 2u);
						const uint32_t q3 = slot(bx + i + 1u, by + j + 1u, tilesX, true) >> (2u * kAgeBits - 2u);
						++quad;
						quadOk += (q0 != q1 && q0 != q2 && q0 != q3 && q1 != q2 && q1 != q3 && q2 != q3);
					}
		CHECK(quad == (halfH / side) * tilesX * (side / 2u) * (side / 2u));
		CHECK_MESSAGE(quadOk == quad, "有 2×2 子块落进同一个四分位：各向同性/交织被改坏");
		// ④ 跨一块的同值率：块间必须**不相关**（≈ 白噪声的 1/15），去掉平移就是 100%。
		double crossSame = 0.0, crossTot = 0.0, crossSameNoShift = 0.0;
		for (uint32_t y = 0u; y < halfH; ++y)
			for (uint32_t x = 0u; x + side < halfW; ++x) {
				crossTot += 1.0;
				crossSame += (limitAt(x, y, tilesX) == limitAt(x + side, y, tilesX));
				crossSameNoShift += (limitAt(x, y, tilesX, false) == limitAt(x + side, y, tilesX, false));
			}
		CHECK(crossSame / crossTot > 0.03);
		CHECK(crossSame / crossTot < 0.10);
		CHECK_MESSAGE(crossSameNoShift / crossTot > 0.99,
			"反向对照失守：这条判据抓不住「删掉块级平移」，整个 ④ 是假的");

		// 🔴 反向对照：同分布的**逐像素白噪声**必须在这三条上明显更差（判据的射程自证）。
		auto white = [&](uint32_t x, uint32_t y) { return span + (hashU(x + y * halfW) & (slots - 1u)) * span / slots; };
		double wSameH = 0.0;
		for (uint32_t y = 0u; y < halfH; ++y)
			for (uint32_t x = 0u; x + 1u < halfW; ++x)
				wSameH += (white(x, y) == white(x + 1u, y));
		CHECK(wSameH / adjTotH > 0.05);              // ≈ 1/15 = 6.7%，是分层版的 16 倍

		// 同值最大连通块（4 邻域）：分层版 ≤ 4；白噪声 7、无位反序 51、Hammersley 48。
		auto maxComponent = [&](auto value) {
			std::vector<uint8_t> done(static_cast<size_t>(halfW) * halfH, 0u);
			std::vector<std::pair<uint32_t, uint32_t>> stack;
			uint32_t mx = 0u;
			for (uint32_t y0 = 0u; y0 < halfH; ++y0)
				for (uint32_t x0 = 0u; x0 < halfW; ++x0) {
					if (done[static_cast<size_t>(y0) * halfW + x0] != 0u)
						continue;
					const uint32_t v = value(x0, y0);
					stack.emplace_back(x0, y0);
					done[static_cast<size_t>(y0) * halfW + x0] = 1u;
					uint32_t n = 0u;
					while (!stack.empty()) {
						const auto [cx, cy] = stack.back();
						stack.pop_back();
						++n;
						const int32_t dxs[4] = { 1, -1, 0, 0 }, dys[4] = { 0, 0, 1, -1 };
						for (int32_t k = 0; k < 4; ++k) {
							const int32_t ax = static_cast<int32_t>(cx) + dxs[k];
							const int32_t ay = static_cast<int32_t>(cy) + dys[k];
							if (ax < 0 || ay < 0 || static_cast<uint32_t>(ax) >= halfW
								|| static_cast<uint32_t>(ay) >= halfH)
								continue;
							const size_t idx = static_cast<size_t>(ay) * halfW + static_cast<uint32_t>(ax);
							if (done[idx] != 0u || value(static_cast<uint32_t>(ax), static_cast<uint32_t>(ay)) != v)
								continue;
							done[idx] = 1u;
							stack.emplace_back(static_cast<uint32_t>(ax), static_cast<uint32_t>(ay));
						}
					}
					mx = std::max(mx, n);
				}
			return mx;
		};
		const uint32_t compStrat = maxComponent([&](uint32_t x, uint32_t y) { return lim[y][x]; });
		const uint32_t compWhite = maxComponent([&](uint32_t x, uint32_t y) { return white(x, y); });
		CHECK_MESSAGE(compStrat <= 4u, "同档连成片：一片像素会同一帧扔历史");
		CHECK(compWhite > compStrat);
	}

	// ── 逐点期望：整条构造（交织 / 位反序 / 平移 / 档位算式）换掉任何一个部件都分叉 ────────
	{
		struct Want { uint32_t x, y, slot, lim; };
		const Want want[] = {
			{  0u,   0u,  62u, 18u }, {  1u,  0u, 190u, 26u }, {  0u,  1u, 126u, 22u },
			{  1u,   1u, 254u, 29u }, {  7u,  9u,  39u, 17u }, { 15u, 15u,  61u, 18u },
			{ 16u,   0u, 251u, 29u }, { 17u,  3u, 203u, 26u }, { 40u,200u, 240u, 29u },
			{300u, 123u,  73u, 19u }, {611u, 77u, 173u, 25u }, {639u,359u, 130u, 22u },
		};
		for (const auto& w : want) {
			CHECK_MESSAGE(slot(w.x, w.y, tilesX, true) == w.slot,
				"像素 " << w.x << "," << w.y << " 的槽变了（构造被改动）");
			CHECK_MESSAGE(limitAt(w.x, w.y, tilesX) == w.lim,
				"像素 " << w.x << "," << w.y << " 的上限变了（档位算式被改动）");
		}
	}
}

// ── 沸腾过滤（boiling filter）**已删除**：这一组是反向锚点 ────────────────────────────────
//
// 2026-11-13 按净室口径删掉参考实现特有的沸腾过滤（公开论文没有这条机制；判决 = scope cut，
// 规格 §9 第 30 行）。原来这里测的是**正向契约**（阈值算式 `10/clamp(s)−9`、权重口径
// `lum(radiance)·weightSum`、非零分母、barrier 到达性、push 两格）。那些正向断言随实现一起
// 下线，**但位置不空着**：换成正向锚点的反面——同样的名字/算式/键名若被顺手抄回来，必须红。
//
// ## 这一组钉什么（每一条都是"旧机制不许回来"的可执行形式）
//
//  · 判据与权重的**具名函数**（`restirGiShouldBoil` / `restirGiBoilingWeight` /
//    `diReservoirShouldBoil` / `diReservoirBoilingWeight`）：它们一旦回来，就说明有人把整条
//    机制接回去了——而接回去要走 §9 的"何时接回"那一条（先有读数和判据），不是删掉这组断言。
//  · **阈值算术本体**（`10.0 / clamp(strength, 1e-6, 1.0) - 9.0`、`41.0f`）：只钉名字不钉算式
//    会让"换个名字就地写一份"漏过去。
//  · **组内归约的三件套**（`groupshared`、`kBoilingGroup*`、`boilingGroupAverageNonzero`、
//    两条 `GroupMemoryBarrierWithGroupSync`）：没有它们就没有"越界线程必须参与"那条线程布局
//    纪律，`main` 的早退形态也就该是早退——两者一起钉住"删干净了"。
//  · **push 两格与配置两键**（`boilingEnabled` / `boilingStrength` / `boiling_filter` /
//    `rtgiBoilingFilter`）：它们回来了而 shader 不读 = 两份真相；配置回来了而不登记 = 未知键。
//
// ## 阳性锚点（读空文件也是"没有这些名字"）
//
// 每份被扫的文件都先钉一条**必须存在**的代码行（`.Close(`、
// `g_out0[px] = restirGiPackPoint`、`storeReservoir(` 等）：源树路径漂了、文件读空时那些
// `== npos` 会全绿，这条把它变成红。

// ── spatial 的邻居偏移表（↔ `rtgi_restir_offsets.cppm::makeRestirNeighborOffsets`）─────────
//
// ## 被测对象与射程
//
// 这是本文件里**唯一一条真跑引擎函数**的判据（其余是 CPU 闭式镜像 + 源树对账）：
// `makeRestirNeighborOffsets` 是纯函数，直接调它，不需要设备、不需要 GPU 探针。
//
// ## 图案是什么（规格 §2.7）
//
// Halton(base 2, 3) 的前 8192 项 → 同心映射（Shirley–Chiu）→ **单位圆盘**，直接存 float2、
// 无整数量化。期望值出处 = **另一件工具**：一份用 Python 标准库 `math` 独立重跑同一条公式
// 的临时脚本（逐步舍入到 float32，脚本不入库、与被测实现无共享代码）；下面写死的就是它算出
// 来的值，不是从被测实现抄的。
//
// ## 阳性锚点（"图案真的填满了圆盘"，不是"判据写严也能过"）
//
//  - 8192 项**全部**在单位圆盘内（`r ≤ 1`），且最大半径 ∈ [0.999, 1.0]（实测 0.9998984）；
//  - 半径 > 0.5 的项 6146 个、> 0.9 的 1560 个（按面积均匀分布的理论值是 6144 / 1556）；
//  - 8192 项**互不重复**；任意两点最小间距 0.00409（不能塌缩成少数几个值）；
//  - 两分量均值 ≈ 0（实测 −9.0e−5 / −4.0e−4）；同输入两次调用**逐位**相同。
//
// ## 🔴 "不再有整数量化"的判据
//
// 老表的每个分量都是 `int8 / 127` ⟹ 落在 1/127 网格上（16384 个分量全中）。新构造的分量
// 分母只含 2 的幂与 3 的幂，127 是质数 ⟹ **一个都落不到网格上**（实测 0 / 16384）。
// 这条同时是把老口径接回来时的第一道红线。
//
// ## 🔴 变异红线声明（哪个变异让我红）
//
//  ① base 换掉（2↔3）→ 对拍项前 5 项就分叉、均值/分布形状也变 ⟹ 红。
//  ② 同心映射换成别的圆盘映射（例：`r = sqrt(u), θ = 2πv`）→ 对拍项红（两种映射都按面积
//     均匀，半径分布相同，所以**只能**靠对拍项抓；这是"必须钉具体值"的理由）。
//  ③ 索引从 0 起（不跳过原点）→ 第 0 项变 (0,0) ⟹ 对拍项整体后移一位、最小半径 0 ⟹ 红。
//  ④ 重新引入 1/127 量化 → "落在 1/127 网格上的分量 = 0" 红（量化后 16384 个全中）。
//  ⑤ 半径再乘一个放大系数（老口径那类 ~2 倍）→ `maxRadius ∈ [0.999, 1.0]` 红。
//  ⑥ 循环条件按字节写成 `count * 2` → 项数那条红（会返回 16384 项）。
//  ⑦ 掩码写成 7u（旧的 8 项起点）→ 掩码/表长那三条红 + shader 侧源树对账红。
//  ⑧ 生成物字段换序（offsetX / offsetY 互换）而不同步本表 → 对拍项两个分量互换 ⟹ 红
//     （这条同时是"指定初始化"那条红线的机器判据：位置初始化时它才会真的红）。
TEST_CASE("spatial 邻居偏移表：8192 项 Halton(2,3)→同心映射、半径上界 1.0、无量化、确定性") {
	// ── 表长与掩码（两份声明之一，另一份在 shader 的 kNeighborOffsetMask，源树用例判）──
	CHECK(kRestirNeighborOffsetCount == 8192u);
	CHECK(kRestirNeighborOffsetMask == 8191u);
	CHECK(kRestirNeighborOffsetMask == kRestirNeighborOffsetCount - 1u);
	// 掩码能当模用**的前提**是项数为 2 的幂（`(startIdx + i) & mask` ≡ 取模）。
	// 少了这条，上面那条断言在 8191 这种"看着像"的值上也会过。
	CHECK((kRestirNeighborOffsetCount & (kRestirNeighborOffsetCount - 1u)) == 0u);
	// 元素 stride 是 buffer 尺寸算式的唯一因子（R4 现场比 ArrayStride == sizeof，这里钉
	// C++ 单边；8B 写错 = 整张表从第 1 项起错位）。
	CHECK(sizeof(RestirNeighborOffset) == 8);

	const std::vector<RestirNeighborOffset> table = makeRestirNeighborOffsets();
	// ── 项数（变异 ⑥）──
	REQUIRE(table.size() == kRestirNeighborOffsetCount);

	// ── 对拍项：开头 5 项 + 中段 + 末项（变异 ①②③⑧）──
	// 期望值出处 = 上面说的独立脚本。浮点上限（`std::cos` / `std::sin`）在不同 libm 之间
	// 有 1-2 ulp 差，所以用 `epsilon(1e-5)` 而不是逐位相等；分量**不**再是 1/127 的整数倍，
	// 逐位相等那种写法在这里本来就不成立。
	const auto approx = [](float expected) {
		return doctest::Approx(static_cast<double>(expected)).epsilon(1e-5);
	};
	// 第 0 项的 `(a, b) = (0, −1/3)` 不触发圆心分支：走 else 支、`a/b = 0` ⟹ `θ = π/2`、
	// y = r = −1/3，x 只剩 `cos(π/2)` 在 float 下的残差（实测 1.46e-8）。
	CHECK(std::abs(table[0].offsetX) < 1e-6f);
	CHECK(table[0].offsetY == approx(-1.0f / 3.0f));
	CHECK(table[1].offsetX == approx(-0.433012694f));
	CHECK(table[1].offsetY == approx(0.250000030f));
	CHECK(table[2].offsetX == approx(0.376225889f));
	CHECK(table[2].offsetY == approx(-0.680729270f));
	CHECK(table[3].offsetX == approx(-0.744928777f));
	CHECK(table[3].offsetY == approx(-0.087069683f));
	CHECK(table[4].offsetX == approx(0.192287251f));
	CHECK(table[4].offsetY == approx(0.521217465f));
	// 中段与末项**不是冗余**：单点对拍抓不到"序列在长索引上分岔"（例：radical inverse 的
	// 精度处理写错、或把 `index` 换成 `index + 1` 只在前几项恰好同值）。
	CHECK(table[1000].offsetX == approx(0.141817078f));
	CHECK(table[1000].offsetY == approx(0.332719475f));
	CHECK(table[4096].offsetX == approx(0.000191711f));
	CHECK(table[4096].offsetY == approx(0.527511060f));
	CHECK(table[8191].offsetX == approx(-0.944471598f));
	CHECK(table[8191].offsetY == approx(0.328221411f));

	// ── 全表判据（阳性锚点，见文件头上方那组）──────────────────────────────────────────
	// 闭式上界：`r = max(|a|,|b|) ≤ 1` 且 `|(cosθ,sinθ)| = 1` ⟹ `|(x,y)| ≤ 1`。
	constexpr float kMaxRadius = kRestirNeighborOffsetMaxRadiusBound;
	int outside = 0;
	int beyondHalf = 0;  // 半径 > 0.5 的项数（判"真的按面积填满"）
	int nearFull = 0;    // 半径 > 0.9 的项数
	int onGrid = 0;      // 落在 1/127 网格上的分量数（"不再有整数量化"）
	float maxRadius = 0.0f;
	float minRadius = 2.0f;
	for (const auto& o : table) {
		const float r = std::sqrt(o.offsetX * o.offsetX + o.offsetY * o.offsetY);
		maxRadius = std::max(maxRadius, r);
		minRadius = std::min(minRadius, r);
		if (r > kMaxRadius)
			++outside;
		if (r > 0.5f)
			++beyondHalf;
		if (r > 0.9f)
			++nearFull;
		// 量化判据：老口径下每个分量都是 `整数 / 127` ⟹ `c * 127` 是整数值。
		for (const float c : {o.offsetX, o.offsetY}) {
			const float scaled = c * 127.0f;
			if (scaled == std::round(scaled))
				++onGrid;
		}
	}
	CHECK(outside == 0);
	// 🔴 量化回归判据：一个分量都不许落在 1/127 网格上（实测 0 / 16384）。
	CHECK(onGrid == 0);
	// 两条**反向**锚点：圆盘必须真的被填满到接近上界。少了它们，"判据写严/半径缩水"
	// 都能靠上面的 `outside == 0` 蒙过去。
	CHECK(beyondHalf > 6000);  // 实测 6146 / 8192（面积均匀的理论值 6144）
	CHECK(nearFull > 1400);    // 实测 1560 / 8192（理论值 1556）
	CHECK(maxRadius <= kMaxRadius);
	CHECK(maxRadius >= 0.999f);  // 实测 0.9998984：上界 1.0 真的被逼近
	CHECK(maxRadius < 1.0f);     // Halton 点取不到方角 ⟹ 严格小于
	CHECK(minRadius > 0.0f);     // 第 0 项（原点）必须被跳过

	// ── 互不重复 + 最小间距（"8192 项不是几个值轮转"）────────────────────────────────────
	// 按 (x, y) 排序后相邻相等即重复；同时用排序结果算最小间距（x 方向扫窗，O(n·k)）。
	std::vector<uint32_t> order(table.size());
	for (uint32_t i = 0; i < static_cast<uint32_t>(order.size()); ++i)
		order[i] = i;
	std::sort(order.begin(), order.end(), [&table](uint32_t a, uint32_t b) {
		if (table[a].offsetX != table[b].offsetX)
			return table[a].offsetX < table[b].offsetX;
		return table[a].offsetY < table[b].offsetY;
	});
	bool duplicate = false;
	float minSpacing = 2.0f;
	for (size_t k = 0; k < order.size(); ++k) {
		const RestirNeighborOffset& p = table[order[k]];
		if (k + 1 < order.size()) {
			const RestirNeighborOffset& q = table[order[k + 1]];
			if (p.offsetX == q.offsetX && p.offsetY == q.offsetY)
				duplicate = true;
		}
		for (size_t m = k + 1; m < order.size(); ++m) {
			const RestirNeighborOffset& q = table[order[m]];
			const float dx = q.offsetX - p.offsetX;
			if (dx >= minSpacing)
				break;
			const float dy = q.offsetY - p.offsetY;
			minSpacing = std::min(minSpacing, std::sqrt(dx * dx + dy * dy));
		}
	}
	CHECK_FALSE(duplicate);
	// 实测 0.00409；下界只防"塌缩成少数几个位置"，上界防"点没填满圆盘"。
	CHECK(minSpacing > 0.003f);
	CHECK(minSpacing < 0.01f);

	// ── 均值 ≈ 0（同心映射的对称性；偏移量系统性偏向一侧会让邻居各向异性）──────────────
	double meanX = 0.0;
	double meanY = 0.0;
	for (const auto& o : table) {
		meanX += o.offsetX;
		meanY += o.offsetY;
	}
	meanX /= static_cast<double>(table.size());
	meanY /= static_cast<double>(table.size());
	CHECK(std::abs(meanX) < 0.01);
	CHECK(std::abs(meanY) < 0.01);

	// ── 确定性：同输入两次调用**逐位**相同 ──────────────────────────────────────────────
	// 这条不是形式主义：本仓的逐位确定性判据（同命令多进程同帧逐位相同）吃的是
	// "图案是常量"，一旦哪天有人把 `radicalInverse` 改成依赖外部状态（表/随机源），
	// 两次调用就会分叉。
	const std::vector<RestirNeighborOffset> again = makeRestirNeighborOffsets();
	REQUIRE(again.size() == table.size());
	int differs = 0;
	for (size_t i = 0; i < table.size(); ++i) {
		if (std::bit_cast<uint32_t>(again[i].offsetX) != std::bit_cast<uint32_t>(table[i].offsetX)
			|| std::bit_cast<uint32_t>(again[i].offsetY) != std::bit_cast<uint32_t>(table[i].offsetY))
			++differs;
	}
	CHECK(differs == 0);

	// ── 小表 = 大表的前缀（参数化只服务这条，产品路径永远用默认值）──────────────────────
	// 判的是"生成器没有隐藏状态、项数参数不改变序列本身"（第 i 项只依赖 i）。
	const std::vector<RestirNeighborOffset> small = makeRestirNeighborOffsets(3);
	REQUIRE(small.size() == 3);
	for (size_t i = 0; i < 3; ++i) {
		CHECK(small[i].offsetX == table[i].offsetX);
		CHECK(small[i].offsetY == table[i].offsetY);
	}

	// ── 环形取表：掩码把任意起点都映进表内（shader 侧那句的 CPU 侧对账）─────────────────
	// 规格 §2.7 的取法是 `sampleIdx &= int(neighborOffsetMask)` 后直接下标；越界一个就是读脏内存。
	for (uint32_t start : {0u, 1u, 8191u, 8190u, 123456u})
		for (uint32_t i = 0; i < 8u; ++i)   // 8 = 样本数上界（cached 位掩码只有 8 位）
			CHECK(((start + i) & kRestirNeighborOffsetMask) < kRestirNeighborOffsetCount);

	// ── 🔴 半径与截断：把"旧的 3×3 / 半径 1 档不能用 radius=1 配回来"钉成断言 ──────────
	//
	// 存在理由：shader 侧算邻居下标是 `int2(offset × radius)`，向零截断，而本表是
	// **单位圆盘**坐标（最大半径 0.9998984 < 1）⟹ `radius = 1` 时 8192 项**全部**截成
	// (0,0) ⟹ 每个"邻居"都是本像素自己 ⟹ 同一条 reservoir 被 `Combine` 多次（`M` 双计、
	// 有偏）。旧的整数 3×3 表直接乘半径，所以半径 1 在它身上有意义、在这张表上没有。
	const auto trunc = [](float unit, float radius) { return static_cast<int>(unit * radius); };
	// radius = 1 ⟹ 全部退化（一条都不剩）。
	int nonzeroAtOne = 0;
	for (const auto& o : table)
		if (trunc(o.offsetX, 1.0f) != 0 || trunc(o.offsetY, 1.0f) != 0)
			++nonzeroAtOne;
	CHECK(nonzeroAtOne == 0);
	// 反向半边：默认档 radius = 32 下**几乎不**退化（否则"默认档"也是自复用）。
	int nonzeroAt32 = 0;
	for (const auto& o : table)
		if (trunc(o.offsetX, 32.0f) != 0 || trunc(o.offsetY, 32.0f) != 0)
			++nonzeroAt32;
	CHECK(nonzeroAt32 > 8000);   // 实测 8179
	// 默认档的实际最大偏移（"32 其实是 31"那条口径的机器形式）：≤ 31 且达到 31。
	int maxPixelOffset = 0;
	for (const auto& o : table)
		maxPixelOffset = std::max({maxPixelOffset, std::abs(trunc(o.offsetX, 32.0f)),
			std::abs(trunc(o.offsetY, 32.0f))});
	CHECK(maxPixelOffset == 31);
	// 反射夹回一次充分的**前提**：最大偏移 < 半分辨率边长。这里只能钉"半径 32 时偏移 ≤ 31"，
	// 边长是运行期值（本文件拿不到）；shader 侧的兜底是 `surfaceAt` 的边界判据。
	CHECK(maxPixelOffset < 320);
}

TEST_CASE("spatial 邻居图案的配置默认档：2 / 32 = 规格 §5.2 的默认档，且 shader 侧 mask 与 C++ 同值") {
	// 默认值的出处 = 规格 §5.2 的 spatial 组（`neighborCount = 2`、`neighborRadius = 32.0f`）。
	// 这里判的是"出厂配置里那两个数真的是规格那两个"—— 配错不报错，只是所有默认档读数
	// 都不是默认档的读数。
	const RuntimeConfig cfg;
	CHECK(cfg.rtgiRestirSpatialSamples == 2u);
	CHECK(cfg.rtgiRestirSpatialRadius == 32.0f);
	// 门本身仍默认关（本刀只换图案，不顺手把 spatial 打开当标准件）。
	CHECK(cfg.rtgiRestirSpatial == false);

	// 两份 mask 声明各与字面量比一次（C++ 那份在上面那条用例里，这里是 shader 那份）。
	// 为什么必须这样判：slang 的 `static const` 进不了 C++，反射管线只提 struct 布局，
	// 所以"表长"这件事**天生是两份**——唯一能防它分叉的就是两边各钉一次同一个数。
	const std::string spatial = stripComments(readShader("restir_spatial.comp.slang"));
	CHECK(countAll(spatial, "kNeighborOffsetMask = 8191u") == 1);
	CHECK(kRestirNeighborOffsetMask == 8191u);
	// 表项数 = 掩码 + 1（两份声明之间的算术关系，两边各数一次）。
	CHECK(kRestirNeighborOffsetCount == kRestirNeighborOffsetMask + 1u);
	// 契约模块必须被 import（少了它 `StructuredBuffer<RestirNeighborOffset>` 里的类型是别的
	// 模块的同名类型 —— 布局一样也编得过，而 R4 的"元素类型在反射契约集合内"就失去出处）。
	CHECK(spatial.find("import restir_gi_offsets;") != std::string::npos);
	// 元素类型是**契约类型**而不是 `float2`（R4 闸门逐处要求；写成 float2 当场 ERROR）。
	CHECK(spatial.find("StructuredBuffer<RestirNeighborOffset> g_neighborOffsets") != std::string::npos);
	CHECK(spatial.find("StructuredBuffer<float2> g_neighborOffsets") == std::string::npos);
}

TEST_CASE("spatial 邻居图案的合法域：samples 1..8、radius > 0，越界**抛**而不钳（含 NaN）") {
	// 判点在 `checkRestirSpatialPatternOrThrow`（纯函数）。抽出来的全部理由：这条判据此前
	// 住在构造函数体里，而构造 `RtgiRestirSpatial` 要一整个 DeviceContext + RT 缓存 + 烘焙
	// ⟹ `candidates` / `historyWindow` 那两条同型判据到今天都没有机器测试。这里补上本条，
	// 并留一条源树断言钉"构造函数确实吃的是这个函数"（判据只有一份）。
	//
	// 🔴 变异红线：① 把 `refuseRtgiOffsets` 换成钳制（`samples = std::clamp(...)`）→ 四条
	// 非法臂全红（不抛了）；② 上界 8 改成 9 → `samples = 9` 那条红；③ 下界 `< 1u` 删掉 →
	// `samples = 0` 红；④ `!(radius > 0)` 写成 `radius <= 0` → **只有 NaN 那条红**
	// （这就是为什么 NaN 那条不许省：它是"两种写法唯一分叉的输入"）。
	const auto throws = [](uint32_t samples, float radius) {
		try {
			checkRestirSpatialPatternOrThrow(samples, radius);
			return false;
		} catch (const std::runtime_error&) {
			return true;
		}
	};
	// ── 合法域：边界值本身**留**（判据是 < / >，不是 <= / >=）──
	CHECK_FALSE(throws(1u, 32.0f));      // 标准档
	CHECK_FALSE(throws(2u, 32.0f));      // 标准默认
	CHECK_FALSE(throws(8u, 32.0f));      // 样本数上界本身**留**
	CHECK_FALSE(throws(1u, 0.001f));     // 半径下边界（>0 且有限就收，见下面那条退化说明）
	CHECK_FALSE(throws(8u, 100000.0f));  // 半径没有上界（大半径只是邻居更远，语义合法）
	// ── 非法域：四条各判一条独立判据，缺一条就是"半边用例"（会被读成整条已验）──
	CHECK(throws(0u, 32.0f));    // 样本数下界
	CHECK(throws(9u, 32.0f));    // 样本数上界（cached 位掩码只有 8 位）
	CHECK(throws(0u, 0.0f));     // 两枚同时非法（先撞样本数那条，仍必须抛）
	CHECK(throws(2u, 0.0f));     // 半径 0 = 邻居全落回本像素
	CHECK(throws(2u, -1.0f));    // 负半径
	CHECK(throws(2u, std::numeric_limits<float>::quiet_NaN()));  // 🔴 NaN 必须拒（变异 ④）
	CHECK(throws(2u, std::numeric_limits<float>::infinity()));   // ±inf 同样拒（`inf > 0` 为真，
	// 所以判据是 `!(r>0) || !isfinite(r)` 两条的或 —— 只写第一条会放 inf 过去，
	// 而 inf 半径让邻居下标未定义。⚠ 这里**没有**引入幅度上界：那会凭空多出一档，
	// 而"有限/非有限"是精确判据、不是阈值。下面那条大有限值必须**留**，就是这条的边界。
	CHECK_FALSE(throws(2u, 1.0e30f));
	// 反向半边：判据只有一份 —— 构造函数吃的是上面这个函数，不是自己又写一遍比较。
	const std::string nodeBody = stripComments(readRepoFile("kdx/rtgi_restir_impl.cppm"));
	CHECK(countAll(nodeBody, "checkRestirSpatialPatternOrThrow(") == 1);
	CHECK(nodeBody.find("rtgi.restir_spatial_samples = {} 越界") == std::string::npos);
	CHECK(nodeBody.find("rtgi.restir_spatial_radius = {} 非法") == std::string::npos);
}

// ── 空间邻居的**选取规则**（↔ `restir_spatial.comp.slang::makeSpatialBatch`/`neighborPixel`）─
//
// ## 被测对象与射程
// 规则住在**入口单元**（`*.comp.slang`）⟹ 与 §3.2 那两条图案用例同样不能 import，只能走
// 「独立第二实现 + 性质断言」，再配一组源树锚点（「restir gi 源树契约」的 ②a′ 那组）钉住
// 公式本体没被换掉。两边射程不同、缺一边都是半条判据：锚点只说"式子长这样"，本条只说
// "这个式子真有那么一条硬性质"。
// 🔴 但**偏移表本体不是抄的**：`makeRestirNeighborOffsets()` 是可 import 的纯函数，本用例
//    直接调它 ⟹ 半径那一侧与 GPU 吃的是同一组数，镜像里唯一独立的就是"怎么挑"这一维。
//
// ## 期望值出处
// 一次性 Python 脚本（标准库，逐字镜像同一条公式：`/tmp/opencode/w7/{w7_numbers,w7_points}.py`；
// 起点穷举 8192 × 帧号 3 个 = 24 576 批）。逐点整数锚同时要求 **double 版与逐操作折回
// float32 版同值**，并要求该点距整数截断边界 > 0.1 —— cos/sin 在 CPU 与 GPU 的末位不同，
// 落在边界上的点不配当整数锚（W5 的"良态相位"教训，同一个坑不踩第二次）。
//
// ## 阳性锚点（钉的是"分层真的在"，不是"判据写严也能过"）
//  ① **硬下界成立**：同一批里任意两个邻居的方向差 ≥ (1 − w)·360°/N（w 从 shader 读），
//     在全起点 × 3 帧 × N ∈ {2,4,8} 上逐批判，**一条不许违**。
//  ② **同一条判据对旧口径不成立**（用例内自己算对照，不引外部数据）：同一张表按"连续取 N 项"
//     挑，违反率 = **13.957%**（N=2）/ 56.746%（N=4）/ **92.546%**（N=8）；再加一条**无分层对照**
//     （半径照旧吃表、方向换成独立哈希）= 49.898% / 87.150% / 99.182%，**三档都比旧口径差**
//     ⟹ ① 不是恒真式，而且它的收益归因给"分层"、不归因给"重新掷了一次随机数"。
//     （这六个百分数是**本用例自己的** MESSAGE 读数除以 24 576，脚本同口径逐位对得上。）
//  ③ **每个邻居的半径一字未改**：新口径第 i 个邻居的半径与旧口径**逐点相等**（同一个表项的
//     长度），且 p05/p50/p95 = 0.2236 / 0.7073 / 0.9747，中位与**闭式** √0.5 = 0.7071 差
//     4e-4（面积均匀的半径边际）。⟹ "本轮只动了方向"是断言，不是叙述。
//  ④ **没有把方向钉成格点**：方位角 12 桶占比在 8.33% 附近（脚本口径 8.18..8.45%，本镜像的
//     min/max 打进 MESSAGE）——分层是"互不重叠"，
//     不是"排成辐条"（`kNeighborSectorJitter` 取 0 就退化成辐条，见下面红线 ②）。
//  ⑤ **起点与相位都吃帧号**：同一像素在 frame 0 / 1 / 7 的 (startIdx, phase) 互不相同
//     （"不同帧扫到不同位置"这条既有性质保留），而同一 (像素, 帧) 重复求值逐位相同。
//  ⑥ **邻居 = 本像素**这一格确有活干：表里 **13/8192** 项截断后是 (0,0)，新口径下这类批占
//     0.281%（N=2）/ 1.115%（N=8）（本镜像 float32 口径；脚本 double 口径 0.293% / 1.123%，
//     差在截断边界项）⟹ shader 那条守卫不是装饰（守卫本体由 ②a′ 锚点钉）。
//  ⑦ **两个邻居撞同一纹素 = 0 批**（新旧都是 0），而同一套统计里无分层对照违例 15/56/227 批
//     （N=2/4/8；脚本 double 口径给 13/53/201 —— 差在 `|分量 × 32|` 恰好跨过 1 的那几格，
//     所以这一格两边都判"带"而不是判等值）
//     ⟹ 本轮**不需要**额外的去重记账；这条断言同时钉住"不必加"这件事（否则后人会加一套
//     数组去重，而那要往 shader 里再写一个样本数上界 = 第二个真相源）。
//
// ## 🔴 变异红线声明（哪个变异让我红）
//  ① 选取改回旧口径（表项二维值直接当偏移）→ ①②③④⑥⑦ 全红；
//  ② `kNeighborSectorJitter` 0.5 → 0（邻居严格等分整圈）→ ④ 的 12 桶红（全挤在 12 个格里）
//     + 逐点锚红；→ 1（铺满整扇区）⟹ ① 红（下界归零，实测 min ≈ 0.1°）；
//  ③ 抖窗起点 `(1−w)/2` 改成 0（贴扇区边界）→ ① 红；
//  ④ 半径改成 `sqrt(u01(...))`（脱离表）→ ③ 的逐点相等红（+ ①⑥⑦ 不受影响，所以必须两条
//     都在：这就是"只钉性质"抓不住"换了来源"的实例）；
//  ⑤ `phase` 或起点丢掉 `push.frameIndex` → ⑤ 红；
//  ⑥ 取整改就近（`round`）→ 逐点锚里至少一条分量差 1（本用例挑的点在 ±0.5 两侧都有分布）；
//  ⑦ 扇区序号 `float(i)` 改成 `float(2*i)` → ① 红（两个邻居撞进同一扇区）。
TEST_CASE("spatial 邻居选取：扇区分层给的是方向差的**硬下界**（旧口径与无分层对照都违反）") {
	// 🔴 两枚形状常数从 shader 读，不抄第二份（手抄的副本不承重 → 上面红线 ②④ 会静默失效）。
	const std::string patSrc = stripComments(readShader("restir_spatial.comp.slang"));
	double jitRaw = -1.0, maskRaw = -1.0;
	CHECK_MESSAGE(slangNum(patSrc, "kNeighborSectorJitter", jitRaw),
		"shader 里读不到 kNeighborSectorJitter（镜像没有输入了）");
	CHECK_MESSAGE(slangNum(patSrc, "kNeighborOffsetMask", maskRaw),
		"shader 里读不到 kNeighborOffsetMask（镜像没有输入了）");
	const float kJitter = float(jitRaw);
	const uint32_t kMask = maskRaw > 0.0 ? uint32_t(maskRaw) : 0u;
	// 设计值本身：改它 = 换下界 = 换整套区间期望，必须重跑脚本重新逐字给（同 §10.2 的口径）。
	CHECK(kJitter == 0.5f);
	CHECK(kMask == 8191u);
	// 哈希流的四个盐值是入口单元里的**行内字面量**（`static const` 才进得了 slangNum），
	// 所以用源树锚点钉住 ⟹ 镜像不持有一份会漂的副本。
	CHECK(patSrc.find("pixelIndex * 5u + 13u + push.frameIndex * 17u") != std::string::npos);
	CHECK(patSrc.find("hashU(salt) & kNeighborOffsetMask") != std::string::npos);
	CHECK(patSrc.find("u01(hashU(salt + 53u))") != std::string::npos);
	CHECK(patSrc.find("batch.jitterBase + i * 9u") != std::string::npos);
	CHECK(patSrc.find("float(i)\n        + (1.0 - kNeighborSectorJitter) * 0.5")
		!= std::string::npos);

	const auto hashU = [](uint32_t x) {
		x ^= x >> 16; x *= 0x7feb352du;
		x ^= x >> 15; x *= 0x846ca68bu;
		x ^= x >> 16;
		return x;
	};
	const auto u01 = [](uint32_t h) { return float(h) * (1.0f / 4294967296.0f); };
	const auto frac = [](float v) { return v - std::floor(v); };
	// 两个方向之间的夹角（度，0..180）。入参 = **圈数分数**。
	// ⚠ 必须乘 360，不是 `std::degrees`：Python 那侧的第一版就把圈数分数当弧度换了度，
	//    178° 读成 28.3°，整套角度读数全部作废（那条错就是下面这三条闭式锚要挡的）。
	const auto angGap = [&frac](float a, float b) {
		const float d = frac(std::abs(a - b));
		return 360.0f * std::min(d, 1.0f - d);
	};
	{
		const float probe[3][3] = {{0.0f, 0.5f, 180.0f}, {0.0f, 0.25f, 90.0f}, {0.9f, 0.1f, 72.0f}};
		for (const auto& p : probe) {
			const float got = angGap(p[0], p[1]);
			CHECK_MESSAGE(std::abs(got - p[2]) < 1e-4f,
				"角度算子自己错了：" << p[0] << " / " << p[1] << " 读成 " << got << "°，应为 " << p[2] << "°");
		}
	}

	const float kTwoPi = 6.283185307179586476925286766559f;   // ↔ `rtgi_hemi.slang::kTwoPi`
	const float kRadius = 32.0f;   // 交付档（值本身由「配置默认档」那条用例对规格 §5.2 钉）
	const std::vector<RestirNeighborOffset> table = makeRestirNeighborOffsets();
	REQUIRE(table.size() == kRestirNeighborOffsetCount);

	// 一个邻居：未截断的偏移分量 + 它用的表半径 + 它的方向（圈数分数）。
	struct Pick { float dx; float dy; float r; float turn; };
	const auto saltOf = [](uint32_t pixel, uint32_t frame) {
		return pixel * 5u + 13u + frame * 17u;   // 起点 / 相位 / 抖动全从这一枚派生
	};
	const auto radiusOf = [](const RestirNeighborOffset& it) {
		return std::sqrt(it.offsetX * it.offsetX + it.offsetY * it.offsetY);
	};
	// 新口径 = 被测式的独立镜像：半径吃表、方向按扇区分层（↔ `makeSpatialBatch` +
	// `neighborPixel`）。🔴 取表那一步两次掩码都要写全（`(startIdx + i) & mask`，而
	// `startIdx = hashU(salt) & mask`）—— 少写第二次就在 startIdx > 8191−i 的起点上越界读
	// vector（本用例穷举全部 8192 个起点，所以这条一路都走在真实边界上）。
	// ⚠ **不**含反射夹回：夹回只作用在画面靠边那一圈，而这里判的方向差 / 半径 / 纹素互异性
	//   都是**偏移本体**的性质（夹回本身由「源树契约」②a 那组逐字钉）。
	const auto pickNew = [&](uint32_t pixel, uint32_t frame, uint32_t i, uint32_t n) {
		const uint32_t salt = saltOf(pixel, frame);
		const RestirNeighborOffset& it = table[((hashU(salt) & kMask) + i) & kMask];
		const float u = u01(hashU(salt + 97u + i * 9u));
		const float turn = frac(u01(hashU(salt + 53u))
			+ (float(i) + (1.0f - kJitter) * 0.5f + kJitter * u) / float(n));
		const float r = radiusOf(it);
		return Pick{std::cos(turn * kTwoPi) * (r * kRadius), std::sin(turn * kTwoPi) * (r * kRadius),
			r, turn};
	};
	// 旧口径（**对照**，不是被测码）：表项二维值直接当偏移，方向 = 表自己的极角。
	const auto pickOld = [&](uint32_t pixel, uint32_t frame, uint32_t i) {
		const uint32_t salt = saltOf(pixel, frame);
		const RestirNeighborOffset& it = table[((hashU(salt) & kMask) + i) & kMask];
		return Pick{it.offsetX * kRadius, it.offsetY * kRadius, radiusOf(it),
			frac(std::atan2(it.offsetY, it.offsetX) / kTwoPi)};
	};
	// 无分层对照：半径照旧吃表，方向换成独立哈希 ⟹ 把"分层"与"换随机源"分开归因。
	const auto pickFree = [&](uint32_t pixel, uint32_t frame, uint32_t i) {
		const uint32_t salt = saltOf(pixel, frame);
		const RestirNeighborOffset& it = table[((hashU(salt) & kMask) + i) & kMask];
		const float turn = u01(hashU(salt + 97u + i * 9u));
		const float r = radiusOf(it);
		return Pick{std::cos(turn * kTwoPi) * (r * kRadius), std::sin(turn * kTwoPi) * (r * kRadius),
			r, turn};
	};
	// 截断后的偏移打包成一个整数（向零截断，同 shader 的 `int2()`）：同一纹素 ⟺ 同一个键。
	const auto cellKey = [](const Pick& p) {
		return (uint64_t(uint32_t(int(p.dx))) << 32) | uint32_t(int(p.dy));
	};

	// ── ①②③④⑥⑦ 全域：8192 个起点 × 3 个帧号 × 三档样本数 ──────────────────────────────
	for (const uint32_t n : {2u, 4u, 8u}) {
		const float bound = (1.0f - kJitter) * 360.0f / float(n);
		uint32_t batches = 0, violNew = 0, violOld = 0, violFree = 0;
		uint32_t dupNew = 0, dupOld = 0, dupFree = 0, selfNew = 0, selfOld = 0;
		uint32_t hist[12] = {};
		std::vector<float> radiiNew, radiiOld;
		// 一批内最小方向差（n==1 时没有配对，返回 360 = "永不违"）。
		const auto worstGap = [n, &angGap](const Pick* p) {
			float g = 360.0f;
			for (uint32_t i = 0; i < n; ++i)
				for (uint32_t j = i + 1u; j < n; ++j)
					g = std::min(g, angGap(p[i].turn, p[j].turn));
			return g;
		};
		// 一批的截断结果里：有没有两个邻居落进同一格（dup）/ 有没有落回本像素（self）。
		const auto cells = [&](const Pick* p, bool& duplicate, bool& ontoSelf) {
			uint64_t key[8];
			for (uint32_t i = 0; i < n; ++i)
				key[i] = cellKey(p[i]);
			std::sort(key, key + n);
			duplicate = std::adjacent_find(key, key + n) != key + n;
			ontoSelf = std::find(key, key + n, uint64_t(0)) != key + n;
		};
		for (uint32_t s = 0; s < kRestirNeighborOffsetCount; ++s) {
			for (const uint32_t frame : {0u, 1u, 7u}) {
				++batches;
				Pick nw[8], od[8], fr[8];
				for (uint32_t i = 0; i < n; ++i) {
					nw[i] = pickNew(s, frame, i, n);
					od[i] = pickOld(s, frame, i);
					fr[i] = pickFree(s, frame, i);
					radiiNew.push_back(nw[i].r);
					radiiOld.push_back(od[i].r);
					hist[std::min(11u, uint32_t(nw[i].turn * 12.0f))]++;
				}
				violNew += worstGap(nw) < bound - 1e-4f;
				violOld += worstGap(od) < bound - 1e-4f;
				violFree += worstGap(fr) < bound - 1e-4f;
				bool dup = false, self = false;
				cells(nw, dup, self);
				dupNew += dup;
				selfNew += self;
				cells(od, dup, self);
				dupOld += dup;
				selfOld += self;
				cells(fr, dup, self);
				dupFree += dup;
			}
		}
		// ③ 半径多重集与旧口径**逐点相等**（"本轮只改了方向"的机器形式）。
		CHECK(std::equal(radiiNew.begin(), radiiNew.end(), radiiOld.begin()));
		std::sort(radiiNew.begin(), radiiNew.end());
		const size_t p05 = size_t(0.05 * double(radiiNew.size()));
		const size_t p50 = radiiNew.size() / 2u;
		const size_t p95 = size_t(0.95 * double(radiiNew.size()));
		CHECK(std::abs(radiiNew[p50] - std::sqrt(0.5f)) < 2e-3f);   // 面积均匀的闭式中位
		CHECK(radiiNew[p05] > 0.22f);
		CHECK(radiiNew[p05] < 0.23f);
		CHECK(radiiNew[p95] > 0.97f);
		CHECK(radiiNew[p95] < 0.98f);
		// ①② 硬下界：新口径一条不许违；旧口径与无分层对照必须大面积违（否则 ① 是恒真式）。
		CHECK_MESSAGE(violNew == 0u, "新口径违例 " << violNew << " 批 ⟹ 方向差的硬下界不再是 "
			<< bound << "°（分层结构被改坏了）");
		CHECK_MESSAGE(violOld * 1000u > batches * 100u,
			"旧口径违反率掉到 10% 以下 ⟹ 这条判据对旧写法也快绿了（区间出处 = 脚本）");
		CHECK(violFree > violOld);   // 分层 > 换随机源（N=2/4/8 三档都成立）
		// ④ 各向同性：12 桶都应在 8.33% 附近（`kNeighborSectorJitter` 改成 0 会塌成辐条 ⟹ 红）
		for (uint32_t b = 0; b < 12u; ++b) {
			const double share = double(hist[b]) / double(batches * n);
			CHECK(share > 0.075);
			CHECK(share < 0.092);
		}
		// ⑥ shader 那条守卫确有活干：新口径下"邻居截断回本像素"的批占比。两侧口径都对得上，
		//    差在精度：Python 脚本（double）新 0.293%/0.582%/1.123%、旧 0.317%/0.635%/1.270%；
		//    本镜像（float32，与 shader 同精度）新 0.281%/0.618%/1.115%、旧 0.330%/0.659%/1.290%——差的
		//    那零点几个百分点全部来自 |分量×32| 恰好跨过 1 的边界项 ⟹ 判带口不判等值。
		CHECK(selfNew * 10000u > batches * 25u);
		CHECK(selfNew * 10000u < batches * 150u);
		CHECK(selfOld * 10000u > batches * 25u);
		// ⑦ 两个邻居撞同一纹素：新旧都 0 批 ⟹ 本轮不需要去重记账。同一套统计里无分层对照
		//    违例 > 0 ⟹ 这个"0"不是算子空转（阳性锚点）。
		CHECK(dupNew == 0u);
		CHECK(dupOld == 0u);
		CHECK(dupFree > 0u);
		MESSAGE("【读数】N=" << n << "｜硬下界 " << bound << "°｜违反的批 新 " << violNew
			<< " / 旧 " << violOld << " / 无分层对照 " << violFree << "（共 " << batches
			<< " 批）｜撞同一纹素 新 " << dupNew << " / 旧 " << dupOld << " / 对照 " << dupFree
			<< "｜落回本像素的批 新 " << selfNew << " / 旧 " << selfOld
			<< "｜方位角 12 桶占比 min/max = " << 100.0 * double(*std::min_element(hist, hist + 12))
			/ double(batches * n) << "% / " << 100.0 * double(*std::max_element(hist, hist + 12))
			/ double(batches * n) << "%");
	}

	// ── ⑤ 起点与相位吃帧号 + 重复求值逐位相同（本仓逐位确定性判据的前提）───────────────
	{
		uint32_t differ = 0, same = 0;
		for (uint32_t p = 0; p < 4096u; ++p) {
			const uint32_t s0 = hashU(saltOf(p, 0)) & kMask;
			const uint32_t s1 = hashU(saltOf(p, 1)) & kMask;
			const uint32_t s7 = hashU(saltOf(p, 7)) & kMask;
			const float ph0 = u01(hashU(saltOf(p, 0) + 53u));
			const float ph1 = u01(hashU(saltOf(p, 1) + 53u));
			const float ph7 = u01(hashU(saltOf(p, 7) + 53u));
			differ += (s0 != s1 || s0 != s7 || ph0 != ph1 || ph0 != ph7);
			const Pick a = pickNew(p, 3, 1, 2), b = pickNew(p, 3, 1, 2);
			same += (a.dx == b.dx && a.dy == b.dy && a.r == b.r && a.turn == b.turn);
		}
		CHECK(differ == 4096u);   // 每个像素都随帧换起点/相位（"别丢起点随机"那条要求的正是它）
		CHECK(same == 4096u);
		// 反向半边：相邻像素的邻居也不能同一格（"同一相位的整片像素共享同一组盲区"正是旧
		// temporal 环表被记过账的那条，新口径不许在起点这一维把它带回来）。
		uint32_t adjSame = 0;
		for (uint32_t p = 0; p + 1u < 4096u; ++p) {
			const Pick a = pickNew(p, 0, 0, 2), b = pickNew(p + 1u, 0, 0, 2);
			adjSame += (int(a.dx) == int(b.dx) && int(a.dy) == int(b.dy));
		}
		CHECK(adjSame < 8u);
	}

	// ── 逐点整数锚（出处 = 脚本；每条都验过 double/float32 同值 + 距整数边界 > 0.1）──────
	{
		struct Want { uint32_t pixel; uint32_t frame; uint32_t n; std::pair<int, int> off[8]; };
		const Want want[] = {
			{6013u, 11u, 2u, {{-1, -20}, {1, 28}}},
			{840u, 11u, 2u, {{24, -14}, {-5, 25}}},
			{6188u, 3u, 2u, {{1, 11}, {-8, -4}}},
			{2884u, 0u, 8u, {{-22, 12}, {-28, -4}, {-4, -6}, {5, -12},
			                 {18, -12}, {17, 3}, {8, 18}, {-1, 14}}},
			{343u, 0u, 8u, {{9, 11}, {-9, 27}, {-20, 15}, {-9, -1},
			                {-7, -15}, {2, -25}, {24, -10}, {23, 5}}},
		};
		for (const auto& w : want) {
			for (uint32_t i = 0; i < w.n; ++i) {
				const Pick p = pickNew(w.pixel, w.frame, i, w.n);
				const std::pair<int, int> got{int(p.dx), int(p.dy)};
				CHECK_MESSAGE(got == w.off[i], "像素 " << w.pixel << " 帧 " << w.frame
					<< " 第 " << i << " 个邻居：" << got.first << "," << got.second
					<< " ≠ " << w.off[i].first << "," << w.off[i].second << "（图案公式被改动）");
			}
		}
	}
	// 表里"截断后落回本像素"的项数（= 上面那条守卫的工作面，脚本同值 13）。
	{
		uint32_t degenerate = 0;
		for (const auto& o : table)
			if (int(o.offsetX * kRadius) == 0 && int(o.offsetY * kRadius) == 0)
				++degenerate;
		CHECK_MESSAGE(degenerate == 13u,
			"默认档下截断回本像素的表项数变了（实测 13/8192；变了要同步 shader 与文档那条读数）");
	}
}

// ── 沸腾过滤的**接线**已删除：这一条也是反向锚点 ──────────────────────────────────────────
//
// 原来的接线判据（判据单一出处 / 非零分母 / barrier 到达 / push 两格顺序）随机制一起下线。
// 现在这组钉的是**删干净**这件事的两侧：
//
//  · 负向：旧机制的每一件零件（具名判据、阈值算式、组内归约三件套、push 两格、配置两键）
//    在 shader / 节点体 / 配置里都必须**一个都找不到**。
//  · 正向：三份文件各自必须有一条**本 pass 本体**的代码行（切不到本体的 `== npos` 是恒真）。
//    外加"早退形态"这条：没有 `groupshared` 就不再需要让越界线程跟着过 barrier，
//    `main` 该是第一行的守卫早退 —— 这条同时钉住"归约没被换成另一种同步技巧偷偷留下"。
//
// ## 变异红线（哪个变异让我红）
//
//  T1 有人把 `restirGiShouldBoil` / `restirGiBoilingWeight` 抄回 `restir_gi.slang` → ① 红。
//  T2 temporal 里就地写回阈值算式（`10.0 / clamp(strength…)`）→ ① 红（算式本体一起钉）。
//  T3 组内归约回来（`groupshared` / `kBoilingGroupThreads` / 两条 barrier）→ ② 红。
//  T4 节点体把两格 push 填回去（`.boilingEnabled = …`）→ ③ 红（生成物里没这字段 = 编不过，
//     而这条断言让它**先**在文本层红，消息直指"机制回来了"）。
//  T5 配置键与成员默认值回到 `configs/runtime.lua` / `runtime_config*.cppm` → ④ 红。
//  T6 源树路径漂了/文件读空 → 正向锚点先红（不是让 ①②③④ 全绿）。
TEST_CASE("restir gi 沸腾过滤已删除：判据 / 归约 / push 两格 / 配置两键都不许回来") {
	const std::string gi = stripComments(readShader("restir_gi.slang"));
	const std::string temporal = stripComments(readShader("restir_temporal.comp.slang"));
	const std::string nodeBody = stripComments(readRepoFile("kdx/rtgi_restir_impl.cppm"));
	const std::string nodeIfc = stripComments(readRepoFile("kdx/rtgi_restir.cppm"));
	const std::string lua = readRepoFile("configs/runtime.lua");
	const std::string cfg = stripComments(readRepoFile("kdx/base/config/runtime_config.cppm"));
	const std::string cfgKeys = stripComments(readRepoFile("kdx/base/config/runtime_config_keys.cppm"));
	const std::string cfgImpl = stripComments(readRepoFile("kdx/base/config/runtime_config_impl.cppm"));
	const bool allRead = !gi.empty() && !temporal.empty() && !nodeBody.empty() && !nodeIfc.empty()
		&& !lua.empty() && !cfg.empty() && !cfgKeys.empty() && !cfgImpl.empty();
	CHECK_MESSAGE(allRead, "读不到 restir_gi.slang / restir_temporal.comp.slang / "
		"rtgi_restir(+_impl).cppm / runtime_config*.cppm / configs/runtime.lua"
		"（KDX_SHADER_SRC_DIR / KDX_MODULE_SRC_DIR 漂了？）");

	// ── 阳性锚点：三份文件里必须各自留着本 pass 的本体 ──
	CHECK(gi.find("float restirGiLuminance(") != std::string::npos);
	CHECK(gi.find("bool restirGiUnpackSkyFlag(") != std::string::npos);
	CHECK(temporal.find(".Close(") != std::string::npos);
	CHECK(temporal.find("g_out0[px] = restirGiPackPoint(res.r)") != std::string::npos);
	CHECK(nodeBody.find("{\"g_outMeta\", HeapSlot{temporalStorages[3]}}")
		!= std::string::npos);

	// ── ① 判据与算式：reshape 回 `restir_gi.slang` 的名字 + 阈值本体 ──
	CHECK(gi.find("restirGiShouldBoil") == std::string::npos);
	CHECK(gi.find("restirGiBoilingWeight") == std::string::npos);
	CHECK(gi.find("10.0 / clamp(strength, 1e-6, 1.0) - 9.0") == std::string::npos);
	CHECK(gi.find("averageNonzeroWeight") == std::string::npos);
	// 反向半边的反面：不是"改成别的倍数"就行 —— 41 这个数在判据里不该再出现。
	CHECK(gi.find("41.0") == std::string::npos);
	CHECK(temporal.find("restirGiShouldBoil") == std::string::npos);
	CHECK(temporal.find("restirGiBoilingWeight") == std::string::npos);
	CHECK(countAll(temporal, "10.0 /") == 0);
	CHECK(countAll(temporal, "clamp(strength") == 0);
	CHECK(countAll(temporal, "41.0") == 0);

	// ── ② 组内归约三件套 + 早退形态 ──
	CHECK(countAll(temporal, "GroupMemoryBarrierWithGroupSync") == 0);
	CHECK(countAll(temporal, "groupshared") == 0);
	CHECK(temporal.find("boilingGroupAverageNonzero") == std::string::npos);
	CHECK(temporal.find("kBoilingGroupThreads") == std::string::npos);
	CHECK(temporal.find("kBoilingGroupSize") == std::string::npos);
	CHECK(temporal.find("s_boilWeight") == std::string::npos);
	CHECK(temporal.find("s_boilAverage") == std::string::npos);
	// 判沸的**处置**（把落盘的 reservoir 换成空状态 + 元数据清零）不许留：空状态本身今天仍然
	// 在用（`RestirGiStream` 的零初始化 = 累加起点），所以钉的是那条**处置语句**——判"往 `res.r`
	// 上重新赋一个 reservoir"这个形态（旧拼法写 `restirGiEmpty()`、新拼法写 `{}`，两种都挡）。
	const bool noBoilingDisposal =
		temporal.find("res.r = ") == std::string::npos;
	CHECK(noBoilingDisposal);
	CHECK(temporal.find("res.meta = float4(0.0, 0.0, 0.0, 0.0);") == std::string::npos);
	// 正向：守卫仍是第一行的早退（越界**写** storage image 是内存破坏）。
	CHECK(temporal.find("if (tid.x >= push.halfW || tid.y >= push.halfH)") != std::string::npos);

	// ── ③ push 两格（生成物从 .slang 反射，所以两处都得没）──
	CHECK(temporal.find("boilingEnabled") == std::string::npos);
	CHECK(temporal.find("boilingStrength") == std::string::npos);
	CHECK(nodeBody.find("boilingEnabled") == std::string::npos);
	CHECK(nodeBody.find("boilingStrength") == std::string::npos);
	CHECK(nodeIfc.find("boilingFilter") == std::string::npos);
	CHECK(nodeIfc.find("boilingStrength") == std::string::npos);

	// ── ④ 配置两键 + 成员默认值 + 键表 + trace.read ──
	// ⚠ 这里钉的是**可解析的形态**（成员名 / 带引号的键表项 / `readBoolKey` 调用），不是裸键名：
	//   `runtime_config_keys.cppm` 与 `runtime_config_impl.cppm` 里刻意留了一句"键已删除"的说明，
	//   按裸键名查会把那句说明判成"键回来了"（而那正是任务书要求留的）。
	CHECK(lua.find("boiling_filter") == std::string::npos);
	CHECK(lua.find("boiling_filter_strength") == std::string::npos);
	CHECK(cfg.find("rtgiBoilingFilter") == std::string::npos);
	CHECK(cfgKeys.find("\"rtgi.boiling_filter\"") == std::string::npos);
	CHECK(cfgImpl.find("readBoolKey(rtgi, \"boiling_filter\"") == std::string::npos);
	CHECK(cfgImpl.find("readFloatKey(rtgi, \"boiling_filter_strength\"") == std::string::npos);
	CHECK(cfgImpl.find("trace.read.emplace_back(\"rtgi.boiling_filter\"") == std::string::npos);
}


// ── 第 3 段：**spatial 合成**的代数锚（self + 1 邻居，J 精确可算）─────────────────────────
//
// ## 为什么这条是这一刀的主判据
//
// 「p 改成 cos/π」这件事**本身**在链的代数上是**恒等**的：p 只以 `t_i/p_i`、`1/p_i`、`·p̂`
// 出现，任意全局常数（含 π）在 Make→Combine→Finalize→Shade 上完全相消（上面
// 「全局常数因子完全相消」那条实测就是这件事）。**所以光靠输出等于 (★) 抓不到测度口径。**
// 真正需要与测度口径一致的是 **J**：`J = [cos_new/d²_new]/[cos_orig/d²_orig]` 是**立体角测度比**，
// 它乘在 `weightSum` 上，而 `weightSum` 只有在 = 1/真密度（带 sr）时才是它的对偶量。
// ⟹ 本用例判的是「**J 以什么权重进均值**」——这是 spatial 全部读数的杠杆，也是
//   `docs/restir_standard_adoption.md` 偏差表里「spatial 合并/归一化 = 代数未对完」那一行。
//
// ## 几何（全部精确可算，不吃随机数）
//
// 两个接收面都**法向 +y**；样本挂在 +y 轴上 `Q = (0,h,0)`，**样本法向 `-y`**（指向接收面，
// 否则 cos 被 saturate 成 0 ⟹ 直接退化）。记
//   `cur` = 当前像素的接收面，在 `0`；`nb` = 邻居像素的接收面，在 `-δ·ŷ`（**沿法向平移**）。
// 沿法向平移**不改**任何余弦（样本方向仍是 +y，接收面法向仍是 +y ⟹ p 在两个面上都是 1/π），
// 但**改** `d²`，而 J 的分子分母里那两个 cos 都是 1 ⟹
//
//   **J = d²_prev/d²_cur = ((δ + h)/h)²**，且 `δ = 0 ⟺ J = 1`。
//
// ⚠ δ 的取值必须让**距离轴**落在 `restirGiKeepJacobian` 的钳制带 `[1/3, 3]` 内（本几何的朝向轴
//   恒为 1，所以两条带的下界与上界在这一族里都由距离轴决定），否则闭式要吃钳制。
//   本用例取 `δ = 1/2, h = 1 ⟹ J = 9/4`、`δ = −1/4, h = 1 ⟹ J = 9/16`，两个都是精确平方数。
//
// ## 闭式（手推，独立于被测实现）
//
// 两边 M = 1、`wS = 1/p_S`、`wN = 1/p_N`（= init 刚 Finalize 的形状），且 p 在 cur 与 nb 上相同：
//
//   第一步  `risWeight_S = t_S·wS·1 = lum(L_S)`，`out.weightSum = lum(L_S)`，`out.M = 1`
//   第二步  `risWeight_N = t_N·(wN·J)·1 = J·lum(L_N)`，`W = lum(L_S) + J·lum(L_N)`，`out.M = 2`
//   第三步  `piSum = t̂·1 + ps·1`，而 `ps = t̂`（b 在两面上相同）⟹ `piSum = 2t̂`、`pi = t̂`
//           ⟹ `weightSum = W·t̂/(2t̂·t̂) = W/(2t̂)`
//   第四步  `O = L̂ · W/(2·lum(L̂)·b̂) · b̂ = L̂ · W / (2·lum(L̂))`
//
//   （`t_i = lum(L_i)·b_i`，而 `b_i/p_i = albedo` 与面无关 ⟹ 上面每一步里的 `b` 都成对约掉，
//    与 2026-11-11 之前把 `p` 写成 `b` 的版本**逐字同形**。这就是本锚不需要重推的原因。）
//
//   ⟹ **lum(L) = W/2 = ( lum(L_S) + J·lum(L_N) ) / 2**，且与"选中了谁"**无关**
//      （两条分支同值这件事本身就是第三步 `pi = t̂` 的推论，所以本用例同时钉住了
//      bias correction 的归一化常数）。
//   ⟹ **J = 1 时它逐字等于 (★)** 在两候选上的形式 `L = L̂ · mean_i lum(L_i) / lum(L̂)`。∎
//
// ## 变异红线（哪个变异让我红）
//
//  R1 **删掉 `r.est.weight *= j.value`**（= spatial 不做 Jacobian）⟹ W 少一个 J ⟹ ② 与 ④ 红
//     （J = 9/4 时输出偏 1.83 倍，不是千分位）。
//  R2 **`restirGiJacobian` 退化时返回 1**（本刀改掉的旧行为）⟹ ③ 红：那条邻居本该被
//     `restirGiKeepJacobian` 丢弃，返回 1 就把它按"测度比 = 1"接了进来，输出从
//     `lum(L_S)` 变成 `(lum(L_S)+lum(L_N))/2`。
//  R5 **两条带退回成一条乘积带**（W8 换掉的旧口径）⟹ ②b 的两轴断言红（`o.jacobianCos` 在
//     乘积口径下根本没有独立可读的形态），而"这一族只动距离轴"这件事失去机器表述。
//     值级别的"新旧判决不同"不在这里，在 `tests/test_restir_gi_algebra.cppm` 的 op13
//     （四档，GPU 上打真模块）与 `restir gi temporal：Jacobian 两条失配轴各自成界` 的对照段。
//  R3 **`cosToSolidAnglePdf` 退化成 `return cosTheta`**（把 /π 从**密度**那一侧撤掉）
//     ⟹ ① 的**接口**断言红（`weightSum` 不再等于 π/cos）。
//     🔴 **2026-11-11 起这条的射程变宽了，旧那句"输出面上测不出来"已不成立，别再照它读。**
//     旧 B′ 的 target = `lum(L)·p`，π 在分子分母各一次 ⟹ 完全相消。现行 target = `lum(L⊙b)`
//     而 b 的 π 走的是**另一个**具名换算（`brdfPi`，在 `restirGiBrdfTimesNoL` 里），
//     与密度的 `cosToSolidAnglePdf` **不是同一个调用点** ⟹ 只改密度那一侧，输出按 `1/s` 偏。
//     机器落点 = 「采样密度的全局常数**不再**相消」那条（它把密度整体乘 π，本镜像里
//     `brdfTimesNoL` 不跟着乘，正是 shader 侧的形状）。
//     ⚠ 反过来，若有人把 BRDF 的 π 也一起撤掉（两侧同步），输出**确实**不变 —— 那种
//     "整体换单位"本来就不是错，而它同时让 `weightSum` 的接口断言红，所以仍然有判据。
//  R4 bias correction 的 `piSum` 少加邻居那一项 ⟹ 分母从 `2t̂` 变 `t̂` ⟹ ①② 同时红。

/// 一个接收面（位置 + 法向 + 材质）。spatial 的两轮循环里 cur 与 nb 各一份。
/// 🔴 `albedo` 排**最后**且默认 1：既有那批合成锚的闭式全走 `albedo = 1` 那一档
/// （`b = cos/π` 与旧口径的 `p` **逐位相同**），加默认值让它们一个字都不用改。
struct Receiver {
	Vec3 pos{};
	Vec3 nrm{};
	float albedo = 1.0f;
};

/// ↔ `restirGiSamplePdf`（几何样本分支）：`max(0, dot(N, normalize(samplePos − P)))`。
/// 期望值出处 = 定义式本身（本用例的几何全在轴上，余弦不是 1 就是 0）。
float cosineOn(const Receiver& r, const Vec3& samplePos) {
	const Vec3 d{samplePos[0] - r.pos[0], samplePos[1] - r.pos[1], samplePos[2] - r.pos[2]};
	const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
	if (!(len > 0.0f))
		return 0.0f;
	return std::max(0.0f, (r.nrm[0] * d[0] + r.nrm[1] * d[1] + r.nrm[2] * d[2]) / len);
}

/// ↔ `restirGiBrdfTimesNoL` 的漫反射半边（本镜像的灰 Lambert 特化）。
float brdfOn(const Receiver& r, const Vec3& samplePos) {
	return brdfTimesNoL(cosineOn(r, samplePos), r.albedo);
}

/// ↔ `restirGiTargetPdf`：`lum(L ⊙ brdfTimesNoL)`。
/// 🔴 2026-11-11 之前这里是 `lum(L) · cosToSolidAnglePdf(cos)`（target 直接吃密度）。
/// 换成 BRDF 之后，`albedo = 1` 那一档与旧式**逐位相同**（`b = cos/π = p`），
/// 所以下面 R1–R4 那四条变异红线**一条都没被削弱**；而 `albedo ≠ 1` 让 target 第一次
/// 与**材质**有关 —— 那正是本刀买到的东西（合成锚本身不新增判据，材质判据在
/// 「radiance 是样本属性」与「BRDF 乘 a ⟹ 输出乘 a」两条）。
float targetOn(const Vec3& L, const Receiver& r, const Vec3& samplePos) {
	return lum(L) * brdfOn(r, samplePos);
}

/// ↔ `restirGiJacobian`：两条失配轴（距离 / 朝向）+ 它们的合成，**退化 = 三个字段全 0**
/// （R2 的落点）。期望值出处 = 规格 §3.2 的两条定义式 `d²_prev/d²_cur` 与 `cos_cur/cos_prev`。
struct JacobianPair {
	float dist = 0.0f;    ///< 距离因子
	float cos = 0.0f;     ///< 朝向因子
	float value = 0.0f;   ///< 合成测度比（判定后被钳制更新）
};

JacobianPair jacobianOf(const Receiver& cur, const Receiver& prev, const Vec3& samplePos,
	const Vec3& sampleNrm) {
	auto part = [&](const Vec3& primary) {
		const Vec3 to{primary[0] - samplePos[0], primary[1] - samplePos[1],
			primary[2] - samplePos[2]};
		const double d2 = std::max(1e-8,
			static_cast<double>(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]));
		const double inv = 1.0 / std::sqrt(d2);
		// 🔴 **不**saturate：符号留着才判得出"这一侧到底看没看见样本"。旧写法把背对 saturate 成
		//    0、由"分母 ≤ 0"那条退化分支一起丢掉 —— 判决相同，但那句前提藏在 clamp 里；这里
		//    两侧各自判，"只判一个符号"的简化就会漏（两个负号相消）。
		return std::pair<double, double>(
			(sampleNrm[0] * to[0] + sampleNrm[1] * to[1] + sampleNrm[2] * to[2]) * inv, d2);
	};
	const auto a = part(cur.pos);      // a.first = cos_cur，a.second = d²_cur
	const auto b = part(prev.pos);     // b.first = cos_prev，b.second = d²_prev
	JacobianPair j;
	if (!(a.first > 0.0) || !(b.first > 0.0))
		return j;   // 🔴 退化 = 丢弃哨兵（三个 0；`!(>)` 对 NaN 同样成立）
	j.dist = static_cast<float>(b.second / a.second);
	j.cos = static_cast<float>(a.first / b.first);
	if (!std::isfinite(j.dist) || !std::isfinite(j.cos))
		return JacobianPair{};
	j.value = j.dist * j.cos;
	return std::isfinite(j.value) ? j : JacobianPair{};
}

/// ↔ `restirGiKeepJacobian`（两条轴**各自** `[1/9, 9]` 丢弃、`[1/3, 3]` 钳制，
/// 钳过的两条轴重新相乘写回 `value`）。数值出处 = 规格 §3.2 的四条界，不是抄实现。
bool validateJacobian(JacobianPair& j) {
	if (!(j.dist >= 1.0f / 9.0f && j.dist <= 9.0f))
		return false;
	if (!(j.cos >= 1.0f / 9.0f && j.cos <= 9.0f))
		return false;
	j.dist = std::clamp(j.dist, 1.0f / 3.0f, 3.0f);
	j.cos = std::clamp(j.cos, 1.0f / 3.0f, 3.0f);
	j.value = j.dist * j.cos;
	return std::isfinite(j.value);
}

/// 一次 spatial 合成的输入（self + 恰一个邻居）。
struct SpatialCase {
	Receiver cur{};       ///< 当前像素的接收面
	Receiver nb{};        ///< 邻居像素的接收面（= Jacobian 的"旧接收面"）
	Res self{};           ///< 本像素 reservoir（本臂 M=0 时 = temporal 透传 init 的那一份）
	Res neighbor{};       ///< 邻居 reservoir
	float neighborRandom = 0.5f;  ///< 选中邻居那条用的随机数
};

/// 一次 spatial 合成的产物。
struct SpatialOut {
	Vec3 L{};             ///< ↔ `restir_resolve`：`restirGiShade(r) · p̂`
	float jacobian = 0.0f;      ///< ↔ `RestirGiJacobian::value`（**判定后**）= 乘进 weightSum 的数
	float jacobianDist = 0.0f;  ///< ↔ `j.dist` 原始距离因子（判定**前**，未被钳制）
	float jacobianCos = 0.0f;   ///< ↔ `j.cos` 原始朝向因子（判定**前**，未被钳制）
	bool neighborKept = false;      ///< Jacobian 通过判据（进了 `cached` 位掩码）
	bool neighborSelected = false;
	uint32_t M = 0u;
};

/// ↔ `restir_spatial.comp.slang::main`（`kSpatialSampleCount = 1` 的形状）+ resolve 的 final shading。
/// 步骤顺序逐字对齐那份文件：self 进 out → 邻居（Jacobian → target → `weightSum *= j` → Combine）
/// → basic bias correction（第二轮照 `cached` 位掩码）→ `shade · p̂`。
SpatialOut runSpatial(const SpatialCase& c) {
	SpatialOut o;
	// ── 第一步：本像素自己（random = 0.5，与规格 §3.3 同）──
	Res out = empty();
	float selectedTargetPdf = targetOn(c.self.radiance, c.cur, c.self.pos);
	combine(out, c.self, 0.5f, selectedTargetPdf);
	const uint32_t selfM = c.self.M;

	// ── 第二步：邻居 ──
	JacobianPair j = jacobianOf(c.cur, c.nb, c.neighbor.pos, c.neighbor.nrm);
	o.jacobianDist = j.dist;      // 🔴 判定**之前**取两条轴的原始值（判定会就地钳制它们）
	o.jacobianCos = j.cos;
	o.neighborKept = validateJacobian(j);
	o.jacobian = j.value;         // 判定后的合成值 = 真正乘进 weightSum 的那一个数
	if (o.neighborKept) {
		Res r = c.neighbor;
		const float targetNew = targetOn(r.radiance, c.cur, r.pos);
		r.weightSum *= j.value;   // 🔴 J **只**乘在 weightSum 上（radiance 是样本属性，一个字都不改）
		o.neighborSelected = combine(out, r, c.neighborRandom, targetNew);
		if (o.neighborSelected)
			selectedTargetPdf = targetNew;
	}

	// ── 第三步：basic bias correction（第二轮**照第一轮缓存的位掩码**跳过）──
	float pi = selectedTargetPdf;
	float piSum = selectedTargetPdf * static_cast<float>(selfM);
	if (o.neighborKept) {
		const float ps = targetOn(out.radiance, c.nb, out.pos);
		if (o.neighborSelected)
			pi = ps;
		piSum += ps * static_cast<float>(c.neighbor.M);
	}
	finalizeBiasCorrected(out, pi, piSum * selectedTargetPdf);

	// ── 第四步：final shading（↔ `restir_resolve`：`BRDF̂ · restirGiShade(r)`）──
	// 🔴 乘的是**当前接收面的 b̂**（不是 p̂）。两者在 `albedo = 1` 那一档逐位相同，
	//    所以本锚的闭式没变；而写成 `cosToSolidAnglePdf(...)` 就是旧口径，
	//    在 albedo≠1 的输入上会偏一个 albedo —— 那一档由「BRDF 乘 a ⟹ 输出乘 a」那条钉。
	o.L = shadeOutgoing(out, brdfOn(c.cur, out.pos));
	o.M = out.M;
	return o;
}

TEST_CASE("restir gi spatial 合成锚：self + 1 邻居，J 精确可算，输出等于手推闭式") {
	const Vec3 up{0.0f, 1.0f, 0.0f};
	const Vec3 down{0.0f, -1.0f, 0.0f};
	const Vec3 Ls{0.731f, 0.214f, 0.556f};   // self 的裸 L
	const Vec3 Ln{0.112f, 0.905f, 0.317f};   // 邻居的裸 L（故意与 Ls 不同色度、不同亮度）
	const float h = 1.0f;                    // 样本高度
	const Vec3 sampleAt{0.0f, h, 0.0f};

	// 两边都给「init 刚 Finalize」的形状：M = 1、weightSum = 1/p（p 在**给定那个面**上算）。
	auto freshOn = [&](const Receiver& face, const Vec3& L) {
		Res r;
		r.radiance = L;
		r.pos = sampleAt;
		r.nrm = down;   // 🔴 样本法向指向接收面，否则 cos = 0 ⟹ J 直接退化（前提就没了）
		r.M = 1u;
		r.has = true;
		r.weightSum = 1.0f / cosToSolidAnglePdf(cosineOn(face, r.pos));
		return r;
	};

	// ── ① 接口断言：测度口径本身（R3 唯一的落点）──
	// cos = 1 ⟹ p = 1/π、weightSum = π、target = lum/π。把 /π 撤掉本条当场红。
	{
		const Receiver face{{0.0f, 0.0f, 0.0f}, up};
		REQUIRE(cosineOn(face, sampleAt) == 1.0f);   // 前提：这条几何给的余弦恰为 1
		const float p = cosToSolidAnglePdf(1.0f);
		CHECK(std::abs(p - 1.0f / kPi) < 1e-7f);
		const Res r = freshOn(face, Ls);
		CHECK(std::abs(r.weightSum - kPi) < 1e-4f);
		CHECK(std::abs(targetOn(Ls, face, sampleAt) - lum(Ls) / kPi) < 1e-7f);
		// 反向半边（阳性锚点）：π 真的**进了数值**。少了这一段，上面三条会被读成
		// "kPi 其实等于 1、两边都恒真"。
		CHECK(kPi > 3.0f);
		CHECK(std::abs(p - 1.0f) > 0.5f);
		CHECK(std::abs(r.weightSum - 1.0f) > 2.0f);
	}

	// ── ② J 偏离 1：邻居接收面沿法向平移 δ ⟹ J = ((δ+h)/h)² 精确 ──
	// 期望值出处 = 上面推导块那条闭式 `lum(L) = (lum(L_S) + J·lum(L_N))/2`，
	// **不经** `runSpatial` 的任何一步（`jExact` 是解析式，不是 `jacobianOf` 的读数）。
	for (const float delta : {0.5f, -0.25f}) {
		SpatialCase c;
		c.cur = Receiver{{0.0f, 0.0f, 0.0f}, up};
		c.nb = Receiver{{0.0f, -delta, 0.0f}, up};
		c.self = freshOn(c.cur, Ls);
		c.neighbor = freshOn(c.nb, Ln);
		const double jExact = (static_cast<double>(delta) + h) * (static_cast<double>(delta) + h)
			/ (static_cast<double>(h) * h);
		// 前提：这条几何让 J 偏离 1，且**不**被两条带的钳制界吃掉（朝向轴恒 1、距离轴 2.25）。
		REQUIRE(std::abs(jExact - 1.0) > 0.4);
		REQUIRE(jExact >= 1.0 / 3.0 - 1e-9);
		REQUIRE(jExact <= 3.0 - 1e-9);
		// 两条选中分支都跑：闭式说它们**同值**（这正是 bias correction 那个 `pi = t̂` 的推论）。
		for (const float rnd : {0.0f, 1.0f}) {
			c.neighborRandom = rnd;
			const SpatialOut o = runSpatial(c);
			REQUIRE(std::abs(static_cast<double>(o.jacobian) - jExact) < 1e-4);
			REQUIRE(o.neighborKept);
			CHECK(o.M == 2u);
			const double want = (static_cast<double>(lum(Ls)) + jExact * static_cast<double>(lum(Ln))) / 2.0;
			const double got = static_cast<double>(lum(o.L));
			CHECK(std::abs(got - want) / want < 1e-6);
			// 色度半边：输出必须**共线于被选中那个候选**（均值判据对色度失明）。
			// rnd = 0 ⟹ `0·W ≤ risWeight` 恒真 ⟹ 选邻居；rnd = 1 ⟹ `W ≤ risWeight_N` 恒假 ⟹ 留 self。
			const Vec3& wantL = (rnd == 0.0f) ? Ln : Ls;
			CHECK(o.neighborSelected == (rnd == 0.0f));
			for (size_t ch = 0; ch < 3; ++ch) {
				REQUIRE(wantL[ch] > 0.0f);
				const double scale = got / static_cast<double>(lum(wantL));
				CHECK(std::abs(static_cast<double>(o.L[ch]) / static_cast<double>(wantL[ch]) - scale)
					< 1e-6);
			}
		}
	}

	// ── ②b J = 1（δ = 0，两个接收面重合）⟹ 输出**逐字等于 (★)** 在两候选上的形式 ──
	{
		SpatialCase c;
		c.cur = Receiver{{0.0f, 0.0f, 0.0f}, up};
		c.nb = c.cur;
		c.self = freshOn(c.cur, Ls);
		c.neighbor = freshOn(c.nb, Ln);
		const SpatialOut o = runSpatial(c);
		REQUIRE(o.jacobian == 1.0f);
		REQUIRE(o.neighborKept);
		// (★)：`L = L̂ · mean_i lum(L_i) / lum(L̂)`，i 跑两个候选。被选中的是谁由随机数说，
		// 本用例**不猜**——读 `o.neighborSelected`，再拿对应那条的色度去对。
		const double mean = 0.5 * (static_cast<double>(lum(Ls)) + static_cast<double>(lum(Ln)));
		const Vec3& Lhat = o.neighborSelected ? Ln : Ls;
		for (size_t ch = 0; ch < 3; ++ch) {
			const double want = static_cast<double>(Lhat[ch]) * mean
				/ static_cast<double>(lum(Lhat));
			CHECK(std::abs(static_cast<double>(o.L[ch]) - want) / std::abs(want) < 1e-6);
		}
		// 亮度半边独立判一次（色度判据对"整体缩放"是钝的，亮度判据对色度是钝的）。
		CHECK(std::abs(static_cast<double>(lum(o.L)) - mean) / mean < 1e-6);
	}

	// ── ③ J 退化 ⟹ 邻居**必须被丢**（R2 的落点：旧版返回 1 会把它按测度比 1 接进来）──
	// 造 cos_prev = 0：邻居接收面放在样本的**切平面**上（样本法向 −y，所以取 y = h 那一层），
	// 同时把它的法向摆成**水平朝样本**，好让 p 在 nb 上仍是 1/π —— 否则"旧版会怎样"那条
	// 反向对照的闭式就不成立（ps 会变成 0，与 ② 的推导不同形）。
	{
		SpatialCase c;
		c.cur = Receiver{{0.0f, 0.0f, 0.0f}, up};
		c.nb = Receiver{{-1.0f, h, 0.0f}, Vec3{1.0f, 0.0f, 0.0f}};
		c.self = freshOn(c.cur, Ls);
		c.neighbor = freshOn(c.nb, Ln);
		REQUIRE(cosineOn(c.nb, sampleAt) == 1.0f);   // 前提：p 在 nb 上仍是 1/π（与 cur 同）
		const SpatialOut o = runSpatial(c);
		CHECK(o.jacobian == 0.0f);
		CHECK_FALSE(o.neighborKept);
		CHECK(o.M == 1u);   // 只有 self 进了 out
		// 丢弃之后必须**逐字回到"没有邻居"**那条闭式：`lum(L) = lum(L_S)`。
		const double want = static_cast<double>(lum(Ls));
		CHECK(std::abs(static_cast<double>(lum(o.L)) - want) / want < 1e-6);
		// 🔴 反向半边（阳性锚点）：同一条几何在**旧版**（退化返回 1）下走 ② 的闭式，
		// 给 `(lum(L_S) + 1·lum(L_N))/2` —— 与上面这条差 `lum(L_N)/2`，是 50% 量级的错，
		// 不是舍入。少了这一段，"返回 0" 与 "返回 1" 在本用例里就分不出来了。
		const double oldBehaviour
			= 0.5 * (static_cast<double>(lum(Ls)) + static_cast<double>(lum(Ln)));
		CHECK(std::abs(oldBehaviour - want) / want > 0.2);
		MESSAGE("【读数】spatial 退化邻居：新版 lum = " << want << "（丢弃）；旧版（J=1）= "
			<< oldBehaviour << "（偏 " << (oldBehaviour / want - 1.0) * 100.0 << "%）");
	}

	// ── ④ 变异自检：删 J 必须改变输出（R1），且差多少由闭式说 ──
	{
		SpatialCase c;
		c.cur = Receiver{{0.0f, 0.0f, 0.0f}, up};
		c.nb = Receiver{{0.0f, -0.5f, 0.0f}, up};   // δ = 1/2、h = 1 ⟹ J = 9/4
		c.self = freshOn(c.cur, Ls);
		c.neighbor = freshOn(c.nb, Ln);
		const SpatialOut o = runSpatial(c);
		REQUIRE(o.jacobian > 2.2f);
		REQUIRE(o.jacobian < 2.3f);
		const double withJ = (static_cast<double>(lum(Ls)) + 2.25 * static_cast<double>(lum(Ln))) / 2.0;
		const double noJ = 0.5 * (static_cast<double>(lum(Ls)) + static_cast<double>(lum(Ln)));
		const double got = static_cast<double>(lum(o.L));
		CHECK(std::abs(got - withJ) / withJ < 1e-6);
		// 删 J 的错版与实测差一个**可算的量**（1.83 倍），这就是 R1 的机器表述。
		CHECK(withJ / noJ > 1.5);
		CHECK(std::abs(got / noJ - withJ / noJ) < 1e-6);
		MESSAGE("【读数】spatial 合成锚：J = " << o.jacobian << "；lum(L) 实测 = " << got
			<< "；闭式（含 J）= " << withJ << "；删 J 的错版 = " << noJ
			<< "（比值 " << withJ / noJ << "）");
	}

	// ── ⑤ 两条失配轴**各自**读得到（W8 的形状判据；R5 的落点）────────────────────────
	// 把邻居横着摆开：cur 在样本正下方（cos_cur = 1、d²_cur = 1），邻居摆在
	//   样本下方 60° 方向、距离 √2 ⟹ cos_nb = 0.5、d²_nb = 2
	// ⟹ **距离轴 = 2、朝向轴 = 2**（两个 2 都能手算出来，不是从乘积里反推的）。
	// 乘积口径在这一档只剩一个数「4 ⟹ 钳到 3」；分开交回之后，"这一倍是距离给的、那一倍是
	// 朝向给的"变成可以直接断言的事实，而合成值也不再被乘积钳制压掉一档。
	{
		SpatialCase c;
		c.cur = Receiver{{0.0f, 0.0f, 0.0f}, up};
		c.nb = Receiver{{1.2247449f, 0.2928932f, 0.0f}, up};
		c.self = freshOn(c.cur, Ls);
		c.neighbor = freshOn(c.nb, Ln);
		// 前提自证：这条几何确实把朝向轴拉开了（否则本档退化成 ② 那种"只动距离轴"）。
		REQUIRE(std::abs(cosineOn(c.nb, sampleAt) - 0.5f) < 1e-5f);
		const SpatialOut o = runSpatial(c);
		CHECK(o.neighborKept);
		CHECK(std::abs(static_cast<double>(o.jacobianDist) - 2.0) < 1e-4);
		CHECK(std::abs(static_cast<double>(o.jacobianCos) - 2.0) < 1e-4);
		// 两条轴都在 `[1/3, 3]` 里 ⟹ 都不吃钳制 ⟹ 合成 = 4（不是乘积口径的 3）。
		CHECK(std::abs(static_cast<double>(o.jacobian) - 4.0) < 1e-4);
		// 🔴 反向半边：乘积口径（对 4 钳到 3）给出的数与本轮**差 1**（25%），所以本档不是
		//    "换个写法算同一个数"。少了这条，两条带会被读成一次无害的重构。
		const float productPolicy = std::clamp(o.jacobianDist * o.jacobianCos, 1.0f / 3.0f, 3.0f);
		CHECK(std::abs(o.jacobian - productPolicy) > 0.5f);
		MESSAGE("【读数】spatial 两轴分离：dist = " << o.jacobianDist << " / cos = "
			<< o.jacobianCos << " → 本轮 J = " << o.jacobian
			<< "；乘积口径会给 " << productPolicy << "（差 "
			<< (o.jacobian / productPolicy - 1.0) * 100.0 << "%）");
	}
}

}  // namespace（第 2 段复刻：它吃上面那批 TU 局部的量）

// ── 源树对账（变异红线 ④⑤⑥）：结构性质，打的是真文件，射程覆盖 shader ──────────────────
TEST_CASE("restir gi 源树契约：π 出处 / 共享采样 / 绑定面") {
	const std::string gi = stripComments(readShader("restir_gi.slang"));
	const std::string init = stripComments(readShader("restir_init.comp.slang"));
	const std::string resolve = stripComments(readShader("restir_resolve.comp.slang"));
	const std::string temporal = stripComments(readShader("restir_temporal.comp.slang"));
	// 🔴 spatial 也在 π 扫描面上了（此前只扫四份，而它是第 3 段里唯一自己写过阈值的一份）。
	// 它同时被下面「第 3 段」那一组用，所以在这里读一次、那里不再重复读。
	const std::string spatial = stripComments(readShader("restir_spatial.comp.slang"));
	// 前提守卫：读不到源文件时上面几个都是空串，`find(...) == npos` 全部"通过" = 假绿。
	const bool allRead = !gi.empty() && !init.empty() && !resolve.empty() && !temporal.empty()
		&& !spatial.empty();
	CHECK_MESSAGE(allRead, "读不到 restir 的五份 .slang（KDX_SHADER_SRC_DIR 漂了？）");

	// ④ π 字面量在 restir 五份里**一个都不许有**（唯一出处 = `rtgi_units.slang`，
	// 而密度的测度只准经具名换算 `cosToSolidAnglePdf` 进来。见下面的「测度口径」那组）。
	CHECK(countAll(gi, "3.14159") == 0);
	CHECK(countAll(init, "3.14159") == 0);
	CHECK(countAll(resolve, "3.14159") == 0);
	CHECK(countAll(temporal, "3.14159") == 0);
	CHECK(countAll(spatial, "3.14159") == 0);
	// 反向半边（阳性锚点）：π 确实**存在**，只是住在唯一出处里。少了这一条，上面五条
	// 会被读成"`cosToSolidAnglePdf` 其实没除 π、而 π 也根本不在链上"。
	{
		const std::string units = stripComments(readShader("rtgi_units.slang"));
		CHECK_MESSAGE(!units.empty(), "读不到 rtgi_units.slang");
		CHECK(units.find("kPi") != std::string::npos);
		// 🔴 具名换算的本体**必须真的除 π**。改成 `return cosTheta;`（= 把测度口径悄悄撤掉）
		// ⟹ 本条红，而 restir 五份的"没有 π 字面量"**照旧全绿** —— 这就是为什么两侧都要钉。
		CHECK(units.find("return cosTheta / kPi;") != std::string::npos);
		CHECK(countAll(units, "cosToSolidAnglePdf") >= 1);
	}

	// ④b 🔴 **BRDF / 测度 的落点**（2026-11-11 标准 BRDF final 这一刀改的，逐条钉源码）。
	//
	// 为什么这一组必须钉源码、而**不能只靠数值**：本刀真正的失效形态是"target 用一条 BRDF、
	// final 用另一条"（或 final 干脆不乘 BRDF 而让消费者乘）。它的症状是**方差收益变差**或
	// **能量双乘 albedo**——画面照动、VVL 照静默、均值仍然"看着像 GI"。数值判据分不开
	// "本来就该有的偏置"与"接错了"。而"两侧共用一条"这件事在源码上是一个**可数**的形状：
	// `restirGiBrdfReflectedRadiance` 恰好出现三次（一条定义 + target/final 各一次调用）。
	//
	// ⚠ 与旧版 here 的差别：旧版这里判的是"target 体里有一条 `cosToSolidAnglePdf`、且只有一条"
	// （那时 target = `lum(L)·cos/π`，π 从 target 进链）。现在 target = `lum(BRDF·L·cos)`，
	// **π 改从 BRDF 进**（`brdfPi()`，两处：GGX 的 D 与 Lambert 的漫反射），而 target 里
	// **一个 π 都不该有**。判据因此从"有一条"换成"一条都没有 + BRDF 那两条在"。
	//  · `restir_gi.slang` 必须 import 那个唯一出处。
	CHECK(gi.find("import rtgi_units;") != std::string::npos);
	{
		// 切函数体的公共动作：从签名起，到配平的右大括号。
		const auto bodyOfFn = [&](std::string_view sig) {
			const size_t at = gi.find(sig);
			if (at == std::string::npos)
				return std::string{};
			const size_t open = gi.find('{', at);
			if (open == std::string::npos)
				return std::string{};
			int depth = 0;
			size_t end = open;
			for (; end < gi.size(); ++end) {
				if (gi[end] == '{')
					++depth;
				else if (gi[end] == '}' && --depth == 0)
					break;
			}
			return gi.substr(open, end - open + 1);
		};
		const std::string targetBody = bodyOfFn("float restirGiTargetPdf(");
		const std::string sampleBody = bodyOfFn("float restirGiSamplePdf(");
		const std::string brdfBody = bodyOfFn("RestirGiBrdfSplit restirGiBrdfSplit(");
		const std::string reflBody = bodyOfFn("float3 restirGiBrdfReflectedRadiance(");
		const std::string finalBody = bodyOfFn("float3 restirGiFinalReflectedRadiance(");
		const std::string matBody = bodyOfFn("RestirGiMaterial restirGiMakeMaterial(");
		CHECK_MESSAGE(!targetBody.empty(), "切不到 restirGiTargetPdf 的函数体");
		CHECK_MESSAGE(!sampleBody.empty(), "切不到 restirGiSamplePdf 的函数体");
		CHECK_MESSAGE(!brdfBody.empty(), "切不到 restirGiBrdfTimesNoL 的函数体");
		CHECK_MESSAGE(!reflBody.empty(), "切不到 restirGiBrdfReflectedRadiance 的函数体");
		CHECK_MESSAGE(!finalBody.empty(), "切不到 restirGiFinalReflectedRadiance 的函数体");
		CHECK_MESSAGE(!matBody.empty(), "切不到 restirGiMakeMaterial 的函数体");

		// ── 本刀的核心：target 与 final 走**同一条** BRDF，且这条 BRDF 只有一份实现 ──
		// 3 = 定义 1 + target 调 1 + final 调 1。多一处 = 有人另立了第三条着色路径；
		// 少一处 = 有一侧退回自己乘（那就是"选择密度与被估函数分叉"或"双乘 albedo"）。
		CHECK_MESSAGE(countAll(gi, "restirGiBrdfReflectedRadiance(") == 3,
			"restirGiBrdfReflectedRadiance 的出现次数不是「定义 + target + final」三处");
		CHECK(targetBody.find("restirGiBrdfReflectedRadiance(") != std::string::npos);
		CHECK(finalBody.find("restirGiBrdfReflectedRadiance(") != std::string::npos);
		// target = `luminance(那条)`，final = `那条`本身（只差 luminance ⟹ 两侧不可能长成分叉）。
		CHECK(targetBody.find("restirGiLuminance(") != std::string::npos);
		CHECK(finalBody.find("restirGiLuminance(") == std::string::npos);
		// 🔴 target 里**一个 π / 一个 p 都不许有**（旧 B′ 的 `lum(L)·cosToSolidAnglePdf(...)`
		// 形态回来了 = p 被乘两次：weightSum 里已经有一个 1/p，target 再乘一个 p 就把
		// risWeight 从 `lum(BRDF·L·cos)·π/cos` 改回 `lum(BRDF·L)`，重要性采样退化成"哪个亮选哪个"）。
		CHECK(targetBody.find("cosToSolidAnglePdf(") == std::string::npos);
		CHECK(targetBody.find("restirGiSamplePdf(") == std::string::npos);
		CHECK(targetBody.find("brdfPi(") == std::string::npos);
		// 反向半边（阳性锚点）：final 侧必须**经** restirGiShade 拿 `radiance·weightSum`，
		// 而不是自己解 reservoir 通道（自己解 = 第二个 Finalize 口径）。
		CHECK(finalBody.find("restirGiShade(") != std::string::npos);
		// visibility 乘在 **radiance** 上（规格 §3.4 的 `Lf = shade(reservoir) · visibility`），
		// 判"乘在 restirGiShade 的结果上"这个具体形状，而不是判"文件里有 visibility"。
		CHECK(finalBody.find("restirGiShade(reservoir) * visibility") != std::string::npos);

		// ── BRDF 本体：π 只准经 `brdfPi()` 进来，且**恰好两处**（GGX 的 D、Lambert 的漫反射）──
		// 少了 = 有一处把 π 抄成字面量（上面 ④ 的 `3.14159 == 0` 会一起红，但那条说不出
		// "是哪一处"）；多了 = 有人往 BRDF 里塞了第三个 π（例如又乘一次 1/π 的漫反射）。
		CHECK(countAll(brdfBody, "brdfPi(") == 2);
		CHECK(countAll(gi, "brdfPi(") == 2);  // 全文件就这两处，都在 BRDF 体内
		// NdotL ≤ 0 必须**早退返回 0**（`H = normalize(V+L)` 在 L = −V 时是 normalize(0) = NaN，
		// NaN 进 luminance ⟹ target 变 NaN ⟹ Combine 的选中判据恒假，症状是"某些邻居从不被复用"）。
		CHECK(brdfBody.find("if (NdotL <= 0.0)") != std::string::npos);
		CHECK(brdfBody.find("return out;") != std::string::npos);
		// A3c：F0 直接取统一派生的 MaterialLobes.specBase（不再由 restir_gi 自己 lerp 旧 PBR）。
		CHECK(brdfBody.find("const float3 F0 = m.specBase;") != std::string::npos);
		CHECK(countAll(gi, "restirGiSpecularF0(") == 0);
		CHECK(countAll(gi, "lerp(float3(0.04), m.albedo, m.metallic)") == 0);
		// 方向来源必须共用 `restirGiSampleDir`（天空样本走存储法向，不是拿 tMax 假点做
		// normalize）—— refl / samplePdf / final split 各调一次，定义自身一次 ⟹ 共 4 处。
		CHECK(reflBody.find("restirGiSampleDir(") != std::string::npos);
		CHECK(sampleBody.find("restirGiSampleDir(") != std::string::npos);
		CHECK(countAll(gi, "restirGiSampleDir(") == 4);
		// 粗糙度下限**只钳在构造点**（散进 GGX 里 = 新增一条 BRDF 就漏钳，0/0 出 NaN）。
		CHECK(matBody.find("out.roughness = max(m.roughness, kRestirGiMinRoughness)") != std::string::npos);
		CHECK(countAll(brdfBody, "kRestirGiMinRoughness") == 0);
		// 旧 B′ 的 target 替身（`lum(L)·cos/π`）不许以任何形态回来。
		CHECK(countAll(gi, "cosToSolidAnglePdf(") == 0);
		// 🔴 `restirGiSamplePdf`（余弦因子）在**四份 pass 里都没有调用点**（2026-11-11 起，
		// 它只剩设备端 op14 一个消费者）。这一组不是洁癖：把 `resolve` 的 `p̂` 那一乘"顺手加回来"
		// 的最短路径就是 `cosToSolidAnglePdf(restirGiSamplePdf(...))` —— 那行字符合法、编译得过、
		// 画面照动，而 final 会**多乘一个 cos/π**（BRDF 里已含 NdotL）。判"四份 pass 里 0 次"
		// 就把这条最短回退路径堵死在源树上，而不是靠注释里那句"生产链上已无调用点"。
		CHECK(countAll(init, "restirGiSamplePdf(") == 0);
		CHECK(countAll(temporal, "restirGiSamplePdf(") == 0);
		CHECK(countAll(spatial, "restirGiSamplePdf(") == 0);
		CHECK(countAll(resolve, "restirGiSamplePdf(") == 0);
		// 阳性锚点：上面四条 `== 0` 若因为"pass 里根本没有 restir_gi 的调用"而恒真，
		// 这几条要能出声 —— 每份 pass 都必须**真的**在吃 target。
		// init 复用 outgoingSample 的亮度（与 restirGiTargetPdf 同一条 BRDF 算式），
		// 不再重复求一次 target。
		CHECK(countAll(init, "restirGiLuminance(outgoingSample)") == 1);
		CHECK(countAll(init, "restirGiTargetPdf(") == 0);
		CHECK(countAll(temporal, "restirGiTargetPdf(") >= 2);
		CHECK(countAll(spatial, "restirGiTargetPdf(") >= 2);
		CHECK(countAll(resolve, "restirGiFinalReflectedSplit(") == 1);
	}
	//  · init 的 Make 入参（写进 weightSum 的那个 p）必须走同一个换算；
	CHECK(init.find("import rtgi_units;") != std::string::npos);
	CHECK(init.find("const float pdf = cosToSolidAnglePdf(max(dot(N, rd.Direction), 0.0));")
		!= std::string::npos);
	//  反向半边：init 里**不许**再有无换算的 `pdf = max(dot(...))`（那正是本刀改掉的写法）。
	CHECK(init.find("const float pdf = max(dot(N, rd.Direction), 0.0);") == std::string::npos);
	//  · temporal / spatial 不自己算密度（只经 `restirGiTargetPdf`），所以它们**不该** import
	//    rtgi_units —— 多一条 import = 多一个可以绕过具名换算的入口。
	CHECK(countAll(temporal, "cosToSolidAnglePdf(") == 0);
	CHECK(countAll(spatial, "cosToSolidAnglePdf(") == 0);
	//  · Jacobian 的两条退化路径必须**都**给 0（对齐规格 §3.2：0 落在两条带的下界之外 ⟹ 被丢）。
	//    给 1 = 把"测度比算不出来"当成"测度比是 1"，那条样本带着旧接收面的 weightSum 混进
	//    当前像素的均值，不报错。判据形态 = 切出 `restirGiJacobian` 的**函数体**逐条钉：
	//    ① 一次都不许出现"把退化答成 1"；② 两条轴的表达式各自在；③ 朝向判点**两侧各自**判
	//    （只判一侧 ⟹ 两侧都在背面时两个负号相消，比值变正数被留下来 —— M20 的红点）。
	{
		const std::string fn = functionBody(gi, "RestirGiJacobian restirGiJacobian(");
		REQUIRE_MESSAGE(!fn.empty(), "切不到 restirGiJacobian 的函数体（签名改了？判据会恒真）");
		// 退化答案：三个字段一起归零（只归一条 = 另外两条带着未定义的值进判点）。
		CHECK(countAll(fn, "dropped.dist = 0.0") == 1);
		CHECK(countAll(fn, "dropped.cos = 0.0") == 1);
		CHECK(countAll(fn, "dropped.value = 0.0") == 1);
		CHECK(countAll(fn, "= 0.0") >= 3);
		// 反向半边：整个函数里不许出现"退化成 1"的任何写法。
		CHECK(countAll(fn, "1.0") == 0);
		// 两条轴各自成式（乘积只在 `j.value` 里出现一次，不在判点里重新展开）。
		CHECK(fn.find("j.dist = dPrev2 / dCur2") != std::string::npos);
		CHECK(fn.find("j.cos = cosCur / cosPrev") != std::string::npos);
		CHECK(fn.find("j.value = j.dist * j.cos") != std::string::npos);
		// 🔴 朝向判点两侧各自在，且是 NaN 安全的写法（`cosCur <= 0.0` 对 NaN 恒假 = 漏放行）。
		CHECK(countAll(fn, "!(cosCur > 0.0)") == 1);
		CHECK(countAll(fn, "!(cosPrev > 0.0)") == 1);
		// saturate 已从这条路径上消失（它把"背对"与"恰切向"压成同一个 0，前提就看不见了）。
		CHECK(countAll(fn, "saturate") == 0);
		// 阳性锚点：函数体确实切到了（切空会让上面那几条 `== 0` 与 `== 1` 全部恒真）。
		CHECK(countAll(fn, "return") >= 3);
	}
	//  · 判点必须**两条轴各自判、各自钳**，而旧的"对乘积一次判 `±10`"不许以任何形态回来。
	{
		const std::string keep = functionBody(gi, "bool restirGiKeepJacobian(inout RestirGiJacobian j)");
		REQUIRE_MESSAGE(!keep.empty(), "切不到 restirGiKeepJacobian 的函数体");
		CHECK(countAll(keep, "restirGiWithinFactorBand(j.dist, kJacobianDistDiscard)") == 1);
		CHECK(countAll(keep, "restirGiWithinFactorBand(j.cos, kJacobianCosDiscard)") == 1);
		CHECK(countAll(keep, "clamp(j.dist, 1.0 / kJacobianDistClamp, kJacobianDistClamp)") == 1);
		CHECK(countAll(keep, "clamp(j.cos, 1.0 / kJacobianCosClamp, kJacobianCosClamp)") == 1);
		// 钳过的两条轴**重新相乘**才是乘进 weightSum 的那个数（少这一句 = 还在用原始乘积）。
		CHECK(keep.find("j.value = j.dist * j.cos") != std::string::npos);
		// 反向半边：乘积口径的两个字面量在整份 restir_gi.slang 里都不该再有。
		CHECK(countAll(gi, "10.0") == 0);
		// 带口的**四条界**是四枚具名常量（数值 ↔ 规格 §3.2 由 `restir_spec_checks.py` 双向对账）。
		CHECK(countAll(gi, "static const float kJacobianDistDiscard = 9.0;") == 1);
		CHECK(countAll(gi, "static const float kJacobianDistClamp = 3.0;") == 1);
		CHECK(countAll(gi, "static const float kJacobianCosDiscard = 9.0;") == 1);
		CHECK(countAll(gi, "static const float kJacobianCosClamp = 3.0;") == 1);
	}

	// ⑤ 两条生产链必须取**同一条**低差异序列 ⟹ 采样本体只准有一份实现。
	CHECK(init.find("import rtgi_hemi;") != std::string::npos);
	CHECK(init.find("cosineHemiDir(") != std::string::npos);
	// 反向半边（skill：对称判据的每一半边）：init 里**不许**再出现采样的**实现**本体。
	// 判据 = `kR2Alpha` 这个只有实现才需要的常数；import 侧不会写它。
	CHECK(init.find("kR2Alpha") == std::string::npos);

	// ⑥（第 5 刀换向，理由见文件头红线 ⑥）resolve **要** import scene 与 rtgi_units：
	// 天空亮格的 NEE 项要重建世界点（`worldFromDepth` 吃 sceneHeader 的 skyInvVP）、
	// 要把辐照度过 π 进链（`toRadiance` = π 的唯一出处）。
	CHECK(resolve.find("import scene;") != std::string::npos);
	// ⚠ 这里**不判** `sceneHeader` 这个符号：它是 `scene.slang` 声明的，本文件只 import 不重述
	//（判它 = 判"我在本文件抄了一遍那个名字"，与正确性无关）。"resolve 的 SPV 里真有 binding 22"
	// 的机器落点 = `tests/test_compute_bindings.cppm` 那张逐格钉号的表（吃反射产物，不抄号）。
	CHECK(resolve.find("import rtgi_units;") != std::string::npos);
	// 🔴 换向之后真正承重的那三条窄判据（"用了共享实现"而不是"多绑了一份东西"）：
	CHECK(resolve.find("worldFromDepth(") != std::string::npos);
	CHECK(resolve.find("octDecode(") != std::string::npos);
	CHECK(resolve.find("toRadiance(") != std::string::npos);
	// 反向半边：不许自己解 G-buffer 法向（oct 的两个分量直接进 dot）、不许手抄 π 的除法。
	// 判据取"实现侧才需要的符号"：`rtgi_units` 里那两个具名换算的**函数体**用的都是
	// `kPi`，而调用侧只写函数名 ⟹ 出现 `kPi` 就是在本文件里另立了第二个 π 出处。
	CHECK(resolve.find("kPi") == std::string::npos);
	// 🔴 NEE 项**必须在两条写零的守卫之后**（天空像素不补：那一片的亮度归 light.frag 的
	// skybox 分支，在这里加 = 双计）。顺序在源码上逐字钉：判据 ① 的 `kFarDepth`、
	// 判据 ② 的 `restirGiIsValid`，两者都在 `push.sunEnabled` 之前。
	const auto neeAt = resolve.find("push.sunEnabled != 0u");
	REQUIRE(neeAt != std::string::npos);
	CHECK(resolve.find("d >= kFarDepth") != std::string::npos);
	CHECK(resolve.find("d >= kFarDepth") < neeAt);
	CHECK(resolve.find("restirGiIsValid(") < neeAt);
	// 二阶矩必须是**含 A 的总 O**（`O * O + var * varScale` 在 NEE 之后，见下面那条顺序断言）。
	// 理由：A 是零方差确定项 ⟹ m2 = (O_B+O_A)² + var_B 解出来仍是 B 那一份散布，
	// à-trous 的 σ_l 与 `.x` 通道都不用跟着改（这是"加在 resolve 里"买到的第三条）。
	// 🔴 2026-11-11 起变量名从 `L` 换成 `O`（出射 radiance）；2026-11-12 起方差搬到出射域
	//    （init 累 `BRDF·L`），并按 `weightSum²` 补刻度（取舍与代价 → `restir_resolve` 头注）。
	CHECK(resolve.find("O * O + var * varScale") != std::string::npos);
	CHECK(resolve.find("O * O + var * varScale") > neeAt);
	// 反向半边：旧口径的 `L * L + var` 不许回来（它意味着 final 又写回入射 L，
	// 而消费者那侧已经不再乘 albedo/π ⟹ 整幅 GI 少乘一个 BRDF）。
	CHECK(resolve.find("L * L + var") == std::string::npos);
	// 刻度补偿的**定义**必须在（没有它 `varScale` 就是一个未定义名字；而把它悄悄删成
	// `O * O + var` 是"退回入射域刻度"的另一种写法）。
	CHECK(resolve.find(
		"const float varScale = reservoir.est.weight * reservoir.est.weight;") != std::string::npos);

	// ── 第 5 刀：resolve 内部的天空亮格 NEE 必须仍是完整的那条判据 ──────
	// 2026-12-08 legacy 生产段退役后，A 格 NEE 的唯一实现点就是 restir_resolve 内部
	// （旧对照臂那条 `rtgi_skynee` pass 已删除）。
	for (std::string_view shared : {std::string_view{"COMMITTED_TRIANGLE_HIT"},
	         std::string_view{"cosTheta > 0.0"}, std::string_view{"toRadiance("},
	         std::string_view{"kNeeTMin"}, std::string_view{"sunEnabled != 0u"}}) {
		INFO("shared=" << shared);
		CHECK(resolve.find(std::string{shared}) != std::string::npos);
	}
	// 反向半边：不许自己算 A 格的方向/辐亮度/立体角（那三件事只准来自 push，
	// 而 push 的唯一填充点 = `skyNeeSunPayload`）。shader 里出现 `cell.direction` 这类
	// 字段名 = 有人把 C++ 侧的结构体抄进了 shader。
	CHECK(resolve.find("cell.direction") == std::string::npos);
	// 而 init 必须 import scene（`worldFromDepth` 要 skyInvVP）+ 命中法向的共享实现。
	CHECK(init.find("import scene;") != std::string::npos);
	CHECK(init.find("import rtgi_hit;") != std::string::npos);
	CHECK(init.find("rtgiHitNormal(") != std::string::npos);
	// position fetch：命中法向吃加速结构顶点，uv 仍走 vertex BDA（唯一共享 rtgiHitUv）。
	CHECK(init.find("CommittedGetIntersectionTriangleVertexPositions(") != std::string::npos);
	CHECK(init.find("rtgiHitNormal(triPos[0], triPos[1], triPos[2]") != std::string::npos);
	const std::string hitSrc = stripComments(readShader("rtgi_hit.slang"));
	REQUIRE_MESSAGE(!hitSrc.empty(), "读不到 rtgi_hit.slang");
	const std::string hitNormalBody = functionBody(hitSrc,
		"float3 rtgiHitNormal(float3 p0, float3 p1, float3 p2, float3 rayDir, float3x4 o2w)");
	REQUIRE_MESSAGE(!hitNormalBody.empty(), "切不到 rtgiHitNormal 新签名函数体");
	CHECK(hitNormalBody.find("vertexAddress") == std::string::npos);
	CHECK(hitNormalBody.find("stride") == std::string::npos);
	// 反向半边：init 里不许再抄一份法向取法（叉积解三角形那一段）。
	CHECK(init.find("cross(") == std::string::npos);

	// 数学三件套只准住一份（两条 pass 都 import 它，通道号在两处各出现一次）。
	CHECK(gi.find("PushNormalized(") != std::string::npos);
	CHECK(init.find("import restir_gi;") != std::string::npos);
	CHECK(resolve.find("import restir_gi;") != std::string::npos);
	// 反向半边：两条 pass 里**不许**自己写 `.w` 去摸 reservoir 通道（必须走 pack/unpack）。
	const int initChannelPokes = countAll(init, "Reservoir0].w")
		+ countAll(init, "Reservoir1].w") + countAll(init, "Reservoir2].w");
	CHECK(initChannelPokes == 0);
	CHECK(resolve.find("restirGiUnpack(") != std::string::npos);
	// 🔴 2026-11-11：resolve 不再自己调 `restirGiShade`，而是调**包住它的那条**
	// `restirGiFinalReflectedRadiance`（BRDF 与 shade 的乘序由 restir_gi.slang 内部定）。
	// 反向半边同判：resolve 里再出现 `restirGiShade(` = 有人绕过 BRDF 直接拿 shade 当输出，
	// 那一格就少乘一个 BRDF（画面照动、不报错，只有两臂对照读数会看出来）。
	CHECK(resolve.find("restirGiFinalReflectedSplit(") != std::string::npos);
	CHECK(countAll(resolve, "restirGiFinalReflectedSplit(") == 1);
	CHECK(countAll(resolve, "restirGiShade(") == 2);  // final + initial sample（MIS）
	// resolve 里 `restirGiUnpack` 的实参**必须**是三条 `.Load(...)`（唯一的解包入口），
	// 而它自己**不许**再出现第二次读那三张图（第二次读 = 有一份没走 unpack）。
	CHECK(countAll(resolve, "g_reservoir0.Load") == 1);
	CHECK(countAll(resolve, "g_reservoir1.Load") == 1);
	CHECK(countAll(resolve, "g_reservoir2.Load") == 1);
	CHECK(countAll(resolve, "restirGiUnpack(") == 2);  // final + initial sample（MIS）
	// 🔴 方差的接缝：resolve 必须**读一次**第 4 张图，而二阶矩必须是 `L·L + var` 那条算式。
	// 这条是源树对账而不是数值对账，因为"漏加 L²"在数值上的表现（画面更糊）与"滤波器本来
	// 就该这么混"分不开；而算式本身是可以在源码上逐字钉住的（上面的 CPU 用例验的是可逆性，
	// 这条验的是"那份算式真的在 resolve 里"）。
	CHECK(countAll(resolve, "g_variance.Load") == 1);
	CHECK(resolve.find("restirGiUnpackVariance(") != std::string::npos);
	// 刻度：init 的方差是 `BRDF·L` 的，`O` 比它多一个 `weightSum` ⟹ 方差乘 `weightSum²`
	// （二次量）。正向判定义与用法；反向由上面那条 `O * O + var,`/`)` 覆盖。
	// 🔴 final visibility（标准 `enableFinalVisibility`）：Basic 模式不在 temporal/spatial 里
	// 逐样本追，改由 resolve 对**被选中**的那一条追一根。判据 = 本文件恰有两根射线
	// （NEE + final visibility），且走共享的 `restirGiSampleRay`（天空走存储方向）。
	CHECK(countAll(resolve, "TraceRayInline(") == 2);
	// 两根射线都走 FORCE_OPAQUE 硬件快路径（不能加 ACCEPT_FIRST_HIT：MASK 拒绝后还要继续追）。
	CHECK(countAll(resolve, "RAY_FLAG_FORCE_OPAQUE") >= 2);
	CHECK(countAll(resolve, "RAY_FLAG_NONE") == 0);
	CHECK(resolve.find("restirGiSampleRay(") != std::string::npos);
	CHECK(resolve.find("restirGiUnpackSkyFlag(") != std::string::npos);
	CHECK(resolve.find("kFinalVisTMin") != std::string::npos);
	CHECK(resolve.find("O * O + var * varScale") != std::string::npos);
	// 反向半边：单独 `O * O + var` 的旧写法不许回来。⚠ 不能判子串 `O * O + var`（新式里
	// 含它），所以判后随字符：旧式在 `var` 后是 `,` 或 `)`，新式是 ` * varScale`。
	CHECK(resolve.find("O * O + var,") == std::string::npos);
	CHECK(resolve.find("O * O + var)") == std::string::npos);
	// 🔴 visibility 必须**喂进** final（参数位），而不是乘在 final 的结果上、更不是干脆没乘。
	// 判"作为实参出现在那一条调用里"这个形状：`restirGiFinalReflectedRadiance(reservoir, visibility, ...)`。
	CHECK(resolve.find("restirGiFinalReflectedSplit(") != std::string::npos);
	// 债-210：final 的接收面传的是 P_rt = sceneToRtSpace(P)（与 RT 样本同空间），不是渲染空间 P。
	CHECK(resolve.find("reservoir, visibility, sky, P_rt, N, V, material)") != std::string::npos);
	CHECK(resolve.find("const float3 P_rt = sceneToRtSpace(P);") != std::string::npos);
	// 反向半边：A 格那一项**也要过 BRDF**（本 pass 的产物是出射 radiance，消费者不再乘）。
	// 写成 `O += toRadiance(E)` = 那一格少乘一个 BRDF，而画面照动、不报错。
	CHECK(resolve.find("const RestirGiBrdfSplit sunBrdf = restirGiBrdfSplit(N, V, sunDir, material);")
		!= std::string::npos);
	CHECK(resolve.find("O += sunL * (sunBrdf.diffuse * diffuseScale + sunBrdf.specular);")
		!= std::string::npos);
	CHECK(resolve.find("O += toRadiance(E)") == std::string::npos);
	CHECK(resolve.find("L += toRadiance(E)") == std::string::npos);
	// 🔴 方差必须累**出射域**样本：`outgoingSample = BRDF·L`，方向走 `restirGiSampleDir`
	// （与 target 同一条口径，天空样本也走它），而不是裸 L、也不是折过 pdf 的 f。
	// 域错了的症状 = σ_l 系统性偏小 = 该混的没混掉，数值上只表现为"糊/噪比例不对"，
	// 分不开"滤波器本来就这样" ⟹ 只能在源码上逐字钉。
	CHECK(init.find("restirGiVarAccum(variance, outgoingSample)") != std::string::npos);
	// 债-210：hitPos 是 RT 空间的 TLAS 命中点，接收面也必须先搬进 RT 空间（P_rt）。
	CHECK(init.find("const float3 sampleDir = restirGiSampleDir(hitPos, hitNrm, !hitGeometry, P_rt);")
		!= std::string::npos);
	CHECK(init.find(
		"const float3 outgoingSample = restirGiBrdfTimesNoL(N, V, sampleDir, material) * L;")
		!= std::string::npos);
	// 反向半边：旧入射域（裸 L）与折 pdf（L * pdf）都不许回来。
	CHECK(init.find("restirGiVarAccum(variance, L)") == std::string::npos);
	CHECK(init.find("restirGiVarAccum(variance, L * pdf)") == std::string::npos);
	// 元数据图的打包（第 2 段起 `.z` = skyFlag，字段契约 → `restir_gi.slang`）。
	CHECK(init.find("restirGiPackMeta(") != std::string::npos);

	// ── 方案 B′：radiance 存**裸 L**，target 在接收面现算，q 不跨帧存 ──────────────────────
	//
	// 这一组为什么必须钉源码：B′ 的三条数值判据（(★) 均值 / 常数 / 色度）**对 A 与 B′ 都成立**，
	// 所以"q 到底有没有被折回 radiance"这件事在数值面上**看不见** —— 折回去画面一样、
	// 均值一样、VVL 静默，只有掠射像素的历史接受率与逐像素放大率悄悄变了。
	// 而"折回去"同时意味着 `f_new`/`q_old`/掠射下限三样都该回来 —— 那是整条链的形态差异，
	// 不是一次局部改动。所以只能在源码上逐字钉。
	// ① init 必须把**裸 L**交给 Make，target 走现算那条（两条各判一次，缺一半就是半改）。
	CHECK(init.find("stream.Push(hitPos, hitNrm, L, pdf, targetPdf, random)")
		!= std::string::npos);
	CHECK(init.find("stream.Push(hitPos, hitNrm, L * pdf, pdf") == std::string::npos);
	// init 的 target = `lum(outgoingSample)`（outgoingSample 已经是 BRDF·L；与
	// restirGiTargetPdf 逐位同式，省一次 BRDF/方向求值）；不许再退回两份 BRDF 现算。
	CHECK(init.find("const float targetPdf = restirGiLuminance(outgoingSample);")
		!= std::string::npos);
	CHECK(init.find("restirGiTargetPdf(hitPos, L, hitNrm, !hitGeometry") == std::string::npos);
	CHECK(init.find("const float targetPdf = restirGiLuminance(L)") == std::string::npos);
	// 🔴 反向半边（本刀新增）：target 的**旧六参形态**（没有 V、没有 material）不许回来。
	// 它编译得过吗？编不过——但"改调用点去迁就旧签名"编得过，而那条判据就是这里：
	// 少传材质 = 选择与材质无关（金属/粗糙在重采样眼里一模一样）。
	CHECK(init.find("restirGiTargetPdf(hitPos, L, hitNrm, !hitGeometry, P, N)")
		== std::string::npos);
	// 材质与 V 的**来源**也要钉（传了参数不等于传对：拿邻居的材质、或 V 写成常量都会让
	// GGX 的 `H = normalize(V+L)` 整个错位，而 target 仍是"一个像 BRDF 的数"）。
	CHECK(init.find("restirGiMakeMaterial(") != std::string::npos);
	CHECK(init.find("normalize(readSceneEyePos() - P)") != std::string::npos);
	// 反向半边：pass 里**不许**再拿 `lum(radiance)` 当 target —— B′ 的 radiance 里没有 q，
	// 那样算出的 target 与接收面无关，复用退化成"哪个亮选哪个、不看朝向"。
	CHECK(temporal.find("restirGiLuminance(cur.est.incidence)") == std::string::npos);
	CHECK(temporal.find("restirGiLuminance(hc.r.est.incidence)") == std::string::npos);
	CHECK(spatial.find("restirGiLuminance(self.est.incidence)") == std::string::npos);
	CHECK(spatial.find("restirGiLuminance(r.est.incidence)") == std::string::npos);
	// ② target 现算入口必须在**三份 pass**里都出现（init 用同一 BRDF 算出的 outgoingSample，
	// temporal/spatial 仍经 restirGiTargetPdf）。
	CHECK(countAll(init, "restirGiLuminance(outgoingSample)") == 1);
	CHECK(countAll(init, "restirGiTargetPdf(") == 0);
	CHECK(countAll(temporal, "restirGiTargetPdf(") >= 2);   // fresh + 历史 + bias correction
	CHECK(countAll(spatial, "restirGiTargetPdf(") >= 2);    // self + 邻居 + bias correction
	// ③ 🔴 **2026-11-11 换向**：resolve 不再乘 p̂，而是走 `restirGiFinalReflectedRadiance`
	//    （= `BRDF̂ · shade · visibility`）。旧契约（`restirGiShade(reservoir) * pHat` +
	//    `const float pHat = cosToSolidAnglePdf(...)`）整组**判不存在**：
	//     · 留着 p̂ 而 final 又乘 BRDF = 多乘一个 cos/π（BRDF 里已含 NdotL）；
	//     · 只留 p̂ 不乘 BRDF = 本刀之前的旧口径，而消费者已经不再乘 albedo/π
	//       ⟹ 整幅 GI 少乘一个 BRDF，画面照动、不报错。
	//    两侧都判，才是"这一刀真的换完了"而不是"换了一半"。
	CHECK(countAll(resolve, "pHat") == 0);
	CHECK(countAll(resolve, "cosToSolidAnglePdf(") == 0);
	CHECK(countAll(resolve, "restirGiSamplePdf(") == 0);  // 密度换算不在 resolve 了
	CHECK(countAll(resolve, "restirGiSampleDir(") == 2);  // final + initial sample（MIS）
	// 正向半边（阳性锚点，防上面三条 `== 0` 因"resolve 里根本没有 restir_* 调用"而恒真）：
	// resolve 必须**真的**在吃材质，且吃的是 G-buffer 那两枚新绑定。
	CHECK(resolve.find("restirGiMakeMaterial(") != std::string::npos);
	CHECK(countAll(resolve, "restirGiBrdfTimesNoL(") == 0);  // A 格也改走拆分 BRDF
	CHECK(countAll(resolve, "restirGiBrdfSplit(") >= 1);     // A 格那一项 + final/initial 的拆分 BRDF
	CHECK(resolve.find("normalize(readSceneEyePos() - P)") != std::string::npos);
	CHECK(countAll(resolve, "g_albedo.Load") == 1);
	CHECK(countAll(resolve, "g_metalrough.Load") == 1);
	// 反向半边：resolve 里**不许**出现 π 的第二个出处（`toRadiance` 是本文件唯一的 π 消费者，
	// 它只吃 A 格那一项；BRDF 的 π 住在 `restir_gi.slang`）。
	CHECK(resolve.find("kPi") == std::string::npos);
	CHECK(countAll(resolve, "3.14159") == 0);
	// ③′ NEE 那一项**跟着换向**（旧契约 `L += toRadiance(E)` 已随口径一起改，见上面
	//     `O += sunL * restirGiBrdfTimesNoL(...)` 那条正向 + 那条 `L +=` 的反向）。
	// ④ 🔴 B′ 删掉的三样**不许回来**（变异红线 ⑧）。判"不存在"而不是"存在"，所以先自证
	//    这些名字在旧版本里确实写过（git 里有；这里判的是当前源树）。
	CHECK(countAll(gi, "qOld") == 0);
	CHECK(countAll(gi, "kMinBiasPdf") == 0);
	CHECK(countAll(gi, "restirGiUpdateSelected") == 0);
	CHECK(countAll(gi, "restirGiUnpackPdfOld") == 0);
	CHECK(countAll(temporal, "qOld") == 0);
	CHECK(countAll(temporal, "qNew") == 0);
	CHECK(countAll(temporal, "kMinBiasPdf") == 0);
	CHECK(countAll(temporal, "restirGiUnpackPdfOld") == 0);
	CHECK(countAll(spatial, "qOld") == 0);
	CHECK(countAll(spatial, "qNew") == 0);
	CHECK(countAll(spatial, "kMinBiasPdf") == 0);
	CHECK(countAll(spatial, "restirGiUnpackPdfOld") == 0);
	// 反向半边（阳性锚点）：上面那一串全是 `== 0`，若 `stripComments` 或读文件整体失效，
	// 它们会**全部恒真通过**。这里判一条必须 >0 的正向，把"这些文件确实读进来了"钉住。
	CHECK(countAll(temporal, "restirGi") > 10);
	CHECK(countAll(spatial, "restirGi") > 10);
	CHECK(countAll(gi, "restirGi") > 30);
	// ⑤ 元数据 `.y` 在 B′ 之后恒 0（不再有"写了没人读"的格子）：pack 侧只两参、且写死 0.0。
	CHECK(gi.find("restirGiPackMeta(float3 var, float skyFlag)") != std::string::npos);
	CHECK(gi.find("restirGiRetainMeta(float4 srcMeta, float skyFlag)") != std::string::npos);
	// 🔴 只查签名不够：签名不变而返回值把 `.y`/`.w` 填上非零时，上面两条不会红（F11 试点
	// 2026-11-20 实测：`.y` 被填成非零，`:4001-4003` 仍绿）。这两条钉**返回值**：pack/retain
	// 都必须把 `.y`/`.w` 写死 0；将来若把 `.y` 改成分瓣方差，先改这两条与 `restir_gi.slang`
	// 的字段契约，别让"写了没人读"的格子静默复活。
	CHECK(gi.find("return float4(restirGiLuminance(var), 0.0, skyFlag, 0.0);") != std::string::npos);
	CHECK(gi.find("return float4(srcMeta.x, 0.0, skyFlag, 0.0);") != std::string::npos);
	CHECK(gi.find("float pdfOld") == std::string::npos);

	// ── 第 2 段：temporal 的算式必须**逐字在**那份文件里（而不是"效果差不多"）──────────────
	// 为什么这一组是源树对账而不是数值对账：数值判据（上面那几条静态用例）在
	// **静态机位**下对"少做一步"不敏感 —— J=1、pr=1 时少乘谁都是 1。运动下的偏差又与
	// "标准算法本来就有的偏置"分不开。所以"两步都做了"这件事只能在源码上逐字钉住。
	CHECK(temporal.find("import restir_gi;") != std::string::npos);
	// ① Jacobian 的两件（算 + 判）都在。⚠ B′ 之前这里是"两个修正因子都在"（J 与 `f_new` 换算），
	// 现在只剩 J 一件 —— 另一半（q 比值）**换了载体**：它由 `restirGiTargetPdf` 在哪个面上求值
	// 决定，见上面 B′ 那组的 ②。所以"两个因子"这条判据没有消失，只是从"两个式子"变成
	// "一个式子 + target 的求值面"，后者也在源树上钉住了。
	CHECK(temporal.find("restirGiJacobian(") != std::string::npos);
	CHECK(temporal.find("restirGiKeepJacobian(") != std::string::npos);
	CHECK(temporal.find("hc.r.est.weight *= j.value") != std::string::npos);
	// 🔴 两条失配轴只准在 `restir_gi.slang` 里被分开用；pass 侧**只**吃合成后的 `.value`。
	//   谁在这里单独乘一条轴（例如只乘距离、把朝向当没看见），本条红。
	CHECK(countAll(temporal, "j.dist") == 0);
	CHECK(countAll(temporal, "j.cos") == 0);
	// 🔴 反向半边（B′ 换向）：旧版这里判的是"换算**在**"（`hc.r.radiance * (hc.qNew / hc.qOld)`），
	// B′ 之后判的是它**不在** —— radiance 是裸 L，temporal 一个字都不该改它。
	// 判的是**乘/赋值**两种形态，不是"这个名字出现几次"：`restirGiTargetPdf(hc.r.position,
	// hc.r.radiance, ...)` 是**读**它，那是正确用法，不能一起判掉。
	// 少了这条反向半边，"把 f_new 加回来"在正向断言（Jacobian 在、weightSum *= 在）下全绿。
	CHECK(countAll(temporal, "hc.r.est.incidence *") == 0);
	CHECK(temporal.find("hc.r.est.incidence =") == std::string::npos);
	CHECK(countAll(temporal, "est.weight *=") == 1);
	// ② 天空样本走**存储方向**，不许拿假点做 `normalize(position − P)`（那条会把可见性
	//    射线打到 1000 米外、穿过整条场景，把可见的天空判成遮挡 ⟹ 天空永远复用不上）。
	// 🔴 Basic 模式 temporal **不追样本可见性**（标准默认）：这条 helper 现在由
	//   `restir_resolve` 的 final visibility 消费（见上面 resolve 那组）。temporal 里出现它 =
	//   退回非标准的 per-sample visibility reuse，会多花射线并在表面边界引入额外偏置。
	CHECK(temporal.find("restirGiSampleRay(") == std::string::npos);
	CHECK(gi.find("restirGiSampleRay(") != std::string::npos);
	CHECK(gi.find("restirGiSkyDir(storedNormal)") != std::string::npos);
	// 🔴 B′：temporal 里 q **只准经 `restirGiTargetPdf` 消费**，不许再直接调 `restirGiSamplePdf`。
	// 直接调 = 有人又在算"裸 q 比值"（旧 `qNew` 那个形态），而 B′ 的 q 比值只该由
	// "target 在哪个面上求值"表达。反向半边同时把这条钉住。
	CHECK(temporal.find("restirGiTargetPdf(") != std::string::npos);
	CHECK(temporal.find("restirGiSamplePdf(") == std::string::npos);
	CHECK(spatial.find("restirGiSamplePdf(") == std::string::npos);
	CHECK(temporal.find("restirGiUnpackSkyFlag(") != std::string::npos);
	// ③ 元数据 `.x` 是**透传**：必须用 `restirGiRetainMeta`。用 `restirGiPackMeta` 会再折一次
	//    亮度 ⟹ 每帧乘 0.2126 ⟹ à-trous 的 σ_l 逐帧衰减到 0、滤波慢慢停掉（第 1 帧看不出来）。
	CHECK(temporal.find("restirGiRetainMeta(") != std::string::npos);
	CHECK(temporal.find("restirGiPackMeta(") == std::string::npos);
	// ④ 历史长度截断 + 变老 + 年龄上限，三条都在（少 age 上限 = 一条链可以冻在旧样本上；
	//    少 M 截断 = 等效窗长无限，任何"历史其实已经不对"的像素永久带着旧值）。
	// 🔴 第 4 刀起窗长是**运行期值**（配置 `rtgi.restir_history` 经 push 进来），M 截断那行
	//    吃形参 `historyWindow`。反向半边钉的是本刀删掉的东西**不许回来**：shader 里再写一个
	//    `kMaxHistoryLength` 常量 = 第二份真相（配置写 0、shader 里还是 20，谁生效没人说过）。
	CHECK(temporal.find("min(hc.r.est.pooled, historyWindow)") != std::string::npos);
	CHECK(temporal.find("kMaxHistoryLength") == std::string::npos);
	CHECK(temporal.find("static const uint kMaxHistoryLength") == std::string::npos);
	// 正向半边：那个值必须真的从 push 走到形参再走到算式（三处缺一处就是"配了没生效"）。
	CHECK(temporal.find("uint  historyWindow;") != std::string::npos);          // push 字段
	CHECK(temporal.find(", uint historyWindow,") != std::string::npos);         // 形参
	CHECK(temporal.find("uint ageLimit)") != std::string::npos);               // age 上限形参
	// 2026-11-24：调用点不再直接透传 `push.historyWindow`，而是先按**逐像素重投影位移**
	// 选 `pixelWindow`（≥1 px 时压到 1，否则用 push 的全局窗）。两条都钉：push 的值仍进入
	// 选择算式；进 acceptHistory 的是选择结果。少前者 = 配置没生效，少后者 = 逐像素窗没接。
	CHECK(temporal.find("min(push.historyWindow, kRestirPixelMotionWindow)")
		!= std::string::npos);
	CHECK(temporal.find("acceptHistory(hc, cur0, pixelWindow, ageLimit)")
		!= std::string::npos);
	CHECK(temporal.find("kRestirPixelMotionWindow = 1u") != std::string::npos);
	// 2026-11-24 第二输入：逐像素深度相对变化（halo2 的中心像素屏幕位移 <1 px 但仍糊）。
	// 两条都钉：常量在场 + 它真的进了 `pixelMoving` 的判据（少后一条 = 常量没接线）。
	CHECK(temporal.find("kRestirPixelDepthRelWindow = 0.002f") != std::string::npos);
	CHECK(temporal.find("depthRel >= kRestirPixelDepthRelWindow") != std::string::npos);
	CHECK(temporal.find("++hc.r.est.tenure") != std::string::npos);
	CHECK(temporal.find("kMaxReservoirAge = 30u") != std::string::npos);
	CHECK(temporal.find("ageLimit") != std::string::npos);
	// ⑤ 表面匹配走共享 helper（= 规格 §3.2 的 `ValidNeighbor`：法向点积 + 线性视深相对差；
	//    自己再写一份深度比较 = 第二个判据，而两条链的"同一个表面"该同松紧）。
	//    🔴 且全文件**恰好一次**：判据只有一条路径 ⟹ 结构上不存在"某条候选绕过它"的旁路。
	//    W5 之前那条零运动候选就是这么绕过去的（`!isFallback && !restirGiSameReceiverSurface(`），
	//    数量判据把那种"同一个判据两种松紧"的形态直接编不过去。
	CHECK(countAll(temporal, "restirGiSameReceiverSurface(") == 1);
	CHECK(countAll(temporal, "restirGiSameMaterial(curKey, histKey)") == 1);
	// ⑤a 🔴 **时域候选图案 = 自研低差异圆盘**（2026-11-13 换掉「8 项 3×3 环表 + 环形轮转 +
	//    固定 6 次循环」，净室第四阶段 W5）。这组源树锚点是"图案与扫描结构真的换了"的**唯一**
	//    机器判据：静止机位下这条搜索整个不被行使（重投影就是本像素、候选 0 恒通过）⟹ 三档
	//    截图逐位相同，输出面对它结构性失明（读数 → git:docs/restir_cleanroom_plan.md §10 的 W5 段；
	//    同一条"图案换了而图看不出来"的教训在 ②a 那组已经记过一次）。
	//    正向半边 = 公式的四个部件逐字在（sqrt 面积分层 / 黄金角推进 / 就近取整 / 条数与半径）。
	CHECK(countAll(temporal, "temporalDiscOffset(") == 2);            // 声明 + 唯一调用点
	CHECK(temporal.find("kTemporalDiscSamples = 5u") != std::string::npos);
	CHECK(temporal.find("kTemporalDiscRadius = 2;") != std::string::npos);
	CHECK(temporal.find("sqrt((float(k) - 0.5) / float(kTemporalDiscSamples))")
		!= std::string::npos);
	CHECK(temporal.find("frac(phase + float(k) * kGoldenTurn)") != std::string::npos);
	CHECK(temporal.find("int2(round(float2(cos(turns * kTwoPi), sin(turns * kTwoPi)) * r))")
		!= std::string::npos);
	// 2π 不许在这里再抄一份字面量（`rtgi_hemi.slang` 那份是实时链角度参数化的唯一出处；
	// 抄一份进来 slang 会报 ambiguous reference，而"同一个数两处写"本来就该红）。
	CHECK(countAll(temporal, "6.283185307179586476925286766559") == 0);
	// 扫描结构：中心 → 圆盘（由近及远）→ 零运动位置；(0,0) 与"圆心已试过"两处去重各就各位；
	// 判据路径只有一个出处（声明 + 中心 / 圆盘 / 零运动三处调用 = 4）。
	CHECK(countAll(temporal, "temporalHistoryCandidate(") == 4);
	CHECK(temporal.find("if (off.x == 0 && off.y == 0)") != std::string::npos);
	CHECK(temporal.find("if (!all(curHalf == reproj.texel))") != std::string::npos);
	CHECK(temporal.find("if (!reproj.depthRefUsable)") != std::string::npos);
	// 反向半边：旧图案与旧扫描形状的任何一种写法回来了就红。
	CHECK(temporal.find("restirGiNeighborOffset(") == std::string::npos);
	CHECK(temporal.find("kTemporalSampleCount") == std::string::npos);
	CHECK(temporal.find("isFallback") == std::string::npos);
	CHECK(temporal.find("firstSample") == std::string::npos);
	CHECK(temporal.find("& 7u") == std::string::npos);          // 8 档起点轮转
	CHECK(countAll(temporal, "int2(-1, ") + countAll(temporal, "int2(1, ")
		+ countAll(temporal, "int2(0, ") == 0);                 // 手写整数偏移表
	// 旧形态里"零运动那条豁免几何判据"的形状（`!isFallback` 短路）；新版所有候选同一条路径。
	CHECK(temporal.find("!isFallback") == std::string::npos);
	// ⑤b 🔴 **年龄上限不吃帧号**（2026-11-13 第四阶段 W6）。旧写法每帧重掷 `0.5..1 倍`，
	//    同一条链的上限逐帧变 ⟹ "该不该丢这条历史"变成每帧一枚与画面无关的硬币，而本 pass
	//    下游只有空间滤波 ⟹ 那枚硬币自己就是一个时域抖动源。改成"档位是像素的属性"之后，
	//    **跨帧稳定性只能靠源树钉住**：镜像用例（「时域年龄上限」那条）没有帧参数，它测不出
	//    "有人又把帧号接回来"。下面三条就是那个洞的补丁（理由与读数 → §10.9）。
	// 正向半边：上限由这个只吃**像素下标**的函数现算（形参只有一个 ⟹ 结构上就没有帧号可吃）。
	CHECK(countAll(temporal, "ageLimitAtPixel") == 2);            // 声明 + 唯一调用点
	CHECK(temporal.find("uint ageLimitAtPixel(int2 hp)") != std::string::npos);
	CHECK(temporal.find("const uint ageLimit = ageLimitAtPixel(px);") != std::string::npos);
	// 反向半边 1：**整个文件**里帧号只准有一个消费者（圆盘图案的相位）。W6 之前是两处
	//（圆盘相位 + age 上限），旧的第二处就在下面这条要否掉的乘法上。
	CHECK(countAll(temporal, "push.frameIndex") == 1);
	// 反向半边 2：`ageLimitAtPixel` 的**函数体**里不许出现帧号/旧哈希流/旧的 float 倍率式。
	// 按大括号配对取函数体（不是"从函数名找到文件尾"）：体外的注释提帧号是允许的、也是必要的。
	{
		const size_t fn = temporal.find("uint ageLimitAtPixel(int2 hp)");
		REQUIRE(fn != std::string::npos);
		const size_t open = temporal.find('{', fn);
		REQUIRE(open != std::string::npos);
		const size_t close = temporal.find("\n}", open);
		REQUIRE(close != std::string::npos);
		const std::string body = temporal.substr(open, close - open);
		CHECK(body.find("frameIndex") == std::string::npos);
		CHECK(body.find("pixelIndex") == std::string::npos);      // 旧的逐像素盐值整条退役
		CHECK(body.find("0.5 + 0.5") == std::string::npos);       // 旧倍率式不许就地复活
	}
	// 反向半边 3：图案的两个部件各只有一个出处（交织 + 位反序被抄第二份 = 两份真相，
	// 而"哪个生效"没人说过 —— 与 ⑤a 那组钉 2π 不重抄是同一条理由）。
	CHECK(countAll(temporal, "mortonInterleave(") == 2);          // 声明 + 唯一调用点
	CHECK(countAll(temporal, "reverseBits(") == 2);
	// 反向半边 4 🔴 **把 shader 钉在镜像所建模的那一式上**。逐点期望钉的是「镜像 vs 常量表」，
	// 它自己看不见 shader：把块级平移改成 0、或把盐值 19/5 换成别的，镜像一条都不红（实测试过：
	// 变异「`shift = 0u`」与「盐值 19→21」当时**全绿**）。下面这组源树锚点才是抓住它们的那条
	// ——镜像的 Morton 轴序 / 平移盐值 / 档位算式必须有逐字对应，缺一处就是两份真相。
	CHECK(temporal.find("mortonInterleave(u.x & mask, u.y & mask, kAgeLimitTileBits)")
		!= std::string::npos);                                    // 轴序：x 偶 y 奇（换轴 = 各向异性）
	CHECK(temporal.find("2u * kAgeLimitTileBits)") != std::string::npos);   // 位反序的宽度 = 2·bits
	CHECK(temporal.find("const uint slots = (mask + 1u) * (mask + 1u);")
		!= std::string::npos);                                    // 槽数 = 边长²
	CHECK(temporal.find("(tile.y * tilesX + tile.x) * 19u + 5u") != std::string::npos);
	CHECK(temporal.find("const uint span = kMaxReservoirAge / 2u;") != std::string::npos);
	CHECK(temporal.find("return span + ((net + shift) & (slots - 1u)) * span / slots;")
		!= std::string::npos);                                    // 档位算式（整数，无浮点）
	// ⑥ Basic 模式**不追样本可见性**（标准默认）：最终可见性由 resolve 对选中的那一条追。
	//    本段出现 `TraceRayInline(` = 退回非标准的 per-sample visibility reuse。
	CHECK(countAll(temporal, "TraceRayInline(") == 0);
	// ⑦ 重投影吃的是与对照臂**同一份** prevViewProj（两条链的时域判据可比的前提）。
	CHECK(temporal.find("readTaaPrevViewProj(") != std::string::npos);
	CHECK(temporal.find("import scene;") != std::string::npos);
	// 反向半边：邻域起点与选中随机数**不许**撞 init 的哈希流（撞流 = 邻域起点与候选方向相关，
	// 症状是"某些像素历史接受率异常高"）。init 用的是 `pixelIndex * push.candidates + k`，
	// temporal 用 `pixelIndex * 3u + ...`，两个乘数不同 ⟹ 这里判 temporal 没写 `push.candidates`
	// （它压根不需要 K，写了就是误抄 init 的序号式）。
	CHECK(temporal.find("push.candidates") == std::string::npos);

	// ── 第 2.5 段：**上一帧 G-buffer** 的接缝（存在理由与实测读数 → temporal 文件头）────────
	//
	// 这一组为什么值得钉：第 2 段那版拿**当前** G-buffer 在重投影像素处当上一帧表面，
	// 静止场景下那两个 3D 点本来就是同一块表面 ⟹ 相似度判据**结构上**永远通过
	// （实测接受率 100%、切机位后也不拒）。那种"接了但等于没接"的形态数值上看不出来
	// （画面照动、不崩、不 VVL 响），只能在源码上钉"读的是历史那两张"。
	// ① 通道契约只准住一份（`restir_gi.slang`），两条 pass 都只准经 pack/unpack 摸它。
	// ⚠ 锚点带 `\n{`：`struct RestirGiSurface` 是新增的 `struct RestirGiSurfaceKey` 的前缀，
	//   不带终止符的话"键结构体"会被数成第二份接收面结构体（假红）。
	CHECK(countAll(gi, "struct RestirGiSurface\n{") == 1);
	CHECK(init.find("RestirGiSurface") != std::string::npos);
	CHECK(temporal.find("RestirGiSurface") != std::string::npos);
	// 反向半边：两条 pass 里**不许**自己写 `.w` 去摸接收面通道（必须走 pack/unpack）。
	CHECK(countAll(init, "SurfacePos].w") + countAll(init, "SurfaceNrm].w")
		+ countAll(init, "SurfaceMat].w") == 0);
	CHECK(countAll(temporal, "SurfPos].w") + countAll(temporal, "SurfNrm].w")
		+ countAll(temporal, "SurfMat].w") == 0);
	// ② 有效性是**三条判据的与**（三条 commit blit 是独立拷贝，换代那一帧可能一张新一张旧）。
	//    写成"或"也能跑、且症状只是"半新半旧的历史被当成有效"—— 所以逐字钉住算式。
	CHECK(gi.find("p.w > 0.0 && n.w > 0.5 && m.w >= 0.0") != std::string::npos);
	// ③ 写者只有 init 一处，且**天空那一支也必须写**（不写 = temporal 读到未初始化 texel，
	//    解出"位置是垃圾、视深是随机大数"的表面，接受率虚高而不报错）。
	CHECK(countAll(init, "restirGiPackSurface0(") == 2);
	CHECK(countAll(init, "restirGiPackSurface1(") == 2);
	CHECK(countAll(init, "restirGiPackSurface2(") == 2);
	CHECK(init.find("restirGiEmptySurface()") != std::string::npos);
	// 视深存 **view-space z（= clip.w）**，与 `prevViewProj * P` 的 `.w` 同测度。
	// `sceneViewDepth` 的唯一实现 = `scene.slang`（规格 §2.3 的线性视深口径）。
	CHECK(init.find("sceneViewDepth(P)") != std::string::npos);
	// 反向半边：init 里**不许**把深度缓冲值当视深写进 `.w`（NDC 非线性量，两帧不可比）。
	CHECK(init.find("restirGiPackSurface0(d") == std::string::npos);
	// 反向半边：也不许退回径向距离 `length(P - eye)`（那不是规格 §3.2 的 depthThreshold 测度）。
	CHECK(init.find("length(P - readSceneEyePos())") == std::string::npos);
	// ④ 🔴 本段的全部意义：temporal 在**重投影像素处**读的是**历史**，不是当前 G-buffer。
	CHECK(temporal.find("historySurfaceAt(") != std::string::npos);
	CHECK(temporal.find("restirGiUnpackSurface(") != std::string::npos);
	CHECK(countAll(temporal, "restirGiUnpackSurface(") == 1);
	// 三张图一起进 unpack（少传一张 = 材质被判成"无表面"或读到未定义的哨兵）。
	CHECK(temporal.find("g_histSurfMat.Load(") != std::string::npos);
	// 反向半边（这条是判据 ④ 的另一半，缺了就是"两种都接、读哪个由描述符顺序决定"）：
	// 当前表面的读取函数**只准用一次**（当前像素自己），用在邻域上就是第 2 段那个恒真判据。
	CHECK(countAll(temporal, "currentSurfaceAt(") == 2);  // 声明 + 唯一调用点
	CHECK(temporal.find("surfaceAtHalfPixel(") == std::string::npos);
	// ⑤ 三张历史图各自一条绑定（漏一条 = 另一条通道读的是没映射的槽）。
	CHECK(countAll(temporal, "g_histSurfPos") == 2);  // 声明 + Load
	CHECK(countAll(temporal, "g_histSurfNrm") == 2);
	CHECK(countAll(temporal, "g_histSurfMat.Load(") == 1);
	CHECK(countAll(temporal, "g_histSurfMat2") == 2);
	// ⑥ 材质相似判据必须在 temporal 的邻居/fallback 循环里（规格 §3.2 的 temporal 在 normal/depth
	//    之外还比材质）。判函数名在不在 + 两侧吃的是**接收面结构体**的 material。
	CHECK(temporal.find("restirGiSameMaterial(curKey, histKey)")
		!= std::string::npos);
	// ⑦ basic bias correction 的 `temporalP` 吃**历史接收面**的材质与视向（2026-11-12 补上
	//    “没有上一帧材质 G-buffer”这条已知偏离）。视线必须从历史点算，不能复用当前面的
	//    `viewDir`；材质必须传 `hist.material`，不能传当前那份。
	//    这两个判据写的是**源码文本**（不是注释），反向半边同时钉住旧写法不再出现。
	// 债-211：历史点住上一帧渲染空间 ⟹ 先过 prevSceneToScene 搬回本帧再算视线 / 进 RT；
	// 旧形态直接拿上一帧点当本帧点（`readSceneEyePos() - hist.pos` / `sceneToRtSpace(hist.pos)`）
	// 在跳点帧差一个 ΔO，反向锚钉它不许回来。
	CHECK(temporal.find("const float3 histScenePos = prevSceneToScene(hist.pos);") != std::string::npos);
	CHECK(temporal.find("const float3 histViewDir = normalize(readSceneEyePos() - histScenePos);")
		!= std::string::npos);
	CHECK(temporal.find("sceneToRtSpace(histScenePos), hist.nrm, histViewDir,") != std::string::npos);
	CHECK(temporal.find("normalize(readSceneEyePos() - hist.pos)") == std::string::npos);
	CHECK(temporal.find("sceneToRtSpace(hist.pos)") == std::string::npos);
	CHECK(temporal.find("hist.nrm, histViewDir, hist.material)") == std::string::npos);
	CHECK(temporal.find("hist.nrm, viewDir, material)") == std::string::npos);
	// 债-211 Jacobian 侧同一件：历史接收面先 prevSceneToScene 再 sceneToRtSpace；
	// 旧形态 `sceneToRtSpace(hc.surface.pos)`（上一帧点吃当前 shift）不许回来。
	CHECK(temporal.find("const float3 prevReceiverPos = prevSceneToScene(hc.surface.pos);")
		!= std::string::npos);
	CHECK(temporal.find("sceneToRtSpace(prevReceiverPos), hc.r.hit.point, hc.r.hit.facing);")
		!= std::string::npos);
	CHECK(temporal.find("sceneToRtSpace(hc.surface.pos)") == std::string::npos);

	// ── 第 3 段：**同帧空间重采样**的算式必须逐字在那份文件里 ──────────────────────────────
	// 与第 2 段同一条理由：数值判据在"静态 + 邻居半径 1"下对"少做一步"不敏感（邻居与本像素
	// 几乎同面 ⟹ J≈1、pr≈1，少乘谁都是 1），而"少做一步"的现场是"画面只是糊了一点"。
	// 所以"两步都做了"只能在源码上逐字钉住。
	// ① Jacobian 的两件（算 + 判）都在。⚠ B′ 之前这里还判第三件 `r.radiance * (qNew / qOld)`，
	// 现在判它**不在**（radiance 是裸 L，spatial 一个字都不该改它），另一半由
	// "target 在哪个面上求值"承担（见上面 B′ 那组的 ②）。
	CHECK(spatial.find("restirGiJacobian(") != std::string::npos);
	CHECK(spatial.find("restirGiKeepJacobian(") != std::string::npos);
	CHECK(spatial.find("r.est.weight *= j.value") != std::string::npos);
	// 🔴 同 temporal：邻居那条也只吃合成后的 `.value`（两条失配轴不进 pass 侧）。
	CHECK(countAll(spatial, "j.dist") == 0);
	CHECK(countAll(spatial, "j.cos") == 0);
	CHECK(countAll(spatial, "r.est.incidence * (") == 0);
	CHECK(countAll(spatial, "stream.acc.est.incidence * (") == 0);
	// 赋值形态也判（`r.radiance = ...` 是旧 `f_new` 那一步的形状；读它做 target 是合法的）。
	CHECK(spatial.find("r.est.incidence =") == std::string::npos);
	CHECK(spatial.find("stream.acc.est.incidence =") == std::string::npos);
	CHECK(spatial.find("r.est.weight *= j") != std::string::npos);
	// 🔴 换算必须**只**动 weightSum（J），不动 radiance。判"weightSum *= 恰一次"是为了
	// 不让有人把 J 同时乘在两处（那是重复修正，第 2 段那条"只做一半"的反向用例的反面）。
	CHECK(countAll(spatial, "est.weight *=") == 1);
	// ② 表面匹配走**共享** helper，且阈值与 temporal **同值**（两条 pass 的接受率
	//    要可比；自己再写一份松紧 = 第二个判据，而 A/B 差里会混进"判据不同"这一项）。
	//    ⚠ 两条链的**图案**各自独立、共用的只有判据：spatial = 规格 §2.7 的 8192 项圆盘表
	//    （运行期半径、向零截断、反射夹回，见下面 ②a）；temporal = 入口单元里那个 by-distance
	//    圆盘小函数（固定半径 2 个半分辨率纹素、就近取整、由近及远，见上面 ⑤a）。图案不必共用
	//    的理由：时域问的是"重投影量化残差"（1~2 格），同帧空间问的是"另一块同材质的面"（32 格）。
	CHECK(spatial.find("restirGiSameReceiverSurface(") != std::string::npos);
	CHECK(gi.find("restirGiWithinRelativeTolerance(") != std::string::npos);
	CHECK(temporal.find("expectedPrevViewDepth") != std::string::npos);
	CHECK(spatial.find("cur.viewDepth, ns.viewDepth") != std::string::npos);
	// 两段都已对齐规格 §5.2 的默认档：0.6 / 0.1，且 depth 项是线性视深（不是旧的 0.9 / 0.02 实验档）。
	CHECK(spatial.find("static const float kNormalThreshold = 0.6;") != std::string::npos);
	CHECK(spatial.find("static const float kDepthThreshold = 0.1;") != std::string::npos);
	CHECK(temporal.find("static const float kNormalThreshold = 0.6;") != std::string::npos);
	CHECK(temporal.find("static const float kDepthThreshold = 0.1;") != std::string::npos);
	// 反向半边：旧的实验档不许回来（0.9 / 0.02 是接标准图案前的邻居图案口径）。
	CHECK(spatial.find("kNormalThreshold = 0.9;") == std::string::npos);
	CHECK(spatial.find("kRelSurfaceTol") == std::string::npos);
	CHECK(temporal.find("kRelSurfaceTol") == std::string::npos);
	// ②a 🔴 **邻居的半径来源 = 规格 §2.7 的低差异圆盘表**（2026-11-10 换掉旧的固定 3×3 / 半径 1）。
	//    这组源树断言是"图案真的换了"的唯一机器判据 —— 半径/样本数是运行期值，静态机位下
	//    旧图案配 8/1 也能出一张"看着对"的画面，输出面测不出区别（糊了一点而已）。
	//    ⚠ 2026-11-13 W7 起这张表**只**当半径序列用（方向改由扇区给，见下面 ②a′）；
	//      掩码 / 契约类型 / 反射夹回这些既有口径一字未动，所以这组断言也不动。
	CHECK(spatial.find("g_neighborOffsets") != std::string::npos);
	CHECK(spatial.find("& kNeighborOffsetMask") != std::string::npos);
	CHECK(spatial.find("push.neighborRadius") != std::string::npos);
	CHECK(spatial.find("push.neighborCount") != std::string::npos);
	// 两枚参数**只准**从 push 来：shader 里再写一份默认值 = 第二份真相（配置写 2、shader 里
	// 还是 8，谁生效没人说过）。逐字同 temporal 那条 `kMaxHistoryLength` 的反向半边。
	CHECK(spatial.find("kSpatialSampleCount") == std::string::npos);
	CHECK(spatial.find("kSpatialRadius") == std::string::npos);
	// 旧的固定 3×3 图案：调用点与**表本体**都必须消失（W5 之后连 temporal 都不用它了，
	// 所以 `restir_gi.slang` 里那份 8 项表也整段删除 —— 留着就是一份"看着像真相源"的死代码）。
	CHECK(spatial.find("restirGiNeighborOffset(") == std::string::npos);
	CHECK(gi.find("restirGiNeighborOffset") == std::string::npos);
	CHECK(gi.find("int2(-1, 1), int2(1, -1)") == std::string::npos);
	// 越界从"跳过"改成"折回"（规格 §3.3 的 `ReflectClamp`）。判"折回那条表达式在"
	// 而不是判"没有 continue"：`surfaceAt` 的边界判据还在（它是折回一次仍出界时的兜底），
	// 所以"跳过"这个词今天仍然出现在文件里，只有 `return nb.x >= 0 &&` 那个旧签名会消失。
	// 🔴 2026-11-14 起这条算术只有一个形状：一条辅助函数（怎么折）+ 一条表达式（吃哪两枚
	//   extent）。旧的四个 `if` 是反向判据（下面三条），它与 DI 链那份**逐字同形**这件事由
	//   「DI 源树契约」里那条跨文件对账负责（本用例只读 GI 这一份，读不到 DI 的）。
	CHECK(spatial.find("int mirrorIntoExtent(int v, int extent)") != std::string::npos);
	CHECK(spatial.find("v = abs(v);") != std::string::npos);
	CHECK(spatial.find("return (v < extent) ? v : (2 * extent - 1 - v);") != std::string::npos);
	CHECK(countAll(spatial, "mirrorIntoExtent(") == 3);  // 1 定义 + x/y 各一次
	CHECK(spatial.find("mirrorIntoExtent(nb.x, int(push.halfW))") != std::string::npos);
	CHECK(spatial.find("mirrorIntoExtent(nb.y, int(push.halfH))") != std::string::npos);
	CHECK(spatial.find("return clampNeighborToView(nb);") != std::string::npos);
	// 反向：四个 `if` 那一串算术不许回来（两条链同一条理由：形状只该有一套）。
	CHECK(spatial.find("if (nb.x < 0)") == std::string::npos);
	CHECK(spatial.find("2 * w - nb.x") == std::string::npos);
	CHECK(spatial.find("2 * h - nb.y") == std::string::npos);
	// 🔴 两份 mask 声明（shader 的 `kNeighborOffsetMask` 与 C++ 的 `kRestirNeighborOffsetMask`）
	// 各与字面量比一次。这里判 shader 那一份，C++ 那一份在下面的偏移表用例里判。
	CHECK(spatial.find("kNeighborOffsetMask = 8191u") != std::string::npos);
	// ②a′ 🔴 **邻居怎么挑 = 扇区分层**（2026-11-13 第四阶段 W7；规格 §2.7 给半径、§3.3 给方向）。
	//     与 ②a 完全同一条理由：这条改动**不碰任何判据**，静态截图上只是"糊的方式不同"，
	//     输出面测不出来 ⟹ "规则真的换了"只能由这组断言钉；"换完的规则真有那条硬性质"
	//     由「spatial 邻居选取」那条镜像用例负责（两边射程不同，缺一边都是半条判据）。
	// 批次只建**一次**：它就是"第二轮重访同一批"的记账本体（文件头「记账」那一整段）。
	CHECK(countAll(spatial, "const SpatialBatch batch = makeSpatialBatch(salt);") == 1);
	CHECK(countAll(spatial, "makeSpatialBatch(") == 2);           // 定义 + 唯一调用点
	CHECK(countAll(spatial, "neighborPixel(px, batch, i)") == 2);  // 第一步 / 第三步各一次
	// 帧号只准进 `salt` 那一路（起点 / 扇区相位 / 逐邻居抖动 / 选中随机数全从它派生）。
	// 逐字同 temporal 的 ⑤b：帧号散进别处 = 同一批邻居跨帧漂，本仓的逐位确定性当场失效。
	CHECK(countAll(spatial, "push.frameIndex") == 1);
	// 方向那一侧的三件部件：扇区序号 = 循环下标、抖窗宽度 = `kNeighborSectorJitter`、
	// 整体旋转 = `batch.phase`；`frac` 全文件只准出现在那一处（多一处 = 有人又转了一次）。
	CHECK(countAll(spatial, "frac(") == 1);
	CHECK(countAll(spatial, "kNeighborSectorJitter") == 3);   // 1 声明 + 2 用（窗起点 / 窗宽度）
	CHECK(spatial.find("/ float(push.neighborCount)") != std::string::npos);
	CHECK(spatial.find("length(float2(item.offsetX, item.offsetY))") != std::string::npos);
	// 🔴 反向半边一：**表自己的极角**一次都不许吃。它是"连续取 N 项"那条旧规则唯一的方向来源，
	//    加回扇区上 = 两个随机方向相加 ⟹ 分层被**静默**抵消（画面照动、不报错、VVL 照静默）。
	CHECK(spatial.find("atan2(") == std::string::npos);
	// 🔴 反向半边二：旧口径的两种写法都不许回来（表项二维值直接当偏移 / 起点做局部量）。
	CHECK(spatial.find("int2(float2(off.offsetX, off.offsetY) * push.neighborRadius)")
		== std::string::npos);
	CHECK(spatial.find("neighborPixel(px, startIdx, i)") == std::string::npos);
	// 🔴 记账的第二半：**第三步那一段里没有任何新哈希、也没有第二次扇区计算**。
	// "重算一遍碰运气"的可表示形态就是这里多一条 `hashU` —— 那条一出现，两轮就可能读到
	// 不同的一批邻居，而 `piSum` 照加、画面照动、不报错（正是位掩码当年挡的那类失效）。
	{
		const std::string needle = "for (uint i = 0u; i < push.neighborCount; ++i)";
		const size_t first = spatial.find(needle);
		const size_t second = spatial.find(needle, first + needle.size());
		const size_t close = spatial.find("stream.Close(", second);
		REQUIRE(first != std::string::npos);
		REQUIRE(second != std::string::npos);   // 两轮各一条循环
		REQUIRE(close != std::string::npos);
		const std::string secondLoop = spatial.substr(second, close - second);
		CHECK(countAll(secondLoop, "hashU(") == 0);
		CHECK(countAll(secondLoop, "u01(") == 0);
		CHECK(countAll(secondLoop, "frac(") == 0);
		CHECK(countAll(secondLoop, "g_neighborOffsets") == 0);
		CHECK(countAll(secondLoop, "neighborPixel(px, batch, i)") == 1);  // 复用同一个 batch
	}
	// 「邻居 = 本像素」的守卫：截断（13/8192 项半径 < 1/32）或反射夹回都可能让 nb 指回自己
	// ⟹ 同一条 reservoir 被 `Combine` 两次（`M` 双计、有偏）。默认档实测这类邻居占 0.317%
	// 的批（N=2）/ 1.270%（N=8），所以这条不是装饰（镜像用例里钉住"它有活干"）。
	CHECK(spatial.find("if (all(nb == px))") != std::string::npos);
	// ②b 材质相似（**规格 §2.8 的三条判据**）：完整 `RestirGiMaterial`
	//    （roughness + specularF0 + albedo 亮度），不再有 albedo 逐通道 0.1 那条近似。
	//    白墙/门板在法向/深度上可能都"像同一个面"，没有这条会把跨材质样本搬过来。
	CHECK(spatial.find("g_albedo") != std::string::npos);
	CHECK(spatial.find("restirGiSameMaterial(curKey, nbKey)")
		!= std::string::npos);
	// 反向半边：旧近似不许回来。
	CHECK(countAll(spatial, "kAlbedoThreshold") == 0);
	CHECK(spatial.find("abs(cur.albedo - ns.albedo)") == std::string::npos);
	// ②c 判据本体住在 `restir_gi.slang`（唯一实现），三个阈值具名且出处 = 规格 §2.8 / §5.2。
	//    `restirGiSpecularF0` 同时被 BRDF 与判据调用 ⟹ "选择用的 F0"与"着色用的 F0"只有一份换算。
	CHECK(gi.find("bool restirGiSameMaterial(MaterialCompatibility a") != std::string::npos);
	CHECK(gi.find("restirGiMaterialCompatibilityOf(") != std::string::npos);
	CHECK(gi.find("import material_transport;") != std::string::npos);
	// ③ Basic 模式**不追样本可见性**（与 temporal 同一条标准默认）：最终可见性由 resolve
	//    对选中的那一条追。spatial 里出现 `TraceRayInline(` = 非标准的 per-sample visibility。
	CHECK(countAll(spatial, "TraceRayInline(") == 0);
	CHECK(spatial.find("restirGiSampleRay(") == std::string::npos);
	// ④ basic bias correction 的三件都在（`pi` / `piSum` / 那条 finalize），且**第二轮**必须
	//    照第一轮缓存的位掩码跳过 —— 两轮各自重算判据 ⟹ 表面匹配/有效性在第二轮可能给出
	//    不同答案，于是 `piSum` 把没合并进来的邻居的 M 也加进分母（归一化偏小、整体偏亮）。
	CHECK(spatial.find("cached |= 1u << i") != std::string::npos);
	CHECK(spatial.find("(cached & (1u << i)) == 0u") != std::string::npos);
	CHECK(spatial.find("stream.Close(") != std::string::npos);
	// ⑤ 🔴 本段**没有跨帧状态**：不读历史、不重投影、元数据用透传那条。
	//   这三条反向断言是"spatial 结构上不可能产生运动瞬态"这条论证的源码侧根据。
	CHECK(spatial.find("readTaaPrevViewProj(") == std::string::npos);
	CHECK(spatial.find("g_hist") == std::string::npos);
	CHECK(spatial.find("restirGiPackMeta(") == std::string::npos);  // 会再折一次亮度，见第 2 段那条
	CHECK(spatial.find("restirGiRetainMeta(") != std::string::npos);
	// ⑥ 天空样本走存储方向这件事**只准住一份**（在 gi 的共享 helper 里），两条 pass 都不许
	//    自己写 `restirGiSkyDir(` 去拼射线 —— 两份拷贝对同一条样本给出相反可见性，
	//    是"画面照动、不崩、不 VVL 响"的那一类静默错。
	CHECK(countAll(temporal, "restirGiSkyDir(") == 0);
	CHECK(countAll(spatial, "restirGiSkyDir(") == 0);
	// gi 侧的调用点今天有两处（`restirGiSamplePdf` 的方向 + `restirGiSampleRay` 的方向），
	// 所以这里判 ≥1 而不是 ==1：要钉的是"**只在 gi 里**"（两条 pass 各 0），不是次数。
	// 写成 ==1 会在有人给第三处（比如 final visibility）加一个合法调用点时红一条没含义的错。
	CHECK(countAll(gi, "restirGiSkyDir(storedNormal)") >= 1);
}

// ── 第 3 段：**节点体吃的是哪四张图**（源树契约，不跑 GPU 就红）─────────────────────────────
//
// ## 这条用例存在的全部理由 = 我今天真实踩到的那个坑
//
// 一条 compute pass 的「读哪张图」由**两条独立的路**决定：图侧的输入边（决定 barrier 与
// 布局）与节点体的描述符映射表（决定描述符**实际指向**哪张图）。它们之间没有任何编译期
// 或运行期对账。只改图侧的现场（实测，2026-11-09）：
//   · spatial 每帧照跑（profiler 里 mean 4.70 ms，比 init 还贵）；
//   · VVL errors=0 warnings=0、图编译零报错、出厂锚照旧；
//   · 而交付面与"根本没有 spatial" **逐位相同**（sha256 前缀一字不差）。
// 症状是"没有症状"，这正是本项目反复要抓的「看起来已完工的半吊子」最贵的形态：
// 图侧的输入边断言（`test_render_graph.cppm` 判据 ⑤/⑧）**全绿**，因为它判的是声明面。
//
// ⟹ 反向半边同样重要：spatial 的节点体若接回 init 的四张，本臂（M=0，temporal 透传）
//   下逐位相同 ⟹ 画面也看不出来。两条一起钉，"接错一批"这件事才有机器判据。
TEST_CASE("restir 节点体的输入名单：resolve 吃 spatial、spatial 吃 temporal（图边之外的第二条路）") {
	// `KDX_SHADER_SRC_DIR` = <root>/kdx/shaders，其父目录就是 C++ 源树（先例 =
	// test_rtgi_bake.cppm 拿它读 env_sh.cppm）。读不到文件时 bodyOf 返回空串，
	// 下面第一条 CHECK_MESSAGE 会红——不会假绿。
	// 走 readRepoFile（内部 repoPath 会在字面路径失效时按基名在 kdx/ 下递归唯一命中）——
	// 原先是 readShader("../…")：从 shaders/ 往外跳一级拼路径，分层目录搬迁后必拼空。
	const std::string impl = stripComments(
		readRepoFile("kdx/rtgi_restir_impl.cppm"));
	CHECK_MESSAGE(impl.find("RtgiRestirResolve::RtgiRestirResolve") != std::string::npos,
		"读不到 rtgi_restir_impl.cppm（路径宏漂了？）");

	// 取一个类的定义体：从 `Head` 起，到下一个 `Head`（同类另一个函数）或文件尾。
	// 按**类名**切而不是按大括号配平：本文件里四个类的 ctor/record 交替排列，
	// 而我要判的是"这个类的 ctor 里出现了哪个名单"，跨类污染必须为零。
	const auto bodyOf = [&](std::string_view head) {
		const size_t b = impl.find(head);
		if (b == std::string::npos)
			return std::string{};
		size_t e = impl.size();
		for (std::string_view other : {"RtgiRestirInit::", "RtgiRestirResolve::",
		         "RtgiRestirTemporal::", "RtgiRestirSpatial::"}) {
			if (other == head.substr(0, other.size()))
				continue;
			const size_t n = impl.find(other, b + head.size());
			if (n != std::string::npos && n < e)
				e = n;
		}
		return impl.substr(b, e - b);
	};

	// ── resolve：四张输入名**只准**来自 `restirResolveImageNames(spatial)` ──
	// 第 4 刀把这条判据从"必须出现 kRestirSpatialImageNames"改成"必须调那个函数、且两个
	// 名单字面量都不许直接出现"。理由：门 `rtgi.restir_spatial` 关时读 spatial 四张**也是错的**
	// （那四张附件根本不在图里），所以"写死 spatial 名单"从来不是正确性，只是恰好对上了一档。
	// 现在只有一条路能过：吃名单函数。而图侧的输入边吃同一个函数 ⟹ 两边不可能再分叉。
	const std::string resolveBody = bodyOf("RtgiRestirResolve::RtgiRestirResolve");
	CHECK_MESSAGE(!resolveBody.empty(), "切不到 RtgiRestirResolve 的构造体");
	CHECK(resolveBody.find("restirResolveImageNames(spatial)") != std::string::npos);
	CHECK(resolveBody.find("kRestirSpatialImageNames") == std::string::npos);
	CHECK(resolveBody.find("kRestirTemporalImageNames") == std::string::npos);
	CHECK(resolveBody.find("kRestirInitImageNames") != std::string::npos);
	// 🔴 反向半边的另一半：映射表里那四条 reservoir 必须取自**同一个局部量**（ensure 的返回）。
	// 只判"函数被调了一次"的话，"ensure 了名单却把槽给了旧局部量"这种半改也能过。
	CHECK(resolveBody.find("ensureRestirSampled<4>(rtCache, renderExtent,\n\t\trestirResolveImageNames(spatial))")
		!= std::string::npos);
	for (std::string_view slot : {"g_reservoir0", "g_reservoir1", "g_reservoir2", "g_variance"}) {
		const auto hit = resolveBody.find(std::string{slot});
		REQUIRE(hit != std::string::npos);
		CHECK(resolveBody.substr(hit, 70).find("resolveSampled[") != std::string::npos);
	}

	// ── 第 5 刀：A 格 → push 的映射**只准有一个函数**，两个节点体都不许自己读 cell ──
	// 这条守的是划分契约本身：`restir_init` 少算 A 格（换绑 B-only 表）与 resolve 补回 A 格
	// 必须是**同一次判定**、**同一格**。两边各写一份 `cell.direction → sunDirX` 那样的映射，
	// "哪一格 / radiance 要不要预乘 Ω / enabled 取哪个 bool" 就有两份实现，
	// 而它们不一致时的症状是整体偏亮/偏暗一个与内容成比例的常数（画面照动、VVL 照静默）。
	CHECK(resolveBody.find("skyNeeSunPayload(") != std::string::npos);
	for (std::string_view field : {"cell.direction", "cell.radiance", "cell.solidAngle",
	         "skyNee.cell"}) {
		INFO("field=" << field);
		CHECK(resolveBody.find(std::string{field}) == std::string::npos);
	}
	// 🔴 判据来源单一：resolve 与 init 都只读 `slots.skyNee`（烘焙启动期算好的那一个 struct），
	// 谁都不读配置、谁都不重算划分。init 那侧的形态是"按 enabled 换绑两张天空表"。
	const std::string initBody = bodyOf("RtgiRestirInit::RtgiRestirInit");
	CHECK_MESSAGE(!initBody.empty(), "切不到 RtgiRestirInit 的构造体");
	CHECK(initBody.find("slots.skyNee.enabled") != std::string::npos);
	CHECK(initBody.find("slots.skyCellsNoSun") != std::string::npos);
	CHECK(initBody.find("slots.skyCells") != std::string::npos);  // 反向：门关仍绑原表
	// 反向半边：节点体里出现第二个判定点（读配置 / 重算 selectDominantSkyCell）= 两处可以
	// 各自判得不一样，那正是"init 少算了 A 而 resolve 没补回"的漏计形态。
	for (const std::string& body : {resolveBody, initBody}) {
		CHECK(body.find("rtgiSkyNee") == std::string::npos);
		CHECK(body.find("selectDominantSkyCell") == std::string::npos);
	}

	// ── 名单函数本体：三元只此一处，两个名单各在一侧（写反了 = 两档门同时错）──
	// 走 readRepoFile 而不是 readShader("../…")：后者从 shaders/ 目录往外跳一级拼路径，
	// 2026-11-12 分层目录搬迁后 render_graph.cppm 住 kdx/scene/ ⟹ 拼空、判据静默降级。
	const std::string graph = stripComments(readRenderGraphSource());
	CHECK_MESSAGE(!graph.empty(), "读不到 render_graph 接口面（主接口 + :model）");
	CHECK(graph.find("return spatial ? kRestirSpatialImageNames : kRestirTemporalImageNames;")
		!= std::string::npos);

	// ── spatial：吃 temporal 四张（不是 init），输出写 spatial 四张 ──
	const std::string spatialBody = bodyOf("RtgiRestirSpatial::RtgiRestirSpatial");
	CHECK_MESSAGE(!spatialBody.empty(), "切不到 RtgiRestirSpatial 的构造体");
	CHECK(spatialBody.find("kRestirTemporalImageNames") != std::string::npos);
	CHECK(spatialBody.find("kRestirInitImageNames") == std::string::npos);
	CHECK(spatialBody.find("kRestirSpatialImageNames") != std::string::npos);
	// 🔴 本段**没有跨帧状态**这条主张在节点体侧的落点：不许领任何 hist 槽。
	CHECK(spatialBody.find("kRestirHistImageNames") == std::string::npos);
	CHECK(spatialBody.find("kRestirSurfaceHistImageNames") == std::string::npos);
	CHECK(spatialBody.find("ensureRtgiHistoryTarget") == std::string::npos);

	// ── temporal（对照）：吃 init 四张 + hist 四张，输出写 temporal 四张 ──
	// 这条是**阳性锚点**：上面那些 `== npos` 的反向断言，如果切体切错了/文件读空了，
	// 会全部"通过"。这里判一条必须为真的正向，把切体本身钉住。
	const std::string temporalBody = bodyOf("RtgiRestirTemporal::RtgiRestirTemporal");
	CHECK(temporalBody.find("kRestirInitImageNames") != std::string::npos);
	CHECK(temporalBody.find("kRestirHistImageNames") != std::string::npos);
	CHECK(temporalBody.find("kRestirSpatialImageNames") == std::string::npos);
}


TEST_CASE("默认档对账：出厂即「带时域 + 带天空 NEE」") {
	// ── 本用例钉的是**默认值**，不是机制（机制的判据在别处：窗长进 push → 布局用例；
	//    NEE 的划分契约 → 源树契约用例）。为什么值得单独钉：第 6 刀把 0 改成 20、把划分
	//    启点放宽成 `sky_nee || restir` 之后，`just test` **一条都没红**（实测）⟹ 这两件事
	//    此前没有判据，谁都能静默改回去，而症状只是"画面噪一点/暗 5%"。2026-11-09 对齐
	//    规格 §5.2 的 temporal 组，窗长默认又改成 8；本用例继续钉 lua 与 C++ 两份默认值一致。
	const std::string lua = readRepoFile("configs/runtime.lua");
	CHECK_MESSAGE(!lua.empty(), "读不到 configs/runtime.lua（KDX_MODULE_SRC_DIR 漂了？）");

	// ① 出厂 lua 的键。2026-11-19 用户拍板：ReSTIR 的去噪尾（denoise_shape /
	// denoise_split_tail）转出厂默认；`restir` / `sky_nee` 两键已随 2026-12-08 legacy 生产段退役删除。
	// `restir_spatial` 仍 false（它是另一条空间复用臂，不在这次转默认的范围内）。
	CHECK(luaValue(lua, "restir_history") == "8");
	CHECK(luaValue(lua, "restir_spatial") == "false");
	CHECK(luaValue(lua, "denoise_shape") == "true");
	CHECK(luaValue(lua, "denoise_split_tail") == "true");
	// 沸腾过滤已删除（2026-11-13）：这两个键**不在**出厂 lua 里，也不在键表里。
	// 🔴 这条钉的是"删除真的落到了配置面"，不是"数值改了个值"——`luaValue` 只读非注释行，
	// 所以注释里提到旧键不算数（`test_scene_config.cppm` 另有一条读得出/读不出的可执行判据）。
	CHECK(luaValue(lua, "boiling_filter").empty());
	CHECK(luaValue(lua, "boiling_filter_strength").empty());

	// ② 🔴 lua 与 C++ 成员默认值必须**相等**。两份副本本来就在（键缺失时吃成员值），
	// 而"哪个生效"没人说过 ⟹ 唯一不骗人的做法是钉住它们一致。改一处忘另一处 = 红。
	const RuntimeConfig def{};
	CHECK(def.rtgiRestirHistory == 8u);
	CHECK(std::to_string(def.rtgiRestirHistory) == luaValue(lua, "restir_history"));
	CHECK(def.rtgiRestirSpatial == false);
	CHECK(def.rtgiDenoiseShape == true);
	CHECK(def.rtgiDenoiseSplitTail == true);
	// ReSTIR DI Stage 2 门（`rtgi.di`）：出厂 false；本刀只控制独立灯 buffer，无 shader 消费者。
	CHECK(def.rtgiDi == false);
	CHECK(luaValue(lua, "di") == "false");
	// 沸腾过滤的两枚成员默认值已删除（2026-11-13）：源树层判据在上一条 TEST_CASE 的 ④
	// （`rtgiBoilingFilter` 不许出现在 `runtime_config.cppm`）；这里只剩"默认档里也没有 41"
	// 这一条——它的价值是不让"把 41 换个字段名藏起来"糊过去。
	CHECK(10.0f / 0.2f - 9.0f == 41.0f);  // 闭式自检：这个数确实只能从 boiling 那档算出来
	// 合法域（判点在 `RtgiRestirTemporal` 构造期，那个常量住在 impl 分区里测试拿不到，
	// 所以这里钉的是"默认值必须落在已实测过的那一档上界"，与那条 throw 的 20 同值）。
	CHECK(def.rtgiRestirHistory <= 20u);

	// ③ 机制的**正向锚点**：划分启点 = 动态 GI 门（ReSTIR 是唯一生产段，划分是它的正确性项）。
	// 方案 A 拆分：网格烘焙输入快照（含 `.skyNee` 启点）已搬到 main_rtgi_grid_bake.cppm。
	const std::string gridBake = stripComments(readRepoFile("kdx/app/render_features/main_rtgi_grid_bake.cppm"));
	CHECK_MESSAGE(gridBake.find(".skyNee = runtime.rtgiRealtime,")
		!= std::string::npos, "划分启点不再是 rtgi.realtime（ReSTIR 的天空亮格 NEE 会静默失效）");
	CHECK(gridBake.find(".skyNee = runtime.rtgiSkyNee") == std::string::npos);

	// ④ 门的所有权在特性层：`builtinIntent` 把配置折成正交特性，`planRtgiTrace` 从 plan
	//   输入读门并发显式 ops（T1 起不再喂旧装饰器）；main_graph 不直接调装饰器。
	// 🔴 读**两份**：P2 图形侧把 `builtinIntent` 与节点参数 schema 从 :catalog 拆到
	//   :catalog_config（`render_graph_features_catalog_config.cppm`，拆的理由见该文件头）。
	//   只读 :catalog = 下面「必须含 feature(...)」三条恒红或恒真，取决于查哪一侧。
	const std::string catalogSrc = stripComments(
		readRepoFile("kdx/render_graph_features_catalog.cppm")
		+ "\n// ── 上 = catalog 数据面｜下 = catalog_config 配置映射 ──\n"
		+ readRepoFile("kdx/render_graph_features_catalog_config.cppm"));
	const std::string planSrc = stripComments(
		readRepoFile("kdx/render_graph_feature_compiler_plans_rtgi.cppm"));
	// T2（2026-12-09）：旧桥与形状源已删；生产 plan 必须发显式 op，且源码里不得再出现装饰器调用
	// （这两条反向判据留作防回潮：名字再出现 = 有人把第二入口抄回来了）。
	CHECK(planSrc.find("decorateRtgiTracePass(") == std::string::npos);
	CHECK(planSrc.find("appendRtgiPassOps(") != std::string::npos);
	const std::string graph = stripComments(readRepoFile("kdx/main_graph.cppm"));
	CHECK(graph.find("decorateRtgiTracePass(") == std::string::npos);

	// ⑤ 去噪尾（门 `rtgi.denoise_shape`）接进图之后的**三处接线**必须同时在：本门的验收判据是
	// "不接滤波时逐位不变"，而那条锚只有在**蕴含判点 + 图侧折点 + 装配侧折点**三处都成立时
	// 才不是在判一条没人跑的路径。
	//   · 蕴含判点缺席 ⟹ "配了 denoise_shape 而 realtime 关"静默什么都不发生（本仓登记的假绿形态）；
	//   · 装配侧折点缺席 ⟹ 图里有 pass 而注册表空 = 执行器构造期 throw。
	// S3c：蕴含判点住在目录的 `requiresFeatures`，由 `computeFeatureActivation` 裁决。
	CHECK(catalogSrc.find(".id = \"rtgi.denoise_shape\",\n\t\t.switchCost = RgSwitchCost::graph, "
		".requiresFeatures = {\"gi.realtime\"}") != std::string::npos);
	CHECK(catalogSrc.find("feature(\"rtgi.restir_spatial\", runtime.rtgiRestirSpatial);")
		!= std::string::npos);
	CHECK(catalogSrc.find("feature(\"rtgi.denoise_shape\", runtime.rtgiDenoiseShape);")
		!= std::string::npos);
	CHECK(catalogSrc.find("feature(\"rtgi.denoise_split_tail\", runtime.rtgiDenoiseSplitTail);")
		!= std::string::npos);
	const std::string deco = stripComments(readRepoFile("kdx/scene/render_graph/render_graph_feature_compiler_plans_rtgi_passes.cppm"));
	// T2：旧 `const bool denoiseTail = denoiseShape;` 随形状源删除；新形状里同一个折点 = 这张表选哪一档尾。
	CHECK(deco.find("rtgiDenoiseTailNames(denoiseShape)") != std::string::npos);
	const std::string gi = stripComments(readRepoFile("kdx/app/render_features/main_gi.cppm"));
	CHECK(gi.find("const bool denoiseTail = rtgiDenoiseShape;") != std::string::npos);

	// ⑤′ 🔴 **节点体侧**的 m2 换名（第三刀）——本条补的是一个**实测出来的洞**：
	// `tests/test_render_graph.cppm` 的 denoise 用例钉的是**图声明**（三条输入边挂哪张附件），
	// 而节点体 `RtgiAtrous` 自己选哪枚堆槽**不在那张图的覆盖范围内**——它要 RenderTargetCache
	// 才能跑，`just test` 里没有这种用例。变异实测（把 `atrousInputNames` 门开分支的
	// `kRtgiDenoiseAccum2Name` 改回 `kRtgiFixed2Name`）在补本条**之前 194/194 全绿**，
	// 而现场正是本刀要修的那个病：图边指 accum2、描述符指 fixed2，画面照动、compile 照过、
	// VVL 照静默，p99 一点不变。这就是本仓注释里反复写的"图边与描述符是两条独立的路，
	// 各写一份迟早漂"——机制的判据在图侧，装配的判据只能落在这里（先例 = 上面 ⑤ 那三条
	// 源文本判据：同样是"没有设备就没有机器判据"的东西退而求其次钉源树）。
	const std::string dn = stripComments(readRepoFile("kdx/rtgi_realtime_denoise.cppm"));
	// 取 `atrousInputNames` 的函数体（大括号配对；只准管代码，注释已在上面剥掉）。
	const size_t fn = dn.find("atrousInputNames(std::string_view stagePrevName, bool denoiseShape)");
	REQUIRE(fn != std::string::npos);
	const size_t body = dn.find('{', fn);
	REQUIRE(body != std::string::npos);
	int depth = 0;
	size_t end = body;
	for (; end < dn.size(); ++end) {
		if (dn[end] == '{')
			++depth;
		else if (dn[end] == '}' && --depth == 0)
			break;
	}
	const std::string fnBody = dn.substr(body, end - body + 1);
	// 门开分支必须把 m2 指到 temporal 的**二阶矩输出**（本刀的全部意义）。
	// 🔴 P2a 第 2 步起这枚名字**不再写死在这里**：两路（diffuse / specular）共用这一份映射，
	//   名字全部来自 `render_graph_model.cppm::rtgiDenoiseSignalNames()`（图侧挂边吃的是同一个
	//   返回值）。所以本条从"找那枚常量"改成"找那次换算 + 那份映射表本身"（表在下面 ⑤‴ 钉）。
	CHECK(fnBody.find("rtgiDenoiseSignalNames()") != std::string::npos);
	CHECK(fnBody.find("names.accum2") != std::string::npos);
	// 🔴 反向半边：门关那一档**必须**仍是 `rtgi_fixed2`（旧尾逐字不变的前提）。少了这一条，
	// "两档都指 accum2"也能过正向断言，而那是门关路径上的悬空引用（附件根本没申报）。
	CHECK(fnBody.find("kRtgiFixed2Name") != std::string::npos);
	// 两条矩必须来自**同一个** denoiseShape 决定（拆成两个 if = 可以判得不一样，正是本刀修的病）。
	CHECK(fnBody.find("denoiseShape") != std::string::npos);

	// ⑤‴ 🔴 那份「哪一路读哪张」的映射表本身（P2a 第 2 步新增的唯一真相源）。
	// 它一旦漂（例如 false 与 true 两支都回 accum2），两路就会**写同一张 accum2**：specular 那
	// 一路把 diffuse 的矩盖掉，画面上是"漫反射忽明忽暗"，而两路各自的 pass 都还在、VVL 不响。
	// 所以这里把六枚名字按档逐个钉（两路同名 = 立刻红）。
	const std::string sigGraph = stripComments(readRenderGraphSource());
	CHECK_MESSAGE(!sigGraph.empty(), "读不到 render_graph 接口面（主接口 + :model，判据会在空串上恒真）");
	const std::string sigFn = functionBody(sigGraph,
		"RtgiDenoiseSignalNames rtgiDenoiseSignalNames()");
	REQUIRE_MESSAGE(!sigFn.empty(), "切不到 rtgiDenoiseSignalNames 的函数体");
	// 🔴 注意本处比的是**标识符文本**（`kRtgiDenoiseAccumName` 那 17 个字符），不是常量的**值**
	//   （"rtgi_denoise_accum"）—— 被读的是 C++ 源，函数体里出现的是名字。写错这一格的形式 = 断言
	//   永远红（第一次跑就抓到了，所以这条留在这里当地雷说明）。
	for (const auto* name : {"kRtgiDenoiseRadianceName", "kRtgiDenoiseAccumName", "kRtgiDenoiseAccum2Name",
	         "kRtgiDenoiseLenName", "kRtgiDenoiseFastName", "kRtgiDiffuseName"})
		CHECK_MESSAGE(sigFn.find(name) != std::string::npos,
			"diffuse 那一支不再指这枚契约常量：" << name);
	// ⑤″ 🔴 **(名字 → 格式) 的配对必须在图侧与节点体侧逐行一致**（第四刀）。
	// 本条防的失效形态**没有任何别的判据**：`RenderTargetCache::ensure` 对同名附件的格式失配是
	// **重建**（waitIdle + generation+1），**不报错**。两侧一旦漂，现场是每帧执行器按 A 格式建、
	// `RtgiDenoiseTemporal` 按 B 格式重建 ⟹ generation 每帧变 ⟹ 换代判据**恒** historyValid=0
	// ⟹ 时域累积静默关闭，而画面"能动"、compile 照过、VVL 照静默。
	// 图侧那条 static_assert 只咬**它自己那张表**，跨不了 TU；节点体是另一份表（`kRtgiDenoiseHistSpecs`）。
	// 两张表都写成「一附件一行、`(名字, 格式)` 成对」⟹ **同一行**就是锚点；行前缀 `{名字,`
	// 能精确命中表行（名字在文件里的其他出现形态是 `, 名字}` 或 `名字)`，不带前导 `{`）。
	// ⚠ 这是**软约束**（源文本对账），真正的结构修法是导出图侧附件表让节点体消费它——
	//   那要把表搬进 `render_graph` 主接口，而该文件已 483/500 代码行、连续两刀贴线，
	//   拆它是独立裁决，不在本刀范围。先例 = 上面 ⑤′：没有设备/跨 TU 判据时退而钉源树。
	const auto formatInRow = [](const std::string& text, std::string_view rowPrefix) {
		const size_t at = text.find(std::string{rowPrefix});
		if (at == std::string::npos)
			return std::string{"<row-not-found>"};
		const size_t le = text.find('\n', at);
		const std::string line = le == std::string::npos
			? text.substr(at) : text.substr(at, le - at);
		if (line.find("kRtgiMomentFormat") != std::string::npos)
			return std::string{"moment"};
		if (line.find("kRtgiSignalFormat") != std::string::npos)
			return std::string{"signal"};
		return std::string{"<no-format-on-that-line>"};
	};
	const std::string denoiseDeco = stripComments(readRepoFile("kdx/scene/render_graph/render_graph_feature_compiler_plans_rtgi_denoise.cppm"));
	const std::string denoiseImpl = stripComments(readRepoFile("kdx/rtgi_denoise_impl.cppm"));
	// 三张历史（第六刀起多一张 hist_len）：格式在两侧都是显式常量，逐行直接对。
	// ⚠ 新增一张历史若忘了在这里加一行，本用例**不会**红（它按行名查）——真正兜住"漏登记"的是
	//   两侧各自的 static_assert（图侧 history 行数 == `kRtgiDenoiseHistNames`、节点体侧同序同数）。
	// M2 起四张（第四张 = 快历史）。这张表按名逐个比，所以加一张就加一行；漏加的那次不是
	// "少比一行"（那样仍会绿），而是图侧多申报一张、节点体不领它的 generation ⟹ 那张历史换代
	// 时 historyValid 仍报可用 —— 下面那条数量对账（行数 == 表长度）就是拦这一手的。
	const std::array<std::string_view, 4> histRows{{"{kRtgiDenoiseHistName,", "{kRtgiDenoiseHist2Name,",
		"{kRtgiDenoiseHistLenName,", "{kRtgiDenoiseHistFastName,"}};
	for (const auto row : histRows) {
		const auto graphFmt = formatInRow(denoiseDeco, row);
		const auto bodyFmt = formatInRow(denoiseImpl, row);
		// 🔴 反向半边：先要求**两侧都找得到这一行**。只比"相等"的话，两边都拼错名字
		// （都返回 <row-not-found>）会**恒真**通过——那正是本项目反复踩的"加了判据反而让判据失效"。
		CHECK_MESSAGE(graphFmt != "<row-not-found>", "图侧附件表缺行：" << row);
		CHECK_MESSAGE(bodyFmt != "<row-not-found>", "节点体 kRtgiDenoiseHistSpecs 缺行：" << row);
		CHECK_MESSAGE(graphFmt == bodyFmt, row << " 图侧 = " << graphFmt << " 而节点体 = "
			<< bodyFmt << "（格式失配 = 每帧重建 + 换代判据恒失效 + 时域累积静默关闭）");
	}
	// accum2 的存储槽：格式藏在**函数名**里（moment 档的 ensure），不在常量里，所以单独钉。
	// 🔴 P2a 第 2 步起这张表按 `names` 领槽（两路各一张同格式的图），所以钉的是"moment 档的
	// ensure + 那份名字的 accessor"成对出现，而不是某枚具体常量（常量那部分交给上面的 ⑤‴）。
	CHECK(denoiseImpl.find("ensureRtgiDenoiseMomentSlot(rtCache, renderExtent, names.accum2)")
		!= std::string::npos);
	// 🔴 而图侧那一行必须**真的**是 moment 档。少了这条，上面那条就只钉了"节点体用 moment"，
	//    图侧若写成 signal 依然没人响——两侧必须各钉一次，等式才成立。
	CHECK(formatInRow(denoiseDeco, "{kRtgiDenoiseAccum2Name,") == "moment");
	// 三条 pass 的 state 名必须**各自**登记进词表（并成一条就绕过"图里有 pass 而表里无条目"
	// 那条按名核对）；正向判据在 tests/test_compute_pass.cppm，这里钉的是"没被合并回去"。
	// 第二刀起多一条 `rtgi_denoise_temporal`（本尾唯一有跨帧状态的一环）。
	const std::string vocab = stripComments(readRepoFile("kdx/pass_vocabulary.cppm"));
	CHECK(vocab.find("\"rtgi_denoise_pack\"") != std::string::npos);
	CHECK(vocab.find("\"rtgi_denoise_temporal\"") != std::string::npos);
	CHECK(vocab.find("\"rtgi_denoise_unpack\"") != std::string::npos);
}


// ── DI Stage 1 灯采样契约的源树判据（不跑 GPU 也要红）────────────────────────────────────
TEST_CASE("DI 灯采样源树契约：本仓线性衰减 / 方向光远处点 / target 必须过 BRDF") {
	const std::string di = stripComments(readShader("rtgi_di_light.slang"));
	const std::string plm = stripComments(readShader("point_light_model.slang"));
	CHECK_MESSAGE(!di.empty(), "读不到 rtgi_di_light.slang");
	CHECK_MESSAGE(!plm.empty(), "读不到 point_light_model.slang");

	// ① 三条 function 都在（点光 / 方向光 / target）。
	CHECK(di.find("DiLightSample diSamplePointLight(") != std::string::npos);
	CHECK(di.find("DiLightSample diSampleDirectionalLight(") != std::string::npos);
	CHECK(di.find("float diLightTargetPdf(") != std::string::npos);
	// ② 点光衰减**只走 point_light_model 的唯一实现**（普通灯线性、自发光灯具有理平方反比）。
	//    rtgi_di_light 自己不许再抄一份衰减算术（旧 `1.0 - dist/max(light.range,1e-6)` 已删）。
	CHECK(di.find("import point_light_model;") != std::string::npos);
	CHECK(di.find("pointLightAttenuation(dist, light.range, light.radius, light.isFixture)")
		!= std::string::npos);
	CHECK(di.find("1.0 - dist / max(light.range, 1e-6)") == std::string::npos);
	CHECK(di.find("dist * dist") == std::string::npos);
	CHECK(di.find("flux") == std::string::npos);
	// 普通合成点光分支逐位不变 + fixture 走物理平方反比与平滑窗（唯一实现锚）。
	CHECK(plm.find("if (!isFixture)") != std::string::npos);
	CHECK(plm.find("return saturate(1.0 - dist / range);") != std::string::npos);
	CHECK(plm.find("const float rEff = max(radius, 0.15);") != std::string::npos);
	CHECK(plm.find("return (w * w) / (4.0 * (dist * dist + rEff * rEff));") != std::string::npos);
	CHECK(plm.find("[[vk::binding") == std::string::npos);  // 零绑定 leaf
	CHECK(plm.find("import lights;") == std::string::npos);  // 不引 binding 24
	CHECK(plm.find("uint pointLightSkipInstance(float4 params)") != std::string::npos);
	CHECK(plm.find("return params.w > 0.5 ? uint(params.w) - 1u : 0xFFFFFFFFu;")
		!= std::string::npos);
	// 三个消费者都只调同一函数，不再各写一份衰减式（pbr / hit_lighting / DI）。
	for (const char* shaderName : {"pbr.slang", "rtgi_hit_lighting.slang"}) {
		const std::string src = stripComments(readShader(shaderName));
		INFO("shader = " << shaderName);
		CHECK_MESSAGE(!src.empty(), "读不到 " << shaderName);
		CHECK(src.find("import point_light_model;") != std::string::npos);
		CHECK(src.find("pointLightAttenuation(dist, gl.params.x, gl.params.z,") != std::string::npos);
		CHECK(src.find("gl.params.x > 0.0 ? saturate(1.0 - dist / gl.params.x)") == std::string::npos);
	}
	// ③ 方向光的远处点常量与 toLight 方向（+ 点光法向指向接收面）。
	CHECK(di.find("kDiDistantLightDistance = 1.0e7") != std::string::npos);
	CHECK(di.find("s.position = P + toLight * kDiDistantLightDistance;") != std::string::npos);
	CHECK(di.find("s.normal = dist > 1e-8 ? (P - light.position) / dist") != std::string::npos);
	// ④ 两路 solidAnglePdf 都 = 1.0（两个采样函数各一条；不是注释）。
	CHECK(countAll(di, "solidAnglePdf = 1.0") == 2);
	// ⑤ target 必须过共享 BRDF（`restirGiBrdfTimesNoL`），不许退化成 `lum(sample.radiance)`。
	CHECK(di.find("restirGiBrdfTimesNoL(N, V, L, material)") != std::string::npos);
	CHECK(di.find("restirGiLuminance(") != std::string::npos);
	CHECK(di.find("restirGiLuminance(sample.radiance)") == std::string::npos);
	CHECK(di.find("normalize(sample.position - P)") != std::string::npos);
	// ⑥ 单一构造辅助：四个 DI pass 都经 diLightFromGpuFields（radius / isFixture 不手抄漏传）。
	CHECK(di.find("DiLight diLightFromGpuFields(") != std::string::npos);
	CHECK(di.find("light.radius = params.z;") != std::string::npos);
	CHECK(di.find("light.isFixture = params.w > 0.5;") != std::string::npos);
	for (const char* passName : {"rtgi_di_initial.comp.slang", "rtgi_di_temporal.comp.slang",
	         "rtgi_di_spatial.comp.slang", "rtgi_di_final.comp.slang"}) {
		const std::string src = stripComments(readShader(passName));
		INFO("pass = " << passName);
		CHECK_MESSAGE(!src.empty(), "读不到 " << passName);
		CHECK(src.find("diLightFromGpuFields(") != std::string::npos);
		CHECK(src.find("light.range = ") == std::string::npos);
	}
}

// ── 2026-12-27：DI 可见性射线 SSOT / 逐帧旋转 / 真均值爬坡 / 主表面自发光抑制位 ───────────
TEST_CASE("DI 可见性射线 SSOT + 帧旋转 + 真均值累积 + reservedGi0.y 抑制位：源树判据") {
	const std::string di = stripComments(readShader("rtgi_di_initial.comp.slang"));
	const std::string fin = stripComments(readShader("rtgi_di_final.comp.slang"));
	const std::string vis = stripComments(readShader("rtgi_di_visibility.slang"));
	const std::string rt = stripComments(readShader("point_shadow_rt.slang"));
	const std::string rtgi = stripComments(readShader("rtgi.slang"));
	const std::string vol = stripComments(readShader("rtgi_volume_field.slang"));
	const std::string impl = stripComments(readRepoFile("kdx/frame/gi/rtgi_di_impl.cppm"));
	const bool allRead = !di.empty() && !fin.empty() && !vis.empty() && !rt.empty()
		&& !rtgi.empty() && !vol.empty() && !impl.empty();
	CHECK_MESSAGE(allRead, "读不到受检 shader / 节点体");

	// ① 可见性射线唯一实现：零绑定；单步硬件快路径（FORCE_OPAQUE|ACCEPT_FIRST_HIT）+
	//    灯具实例掩码（TLAS 硬件层跳过 0x02 实例），不再有 FORCE_NO_OPAQUE / 候选循环。
	CHECK(vis.find("float diTraceVisibilityRay(RaytracingAccelerationStructure tlas,")
		!= std::string::npos);
	CHECK(vis.find("static const uint kDiVisibilityMaskAll = 0xFFu;") != std::string::npos);
	CHECK(vis.find("static const uint kDiVisibilityMaskSkipFixtures = 0xFDu;")
		!= std::string::npos);
	CHECK(vis.find("static const uint kDiRayFlagsOpaqueTerminate = RAY_FLAG_FORCE_OPAQUE"
		" | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH;") != std::string::npos);
	CHECK(vis.find("const uint mask = (skipInstance == 0xFFFFFFFFu)") != std::string::npos);
	CHECK(vis.find("? kDiVisibilityMaskAll") != std::string::npos);
	CHECK(vis.find(": kDiVisibilityMaskSkipFixtures;") != std::string::npos);
	CHECK(vis.find("RayQuery<kDiRayFlagsOpaqueTerminate> q;") != std::string::npos);
	CHECK(vis.find("q.TraceRayInline(tlas, kDiRayFlagsOpaqueTerminate, mask, rd);")
		!= std::string::npos);
	CHECK(vis.find("q.Proceed();") != std::string::npos);
	CHECK(vis.find("q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0 : 1.0")
		!= std::string::npos);
	CHECK(vis.find("FORCE_NO_OPAQUE") == std::string::npos);
	CHECK(vis.find("while (q.Proceed())") == std::string::npos);
	CHECK(vis.find("CandidateInstanceIndex") == std::string::npos);
	CHECK(vis.find("[[vk::binding") == std::string::npos);  // 零绑定
	// 两个消费者同源：initial 有效性射线 + final 两条腿都调它，final 不再自带本地实现。
	CHECK(di.find("import rtgi_di_visibility;") != std::string::npos);
	CHECK(di.find("selectedSkipInstance = pointLightSkipInstance(g.params);") != std::string::npos);
	CHECK(di.find("diTraceVisibilityRay(g_tlas, sceneToRtSpace(P), L, kDiRayTMin, rayTMax,")
		!= std::string::npos);
	CHECK(di.find("selectedSkipInstance) < 0.5;") != std::string::npos);
	CHECK(di.find("TraceRayInline(") == std::string::npos);
	CHECK(fin.find("import rtgi_di_visibility;") != std::string::npos);
	CHECK(fin.find("diPointVisibilityRay") == std::string::npos);
	CHECK(fin.find("TraceRayInline(") == std::string::npos);
	CHECK(fin.find("pointLightSkipInstance(g.params)") != std::string::npos);

	// ② 多 SSP 逐帧确定性旋转：pointShadowRtFrameRotation 只住 point_shadow_rt；
	//    rtgi_di_final 策略腿吃 push.frameIndex；节点体填当前帧号；旧的固定相位不许留在 final。
	CHECK(rt.find("float pointShadowRtFrameRotation(uint2 pixel, uint frameIndex)")
		!= std::string::npos);
	CHECK(rt.find("frac(base + float(frameIndex) * 0.61803398875) * 6.28318530718")
		!= std::string::npos);
	CHECK(rt.find("float pointShadowRtRotation(uint seed)") != std::string::npos);
	CHECK(fin.find("pointShadowRtFrameRotation(pixel, push.frameIndex)") != std::string::npos);
	CHECK(fin.find("pointShadowRtRotation(pointShadowRtPixelSeed(pixel))") == std::string::npos);
	CHECK(fin.find("uint frameIndex;") != std::string::npos);
	CHECK(impl.find(".frameIndex = frameIndex,") != std::string::npos);

	// ③ 真均值爬坡：历史 .a = 长度；双线性同时加权 rgb 与 .a；alpha = 1/newLen；上限 256。
	CHECK(fin.find("static const float kDiAccumMaxLen = 256.0;") != std::string::npos);
	CHECK(fin.find("kDiAccumAlpha") == std::string::npos);
	CHECK(fin.find("accLen += w * h.a;") != std::string::npos);
	CHECK(fin.find("return float4(acc / wsum, accLen / wsum);") != std::string::npos);
	CHECK(fin.find("float outLen = 1.0;") != std::string::npos);
	CHECK(fin.find("const float effPrevLen = hist.a * hw;") != std::string::npos);
	CHECK(fin.find("newLen = min(effPrevLen + 1.0, kDiAccumMaxLen);")
		!= std::string::npos);
	// 时域自适应 SSP：历史稳定后降到 1 射线/帧（无偏，仅改方差）。
	CHECK(fin.find("static const float kDiAdaptiveWarmLen = 8.0;") != std::string::npos);
	CHECK(fin.find("static const uint kDiAdaptiveSteadySsp = 1u;") != std::string::npos);
	CHECK(fin.find("const uint adaptiveSspCap = (histMatched && newLen >= kDiAdaptiveWarmLen)")
		!= std::string::npos);
	CHECK(fin.find("min(pointShadowSspForLight(lightIndex), max(sspCap, 1u))")
		!= std::string::npos);
	CHECK(fin.find("const float alpha = 1.0 / newLen;") != std::string::npos);
	CHECK(fin.find("outLen = newLen;") != std::string::npos);
	CHECK(fin.find("g_out[p] = float4(max(outColor, float3(0.0, 0.0, 0.0)), outLen);")
		!= std::string::npos);

	// ④ 主表面自发光烘焙抑制位：BakeReady 吃 y，FieldReady 仍只看 x（次级 GI 弹射保留）。
	CHECK(vol.find("export bool rtgiEmissiveFieldReady()") != std::string::npos);
	CHECK(vol.find("return readRtgiParams().reservedGi0.x > 0.5;") != std::string::npos);
	CHECK(rtgi.find("return rtgiEmissiveFieldReady() && readRtgiParams().reservedGi0.y < 0.5;")
		!= std::string::npos);
	CHECK(vol.find("reservedGi0.y") == std::string::npos);
}


// ── 自研去噪尾的**双速历史 + clamp-to-fast**（M2，2026-11-15 全机制批次）源树契约 ──────────
//
// ## 为什么这批是源树对账而不是数值对账
// 被钉的东西**有跨帧状态**（四张历史图），"界有没有真的生效"在单帧截图里看不出来；而它的四种
// 错法（钳在 lerp 之后 / 钳在线性域 / 界读的是别的表面的格子 / 界来自本帧）在画面上的表现与
// "界本来就该这样"分不开。数值那一格由设备探针 op22 顶（它吃的是同一份 `rtgi_denoise_shape.slang`
// 纯函数，不是测试副本），这里只钉**接线次序与界的来源**。分工口径沿用 A/A′/B 三刀的教训
// （→ git:docs/denoise_shape_plan.md §0.5）：文本锚钉接线次序、探针钉算出来的数，缺一个就有洞。
//
// ## 这批锚点替掉的是「邻域盒」那一组（B 刀 2026-11-14），替的理由在规格里
// `docs/denoiser_mechanism_spec.md` §1 第 3 条 判"界取自**当前帧**的空间邻域"是设计性错：每帧把历史
// 钳进"邻居现在长什么样"的盒 ⟹ 邻居色度互相耦合 ⟹ 成片低频色块（本链的主指标）。所以本节
// ①–⑧ 钉的是**新界的来源与次序**，而 ⑨ 是**反向半边**：旧盒子整条不许以任何形式残留。
// ⚠ ⑨ 不是清理死代码的洁癖：`denoiseYccBoxClamp` 若还留在 shape 里而无人调用，探针 op22 会照旧
//   全绿（它测的是那三条函数），而产品用的是另一条 —— 那是"看起来有判据"的半吊子形态。
TEST_CASE("denoise 自研尾双速历史源树契约：界来自快历史 / 钳在 lerp 之前 / 两条帽子与线性 alpha / 旧邻域盒不残留") {
	const std::string temporal = stripComments(readShader("rtgi_denoise_temporal.comp.slang"));
	const std::string shape = stripComments(readShader("rtgi_denoise_shape.slang"));
	CHECK_MESSAGE(!temporal.empty(), "读不到 rtgi_denoise_temporal.comp.slang（判据会在空串上恒真）");
	CHECK_MESSAGE(!shape.empty(), "读不到 rtgi_denoise_shape.slang");
	// 裁剪的**算式**必须住在 shape（零绑定纯函数层），因为设备探针 import 的是它。
	// 挪进 temporal = 探针失去被测物（它 import 不了入口单元）⟹ 那条数值判据静默消失。
	const std::string clipFn = functionBody(shape,
		"float3 denoiseChanStatsClip(DenoiseChanStats stats, float3 valueLinear, float gamma)");
	REQUIRE_MESSAGE(!clipFn.empty(), "rtgi_denoise_shape.slang 里没有 denoiseChanStatsClip 的函数体");
	const std::string addFn = functionBody(shape,
		"DenoiseChanStats denoiseChanStatsAdd(DenoiseChanStats stats, float3 valueYCoCg, float valid)");
	REQUIRE_MESSAGE(!addFn.empty(), "rtgi_denoise_shape.slang 里没有 denoiseChanStatsAdd 的函数体");
	// 2026-11-19 噪点批：本 pass 现在有**两条完整路径** —— 门关/legacy 在 `main` 的 `else` 支里
	// （逐字保留旧形态），交付臂在文件前半的 `denoiseTemporalBilinear` 里（2×2 双线性 + 支撑折减）。
	// 下面这些"一条路径之内"的次序与唯一性判据一律**先切到各自路径**再判：整文件判会把两段
	// 文本当成一个序列 ⟹ 次序判据失真（新函数在 main 之前，find 先撞上它），唯一性判据翻倍。
	// 两条路径**各自**都过同一条形状判据，比"整文件一次"更强（少一条路径的判据 = 直接红）。
	const std::string legacyPath
		= temporal.substr(temporal.find("else if (all(prevPx >= int2(0, 0))"));
	REQUIRE_MESSAGE(legacyPath.find("if (mvOk && depthOk && normalOk)") != std::string::npos,
		"切不到门关/legacy 那条路径（仪器坏了：判据会在小切片上恒真）");
	const std::string bilPath = functionBody(temporal,
		"DenoiseTemporalMixed denoiseTemporalBilinear(int2 px, float3 cur, float4 m2Cur, float viewZCur,");
	REQUIRE_MESSAGE(bilPath.size() > 400, "切不到交付臂那条路径的函数体（仪器坏了）");

	// ① **统计与钳位都在 lerp 之前**（钳在混之后 = 第二条递推：每帧被界拽一次又被累积拽一次）。
	//    ⚠ 全部按路径切片判（见上面那段）， legacy = 门关/legacy 那条路径。
	const size_t statsNew = legacyPath.find("denoiseChanStatsNew()");
	const size_t statsClip = legacyPath.find("denoiseChanStatsClip(fastStats, h.rgb, push.clipGamma)");
	const size_t lerpM1 = legacyPath.find("accum.rgb = lerp(cur, hClamped, 1.0 - alpha);");
	REQUIRE(statsNew != std::string::npos);
	REQUIRE(statsClip != std::string::npos);
	REQUIRE_MESSAGE(lerpM1 != std::string::npos,
		"一阶矩那条 lerp 不再吃 hClamped ⟹ 快历史裁剪失去唯一消费点（钳位成了装饰代码）");
	CHECK(statsNew < lerpM1);
	CHECK(statsClip < lerpM1);
	// 界只在历史**被接受**之后才算（三条判据没过本来就不混，白算 9 格）。
	const size_t guard = legacyPath.find("if (mvOk && depthOk && normalOk)");
	REQUIRE(guard != std::string::npos);
	CHECK(guard < statsNew);
	REQUIRE(statsClip > statsNew);
	// 交付臂那条路径上的同一组次序（钳在 lerp 前、界只在历史被接受之后才算）。
	const size_t bStatsNew = bilPath.find("denoiseChanStatsNew()");
	const size_t bStatsClip = bilPath.find("denoiseChanStatsClip(fastStats,");
	const size_t bLerpM1 = bilPath.find("o.accum.rgb = lerp(cur, hClamped,");
	REQUIRE(bStatsNew != std::string::npos);
	REQUIRE(bStatsClip != std::string::npos);
	REQUIRE(bLerpM1 != std::string::npos);
	CHECK(bStatsNew < bLerpM1);
	CHECK(bStatsClip < bLerpM1);

	// ② **慢历史先转 YCoCg、再 clamp、再转回线性**（顺序在 denoiseChanStatsClip 体内，逐字钉）。
	//    μ±γσ 是逐通道区间，只有在 YCoCg 里"逐通道区间"才真的近正交于亮度；线性 RGB 里逐通道
	//    钳会把亮度与色度搅在一起（一个亮邻居同时撑开三个通道的区间）= §1 第 3 条 判死的那族耦合。
	// 三个动作必须是**一条式子**（正向变换 → 逐通道 clamp → 逆变换）：拆成两条语句、或谁把
	// clamp 挪到线性域，这一行就不在了。
	// ⚠ 复合条件先落 bool 再交给 CHECK_MESSAGE：doctest 的表达式分解只吃**单个**二元比较，
	//   `a || b` 直接 static_assert "Expression Too Complex"（同文件上面那条注意事项）。
	const bool oneExprClip = clipFn.find("denoiseYCoCgToLinear(clamp(denoiseLinearToYCoCg(valueLinear)")
		!= std::string::npos;
	const bool gammaEdges = clipFn.find("mean - gamma * sd") != std::string::npos
		&& clipFn.find("mean + gamma * sd") != std::string::npos;
	CHECK_MESSAGE(oneExprClip,
		"慢历史不是「转 YCoCg → 逐通道钳进 μ±γσ → 转回线性」这一条式子（② 的唯一落点）");
	CHECK_MESSAGE(gammaEdges, "两条边不再是 mean ± gamma*sd（② 的另一半：界的中点）");
	CHECK(clipFn.find("clamp(denoiseLinearToYCoCg(valueLinear)") != std::string::npos);
	// 反向：钳位不许出现在线性 RGB 上（`clamp(valueLinear` 那一类形态）。
	CHECK(clipFn.find("clamp(valueLinear") == std::string::npos);
	// 两条边各钳一次（写成一次 = 只钳单边）；界是 **μ ± γσ**，不是 min/max（那是盒，⑨ 盯）。
	CHECK(countAll(clipFn, "gamma * sd") == 2);
	CHECK(clipFn.find("mean = stats.sum / stats.count") != std::string::npos);
	// 🔴 总体标准差（÷count）而不是 Bessel（÷(count−1)）：这一档决定"count=1 时 σ 是不是 0"，
	//   而 σ=0 在 count=1 时是**要的行为**（没有局部散布可判时，信唯一那格短窗估计）。
	//   换成 `stats.count - 1.0` 会让单格邻域算出 NaN（0/0）并**一路污染到交付图**。
	CHECK(clipFn.find("stats.sumSq / stats.count") != std::string::npos);
	const bool noBessel = clipFn.find("stats.count - 1.0") == std::string::npos
		&& clipFn.find("stats.count - 1.0f") == std::string::npos;
	CHECK_MESSAGE(noBessel, "方差改用 Bessel 修正（count=1 时 0÷0 = NaN，界变毒）");
	// var 必须钳到 0：两条累加各自舍入，常数区能让 E[x²]−μ² 差出 ~1e-7 的负值 ⟹ sqrt = NaN。
	CHECK_MESSAGE(clipFn.find("max(float3(0.0, 0.0, 0.0), stats.sumSq") != std::string::npos,
		"var 不再钳到 0（负方差开方 = NaN = 一路到交付图，与 rtgi_atrous 那条同一种坏法）");
	// 空统计（count=0）**原样返回、不钳**：空集的 μ/σ 只能是 0，那会把历史钳成纯黑 = 一种
	// "看着像钳位的钳位"。这一条单独有锚点，因为它**同时**是"界没接上"的伪装形态。
	const bool emptyNoClip = clipFn.find("if (stats.count <= 0.0)") != std::string::npos
		&& clipFn.find("return valueLinear;") != std::string::npos;
	CHECK_MESSAGE(emptyNoClip,
		"空统计不再原样返回（界缺位时会把历史钳成 0，症状与'界生效'无法区分）");

	// ③ **界的采样面：中心 = prevPx（上一帧屏幕系），半径内的坐标夹回图内，只从快历史取。**
	//    🔴 中心不许"顺手"改成 `px`：`px` 是本帧屏幕系，而快历史住在上一个视图里 ⟹ mv 非零时
	//    等于拿另一个表面位置的估计去划界；静态档（mv=0）两档逐位相同 ⟹ 读数与截图都读不出来，
	//    只有源树这一处看得见（这是本节唯一一条"设备探针也顶不住"的判据）。
	CHECK_MESSAGE(legacyPath.find("const int2 clipHiBound = int2(int(push.halfW), int(push.halfH)) - 1;")
		!= std::string::npos,
		"邻域的上界不再是 halfW/halfH-1（采样面被改了，③ 失去落点）");
	CHECK(temporal.find("clamp(prevPx + int2(dx, dy), int2(0, 0), clipHiBound)") != std::string::npos);
	// 🔴 交付臂那条路径的界**中心仍是 `prevPx`（floor 单格）**，没有跟着取格一起插值：插值后的
	//    中心 = 把界自己再抹平一次 ⟹ 界变窄 ⟹ 慢历史被钉到快历史上（与半径 0 同一族病）。
	//    判点 = 变异"把盒中心从 prevPx 改成 i0/加权中心"必须红。
	CHECK_MESSAGE(bilPath.find("clamp(prevPx + int2(dx, dy), int2(0, 0), clipHiBound)")
		!= std::string::npos,
		"交付臂的 clamp-to-fast 盒中心不再是 prevPx（界被插值抹平 = 慢历史被钉死）");
	CHECK_MESSAGE(temporal.find("clamp(px + int2(dx, dy)") == std::string::npos,
		"界的邻域中心回到了**本帧**屏幕系 px（= 拿另一个表面的快历史划界；静态档读不出）");
	// 邻居**必须**只从 g_historyFast 取（一张图、一处读点）：换图源 = 换界来源而读数形状不变。
	// 1 = 自己那格、2 = 邻域循环；两条路径**各两处**（各一条路径少一处 = 界与被约束的历史脱钩）。
	CHECK(countAll(legacyPath, "g_historyFast.Load") == 2);
	CHECK(countAll(bilPath, "g_historyFast.Load") == 2);
	const size_t neighborLoad = temporal.find("g_historyFast.Load(int3(nb, 0))");
	REQUIRE(neighborLoad != std::string::npos);
	const std::string statsSpan = legacyPath.substr(statsNew, statsClip - statsNew);
	// 🔴 界**不许**掺进本帧的任何东西（radiance / guides0 / guides1 / motion）或二阶矩。
	//    这正是 §1 第 3 条 判死旧盒的那一条：界的来源一旦回到"本帧"，邻居色度耦合就回来了，而
	//    双速历史那半边还在（读数会同时变好和变差，看不出是谁的锅）。
	for (std::string_view banned : {"g_radiance", "g_guides0", "g_guides1", "g_moments",
		 "g_history2", "g_motion"}) {
		const bool clean = statsSpan.find(banned) == std::string::npos;
		CHECK_MESSAGE(clean, "快历史裁剪的统计段里出现了 " << banned
			<< "（界必须只来自上一帧的快历史；掺本帧 = §1 第 3 条 判死的邻域耦合复发）");
	}
	// 反向：这条链上没有采样器，出现任何 `Sample(` 都是拿过滤采样冒充邻域统计（双线性会把 σ
	// 抹平 = 界变窄 = 慢历史被钉死，而画面上只表现为"更糊一点"）。
	CHECK_MESSAGE(temporal.find("Sample(") == std::string::npos,
		"邻域统计改用带采样器的 Sample：会把 σ 抹平，且本 pass 从来没绑采样器（VVL 会响，这里先红）");

	// ④ **天空/无效邻居不参与统计**，且有效位来自**那一格自己**的帧数（不是本帧的可见性）。
	//    `A_f = 0` 是天空/无效格在快历史里写出来的编码（temporal 的天空分支写全零），所以
	//    "那格有没有快历史"能由这张图自己回答。拿本帧的 `guides0.w` 去判上一帧的格子 = 又开
	//    一条"用本帧给历史划界"的路，而那正是 ①–③ 要堵的方向。
	// 唯一的并入入口（第二条 = 第二条真值来源）；两条路径各一处，合起来全文件两处。
	CHECK(countAll(legacyPath, "denoiseChanStatsAdd(") == 1);
	CHECK(countAll(bilPath, "denoiseChanStatsAdd(") == 1);
	CHECK(temporal.find("denoiseChanStatsAdd(fastStats, denoiseLinearToYCoCg(fs.rgb), fs.a)")
		!= std::string::npos);
	CHECK_MESSAGE(temporal.find("denoiseChanStatsAdd(fastStats, denoiseLinearToYCoCg(fs.rgb), g0.w)")
		== std::string::npos,
		"邻居的有效位改吃**本帧**的 guides0.w（= 用当前可见性判上一帧的格子，③/④ 同源复发）");
	// 排除这件事本身在 shape 里（`valid <= 0.5` 原样返回）——探针 op22 有数值档，这里只钉
	// "产品侧真的走这条判断"：add 的函数体里必须有一次 valid 闸门，且**没有** continue。
	CHECK(addFn.find("if (valid <= 0.5)") != std::string::npos);
	CHECK(countAll(addFn, "return stats;") == 2);       // 1 = 被拒时原样返回；2 = 末尾
	// 🔴 判**邻域统计那一段**里不许有 `continue`（闸门挪到调用点 ⟹ 删掉 shape 里那条 valid 判断
	//    时探针不会红）。⚠ 2026-11-19 起这条按**窗口**判而不是整文件：交付臂的**取格**循环里有
	//    两处 `continue`（越界格 / 判据不过的格），那与统计闸门无关 —— 统计段本身仍一处都没有。
	//    整文件判会把"取格循环的合法分支"读成违规，而真正要守的那条（统计段无 continue）反而
	//    被放宽成"随便写" —— 所以是**收窄**判据，不是放松。
	CHECK_MESSAGE(legacyPath.find("continue;") == std::string::npos,
		"legacy 路径里出现 continue（闸门挪到调用点 ⟹ 删掉 shape 里那条判断时探针不会红）");
	const std::string bilStatsSpan
		= bilPath.substr(bStatsNew, bStatsClip - bStatsNew);
	CHECK_MESSAGE(bilStatsSpan.find("continue;") == std::string::npos,
		"交付臂的邻域统计段里出现 continue（同上一条：排除逻辑必须在 denoiseChanStatsAdd 内部）");
	const bool addHasMoments = addFn.find("stats.sum +=") != std::string::npos
		&& addFn.find("stats.sumSq +=") != std::string::npos
		&& addFn.find("stats.count += 1.0") != std::string::npos;
	CHECK_MESSAGE(addHasMoments, "denoiseChanStatsAdd 不再同时累加一阶/二阶矩与计数（界算不出来了）");

	// ⑤ **采样半径 > 0 且是具名 int 常量**：半径 0 ⟹ 只有中心那一格 ⟹ σ = 0 ⟹ 慢历史每帧被钉到
	//    快历史那一个值 ⟹ 长帽子直接作废（那与"没接 M2"的区别只在画面更糊）。
	//    数值经 `slangNum` 从**那一行**读（不是手抄镜像：手抄的副本不承重，见那枚 helper 的头注）。
	const std::string radiusLine = lineWithToken(temporal, "kFastClipRadius");
	REQUIRE_MESSAGE(radiusLine.find("static const int kFastClipRadius") != std::string::npos,
		"kFastClipRadius 不再是具名的 int 常量（改成裸字面量 = 档位判据与邻域循环同时失明）：" << radiusLine);
	double radius = 0.0;
	REQUIRE_MESSAGE(slangNum(temporal, "kFastClipRadius", radius),
		"读不出 kFastClipRadius 的值（仪器坏了，不是被测物坏了）：" << radiusLine);
	CHECK_MESSAGE(radius > 0.0, "kFastClipRadius = " << radius
		<< "（0 = σ 恒 0 = 每帧把慢历史钉到快历史 = 长帽子作废）");
	// 本刀定的邻域 = 3×3，即半径 **1** 这一档（界的宽度由 σ 撑、不由格数撑，见常量注释）。
	CHECK_MESSAGE(radius == 1.0,
		"本刀的档是 3×3（半径 1）；读到 " << radius << " = 采样面被换了而读数没重测");
	// 循环的两个界都吃它（写死任一半 = 半边邻域，σ 变小而读数看不出来）：
	// 1 处声明 + 每条路径的两层循环各 4 处（下界 2 + 上界 2）= 两条路径都写全才是 1 + 4 + 4。
	// 只钉总数会漏"某条路径写死了 ±1"（那条路径的半边邻域变了而总数仍是 5 → 旧形态），所以按路径各钉。
	CHECK(countAll(temporal, "kFastClipRadius") == 9);
	CHECK(countAll(legacyPath, "kFastClipRadius") == 4);
	CHECK(countAll(bilPath, "kFastClipRadius") == 4);
	// 🔴 **γ 侧的反向半边（2026-11-17 本刀改口径）**：产品的 γ 只能从 push 进来。
	//    旧的写法是 shape 里一枚 `static const float kFastClipGamma = 2.0`，产品与探针**共用**它；
	//    搬进配置之后如果那枚常量还留着（或换名留在 temporal 里），就是同一个物理量两个数——
	//    而且"探针钉住了产品取的档"这句话会静默变成假话（探针钉的是自己那份）。
	//    三条判据各管一个方向：① 上面那条钉"产品真的读 push.clipGamma"；② 这里钉"两份编译期
	//    常量都不许在场"；③ 下面钉"探针仍然有一份**具名**档"（写成字面量 = 改期望值不用改代码）。
	CHECK_MESSAGE(shape.find("kFastClipGamma") == std::string::npos,
		"shape 里又出现了产品侧的 γ 常量（配置 → push 之外多了一份真相）");
	CHECK_MESSAGE(temporal.find("kFastClipGamma") == std::string::npos,
		"temporal 里出现了具名 γ 常量（界宽必须吃 push.clipGamma，探针才能各钉各的档）");
	CHECK_MESSAGE(temporal.find("clipGamma") != std::string::npos,
		"temporal 不再读 push.clipGamma（γ 整条退回编译期 ⟹ 扫一档要重编译一次）");
	const std::string probe = stripComments(readRepoFile("tests/shaders/restir_gi_algebra.comp.slang"));
	REQUIRE_MESSAGE(!probe.empty(), "读不到探针 shader（下面两条会在空串上恒真）");
	const std::string probeGammaLine = lineWithToken(probe, "kProbeClipGamma =");
	REQUIRE_MESSAGE(probeGammaLine.find("static const float kProbeClipGamma") != std::string::npos,
		"探针的 γ 档不再是具名 float 常量（写成裸字面量 = 改期望值不需要改任何判据）：" << probeGammaLine);
	double probeGamma = 0.0;
	REQUIRE_MESSAGE(slangNum(probe, "kProbeClipGamma", probeGamma),
		"读不出探针的 γ 档（仪器坏了，不是被测物坏了）：" << probeGammaLine);
	// ⚠ 这里钉的是**探针那份**；出厂配置档与它相等由 `tests/test_restir_gi_algebra.cppm` 的
	//   `kTestFastClipGammaDefault == RuntimeConfig{}.rtgiDenoise.clipGamma` 对账（两半缺一
	//   都有洞：只钉探针 ⟹ 出厂档漂了没人响；只钉配置 ⟹ 探针测的档与出厂档不是一回事）。
	CHECK_MESSAGE(probeGamma == 2.0, "探针的 γ 档不再是 2.0（op22 ⑤ 的期望值要同步）：" << probeGammaLine);

	// ⑥ **二阶矩那条不许吃钳位后的历史**：m2 跟着钳 = `var = m2 − m1²` 被自己钳小，
	//    p99 的读数就掺两件事（A 刀起就是这一条，M2 换了界的来源，理由一个字没变）。
	const std::string m2Line = lineWithToken(legacyPath, "accum2 = lerp(");
	CHECK(m2Line.find("g_history2.Load(int3(prevPx, 0))") != std::string::npos);
	CHECK_MESSAGE(m2Line.find("hClamped") == std::string::npos,
		"二阶矩吃了钳位后的历史（m2 被自己钳小 ⟹ 方差口径随界变，p99 无法归因）：" << m2Line);
	CHECK(m2Line.find("1.0 - alpha") != std::string::npos);  // 同一个 alpha（不给 m2 单独一个）

	// ⑦ **双速：两条帽子都是具名 float、快历史自己那条递推不吃钳位、alpha 是线性的 `1/帧数`。**
	//    这一组钉的是"快历史真的在跑"，而不只是"那张图被申领导入了"：删掉递推那一行 → 快历史
	//    每帧等于 cur ⟹ 界 = 本帧 3×3 的邻域统计 ⟹ **精确回到 §1 第 3 条 判死的旧盒**，而绑定的 13 条
	//    全在、图侧全合法、只有这批锚点会红。（这不是假想：⑨ 的反向半边看不到它，因为名字全换了。）
	// 帽子 = 12 / 6 两档（M2b 2026-11-16 实测从 32 收回来的那两个数）。2026-11-17 起它们**住在
	// 配置**（`rtgi.denoise.slow_history` / `fast_history` → push），所以本处只钉两件事：
	//  ① shader 真的吃 push 那两格（读不到 = 值进不来、扫档无效）；
	//  ② shader 里**不许**再留一份具名帽子常量：`kMaxHistoryLength` / `kMaxFastHistoryLength`
	//     必须整条缺席。留着的后果与本仓已记的那条同族（配置写 4、shader 里还是 12，
	//     而"哪个生效"没有任何地方说过），且它就是"改 shader 才能扫一档"那个成本的本体。
	// ⚠ **档位本身**（12 与 6 这两个数）不在这里钉：由 `tests/test_scene_config.cppm` 的
	//   「rtgi.denoise」那条钉成员默认，并与 `configs/runtime.lua` 里**实际写出的**那四行逐字段
	//   对账。这里再抄一份 12.0 = 第三个副本（本项目哲学第 1 条点名的形态）。
	for (std::string_view banned : {"kMaxHistoryLength", "kMaxFastHistoryLength"})
		CHECK_MESSAGE(temporal.find(banned) == std::string::npos,
			"shader 里还留着帽子常量（配置 → push 之外的第二份真相）：" << banned);
	CHECK(temporal.find("const float fastLen = min(fastPrev.a + 1.0, push.fastHistory);")
		!= std::string::npos);
	CHECK(temporal.find("const float alphaFast = 1.0 / fastLen;") != std::string::npos);
	// 🔴 P3（2026-11-18）：慢历史的帧数上界从"`push.slowHistory` 一个数"换成**帽子变量** `slowCap`
	//   （= `slow_history + confidence_extra · conf`，逐实例）。这条锚点因此钉三件事：
	//   ① 递推的**形状**没变（仍是 `min(上一帧那一格的帧数 + 1, 帽)`，与 M2/M2b 逐字同）；
	//   ② 帽子的**基数**仍是 `push.slowHistory`（conf 那一项只加不减）；
	//   ③ 加的那一项**只**是 `push.confidenceExtra * confidence`（没有第二处乘子、不读别的通道）。
	//   ⚠ 旧版这条钉的是整行 `…, push.slowHistory);`，P3 之后它变成"帽子不许含 conf"的假判据
	//     （当场红）；改成下面三条按名钉，**没有放松**：`extra=0` 时逐位等于 slowHistory 这件事
	//     由设备级读数（分通道档 E0 与 P2b 归档逐位相同）判，不由本锚点判。
	CHECK(temporal.find("historyLen = min(g_historyLen.Load(int3(prevPx, 0)).r + 1.0, slowCap);")
		!= std::string::npos);
	CHECK_MESSAGE(temporal.find("push.slowHistory + push.confidenceExtra * confidence")
		!= std::string::npos,
		"慢历史帽子不再是 `slowHistory + confidenceExtra · confidence` 这个形状（多一项 = conf 之外"
		"还乘了别的东西；少一项 = 置信度整条没接上，而日志那行照打）");
	// 🔴 快历史那顶帽子**不许**跟着 conf 变（它是慢历史裁剪的**界来源**，红线 ③ 的另一半）：
	//    全文件里 `push.confidenceExtra` 只准出现**一次**（上面那条慢历史帽），而 `fastLen`
	//    那条递推只吃 `push.fastHistory`。
	CHECK_MESSAGE(countAll(legacyPath, "push.confidenceExtra") == 1,
		"门关路径里 `push.confidenceExtra` 出现了 "
		<< countAll(legacyPath, "push.confidenceExtra")
		<< " 次（只准一处 = 慢历史帽；快历史那顶跟着 conf 变 = 界与被约束的历史共用自由度）");
	CHECK_MESSAGE(countAll(bilPath, "push.confidenceExtra") == 1,
		"交付臂路径里 `push.confidenceExtra` 出现了 "
		<< countAll(bilPath, "push.confidenceExtra") << " 次（同上，一条一处）");
	// 🔴 **线性累积**：alpha 就是 `1/帧数`，`max(alphaBase, …)` 那层必须整条退场。
	//    它回来了就等于稳态又被钳回 0.1（`1/32 < 0.1`），双速只剩"多一张图"的成本。
	CHECK(temporal.find("const float alpha = 1.0 / historyLen;") != std::string::npos);
	CHECK_MESSAGE(temporal.find("max(alphaBase") == std::string::npos,
		"alpha 又回到 max(alphaBase, 1/n)（confidence 钳位会把稳态拽回 0.1 ⟹ 32 帧帽子作废）");
	// confidence 那三枚常数是 M2 删掉的死代码（confidence 今天假 1.0、且线性 alpha 不乘它）。
	// 留着 = "接口形状"骗人：读代码的人会以为 alpha 有自适应，而实际没有。真接 confidence 时
	// 要连消费者与它自己的判据一起立（`docs/denoiser_mechanism_spec.md` §4.1 M2 的口径）。
	for (std::string_view banned : {"kAlphaScale", "kAlphaMin", "kAlphaMax", "alphaBase"})
		CHECK_MESSAGE(temporal.find(banned) == std::string::npos,
			"M2 删掉的 confidence 钳位残留了：" << banned);
	// 快历史那条递推：同一条 lerp 形状、同一个 cur、帽子换成 6，**不吃钳位**（它就是那条界，
	// 钳它等于自己给自己划界），并且 `.a` 记的是整数帧数（不是 lerp 出来的）。
	const std::string fastLine = lineWithToken(legacyPath, "accumFast = float4(lerp(");
	CHECK(fastLine.find("lerp(cur, fastPrev.rgb, 1.0 - alphaFast)") != std::string::npos);
	CHECK(fastLine.find("hClamped") == std::string::npos);
	CHECK(fastLine.find("fastLen)") != std::string::npos);
	// 两条帧数计数与两个 alpha **必须**在同一个 if 块里（`A` 与 `alpha` 是同一个量，
	// 分成两处判就能对不上：去遮挡处"历史拒了但帧数还在涨"= 该重信本帧的地方继续信历史）。
	CHECK(statsNew < legacyPath.find("accumFast = float4(lerp("));

	// ⑧ 本批**不碰空间核与重投影**：à-trous / upsample 一个字没改 ⟹ 交付链的其余档逐位不变。
	//     这条钉的是"界不许顺手长进别的 pass"（那是另一刀的读数面）。
	//     ⚠ 先落 `std::string` 再交给 readShader（它吃 const std::string&），并把结果落成局部量：
	//       doctest 的表达式分解只吃**单个**二元比较，`find(...) == npos` 直接套在循环里会
	//       static_assert "Expression Too Complex"（不是判据红，是宏用错）。
	for (const std::string& other : {std::string{"rtgi_atrous.comp.slang"},
		 std::string{"rtgi_upsample.comp.slang"}}) {
		const std::string body = readShader(other);
		const bool clean = body.find("denoiseChanStats") == std::string::npos;
		CHECK_MESSAGE(!body.empty(), "读不到 " << other << "（本条会在空串上恒真）");
		CHECK_MESSAGE(clean, "快历史裁剪漏进了 " << other << "（M2 只改 temporal 一条 pass）");
	}

	// ⑨ 🔴 **反向半边（这批里最承重的一条）**：旧邻域盒整条不许残留。
	//    为什么单独立一条而不是"删了就删了"：
	//     · `denoiseYccBoxClamp` 若还留在 shape 里而**无人调用**，探针 op22 照旧全绿（它测的就是那
	//       三条函数），而产品走的是另一条 ⟹ 一条"看起来有数值判据"的 dead code；
	//     · 若有人在 temporal 里把盒与快历史**并存**（"两个界总比一个好"），§1 第 3 条 的邻居耦合
	//       就回来了，而色块那一列会说不清是谁的贡献。
	//    两种都在这一条红。判的是**整棵源树**（两份 shader 一起看），不是函数体。
	for (std::string_view banned : {"denoiseYccBox", "DenoiseYccBox", "kAabbGamma", "kAabbRadius"}) {
		const bool goneTemporal = temporal.find(banned) == std::string::npos;
		const bool goneShape = shape.find(banned) == std::string::npos;
		CHECK_MESSAGE(goneTemporal, "旧邻域盒在 temporal 里回来了：" << banned);
		CHECK_MESSAGE(goneShape, "旧邻域盒在 shape 里残留（dead code 带着一条绿的探针）：" << banned);
	}
}

// ── 降噪尾四枚**可调常数**的接线源树契约（2026-11-17：shader 编译期 → Lua 配置 → push）────────
//
// ## 这一族要回答的问题与 M2 那批不同
//
// M2 那批钉的是"机制对不对"（界来自谁、钳在 lerp 之前）。本批一个算式都没改，改的是**数从哪来**：
// 四枚常数（两条帽子 / γ / σ_l 的 K）从 `.slang` 里的 `static const` 搬进
// `configs/runtime.lua` 的 `rtgi.denoise` 块，经 `RuntimeConfig` → 装配层 → 节点体 → push 进 shader。
// ⟹ 它的**全部风险都是接线**：任何一格接错，画面照动、VVL 照静默、编译照过，而扫参表里那一列
// 读的是默认档（"这一档看不出变化"与"旋钮根本没接上"两种事实**同形**）。本文件反复处理的就是
// 这一族，所以判据的形状也照旧：源树钉接线，运行期钉生效（阳性锚点 → 任务报告里的 raw 读回，
// 设备级探针钉算式）。
//
// ## 四份来源必须各自钉住"只有一份"
//
//  ① shader 里不许留第二份常量（`kMaxHistoryLength` / `kMaxFastHistoryLength` /
//     `kSigmaLumaKLegacy` / `kFastClipGamma` 整条缺席，见 M2 那节的 ⑤⑦ 与本节 ①）
//  ② 节点体不许填默认数（只准抄成员）⟸ **本用例钉这两件**
//  ③ 出厂 lua 写出的值 == C++ 成员默认（两份都在，而"哪个生效"从未说过 = 本仓点名的形态）
//  ④ 键名只登记一处（`kRuntimeKeys`）+ 键表 ⊥ 解析器双向对账
//     ⟸ ③④ **不在本用例**：③ 在 `tests/test_scene_config.cppm` 的「runtime_config：rtgi.denoise
//     四枚」，④ 由既有的「债-11 runtime 覆盖率护栏」做（点分名走精确成员，子表在射程内）。
//     同一根因在这里再喊一遍 = 影子真相源（本仓 `readMeshletBlock` 头注释点过名的形态）。
//
// ## 变异红线（逐条都是"改了谁会响"）
//
//  · push 填值处把 `denoise.X` 换成字面量 → ② 红
//  · 节点体多写一份默认数（`denoise.slowHistory <= 1 ? 12 : …` 这类"兜底"）→ ② 红
//  · 出厂 lua 把某枚改成别的值而 C++ 默认不动（或反之）、或把那一行整行删掉 → 红点在
//    `test_scene_config.cppm` 的「rtgi.denoise 四枚」（本用例不重复钉，见上面 ③④ 那条分工）
//  · shader 里把任一数值改回 `static const`（哪怕同时还在读 push）→ ① 红
//  · 键表少登记一枚 → 既有覆盖率护栏红（不在本用例）
TEST_CASE("降噪尾九枚调参接线源树契约：shader 零常量 / 节点体不填默认数 / 出厂 lua == C++ 默认") {
	const std::string temporal = stripComments(readShader("rtgi_denoise_temporal.comp.slang"));
	const std::string atrous = stripComments(readShader("rtgi_atrous.comp.slang"));
	const std::string shape = stripComments(readShader("rtgi_denoise_shape.slang"));
	const std::string denoiseImpl = stripComments(readRepoFile("kdx/frame/gi/rtgi_denoise_impl.cppm"));
	const std::string dnImpl = stripComments(readRepoFile("kdx/frame/gi/rtgi_realtime_denoise.cppm"));
	// P1.5：米刻度的第二条消费路（外部厂商臂 = resolve），所以它的节点体也进本用例的扫描面。
	const std::string restirImpl = stripComments(readRepoFile("kdx/frame/gi/rtgi_restir_impl.cppm"));
	for (const std::pair<std::string_view, const std::string&> f :
		{std::pair<std::string_view, const std::string&>{"temporal", temporal},
		 {"atrous", atrous}, {"shape", shape}, {"rtgi_denoise_impl", denoiseImpl},
		 {"rtgi_realtime_denoise", dnImpl}, {"rtgi_restir_impl", restirImpl}}) {
		CHECK_MESSAGE(!f.second.empty(), "读不到 " << f.first << "（判据会在空串上恒真）");
	}

	// ① **shader 侧零第二份常量**：四枚搬走之后，那四个旧常数名在两份 shader 与 shape 里
	//    都不许再出现（注释由 stripComments 剥掉，所以"已删除"那句解释不会被误判成在场）。
	//    为什么四条都在三个文件里查而不是"各自的文件"：γ 那枚的旧家就在**另一个**文件（shape），
	//    而"搬一半留一半"正是这一族最容易发生的样子。
	for (std::string_view banned : {"kMaxHistoryLength", "kMaxFastHistoryLength",
		 "kFastClipGamma", "kSigmaLumaKLegacy"}) {
		CHECK_MESSAGE(temporal.find(banned) == std::string::npos,
			"rtgi_denoise_temporal 里还留着搬走的常数：" << banned);
		CHECK_MESSAGE(atrous.find(banned) == std::string::npos,
			"rtgi_atrous 里还留着搬走的常数：" << banned);
		CHECK_MESSAGE(shape.find(banned) == std::string::npos,
			"rtgi_denoise_shape 里还留着搬走的常数（产品在 push，这里留一份同值的数 = 两份真相）：" << banned);
	}
	// 正向半边：四枚都**真的被读**（只判"旧常量没了"的话，删干净也全绿，而 push 那一格没人读
	// = 配置改了画面不动，正是本批唯一的风险）。
	CHECK_MESSAGE(temporal.find("min(fastPrev.a + 1.0, push.fastHistory)") != std::string::npos,
		"快历史帽子没吃 push.fastHistory");
	// 慢历史那顶帽子自 P3 起经过**变量** `slowCap`（= `push.slowHistory + push.confidenceExtra ·
	// confidence`，门关那一支仍是裸 `push.slowHistory`），所以这条正向半边改成钉"帽子那两行里
	// 有 `push.slowHistory` 这个基数"——不是放松：基数没了 ⟹ 两条分支都拿不到配置值，当场红。
	CHECK_MESSAGE(lineWithToken(temporal, "? push.slowHistory + push.confidenceExtra").empty() == false,
		"慢历史帽子的分通道档那一支不再以 `push.slowHistory` 为基数（丢了基数 = conf 单独决定帽子；"
		"丢了 `+ confidenceExtra · confidence` = 置信度整条没接上，而启动日志那行照打）");
	CHECK_MESSAGE(lineWithToken(temporal, ": push.slowHistory;").empty() == false,
		"慢历史帽子的**门关档**那一支不再是裸的 `push.slowHistory`（门关那一档多了一项 = 出厂逐位锚"
		"的根据当场没）");
	CHECK_MESSAGE(temporal.find("denoiseChanStatsClip(fastStats, h.rgb, push.clipGamma)")
		!= std::string::npos, "界宽没吃 push.clipGamma");
	CHECK_MESSAGE(lineWithToken(atrous, "float sigmaL =").find("push.sigmaLumaK")
		!= std::string::npos, "σ_l 的 K 没吃 push.sigmaLumaK（那一行退回了某个编译期数）");
	// 🔴 P3 第六枚（慢历史帽的置信度加成）**真的被读**：只在分通道档那一支，且只出现一次。
	//   它与上面几枚的区别 = 它**不在门关档**（门关那一支是裸 slowHistory），所以"配置改了画面
	//   不动"这个风险在门关档永远测不出来；正向半边只能钉"push 那一格有读者"。
	CHECK_MESSAGE(temporal.find("push.confidenceExtra * confidence") != std::string::npos,
		"push.confidenceExtra 没有读者（那一格填了值而 shader 里没人读 = 扫档时画面不动）");
	// 第七枚 `push.specPath` 是**身份位**不是旋钮（值来自构造期那个 bool），它的正向半边在
	// 「P3 真 mvZ 与历史置信度源树契约」④；这里不重复钉（两处钉同一件事 = 改合同时要改两处）。

	// ② **节点体只抄不填**：四枚在两个 impl 分区里各只有**一个**出现点（push 构造体那一行），
	//    且那一行的右边就是活值里的成员本身。数一旦出现在这两份文件里（`denoise->value.slowHistory
	//    <= 1.0f` 这类"兜底"、或 `RtgiDenoiseTuning{12.0f, …}`），下面两条之一必红。
	//    ⚠ 右边的写法自 2026-11-17 热载这一刀起是 `denoise->value.X`（`denoise` 是
	//      `std::shared_ptr<RtgiDenoiseLive>`）——钉的**形状**没变（恰一处、按名、不填数），只是多
	//      了一层间接；改回不带 `->value` 的写法 = 节点体又拷了一份值 = 热载改不到它，本组当场红。
	// ② 三个 temporal 侧字段（push 字段名 == 配置字段名，所以能同一个循环钉）。
	for (std::string_view knob : {"slowHistory", "fastHistory", "clipGamma"}) {
		const std::string field = "." + std::string{knob} + " = denoise->value." + std::string{knob};
		CHECK_MESSAGE(countAll(denoiseImpl, field) == 1,
			"rtgi_denoise_impl 里 `" << field << "` 出现 "
			<< countAll(denoiseImpl, field) << " 次（须恰 1 = push 填值处；多出来 = 第二处写点）");
	}
	CHECK_MESSAGE(countAll(dnImpl, ".sigmaLumaK = denoise->value.sigmaLuma") == 1,
		"rtgi_realtime_denoise 里 `.sigmaLumaK = denoise->value.sigmaLuma` 不是恰一处");
	// P1.5 第五枚（命中距离米刻度）：**两条**消费路各恰一处，且都从活值现取。
	// ⚠ 这两条不是"顺手多钉一个字段"：push 侧的字段名（`hitDistMeterScale`，D 大写）与配置侧的
	//   字段名（`hitdistMeterScale`，d 小写）**不同名**，所以上面那个"两边同名"的循环吃不到它，
	//   必须各自钉（这也是它为什么单独写：一个名字写错的形态是"编不过"，而一个消费路漏填的形态
	//   是"那一臂悄悄用 0 档"——后者只有这里能红）。
	CHECK_MESSAGE(countAll(denoiseImpl, ".hitDistMeterScale = denoise->value.hitdistMeterScale") == 1,
		"rtgi_denoise_impl（自研尾 pack）里米刻度填值不是恰一处："
			<< countAll(denoiseImpl, ".hitDistMeterScale = denoise->value.hitdistMeterScale"));
	CHECK_MESSAGE(countAll(restirImpl, ".hitDistMeterScale = denoise->value.hitdistMeterScale") == 1,
		"rtgi_restir_impl（外部厂商臂 resolve）里米刻度填值不是恰一处："
			<< countAll(restirImpl, ".hitDistMeterScale = denoise->value.hitdistMeterScale"));
	for (std::string_view file : {std::string_view{"rtgi_denoise_impl"},
		 std::string_view{"rtgi_realtime_denoise"}, std::string_view{"rtgi_restir_impl"}}) {
		const std::string& src = file == "rtgi_denoise_impl" ? denoiseImpl
			: (file == "rtgi_realtime_denoise" ? dnImpl : restirImpl);
		CHECK_MESSAGE(src.find("RtgiDenoiseTuning{") == std::string::npos,
			file << " 里凭空构造了一份调参（填数 = 第二份默认值真相源）");
	}
	// 债-204：spec 链已摘，慢历史帽加成只有 diffuse 一枚；填值只准经 denoiseConfidenceExtra。
	CHECK_MESSAGE(countAll(denoiseImpl, "constexpr float denoiseConfidenceExtra(") == 1,
		"denoiseConfidenceExtra 的定义不是恰一处");
	CHECK_MESSAGE(countAll(denoiseImpl, "denoiseConfidenceExtra(denoise->value") == 2,
		"它的调用点不再是 2 处（push 填值 + 启动日志回声）："
		<< countAll(denoiseImpl, "denoiseConfidenceExtra(denoise->value"));
	// ③④ **出厂 lua == 成员默认** 与 **键表登记** 两条**不在这里**钉（用户 2026-11-17 补的硬约束
	//    已落，但落点是 `tests/test_scene_config.cppm` 的「runtime_config：rtgi.denoise 四枚」：
	//    那边把出厂 `configs/runtime.lua` 解析出来与空配置（= 成员默认）逐字段比，并顺着
	//    `runtimeConfigKnownKeys()` 筛出的键名回查那四行是否真在场；键表 ⊥ 解析器的双向对账
	//    则早已由既有的「债-11 runtime 覆盖率护栏」做掉。同一根因在这里再喊一遍 = 影子真相源
	//    （本仓 `readMeshletBlock` 头注释点过名的形态），所以本用例只钉**接线**这两件。
}

// ── 降噪尾四枚**热载**的接线源树契约（2026-11-17：重启 ~6 s → 帧边界换值）───────────────────
//
// ## 这一族钉的还是"接线"，但风险换了形状
//
// 上一条用例钉的是「配置 → push 有没有接上」；本条钉的是接上之后**谁持有权威值**。
// 四枚的形状是「装配层 → 两条尾的节点体 → push」，而热载回调只拿得到 `registry`。于是本批
// 新长出来的失效形态全在这一层：
//  · 装配层建了活值、节点体仍收**值**（改了不生效，而日志还在喊"已套用"= 假绿本体）；
//  · ctx 里 emplace 的是**值**而不是 shared_ptr ⟹ "ctx 一份 / 节点体一份"两份真相，写哪份都对半；
//  · 回调顺手多搬一枚 runtime 键（`denoise_shape` 那类是图门，热套 = 描述符与 barrier 两张图）；
//  · 门被摘掉（`config_reload` 出厂 false ⟹ 必须零行为变化，这是三枚门关锚不动的根据）。
// 这些都发生在 `RtgiDenoiseTemporal::record` / `RtgiAtrous::record` 里，**要一个 VkDevice 才跑得动**
// ⟹ `just test` 拿不到本体（同上一条用例与「denoise 尾历史判据」那条的分工），退而钉源树。
// 画面级的生效证据**不在这里**：热载阳性锚点（同帧改值前后两张 PNG 的 sha 必不同、改回默认必回到
// 原 sha）+ 门关阴性对照，读数 → 任务报告 / `docs/denoiser_completion_plan.md` §10。
//
// ## 变异红线（三条都实测过：注入即红、还原即绿，还原后文件与进场逐字节相同）
//
//  · M1 把 `emplace<std::shared_ptr<RtgiDenoiseLive>>` 换成值的形态 → ① 两条一起红
//  · M2 删掉"第 3 帧起算"那条口径日志 → ⑤ 红
//  · M3 在回调里多读一枚 `cfg->rtgiDenoiseShape`（热套图门）→ ④ 的 `cfg->` 恰一处红
//  · 装配层换回按值传 / 节点体成员换回 `RtgiDenoiseTuning` → ①②③ 红
//  · 去掉 `diagnostics().configReload` 早退 → ④ 红
//  · 生效值日志漏掉任一枚键名 → ⑤ 红
//  · 装配层或回调里凭空构造一份调参（`RtgiDenoiseTuning{12.0f, …}`）→ ⑥ 红
TEST_CASE("降噪尾九枚热载接线源树契约：一份活值 / 节点体只持指针 / 回调只搬这一族 / 门与日志口径") {
	const std::string live = stripComments(readRepoFile("kdx/base/config/runtime_config.cppm"));
	const std::string scene = stripComments(readRepoFile("kdx/app/runtime/main_scene.cppm"));
	const std::string wiring = stripComments(readRepoFile("kdx/app/runtime/main_wiring.cppm"));
	const std::string denoiseIf = stripComments(readRepoFile("kdx/frame/gi/rtgi_denoise.cppm"));
	const std::string rtIf = stripComments(readRepoFile("kdx/frame/gi/rtgi_realtime.cppm"));
	const std::string denoiseImpl = stripComments(readRepoFile("kdx/frame/gi/rtgi_denoise_impl.cppm"));
	const std::string dnImpl = stripComments(readRepoFile("kdx/frame/gi/rtgi_realtime_denoise.cppm"));
	// P1.5：第五枚（命中距离米刻度）的两条消费路也必须在这条活值通路上，所以两家的接口与实现
	// 都进扫描面（少一家 = 那条路的值是构造期拷的，热载只改到另一半，两臂各吃一档）。
	const std::string restirIf = stripComments(readRepoFile("kdx/frame/gi/rtgi_restir.cppm"));
	const std::string restirImpl = stripComments(readRepoFile("kdx/frame/gi/rtgi_restir_impl.cppm"));
	for (const std::pair<std::string_view, const std::string&> f :
		{std::pair<std::string_view, const std::string&>{"runtime_config", live},
		 {"main_scene", scene}, {"main_wiring", wiring}, {"rtgi_denoise", denoiseIf},
		 {"rtgi_realtime", rtIf}, {"rtgi_denoise_impl", denoiseImpl},
		 {"rtgi_realtime_denoise", dnImpl}, {"rtgi_restir", restirIf},
		 {"rtgi_restir_impl", restirImpl}}) {
		CHECK_MESSAGE(!f.second.empty(), "读不到 " << f.first << "（判据会在空串上恒真）");
	}

	// ① **全进程一份活值，且 ctx 里存的是指针**。载体声明恰一处；创建点与 emplace 各恰一处
	//    （两处 = 两条尾读两个不同对象，热载只改得到一半，画面半新半旧）。
	CHECK_MESSAGE(countAll(live, "export struct RtgiDenoiseLive") == 1,
		"活值载体的声明不是恰一处：" << countAll(live, "export struct RtgiDenoiseLive"));
	CHECK_MESSAGE(countAll(scene, "make_shared<RtgiDenoiseLive>") == 1,
		"main_scene 里活值实例不是恰一个：" << countAll(scene, "make_shared<RtgiDenoiseLive>"));
	CHECK_MESSAGE(countAll(scene, "emplace<std::shared_ptr<RtgiDenoiseLive>>") == 1,
		"ctx 里那枚 shared_ptr 不在场或不唯一："
			<< countAll(scene, "emplace<std::shared_ptr<RtgiDenoiseLive>>"));
	// 🔴 值的形态**不许**在场：`emplace<RtgiDenoiseLive>` 会往 ctx 存一份**副本**，节点体拿的是
	//    另一份 ⟹ 回调写 ctx、节点体读自己那份，两边都"看起来接好了"。这条没有别的替代判据。
	CHECK_MESSAGE(scene.find("emplace<RtgiDenoiseLive>") == std::string::npos,
		"main_scene 把活值按**值** emplace 进 ctx（= 两份真相，热载只中一半）");

	// ② 每个节点体的成员必须是 shared_ptr（不是值）——按**成员声明**判（`... denoise;` 计数）。
	//    ⚠ P1.5 之前这里数的是"构造参数 + 成员 = 各 2 处"，而形参叫 `denoiseLive` 时那个模式
	//    也匹配（前缀），加一家消费者就把数顶歪（本次实测：pack 接进来后 2→4）。改成只数成员
	//    声明本身：与消费者家数一一对应，加一家 +1，不吃形参。
	const int holders = countAll(denoiseIf, "std::shared_ptr<RtgiDenoiseLive> denoise;")
		+ countAll(rtIf, "std::shared_ptr<RtgiDenoiseLive> denoise;")
		+ countAll(restirIf, "std::shared_ptr<RtgiDenoiseLive> denoise;");
	CHECK_MESSAGE(holders == 4,
		"活值载体的持有者不是恰 4 处（temporal + pack + à-trous + resolve）：" << holders);
	CHECK_MESSAGE(countAll(denoiseIf, "std::shared_ptr<RtgiDenoiseLive> denoise;") == 2,
		"rtgi_denoise.cppm 的两个成员（temporal / pack）不再是 shared_ptr 形态："
			<< countAll(denoiseIf, "std::shared_ptr<RtgiDenoiseLive> denoise;"));
	CHECK_MESSAGE(countAll(rtIf, "std::shared_ptr<RtgiDenoiseLive> denoise;") == 1,
		"rtgi_realtime.cppm 的 à-trous 成员不再是 shared_ptr 形态");
	CHECK_MESSAGE(countAll(restirIf, "std::shared_ptr<RtgiDenoiseLive> denoise;") == 1,
		"rtgi_restir.cppm 的 resolve 成员不在场（米刻度的第二条消费路 = 外部厂商臂）");
	// ③ 反向半边：**按值**的旧形态整条不许残留（哪怕只剩一份，那一条尾就退回"改档要重启"）。
	for (const std::pair<std::string_view, const std::string&> f :
		{std::pair<std::string_view, const std::string&>{"rtgi_denoise.cppm", denoiseIf},
		 {"rtgi_realtime.cppm", rtIf}, {"rtgi_denoise_impl.cppm", denoiseImpl},
		 {"rtgi_realtime_denoise.cppm", dnImpl}, {"rtgi_restir.cppm", restirIf},
		 {"rtgi_restir_impl.cppm", restirImpl}}) {
		CHECK_MESSAGE(f.second.find("RtgiDenoiseTuning denoise") == std::string::npos,
			f.first << " 里还有**按值**的 `RtgiDenoiseTuning denoise`（构造期拷值 = 热载改不到它）");
		// doctest 的表达式分解只吃**单个**二元比较（本文件 ⑧ 那条注释记过的坑），先落成 bool。
		const bool readsCopy = f.second.find("denoise.slowHistory") != std::string::npos
			|| f.second.find("denoise.sigmaLuma") != std::string::npos
			|| f.second.find("denoise.hitdistMeterScale") != std::string::npos;
		CHECK_MESSAGE(!readsCopy,
			f.first << " 里还有读**拷值副本**的写法（`denoise.X` 而非 `denoise->value.X`）");
	}

	// ④ **回调只搬调参族**：把 `applyRuntimeTuningHotReload` 的函数体单独截出来数 `cfg->` ——
	//    必须恰 **2** 次（`cfg->rtgiDenoise` 六枚 + 阶段 5 新增 `cfg->fsrTuning` 五枚；两者都是
	//    每帧算式吃的数、不改图形态）。多一次 = 又搬了别的 runtime 键（图门，热套不成立：描述符
	//    指一张图而 barrier 按另一张转）；少一次 = 漏接。
	//    ⚠ 数的是函数体而不是整份文件：scene/camera 两条回调本来就各有若干 `cfg->`，整份文件
	//      那个数没有含义（"数错分母"正是本仓抓过的假绿形态）。
	const auto fnBegin = wiring.find("void applyRuntimeTuningHotReload");
	const auto fnEnd = wiring.find("void wireHotReload");
	CHECK(fnBegin != std::string::npos);
	CHECK(fnEnd != std::string::npos);
	const std::string applyBody = fnBegin < fnEnd
		? wiring.substr(fnBegin, fnEnd - fnBegin) : std::string{};
	CHECK_MESSAGE(!applyBody.empty(), "截不到 applyRuntimeTuningHotReload 的函数体（判据会恒真）");
	CHECK_MESSAGE(countAll(applyBody, "cfg->") == 2,
		"热载回调里有 " << countAll(applyBody, "cfg->")
		<< " 处成员读（须恰 2 = `cfg->rtgiDenoise` + `cfg->fsrTuning`；多一处就是热套了图形态的键）");
	CHECK_MESSAGE(countAll(wiring, "cfg->rtgiDenoise") == 1,
		"`cfg->rtgiDenoise` 读取不是恰一处：" << countAll(wiring, "cfg->rtgiDenoise"));
	CHECK_MESSAGE(countAll(wiring, "cfg->fsrTuning") == 1,
		"`cfg->fsrTuning` 读取不是恰一处：" << countAll(wiring, "cfg->fsrTuning"));
	CHECK_MESSAGE(countAll(wiring, "->value = rtgiDenoise") == 1,
		"rtgi 活值赋值那一行不在场或不止一处（生效值必须是回调搬进去的那份）");
	CHECK_MESSAGE(countAll(wiring, "->value = fsrTuning") == 1,
		"fsr 活值赋值那一行不在场或不止一处（生效值必须是回调搬进去的那份）");
	CHECK_MESSAGE(countAll(wiring, "loadRuntimeConfig") == 1,
		"runtime.lua 的解析入口不是恰一处（多处 = 同一个文件两个解析点）");
	// 门 = `diagnostics.config_reload`（出厂 false ⟹ 零行为变化，是三枚门关锚不动的根据）。
	CHECK_MESSAGE(countAll(wiring, "diagnostics().configReload") == 1,
		"热载总开关的早退不在场或不止一处：" << countAll(wiring, "diagnostics().configReload"));

	// ⑤ **日志口径**：成功那行必须逐枚点名四枚生效值，并且必须说"读数从第 3 帧起算"
	//    （帽子改小时历史长度下一帧被 min(len+1,cap) 自校正 ⟹ 头 1–2 帧是过渡帧）。
	//    为什么肯为一句措辞立判据：这条链是给扫参的人用的，而扫参的人只看日志——少一枚键名 =
	//    那一档到底生没生效读不出来（与"注入没生效"同形），少过渡帧那句 = 把过渡帧当稳态记账。
	// 债-204 后热载只剩六枚：少点名一枚 = 扫那一个档的人只能靠画面判断注入生没生效，
	// 而 extra=0（出厂档）与"没读进去"给出**完全相同**的画面（帽子不加）—— 日志是唯一的分界。
	for (std::string_view key : {"slow_history=", "fast_history=", "clip_gamma=", "sigma_luma=",
		"hitdist_meter_scale=", "confidence_extra="})
		CHECK_MESSAGE(wiring.find(std::string{key}) != std::string::npos,
			"热载成功那行没有点名生效值：" << key);
	CHECK_MESSAGE(wiring.find("第 3 帧起算") != std::string::npos,
		"热载日志没有写过渡帧口径（改值后前 1–2 帧历史长度在自校正）");
	// 同上：先落成 bool（doctest 只吃单个二元比较）。
	const bool failureWarn = wiring.find("解析失败") != std::string::npos
		&& wiring.find("保留旧值") != std::string::npos;
	CHECK_MESSAGE(failureWarn,
		"runtime.lua 解析失败那条 warn 没了（旧值必须保留、且要出声）");

	// ⑥ **默认值没有被搬到别处**：装配层与回调里不许凭空构造一份调参（填数 = 第二份真相源，
	//    与上一条用例对节点体立的是同一条红线，只是换了两个文件）。
	for (const std::pair<std::string_view, const std::string&> f :
		{std::pair<std::string_view, const std::string&>{"main_scene.cppm", scene},
		 {"main_wiring.cppm", wiring}}) {
		CHECK_MESSAGE(f.second.find("RtgiDenoiseTuning{") == std::string::npos,
			f.first << " 里凭空构造了一份调参（填数 = 第二份默认值真相源）");
	}
	// 载体装的是**入参**（`RtgiDenoiseLive{.value = rtgiDenoise}`）：按名填、只这一处。
	CHECK_MESSAGE(countAll(scene, "RtgiDenoiseLive{.value = rtgiDenoise}") == 1,
		"活值载体的创建点不是恰一处、或改成了位置聚合初始化（债-118 那个洞的形态）");
}


// ── P3（2026-11-18）真 mvZ + 历史置信度 + 置信度驱动的慢历史帽：**源树**契约 ──────────────────
//
// ## 为什么这一族只能钉文本（与 op27 的分工）
// 被钉的六件事实分别住在 `rtgi_denoise_pack` 的 mvZ/confidence 那两段、`rtgi_denoise_temporal` 的三条
// 深度式与 `slowCap`、`RtgiDenoise*` 三个节点体的 mapping 与 push 构造体、图侧两条 pass desc。
// 它们**全部在门后进图**（门 `rtgi.realtime` + `rtgi.denoise_shape` + `rtgi.denoise_split_tail`），
// `just test` 拿不到运行体；而"式子算得对不对"这件事已经由 **op27**（`denoiseHistoryConfidence`
// 的设备端探针，`tests/test_restir_gi_algebra.cppm`）在纯函数层钉了。
// 本用例因此**只钉接线与唯一来源**，不复述算式：钉的是
//   ① mvZ 的来源是**矩阵**给的预测，不是"历史减现值"（后者用历史判历史 = 循环定义）；
//   ② 四枚阈值只在 `rtgi_denoise_shape.slang` 定义一次，temporal 吃符号名；
//   ③ pack 的 mapping 真的覆盖了 `sceneTaa`（binding 30，mvZ 的来源），且只有 pack 一家要它；
//   ④ `specPath` 是**身份位**（构造期那个 bool），不是第二枚旋钮；
//   ⑤ 两路 temporal **共读同一张** `rtgi_denoise_viewz`（几何量与"哪一路"无关，两张 = 两份真相）；
//   ⑥ 出厂 `extra = 0` 那一档的帽子逐位是 `slowHistory`（机制在场而画面不变，是逐位锚的根据）；
//   ⑦ confidence **不读辐射**（只吃 prevZ / 预测 / 法向点积）。
// 这七条每一条都对应"编得过、跑起来画面能动、而没有任何端到端读数能归因"的形态。
TEST_CASE("P3 真 mvZ 与历史置信度源树契约：预测独立于历史 / 阈值单一来源 / 两路共读一张 viewz") {
	const std::string pack = stripComments(readShader("rtgi_denoise_pack.comp.slang"));
	const std::string temporal = stripComments(readShader("rtgi_denoise_temporal.comp.slang"));
	const std::string shape = stripComments(readShader("rtgi_denoise_shape.slang"));
	const std::string atrous = stripComments(readShader("rtgi_atrous.comp.slang"));
	const std::string impl = stripComments(readRepoFile("kdx/frame/gi/rtgi_denoise_impl.cppm"));
	const std::string denoiseDeco = stripComments(readRepoFile("kdx/scene/render_graph/render_graph_feature_compiler_plans_rtgi_denoise.cppm"));
	// 装配层那份**不剥注释**：lit 路径的实参写法本身就是判据的一部分（指定初始化 +
	// 行内注明语义），剥掉注释就只剩一串位置实参（债-118 那个洞的形态）。
	// 🔴 2026-11-19 噪点批起 temporal 有**两条完整路径**（门关/legacy 在 `main` 的 else 支、
	// 交付臂在 `denoiseTemporalBilinear`）。下面凡"某符号恰 N 处"的判据一律**按路径各判一次**：
	// 整文件数会把两路的同一组判据读成翻倍，而"某条路径整个漏掉"正好被另一条补上 ⟹ 假绿。
	const std::string legacyPath = denoiseLegacyPath(temporal);
	REQUIRE_MESSAGE(legacyPath.find("if (mvOk && depthOk && normalOk)") != std::string::npos,
		"切不到门关/legacy 那条时域路径（仪器坏了：判据会在空串上恒真）");
	const std::string bilPath = denoiseBilinearPath(temporal);
	REQUIRE_MESSAGE(bilPath.size() > 400, "切不到交付臂那条时域路径（签名改了要同步 helper）");
	std::string giApp = readRepoFile("kdx/app/render_features/main_gi.cppm");
	for (const std::pair<std::string_view, const std::string&> f :
		{std::pair<std::string_view, const std::string&>{"pack", pack},
		 {"temporal", temporal}, {"shape", shape}, {"atrous", atrous},
		 {"rtgi_denoise_impl", impl}, {"plans_rtgi_denoise", denoiseDeco}, {"main_gi", giApp}})
		CHECK_MESSAGE(!f.second.empty(), "读不到 " << f.first << "（判据会在空串上恒真）");

	// ── ① mvZ 的来源 = `prevViewProj`（矩阵），🔴 **不是** `h.a − curZ` ──
	// 为什么这是本刀最要紧的一条：用历史去判历史，任何"历史错了"的形态都被它自己抹平
	// （prevZ 与 curZ 来自同一条累积链，差恒小 ⟹ 深度判据恒过 ⟹ 拖影被"合法化"）。
	CHECK_MESSAGE(countAll(pack, "readTaaPrevViewProj") == 1,
		"pack 里 prevViewProj 的取用不是恰一处（0 处 = mvZ 又回到假值或历史差；2 处 = 两份预测）："
		<< countAll(pack, "readTaaPrevViewProj"));
	CHECK_MESSAGE(pack.find("prevViewDepth(prevClipFromWorld(") != std::string::npos,
		"prevViewZExpected 不再是「对本帧重建点 P 先乘 readTaaMotion()（ΔO 跳变 + 场景自旋复合）"
		"投到上一帧渲染空间，再乘 prevViewProj 取 .w」（漏 motion = 跳点帧天生错一个 ΔO，"
		"可见亮边的直接来源；口径错 = 拿 clip.z 冒充线性视深）");
	CHECK_MESSAGE(countAll(pack, "readTaaMotion()") == 1,
		"pack 里 readTaaMotion() 取用不是恰一处（漏乘 = 跳点帧 ΔO 没补；多处 = 重复平移）："
		<< countAll(pack, "readTaaMotion()"));
	const std::string mvSrcLine = lineWithToken(pack, "const float prevViewZExpected = valid");
	REQUIRE_MESSAGE(!mvSrcLine.empty(), "切不到 prevViewZExpected 那一行（判据会恒真）");
	CHECK_MESSAGE(mvSrcLine.find("g_history") == std::string::npos,
		"prevViewZExpected 那一行读了历史图（= 用历史判历史的循环定义）：" << mvSrcLine);
	// 唯一一处读历史 = confidence 的 `prevZ`，且它只准装进 `prevZ`（不准参与 mvZ）。
	const std::string histLine = lineWithToken(pack, "g_history.Load");
	REQUIRE_MESSAGE(!histLine.empty(), "pack 里没有 g_history 的读点（confidence 整条没接）");
	CHECK_MESSAGE(countAll(pack, "g_history.Load") == 1,
		"pack 读上一帧历史不是恰一处：" << countAll(pack, "g_history.Load"));
	CHECK_MESSAGE(histLine.find("prevZ") != std::string::npos,
		"那一处历史读点不再赋给 `prevZ`（换对象 = 上面那条反向判据的对象也没了）：" << histLine);
	// mvZ 的算式走 shape 的单一来源，两个实参**就是**那两枚具名量（各算一份 = 同一条链两把尺）。
	CHECK_MESSAGE(countAll(pack, "denoiseMotionVectorZ(prevViewZExpected, viewZLinear)") == 1,
		"pack 的 mvZ 不再是 `denoiseMotionVectorZ(prevViewZExpected, viewZLinear)` 这一处（换成手推差 = "
		"pack 与 temporal 两侧对 mvZ 的符号约定可以分家，而 temporal 那边是加法）");
	// 门关档直接读 `mvSample.z`；交付臂读**形参** `mvZ`（main 把同一个数传进去）。两条加法各一次
	// ⟹ mvZ 的语义解释处仍只有"那条加法"，只是两条路径各写一次。
	CHECK_MESSAGE(countAll(temporal, "prevViewDepthFromMotionZ(viewZCur, mvSample.z)") == 1,
		"门关档的 mvZ 加法消费点不是恰一处："
			<< countAll(temporal, "prevViewDepthFromMotionZ(viewZCur, mvSample.z)"));
	CHECK_MESSAGE(countAll(bilPath, "prevViewDepthFromMotionZ(viewZCur, mvZ)") == 1,
		"交付臂的 mvZ 加法消费点不是恰一处："
			<< countAll(bilPath, "prevViewDepthFromMotionZ(viewZCur, mvZ)"));
	CHECK_MESSAGE(countAll(temporal, "mvSample.z") == 2,
		"motion 的 `.z` 在 temporal 里的读者不再是恰两处（门关那次加法 + main 把同一个数传给"
		"交付臂那一次；第三处 = 第二个 mvZ 解释）：" << countAll(temporal, "mvSample.z"));

	// ── ② 四枚阈值只在 shape 定义一次；temporal 吃符号名，不留同值副本 ──
	for (std::string_view def : {"static const float kDenoiseDepthRelTol = 0.1;",
		 "static const float kDenoiseDepthEps = 1e-3;", "static const float kDenoiseNormalThreshold = 0.9;",
		 "static const float kDenoiseConfidencePower = 4.0;"})
		CHECK_MESSAGE(countAll(shape, std::string{def}) == 1,
			"阈值不在 shape 里恰定义一次（两份真相 = 改一处只生效一半）：" << def);
	// 🔴 temporal 里**不许**有旧名（`kDepthRelTol` 那族）副本：搬走之后留同值副本 = "看起来同步"，
	//   而换档时只改 shape 的人会看到画面只变一半。注意 `kDenoiseDepthRelTol` 不含子串 `kDepthRelTol`。
	for (std::string_view banned : {"kDepthRelTol", "kDepthEps", "kNormalThreshold",
		 "kConfidencePower"}) {
		CHECK_MESSAGE(temporal.find(banned) == std::string::npos,
			"temporal 里还留着旧阈值名（搬走后不许留副本）：" << banned);
		CHECK_MESSAGE(pack.find(banned) == std::string::npos,
			"pack 里还留着旧阈值名：" << banned);
	}
	// 正向半边：三条深度式各吃一次 `kDenoiseDepthRelTol` / `kDenoiseDepthEps`，法向那条两路共用一次。
	// 三条深度式各吃一次阈值，**两条路径各一组**（交付臂逐 tap 判，式子形状与门关那三条同表 ——
	// 含那条在交付臂**不可达**的欧氏支，留着是为了三条是一张表而不是各写一半，见 shader 那段注释）。
	CHECK_MESSAGE(countAll(legacyPath, "kDenoiseDepthRelTol") == 2,
		"门关路径里 `kDenoiseDepthRelTol` 不是三次（三条深度式各一次）："
		<< countAll(legacyPath, "kDenoiseDepthRelTol"));
	CHECK_MESSAGE(countAll(bilPath, "kDenoiseDepthRelTol") == 2,
		"交付臂路径里 `kDenoiseDepthRelTol` 不是三次（少一处 = 那条式子自己写 0.1 = 第二份真相）："
		<< countAll(bilPath, "kDenoiseDepthRelTol"));
	CHECK_MESSAGE(countAll(legacyPath, "kDenoiseDepthEps") == 2,
		"门关路径里 `kDenoiseDepthEps` 不是三次：" << countAll(legacyPath, "kDenoiseDepthEps"));
	CHECK_MESSAGE(countAll(bilPath, "kDenoiseDepthEps") == 2,
		"交付臂路径里 `kDenoiseDepthEps` 不是三次（少一处 = 某条丢了近场兜底，掠射/近相机面上整条"
		"判据退化）：" << countAll(bilPath, "kDenoiseDepthEps"));
	// 法向阈值两档**共用同一条**（不按路、不按格分叉）。
	CHECK_MESSAGE(countAll(legacyPath, "kDenoiseNormalThreshold") == 1,
		"门关路径的法向阈值不是恰一条：" << countAll(legacyPath, "kDenoiseNormalThreshold"));
	CHECK_MESSAGE(countAll(bilPath, "kDenoiseNormalThreshold") == 1,
		"交付臂路径的法向阈值不是恰一条（按格/按路分叉 = 同一个几何量两套接受率）："
		<< countAll(bilPath, "kDenoiseNormalThreshold"));
	// 别的 pass 不判深度（à-trous 只吃 σ_l 那两枚）。
	CHECK_MESSAGE(atrous.find("kDenoiseDepthRelTol") == std::string::npos,
		"à-trous 里出现了深度阈值（空间滤波不该判重投影）");

	// ── ③ pack 的 mapping 覆盖 `sceneTaa`，且只有 pack 一家要它 ──
	CHECK_MESSAGE(countAll(impl, "{\"sceneTaa\", HeapSlot{sceneData.taaSlot()}}") == 1,
		"sceneTaa 的 mapping 不是恰一处（0 处 = shader import 了 scene 而 mapping 没有这个名字 ⟹ "
		"烘映射时抛；2 处 = 第二份真相）：" << countAll(impl, "{\"sceneTaa\", HeapSlot{sceneData.taaSlot()}}"));
	CHECK_MESSAGE(countAll(impl, "sceneTaa") == 1,
		"impl 里 `sceneTaa` 的总出现数不再是 1（temporal **不 import scene**，它只读 pack 交的 viewz 图）");

	// ── ⑤ temporal 只读那一张 viewz（spec 链已摘，不存在 spec 专用那张）──
	CHECK_MESSAGE(denoiseDeco.find("kRtgiDenoiseViewZSpecName") == std::string::npos,
		"图侧出现了 spec 专用的 viewz 附件名（同一份几何两张图 = 两路的深度判据各信各的）");
	CHECK_MESSAGE(countAll(functionBody(denoiseDeco, "RgPassDesc rtgiDenoiseTemporalPassDesc("),
		"std::string{kRtgiDenoiseViewZName}") == 1,
		"temporal 那侧的 viewz 读边不是恰一条（两路共用同一个 desc 构造函数，所以**每路一条**、"
		"函数体内恰一处）");
	CHECK_MESSAGE(countAll(functionBody(denoiseDeco, "RgPassDesc rtgiDenoisePackPassDesc("),
		"std::string{kRtgiDenoiseViewZName}") == 1,
		"pack 那侧的 viewz 写边不是恰一条");
	CHECK_MESSAGE(countAll(impl, "resolveTemporalViewZSlot(") == 2,
		"viewz 描述符的领槽点不再是「定义 + 唯一调用」两处（第二处 = 第二份档位/别名逻辑）："
			<< countAll(impl, "resolveTemporalViewZSlot("));

	// ── ⑥ 出厂 extra=0 那一档：帽子逐位 = slowHistory（机制在场而画面不变）──
	// 这一组是"三档逐位锚 + 分通道档 E0 静态锚"在源树侧的根据：加成只准出现在分通道那一支、
	// 且乘子只有一处（快历史帽子跟着 conf 变 = 界与被约束的历史共用自由度）。
	// 两条路径各有一顶慢历史帽 ⟹ 乘子与钳制**每档恰一处**（同档两处 = 帽子分家 / 第二处放行 NaN）。
	CHECK_MESSAGE(countAll(legacyPath, "* confidence") == 1,
		"门关路径的 confidence 乘子不是恰一处：" << countAll(legacyPath, "* confidence"));
	CHECK_MESSAGE(countAll(bilPath, "* confidence") == 1,
		"交付臂路径的 confidence 乘子不是恰一处：" << countAll(bilPath, "* confidence"));
	CHECK_MESSAGE(countAll(legacyPath, "denoiseConfidenceOrZero") == 1,
		"门关路径的 conf 钳制不是恰一处：" << countAll(legacyPath, "denoiseConfidenceOrZero"));
	CHECK_MESSAGE(countAll(bilPath, "denoiseConfidenceOrZero") == 1,
		"交付臂路径的 conf 钳制不是恰一处（同档多处 = 有第二处把 NaN 放行）："
		<< countAll(bilPath, "denoiseConfidenceOrZero"));
	CHECK_MESSAGE(countAll(temporal, "fastCap") == 0,
		"快历史也长出了自己的置信度帽子（红线 ③：界必须比被约束的历史快，跟着 conf 走就断了）");
	// 门关/外部档的 conf 是**常数 1.0**（不是 0，也不是未初始化）：extra 出厂 0 ⟹ 那一支整条无效，
	// 但形状必须仍是"有值且有限"，否则将来有人把 extra 打开时门关档直接 NaN。
	CHECK_MESSAGE(lineWithToken(temporal, ": 1.0;").empty() == false,
		"门关/外部档的 confidence 不再是常数 1.0（那一支丢了 = conf 变量在未定义分支上）");

	// ── ⑦ confidence 不读辐射（三个实参全是几何量）──
	const std::string confCall = lineWithToken(pack, "confidence = denoiseHistoryConfidence(");
	REQUIRE_MESSAGE(!confCall.empty(), "切不到 confidence 那一行调用（判据会恒真）");
	CHECK_MESSAGE(countAll(pack, "denoiseHistoryConfidence(") == 1,
		"pack 里 denoiseHistoryConfidence 的调用不是恰一处：" << countAll(pack, "denoiseHistoryConfidence("));
	CHECK_MESSAGE(confCall.find("prevZ, prevViewZExpected, dot(n, nPrev)") != std::string::npos,
		"三个实参不再是「历史线性视深、矩阵预测、法向点积」：" << confCall);
	for (std::string_view lum : {"cur", "g_fixed", "radiance"})
		CHECK_MESSAGE(confCall.find(std::string{lum}) == std::string::npos,
			"confidence 那一行读了辐射量「" << lum << "」（🔴 它必须**纯几何**：噪声进去 = 帽子跟着"
			"噪声抖 = 闪烁，而 `pow(…,4)` 会把这份抖动放大成时域走样）");
}

// ── P4a（2026-11-19）：湿面 spec 后置滤波的源树契约 ─────────────────────────────────────────
TEST_CASE("denoise 自研尾历史判据源树契约：首帧 / 换代 / 相机跳切 / 按路四条缺一即红") {
	const std::string impl = stripComments(readRepoFile("kdx/rtgi_denoise_impl.cppm"));
	CHECK_MESSAGE(impl.find("void RtgiDenoiseTemporal::record(") != std::string::npos,
		"读不到 rtgi_denoise_impl.cppm 的 RtgiDenoiseTemporal::record（判据会在空串上恒真）");
	// 只准管 record 的函数体：同文件里 pack / unpack 的 record 与三个构造体都不许污染这条判据
	// （按签名切体，先例 = 「restir 节点体的输入名单」那条）。
	const std::string body = functionBody(impl, "void RtgiDenoiseTemporal::record(");
	REQUIRE_MESSAGE(!body.empty(), "切不到 RtgiDenoiseTemporal::record 的函数体");

	// ① 组合那一行：四个操作数**必须同时在**，而且必须是**三枚 `&&`**。
	const std::string combo = lineWithToken(body, ".historyValid =");
	REQUIRE_MESSAGE(!combo.empty(), "record 里找不到 `.historyValid =` 那一行");
	CHECK_MESSAGE(combo.find("frameIndex") != std::string::npos,
		"首帧那半条没了（换代判据在构造期就记了基准，第 0 帧没有上一帧）：" << combo);
	CHECK_MESSAGE(combo.find("histChanged") != std::string::npos,
		"generation 换代那半条没了（resize 后把未定义内容当历史）：" << combo);
	CHECK_MESSAGE(combo.find("cameraOk") != std::string::npos,
		"相机跳切那半条没了 = 本刀修的病（跳切帧把另一个视图当历史混进 EMA）：" << combo);
	// 🔴 P2b（2026-11-18）：原来这里的**第四枚** `withHistory`（"这一路到底有没有历史"）连同它的
	//   形参一起删了——spec 那一路现在有自己的四张 `_spec` 历史，两路都有历史 ⟹ 那枚 bool 恒真。
	//   留一枚恒真的门位 = 给一个不可达状态写静默语义，比删掉它更坏。
	//   "本路读的是哪四张"从此住在 `record` 的换代循环里（读成员 `histNames`），判据挪到下面 ①′。
	CHECK_MESSAGE(combo.find("withHistory") == std::string::npos,
		"`withHistory` 回来了：两条路都有历史，这枚门位恒真（不可达状态的静默语义）：" << combo);
	// 算子也钉（见上面文件头那条变异红线：`&&` → `||` 时"操作数都在"会全绿）。
	CHECK_MESSAGE(countAll(combo, "&&") == 2, "组合不再是两枚 `&&`：" << combo);
	const bool noOr = combo.find("||") == std::string::npos;
	CHECK_MESSAGE(noOr, "组合里出现了 `||`（那是「任一作废就丢历史」，反方向的同一个病）：" << combo);
	// 反向半边：旧名字 `histSameImage` 不许回来（B2 起判据收口到 `historyGenerationAdvanced`
	// 的 `histChanged`）。只判"含 cameraOk"的话，有人把整行改回旧式、另塞一个没人读的
	// cameraOk 局部量，① 的三条都还能过。
	const bool noLegacy = combo.find("histSameImage") == std::string::npos;
	CHECK_MESSAGE(noLegacy, "旧式 `histSameImage` 判据回来了：" << combo);

	// ①′ **换代循环按成员 `histNames` 读历史**（债-204 后只有 diffuse 一路，但按名读
	// 仍是机器判据：写死全局名单会让"哪四张历史"这件事出现第二份真相）。
	CHECK_MESSAGE(body.find("histNames[i]") != std::string::npos,
		"record 的换代循环不再按成员 `histNames` 读");
	CHECK_MESSAGE(body.find("kRtgiDenoiseHistNames[") == std::string::npos,
		"record 里直接写了全局名单（换代的名单出现第二份）");
	// 构造期那张表也不再按路选（spec 链已摘）：denoiseHistSpecs() 无参，
	// ensureTemporalHistories 只收 extent；选表逻辑仍然只有一处。
	const std::string ctorBody = functionBody(impl, "RtgiDenoiseTemporal::RtgiDenoiseTemporal(");
	REQUIRE_MESSAGE(!ctorBody.empty(), "切不到 RtgiDenoiseTemporal 的构造体");
	const std::string histFnBody = functionBody(impl, "TemporalHistTargets ensureTemporalHistories(");
	REQUIRE_MESSAGE(!histFnBody.empty(), "切不到 ensureTemporalHistories 的函数体（判据会恒真）");
	CHECK_MESSAGE(histFnBody.find("denoiseHistSpecs()") != std::string::npos,
		"领历史那张表不再经 denoiseHistSpecs()（名单出现第二份）");
	CHECK_MESSAGE(ctorBody.find("ensureTemporalHistories(rtCache, halfExtent)")
			!= std::string::npos,
		"构造体不再把 extent 传给领历史那条 helper（自己再选一次表 = 第二份选表逻辑）");
	CHECK_MESSAGE(countAll(impl, "denoiseHistSpecs()") == 2,
		"`denoiseHistSpecs()` 的出现数不是「定义 + 唯一调用」两处："
			<< countAll(impl, "denoiseHistSpecs()"));

	// ② `cameraOk` 的来源必须**就是** scene data 的 CPU 侧事件位集（帧首 taaSystem 写的那一份，
	//    B2 起与 TAA/ReSTIR/FSR 同源），而不是在节点体里另造一份跳切阈值——
	//    那是同一个算法的第二份真相（两份阈值迟早对"什么算跳切"给出不一致的答复）。
	const std::string camLine = lineWithToken(body, "cameraOk =");
	REQUIRE_MESSAGE(!camLine.empty(), "record 里找不到 `cameraOk =` 那一行");
	const bool fromScene = camLine.find("invalidatesTemporalHistory(") != std::string::npos
		&& camLine.find("sceneData") != std::string::npos
		&& camLine.find("historyEvents()") != std::string::npos;
	CHECK_MESSAGE(fromScene,
		"cameraOk 不是 invalidatesTemporalHistory(sceneData.historyEvents())"
		"（跳切判据只准有一份）：" << camLine);

	// ③ 🔴 这一刀的**边界**：接的是 CPU 侧那一位，**不是**给 temporal 绑 scene data 描述符。
	//    走错成后者的两种现场：① 多映射一条 SPV 里没声明的描述符 = VVL 报布局不符（响亮，但要
	//    真设备）；② 顺手把 shader 改成 import scene = `tests/test_compute_bindings.cppm` 那条
	//    「temporal 不该 import scene」红。这里补第三道：装配体里连"取头区槽"这个动作都不许出现，
	//    在 `just test`（无设备、毫秒级）就拦住，不必等 VVL。
	const std::string ctor = functionBody(impl, "RtgiDenoiseTemporal::RtgiDenoiseTemporal(");
	REQUIRE_MESSAGE(!ctor.empty(), "切不到 RtgiDenoiseTemporal 的构造函数体");
	const bool noHeaderSlot = ctor.find("headerSlot") == std::string::npos;
	const bool noSceneHeader = ctor.find("sceneHeader") == std::string::npos;
	CHECK_MESSAGE(noHeaderSlot,
		"temporal 的装配体里出现 headerSlot（本 pass 不领 scene data 描述符）");
	CHECK_MESSAGE(noSceneHeader,
		"temporal 的装配体里出现 sceneHeader（SPV 里没有这条声明，多映射 = 布局不符）");
}

// ── 递归历史第一刀（2026-11-15，`docs/denoiser_mechanism_spec.md` §2）的**接线**锚点 ──────────
//
// ## 这一刀改的是「哪张图进历史」，所以判据只能钉在接线上
//
// 规格的 §2 只授权一件事：temporal 的**颜色历史**改读上一帧 à-trous 第 0 轮的输出。它没有新的
// 逐像素算式可测（所以这一族**没有**对应的设备探针——探针测的是纯函数，这里没改纯函数），
// 而它的失效形态恰好全是本仓登记过的那种**不响亮**错：
//  · 源接回 accum（= 本刀被静默关掉）：图合法、两端同格式同 extent、hist 仍有写者 ⟹ 编译期⑤、
//    VVL、三枚锚全都不响，只有统计读数回到 before；
//  · `.a` 忘了透传 viewZ：历史里 `prevZ` 恒 1.0 ⟹ 每帧判"历史不可用" ⟹ **看起来完全没接历史**，
//    而这条在画面上与"递归没用"同形（分不清是机制不成立还是接错线 ⟹ 那批读数全部作废）；
//  · 矩历史跟着滤：`var = m2 − m1²` 两条矩不同口径 = §6.1.0.5 那笔账（白墙 p99 0.789→1.598）。
// ⟹ 三条各钉一半，两侧（图侧数据 + shader/节点体文本）都要有，缺一侧就有一种错形没人管。
// 数值与图像那一半在 `git:docs/denoise_shape_plan.md` §6.1.0.14（主指标 + 六列守卫 + 三刀变异）。
//
// ## 变异红线（本用例的"红点"清单，逐条真跑过，读数 → 同一节）
//  · 把 commit 第一条的源改回 `kRtgiDenoiseAccumName` → ① 的第一条红（反向半边）；
//  · 把 `atrousOutCarriesViewZ` 的 `round` 比较换成写死的 `1u` → ① 的最后一条红（两侧不同源）；
//  · 把 à-trous 的 `.a` 改回常数 1.0（或把门写死 `true`）→ ② 红；
//  · 把天空分支写成 `float4(0,0,0,1)` → ③ 红（历史里那格 `prevZ = 1.0` 冒充有效深度）；
//  · 把 `g_history2` 换成 `histSlots[0]` 或把 commit2 的源换成滤过的图 → ④ 红。
TEST_CASE("denoise 自研尾递归历史源树契约：颜色历史 = à-trous 第 0 轮输出 / 那一轮的 .a 带 viewZ / 矩历史 = 未滤波 accum2") {
	const std::string deco = stripComments(readRepoFile("kdx/scene/render_graph/render_graph_feature_compiler_plans_rtgi_denoise.cppm"));
	const std::string graph = stripComments(readRenderGraphSource());
	const std::string dn = stripComments(readRepoFile("kdx/rtgi_realtime_denoise.cppm"));
	const std::string impl = stripComments(readRepoFile("kdx/rtgi_denoise_impl.cppm"));
	const std::string atrous = stripComments(readShader("rtgi_atrous.comp.slang"));
	const std::string temporal = stripComments(readShader("rtgi_denoise_temporal.comp.slang"));
	// 读空 = 「必须不含」那几条全部假通过（本文件 repoPath 那条注释点名的同一个洞）。
	CHECK_MESSAGE(!deco.empty(), "读不到 plans_rtgi_denoise（判据会在空串上恒真）");
	CHECK_MESSAGE(!graph.empty(), "读不到 render_graph 接口面（主接口 + :model）");
	CHECK_MESSAGE(!dn.empty(), "读不到 rtgi_realtime_denoise.cppm");
	CHECK_MESSAGE(!impl.empty(), "读不到 rtgi_denoise_impl.cppm");
	CHECK_MESSAGE(!atrous.empty(), "读不到 rtgi_atrous.comp.slang");
	CHECK_MESSAGE(!temporal.empty(), "读不到 rtgi_denoise_temporal.comp.slang");

	// ── ① 颜色历史 = à-trous **第 0 轮**的输出（图侧那条 commit 三元组是唯一落点）──
	const std::string commitRow = lineWithToken(deco, "kRtgiDenoiseCommitPassName,");
	REQUIRE_MESSAGE(!commitRow.empty(), "切不到 kRtgiDenoiseCommits 里颜色历史那一条三元组");
	CHECK_MESSAGE(commitRow.find("rtgiDenoiseRecursionOutName()") != std::string::npos,
		"颜色历史的源不再是「递归那一轮的输出」（本刀整体静默失效）：" << commitRow);
	CHECK_MESSAGE(commitRow.find("kRtgiDenoiseHistName") != std::string::npos,
		"颜色历史的目的端不再是 rtgi_denoise_hist（换代判据那张名单就不覆盖了）：" << commitRow);
	// 🔴 反向半边：源**不许**是 accum。只判"含 RecursionOutName"的话，"两条源都挂上"
	// 或"换回 accum 又另塞一个没人读的常量"都能过，而那正是本刀被静默关掉的形态。
	CHECK_MESSAGE(commitRow.find("kRtgiDenoiseAccumName") == std::string::npos,
		"颜色历史的源里出现了 accum = 递归被接回原处（= 本刀不存在，而图上没有任何一条会红）："
			<< commitRow);
	// 名字与轮次**同一个来源**：装饰器给的源必须真的取自接线表第 kRtgiDenoiseRecursionRound 轮。
	const std::string outFn = functionBody(graph, "std::string_view rtgiDenoiseRecursionOutName()");
	REQUIRE_MESSAGE(!outFn.empty(), "切不到 rtgiDenoiseRecursionOutName() 的函数体");
	CHECK_MESSAGE(outFn.find("kRtgiAtrousStages[kRtgiDenoiseRecursionRound].outName")
		!= std::string::npos,
		"递归的源不再由接线表现取（另写一份附件名 = 加/换轮次时必有一侧漏改）：" << outFn);
	CHECK_MESSAGE(lineWithToken(graph, "kRtgiDenoiseRecursionRound =").find("0u")
		!= std::string::npos,
		"kRtgiDenoiseRecursionRound 不再是 0u（规格 §2 授权的是第 0 轮；要换轮次要连规格一起改）");

	// 节点体这一侧的 `.a` 档必须吃**同一枚**常量（两侧各写一个字面量 0 = 改轮次只改一半，
	// 现场是进历史那张图的 `.a` 塌回 1.0，而画面照动）。
	const std::string alphaFn = functionBody(dn, "bool atrousOutCarriesViewZ(");
	REQUIRE_MESSAGE(!alphaFn.empty(), "切不到 atrousOutCarriesViewZ 的函数体");
	CHECK_MESSAGE(alphaFn.find("kRtgiDenoiseRecursionRound") != std::string::npos,
		"节点体的轮次判据不吃 kRtgiDenoiseRecursionRound = 与装饰器不同源（本刀最隐蔽的一种接错）");
	CHECK_MESSAGE(alphaFn.find("denoiseShape") != std::string::npos,
		"门没了 = legacy 尾与出厂档的第 0 轮也会改 `.a`（那一档那条 commit 根本不在图里）");
	CHECK_MESSAGE(lineWithToken(dn, ".outAlphaViewZ =").find("outAlphaViewZ")
		!= std::string::npos,
		"record 不再把决定值填进 push（决定点成了没人消费的装饰）");

	// ── ② 那一轮输出的 `.a` 透传 viewZ（否则 temporal 的深度判据读到常数 1.0 ⟺ 历史全判死）──
	CHECK_MESSAGE(atrous.find("push.outAlphaViewZ != 0u ? m1C.a : 1.0") != std::string::npos,
		"à-trous 的 `.a` 两档没了：门开档第 0 轮必须透传中心格 g_m1.a（= accum 写的本帧 viewZ）");
	CHECK_MESSAGE(atrous.find("g_out[tid.xy] = float4(sum / sumW, outA);") != std::string::npos,
		"滤波结果的写回不再吃那个两档值（上面那行成了没人读的表达式）");
	// 反向半边：旧的常数 1.0 写回不许回来（包括"新加一条但旧的那条还在最后"这种覆盖形态）。
	CHECK_MESSAGE(atrous.find("g_out[tid.xy] = float4(sum / sumW, 1.0);") == std::string::npos,
		"常数 1.0 的写回回来了 = 颜色历史的 `.a` 又变成常数（每帧判死历史，且没有任何断言会响）");

	// ── ③ 天空/无效格仍写全零（`.a = 0` = 下一帧 `prevZ > 0` 自动拒掉那格，与既有历史同口径）──
	const std::string atrousMain
		= functionBody(atrous, "void main<S : IEdgeStop>(uint3 tid : SV_DispatchThreadID)");
	REQUIRE_MESSAGE(!atrousMain.empty(), "切不到 rtgi_atrous.comp.slang 的 main 体");
	CHECK_MESSAGE(atrousMain.find("g_out[tid.xy] = float4(0.0, 0.0, 0.0, 0.0);")
		!= std::string::npos,
		"天空分支不再写全零（历史里那格会带一个非零 viewZ / 上一帧颜色冒充有效样本）");
	CHECK_MESSAGE(countAll(atrousMain, "0.0, 0.0, 0.0, 1.0") == 0,
		"天空分支出现 `.a = 1` 的写回（storage image 不逐帧清，那格会被下一帧当活历史）");

	// ── ④ 矩历史 = **未滤波**的 accum2（本刀不许跟着递归走；SVGF 的矩历史 = 未滤波积分矩）──
	const std::string commit2Row = lineWithToken(deco, "kRtgiDenoiseCommit2PassName,");
	REQUIRE_MESSAGE(!commit2Row.empty(), "切不到 kRtgiDenoiseCommits 里矩历史那一条三元组");
	const bool momentPair = commit2Row.find("kRtgiDenoiseAccum2Name") != std::string::npos
		&& commit2Row.find("kRtgiDenoiseHist2Name") != std::string::npos;
	CHECK_MESSAGE(momentPair, "矩历史的源/目的不再配成 accum2→hist2：" << commit2Row);
	for (std::string_view filtered : {std::string_view{"rtgiDenoiseRecursionOutName"},
			std::string_view{"kRtgiAtrousAName"}, std::string_view{"kRtgiDiffuseName"}})
		CHECK_MESSAGE(commit2Row.find(filtered) == std::string::npos,
			"矩历史的源里出现了滤过的那张图 = 把 `var = m2 − m1²` 的两条矩再次分口径"
			"（§6.1.0.5 那笔账）：" << commit2Row);
	// shader 侧：二阶矩那条历史**不吃**任何 clamp（B 刀那条红线在递归与 M2 之后都仍然成立；
	// 界的来源换过一次，"m2 不许被自己钳小"这条理由一个字没变）。
	CHECK_MESSAGE(temporal.find("accum2 = lerp(m2Cur, g_history2.Load(int3(prevPx, 0)), 1.0 - alpha);")
		!= std::string::npos,
		"二阶矩那条不再是「本帧 m2Cur + g_history2 原样混」：矩历史被卷进了 clamp 或递归");
	// 节点体侧：两枚历史槽不许互换（颜色历史喂矩、矩喂颜色 = 一个 L 的 EMA 去喂 L² 的差）。
	// ⚠ P3 起 pack 里也有一条 `"g_history",`（读上一帧历史算 confidence），所以锚点必须带上
	//   temporal 那一侧的**取值**（`histSlots[0]`），不能只按变量名找行——只按名字找的话，
	//   lineWithToken 会先撞上 pack 那条，判据当场失真（本项目抓过的"数错分母"同型形态）。
	CHECK_MESSAGE(lineWithToken(impl, "\"g_history\", HeapSlot{histSlots[0]}").empty() == false,
		"g_history 不再绑第一张历史（= 颜色历史那条 blit 的落点）");
	CHECK_MESSAGE(lineWithToken(impl, "\"g_history2\",").find("histSlots[1]") != std::string::npos,
		"g_history2 不再绑第二张历史（两条历史一互换，画面能动而没有任何断言会红）");

	// ── ⑤ 本刀的边界：alpha 只吃**帧数**，不吃历史来源 ──
	// 这一条在 M2 之后**换了形态但没换语义**：M1 那一刀单独跑时它钉的是"alpha 一字未动"
	// （`max(alphaBase, 1/n)`），M2 把 alpha 改成线性的 `1/n` 是**授权**的复合（双速 + 裁剪 +
	// 线性权重是同一条机制的三半，见 `docs/denoiser_mechanism_spec.md` §4.1）——但"alpha 与
	// 历史由谁写**无关**"这条没变：递归之后不许说"滤过的历史可以更信"而偷偷调权重，
	// §6.1.0.9/9b/10 那三批"按下葫芦浮起瓢"就是这么来的。
	// 两条 alpha（慢/快）与两条帽子的逐条锚点在「denoise 自研尾双速历史源树契约」⑦，
	// 核形/半径/轮数/四枚阈值在 atrous 那批锚，这里只钉"来源与权重解耦"这一条。
	CHECK_MESSAGE(temporal.find("const float alpha = 1.0 / historyLen;") != std::string::npos,
		"alpha 不再只吃帧数（回到 max(alphaBase, …) 或乘进 confidence/来源判据 = 递归与权重的读数再次分不开）");
}

// ── 自研去噪尾的 **M3 缩核**（2026-11-16）源树契约 ──────────────────────────────────────
//
// ## 为什么又是源树对账
// 被测的事实是"**门开档的第 2 轮不滤波、legacy 尾的第 2 轮照旧滤波**"——两档共用同一份 SPV、
// 同一张接线表，差别只在一枚 push 位与它唯一的决定点。它没有单帧可判的数值特征（拷贝轮的输出
// 与上一轮逐位相同，画面上只是"少糊了一点"），而设备侧要判"legacy 恒 0"得跑两档对照。
// 所以这里钉三件事：①决定点的**门在前**（legacy 逐位不变的唯一机器落点）；②拷贝分支的**位置**
// 在所有采样之前（否则"省"不成立，而画面完全一样）；③轮数常量与接线表的界（0 轮/越界两种
// 静默错）。先例 = 上面「递归历史源树契约」与「双速历史源树契约」。
TEST_CASE("denoise 尾 M3 缩核源树契约：拷贝档只吃门与轮数常量 / 分支在任何采样之前 / legacy 恒 0") {
	const std::string atrous = stripComments(readShader("rtgi_atrous.comp.slang"));
	const std::string dn = stripComments(readRepoFile("kdx/rtgi_realtime_denoise.cppm"));
	const std::string graph = stripComments(readRenderGraphSource());
	CHECK_MESSAGE(!atrous.empty(), "读不到 rtgi_atrous.comp.slang（判据会在空串上恒真）");
	CHECK_MESSAGE(!dn.empty(), "读不到 rtgi_realtime_denoise.cppm");
	CHECK_MESSAGE(!graph.empty(), "读不到 render_graph 接口面（主接口 + :model）");

	// ① **轮数常量在 render_graph**（与 kRtgiAtrousStages / kRtgiDenoiseRecursionRound 同一族事实），
	//    且带上下界的 static_assert：0 = 门开档三轮全拷贝（等于把空间滤波整条关掉，还留着
	//    M1 的递归把"没滤过"的图当历史），> 表长 = 一轮都没缩（本刀不存在）。两种都不报错。
	const std::string roundsLine = lineWithToken(graph, "kRtgiDenoiseAtrousRounds =");
	REQUIRE_MESSAGE(roundsLine.find("kRtgiDenoiseAtrousRounds = 2u") != std::string::npos,
		"denoise 臂滤波轮数不再是 2（M3 授权的是 5×5×2 = step 1,2）：" << roundsLine);
	CHECK_MESSAGE(graph.find("static_assert(kRtgiDenoiseAtrousRounds >= 1u") != std::string::npos,
		"轮数下界的 static_assert 没了（0 轮 = 门开档完全不滤波，而图上一条断言都不会红）");

	// ② 决定点：**门必须排在轮数前面**，且只吃上面那枚常量。
	const std::string copyFn = functionBody(dn, "bool atrousRoundIsCopyOnly(uint32_t round, bool denoiseShape)");
	REQUIRE_MESSAGE(!copyFn.empty(), "切不到 atrousRoundIsCopyOnly 的函数体");
	const bool gateFirst = copyFn.find("if (!denoiseShape)") != std::string::npos
		&& copyFn.find("if (!denoiseShape)") < copyFn.find("kRtgiDenoiseAtrousRounds");
	CHECK_MESSAGE(gateFirst,
		"legacy 尾的门不再是第一道（= legacy/出厂档的三轮 à-trous 可能被卷进缩核，逐位锚的前提没了）");
	CHECK_MESSAGE(copyFn.find("kRtgiDenoiseAtrousRounds") != std::string::npos,
		"决定点不吃 kRtgiDenoiseAtrousRounds（改轮数只改一半）：" << copyFn);
	// 🔴 反向半边：判据必须是 `round >= 轮数`，不是硬编码最后一轮的下标（加一轮时新轮会漏缩）。
	CHECK_MESSAGE(copyFn.find("round >=") != std::string::npos,
		"轮次判据不是 `round >= 轮数`（硬编码下标 = 接线表加一轮时必漏新轮）：" << copyFn);

	// ③ 决定值真的走满两条路：构造期记进成员、record 抄进 push。
	CHECK_MESSAGE(lineWithToken(dn, "copyOnly = atrousRoundIsCopyOnly(").find("round, denoiseShape")
		!= std::string::npos,
		"构造期不再由决定点定 copyOnly（成员成了可被随手改写的数）");
	CHECK_MESSAGE(lineWithToken(dn, ".copyOnly =").find("copyOnly,") != std::string::npos,
		"record 不再把决定值填进 push（决定点成了没人消费的装饰）");

	// ④ shader 侧：拷贝分支存在、**在任何一次 Load 之前**、且只写中心格那一枚值。
	const size_t branch = atrous.find("if (push.copyOnly != 0u)");
	REQUIRE_MESSAGE(branch != std::string::npos, "à-trous 里没有 copyOnly 分支（本刀在 shader 侧不存在）");
	const size_t firstLoad = atrous.find("g_depth.Load");
	REQUIRE_MESSAGE(firstLoad != std::string::npos, "读不到 depth 那次 Load（次序判据的锚没了）");
	CHECK_MESSAGE(branch < firstLoad,
		"拷贝分支排在采样之后 = 4 张图的 Load 一个都没省（M3 的花费还在、收益没了，而画面一模一样）");
	// 🔴 `substr(起点, **长度**)`：长度必须是 `终点 - 起点`。写成 `substr(branch, find(...))`
	//    （把绝对下标当长度）会一路切到文件尾 ⟹ 反向半边「分支里不许出现 exp( / sumW」恒红，
	//    而正向半边（含 g_prev.Load）照样绿 —— 实测踩过，报出来是"拷贝分支里有 exp("这种假话。
	const std::string branchBody = atrous.substr(branch, atrous.find("return;", branch) - branch);
	CHECK_MESSAGE(branchBody.find("g_prev.Load(int3(px, 0))") != std::string::npos,
		"拷贝分支抄的不是本轮输入自己（= 它不再是逐字节拷贝）：" << branchBody);
	// 🔴 反向半边：分支里不许出现权重/累加/天空写零——出现任何一种就说明它不是"拷贝"，
	//    而是"另一种滤波"，那 M3 的读数（帧内足迹 5→9）就不成立。
	for (std::string_view banned : {"exp(", "sumW", "sum +=", "float4(0.0"})
		CHECK_MESSAGE(branchBody.find(banned) == std::string::npos,
			"拷贝分支里出现了 " << banned << "（它必须是一读一写，不是第三种滤波）");

	// ⑤ 三轮的**图拓扑**没动：接线表仍是三条、最后一轮仍是 `rtgi_diffuse` 的写者。
	//    （摘 pass 是另一刀的裁决，本刀只让那一轮退化；这条钉的是「别顺手把 pass 删了」。）
	CHECK_MESSAGE(graph.find("std::array<RtgiAtrousStage, 3> kRtgiAtrousStages") != std::string::npos,
		"à-trous 接线表不再是三轮（M3 只改「每轮干什么」，不改图拓扑）");
	CHECK_MESSAGE(graph.find(".outName = kRtgiDiffuseName") != std::string::npos,
		"最后一轮不再是 rtgi_diffuse 的写者（拷贝档也得有人写交付图）");
}

// ── 自研去噪尾的 **σ_l 逐像素尺度（1/√A）**（2026-11-16）源树契约 ───────────────────────────
//
// ## 为什么这也是一条源树对账
// 被测的事实是「**denoise 尾的 σ_l 尺度 = 逐像素 `1/√max(A,1)`，A 读 `rtgi_denoise_len.r`；legacy 尾与
// 出厂档尺度恒 1.0 且一次都不碰那张图**」。它没有单帧可判的数值特征（门关那一枚 push 位恒 0，
// 画面上什么都不变，像素锚只会绿——而绿证明不了"以后也绿"），门开那条交付路径又**没有逐位锚**
// （§6.1.0.15 起就记着这条既有缺口），所以判点落在源树上，钉五件事：
// ① 两侧决定点**都只认门**：`rtgiAtrousLenName`（图边 + 领不领槽）与 `atrousLumaSigmaCalibrated`
//    （push 位）各自第一行就是 `if (!denoiseShape)`；节点体在门关把描述符**别名**到本轮 `g_m1`
//    （SPV 无条件声明 binding 6，mapping 必须覆盖它），装饰器在门关**不发**那条读边；
// ② 尺度**来自 A**：`g_len` 的 `.r` 进 `1.0 / sqrt(max(…, 1.0))`，且 `sigmaL` 吃这个尺度；
// ③ **A=1 退化成 1.0**：尺度式里 clamp 的下界是字面 `1.0`（`1/√max(1,1)` 逐位 = 门关档的尺度），
//    且门关档的尺度变量初值就是 `1.0`；
// ④ **legacy 不读 len**：全文只有一处 `g_len.Load`，而它在 push 位的 `if` **之后**、中间不跨 `}`；
// ⑤ **0.25 不许回来**：`kSigmaLumaKCalib` 与 `0.25` 在剥注释的 shader 全文里都不许在场
//    （上一批的全局标定值已被 ② 取代，留着 = 同一个物理量两份真相，项目哲学第 1 条）。
//    ⚠ 2026-11-17 同一处又搬走一样东西：**K 本身**（旧名 `kSigmaLumaKLegacy = 1.0`）进了配置
//    （`rtgi.denoise.sigma_luma` → push 的 `sigmaLumaK`）。本用例因此只钉「shader 里不许有 K 的
//    具名常量」加上 ② 的「σ_l 那一行真的吃 push」；**那个数**（出厂 1.0）归
//    `test_scene_config.cppm` 的成员默认与出厂 lua 对账钉。三处各钉一件，不重不漏。
// 先例 = 上面「denoise 尾 M3 缩核源树契约」与「递归历史源树契约」；上一批（全局 0.25）的同名锚见
// git 里的「σ_l 尺度标定源树契约」。
TEST_CASE("denoise 尾 σ_l 逐像素 1/√A 源树契约：门只认门 / 尺度来自 A / A=1 退化 1.0 / 门关不读 len / 0.25 不回来") {
	const std::string atrous = stripComments(readShader("rtgi_atrous.comp.slang"));
	const std::string dn = stripComments(readRepoFile("kdx/frame/gi/rtgi_realtime_denoise.cppm"));
	const std::string graph = stripComments(readRenderGraphSource());
	const std::string deco = stripComments(readRepoFile("kdx/scene/render_graph/render_graph_feature_compiler_plans_rtgi_passes.cppm"));
	CHECK_MESSAGE(!atrous.empty(), "读不到 rtgi_atrous.comp.slang（判据会在空串上恒真）");
	CHECK_MESSAGE(!dn.empty(), "读不到 rtgi_realtime_denoise.cppm");
	CHECK_MESSAGE(!graph.empty(), "读不到 render_graph 接口面（主接口 + :model）");
	CHECK_MESSAGE(!deco.empty(), "读不到 plans_rtgi_passes");

	// ①a **图边/领槽**那一侧的决定点：门关返回空串，门开只准返回那一枚契约常量。
	const std::string lenFn = functionBody(graph, "rtgiAtrousLenName(bool denoiseShape)");
	REQUIRE_MESSAGE(!lenFn.empty(), "切不到 rtgiAtrousLenName 的函数体");
	const size_t lenGate = lenFn.find("if (!denoiseShape)");
	const bool lenGateFirst = lenGate != std::string::npos && lenGate < lenFn.find("return");
	CHECK_MESSAGE(lenGateFirst,
		"len 决定点的门不再是第一道（= 门关会去领一张根本不存在的图 / 挂一条没人申报的附件的边）："
		<< lenFn);
	CHECK_MESSAGE(lineWithToken(lenFn, "return {};").find("return {};") != std::string::npos,
		"门关不再返回空串（空串 = 装饰器不发边 + 节点体别名到 g_m1，两边都靠它）");
	CHECK_MESSAGE(lineWithToken(lenFn, "return kRtgiDenoiseLenName;").find("kRtgiDenoiseLenName")
			!= std::string::npos,
		"门开不再指 `rtgi_denoise_len` 这枚契约常量（换成别的名字 = 与写者 rtgi_denoise_temporal 脱钩）");

	// ①b **push 位**那一侧的决定点：门在第一行、不吃轮次、不吃配置。
	const std::string kFn = functionBody(dn, "bool atrousLumaSigmaCalibrated(bool denoiseShape)");
	REQUIRE_MESSAGE(!kFn.empty(), "切不到 atrousLumaSigmaCalibrated 的函数体");
	const size_t gateAt = kFn.find("if (!denoiseShape)");
	const bool gateFirst = gateAt != std::string::npos && gateAt < kFn.find("return true");
	CHECK_MESSAGE(gateFirst,
		"legacy 尾的门不再是第一道（= 出厂档/legacy 尾会被卷进 1/√A，门关逐位不变的前提没了）："
		<< kFn);
	// 🔴 反向半边：尺度**不许按轮分**（同一枚 var/len 口径要么整条尾一起吃，要么都不吃）。
	CHECK_MESSAGE(kFn.find("round") == std::string::npos,
		"σ_l 尺度判点吃了轮次（= 尺度在轮次之间漂移，而画面上只是「某一轮糊一点」）：" << kFn);

	// ①c 两侧各自兑现：门关 = 节点体别名、装饰器不发边。
	const std::string slotsFn = functionBody(dn, "AtrousInputSlots ensureAtrousInputSlots(");
	REQUIRE_MESSAGE(!slotsFn.empty(), "切不到 ensureAtrousInputSlots 的函数体");
	const size_t aliasAt = slotsFn.find("names.len.empty()");
	const size_t aliasTo = slotsFn.find("out.sampled[3] = out.sampled[0]");
	const bool aliasOk = aliasAt != std::string::npos && aliasTo > aliasAt
		&& slotsFn.substr(aliasAt, aliasTo - aliasAt).find("else") == std::string::npos;
	CHECK_MESSAGE(aliasOk,
		"门关不再把 g_len 别名到本轮 g_m1（SPV 声明了 binding 6，mapping 少一条 = 采样未写入的描述符）");
	CHECK_MESSAGE(functionBody(dn, "AtrousInputSlots ensureAtrousInputSlots(")
			.find("ensureRtgiAtrousSlot(rtCache, renderExtent, names.len)") != std::string::npos,
		"门开不再按名领 `rtgi_denoise_len` 的采样槽（决定点成了没人消费的装饰）");
	CHECK_MESSAGE(functionBody(deco, "RgPassDesc rtgiAtrousPassDesc(")
			.find("if (!lenName.empty())") != std::string::npos,
		"装饰器不再按空串决定发不发那条读边（门关发边 = 引用未申报的附件）");
	CHECK_MESSAGE(lineWithToken(dn, "lumaSigmaCalibrated = atrousLumaSigmaCalibrated(")
			.find("denoiseShape") != std::string::npos,
		"构造期不再由决定点定 σ_l 档位（成员成了可被随手改写的数）");
	CHECK_MESSAGE(lineWithToken(dn, ".lumaSigmaCalibrated =").find("lumaSigmaCalibrated,")
			!= std::string::npos,
		"record 不再把决定值填进 push（决定点成了没人消费的装饰）");

	// ② 尺度**来自 A**：`g_len.r` → `1.0 / sqrt(max(…, 1.0))` → `sigmaL` 吃它。
	const std::string scale = lineWithToken(atrous, "lumaSigmaScale = 1.0 / sqrt(");
	REQUIRE_MESSAGE(!scale.empty(),
		"读不到 σ_l 尺度式那一行（`1.0 / sqrt(max(g_len…))`；判据在空串上恒真，必须点名）");
	const bool scaleFromLen = scale.find("g_len.Load(") != std::string::npos
		&& scale.find(".r") != std::string::npos && scale.find("max(") != std::string::npos;
	CHECK_MESSAGE(scaleFromLen,
		"σ_l 的尺度不再吃 `g_len` 的 `.r`（逐像素历史长度被换成了某个常数/别的图）：" << scale);
	CHECK_MESSAGE(lineWithToken(atrous, "float sigmaL =").find("lumaSigmaScale") != std::string::npos,
		"σ_l 不再乘尺度（上面那行成了死代码，而 SPV 与锚都不会红）");
	CHECK_MESSAGE(lineWithToken(atrous, "float sigmaL =").find("push.sigmaLumaK")
			!= std::string::npos,
		"σ_l 丢了基准系数 K（2026-11-17 起 K 只能从 push 来 = 配置 `rtgi.denoise.sigma_luma`；"
		"这一行退成编译期数 ⟹ 两档一起被改，而门关逐位不变的前提没了）");

	// ③ **A=1 退化成 1.0**：clamp 下界是字面 1.0，且门关档初值 1.0。
	CHECK_MESSAGE(scale.find(", 1.0)") != std::string::npos,
		"尺度不再 clamp 到 1（天空格写者那边写 0 ⟹ 1/√0 = inf ⟹ 权重全塌成 1 = 整幅无差别糊掉）："
		<< scale);
	CHECK_MESSAGE(lineWithToken(atrous, "float lumaSigmaScale =").find("= 1.0;")
			!= std::string::npos,
		"门关档的尺度初值不再是 1.0（legacy 尾与出厂档的 σ_l 被改了，三枚门关逐位锚的前提没了）");

	// ④ **legacy 不读 len**：全文只有一处 `g_len.Load`，且它被 push 位看着。
	size_t loads = 0;
	for (size_t at = atrous.find("g_len.Load"); at != std::string::npos; at = atrous.find("g_len.Load", at + 1))
		++loads;
	CHECK_MESSAGE(loads == 1,
		"`g_len.Load` 在 shader 里出现了 " << loads << " 处（应当恰一处，且被下面那个门看着）");
	const size_t gateUse = atrous.find("if (push.lumaSigmaCalibrated != 0u)");
	const size_t loadAt = atrous.find("g_len.Load");
	const bool gated = gateUse != std::string::npos && loadAt > gateUse
		&& atrous.substr(gateUse, loadAt - gateUse).find('}') == std::string::npos;
	CHECK_MESSAGE(gated,
		"读 `g_len` 不再被那枚 push 位挡在第一行之后（门关档那张图不存在，读它 = 读本轮 g_m1 自己）");

	// ⑤ **0.25 不许回来**（连同那枚全局常数名）。
	CHECK_MESSAGE(atrous.find("kSigmaLumaKCalib") == std::string::npos,
		"全局标定常数 kSigmaLumaKCalib 又回来了（它已被逐像素 1/√A 取代，留两份真相 = 项目哲学第 1 条）");
	CHECK_MESSAGE(atrous.find("0.25") == std::string::npos,
		"shader 里又出现了字面 0.25（尺度只能由 A 算出；要改尺度请改决定点与推导，不要在这里抄数）");
	// ⚠ 本条在 2026-11-17 换过形态：原先钉的是 shader 里那枚 `kSigmaLumaKLegacy = 1.0`，而 K 已
	//   搬进配置（`rtgi.denoise.sigma_luma` → push 的 `sigmaLumaK`）。在这里再钉一份"K = 1.0"
	//   就是第三个副本（成员默认 + 出厂 lua 已经两份），所以本条只钉**「shader 里不许再有 K 的
	//   具名常量」**；那个数本身归 `test_scene_config.cppm` 的「rtgi.denoise 四枚」与上面那条
	//   接线源树契约管。正向半边（σ_l 那一行真的吃 push）在 ② 里。
	CHECK_MESSAGE(atrous.find("kSigmaLumaKLegacy") == std::string::npos,
		"K 的具名常量回到 shader 里了（配置 → push 之外多出一份真相；两档共乘的数不许有第二个家）");
	CHECK_MESSAGE(lineWithToken(atrous, "g_len;").find("vk::binding(6, 0)") != std::string::npos,
		"g_len 不再是 binding 6（改号要连节点体的映射表与 test_compute_bindings 的号锚一起改）");
}

// ── 自研去噪尾的**半分辨率对齐口径**（2026-11-14：修掉重投影的 0.5 全像素错位）────────────────
//
// ## 为什么这条要同时钉三处（而不是只钉被改的那一行）
// 这个对齐是**一个事实、三个消费点**：生产侧写 `gpix = tid * 2`（块左上），消费者要按同一个口径
// 把 UV 换成半纹素下标。只钉消费者的话，"修法"有两种看起来都算对——把消费者挪到样本点，或者把
// **生产侧挪到块中心**——而后者会把 radiance 与它的 guides/velocity 拆成两个世界点（四张输出不再
// 说同一个点），恰好是本刀修的错位的一面镜子。所以 ③ 钉住 pack 仍取左上、④ 钉住两侧的"2"是同一个数。
// 数值那一半（偏了多少、floor 还是 round）不在这里，在设备探针 op23
// （`tests/test_restir_gi_algebra.cppm`，M20/M21/M22/M23 各红一档）。两边缺一都有洞。
TEST_CASE("denoise 自研尾半像素对齐源树契约：样本点 = 块左上全纹素中心 / floor 不是 round") {
	const std::string temporal = stripComments(readShader("rtgi_denoise_temporal.comp.slang"));
	const std::string shape = stripComments(readShader("rtgi_denoise_shape.slang"));
	const std::string pack = stripComments(readShader("rtgi_denoise_pack.comp.slang"));
	CHECK_MESSAGE(!temporal.empty(), "读不到 rtgi_denoise_temporal.comp.slang（判据会在空串上恒真）");
	CHECK_MESSAGE(!shape.empty(), "读不到 rtgi_denoise_shape.slang");
	CHECK_MESSAGE(!pack.empty(), "读不到 rtgi_denoise_pack.comp.slang");

	// ① 消费者的两行都**必须**吃 shape 的函数（不在 pass 里手抄公式）：探针 import 的是 shape，
	//    pass 自己抄一遍就会「探针绿、产品错」。
	CHECK_MESSAGE(temporal.find("denoiseHalfSampleUv(px, halfSize)") != std::string::npos,
		"重投影原点不再吃 denoiseHalfSampleUv ⟹ 口径回到各写各的（op23 测的是 shape，不是这里）");
	CHECK_MESSAGE(temporal.find("denoiseHalfTexelAt(prevUv, halfSize)") != std::string::npos,
		"落点量化不再吃 denoiseHalfTexelAt（同上）");
	// 反向半边：旧的块中心式子与旧的裸 `floor(prevUv * halfSize)` 都不许以任何形式回来——只判
	// "新函数在不在"的话，有人两个都留着（新函数调着、老式子也当第二份真相）就全绿。
	const bool noBlockCenter = temporal.find("+ 0.5) / halfSize") == std::string::npos;
	CHECK_MESSAGE(noBlockCenter,
		"块中心式子还在 temporal（= 本刀修的错位；与 denoiseHalfSampleUv 并存 = 两个真相源）");
	const bool noInlineFloor = temporal.find("floor(prevUv * halfSize)") == std::string::npos;
	CHECK_MESSAGE(noInlineFloor, "落点量化还在 temporal 里手抄（唯一入口应是 denoiseHalfTexelAt）");

	// ② **floor 而不是 round**：整个 temporal 不许出现 `round(`（本 pass 没有别处用它）。
	//    半 texel `h` 覆盖全像素 `[2h, 2h+2)`，`floor(uv·halfSize)` 恰好回到含住查询点的那一格；
	//    `round` 在 `h` 与 `h+1` 的边界上偏一格（理由逐字同 restir_temporal::reprojectToHalf）。
	const bool temporalNoRound = temporal.find("round(") == std::string::npos;
	CHECK_MESSAGE(temporalNoRound, "temporal 里出现 round(：半分辨率落点的取整口径被换了");

	// ③ 生产侧**不许**跟着挪到块中心（那是把四张输出拆成两个世界点）。钉 pack 现在这一行 +
	//    四张全分辨率输入都读同一个 gpix（= 四格说的是同一个点；radiance 读 `px` 自己）。
	const std::string gpixLine = lineWithToken(pack, "const int2 gpix");
	REQUIRE_MESSAGE(gpixLine.find("min(rtgiSignalFullPix(px),") != std::string::npos,
		"pack 不再是「取块左上纹素 + 防御性 clamp」的口径，或者倍数不再来自 rtgi_signal_grid"
		"（改这一行会把 ①② 一起带错）：" << gpixLine);
	CHECK_MESSAGE(countAll(pack, "int3(gpix, 0)") == 4,
		"pack 读全分辨率 G-buffer 的格数不再是 4（depth/normal/metalrough/velocity 必须同一个 gpix）");
	CHECK_MESSAGE(!hasAnyLiteralTier(gpixLine),
		"pack 的格↔渲染格换算行里还有字面倍数（= 换档时这一处不会跟着改）：" << gpixLine);

	// ④ 两侧的"倍数"必须是**同一个数**，且 shader 侧只声明一次。
	//    生产换档（1/4 分辨率、或满分辨率实验档）而消费者不改 ⟹ 错位以 0.5/downscale 的量重新
	//    长回来，而且**只在运动时**看得见（mv=0 时两种口径都回到 px）⟹ 静态锚一条都不会红，
	//    所以这里必须钉住。⚠ 本刀（2026-11-16）之前这一格比的是「pack 行里的字面 2 ==
	//    shape 的 `kDenoiseHalfDownscale`」——那两份现在都没了：倍数唯一的落点是
	//    `rtgi_signal_grid.slang::kRtgiSignalDownscale`，而它的 CPU 对偶 = `kRtgiSignalDownscale`。
	double shaderTier = 0.0;
	const std::string grid = stripComments(readShader("rtgi_signal_grid.slang"));
	REQUIRE_MESSAGE(!grid.empty(), "读不到 rtgi_signal_grid.slang（判据会在空串上恒真）");
	REQUIRE_MESSAGE(slangNum(grid, "kRtgiSignalDownscale", shaderTier),
		"读不出 shader 侧的 kRtgiSignalDownscale（仪器坏了，不是被测物坏了）");
	CHECK_MESSAGE(shaderTier == static_cast<double>(kRtgiSignalDownscale),
		"shader 的倍数 = " << shaderTier << "，CPU 的 kRtgiSignalDownscale = "
		<< kRtgiSignalDownscale << "（= 1/kRtgiSignalScale）⟹ 生产与消费按两个档在换算");
	CHECK_MESSAGE(countAll(grid, "kRtgiSignalDownscale =") == 1,
		"rtgi_signal_grid.slang 里倍数被声明了不止一次");
	CHECK_MESSAGE(shape.find("kDenoiseHalfDownscale") == std::string::npos,
		"rtgi_denoise_shape.slang 里还留着第二份倍数（本刀已把它收进 rtgi_signal_grid；留着 = 改档时"
		"这一处静默不跟）");
	CHECK_MESSAGE(shape.find("import rtgi_signal_grid;") != std::string::npos,
		"rtgi_denoise_shape.slang 不再 import 倍数来源（那它用的份从哪来？）");

	// ⑤ 两个函数体各自的算式（算式只准住在唯一来源，shape 只许转发）。
	const std::string sampleFn =
		functionBody(shape, "float2 denoiseHalfSampleUv(int2 px, float2 halfSize)");
	REQUIRE_MESSAGE(!sampleFn.empty(), "rtgi_denoise_shape.slang 里没有 denoiseHalfSampleUv 的函数体");
	CHECK_MESSAGE(sampleFn.find("rtgiSignalGridSampleUv(px, halfSize)") != std::string::npos,
		"样本点 UV 不再转发到唯一来源（自带一份 `0.5 / D` 的式子 = 第二条真相源，改档时它不跟）："
		<< sampleFn);
	CHECK_MESSAGE(countAll(sampleFn, "0.5") == 0,
		"denoiseHalfSampleUv 里还有偏移常数 ⟹ 它不再是转发：" << sampleFn);
	const std::string texelFn = functionBody(shape, "int2 denoiseHalfTexelAt(float2 uv, float2 halfSize)");
	REQUIRE_MESSAGE(!texelFn.empty(), "rtgi_denoise_shape.slang 里没有 denoiseHalfTexelAt 的函数体");
	CHECK_MESSAGE(texelFn.find("floor(uv * halfSize)") != std::string::npos,
		"落点量化不再是 floor（round / 裸 int2 截断会把画外那格当历史）：" << texelFn);
	const bool texelNoRound = texelFn.find("round(") == std::string::npos;
	CHECK_MESSAGE(texelNoRound, "denoiseHalfTexelAt 里出现 round(（与 ② 同一个口径）");
}

// ── RTGI **信号档**的单一来源（2026-11-16：把信号分辨率从渲染网格的一半提到满网格）──────────
//
// ## 这条判据要能拦住什么
// 链上有 13 个 pass 要做「信号格 ↔ 渲染格」的换算，之前每个文件各写一份字面量 `* 2`。
// 换档时漏掉任何一处的表现不是编译错，而是"这个 texel 的 L 配上了另一块表面的深度/法向"
// （à-trous 的边缘停止半径被悄悄改掉 / 越界 Load 返回 0 被当成贴脸表面 / 上采样取到相邻格）。
// 所以这里的三条各堵一种"看起来完工"的形态：
//   ① + ② CPU 侧的档必须是**精确整数分之一**，且两档下 extent 换算都对（`scale=0.5` 与 `1.0`
//      是同一族代码的两个入参，只测一个 = 另一个是裸奔的）；
//   ③ shader 侧那个字面量与 CPU 侧的值**相等**（两份真相源的等式只在运行时成立 = 本项目哲学
//      第 1 条点名的"写得很好的副本"）；
//   ④ 全链换算行必须吃 helper 且行内**不许有乘除意义上的字面数字**（反向半边：只钉"helper 在不在"
//      的话，有人 helper 调着、老式子也留着当第二条真相源，两边都绿）。
// 数值那一半（三档下格坐标 / 样本点 UV / 往返恒等各自算得对不对）在设备探针 op23 的 ⑥ 组
// （`just test-gpu`）；这里钉的是**接线与两侧一致性**。
TEST_CASE("RTGI 信号档单一来源：两侧同一个数、全链换算行吃 helper、两档 extent 换算都对") {
	// ── ① 档位本身：必须是 1/N（N 正整数），且 `kRtgiSignalDownscale` 由它派生 ──
	CHECK(isExactIntegerSignalTier(kRtgiSignalScale, kRtgiSignalDownscale));
	CHECK(kRtgiSignalDownscale
		== static_cast<uint32_t>(1.0f / kRtgiSignalScale + 0.5f));
	// 只有这三档被测过（写别的值 = 链上其余换算没有判据）。⚠ 这条与 contracts 里那条
	// static_assert 是**同一句**的两个域：那里挡编译期，这里挡"改测试的人没改产品"。
	const bool tierAdmitted
		= kRtgiSignalDownscale == 1u || kRtgiSignalDownscale == 2u || kRtgiSignalDownscale == 4u;
	CHECK_MESSAGE(tierAdmitted, "信号档 = " << kRtgiSignalDownscale << "，链上没被测过这一档");

	// ── ② 两档（+ 降级档）下的尺寸换算：执行器与观测面共用的那一个函数 ──
	const vk::Extent2D full{1280u, 720u};
	const auto half = resolvedRtExtent({0u, 0u}, 0.5f, full);
	CHECK(half.width == 640u);
	CHECK(half.height == 360u);
	const auto same = resolvedRtExtent({0u, 0u}, 1.0f, full);
	CHECK(same.width == 1280u);
	CHECK(same.height == 720u);
	const auto quarter = resolvedRtExtent({0u, 0u}, 0.25f, full);
	CHECK(quarter.width == 320u);
	CHECK(quarter.height == 180u);
	// 奇数渲染网格走 **floor**（不是四舍五入）：0.5 档下 1281 → 640（尾列没有对应信号纹素，
	// 这条边界链上多处都写着；1.0 档下**没有**这条边界 ⟹ 逐位跟随渲染网格，这是本刀换来的
	// 一条结构性质，不是顺带的好处）。
	const auto oddHalf = resolvedRtExtent({0u, 0u}, 0.5f, vk::Extent2D{1281u, 721u});
	CHECK(oddHalf.width == 640u);
	CHECK(oddHalf.height == 360u);
	const auto oddSame = resolvedRtExtent({0u, 0u}, 1.0f, vk::Extent2D{1281u, 721u});
	CHECK(oddSame.width == 1281u);
	CHECK(oddSame.height == 721u);
	// 独立 extent 优先于 scale（两档都不改变这条优先级）
	const auto declared = resolvedRtExtent({300u, 200u}, 1.0f, full);
	CHECK(declared.width == 300u);
	CHECK(declared.height == 200u);

	// ── ③ 两侧同一个数 ──
	double shaderTier = 0.0;
	const std::string grid = stripComments(readShader("rtgi_signal_grid.slang"));
	REQUIRE_MESSAGE(!grid.empty(), "读不到 rtgi_signal_grid.slang（仪器坏了）");
	REQUIRE_MESSAGE(slangNum(grid, "kRtgiSignalDownscale", shaderTier),
		"读不出 rtgi_signal_grid.slang 的 kRtgiSignalDownscale（仪器坏了）");
	const double cpuTier = static_cast<double>(kRtgiSignalDownscale);
	CHECK_MESSAGE(shaderTier == cpuTier,
		"shader 侧倍数 " << shaderTier << " ≠ CPU 侧 kRtgiSignalDownscale "
		<< cpuTier << " ⟹ 生产按一个档写、消费按另一个档读（静默整格错位）");
	// 包装函数必须把常量传给显式档版本（否则"产品用的档"根本没人取）
	const std::string wrapper = functionBody(grid, "int2 rtgiSignalFullPix(int2 gridPix)");
	REQUIRE_MESSAGE(!wrapper.empty(), "读不到 rtgiSignalFullPix 的函数体（仪器坏了）");
	CHECK_MESSAGE(wrapper.find("kRtgiSignalDownscale") != std::string::npos,
		"产品侧包装没有把倍数取自本模块常量：" << wrapper);

	// ── ④ 全链换算行：吃 helper、行内无字面倍数、且不许有人自己再声明一枚倍数 ──
	// ⚠ `rtgi_denoise_temporal` **不在**这张表里：它不做格↔渲染格的纹素换算（只按 UV 取历史格），
	//   它的单一来源判据 = 上面那条「denoise 自研尾半像素对齐源树契约」（钉它吃 denoiseHalfSampleUv /
	//   denoiseHalfTexelAt，而那两条已转发/收敛到 rtgi_signal_grid）。
	for (const auto* file : {"rtgi_atrous.comp.slang", "rtgi_denoise_pack.comp.slang",
		 "rtgi_upsample.comp.slang", "restir_init.comp.slang", "restir_resolve.comp.slang",
		 "restir_spatial.comp.slang", "restir_temporal.comp.slang"}) {
		const std::string text = stripComments(readShader(file));
		REQUIRE_MESSAGE(!text.empty(), "读不到 " << file << "（仪器坏了）");
		CHECK_MESSAGE(countAll(text, "kRtgiSignalDownscale =") == 0,
			"文件 " << file << " 自己又声明了一枚倍数（链上第二个真相源）");
		const bool takesImport = text.find("import rtgi_signal_grid;") != std::string::npos;
		int mappingLines = 0;
		int helperLines = 0;
		for (const auto& line : splitLines(text)) {
			if (line.find("const int2 gpix") == std::string::npos
				&& line.find("const int2 gq") == std::string::npos)
				continue;
			++mappingLines;
			// 两种合法形态：吃 shader 侧包装，或吃节点体从 `kRtgiSignalScale` 现算进 push 的
			// `downscale`（= 同一个 CPU 来源的另一条访问路径，upsample 用它因为它的邻居支撑
			// 要按 D 算，见那份文件头）。
			const bool viaHelper = line.find("rtgiSignalFullPix") != std::string::npos;
			if (viaHelper)
				++helperLines;
			// 两种合法来源：shader 侧常量（走 import），或节点体从 `kRtgiSignalScale` 现算进 push
			// 的 `downscale`（`rtgi_upsample` 走这条：它的邻居支撑要按 D 算，见那份文件头）。
			const bool viaSingleSource = viaHelper || line.find("int(push.downscale)") != std::string::npos;
			CHECK_MESSAGE(viaSingleSource,
				"文件 " << file << " 的格↔渲染格换算没有吃任何单一来源：" << line);
			CHECK_MESSAGE(!hasAnyLiteralTier(line),
				"文件 " << file << " 的换算行里还有字面倍数（换档时这一处不会跟着改）：" << line);
		}
		CHECK_MESSAGE(mappingLines >= 1,
			"文件 " << file << " 里找不到格↔渲染格的换算行（仪器坏了：判据会在空集合上恒真）");
		// 用了 helper 就**必须** import 它（否则那行根本编不过，这条是把它写成判据而不是编译器）；
		// 一次都没用（= 全走 push 那条）就不要求 import，免得逼出一个假的"必须 import"。
		if (helperLines > 0) {
			CHECK_MESSAGE(takesImport,
				"文件 " << file << " 用了 rtgiSignalFullPix 却没有 import rtgi_signal_grid");
		}
	}
}

// ── 2026-11-22 B′（泛型特化版）：两臂各住一个实现体 / 逐位臂不含粗糙度这一侧任何符号 ──────────
//
// ## 为什么这条与上一条分开
//
// 上一条钉的是"这件事接得对不对"（σ_eff 的式子、调用形状、取格与折减）；本条钉的是
// **"逐位那一档到底吃了哪份编译单元"**——那是上一条的判据结构上看不见的东西：运行时门
// （push 位）与编译期特化在"门关臂不读粗糙度"这件事上**读起来一模一样**，而产物不同。
//
// ## 现场（写在这里，别让后来者再跑一遍实验）
//
// 2026-11-19 第一版走 push 位：门关锚 `93be0118` 差 38 个像素、legacy 锚 `7dc038e7` 差 43 个
// （sRGB 字节域最大通道差 1 LSB，同一构建连跑逐位稳定）。逐枚 SPV 替换把泄漏面收到
// "à-trous + upsample 两处"，单变量实验再钉死根因 = **σ 从编译期常量变成运行时值**
// （`/(2σ²)` 从乘折叠倒数变真除法）。全文 → `/tmp/opencode/noisefix/impl/README.md` §4.2。
// 2026-11-20 用 `#ifdef KDX_NORMAL_ROUGH_OFF` 做了两态；2026-11-22 换成泛型特化
// （`kdx_shader_specialize` + `-specialize <策略类型>`，产物名沿用旧后缀）。
// **分叉的轴是臂，不是路**：同臂内 diffuse / spec 两路仍共用同一枚 SPV（P2a 没翻）。
//
// ## 🔴 变异红线声明（哪个变异让我红）
//
//   基线臂的实现体被动过一个字符              → ① 的常量式计数红 / `test_compute_bindings` 产物指纹红
//   基线臂混进粗糙度符号 / σ_eff              → ② 红（这一档就是逐位锚，符号在场 = 换核）
//   两支的深度项写得不同                      → ③ 红（两档换了两种核，截图上只是边缘软硬不同）
//   把某臂改回 `if (编译期布尔)`              → ② 的"体里不许有 if"红（Slang 不折叠它，产物多分支）
//   选路写死交付态那枚 SPV（M5′ / M6′）      → ⑤ 的"OFF 名恰两处 / 判据由决定点驱动"红 + 两枚逐位
//                                              截图锚红（实测：门关与 legacy 都跑成交付面）
//   metalrough 的 mapping 又改回按臂烘        → ⑤ 的 `if (roughAware)` 计数红（两臂接口相同）
//   CMake 少登记一枚特化                      → ⑥ 红（比"门关档启动读不到 SPV"早一步）
//   有人把宏分叉加回 shader                    → ④ 红（三份 shader 里 `KDX_NORMAL_ROUGH_OFF` 必须 0 次）
//   世界距离代理 / σ_rel 被抄回某个消费者       → ⑦ 红（两份数值同式 = 第二份真相，债-207）
TEST_CASE("2026-11-22 B′ 泛型特化源树契约：两臂各住一个实现体 / 逐位臂不含粗糙度符号 / 选路每 pass 一处") {
	const std::string kernel = stripComments(readShader("rtgi_atrous_kernel.slang"));
	const std::string atrous = stripComments(readShader("rtgi_atrous.comp.slang"));
	const std::string up = stripComments(readShader("rtgi_upsample.comp.slang"));
	const std::string dn = stripComments(readRepoFile("kdx/frame/gi/rtgi_realtime_denoise.cppm"));
	const std::string cmakeReg = readRepoFile("kdx/CMakeLists.txt");
	for (const std::pair<std::string_view, const std::string&> f :
		{std::pair<std::string_view, const std::string&>{"kernel", kernel},
		 {"atrous", atrous}, {"upsample", up}, {"denoise", dn},
		 {"CMakeLists", cmakeReg}})
		CHECK_MESSAGE(!f.second.empty(), "读不到 " << f.first << "（判据会在空串上恒真）");

	// ── ① 两臂各住一个实现体，基线臂的体 = 基线两条常量式（各恰一处）──
	const std::string kBase = functionBody(kernel, "struct EdgeStopBaseline : IEdgeStop");
	const std::string kRel = functionBody(kernel, "struct EdgeStopRelative : IEdgeStop");
	const std::string kAbs = functionBody(kernel, "struct EdgeStopRoughAbsolute : IEdgeStop");
	const std::string uBase = functionBody(up, "struct UpsampleBaseline : IUpsampleEdgeStop");
	const std::string uRough = functionBody(up, "struct UpsampleRoughAware : IUpsampleEdgeStop");
	REQUIRE_MESSAGE(!kBase.empty(), "切不到 EdgeStopBaseline 的实现体（仪器坏了）");
	REQUIRE_MESSAGE(!kRel.empty(), "切不到 EdgeStopRelative 的实现体（仪器坏了）");
	REQUIRE_MESSAGE(!kAbs.empty(), "切不到 EdgeStopRoughAbsolute 的实现体（仪器坏了）");
	REQUIRE_MESSAGE(!uBase.empty(), "切不到 UpsampleBaseline 的实现体（仪器坏了）");
	REQUIRE_MESSAGE(!uRough.empty(), "切不到 UpsampleRoughAware 的实现体（仪器坏了）");
	// 🔴 基线臂的式子住在两个**单源函数**里（`rtgiFixedNormalWeight` / `rtgiAbsoluteDepthWeight`），
	//   臂体只做委托 ⟹ 判据要落在函数体上，落在臂体上会读不到（2026-11-22 实测就是这么红的）。
	const std::string kFixedFn
		= functionBody(kernel, "float rtgiFixedNormalWeight(float nd, float roughness)");
	const std::string kAbsFn
		= functionBody(kernel, "float rtgiAbsoluteDepthWeight(float depthC, float depthQ)");
	REQUIRE_MESSAGE(!kFixedFn.empty(), "切不到 rtgiFixedNormalWeight 的函数体（仪器坏了）");
	REQUIRE_MESSAGE(!kAbsFn.empty(), "切不到 rtgiAbsoluteDepthWeight 的函数体（仪器坏了）");
	CHECK_MESSAGE(countAll(kFixedFn, "2.0 * kSigmaNormal * kSigmaNormal") == 1,
		"基线法向项不再是基线那条常量式："
		<< countAll(kFixedFn, "2.0 * kSigmaNormal * kSigmaNormal")
		<< " 处（须 1；0 = 逐位档被换核，93be0118 / 7dc038e7 当场红）");
	CHECK_MESSAGE(countAll(kAbsFn, "2.0 * kSigmaDepth * kSigmaDepth") == 1,
		"基线深度项不再是基线那条常量式："
		<< countAll(kAbsFn, "2.0 * kSigmaDepth * kSigmaDepth"));
	// 单源：那两个函数各只有一个调用者侧（基线臂），多一处调用 = 有人把式子又抄了一份。
	CHECK_MESSAGE(countAll(kernel, "rtgiFixedNormalWeight(") == 2,
		"rtgiFixedNormalWeight 的引用不是「定义 + 基线臂各一」：" << countAll(kernel, "rtgiFixedNormalWeight("));
	CHECK_MESSAGE(countAll(uBase, "2.0 * kSigmaNormalUpsample * kSigmaNormalUpsample") == 1,
		"上采样的基线臂不再是基线那条常量式："
		<< countAll(uBase, "2.0 * kSigmaNormalUpsample * kSigmaNormalUpsample")
		<< " 处（本 pass 是 legacy 那枚锚的唯一泄漏源，换核它当场红）");

	// ── ② 逐位臂里**不含**粗糙度这一侧的任何符号；也不许用 `if (编译期布尔)` 表达变体 ──
	for (const auto& [name, body] : {std::pair<std::string_view, const std::string&>{"EdgeStopBaseline", kBase},
		 {"UpsampleBaseline", uBase}}) {
		for (std::string_view banned : {"g_metalrough", "rtgiNormalEdgeSigma", "rtgiDepthWeightRel",
			 "rtgiRoughNormalWeight", "r2 * r2"})
			CHECK_MESSAGE(countAll(body, std::string{banned}) == 0,
				"逐位臂（" << name << "）的体里出现了 " << banned
				<< "：门关 / legacy 两枚逐位截图锚的前提没了（先例读数 38 / 43 个 1-LSB 像素）");
		// Slang 不折叠 `if (编译期布尔)`（2026-11-22 实测）⟹ 体里出现 if 就等于把变体写成运行时分支。
		CHECK_MESSAGE(countAll(body, "if (") == 0,
			"逐位臂（" << name << "）的体里出现了 `if (`：变体必须靠特化折叠，"
			"`if (编译期布尔)` 不会被 Slang 折掉（照样发 OpBranchConditional）");
	}
	// 反向半边：交付臂必须真的吃到那两条。
	CHECK_MESSAGE(countAll(kRel, "rtgiDepthWeightRel(") == 1,
		"交付臂的深度项不是世界距离相对差：" << countAll(kRel, "rtgiDepthWeightRel("));
	CHECK_MESSAGE(countAll(kRel, "rtgiRoughNormalWeight(") == 1,
		"交付臂的法向项不是粗糙度感知那一条：" << countAll(kRel, "rtgiRoughNormalWeight("));
	CHECK_MESSAGE(countAll(uRough, "rtgiNormalEdgeSigma") == 1,
		"上采样的交付臂没吃核层那个 σ_eff 函数：" << countAll(uRough, "rtgiNormalEdgeSigma"));

	// ── ③ 三条式子各只有一处定义（单源）──
	CHECK_MESSAGE(countAll(kernel, "float rtgiEdgeWeight<") == 1,
		"泛型权重定义不是恰一处：" << countAll(kernel, "float rtgiEdgeWeight<"));
	CHECK_MESSAGE(countAll(kernel, "float rtgiAtrousEdgeWeight(") == 1,
		"交付语义便捷重载不是恰一处：" << countAll(kernel, "float rtgiAtrousEdgeWeight("));
	CHECK_MESSAGE(countAll(kernel, "float rtgiAbsoluteDepthWeight(") == 1,
		"绝对差深度项定义不是恰一处：" << countAll(kernel, "float rtgiAbsoluteDepthWeight("));
	CHECK_MESSAGE(countAll(kernel, "float rtgiFixedNormalWeight(") == 1,
		"拼死 σ_n 的法向项定义不是恰一处：" << countAll(kernel, "float rtgiFixedNormalWeight("));
	CHECK_MESSAGE(countAll(kernel, "float rtgiDepthWeightRel(") == 1,
		"相对差深度项定义不是恰一处：" << countAll(kernel, "float rtgiDepthWeightRel("));
	// 亮度定义仍只有一处：湿面火点判式已随债-204 删除，但 à-trous 的亮度边缘停止还在吃
	// `rtgiLuma` —— 这半边是原 P4a 用例删掉后**幸存**的判据，别随那条 pass 一起丢。
	CHECK_MESSAGE(countAll(kernel, "static const float3 kLumaCoef") == 1,
		"Rec.709 系数定义不是恰一处：" << countAll(kernel, "static const float3 kLumaCoef"));
	CHECK_MESSAGE(countAll(kernel, "float rtgiLuma(") == 1,
		"rtgiLuma 定义不是恰一处：" << countAll(kernel, "float rtgiLuma("));
	CHECK_MESSAGE(countAll(atrous, "rtgiLuma(") == 3,
		"à-trous 的亮度项调用不是三处（σ_l/中心/邻居）：" << countAll(atrous, "rtgiLuma("));
	CHECK_MESSAGE(countAll(atrous, "kLumaCoef") == 0,
		"à-trous 又直接写了 Rec.709 系数（绕过 rtgiLuma 的单一亮度定义）："
			<< countAll(atrous, "kLumaCoef"));

	// ── ④ 三份 shader 里**没有预处理分叉**（变体 = 类型）；入口是泛型的 ──
	for (const auto& [name, text] : {std::pair<std::string_view, const std::string&>{"kernel", kernel},
		 {"atrous", atrous}, {"upsample", up}})
		CHECK_MESSAGE(countAll(text, "KDX_NORMAL_ROUGH_OFF") == 0,
			"shader " << name << " 里又出现了宏名 `KDX_NORMAL_ROUGH_OFF`（变体该是策略类型）："
			<< countAll(text, "KDX_NORMAL_ROUGH_OFF"));
	CHECK_MESSAGE(countAll(atrous, "void main<S : IEdgeStop>(") == 1,
		"à-trous 的入口不是泛型特化形（`main<S : IEdgeStop>`）："
		<< countAll(atrous, "void main<S : IEdgeStop>("));
	CHECK_MESSAGE(countAll(up, "void main<U : IUpsampleEdgeStop>(") == 1,
		"上采样的入口不是泛型特化形（`main<U : IUpsampleEdgeStop>`）："
		<< countAll(up, "void main<U : IUpsampleEdgeStop>("));
	// 调用点不分叉（分叉只在"选哪枚 SPV"）。
	CHECK_MESSAGE(countAll(atrous, "rtgiEdgeWeight<S>(dC, dQ, nC, nQ, rC)") == 1,
		"à-trous 的调用行不是「泛型 + 中心格粗糙度」那一行："
		<< countAll(atrous, "rtgiEdgeWeight<S>(dC, dQ, nC, nQ, rC)"));
	CHECK_MESSAGE(countAll(up, "stop.normalWeight(nd, rC)") == 1,
		"上采样的法向项调用行不是「策略 + 中心格粗糙度」那一行："
		<< countAll(up, "stop.normalWeight(nd, rC)"));

	// ── ⑤ 选路：每 pass 恰一处；mapping **无条件**烘（两臂接口相同）──
	for (const char* fn : {"atrousNormalRoughAware", "upsampleNormalRoughAware"})
		CHECK_MESSAGE(countAll(dn, std::string("constexpr bool ") + fn + "(bool splitTailArm)") == 1,
			"决定点的定义不是恰一处：" << fn);
	CHECK_MESSAGE(countAll(dn, "if (!splitTailArm)") == 2,
		"两枚决定点『短路排最前』那行不是两处：" << countAll(dn, "if (!splitTailArm)"));
	for (const std::pair<std::string_view, std::string_view> p :
		{std::pair<std::string_view, std::string_view>{"atrousSpvPath", "atrousNormalRoughAware"},
		 {"upsampleSpvPath", "upsampleNormalRoughAware"}}) {
		CHECK_MESSAGE(countAll(dn, std::string("constexpr std::string_view ") + std::string{p.first}
			+ "(bool splitTailArm)") == 1, "选路函数不是恰一处：" << p.first);
		CHECK_MESSAGE(!lineWithToken(dn, std::string("if (!") + std::string{p.second}
			+ "(splitTailArm))").empty(),
			"选路函数的 OFF 分支不再由决定点驱动（写死成路径字面量 = M5′/M6′）：" << p.first);
	}
	CHECK_MESSAGE(countAll(dn, ".comp_KDX_NORMAL_ROUGH_OFF.spv") == 2,
		"OFF 态 SPV 文件名在节点体里不是恰两处（à-trous + upsample 各一处）。少一处 = 那一臂写死了"
		"交付态那枚（M5′/M6′）：门关与 legacy 两枚逐位锚当场红（实测：两档都跑成交付面）");
	CHECK_MESSAGE(countAll(dn, "bindings.push_back({\"g_metalrough\", HeapSlot{metalroughSlot}});") == 2,
		"metalrough mapping 的写点不是两处：" << countAll(dn,
			"bindings.push_back({\"g_metalrough\", HeapSlot{metalroughSlot}});"));
	CHECK_MESSAGE(countAll(dn, "if (roughAware)") == 0,
		"节点体又按臂烘 metalrough 了（两臂的 binding 面相同，按臂烘 = 少烘一条 = VVL 声明未绑定）");
	// push 位这一族**整条不许存在**（B′ 的撤位要求；留着 = 有人以为位还能当门用）。
	for (const auto& [name, text] : {std::pair<std::string_view, const std::string&>{"atrous", atrous},
		 {"upsample", up}, {"denoise", dn}})
		CHECK_MESSAGE(countAll(text, "normalRoughAware") == 0,
			"消费者 " << name << " 里还留着 normalRoughAware（2026-11-20 B′ 已撤那枚 push 位）："
			<< countAll(text, "normalRoughAware"));

	// ── ⑥ 两枚特化都在登记处（与产物面用例成对：这边钉登记，那边钉文件）──
	for (const char* stem : {"rtgi_atrous.comp", "rtgi_upsample.comp"}) {
		const std::string prefix = std::string("kdx_shader_specialize(") + stem;
		CHECK_MESSAGE(countAll(cmakeReg, prefix) == 2,
			stem << " 的特化登记不是恰两处（交付臂 + 逐位臂）：" << countAll(cmakeReg, prefix));
		const std::string offLine
			= lineWithToken(cmakeReg, prefix + " ");
		REQUIRE_MESSAGE(!offLine.empty(), "kdx/CMakeLists.txt 里没有 " << prefix << " 这一行");
		CHECK_MESSAGE(cmakeReg.find(std::string(stem) + "_KDX_NORMAL_ROUGH_OFF ") != std::string::npos,
			stem << " 的逐位臂产物名不再沿用旧后缀（C++ 侧的 atrousSpvPath / upsampleSpvPath 与"
				" computeShaderKey 的切后缀规则都按那个名字）：" << offLine);
	}
	for (const char* stem : {"rtgi_atrous.comp ", "rtgi_upsample.comp "})
		CHECK_MESSAGE(countAll(cmakeReg, std::string("kdx_shader_defined(") + stem) == 0,
			"CMake 里又出现了 `-D` 形式的逐位臂登记："
			<< countAll(cmakeReg, std::string("kdx_shader_defined(") + stem));

	// ── ⑦ 世界距离代理 + σ_rel：单一来源 = kernel，三个消费者只准 import（债-207 收口）──
	// 🔴 这条判据挡的是"两份数值同式"的静默漂移：代理式抄第二份时编译全过、画面照样动，只有
	//    改了其中一份才在另一种机位上分叉。判法 = 定义侧只许 kernel 一处 + 消费者零处本地定义。
	CHECK_MESSAGE(countAll(kernel, "float rtgiViewDistanceProxy(float d)") == 1,
		"世界距离代理的定义不是恰一处：" << countAll(kernel, "float rtgiViewDistanceProxy(float d)"));
	CHECK_MESSAGE(countAll(kernel, "static const float kSigmaRelDepth = 0.02;") == 1,
		"σ_rel 的唯一声明不是恰一处：" << countAll(kernel, "static const float kSigmaRelDepth = 0.02;"));
	for (const auto& [name, text] : {std::pair<std::string_view, const std::string&>{"upsample", up}}) {
		CHECK_MESSAGE(countAll(text, "1.0 / max(1.0 - d, 1e-4)") == 0,
			"消费者 " << name << " 又写回了一份世界距离代理（债-207 的第二份真相）："
			<< countAll(text, "1.0 / max(1.0 - d, 1e-4)"));
		CHECK_MESSAGE(countAll(text, "static const float kSigmaRelDepth") == 0,
			"消费者 " << name << " 自己声明了 σ_rel（应吃 kernel 那份）："
			<< countAll(text, "static const float kSigmaRelDepth"));
		CHECK_MESSAGE(text.find("import rtgi_atrous_kernel;") != std::string::npos,
			"消费者 " << name << " 没 import kernel（代理函数取不到；判据在下一行的计数上会红）");
	}
	// 反向半边：两个消费者必须真的调那份单一来源（少了 = 这条收口只是把本地实现删了）。
	CHECK_MESSAGE(countAll(up, "rtgiViewDistanceProxy(") == 2,
		"upsample 调用世界距离代理不是两次（中心 + 候选）：" << countAll(up, "rtgiViewDistanceProxy("));
}

// ── 2026-11-19 噪点批（时域 + 空间）的源树契约 ─────────────────────────────────────────────
//
// ## 这条判据要能拦住什么（三件"看起来完工"的形态，都实测发生过在本仓）
//
//  ① **共享核加了形参，但某个消费者传的是常数 0**。核签名多了 `roughness`、三个调用点编译全过，
//     而其中一处写死 `0.0` ⟹ 那条 pass 换没换核对画面毫无影响，读数上"空间那一刀做了"是假的。
//     判法 = 按**调用形状**数（`(dC, dQ, nC, nQ, rC)` 这一串），不按"函数名出现次数"数。
//  ② **接线与选路分家**。`gbuffer_metalrough` 的读边在图侧恒发，而"这一臂到底吃哪枚编译产物"
//     的决定点若改成吃 `denoiseShape`（而不是交付分通道臂 `splitTailArm`），门关臂就悄悄换了核
//     ⟹ 逐位锚当场红。两侧各钉一次，且钉的是**自变量的名字**。
//     （2026-11-20 B′：这一族从 push 位换成了**按臂出变体**，于是多了"两态文本各长什么样"这一层
//       判据 —— 那部分不住这里，住在上面那条「B′ 编译期变体」用例与 `test_compute_bindings` 的
//       产物面用例里。本条只管接线。）
//  ③ **时域那条新路径渗进门关档**。同一条路径上插分支的写法实测让门关档与归档差出 ULP 而截图锚
//     读不出来（债-204 已删除那条 pass 的源文件），所以这里按**路径切片**判：
//     交付臂那条腿里该有的符号，在门关/legacy 那条腿里**一个都不许有**。
//     ⚠ 空间那一端**不能**照这个办法（在同一个编译单元里分两支）：2026-11-19 第一版试过，
//       σ 一变成运行时表达式，`/(2σ²)` 就折不成倒数，门关 / legacy 两枚锚各漂 38 / 43 个
//       1-LSB 像素 ⟹ 空间端走编译期分叉（B′），只有**时域**这一端留在运行时分支里（它不改
//       任何算术形状，实测两枚锚贡献为 0）。
//
// ## 与设备探针的分工
// 数值对不对（双线性坐标/权重、折减式、σ_eff 的 r⁴ 与"粗糙面不再下溢为 0"）在 **op28 / op29**
// （`tests/test_restir_gi_algebra.cppm`，`just test-gpu`）；这里钉的是**接线与门**——
// 两半缺一都有洞：只有探针 ⟹ 产品把式子抄回 pass 里照样绿；只有源树 ⟹ 式子本身写错没人知道。
//
// ## 变异红线（前一批每条都真跑验红过，读数 → `/tmp/opencode/noisefix/impl/README.md`；
//    旧 M5/M6（push 位写死 1）随那枚位一起作废，接替的是本文件 B′ 用例里的 M5′/M6′）
//   M1 核里去掉 r⁴ 项          → ①a 的 `sigmaNormal + r2 * r2` 红 + 探针 op29 红（w 掉回 3e-37）
//   M2 双线性换回 floor 单格    → ③a 的 `denoiseBilinearTaps(` 红 + 探针 op28 红
//   M3 折减换成归一化满权重     → ③b 的 `1.0 / sumW == 0` 与 `denoiseSupportFoldedAlpha` 计数红
//   M4 拆掉 splitTail 分叉      → ③c 的两条腿计数红 + 门关逐位锚 `93be0118` 红
//   M7 插值坐标不减 `0.5/D`     → 探针 op28 ①（对齐锚）红（源树这一层看不见，分工就写在上面）
TEST_CASE("2026-11-19 噪点批源树契约：粗糙度感知法向门（三处调用带中心粗糙度）/ 接线两侧同源 / 交付臂双线性取格与支撑折减") {
	const std::string kernel = stripComments(readShader("rtgi_atrous_kernel.slang"));
	const std::string atrous = stripComments(readShader("rtgi_atrous.comp.slang"));
	const std::string up = stripComments(readShader("rtgi_upsample.comp.slang"));
	const std::string shape = stripComments(readShader("rtgi_denoise_shape.slang"));
	const std::string temporal = stripComments(readShader("rtgi_denoise_temporal.comp.slang"));
	const std::string dn = stripComments(readRepoFile("kdx/frame/gi/rtgi_realtime_denoise.cppm"));
	const std::string deco = stripComments(readRepoFile("kdx/scene/render_graph/render_graph_feature_compiler_plans_rtgi_passes.cppm"));
	const std::string denoiseDeco
		= stripComments(readRepoFile("kdx/scene/render_graph/render_graph_feature_compiler_plans_rtgi_denoise.cppm"));
	const std::string giApp = stripComments(readRepoFile("kdx/app/render_features/main_gi.cppm"));
	const std::string cmakeReg = readRepoFile("kdx/CMakeLists.txt");  // 登记处：不剥注释（注释里有先例说明）
	for (const std::pair<std::string_view, const std::string&> f :
		{std::pair<std::string_view, const std::string&>{"rtgi_atrous_kernel", kernel},
		 {"rtgi_atrous", atrous}, {"rtgi_upsample", up},
		 {"rtgi_denoise_shape", shape}, {"rtgi_denoise_temporal", temporal},
		 {"rtgi_realtime_denoise", dn},
		 {"plans_rtgi_passes", deco}, {"plans_rtgi_denoise", denoiseDeco}, {"main_gi", giApp},
		 {"kdx/CMakeLists.txt", cmakeReg}})
		CHECK_MESSAGE(!f.second.empty(), "读不到 " << f.first << "（判据会在空串上恒真）");
	const std::string legacyPath = denoiseLegacyPath(temporal);
	REQUIRE_MESSAGE(legacyPath.find("if (mvOk && depthOk && normalOk)") != std::string::npos,
		"切不到门关/legacy 那条时域路径（仪器坏了：下面 ③ 的『门关不含新符号』会在空串上恒真）");
	const std::string bilPath = denoiseBilinearPath(temporal);
	REQUIRE_MESSAGE(bilPath.size() > 400, "切不到交付臂那条时域路径（函数签名改了要同步 helper）");

	// ── ①a 共享核：σ_eff 的 r⁴ 式子**只住核层**，两个消费者都不许自己写一份 ──
	// 🔴 这一组全部在 **ON 态（交付态）文本**上判：OFF 态（门关 / legacy 两枚逐位锚吃的那枚产物）
	//   里没有 σ_eff，它必须逐字保留基线那条常量式 —— 两态的分界与"为什么"见下面那条
	//   「B′ 编译期变体」用例，那里也钉了 OFF 态不许出现这些符号。
	// 两臂 = 两个实现体（`IEdgeStop` 的 EdgeStopRelative / EdgeStopBaseline）；泛型权重只有一份。
	const std::string kernelOn = functionBody(kernel, "struct EdgeStopRelative : IEdgeStop");
	const std::string kernelOff = functionBody(kernel, "struct EdgeStopBaseline : IEdgeStop");
	REQUIRE_MESSAGE(!kernelOn.empty(),
		"切不到交付臂的实现体（下面『交付臂没退回去』会在空串上恒真）");
	REQUIRE_MESSAGE(!kernelOff.empty(),
		"切不到逐位臂的实现体（下面『逐位档没被换核』会在空串上恒真）");
	CHECK_MESSAGE(countAll(kernel, "float rtgiNormalEdgeSigma(float sigmaNormal, float roughness)")
		== 1,
		"σ_eff 的定义不是恰一处：" << countAll(kernel, "float rtgiNormalEdgeSigma("));
	// 🔴 加项 = `r2 * r2`（r² 再平方 = pr⁴），且 r2 = roughness·roughness。写成 `roughness * roughness
	//   * roughness * roughness` 的左结合顺序会给出不同的数（浮点不满足结合律），而**逐位锚与画质
	//   读数都会跟着漂**——所以按这一串精确数。变异 M1（删掉加项）在这里红。
	const std::string sigmaFn
		= functionBody(kernel, "float rtgiNormalEdgeSigma(float sigmaNormal, float roughness)");
	REQUIRE_MESSAGE(!sigmaFn.empty(), "切不到 rtgiNormalEdgeSigma 的函数体");
	CHECK_MESSAGE(countAll(sigmaFn, "roughness * roughness") == 1,
		"r² 只准算一次（两次 = 同一份乘式写了两遍，谁改一处就会只生效一半）："
		<< countAll(sigmaFn, "roughness * roughness"));
	CHECK_MESSAGE(sigmaFn.find("sigmaNormal + r2 * r2") != std::string::npos,
		"σ_eff 不再是 `sigmaNormal + r2 * r2`（= σ_n + pr⁴；换成 r² 或 r 就是改了域，"
		"而推导那条『判据在角偏差平方域里』的口径是 r⁴ 的唯一理由）：" << sigmaFn);
	// 旧式（写死 σ_n 当分母）在**交付态**里不许回来：那正是本批修掉的下溢源。
	// 🔴 而它在 **OFF 态恰有一处**（= 逐位档现役的式子）—— 两态各判一次，一条判据同时钉住
	//   "交付态没退回去" 与 "逐位档没被换核"（少半边就是 M1′ / M5′ 那类漏法）。
	CHECK_MESSAGE(countAll(kernelOn, "2.0 * kSigmaNormal * kSigmaNormal") == 0,
		"交付臂里还留着一份 `2.0 * kSigmaNormal * kSigmaNormal`（σ_eff 没被消费 = 换了签名没换算式）");
	// 逐位臂的法向项 = 委托给单源函数；式子本身住 `rtgiFixedNormalWeight`（上面那条用例钉）。
	CHECK_MESSAGE(countAll(kernelOff, "rtgiFixedNormalWeight(") == 1,
		"逐位臂没走基线那条拼死 σ_n 的函数：" << countAll(kernelOff, "rtgiFixedNormalWeight("));
	// 🔴 绝对差深度项**只有一处定义**（逐位臂与湿面档共用 `rtgiAbsoluteDepthWeight`）：
	//   改 σ_d 只有一处可改 ⟹ 两档不可能换上不同的核。
	CHECK_MESSAGE(countAll(kernel, "2.0 * kSigmaDepth * kSigmaDepth") == 1,
		"绝对差深度项的处数不是 1：" << countAll(kernel, "2.0 * kSigmaDepth * kSigmaDepth"));
	REQUIRE_MESSAGE(!functionBody(kernel, "float rtgiAbsoluteDepthWeight(float depthC, float depthQ)").empty(),
		"切不到 rtgiAbsoluteDepthWeight 的函数体");
	CHECK_MESSAGE(countAll(kernel, "exp(-(dd * dd)") == 1,
		"绝对差深度项那条 exp 不是恰一处：" << countAll(kernel, "exp(-(dd * dd)"));
	for (const auto& [name, text] : {std::pair<std::string_view, const std::string&>{"atrous", atrous},
		 {"upsample", up}})
		CHECK_MESSAGE(countAll(text, "r2 * r2") == 0,
			"消费者 " << name << " 自己写了一份 r⁴（σ_eff 的第二处真相 = 两路核会分叉）");

	// ── ①b 三个调用点都传**中心格**粗糙度（按调用形状数，不按函数名数）──
	// 2026-11-22 起 à-trous 走泛型 `rtgiEdgeWeight<S>`（交付臂 = 相对深度口径）；湿面仍走 5 参便捷版。
	CHECK_MESSAGE(countAll(atrous, "rtgiEdgeWeight<S>(dC, dQ, nC, nQ, rC)") == 1,
		"à-trous 传给共享核的不是「泛型 + 中心格 rC」："
		<< countAll(atrous, "rtgiEdgeWeight<S>(dC, dQ, nC, nQ, rC)"));
	// 上采样三项与共享核不同轴（世界距离项吃 tent、支撑只有 2 全像素），所以它**只借 σ_eff 式子**。
	CHECK_MESSAGE(countAll(up, "rtgiAtrousEdgeWeight(") == 0,
		"上采样去调共享核了：它的深度项吃**相对差**、空间项是 tent，硬套 = 换掉它的支撑定义");
	CHECK_MESSAGE(countAll(up, "rtgiNormalEdgeSigma(kSigmaNormalUpsample, roughness)") == 1,
		"上采样的法向门不再吃同一个 σ_eff 式子："
		<< countAll(up, "rtgiNormalEdgeSigma(kSigmaNormalUpsample, roughness)"));

	// ── ②a à-trous / 上采样的粗糙度档：取数行每 pass 恰一处（**两态怎么选**归 B′ 那条用例）──
	CHECK_MESSAGE(countAll(atrous, "const float rC = g_metalrough.Load(int3(gpix, 0)).g;") == 1,
		"à-trous 交付态取中心格粗糙度的那一行不再是唯一一处（0 = 边被拆了；>1 = 两份取数真相）");
	CHECK_MESSAGE(countAll(up, "const float rC = g_metalrough.Load(int3(p, 0)).g;") == 1,
		"上采样交付态取粗糙度的那一行不再是唯一一处");
	// mapping **无条件**烘两处（2026-11-22 起两臂接口相同）；块数/选路/登记归 B′ 用例。
	CHECK_MESSAGE(countAll(dn,
		"bindings.push_back({\"g_metalrough\", HeapSlot{metalroughSlot}});") == 2,
		"节点体烘 metalrough mapping 的写点不是两处（à-trous + upsample）："
		<< countAll(dn, "bindings.push_back({\"g_metalrough\", HeapSlot{metalroughSlot}});"));
	// 装配层两侧吃**同一个局部量**（不同源的现场 = 边缘停止强度在 à-trous 与上采样之间分叉）。
	CHECK_MESSAGE(lineWithToken(giApp, "denoiseTail, denoise, splitTail)").empty() == false,
		"à-trous 注册不再把装配层折好的 splitTail 传给节点体");
	CHECK_MESSAGE(lineWithToken(giApp, "denoiseTail, splitTailArm)").empty() == false,
		"upsample 注册不再把**同一个** splitTailArm 传给节点体");

	// ── ②b 图侧读边**恒发**（不随门分叉）+ 节点体 mapping 覆盖 ──
	const std::string atrousDesc
		= functionBody(deco, "RgPassDesc rtgiAtrousPassDesc(const RtgiAtrousStage& stage");
	REQUIRE_MESSAGE(!atrousDesc.empty(), "切不到 rtgiAtrousPassDesc 的函数体");
	CHECK_MESSAGE(countAll(atrousDesc, "sampleRead(kGBufferMetalRoughName)") == 1,
		"à-trous 的 metalrough 读边不是恰一条："
		<< countAll(atrousDesc, "sampleRead(kGBufferMetalRoughName)"));
	// 这条边**不判门**（附件在 deferred 图每一档都在）：判据 = desc 里按门的分支仍只有原来两条。
	CHECK_MESSAGE(countAll(atrousDesc, "if (!lenName.empty())") == 1,
		"à-trous desc 里 lenName 那条按门发边的分支不再是恰一条（形状变了 = 下面那条 metalrough "
		"『不判门』的判据失去对照）");
	CHECK_MESSAGE(countAll(atrousDesc, "if (stage.prevName != kRtgiFixedName)") == 1,
		"à-trous desc 里按门发边的分支条数变了（多出一条 = metalrough 被按门分叉，"
		"而 mapping 是无条件烘的 ⟹ 门关档采样一枚图里没有的描述符）");
	CHECK_MESSAGE(countAll(functionBody(deco, "RgPassDesc rtgiUpsamplePassDesc("),
		"sampleRead(kGBufferMetalRoughName)") == 1,
		"upsample 的 metalrough 读边不是恰一条");
	// mapping：三处恒烘（à-trous / upsample 两臂接口相同 + 湿面那一枚只在交付臂存在）。
	CHECK_MESSAGE(countAll(dn,
		"bindings.push_back({\"g_metalrough\", HeapSlot{metalroughSlot}});") == 2,
		"节点体烘 metalrough mapping 的写点不是两处（à-trous + upsample）："
		<< countAll(dn, "bindings.push_back({\"g_metalrough\", HeapSlot{metalroughSlot}});"));
	// 反向半边：不许再出现"按臂烘"的包装（2026-11-22 起两臂都声明 binding，少烘 = VVL 声明未绑定）。
	CHECK_MESSAGE(countAll(dn, "if (roughAware)") == 0,
		"节点体又按臂烘 metalrough 了（两臂的 binding 面相同）");

	// ── ③a 交付臂那条路径：双线性取格 + 支撑折减 + 三条递推共用折减后的 α ──
	CHECK_MESSAGE(countAll(bilPath, "denoiseBilinearTaps(") == 1,
		"交付臂不再调 shape 的取格纯函数（0 = 式子被抄回 pass 里，探针失明；2 = 两份取格真相）");
	CHECK_MESSAGE(countAll(bilPath, "denoiseSupportFoldedAlpha(") == 2,
		"折减调用不是两处（慢历史 + 快历史各一次；改成一处 = 两条历史一条折一条不折）："
		<< countAll(bilPath, "denoiseSupportFoldedAlpha("));
	// 🔴 全文件不许出现 M4 那个形态：把幸存格用 `1/Σw` 放大成满权重（`docs/denoiser_mechanism_spec.md`
	//   §4.6 的验尸报告）。值归一化写的是 `/ sumW`（三处），α 只准乘 Σw（折减函数里那一处）。
	CHECK_MESSAGE(countAll(bilPath, "1.0 / sumW") == 0,
		"交付臂出现了 `1.0 / sumW`：M4 判死的『支撑不足 ⟹ 借邻格满权重』回来了");
	CHECK_MESSAGE(countAll(bilPath, "/ sumW") == 3,
		"三条递推的**值**不再共用同一次加权平均（颜色 / 二阶矩 / 快历史各一次）："
		<< countAll(bilPath, "/ sumW"));
	// 两条矩共用**同一个** alphaEff；快历史按自己的帽子算 α、但同样吃这一次折减。
	CHECK_MESSAGE(countAll(bilPath, "1.0 - alphaEff") == 2,
		"『两条矩同 alpha』这条红线断了（颜色与二阶矩的第三个实参必须逐字同一个变量）："
		<< countAll(bilPath, "1.0 - alphaEff"));
	CHECK_MESSAGE(countAll(bilPath, "1.0 - alphaFastEff") == 1,
		"快历史不再吃折减后的 α（或吃成了慢历史的 α ⟹ 双速机制作废、界与被约束者共用自由度）："
		<< countAll(bilPath, "1.0 - alphaFastEff"));
	// 帧数计数**不插值**：取权重最大的有效 tap 的计数，+1 之后上帽。
	CHECK_MESSAGE(bilPath.find("o.historyLen = min(slowLenSrc + 1.0, slowCap);")
			!= std::string::npos,
		"慢历史的帧数不再取『权重最大的有效 tap 的计数 +1 再上帽』");
	CHECK_MESSAGE(bilPath.find("min(fastLenSrc + 1.0, push.fastHistory)") != std::string::npos,
		"两条帧数计数不再取『同一枚 tap 的计数 +1 再上帽』（插值出来的帧数会把 α 与帽的比较变成浮点）");
	// Σw == 0 走**默认支**（与判死同形），不是 alpha=0 的 lerp。
	CHECK_MESSAGE(countAll(bilPath, "if (sumW <= 0.0)") == 1,
		"支撑为空的默认支不在了（换成 alpha=0 的 lerp = 二阶矩与两条计数留在默认支之外）");
	// 界（clamp-to-fast 的 3×3 盒）中心仍是 prevPx（floor 单格），不跟着取格插值。
	CHECK_MESSAGE(countAll(bilPath, "denoiseBilinearTapsAt(") == 0,
		"产品侧调用了带显式倍数的取格版本（倍数只准住 rtgi_signal_grid 的常量，见那份文件头）");

	// ── ③b shape 层：三个纯函数各一处，折减只做乘法（不做除法、不夹坐标）──
	CHECK_MESSAGE(countAll(shape, "float denoiseSupportFoldedAlpha(float alpha, float sumW)") == 1,
		"折减的定义不是恰一处");
	const std::string foldFn
		= functionBody(shape, "float denoiseSupportFoldedAlpha(float alpha, float sumW)");
	REQUIRE_MESSAGE(!foldFn.empty(), "切不到 denoiseSupportFoldedAlpha 的函数体");
	CHECK_MESSAGE(foldFn.find("return alpha * sumW;") != std::string::npos,
		"折减不再是 `return alpha * sumW;`（§4.6 处方的那一支）：" << foldFn);
	CHECK_MESSAGE(foldFn.find("/") == std::string::npos,
		"折减不再是『α 乘 Σw』这一条（出现除法 = 归一化回来了，M4 那把刀的原点）：" << foldFn);
	CHECK_MESSAGE(countAll(shape, "void denoiseBilinearTapsAt(float2 s, float downscale, out int2 i0, out float4 w)")
		== 1,
		"取格（显式档）的定义不是恰一处");
	const std::string tapsFn = functionBody(shape,
		"void denoiseBilinearTapsAt(float2 s, float downscale, out int2 i0, out float4 w)");
	REQUIRE_MESSAGE(!tapsFn.empty(), "切不到 denoiseBilinearTapsAt 的函数体");
	CHECK_MESSAGE(tapsFn.find("s - (0.5 / downscale)") != std::string::npos,
		"取格坐标不再先按样本点口径挪 0.5/D（对齐契约 → 本文件『半像素对齐』那条用例与探针 op28 ①）");
	CHECK_MESSAGE(tapsFn.find("floor(t)") != std::string::npos,
		"取格下标不是 floor（round / 裸 int2 截断会把画外那一格当成格内）：" << tapsFn);
	const std::string tapsWrap
		= functionBody(shape, "void denoiseBilinearTaps(float2 s, out int2 i0, out float4 w)");
	REQUIRE_MESSAGE(!tapsWrap.empty(), "切不到 denoiseBilinearTaps 的函数体（产品侧包装）");
	CHECK_MESSAGE(tapsWrap.find("denoiseBilinearTapsAt(s, float(kRtgiSignalDownscale)") != std::string::npos,
		"产品侧包装没把倍数取自唯一来源（自带一份 2 ⟹ 换档时这一处静默不跟）：" << tapsWrap);

	// ── ③c 门关/legacy 那条路径**不含**任何新符号（两条完整路径的分界）──
	for (std::string_view banned : {"denoiseBilinearTaps", "denoiseSupportFoldedAlpha", "sumW",
		 "alphaEff", "alphaFastEff", "tapW"}) {
		CHECK_MESSAGE(legacyPath.find(banned) == std::string::npos,
			"门关/legacy 路径里出现了 " << banned
			<< "（新机制渗进逐位锚那一档 ⟹ 93be0118 一族当场红；先例教训见文件头 ③）");
	}
	// 反向半边：分叉之后**两条腿都有人走**（只有新路径 = 门关档整条没了）。
	CHECK_MESSAGE(countAll(temporal, "denoiseTemporalBilinear(") == 2,
		"交付臂路径的定义 + 唯一调用不再是两处（定义 + 调用 = 一处入口）："
		<< countAll(temporal, "denoiseTemporalBilinear("));
}

// ── ReSTIR DI 的源树契约（initial/temporal/spatial/final/leaf；不跑 GPU 也要红）──────────────
TEST_CASE("DI 源树契约：pairwise MIS + 已删除的可见性复用（含 4c-2/3a 既有锚）") {
	const std::string di = stripComments(readShader("rtgi_di_initial.comp.slang"));
	const std::string tmp = stripComments(readShader("rtgi_di_temporal.comp.slang"));
	const std::string sp = stripComments(readShader("rtgi_di_spatial.comp.slang"));
	const std::string fin = stripComments(readShader("rtgi_di_final.comp.slang"));
	const std::string leaf = stripComments(readShader("rtgi_di_reservoir.slang"));
	const std::string hemi = stripComments(readShader("rtgi_hemi.slang"));
	CHECK_MESSAGE(!di.empty(), "读不到 rtgi_di_initial.comp.slang");
	CHECK_MESSAGE(!tmp.empty(), "读不到 rtgi_di_temporal.comp.slang");
	CHECK_MESSAGE(!sp.empty(), "读不到 rtgi_di_spatial.comp.slang");
	CHECK_MESSAGE(!fin.empty(), "读不到 rtgi_di_final.comp.slang");
	CHECK_MESSAGE(!leaf.empty(), "读不到 rtgi_di_reservoir.slang");
	const auto countOf = [](const std::string& text, std::string_view needle) {
		size_t n = 0;
		for (size_t at = text.find(needle); at != std::string::npos;
			at = text.find(needle, at + needle.size()))
	++n;
	return n;
	};

	// ── leaf（reservoir 代数契约 = 四条 pass 的共同真相源）──
	// 合并代数住在一个**持状态的累加器**里（`DiReservoirStream`）：状态只能经"流入动作 + 收尾动作"
	// 变。正向锚 = 结构体 + 五个流入动作 + 三种收尾 + 共用判据各一条签名；反向锚见下面那组 npos。
	CHECK(leaf.find("struct DiReservoirStream") != std::string::npos);
	CHECK(leaf.find("[mutating] void CountCandidate()") != std::string::npos);
	CHECK(leaf.find("[mutating] bool MergeRaw(DiReservoir src, float random, float target, float sourcePdf,")
		!= std::string::npos);
	CHECK(leaf.find("[mutating] bool MergeUpstream(DiReservoir incoming, float random, float targetNew)")
		!= std::string::npos);
	CHECK(leaf.find("[mutating] bool MergePairwiseNeighbor(DiReservoir neighbor, DiPairwiseMerge plan,")
		!= std::string::npos);
	CHECK(leaf.find("[mutating] bool ReweightCenter(DiReservoir canonicalSample, float random,")
		!= std::string::npos);
	CHECK(leaf.find("[mutating] void Close()") != std::string::npos);
	CHECK(leaf.find("[mutating] void CloseBiasCorrected(float pi, float piSum)") != std::string::npos);
	CHECK(leaf.find("[mutating] void ClosePairwise(uint countedNeighbors)") != std::string::npos);
	// 四个流入动作共用同一条选中判据与同一组拷贝语义（"一处随机一处不随机"在这里被结构性堵掉）。
	CHECK(leaf.find("held.M += candidates;") != std::string::npos);
	CHECK(leaf.find("held.weightSum += weightDelta;") != std::string::npos);
	// 🔴 选中判据 = **严格小于**（两条链同一条规定：边界相等不换样本；GI 的
	// `RestirGiStream::PushNormalized` 2026-11-14 起也是 `<`）。
	// 反向判据在下面（`<=` 的乘完再比形态不许出现在 DI leaf）。
	CHECK(leaf.find("if (!(random * held.weightSum < weightDelta))") != std::string::npos);
	CHECK(countOf(leaf, "held.weightSum < weightDelta") == 1);
	CHECK(leaf.find("random * held.weightSum <= weightDelta") == std::string::npos);
	// `MergeUpstream` 的三个乘数是**左结合**（`(t·w)·M`）：浮点上它与"调用方先算 `w·M`"不同值，
	// 所以这条式子的写法本身就是契约（改结合顺序 = 改画面）。
	CHECK(leaf.find("targetNew * incoming.weightSum * incoming.M") != std::string::npos);
	// 朴素收尾 + 分母下限的唯一落点（`Close` 与 `ClosePairwise` 共用 `diSafeDenominator`）。
	CHECK(leaf.find("held.weightSum = held.weightSum / diSafeDenominator(held.targetPdf * held.M);")
		!= std::string::npos);
	CHECK(leaf.find("/ diSafeDenominator(held.targetPdf * float(max(1u, countedNeighbors)));")
		!= std::string::npos);
	CHECK(leaf.find("return max(denominator, 1e-6);") != std::string::npos);
	CHECK(countOf(leaf, "diSafeDenominator(") == 3);  // 1 定义 + 2 调用（第三条收尾自己判 0）
	// 通道顺序（2026-11-13 起 = 六个逻辑字段，规格 §2.4）：
	//   第一张 = 样本身份与权重：asuint(weightSum) / asuint(targetPdf) / lightIndex / uvPacked
	//   第二张 = 候选数与样本年龄：M / age / 0 / 0（后两格保留恒 0）
	CHECK(leaf.find("b.sample = uint4(asuint(r.weightSum), asuint(r.targetPdf), r.lightIndex, uvPacked);")
		!= std::string::npos);
	CHECK(leaf.find("b.evidence = uint4(uint(r.M), r.age, 0u, 0u);") != std::string::npos);
	// UV 16+16 / M 与 age 各 32 位原值。
	CHECK(leaf.find("uint(saturate(r.sampleUV.x) * float(kDiUvFixedMax))") != std::string::npos);
	CHECK(leaf.find("| (uint(saturate(r.sampleUV.y) * float(kDiUvFixedMax)) << 16)")
		!= std::string::npos);
	// 🔴 reservoir 的字段数就是通道数：**六个**，且里面既没有可见性、也没有 pairwise 过权记账
	//（后者住在 `DiReservoirStream`，判据 = 它进不进那两张 UINT 图）。多一个字段 = 要么它进不了
	//  历史（那它不该在这儿），要么它进了历史（那它就是跨帧契约，得连规格 §2.4 一起改）。
	{
		const auto fieldsAt = leaf.find("struct DiReservoir");
		const auto bodyEndAt = leaf.find("};", fieldsAt);   // 结构体自己的收尾（不算进字段数）
		REQUIRE(fieldsAt != std::string::npos);
		REQUIRE(bodyEndAt != std::string::npos);
		const std::string fields = leaf.substr(fieldsAt, bodyEndAt - fieldsAt);
		CHECK(countOf(fields, ";") == 6);      // 六格 ⟺ 两张 UINT 图的六个通道
		CHECK(fields.find("lightIndex") != std::string::npos);
		CHECK(fields.find("sampleUV") != std::string::npos);
		CHECK(fields.find("weightSum") != std::string::npos);
		CHECK(fields.find("targetPdf") != std::string::npos);
		CHECK(fields.find("canonical") == std::string::npos);
		CHECK(fields.find("visibility") == std::string::npos);
		CHECK(fields.find("spatialDistance") == std::string::npos);
	}
	// 记账的家：只有两个 pairwise 动作读它，四个调用点连这个词都不许出现（见下面的反向锚）。
	CHECK(leaf.find("float canonicalCredit;") != std::string::npos);
	CHECK(leaf.find("canonicalCredit += plan.centerOvercount;") != std::string::npos);
	// 🔴 pairwise 两个动作的权重增量都必须**带上 target 那一乘**（`t · (w · 份额)`）。少乘一次
	// 当时不会有任何报错、也不改变像素（那时 `rtgi_di_out` 无消费者）—— 本轮实测就是这样错过去的，靠
	// SPIR-V 的 FMul 计数才抓到。这两条源树锚 + op21 sub 14 的数值对拍是它仅有的两道网。
	CHECK(leaf.find("target * (neighbor.weightSum * plan.neighborWeight), plan.candidates);")
		!= std::string::npos);
	CHECK(leaf.find("canonicalSample.targetPdf * (canonicalSample.weightSum * credit), canonicalSample.M);")
		!= std::string::npos);
	CHECK(leaf.find("const float credit = (countedNeighbors == 0u) ? 1.0 : canonicalCredit;")
		!= std::string::npos);
	// 🔴 三个"本仓自己定"的口径各钉一条**反向**：压位 / 有效位 / 8 位距离都不许回来。
	CHECK(leaf.find("kDiReservoirLightValidBit") == std::string::npos);
	CHECK(leaf.find("0x80000000") == std::string::npos);
	CHECK(leaf.find("kDiReservoirMMask") == std::string::npos);
	CHECK(leaf.find("kDiReservoirMaxAge") == std::string::npos);
	CHECK(leaf.find("kDiReservoirMaxDistance") == std::string::npos);
	CHECK(leaf.find("kDiReservoirVisChannelMax") == std::string::npos);
	// 🔴 **可见性复用整套已删除**（2026-11-13，判决 = scope cut，规格 §9 第 31 行）。
	// 反向锚点 = reservoir 里连字段都没有：可见性字段/屏幕距离字段/store/reuse 函数/量化常量
	// 一个都不许回来（旧机制的"必须有"断言在这里全部翻面）。
	CHECK(leaf.find("visibility") == std::string::npos);
	CHECK(leaf.find("spatialDistance") == std::string::npos);
	CHECK(leaf.find("void diReservoirStoreVisibility(") == std::string::npos);
	CHECK(leaf.find("bool diReservoirReuseVisibility(") == std::string::npos);
	CHECK(leaf.find("kDiVisibilityByteMax") == std::string::npos);
	CHECK(leaf.find("diVisibilityToByte") == std::string::npos);
	CHECK(leaf.find("diVisibilityFromByte") == std::string::npos);
	CHECK(leaf.find("kDiSpatialDistanceLimit") == std::string::npos);
	// 🔴 **旧的自由函数分解不许以薄包装回来**（本轮把状态收进累加器，不是给旧函数换层皮）：
	// 只要这些名字还在，"谁能改累加状态"就又回到注释里去了。签名级写法（不写裸前缀，避免
	// 误伤 `DiReservoirStream` 这类新名字）。
	CHECK(leaf.find("diReservoirEmpty") == std::string::npos);
	CHECK(leaf.find("bool diReservoirCombine(") == std::string::npos);
	CHECK(leaf.find("void diReservoirFinalize(") == std::string::npos);
	CHECK(leaf.find("diReservoirFinalizeBiasCorrected") == std::string::npos);
	CHECK(leaf.find("diReservoirFinalizePairwise") == std::string::npos);
	CHECK(leaf.find("bool diReservoirStream(") == std::string::npos);
	CHECK(leaf.find("diReservoirStreamNeighborWithPairwiseMIS") == std::string::npos);
	CHECK(leaf.find("diReservoirStreamCanonicalWithPairwiseStep") == std::string::npos);
	CHECK(leaf.find("float diMFactor(") == std::string::npos);
	CHECK(leaf.find("float diPairwiseMisWeight(") == std::string::npos);
	// 解码：两个无损字段各回各位。
	CHECK(leaf.find("r.M = float(evidence.x);") != std::string::npos);
	CHECK(leaf.find("r.age = evidence.y;") != std::string::npos);
	// 合并选中时样本年龄跟着样本走（唯一随样本拷贝的"证据"字段）。
	CHECK(leaf.find("held.lightIndex = src.lightIndex;") != std::string::npos);
	CHECK(leaf.find("held.age = src.age;") != std::string::npos);
	// 🔴 共用那一步只在本文件内被四个动作吃：四个调用点直接吃它 = 自己拼"权重增量 / 候选数增量"，
	// 拼错不报错。累加状态也只由动作写：调用点里没有一处 `stream.held =`（读是允许的）。
	CHECK(countOf(leaf, "Absorb(") == 5);  // 1 条定义 + 4 个动作各调一次
	const auto absentInPasses = [&](const char* needle) {
	CHECK(di.find(needle) == std::string::npos);
	CHECK(tmp.find(needle) == std::string::npos);
	CHECK(sp.find(needle) == std::string::npos);
	CHECK(fin.find(needle) == std::string::npos);
	};
	absentInPasses("Absorb(");
	absentInPasses("stream.held =");
	// 反向：4a/4b 的旧通道布局不许回来。
	CHECK(leaf.find("float(r.lightIndex), r.sampleUV.x, r.sampleUV.y, r.weightSum")
		== std::string::npos);
	CHECK(leaf.find("r.M, r.targetPdf, r.visibility, r.age") == std::string::npos);
	// 🔴 Stage 4c-2：编码/解码走 **两张 uint4**；`asfloat/asuint` 只准出现在 leaf 内部。
	//    反向：旧的"包 0 / 包 1"切分（按外部布局命名的四个函数）不许回来。
	CHECK(leaf.find("DiReservoir diReservoirDecode(uint4 sample, uint4 evidence)")
		!= std::string::npos);
	CHECK(leaf.find("DiReservoirBits diReservoirEncode(DiReservoir r)") != std::string::npos);
	CHECK(leaf.find("diReservoirPack0") == std::string::npos);
	CHECK(leaf.find("diReservoirPack1") == std::string::npos);
	CHECK(leaf.find("diReservoirUnpack") == std::string::npos);
	CHECK(leaf.find("r.weightSum = asfloat(sample.x);") != std::string::npos);
	CHECK(leaf.find("r.targetPdf = asfloat(sample.y);") != std::string::npos);
	// 有效性四条（规格 §9 第 15 行）：现算，不是位。
	CHECK(leaf.find("return r.M > 0.0 && r.targetPdf > 0.0 && r.weightSum > 0.0"
		" && r.lightIndex < maxLights;") != std::string::npos);
	// 🔴 「数过几条候选」与「这条样本能不能用」是**两条规定**（2026-11-14，规格 §2.4 / §4.1 /
	//   §4.2）：写端 = `diReservoirCountOnly`（唯一产出点 = initial 的遮挡分支），读端 =
	//   `diReservoirHasCandidates`（唯一消费者 = temporal 的入口）。上面那四条**一字未动**：
	//   新加的这一条不是把有效性放宽，是另一格问题。
	CHECK(leaf.find("bool diReservoirHasCandidates(DiReservoir r)") != std::string::npos);
	CHECK(leaf.find("DiReservoir diReservoirCountOnly(float candidates)") != std::string::npos);
	CHECK(leaf.find("r.M = candidates;") != std::string::npos);
	// 「只有候选数」这一档必须**仍然过不了**有效性四条：它只填 `M`，样本四格与 age 留零 ⟹
	// `targetPdf > 0` 与 `weightSum > 0` 两条同时为假。这条性质是 spatial / final 敢继续拿
	// `diReservoirIsValid` 当唯一闸门的根据（构造点只赋一个字段 = 判据不放宽的结构性保证）。
	CHECK(countAll(leaf, "diReservoirCountOnly") == 1);
	CHECK(countAll(leaf, "diReservoirHasCandidates") == 1);
	// 首条候选的占位随机数（规格 §4.2 / §4.3 的 `Combine(state, cur, 0.5, …)`）：2026-11-14 具名化。
	// 值**必须**还是 0.5（两档实验臂的逐位锚含两处调用点），定义只能有一处。
	CHECK(countAll(leaf, "kFirstCandidateRandom") == 1);
	CHECK(leaf.find("static const float kFirstCandidateRandom = 0.5;") != std::string::npos);
	// 调用面分工（正反各一条）：只有 temporal 问候选数，只有 initial 产这一档。
	// 谁把这两条混用，谁就让 final 拿 `lightIndex = 0` 去取一条并不存在的灯。
	CHECK(countAll(tmp, "diReservoirHasCandidates") == 1);
	CHECK(countAll(sp, "diReservoirHasCandidates") == 0);
	CHECK(countAll(fin, "diReservoirHasCandidates") == 0);
	CHECK(countAll(di, "diReservoirCountOnly(") == 1);
	CHECK(countAll(tmp, "diReservoirCountOnly") == 0);
	CHECK(countAll(sp, "diReservoirCountOnly") == 0);
	CHECK(countAll(fin, "diReservoirCountOnly") == 0);
	// spatial 侧的四条有效性一条都不能少（中心 / 邻居 × Basic 与 pairwise / 第二轮前的 held）。
	CHECK(countAll(sp, "diReservoirIsValid(") == 4);
	CHECK(countAll(fin, "diReservoirIsValid(") == 1);
	// ── age 的语义（2026-11-13：**样本年龄**，不再是可见性年龄）──
	//   ① 空 = 零初始化（`M` 因此是 0，前三条有效性判据即假）；② 编码/解码按 uint32 原值往返；
	//   ③ initial 不碰它（恒 0）；④ temporal 每次 +1、超过 `kMaxSampleAge = 32` 丢历史。
	//   ① 的锚点在三个调用点（`const DiReservoir empty = {};` 与累加器的 `= {}` 起步）；
	//   leaf 里**不该再有填零函数**（那条已进上面的反向锚：`diReservoirEmpty` 为 npos）。
	CHECK(leaf.find("b.evidence = uint4(uint(r.M), r.age, 0u, 0u);") != std::string::npos);
	CHECK(leaf.find("r.age = evidence.y;") != std::string::npos);
	// bias-corrected 收尾：`weightSum·pi/(targetPdf·piSum)`，分母 0 归 0（规格 §4.2 的 basic 归一化）。
	// 🔴 它**不走** `diSafeDenominator`：那条是"除以 1e-6"，这一条要求结果恰为 0。
	CHECK(leaf.find("[mutating] void CloseBiasCorrected(float pi, float piSum)")
		!= std::string::npos);
	CHECK(leaf.find("held.weightSum = (held.weightSum * pi) / denominator;") != std::string::npos);

	// ── initial：Stage 1 灯采样 + RIS + 初始**样本有效性**射线，**finalize 之后**写 reservoir ──
	CHECK(di.find("diSamplePointLight(") != std::string::npos);
	CHECK(di.find("diSampleDirectionalLight(") != std::string::npos);
	CHECK(di.find("diLightTargetPdf(") != std::string::npos);
	CHECK(di.find("import rtgi_di_reservoir;") != std::string::npos);
	CHECK(di.find("StructuredBuffer<GpuLight> g_diLights") != std::string::npos);
	CHECK(di.find("lightArray") == std::string::npos);
	CHECK(di.find("selectionPdf") != std::string::npos);
	CHECK(di.find("stream.CountCandidate();") != std::string::npos);
	// RIS 的权重算式（target ÷ 源密度）现在住在 leaf 的 `MergeRaw` 里；本文件只交参数。
	CHECK(di.find("stream.MergeRaw(src, random, target, selectionPdf, 1.0)") != std::string::npos);
	// 初始样本有效性射线走 SSOT（rtgi_di_visibility），本文件不再自己 RayQuery/TraceRayInline。
	CHECK(di.find("import rtgi_di_visibility;") != std::string::npos);
	CHECK(di.find("diTraceVisibilityRay(") != std::string::npos);
	CHECK(di.find("TraceRayInline(") == std::string::npos);
	CHECK(di.find("RayQuery<") == std::string::npos);
	// 🔴 射线仍在（样本有效性验证），但**不存可见性**：命中 ⟹ 保候选数、清样本（规格 §4.1）。
	CHECK(di.find("bool occluded = false;") != std::string::npos);
	CHECK(di.find("if (occluded)") != std::string::npos);
	CHECK(di.find("r.visibility") == std::string::npos);
	CHECK(di.find("diReservoirStoreVisibility") == std::string::npos);
	// initial 不碰 `age`（零初始化给的 0 就是"样本年龄 0"）。
	CHECK(di.find("r.age =") == std::string::npos);
	// 命中那一支：交一条**只有候选数**的 reservoir（`M` 保留、样本四格与 `age` 全 0），且在
	// 收尾之前早退。旧口径"两张图全 0"连 `M` 一起抹掉 ⟹ temporal 的 `historyLimit = 窗长·cur.M`
	// 当场塌成 0（2026-11-14 改掉；反向判据就在下面的 CHECK_MESSAGE）。
	{
		const auto occAt = di.find("if (occluded)");
		const auto countOnlyAt = di.find(
			"diReservoirEncode(diReservoirCountOnly(stream.held.M))", occAt);
		const auto branchEnd = di.find("return;", countOnlyAt);
		const auto finalizeAt2 = di.find("stream.Close();", occAt);
		REQUIRE(occAt != std::string::npos);
		REQUIRE(countOnlyAt != std::string::npos);
		REQUIRE(branchEnd != std::string::npos);
		REQUIRE(finalizeAt2 != std::string::npos);
		CHECK(countOnlyAt < finalizeAt2);  // 遮挡 ⟹ 早退，不走"收尾 + 存样本"那一段
		// 反向：这一支之内不许再出现"两张图都写零"。判"这一支之内没有"而不是"整个文件没有"——
		// 天空与"一条候选都没选中"那两支照旧写全零（那里连候选都没数，M 本来就该是 0）。
		const auto zeroInBranch = di.find("uint4(0u, 0u, 0u, 0u)", occAt);
		const bool branchClearsSampleOnly = zeroInBranch == std::string::npos
			|| zeroInBranch > branchEnd;
		CHECK_MESSAGE(branchClearsSampleOnly,
			"initial 的 occluded 分支又写回 uint4(0,0,0,0)：连 M 一起抹掉 = 这些像素的历史窗口每帧塌成 0");
	}
	// 天空那一支仍然两图全零（表面都不存在，"没候选"与"没样本"在这里确实是同一件事）。
	{
		const auto skyAt = di.find("if (d >= kFarDepth)");
		const auto occAt = di.find("if (occluded)");
		const auto zeroAt = di.find("g_outRes0[p] = uint4(0u, 0u, 0u, 0u);", skyAt);
		REQUIRE(skyAt != std::string::npos);
		REQUIRE(occAt != std::string::npos);
		REQUIRE(zeroAt != std::string::npos);
		CHECK(zeroAt < occAt);
	}
	// 🔴 finalize 必须在写 reservoir **之前**（Stage 4a 的唯一语义搬家）。
	const auto finalizeAt = di.find("stream.Close();");
	const auto encodeAt = di.find("diReservoirEncode(stream.held)");
	REQUIRE(finalizeAt != std::string::npos);
	REQUIRE(encodeAt != std::string::npos);
	CHECK(finalizeAt < encodeAt);
	// 两条通道各写一张图（`bits.sample` → res0、`bits.evidence` → res1）。
	CHECK(di.find("g_outRes0[p] = bits.sample;") != std::string::npos);
	CHECK(di.find("g_outRes1[p] = bits.evidence;") != std::string::npos);
	// 存的是 finalized weightSum（`rawWeightSum` 只喂给 finalize）；不再算 O。
	// 反向：**原始权重和不再由调用点抄进 reservoir**（它只能由累加器自己加出来）。
	CHECK(di.find("rawWeightSum") == std::string::npos);
	CHECK(di.find("r.weightSum =") == std::string::npos);
	CHECK(di.find("g_out[p] =") == std::string::npos);
	CHECK(di.find("rtgi_di_out") == std::string::npos);
	CHECK(di.find("restirGiBrdfTimesNoL(") == std::string::npos);
	// 表面历史新契约（A3c：与 GI 同四张布局，经共享 pack/unpack）。
	CHECK(di.find("restirGiPackSurface0(primarySurface)") != std::string::npos);
	CHECK(di.find("restirGiPackSurface1(primarySurface)") != std::string::npos);
	CHECK(di.find("restirGiPackSurface3(primarySurface)") != std::string::npos);
	CHECK(di.find("sceneViewDepth(P)") != std::string::npos);
	// 反向：4a 的旧打包不许回来（viewDepth 进 surf0.w / valid 进 surf1.w）。
	CHECK(di.find("float4(viewDepth, 0.0, 0.0, 0.0)") == std::string::npos);
	CHECK(di.find("float4(N, 1.0)") == std::string::npos);
	// 🔴 M 必须在 color 判据**之前**自增（数全部 16 槽，含空槽）；否则 RIS 归一化偏亮。
	const auto mAt = di.find("stream.CountCandidate();");
	const auto colorAt = di.find("restirGiLuminance(g.color.rgb)");
	REQUIRE(mAt != std::string::npos);
	REQUIRE(colorAt != std::string::npos);
	CHECK(mAt < colorAt);

	// ── temporal：**单像素重投影**（论文口径）+ M 钳制 + basic bias correction，0 射线 ──
	CHECK(tmp.find("import rtgi_di_reservoir;") != std::string::npos);
	CHECK(tmp.find("readTaaPrevViewProj()") != std::string::npos);
	CHECK(tmp.find("stream.MergeUpstream(") != std::string::npos);
	// 🔴 从空累加器起、用 cur.targetPdf 把 cur 合并回来（不是 `out = cur` 直接 combine）。
	// 第一条的随机数 = leaf 的具名常量（2026-11-14 具名化；语义 = 首条候选必选中，不是调参，
	// 值与等价的论证见 `rtgi_di_reservoir.slang::kFirstCandidateRandom`）。
	CHECK(tmp.find("stream.MergeUpstream(cur, kFirstCandidateRandom, cur.targetPdf)")
		!= std::string::npos);
	// 反向：字面量 `0.5` 不许再出现在这两条调用点上（具名化之后又退回字面量 = 第二份写法）。
	CHECK(countAll(tmp, "MergeUpstream(cur, 0.5") == 0);
	// 入口判据 = 「有没有候选数」，**不是**「样本能不能用」（规格 §4.2；这一格是 2026-11-14
	// 改的规定：initial 的遮挡那一档带着 M 与全零样本过来，按有效性早退就把这些像素的历史
	// 窗口塌成 0）。正向钉新判据，反向钉旧的那句 —— 把它改回去的人必须在这里被拦住。
	CHECK(countAll(tmp, "diReservoirHasCandidates(cur)") == 1);
	CHECK(countAll(tmp, "diReservoirIsValid(cur") == 0);
	// 但 `hist` 那一侧**照旧**是有效性四条（历史来自 final 的写回，那里永远不该有 count-only 档；
	// 真出现了就是上游漏网，宁可丢一帧历史也不能拿空样本去算 `g_diLights[hist.lightIndex]`）。
	CHECK(countAll(tmp, "diReservoirIsValid(hist, maxLights)") == 1);
	// 单像素重投影：重投影像素 = 唯一候选；9 邻域搜索与首匹配停必须**已删除**
	// （旧的 `kTemporalNeighborCount = 9u` / 抖动 / `foundNeighbor` / `break` 都不许回来）。
	CHECK(tmp.find("const int2 histPos = prevPos;") != std::string::npos);
	CHECK(tmp.find("const DiHistSurface histSurface = histSurfaceAt(histPos);")
		!= std::string::npos);
	CHECK(tmp.find("kTemporalNeighborCount") == std::string::npos);
	CHECK(tmp.find("kTemporalNeighborRadius") == std::string::npos);
	CHECK(tmp.find("foundNeighbor") == std::string::npos);
	CHECK(tmp.find("(jitter - 0.5)") == std::string::npos);
	CHECK(tmp.find("for (uint i = 0u; i < kTemporalNeighborCount") == std::string::npos);
	// 表面历史新契约（A3c）：四张图经共享 restirGiUnpackSurface（valid/材质哨兵统一判）。
	CHECK(tmp.find("restirGiUnpackSurface(") != std::string::npos);
	CHECK(tmp.find("g_histSurf0.Load") != std::string::npos);
	CHECK(tmp.find("g_histSurf1.Load") != std::string::npos);
	CHECK(tmp.find("g_histSurf2.Load") != std::string::npos);
	CHECK(tmp.find("g_histSurf3.Load") != std::string::npos);
	CHECK(tmp.find("surf1.w") == std::string::npos);
	// 表面匹配走标准判据（唯一实现 = restir_gi.slang），期望视深 = prevClip.w。
	CHECK(tmp.find("restirGiSameReceiverSurface(N, histSurface.nrm, prevViewDepth(prevClip), histSurface.viewDepth")
		!= std::string::npos);
	CHECK(tmp.find("kNormalThreshold = 0.5") != std::string::npos);
	CHECK(tmp.find("kDepthThreshold = 0.1") != std::string::npos);
	// `age` = **样本年龄**（uint），temporal 每次跨帧 +1。
	CHECK(tmp.find("hist.age += 1u;") != std::string::npos);
	CHECK(tmp.find("hist.age += 1.0;") == std::string::npos);
	// 🔴 可见性复用已删除（2026-11-13）：不再累加屏幕距离、不再有可见性年龄语义。
	CHECK(tmp.find("spatialDistance") == std::string::npos);
	CHECK(tmp.find("visibility") == std::string::npos);
	// M 钳制 / age 顺序：先钳 M、再 age++、再判 age 上限（规格 §4.2 的顺序）。
	{
		const auto limitAt = tmp.find("const uint historyLimit = uint(float(push.maxHistoryLength) * cur.M)");
		const auto clampAt = tmp.find("hist.M = min(hist.M, float(historyLimit));");
		const auto prevMAt = tmp.find("const float prevM = hist.M;");
		const auto ageIncAt = tmp.find("hist.age += 1u;");
		REQUIRE(limitAt != std::string::npos);
		REQUIRE(clampAt != std::string::npos);
		REQUIRE(prevMAt != std::string::npos);
		REQUIRE(ageIncAt != std::string::npos);
		CHECK(limitAt < clampAt);
		CHECK(clampAt < prevMAt);
		CHECK(prevMAt < ageIncAt);
		// 🔴 2026-11-13 起：`age` = **样本年龄**，超过本仓自定的 `kMaxSampleAge = 32` 就丢历史
		// （原样写 cur）。上限常量必须只有一处、拒绝必须紧跟在 age++ 之后。
		CHECK(tmp.find("static const uint kMaxSampleAge = 32u;") != std::string::npos);
		const auto ageLimitAt = tmp.find("if (hist.age > kMaxSampleAge)");
		REQUIRE(ageLimitAt != std::string::npos);
		CHECK(ageIncAt < ageLimitAt);
		CHECK(tmp.find("return cur;", ageLimitAt) != std::string::npos);
		// 反向：旧的"可见性年龄 ⟹ 不做 age 拒绝"与 maxHistoryLength 拒绝都不许回来。
		CHECK(tmp.find("if (hist.age >= push.maxHistoryLength)") == std::string::npos);
		CHECK(tmp.find("hist.age >= float(push.maxHistoryLength)") == std::string::npos);
		// 🔴 反向：**那道永不触发的位宽上限护栏**不许回来（`kMaxReservoirM = 0x3fff` 是旧打包
		// 布局的 14 位痕迹；测试档 historyLimit 吃**测试 initial** 的 cur.M = 16 槽 ⟹ 上限 20×16 = 320，
		// 永远够不着 16383；生产容量已由 P2-I I1 改为运行时 scene 灯数）。判据面 = DI 四条 pass，常量名与那个数各出现 **0 次**。
		{
			const auto noBitWidthClamp = [](const std::string& src, const char* tag) {
				CHECK_MESSAGE(countAll(src, "kMaxReservoirM") == 0, tag << ": kMaxReservoirM 回来了");
				CHECK_MESSAGE(countAll(src, "0x3fff") == 0, tag << ": 0x3fff 回来了");
			};
			noBitWidthClamp(di, "rtgi_di_initial");
			noBitWidthClamp(tmp, "rtgi_di_temporal");
			noBitWidthClamp(sp, "rtgi_di_spatial");
			noBitWidthClamp(fin, "rtgi_di_final");
		}
	}
	// basic bias correction：pi / piSum / temporalP / prevM + 新 leaf 函数。
	CHECK(tmp.find("const bool selectedPrevious = stream.MergeUpstream(hist, u01(hashU(salt)), tHist);")
		!= std::string::npos);
	CHECK(tmp.find("float pi = stream.held.targetPdf;") != std::string::npos);
	CHECK(tmp.find("float piSum = stream.held.targetPdf * cur.M;") != std::string::npos);
	CHECK(tmp.find("if (selectedPrevious)") != std::string::npos);
	CHECK(tmp.find("pi = temporalP;") != std::string::npos);
	CHECK(tmp.find("piSum += temporalP * prevM;") != std::string::npos);
	CHECK(tmp.find("stream.CloseBiasCorrected(pi, piSum);") != std::string::npos);
	// temporalP 在**上一帧面**（prevP/prevN/prevV）上求；tHist 在**当前**面。
	CHECK(tmp.find("diLightTargetPdf(histSamplePrev, prevP, prevN, prevV,")
		!= std::string::npos);
	CHECK(tmp.find("histSurface.material);") != std::string::npos);
	CHECK(tmp.find("diLightTargetPdf(histSampleCur, P, N, V, material)") != std::string::npos);
	CHECK(tmp.find("normalize(readSceneEyePos() - prevP)") != std::string::npos);
	// 债-211：上一帧表面点先 prevSceneToScene 搬回本帧渲染空间（灯位/眼睛/当前 shift 都同口径）；
	// 旧形态直接拿上一帧点当本帧点（含 DEBT 注释那次）不许回来。
	CHECK(tmp.find("const float3 prevP = prevSceneToScene(histSurface.pos);")
		!= std::string::npos);
	CHECK(tmp.find("const float3 prevP = histSurface.pos;") == std::string::npos);
	CHECK(tmp.find("sceneToRtSpace(histSurface.pos)") == std::string::npos);
	// C2b：temporal 的 mode 2 追射线（previous TLAS），Basic/Pairwise 档 0 射线。
	// 两枚 previous AS 各一个分支 ⟹ 两枚 RayQuery / 两次 TraceRayInline；两处都必须包在
	// `push.biasCorrectionMode == 2u` 之下（见下面的相对次序断言）。
	CHECK(countAll(tmp, "TraceRayInline(") == 2);
	CHECK(countAll(tmp, "RayQuery<") == 2);
	CHECK(tmp.find("g_prevTlas0") != std::string::npos);
	CHECK(tmp.find("g_prevTlas1") != std::string::npos);
	const auto rtAt = tmp.find("diPrevFaceClear(prevP, histSamplePrev, histType)");
	REQUIRE(rtAt != std::string::npos);
	const auto modeAt = tmp.find("if (push.biasCorrectionMode == 2u)");
	REQUIRE(modeAt != std::string::npos);
	CHECK(modeAt < rtAt);
	// 基本档的 temporalP 是原值逐位拷贝；可见性因子只乘在 mode 2 那一支。
	// 🔴 mode 2 被挡（histClear <= 0）必须在合并前 `return cur`：若照旧只把 temporalP 乘 0，
	// 选中被挡历史时 `pi` / `piSum` 同时归零，CloseBiasCorrected 会把整条 weightSum 写成 0。
	CHECK(tmp.find("const float histClear = diPrevFaceClear(prevP, histSamplePrev, histType);")
		!= std::string::npos);
	CHECK(tmp.find("if (histClear <= 0.0)") != std::string::npos);
	CHECK(tmp.find("temporalP = temporalPBase * histClear;") != std::string::npos);
	CHECK(tmp.find("temporalP = temporalPBase * diPrevFaceClear(") == std::string::npos);
	// ⚠ 不能拿 "spatial" 当判据：temporal 里合法地出现 `di_spatial` 以外的字样（如 `spatial` 变量名）。
	CHECK(tmp.find("di_spatial") == std::string::npos);
	CHECK(tmp.find("MIS") == std::string::npos);

	// ── permutation sampling 已删除（换回论文口径的单像素重投影；规格 §9 偏离表）──
	// 🔴 这一组是**反向**判据：旧机制若被顺手抄回来，这里必须红。种子函数 `jenkinsHash`
	// （唯一实现 = rtgi_hemi.slang）与 leaf 里的 `diApplyPermutationSampling` 一起下线。
	CHECK(tmp.find("jenkinsHash") == std::string::npos);
	CHECK(hemi.find("uint jenkinsHash(uint a)") == std::string::npos);
	CHECK(hemi.find("0x7ed55d16") == std::string::npos);
	CHECK(hemi.find("0xb55a4f09") == std::string::npos);
	CHECK(tmp.find("uniformRandomNumber") == std::string::npos);
	CHECK(tmp.find("diApplyPermutationSampling") == std::string::npos);
	CHECK(tmp.find("push.enablePermutationSampling") == std::string::npos);
	CHECK(leaf.find("diApplyPermutationSampling") == std::string::npos);
	CHECK(leaf.find("p.x ^= 3;") == std::string::npos);
	// 字段本身**已删除**（2026-11-14）：它在置换采样下线之后就没有过消费者，"保留只为布局
	// 稳定"那句话随机制一起走。三处都不许留名：shader 的 push struct、CPU 侧的构造体、
	// **反射生成物**（生成物是从 shader 反射的；这里在文本层先红，直接点名"字段回来了"）。
	// ⚠ 后两条先把"读到东西"钉住：路径拼空时 ifstream 静默给回空串，而"必须不含"在空串上
	//   恒真 = 假绿（本文件 `repoPath` 那段注释写明的同一条坑）。
	{
		const std::string diImpl = stripComments(readRepoFile("kdx/frame/gi/rtgi_di_impl.cppm"));
		const std::string diGenerated
			= readRepoFile("kdx/generated/compute_push_types_generated.cppm");
		CHECK_MESSAGE(!diImpl.empty(), "读不到 kdx/frame/gi/rtgi_di_impl.cppm");
		CHECK_MESSAGE(!diGenerated.empty(), "读不到 kdx/generated/compute_push_types_generated.cppm");
		CHECK(tmp.find("enablePermutationSampling") == std::string::npos);
		CHECK(diImpl.find("enablePermutationSampling") == std::string::npos);
		CHECK(diGenerated.find("enablePermutationSampling") == std::string::npos);
	}

// ── 沸腾过滤（Stage 4c-3a 的 ②）**已删除**（2026-11-13）：这一组是反向锚点 ──
	// 原来钉的是"判据在 leaf、归约+barrier 在本文件、过滤在 store 之前"。
	// 机制下线之后改钉反面，同时用"早退形态回来了"这条正向锚点把 `main` 的新形状钉住：
	// 没有 `groupshared` 就不再需要让越界线程跟着过 barrier，所以 `main` 该是第一行的守卫早退。
	CHECK(leaf.find("diReservoirBoilingWeight") == std::string::npos);
	CHECK(leaf.find("diReservoirShouldBoil") == std::string::npos);
	CHECK(leaf.find("10.0 / clamp(strength, 1e-6, 1.0) - 9.0") == std::string::npos);
	CHECK(tmp.find("diReservoirShouldBoil") == std::string::npos);
	CHECK(tmp.find("boilingGroupAverageNonzero") == std::string::npos);
	CHECK(tmp.find("kBoilingGroupThreads") == std::string::npos);
	CHECK(tmp.find("s_boilWeight") == std::string::npos);
	CHECK(tmp.find("s_boilAverage") == std::string::npos);
	// 同步面：本 pass 里**一条** `GroupMemoryBarrierWithGroupSync` 都不该有（有它就有组内归约）。
	CHECK(countOf(tmp, "GroupMemoryBarrierWithGroupSync") == 0);
	// push 两格：shader 侧与节点体侧都不许再出现（生成物从 shader 反射 ⟹ 一处漏就编不过，
	// 这条让它在文本层先红并直接点名"机制回来了"）。
	CHECK(tmp.find("boilingEnabled") == std::string::npos);
	CHECK(tmp.find("boilingStrength") == std::string::npos);
	// 节点体侧同样两格 + 装配层那两枚常量（`kDiBoilingEnabled` / `kDiBoilingStrength`）。
	const std::string diBody = stripComments(readRepoFile("kdx/rtgi_di_impl.cppm"));
	CHECK_MESSAGE(!diBody.empty(), "读不到 rtgi_di_impl.cppm");
	CHECK(diBody.find("boilingEnabled") == std::string::npos);
	CHECK(diBody.find("boilingStrength") == std::string::npos);
	CHECK(diBody.find("kDiBoiling") == std::string::npos);
	// 可见性复用的节点体侧同样不留名（2026-11-13）：参数/成员/push 赋值都不许回来。
	CHECK(diBody.find("enableVisibilityShortcut") == std::string::npos);
	CHECK(diBody.find("visibilityShortcut") == std::string::npos);
	// 🔴 早退形态（正向）：守卫是第一行 `return`，`inBounds` 那个为 barrier 而生的标志不许回来。
	CHECK(tmp.find("if (tid.x >= push.fullW || tid.y >= push.fullH)") != std::string::npos);
	CHECK(tmp.find("const bool inBounds = tid.x < push.fullW && tid.y < push.fullH;")
		== std::string::npos);
	// 合并产物**直接**写盘：`temporalResample` 的多条早退仍然各自 return 一个 reservoir 值
	// （这条与沸腾无关，是"某条分支自己写盘"那个分叉的守卫，保留）。
	CHECK(tmp.find("DiReservoir temporalResample(int2 p)") != std::string::npos);
	CHECK(tmp.find("storeReservoir(int2(tid.xy), temporalResample(int2(tid.xy)));")
		!= std::string::npos);
	CHECK(tmp.find("storeReservoir(p, cur)") == std::string::npos);
	CHECK(tmp.find("return cur;") != std::string::npos);
	// 空 reservoir = **零初始化**（leaf 不提供 `Empty()`）：两条早退各自 return 一个 `{}`。
	CHECK(countOf(tmp, "const DiReservoir empty = {};") == 2);
	// 累加器也必须 `= {}` 起步（`held.M` 的初值就是候选数累加的起点）。
	CHECK(tmp.find("DiReservoirStream stream = {};") != std::string::npos);
	// 反向：填零函数与"自己往状态里写"的形态都不许回来。
	CHECK(tmp.find("diReservoirEmpty") == std::string::npos);
	CHECK(tmp.find("stream.held =") == std::string::npos);
	// pairwise 的过权记账只属于 leaf 的累加器：本文件连这个词都不许出现。
	CHECK(tmp.find("canonicalCredit") == std::string::npos);
	


	// ── reservoir 附件必须是 UINT 图（Stage 4c-2）：位型经 blit 提交要逐位保持 ──
	// 正向：四份 shader 的 reservoir 声明都是 uint4；反向：同名的 float4 声明不许回来。
	CHECK(di.find("RWTexture2D<uint4> g_outRes0") != std::string::npos);
	CHECK(di.find("RWTexture2D<uint4> g_outRes1") != std::string::npos);
	CHECK(di.find("RWTexture2D<float4> g_outRes0") == std::string::npos);
	CHECK(tmp.find("Texture2D<uint4> g_curRes0") != std::string::npos);
	CHECK(tmp.find("Texture2D<uint4> g_histRes1") != std::string::npos);
	CHECK(tmp.find("RWTexture2D<uint4> g_outRes0") != std::string::npos);
	CHECK(tmp.find("Texture2D<float4> g_curRes0") == std::string::npos);
	CHECK(tmp.find("Texture2D<float4> g_histRes0") == std::string::npos);
	CHECK(tmp.find("RWTexture2D<float4> g_outRes0") == std::string::npos);
	CHECK(sp.find("Texture2D<uint4> g_src0") != std::string::npos);
	CHECK(sp.find("RWTexture2D<uint4> g_outRes1") != std::string::npos);
	CHECK(sp.find("Texture2D<float4> g_src0") == std::string::npos);
	CHECK(sp.find("RWTexture2D<float4> g_outRes0") == std::string::npos);
	CHECK(fin.find("Texture2D<uint4> g_res0") != std::string::npos);
	CHECK(fin.find("Texture2D<uint4> g_res1") != std::string::npos);
	CHECK(fin.find("RWTexture2D<uint4> g_shadeRes0") != std::string::npos);
	CHECK(fin.find("RWTexture2D<uint4> g_shadeRes1") != std::string::npos);
	CHECK(fin.find("Texture2D<float4> g_res0") == std::string::npos);
	CHECK(fin.find("RWTexture2D<float4> g_shadeRes0") == std::string::npos);
	// surf / out **仍是 fp16 signal 档**（按声明名精确断言，防止"一刀切全改 UINT"）。
	CHECK(di.find("RWTexture2D<float4> g_outSurf0") != std::string::npos);
	CHECK(fin.find("RWTexture2D<float4> g_out") != std::string::npos);

	// ── spatial：1 邻居 / 半径 32 / 反射夹回 / 表面+材质判据 / 标准 Combine，0 射线 ──
	CHECK(sp.find("import rtgi_di_reservoir;") != std::string::npos);
	CHECK(sp.find("import restir_gi_offsets;") != std::string::npos);
	CHECK(sp.find("StructuredBuffer<RestirNeighborOffset> g_neighborOffsets")
		!= std::string::npos);
	CHECK(sp.find("g_neighborOffsets[idx]") != std::string::npos);
	// 邻居下标折回（规格 §4.3 用到、定义在 §3.3）：绕 0 折一次 + 绕上界那条边再折一次，
	// 只有一个辅助函数与一条表达式的形状（2026-11-14；旧的四个 `if` 见下面的反向判据）。
	CHECK(sp.find("int mirrorIntoExtent(int v, int extent)") != std::string::npos);
	CHECK(sp.find("return (v < extent) ? v : (2 * extent - 1 - v);") != std::string::npos);
	CHECK(countAll(sp, "mirrorIntoExtent(") == 3);  // 1 定义 + x/y 各一次
	CHECK(sp.find("mirrorIntoExtent(nb.x, int(push.fullW))") != std::string::npos);
	CHECK(sp.find("mirrorIntoExtent(nb.y, int(push.fullH))") != std::string::npos);
	// 反向：四个 `if` 那一串算术不许回来。
	CHECK(sp.find("if (nb.x < 0)") == std::string::npos);
	CHECK(sp.find("2 * w - nb.x") == std::string::npos);
	CHECK(sp.find("2 * h - nb.y") == std::string::npos);
	// 🔴 两条链的这条算术**逐字同形**（各持一份是结构：extent 从各自的 push 取，本链全分辨率、
	//   GI 半分辨率；各写一套算术就不是结构而是两份真相）。逐字比函数体 ⟹ 任何一侧单独改就红，
	//   而"改一边忘了另一边"正是这类复制最稳定的失效方式。
	{
		const std::string giSpatial = stripComments(readShader("restir_spatial.comp.slang"));
		const auto mirrorBody = [](const std::string& text) {
			const auto at = text.find("int mirrorIntoExtent(int v, int extent)");
			return at == std::string::npos ? std::string("<读不到 mirrorIntoExtent>")
				: text.substr(at, text.find('}', at) - at);
		};
		const std::string diBody = mirrorBody(sp);
		CHECK_MESSAGE(diBody.find("abs(v)") != std::string::npos,
			"rtgi_di_spatial.comp.slang 里读不到 mirrorIntoExtent 的函数体");
		CHECK_MESSAGE(mirrorBody(giSpatial).find("abs(v)") != std::string::npos,
			"restir_spatial.comp.slang 里读不到 mirrorIntoExtent 的函数体");
		CHECK_MESSAGE(diBody == mirrorBody(giSpatial),
			"两条链的 mirrorIntoExtent 不再逐字同形（同一套折回算术出现第二份写法）");
	}
	// 判据 = restir_gi 的真函数（不新写一份）；阈值 = 规格 §5.1 的 DI 默认 0.5 / 0.1。
	CHECK(sp.find("restirGiSameReceiverSurface(") != std::string::npos);
	CHECK(sp.find("restirGiSameMaterial(") != std::string::npos);
	CHECK(sp.find("kNormalThreshold = 0.5") != std::string::npos);
	CHECK(sp.find("kDepthThreshold = 0.1") != std::string::npos);
	// 合并代数 = 与 temporal 同一个 leaf 函数，从空 reservoir 起把中心 finalized 权重乘回来。
	// 第一条吃同一个具名常量（规格 §4.3 的 `Combine(state, self, 0.5, …)`；值与理由 → leaf）。
		CHECK(sp.find("stream.MergeUpstream(self, kFirstCandidateRandom, self.targetPdf)") != std::string::npos);
		CHECK(countAll(sp, "kFirstCandidateRandom") == 1);   // 只有中心这一条吃它
		CHECK(countAll(sp, "MergeUpstream(self, 0.5") == 0);  // 反向：字面量不许退回来
		CHECK(sp.find("stream.Close();") != std::string::npos);
	// 邻居样本的 target 在**当前**接收面/材质上现算（不是邻居面）。
	CHECK(sp.find("diLightTargetPdf(nbSample, cur.pos, cur.nrm, V, cur.material)")
		!= std::string::npos);
	CHECK(sp.find("import rtgi_hemi;") != std::string::npos);
	// 🔴 spatial 0 射线（final visibility 只在 final 那一根）。
	// C2b：spatial 的 mode 2 追射线（**当前** TLAS，邻居是本帧表面），Basic/Pairwise 档 0 射线。
	// 两档是**编译期泛型实现体**（默认臂的 blocks 恒 false 且源码里没有 TraceRayInline），
	// 这是 Basic 逐位锚的结构性前提（push 运行时分支挡不住 Slang 的 fp 重排）。
	CHECK(countAll(sp, "TraceRayInline(g_tlas, RAY_FLAG_NONE, 0xFFu, rd)") == 1);
	CHECK(countAll(sp, "RayQuery<") == 1);
	CHECK(sp.find("interface IDiSpatialNeighborGuard") != std::string::npos);
	CHECK(sp.find("struct DiNeighborGuardBasic : IDiSpatialNeighborGuard") != std::string::npos);
	CHECK(sp.find("struct DiNeighborGuardRaytraced : IDiSpatialNeighborGuard") != std::string::npos);
	const auto basicGuard = sp.find("bool blocks(float3 nbPos, DiLight light, uint lightType) { return false; }");
	REQUIRE(basicGuard != std::string::npos);
	const auto rtGuard = sp.find("bool blocks(float3 nbPos, DiLight light, uint lightType) {", basicGuard + 1);
	REQUIRE(rtGuard != std::string::npos);
	CHECK(sp.find("TraceRayInline(", rtGuard) != std::string::npos);
	CHECK(sp.find("void main<G : IDiSpatialNeighborGuard>(uint3 tid : SV_DispatchThreadID)")
		!= std::string::npos);
	const auto spRtAt = sp.find("if (G.blocks(ns.pos, light, nbType))");
	REQUIRE(spRtAt != std::string::npos);
	// 命中时连 cachedResult 位一起清掉 ⟹ 该邻居不进第二轮 piSum 分母。
	CHECK(sp.find("cachedResult &= ~(1u << i);") != std::string::npos);
	// 反向：spatial 不读历史（历史只进 temporal）。
	CHECK(sp.find("histRes") == std::string::npos);
	CHECK(sp.find("histSurf") == std::string::npos);
	// 🔴 论文口径：邻居只按**有效性**筛选（2026-11-13 删掉参考实现的两条启发式）。
	// 反向判据 = 三枚 push 字段与两条分支**不许回来**（正向锚：它们的名字一个都不留）。
	CHECK(sp.find("numDisocclusionBoostSamples") == std::string::npos);
	CHECK(sp.find("targetHistoryLength") == std::string::npos);
	CHECK(sp.find("discountNaiveSamples") == std::string::npos);
	CHECK(sp.find("NAIVE_SAMPLING_M_THRESHOLD") == std::string::npos);
	CHECK(sp.find("max(push.numDisocclusionBoostSamples") == std::string::npos);
	CHECK(sp.find("r.M <= 2.0") == std::string::npos);
	// 正向：邻居数恒 = push 给的 neighborCount，只钳 32（位掩码只有 32 位），不随 self.M 变。
	CHECK(sp.find("const uint numSpatialSamples = min(push.neighborCount, 32u);")
		!= std::string::npos);
	CHECK(sp.find("min(numSpatialSamples, 32u)") == std::string::npos);
	// 🔴 可见性复用已删除（2026-11-13）：spatial 不再累加屏幕距离。
	CHECK(sp.find("spatialDistance") == std::string::npos);
	// 邻域偏移仍然照常算（夹回只影响读像素）。
	CHECK(sp.find("const int2 offset = neighborOffset(startIdx, i);") != std::string::npos);
	CHECK(sp.find("const int2 nb = clampNeighborToView(p + offset);") != std::string::npos);
	// 反向：没有 Jacobian（DI 的 reservoir 是灯索引，没有次级面测度比）。
	CHECK(sp.find("restirGiJacobian(") == std::string::npos);
	// ── Stage 4c-3a ③：spatial Basic bias correction（两轮结构；Basic 段内断言）──
	// ⚠ 源码经 stripComments：不能用注释当锚，用 Basic 段独有的代码行。
	const auto basicAt = sp.find("stream.MergeUpstream(self, kFirstCandidateRandom, self.targetPdf)");
	REQUIRE(basicAt != std::string::npos);
	CHECK(sp.find("uint cachedResult = 0u;", basicAt) != std::string::npos);
	CHECK(sp.find("int selectedIdx = -1;", basicAt) != std::string::npos);
	// 置位在 surface/material 判据之后、邻居有效性判据之前（标准顺序：无效 reservoir 的邻居
	// 仍进第二轮分母）。
	const auto cacheAt = sp.find("cachedResult |= (1u << i);", basicAt);
	const auto neighborValidAt = sp.find("if (!diReservoirIsValid(r, maxLights))", basicAt);
	REQUIRE(cacheAt != std::string::npos);
	REQUIRE(neighborValidAt != std::string::npos);
	CHECK(cacheAt < neighborValidAt);
	// RIS 选中时记 selectedIdx（中心被选中保持 -1）。
		CHECK(sp.find("if (stream.MergeUpstream(r, random, targetNb))") != std::string::npos);
	CHECK(sp.find("selectedIdx = int(i);") != std::string::npos);
	// 第二轮：只走 cachedResult；在邻居面重建被选样本；pi/piSum 初值吃 self.M。
	CHECK(sp.find("if ((cachedResult & (1u << i)) == 0u)") != std::string::npos);
		CHECK(sp.find("float pi = stream.held.targetPdf;") != std::string::npos);
		CHECK(sp.find("float piSum = stream.held.targetPdf * self.M;") != std::string::npos);
	CHECK(sp.find("const float ps = diLightTargetPdf(selectedAtNeighbor, ns.pos, ns.nrm, V,")
		!= std::string::npos);
	CHECK(sp.find("if (selectedIdx == int(i))") != std::string::npos);
	CHECK(sp.find("piSum += ps * neighborForM.M;") != std::string::npos);
		CHECK(sp.find("stream.CloseBiasCorrected(pi, piSum);") != std::string::npos);
	// ── Stage 4c-3b：spatial pairwise MIS（**非默认 mode**，`biasCorrectionMode == 1`）──
	CHECK(sp.find("uint  biasCorrectionMode;") != std::string::npos);
	CHECK(sp.find("if (push.biasCorrectionMode == 1u)") != std::string::npos);
	// 第一轮：邻居的有效性/计数顺序（无效 reservoir 也计入 validSpatialSamples）。
	CHECK(sp.find("uint validSpatialSamples = 0u;") != std::string::npos);
	const auto pairwiseAt = sp.find("if (push.biasCorrectionMode == 1u)");
	const auto validIncAt = sp.find("++validSpatialSamples;", pairwiseAt);
	const auto mZeroAt = sp.find("if (r.M <= 0.0 || !neighborValid)", pairwiseAt);
	REQUIRE(validIncAt != std::string::npos);
	REQUIRE(mZeroAt != std::string::npos);
	CHECK(validIncAt < mZeroAt);
	// 四个 target 的四个面组合（两两不同：当前面/邻居面 × 邻居灯/中心灯）。
		CHECK(sp.find("neighborOnCenter") != std::string::npos);
		CHECK(sp.find("targets.neighborOnNeighbor") != std::string::npos);
		CHECK(sp.find("targets.canonicalOnNeighbor") != std::string::npos);
		CHECK(sp.find("canonicalOnCenter") != std::string::npos);
	// 两步流 + 过权 + 归一化：全部走 leaf 的真函数。
		// 乘数由 leaf 算（`diPairwiseMergePlan` 吃 `DiPairwiseTargets` 的四格），流入走累加器动作；
	// 调用点不再自己拼 `w0` / `w1` / `M`。
	CHECK(sp.find("diPairwiseMergePlan(r, self, targets, numSpatialSamples)") != std::string::npos);
	CHECK(sp.find("stream.MergePairwiseNeighbor(") != std::string::npos);
		// 反向：退化值（零合格邻居 ⟹ 记账按 1）住在 leaf 的 `ReweightCenter` 里，本文件既不知道
	// 也不该知道有这份记账 —— 否则"补流的权重规则"就有两个落点（规格 §7 那一行只有一处说法）。
	CHECK(sp.find("canonicalCredit") == std::string::npos);
		CHECK(sp.find("stream.ReweightCenter(") != std::string::npos);
		CHECK(sp.find("stream.ClosePairwise(validSpatialSamples);")
		!= std::string::npos);
	// pairwise 与 Basic **不同时跑**：pairwise 段以 return 收口，Basic 两轮在它之后。
	const auto pairwiseReturnAt = sp.find("return;", pairwiseAt);
	const auto basicAfterPairwise =
		sp.find("stream.MergeUpstream(self, kFirstCandidateRandom, self.targetPdf)", pairwiseAt);
	REQUIRE(pairwiseReturnAt != std::string::npos);
	REQUIRE(basicAfterPairwise != std::string::npos);
	CHECK(pairwiseReturnAt < basicAfterPairwise);
	// leaf 侧的四条纯函数（pairwise 的代数唯一来源）。
		CHECK(leaf.find("float diCandidateShrink(float reference, float other)") != std::string::npos);
		CHECK(leaf.find("float diBalanceShare(float ownTarget, float otherTarget, float ownCandidates,")
		!= std::string::npos);
	// 四格 target 摆进一个结构、而不是四条松散参数（漏算哪一格在源码上看得出来）。
	CHECK(leaf.find("struct DiPairwiseTargets") != std::string::npos);
	CHECK(leaf.find("DiPairwiseMerge diPairwiseMergePlan(") != std::string::npos);
	CHECK(leaf.find("struct DiPairwiseMerge") != std::string::npos);
	// pairwise 的过权记账住在**累加器**里：reservoir 结构里没有它（字段数那条判据在上面），
	// 两张 UINT 字里也没有它的位置（`b.evidence` 只有 M / age / 两个保留槽）。
	CHECK(leaf.find("b.evidence = uint4(uint(r.M), r.age, 0u, 0u);") != std::string::npos);

	// ── final：读 **spatial** reservoir，权重直接乘，**每帧无条件追恰好一根**可见性 ──
	CHECK(fin.find("import rtgi_di_reservoir;") != std::string::npos);
	CHECK(fin.find("g_res0.Load") != std::string::npos);
	CHECK(fin.find("g_res1.Load") != std::string::npos);
	CHECK(fin.find("diReservoirDecode(") != std::string::npos);
	CHECK(fin.find("diReservoirIsValid(") != std::string::npos);
	CHECK(fin.find("g_diLights[r.lightIndex]") != std::string::npos);
	CHECK(fin.find("diSamplePointLight(") != std::string::npos);
	CHECK(fin.find("diSampleDirectionalLight(") != std::string::npos);
	CHECK(fin.find("restirGiBrdfTimesNoL(N, V, L, material)") != std::string::npos);
	// 🔴 2026-11-13：可见性复用整套删除（判决 = scope cut，规格 §9 第 31 行）。
	// 正向锚点 = "每帧无条件追一根"；反向锚点 = 复用分支/store/阈值常量/push 字段一个不留。
	// I2 Phase 2 起本文件有两条腿（编译期 #ifdef 门）：legacy 单射线 + 策略多 SSP。
	// 2026-12-27 起射线本体收进 `rtgi_di_visibility.slang::diTraceVisibilityRay`（与 initial 同源），
	// 本文件零 TraceRayInline/RayQuery；两条腿各自只调共享函数一次/一组。
	CHECK(fin.find("import rtgi_di_visibility;") != std::string::npos);
	CHECK(countOf(fin, "TraceRayInline(") == 0);
	CHECK(countOf(fin, "RayQuery<") == 0);
	CHECK(fin.find("diPointVisibilityRay") == std::string::npos);
	{
		const auto policyAt = fin.rfind("#ifdef POINT_SHADOW_POLICY");
		const auto elseAt = fin.rfind("#else");
		const auto endifAt = fin.find("#endif", elseAt);
		REQUIRE(policyAt != std::string::npos);
		REQUIRE(elseAt != std::string::npos);
		REQUIRE(endifAt != std::string::npos);
		REQUIRE(policyAt < elseAt);
		const std::string policyLast = fin.substr(policyAt, elseAt - policyAt);
		const std::string legacyLast = fin.substr(elseAt, endifAt - elseAt);
		// legacy 腿 = 单射线走同源函数，且点光也跳过灯具自身 ownerSlot。
		CHECK(countOf(legacyLast, "diTraceVisibilityRay(") == 1);
		CHECK(legacyLast.find("pointLightSkipInstance(g.params)") != std::string::npos);
		CHECK(countOf(legacyLast, "RayQuery<") == 0);
		// 策略腿 = 点光分支调策略入口、方向光调同一根共享单射线；几何/决策在下面 policyFn 段。
		CHECK(policyLast.find("diPointVisibilityPolicy(") != std::string::npos);
		CHECK(policyLast.find("diTraceVisibilityRay(") != std::string::npos);
		// 像素坐标（旋转种子）由策略函数内部取：调用点传 tid.xy，不再预先 hash。
		CHECK(policyLast.find("tid.xy") != std::string::npos);
	}
	CHECK(fin.find("diReservoirReuseVisibility") == std::string::npos);
	CHECK(fin.find("diReservoirStoreVisibility") == std::string::npos);
	CHECK(fin.find("kFinalVisibilityMaxAge") == std::string::npos);
	CHECK(fin.find("kFinalVisibilityMaxDistance") == std::string::npos);
	CHECK(fin.find("enableVisibilityShortcut") == std::string::npos);
	CHECK(fin.find("spatialDistance") == std::string::npos);
	CHECK(fin.find("visibility") != std::string::npos);  // 局部可见性标量仍在（着色乘数）
	CHECK(fin.find("g_tlas") != std::string::npos);
	CHECK(fin.find("rayTMax = max(length(sample.position - P) - kDiRayTMin, 0.0)")
		!= std::string::npos);
	// 可见性是一个标量（delta 灯三通道相同），直接写进 O。
	CHECK(fin.find("brdf * sample.radiance * visibility * r.weightSum") != std::string::npos);
	// reservoir 原样写到 shade 两张（帧末 commit 的源；本 pass 不改写它）。
	CHECK(fin.find("g_shadeRes0[p] = bits.sample;") != std::string::npos);
	CHECK(fin.find("g_shadeRes1[p] = bits.evidence;") != std::string::npos);
	// 反向：不和 shade 错位（输入是 spatial，不是 shade）。
	CHECK(fin.find("g_shadeRes0.Load") == std::string::npos);
	CHECK(fin.find("g_outRes") == std::string::npos);
	// 🔴 不再除 targetPdf·M：它们连名字都不该出现在 final 里（语义在 leaf 的 finalize）。
	CHECK(fin.find("r.weightSum") != std::string::npos);
	CHECK(fin.find("const float norm") == std::string::npos);
	CHECK(fin.find("/ max(") == std::string::npos);
	CHECK(fin.find("g_out[p] =") != std::string::npos);
	// I2 Phase 3c：EVSSM 分支不再是 TODO 回退——先查可用性，入图集走共享采样器，
	// 未入图集才回退单射线（不静默丢灯）。
	CHECK(readShader("rtgi_di_final.comp.slang").find("TODO(Phase 3)") == std::string::npos);
	CHECK(fin.find("import point_shadow_evssm;") != std::string::npos);
	CHECK(fin.find("kPointShadowBackendEvssm") != std::string::npos);
	{
		const auto fnAt = fin.find("float diPointVisibilityPolicy(");
		REQUIRE(fnAt != std::string::npos);
		const auto fnEnd = fin.find("#endif", fnAt);
		REQUIRE(fnEnd != std::string::npos);
		const std::string policyFn = fin.substr(fnAt, fnEnd - fnAt);
		// 决策入口 + 共享锥几何都经 point_shadow_policy / point_shadow_rt（不在这里重写一份）。
		CHECK(policyFn.find("pointShadowBackendForLight(") != std::string::npos);
		CHECK(policyFn.find("pointShadowSspForLight(") != std::string::npos);
		CHECK(policyFn.find("pointShadowRtConeDirection(") != std::string::npos);
		// EVSSM 腿 = 可用性查询 + 共享采样器；没有自己的循环（只有 SSP 平均那一个循环）。
		CHECK(policyFn.find("pointShadowEvssmLightAvailable(lightIndex)") != std::string::npos);
		CHECK(policyFn.find("samplePointEvssm(lightIndex, P, N, pixel)") != std::string::npos);
		// 逐帧确定性旋转（帧号推进）替代旧的像素固定相位。
		CHECK(policyFn.find("pointShadowRtFrameRotation(pixel, push.frameIndex)")
			!= std::string::npos);
		CHECK(countOf(policyFn, "for (") == 1);
		const auto evssmAt = policyFn.find("kPointShadowBackendEvssm");
		// 分支区 = 到 RT SSP 腿的第一个语句（`const float radius`）为止，不靠分号切片
		//（EVSSM 分支里现在有两条 return，第一个分号落在采样器那条上）。
		const auto evssmEnd = policyFn.find("const float radius", evssmAt);
		REQUIRE(evssmAt != std::string::npos);
		REQUIRE(evssmEnd != std::string::npos);
		const std::string evssmArm = policyFn.substr(evssmAt, evssmEnd - evssmAt);
		// 未入图集的面仍然恰好一根回退射线（不丢灯、不空实现）；入图集恰好一次采样。
		CHECK(countOf(evssmArm, "diTraceVisibilityRay(") == 1);
		CHECK(countOf(evssmArm, "samplePointEvssm(") == 1);
		CHECK(countOf(evssmArm, "pointShadowEvssmLightAvailable(") == 1);
	}
	// 不改 reservoir target/PDF，也不加可见性复用缓存（可见度仍只乘进 O）。
	CHECK(fin.find("targetPdf") == std::string::npos);
	CHECK(fin.find("visibilityCache") == std::string::npos);
	// 不碰 GI reservoir / 附件。
	CHECK(fin.find("restirGiReservoir") == std::string::npos);
	CHECK(fin.find("rtgi_fixed") == std::string::npos);
}

// ── I2 Phase 2：点光策略变体的 SPV 选择（旧 rt 原版 / 新三档策略变体，两条通路同一决策源）──
TEST_CASE("点光策略 SPV 选择：registry 与 DI final 都按 activeShadowFormPlan 选变体") {
	const std::string registry = stripComments(readRepoFile("kdx/frame/renderer/shader_registry.cppm"));
	const std::string fullscreen
		= stripComments(readRepoFile("kdx/frame/renderer/shader_registry_fullscreen.cppm"));
	const std::string diImpl = stripComments(readRepoFile("kdx/frame/gi/rtgi_di_impl.cppm"));
	CHECK_MESSAGE(!registry.empty(), "读不到 shader_registry.cppm");
	CHECK_MESSAGE(!fullscreen.empty(), "读不到 shader_registry_fullscreen.cppm");
	CHECK_MESSAGE(!diImpl.empty(), "读不到 rtgi_di_impl.cppm");

	// spec 表：原版行仍在，策略变体是纯追加的第二行（同一 mesh、只换 frag）。
	CHECK(registry.find("\"generated_shaders/point_shadow.frag.spv\"") != std::string::npos);
	CHECK(registry.find("\"generated_shaders/point_shadow.frag_POINT_SHADOW_POLICY.spv\"")
		!= std::string::npos);

	// 前向条目：off/rt（安全默认）→ 原版；rt_ssp/evssm/hybrid → 策略变体。
	CHECK(fullscreen.find("activeShadowFormPlan().pointShadows") != std::string::npos);
	CHECK(fullscreen.find("policyVariant ? \"point_shadow_policy\" : \"point_shadow\"")
		!= std::string::npos);

	// DI final：同一决策源；策略变体才加 binding 73。
	CHECK(diImpl.find("activeShadowFormPlan().pointShadows") != std::string::npos);
	CHECK(diImpl.find("\"generated_shaders/rtgi_di_final.comp_POINT_SHADOW_POLICY.spv\"")
		!= std::string::npos);
	CHECK(diImpl.find("\"generated_shaders/rtgi_di_final.comp.spv\"") != std::string::npos);
	CHECK(diImpl.find("pointShadowPolicySlot()") != std::string::npos);
}

// ── P1（2026-11-17 真 hitDist）源树契约：写者是 resolve 而**不是** trace / 三处写点全在门内 /
//    pack 走单一来源归一化 / 占位常数不许回来 / 两侧同一个决定点 ──────────────────────────────
//
// ## 这批文本锚各自挡哪一种"看着对"的改法
//  ① 把写者挪回 `rtgi_trace`（任务单原本就指着它）：尾与对照臂互斥 ⟹ `restir && denoiseShape` 时
//     trace **不在图里**，那张附件永远没人写 —— pack 读到的是"这张图从没写过"（首帧零、之后是
//     上一帧残值）。图上不红、VVL 不响，只有画面上 hitDist 变成与场景无关的常数。
//  ② 三处写点里有一处漏掉 `if (push.outHitDist != 0u)`：门关档那枚描述符**别名**到 `g_out`
//     自己（`rtgi_fixed` 的 storage 槽），漏一处 = 把米制距离盖进一阶矩 ⟹ 出厂/legacy 画面当场
//     炸。这条改法**是**响亮的，但响的位置离改动点很远（在另一个门上）。
//  ③ pack 里把归一化换成 `t/(t+viewZ)` 或 `min(t/maxDist,1)` 这类"自己推一份"：同一条链上两把尺
//     （resolve 的 external 臂已经在用 `denoiseNormHitDist`），P2 与厂商去噪器对撞时差里掺进归一化之差。
//     数值判据在设备探针 op26；这条文本锚钉的是"调用点吃的是那个函数"。
//  ④ pack 拿 guides0.x 那个**欧氏** viewZ 去归一化（两个 viewZ 就在相邻两行，最容易顺手拿错）：
//     斜面上差一个 cosθ，f 随之偏，症状是边缘处的历史权重错。
//  ⑤ 把 `kPlaceholderHitDist = 0.5` 请回来（回滚/局部 revert 的典型残留）：图上、VVL 上、画面上
//     都不响 —— `.w` 只是又变回一个常数，而这正是本刀存在的理由，所以必须有文本判据。
//  ⑥ 装饰器与节点体**各判一次门**（图边指 A 而描述符指 B）：两侧必须都经 `rtgiHitDistName`。
TEST_CASE("真 hitDist 源树契约：写者=resolve / 三处写点全在门内 / pack 走 denoiseNormHitDist+线性视深 / 占位 0.5 不回来 / 两侧同一个决定点") {
	const std::string resolve = stripComments(readShader("restir_resolve.comp.slang"));
	const std::string pack = stripComments(readShader("rtgi_denoise_pack.comp.slang"));
	const std::string impl = stripComments(readRepoFile("kdx/frame/gi/rtgi_restir_impl.cppm"));
	const std::string denoiseImpl = stripComments(readRepoFile("kdx/frame/gi/rtgi_denoise_impl.cppm"));
	const std::string graph = stripComments(readRenderGraphSource());
	const std::string deco = stripComments(readRepoFile("kdx/scene/render_graph/render_graph_feature_compiler_plans_rtgi_passes.cppm"));
	const std::string denoiseDeco
		= stripComments(readRepoFile("kdx/scene/render_graph/render_graph_feature_compiler_plans_rtgi_denoise.cppm"));
	// 🔴 每条都要先确认**读到了东西**：空串上 `find(...) == npos` 的否定式断言全恒真 = 假绿。
	CHECK_MESSAGE(!resolve.empty(), "读不到 restir_resolve.comp.slang");
	CHECK_MESSAGE(!pack.empty(), "读不到 rtgi_denoise_pack.comp.slang");
	CHECK_MESSAGE(!impl.empty(), "读不到 rtgi_restir_impl.cppm");
	CHECK_MESSAGE(!denoiseImpl.empty(), "读不到 rtgi_denoise_impl.cppm");
	CHECK_MESSAGE(!graph.empty(), "读不到 render_graph 接口面（主接口 + :model）");
	CHECK_MESSAGE(!deco.empty(), "读不到 plans_rtgi_passes");
	CHECK_MESSAGE(!denoiseDeco.empty(), "读不到 plans_rtgi_denoise");

	// ① 写者是 resolve：SPV 里那条 binding + 附件名（2026-12-08 legacy 生产段退役后，
	//    hitDist 的唯一写者就是 restir_resolve）。
	CHECK_MESSAGE(lineWithToken(resolve, "[[vk::binding(15, 0)]] RWTexture2D<float4> g_outHitDist;")
			.find("g_outHitDist") != std::string::npos,
		"resolve 不再声明 binding 15 的 g_outHitDist（hitDist 没有写者了）");
	// ② 三处写点**全部**在 `if (push.outHitDist != 0u)` 之内。计数判据：写点 3 处、门 3 道，
	//   少一道门就是 ② 那条"盖进 rtgi_fixed"的改法（数一处一处的 find 会被"多加一处写点"绕过，
	//   所以这里两头都数）。
	const int writes = countAll(resolve, "g_outHitDist[px] =");
	const int gates = countAll(resolve, "if (push.outHitDist != 0u)");
	CHECK_MESSAGE(writes == 3,
		"resolve 的 hitDist 写点不再是 3 处（天空 / 空 reservoir / 正常出口）：" << writes);
	CHECK_MESSAGE(gates == 3,
		"包住写点的门不再是 3 道（有一处无条件写入 = 门关档把距离盖进 rtgi_fixed）：" << gates);
	// 每处写点**紧跟**在自己的门之后（不是一句门包住全部：那种形态下新增写点会静默落在门外）。
	{
		size_t from = 0, paired = 0;
		while (true) {
			const size_t w = resolve.find("g_outHitDist[px] =", from);
			if (w == std::string::npos)
				break;
			const size_t g = resolve.rfind("if (push.outHitDist != 0u)", w);
			if (g != std::string::npos && resolve.substr(g, w - g).find('}') == std::string::npos)
				++paired;
			from = w + 1;
		}
		CHECK_MESSAGE(paired == 3,
			"有写点不在自己那道 `if (push.outHitDist != 0u)` 的花括号里：" << paired);
	}
	// 哨兵 = `push.tMax`（两处早退），且米制距离只算**一次**（提到 splitSpecular 之外，
	// 两支共用同一个 length(...) —— 外部尾的归一化值与自研尾的米制值必须来自同一条算式）。
	// 债-210：RT 样本与渲染空间 P 相减会偏一个 rtgiGridShift，米制距离必须吃 P_rt。
	CHECK_MESSAGE(countAll(resolve,
		"sky ? push.tMax : length(reservoir.hit.point - P_rt)") == 1,
		"hitDist 的算式不再是**唯一**一处（两支各算一份 = 两尾对撞时差里掺进算术之差）");
	CHECK(resolve.find("length(reservoir.hit.point - P)") == std::string::npos);
	CHECK_MESSAGE(countAll(resolve, "float4(push.tMax, 0.0, 0.0, 0.0)") == 2,
		"天空 / 空 reservoir 两处早退不再写同一枚哨兵");
	// ③④ pack 侧：读 `.x`、归一化走单一来源、视深是**线性**的那个（sceneViewDepth）。
	// ⚠ P1.5 起这一条式子是**三行**（三元 + 多一个实参 ⟹ 超 100 列必须折行），所以锚点不再
	//   按"整行取出来再找名字"，改成按**独立的小片段**逐个找（每片段都在某一行里完整出现）。
	//   这样以后折行/换实参顺序都不会误红，而"名字被删/被换"照样红（片段本身就是名字）。
	const std::string packCall = pack;  // 全文找（片段级），行级锚点在下面 hitMeters 那一行
	// 三个操作数各钉一次（doctest 只吃单个二元比较；而且少喂一个操作数正是本项目抓过的形态，
	// 合在一条里就分不清是哪一个没了）。
	CHECK_MESSAGE(lineWithToken(pack, "denoiseNormHitDist(hitMeters, viewZLinear, rough,")
			.find("push.hitDistMeterScale)") != std::string::npos,
		"pack 的归一化调用不再是 denoiseNormHitDist(hitMeters, viewZLinear, rough, "
		"push.hitDistMeterScale)（自己推一份归一化 = 同一条链上两把尺；米刻度不吃 push = 热载改不到）。"
		"⚠ 第二实参 P3 起是**具名局部量** `viewZLinear`（同一个值被 mvZ 与视深附件共用），"
		"所以「线性口径」这条判据挪到下面那条钉 `viewZLinear` 定义的地方，本条不再内联找名字");
	// 🔴 P3 起线性视深只算**一次**并起名：`viewZLinear = valid ? sceneViewDepth(P) : 0.0`。
	//   这条同时钉三件事：① 线性口径的唯一来源仍是 `sceneViewDepth`（不是欧氏 `viewZ`，两者差
	//   一个 cosθ，掠射面上差 2 倍以上）；② 归一化 / mvZ / 视深附件**共用同一个值**（各算一份
	//   = 同一格三个"多深"，两档对撞时那份差不是信号之差）；③ 天空格写 0 而不是非有限数。
	CHECK_MESSAGE(lineWithToken(pack, "viewZLinear = valid ? sceneViewDepth(P) : 0.0;").empty() == false,
		"`viewZLinear` 不再是「valid ? sceneViewDepth(P) : 0.0」这唯一一行（换成欧氏 viewZ、"
		"或各消费点各算一次 = 同一条链上两把深度尺）");
	CHECK_MESSAGE(countAll(pack, "sceneViewDepth(") == 1,
		"pack 里 `sceneViewDepth(` 出现 " << countAll(pack, "sceneViewDepth(")
		<< " 次（须恰 1 = 那一行定义；多一处 = 第二份线性视深）");
	// 天空档那三行（`normHitDist = valid` / `? denoiseNormHitDist(...)` / `: 0.0;`）各钉一次存在性：
	// lineWithToken 找不到返回**空串**，所以判据是"非空"，不是跟 npos 比（那是一次类型错误，
	// 编译器替我抓到了）。复合条件先落 bool —— doctest 只吃单个二元比较。
	const bool packSkyTernaryHead = !lineWithToken(pack, "normHitDist = valid").empty();
	const bool packSkyTernaryZero = !lineWithToken(pack, ": 0.0;").empty();
	CHECK_MESSAGE(packSkyTernaryHead,
		"pack 的天空三元式头一行没了（valid ? ... : 0.0 的形态破了）");
	CHECK_MESSAGE(packSkyTernaryZero,
		"pack 的天空档不再写 0.0（天空格拿哨兵冒充远界 = 合同语义破）");
	CHECK_MESSAGE(lineWithToken(pack, "normHitDist = valid")
			.find("denoiseNormHitDist(") == std::string::npos,
		"归一化调用被塞回同一行的三元表达式（该行会长过 100 列被折行，锚点会随折行漂）");
	CHECK_MESSAGE(lineWithToken(pack, "hitMeters = valid ? max(g_hitdist.Load(")
			.find(".x") != std::string::npos,
		"pack 不再只读 `rtgi_hitdist` 的 `.x`（附件契约里 `.gba` 没有定义）");
	// 🔴 `.w` 那一格喂给打包函数的必须是归一化值，而不是占位常数或米制值
	CHECK_MESSAGE(lineWithToken(pack, "g_outRadiance[px] = denoisePackRadianceHitDist(")
			.find("normHitDist)") != std::string::npos,
		"radiance.w 不再吃归一化值（.w 又变成常数或米数 = 外部参考合同的量纲破掉）");
	// ⑦（P1.5）米刻度 s 的**两条消费路都吃 push**，而公式只有**一处**（`denoiseNormHitDist`）。
	// 🔴 判的不是"有这个字"，而是"两个调用点各喂了一次实参"：少喂一处 = 那一臂自己拿 1.0 的
	//   旧档跑（画面上只是"那一臂的 hitDist 又扁了"），而两臂对撞正好就废在这一点上。
	CHECK_MESSAGE(countAll(pack, "push.hitDistMeterScale") == 1,
		"pack 的归一化调用不再恰好吃一次 push.hitDistMeterScale："
			<< countAll(pack, "push.hitDistMeterScale"));
	CHECK_MESSAGE(countAll(resolve, "push.hitDistMeterScale") == 1,
		"resolve（外部厂商臂）的归一化调用不再恰好吃一次 push.hitDistMeterScale："
			<< countAll(resolve, "push.hitDistMeterScale"));
	const std::string shape = stripComments(readShader("rtgi_denoise_shape.slang"));
	CHECK_MESSAGE(!shape.empty(), "读不到 rtgi_denoise_shape.slang");
	// 公式形状：只有 A=3 乘 s，B=0.1 与 C=20 都不乘（B 无量纲、C 在 lerp 里）。
	CHECK_MESSAGE(lineWithToken(shape, "const float f = (3.0 * meterScale + abs(viewZ) * 0.1)")
			.find("* lerp(20.0, 1.0, smc);") != std::string::npos,
		"归一化的分母不再是 (3·s + 0.1·|viewZ|) · lerp(20,1,smc) 这个形状（s 乘错对象 = 两档之比"
		"不再是 100，op26 的 ⑪ 那条关系判据也会红，但那要跑设备；这条不跑设备就能红）");
	// B=0.1 与 C=20 各判一次（两个不同的错法，合成一条就说不清是谁没了）。
	CHECK_MESSAGE(shape.find("0.1 * meterScale") == std::string::npos,
		"s 被顺手乘到了 B（0.1 无量纲，乘了 = 两档比值不再是 100）");
	CHECK_MESSAGE(shape.find("20.0 * meterScale") == std::string::npos,
		"s 被顺手乘到了 C（20 在 lerp 里是纯倍率，乘了 = 两档比值不再是 100）");
	// 节点体那侧：两处都从**活值**现取，不是构造期拷档。
	CHECK_MESSAGE(lineWithToken(denoiseImpl, ".hitDistMeterScale = denoise->value.hitdistMeterScale,")
			.find("denoise->value") != std::string::npos,
		"pack 的米刻度不再逐帧现取活值（拷进成员 = 热载改不到，而这枚键的全部意义是扫档不重启）");
	CHECK_MESSAGE(lineWithToken(impl, ".hitDistMeterScale = denoise->value.hitdistMeterScale,")
			.find("denoise->value") != std::string::npos,
		"resolve 的米刻度不再逐帧现取活值（同上，且两臂会同档不同值）");
	// ⑤ 占位常数不许回来（整份源文件级：出现即红，包括注释里被 stripComments 抹掉的那类笔误）
	CHECK_MESSAGE(pack.find("kPlaceholderHitDist") == std::string::npos,
		"`kPlaceholderHitDist` 回到了 pack（.w 又变回假 0.5，而本刀的全部意义就是把它换掉）");
	// ⚠ 这里**不**再加一条"pack 里不许出现 0.5"：那一格 uv 计算本来就有 `+ 0.5`（纹素中心），
	//   写出来要么恒假要么被上面那条 || 掉 = 假绿判据（本项目反复抓的形态）。占位常数的回归由
	//   上面那条 `kPlaceholderHitDist` + 这一条 ".w 必须吃 normHitDist" 两两夹住。
	// ⑥ 两侧同一个决定点：装饰器与节点体都经 `rtgiHitDistName`，谁都不许自己判门
	const std::string hitFn = functionBody(graph, "rtgiHitDistName(bool denoiseTail)");
	REQUIRE_MESSAGE(!hitFn.empty(), "切不到 rtgiHitDistName 的函数体");
	// doctest 只吃单个二元比较（复合条件先落 bool，本文件那条老规矩）
	const bool gateFirst = hitFn.find("if (!denoiseTail)") == hitFn.find("if (");
	const bool returnsContract = hitFn.find("return kRtgiHitDistName;") != std::string::npos;
	CHECK_MESSAGE(gateFirst, "hitdist 决定点的门不再是第一道：" << hitFn);
	CHECK_MESSAGE(returnsContract,
		"hitdist 决定点不再返回那枚契约常量（换名字 = 与写者/读者两侧脱钩）：" << hitFn);
	// ⚠ 2026-11-18 P2b：resolve 的**图声明**整块从 `insertRestirPasses` 搬进
	//   `restirResolvePassDesc`（那条函数原来认知复杂度贴线，而"插在哪"与"这条 pass 读哪写哪"
	//   是两件事；同文件早就是"一条 pass 一个函数"的形态）。**判据没变**，只是切体换了签名：
	//   「装饰器按空串决定发不发边」现在住在 helper 的那个挂载循环里。
	const std::string resolveFn = functionBody(deco, "RgPassDesc restirResolvePassDesc(");
	REQUIRE_MESSAGE(!resolveFn.empty(), "切不到 restirResolvePassDesc 的函数体（判据会在空串上恒真）");
	CHECK_MESSAGE(resolveFn.find("if (!name.empty())") != std::string::npos,
		"装饰器不再按空串决定发不发那几条输出边（门关发边 = 引用未申报的附件，图编译当场拒）");
	// 🔴 三条可选边（hitdist / 两路方差）共用同一个挂载循环 ⟹ 循环头**必须三条都在**：
	//   循环体只写 `name`，少喂一条名字不会有任何别的判据变红（那条边就静默消失了）。
	const std::string optLoop = lineWithToken(resolveFn, "for (const auto name :");
	REQUIRE_MESSAGE(!optLoop.empty(), "找不到那条可选输出边的挂载循环");
	CHECK_MESSAGE(optLoop.find("hitDistName") != std::string::npos,
		"挂载循环里少了 hitDistName（P1 那条边静默消失）：" << optLoop);
	CHECK_MESSAGE(optLoop.find("momentsName") != std::string::npos,
		"挂载循环里少了 momentsName（diffuse 那张方差图没人写）：" << optLoop);
	CHECK_MESSAGE(lineWithToken(deco, "restirResolvePassDesc(depthName, spatial, rtgiHitDistName(")
			.find("rtgiHitDistName(") != std::string::npos,
		"生产段那条输出边不再吃决定点的返回值（自己判门 = 与节点体各判一次）");
	// 那条调用已长到两行，按**片段**找（整行锚会随折行漂，理由逐字同上面 pack 那三条片段锚）。
	const bool varianceArg = !lineWithToken(deco,
		"rtgiFixedVarianceName(splitTail)),").empty();
	CHECK_MESSAGE(varianceArg,
		"方差图的判点不再是那个决定点的返回值（自己判门 = 与节点体各判一次）");
	// ⚠ 2026-11-18 P2a：节点体那两段（换算 + 领槽/别名）合成了一个 helper
	//   `ensureResolveAuxSlot`（hitdist 与 moments 是同一条契约的两个实例，各写一份迟早漂；
	//   合完 ctor 的认知复杂度也从贴线 15 落到有余量）。**判据没变**，只是形状变了：
	//   「换算只准经决定点那个函数」= 调用点的第一个实参必须是 `rtgiHitDistName(...)`；
	//   「门关档别名到本 pass 的另一条输出」= 调用点给的 fallback 是 fixed 的 storage，
	//   而 helper 体内"名空 ⟹ 不领新图、直接用 fallback"那一条仍然单独钉（见下面两条）。
	CHECK_MESSAGE(lineWithToken(impl, "ensureResolveAuxSlot(rtgiHitDistName(denoiseTail)")
			.find("fixedTarget->storage") != std::string::npos,
		"节点体不再经同一个函数换算名字、或门关档的别名目标不再是 rtgi_fixed 的 storage 槽"
		"（那里再判一次 denoiseShape = 第二条路；换成领一张新图 = 门关多一张附件，逐位锚红）");
	const std::string auxFn = functionBody(impl, "RtgiResolveAuxSlot ensureResolveAuxSlot(");
	REQUIRE_MESSAGE(!auxFn.empty(), "切不到 ensureResolveAuxSlot 的函数体");
	// 名空 = 不领图（`ensure(` 根本不调）+ 用调用方给的别名槽；名非空 = 领真槽。
	const bool aliasBranch = auxFn.find("if (name.empty())") != std::string::npos
		&& auxFn.find(".storage = fallback}") != std::string::npos;
	const bool trueBranch = auxFn.find(".storage = target->storage}") != std::string::npos;
	CHECK_MESSAGE(aliasBranch,
		"门关档不再把可选输出别名到调用方给的槽（SPV 声明了那条 binding，mapping 少一条"
		" = 启动期抛；换成领一张新图 = 门关多一张附件，逐位锚红）");
	CHECK_MESSAGE(trueBranch, "尾在档不再领真槽（可选输出被无条件别名 = 写进别人的图）");
	// 门关档的别名：**有**那张图时领真槽，**没有**时别名到 g_out 的 storage 槽。
	const size_t aliasAt = impl.find("hitDistSlot = hitAux.storage;");
	const size_t trueAt = impl.find("outHitDist = hitAux.active;");
	const bool aliasAfterGate = aliasAt != std::string::npos && trueAt != std::string::npos
		&& aliasAt > impl.rfind("ensureResolveAuxSlot(rtgiHitDistName(", aliasAt);
	CHECK_MESSAGE(aliasAfterGate,
		"门关档不再把 g_outHitDist 别名到 rtgi_fixed 的槽（SPV 声明了 binding 15，mapping 少一条"
		" = 启动期抛；换成领一张新图 = 门关多一张附件，逐位锚红）");
	CHECK_MESSAGE(lineWithToken(impl, ".outHitDist = outHitDist ? 1u : 0u,").find("outHitDist")
			!= std::string::npos,
		"push 位不再吃构造期那个决定（位与槽各判一次 = 位 1 而槽是别名 ⟹ 把距离写进 rtgi_fixed）");
	// pack 侧：按名领**采样**槽（不判门：pack 的注册条件与附件申报是同一个合取）
	CHECK_MESSAGE(lineWithToken(denoiseImpl, "ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiHitDistName)")
			.find("kRtgiHitDistName") != std::string::npos,
		"pack 不再按名领 `rtgi_hitdist` 的槽");
	CHECK_MESSAGE(lineWithToken(denoiseImpl, "g_hitdist\", HeapSlot{hitTarget->sampled}")
			.find("sampled") != std::string::npos,
		"pack 的 g_hitdist 不再拿**采样**视图（拿 storage 槽 = 与写者的布局打架）");
	// 附件表只有一张（历史注：原先自研尾 / vendor 外部尾各一张、hitdist 两张都要进；外部臂
	// 2026-11-20 删除后只剩一张）
	CHECK_MESSAGE(countAll(denoiseDeco, "{kRtgiHitDistName, kRtgiSignalFormat, false}") == 1,
		"hitdist 的申报行不再是恰一张（0 张 = 图编译报 unknown attachment；2 张 = 两处申报同一图）");
	CHECK_MESSAGE(countAll(denoiseDeco, "RgPassAttachment{.attachment = std::string{kRtgiHitDistName}")
			== 1,
		"pack 的读边不再是唯一一条（挂两次 = 同一条 pass 引用同一附件两次）");
}

// ── P2a（2026-11-18 自研尾分通道档）的源树契约：第 1 步「矩搬家」+ 第 2 步「换载荷 + 接读者」──
// 🔴 本条判的是**接线与口径**，不是效果（效果 = 设备级读数：门开档的 mean_luma 与材质边缘，
// 见 `docs/denoiser_replay_plan.md` §4 验收那节）。
// 为什么无设备就必须有这条文本锚：这一刀的形态与 P1 的 hitdist **完全同型**，而那条形态的
// 三种静默错法在 just test 里全都量不出来（写点漏一道门 = 别名槽被无条件写；两侧各判一次门 =
// 图边指 A 而描述符指 B；把矩的算式"顺手重写一遍"= 两档之间混进一个没登记的方差定义差）。
// 判据形状逐字照上面那条 hitDist 源树契约，不另立第二套。
TEST_CASE("P2a 矩搬家与 diffuse 纯方差源树契约：写者=resolve / 三处写点全在同一道门内 /"
	" 通道语义各只有一行 / 两侧同一个决定点 / spec 链整条已摘") {
	const std::string resolve = stripComments(readShader("restir_resolve.comp.slang"));
	const std::string impl = stripComments(readRepoFile("kdx/frame/gi/rtgi_restir_impl.cppm"));
	const std::string graph = stripComments(readRenderGraphSource());
	const std::string deco = stripComments(readRepoFile("kdx/scene/render_graph/render_graph_feature_compiler_plans_rtgi_passes.cppm"));
	const std::string denoiseDeco
		= stripComments(readRepoFile("kdx/scene/render_graph/render_graph_feature_compiler_plans_rtgi_denoise.cppm"));
	const std::string gi = stripComments(readRepoFile("kdx/app/render_features/main_gi.cppm"));
	for (const auto& [name, text] : {
		std::pair<std::string_view, const std::string&>{"restir_resolve.comp.slang", resolve},
		{"rtgi_restir_impl", impl}, {"render_graph", graph}, {"plans_rtgi_passes", deco},
		{"plans_rtgi_denoise", denoiseDeco}, {"main_gi", gi}})
		CHECK_MESSAGE(!text.empty(), "读不到 " << name << "（判据会在空串上恒真）");

	// ① 写者 = resolve：binding 16 (g_out3) 在；A3c 起 binding 17 = g_position（旧 spec 方差图不许回来）。
	CHECK_MESSAGE(lineWithToken(resolve, "[[vk::binding(16, 0)]] RWTexture2D<float4> g_out3;")
			.find("g_out3") != std::string::npos,
		"resolve 不再声明 binding 16 的 g_out3（分通道档 diffuse 方差没有落点）");
	CHECK_MESSAGE(resolve.find("[[vk::binding(17, 0)]] Texture2D<float4> g_position;") != std::string::npos,
		"resolve binding 17 不是 A3c g_position");
	CHECK(countAll(resolve, "g_fixed_variance_spec") == 0);

	// ② 三处写点（天空 / 空 reservoir / 正常出口）全部在 `if (push.splitTail != 0u)` 内。
	const std::string needle{"g_out3[px] ="};
	const int writes = countAll(resolve, needle);
	CHECK_MESSAGE(writes == 3, "g_out3 的写点不再是 3 处：" << writes);
	size_t from = 0, paired = 0;
	while (true) {
		const size_t w = resolve.find(needle, from);
		if (w == std::string::npos)
			break;
		const size_t g = resolve.rfind("if (push.splitTail != 0u)", w);
		if (g != std::string::npos && resolve.substr(g, w - g).find('}') == std::string::npos)
			++paired;
		from = w + 1;
	}
	CHECK_MESSAGE(paired == 3, "g_out3 有写点不在 `if (push.splitTail != 0u)` 里：" << paired);

	// ③ 通道语义各只有一行；spec 链的份额/写点全部不在场。
	CHECK(countAll(resolve, "float4(O * O + var * varScale, 0.0)") == 1);
	CHECK(countAll(resolve, "g_out2[px] = float4(specularDemod, 0.0);") == 1);
	CHECK(countAll(resolve, "float3(var * varScale, var * varScale, var * varScale)") == 1);
	CHECK(countAll(resolve, "const float3 shareDiffuse = diffuseO / varShareDenom;") == 1);
	CHECK(countAll(resolve, "const float3 varShareDenom = max(O, float3(1e-6, 1e-6, 1e-6));") == 1);
	CHECK(countAll(resolve, "float4(varDiffuseDemod, 0.0)") == 1);
	CHECK(countAll(resolve, "select(deliveredIsZero, zero3,") == 1);
	for (const auto* gone : {"shareSpec", "varSpecDemod", "g_out4"})
		CHECK_MESSAGE(countAll(resolve, gone) == 0, "spec 链的残留仍在 resolve 里：" << gone);

	// ④ temporal 现拼二阶矩仍是唯一一行；specPath 已删。
	const std::string temporal = stripComments(readShader("rtgi_denoise_temporal.comp.slang"));
	CHECK_MESSAGE(!temporal.empty(), "读不到 rtgi_denoise_temporal.comp.slang");
	CHECK(countAll(temporal, "cur.rgb * cur.rgb + max(momentsSrc.rgb, float3(0.0, 0.0, 0.0))") == 1);
	CHECK(countAll(temporal, "push.specPath") == 0);

	// ⑤ 图侧存在判点：rtgiFixedVarianceName 是那道门；spec 方差函数与附件行都不在。
	const std::string varianceFn = functionBody(graph, "rtgiFixedVarianceName(bool splitTail)");
	REQUIRE_MESSAGE(!varianceFn.empty(), "切不到 rtgiFixedVarianceName 的函数体");
	CHECK(varianceFn.find("if (!splitTail)") != std::string::npos);
	CHECK(varianceFn.find("return kRtgiFixedVarianceName;") != std::string::npos);
	CHECK(countAll(graph, "rtgiFixedVarianceName(splitTail)") == 1);
	CHECK(countAll(graph, "rtgiFixedVarianceSpecName") == 0);
	CHECK(countAll(denoiseDeco, "kRtgiFixedVarianceName, kRtgiMomentFormat, false") == 1);
	CHECK(countAll(denoiseDeco, "kRtgiFixedVarianceSpecName") == 0);
	CHECK(countAll(denoiseDeco, "kRtgiDenoiseCommitsSpec") == 0);
	CHECK(countAll(denoiseDeco, "kRtgiDenoiseHistSpecNames") == 0);
	CHECK(countAll(denoiseDeco, "kRtgiDenoiseViewZName, kRtgiSignalFormat, false") == 1);
	CHECK(impl.find("ensureResolveAuxSlot(rtgiFixedVarianceName(splitTail_)") != std::string::npos);
	CHECK(countAll(impl, "g_out4") == 0);
	CHECK(countAll(impl, "momentsSpecSlot") == 0);
	CHECK(countAll(gi, "rtgiFixedVarianceSpecName") == 0);
	CHECK(countAll(gi, "wetSpecFilter") == 0);
}

TEST_CASE("2026-11-20 灰蒙刀源树契约：unpack 交付支只交 diffuse（一个光瓣一个估计器）/ 门关支逐字不动") {
	const std::string unpack = stripComments(readShader("rtgi_denoise_unpack.comp.slang"));
	CHECK_MESSAGE(!unpack.empty(), "读不到 rtgi_denoise_unpack.comp.slang（全部判据会在空串上恒真）");

	// ── 切片：main 体 → 门关支（含 `if` 那一行）+ 交付支 ──
	const std::string mainBody = functionBody(unpack, "void main(uint3 tid : SV_DispatchThreadID)");
	REQUIRE_MESSAGE(!mainBody.empty(), "切不到 unpack 的 main 体（仪器坏了：下面每一条都会在空串上恒真）");
	CHECK_MESSAGE(countAll(mainBody, "if (push.splitTail == 0u)") == 1,
		"档位判断在 main 里不是恰一处（多处 = 两档的分界可以有第二个答案）："
		<< countAll(mainBody, "if (push.splitTail == 0u)"));
	const size_t gateAt = mainBody.find("if (push.splitTail == 0u)");
	const std::string gateBlock = functionBody(mainBody, "if (push.splitTail == 0u)");
	REQUIRE_MESSAGE(gateAt != std::string::npos,
		"`if (push.splitTail == 0u)` 那一行不见了（改名 = 门关/legacy 两枚逐位锚的前提没了）");
	REQUIRE_MESSAGE(!gateBlock.empty(),
		"门关档那一支的花括号不配平（⟹ 切片会一路切到文件末，交付支的判据全变成假绿）");
	const size_t braceAt = mainBody.find('{', gateAt);
	REQUIRE(braceAt != std::string::npos);
	const std::string gate = mainBody.substr(gateAt, braceAt + gateBlock.size() - gateAt);
	const std::string deliv = mainBody.substr(braceAt + gateBlock.size());
	REQUIRE_MESSAGE(deliv.size() > 300,
		"交付支切出来太短（= 切片口径坏了，不是代码没了）：" << deliv.size());

	// ── ③ 门关支逐字：恒等拷贝，四格全带，一个算术都不加 ──
	CHECK_MESSAGE(nonBlankLines(gate)
			== "if (push.splitTail == 0u)|{|g_out[tid.xy] = sample;|return;|}",
		"门关支（剥注释后的指纹）漂了 —— 门关 `93be0118…` / legacy `7dc038e7…` 两枚逐位截图锚的"
		"前提就是这一支一个字不动（变异 M2 就红在这里）：实际 = "
		<< nonBlankLines(gate));

	// ── ① 交付支：镜面项不参与合成，决定点恰一处 ──
	CHECK_MESSAGE(countAll(deliv, "const float3 outgoing = diffuseDemod * diffuseScale;") == 1,
		"`outgoing` 的合成式不再是「只有 diffuse 一项」那一行（0 处 = 式子被改写、镜面包在里面；"
		">1 处 = 出现第二个决定点）：" << countAll(deliv, "const float3 outgoing ="));
	// 整词匹配（`find` 会把 `g_specular` 算进 `g_specularFoo`，也会漏判：见 countToken 的注释）。
	for (std::string_view banned : {"specularDemod", "specularSample", "specularO", "g_specular", "F0"})
		CHECK_MESSAGE(countToken(deliv, banned) == 0,
			"交付支又出现镜面那一路的符号 `" << banned << "`（一个光瓣一个估计器，镜面归 IBL/SSR）："
			<< countToken(deliv, banned));
	CHECK_MESSAGE(countAll(deliv, "g_specular") == 0,
		"交付支重新 Load 了 specular 那张输入（债-204 已整条摘除）："
		<< countAll(deliv, "g_specular"));

	// ── ② 正判据：diffuse 那一路一个要素都不许多（防"删空也绿"）──
	CHECK_MESSAGE(countToken(deliv, "diffuseDemod") == 2,
		"`diffuseDemod` 的声明 + 使用不再是两处：" << countToken(deliv, "diffuseDemod"));
	CHECK_MESSAGE(countAll(deliv, "const float3 diffuseScale = albedo * (1.0 - metallic);") == 1,
		"diffuse 的乘子不再是 `albedo·(1−metallic)` 那一行（出口口径：消费者不乘材质，材质必须在这里乘）");
	CHECK_MESSAGE(countAll(deliv, "g_albedo.Load(") == 1,
		"块左上 albedo 的读取不再是恰一处：" << countAll(deliv, "g_albedo.Load("));
	CHECK_MESSAGE(countAll(deliv, "g_metalrough.Load(") == 1,
		"块左上 metalrough 的读取不再是恰一处：" << countAll(deliv, "g_metalrough.Load("));
	CHECK_MESSAGE(countAll(deliv, "rtgiSignalFullPix(") == 1,
		"半→全纹素换算不再是恰一处（倍数唯一主人 = rtgi_signal_grid.slang，这里不许自己算）");
	CHECK_MESSAGE(countAll(deliv, "float4(max(outgoing, float3(0.0, 0.0, 0.0)), sample.w)") == 1,
		"`.w` 不再是「原样带过 `sample.w`」那一行（有效位跟着生产者走，本刀一个字节都不该动它）");
	CHECK_MESSAGE(countAll(deliv, "g_out[tid.xy] =") == 1,
		"交付支的写点不再是恰一处（两处 = 有第二条出口；零处 = 这一档不写图，逐位锚之外还要红在这里）："
		<< countAll(deliv, "g_out[tid.xy] ="));
	// doctest 不吃 `&&` 形态的表达式（「Expression Too Complex」），两条各判一次。
	CHECK_MESSAGE(countAll(unpack, "3.14159") == 0,
		"本 pass 又出现 π 字面量（π 的唯一乘处 = `rtgi.slang::rtgiIrradiance`，两档都不许多乘）");
	CHECK_MESSAGE(countAll(unpack, "brdfPi(") == 0,
		"本 pass 又去调 π 的 helper（同上：`Λ = NdotL/π` 那个 π 住在 resolve 写的 demod 里）");

	// ── ④ 债-204：specular binding 已删，spv 只剩 4 条（0/1/3/4，binding 2 留洞不复用）──
	CHECK_MESSAGE(countAll(unpack, "[[vk::binding(") == 4,
		"绑定声明不是 4 条：" << countAll(unpack, "[[vk::binding("));
	CHECK_MESSAGE(countAll(unpack, "g_specular") == 0,
		"g_specular 声明又回来了（spec 链已整条摘除）");
	CHECK_MESSAGE(countAll(unpack, "[[vk::binding(3, 0)]] Texture2D<float4> g_albedo;") == 1,
		"albedo 的 binding 3 号位变了");
	CHECK_MESSAGE(countAll(unpack, "[[vk::binding(4, 0)]] Texture2D<float4> g_metalrough;") == 1,
		"metalrough 的 binding 4 号位变了");

}

// ── 债-211 源树契约：上一帧历史点的空间换算（prevRtgiGridShift / prevSceneToScene / 接线帧序）──
//
// 变异红线：
//  - scene.slang 删 `prevRtgiGridShift` 或把 prevSceneToScene 写成 p + shiftDelta（符号反）→ 锚点红；
//  - restir_temporal / rtgi_di_temporal 把历史点改回 sceneToRtSpace(hist.pos) → 上面的反向锚红；
//  - ecs_impl 把 `taa.payloadPrevOrigin = taa.prevOrigin;` 挪到帧尾推进之后（或删掉）→ 下方
//    次序锚红（taaSystem 之后 prevOrigin 已是本帧原点，fill 会又算出 0 差）；
//  - render_list_impl 传 `taa.prevOrigin` 而不是 `taa.payloadPrevOrigin` → 下方调用锚红。
// ── W-C3b 源树契约：ReSTIR GI 命中面环境读烘焙体场 F_k，未就绪回落旧路径 ─────────────
//
// ## 变异红线声明（哪个变异让我红）
//  ① 场分支退回只做 `lambertOutgoing(E_field, albedo)`（丢掉命中点直接光，室内次级命中
//     少一整层点光）→ fieldBlock 内 `rtgiHitRadiance(` == 1 / `E_field)` 断言红；
//  ② 场分支加回 `irradianceSH(hitNrm) * envIntensity` 或 `envIntensity` → 双计断言红；
//  ③ 删掉 `if (rtgiVolumeFieldReady())` 门（字段永远读体场）→ fallback 切片里
//     `rtgiHitRadiance`/`irradianceSH(hitNrm) * envIntensity` 断言红；
//  ④ `rtgi_restir_impl.cppm` 少一枚 `rtgiGrid*` 名字、漏 `rtgiGridSampler` 映射、
//     `lightArray` 不优先 DI 灯表（DI 门开时点光不在前向数组）或 `ensureRtgiGridSlots`
//     失败不响亮 → 映射契约那段红；
//  ⑤ 装配链没把 `samplers.ensureShared()` 传给 `assembleRtgiTrace` / 没透到
//     `RtgiRestirInit` → 调用链那段红。
TEST_CASE("W-C3b 源树契约：restir_init 命中面读体场 F_k + 共享 rtgiHitRadiance 补直接光且回落旧路径 / 映射与装配透传") {
	const std::string init = stripComments(readShader("restir_init.comp.slang"));
	const std::string hitLighting = stripComments(readShader("rtgi_hit_lighting.slang"));
	const std::string volume = stripComments(readShader("rtgi_volume_field.slang"));
	const std::string impl = stripComments(readRepoFile("kdx/frame/gi/rtgi_restir_impl.cppm"));
	const std::string restirIfc = stripComments(readRepoFile("kdx/frame/gi/rtgi_restir.cppm"));
	const std::string mainGi = stripComments(readRepoFile("kdx/app/render_features/main_gi.cppm"));
	// main 主接口已拆成 main:contract_* 分片（2026-12-28）；assembleRtgiTrace 的声明
	// 现在住在 main_contract_render_backend.cppm（判据 = 接口声明确在契约分片里）。
	const std::string mainCpp = stripComments(readRepoFile("kdx/app/contracts/main_contract_render_backend.cppm"));
	const std::string mainScene = stripComments(readRepoFile("kdx/app/runtime/main_scene.cppm"));
	REQUIRE_MESSAGE(!init.empty(), "读不到 restir_init.comp.slang");
	REQUIRE_MESSAGE(!hitLighting.empty(), "读不到 rtgi_hit_lighting.slang");
	REQUIRE_MESSAGE(!volume.empty(), "读不到 rtgi_volume_field.slang");
	REQUIRE_MESSAGE(!impl.empty(), "读不到 rtgi_restir_impl.cppm");
	REQUIRE_MESSAGE(!restirIfc.empty(), "读不到 rtgi_restir.cppm");
	REQUIRE_MESSAGE(!mainGi.empty(), "读不到 main_gi.cppm");
	REQUIRE_MESSAGE(!mainCpp.empty(), "读不到 main_contract_render_backend.cppm");
	REQUIRE_MESSAGE(!mainScene.empty(), "读不到 main_scene.cppm");

	// ① shader import 与唯一开关：body 只在 `rtgiVolumeFieldReady()` 时读体场。
	CHECK(init.find("import rtgi_volume_field;") != std::string::npos);
	CHECK(volume.find("readRtgiParams().grid.x > 0.5") != std::string::npos);
	const std::string branch = functionBody(init, "if (hitGeometry)");
	REQUIRE_MESSAGE(!branch.empty(), "切不到 hitGeometry 分支（判据会恒真）");
	// 坐标口径：命中点先回渲染相对空间（与 rtgiVolumeFieldIrradiance 的 P 同空间），再进总着色。
	const size_t hitRenderAt = branch.find("const float3 hitRender = rtSpaceToScene(hitPos);");
	REQUIRE_MESSAGE(hitRenderAt != std::string::npos, "命中点没有经 rtSpaceToScene 回渲染相对空间");
	const size_t shadeAt = branch.find("L = directLights.shadeHit(diffuseBase, hitRender, hitNrm,");
	REQUIRE_MESSAGE(shadeAt != std::string::npos, "命中分支没有经直接光策略的 shadeHit");
	CHECK_MESSAGE(hitRenderAt < shadeAt, "hitRender 换算排在命中面着色之后（顺序漂了）");
	CHECK_MESSAGE(countAll(branch, "L = directLights.shadeHit(diffuseBase, hitRender, hitNrm,") == 1,
		"命中分支总着色必须恰一处经策略 shadeHit");
	CHECK_MESSAGE(countAll(branch, "rtgiVolumeFieldIrradiance(") == 0,
		"主分支不该自己读体场（体场/回落选择住策略实现）");
	CHECK_MESSAGE(countAll(branch, "irradianceSH(") == 0,
		"主分支不该自己拼回落 SH（体场/回落选择住策略实现）");
	// 三枚泛型特化策略：Full/None 保留动态体场+回落支；NoneField 钉死体场就绪且已含自发光，
	// 编译期删掉回落支、SH 回落与 9 次独立自发光采样（源码面与 SPV 面双判）。
	const std::string full = functionBody(init,
		"struct RestirInitLightsFull : IRestirInitDirectLights");
	const std::string none = functionBody(init,
		"struct RestirInitLightsNone : IRestirInitDirectLights");
	const std::string field = functionBody(init,
		"struct RestirInitLightsNoneField : IRestirInitDirectLights");
	REQUIRE_MESSAGE(!full.empty(), "切不到 RestirInitLightsFull 结构体");
	REQUIRE_MESSAGE(!none.empty(), "切不到 RestirInitLightsNone 结构体");
	REQUIRE_MESSAGE(!field.empty(), "切不到 RestirInitLightsNoneField 结构体");
	// 动态策略（Full/None）的两支：场分支 E_field 经策略 hitRadiance 补直接光，回落支保留旧 SH。
	const auto checkDynamicPolicy = [&](const std::string& name, const std::string& body) {
		INFO("dynamic policy " << name);
		const size_t gateAt = body.find("if (volumeFieldReady)");
		REQUIRE_MESSAGE(gateAt != std::string::npos, "动态策略没有体场就绪门");
		const std::string fld = functionBody(body, "if (volumeFieldReady)");
		REQUIRE_MESSAGE(!fld.empty(), "切不到动态策略体场分支（花括号不配平？）");
		CHECK_MESSAGE(countAll(fld, "rtgiVolumeFieldIrradiance(hitRender, hitNrm)") == 1,
			"体场分支必须按 (hitRender, hitNrm) 取 E，且恰一次");
		CHECK_MESSAGE(fld.find("hitRadiance(diffuseBase, hitNrm, hitRender,") != std::string::npos,
			"体场分支必须经 hitRadiance 补命中点直接光");
		CHECK_MESSAGE(fld.find("ambient, E_field);") != std::string::npos,
			"体场分支必须把 E_field 作为环境辐照度传给 hitRadiance");
		CHECK_MESSAGE(countAll(fld, "lambertOutgoing(") == 0,
			"体场分支退回只做 lambertOutgoing 会漏掉命中点直接光");
		CHECK_MESSAGE(countAll(fld, "irradianceSH(") == 0,
			"体场分支又加未遮挡天空 SH（与烘焙场双计）");
		CHECK_MESSAGE(countAll(fld, "envIntensity") == 0,
			"体场分支又乘 envIntensity（场已含烘焙强度，不可再标定）");
		const size_t braceAt = body.find('{', gateAt);
		REQUIRE_MESSAGE(braceAt != std::string::npos, "体场门没有函数体");
		const std::string els = body.substr(braceAt + fld.size());
		CHECK_MESSAGE(els.find("hitRadiance(diffuseBase, hitNrm, hitRender,") != std::string::npos,
			"回落分支不再经 hitRadiance 调共享着色");
		CHECK_MESSAGE(els.find("irradianceSH(hitNrm) * envIntensity + E_emissive")
			!= std::string::npos,
			"回落分支不再用旧 irradianceSH(hitNrm) * envIntensity + E_emissive");
		CHECK_MESSAGE(countAll(els, "rtgiVolumeFieldIrradiance(") == 0,
			"回落分支混入了体场读取");
	};
	checkDynamicPolicy("Full", full);
	checkDynamicPolicy("None", none);
	// NoneField：固定体场就绪且已含自发光，不得残留独立自发光 / 回落 / 动态体场读。
	CHECK_MESSAGE(field.find("const float3 E_field = rtgiVolumeFieldIrradiance(hitRender, hitNrm);")
		!= std::string::npos, "NoneField 必须直接采主体体场");
	CHECK_MESSAGE(field.find("rtgiHitRadianceNoDirectLights(diffuseBase, ambient, envIrradiance)")
		!= std::string::npos, "NoneField 必须走无直接光闭式");
	CHECK_MESSAGE(field.find("rtgiEmissiveFieldReady") == std::string::npos,
		"NoneField 残留了独立自发光就绪门");
	CHECK_MESSAGE(field.find("rtgiEmissiveFieldIrradiance") == std::string::npos,
		"NoneField 残留了 9 次独立自发光采样");
	CHECK_MESSAGE(field.find("irradianceSH(") == std::string::npos,
		"NoneField 残留了未就绪 SH 回落支");
	CHECK_MESSAGE(field.find("rtgiHitRadiance<") == std::string::npos,
		"NoneField 残留了逐灯直接光遮挡路径");
	CHECK_MESSAGE(field.find("rtgiVolumeFieldReady") == std::string::npos,
		"NoneField 仍动态判体场就绪");
	// 两枚已有策略的调用面：Full 走共享 rtgiHitRadiance（可见度策略），None 走无灯闭式。
	CHECK_MESSAGE(countAll(init, "rtgiHitRadiance<RestirInitLightVisibility>(") == 1,
		"restir_init 的 Full 策略必须恰一处共享 rtgiHitRadiance 调用");
	CHECK_MESSAGE(init.find("fallbackDir, fallbackColor, ambient, envIrradiance, visibility);")
		!= std::string::npos,
		"RestirInitLightsFull 必须把可见度策略传给共享 rtgiHitRadiance");
	CHECK_MESSAGE(countAll(init, "rtgiHitRadianceNoDirectLights(diffuseBase, ambient, envIrradiance)")
		== 2, "None / NoneField 各须一处无直接光闭式调用");
	CHECK_MESSAGE(countAll(init, "rtgiVolumeFieldIrradiance(") == 3,
		"restir_init 里 rtgiVolumeFieldIrradiance 应为 Full/None/NoneField 各一处");
	CHECK_MESSAGE(countAll(init, "rtgiEmissiveFieldIrradiance(") == 2,
		"独立自发光采样只应留在 Full/None 动态策略里");
	// 选择器与产物体名在 C++ 侧接线（新增变体不被选 = 白编）。
	CHECK_MESSAGE(impl.find("selectRestirInitVariant(slots.hitDirectLightsEmpty,") != std::string::npos,
		"RtgiRestirInit 构造体没有用启动期事实选 restir_init 变体");
	CHECK(impl.find("restir_init.comp_NO_DIRECT_LIGHTS_FIELD.spv") != std::string::npos);
	// 共享函数本身仍是旧公式（不因新消费者改口径）。
	CHECK(hitLighting.find("return diffuseBase * (E / kSh9Pi + ambient);") != std::string::npos);

	// ② C++ 节点体：9 枚体场槽幂等领取（失败响亮）+ 逐名映射 + sampler heap 混合重载 + 访问日志。
	const std::string ctor = functionBody(impl, "RtgiRestirInit::RtgiRestirInit(");
	REQUIRE_MESSAGE(!ctor.empty(), "切不到 RtgiRestirInit 构造体");
	CHECK_MESSAGE(countAll(ctor, "ensureRtgiGridSlots()") == 1,
		"构造体必须恰调一次 ensureRtgiGridSlots()");
	CHECK(ctor.find("if (!gridSlots)") != std::string::npos);
	CHECK(ctor.find("gridSlots.error().describe()") != std::string::npos);
	CHECK(impl.find("kRtgiGridBindingNames") != std::string::npos);
	CHECK_MESSAGE(impl.find("{\"lightArray\", HeapSlot{resources.forwardLightSlot()}}")
		!= std::string::npos,
		"RtgiRestirInit 的 lightArray 必须直接绑前向灯表（前向数组永远是全量灯，含定向太阳）");
	CHECK_MESSAGE(impl.find("resources.diLightSlot() != 0xFFFFFFFFu") == std::string::npos,
		"lightArray 不得再按 DI 槽存在与否退回 DI 点光数组（会漏掉定向太阳）");
	for (int i = 0; i < 9; ++i) {
		const std::string name = "\"rtgiGrid" + std::to_string(i) + "\"";
		INFO("expected grid binding name " << name);
		CHECK_MESSAGE(impl.find(name) != std::string::npos,
			"rtgi_restir_impl.cppm 少体场绑定名 " << name);
	}
	CHECK_MESSAGE(countAll(impl, "\"rtgiGridSampler\"") == 1,
		"rtgiGridSampler 映射名应恰一处");
	const std::string expectedGridLoop
		= "bindings.emplace_back(kRtgiGridBindingNames[i], HeapSlot{(*gridSlots)[i]});";
	CHECK(ctor.find(expectedGridLoop) != std::string::npos);
	CHECK(ctor.find("for (uint32_t i = 0; i < Resources::kRtgiGridImageCount; ++i)")
		!= std::string::npos);
	CHECK(ctor.find("{\"rtgiGridSampler\", HeapSamplerSlot{gridSamplerSlot}}") != std::string::npos);
	CHECK(ctor.find("resources.getSamplerHeap().getDescriptorSize()") != std::string::npos);
	CHECK(ctor.find("&resources.computeAccessLog()") != std::string::npos);
	// 构造签名与接口声明都要有 gridSamplerSlot（与上面的 mixed overload 同一条线程）。
	CHECK(impl.find("uint32_t gridSamplerSlot") != std::string::npos);
	CHECK(restirIfc.find("uint32_t gridSamplerSlot") != std::string::npos);

	// ③ 装配透传：main_scene 传 samplers.ensureShared() → main_gi → RtgiRestirInit。
	const auto sceneCallAt = mainScene.find("assembleRtgiTrace(*computeRegistryRaw");
	REQUIRE_MESSAGE(sceneCallAt != std::string::npos, "main_scene 找不到 assembleRtgiTrace 调用");
	const std::string sceneCall = mainScene.substr(sceneCallAt, 400);
	CHECK_MESSAGE(sceneCall.find("samplers.ensureShared()") != std::string::npos,
		"main_scene 没有把 samplers.ensureShared() 传给 assembleRtgiTrace");
	CHECK(mainCpp.find("uint32_t gridSamplerSlot") != std::string::npos);
	CHECK(mainGi.find("uint32_t gridSamplerSlot") != std::string::npos);
	CHECK_MESSAGE(mainGi.find("RtgiRestirInit>(device, resources, rtCache, sceneData,\n"
		"\t\tslots, depthSlot, normalSlot, albedoSlot, metalroughSlot, positionSlot, gridSamplerSlot,")
		!= std::string::npos,
		"registerRestirProduction 没把 positionSlot/gridSamplerSlot 传给 RtgiRestirInit");
	CHECK_MESSAGE(mainGi.find("registerRestirProduction(computeRegistry, device, resources, "
		"rtCache, sceneData, swapchain,\n\t\tgridSamplerSlot, *slots,") != std::string::npos,
		"assembleRtgiTrace 没把 gridSamplerSlot 传给 registerRestirProduction");
}

TEST_CASE("债-211 源树契约：prevRtgiGridShift 字段 / prevSceneToScene 方向 / payload 帧序 / fill 接线") {
	const std::string sceneSrc = stripComments(readShader("scene.slang"));
	const std::string ecsImpl = stripComments(readRepoFile("kdx/frame/ecs/ecs_impl.cppm"));
	const std::string listImpl = stripComments(readRepoFile("kdx/scene/scene_runtime/render_list_impl.cppm"));
	CHECK_MESSAGE(!sceneSrc.empty(), "读不到 scene.slang");
	CHECK_MESSAGE(!ecsImpl.empty(), "读不到 ecs_impl.cppm");
	CHECK_MESSAGE(!listImpl.empty(), "读不到 render_list_impl.cppm");
	// 契约字段 + 搬运 helper：符号名与方向（p − (curShift − prevShift)，不是 +）。
	CHECK(sceneSrc.find("float4 prevRtgiGridShift;") != std::string::npos);
	CHECK(sceneSrc.find("float3 prevSceneToScene(float3 p)") != std::string::npos);
	CHECK(sceneSrc.find("return p - shiftDelta;") != std::string::npos);
	CHECK(sceneSrc.find("return p + shiftDelta;") == std::string::npos);
	CHECK(sceneSrc.find("- readRtgiParams().prevRtgiGridShift.xyz;") != std::string::npos);
	// 帧序：payload 捕获必须在 prevOrigin 推进**之前**（taaSystem 在 renderListSystem 之前跑）。
	const auto captureAt = ecsImpl.find("taa.payloadPrevOrigin = taa.prevOrigin;");
	const auto advanceAt = ecsImpl.find("taa.prevOrigin = Origin<SpacePrev>{origin.position.value};");
	REQUIRE_MESSAGE(captureAt != std::string::npos, "taaSystem 没把上一帧原点存进 payloadPrevOrigin");
	REQUIRE_MESSAGE(advanceAt != std::string::npos, "taaSystem 的 prevOrigin 推进不见了");
	CHECK_MESSAGE(captureAt < advanceAt,
		"payloadPrevOrigin 在 prevOrigin 推进之后才赋值（会存成当前帧原点 = 债-211 退化成 0 差）");
	// fill 接线：renderListSystem 必须传 payloadPrevOrigin（不是已被推进的 taa.prevOrigin）。
	CHECK(listImpl.find("taa.payloadPrevOrigin, rg.ctx().get<SceneEnv>().directGt") != std::string::npos);
	CHECK(listImpl.find("origin.position,\n\t\ttaa.prevOrigin") == std::string::npos);
}

// ── 2026-12-24 A3c MASK 共享口径源树契约 ────────────────────────────────────────────────────
//
// ## 变异红线声明（哪个变异让我红）
//  ① 把共享 `rtgiMaskAccept` 的 `>=` 改成 `>`（或 `isMask == 0u` 改成 `!=`）→ 共享实现断言红；
//  ② 删掉 `restir_init.comp.slang` 的 MASK 拒绝分支（`if (!accept)` 里的 tStart 前进）→
//     `tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;` 计数红；
//  ③ `restir_resolve.comp.slang` 的 final visibility 退回 `RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH`
//     或删掉一处 `restirResolveMaskAccept(` 调用 → 对应断言红；
//  ④ 任一入口重新手写 `alphaCutoff` 比较或 `wrapped = uv - floor(uv)` → 禁止断言红。
TEST_CASE("A3c MASK 共享口径源树契约：三 pass 消费同一 rtgiMaskAccept/rtgiMaskTexel/常量") {
	const std::string leaf = stripComments(readShader("rtgi_probe_grid.slang"));
	const std::string probe = stripComments(readShader("rtgi_probe_grid.comp.slang"));
	const std::string hitPath = stripComments(readShader("rtgi_hit_path.slang"));
	const std::string init = stripComments(readShader("restir_init.comp.slang"));
	const std::string resolve = stripComments(readShader("restir_resolve.comp.slang"));
	REQUIRE_MESSAGE(!leaf.empty(), "读不到 rtgi_probe_grid.slang（判据会在空串上恒真）");
	REQUIRE_MESSAGE(!probe.empty(), "读不到 rtgi_probe_grid.comp.slang（判据会在空串上恒真）");
	REQUIRE_MESSAGE(!hitPath.empty(), "读不到 rtgi_hit_path.slang（判据会在空串上恒真）");
	REQUIRE_MESSAGE(!init.empty(), "读不到 restir_init.comp.slang（判据会在空串上恒真）");
	REQUIRE_MESSAGE(!resolve.empty(), "读不到 restir_resolve.comp.slang（判据会在空串上恒真）");

	// ① 共享本体：常量值与判定式只在 rtgi_probe_grid.slang 一处。
	double attempts = -1.0, eps = -1.0;
	CHECK_MESSAGE(slangNum(leaf, "kRtgiMaskMaxAttempts", attempts),
		"共享常量 kRtgiMaskMaxAttempts 不在 rtgi_probe_grid.slang");
	CHECK_MESSAGE(slangNum(leaf, "kRtgiMaskRayEpsilon", eps),
		"共享常量 kRtgiMaskRayEpsilon 不在 rtgi_probe_grid.slang");
	CHECK(attempts == doctest::Approx(8.0));
	CHECK(eps == doctest::Approx(1e-4));
	const std::string acceptBody
		= functionBody(leaf, "bool rtgiMaskAccept(RtgiProbeGridMask m, float alpha)");
	REQUIRE_MESSAGE(!acceptBody.empty(), "切不到 rtgiMaskAccept 函数体（仪器坏了）");
	CHECK_MESSAGE(acceptBody.find(
			"m.isMask == 0u || m.textureId == 0xFFFFFFFFu || alpha >= m.alphaCutoff")
			!= std::string::npos,
		"rtgiMaskAccept 判定式不再是「非 MASK / 无纹理 / alpha >= cutoff」");
	const std::string texelBody
		= functionBody(leaf, "int2 rtgiMaskTexel(float2 uv, uint width, uint height)");
	REQUIRE_MESSAGE(!texelBody.empty(), "切不到 rtgiMaskTexel 函数体（仪器坏了）");
	CHECK(texelBody.find("const float2 wrapped = uv - floor(uv);") != std::string::npos);
	CHECK(texelBody.find("clamp(pix, int2(0, 0), int2(int(width) - 1, int(height) - 1))")
		!= std::string::npos);

	// ② 三个消费点各自消费共享实现/常量，且没有各自抄一份判据。
	// C2c-1：烘焙入口的 MASK 重打搬进共享命中路径 `rtgi_hit_path.slang` ⟹ site 从
	// `rtgi_probe_grid.comp.slang` 换成 `rtgi_hit_path.slang`；入口只经它一次。
	const std::pair<std::string_view, const std::string*> sites[] = {
		{"rtgi_hit_path.slang", &hitPath},
		{"restir_init.comp.slang", &init},
		{"restir_resolve.comp.slang", &resolve},
	};
	for (const auto& [name, src] : sites) {
		INFO("site=" << name);
		CHECK_MESSAGE(countAll(*src, "import rtgi_probe_grid;") == 1,
			name << " 没有 import rtgi_probe_grid（共享 MASK 实现的唯一来源）");
		CHECK_MESSAGE(countAll(*src, "rtgiMaskAccept(") >= 1,
			name << " 不调共享 rtgiMaskAccept（alpha-test 判定被抄第二份）");
		CHECK_MESSAGE(countAll(*src, "rtgiMaskTexel(") >= 1,
			name << " 不调共享 rtgiMaskTexel（wrap/clamp 被抄第二份）");
		CHECK_MESSAGE(countAll(*src, "kRtgiMaskMaxAttempts") >= 1,
			name << " 不消费共享 kRtgiMaskMaxAttempts（重打上界被抄第二份）");
		CHECK_MESSAGE(countAll(*src, "kRtgiMaskRayEpsilon") >= 1,
			name << " 不消费共享 kRtgiMaskRayEpsilon（重打 ε 被抄第二份）");
		CHECK_MESSAGE(countAll(*src, "alphaCutoff") == 0,
			name << " 自己手写了 alphaCutoff 比较（判据应只在 rtgiMaskAccept）");
		CHECK_MESSAGE(countAll(*src, "floor(") == 0,
			name << " 自己手写了 UV wrap（应走 rtgiMaskTexel）");
		CHECK_MESSAGE(countAll(*src, "RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH") == 0,
			name << " 仍有 RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH 残余（会截断 MASK 重打）");
		CHECK_MESSAGE(countAll(*src, "TraceRayInline(") >= 1,
			name << " 里没有 TraceRayInline（仪器坏了/文件读空）");
	}
	// 烘焙入口：恰好 import 共享命中路径一次并调 rtgiTraceBakeHit 一次；不再自己直连 MASK/trace。
	CHECK_MESSAGE(countAll(probe, "import rtgi_hit_path;") == 1,
		"rtgi_probe_grid.comp.slang 没有恰好 import rtgi_hit_path 一次");
	CHECK_MESSAGE(countAll(probe, "rtgiTraceBakeHit(") == 1,
		"rtgi_probe_grid.comp.slang 没有恰好调用 rtgiTraceBakeHit 一次");
	CHECK_MESSAGE(countAll(probe, "rtgiMaskAccept(") == 0,
		"rtgi_probe_grid.comp.slang 仍在直接调 rtgiMaskAccept（应走共享命中路径）");
	CHECK_MESSAGE(countAll(probe, "rtgiMaskTexel(") == 0,
		"rtgi_probe_grid.comp.slang 仍在直接调 rtgiMaskTexel（应走共享命中路径）");
	CHECK_MESSAGE(countAll(probe, "TraceRayInline(") == 0,
		"rtgi_probe_grid.comp.slang 仍在直接 TraceRayInline（应走共享命中路径）");
	// ③ 重打循环的拒绝分支：hitPath / init 各恰一处，resolve 的 final visibility + NEE 各一处。
	CHECK_MESSAGE(countAll(hitPath, "tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;") == 4,
		"rtgi_hit_path 的 MASK 拒绝 + 透射穿透重打分支应为四处（表面命中/天空可见性 × 各两处）");
	CHECK_MESSAGE(countAll(init, "tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;") == 2,
		"restir_init 的次级命中 + 直接光遮挡各一处 MASK 拒绝重打（透射面走 TLAS 掩码硬件跳过）");
	CHECK_MESSAGE(countAll(resolve, "restirResolveMaskAccept(") == 3,
		"resolve 的 MASK 判定应「定义 1 + final visibility 1 + NEE 1」三处");
	CHECK_MESSAGE(countAll(resolve, "+ kRtgiMaskRayEpsilon;") == 2,
		"resolve 的 final visibility 与 NEE 各一处 MASK 拒绝重打（透射面走 TLAS 掩码硬件跳过）");
	CHECK_MESSAGE(resolve.find("import rtgi_hit;") != std::string::npos,
		"resolve 不 import rtgi_hit（命中 UV 需走共享 rtgiHitUv）");
	CHECK_MESSAGE(countAll(resolve, "rtgiHitUv(") == 1,
		"resolve 的命中 UV 读取不再是恰一处共享 rtgiHitUv 调用");
	// 2026-12-26 窗玻璃透射：三处命中/可见性路径都消费共享 `materialIsTransmissive`，
	// 不各写一套 transmission/ior 判定；resolve 需要 g_colors 绑定才能读到行为表。
	const std::string matTrans = stripComments(readShader("material_transport.slang"));
	CHECK_MESSAGE(countAll(matTrans, "bool materialIsTransmissive(") == 1,
		"materialIsTransmissive 应只在 material_transport.slang 定义一处");
	CHECK_MESSAGE(countAll(hitPath, "materialIsTransmissive(") == 2,
		"rtgi_hit_path 表面命中与天空可见性应各走 materialIsTransmissive 一次");
	// 实时链透射面改由 TLAS 实例掩码 0xFB 在硬件遍历层跳过（语义等价旧软件穿透重打）；
	// 烘焙路径仍用软件 materialIsTransmissive。
	CHECK_MESSAGE(countAll(init, "materialIsTransmissive(") == 0,
		"restir_init 已改走 TLAS 掩码硬件跳过透射面，不应再软件判透射");
	CHECK_MESSAGE(countAll(resolve, "materialIsTransmissive(") == 0,
		"restir_resolve 已改走 TLAS 掩码硬件跳过透射面，不应再软件判透射");
	CHECK_MESSAGE(resolve.find("g_colors") == std::string::npos,
		"restir_resolve 不得再拉 96B 颜色表");
	CHECK_MESSAGE(countAll(init, "kRtgiRayMaskSkipTransmissive") == 2,
		"restir_init 两处射线（次级 + 直接光遮挡）都走 0xFB 掩码");
	CHECK_MESSAGE(countAll(resolve, "kRtgiRayMaskSkipTransmissive") == 2,
		"restir_resolve final visibility 与 NEE 两处射线都走 0xFB 掩码");
	CHECK_MESSAGE(leaf.find("kRtgiRayMaskSkipTransmissive = 0xFBu") != std::string::npos,
		"共享掩码常量 kRtgiRayMaskSkipTransmissive 应住 rtgi_probe_grid.slang");
}

}  // namespace Knodax
