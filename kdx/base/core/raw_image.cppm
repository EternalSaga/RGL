module;
export module raw_image;

import kdxstd;

// 原始像素回读的**容器契约**（引擎写、tools/imgqa 读的同一份格式）。
//
// ## 为什么单开一个 kdxbase 模块
//
// 这条通路要回答的是「这个像素的原始字节是多少」——AO 的离散台阶、G-buffer 法线的
// rg16 编码、position 的 float 世界坐标，都不允许经过 8-bit 转换再读回。旧落盘出口只有
// `writeCapturePng`（FrameCapture → RGBA8 → PNG），对数据格式已经是有损的。
//
// 本模块**纯 stdlib、零 Vulkan、零 FreeImage**：引擎侧（截图落盘模块）与工具侧（tools/imgqa）
// 必须 import 同一份编码/解析，否则就会重新长出第二份「头部偏移算术」——那正是本项目
// 反复踩的假绿来源（看起来两边都能读，实际一处偏移漂了只会静默读到错位字节）。
//
// ## 头布局（小端、宿主 ABI，固定 64 字节）
//
// ```
//  0  char[8] magic       = "KDXRAW01"
//  8  u32     width
// 12  u32     height
// 16  u32     bytesPerPixel
// 20  u32     formatTagLen          // < 24，且 formatTag[formatTagLen] == '\0'
// 24  char[24] formatTag            // 图里的格式字符串，如 "r8_unorm"
// 48  u64     payloadBytes          // == width*height*bytesPerPixel
// 56  u64     reserved = 0
// 64  payload（行紧凑、top-down，与 FrameCapture::pixels 同布局）
// ```
//
// 直接落磁盘 struct 的惯例与仓里既有 `.bin` 产物一致；解析侧逐字段校验，不信任磁盘内容。
//
// ## 唯一附件名单
//
// `kRawReadbackAttachments` 是引擎（requestRawAttachments）与工具（imgqa 读哪个 .bin）
// 的**唯一**附件名单。引擎侧有 static_assert 把它绑到 `kAoName` / `kGBufferAttachments`，
// 改名 = 编译不过，而不是留下两份会漂的字面量。
//
// 名单是「**三项固定 + 点名的 debug 附件追加在末尾**」：前三项永远按
// `kRawReadbackAttachments` 的顺序落盘，请求显式点名的 debug 附件（见
// `kRawReadbackOptionalAttachments`）追加在它后面。这样「前三项的下标与顺序」在任何配置、
// 任何请求下都是稳定判据，而多出来的项无需客户端猜——`manifest.attachments` 写的就是实际
// 捕获的那几项、同序。
//
// ## 为什么名单可以做成请求参数（2026-11-15 改口径，旧结论在此写明以免被当新发现重推）
//
// 这里原本写着「不做成请求参数，因为允许自定义名单 = 允许顺序失去确定含义」。那句话把两件事
// 混成了一件：**换掉**前三项的顺序（确实会打死判据）与**在末尾追加**（顺序契约分毫不动）。
// 现在只做后者：请求能点名的只有 `kRawReadbackOptionalAttachments` 里那几枚 debug 附件，
// 它们只会追加在末尾，`imgqa readback` 的 J1–J4（按「前三项固定」定位字节）因此一字不改仍成立。
// 为什么必须限制成白名单而不是"任意图内附件名"（`/shot` 的 `attachment` 就是任意的）：本层
// 对每种数据档要选一条**可视化 PNG 规则**（见 `capture_sink_impl.cppm` 的 raw 可视化档），
// 放任意名字进来 = 有人拿到一张按错误规则映射的图而图上没有任何东西说明这一点。
// 「能不能读到」仍然是运行期的图与门决定（点了名但图里没有 = 回读层 unresolved ⟹ 404，
// 与 `/shot` 同口径）；白名单管的是「本层认不认识这个名字的语义」，不是能力。

namespace Knodax {

/** 原始回读容器头字节数（固定 64）。 */
export inline constexpr uint32_t kRawImageHeaderBytes = 64;

/** 容器 magic（8 字节，无 NUL 终止——按 char[8] 逐字节比较）。 */
export inline constexpr std::string_view kRawImageMagic = "KDXRAW01";

/**
 * 同帧原始回读的**固定**附件名单（顺序 = 落盘顺序 = RPC 回包顺序 = manifest 顺序）。
 *
 * ao 是 SSAO 遮蔽量（r8_unorm），gbuffer_position / gbuffer_normal 是渲染相对空间的
 * 逐像素几何（position 需 + RenderOrigin.position 才是绝对坐标；manifest 落渲染原点，
 * 消费方自己加）。
 *
 * 🔴 **本数组的长度与顺序是判据**：消费方（imgqa / RPC 自检）按「前三项固定」定位字节。
 */
export inline constexpr std::array<std::string_view, 3> kRawReadbackAttachments{
	"ao", "gbuffer_position", "gbuffer_normal"};

/**
 * 交给 capture 层的**候选**名单 = 固定三项（debug 附件由请求的白名单在末尾追加）。
 *
 * 元素从 `kRawReadbackAttachments` 逐个取而**不是重抄字面量**：名单的唯一来源只能有一份，
 * 抄一遍就得到两份会各自漂的真相（本项目「单一来源不承重、访问路径必须消费那个来源」那条）。
 */
export inline constexpr std::array<std::string_view, 3> kRawReadbackCandidates{
	kRawReadbackAttachments[0], kRawReadbackAttachments[1], kRawReadbackAttachments[2]};

/**
 * `/readback` 的 **debug 附件白名单**（`attachments` 字段只收这里的名字；全部**追加在末尾**）。
 *
 * 为什么先收 RTGI 链的这几枚（P4 起末尾还多两枚 G-buffer 材质通道，见下面第九~十四枚）：
 * P0 要回答「去噪尾之前的原始信号是可辨认的稀疏噪声，还是已经扭曲
 * 的一团」（`docs/denoiser_completion_plan.md` §2），而那几枚半分辨率浮点面今天**没有任何读回
 * 出口**——`/shot` 的 PNG 路对 rgba16f 走 `convRgba16Half` 的 `clamp(0,1)`，稀疏噪点与"整片糊
 * 成中灰"在那张图上长得一样。
 *
 * 🔴 **`rtgi_hitdist`（读回通路批，2026-11-18）** = `restir_resolve` 交的**原始世界米制**
 * 命中距离（`.x` 存值、`.gba` = 0；`kRtgiSignalFormat` = `rgba16_sfloat`），**只在去噪尾存在时**
 * 申报（判点 = `render_graph_model.cppm::rtgiHitDistName(denoiseTail)`，与 resolve 的 push 位 `outHitDist`
 * 同一个函数）。加它的理由不是"顺手多一枚"：P1.5 之后 `radiance.w` 与 `rtgi_fixed2.a` 都是它的
 * **归一化结果**，而"饱和那一堆到底是天空候选还是真远命中""外部臂喂给厂商去噪器的那一格到底是不是
 * 米制的 100 倍"这两问**只有米制原件能答**（`git:docs/denoise_shape_plan.md` §6.1.0.22 的"口径洞"）。
 * 可视化映射 = 白名单成员身份 + `rawReadbackPngMapping` 的**数据观察档**（`capture_sink_impl.cppm
 * ::writeRawAttachmentPng` 按那两档分岔，唯一分岔点），读图口径：R 通道 = 米，G/B/A 恒 0；
 * log 拉伸的参数与裁顶底计数进 manifest 的 `pngViz`（与另七枚同一档，不新立映射）。
 *
 * 🔴 **白名单管的是语义，不是能力**（与 `/shot` 的 `attachment` 没有白名单**不矛盾**，那边
 * schema 里删静态白名单的理由仍然成立）：「这个名字的附件在不在编译图里」仍由运行期的图与门
 * 决定（点了名而图里没有 = 回读层 unresolved ⟹ 404）。本名单管的是**落盘侧认不认识这枚附件的
 * 数据语义**：白名单内的附件走一份**声明了尺度的 log 拉伸**可视化（`capture_sink_impl.cppm`
 * 的 raw 可视化档，参数与裁顶底计数写进 manifest），白名单外的名字落盘侧只能按"颜色/几何"猜
 * 一条映射，而猜出来的那张图上没有任何东西说明它是猜的。所以：加一枚 = 同时要说清它的映射。
 *
 * 🔴 **P4 驱动量预飞行那族（2026-11-18，`docs/denoiser_replay_plan.md` §5.5）**：
 * 定案是「`denoise_shape` 产生 5 个正交驱动量、由选择器映射成每像素策略参数」，而第一步要回答的
 * 问题很朴素 —— **现有契约量能不能把湿面从干面/金属/墙/植被里分出来**。留下了这四枚：
 *   · `gbuffer_metalrough`（全分辨率 `rgba8_unorm`）= `.r` metallic、`.g` roughness，**与
 *     `rtgi_denoise_pack` 读的是同一枚纹理的同一个通道**（口径同源，不是我另找的一条 roughness）；
 *   · `gbuffer_albedo`（全分辨率 `rgba8_srgb`）= 基色，`F0 = lerp(0.04, albedo, metallic)` 的
 *     被插值项；
 *   · `rtgi_denoise_guides0`（半分辨率 `rgba16_sfloat`）= `.y` roughness、**`.z` confidence**
 *     （P3 写进那格的纯几何置信度；本批判据里"门控有没有区分度"第一次能被直接量到）；
 *   · `rtgi_denoise_len`（半分辨率 `rgba16_sfloat`，`.r` = 慢历史帧数）= 帽子到底生效没有的正着
 *     读数，不必再从 lag/火点反推。
 * ⚠ spec 那一路的两枚（`rtgi_diffuse_spec` / `rtgi_denoise_len_spec`）随债-204（2026-11-22）一起
 *   删除：链已不在图里，点它们只会拿 404。存在性**不在本层判**：`gbuffer_*` 只有 deferred 图才有，
 *   点了名而图里没有 = 回读层 unresolved ⟹ 404 点名（要的行为）。
 *
 * 🔴 **第十五~十六枚（矩对失配读数批，2026-11-20，`docs/nrd_shape_math_review.md` F4/F3）**：
 * 要问的是一句纯数学 —— à-trous 的 `varC = max(0, m2C − m1C²)` 里，`m1C` 是**递归滤过的颜色**
 * （`rtgi_denoise_accum`，已在名单里），`m2C` 是**未滤二阶矩**（`rtgi_denoise_accum2`，此前没有任何读回
 * 出口）。审查给的数是"平坦面上 ~30% 像元 `var ≤ 0`"，而那句话在真实画面上到底成不成立，只有
 * 这两枚同帧的原件能答：`varA = accum2 − accum²` 的负值份额、分位数、以及它与"候选集方差"
 * （`rtgi_fixed_variance` = F3 注入项那一头的原件）之比。**没有 `accum2` 就根本没有 `varA`**；
 * `accum` 单独一枚只能问颜色，不能问矩对。
 * ⚠ 两枚都是**半分辨率** `kRtgiMomentFormat`（rgba32_sfloat，16 B/px），与 `rtgi_fixed2` 同档
 *   （天空 `L²≈1.6e5` 装不进 fp16 ⟹ 矩这一族全走 32f，见 `kRtgiDenoiseAccum2Name` 声明处）。
 * ⚠ 存在性**不在本层判**（同 P4 那六枚）：`rtgi_fixed_variance` 只在分通道档
 *   （`rtgi.denoise_split_tail`）申报，`rtgi_denoise_accum2` 只在去噪尾存在时申报；点了名而图里没有
 *   = 回读层 unresolved ⟹ 404 点名。
 *
 * 与 `kRawReadbackAttachments` 同理，这里是**字面量**而不是 `import render_graph` 拿
 * `kRtgi*Name`（本模块归 kdxbase，依赖只向下），改名漂移由 `frame_capture_impl.cppm` 里
 * `rawAttachmentNamesBound()` 的那组 `static_assert` 堵（那里还把每一枚声明的**格式**与
 * `rawBytesPerPixel` 的认识表对账 ⟹ "加了名字但容器不认这格式、跑到落盘才抛"也被堵在编译期）。
 */
// 🔴 **第十五枚 `velocity`（D 批 / 债-35 ②，2026-11-23）** = 逐像素运动矢量附件（rgba16_sfloat，
//   .xy = prev−cur 像素、.z = 有效位、.w = 蒙皮 prepass 覆盖标记）。/readback 交回的 `.bin` 是
//   **精确 FP16 字节**（判据只吃它）；同帧 PNG 走 log 拉伸那档，只是人眼观察，负值会被压黑，
//   不可当数值判据。velocity 只在 aa="fsr"（或 rtgi.denoise_shape）的图里存在，点了名而图里没有
//   = 回读层 unresolved ⟹ 404 点名（与其余 debug 附件同一纪律）。
// 🔴 **第十六~十七枚 `gbuffer_emissive` / `scene_hdr`（室内场景验收批，2026-12-17）**：
//   · `gbuffer_emissive`（`rgba16_sfloat`）= G-buffer 自发光通道（透明材质不写它；灯罩自发光
//     仍需不透明基线与 Cycles 对拍时读 HDR 线性亮度，避免 `/shot` 的 8-bit 截断）；
//   · `scene_hdr`（`rgba16_sfloat`）= tonemap 前的场景线性 HDR（`imgqa material-check` 的
//     材质掩膜 A/B 配对差用它，而不是交付 PNG 的 8-bit 量化值）。
// 两枚都按 `kFloatRadianceLog` 档落盘 PNG（数值判据吃 `.bin`）。存在性仍由运行期图决定
// （`scene_hdr` 在自定义图可能没有；点名而图里没有 = 404）。
// 🔴 **第三十~三十四枚（数学视图阶段 2 第 1 步，2027-01-01）**：逐 pass 反向邻接 / 贡献图
// （`training_rcas_dinput`、`training_accum_dmask_local`、`training_accum_dluma_local`、
// `training_accum_dmask`、`training_accum_dluma`）。前三枚 rgba32_sfloat（16 B/px）、
// 后两枚 `r32_sfloat`（4 B/px，单通道 luma 伴随；容器新增该档）。`imgqa sensitivity-report`
// 用它们出「每 pass 的 dL/d 附件范数 / 逐像素贡献图」；数值判据只吃 `.bin`，PNG 走
// `kFloatRadianceLog` 观察档（r32_sfloat 按灰度展开）。存在性仍由运行期图决定
// （训练子系统未声明 = 图里没有 ⟹ 点名 404）。
export inline constexpr std::array<std::string_view, 34> kRawReadbackOptionalAttachments{
	"rtgi_fixed", "rtgi_fixed2", "rtgi_denoise_radiance", "rtgi_denoise_accum",
	"rtgi_diffuse", "rtgi_diffuse_full", "rtgi_hitdist",
	"gbuffer_metalrough", "gbuffer_albedo", "rtgi_denoise_guides0",
	"rtgi_denoise_len", "rtgi_denoise_accum2", "rtgi_fixed_variance", "velocity",
	"gbuffer_emissive", "scene_hdr", "rtgi_di_out",
	// 第十八~十九枚（阶段 1B 动态配对序列）：上采样实际消费的深度与 AO 后链头色。
	// 两枚都按 `kFloatRadianceLog` 落盘 PNG（数值判据只吃 `.bin`）：depth = 主深度图
	// （D32_SFLOAT，4 B/px，容器格式 tag = `d32_sfloat`），ao_applied = FSR 的色输入链头
	// （rgba16_sfloat，与 scene_hdr 同域）。存在性仍由运行期图决定（aa=fsr 时 ao_applied
	// 才在；depth 恒在）。
	"depth", "ao_applied",
	// 第二十~二十三枚（阶段 3B-2a dev-only 训练 loss 段）：`upscale_out`（前向上采样输出，
	// rgba16_sfloat，8 B/px）、`training_gt`（线性 HDR GT 镜像，rgba32_sfloat）、
	// `training_dloss`（dL/dout 梯度图，rgba32_sfloat）、`training_loss_readout`（1×1 loss
	// 标量镜像，rgba32_sfloat）。四枚都按 `kFloatRadianceLog` 落盘 PNG（数值判据只吃
	// `.bin`）；存在性由运行期图决定（训练子系统未声明 = 图里没有后三枚 ⟹ 点名 404）。
	"upscale_out", "training_gt", "training_dloss", "training_loss_readout",
	// 第二十四枚（阶段 3B-2b-1）：`training_dparams_readout`（3×1 dParams 梯度镜像，
	// rgba32_sfloat；5 旋钮梯度 + rcasConfigGrad[4]）。存在性由运行期图决定。
	"training_dparams_readout",
	// 第二十五枚（阶段 3B-2b-2d）：`training_instability_dmask`（pass6 adjoint 的 mask 邻接
	// 贡献，render 网格 rgba32_sfloat；按 `kFloatRadianceLog` 落盘 PNG，数值判据只吃
	// `.bin`）。夹具用它读「门开 ∧ factor=1」像素是否存在；存在性由运行期图决定。
	"training_instability_dmask",
	// 第二十六~二十八枚（阶段 4 切片 2，仅 `loss="l2_temporal"` 图形态）：`training_prev_out`
	// （上一帧 upscale_out 的 history 镜像，rgba16_sfloat 输出分辨率，8 B/px）、
	// `training_prev_gt`（`frame_index-1` GT 镜像，rgba32_sfloat 16 B/px）、
	// `training_velocity`（当前帧 velocity 镜像，rgba32_sfloat 16 B/px、render 网格）。
	// 三枚都按 `kFloatRadianceLog` 落盘 PNG（数值判据只吃 `.bin`）；存在性由运行期图决定
	// （l2 形态 = 图里没有这三枚 ⟹ 点名 404）。
	"training_prev_out", "training_prev_gt", "training_velocity",
	// 第二十九枚（阶段 4 切片 3a，仅 `loss="l2_temporal"` 图形态）：`training_prev_out_dgrad`
	// （时间维 warp 转置 adjoint 的 dL_temporal/d prev_out，输出分辨率 rgba32_sfloat 16 B/px，
	// K>1 TBPTT 历史 seed）。按 `kFloatRadianceLog` 落盘 PNG；存在性由运行期图决定。
	"training_prev_out_dgrad",
	// 第三十~三十四枚（数学视图阶段 2 第 1 步）：逐 pass 反向邻接/贡献图。顺序固定 =
	// rcas dinput（输出分辨率 rgba32_sfloat）、accum dmask local（输出分辨率 rgba32_sfloat）、
	// accum dluma local（输出分辨率 r32_sfloat 单通道 luma 伴随）、accum dmask（render 网格
	// rgba32_sfloat）、accum dluma（render 网格 r32_sfloat 单通道 luma 伴随）。
	"training_rcas_dinput", "training_accum_dmask_local", "training_accum_dluma_local",
	"training_accum_dmask", "training_accum_dluma"};

/** 名字在 debug 白名单里吗（顺序契约与 PNG 映射档都由它决定，见上一条）。 */
export constexpr bool isRawReadbackOptionalAttachment(std::string_view name) {
	return std::ranges::find(kRawReadbackOptionalAttachments, name)
		!= kRawReadbackOptionalAttachments.end();
}

/**
 * debug 附件的同帧 PNG **映射档**（白名单成员身份只说明"落盘侧认识它的语义"，
 * 怎么把它画成 8-bit 是第二个问题 —— 原来这两件事都由"在白名单里"一个判断决定，
 * 于是 P4 加进来的 8-bit 通道会被 log2 拉伸二次量化：`byte = 255·log2(1+v/scale)/…`
 * 里的 `v` 本该是辐亮度，喂进去的却是已经量化成 [0,1] 的 unorm/sRGB 字节）。
 *
 * 🔴 这个函数回答的是**完整**问题（"这张 PNG 走哪条画法"），不是只回答白名单内部怎么分档。
 *   第一版只写了后一半、把"白名单外"留给调用方判 —— 结果固定三项（`ao` 的 `r8_unorm`）被
 *   当"名单成员"送进数据观察档，实机 `/readback` 直接 500（`no debug view mapping for
 *   attachment 'ao' (format 9)`）。所以"不在名单"必须也是**枚举里的一个值**：调用方那个
 *   switch 于是穷尽三档、少写一档 `-Wswitch` + `-Werror` 当场编不过（本仓不写 `default`）。
 *
 * 三档判据 = **这枚附件的数值域是什么**，与它属于哪条链无关：
 *   · `kDeliveryAppearance` = 白名单外（固定三项 + 追加的 debug 附件）→ 交付外观档，字节口径与
 *     P4 之前**逐字不变**（那是 `imgqa readback` J2 对拍的对象）；
 *   · `kFloatRadianceLog` = 线性浮点辐亮度/距离场族（值域跨多个数量级、可能 NaN）
 *     → 逐通道 log2 定尺度拉伸，并把裁顶底/NaN 计数写进 manifest 的 `pngViz`；
 *   · `kChannelBytes` = 已经是 8-bit 量化通道的 G-buffer 数据/颜色
 *     → 字节直存（`srgb` 那枚原样、`unorm` 那枚线性直出，都不加 gamma、不做 log）。
 * 名单里每一枚都必须落进后两档（`tests/test_raw_image.cppm` 逐枚点名 + 覆盖性判据），
 * 新增一枚而忘了归档 = 那里红，不是拿到一张猜出来的图。
 */
export enum class RawPngMapping {
	kDeliveryAppearance,  ///< 交付外观档（白名单外：固定三项 + 追加的 debug 附件，口径与 P4 之前逐字不变）
	kFloatRadianceLog,    ///< log2 定尺度拉伸 + 诚实标注（辐亮度/距离场族）
	kChannelBytes,        ///< 8-bit 通道字节直存（G-buffer 材质两枚；无 gamma、无 log）
};

/** 这枚附件走哪档 PNG 映射（白名单外的名字 = 交付外观档，**不是**"默认落数据档"）。 */
export constexpr RawPngMapping rawReadbackPngMapping(std::string_view name) {
	if (!isRawReadbackOptionalAttachment(name))
		return RawPngMapping::kDeliveryAppearance;
	// 名单内只有 G-buffer 那两枚是 8-bit 量化通道；其余全是浮点面（半分辨率辐亮度/距离场，
	// 含米制的 hitdist、rgba16f 的 `rtgi_denoise_accum`、rgba32f 的 `rtgi_denoise_accum2` 与
	// `rtgi_fixed_variance`）——浮点面一律走 log 拉伸，档位只按"是不是 8-bit 通道"分。
	if (name == "gbuffer_metalrough" || name == "gbuffer_albedo")
		return RawPngMapping::kChannelBytes;
	return RawPngMapping::kFloatRadianceLog;
}

/** 白名单的「a | b | c」拼法（400 文案用：拒一个名字就得把收哪些一起说清）。 */
export inline std::string rawReadbackWhitelistText() {
	std::string text;
	for (const auto allowed : kRawReadbackOptionalAttachments)
		text += (text.empty() ? "" : " | ") + std::string(allowed);
	return text;
}

/**
 * 把请求点名的 debug 附件并进候选名单（`/readback` 的 `attachments` 字段 → 交给 capture 层那份）。
 *
 * 规则只有一条：**只准在末尾追加**，所以「前三项的下标与顺序」这条判据与请求内容无关（见
 * 文件头那节）。空名单（不传该字段，或传 `[]`）= `kRawReadbackCandidates` 逐字不变。
 *
 * 拒绝的两种形态都给可直接进 400 的文案并**点名那一项**：① 不在白名单（含固定三项与
 * `swapchain` 这类"名字合法但落盘侧不认识"的）；② 同一个名字点两次（两份同名产物会写到
 * 同一个 `.bin`，后一份悄悄覆盖前一份，而 manifest 里有两条都"存在"）。
 * @param requested 请求里的名字（顺序 = 追加顺序）
 * @return 实际候选名单；坏输入 = 一句归因文案
 */
export inline std::expected<std::vector<std::string>, std::string>
mergeRawReadbackCandidates(std::span<const std::string_view> requested) {
	std::vector<std::string> names;
	names.reserve(kRawReadbackCandidates.size() + requested.size());
	for (const auto name : kRawReadbackCandidates)
		names.emplace_back(name);
	for (const auto name : requested) {
		if (!isRawReadbackOptionalAttachment(name))
			return std::unexpected("raw_image: 'attachments' entry '" + std::string(name)
				+ "' is not in the debug whitelist（只收 " + rawReadbackWhitelistText() + "）");
		if (std::ranges::find(names, name) != names.end())
			return std::unexpected("raw_image: 'attachments' lists '" + std::string(name)
				+ "' twice（两份同名产物会写到同一个 .bin）");
		names.emplace_back(name);
	}
	return names;
}

/** 解析后的容器头（payload 不在其中）。 */
export struct RawImageHeader {
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t bytesPerPixel = 0;
	std::string formatTag;
	uint64_t payloadBytes = 0;
};

namespace detail {

/**
 * 格式 tag → 每像素字节数（容器支持的全部格式；未知 = nullopt，调用方决定抛/拒）。
 *
 * `constexpr` 不是为了运行期快：`frame_capture_impl.cppm::rawAttachmentNamesBound()` 要在
 * **编译期**拿它核对「白名单里每枚附件声明的格式，容器到底认不认」。它不是 constexpr 的话，
 * 那条对账就只能挪到运行期（= 得起了引擎、点到 `/readback` 那一枚才发现"容器不认这格式"）。
 */
constexpr std::optional<uint32_t> rawBytesPerPixel(std::string_view tag) {
	if (tag == "r8_unorm")
		return 1u;
	if (tag == "rg16_snorm")
		return 4u;
	if (tag == "rg16_sfloat")
		return 4u;
	if (tag == "r16_sfloat")
		return 2u;
	if (tag == "r16_snorm")
		return 2u;
	if (tag == "rgba32_sfloat")
		return 16u;
	if (tag == "r32_sfloat")
		return 4u;
	if (tag == "rgba16_sfloat")
		return 8u;
	// 主深度图（D32_SFLOAT）——阶段 1B GT 配对序列的 depth 输入面；容器只存 4 B/px 原字节，
	// 语义由附件名 `depth` 与 `d32_sfloat` 档共同钉住（不猜 bpp）。
	if (tag == "d32_sfloat")
		return 4u;
	// ⚠ 这两行**字节数相同、语义不同**（P4 驱动量预飞行读回 G-buffer 材质两通道时加）：
	//   `rgba8_srgb` = G-buffer albedo，**显示编码**的颜色（消费方要 sRGB→线性才能和辐亮度比）；
	//   `rgba8_unorm` = G-buffer metalrough，**线性量化数据**（`.r` = metallic、`.g` = roughness，
	//   除以 255 就是 [0,1] 的物理量，不做任何 gamma）。合并成 `tag.starts_with("rgba8")` 不会
	//   编不过也不会报错，只会让读 albedo 的那一侧把 sRGB 值当线性量用 —— 与上面 snorm/sfloat
	//   那条同一种错，所以各自点名。
	if (tag == "rgba8_srgb")
		return 4u;
	if (tag == "rgba8_unorm")
		return 4u;
	return std::nullopt;
}

/** 磁盘头布局（与上面注释逐字段对应；大小由 static_assert 钉死）。 */
struct RawImageDiskHeader {
	char magic[8];
	uint32_t width;
	uint32_t height;
	uint32_t bytesPerPixel;
	uint32_t formatTagLen;
	char formatTag[24];
	uint64_t payloadBytes;
	uint64_t reserved;
};
static_assert(sizeof(RawImageDiskHeader) == kRawImageHeaderBytes,
	"raw_image 的磁盘头必须恰好 64 字节（内部 .bin 格式契约）");

/** 字节数向上取到 align 的整数倍（align 已规约为 ≥1）。 */
inline uint64_t alignUp(uint64_t value, uint64_t align) {
	return (value + align - 1) / align * align;
}

}  // namespace detail

/**
 * 格式 tag → 每像素字节数（容器认识的格式；未知 = 0，调用方决定拒什么）。
 *
 * 导出理由（不是"detail 里顺手露一手"）：imgqa 的采集侧要在**发请求之前**按 `/state` 报的
 * 格式估算落盘量（motion 每行多采几枚附件时，磁盘门用的是这个数 —— 实跑撞到过"跑到 row30
 * 写满 ⟹ 引擎 500"）。那张表若在工具侧再抄一份，就是"两份各自漂的真相"里最容易漂的一份
 * （加格式时最容易只改容器、忘了改抄本，而抄本漂了只会让预算算少，不会算错数）。
 */
export inline constexpr uint32_t rawImageFormatBytes(std::string_view tag) {
	const auto bytes = detail::rawBytesPerPixel(tag);
	return bytes.has_value() ? *bytes : 0u;
}

/**
 * IEEE 754 binary16 → float（**唯一**位级实现）。
 *
 * 覆盖次正规（exp=0, frac≠0 规格化移位）、±0（符号保留）、±Inf 与 NaN（尾数原样搬入）。
 * 两个消费者：引擎回读 PNG 映射（`capture_sink:pixel` 的旧私有副本因 import 闭包贴着
 * 96/96 基线暂留，位级对拍在 `tests/test_training_dataset.cppm`）与训练数据集输入解码
 * （`training_dataset:impl` 的 rgba16_sfloat 输入）。别在别处再写第三份。
 * @param halfBits 16 位半精度位模式（payload 按小端拼合）
 * @return 对应单精度值
 */
export inline float rawHalfToFloat(uint16_t halfBits) {
	const uint32_t sign = static_cast<uint32_t>(halfBits & 0x8000u) << 16;
	int32_t exp = (halfBits >> 10) & 0x1F;
	uint32_t frac = halfBits & 0x3FFu;
	uint32_t bits = 0;
	if (exp == 0) {
		if (frac == 0) {
			bits = sign;  // ±0
		} else {
			exp = 127 - 15 + 1;  // denorm → 规格化
			while ((frac & 0x400u) == 0) {
				frac <<= 1;
				--exp;
			}
			frac &= 0x3FFu;
			bits = sign | (static_cast<uint32_t>(exp) << 23) | (frac << 13);
		}
	} else if (exp == 31) {
		bits = sign | 0x7F800000u | (frac << 13);  // ±Inf / NaN
	} else {
		exp = exp - 15 + 127;
		bits = sign | (static_cast<uint32_t>(exp) << 23) | (frac << 13);
	}
	float out = 0.0f;
	std::memcpy(&out, &bits, sizeof(out));
	return out;
}

/**
 * IEEE float32 → binary16（就近舍入，对齐 vendor `ffxF32ToF16` 的工作点表；**唯一**位级
 * 实现）。返回值打包（`rcasConfig[1]` 低位半字）用。非正规格化时
 * 绝对值 < 2^-25 冲零；溢出（≥ 65520）落 ±Inf。NaNs 同旧实现落 ±Inf（只服务有限工作点）。
 * @param value 单精度值
 * @return 16 位半精度位模式
 */
export inline uint16_t rawFloatToHalf(float value) {
	const uint32_t x = std::bit_cast<uint32_t>(value);
	const uint32_t sign = (x >> 16u) & 0x8000u;
	int32_t exp = static_cast<int32_t>((x >> 23u) & 0xFFu) - 127 + 15;
	uint32_t man = x & 0x7FFFFFu;
	if (exp <= 0) {
		if (exp < -10)
			return static_cast<uint16_t>(sign);
		man |= 0x800000u;
		const int shift = 14 - exp;
		uint32_t m = man >> shift;
		if ((man >> (shift - 1)) & 1u)
			++m;
		return static_cast<uint16_t>(sign | m);
	}
	if (exp >= 31)
		return static_cast<uint16_t>(sign | 0x7C00u);
	uint32_t m = man >> 13u;
	if (man & 0x1000u)
		++m;
	if (m == 0x400u) {
		m = 0;
		++exp;
	}
	if (exp >= 31)
		return static_cast<uint16_t>(sign | 0x7C00u);
	return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10u) | m);
}

/**
 * 编码一张原始图（头 + 行紧凑 payload）。
 *
 * 校验（都在抛之前）：格式 tag 长度 < 24；tag 在支持表里（否则抛 std::invalid_argument，
 * **不猜 bpp**——猜出来的 bpp 会静默写出长度对不上的文件）；payload.size() 必须恰为
 * width*height*bpp。
 * @param width 宽（像素）
 * @param height 高（像素）
 * @param formatTag 图里的格式字符串（RgCompiledAttachment::format）
 * @param payload 原始像素字节（行紧凑、top-down）
 * @return 完整容器字节（64 + payload）
 * @throws std::invalid_argument tag 过长 / 未知 / payload 长度不符
 */
export std::vector<uint8_t> encodeRawImage(uint32_t width, uint32_t height,
	std::string_view formatTag, std::span<const uint8_t> payload) {
	if (formatTag.size() >= 24)
		throw std::invalid_argument("raw_image: format tag must be shorter than 24 bytes");
	const auto bpp = detail::rawBytesPerPixel(formatTag);
	if (!bpp)
		throw std::invalid_argument("raw_image: unsupported format tag '" +
			std::string(formatTag) + "'");
	const uint64_t expected = static_cast<uint64_t>(width) * height * *bpp;
	if (payload.size() != expected)
		throw std::invalid_argument("raw_image: payload size " +
			std::to_string(payload.size()) + " != width*height*bpp " +
			std::to_string(expected));
	std::vector<uint8_t> out(kRawImageHeaderBytes + payload.size());
	detail::RawImageDiskHeader h{};
	std::memcpy(h.magic, kRawImageMagic.data(), 8);
	h.width = width;
	h.height = height;
	h.bytesPerPixel = *bpp;
	h.formatTagLen = static_cast<uint32_t>(formatTag.size());
	std::memcpy(h.formatTag, formatTag.data(), formatTag.size());
	h.formatTag[formatTag.size()] = '\0';
	h.payloadBytes = expected;
	h.reserved = 0;
	std::memcpy(out.data(), &h, sizeof(h));
	if (!payload.empty())
		std::memcpy(out.data() + kRawImageHeaderBytes, payload.data(), payload.size());
	return out;
}

/**
 * 解析并校验容器头（不复制 payload）。
 *
 * 任一不满足 → nullopt（不抛：磁盘内容不可信，错误由调用方按上下文报）。
 * 校验：长度 ≥ 64；magic；tagLen < 24 且 NUL 结尾；bpp ∈ {1,2,4,8,16}；
 * payloadBytes == width*height*bpp（64 位算术）；bytes.size() == 64 + payloadBytes。
 * @param bytes 文件字节（至少 64）
 * @return 头；非法 = nullopt
 */
export std::optional<RawImageHeader> parseRawImageHeader(std::span<const uint8_t> bytes) {
	if (bytes.size() < kRawImageHeaderBytes)
		return std::nullopt;
	detail::RawImageDiskHeader h{};
	std::memcpy(&h, bytes.data(), sizeof(h));
	if (std::string_view(h.magic, 8) != kRawImageMagic)
		return std::nullopt;
	if (h.formatTagLen >= 24 || h.formatTag[h.formatTagLen] != '\0')
		return std::nullopt;
	if (h.bytesPerPixel != 1 && h.bytesPerPixel != 2 && h.bytesPerPixel != 4 &&
		h.bytesPerPixel != 8 && h.bytesPerPixel != 16)
		return std::nullopt;
	const uint64_t expected =
		static_cast<uint64_t>(h.width) * h.height * h.bytesPerPixel;
	if (h.payloadBytes != expected)
		return std::nullopt;
	if (bytes.size() - kRawImageHeaderBytes != h.payloadBytes)
		return std::nullopt;
	return RawImageHeader{.width = h.width, .height = h.height,
		.bytesPerPixel = h.bytesPerPixel,
		.formatTag = std::string(h.formatTag, h.formatTagLen),
		.payloadBytes = h.payloadBytes};
}

}  // namespace Knodax
