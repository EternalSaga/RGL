export module runtime_config;

import rlstd;
import vkerror;

namespace RGL {

/**
 * SSR 的 6 枚**每帧**画质参数（configs/runtime.lua `ssr` 块，Phase 15 批 15.1 参数面；
 * 第 6 枚 blurScale 是批 15.3 子步 B 的模糊旋钮）。
 *
 * ## 为什么是一个结构而不是一排扁平字段
 *
 * 这 6 个量**永远作为一个整体**从配置流到 scene data（RuntimeConfig → registry ctx →
 * fillSsrParams → 两个 vec4），中间没有任何一处只读其中一枚。收成一体 = 「配置键 ↔
 * scene data 分量」的映射只有一处（`fillSsrParams`）。护栏分两半：字节布局与填值 =
 * tests/test_ssr_params；配置往返（lua 文本 → loadRuntimeConfig → 默认值/逐键覆盖）=
 * tests/test_scene_config 的 ssr 块用例（那里是五份 loader 解析契约的住处）。
 *
 * ## 🔴 本结构体成员初始化值 = 这 6 个默认值的**全项目唯一真相源**
 *
 * shader 侧**不留 fallback 常量**（原 `ssr.frag.slang`（15.3B 拆为 ssr_trace/ssr_apply）里
 * 五枚 `static const` 已删）。两处
 * 定义 = 迟早漂移，而漂移的形态是"配置改了没反应"，比写死更难查。
 * ⚠ 默认值不是拍脑袋，且**两枚来源不同**（这个区别是本参数的全部教训）：
 *  - `thicknessPx` / `biasPx`（6.0 / 0.6）= 闭式靶调定值反推，**像素单位**、与场景尺度无关，
 *    靶上标定即交付态（推导 → `docs/phase15_plan.md` §3.2）。
 *  - `maxDistanceRadii` = **0.52**，2026-10-10 在交付场景 bistro 上按**饱和判据**定，
 *    **不再用靶的 0.26**：靶的 SceneBounds.radius 被那块 50m 地面 quad 撑到 31.065，
 *    不代表"可反射物的大小"，且靶上该参数 0.13 以上就饱和 ⟹ **靶给不出这个参数的信息**。
 *    bistro 实测差分 px 随本值：0.13→2492 / 0.26→4871 / 0.45→6545 / **0.52→6649** /
 *    0.70→6662 / 1.0→6663（曲线在 0.52 后进入饱和）。取 0.52 = 拿到渐近线反射量的 99.8%
 *    而只花 84% 的成本（GPU 实测 ssr pass：0.26=159µs / 0.52=259µs / 1.0=308µs）。
 *    ⚠ 0.26 的形态是**反射带被截断在湿步道中间**（0.26→0.52 新增的 1779 px 是一条连续带
 *    的延伸、不是散落噪声），不是"少一点反射"那么无害。
 *
 * 🔴 **改本结构的值不影响红线 A**（实测）：`enabled` 默认关 ⟹ 六枚系数虽仍**无条件**写进
 * scene data，但**没有消费者** ⟹ 出厂画面逐位不变。红线 A 只被 `enabled` 与图形态动到。
 *
 * ## 与 `ssrEnabled` 的区别（别混）
 *
 * `enabled` 是**创建期量**（决定渲染图里有没有 ssr pass、要不要领 ssr_applied RT，改它
 * 要走重启）；本结构的 6 枚是**每帧量**（每帧写进 scene data 尾区 @723776/@723792，
 * 改它不改图形态、不重建任何 RT）。⚠ 但 runtime.lua 的热载清单里**只有** `rtgi.denoise` 那九枚
 * （`RtgiDenoiseLive`，2026-11-17）⟹ 本结构的六枚**仍需重启进程**才生效；"每帧量"说的是
 * **机制**（引擎每帧现取），不是"热载已接"。接法现成（ctx 里那份值 + 一条 watcher 回调），
 * 只是还没有它的判据，不在本批。
 */
export struct SsrTuning {
	/// maxDistance = SceneBounds.radius × 本值（射线长度上限的尺度系数）。
	float maxDistanceRadii = 0.52f;
	/// 命中窗口深度 = 本值 × worldPerPixel(**采样点**视深)。与 `biasPx` 构成不变式
	/// `biasPx < thicknessPx`（见下方两条注释）。
	/// `0` 是**合法消融档**（命中窗口退化为空 ⟹ 闭式覆盖率该恰为 0），配置层不 clamp。
	/// 🔴 **15.3 子步 C 重定 6.0 → 12.0**：本窗口的物理含义 = 「一步行程允许穿深」，必须**跟
	/// 住 march 网格**。15.1 定 6.0 时格 = 2 全分辨率 px；15.3B 半分辨率后格 = 2 半分辨率 px
	/// = 4 全分辨率 px，一步穿深翻倍而窗口没跟 ⟹ 诊断档实测 M3 厚度拒绝 15.45→20.42pp。
	/// 翻倍后（诊断档，参考机位过门控分母 209824）：M3 20.42→10.75%、命中 38.64→48.31%
	/// （M3 的 47.4% 转化为命中）；靶判据 A 98.5% / 判据 B 泄漏 **0**（反向消融 = 撤窗口
	/// thickness_px=1e6 ⟹ 泄漏 283 px、最远 141.8px，判据 B 红 = 窗口仍有牙）。
	/// 再往上（24/48）收益递减（+2.98/+1.14pp）且靶对 sticking 的敏感度不足以约束，不加。
	float thicknessPx = 12.0f;
	/// 自交偏置 = 本值 × worldPerPixel(采样点)。射线起点就在 G-buffer 表面上（along(0)=0），
	/// 数值噪声会立刻给出 along<0 的假命中，故命中窗口是 `[-thickness, -bias]` 而非 `[-t, 0]`。
	/// 🔴 **shader 侧不变式 `biasPx < thicknessPx`**：违反 = 窗口为空 = **永不命中**（不是
	/// 崩溃、不是 NaN，是"SSR 看起来完全没作用"）。`biasPx >= thicknessPx` 因此是判据 6
	/// 的**反向消融档**，配置层**必须允许写出来**（见 readSsrBlock 注释）。
	float biasPx = 0.6f;
	/// roughness 低于此 = 满强度反射。🔴 **shader 侧不变式 `roughFull < roughCutoff`**：
	/// 违反 = `smoothstep(e0, e1, ·)` 的 e0 > e1 ⟹ **门控反向**（光滑面 gate=0 = SSR 整个
	/// 不起作用、粗糙面 gate=1 = 满反射）。⚠ 实测（2026-10-10 靶反向档 0.40/0.15）：凸包内
	/// 覆盖率**恰 0**、凸包外泄漏 0 ⟹ 失效形态是"没反射"，**不是** NaN 垃圾画面；e0 == e1
	/// 也只在 roughness 恰等于 e0 的像素上出 0/0（其余 ±inf 被 clamp 收成 0/1）。
	float roughFull = 0.15f;
	/// roughness 高于此 = 完全不反射（中间 smoothstep 过渡；硬切会在材质边界出现可见开关线）。
	float roughCutoff = 0.40f;
	/// 粗糙度感知模糊半径上限系数（**全分辨率 px**）：apply 的螺旋 taps 半径 =
	/// roughness × 本值（scene data @723792.z，批 15.3 子步 B）。默认 8.0 ⟹ roughness
	/// 0.05 → 0.4px ≈ 无模糊、0.35 → 2.8px（湿区 0.05–0.35 区间标定；gate.y 以上本来
	/// 就没有 trace 可糊）。`0` 是**合法消融档**（半径 0 = taps 全落中心 = 纯双线性上采样），
	/// 配置层不 clamp（同 readSsrBlock 纪律：消融档必须写得出来）。
	float blurScale = 8.0f;
};

/**
 * 湿面调制的 6 枚**每帧**参数（configs/runtime.lua `wet` 块，Phase 15 批 15.2 子步 A 参数面）。
 *
 * ## 为什么是一个结构（同 `SsrTuning`，理由不重复）
 *
 * 6 枚量**永远作为一个整体**从配置流到 scene data（RuntimeConfig → registry ctx →
 * fillWetParams → 两个 vec4），中间没有任何一处只读其中一枚。收成一体 = 「配置键 ↔
 * scene data 分量」的映射只有一处（`fillWetParams`）。护栏分两半：字节布局与填值 =
 * tests/test_wet_params；配置往返（lua 文本 → loadRuntimeConfig → 默认值/逐键覆盖）=
 * tests/test_scene_config 的 wet 块用例。
 *
 * ## 🔴 本结构体成员初始化值 = 这 6 个默认值的**全项目唯一真相源**
 *
 * shader 侧**不留 fallback 常量**（scene.slang 的 readWetParams/readWetSpatial 只读内存）。
 *
 * ## 湿面**身份**不占本结构的参数（设计定案 → `docs/phase15_plan.md` §2.4 修正块）
 *
 * 「哪些面湿」= `1 − smoothstep(ssr.roughFull, ssr.roughCutoff, roughness)`，与 SSR 粗糙度
 * 门控**同区间同源**（资产已标定：湿材质 roughness 0.122 在区间下方 → wetness = 1，干面
 * ~0.74/1.0 在区间上方 → wetness = 0，两簇间隔着整个门控区间）⟹ 结构上排除「反射了但没
 * 压暗」的错配。本结构只放**调制系数**与**空间变化参数**。
 *
 * 🔴 **改本结构的值 = 改出厂画面**（15.2 子步 B 起消费者已接线）：shader 消费者 =
 * `deferred_geometry.frag.slang` 湿面 G-buffer 调制（身份 = readSsrGate 同区间同源）。
 * 红线 A 已随之重立 = `54e40665…`（`docs/还债总账.md` 红线声明块）；`strength = 0` 消融档
 * 实测逐位 = 旧锚 `5ff793bf…`（恒等旁路的机器可验形态，`just shot --set strength=0`）。
 */
export struct WetTuning {
	/// 总开关兼强度（0 = 关 = 消融档）。**默认开**（用户拍板：湿面默认开、15.2B 重立红线 A）。
	/// `0` 是**合法消融档**，配置层不校验不 clamp（理由同 readSsrBlock：消融档必须写得出来）。
	float strength = 1.0f;
	/// 湿区 albedo 压暗系数（×0.5–0.7 区间取中；真实湿面水填进微观凹凸 → 压暗漫反射，
	/// 现状「只加高光不压暗」正是 AGENTS.md 登记的边界，本值就是还这笔的旋钮）。
	float dark = 0.6f;
	/// 水洼粗糙度（水膜表面）。🔴 **shader 侧不变式 `roughLo < roughHi`**（水洼必须比
	/// 湿石更光滑，反了 = 空间调制方向倒置）。配置层**不校验**，理由同 readSsrBlock。
	float roughLo = 0.05f;
	/// 湿石粗糙度（资产湿面 roughness 均匀 0.122 给不了「水洼比湿石更滑」的空间结构，
	/// 由 shader 端程序化调制，本值是调制上端点）。
	float roughHi = 0.35f;
	/// 水膜法线扰动幅度（0 = 无扰动 = 逐位旁路扰动项）。
	float rippleAmp = 0.3f;
	/// 水洼噪声频率 = 本值 / sceneRadius（**尺度无关**口径，同 ssrParams 的尺度锚点纪律；
	/// bistro radius≈1.16 → 特征尺寸 ≈0.1 世界单位）。
	float puddleFreqRadii = 12.0f;
};

/**
 * NRD 形状去噪尾的 **8 枚可热载调参**（configs/runtime.lua `rtgi.denoise` 块，2026-11-17 四枚 →
 * P1.5 五枚 → P3 七枚 → P4c 八枚 → P4d 九枚；同块下另有三枚**结构键**不在这份结构里，见下）。
 *
 * ## 这一族凭什么是"调参"，而核形状/轮数/step 序列不是（划界就是本结构的存在理由）
 *
 * 判据 = **改它要不要连图拓扑一起动**。这四枚不需要：一条 pass 都不增不减、附件表与词表一字
 * 不动、绑定面一格不多，改的只是"同一条算式吃哪个数"。而 à-trous 的轮数与 step 序列、
 * `lumaSigmaCalibrated` / `copyOnly` / `outAlphaViewZ` 那三枚**语义位**、半/全分辨率换算
 * 都不属于本结构：它们决定的是"图长什么样"，动它们的代价是重建附件与重立锚，不是重启一次。
 *
 * ## 为什么搬（用户 2026-11-16 拍板，→ `docs/denoiser_completion_plan.md` §10）
 *
 * 进入"按材质 × 距离调参"阶段后，瓶颈不再是"想不出机制"而是"一次实验太贵"：这四枚此前住
 * shader 编译期，改一档 = 改 `.slang` → `just reflect` → 重编译（分钟级）；搬完之后 = 改/覆写
 * 一个键 → 重启（实测 ~6 s）。**不新建机制**：`step` / `copyOnly` / `lumaSigmaCalibrated`
 * 早就是 push 字段，本刀只是把数值常数也接上同一条通路。
 *
 * ## 🔴 成员初始化值 = 这 4 个默认值的**全项目唯一真相源**（与 `SsrTuning`/`WetTuning` 同律）
 *
 * shader 侧**不留 fallback 常量**：`kMaxHistoryLength` / `kMaxFastHistoryLength` /
 * `kSigmaLumaKLegacy` 三个 `static const` 已随本刀**删除**，`rtgi_nrd_shape.slang` 里那枚
 * 产品共用的 `kFastClipGamma` 也已删（探针改用自带档 `kProbeClipGamma`，见
 * `tests/shaders/restir_gi_algebra.comp.slang`）。源树锚 = `tests/test_restir_gi.cppm`。
 * 默认值逐字等于搬之前的常量（12.0 / 6.0 / 2.0 / 1.0）⟹ **三枚门关逐位锚必须不动**，
 * 这条是本刀的硬验收（实测 6/6；`sigma_luma` 那一枚之所以安全，是因为 `1.0 * x` 逐位 = `x`）。
 *
 * ## 🔴 值域判点在**解析期**，与本仓其余 rtgi 调参**刻意相反**
 *
 * `rtgi.restir_candidates` / `restir_spatial_*` / `restir_history` 是"配置层原样透传、
 * 合法域在唯一消费点（构造函数）拒"（理由写在 `rtgiRestirHistory` 那条：配置层拦不住 RPC/直调）。
 * 本块反过来：四枚全部在解析期**点名拒绝**（判点 = `runtime_config:failfast` 的
 * `readRtgiDenoiseBlock`）。两条决定不矛盾，差别在**今天有没有第二条写入路**：
 *  restir 那几枚的权威判点本来就在构造期（那里还要按它做资源决定），配置层再判一份就是第二处；
 * 本块四枚的**全部**消费者就是 push 的填值处，构造期没有任何别的判断要做 ⟹ 解析期就是唯一
 *  那一处，写在这里不是"多拦一层"，而是**只有一层**。
 *  ✅ **热载已接（2026-11-17，`RtgiDenoiseLive`），判点没搬、也不该搬**：热载回调做的唯一一件事
 *  是 `loadRuntimeConfig(path)` 成功之后把解析结果里那一族搬进活值 ⟹ 解析期**就是**那条新写入
 *  路径的收口处，层数没变（非法档在解析期就被拒、旧值原样留着，见 `main:wiring` 那条回调）。
 *  🔴 反过来，将来若接 **RPC 直调**（不经 Lua），那条路绕开解析器 ⟹ 判点必须跟着搬到那条路径的
 *  收口处，而不是在这里再加一道钳。
 */
export struct RtgiDenoiseTuning {
	/// **慢历史**帧数帽 `A_s`（`rtgi.denoise.slow_history`，默认 **12.0**；合法域 **≥ 1**）。
	/// 落点 = `rtgi_nrd_temporal.comp.slang` 的 `push.slowHistory`：慢历史帧数
	/// `A_s = min(A_s_prev + 1, 本值)`，而 `alpha = 1/A_s`（线性累积）⟹ **本值就是稳态混入比例**
	/// 的唯一旋钮。默认 12 的来历（不是拍的，是 M2b 2026-11-16 实测收回来的）：帽子放到 32 那一档
	/// 三列读数一起说明**过长**——块 std p99 只剩 HEAD 的 0.12×（噪声余量根本没用完）、DCR 细节
	/// 保持度 −15%（鹅卵石纹理被抹平，人眼读图确认）、推拉 lag 湿面 +31% / 门洞 +73%。12 取的是
	/// "稳态 alpha 回到旧 0.1 的量级"同时保留线性累积的形状（A 小 → 信本帧，去遮挡处仍自动重置）；
	/// 为什么不取 10（旧稳态档）：10 会让"线性权重"与"常数权重"两种写法在稳态上没法区分，
	/// 读数失去归因。⚠ 1/12 **不是**二进制精确的 float（1/32 曾经是）⟹ 改档时别拿"两档逐位相等"
	/// 当判据。全文 → `docs/nrd_shape_plan.md`（M2b 那一节）。
	/// 🔴 **中途改小的语义（热载时按这个预期读画面）**：递推是 `A = min(A_prev + 1, 本值)`，
	/// 所以已有像素的历史长度在**下一帧**就被它压到新帽之下——不需要显式重置历史，也不需要触发
	/// 换代（换代只由 generation / 相机跳切决定）。**改大**则是逐帧爬坡，到新稳态要
	/// `新帽 − 旧帽` 帧。两个方向都 ⟹ 换值后的前 1–2 帧是"长度在自校正"的过渡帧，
	/// 扫参读数从第 3 帧起算（这句口径同时写进热载那行日志，别只留在这里）。
	float slowHistory = 12.0f;
	/// **快历史**帧数帽 `A_f`（`rtgi.denoise.fast_history`，默认 **6.0**；合法域 **≥ 1** 且
	/// **≤ slow_history**）。落点 = 同 pass 的 `push.fastHistory`（`alpha_f = 1/A_f`）。
	/// 快历史是慢历史裁剪的**界来源**（3×3 邻域的 μ±γσ），它必须明显短于慢历史才当得起
	/// "最近的真相"——所以 `A_f ≤ A_s` 是**机制**约束而不是笔误面，解析期直接拒。12 : 6 这条比
	/// 是 §4.1 给的整数值，**不是扫出来的**（扫它 = 把读数的形状调成想要的样子）。
	float fastHistory = 6.0f;
	/// clamp-to-fast 的**宽窄档** γ（`rtgi.denoise.clip_gamma`，默认 **2.0**；合法域 **> 0**）。
	/// 落点 = `rtgi_nrd_temporal` 的 `push.clipGamma` → `rtgi_nrd_shape.slang::nrdChanStatsClip`
	/// 的 `gamma` 形参：慢历史混入前被钳进「快历史 3×3 邻域的 μ ± γ·σ」（YCoCg 逐通道）。
	/// 🔴 它**只改界的多宽**，不改"混多少"（那是上面两枚帽子管的）⟹ 与 alpha 是两个正交自由度。
	/// 取 2 = `docs/denoiser_mechanism_spec.md` §4.1 的"1..3 可调，先 2"；⚠ §4.5 预登记的处置：
	/// 若消融显示"裁剪方向对但太松"，先把 γ 从 2 降到 1 再判，**不要去动帽子**。
	/// 探针（op22 子模式 1）不吃本键（GPU 拿不到配置），它钉的是自己那份 `kProbeClipGamma`，
	/// "出厂档 = 2"这件事由 CPU 侧与本字段对账（`tests/test_restir_gi_algebra.cppm`）。
	float clipGamma = 2.0f;
	/// σ_l 的**亮度系数** K（`rtgi.denoise.sigma_luma`，默认 **1.0**；合法域 **> 0**）。
	/// 落点 = `rtgi_atrous.comp.slang` 的 `push.sigmaLumaK`：亮度边缘停止项
	/// `exp(-ΔL²/2σ_l²)` 里的 `σ_l = 本值 · sqrt(亮度加权 var) · 尺度 + 1e-3`，
	/// 尺度那一支由 `push.lumaSigmaCalibrated` 选（门关/出厂档 = 恒 1.0 且**不读** `g_len`；
	/// 门开/nrd 尾 = 逐像素 `1/√max(A,1)`）。
	/// 🔴 本值是**两档共用**的那个 K（旧名 `kSigmaLumaKLegacy` 的 "Legacy" 是误导：门开档也乘它，
	/// 只是再乘一个尺度），所以它是四枚里**唯一直接进交付图**的一枚（à-trous 门关档也在跑）。
	/// 出厂 1.0 逐位安全（`1.0 * x` = `x`）。⚠ 它不是 σ_l 本身而是 σ_l 的**倍率**：写 2.0 =
	/// 边缘停止整个放宽一档（该断的边不断 = 前景/背景的 GI 混在一起），不是"亮度阈值翻倍"。
	float sigmaLuma = 1.0f;
	/// 命中距离归一化的**米刻度** s（`rtgi.denoise.hitdist_meter_scale`，默认 **1.0**；
	/// 合法域 **> 0**）。落点 = **两条**消费路同一个数：`rtgi_nrd_pack` 的
	/// `push.hitDistMeterScale`（自研尾 `radiance.w`）与 `restir_resolve` 的同名格
	/// （外部 NRD 臂写进 `rtgi_fixed2.a`）。语义与推导全文 =
	/// `rgl/shaders/rtgi_nrd_shape.slang::nrdNormHitDist` 的文件头，一句话：
	/// `f = (3·s + 0.1·|viewZ|) · lerp(20, 1, smc)`，s 是「引擎单位 / 真实米」。
	/// 🔴 **默认 1.0 = 恒等，因为世界已经归一到米**（2026-11-17，`docs/world_units_plan.md`）：
	/// 1 引擎单位 = 1 真实米 ⟹ s 的字面值就是 1 ⟹ 标准档 `(3 + 0.1·|viewZ|)·lerp(20,1,smc)`
	/// 逐字回来（IEEE 下 `3.0 * 1.0` = 3.0 精确，与"没有这枚参数"的构建逐位同）。
	/// 🔴 **这枚默认值与 `configs/runtime.lua` 的同名键必须同数**：`test_scene_config` 里
	///   「出厂 lua == 空配置(=回落本默认)」那条断言就是守这一对的（改一边当场红）。
	/// 历史（**已作废的旧标定**，留着防止再走一遍）：世界还是 1:100 微缩时（`asset.unitScale
	///   = 0.01`，1 单位 ≈ 100 m）默认是 **0.01**，s=1 当时的实测后果 = `h` 的 p50 1.6e-4~2.3e-3、
	///   W 机位 11.85% 落进 fp16 次正规区（`docs/nrd_shape_plan.md` §6.1.0.21/22）。**那是世界被
	///   压扁造成的，不是 s=1 有问题** —— 压扁没了，抵消项也就必须撤掉（留着 = 叠两次 ⟹ 分母
	///   反而小 100 倍、`h` 大面积顶到 1，比压扁更糟）。
	/// ⚠ **换资产仍要重看它**：它标的从来不是画质，而是"这个世界的引擎单位有多长"。逃生口
	///   `asset.unitScale` 填 0.01 的厘米资产，本键就得跟着 0.01 —— 两枚是**同一个事实的两次
	///   声明**，不是两个独立旋钮（这条没有机器判据：一侧是资产元数据、一侧是运行配置，
	///   债-118 同族，只能靠注释 + `unitScale` 那枚 sidecar 锚兜着）。
	/// 值域判点在解析期（`> 0`；0 = 每格都判成"命中无穷远"），与同块另四枚同一条纪律。
	float hitdistMeterScale = 1.0f;
	/// **慢历史帽子的置信度加成**（P3，2026-11-18；`rtgi.denoise.confidence_extra`，默认 **0.0**；
	/// 合法域 **≥ 0**）。落点 = `rtgi_nrd_temporal` 的 `push.confidenceExtra`：
	/// `slowCap = slow_history + 本值 · conf`、`A_s = min(A_s_prev + 1, slowCap)`。
	/// `conf` ∈ [0,1] 是 pack 交的**几何**历史置信度（`rtgi_nrd_shape.slang::nrdHistoryConfidence`
	/// = 线性视深残差 + 法向点积、幂 4；🔴 **不读辐射**），所以本值 = "conf=1 那一格最多还能再
	/// 多记几帧"。为什么不"全局把 slow_history 调大"：M2b 实测 12→32 那一档三列一起变差
	/// （块 std p99 0.12× / DCR −15% / 推拉 lag +31%~+73%）⟹ 本值要的是**逐像素**复用，
	/// 全文 → `docs/denoiser_replay_plan.md` §4 P3。
	/// 🔴 **默认 0.0 = 帽子逐位等于 `slow_history`**（`x + 0.0·f` 在 IEEE 下逐位是 `x`，前提 `f`
	///   有限，而 conf 由 `nrdConfidenceOrZero` 保证 ∈ [0,1]）⟹ P3 的机制落地而画面一格不变，
	///   本刀的逐位判据（分通道档 extra=0 与 P2b 归档相同）就是这条。
	/// 🔴 它**不是**"把 confidence 乘进 alpha"：A2 那一刀（`alphaBase = lerp(0.25,0.1,conf)`）与
	///   第六刀那一族（`max(alphaBase, 1/n)`）都被读数否决过（`docs/nrd_shape_plan.md` §6.1.0.5
	///   / §0.5「2026-11-14 自研补齐 A」），**不许重做**；改的是**帽**（帧数上界），
	///   `alpha = 1/historyLen` 那条式子一字未动。
	/// ⚠ 改档的物理后果与 `slow_history` 同一条：递推 `A = min(A_prev+1, cap)` ⟹ conf 掉下去的
	///   格子下一帧就被压回 `slow_history`，conf 升上来的格子逐帧爬坡（扫参读数从第 3 帧起算）。
	float confidenceExtra = 0.0f;
	/// specular 那一路**自己的**置信度加成（P3；`rtgi.denoise.confidence_extra_spec`，默认 **0.0**；
	/// 合法域 **≥ 0**）。与上一枚同一条式子，只是喂给 `rtgi_nrd_temporal_spec` 那一次实例。
	/// 🔴 为什么分两枚而不是两路共用一份：spec 那一路从 P2b 起有**自己的**四张跨帧历史
	/// （`rtgi_nrd_hist_spec` / `len_spec` / …），而两路交给滤波器的信号除过**不同**的材质项
	/// （diffuse 除 `albedo·(1−metallic)`、spec 除 `F0`；共享方差的代价实测 = 锚格 1242/292，
	/// 见 `kRtgiFixedVarianceSpecName` 声明处）⟹ 同一份加成换算到两条链上**不是**同一个时域响应。
	/// docs §9.3 那句"spec 历史与 diffuse 共享 alpha"点名的就是这一件，本枚是它的出口。
	/// ⚠ 取值路径唯一 = `rtgi_nrd_impl.cppm::nrdConfidenceExtra(tuning, specPath)`（填 push 与
	///   启动日志两处共用它）；两侧各写一份三元的现场 = 日志回声一个数而 push 里是另一个数。
	float confidenceExtraSpec = 0.0f;
	/// 湿面空间滤波的**距离地板高度**（P4c，2026-11-19；`rtgi.denoise.wet_far_weight`，默认
	/// **0.0**；合法域 **[0,1]**）。落点 = `rtgi_nrd_pack` 的 `push.wetFarWeight` → 
	/// `rtgi_nrd_shape.slang::nrdWetDistanceWeight` 的 `farFloor` 那一支：
	/// `distW = max(1 − sm(5,12,viewZ), 本值 · (1 − sm(12, wet_far_end, viewZ)))`，再乘粗糙度因子进
	/// `rtgi_wet_weight.x`（= `rtgi_wet_spec_filter` 那条 pass 的截尾均值 lerp 系数）。
	///
	/// 为什么需要它（**已定的诊断，不重推**）：P4a 的距离门把远处整条掐掉，远处只剩 P4b 的中值
	/// clamp（只治单格火点），**普通颗粒没人管** ⟹ 用户开着 `wet_spec_firefly` 的现场反馈是
	/// "近/中差不多，远景湿面噪点不够"（读数 → `/home/robin/program/p4/p4b/读数摘要.md`：
	/// far 的块 std 0.162 是 near 0.0248 的 6.5 倍）。而"把空间滤波直接铺回远处"= P4a 第 1 档
	/// 那条**已被否决**的路（mid/far 的 `dcr_rms` 掉 43–48%）⟹ 中间那一档 = 远处**部分强度**。
	///
	/// 🔴 **0.0 = 出厂档**：`max(nearW, 0.0·x) == nearW` ⟹ 出厂画面逐位不变（`d4e53613d4622252`），
	///   而 firefly 开着的那一臂也与 P4b 归档逐位同。式子层面成立，**codegen 层面要靠实测钉**
	///   （P4b 就是在那里翻过车：分支插错位置让门关档差出 15 格 × 1 个 float16 ULP，两张 PNG 锚
	///   照样绿）⟹ 判据 = `/home/robin/program/p4/p4c/tools/check_bitwise.sh`。
	/// 🔴 与同块那三枚 `wet_spec_*` **不同族**：那三枚改图形态（重启才生效），本枚只是一个乘子，
	///   所以它进本结构 = 走热重载白名单（用户在边看边调的那个数）。
	/// 🔴 **本值不是"只管 12 m 之外"**：`farFloor = 本值 · (1 − sm(12,30,viewZ))` 里的 smoothstep
	///   在左端被 clamp ⟹ 它在 d ≤ 12 m 处**也等于本值**，于是 `max` 起的是**抬底**作用。实测（p4c，
	///   `/home/robin/program/p4/p4c/tables/distance_profile_W.txt`）：0.25 档从 **9.72 m** 起、0.5 档从 **8.50 m** 起把
	///   权重贴在地板上；near 带（≤8.33 m）两档都**逐格不变**。现场调参时的读法就是这一句：
	///   **旋钮抬高的同时会把生效距离往前拉**，想只治远处就别超过 0.25（数值证据 → `/home/robin/program/p4/p4c/读数摘要.md`）。
	/// 🔴 值域 [0,1]（判点 `readRtgiDenoiseTuning`）：>1 会叫距离因子越过 1，而 `.x` 是直接当 lerp
	///   系数用的 ⟹ 远处会变成"过度混合"而**没有**任何一处会报错；1.0 = 远处与近处同强度（等价于
	///   把 P4a 那条距离门撤到 30 m，已知会发软，留作上界参考档）。
	/// ⚠ 衰减终点 30 m 与 12 m 起点都住 shader（`kWetDistanceFar` / `kWetDistanceFarEdge`，
	///   Bistro/这台机位标定），**不是旋钮**（用户明确要求远处强度只留这一枚）。
	float wetFarWeight = 0.0f;
	/// 湿面空间滤波那条地板的**衰减终点**（P4d，2026-11-19；`rtgi.denoise.wet_far_end`，默认
	/// **30.0** 米；合法域 **> 12.0**，严格拒 12 本身）。落点 = `rtgi_nrd_pack` 的
	/// `push.wetFarEnd` → `rtgi_nrd_shape.slang::nrdWetDistanceWeight` 里
	/// `farFloor = wetFarWeight · (1 − sm(12, 本值, viewZ))` 的那个上端点。
	///
	/// 为什么要单独一枚（**已定的诊断，不重推**）：P4c 之后用户换了机位（Bistro
	/// `position = (55.921017, 5.857336, 33.894738)`，`fov 45°`，路面在 **10–30 m**，屏幕中景
	/// ≈15–25 m），报"中距离颗粒比较多、yaw 一下就很明显"。而 30 m 这个端点是按 W/SP 机位
	/// （湿面 6–20 m）标的 ⟹ 该机位的**中景正好压在衰减段末端**：
	/// `farWeight=0.25` 时 d=20 m 只剩 0.09、d=25 m 只剩 0.03、d=30 m = 0；把 `farWeight`
	/// 抬到 0.5 也只到 0.18/0.06（实测两档画面差 max 8 字节，肉眼几乎不变）。
	/// ⟹ **抬高度买不到覆盖距离**：`wet_far_weight` 抬高只会把地板伸到更近（P4c §2 那条实测语义），
	///   要治 15–30 m 得推端点。两枚因此正交：一枚管**强度**，一枚管**范围**。
	/// 🔴 默认 30 是**交付锚**：30 档与 P4c 逐字同式 ⟹ 出厂图与 P4c 的 A25 归档都逐位不变
	///   （判据 = `/home/robin/program/p4/p4d/tools/check_bitwise.sh`，E30 臂 vs `p4c/out/A25_*`）。
	///   翻默认等用户拍，本刀不翻。
	/// 🔴 值域 **> 12**（判点 `readRtgiDenoiseTuning`，`inclusive=false` 那条严格下沿）：
	///   `smoothstep(12,12,·)` 分母为 0 = 退化式（Slang 侧给什么不算契约）；下沿**不含** 12，
	///   与同块那几枚"0 是合法出厂档"的含界语义**刻意不同**。上界**不封顶**也不钳制：
	///   端点越远 = 覆盖越远，代价是远处纹理被拉进滤波（读数在 p4d），没有"越界就错"的闭式界。
	/// ⚠ 端点**不是强度**：d ≤ 12 m 处 `farFloor` 恒 = `wetFarWeight`，与 `farEnd` 无关
	///   ⟹ 拉远端点**不会**动近处与 12 m 以内的权重（这条是 p4d 的 W/SP near 带反向判据）。
	/// 🔴 与同块那三枚 `wet_spec_*` **不同族**（那三枚改图形态、重启才生效）；与
	///   `wet_far_weight` 同族：只是一个乘进 `.x` 的数 ⟹ 走热重载白名单。
	float wetFarEnd = 30.0f;
};

/**
 * 上面那九枚的**活值**载体（热载通路，2026-11-17 四枚；P1.5 起第五枚
 * `hitdistMeterScale` 走**同一条**通路——不是"顺手也挂上去"：它天然需要跨 pass 同值，
 * 而本载体就是"跨 pass 同值"在本仓的唯一形态，两个节点体各自按值拷一份的话，
 * resize/热载时两臂就会吃不同档，正是本键要防的那条错）。
 * 它不改任何一个数，只改"数住在谁身上"。
 *
 * ## 为什么要有这一层间接（一句话：构造期拷走的那一份吃不到后来的改值）
 *
 * 搬进配置之后（同批上半刀）那条通路是「启动期按值 → `assembleBackEnd` → 节点体构造期拷一份」。
 * 对**图门**那是对的（构造期就得按值做决定），对"扫参"是错的：拷进节点体的那份在进程寿命内
 * 不再变 ⟹ 换一档必须重启一次（实测 ~6 s），而按材质 × 距离扫参动辄几十档。本载体把权威值从
 * 节点体挪回装配层持有的一个共享对象：两个消费者（`RtgiNrdTemporal` / `RtgiAtrous`）只持
 * `std::shared_ptr<RtgiDenoiseLive>`，每帧 `record()` 现取 `live->value`。
 *
 * ## 唯一实例 / 生命周期 / 为什么这里不需要锁
 *
 * 唯一实例由 `assembleBackEnd` 创建，并以 **shared_ptr 本身** emplace 进 `registry.ctx()`——
 * ctx 里存的是指针而不是值，所以"ctx 一份、节点体另一份"这种两份真相在本类型上**写不出来**。
 * 写侧只有一条 = `wireHotReload` 里 runtime.lua 的回调，它经 `ConfigReloadHook::poll` 在
 * **帧边界**调用（契约 → `rgl/frame/ecs.cppm` 的 `ConfigReloadHook`），与 `record()` 同线程、
 * 同帧串行 ⟹ 读写天然错开，**赋值不需要 mutex**。
 * ⚠ 这条性质整个挂在"热载只在帧边界 poll"上：把写入挪到 RPC 工作线程 = 必须另设同步点，
 *   而收益为零（扫参的粒度本来就是一帧）。同理，**换值发生在两帧之间** ⟹ 单条 push 里
 *   永远是一份自洽的档（不会出现 temporal 吃新帽、à-trous 吃旧 K 的混档帧）。
 *
 * ## 🔴 默认值的唯一来源**没有**搬动
 *
 * 本结构的成员就是 `RtgiDenoiseTuning` ⟹ 这九枚的默认值只住在那九个字段（P4d 起）的成员初始化里。
 * 创建点写的是"把解析出来的那份装进去"，**不填任何数**（同上批那条 🔴）。
 *
 * ## 热载的语义边界（日志措辞必须与此一致）
 *
 * 只热载这五枚。它们**不是图门**（不增删 pass、不动附件与槽号）⟹ 换值不需要重建任何东西。
 * `rtgi.*` 的**其它**键（各道门、轮数、step 序列、`nrd_shape` 等）一律不热载——它们改的是图形态。
 * 时域侧的物理后果：帽子**改小**之后，已累积像素的历史长度在**下一帧**被 shader 的
 * `min(len + 1, cap)` 自校正（不需要显式重置历史，也不需要换代）；**改大**则是逐帧爬坡。
 * 两种方向都 ⟹ 改值后的前 1–2 帧还在自校正途中，扫参读数从第 3 帧起算。
 */
export struct RtgiDenoiseLive {
	/// 当前生效的九枚。写侧 = `main:wiring` 的 runtime.lua 回调（只写 `cfg.rtgiDenoise`）；
	/// 读侧 = `RtgiNrdTemporal::record`（三枚 + P3 两枚 extra）、`RtgiAtrous::record`
	/// （`sigmaLuma` 一枚）、`RtgiNrdPack::record` 与 `RtgiRestirResolve::record`
	/// （`hitdistMeterScale` 各一枚，P1.5 起：两条命中距离消费路**同一个活值**）、
	/// `RtgiNrdPack::record`（P4c 的 `wetFarWeight` 一枚；它只写 `rtgi_wet_weight.x`，
	/// 而那张图的读者是 `rtgi_wet_spec_filter`，本载体不到那里去 = 中间隔一张图，
	/// 所以热载的生效延迟是**一帧**，与其余七枚同一口径）。
	RtgiDenoiseTuning value;
};

/**
 * 窗口 present 模式偏好（configs/runtime.lua 的 present_mode 键，2026-09-27 批 9.3
 * 用户追加需求：FIFO/eImmediate 双模式对比测量）。仅**窗口路径**生效；headless
 * surface 无 eImmediate、present 为 no-op，恒走 eFifo 回落（忽略此偏好）。
 */
export enum class PresentModePref {
	immediate,  // 默认 = 现状：硬要求 eImmediate（缺失抛错，Wayland compositor 管同步）
	fifo,       // eFifo（spec 必保模式；vsync 阻塞、帧率 = 刷新率——present_timing 测量对比用）
};

/**
 * 抗锯齿选路（configs/runtime.lua 的 `aa` 键，批 14.6）：**三态互斥**，不是两个布尔。
 *
 * 为什么必须是 enum（用户拍板的理由，写下来防"顺手加个布尔"）：两个布尔
 * （`taa.enabled` × `fsr_temporal`）的失效形态 = 「两个都开然后引擎静默关掉一个」
 * （`resolveFsrTemporal` 强制 FSR 时域关，而配置里仍写着 true）——申报值与生效值
 * 分家，看配置会以为开着。三态让它**结构上不可能**：一个槽位只有一个值，
 * 「谁做抗锯齿」根本不存在同时命中两条的写法。
 *
 * 消费侧一律走 `RuntimeConfig::aaWantsTaa()/aaWantsFsr()` 谓词，不在各处比字符串
 * （字符串比较 = 拼错静默失配；enum 拼错编译失败）。
 */
export enum class AaMode {
	off,  // 默认 = 出厂态：无 TAA 无 FSR（红线 A 那张图 `fdece9d0…`）
	fsr,  // FSR3-upscaler 做抗锯齿（隐含打开速度场，见 RuntimeConfig::velocityField）
	taa,  // 自研 TAA 做抗锯齿（图形态开关 = 本键推导，scene.lua `taa` 块只剩调参）
};

/**
 * **AO 通道选路**（configs/runtime.lua `ao.mode`，2026-11-06 双通道重构）：**两态互斥**，
 * 不是「SSAO 布尔 × RTAO 布尔」，也**没有第三态 off**。
 *
 * ## 为什么必须是 enum（`AaMode` 同一条理由，此处逐字成立）
 * 两布尔的失效形态 = 「两个都开然后引擎静默关掉一个」，申报值与生效值分家，看配置会以为开着
 * SSAO 而实际跑的是 RTAO。一个槽位只有一个值 ⟹ 那种写法**根本不存在**。
 *
 * ## 为什么**没有** `off` 档（用户拍板）
 * `ao.strength = 0` 就是既有的 off，而且是**逐位**的 off：两枚 AO shader 都在 strength ≤ 0 时
 * 早退写 1.0，消费者按同一条 `lerp(1, ao, strength)` 乘 1 ⟹ 与「不施加」逐位相同。再加一枚
 * `off` 档 = 给同一个语义开第二个真相源，而它**不可能**与 strength=0 逐位对账（少一次 pass 就
 * 少一条布局转换，图形态就不同）。
 *
 * ## 两档各自是什么（一条通道 = 一枚 pass 身份 + 一条管线条目 + 一份 SPV + 一个施加点）
 *  · `ssao`（默认）= pass state `"ao"`、条目 `ao`、`ao.frag`（屏幕空间深度采样），
 *    施加点 = **IBL 漫反射**（`light.frag::shadeAmbient` 的 ao 参数）。
 *  · `rtao`        = pass state `"rtao"`、条目 `rtao`、`rtao.frag`（追启动期那枚 TLAS），
 *    施加点 = **GI 间接漫反射**（light 与透明段同口径）。
 * 🔴 本键**蕴含** `rtgi.enabled`（rtao 档要启动期那枚 TLAS）：判点在装配层
 * （`main:impl::rtaoTlasSlotOrThrow`，那里才看得见烘焙在不在场），配置层看不见设备。
 * 🔴 未知值 = **启动期硬失败并点名**（`AaMode` / `MeshletCoplanarMode` 同纪律：静默回落 =
 * 对照臂根本没跑而截图判据全绿 = 整批假绿）。
 */
export enum class AoMode : uint8_t {
	ssao = 0,  ///< 默认 = 出厂态：屏幕空间 SSAO，乘 IBL 漫反射（四枚截图锚的构造性前提）
	rtao = 1,  ///< 光线追踪 AO，乘 GI 间接漫反射（蕴含 rtgi.enabled）
};

/**
 * `AoMode` → scene data `RtgiParamsBlock::aoParams.x` 的**线上编码**（唯一产地）。
 *
 * 1 = SSAO、2 = RTAO。为什么不是 0/1：这个槽位今天住在 RTGI 区，而 shader 侧的读法
 * （`scene.slang::readAoMode`）要能区分「本字段没写」（0 = 历史遗留/未初始化）与「ssao 档」，
 * 一个从 1 起的枚举让「零值 = 没人写过」这件事在像素上可见。为什么住这里而不是各写一份：
 * C++ 侧写端（`fillRtgiParams`）与测试期望值都吃这一处，两侧各抄一个 `1.0f`/`2.0f` 就是
 * 两个真相源（AGENTS §项目哲学 1）。
 */
export constexpr float aoModeSceneValue(AoMode mode) {
	return mode == AoMode::ssao ? 1.0f : 2.0f;
}

/**
 * **GI 来源选路**（configs/runtime.lua `rtgi.gi_source`，DDGI 移植 M1-A）：**两态互斥**，
 * 不是「SH9 布尔 × DDGI 布尔」，也**没有**第三态「两个都开」。
 *
 * ## 为什么必须是 enum（`AaMode` / `AoMode` 同一条理由，此处逐字成立）
 * 两布尔的失效形态 = 「两个都开然后引擎静默关掉一个」，申报值与生效值分家，看配置会以为跑的是
 * DDGI 而实际跑的是 SH9。一个槽位只有一个值 ⟹ 那种写法**根本不存在**。而本键的失效尤其贵：
 * DDGI 臂的全部判据（能量一致性 / 静止稳定性 / 收敛速度，→ docs/ddgi_plan.md §6 表）都建立在
 * 「这一臂的 GI 来自探针网格」上，来源错了读数就只是另一臂的读数。
 *
 * ## 两档各是什么（口径 = docs/ddgi_plan.md §4 末「消费者加一枚枚举选路」）
 *  · `sh9`（默认）= 现有 3D SH9 探针场（`shaders/rtgi_volume_field.slang` 的 9 图采样，出厂态）。
 *  · `ddgi`       = 世界空间探针网格 + 逐帧射线更新（采样面那份 `.slang` 属 M1-B，本刀不存在）。
 * 两条路径返回的都是**辐照度 E**，π 契约不变（π 的唯一出处仍是 `rtgi_units.slang`）。
 *
 * ## 为什么默认 `sh9`（红线）
 * 出厂画面与四枚截图锚必须**逐位不变**。M1-A 只落地地基（配置枚举 + 纯函数 + CPU 真相源），
 * 一个 pass 都不接 ⟹ 本键今天**零消费者**，写 `"ddgi"` 也不会改变任何一帧。
 *
 * ## 选路发生在**装配期**，不是 shader 里的运行期 if
 * 与 `AoMode` 同一条裁决：运行时 flag 挡不住 slang 对源码差异的浮点重排（教训原文在
 * `shaders/light.frag.slang` 的 IZB_CONSUME 注释，2026-10-02 实测 105401 像素漂移）。
 * ⟹ **改它要走重启**（RuntimeConfig 只在启动期读一次，装配完就定死走哪条 GI 路）。
 *
 * ## 🔴 未知值 = 启动期硬失败并点名（`AaMode` / `AoMode` 同纪律）
 * 静默回落 = 「DDGI 臂根本没跑而截图判据全绿」= 整批假绿。判点 = `runtime_config:failfast` 的
 * `applyGiSourceKey`，错误文案直接给可写的两个值。
 */
export enum class GiSource : uint8_t {
	sh9 = 0,   ///< 默认 = 出厂态：3D SH9 探针场（四枚截图锚的构造性前提）
	ddgi = 1,  ///< DDGI 世界空间探针网格（M1-A 零消费者；接消费者 = M1-B）
};

/**
 * 簇路径叠加的**共面双臂**深度比较档（configs/runtime.lua `meshlet.coplanar` 键，★0.5-b2）。
 *
 * 为什么必须是 enum + fail-fast（同 `AaMode` / `present_mode` 纪律，本批尤其致命）：
 * 本批主判据 = 「门关 / off / equal / ne **四臂截图哈希全同**」。若笔误值被静默回落成
 * `off`，四臂照样全绿 ⟹ **整批假绿**（equal/ne 两臂根本没跑）。故未知值 = 启动报错，
 * 且每臂 INFO 打印**生效**档（独立于图像的生效证据，见 `wireMeshletOverlayDepthCompare`）。
 *
 * 三档语义（叠加 draw 与旧路径几何共面，pass 现行深度比较 = `eLess` ⟹ 全拒零写入）：
 *  · `off`   = 不碰动态状态（零额外 vkCmd，A1 逐 bit 不变的构造性保证）
 *  · `equal` = `eEqual`：共面像素放行写回 ⟹ 与门关逐位同 = 属性/材质/手性全对
 *  · `ne`    = `eNotEqual`：存在「簇覆盖但深度 ≠ 旧深度」即写 ⟹ 与门关逐位同 =
 *              位置逐位同 + 覆盖集同
 */
export enum class MeshletCoplanarMode : uint8_t {
	off,    // 默认 = 现行 eLess（叠加零写入，门关/off 动态状态序列逐 bit 不变）
	equal,  // 叠加 draw 深度比较 = vk::CompareOp::eEqual
	ne,     // 叠加 draw 深度比较 = vk::CompareOp::eNotEqual
};

/**
 * 阴影段簇路径的**回落策略**（configs/runtime.lua `meshlet.shadow_lod_fallback` 键，★18-B1）。
 *
 * 🔴 **为什么在配置层另立一枚枚举**而不是 `import meshlet_lod;` 复用 `MeshletLodFallback`：
 * 依赖图原则「配置模块不依赖执行模块」（AGENTS 依赖图原则，同 camera_config 不 import
 * 渲染执行模块那条）。`meshlet_lod` 是选级模块（虽然今天恰好无设备依赖），配置层 import 它
 * 就是给「runtime_config → 执行模块」开一条边——将来那条模块一旦要 VkDevice，配置层就跟着
 * 拖进设备依赖。枚举值到 `MeshletLodFallback` 的映射住在**装配层**（批 B2），一处赋值。
 * 两侧枚举值序一致（deepest=0 / l0=1），但**不靠 static_assert 跨模块钉**——映射点是显式
 * switch，加了第三档会编译不过或走到 default，比静默错位更安全。
 *
 * 语义（§18.2 的结论：回落级才是成本主导项，比 D 选几更重要）：
 *  · `deepest`（默认）= 本 prim 内 ≤ D 的最深存在级（D=5 时 5.10% L0 三角）
 *  · `l0`            = 回落级 0（对照臂：D=7 时 34.97%，比现状全量重画还贵）
 * 🔴 未知值 = 启动 fail-fast（`meshlet.coplanar` / `aa` / `present_mode` 同纪律：静默回落 =
 * 判据整批假绿的地基事故，本键尤其致命——两策略在 D=7 上差 10 倍成本）。
 */
export enum class MeshletLodFallbackMode : uint8_t {
	deepest = 0,  ///< 回落本 prim 内 ≤ D 的最深存在级（默认）
	l0 = 1,       ///< 回落级 0（对照臂）
};

/**
 * 债-140 §26/§27 直派模拟三态键（`meshlet.mdi_shadow_direct`，gfx1151 workaround，
 * 上游 Mesa#16670）。语义展开 → RuntimeConfig::meshletMdiShadowDirect 注释。
 * 形态先例 = MeshletLodFallbackMode（配置层自立枚举，不 import 执行模块）。
 */
export enum class MdiShadowDirectEmu : uint8_t {
	Auto = 0,  ///< 命中受影响平台才开（默认）
	On,        ///< 无视设备强制开
	Off,       ///< 无视设备强制关（今天的 MDI 形态）
};

/**
 * 三态键 + 设备事实 → 最终启用位（纯函数，tests/test_mdi_direct_emu 钉；
 * 调用点唯一 = `wireMeshletMdiShadowActivation`，与条目 `directTaskDispatch` 位同源）。
 */
export [[nodiscard]] constexpr bool resolveMdiShadowDirectEmu(MdiShadowDirectEmu key,
	bool affectedDevice) {
	switch (key) {
	case MdiShadowDirectEmu::On:
		return true;
	case MdiShadowDirectEmu::Off:
		return false;
	case MdiShadowDirectEmu::Auto:
		break;  // 穷尽 switch 不写 default（-Wcovered-switch-default 已第一方启用）
	}
	return affectedDevice;
}

/**
 * 簇路径叠加的 **mesh SPV 变体仪器位**（configs/runtime.lua `meshlet.instrument` 键，
 * 债-129 S2 O1-1.1）：**三态互斥**，不是两个布尔（`aa` 三态先例的复刻）。
 *
 * 为什么必须是 enum（原 `meshlet.debug` + `meshlet.tint` 两布尔的失效形态，实测可达）：
 * 两布尔同真时靠 `pickMeshletMeshVariant` 的**代码顺序**裁决「tint 优先、debug 让位」
 * （让位规则 + gate_lint 让位申报行 + 一条 warn 全在为这个非法态服务）。合并以后
 * 那个非法态**写不出来**——一个槽位只有一个值，让位规则连同让位分支一起消失。
 *
 * 三档语义（= 原三档返回语义，逐字不变）：
 *  · `none`（默认）  = `meshlet.mesh.spv`（正常叠加：共面 + eLess ⟹ 零写入）
 *  · `offset`        = `meshlet.mesh_MESHLET_DEBUG_OFFSET.spv`（clip.z 拉向相机 + 翻法线，
 *                      ★1-a1ii-α 判据 3 的阳性对照；原 `debug = true`）
 *  · `tint`          = `meshlet.mesh_MESHLET_TINT.spv`（着色输入写常数、clip 不动 ⟹ 深度与
 *                      覆盖集与底逐位同，只有写回的颜色不同 = 逐 primitive 平色块；
 *                      ★0.5-b2 共面双臂的阳性对照：`coplanar=equal` + tint 图**必须变** =
 *                      equal 臂的非空洞证明，`coplanar=off` + tint 必须仍 = 基线锚；
 *                      原 `tint = true`）
 * 🔴 未知值 = 启动 fail-fast（`aa` / `meshlet.coplanar` 同纪律：静默回落 = 截图哈希
 * 判据整批假绿的地基事故）。消费侧一律走 `RuntimeConfig::instrumentIsOffset()/
 * instrumentIsTint()` 谓词，不在调用点散写 `== MeshletInstrument::x`。
 */
export enum class MeshletInstrument : uint8_t {
	none = 0,    ///< 默认 = 正常叠加档（base SPV）
	offset = 1,  ///< 沿视向偏移 + 翻法线（原 `meshlet.debug`）
	tint = 2,    ///< 着色输入写常数、深度不动（原 `meshlet.tint`）
};

/**
 * 簇路径的**选路**档（configs/runtime.lua `meshlet.mode` 键，债-129 S2 O1-1.2 = 原
 * `meshlet.overlay` + `meshlet.switch` 两布尔合并，`aa` 三态先例的复刻）：**三态互斥**，
 * 不是两个布尔。
 *
 * 为什么必须是 enum（原两布尔的失效形态，**实测可达**——合并前基线
 * `/tmp/opencode/o3b_premerge_anchors.txt`，HEAD 8669a77）：两布尔同真时由**运行期裁决**
 * 定胜负（switch 赢：装配层 `wireMeshletSwitch` 发互斥 warn、render_list 侧第六枚判据清空
 * 叠加段）⟹ 截图与 switch 单开**逐位同**（`dc846396…`）而 warnings 从 1 变 **2**（多出的
 * 那条就是互斥告警）。合并以后该非法态**写不出来**——一个槽位只有一个值，互斥裁决与两条
 * 互斥告警（gate_lint 互斥申报行 + 装配层互斥 warn）一起结构性消失。⚠ `switch` 档的三条
 * 回落路（设备规格 / cull 档 / 取代对账）**不是**配置互斥，是"为什么某个图元没被取代"的
 * 装配期事实，原样保留。
 *
 * 三档语义（生效前置**按档分立**——拍板 D 约束②「owner 不只有布尔」③「块吞不得」的落地处）：
 *  · `off`（默认，= 原两布尔全 false）= 出厂态：旧路径照画、叠加段零采（债-105「不白付」）。
 *  · `overlay`（= 原 `overlay = true`）= ★1-a1ii-α 影子叠加段采 draw。🔴 **生效条件不含
 *      `assets`**（宿主是叠加段自己，块内唯一一枚；条目烘焙挂在 `assets` 上，「有没有条目
 *      可采」是装配期事实，`wireMeshletOverlayActivation` 按事实出声）——gate_lint 因此
 *      **不得**把本档申报进 meshlet 块（owner = assets），那是假申报。
 *  · `inplaceSwitch`（**配置串是 `"switch"`**，= 原 `switch = true`；枚举值名让位 C++
 *      关键字）= ★1-a1ii-β-1 原位取代档：门开资产在主 opaque 段里由簇路径 draw **1:1 原位**
 *      顶掉旧 mesh draw（同 objectIndex、同 pushData、同段内位置，只换「管线条目 + task 数」
 *      = 2×L0 簇数）。取代发生在**原位**而不是另开一段，理由 = opaque 段序被 GPU culling
 *      候选序对账（`collectCpuObjectSlots`）与 cull_driver 重放路强依赖，任何插段/换序都在
 *      非默认 cull 档打破对账；原位换 draw 内容而不动序列 = 对账零感知（★1-a1ii-α 的独立
 *      叠加向量正是为了绕开这条才那样设计，本档是把它请回段内）。🔴 **需 `assets`**（簇条目
 *      没烘 ⟹ 无 draw 可原位取代，meshlet 块条目申报）。只在 `diagnostics.cull_replay ==
 *      "cpu"`（默认档）生效：`gpu_sync` 档的 opaque 段由 `cullDriver.executeOpaqueSegment`
 *      按**候选表**重放（DGC 的 push 与 task 数按旧 mesh 管线烘焙），段内换管线不在那条路上
 *      （非默认档 + 本档 = **不切**、保持旧路径、启动 warn 一次，判据点 = `wireMeshletSwitch`；
 *      静默切一半 = 最难查的假绿形态）。边界（β-1 故意不做，归 β-2/β-3）：阴影/CSM、
 *      picking/objectID、IZB mask 重放、透明排序仍走旧路径。
 *
 * 🔴 未知值 = 启动 fail-fast（`aa` / `meshlet.coplanar` 同纪律：静默回落 = 截图哈希判据
 * 整批假绿的地基事故）。消费侧一律走 `RuntimeConfig::modeIsOverlay()/modeIsSwitch()`
 * 谓词，不在调用点散写 `== MeshletMode::x`。
 */
export enum class MeshletMode : uint8_t {
	off = 0,            ///< 默认 = 出厂态：不叠加、不取代（原两布尔全 false）
	overlay = 1,        ///< α 影子叠加段采 draw（原 `meshlet.overlay = true`）
	inplaceSwitch = 2,  ///< β-1 原位取代（配置串 `"switch"`，原 `meshlet.switch = true`）
};

/**
 * `renderScale` 的合法区间（**单一真相源**：配置解析钳制与 Swapchain 派生 render extent
 * 都读它，避免两处各写一个魔数、改一个漂一个）。
 *
 * 上界 1.0 = 内部分辨率不超过窗口。>1 是超采样，本 phase 不做（放大用 FSR，缩小不是
 * 任何批次的需求），留着的唯一后果是一条永不被测的路径。
 * 下界 0.25 = 1280×720 时内部 320×180；再低像素类判据会退化成"看色块"，测不出东西。
 */
export inline constexpr float kRenderScaleMin = 0.25f;
export inline constexpr float kRenderScaleMax = 1.0f;

/**
 * 渲染网格尺寸（Phase 14 批 14.3）。
 *
 * **为什么住 rlbase 而不是 `vk::Extent2D`**：这段是纯算术，而 `vk::Extent2D` 会把
 * `rlvk` 依赖拖进 `runtime_config`（rlbase 层红线：整层无设备依赖）。同时"纯算术"正是
 * `just test` 能覆盖的形态——放 rlgfx 就得连 SDL 一起链进测试。
 * Swapchain 侧负责 `RenderSize → vk::Extent2D` 的转换（一次 static_cast）。
 */
export struct RenderSize {
	uint32_t width = 0;
	uint32_t height = 0;
};

/**
 * 把任意输入钳进合法区间（非有限值 → 回落 `fallback`）。配置解析与 Swapchain 构造**共用**，
 * 所以"配置里钳过一次、构造时又钳一次"不会给出两个答案。
 */
export inline float clampRenderScale(float v, float fallback = 1.0f) {
	if (!std::isfinite(v))
		return fallback;
	return std::clamp(v, kRenderScaleMin, kRenderScaleMax);
}

/**
 * 渲染尺寸派生（**单一真相源**：Swapchain 构造期与 recreate() 都走它）。
 *
 * 各轴独立 `lround`、下限 1（0 会让 viewport / RT 尺寸为 0 = 未定义行为）。
 * **`scale == 1.0f` 时逐像素等于输入**（float 尾数 24 位足够精确表示任何实际分辨率的
 * 整数像素，`lround(w * 1.0f) == w` 恒成立）——这条就是"renderScale 默认档交付路径
 * 逐位不变"红线的算术根据，`tests/` 里有对应用例钉住。
 *
 * 宽高比：两轴独立取整可让比例偏差 ≤1 像素（1920×0.75=1440 精确；奇数尺寸会差半像素）。
 * 投影矩阵的比例来源必须与渲染网格同源，故 `projectionSystem` 读 `RenderExtent` context
 * 而不是 `WindowExtent`（见 ecs.cppm）。
 */
export inline RenderSize computeRenderSize(uint32_t baseWidth, uint32_t baseHeight, float scale) {
	auto one = [](float v) { return std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(v))); };
	return {
	    one(static_cast<float>(baseWidth) * scale),
	    one(static_cast<float>(baseHeight) * scale),
	};
}


/**
 * 运行/窗口模式（configs/runtime.lua）：替代 RGL_HEADLESS / RGL_HEADLESS_SIZE /
 * RGL_WIN_SIZE / RGL_SHOW_AFTER 环境变量。
 * 全字段可选，缺文件 = 全默认（交互窗 800x600）。
 * 注：驱动级 env（VK_DRIVER_FILES / prime offload）不在此列——
 * 由 Justfile run-* 配方注入，非应用配置。Mesa ≥26.2.3 起 RADV 无需 RADV_EXPERIMENTAL。
 */
export struct RtgiWetSpecFilterGate {
	/// 能力组开关（`rtgi.denoise.wet_spec_filter`，出厂 false = 关）。
	bool enabled = false;
	/// 抽头步长（`rtgi.denoise.wet_spec_step`，出厂 4；合法域 ≥ 1 的整数，判点在解析期）。
	uint32_t step = 4u;
	/// 火点抑制档（`rtgi.denoise.wet_spec_firefly`，出厂 false = 关；P4b）。
	/// 🔴 蕴含 `enabled`（判点 = `main_graph.cppm::requireWetSpecFilterRelations`）：它是挂在
	///   同一条 pass 里的一个分支，能力组整条关着时**没有**读者，单开它 = 静默无事发生。
	/// ⚠ 与上面两枚不同：它**不改图形态**（附件/pass/绑定一条都不多），只改 shader 读不读
	///   `rtgi_wet_weight.y` ⟹ 消融它时两侧的画面差里不掺任何接线变化。
	bool firefly = false;
};

/**
 * P4a 能力组那两枚的**搬运载体**（为什么要有它，而不是往 `assembleBackEnd` 那串 30 枚位置参数
 * 尾巴上再加两枚裸量）：那两枚**必须一起到**——只带 bool 不带 step = 能力组开了而 push 里是
 * 另一个数——而"两枚一组"在类型上表达出来，比在注释里叮嘱可靠。
 *
 * 🔴 本 struct 装的是**原始配置**，不是"能不能跑"：与 `rtgi.nrd_split_tail` 的蕴含合取
 *   唯一折点 = `main_gi.cppm::assembleRtgiTrace`（图侧的对应折点在 `decorateRtgiTracePass`
 *   的 `wetSpecFilterArm`，两侧同形），非法组合的拒启动判点在 `main_graph.cppm::
 *   requireWetSpecFilterRelations`。装配层**只透传**（与上面那串 `rtgiRestir*` 调参同一条纪律）。
 */
export struct RuntimeConfig {
	bool headless = false;            // VK_EXT_headless_surface 脱 SDL/compositor（CI/agent 冒烟）
	uint32_t headlessWidth = 1280;
	uint32_t headlessHeight = 720;
	uint32_t winWidth = 800;          // 交互窗尺寸（headless 下由 headless_size 取代）
	uint32_t winHeight = 600;
	/**
	 * 内部渲染分辨率倍率（Phase 14 批 14.3）：render extent = swapchain extent × 本值。
	 *
	 * 1.0 = 与窗口逐像素对齐（**默认，交付路径逐位不变**）。<1 = 内部分辨率低于窗口，
	 * 由 tonemap pass 采样 scene_hdr 时线性放大（该 pass 是全屏大三角 + linear sampler，
	 * 归一化 uv 采样 ⟹ 放大免费，不需要额外的 pass 或 RT）。
	 *
	 * 与债-37 的 HPD 分数缩放**正交**：那条管「窗口逻辑点 → 物理像素」，本值管
	 * 「物理像素 → 渲染像素」。imgui / 点选 / 鼠标一律走窗口像素，不随本值缩放。
	 *
	 * 创建期量（不是逐帧）：RT 与深度图按它分配，改它要走重建路径，热重载不生效。
	 * 越界 = 钳制 + warn（与 ui_font_size 同处理，不 fail-fast）。
	 */
	float renderScale = 1.0f;
	/**
	 * Phase 14 批 14.4：逐像素速度场（motion vectors）总开关。**创建期**量（改它要走
	 * 重建路径，热重载不生效）——它决定渲染图里**有没有** velocity pass。
	 *
	 * 关（默认）= `decorateVelocityPass` 根本不调用 ⟹ 图里没有这个 pass、不领 velocity
	 * RT、不建管线条目 ⟹ **结构性**逐位不变（不是"有但旁路"，与 ao 的 strength=0 早退
	 * 是两种不同的红线机制；与 taa 同构）。
	 *
	 * 🔴 债-129 S2.5-C（2026-10-17）：`velocity_field` lua 键**已撤并**，本字段是
	 * **纯派生件**——唯一置重点 = `deriveVelocityField`（`runtime_config_impl.cppm`，在
	 * **所有**键解析完之后调一次；`applyAaKey` 不再自己写它）。两条来源：
	 *   ① `aa = "fsr"` —— FSR 的 motionVectors 输入就是那张图（原裁决，未变）；
	 *   ② `rtgi.nrd_shape = true` —— NRD 形状尾的 temporal 要用真 MV 重投影历史。它不经过
	 *      FSR、不做升频，所以 `aa=off` / `aa=taa` 下也会有这张图（`aa=taa` 时 velocity 与
	 *      taa 第一次可以同时在图里——装饰次序判据 `graphDecoratedTooLate` 仍拒绝"velocity
	 *      落在 taa 之后"，那条防御性覆盖因此变成可达判据）。
	 * 消费侧对派生关系无感知；旧「独立键（TAA 重投影线是非 FSR 消费者）」裁决**没有**被恢复，
	 * 这里加的是第二条**结构性**来源，不是重新开放一个可手写的开关。
	 *
	 * 开 = 每帧多一个全屏 pass（读 depth、写 RGBA16F）+ 一张渲染分辨率 RGBA16F RT。
	 */
	bool velocityField = false;
	/**
	 * 批 14.6：抗锯齿选路（三态语义与"为什么不是两个布尔" → `AaMode` 注释）。
	 * 缺键 = off = 出厂默认 = 红线 A 那张图。未知值 = 解析期 fail-fast（present_mode
	 * 的既有纪律：配置笔误不静默回落）。
	 *
	 * fsr 态 = 原 `fsr_upscaler` 的语义（构造 vendor context + 图外 compute + 四张
	 * 私有图；关态零构造逐位不变的红线原样继承，只是门从布尔换成了槽位）。
	 * taa 态 = 原 `scene.lua taa.enabled` 的语义（decorateTaaPass 的图形态开关）。
	 */
	AaMode aa = AaMode::off;
	/// fsr 态的两枚**调参**（configs/runtime.lua 嵌套块 `fsr = { temporal, jitter }`），
	/// 只在 aa == fsr 时被消费；其余态下它们是无人读的默认值。
	/// 默认 true/true = FSR 的**设计点**（vendor 累积历史 + 亚像素抖动）——纯空间是
	/// 消融臂要显式写 false。曾长期默认关，理由「实测退化」**已作废**（根因 = 申报
	/// Y 反号 + Lanczos LUT 缺陷，均修，phase14_plan §1.18/§1.19）。
	/// temporal 与 TAA 的互斥**不再靠运行期裁决**（三态结构上不可能同开），
	/// `resolveFsrTemporal` 只留作防御性断言。
	bool fsrTemporal = true;
	/// 把亚像素 Halton 抖动接进投影矩阵并申报给 FSR（原 `fsr_jitter` 键）。
	/// 只在 FSR 真的接起来时生效；设计意图 = 让输入落到 FSR 的设计点上（§1.16）。
	bool fsrJitter = true;
	/**
	 * Phase 15 批 15.1：SSR（屏幕空间反射）总开关（configs/runtime.lua 嵌套块
	 * `ssr = { enabled = … }`）。**创建期**量——它决定渲染图里**有没有** ssr pass。
	 *
	 * 关（默认）= `decorateSsrPass` 根本不调用 ⟹ 图里没有这个 pass、不领 ssr_applied RT、
	 * 不建管线条目 ⟹ **结构性**逐位不变（不是"有但旁路"——运行时分支挡不住 slang 对源码
	 * 差异的浮点重排，教训原文 = `shaders/light.frag.slang` 的 IZB_CONSUME 注释）。
	 *
	 * 与 `aa` 三态键**正交**（拍板记录 → `docs/phase15_plan.md` §3 批 15.1）：`aa` 管
	 * 「谁做抗锯齿」（TAA/FSR），SSR 是独立特性，两键可任意组合（SSR 开 × aa 三档都要冒烟）。
	 * deferred-only：内建 deferred 图之外的自定义图若缺 kGBufferAttachments 契约表任一通道，
	 * `decorateSsrOrThrow` 直接拒启动（债-129 S3-C，旧「warn + 跳过」已废；D1 对等豁免 →
	 * `docs/phase15_plan.md` §0.1）。
	 */
	bool ssrEnabled = false;
	/**
	 * SSR 的 6 枚**每帧**画质参数（configs/runtime.lua `ssr` 块）。**每帧量**——与上面
	 * `ssrEnabled`（创建期量）的区别与"为什么是一个结构" → `SsrTuning` 注释。
	 * 消费链：main 启动期 `registry.ctx().emplace<SsrTuning>(configs.runtime.ssr)` →
	 * renderListSystem 每帧取 → fillSsrParams 写 scene data @723776/.yzw 与 @723792/.xyz
	 *（z = blurScale，批 15.3B 起占用，消费者 = ssr_apply）。
	 */
	SsrTuning ssr;
	/**
	 * 湿面调制的 6 枚**每帧**参数（configs/runtime.lua `wet` 块）。**每帧量**——与
	 * `ssr` 同构（湿面没有创建期开关：它不是独立 pass，是 deferred_geometry 的 G-buffer 调制，
	 * 不改图形态；语义与「身份不占参数」→ `WetTuning` 注释）。
	 * 消费链：main 启动期 `registry.ctx().emplace<WetTuning>(configs.runtime.wet)` →
	 * renderListSystem 每帧取 → fillWetParams 写 scene data @723968/.xyzw 与 @723984/.xy →
	 * shader 消费者 = deferred_geometry.frag.slang 湿面调制（15.2B 接线，默认开）。
	 */
	WetTuning wet;
	/**
	 * 簇化渲染路径（meshlet 产物）**资源门**（configs/runtime.lua `meshlet` 块 `assets` 键，★0-b1）。
	 *
	 * 🔴 **资源门 ≠ 块内 8 键的总门**（拍板 A(a) 的语义本体，改名只做了名字、这句话才是本体）：
	 * 本键决定簇条目烘不烘、4 段簇 buffer 与描述符槽在不在（`wireMeshletBindings` 的 `slots`）；
	 * 生效前置**不含**它的只有 `meshlet.mode` 的 `"overlay"` 档一枚（它的宿主是叠加段自己，
	 * 只经「条目烘不烘」间接受本键影响 → 本文件 `meshletMode` 注释），其余 6 枚键与 mode 的
	 * `"switch"` 档的前置都含它但各自还带额外宿主
	 * 条件（逐键 → `gate_lint_impl.cppm` 的 kMeshletKeys 逐键消息）；路径选择的语义归
	 * `meshlet.mode`（债-129 S2 已把两布尔合并成它），不归本键。
	 *
	 * 🔴 **★18-C 起默认开**（2026-10-12 用户拍板：连同 `meshlet.shadow_lod = 5` 出厂）。
	 * 这**没有废掉 P5**（「门关 = 逐位不变是硬护栏」仍是每批改渲染的必跑判据），改的只是
	 * **门关不再是出厂态** ⟹ 验收口径跟着变：想要门关必须**显式**给
	 * `--set meshlet.assets=false --set meshlet.shadow_lod=-1`（旧口径「出厂默认就是门关」已失效）。
	 * 出厂默认截图锚随之从 `54e40665…`（门关）换成 `95edc8cc…`（assets + shadow_lod=5）；
	 * 两个锚都记在 `docs/mdi_plan.md` §18.11，引用锚的判据必须同时写明是哪一态。
	 *
	 * 拍板时明写的三条代价（读数绑本机 AMD 8060S，→ §18.9）：
	 *  · 显存 **+175.5 MiB**（4 段簇 buffer，顶点池 138MB 占大头）
	 *  · 启动 **+1.2s**（解析 184MB 产物 + 上传）
	 *  · ~~**连带打开 α 影子叠加段 = 白付 1.59ms/帧**~~ —— 这条代价**已由债-105 摘掉**：叠加段
	 *    现在有自己独立的档 `meshlet.mode = "overlay"`（出厂 `"off"`），本键开 ≠ 叠加段开。原委（α 是
	 *    ★1-a1ii-α 的验证脚手架、共面 + eLess 一个像素不写、却绑在产品路径开关上）→
	 *    `docs/mdi_plan.md` §18.11 欠账 ④ 与本文件 `meshletMode` 注释。
	 *
	 * 逐资产门不在本键 = 「该资产有没有簇产物」（§7.8 拍板 3：产物缺失 → 回落现行路径，
	 * 未打包资产零风险）。形态先例 = readSsrBlock（嵌套块，无扁平键双读兼容——两个真相源是
	 * 本项目反复登记的反模式）；★1-a1ii-β-1 起本块布尔走 readStrictBoolKey（类型错 = 启动失败，
	 * 理由 → 该函数注释）。债-106 已挂号：gate_lint 整块接管本块 8 枚键（「子键开了而资源门关」
	 * 的孤立组合启动期申报，规则表 → `gate_lint_impl.cppm` 的 meshlet 段）。
	 */
	bool meshletAssets = true;
	/**
	 * 簇路径**选路**档（configs/runtime.lua `meshlet.mode` 键，债-129 S2 O1-1.2 = 原
	 * `meshlet.overlay` + `meshlet.switch` 两布尔合并）。三档语义、逐档生效前置（overlay
	 * **不含** assets / switch **需** assets）、互斥如何随合并结构性消失 → `MeshletMode`
	 * 枚举注释；逐键申报 → `gate_lint_impl.cppm` 的 meshlet 段。
	 *
	 * 🔴 `mode = "overlay"` 的宿主是叠加段自己，**不是** `meshlet.assets`（原 `meshletOverlay`
	 * 注释的债-105 本体）：叠加条目的**烘焙**条件是 `wireMeshletBindings` 的 `slots`（=
	 * `assets`），而这些条目同时是 `inplaceSwitch` 原位取代的宿主（`makeOpaqueCall` 读
	 * `asset.meshletPipelineIndex`）⟹ 把烘焙挂到 overlay 档门下会让取代**静默失去宿主**
	 * （见 `bakeMeshletEntries` 的钉死注释）。本档只决定**采不采叠加 draw**。
	 * ⚠ 唯一例外是 `off` 档：P4 起 off = 两个消费者（overlay 采集 / switch 取代）都**不**在，
	 * 叠加/取代条目整段不烘（启动期实测省 1.12 s）；`overlay` / `switch` 两档照烘，不许
	 * 只按 overlay 裁。
	 * ⚠ `mode = "overlay"` 而 `assets = false` 时确实没有条目可采（零 draw）——装配层
	 * `wireMeshletOverlayActivation` 按「有没有条目可采」的**事实**出声，不静默空开关；
	 * 该组合**合法**（overlay 的生效前置不含 assets），gate_lint 不判它死值。
	 *
	 * 🔴 `mode != "overlay"` ⟹ `meshlet.instrument` 这枚**条目级 SPV 变体位**一律取 base
	 * （它烘进的是取代档也要用的那批条目，让叠加仪器改条目 = 诊断渗进产品取代路；
	 * 偏离默认时由 gate_lint warn 出声，meshlet.instrument 规则——原装配层就近 warn
	 * `warnMeshletVariantInstruments` 判据是纯配置组合，已随债-106 迁入申报表并删除）。
	 */
	MeshletMode meshletMode = MeshletMode::off;
	/**
	 * 簇路径**阳性对照**的 mesh SPV 变体档（configs/runtime.lua `meshlet.instrument` 键，
	 * 债-129 S2 O1-1.1 = 原 `meshlet.debug` + `meshlet.tint` 两布尔合并，`aa` 三态先例复刻）。
	 *
	 * 三档语义与逐档判据 → `MeshletInstrument` 枚举注释（`offset` = ★1-a1ii-α 判据 3 的
	 * DEBUG_OFFSET 阳性对照；`tint` = ★0.5-b2 双臂的 TINT 阳性对照）。门 = 选 SPV 变体
	 * 不是运行时 flag 分支（2026-10-02 slang fp 重排教训，同 IZB/PCSS/EVSSM 纪律）。
	 * 默认 `none`；assets 关时无意义（条目根本不建）。
	 * 🔴 **`mode != "overlay"` 时本键被强制归 base**（债-105）——变体烘进的是原位取代共用的那批
	 * 条目，让叠加仪器改条目 = 把「clip.z 拉向相机」的几何错位带进产品路。偏离默认时由
	 * gate_lint warn 出声（meshlet.instrument 规则）。
	 * 🔴 原两布尔的「同真 ⟹ tint 优先」让位规则随合并**结构性消失**——该非法态写不出来。
	 */
	MeshletInstrument meshletInstrument = MeshletInstrument::none;
	/**
	 * 簇路径叠加的**共面双臂**深度比较档（configs/runtime.lua `meshlet.coplanar` 键，★0.5-b2）。
	 *
	 * 叠加那批 draw 与旧路径几何**共面**，而 pass 的动态深度比较是 `eLess`（`shader.cppm`
	 * `RenderState::depthCompareOp` 默认值）⟹ 共面 ⟹ 深度测试全拒 ⟹ 一个像素都不写。
	 * 于是 α/α″ 的位比判据证明的是「旧路径没被碰坏」，**不是**「簇路径画得对」
	 * （`docs/mdi_plan.md` §14.1 两条变异钉死）。本键把叠加 draw 的深度比较换成
	 * `eEqual` / `eNotEqual`（**动态状态**，`depthCompareOp` 在本引擎是 per-draw 可改的，
	 * 不用新建管线），把屏幕切成两类且都要求逐位不变：
	 *  · `equal`：共面像素写回 ⟹ 与门关逐位同 = 属性/材质绑定/切线手性全对（盲区 = 不共面像素）
	 *  · `ne`：存在「簇覆盖但深度 ≠ 旧深度」即写 ⟹ 与门关逐位同 = 位置逐位同 + 覆盖集同
	 *    （盲区 = 簇没覆盖的像素，由已有的 `meshlet.instrument = "offset"` 覆盖臂补，M = 34.267%）
	 *
	 * 🔴 `off`（默认）= **一条 setDepthCompareOp 都不发** ⟹ 门关与 off 档的动态状态序列
	 * 逐 bit 不变（A1 判据的构造性保证）。未知值 = 启动 fail-fast（`aa` 三态键同纪律：
	 * 静默回落会让「四臂哈希全同」的主判据整批假绿）。仅 `meshletAssets` 为真时有意义。
	 * 🔴 **债-105 起还要 `meshlet.mode = "overlay"` 才有消费者**：叠加段不开 = 双臂没有任何 draw 可作用，
	 * 这种孤立组合由 gate_lint 启动期申报（meshlet.coplanar 规则，债-106；生效档 INFO 在
	 * `wireMeshletOverlayDepthCompare` 照打 = 「setter 真的设了」的生效证据，同因不同层——
	 * 不点出来会被读成「双臂还在跑」）。
	 */
	MeshletCoplanarMode meshletCoplanar = MeshletCoplanarMode::off;

	/**
	 * ★1-a2-i 逐簇视锥剔除（`runtime.lua meshlet.cull`，默认关）。
	 *
	 * 开 = 每帧一次 compute 逐 L0 簇做保守视锥测试，mesh shader 对不可见簇
	 * `SetMeshOutputCounts(0,0)` 早退。判据与定价 → `docs/mdi_plan.md` §17。
	 *
	 * 🔴 依赖 `assets && mode = "switch"`：本键只作用于**已被簇路径接管**的那批 draw（旧 mesh
	 * 管线读不到标志数组）。单独开 = 无消费者，装配层 warn 出声（静默空开关是本项目反复踩的
	 * 形态）。与取代档（`MeshletMode::inplaceSwitch`）同款限制：只在
	 * `diagnostics.cull_replay == "cpu"` 生效。
	 */
	bool meshletCull = false;

	/**
	 * ★18-B1 阴影段簇路径的 **uniform 选级 D**（`runtime.lua meshlet.shadow_lod`）。
	 * 🔴 **★18-C 起默认 `5`**（2026-10-12 用户拍板「默认开 D=5」；数据推荐档 = 5.10% L0 三角，§18.2）。
	 *
	 * 三态语义（§18.7 已定案，别再改形态）：
	 *  · `-1` = 本档关：装配层一条阴影条目都不建、一行日志都不打，阴影全部走既有
	 *    `shadowPipelineIndex` 旧管线 ⟹ 逐位不变。🔴 **门关现在要显式给**（出厂不再是 -1；
	 *    N10 起还要连 `shadow_proxy = false` 一起给，第三脚的理由 → runtime.lua 同处注释）。
	 *  · `0` = 🔴 **阳性对照 L0 臂**（§18.6 判据 2）：同一新管线画每 prim 的 L0 前缀，先证明
	 *    「管线画的是对的几何」，再谈 level D。实测与门关**逐位相同**（depth-only 每纹素深度
	 *    = 覆盖它的图元之 min，与图元序无关）⟹ 这条同时是寻址正确性的证明。
	 *  · `N ≥ 1` = uniform 选级 D=N：每 prim 画 `min(D, 本 prim 最深级)` 那一段连续子区间
	 *    （§18.3：每 object 的第 D 级是单一连续区间；§18.4：uniform 整级不受 §7.4 那条
	 *    「group 粒度自适应选级」负知识影响，不读 error、不比阈值）。
	 *
	 * 与 `meshletAssets` 的关系：本键是**独立档**（阴影段的杠杆与主 pass 的取代档正交），但
	 * 簇四段 buffer 的描述符槽由 `meshlet.assets` 的 wireMeshletBindings 提供 ⟹ 生效需要
	 * `assets = true` 且本键 ≥ 0。🔴 两键**同时**给默认（`assets = true` + `shadow_lod = 7`，N10 起 + `shadow_proxy = true`）
	 * 正是为了不把本键放进「开了但不生效」的形态；只给本键不给 assets 时由 gate_lint 启动期
	 * 申报（meshlet.shadow_lod 规则，债-106 迁自 ★18-C 的就近 WARNING `warnIfShadowLodOrphaned`）。
	 * 画质/成本对照表（D → diff 像素）→ §18.9 末。
	 * 🔴 类型必须是整数（走 readStrictIntKey，写成字符串/浮点 = 启动失败点名键，理由 →
	 * readStrictBoolKey 注释那条实测纪律）。负数除 -1 以外的值不当非法（本键只把 `< 0` 当
	 * 「关」这一件事读），但装配层不会为它们建条目以外的任何行为。
	 * ⚠ ★18-B2 起 c1..c3 用它、**c0 另有 `meshletShadowLodNear`**（出厂 = 6，见下；显式 -1 才是
	 * 继承本键 ⟹ 同档）；本键 `< 0` 关掉的是**整条**簇路径（含近级那条腿），近级键在这道门外
	 * 没有消费者。
	 */
	int32_t meshletShadowLod = 7;
	/**
	 * ★18-B2 阴影段簇路径的**近级（级联 c0）选级 D**（`runtime.lua meshlet.shadow_lod_near`）。
	 * 🔴 **默认 `6` = 出厂档**（2026-11-20 用户拍板）。理由不是调参偏好：c0 用 D=7 时，阴影投射体
	 * 与它要落到的真实面（路缘石立面 / 排水沟沿）不再是同一个面，高差在近级纹素上远大于一个纹素
	 * ⟹ 街面机位沿路缘出现成片假自遮挡梳齿（shadow acne）。
	 * **实测**（街面机位，`v_none` 无阴影地板为参照）：假条纹能量 D=7 记 100% → **D=6 降到 9.5%**、
	 * D=5 7.2% / D=3 3.5% / D=0 0%（真值地板）；c0 `gpu:shadow` 增量 **+0.009 / +0.031 / +0.191 /
	 * +1.234 ms**（6 / 5 / 3 / 0，同臂漂移 ≤0.013）⟹ 6 的代价实测不出（落在远级排序偏置内）。
	 * 出厂机位：c0 +0.002 ms、frame +0.008 ms（全在漂移内）；画面移动 **369 px / 0.040%**
	 * （357 变暗 = 补上的接触阴影），锚随之换代（`d4e53613…` → `649ede97…`）。
	 *
	 * 三态语义（与 `meshletShadowLod` 同形，只是**只作用于 c0**）：
	 *  · `-1` = 继承 `meshletShadowLod`（近/远同值 = 本键引入前的旧形态；回退用）。
	 *  · `0` = 近级 c0 用 L0 前缀（最细臂）。
	 *  · `N ≥ 1` = 近级 c0 用 D=N；远级 c1..c3 继续用 `meshletShadowLod`（出厂 6 / 7）。
	 *
	 * ## 为什么只有近级需要更细的 D（实测，2026-11 街面机位）
	 * 阴影投射体走粗 LOD 时，它与「它要落到的那个真实面」（路缘石立面 / 排水沟沿）不再是同一个面：
	 * 两者的高差在近级纹素（最细）上远大于一个纹素 ⟹ 采样端判成「自己挡自己」，画面上是沿路缘
	 * 成片的大面积假自遮挡梳齿（shadow acne）。同一差值在远级纹素（粗 4~8 倍）上看不出来，所以
	 * 「把 D 调细」这件事只有近级需要。实测档位：`shadow_lod = 0/3/5/6` 干净，`7` 跳变 —— 不是
	 * 渐变，是 7 那一级把路缘那批 prim 推进了「只剩一个粗簇」的状态。
	 *
	 * 🔴 **整条阴影簇路径的门仍是 `meshletShadowLod < 0`**（本键在这道门外没有任何消费者）；
	 * 门开而本键 ≥ 0 时，装配层按有效近级 D 多扫一遍选级表（近/远同值时**只扫一遍**、两套字段
	 * 同值），逐 c0 的 draw 用近级区间。生效条件同 `meshletShadowLod`（还需 `meshletAssets`），
	 * 孤立组合由 gate_lint 申报（meshlet.shadow_lod_near 规则）。
	 * 🔴 类型必须是整数（走 `readStrictIntKey`，类型错 = 启动失败点名键）；`-1` 以外的负数按
	 * 「不是 ≥ 0」处理 = 等同继承（解析层不解释语义，同 `meshletShadowLod` 纪律）。
	 */
	int32_t meshletShadowLodNear = 6;
	/**
	 * ★18-B1 阴影段簇路径的**回落策略**（`runtime.lua meshlet.shadow_lod_fallback`，默认
	 * `"deepest"`）。仅在 `meshletShadowLod >= 0` 时有消费者。未知值 = 启动 fail-fast。
	 */
	MeshletLodFallbackMode meshletShadowLodFallback = MeshletLodFallbackMode::deepest;

	/**
	 * ★M-0（docs/mdi_plan.md §19.2 D2）阴影段**真 MDI** 档（`runtime.lua meshlet.mdi_shadow`，
	 * 默认关）。
	 *
	 * 开 = 阴影段 c1..c3 的簇路径 draw 由「逐候选一条 draw」换成「每级联一次
	 * `drawMeshTasksIndirectEXT`」（行表 = `mdi_rows.cppm` 的 24B 行数组）。
	 *
	 * 🔴 **消费者 = ★M-1b 已落地**（★M-0 当时的「本批零消费者」已过期）：行表 GPU 载体
	 * `MeshletShadowArgsService` + MDI 条目烘焙与回填 + 生效标记（`wireMeshletMdiShadowActivation`）
	 * + 采集侧（`renderListSystem` 经 ctx 读 `MeshletMdiShadowActivation`）。宿主成立条件 =
	 * `meshlet.assets` + `shadow_lod ≥ 0` + 选级表非零（`wireMeshletShadowArgs` 第①步；
	 * §19.6：生效条件**不含**本键自身 ⟹ 出厂默认也建载体但零条目零 ctx，图像逐位不变）。
	 * 键开而宿主不在的孤立组合由 gate_lint 启动期申报（meshlet.mdi_shadow 规则，债-106），
	 * 装配层 `wireMeshletMdiShadowActivation` 另按「载体在不在」的事实出声（同因不同层）。
	 *
	 * 形态与 `meshlet.mode = "switch"` 档 / `meshletCull` 同款：**门 = 选 SPV 变体 / 选管线条目**，不是运行时
	 * flag（§12/§13 的 2026-10-02 slang fp 重排教训）⟹ 门关用的还是今天那份 SPV 与那条条目，
	 * 一字节不动 = P5 硬护栏的构造性成立。本键落进 `meshlet` 块 ⟹ 已随债-106 整块挂号
	 * （gate_lint 的 meshlet 段），**不为它做特例**。
	 */
	bool meshletMdiShadow = false;

	/**
	 * 债-140 §26/§27 **直派模拟**三态（`runtime.lua meshlet.mdi_shadow_direct`，默认 `"auto"`）。
	 *
	 * gfx1151 的 MDI 间接命令 × mesh 真取数链崩溃（上游 issue 已投 **Mesa#16670**，2026-10-23；
	 * 判据 = docs/债140_跨驱动与上游取证.md §26 引擎内减法 + §27 引擎外复现 12/14）。本键把
	 * 阴影段每级联的派发从 `drawMeshTasksIndirectEXT` 换成等价的 `drawMeshTasksEXT(rowCount,1,1)`
	 * （行表/push/task 取数/可见性全保留；语义等价 = §26.2 截图 sha256 逐位相同 + §28 复跑）。
	 *
	 * 三态语义（解析函数 = `resolveMdiShadowDirectEmu`，测试 = tests/test_mdi_direct_emu）：
	 *  - `"auto"`（默认）= 仅命中受影响平台（`DeviceContext::isMdiMeshChainAffected`，
	 *    PCI 1002:1586 = 本机 Radeon 8060S）时启用——「专门为 gfx1151 开的 workaround」（用户
	 *    拍板 2026-10-23）；非受影响设备 = 关，出厂行为逐位不变。
	 *  - `"true"` = 无视设备强制启用（排查/对照用）。
	 *  - `"false"` = 无视设备强制关闭（回到今天的 MDI 形态）。
	 *
	 * 🔴 宿主 = `meshlet.mdi_shadow` 的宿主（行表载体在位）——本键只在 MDI 条目烘出来之后
	 * 决定**派发指令选哪条**；mdi_shadow=false 时本键无消费者（gate_lint 申报）。
	 * 未知值 = 启动 fail-fast（同 shadow_lod_fallback 三态键纪律）。
	 */
	MdiShadowDirectEmu meshletMdiShadowDirect = MdiShadowDirectEmu::Auto;

	/**
	 * N10 P2 阴影代理**钉段表**档（`runtime.lua meshlet.shadow_proxy`，🔴 默认关）。
	 *
	 * 开 = 启动期把簇产物 v2 的 MustL0 段读成 per-objectSlot 的 `ShadowProxyTable`
	 * （`shadow_proxy_types.cppm`）+ emplace 进 registry ctx + 打 INFO 读数（条目数 /
	 * Σ 被钉簇数 / texel 门在 8 档 × 4 级联下的活跃条目数表）。
	 * 门关 = **连表都不建**（一行日志都不打），与 `wireMeshletBindings` 首行早退同构。
	 *
	 * 🔴 **本批（P2）零消费者**：表建好放进 ctx，但没有任何 draw 由它发出——接消费点是 P3
	 * （整条线第一次变画面的一批）。所以「门开态截图 == 出厂锚」就是 P2 没接画面的自证，
	 * 而**不是**「这键没用」：它与 `meshlet.shadow_lod` 的关系正相反，后者一开就改画面。
	 * 生效前置 = `meshlet.assets = true`（MustL0 段住在簇产物里，产物没读 ⟹ 段不存在），
	 * 孤立组合由 gate_lint 启动期申报（meshlet.shadow_proxy 规则）。
	 *
	 * 与 `meshlet.shadow_lod` 的关系（P3 起）：draw 层面二者正交（D 决定其余簇画到哪一级，钉段
	 * 恒画 L0），但**宿主**是阴影簇路径 ⟹ 生效前置含 `shadow_lod ≥ 0`（gate_lint 申报）；画质
	 * 层面二者互补——D 越粗丢的细附属投影越多，钉段把"只有级 0 还留着"的那批兜住，故出厂默认
	 * 成对给（7 + true，2026-10-20 用户拍板，依据 → `shadow_proxy_plan.md` 数 8）。
	 */
	bool meshletShadowProxy = true;

	/**
	 * 相对坐标原点 rebase 门（configs/runtime.lua `coordinate.rebase`，**默认 true = 门开**）。
	 *
	 * 门开（默认，2026-10-26 翻）= 每帧把相机位置 snap 到「本帧级联纹素粒度」
	 * （`rebaseOriginGranularity`，债-85 ②：粒度取最粗消费者纹素尺度，不是相机精度）。
	 * 翻默认的依据 = `docs/相对坐标地基_plan.md` §3 批 5 的两条图像判据都已转绿：出厂点
	 * 「不坏」（`shadow-edge-rebase` 的 no-harm）+ 远点「变好」（benefit，界未动自己转绿）
	 * 与时间稳定性（`shadow-swim-flat` 四格里远点·门关比门开差 31.8 倍）。
	 *
	 * 门关（显式 `--set coordinate.rebase=false` 到达）⟹ projectionSystem 把渲染原点
	 * （registry ctx `RenderOrigin`）钉为 dvec3(0) ⟹ toRelative 的减法恒等。
	 * 🔴 **门关态仍然是可达的、且是阴影归因用的对照态**：批 5 那台四格仪器
	 * （`just imgqa shadow-edge-rebase` / `shadow-swim-flat` / `material-swim`）的每一臂都
	 * **自己显式写这枚键**（`overrideCoordinateRebase`），不读默认值；做阴影图像归因时按
	 * `--set coordinate.rebase=false` 加回门关态，别拿「默认」当门关。
	 * 🔴 粒度算不出来（NaN）时 projectionSystem 抛 std::runtime_error 点名本键、进程退出——
	 * 这里刻意不做「true 静默按 false 跑」：配置开了却没生效正是本项目反复登记的假绿形态。
	 * 消费链：loadRuntimeConfig → main 启动期 emplace `RenderOrigin`（只搬门）→
	 * projectionSystem 每帧写 position → taaSystem / renderListSystem 消费（原点作为**参数**
	 * 传入，不是全局单例 → scene_context 的 RenderOrigin 注释）。
	 */
	bool coordinateRebase = true;

	/**
	 * RTGI（光线查询路线的全局光）总门（configs/runtime.lua `rtgi = { enabled = … }`，**默认
	 * false = 门关**）。**设备创建期**量——它决定逻辑 device 启不启用那三条 RT 扩展、链不链
	 * 那两个特性结构，改它要走重启（RuntimeConfig 只在启动期 load 一次）。
	 *
	 * 🔴 为什么必须是创建期门而不是运行期 if：运行期分支挡不住着色器与驱动对源码差异的重排，
	 * 而「启用了扩展但没用」本身就改变了设备形态。门关 = 一个 RT 扩展都不启用、一个 RT 特性
	 * 结构都不链接， ⟹ 出厂设备形态与「RT 代码不存在」逐位相同（`docs/rtgi_plan.md` §8 的
	 * 硬性要求，与 `ssrEnabled`「图里根本没有那个 pass」是同一种结构性旁路）。
	 *
	 * 门开 ≠ 一定生效：还要设备能力齐备（accelerationStructure + rayQuery +
	 * deferredHostOperations 三项）。🔴 **2026-11-01 转正裁决：缺任一项 = 启动期硬失败**
	 *（`vkdevice` 的 `precheckDevice` 抛异常并点名缺哪条），**不再静默回落到"与门关相同的
	 * 设备形态"**——本仓不承诺无 RT 设备（用户拍板）；静默回落会让同一份配置在不同机器上
	 * 出两种画面，而"GI 开了没效果"在冒烟里看不出来。判定条件唯一住在 `features.cppm` 的
	 * `rtgiSupported`，本字段只是它的第一个入参。
	 *
	 * 消费链：loadRuntimeConfig → main 构造 `DeviceContext` 时传第三参 → rtgiOn 决策 →
	 * getDeviceExtensions（启用）与 createDevice（链接）两处同源消费；运行期再由
	 * `RtgiBake` 烘焙 + `rtgi.slang` 消费（不透明段与透明段同一份）。
	 * 🔴 **成员默认仍是 false，出厂交付场景在 `configs/runtime.lua` 显式写 true**：
	 * 本字段是「配置里没有这个键」时的回落值，而 QA 靶目录（`qa/configs/` 下的各 profile）大多不写这个键
	 * ——把它们一并翻开会改掉那些判据的画面（它们的阈值与锚是按 GI 关标定的），那是另一件事。
	 * 要「整机默认开」请显式在对应配置里写，不要改这个成员。
	 */
	bool rtgiEnabled = false;

	/**
	 * RTGI **离线参考路径追踪（GT）**的设备侧门（configs/runtime.lua `rtgi.reference`，
	 * RTGI GT 刀 6-A，默认 false）。开 = 额外启用 `VK_KHR_ray_tracing_pipeline` 扩展 +
	 * `rayTracingPipeline` 特性，允许创建 ray tracing pipeline（GT 的独立派发路径）。
	 *
	 * 🔴 **为什么独立成一枚门、不并进 `rtgi.enabled`**（两条，第二条是可测的那条）：
	 * ① 需求方不同：`rtgi.enabled` 服务实时三形式（ray query，plan 拍板 ⑤ 已裁），本门只服务
	 *    一条永不进交付路径、没有帧时间预算的离线通路。
	 * ② 多启一个扩展会**改变驱动的内部布局选择**（本文件 `rtgiEnabled` 注释与本仓
	 *    `features.cppm` 头注释同一条理由）。独立成门 ⟹ GT 的设备形态变化只在显式要时发生。
	 *    ⚠ **2026-11-02 更正**：这里曾引用「`rtgi.enabled=true` 出图与门关逐位相同」当论据
	 *    （`docs/rtgi_gt_参考路径追踪.md` §5m）——那条事实**只在 GI 消费者接线之前成立**。
	 *    探针网格接进 `light.frag` / `transparent.frag` 之后，门开会改画面（交付机位实测
	 *    21.5 % 像素），论据只剩 ① 与设备形态本身，不再靠像素事实。
	 *
	 * 嵌套关系：本门**蕴含** `rtgiEnabled`——RT pipeline 规范上依赖 acceleration_structure，
	 * `rtgi.enabled=false` 时本门即使为 true 也不启用任何东西（判据第一入参就是 rtgiOn，
	 * 见 `features.cppm` 的 `rtPipelineSupported`；三态在启动日志 `Device rt_pipeline gate:` 一行）。
	 */
	bool rtgiReference = false;

	/**
	 * 🔴 **debug-only**：`rtgi.direct_gt`（默认 **false**）——开 = `light.frag` 的 GI 项不再采
	 * SH9 探针网格，改采 `/gt-direct` 产出的**屏幕空间逐像素直接辐照度**（binding 47 的 RGBA32F
	 * 纹理，帧边界由 `RtGtPixel` 的 out buffer 拷入）。2AFC「真 GT 渲染」的前置；出厂/判据
	 * profile 不写本键 = false。
	 *
	 * 与 `rtgi.enabled` 不同，本门是**每帧量**（搭 `SceneEnv` ctx → scene data `aoParams.y`，
	 * shader 运行时分支）——它不改设备形态也不改图形态，只切 light.frag 里 GI 项的采样源。
	 * 门开但纹理还没被 `/gt-direct` 更新 ⟹ GI 项 = 0/旧值（**刻意不做静默回落 SH9**：两臂
	 * 会混，2AFC 当场失效；时序责任在工具侧 = 先 /readback + /gt-direct 再截图）。
	 * 门关 = 出厂 bake 逐位不变（`just shot` 锚 `224096bd…` 钉住）。
	 */
	bool rtgiDirectGt = false;

	/**
	 * RTGI 探针网格烘焙的**网格参数**（configs/runtime.lua `rtgi.grid = { aabb_min/aabb_max/
	 * res/rays_per_probe }`，RTGI 批 2 刀 5，决定 F）。**没有自己的门**——烘焙与探针同档
	 * （`rtgiEnabled` 开才跑），这组键只给参数不给开关（再加一枚门 = "rtgi 开了但网格忘了开"
	 * 的第三种启动形态，验收口径只认两种）。
	 *
	 * 默认值（本行成员初始化 = **唯一真相源**，lua 侧不写 fallback）给一枚与 proc_scene
	 * 取景同量级的立方体：出厂 rtgi 门关 ⟹ 这些默认值到不了 GPU（"门关 = 零命令"由
	 * `rtgiEnabled` 的创建期门构造性保证，同 rtgiEnabled 注释）。
	 *
	 * 🔴 这组 AABB 是**场景配置里的绝对层事实**（债-164 起装配层用 `gridParamsFrom(runtime,
	 * rtOrigin)` 把它换成 RT 原点空间再喂烘焙；落盘的 probes/rays 会加回绝对层给闭式侧）。
	 * 必须**显式写在场景配置里**——闭式侧（`imgqa rtgi-grid`）解析同一份配置拿同一组数，
	 * **不许自动算包围盒**（第二个来源，场景一改就漂）。消费链：loadRuntimeConfig → main 的
	 * runRtgiGridBake → `RtgiBake::run(RtgiBakeInput.params)`；判据 =
	 * tests/test_rtgi_bake.cppm（格点阵纯函数）+ `just rtgi-grid`（闭式对拍）。
	 */
	std::array<double, 3> rtgiGridAabbMin = {-4.0, 0.5, -4.0};
	std::array<double, 3> rtgiGridAabbMax = {4.0, 4.5, 4.0};   ///< 须逐分量 > aabb_min（run 拒非法）
	std::array<uint32_t, 3> rtgiGridRes = {8, 4, 8};           ///< 每维格点数（含两端点，须 ≥ 2）
	uint32_t rtgiGridRaysPerProbe = 256;                       ///< 低档射线数 R（高档恒 = 4R，误差单调性判据）

	/**
	 * 🔴 **验证通道，不是渲染特性**（RTGI 批 2 刀 5b，owner 定向）：开 = 烘焙的**命中发射色**
	 * 无视资产、按 `instanceIndex % 3` 循环成纯红/绿/蓝。
	 *
	 * 存在理由 = 回答一个光看读数答不了的问题：出厂 bistro 的探针系数**三通道逐位相同**
	 * （实测 0/256 枚非灰），这既可能是「glb 资产没颜色」，也可能是「发射色通路坏了」。
	 * 两者在正常跑法下**长得一模一样**，只有注入已知颜色才能分开。实测注入后 241/256 枚非灰、
	 * 且逐探针通道直接对应它打中的实例颜色 ⟹ 通路是好的，无色是**资产事实**
	 * （bistro 132 枚材质无一写 `baseColorFactor`，全走 glTF 隐式默认白 → 债-169）。
	 *
	 * 默认 **false**：出厂态逐位不变（门关锚与三枚截图锚都不碰它），且它**不进任何判据的
	 * 求值路径**——浅臂照常判，注入态由汇总行显式标出，别把注入读数当交付读数。
	 */
	bool rtgiGridDebugEmitRgbCycle = false;

	/**
	 * RTGI **表面探针播种**门（configs/runtime.lua `rtgi.surface_probes`，RTGI 表面探针阶段 1，
	 * 默认 false = 门关）。开 = 启动期在 `buildSceneTlas` 之后多跑一条一次性 compute pass：
	 * 网格 AABB 内密格点（固定种子 LCG 抖动）各发一条 ray query，命中的表面点从**顶点**解几何
	 * 法向，CPU 侧哈希格去重后落 `rtgi_surface_probes.bin`（位置绝对空间 + 法向 + 实例下标）。
	 *
	 * 🔴 **阶段 1 只播种、零消费者**：不做半球烘焙、不接 `rtgi.slang` 消费路径、不改交付图。
	 * 与 `rtgi.reference`（GT 的 RT pipeline 设备门）**同族独立成门**——本门不改设备形态
	 * （只吃 ray query，`rtgi.enabled` 的三条扩展已够），但它是"多一条启动期 pass"的显式授权：
	 * 门关 = **连 `RtgiSurfaceProbe` 对象都不构造**（装配层持 `std::optional`，判门在
	 * `runRtgiSurfaceProbe` 内，`runRtGt` 先例）——零分配零 shader object 零 dispatch，
	 * 出厂锚 `224096bd…` 逐位不变由这条构造性保证。
	 *
	 * 嵌套关系：本门**蕴含** `rtgiEnabled`（要 TLAS + ray query 设备能力）；`rtgi.enabled=false`
	 * 时本键为 true 也不跑任何东西（判门第一入参就是 `rtgiEnabled()`）。
	 */
	bool rtgiSurfaceProbes = false;

	/**
	 * RTGI **表面探针消费**门（configs/runtime.lua `rtgi.surface_probes_consume`，表面探针
	 * 阶段 3，默认 false = 门关）。开 = `light.frag` / `transparent.frag` 的 GI 项改从
	 * 「表面探针 + 最近 K 查找」求值（`rtgi.slang` 表面分支，binding 48..51 + scene data
	 * `surfaceParams.x`），**体探针三线性路径原样保留**为回退项与消融对照。
	 *
	 * 🔴 **蕴含关系是启动期硬失败，不是静默回落**：本门为 true 而 `rtgi.surface_probes`
	 * 为 false（或 `rtgi.enabled` 为 false）⟹ 启动失败并点名两枚门（判定点 =
	 * `main:rtgi_boot::runRtgiSurfaceConsume`）。理由：回落 = 图看起来正常但 GI 来源不明，
	 * 正是本仓反复踩的假绿形态（对照 `rtgi.direct_gt` 的"刻意不回落"同一条裁决）。
	 * 同理本门还要求**体网格可消费**（回退目标在场；`RtgiGridTuning::consume` 为假 = 抛）——
	 * 表面 cells 含天空项，体网格关而表面开会让 IBL 漫反射与 GI 双计天空。
	 *
	 * 两枚门都关 ⟹ 与历史交付逐位相同（四枚截图锚 + 门开逐位锚判据）。每帧量（搭
	 * `RtgiGridTuning` ctx → scene data `surfaceParams`，shader 运行时分支）——不改设备形态
	 * 也不改图形态，只切 GI 项的采样源；改它走重启（表是启动期一次性装配）。
	 */
	bool rtgiSurfaceProbesConsume = false;

	/**
	 * RTGI **实时链 trace** 门（configs/runtime.lua `rtgi.realtime`，默认 false = 门关）。
	 * 开 = 图里多一条 `rtgi_trace` **计算 pass**（半分辨率、8 ray/pixel——该数字的真相源 =
	 * `rtgi_trace.comp.slang::kRaysPerPixel`，本声明与启动日志都是抄它的）写 `rtgi_signal`，
	 * 且 light / transparent 的 GI 项**改采它**（`rtgi.slang::rtgiIrradiance` 的实时分支，
	 * 门位 = scene data `aoParams.z`，π 的唯一乘处也在那一行）。
	 *
	 * ## 两刀的分工
	 *
	 *  - 第三刀（吞吐 spike）回答的是「一帧多少毫秒」：实测 **p50 0.594 ms**（640×360、59 帧、
	 *    硬件 ray query、bistro），§5 的预算门槛 ≤ 1.5 ms 压住了，才允许接消费者。
	 *  - 本刀（单帧消费）把那条输出接进 GI：门开 = 交付画面的间接漫反射来自实时 trace。
	 *    ⚠ 画质**本刀不判优**——1 spp + 半分辨率双线性比探针臂更噪是预期，判据是「通路对、
	 *    亮度量级对、与 GT 的空间相关为正」（`docs/rtgi_realtime_plan.md` §6 刀 3 原本写的
	 *    「偏差随帧数收敛曲线」要等时域那一刀才有意义）。
	 *    ✅ **现状（2026-11-06 噪声修复）——上面那句是刀 3 当时（1 spp）的口径，出厂态已不是它**：trace 抬到
	 *    **8 ray/pixel**（R2 序号按 `frameIndex*8 + r` 连号取、行内平均 ⟹ 估计量仍无偏）+ temporal 的 α 地板
	 *    0.05 → **0.03**（等效窗 ~33 帧）。静止机位连拍 16 帧（绝对帧 128–143）：相邻帧 mean |Δluma|
	 *    **0.064 LSB**（修复前 0.145）、逐像素时序 std p99 **1.28**（原 3.48）；空臂 `rtgi.realtime=false`
	 *    连拍 8 帧**逐位相同** ⟹ 帧间抖动全在实时链。全表 → `docs/还债实测数据.md` §3.10；本刀当时那条
	 *    「相邻亮度差 5.80 vs 4.58 LSB」的历史读数不在此重述（→ `git:8150d3b` 的 configs/runtime.lua）。
	 *
	 * ## 为什么门关必须"图里根本没有这个 pass"
	 *
	 * 与 SSR / TAA / 表面探针同一条纪律（结构性旁路，不是运行时分支）：门关 = 装饰器根本不调
	 * ⟹ 出厂图逐位不变（四枚截图锚的前提）。运行时 flag 挡不住 slang 的浮点重排，那条教训原文
	 * 在 `shaders/light.frag.slang` 的 IZB_CONSUME 注释。
	 * ⚠ 门关**不是零新分配**：binding 52 恒声明 ⟹ shader object 创建期恒要一枚 mapping（实测
	 * 删掉 = 启动期 `VUID-VkShaderCreateInfoEXT-flags-11292`），故门关领一枚 1×1
	 * `rtgi_diffuse_full_fallback`（`ensureRtgiDiffuseFullSlot` 的关档分支）。这是刻意接受的代价，
	 * 换取「shader 里只有一条 GI 读取路径、门位 0 一次都不读」而不是两份声明。
	 * ⚠ binding 52 的归属逐刀迁移：`rtgi_signal` →（时域刀）`rtgi_accum` →（去噪刀）
	 *   `rtgi_diffuse`（消费者读的是时域 + 空间滤波后的 L），本条代价**没有变大也没有换
	 *   性质**，只是那张 1×1 占位图换了名字。
	 * ⚠ 也别把它读成"VVL 会校验 fallback 指向哪"——实测门关下换成 0 号槽、越界槽号都逐位不变、
	 * 零 VVL。被强制的是 **mapping 存在**，不是**槽的内容**。
	 *
	 * ## 蕴含关系 = 启动期硬失败，不静默回落
	 *
	 * 本门**蕴含** `rtgi.enabled`（trace 追的是烘焙持有的那枚 TLAS，并复用它的颜色表 / 天空表
	 * 堆槽）。两枚判定点各自抛并点名缺什么：
	 *  - 图侧：`decorateRtgiTraceOrThrow`（门开但锚点/G-buffer 契约未过 = 拒启动）；
	 *  - 装配侧：`assembleBackEnd`（门开但 `RtgiBake::traceSlots()` 无值 = 抛，消息点名
	 *    「rtgi.enabled 没开 / 烘焙没跑 / 烘焙失败」三种来源）。
	 * 回落 = 图看起来正常而 GI 来源不明，正是本仓反复登记的假绿形态（对照
	 * `rtgiSurfaceProbesConsume` 那条同族裁决）。
	 *
	 * ⚠ **门开态不做逐位锚**：带时域历史的路径项目已有口径（`just regress` 的「带时域历史的档
	 * 不做位比」），本门虽无历史，但样本随 `frameIndex` 变 ⟹ 逐帧不同图。门开的验收 = 零 VVL
	 * error + 图非黑/非常量 + 与 GT 的相关为正 + **逐 pass GPU 毫秒读数**。§3.6 那句
	 * 「`just gates` 第五步若要纳入实时门是一次判据体系改动，需要单独拍板」本刀**仍未**做——
	 * 没翻任何默认，`rtgi-gate-on` 吃的仍是 `rtgi.realtime = false` 的出厂态。
	 */
	bool rtgiRealtime = false;

	/**
	 * 实时 RTGI 的**探针先验**（configs/runtime.lua `rtgi.history_fix`，默认 **true**）：
	 * 开 = `rtgi_history_fix` pass 对历史长度低的像素用世界空间探针场补初值；关 = 该 pass
	 * 逐字节拷贝（等价于没有先验，用于 A/B 量具 `imgqa rtgi-motion`）。
	 *
	 * 只在 `rtgi.realtime = true` 时有意义（链不在图里 = 本键无效，不额外报错）。默认开而不是
	 * 关：静态臂上约 6.6% 的 jitter 边缘像素 `len` 低、先验会在它们上面生效，但对 GT 的差
	 * 0.0006 LSB（1.9844 vs 1.9838，无可测影响）；真正起作用的是相机运动下的去遮挡像素
	 * （`imgqa rtgi-motion` A/B）。A/B 时用 `history_fix = false` 做对照臂。
	 */
	bool rtgiHistoryFix = true;

	/**
	 * 实时 RTGI 的**天空亮格显式采样**（configs/runtime.lua `rtgi.sky_nee`，默认 **false** = 门关）。
	 *
	 * ## 它治的是哪一个病（不是「再降一点噪声」）
	 *
	 * 实时 GI 的 L 是**重尾**量：同一个像素要么命中几何 L≈0.5、要么打到天空 L≈400（bistro 出厂 env
	 * 的天空表实测最大面均值 401.2 对全天空平均 0.78）。`rtgi_trace` 的 8 spp 压的是**平均**方差，
	 * 而那一格亮天空的样本仍然「这一帧恰好有几条射线朝天」才进来 ⟹ 时域 EMA 之后在大面积平墙上
	 * 留下**空间相干的低频**起伏，眼睛读成「随时间流动的波纹」而不是颗粒。判据读数 = 用户窄街机位
	 * 静止连拍 16 帧的 32×32 块均值时序 std max（低频带），出厂实时臂 1.2981 LSB。
	 *
	 * 本门的做法 = 把天空表切成 A/B：A = 启动期通量最大的那一格（约占四成天空通量、约 0.3% 立体角），
	 * 从 trace 的余弦采样里**拿掉**（trace 改绑 B-only 天空表），改由图内一条 `rtgi_skynee` pass 发
	 * **一根确定性阴影射线**补回。那一格的逐帧方差因此恒为 0，而两边相加对任意 A 的选择都无偏
	 * （判据 = `tests/test_rtgi_sky_nee.cppm`）。
	 *
	 * ## 为什么默认关
	 * 它是一条**新 pass + 一张新半分辨率附件 + 一根射线/像素**，换的是一个具体病症。门开态的验收
	 * = 上面那条低频判据过线（≤ 0.5 LSB）+ 全帧均值与对照臂差在噪声内（能量不偏）+ 无新拖影，
	 * 三条全过才谈翻默认。门关 = 装饰器根本不插这条 pass、不落这张附件、trace 仍绑原天空表
	 * （结构性旁路，出厂四枚锚逐位不变的前提，不是"建了但旁路"）。
	 *
	 * ## 蕴含与互斥 = 启动期硬失败，不静默回落
	 *  - **蕴含** `rtgi.realtime`：本 pass 是**插进**实时链的（trace 之后、temporal 之前），实时链整条
	 *    不在图里时它没有任何上下游可接。
	 *  - 与 `rtgi.gi_source = "ddgi"` **互斥**：DDGI 是另一条 GI 来源（世界空间探针），它与本链都往
	 *    light/transparent 挂 GI 输入边。两个来源同时消费 = 交付画面的间接漫反射到底来自哪条链没有
	 *    任何地方说过，而本门的全部判据都建立在「这一臂的 GI 来自屏幕空间实时链」上。
	 *  两条判点都在 `decorateRtgiTraceOrThrow`（图侧唯一同时拿着这几枚配置的地方），不满足 = 抛并
	 *  点名缺哪一枚 / 撞了哪一条。静默回落 = 图看起来正常而 GI 来源不明，正是本仓反复登记的假绿形态
	 *  （同 `rtgiRealtime` / `rtgiSurfaceProbesConsume` / `rtgiDynamicTlas` 三条同族裁决）。
	 *
	 * ## ⚠ 门开但**天空没有集中亮源**时它自己会退场（且必须出声）
	 * 启动期扫天空表算集中度（`fluxFraction ≥ 0.10`），均匀阴天时判「不值得单开一根射线」：trace 绑
	 * 回**原**天空表、`rtgi_skynee` 的 push `sunEnabled = 0`（退化成 signal 的逐字节拷贝，能量与
	 * 门关逐位同）。这条**不是**回落开关——图在烘焙之前就编完了，编译期不可能知道这个结论，
	 * 所以「pass 在图里但什么都不加」是必然形态，代价是一条拷贝 pass。烘焙汇总日志会打实际判据。
	 *
	 * ## ⚠ 第 6 刀：`rtgi.restir = true` 时**本门不再决定划分**
	 *
	 * 天空亮格划分（B-only 表 + 那次启动期判据）现在由 `rtgiSkyNee || rtgiRestir` 点亮
	 * （判点 = `main_rtgi_boot.cppm` 的烘焙输入，安全不变式的证明写在那条注释里），因为
	 * ReSTIR 分支自己就是 A 格的另一个消费者（`restir_init` 绑 B-only + `restir_resolve` 补 A）。
	 * 本门此后**只**决定对照臂要不要插 `rtgi_skynee` 那条 pass 与那张 `rtgi_signal_nee` 附件
	 * （判点 `skyNee && !restir`）。上面「蕴含 realtime / 与 ddgi 互斥」两条判据不变；
	 * 出厂路径（`restir = false`）里 `rtgiSkyNee || false == rtgiSkyNee` ⟹ 逐字不变。
	 */
	bool rtgiSkyNee = false;

	/**
	 * RTGI **ReSTIR GI 第 1 段**门（configs/runtime.lua `rtgi.restir`，默认 **false** = 门关）。
	 *
	 * ## 开 = 换掉实时链的整条生产段，不换去噪尾
	 *
	 *   门关：`rtgi_trace` →（`rtgi_skynee`）→ `rtgi_temporal` → `rtgi_history_fix`
	 *   门开：`restir_init` → `restir_resolve`
	 *
	 * 两条臂都写既有的 `rtgi_fixed` / `rtgi_fixed2`，à-trous 三轮 + upsample + 消费者 binding 52
	 * **一个字不改** —— 这是本段读数能归因到「reservoir 数学」一件事上的前提。
	 *
	 * ## 第 1 段**只**做「初始 reservoir + final shading」
	 *
	 * 没有时间复用、没有空间复用、没有 final visibility、没有 MIS。目的单一：钉住规格 ReSTIR GI
	 * 的 reservoir 数学接进本链之后，输出的 L 与现有 `rtgi_trace` 的 L 是不是同一个量、
	 * 同一个单位、同一个能量。**波纹不在本段的判据里**（没有时域复用，噪声只会更高，那是预期的）。
	 * 单位契约与闭式解 L = L̂·mean(lum Lᵢ)/lum(L̂) 的推导 → `shaders/restir_gi.slang` 文件头。
	 *
	 * ## 两条准入判据（全在图侧 `decorateRtgiTraceOrThrow`，不满足 = 抛并点名，不静默回落）
	 *
	 *  ① 蕴含 `rtgi.realtime`（本臂是**替换**实时链生产段的，链不在图里就没有下游可接）；
	 *  ② 与 `rtgi.gi_source = "ddgi"` **互斥**（两条 GI 链都往 light/transparent 挂输入边）。
	 *
	 * ## 本臂**自带**天空亮格 NEE（第 6 刀；`rtgi.sky_nee` 对它无效，也不再与它互斥）
	 *
	 * 第 1 段曾把「与 `rtgi.sky_nee` 互斥」列为定义性限制，理由是那条 **pass** 在本臂既没有
	 * 输入也没有输出 —— 那条理由到今天仍然成立，成立的是那条 pass，不是那件**事**。第 5 刀把
	 * 这件事落到 `restir_resolve` 内部（划分契约 / π 契约 / 天空像素不补 / cosθ 判据逐字沿用
	 * 对照臂那份），第 6 刀让它**默认生效**：`restir = true` 就点亮天空亮格划分
	 * （判点 = `main_rtgi_boot.cppm` 的 `.skyNee = rtgiSkyNee || rtgiRestir`），
	 * `restir_init` 绑 B-only 表、`restir_resolve` 补回 A 格。
	 * 🔴 **本臂刻意不留"关掉 NEE"的旋钮**：那一格留在随机候选里的后果不是"噪一点"，而是
	 *   全帧能量**偏低 5.10%**（实测：朝它的那 32.2% 像素上平均少 21.6 LSB），而对照臂那侧
	 *   最亮的六个孤立闪点全部来自它 ⟹ 它是正确性项，不是可选的去噪档。给它留一个默认 true
	 *   的键 = 给"看起来已完工"留一条回头路（用户拿到 −5.10% 的画面时不会知道自己少了什么）。
	 * ⚠ `rtgi.sky_nee` 此后**只管** legacy 那条 `rtgi_skynee` pass（`restir = false` 那一侧）。
	 *
	 * 门关 = 装饰器既不落附件也不插 pass ⟹ 出厂锚**结构性**逐位不变（不是"落了但旁路"）。
	 */
	/// ⚠ 2026-11-19 交付默认 true（与 nrd_shape / nrd_split_tail / wet_spec_filter 一起转）；
	/// 本字段上方注释里的"门关/默认 false"是历史。legacy 回退见 `configs/runtime.lua` 的交付默认条。
	bool rtgiRestir = true;

	/**
	 * ReSTIR 初始候选数 K（configs/runtime.lua `rtgi.restir_candidates`，默认 **4**，合法域 1..8）。
	 *
	 * ## 为什么它是配置而不是编译期常量
	 *
	 * 第 2 段（temporal）的公平对照是「**K=8 无复用** vs **K=4 有复用**」。若 K 钉死在 shader 里，
	 * 那条基线就得改代码才能跑 ⟹ 它不是一条可复现的对照，只是一个曾经存在过的读数。
	 * 而 (★) 对任意 K 成立 ⟹ 调 K **不**改变无偏性，只改变方差与耗时，所以把它做成可调量
	 * 没有引入正确性风险。
	 *
	 * ## 合法域判点在**唯一消费点**，不在配置层
	 *
	 * 🔴 `1..8` 由 `RtgiRestirInit` 构造函数校验（非法 = 抛 = 拒启动并点名）。配置层一条 warn
	 * 都不发，理由逐字同 `runtime_config_impl.cppm` 里 SSR 调参那条「配置层校验管不住真正的
	 * 写入方（RPC / imgui 直调绕过它）= 给人'已经防住'的错觉」。
	 *
	 * ⚠ **上界 8 的来历**：与 `rtgi_trace::kRaysPerPixel` 同值 —— 那是当前实时链的采样率，
	 * 超过它就不再是"与对照臂同量级的采样"，第 2 段的对照会失去意义。它**不写进 shader**
	 * （抄进去就是第二个真相源），只住在本文件与消费点。
	 *
	 * ⚠ K 变成运行期值 ⟹ `restir_init` 的候选循环不再被 slang 展开，K=4 的毫秒数与它还是
	 *   编译期常量时**不可直接比较**（两条读数都必须在"同为动态循环"的前提下互相比）。
	 */
	uint32_t rtgiRestirCandidates = 4u;

	/**
	 * ReSTIR GI **第 3 段：同帧空间重采样**门（configs/runtime.lua `rtgi.restir_spatial`，
	 * 默认 **false** = 门关）。
	 *
	 * ## 为什么它必须独立成门，而不是跟着 `rtgi.restir` 一起开
	 *
	 * 用户实测：开 `rtgi.restir = true` 想跑第 2 段的 temporal，结果满屏**黄色大斑块**。
	 * 斑块不是 temporal 的，是第 3 段 spatial 的 —— 而它此前**没有自己的门**：`restir = true`
	 * 就无条件插 `restir_spatial`、无条件让 resolve 读它的四张图。开一个实验臂实际拿到的是
	 * **两条**臂，而现场没有任何地方说过这件事。
	 * ⟹ 门的粒度必须与"能被单独否证的那一刀"对齐（第 3 段的读数已经把它否证了：交付面
	 *   p99 47.3 LSB，比不加 spatial 的 6.39 差 7.4 倍 → `build/rgl/restir_gi/stage3/stage3.md`）。
	 *
	 * ## 门关时的形态（这才是本门存在的意义）
	 *
	 *  · 图里**不插** `restir_spatial` 那条 pass，且 spatial 的四张附件**不申报**
	 *    （申报了就是四张白分配的半分辨率 RGBA32F，外加图侧"无人使用"警告——实测出现过）；
	 *  · `restir_resolve` 的输入边与节点体描述符**同时**指回 temporal 的四张。
	 *    🔴 这两处是两条独立的路（图边管 barrier/布局，描述符管实际指向哪张图），本门把它们
	 *      绑到**同一个名单函数** `restirResolveImageNames(spatial)`，两处都吃它。
	 *      本仓实测过只改一边的现场：spatial 每帧照跑、VVL 零错、交付面与"根本没有 spatial"
	 *      逐位相同 —— 症状是"没有症状"，而图侧的输入边断言全绿（它判的是声明面）。
	 *
	 * ## 准入判据（图侧 `decorateRtgiTraceOrThrow`，不满足 = 抛并点名，不静默回落）
	 *
	 * 蕴含 `rtgi.restir`：本门只是把 temporal 的输出再合并一次同帧邻居。`restir` 关时实时链
	 * 生产段是 trace/temporal/history_fix 那四条，spatial 既没有输入（temporal 四张不在图里）
	 * 也没有输出读者（resolve 不在图里）。
	 */
	bool rtgiRestirSpatial = false;

	/**
	 * spatial 的**邻居样本数**（configs/runtime.lua `rtgi.restir_spatial_samples`，默认 **2**
	 * = 规格 §5.2 的邻居数档；合法域 **1..8**）。
	 *
	 * ## 默认值的出处（本键的默认值不是本仓定的）
	 *
	 * 规格（`docs/restir_spec.md`）§5.2 的空间复用组 = `numSamples = 2`（消费点 = 邻居数循环；
	 * 本仓 push 字段名 = `neighborCount`）。
	 * 机制与"为什么两轮循环必须对同一批邻居求值" → `shaders/restir_spatial.comp.slang` 文件头。
	 *
	 * ## 历史：本仓此前跑的是 8（固定 3×3 / 半径 1），不是规格档
	 *
	 * 旧口径 = 8 样本 + 半径 1 个半分辨率像素。邻居与本像素**几何上几乎同一个面**，
	 * 样本相关性远高于半径 32，所以那一档的方差收益是**下界**。2026-11-10 起默认对齐规格 §5.2。
	 * ⚠ **旧口径不能靠把本键写 8、下面那键写 1 配回来**（这句话我一开始写错过，改在这里）：
	 *   新表是**归一化**圆盘坐标（最大半径 0.999898），`int2(offset × 1.0)` 向零截断
	 *   ⟹ 8192 项**全部**截成 (0,0) ⟹ 八个"邻居"全是本像素自己，同一条 reservoir 被
	 *   `Combine` 八次（`M` 双计、有偏）。旧那张表是**整数** 3×3 直接乘半径，所以半径 1
	 *   在它身上有意义、在这张表上没有。实测（用户机位 64 帧，落盘
	 *   `/tmp/opencode/spatial_pattern/readings/`）：`8/1` 给 p99 **2.1156** / W8 **0.7267**，
	 *   与 `restir_spatial=false` 的 2.1145 / 0.7267 同档，而改前那版旧图案的台账锚是
	 *   p99 **30.3046** / W8 **2.9220** ⟹ 两者确实不是同一件事。
	 *   要跑旧口径只能把整数 3×3 表接回来（另一刀），不是调这两个键。
	 *
	 * ## 合法域判点在**唯一消费点**，不在配置层
	 *
	 * 🔴 `1..8` 由 `RtgiRestirSpatial` 构造函数校验（非法 = 抛 = 拒启动并点名）。配置层一条 warn
	 * 都不发，理由逐字同上面 `rtgiRestirCandidates` 那条（配置层拦不住 RPC/直调那条路）。
	 * 上界 8 的来历 = shader 里那个 `cached` 位掩码只有 8 位（**不是**"8 是个合理的样本数"）。
	 */
	uint32_t rtgiRestirSpatialSamples = 2u;

	/**
	 * spatial 的**邻居半径**，单位 = **半分辨率像素**（configs/runtime.lua
	 * `rtgi.restir_spatial_radius`，默认 **32.0** = 规格 §5.2 的半径档；合法域 > 0）。
	 *
	 * 出处同上一键（规格 §5.2 空间复用组里的 `samplingRadius = 32`；本仓 push 字段名 =
	 * `neighborRadius`）。
	 *
	 * ⚠ **32 不是"最远 32 像素"，而是最远 31 像素**：邻居偏移表存的是**归一化**单位圆盘
	 * 坐标（实测最大半径 0.999898，规格 §2.7），消费端 `int2(offset × radius)` **向零截断**
	 * ⟹ 最大整数偏移 = `floor(0.999898 × 32) = 31`。差的那 1 像素来自截断，不是缩放。
	 * 生成器（序列、映射、项数）→ `rtgi_restir_offsets.cppm::makeRestirNeighborOffsets`。
	 *
	 * ## 合法域判点在**唯一消费点**
	 *
	 * `> 0` 由 `RtgiRestirSpatial` 构造函数校验（半径 0 = 每个邻居都落回本像素自己 ⟹ 同一条
	 * reservoir 被 `Combine` 多次 ⟹ `M` 双计、**有偏且不报错**，所以必须拒而不是钳）。
	 * 配置层不校验、不 fail-fast（逐字同 `rtgiRestirHistory`）。
	 */
	float rtgiRestirSpatialRadius = 32.0f;

	/**
	 * ReSTIR **时域窗长**（configs/runtime.lua `rtgi.restir_history`，默认 **4** = 规格 §5.2 的时域窗长档；合法域 **0..20**）。
	 *
	 * ## 它是什么
	 *
	 * `restir_temporal` 合并历史时的 M 上限（规格 §5.2 的 `maxHistoryLength`）。它决定
	 * "历史在输出里占多少权重"：`0` = 历史权重归零（temporal 退化成透传，即 **k4n** 臂），
	 * `8` = 规格 §5.2 的时域臂（新样本权重 K/(K+M) = 4/12 ≈ 33%）；`20` = 旧默认/长窗档。
	 *
	 * ## 为什么默认 8（规格 §5.2）而不是 0（k4n）
	 *
	 * 默认档回答的是「用户手动开 `rtgi.restir = true` 该拿到什么」，不是「哪一端能打过 EMA」。
	 * 2026-11-09 起默认对齐规格 §5.2 的 `maxHistoryLength=8`（此前是 20，理由见下面旧读数）。
	 * 旧机位实测（交付面，帧 128..143，同机位 EMA 相邻帧差 0.0228 作分母）：
	 *   · M=0（k4n）：p99 5.17 / 32×32 块 1.03 / 相邻帧 **0.6404 = EMA 的 28 倍** ⟹ 感官是
	 *     "满屏颗粒 + 高频闪烁"，而这是第一次开本门的人看到的第一眼；
	 *   · M=20（+ 天空 NEE）：p99 1.95 / 块 0.524 / 相邻帧 **0.1570 = EMA 的 7 倍**。
	 *   · M=8 介于两者之间：比 20 噪、比 0 稳；规格 §5.2 的默认就是它，先对齐再调。
	 * ⚠ 旧默认 20 是一次"体验修复"（让第一次开 `restir` 的人少看颗粒），不是规格档；上面
	 * 的旧读数只用于说明 0/8/20 的相对噪声。M=0 仍是运动对照臂（推拉瞬态 2.947 < EMA 4.163）
	 * ⟹ **跑运动对照请显式写 `restir_history = 0`**，别把默认档的读数当 k4n 的读数。
	 * 🔴 默认 8 **不是**"D 可用"的结论：它静态仍比 EMA 抖、运动比 EMA 差，先接完规格再谈。
	 *
	 * ## 单一来源：值只住配置，shader 里**没有**这个常量
	 *
	 * 🔴 `restir_temporal.comp.slang` 里那个 `static const uint kMaxHistoryLength = 20u` 已
	 * **删除**，算式改吃 `push.historyWindow`。留着它 = 两份真相（配置写 5、shader 里还是 20，
	 * 而"哪个生效"没有任何地方说过）。上界 20 的来历 = 那个常量此前的取值，也是扫描表里跑过
	 * 的最大档（超过它没有实测读数）。
	 *
	 * ## 合法域判点在**唯一消费点**
	 *
	 * `0..20` 由 `RtgiRestirTemporal` 构造函数校验（非法 = 抛 = 拒启动并点名），配置层不校验。
	 * 理由逐字同 `rtgiRestirCandidates` 那条：配置层拦不住 RPC/直调那条路，只校验一层 =
	 * 给人"已经防住"的错觉。
	 */
	uint32_t rtgiRestirHistory = 8u;

	// 键 `rtgi.boiling_filter` / `rtgi.boiling_filter_strength` 已删除（2026-11-13）。
	// 沸腾过滤是参考实现在画质问题之后补的工程机制，公开论文没有 ⟹ 整条机制下线（判决 =
	// scope cut，规格 §9 第 30 行）。如需再引入，走新的自研判据（先有"它治的是真问题"的画质
	// 读数 + 一条能红的判据），不要直接把这两个键加回来。

	/**
	 * RTGI **NRD 形状去噪尾**门（configs/runtime.lua `rtgi.nrd_shape`，默认 **false** = 门关）。
	 *
	 * ## 本门承载的是「形状」，**不是** NRD 库
	 *
	 * 🔴 仓内**没有** NRD SDK，本门不引入、也不打算"先接个壳"。它承载的是把 ReSTIR GI 的去噪尾
	 * 改成 **NRD 形状的输入/输出契约**这条实验线：`rtgi_nrd_pack` 在 à-trous 之前把 `rtgi_fixed`
	 * 抄成 `rtgi_nrd_radiance`，`rtgi_nrd_unpack` 在它之后把 `rtgi_diffuse` 抄成
	 * `rtgi_nrd_diffuse`。语义/通道/公式的单一来源 = `shaders/rtgi_nrd_shape.slang`（纯函数、
	 * 零绑定），它的文件头逐条写着「我们和 NRD v4.18 真实 ABI 还差哪些」（R10G10B10A2 法向打包、
	 * YCoCg radiance、`NRD_MaterialFactors` 的 demodulation、两个 descriptor space）。
	 * ⚠ pack 写进 `.w` 的 `0.5` 是**假 hitDist**（占位，见 `rtgi_nrd_pack.comp.slang` 文件头），
	 *   别据这张图说"hitDist 已支持"。
	 *
	 * ## 为什么先做两条恒等 pass（而不是直接接滤波器）
	 *
	 * 本线要回答的第一个问题不是"NRD 滤得好不好"，而是"**换图不换数值**这件事能不能被机器验"。
	 * 两条恒等 pass 让 à-trous/upsample 的输入切到新图之后，验收判据是
	 * **不接滤波时逐位不变**：数据契约（谁读哪张、单位是不是同一个入射 L、尺寸是不是同一档）
	 * 一旦接错，锚当场红，而不是留到"画面有点糊"那一层去归因。真滤波器是后面几刀的事，
	 * 而那一刀自己的判据是画质读数（对 GT / 对 EMA 臂），**不能复用**今天这条恒等锚。
	 *
	 * ## 蕴含关系（判点在图侧 `decorateRtgiTraceOrThrow`）
	 *
	 * 本门**蕴含** `rtgi.restir`：两条 pass 夹的是 ReSTIR 臂的去噪尾（pack 读的 `rtgi_fixed` 由
	 * `restir_resolve` 写），`restir` 关时生产段是 trace/temporal/history_fix，pack 的输入虽然
	 * 也在图里，但本线的读数口径（对 ReSTIR 交付面）整条不成立。判点与 `rtgiRestirSpatial` 同族
	 * = 图侧 `decorateRtgiTraceOrThrow`，不满足 = 启动期硬失败并点名，**不静默回落**。
	 * ⚠ 为什么判点不能只靠图侧的 `restir && nrdShape` 合取：合取会让"配了 nrd_shape 而 restir 关"
	 *   走成一次静默的什么都不发生（两条 pass 不插、两张附件不申报），而漏判的现场**不报错**——
	 *   正是本仓反复登记的那类假绿形态，所以当场拒。
	 *
	 * ## 门关 = 旧 à-trous 尾逐位不变
	 *
	 * 门关时装饰器既不落两张新附件也不插两条 pass，节点体也不注册（`assembleRtgiTrace` 里
	 * `nrdTail = rtgiRestir && rtgiNrdShape` 折一次，三处消费同一个局部量）⟹ 出厂四枚截图锚
	 * **结构性**逐位不变（不是"落了但旁路"，理由逐字同 `rtgiRestir` 那条末尾）。
	 */
	bool rtgiNrdShape = true;

	/**
	 * 降噪尾的 8 枚可热载调参（configs/runtime.lua `rtgi.denoise` 块；逐枚语义 → `RtgiDenoiseTuning`）。
	 *
	 * 九枚各自的语义/档位来历/合法域 → `RtgiDenoiseTuning` 声明处（本行不重述）。
	 * 🔴 **本块不受 `rtgi.nrd_shape` 门管辖**，这是刻意的：`sigma_luma` 走的是 à-trous 那条
	 * pass，而它**门关也在跑**（`appendRtgiDenoiseTail` 的 `else` 分支 = `appendRtgiAtrousOnly`）
	 * ⟹ 出厂档与三枚门关逐位锚**吃的就是这九枚的默认值**（门开着才生效的是那三枚帽子/γ，
	 * 它们在 `nrd_shape=false` 时不进图）。写"门关 = 本块无效"会读出一条假的安全感。
	 * ⚠ 正因如此，把本块任何一枚的默认值改掉 = **动锚**，不是"改一个实验档"。
	 */
	RtgiDenoiseTuning rtgiDenoise;

	/**
	 * 自研尾的**分通道档**门（configs/runtime.lua `rtgi.nrd_split_tail`，默认 **false** = 门关）。
	 *
	 * 开 = `restir_resolve` 把 `g_out`/`g_out2` 让给两路 **demod radiance**（`diffuseDemod` =
	 * `Λ·L`，不含 albedo；`specularDemod` = `S/F0`），二阶矩搬到第三张附件 `rtgi_fixed_variance`；
	 * 去噪尾的两路各自滤波，
	 * `rtgi_nrd_unpack` 出口按块左上材质**重建出射**（`docs/denoiser_replay_plan.md` §4 P2a）。
	 * 收益 = 滤波器里不再有 albedo 纹理（"纹理污染细节"那一列）。
	 *
	 * 🔴 **蕴含** `rtgi.restir` 与 `rtgi.nrd_shape`。判点 = `main_graph.cppm` 的
	 *   `requireNrdSplitTailRelations`（启动期 throw，不钳制：钳制 = 静默换档；跑在
	 *   `assembleBackEnd` **之前**，所以节点体那侧不必重复判），图侧另有同名合取兜形状
	 *   （`decorateRtgiTracePass` 的 `splitTailArm`，两边各折一次的纪律 → `rtgiFixedVarianceName`）。
	 * ⚠ **P2a 第 1 步（本刀）的实际射程**：只落"矩有独立落点"——附件 + resolve 的第三条输出边 +
	 *   `g_out3` 写点。两路 demod 的接线与 unpack 重建在第 2 步，所以**本刀门开档画面与门关
	 *   逐位相同**（多一张无人读的附件）。这条不是遗漏，是这一刀的验收项。
	 */
	bool rtgiNrdSplitTail = true;

	/**
	 * P4a 能力组门（configs/runtime.lua `rtgi.denoise.wet_spec_filter`，默认 **false** = 关）。
	 *
	 * 开 = spec 那一路三轮 à-trous 之后多一条 `rtgi_wet_spec_filter`（读 `rtgi_diffuse_spec` +
	 * pack 写的 `rtgi_wet_weight`，写 `rtgi_diffuse_spec_wet`），而 `rtgi_nrd_unpack` 的
	 * `g_specular` 改读后者。关 = 这两张附件、这条 pass、pack 那条输出边**全部不存在**
	 * （不申报而不是"申报了没人读"，逐字同 `rtgiNrdSplitTail` 那条纪律）。
	 *
	 * 🔴 **它不是 `RtgiDenoiseTuning` 的成员**，虽然键住在 `rtgi.denoise` 下面：那九枚全在
	 *   热重载白名单里（写侧收口整份拷进活值载体），而本门改的是**图形态**。热套它的两种落场
	 *   都是假绿（只写活值 = 配置说开了而图没变；真改图 = 越过"回调只碰 ctx 值字段"的契约），
	 *   所以本门与 `rtgi.nrd_split_tail` 同族 = **重启才生效**。解析/拒绝仍走同一条路
	 *   （`readRtgiDenoiseBlock`），那里也写了这条分工的理由。
	 * ⚠ **蕴含** `rtgi.nrd_split_tail`（权重乘的是 spec 那一路的滤波强度，而那条链只在分通道档
	 *   存在）。判点两处同源：装配前置 `main_graph.cppm::requireWetSpecFilterRelations`（拒启动
	 *   并点名），图侧 `decorateRtgiTracePass` 折的 `splitTailArm && 本位`（漏判的现场是插一条
	 *   读不到输入的 pass）。节点体侧同一个合取在 `main_gi.cppm` 折。
	 * 🔴 权重阈值（0.20 / 0.45）**不是配置键**（用户明确要求不再加旋钮）：它是 Bistro 资产的
	 *   标定，唯一声明处 = `rgl/shaders/rtgi_nrd_shape.slang::nrdWetSpecWeight`（那里写了
	 *   "换资产要重测"与预飞行的分布读数）。本门只回答"这条能力组挂不挂"。
	 * 设计 → `docs/denoiser_replay_plan.md` §5.5；预飞行读数 → 同文 §8.8。
	 */
	bool rtgiDenoiseWetSpecFilter = true;

	/**
	 * 湿面后置滤波的**抽头步长**（configs/runtime.lua `rtgi.denoise.wet_spec_step`，默认 **4**；
	 * 合法域 **≥ 1 的整数**，判点在解析期 `readRtgiDenoiseBlock`）。
	 *
	 * 单位 = 半分辨率像素 ⟹ 8 = 5×5 的最外抽头跨 16 个全分辨率像素（≈ Bistro 石块尺度）。
	 * 它与 à-trous 的逐轮 step（1/2/4，来自 `kRtgiAtrousStages` 那张表）**无关**：本 pass 只有一轮。
	 * 🔴 与上面那枚同样是**结构档**（不进 `RtgiDenoiseTuning`、不热载）：它只在能力组开时进 push，
	 *   单独换它不改图形态，但"半档"（能力组关着改步长）会让启动日志回声一个没人读的数 ——
	 *   与那九枚"每帧生效"的调参分开，热载语义才只有一条。
	 */
	uint32_t rtgiDenoiseWetSpecStep = 4u;

	/**
	 * P4b 火点抑制门（configs/runtime.lua `rtgi.denoise.wet_spec_firefly`，默认 **false** = 关）。
	 *
	 * 开 = `rtgi_wet_spec_filter` 那条 pass 里多做两件事（阈值全在 shader，本键只回答开不开）：
	 *   ① **全距离**把中心格换成它 5×5 邻域的 **luma 中值**（按 `中心 luma ÷ 邻域中值` 的比值
	 *      过渡，带 [4,8]；正常镜面高光只有 2–4 倍 ⟹ 不被判成火点）；
	 *   ② 近/中景那一步 5×5 **均值**改成**截尾均值**（丢 luma 最大/最小各 3 个）。
	 * 关 = 与 P4a **逐位**同（`rtgi_wet_weight.y` 一次都不读，两条分支一次都不进）。
	 *
	 * 实测动机（W4 臂，2026-11-19 → `/home/robin/program/p4/读数摘要.md`）：P4a 的距离门让远处
	 * 那颗湿面 spec 火点**完全没被碰**（全图最亮格 W 全分辨率 (566,168)，交付面 103.31，输入
	 * `rtgi_fixed2` = 31064.2），而近/中的 5×5 均值把它摊成邻域 >1 的晕（W near `#>1` 12→14）。
	 * ⟹ "再加点空间滤波"这条路已有读数，火点要的是**替换**它，不是平均它。
	 *
	 * 🔴 **蕴含** `rtgi.denoise.wet_spec_filter`（它是那条 pass 里的分支，没有 pass 就没有读者）。
	 *   判点 = `main_graph.cppm::requireWetSpecFilterRelations`（拒启动并点名两条键），与
	 *   `wet_spec_filter → nrd_split_tail` 同一条链、同一处。
	 * 🔴 与上面两枚同族 = **结构档**，不进 `RtgiDenoiseTuning`、不热载（理由逐字同
	 *   `rtgiDenoiseWetSpecStep` 那条：热套它 = 配置说开了而 shader 分支没变）。
	 * 🔴 阈值 `4.0 / 8.0` 与中值窗口 `5×5`、截尾 `3+3` **都不是配置键**（用户明确要求不再加
	 *   旋钮）：唯一声明处 = `rgl/shaders/rtgi_wet_spec_filter.comp.slang` 的 `kFireflyRatioLo`
	 *   / `kFireflyRatioHi` / `kWetWindowTaps`，那里写了"Bistro 标定、换资产要重测"。
	 */
	bool rtgiDenoiseWetSpecFirefly = false;

	/**
	 * ReSTIR DI 子系统的门（configs/runtime.lua `rtgi.di`，默认 **false** = 门关）。
	 *
	 * Stage 2 起它只控制**独立 DI 灯 buffer** 是否分配/每帧更新（容量
	 * `kDiLightMaxLights = 16`，覆盖 bistro 12 盏；前向 `kMaxLights = 8` 与 scene data 布局
	 * 一个字节都不改）。门关 = `Resources::ensureDiLightSlot` 根本不调 ⟹ **零分配、零槽、
	 * 零 descriptor 写**（构造性保证，同其余 rtgi 门关档）。
	 *
	 * 🔴 当前消费者 = deferred `light` pass 的 binding 57（2026-11-21）：门开且图里四条 DI
	 * pass 落图时，`light.frag` 直接加点光出射 radiance（方向光仍走 `shadeLights`，点光由
	 * `fillLightData(pointLightsViaDi=true)` 从前向数组移进 DI 数组）。它**不蕴含**
	 * `rtgi.restir` 或 `rtgi.nrd_*`。阶段计划与数据契约 → `docs/restir_di_plan.md`。
	 */
	bool rtgiDi = false;

	/**
	 * DI spatial 的 **pairwise MIS** 档（configs/runtime.lua `rtgi.di_pairwise`，默认
	 * **false** = Basic）。
	 *
	 * 🔴 规格 §4.3 的默认档 = Basic（两轮归一化）⟹ 默认 false
	 * 是**规格 §4.3 的默认 mode**，不是 scope cut。开 = spatial pass 走
	 * pairwise MIS 档（O(N) 的 MIS，过权记账住在累加器 `DiReservoirStream` 里）；
	 * 与 Basic 的 `pi/piSum` 是两种 mode，不会同时跑。**不蕴含/不改变** `rtgi.di`
	 * （它只选 mode，不控制 pass 在不在图里）。语义细节 → `docs/restir_di_plan.md` Stage 4c-3b。
	 */
	bool rtgiDiPairwise = false;

	/**
	 * RTGI **逐帧 refit TLAS** 门（configs/runtime.lua `rtgi.dynamic_tlas`，默认 **false** = 门关）。
	 * 开 = 每帧在帧首段（与逐簇剔除同相位、`rtgi_trace` 之前）对**同一枚 TLAS 句柄**重发一次
	 * 实例数组 + `vkCmdBuildAccelerationStructuresKHR`（`mode = eBuild`），于是场景里的
	 * `SceneSpin` / 任何写进 `Transform` 的动画都能被射线看到，而不只是被光栅看到。
	 *
	 * ## 这是拍板 ⑥ 的**一小步**，不是那笔账的结清
	 * 只还「实例矩阵逐帧跟住场景」那一格。**没还**「RT 原点随相机走」那一格——`rtOrigin` 本刀
	 * 全程不变（烘焙 / 网格 / 天空表都在那个空间，换原点要连它们一起 rebase）。
	 * 完整形态与剩余边界 → `RtAssembly::rtOrigin()` 注释与 `docs/rtgi批2_场景TLAS.md` §1.6。
	 *
	 * ## 为什么默认关
	 * 出厂 spin 关、运行期无实体增删 ⟹ 每帧 refit 的结果与启动那次**逐位相同**，纯属白付一次
	 * AS 重建。它是给"有动态源的场景"准备的，不是给出厂档的。门关 = `Renderer::tlasRefit`
	 * 恒 nullptr ⟹ 零命令零分配（四枚截图锚逐位不变的前提）。
	 *
	 * ## 蕴含关系 = 启动期硬失败，不静默回落
	 * 本门**蕴含** `rtgi.enabled`（要那枚 TLAS 存在）**且** `rtgi.realtime`（否则没有任何逐帧
	 * 射线消费者，refit 白做）。不满足 ⟹ `wireRtgiDynamicTlas` 抛并点名缺哪一枚门。
	 * 理由与本文件其余 rtgi 门同族：静默回落 = 图看起来正常而"动态到底生效没有"无从判断，
	 * 而本门的判据（TLAS/光栅对账的 WARN 从有到无）恰恰要求知道它跑没跑。
	 */
	bool rtgiDynamicTlas = false;

	/**
	 * **GI 来源选路**（configs/runtime.lua `rtgi.gi_source`，默认 `"sh9"` = 出厂态）。语义展开、
	 * 「为什么必须是 enum 而不是两布尔」、以及「为什么选路在装配期 ⟹ 改它要走重启」→
	 * `GiSource` 声明处。
	 *
	 * ## 🔴 成员默认刻意不动、只翻 configs/runtime.lua —— 与 `rtgi.enabled` / `aoMode` 同一条裁决
	 * `qa/configs/` 各靶目录不写本键，翻**成员**默认会把它们一并翻成 `ddgi`，而那些判据的画面与
	 * 阈值是按出厂 GI 路标定的。本刀更硬：M1-A **零消费者**，成员默认翻成 `ddgi` 只会造出
	 * 「配置说跑 DDGI、实际一帧都没变」的申报/生效分家——正是本键用 enum 要消灭的那个形态。
	 *
	 * ## 蕴含关系（M1-B 落地时补判点，本刀**不**判）
	 * `ddgi` 要探针网格资源在场，而资源由 DDGI 那组 compute pass 持有 ⟹ 与 `rtgi.enabled`
	 * 同族。判点必须在装配层（那里才看得见资源在场），配置层看不见设备——分工逐字照
	 * `aoMode` 的 `rtaoTlasSlotOrThrow` 先例。M1-A 不建这个判点：没有消费者可判，建了就是
	 * 一条恒真的检查。
	 */
	GiSource giSource = GiSource::sh9;

	/**
	 * **AO 通道选路**（configs/runtime.lua `ao.mode`，默认 `"ssao"` = 出厂态）。语义展开、
	 * 「为什么没有 off 档」、以及两档各自的 pass/条目/shader/施加点 → `AoMode` 声明处。
	 *
	 * ## 为什么 ssao 档是「逐位不变」而不是「等价」
	 * 选路发生在**装配期**（`assembleHdrAoChain` 按图事实挑 `addAoEntry` 还是 `addRtaoEntry`），
	 * 不在 shader 里写运行期 if：运行时 flag 挡不住 slang 对源码差异的浮点重排，那条教训原文在
	 * `shaders/light.frag.slang` 的 IZB_CONSUME 注释（2026-10-02 实测 105401 像素漂移）。
	 * ⟹ 默认档下 rtao 那份 SPV 连管线都不进 = 四枚截图锚的构造性保证。
	 *
	 * ## 蕴含关系 = 启动期硬失败，不静默回落
	 *
	 * `rtao` **蕴含** `rtgi.enabled`：射线追的是启动期烘焙持有的那枚 TLAS
	 * （`RtgiBake::traceSlots()`，与 `rtgi_trace` 同一枚，不另建第二份）。判点在装配层
	 * （`main:impl::rtaoTlasSlotOrThrow`），抛错点名「rtgi.enabled 没开 / 烘焙没跑 / 烘焙失败」
	 * 三种来源。回落 = 图看起来正常而「这块暗的到底是 SSAO 还是 RTAO」无从判断，正是本仓反复
	 * 登记的假绿形态（同 `rtgiRealtime` / `rtgiSurfaceProbesConsume` 两条同族裁决）。
	 * ⚠ 蕴含的是 `rtgi.enabled` 而**不是** `rtgi.realtime`：TLAS 由烘焙产出，实时 GI 链在不在
	 * 图里与本档无关（两条独立消费路径共用同一枚加速结构）。
	 *
	 * ## rtao 档不做逐位锚
	 * 与 `rtgiRealtime` 同口径：RTAO 的样本按像素哈希取低差异序列，**逐帧同图**（不吃帧号），
	 * 但它是「另一套 AO」，与四枚 ssao 档锚本就不同语义。rtao 档的验收 = 零 VVL error +
	 * 接触区更暗 + 平坦区可见度 ≈ 1 + **成片必须与 ssao 档不同**（AO 真的上屏的机器证据），
	 * 不新立感知指标。全文 → `shaders/rtao.frag.slang` 头注释。
	 */
	AoMode aoMode = AoMode::ssao;

	/** 「TAA 在不在图里」的唯一推导点（原 `scene.lua taa.enabled` 的消费者全部改走这里）。 */
	[[nodiscard]] constexpr bool aaWantsTaa() const {
		return aa == AaMode::taa;
	}
	/** 「FSR 要不要接」的唯一推导点（原 `fsr_upscaler` 的消费者全部改走这里）。 */
	[[nodiscard]] constexpr bool aaWantsFsr() const {
		return aa == AaMode::fsr;
	}
	/** 「α 影子叠加段采不采 draw」的唯一推导点（原 `meshletOverlay` 布尔；调用点不散写 `== MeshletMode::overlay`）。 */
	[[nodiscard]] constexpr bool modeIsOverlay() const {
		return meshletMode == MeshletMode::overlay;
	}
	/** 「β-1 原位取代档要不要切」的唯一推导点（原 `meshletSwitch` 布尔；配置串仍是 `"switch"`，同上先例）。 */
	[[nodiscard]] constexpr bool modeIsSwitch() const {
		return meshletMode == MeshletMode::inplaceSwitch;
	}
	/** 「叠加条目烘 DEBUG_OFFSET 变体」的唯一推导点（消费侧不散写 `== MeshletInstrument::offset`）。 */
	[[nodiscard]] constexpr bool instrumentIsOffset() const {
		return meshletInstrument == MeshletInstrument::offset;
	}
	/** 「叠加条目烘 TINT 变体」的唯一推导点（同上，`aaWantsTaa()` 先例）。 */
	[[nodiscard]] constexpr bool instrumentIsTint() const {
		return meshletInstrument == MeshletInstrument::tint;
	}
	int showAfter = -1;               // DIAG：隐藏窗启动、第 N 帧后显示（-1 = 立即显示）
	PresentModePref presentMode = PresentModePref::immediate;  // 窗口 present 模式（headless 忽略）
	// imgui 面板字体（Phase 10b 批 11b.1）：路径空 = 自动探测链（imgui_layer_impl
	// kUiFontCandidates，MiSans Light 首选）；字号 <=0 = 回落 18px。仅 imgui 门开时用。
	std::string uiFont;
	float uiFontSize = 18.0f;
};

/**
 * 解析器键轨迹（`DiagnosticsKeyTrace` 同形，债-11：docs/archive/gate_lint_plan.md §3-B 的
 * 未知键 lint + 覆盖率护栏回灌 runtime.lua）。键名书写与 Lua 路径一致，嵌套块字段用
 * `表名.字段`（如 `meshlet.shadow_lod`）；数组形字段（headless_size/win_size 的 [1][2]）
 * 无键名，只记表名一个键。本 loader 没有门回显行 ⟹ 判据表叫 KnownKeys 而非 EchoKeys：
 * 与 kGateEcho 同角色（未知键 lint 的判据表 + 覆盖率断言的输入），只是无回显输出。
 */
export struct RuntimeKeyTrace {
	std::vector<std::string> read;     ///< 解析器读过的键（解析器总是全量问一遍 = 与文件内容无关）
	std::vector<std::string> present;  ///< 文件里实际出现的键名：顶层 + 固定字段块下钻的 `块.子键[.孙键]`（债-129 第三刀；深度上限 2，刀 5 的 rtgi.grid 是第一个孙子级块；开放 map 只记表名）
};

/**
 * 键表的全部键名（与 `RuntimeKeyTrace::read` 同拼写）——单测据此做「读过的键集合 ==
 * 键表键集合」的双向覆盖率断言（解析器读了而表不列 = 表撒谎，表列了而解析器不读 =
 * 陈旧键）；表本体在实现单元（不把 fmt 拉进本模块接口）。
 * @return 键名列表（顺序 = 键表顺序）
 */
export std::vector<std::string> runtimeConfigKnownKeys();

/**
 * P4a/P4b 那三枚结构键 → 装配层搬运载体的**唯一取值点**（`main()` 只调这一个函数）。
 *
 * 为什么住在这里而不是在调用点摊开写：①「哪三枚字段喂给这个 gate」是**配置层**的知识，
 * 与 gate struct 同居一处才不会出现"gate 加了第四枚而装配点还在传三枚"；② 调用点是 `main()`，
 * 它的代码行数已经贴着函数上限（拆分的唯一正确理由是按职责搬走，不是把语句写短）。
 * 🔴 这里**不**判蕴含（`firefly` 需要 `filter`、`filter` 需要 `nrd_split_tail`）：那是启动前置
 *   `main_graph.cppm::requireWetSpecFilterRelations` 的活，两处都判 = 两处可以判得不一样。
 */
export inline RtgiWetSpecFilterGate wetSpecFilterGateOf(const RuntimeConfig& runtime) {
	return {.enabled = runtime.rtgiDenoiseWetSpecFilter,
		.step = runtime.rtgiDenoiseWetSpecStep,
		.firefly = runtime.rtgiDenoiseWetSpecFirefly};
}

/**
 * 从 Lua 加载运行配置。文件缺失 → 默认 + warn；脚本/类型错误 → unexpected。
 * 沙箱限制同 camera_config（禁用 dofile/loadfile/package/require）。
 * @param path 配置文件路径
 * @param trace 可选出参：键轨迹（覆盖率护栏与未知键 lint 的输入；传 nullptr = 不记录）
 * @return 解析好的 RuntimeConfig；失败返回 ConfigLoadFailed
 */
export [[nodiscard]] std::expected<RuntimeConfig, Error> loadRuntimeConfig(
	std::string_view path, RuntimeKeyTrace* trace = nullptr);

}  // namespace RGL
