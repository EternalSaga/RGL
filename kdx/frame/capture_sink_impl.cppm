module;
module capture_sink:capture;
import kdxfmt;
import kdxxjson;

import capture_sink;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :pixel;  // 回读字节 → RGBA8 的两条映射档（交付外观档 / 数据观察档），拆因见那份文件头
import kdxstd;
import file_io;      // 文件 IO 唯一出口（原始 .bin / manifest 整写）
import image_codec;  // PNG 写盘（替代旧 stb_image_write）
import kdxvk;
import kdxlogger;
import vkerror;
import vk_renderer;
import raw_image;  // 原始回读容器 encode + 头字段回读（bpp 进 manifest）

namespace Knodax {

// 本分区 = 回读产物的**落盘编排**：目录 / 文件名 / 容器编码 / PNG 写盘 / manifest 拼装
// （manifest 的 stepIndex / simHash 由 RPC 侧从 registry 算出后随 RawCaptureMeta 传入，
// 这里只写字段，不读 registry——模拟状态摘要的计算归 sim_hash，不归落盘层）。
// 「这枚附件的原字节该画成 8-bit 什么样」不在这里回答——那是兄弟分区 `capture_sink:pixel`
// 的两条映射档（交付外观档 `toRgba8` / 数据观察档 `toRgba8Viz`）；为什么必须是两条、以及
// 为什么这是一条缝，写在 `:pixel` 的文件头（一句话：一个管字节到像素的规则，一个管产物落盘，
// 改动原因不同轴）。

/** 实现流水（语义/契约见接口声明）：takeFrameCapture（无产物 = Error）→
 * toRgba8（gbufRaw 由 gbufChannel 判定）→ 路径解析（gbuffer_N.png / attach_<名>.png /
 * cfg.file / 时间戳名）→ create_directories + image_codec::writePng → 返回绝对路径。 */
/**
 * 建截图的输出目录，返回错误消息（空 = 成功或无需建）。
 *
 * 两个不显然的点：① 裸文件名（无目录段）时 `create_directories("")` 会置
 * `Invalid argument`，**必须跳过**——旧代码把 ec 整个吞掉所以从没暴露，一旦给 ec 加判据，
 * 「任何裸文件名的截图都失败」立刻发生（2026-10-19 实测，被实机对拍的回归锚抓到）。
 * ② ec 原先被接住又**丢掉**：写盘失败时日志只剩一个路径，读者无从区分目录建不了 / 没权限 /
 * 盘满。RPC 侧 500 的口径是「本通道不诊断，根因看引擎日志」⟹ 日志必须真的能诊断，否则那句
 * 话是空的（git:docs/archive/能力观测_plan.md §4 批 3）。
 * @param parent 目标文件的父目录（空 = 落在 CWD，不建）
 * @return 错误消息（空 = 成功）
 */
std::string ensureOutputDir(const std::filesystem::path& parent) {
	if (parent.empty())
		return {};
	std::error_code ec;
	std::filesystem::create_directories(parent, ec);
	return ec ? ec.message() : std::string{};
}

/**
 * 写盘失败时**观察得到的事实**：`writePng` 只回 bool（stb 包装），拿不到根因。
 * 「建了但 0 字节」与「根本没建」是两类故障（写失败 / 盘满 vs 路径不可写），分开报才有诊断价值。
 * 不猜 errno——它可能是更早某次调用留下的陈旧值，报出来是假精确。
 * @param path 目标文件
 * @return 一句观察结果
 */
std::string observeWriteFailure(const std::filesystem::path& path) {
	std::error_code ec;
	const auto sz = std::filesystem::file_size(path, ec);
	return ec ? fmt::format("文件未创建（{}）", ec.message())
	          : fmt::format("文件已创建但只有 {} 字节", sz);
}

/**
 * RGBA8 → 建目录 → writePng 的**唯一**落盘段（两条映射档共用：交付外观档 `writeCaptureImage`
 * 与 debug 数据观察档 `writeRawVizPng`）。
 *
 * 共用的是**写盘那半**，不是映射：两条映射档故意不共用（一张要还原交付观感，一张要按数据量级
 * 铺开噪声结构；把它们并成一条 = 其中一条必然在说谎）。分开的是判据口径，共用的是"目录建不了 /
 * 盘满 / 0 字节"这些与像素无关的故障归因。
 */
std::expected<void, Error> writeRgba8Png(uint32_t width, uint32_t height,
	const std::vector<uint8_t>& rgba, const std::filesystem::path& relPath) {
	auto logger = KDXLogger::getInstance();
	if (rgba.empty()) {
		if (logger)
			logger->error("capture_sink: 可视化档位交回空像素（不该到这里）: {}",
				relPath.string());
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: empty RGBA8 buffer for {}", relPath.string())});
	}
	if (auto why = ensureOutputDir(relPath.parent_path()); !why.empty()) {
		if (logger)
			logger->error("capture_sink: 建输出目录失败 {} —— {}", relPath.parent_path().string(), why);
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: cannot create output directory {}（根因见引擎日志 error 行）",
				relPath.parent_path().string())});
	}
	if (!writePng(relPath.string(), width, height, rgba.data())) {
		const auto observed = observeWriteFailure(relPath);
		if (logger)
			logger->error("capture_sink: writePng failed: {} —— {}", relPath.string(), observed);
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: failed to write PNG: {}（{}；根因见引擎日志 error 行）",
				relPath.string(), observed)});
	}
	return {};
}

/**
 * FrameCapture → RGBA8 → PNG 的**唯一**转换/写盘路径（`/shot` 与 `/readback` 共用）。
 *
 * 为什么必须共用：PNG 那一路是数据格式的有损面（AO 台阶 / 法线编码都被压成 8bit），
 * 原始 `.bin` 才是判据本体。两条通路若各写一份 toRgba8 调用顺序，任何一处改动都会让
 * 「人眼图」与「字节图」描述不同的帧内容，而两者本应来自同一个 FrameCapture。
 * @param cap 捕获产物（原格式行紧凑）
 * @param relPath 目标 PNG 路径（相对或绝对）
 * @param gbufRaw true = G-buffer 直读（无 gamma）
 * @return 成功或错误（消息含路径）
 */
std::expected<void, Error> writeCaptureImage(const Renderer::FrameCapture& cap,
	const std::filesystem::path& relPath, bool gbufRaw) {
	auto rgba = toRgba8(cap, gbufRaw);
	if (rgba.empty()) {
		if (auto logger = KDXLogger::getInstance())
			logger->error("capture_sink: 回读格式 {} 无转换规则", static_cast<int>(cap.format));
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: unsupported capture format {}",
				static_cast<int>(cap.format))});
	}
	return writeRgba8Png(cap.width, cap.height, rgba, relPath);
}

/**
 * debug 附件（`kRawReadbackOptionalAttachments`）的**数据观察** PNG + 它的诚实标注。
 *
 * 交回的那份 json 要写进 manifest：固定尺度必然裁顶裁底，所以「裁了多少、极值多少、有没有
 * NaN」必须随图落地，否则读图的人只能猜。**判据只准吃 `.bin`**，这张图只是给人眼的一条通道。
 * @param cap 捕获产物（rgba16_sfloat / rgba32_sfloat / r32_sfloat）
 * @param relPath 目标 PNG 路径
 * @return manifest 用的 `pngViz` 段；空像素（表外格式）/ 写盘失败 → Error
 */
std::expected<nlohmann::json, Error> writeRawVizPng(const Renderer::FrameCapture& cap,
	const std::filesystem::path& relPath) {
	RawVizStats stats;
	auto rgba = toRgba8Viz(cap, stats);
	if (rgba.empty()) {
		if (auto logger = KDXLogger::getInstance())
			logger->error("capture_sink: debug 附件 '{}' 的格式 {} 没有数据观察档（白名单加了名字"
				"却没补映射分支？判据只准读 .bin）",
				cap.attachmentName, static_cast<int>(cap.format));
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: no debug view mapping for attachment '{}' (format {})",
				cap.attachmentName, static_cast<int>(cap.format))});
	}
	if (auto wrote = writeRgba8Png(cap.width, cap.height, rgba, relPath); !wrote)
		return std::unexpected(wrote.error());
	return nlohmann::json{
		{"rule", "per-channel log2 stretch: byte = 255*log2(1+max(v,0)/scale)/log2(1+top/scale)"},
		{"scale", kRawVizScale},
		{"top", kRawVizTop},
		{"alphaDrawn", false},      // 七枚附件的 .a 各存各的（viewZ / 权重 / 恒 0 / 有效样本位），要看读 .bin
		{"nonFiniteColor", "#ff00ff"},
		// 极值只在**有有限像素**时才有意义（整面 NaN 时结构体里是 ±DBL_MAX 初值）。
		{"minValue", stats.counted ? stats.min : 0.0},
		{"maxValue", stats.counted ? stats.max : 0.0},
		{"finitePixels", stats.counted},
		{"pixelsNegative", stats.negative},
		{"pixelsSaturated", stats.saturated},
		{"pixelsNonFinite", stats.nonFinite}};
}

std::expected<std::string, Error> writeCapturePng(Knodax::Renderer& renderer, std::string_view file) {
	auto cap = renderer.takeFrameCapture();
	if (!cap)
		return std::unexpected(Error{ErrorCode::Unknown, "capture_sink: no frame capture pending"});
	const bool gbufRaw = cap->gbufChannel >= 0;
	std::filesystem::path relPath;
	if (gbufRaw)
		relPath = fmt::format("screenshots/gbuffer_{}.png", cap->gbufChannel);
	else if (!file.empty())
		relPath = file;  // 显式路径优先（RPC 永远给；命名附件的默认名只是兜底）
	else if (!cap->attachmentName.empty())
		// 具名附件（批 12.2 QA）：object_id 走这条。没给 file 的具名捕获才落到这里。
		relPath = fmt::format("screenshots/attach_{}.png", cap->attachmentName);
	else
		relPath = fmt::format("screenshots/capture_{}.png",
			std::chrono::duration_cast<std::chrono::seconds>(
				std::chrono::system_clock::now().time_since_epoch()).count());
	if (auto wrote = writeCaptureImage(*cap, relPath, gbufRaw); !wrote)
		return std::unexpected(wrote.error());
	return std::filesystem::absolute(relPath).string();
}

/** 把一个二进制缓冲写到磁盘（失败消息带现场观察结果与路径）。 */
std::expected<void, Error> writeBinaryFile(const std::filesystem::path& path,
	std::span<const uint8_t> bytes, std::string_view what) {
	if (!file_io::writeBytes(path, bytes)) {
		const auto observed = observeWriteFailure(path);
		if (auto* logger = KDXLogger::getInstance())
			logger->error("capture_sink: write {} failed: {} —— {}", what, path.string(), observed);
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: failed to write {}: {}（{}；根因见引擎日志 error 行）",
				what, path.string(), observed)});
	}
	return {};
}

/** 写一份 JSON 文本（失败口径同 writeBinaryFile）。 */
std::expected<void, Error> writeJsonFile(const std::filesystem::path& path,
	const nlohmann::json& json, std::string_view what) {
	if (!file_io::writeText(path, json.dump(2))) {
		const auto observed = observeWriteFailure(path);
		if (auto* logger = KDXLogger::getInstance())
			logger->error("capture_sink: write {} failed: {} —— {}", what, path.string(), observed);
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: failed to write {}: {}（{}；根因见引擎日志 error 行）",
				what, path.string(), observed)});
	}
	return {};
}

/**
 * 单附件的**同帧 PNG** 那一跳：三档映射按附件名分岔，分岔点只有这一处。
 *
 * 档位只有一个来源 = `raw_image::rawReadbackPngMapping`（返回**枚举**而不是 bool「在白名单里」，
 * 理由见那儿的注释：这个函数要答完「这张 PNG 怎么画」，白名单外也是答案的一种）：
 *   · `kDeliveryAppearance` = 白名单外（固定三项 + 条件追加项）→ **原来那条交付外观档**，一个字节
 *     都不变——它们的 PNG 是 `imgqa readback` J2 的对拍对象，换映射 = 拆判据，那要另立一刀并
 *     同步工具侧的独立投影实现，不在本刀范围内；manifest 的 `pngViz` 给 null（= 无标注）；
 *   · `kFloatRadianceLog` = P0 的七枚半分辨率浮点面 + P4 新加的四枚 → 数据观察档 + 诚实标注；
 *   · `kChannelBytes` = P4 新加的 G-buffer 材质两枚（8-bit）→ 字节直存 + 诚实标注。
 *
 * 🔴 为什么白名单**内部还要再分一档**（P4 这一刀补的）：判据 = "这枚附件的数值域是什么"，不是
 *   "它在不在名单里"。只看名单 membership 的话，8-bit 的 `gbuffer_albedo` / `gbuffer_metalrough`
 *   会被喂进 `255·log2(1+v/scale)/…` 那条给跨数量级辐亮度设计的映射，而 `v` 已经是量化到 [0,1]
 *   的字节 ⟹ 一张既不是原值也不是辐亮度、且图上什么都没说明的拉伸图（正是本层反复写"不许猜映射"
 *   的那件事）。所以 `kChannelBytes` 档走字节直存（无 gamma、无 log），并同样交回一份标注，
 *   让 manifest 说清这张图是怎么来的。
 * @return manifest 的 `pngViz` 段；**null json** = 这条附件没有可视化标注（走的是交付外观档）
 */
std::expected<nlohmann::json, Error> writeRawAttachmentPng(const Renderer::FrameCapture& cap,
	const std::filesystem::path& pngPath) {
	switch (rawReadbackPngMapping(cap.attachmentName)) {
		case RawPngMapping::kChannelBytes: {
			// G-buffer 材质两通道：已经是 8-bit 量化值，`gbufRaw = true` 那条通道 = 线性直出
			// （不加 gamma、不 clamp 到别处），与 `/shot {"gbuf":N}` 的既有语义同一条路。
			if (auto wrote = writeCaptureImage(cap, pngPath, true); !wrote)
				return std::unexpected(wrote.error());
			// 通道语义按**格式串**说，不按附件名再抄一遍字面量：名字只在
			// `kRawReadbackOptionalAttachments` 里有一份，而"字节该怎么解释"本来就随格式变。
			std::string_view semantics = "8-bit RGBA bytes as drawn";
			if (cap.formatName == "rgba8_unorm")
				semantics = ".r = metallic, .g = roughness (linear, byte/255)";
			else if (cap.formatName == "rgba8_srgb")
				semantics = ".rgb = base color (sRGB-encoded; decode to linear before comparing to radiance)";
			return nlohmann::json{
				{"rule", "8-bit channel bytes drawn as-is (no gamma, no log stretch)"},
				{"format", cap.formatName},
				{"semantics", semantics},
				{"alphaDrawn", false}};  // `.a` 不参与（metalrough 的 .a 未定义、albedo 的 .a=1）
		}
		case RawPngMapping::kFloatRadianceLog:
			return writeRawVizPng(cap, pngPath);
		case RawPngMapping::kDeliveryAppearance:
			// 白名单外（固定三项 `ao`/`gbuffer_position`/`gbuffer_normal`）：**原来那条路**，
			// 一个字节都不变。
			// ⚠ 第一版没写这一档，把"白名单外"当成了"落到数据档"，实机 `/readback` 立刻 500
			//   （`no debug view mapping for attachment 'ao' (format 9)`）—— `ao` 是 `r8_unorm`，
			//   数据档的映射表里从来没有它。枚举里没有这个值，函数签名就答不完"这张 PNG 怎么画"。
			if (auto wrote = writeCaptureImage(cap, pngPath, false); !wrote)
				return std::unexpected(wrote.error());
			return nlohmann::json{};
	}
	// 枚举已穷尽 ⟹ 这里不可达；真走到这里只能是有人加了档位却没补分支
	// （`-Wcovered-switch-default` + 不写 `default` 就是为了让"漏一档"编不过，这里只是兜底）。
	// **不**在这里"退化成数据档"：那正是本层反复写"不许猜映射"要拦的那件事。
	return std::unexpected(Error{ErrorCode::Unknown,
		fmt::format("capture_sink: 附件 '{}' 的 PNG 映射档未知（rawReadbackPngMapping 加了档位"
			"却没补分支？）",
			cap.attachmentName)});
}

/**
 * 单附件落盘：`.bin`（容器编码）+ 同帧 `.png` + manifest 条目。
 * 把「格式名必填 → 编码 → 自解析拿元数据 → 两个文件」收在一处，是为让编排函数
 * （writeRawCapture）只剩顺序与 manifest 拼装——否则嵌套分支会越过认知复杂度红线，
 * 而红线本身不是目的：嵌套 5 层的错误处理最容易漏掉其中一条出口。
 */
std::expected<nlohmann::json, Error> writeOneRawAttachment(const Renderer::FrameCapture& cap,
	const std::filesystem::path& dir, std::string_view prefix, RawCaptureOutput& out) {
	if (cap.formatName.empty())
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: raw capture '{}' has no format name（不能猜格式）",
				cap.attachmentName)});
	std::vector<uint8_t> encoded;
	try {
		encoded = encodeRawImage(cap.width, cap.height, cap.formatName, cap.pixels);
	} catch (const std::invalid_argument& e) {
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: encodeRawImage('{}'): {}", cap.attachmentName, e.what())});
	}
	const auto parsed = parseRawImageHeader(encoded);
	if (!parsed)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: encoded raw image '{}' failed self-parse", cap.attachmentName)});
	// /gt-direct 的输入缓存：在**已经拿到 payload** 的这一跳拷一份，避免消费方再回读磁盘
	// （理由见 RawCaptureOutput 字段注释）。位置/法线按 kRawReadbackAttachments 的固定顺序取。
	if (cap.attachmentName == kRawReadbackAttachments[1] ||
		cap.attachmentName == kRawReadbackAttachments[2]) {
		const auto* base = encoded.data() + kRawImageHeaderBytes;
		auto& dst = cap.attachmentName == kRawReadbackAttachments[1] ? out.positionPayload
		                                                           : out.normalPayload;
		dst.assign(base, base + parsed->payloadBytes);
		out.width = parsed->width;
		out.height = parsed->height;
	}
	const std::string stem = std::string(prefix) + cap.attachmentName;
	const std::filesystem::path binPath = dir / (stem + ".bin");
	const std::filesystem::path pngPath = dir / (stem + ".png");
	if (auto wrote = writeBinaryFile(binPath, encoded, "raw image"); !wrote)
		return std::unexpected(wrote.error());
	auto pngViz = writeRawAttachmentPng(cap, pngPath);
	if (!pngViz)
		return std::unexpected(pngViz.error());
	out.files.push_back(std::filesystem::absolute(binPath).string());
	out.pngs.push_back(std::filesystem::absolute(pngPath).string());
	nlohmann::json entry{{"name", cap.attachmentName},
		{"file", binPath.filename().string()},
		{"png", pngPath.filename().string()},
		{"format", parsed->formatTag},
		{"width", parsed->width},
		{"height", parsed->height},
		{"bytesPerPixel", parsed->bytesPerPixel}};
	// 只有走数据观察档的附件多这一段（映射参数 + 裁顶底计数）；固定三项与条件追加项的条目
	// **一个字都不多**——`imgqa readback` 的 J1 直接吃这份 manifest。
	if (!pngViz->is_null())
		entry["pngViz"] = std::move(*pngViz);
	return entry;
}

std::expected<RawCaptureOutput, Error> writeRawCapture(Knodax::Renderer& renderer,
	const RawCaptureMeta& meta) {
	auto captures = renderer.takeRawFrameCapture();
	if (!captures || captures->empty())
		return std::unexpected(Error{ErrorCode::Unknown, "capture_sink: no raw frame capture pending"});
	const std::filesystem::path dir = meta.dir;
	if (auto why = ensureOutputDir(dir); !why.empty()) {
		if (auto* logger = KDXLogger::getInstance())
			logger->error("capture_sink: 建原始回读目录失败 {} —— {}", meta.dir, why);
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("capture_sink: cannot create output directory {}（根因见引擎日志 error 行）",
				meta.dir)});
	}
	RawCaptureOutput out;
	nlohmann::json attachments = nlohmann::json::array();
	for (const auto& cap : *captures) {
		auto entry = writeOneRawAttachment(cap, dir, meta.prefix, out);
		if (!entry)
			return std::unexpected(entry.error());
		attachments.push_back(std::move(*entry));
	}
	const std::filesystem::path manifestPath = dir / "manifest.json";
	// manifest = 渲染侧（帧号 / 原点 / 相机）+ 模拟侧（步号 / simHash）+ 逐附件元数据。
	// stepIndex 用 JSON 数字、simHash 用 16 位小写 hex 字符串；写盘方只转发 RPC 侧算好的值，
	// 不在这里读 registry、不重算摘要（职责边界见 RawCaptureMeta 注释）。
	const nlohmann::json manifest{
		{"version", 1},
		{"frame", meta.frame},
		{"stepIndex", meta.stepIndex},
		{"simHash", meta.simHash},
		{"renderOrigin", {meta.renderOrigin[0], meta.renderOrigin[1], meta.renderOrigin[2]}},
		{"camera", {{"position", {meta.cameraPosition[0], meta.cameraPosition[1],
				meta.cameraPosition[2]}},
			{"target", {meta.cameraTarget[0], meta.cameraTarget[1], meta.cameraTarget[2]}},
			{"fovDegrees", meta.cameraFovDegrees},
			{"mode", meta.cameraMode},
			{"up", {meta.cameraUp[0], meta.cameraUp[1], meta.cameraUp[2]}},
			{"yawDegrees", meta.cameraYawDegrees},
			{"pitchDegrees", meta.cameraPitchDegrees}}},
		{"viewProjection", {{"near", meta.nearPlane}, {"far", meta.farPlane},
			{"jitterPx", {meta.jitterPx[0], meta.jitterPx[1]}},
			{"view", meta.viewMatrix}, {"projUnjittered", meta.projMatrix}}},
		{"exposure", meta.exposure},
		{"frameTimeDeltaMs", meta.frameTimeDeltaMs},
		{"attachments", std::move(attachments)}};
	if (auto wrote = writeJsonFile(manifestPath, manifest, "manifest.json"); !wrote)
		return std::unexpected(wrote.error());
	out.manifest = std::filesystem::absolute(manifestPath).string();
	return out;
}

}  // namespace Knodax
