module;
export module raw_image;

import rlstd;

// 原始像素回读的**容器契约**（引擎写、tools/imgqa 读的同一份格式）。
//
// ## 为什么单开一个 rlbase 模块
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
//  0  char[8] magic       = "RGLRAW01"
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
// 名单是「**三项固定 + 一项条件追加 (+ 点名的 debug 附件追加在末尾)**」：前三项永远按
// `kRawReadbackAttachments` 的顺序落盘，`kRawReadbackDdgiAttachment` 只在编译后的图里真有那枚
// 附件（= DDGI 门开）时才追加到**末尾**，请求显式点名的 debug 附件（见
// `kRawReadbackOptionalAttachments`）再追加在它后面。这样「前三项的下标与顺序」在任何配置、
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

namespace RGL {

/** 原始回读容器头字节数（固定 64）。 */
export inline constexpr uint32_t kRawImageHeaderBytes = 64;

/** 容器 magic（8 字节，无 NUL 终止——按 char[8] 逐字节比较）。 */
export inline constexpr std::string_view kRawImageMagic = "RGLRAW01";

/**
 * 同帧原始回读的**固定**附件名单（顺序 = 落盘顺序 = RPC 回包顺序 = manifest 顺序）。
 *
 * ao 是 SSAO 遮蔽量（r8_unorm），gbuffer_position / gbuffer_normal 是渲染相对空间的
 * 逐像素几何（position 需 + RenderOrigin.position 才是绝对坐标；manifest 落渲染原点，
 * 消费方自己加）。
 *
 * 🔴 **本数组的长度与顺序是判据**：消费方（imgqa / RPC 自检）按「前三项固定」定位字节。
 * 条件追加的那一项住下面 `kRawReadbackDdgiAttachment`，**不在本数组里**，别把它俩混读成一份。
 */
export inline constexpr std::array<std::string_view, 3> kRawReadbackAttachments{
	"ao", "gbuffer_position", "gbuffer_normal"};

/**
 * **条件追加**的第四项：DDGI 辐照度图集（`rgba16_sfloat`，逐 texel 的 SH 辐照度，**带符号**）。
 *
 * 为什么需要它（债-74 的收口）：`/shot` 的 PNG 路对 HDR 走 `convRgba16Half`，那里
 * `std::clamp(v, 0, 1)` 把**负值压成 0、>1 压成 255、NaN 送进 `static_cast<uint8_t>`（UB）**
 * ⟹ 「图集里到底有没有负辐照度」这个问题在 8-bit 出口上**结构上不可答**（债-189 的
 * 负值环就卡在这）。原始 `.bin` 路不经那次转换，才是判据本体。
 *
 * 为什么是常量字面量而不是 `import render_graph` 拿 `kDdgiIrradianceName`：本模块归
 * `RGL_BASE_MODULE_SOURCES`（rlbase，纯 stdlib 零 Vulkan），而附件名常量住 rlscene 的
 * `render_graph.cppm`——依赖只向下，rlbase 不许 import rlscene。**改名漂移的风险因此不能靠
 * import 堵，改由 rlframe 的 `frame_capture_impl.cppm` 里那条 `static_assert` 堵**
 * （那一层两个模块都 import 得到，绑得住）。
 */
export inline constexpr std::string_view kRawReadbackDdgiAttachment = "ddgi_irradiance";

/**
 * 交给 capture 层的**候选**名单 = 固定三项 + 条件追加项（在末尾）。
 *
 * 元素从 `kRawReadbackAttachments` 逐个取而**不是重抄字面量**：名单的唯一来源只能有一份，
 * 抄一遍就得到两份会各自漂的真相（本项目「单一来源不承重、访问路径必须消费那个来源」那条）。
 * 实际落盘几项由**编译后的图**决定：工厂 3 项、DDGI 门开 4 项（过滤点见
 * `frame_capture_impl.cppm` 的 `recordRawAttachments`）。
 */
export inline constexpr std::array<std::string_view, 4> kRawReadbackCandidates{
	kRawReadbackAttachments[0], kRawReadbackAttachments[1], kRawReadbackAttachments[2],
	kRawReadbackDdgiAttachment};

/**
 * `/readback` 的 **debug 附件白名单**（`attachments` 字段只收这里的名字；全部**追加在末尾**）。
 *
 * 为什么是 RTGI 链的这七枚：P0 要回答「去噪尾之前的原始信号是可辨认的稀疏噪声，还是已经扭曲
 * 的一团」（`docs/denoiser_completion_plan.md` §2），而那几枚半分辨率浮点面今天**没有任何读回
 * 出口**——`/shot` 的 PNG 路对 rgba16f 走 `convRgba16Half` 的 `clamp(0,1)`，稀疏噪点与"整片糊
 * 成中灰"在那张图上长得一样。
 *
 * 🔴 **第七枚 `rtgi_signal` 只在对照臂（`rtgi.restir = false`）的图里存在**：它 = `rtgi_trace`
 * 写的**原始入射辐亮度 L**（`rgb = L`、`a` = 有效样本标志），是"进任何去噪环节之前"的那一手。
 * ReSTIR 臂里 `restir_init` 自己沿半球追射线、**没有 signal 这个中间量**，而且那五张连申报都没有
 * （判点与理由 → `render_graph_decorate_rtgi_attach.cppm` 的 `appendRtgiLegacyAttachments`）
 * ⟹ 在 nrd/ReSTIR 臂点名它 = 整次 `/readback` 被回读层 unresolved **404 点名**。这是要的行为：
 * 读不到就出声，不落一份"图里没人写它"的产物冒充读数（白名单管语义，见下一条）。
 * 要问"ReSTIR 臂进尾之前长什么样"，吃的是 `rtgi_fixed`（= `restir_resolve` 的输出，两条臂共用的
 * 那条接缝）与 `rtgi_nrd_radiance`（尾的 pack/适配器输出），两枚都已在名单里。
 *
 * 🔴 **第八枚 `rtgi_hitdist`（读回通路批，2026-11-18）** = `restir_resolve` 交的**原始世界米制**
 * 命中距离（`.x` 存值、`.gba` = 0；`kRtgiSignalFormat` = `rgba16_sfloat`），**只在去噪尾存在时**
 * 申报（判点 = `render_graph.cppm::rtgiHitDistName(nrdTail)`，与 resolve 的 push 位 `outHitDist`
 * 同一个函数）。加它的理由不是"顺手多一枚"：P1.5 之后 `radiance.w` 与 `rtgi_fixed2.a` 都是它的
 * **归一化结果**，而"饱和那一堆到底是天空候选还是真远命中""外部臂喂给 NRD 的那一格到底是不是
 * 米制的 100 倍"这两问**只有米制原件能答**（`docs/nrd_shape_plan.md` §6.1.0.22 的"口径洞"）。
 * 可视化映射 = 白名单成员身份决定的**数据观察档**（`capture_sink_impl.cppm::writeRawAttachmentPng`
 * 按 `isRawReadbackOptionalAttachment` 分岔，唯一分岔点），读图口径：R 通道 = 米，G/B/A 恒 0；
 * log 拉伸的参数与裁顶底计数进 manifest 的 `pngViz`（与另七枚同一档，不新立映射）。
 *
 * 🔴 **白名单管的是语义，不是能力**（与 `/shot` 的 `attachment` 没有白名单**不矛盾**，那边
 * schema 里删静态白名单的理由仍然成立）：「这个名字的附件在不在编译图里」仍由运行期的图与门
 * 决定（点了名而图里没有 = 回读层 unresolved ⟹ 404）。本名单管的是**落盘侧认不认识这枚附件的
 * 数据语义**：白名单内的附件走一份**声明了尺度的 log 拉伸**可视化（`capture_sink_impl.cppm`
 * 的 raw 可视化档，参数与裁顶底计数写进 manifest），白名单外的名字落盘侧只能按"颜色/几何"猜
 * 一条映射，而猜出来的那张图上没有任何东西说明它是猜的。所以：加一枚 = 同时要说清它的映射。
 *
 * 与 `kRawReadbackDdgiAttachment` 同理，这里是**字面量**而不是 `import render_graph` 拿
 * `kRtgi*Name`（本模块归 rlbase，依赖只向下），改名漂移由 `frame_capture_impl.cppm` 里
 * `rawAttachmentNamesBound()` 的那组 `static_assert` 堵。
 */
export inline constexpr std::array<std::string_view, 8> kRawReadbackOptionalAttachments{
	"rtgi_fixed", "rtgi_fixed2", "rtgi_nrd_radiance", "rtgi_nrd_accum",
	"rtgi_diffuse", "rtgi_diffuse_full", "rtgi_signal", "rtgi_hitdist"};

/** 名字在 debug 白名单里吗（顺序契约与 PNG 映射档都由它决定，见上一条）。 */
export constexpr bool isRawReadbackOptionalAttachment(std::string_view name) {
	return std::ranges::find(kRawReadbackOptionalAttachments, name)
		!= kRawReadbackOptionalAttachments.end();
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

/** 格式 tag → 每像素字节数（容器支持的全部格式；未知 = nullopt，调用方决定抛/拒）。 */
inline std::optional<uint32_t> rawBytesPerPixel(std::string_view tag) {
	if (tag == "r8_unorm")
		return 1u;
	if (tag == "rg16_snorm")
		return 4u;
	// ⚠ `rg16_snorm`（G-buffer 法线，oct 编码）与下一行的 `rg16_sfloat`（DDGI 距离图集）
	//   **一字之差、字节数相同**：抄成 snorm 不会崩也不会报错，只会把 half 当 snorm 解出
	//   一堆 [-1,1) 的假数。两条各自点名格式串，别合并成 tag.substr(0, 4) 那类前缀判断。
	if (tag == "rg16_sfloat")
		return 4u;
	if (tag == "rgba32_sfloat")
		return 16u;
	if (tag == "rgba16_sfloat")
		return 8u;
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
export inline uint32_t rawImageFormatBytes(std::string_view tag) {
	const auto bytes = detail::rawBytesPerPixel(tag);
	return bytes.has_value() ? *bytes : 0u;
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

}  // namespace RGL
