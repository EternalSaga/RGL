module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（kdxvk 不含宏；C 头解析 ~0.4s）
#include <vk_mem_alloc.h>
module frame_capture:impl;
import kdxfmt;

import frame_capture;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import kdxlogger;
import vk_resources;
import render_target_cache;  // RenderTargetCache（架构债务续账步骤 2）
import render_graph;
import VmaRaii;
import vulkan_utils;
import raw_image;  // kRawReadbackAttachments（与 kAoName / kGBufferAttachments 的编译期绑定）
import profiler;  // 批 9.5：drawFrame.capture / drawFrame.collect 子段 zone

namespace Knodax {

// FrameCapturer 函数体（2026-09-10 Phase 10 批次 0 手术 2：随类自 vkrenderer 摘出，
// 逐步骤注记迁自 vkrenderer_impl ⑪.5 / 收口块）。

namespace {

/**
 * 捕获回读每像素字节数（仅可能出现的格式：swapchain 候选 4B/像素系 + A2B10G10R10=4B +
 * HDR FP16=8B + G-buffer 词表 rgba32_sfloat=16B + object_id 的 r32_uint=4B +
 * ao 附件的 r8_unorm=1B，其余 8bit×4/rg16×2 = 4B）。
 *
 * ⚠ 漏 1B 分支不会崩、也不会报错——只会把 staging/`bytes` 按 4B 算多（拷贝本身按
 * 格式的 texel 大小写紧，前 w×h 字节仍是对的），于是 `pixels` 尾部 3/4 是上一次捕获的
 * 残留。今天没人读那段，但"bytes 撒谎"的诊断面迟早被下一个判据当真值读，故补全。
 * @param f 捕获格式（swapchain format 或 G-buffer / 具名附件 RT format）
 * @return 每像素字节数（1 / 4 / 8 / 16）
 */
uint32_t captureBpp(vk::Format f) {
	switch (f) {
		case vk::Format::eR32G32B32A32Sfloat: return 16;
		case vk::Format::eR32Sfloat: return 4;  // 数学视图阶段 2：r32_sfloat 单通道 luma 梯度伴随
		case vk::Format::eR16G16B16A16Sfloat: return 8;
		case vk::Format::eR16Sfloat: return 2;  // 阶段 3 自家上采样：r16_sfloat 单通道半精度数据
		case vk::Format::eR16Snorm: return 2;   // 阶段 3 自家上采样：r16_snorm LUT 保留附件
		case vk::Format::eR8Unorm: return 1;  // ao 附件（批 11.4）：单通道 8bit 数据
		default: return 4;
	}
}

/** 字节数向上取到 align 的整数倍（align 已规约为 ≥1）。 */
uint64_t alignUp(uint64_t value, uint64_t align) {
	return (value + align - 1) / align * align;
}

/**
 * 发一条附件布局 barrier（record 各分支与 raw 多附件通路共用的**唯一** barrier 语义落点）。
 *
 * 抽出来的理由不是省行数：原始回读要逐件 barrier + copy，若在 recordRawAttachments 里
 * 另抄一份 stage/access 选择，两条路的同步声明就会各自漂——而 syncval 只在某一条路上
 * 报错时，另一条看起来仍然绿。
 */
void issueCaptureBarrier(vk::raii::CommandBuffer& cmd, VkImage image,
	vk::ImageLayout from, vk::ImageLayout to, vk::ImageAspectFlags aspect,
	vk::PipelineStageFlags2 srcStage, vk::AccessFlags2 srcAccess,
	vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess) {
	vk::ImageMemoryBarrier2 b = Knodax::createImageBarrier(image, from, to,
		aspect, srcStage, dstStage, srcAccess, dstAccess);
	vk::DependencyInfo dep{};
	dep.setImageMemoryBarriers(b);
	cmd.pipelineBarrier2(dep);
}

/** 录一条 image→buffer 拷贝（region 行紧凑；bufferOffset 由调用方保证 texel 对齐）。 */
void issueCopyImageToBuffer(vk::raii::CommandBuffer& cmd, VkImage image, uint32_t w,
	uint32_t h, VkBuffer buffer, VkDeviceSize offset,
	vk::ImageAspectFlags aspect = vk::ImageAspectFlagBits::eColor) {
	VkBufferImageCopy region{};
	region.bufferOffset = offset;
	region.bufferRowLength = w;
	region.bufferImageHeight = h;
	region.imageSubresource = {static_cast<VkImageAspectFlags>(aspect), 0, 0, 1};
	region.imageExtent = {w, h, 1};
	::vkCmdCopyImageToBuffer(*cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		buffer, 1, &region);
}

/**
 * 按名在 G-buffer 契约表里取那一行的**格式串**（表里没有这个名字 = 返回空）。
 *
 * 为什么要有它：G-buffer 通道的**名字**有独立常量（`kGBufferAlbedoName` 等，图侧装饰器就吃它们），
 * 但**格式只存在于 `kGBufferAttachments` 这张表里**（表本身是单一真相源，`RgGBufferDesc::format`）。
 * 所以白名单那两枚的格式对账只能按名去表里取行 —— 表里没这一行 = 取到空 = 判死，
 * 而表序变化不影响（不按下标取）。
 */
consteval std::string_view gbufferFormatOf(std::string_view name) {
	for (const auto& gb : kGBufferAttachments)
		if (gb.name == name)
			return gb.format;
	return {};
}

// ── 编译期对账拆成四道，一道钉一份名单的一类事实 ──────────────────────────────────────────
//
// 拆的判据 = **名单不同 + 事实种类不同**（不是"函数太长"）：回读通路上一共两份名单
// （固定三项 / debug 白名单），而白名单自己还要对两类事实（名字同源、
// 格式被容器认识）。原来挤在一个函数里，加一枚白名单成员就得往中间插一段，
// 认知复杂度到 22（红线 15）；拆开之后每道只回答一个问题，红的时候也直接点名是哪份名单漂了。
// 三道由 `rawAttachmentNamesBound()` 合取，`static_assert` 仍是**一条**（消费方口径不变）。

/** ① 固定三项：`ao` + G-buffer 的 position / normal（前三项下标是消费方的顺序契约）。 */
consteval bool fixedAttachmentsBound() {
	if (kRawReadbackAttachments[0] != kAoName)
		return false;
	bool position = false;
	bool normal = false;
	for (const auto& gb : kGBufferAttachments) {
		if (gb.format == "rgba32_sfloat" && gb.name == kRawReadbackAttachments[1])
			position = true;
		if (gb.format == "rg16_snorm" && gb.name == kRawReadbackAttachments[2])
			normal = true;
	}
	return position && normal;
}

/**
 * ② debug 白名单三十四枚的**名字同源**（P0 读回通路 + P4 驱动量预飞行 + 矩对失配批，
 * `docs/denoiser_completion_plan.md` §2 / `docs/denoiser_replay_plan.md` §5.5 /
 * `docs/nrd_shape_math_review.md` F4）。白名单住
 * kdxbase（名单常量在那边，理由见 raw_image 文件头），而名字的真相源是这里的 `kRtgi*Name`。
 * 逐条绑死 = 图侧改名时 400 文案里那份名单不会静默变成"点了没人认的名字"。
 * 顺序即 raw_image 里那份数组的顺序（数组长度变了这里编译不过 ⟹ 漏绑一条不可能静默）。
 */
consteval bool debugWhitelistNamesBound() {
	constexpr std::array<std::string_view, kRawReadbackOptionalAttachments.size()> graphNames{
		kRtgiFixedName, kRtgiFixed2Name, kRtgiDenoiseRadianceName, kRtgiDenoiseAccumName,
		kRtgiDiffuseName, kRtgiDiffuseFullName, kRtgiHitDistName,
		// ── P4 驱动量预飞行（第九~十四枚）──
		// G-buffer 两枚走 `kGBufferAlbedoName` / `kGBufferMetalRoughName`（kdxbase 的独立名字常量，
		// 图侧装饰器申报附件时吃的就是它们，见 `render_graph_feature_compiler_plans_rtgi_denoise.cppm`），**不是**
		// 拿白名单自身占位——那样等于两边各抄一遍字面量互比（改名时一起改、判据照样绿）。
		// 格式那一半在第 ④ 道，由 `gbufferFormatOf()` 去契约表里按名取行。
		kGBufferMetalRoughName, kGBufferAlbedoName,
		kRtgiDenoiseGuides0Name, kRtgiDenoiseLenName,
		// ── 矩对失配批：`var = max(0, m2 − m1²)` 的 m2 侧与注入项侧 ──
		kRtgiDenoiseAccum2Name, kRtgiFixedVarianceName,
		// 第十五枚（D 批）：速度场附件（与图侧 kVelocityName 同出一源）。
		kVelocityName,
		// 第十六~十七枚（室内场景验收批）：G-buffer emissive + tonemap 前线性场景色。
		kGBufferEmissiveName, kSceneHdrName,
		// 第十八枚（动态噪点排查）：ReSTIR DI 直出（rgba16_sfloat，全分辨率）。
		kRtgiDiOutName,
		// 第十八~十九枚（阶段 1B 动态配对序列）：主深度 + AO 后链头色。
		kDepthName, kAoAppliedName,
		// 第二十~二十三枚（阶段 3B-2a 训练 loss 段）：上采样输出 + GT + dL/dout + 1×1 loss 镜像。
		kUpscaleOutName, kTrainingGtName, kTrainingDlossName, kTrainingLossReadoutName,
		// 第二十四枚（阶段 3B-2b-1）：3×1 dParams 梯度镜像。
		kTrainingDparamsReadoutName,
		// 第二十五枚（阶段 3B-2b-2d）：pass6 adjoint 的 mask 邻接贡献（render 网格）。
		kTrainingInstabilityDmaskName,
		// 第二十六~二十八枚（阶段 4 切片 2，l2_temporal 形态）：prev-out history / prev GT /
		// velocity 训练槽。
		kTrainingPrevOutName, kTrainingPrevGtName, kTrainingVelocityName,
		// 第二十九枚（阶段 4 切片 3a，l2_temporal 形态）：时间维 warp 转置 adjoint 的
		// dL_temporal/d prev_out（K>1 TBPTT 历史 seed）。
		kTrainingPrevOutDgradName,
		// 第三十~三十四枚（数学视图阶段 2 第 1 步）：逐 pass 反向邻接/贡献图。
		kTrainingRcasDinputName, kTrainingAccumDmaskLocalName, kTrainingAccumDlumaLocalName,
		kTrainingAccumDmaskName, kTrainingAccumDlumaName};
	for (size_t i = 0; i < graphNames.size(); ++i)
		if (kRawReadbackOptionalAttachments[i] != graphNames[i] || graphNames[i].empty())
			return false;
	return true;
}

/** 第十七枚 `rtgi_di_out`：名字绑定 + signal 档格式被容器认成 8B/px。
 *  单独成函数是为了把 `debugWhitelistFormatsBound` 的认知复杂度留在 15 护栏内。 */
consteval bool diOutFormatBound() {
	return kRawReadbackOptionalAttachments[16] == kRtgiDiOutName
		&& kRtgiSignalFormat == "rgba16_sfloat"
		&& rawImageFormatBytes(kRtgiSignalFormat) == 8u;
}

/** 第十八~十九枚（阶段 1B）：depth 走 d32_sfloat（容器 4 B/px）、ao_applied 走 rgba16_sfloat。 */
consteval bool dynamicPairFormatsBound() {
	return kRawReadbackOptionalAttachments[17] == kDepthName
		&& rawImageFormatBytes("d32_sfloat") == 4u
		&& kRawReadbackOptionalAttachments[18] == kAoAppliedName
		&& kAoAppliedFormat == "rgba16_sfloat"
		&& rawImageFormatBytes(kAoAppliedFormat) == 8u;
}

/** 第二十~二十九枚（阶段 3B-2a/2d + 阶段 4 切片 2/3a）：upscale_out/prev_out 走
 *  rgba16_sfloat；训练七枚（含 prev GT/velocity/prev_out_dgrad）走 rgba32_sfloat（16 B/px）。 */
consteval bool trainingFormatsBound() {
	return kRawReadbackOptionalAttachments[19] == kUpscaleOutName
		&& kUpscaleFormat == "rgba16_sfloat" && rawImageFormatBytes(kUpscaleFormat) == 8u
		&& kRawReadbackOptionalAttachments[20] == kTrainingGtName
		&& kRawReadbackOptionalAttachments[21] == kTrainingDlossName
		&& kRawReadbackOptionalAttachments[22] == kTrainingLossReadoutName
		&& kRawReadbackOptionalAttachments[23] == kTrainingDparamsReadoutName
		&& kRawReadbackOptionalAttachments[24] == kTrainingInstabilityDmaskName
		&& kRawReadbackOptionalAttachments[25] == kTrainingPrevOutName
		&& rawImageFormatBytes("rgba16_sfloat") == 8u
		&& kRawReadbackOptionalAttachments[26] == kTrainingPrevGtName
		&& kRawReadbackOptionalAttachments[27] == kTrainingVelocityName
		&& kRawReadbackOptionalAttachments[28] == kTrainingPrevOutDgradName
		&& kTrainingGtFormat == "rgba32_sfloat"
		&& rawImageFormatBytes(kTrainingGtFormat) == 16u;
}

/** 第三十~三十四枚（数学视图阶段 2）：逐 pass 反向邻接/贡献图三枚 rgba32_sfloat（16 B/px）
 *  + 两枚 r32_sfloat（4 B/px，单通道 luma 伴随）。名字那半已在第 ③ 道绑死；这里钉的是
 *  「容器认这两个格式档、字节数正是 16 与 4」。单独成函数是为了把 `debugWhitelistFormatsBound`
 *  的认知复杂度留在 15 护栏内。 */
consteval bool sensitivityGradFormatsBound() {
	return kRawReadbackOptionalAttachments[29] == kTrainingRcasDinputName
		&& kRawReadbackOptionalAttachments[30] == kTrainingAccumDmaskLocalName
		&& kRawReadbackOptionalAttachments[32] == kTrainingAccumDmaskName
		&& kRawReadbackOptionalAttachments[31] == kTrainingAccumDlumaLocalName
		&& kRawReadbackOptionalAttachments[33] == kTrainingAccumDlumaName
		&& rawImageFormatBytes("rgba32_sfloat") == 16u
		&& rawImageFormatBytes("r32_sfloat") == 4u;
}

/**
 * ④ 白名单新增附件的格式对账（P4 那一刀立的，矩对失配批又补两枚矩档）。名字对账全绿而容器
 * 不认这格式的附件，会一路走到落盘 `encodeRawImage` 才抛 —— 那是"跑到第 N 帧才知道采不了"的
 * 形态，编译期能堵就必须在编译期堵。P4 的六枚分两种真相源：G-buffer 两枚的格式只在
 * `kGBufferAttachments` 表里（表里没有这一行 = `gbufferFormatOf` 给空 = 直接判死），
 * 半分辨率那四枚共用 `kRtgiSignalFormat`（与图侧申报附件时用的是同一个常量）；矩对失配批的
 * 两枚走 `kRtgiMomentFormat`（rgba32f，天空的 L² 装不进 fp16），见下面单独那一段。
 * ⚠ 顺带把 P4 分析脚本吃的**通道语义**钉成机器判据：`gbuffer_metalrough` 必须是
 *   `rgba8_unorm`（`.r/.g` 除以 255 = 线性 metallic/roughness）、`gbuffer_albedo` 必须是
 *   `rgba8_srgb`（显示编码，解成线性要 sRGB 解码）。哪天有人把 albedo 换成 unorm，
 *   脚本那边"除以 255 当线性量"就成了系统性偏暗，而这里当场红。
 */
consteval bool debugWhitelistFormatsBound() {
	const std::string_view metalroughFormat = gbufferFormatOf(kRawReadbackOptionalAttachments[7]);
	const std::string_view albedoFormat = gbufferFormatOf(kRawReadbackOptionalAttachments[8]);
	if (metalroughFormat != "rgba8_unorm" || albedoFormat != "rgba8_srgb")
		return false;
	// P4 的六枚：8-bit RGBA 两枚各 4B；signal 档四枚各 8B。`rawImageFormatBytes` 是容器格式表的**导出**
	// 读数口（`detail::rawBytesPerPixel` 没导出，也不该为这条断言开导出面）：未知格式返回 0，
	// 与本文件上面 `captureBpp` 那条"不猜 bpp"同源。
	if (rawImageFormatBytes(metalroughFormat) != 4u || rawImageFormatBytes(albedoFormat) != 4u)
		return false;
	if (kRtgiSignalFormat != "rgba16_sfloat" || rawImageFormatBytes(kRtgiSignalFormat) != 8u)
		return false;
	// 🔴 矩对失配批新点名的两枚（`rtgi_denoise_accum2` / `rtgi_fixed_variance`，数组第 15~16 项，
	// 名字那半在第 ③ 道按 `kRtgiDenoiseAccum2Name` / `kRtgiFixedVarianceName` 绑）走的是**矩档**：
	// 图侧申报它们用的就是 `kRtgiMomentFormat`（rgba32f，与 `rtgi_fixed2` 同档，天空的 L² 装不进
	// fp16）。这里钉的是"容器认不认这档 + 认成几字节"：读回侧按 8B/px 解一张 16B/px 的图不会崩，
	// 只会把每个 half 当成 float 的前半读出一屏有偏的矩 —— 而 `varA = m2 − m1²` 正是本批的**主读数**，
	// 偏了也仍然"像个方差"。所以这条断言吃的是字节数，不是格式名。
	if (kRtgiMomentFormat != "rgba32_sfloat" || rawImageFormatBytes(kRtgiMomentFormat) != 16u)
		return false;
	// 第十五枚 velocity = rgba16_sfloat（8B/px），容器必须认这个格式，否则回读侧把 half 当
	// float 前半解 → 速度值整体有偏而 "中位数对不上闭式" 会被误判成 prepass 错。
	if (kVelocityFormat != "rgba16_sfloat" || rawImageFormatBytes(kVelocityFormat) != 8u)
		return false;
	// 第十六~十七枚：gbuffer_emissive 的格式以 G-buffer 契约为准；scene_hdr 与 kSceneHdrFormat 同档。
	// 这里直接用字面量格式名做容器认识表查询（对跨模块 constexpr 数组元素调函数在本机
	// clang 23 module 环境里不是常量表达式；名字已由 debugWhitelistNamesBound 逐项绑死）。
	const std::string_view emissiveFormat = gbufferFormatOf(kRawReadbackOptionalAttachments[14]);
	if (emissiveFormat != "rgba16_sfloat" || rawImageFormatBytes("rgba16_sfloat") != 8u)
		return false;
	if (kRawReadbackOptionalAttachments[15] != kSceneHdrName
		|| kSceneHdrFormat != "rgba16_sfloat" || rawImageFormatBytes("rgba16_sfloat") != 8u)
		return false;
	return diOutFormatBound() && dynamicPairFormatsBound() && trainingFormatsBound()
		&& sensitivityGradFormatsBound();
}

/** raw 回读名单与引擎常量/契约表的编译期绑定（改名 = 编译不过，不留静默死判据）。 */
consteval bool rawAttachmentNamesBound() {
	return fixedAttachmentsBound() && debugWhitelistNamesBound()
		&& debugWhitelistFormatsBound();
}

}  // namespace

static_assert(rawAttachmentNamesBound(),
	"kRawReadbackAttachments 必须与 kAoName / kGBufferAttachments 的 position、normal 绑定，"
	"而 kRawReadbackOptionalAttachments 的每一枚都必须能在图侧常量（kRtgi*Name）或"
	"kGBufferAttachments 表里找到同一行、且它声明的格式被容器认识"
	"（改任一处的名字或格式 = 编译不过，而不是留下会漂的第二份名单，"
	"也不是留到落盘那一步才抛『容器不认这格式』）");

std::vector<uint64_t> rawSliceOffsets(std::span<const uint64_t> sizes, uint64_t align) {
	if (align == 0)
		align = 1;
	std::vector<uint64_t> offsets(sizes.size());
	uint64_t cursor = 0;
	for (size_t i = 0; i < sizes.size(); ++i) {
		cursor = alignUp(cursor, align);
		offsets[i] = cursor;
		cursor += sizes[i];
	}
	return offsets;
}


FrameCapturer::FrameCapturer(Knodax::Resources& vkResources, Knodax::RenderTargetCache& vkRts,
		const Knodax::CompiledRenderGraph& renderGraph)
	: resources(vkResources), rts(vkRts), graph(renderGraph) {
	// 帧内捕获：定位 swapchain attachment slot（捕获时读写其布局追踪值）。
	// 债-129 S1a：按 kind 现查收进图事实查询面（本文件另一处按名查见 record 内）。
	swapchainSlot = graphAttachmentSlotByKind(graph.attachments, RgAttachmentKind::swapchain)
		.value_or(kRgNoAttachment);
}

bool FrameCapturer::ensureCaptureStaging(VkDeviceSize bytes) {
	if (captureStagingSize >= bytes)
		return true;
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = vk::BufferUsageFlagBits::eTransferDst;
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
	alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
		VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
	VmaAllocationInfo allocData{};
	auto result = resources.getAllocator().createBuffer(info, alloc, &allocData, "frame_capture/staging");
	if (!result) {
		auto logger = KDXLogger::getInstance();
		if (logger)
			logger->error("Renderer: capture staging alloc failed: {}", result.error().describe());
		return false;
	}
	captureStaging = std::move(*result);
	captureMapped = allocData.pMappedData;
	captureStagingSize = bytes;
	return true;
}

void FrameCapturer::record(vk::raii::CommandBuffer& cmd, VkImage swapchainImage,
		vk::Extent2D swapchainExtent, vk::Format swapchainFormat,
		std::vector<vk::ImageLayout>& layouts, float swapchainLinearToSdrScale) {
	// ⑪.5 帧内捕获（RPC 截图回读，frame_capture 契约）：请求帧在 presentTransition
	// 前插回读拷贝（布局推进语义见接口 record 注释）。
	// acquire 超时跳帧的 return 在本段之前 = 请求保持 pending 至真正录制的帧。
	auto z = zone("drawFrame.capture");  // 批 9.5 观测：无请求帧 = 首行早退，≈ 0
	// raw 多附件通路最前：它自带请求生命周期（未命中会保持 rawRequestNames 供下帧重试），
	// 与下面单附件分支互斥。由 recordRawAttachments 独占处理，不走 captureRequest 复位。
	if (!rawRequestNames.empty()) {
		recordRawAttachments(cmd, layouts);
		return;
	}
	if (captureRequest == -2 && captureRequestName.empty())
		return;
	auto barrier = [&](VkImage image, vk::ImageLayout from, vk::ImageLayout to,
		vk::PipelineStageFlags2 srcStage, vk::AccessFlags2 srcAccess,
		vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess) {
		issueCaptureBarrier(cmd, image, from, to, vk::ImageAspectFlagBits::eColor, srcStage,
			srcAccess, dstStage, dstAccess);
	};
	auto copyOut = [&](VkImage image, uint32_t w, uint32_t h, vk::Format format, int channel,
						  std::string attachmentName) {
		const uint32_t bpp = captureBpp(format);
		const VkDeviceSize bytes = static_cast<VkDeviceSize>(w) * h * bpp;
		if (!ensureCaptureStaging(bytes))
			return false;
		issueCopyImageToBuffer(cmd, image, w, h, *captureStaging, 0);
		captureInFlight = FrameCapture{.width = w, .height = h, .format = format,
			.gbufChannel = channel, .attachmentName = attachmentName, .bytes = bytes, .pixels = {}};
		captureArmed = true;
		return true;
	};
	// 失败收口（2026-10-19）：原因字符串**同时**是日志文本与回给消费方的原因——一个意思写
	// 两遍迟早漂（旧代码正是两处各写一份，结果两处都没兑现"warn 一次"）。清具名请求 = 让本
	// 请求退出"每帧重演"；失败值由 hasFailure()/takeFailure() 取走，一条失败只兑现一个请求。
	auto failWith = [&](CaptureFailureKind kind, std::string why) {
		captureRequestName.clear();
		if (auto logger = KDXLogger::getInstance())
			logger->warn("frame capture: {}", why);
		captureFailure = CaptureFailure{.kind = kind, .message = std::move(why)};
	};
	// GB 直读分支（captureRequest = gbuf 通道号）：deferred 图专属。**未命中必须置失败通道**
	// （2026-10-19 补）——本分支的 `captureRequest` 在 record 末尾被无条件复位，不会像具名
	// 分支那样每帧重演，但"没有失败原因"同样致命：消费方（RPC `/shot` 的 gbuf 路径）只会一直
	// 等产物、等到超时，且 `pendingShot` 永不复位 = 端点被一次越界通道号打死到进程重启。
	// 不做限次重试的理由：G-buffer 直读的既有语义是"每次请求重新 request"，重试
	// 由它自己负责；本类只负责把"这次为什么没产物"说清楚。
	auto recordGBuffer = [&] {
		if (captureRequest >= static_cast<int>(kGBufferAttachments.size()))
			return failWith(CaptureFailureKind::invalidArgument, fmt::format("gbuf channel {} out of range [0, {})", captureRequest,
				kGBufferAttachments.size()));
		const std::string name{kGBufferAttachments[captureRequest].name};
		const auto slot = graphAttachmentSlot(graph.attachments, name);
		if (!slot.has_value())
			return failWith(CaptureFailureKind::unresolved, fmt::format(
				"gbuf channel {} ('{}') is not in the compiled render graph (非 deferred 图？)",
				captureRequest, name));
		auto* rt = rts.find(name);
		if (rt == nullptr)
			return failWith(CaptureFailureKind::unresolved, fmt::format(
				"gbuf channel {} ('{}') is in the graph but its RT is not created",
				captureRequest, name));
		const auto from = layouts[*slot];  // deferred 帧末 = SRO（light 采样后）
		barrier(rt->image.image, from, vk::ImageLayout::eTransferSrcOptimal,
			vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead,
			vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
		if (copyOut(rt->image.image, rt->extent.width, rt->extent.height,
		        rt->format, captureRequest, {}))
			barrier(rt->image.image, vk::ImageLayout::eTransferSrcOptimal, from,
				vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead,
				vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead);
	};
	// swapchain 回读分支（captureRequest = -1）：presentTransition 前回读后缓冲（present 前真实内容）
	auto recordSwapchain = [&] {
		const auto from = layouts[swapchainSlot];  // 帧末：直渲 = CAO、blit 变体 = TransferDst
		const bool blitWritten = from == vk::ImageLayout::eTransferDstOptimal;
		barrier(swapchainImage, from, vk::ImageLayout::eTransferSrcOptimal,
			blitWritten ? vk::PipelineStageFlagBits2::eTransfer
			            : vk::PipelineStageFlagBits2::eColorAttachmentOutput,
			blitWritten ? vk::AccessFlagBits2::eTransferWrite
			            : vk::AccessFlagBits2::eColorAttachmentWrite,
			vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
		if (copyOut(swapchainImage, swapchainExtent.width, swapchainExtent.height,
		        swapchainFormat, -1, {})) {
			// scRGB 后缓冲：PNG 转换前先折回 SDR 相对刻度（与 shader 的 203/80 互逆）
			captureInFlight.linearToSdrScale = swapchainLinearToSdrScale;
			layouts[swapchainSlot] = vk::ImageLayout::eTransferSrcOptimal;
		}
	};
	// 具名附件分支（captureRequestName 非空，批 12.2）：QA 层的 object_id 全分辨率 dump。
	// 与 G-buffer 分支的差别在**依赖覆盖**——G-buffer 附件帧末必被 light pass 采样过
	// （src = 着色器读），而 object_id 的最后写者是 picking pass 的**颜色附件写**且
	// 无人采样。通用具名路径面对的是"任意附件"，不能假定它一定被采样过，故取两个
	// stage/access 的并集（调试期一次性成本可忽略，换掉一整类 WAW 漏声明）。
	// 追踪表原值进出（转回 from）——本路径不接管布局，下游按追踪值继续推导。
	auto recordNamedAttachment = [&] {
		const std::string name = captureRequestName;
		const auto slot = graphAttachmentSlot(graph.attachments, name);
		// ⚠ 两种「未命中」分开处置（2026-10-19 修；此前两者同走"保持 pending"）：名字不在编译
		//   好的图里 = **永久**失败——图不会自己长出附件。留着 pending 得到的是：① 每帧一条
		//   warn（实测 46 秒刷 1505 条，而接口原本承诺"warn 一次"）② `pendingShot` 永不复位
		//   ⟹ 之后每个 `/shot` 都吃 409，**一次拼错把端点打死到进程重启** ③ 客户端只能等到
		//   超时（504），拿不到任何原因
		if (!slot.has_value())
			return failWith(CaptureFailureKind::unresolved, fmt::format(
				"attachment '{}' is not in the compiled render graph (未装饰的图 / 门未开？)", name));
		auto* rt = rts.find(name);
		if (rt == nullptr) {
			// 图里有、RT 这帧还没建 = 暂时失败，可重试；但**限次**——RT 因装饰条件永不建时，
			// 无限重试与上面那个 bug 同形。分类逻辑抽成纯函数（`classifyCaptureMiss`），为的是
			// 它能在 `just test` 里被钉住，而不是只能开设备复现。
			++captureRtMisses;
			if (classifyCaptureMiss(true, captureRtMisses) == CaptureMiss::retryable)
				return;  // 保持 pending，下个帧边界重试
			return failWith(CaptureFailureKind::unresolved, fmt::format(
				"attachment '{}' is in the graph but its RT was never created ({} 帧内)",
				name, captureRtMisses));
		}
		captureRtMisses = 0;
		const auto from = layouts[*slot];
		barrier(rt->image.image, from, vk::ImageLayout::eTransferSrcOptimal,
			vk::PipelineStageFlagBits2::eColorAttachmentOutput
				| vk::PipelineStageFlagBits2::eFragmentShader
				| vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eColorAttachmentWrite | vk::AccessFlagBits2::eShaderRead
				| vk::AccessFlagBits2::eShaderWrite,
			vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
		if (copyOut(rt->image.image, rt->extent.width, rt->extent.height, rt->format, -1, name))
			barrier(rt->image.image, vk::ImageLayout::eTransferSrcOptimal, from,
				vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead,
				vk::PipelineStageFlagBits2::eColorAttachmentOutput
					| vk::PipelineStageFlagBits2::eFragmentShader
					| vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eColorAttachmentWrite | vk::AccessFlagBits2::eShaderRead
					| vk::AccessFlagBits2::eShaderWrite);
	};
	if (!captureRequestName.empty())
		recordNamedAttachment();
	else if (captureRequest >= 0)
		recordGBuffer();
	else if (swapchainSlot != kRgNoAttachment)
		recordSwapchain();
	captureRequest = -2;
}

namespace {

/** 「名字 → 图事实」解析段的产物：一枚待回读附件在录制期需要的全部事实。 */
struct RawAttachmentEntry {
	std::string name;
	RgAttachmentSlot slot;
	VkImage image;
	vk::ImageAspectFlags aspect;
	uint32_t w;
	uint32_t h;
	uint32_t bpp;
	vk::Format format;
	std::string formatName;
};

/** 解析段的结果：三种结局压成一个结构，让调用方一眼看清「本帧不录」的两种原因。 */
struct RawResolveResult {
	std::vector<RawAttachmentEntry> entries;
	std::string failure;    ///< 非空 = 永久失败（整批不录，置 captureFailure）
	bool retryable = false; ///< true = 图里有但 RT 这帧没建，保持 pending 下帧重试
};

/**
 * 把 raw 回读名单解析成「图事实」列表（从 `recordRawAttachments` 拆出）。
 *
 * **为什么这是一条缝**：这一段只查编译图与 RT 缓存、不碰命令缓冲，输入是「名单 + 图 +
 * 缓存」、输出是「待录制的条目 or 为什么不录」；录制段则只吃解析结果做 barrier + copy。
 * 两件事混在一个函数里时，「条件追加项按图过滤」这种纯判定分支会把认知复杂度直接顶过红线
 * （实测 16 > 15），而它与 GPU 录制本来无关。
 * @param graph 编译后的渲染图（附件名 → slot / 格式串的唯一真相源）
 * @param rts offscreen RT 缓存（名字 → 真实 extent 与 VkFormat）
 * @param names 请求名单（顺序 = 产物顺序）
 * @param rtMisses 「图里有、RT 没建」的连续帧数（限次预算，**就地累加**）
 * @return 解析结果；`entries` 只含实际要录的项
 */
RawResolveResult resolveRawAttachments(const Knodax::CompiledRenderGraph& graph,
	Knodax::RenderTargetCache& rts, Knodax::Resources& resources,
	const std::vector<std::string>& names, uint32_t& rtMisses) {
	RawResolveResult res;
	res.entries.reserve(names.size());
	for (const auto& name : names) {
		const auto slot = graphAttachmentSlot(graph.attachments, name);
		if (!slot.has_value()) {
			// 🔴 名单里的每一项都不放宽：少一项就会让消费方按固定下标读到错位的附件
			//   （那正是「看起来成功、实际读错字节」的形态），照旧整批 unresolved。
			res.failure = fmt::format(
				"raw attachment '{}' is not in the compiled render graph", name);
			return res;
		}
		const auto& att = graph.attachments[*slot];
		// 主深度图不进 RT 缓存（由 Resources 持有、随 swapchain 重建），单独取句柄/尺寸/aspect。
		if (att.kind == RgAttachmentKind::depth) {
			const vk::Extent2D extent = resources.getDepthExtent();
			res.entries.push_back(RawAttachmentEntry{name, *slot,
				static_cast<VkImage>(*resources.getDepthImage()),
				vk::ImageAspectFlagBits::eDepth, extent.width, extent.height,
				captureBpp(vk::Format::eD32Sfloat), vk::Format::eD32Sfloat, "d32_sfloat"});
			continue;
		}
		auto* rt = rts.find(name);
		if (rt == nullptr) {
			// 图里有、RT 这帧还没建 = 暂时失败，复用单附件通路的限次预算；任一附件没就绪
			// 就整批不录（交付半批产物比失败更糟：消费方会按名单顺序误读缺项）。
			++rtMisses;
			res.retryable = classifyCaptureMiss(true, rtMisses) == CaptureMiss::retryable;
			if (!res.retryable)
				res.failure = fmt::format(
					"raw attachment '{}' is in the graph but its RT was never created ({} 帧内)",
					name, rtMisses);
			return res;
		}
		res.entries.push_back(RawAttachmentEntry{name, *slot, rt->image.image, att.aspect,
			rt->extent.width, rt->extent.height, captureBpp(rt->format), rt->format,
			att.format});
	}
	return res;
}

}  // namespace

void FrameCapturer::recordRawAttachments(vk::raii::CommandBuffer& cmd,
		std::vector<vk::ImageLayout>& layouts) {
	auto failRaw = [&](CaptureFailureKind kind, std::string why) {
		rawRequestNames.clear();
		if (auto logger = KDXLogger::getInstance())
			logger->warn("frame capture (raw): {}", why);
		captureFailure = CaptureFailure{.kind = kind, .message = std::move(why)};
	};
	auto resolved = resolveRawAttachments(graph, rts, resources, rawRequestNames,
		captureRtMisses);
	if (!resolved.failure.empty())
		return failRaw(CaptureFailureKind::unresolved, std::move(resolved.failure));
	if (resolved.retryable)
		return;  // 保持 pending，下个帧边界重试
	captureRtMisses = 0;
	auto& entries = resolved.entries;
	// 过滤后可能一件都不剩（名单里只剩条件追加项、而门未开）。空批不录：staging 长度 0 的
	// 一次拷贝会交出一份「成功但没有任何附件」的产物，消费方按 manifest 读会读到空。
	if (entries.empty())
		return failRaw(CaptureFailureKind::unresolved,
			"raw readback list resolved to zero attachments after filtering optional ones");
	std::vector<uint64_t> sizes;
	sizes.reserve(entries.size());
	for (const auto& e : entries)
		sizes.push_back(static_cast<uint64_t>(e.w) * e.h * e.bpp);
	const auto offsets = rawSliceOffsets(sizes);
	const uint64_t total = offsets.empty() ? 0 : alignUp(offsets.back() + sizes.back(), 256);
	if (!ensureCaptureStaging(total))
		return failRaw(CaptureFailureKind::unresolved,
			"raw capture staging allocation failed");
	rawInFlight.clear();
	rawInFlight.reserve(entries.size());
	for (size_t i = 0; i < entries.size(); ++i) {
		const auto& e = entries[i];
		const auto from = layouts[e.slot];
		// 源依赖取「颜色附件写 ∪ 着色器读 ∪ **计算着色的读写** ∪ 附件写」的并集：raw 通路面对
		// 任意附件，不能假定它一定被采样过（同 recordNamedAttachment 的理由），**也不能假定它是
		// 图形管线写的**——P0 读回的 debug 附件（rtgi_fixed / rtgi_denoise_* / rtgi_diffuse* / signal）
		// 写者全是 compute pass（storage image 以 eGeneral 写，见 render_graph_feature_compiler_plans_rtgi_passes），
		// 少了 eComputeShader + eShaderWrite 这半边，回读拷贝对那次写就没有执行依赖
		// ⟹ syncval 报 SYNC-HAZARD 而 .bin 里可能是一次撕裂读。多声明的方向只是过度同步
		// （只发生在挂了 /readback 的那一帧），不改任何像素。
		constexpr auto srcStages = vk::PipelineStageFlagBits2::eColorAttachmentOutput
			| vk::PipelineStageFlagBits2::eFragmentShader
			| vk::PipelineStageFlagBits2::eComputeShader;
		constexpr auto srcAccess = vk::AccessFlagBits2::eColorAttachmentWrite
			| vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
		issueCaptureBarrier(cmd, e.image, from, vk::ImageLayout::eTransferSrcOptimal,
			e.aspect, srcStages, srcAccess,
			vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
		issueCopyImageToBuffer(cmd, e.image, e.w, e.h, *captureStaging, offsets[i],
			e.aspect);
		issueCaptureBarrier(cmd, e.image, vk::ImageLayout::eTransferSrcOptimal, from,
			e.aspect, vk::PipelineStageFlagBits2::eTransfer,
			vk::AccessFlagBits2::eTransferRead, srcStages, srcAccess);
		rawInFlight.push_back(FrameCapture{.width = e.w, .height = e.h, .format = e.format,
			.gbufChannel = -1, .attachmentName = e.name, .formatName = e.formatName,
			.bytes = sizes[i], .pixels = {}});
	}
	rawArmed = true;
	rawRequestNames.clear();  // 请求已录制（失败路径在上方提前 return，不会走到这里）
}

void FrameCapturer::collect(vk::raii::Device& device, vk::Fence inFlightFence) {
	// 帧内捕获收口：同步等本帧命令（含回读拷贝）完成，把 mapped 字节搬进结果。
	// fence 不在此 reset（下帧 ① waitAll 对已信号 fence 立即通过 + 照常 reset，语义不变）；
	// 停顿只发生在捕获请求帧（RPC `/shot` 那一帧），正常帧零影响。
	auto z = zone("drawFrame.collect");  // 批 9.5 观测：本帧 fence 等待 + mapped 搬运（请求帧才大）
	if (!captureArmed && !rawArmed)
		return;
	(void)device.waitForFences(inFlightFence, VK_TRUE,
		std::numeric_limits<uint64_t>::max());
	// 回读失效（债-225）：GPU_TO_CPU 不保证 host coherent，fence 之后、读映射指针之前
	// 必须 invalidate（capture 与 raw 两条路都读同一块 staging）。
	(void)captureStaging.invalidate();
	if (captureArmed) {
		if (captureMapped) {
			auto* src = static_cast<const uint8_t*>(captureMapped);
			captureInFlight.pixels.assign(src, src + captureInFlight.bytes);
			captureResult = std::move(captureInFlight);
		}
		captureArmed = false;
	}
	if (rawArmed)
		moveRawCaptureFromStaging();
}

void FrameCapturer::moveRawCaptureFromStaging() {
	if (captureMapped) {
		std::vector<uint64_t> sizes;
		sizes.reserve(rawInFlight.size());
		for (const auto& cap : rawInFlight)
			sizes.push_back(cap.bytes);
		const auto offsets = rawSliceOffsets(sizes);
		auto* src = static_cast<const uint8_t*>(captureMapped);
		for (size_t i = 0; i < rawInFlight.size(); ++i)
			rawInFlight[i].pixels.assign(src + offsets[i], src + offsets[i] + sizes[i]);
		rawResult = std::move(rawInFlight);
	}
	rawArmed = false;
}

}  // namespace Knodax
