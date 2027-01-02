module;
#include <doctest/doctest.h>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <stdexcept>

/**
 * test_raw_image —— 原始回读容器（kdx/raw_image.cppm，kdxbase）的字节契约
 *
 * 被测 = encodeRawImage / parseRawImageHeader / rawSliceOffsets + 唯一附件名单。
 * 这条通路的产出是**判据本体**（AO 离散台阶、G-buffer 几何的原始字节），所以两件事
 * 必须在这里钉死，而不是靠实机跑一遍看文件大小：
 *
 *  1. 头布局与 encode/parse 互逆：任何一侧偏移漂了，引擎写出的 `.bin` 会被工具静默读成
 *     错位数据（大小仍然"对"，因为 payload 长度是自洽的）——这正是本项目反复踩的假绿。
 *  2. staging 偏移排布：`VkBufferImageCopy::bufferOffset` 的对齐要求被违反时，校验层报错
 *     之前字节就已经拷到错位置了。排布是纯算术，必须逐格断言。
 *
 * ## 期望值出处（独立于被测实现）
 *  - 头偏移 0/8/12/16/20/24/48/56 与 64 字节总长 = 任务契约里写死的布局，不读被测码。
 *  - `256` 对齐下的偏移 0/256/512 = 手算（每件都恰好是 256 边界）。
 *  - payload 长度 = width×height×bpp 的手算（4×3×1、4×3×4、4×3×16）。
 *
 * ## 变异声明（实测：改坏 raw_image.cppm / frame_capture 的排布后 `just test` 变红）
 *  - 头偏移漂 1 字节（width ↔ height 交换）→ 红（round-trip 逐字段）
 *  - parse 不查 magic / 不查 tag NUL / 不查 payloadBytes → 各红 1 条反向用例
 *  - encode 对未知 tag 静默取 4 → 红（CHECK_THROWS_AS）
 *  - rawSliceOffsets 不做对齐（逐件紧排）→ 红（偏移 256 断言）
 *  - 名单与 kAoName / kGBufferAttachments 脱钩 → 红（下面两条常量绑定用例）
 */
export module test_raw_image;

import kdxstd;
import raw_image;
import frame_capture;  // rawSliceOffsets（staging 偏移排布纯函数）
import gbuffer_contract;
import render_graph;  // kAoName

namespace {

/** 往字节缓冲写一个小端 u64。 */
void putU64(std::vector<uint8_t>& bytes, size_t offset, uint64_t value) {
	std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

/** 构造一张合法 payload（内容有规律，便于逐字节对拍）。 */
std::vector<uint8_t> makePayload(size_t n, uint8_t seed) {
	std::vector<uint8_t> out(n);
	for (size_t i = 0; i < n; ++i)
		out[i] = static_cast<uint8_t>(seed + i * 7u);
	return out;
}

}  // namespace

TEST_CASE("raw_image: 三种 bpp 的容器 round-trip（头逐字段 + payload 逐字节）") {
	struct Case {
		const char* tag;
		uint32_t w;
		uint32_t h;
		uint32_t bpp;
	};
	const Case cases[] = {
		{"r8_unorm", 4, 3, 1},
		{"rg16_snorm", 4, 3, 4},
		{"rgba32_sfloat", 4, 3, 16},
		{"d32_sfloat", 4, 3, 4},
	};
	for (const auto& c : cases) {
		CAPTURE(c.tag);
		const auto payload = makePayload(static_cast<size_t>(c.w) * c.h * c.bpp, 3);
		const auto encoded = Knodax::encodeRawImage(c.w, c.h, c.tag, payload);
		CHECK(encoded.size() == Knodax::kRawImageHeaderBytes + payload.size());

		const auto header = Knodax::parseRawImageHeader(encoded);
		REQUIRE(header.has_value());
		CHECK(header->width == c.w);
		CHECK(header->height == c.h);
		CHECK(header->bytesPerPixel == c.bpp);
		CHECK(header->formatTag == c.tag);
		CHECK(header->payloadBytes == payload.size());
		// payload 从第 64 字节起逐字节相同（行紧凑、无行距）
		CHECK(std::memcmp(encoded.data() + Knodax::kRawImageHeaderBytes, payload.data(),
			payload.size()) == 0);
	}
}

TEST_CASE("raw_image: 坏 magic / 截断头 一律 nullopt") {
	const auto payload = makePayload(4, 1);
	auto encoded = Knodax::encodeRawImage(2, 2, "r8_unorm", payload);

	auto badMagic = encoded;
	badMagic[0] = 'X';
	CHECK_FALSE(Knodax::parseRawImageHeader(badMagic).has_value());

	const std::span<const uint8_t> truncated(encoded.data(), Knodax::kRawImageHeaderBytes - 1);
	CHECK_FALSE(Knodax::parseRawImageHeader(truncated).has_value());
}

TEST_CASE("raw_image: payloadBytes 与 w*h*bpp 不符 → nullopt（不信任磁盘头）") {
	auto encoded = Knodax::encodeRawImage(2, 2, "r8_unorm", makePayload(4, 1));
	// 把 payloadBytes 改成少 1（仍在 64 位算术范围内），长度检查会先失败；先验证字段级
	putU64(encoded, 48, 3);
	CHECK_FALSE(Knodax::parseRawImageHeader(encoded).has_value());
}

TEST_CASE("raw_image: bytes.size() 多一字节 / 少一字节 → nullopt") {
	auto encoded = Knodax::encodeRawImage(2, 2, "r8_unorm", makePayload(4, 1));
	auto plusOne = encoded;
	plusOne.push_back(0);
	CHECK_FALSE(Knodax::parseRawImageHeader(plusOne).has_value());
	auto minusOne = encoded;
	minusOne.pop_back();
	CHECK_FALSE(Knodax::parseRawImageHeader(minusOne).has_value());
}

TEST_CASE("raw_image: formatTag 不以 NUL 结尾 → nullopt") {
	auto encoded = Knodax::encodeRawImage(2, 2, "r8_unorm", makePayload(4, 1));
	// tagLen = 8（"r8_unorm"），把第 8 个字符（原 NUL）改成非零
	encoded[24 + 8] = 'X';
	CHECK_FALSE(Knodax::parseRawImageHeader(encoded).has_value());
}

TEST_CASE("raw_image: 未知格式 tag 编码抛 std::invalid_argument（不猜 bpp）") {
	const auto payload = makePayload(4, 1);
	CHECK_THROWS_AS(Knodax::encodeRawImage(2, 2, "rgba16_float_guess", payload),
		std::invalid_argument);
	// tag 过长（>= 24）同样抛——不是截断后继续写
	const std::string longTag(24, 'a');
	CHECK_THROWS_AS(Knodax::encodeRawImage(2, 2, longTag, payload), std::invalid_argument);
}

TEST_CASE("raw_image: encode 的 payload 长度不符抛 std::invalid_argument") {
	// r8_unorm 2×2 需要 4 字节；给 3 字节必须抛，而不是写出长度撒谎的头
	CHECK_THROWS_AS(Knodax::encodeRawImage(2, 2, "r8_unorm", makePayload(3, 1)),
		std::invalid_argument);
}

TEST_CASE("rawSliceOffsets: 空输入 → 空") {
	const std::vector<uint64_t> sizes;
	CHECK(Knodax::rawSliceOffsets(sizes).empty());
}

TEST_CASE("rawSliceOffsets: 单件从 0 起") {
	const std::vector<uint64_t> sizes{100};
	const auto offsets = Knodax::rawSliceOffsets(sizes);
	REQUIRE(offsets.size() == 1);
	CHECK(offsets[0] == 0);
}

TEST_CASE("rawSliceOffsets: 三件按 256 对齐且互不重叠") {
	// 每件 100 字节：0 / 256 / 512（第二件末尾 356 → 对齐到 512）
	const std::vector<uint64_t> sizes{100, 100, 100};
	const auto offsets = Knodax::rawSliceOffsets(sizes);
	REQUIRE(offsets.size() == 3);
	CHECK(offsets[0] == 0);
	CHECK(offsets[1] == 256);
	CHECK(offsets[2] == 512);
	for (size_t i = 1; i < sizes.size(); ++i) {
		CHECK(offsets[i] >= offsets[i - 1] + sizes[i - 1]);          // 不重叠
		CHECK(offsets[i] % 256 == 0);                                // 对齐
	}
	// 总长 = 末件末尾再对齐（调用方由此算 staging 容量）
	const uint64_t total = ((offsets.back() + sizes.back() + 255) / 256) * 256;
	CHECK(total == 768);
}

TEST_CASE("rawSliceOffsets: 恰好落在对齐边界时不再多空一格") {
	const std::vector<uint64_t> sizes{256, 16, 240};
	const auto offsets = Knodax::rawSliceOffsets(sizes);
	REQUIRE(offsets.size() == 3);
	CHECK(offsets[0] == 0);
	CHECK(offsets[1] == 256);  // 第一件恰好 256 → 不跳到 512
	CHECK(offsets[2] == 512);  // 256 + 16 = 272 → 对齐到 512
}

TEST_CASE("raw_image 名单与引擎常量绑定（改名 = 这里红）") {
	CHECK(Knodax::kRawReadbackAttachments.size() == 3);
	CHECK(Knodax::kRawReadbackAttachments[0] == Knodax::kAoName);
	CHECK(Knodax::kRawReadbackAttachments[1] == "gbuffer_position");
	CHECK(Knodax::kRawReadbackAttachments[2] == "gbuffer_normal");
	// 后两者确实在 G-buffer 契约表里（格式串也对上；表改名/换格式 = 红）
	auto findAttachment = [](std::string_view name) {
		for (const auto& gb : Knodax::kGBufferAttachments)
			if (gb.name == name)
				return gb.format;
		return std::string_view{};
	};
	CHECK(findAttachment(Knodax::kRawReadbackAttachments[1]) == "rgba32_sfloat");
	CHECK(findAttachment(Knodax::kRawReadbackAttachments[2]) == "rg16_snorm");
}

// ═════════════════════════════════════════ `/readback` 的 debug 附件名单（P0 读回通路）
//
// 被测 = `kRawReadbackOptionalAttachments` + `isRawReadbackOptionalAttachment` +
// `mergeRawReadbackCandidates`（kdx/base/core/raw_image.cppm）。为什么这几条必须住在**无设备**子集：
// 它们决定的是「一份产物里第 i 个 `.bin` 是哪个附件」与「白名单外的名字收不收」，全是纯算术
// 与纯字符串——而起引擎去点一次 `/readback` 才知道的判据，永远不会成为常驻判据。
//
// 三条契约各配正反两半：
//  1. **缺省 = 候选四项逐字不变**（`imgqa readback` 的 J1–J4 就靠这条活着，它对附件条数写着 3）；
//     反向半边 = 空名单（`[]`）与不传该字段**必须同解**，否则"给了个空数组"会悄悄改变产物。
//  2. **点名的只准追加在末尾**，且前三项的下标与顺序与请求内容无关（这是顺序契约的全部内容与
//     全部代价）；反向 = 请求点名固定三项里的名字必须**被拒**，不是"重复出现两次"。
//  3. **白名单 = 语义闸，不是能力闸**：名单外（含 `swapchain` 这种图里真有的名字）一律拒并
//     点名；名单内而图里没有的东西由回读层给 404，不在这条的射程内。
//     反向 = 白名单与固定名单**必须不相交**（相交 = 同一枚附件两份产物写同一个文件名，后一份
//     静默覆盖前一份，而 manifest 里两条都"存在"）。
//
// ## 变异红线（哪条变异让我红）
//  - 把 `mergeRawReadbackCandidates` 的白名单分支改成 `if (false && ...)` → 「白名单外必须拒」
//    那条红（`ao` / `swapchain` 两条各钉一次）；
//  - 把追加改成插到 `names.begin()` → 「前三项下标恒定」红（而"缺省四项"那条仍绿，所以要两条）；
//  - 删掉重名检查 → `["rtgi_fixed","rtgi_fixed"]` 那条红；
//  - 把白名单数组里任一项改名而不同步 `render_graph_contracts.cppm` → 「与图侧常量绑定」红
//    （同一条绑定的编译期版本在 `frame_capture_impl.cppm` 的 `rawAttachmentNamesBound`，
//    那一版红的是构建，这一版红的是"测试读到的名单与图侧名单是不是同一批东西"）；
//  - 把候选四项的拼法换成"就地重抄字面量" → 本文件上面那条既有常量绑定用例先红。
TEST_CASE("raw_image: debug 白名单三十四枚与图侧附件名常量/契约表绑定（改名 = 这里红）") {
	// 前提守卫：对空集合断言 = 假绿。⚠ 枚数只在这里钉一份（数组本身是真相源，这条钉"别偷偷少一项"）。
	REQUIRE(Knodax::kRawReadbackOptionalAttachments.size() == 34);
	const std::array<std::string_view, 34> graphNames{Knodax::kRtgiFixedName,
		Knodax::kRtgiFixed2Name, Knodax::kRtgiDenoiseRadianceName, Knodax::kRtgiDenoiseAccumName,
		Knodax::kRtgiDiffuseName, Knodax::kRtgiDiffuseFullName, Knodax::kRtgiHitDistName,
		// ── P4 驱动量预飞行（第九~十四枚）──
		// G-buffer 两枚走 kdxbase 的独立名字常量（图侧装饰器申报附件时吃的就是它们），
		// 四枚半分辨率面走 `kRtgi*Name`。**不按下标取 `kGBufferAttachments`**（表序一改就指到
		// 别的通道，而名字比对照样绿——两边都跟着漂）。
		Knodax::kGBufferMetalRoughName, Knodax::kGBufferAlbedoName,
		Knodax::kRtgiDenoiseGuides0Name, Knodax::kRtgiDenoiseLenName,
		// ── 矩对失配批（第十五~十六枚）：`var = max(0, m2 − m1²)` 的 m2 侧与注入项侧 ──
		Knodax::kRtgiDenoiseAccum2Name, Knodax::kRtgiFixedVarianceName,
		Knodax::kVelocityName,  // D 批：速度场附件（.bin = 精确 FP16 速度读数）
		// ── 室内场景验收批（第十六~十七枚）：G-buffer emissive + 线性 scene_hdr ──
		Knodax::kGBufferEmissiveName, Knodax::kSceneHdrName,
		Knodax::kRtgiDiOutName,
		// 阶段 1B：depth + AO 后链头色。
		Knodax::kDepthName, Knodax::kAoAppliedName,
		// 阶段 3B-2a：上采样输出 + 训练 GT/dL/loss 镜像。
		Knodax::kUpscaleOutName, Knodax::kTrainingGtName, Knodax::kTrainingDlossName,
		Knodax::kTrainingLossReadoutName, Knodax::kTrainingDparamsReadoutName,
		// 阶段 3B-2b-2d：pass6 adjoint 的 mask 邻接贡献（render 网格）。
		Knodax::kTrainingInstabilityDmaskName,
		// 阶段 4 切片 2/3a（l2_temporal 形态）：prev-out history / prev GT / velocity /
		// prev-out 转置 adjoint 历史 seed。
		Knodax::kTrainingPrevOutName, Knodax::kTrainingPrevGtName,
		Knodax::kTrainingVelocityName, Knodax::kTrainingPrevOutDgradName,
		// 数学视图阶段 2 第 1 步：逐 pass 反向邻接/贡献图（顺序固定）。
		Knodax::kTrainingRcasDinputName, Knodax::kTrainingAccumDmaskLocalName,
		Knodax::kTrainingAccumDlumaLocalName, Knodax::kTrainingAccumDmaskName,
		Knodax::kTrainingAccumDlumaName};
	for (std::size_t i = 0; i < graphNames.size(); ++i)
		CHECK(Knodax::kRawReadbackOptionalAttachments[i] == graphNames[i]);
	// 🔴 上面两枚 G-buffer 名字常量只保证"名字同源"，**通道语义靠格式**：
	//   `metalrough` 必须是 `rgba8_unorm`（`.r/.g` 除以 255 = 线性 metallic/roughness）、
	//   `albedo` 必须是 `rgba8_srgb`（显示编码，解成线性要 sRGB 解码）。格式只存在于
	//   `kGBufferAttachments` 那张表里，所以按名取行来钉（与 `frame_capture_impl.cppm`
	//   里 `gbufferFormatOf()` 那条编译期判据同一件事的运行期版本）。
	for (const auto& gb : Knodax::kGBufferAttachments) {
		if (gb.name == Knodax::kGBufferMetalRoughName)
			CHECK_MESSAGE(gb.format == "rgba8_unorm", "metalrough 换了格式，脚本那边的 /255 口径失效");
		if (gb.name == Knodax::kGBufferAlbedoName)
			CHECK_MESSAGE(gb.format == "rgba8_srgb", "albedo 换成非 sRGB 后脚本会系统性偏暗");
	}
	CHECK(Knodax::kRawReadbackOptionalAttachments[7] == "gbuffer_metalrough");
	CHECK(Knodax::kRawReadbackOptionalAttachments[8] == "gbuffer_albedo");
	// 六枚新名字逐枚按名点名（同 `rtgi_hitdist` 那条的理由：size 不变而名字拼错，只有点名红）
	for (std::string_view name : {"gbuffer_metalrough", "gbuffer_albedo",
		 "rtgi_denoise_guides0", "rtgi_denoise_len"})
		CHECK_MESSAGE(Knodax::isRawReadbackOptionalAttachment(name), "白名单里没有它：" << name);
	// 逐项非空 + 互不相同（重名 = 名单里有两项其实是一枚附件，逐条查白名单时后一条永不可达）
	for (const auto name : Knodax::kRawReadbackOptionalAttachments) {
		CHECK_FALSE(name.empty());
		CHECK(Knodax::isRawReadbackOptionalAttachment(name));
	}
	// 🔴 第八枚（读回通路批）单独钉一次**在名单内**：上面那个循环吃的是数组自身，删掉一项它
	//    只会因 size 那条红；而"名字拼错一个字母（rtgi_hit_distance）"的形态是 size 不变、
	//    而这条附件永远读不到 —— 只有按名字点名才红。
	CHECK(Knodax::isRawReadbackOptionalAttachment("rtgi_hitdist"));
	CHECK(Knodax::kRawReadbackOptionalAttachments[6] == "rtgi_hitdist");
	// 🔴 第十五~十六枚（矩对失配批）逐枚点名，并各钉一次**格式档**：这两枚是
	//   `var = max(0, m2 − m1²)` 的两条输入边，读错字节数（把 16 B/px 的 rgba32f 按 8 B/px 的
	//   rgba16f 解）不会崩、只会得到"仍然像个方差"的有偏矩 —— 而主读数就是它。编译期那半条对账
	//   在 `frame_capture_impl.cppm::debugWhitelistFormatsBound()`，这里钉运行期读得到的那份名字。
	for (std::string_view name : {"rtgi_denoise_accum2", "rtgi_fixed_variance"})
		CHECK_MESSAGE(Knodax::isRawReadbackOptionalAttachment(name), "白名单里没有它：" << name);
	CHECK(Knodax::kRawReadbackOptionalAttachments[11] == "rtgi_denoise_accum2");
	CHECK(Knodax::kRawReadbackOptionalAttachments[12] == "rtgi_fixed_variance");
	// 室内场景验收批两枚按名点名（size 不变而拼错名字的形态只有点名抓得住）。
	CHECK(Knodax::isRawReadbackOptionalAttachment("gbuffer_emissive"));
	CHECK(Knodax::isRawReadbackOptionalAttachment("scene_hdr"));
	CHECK(Knodax::kRawReadbackOptionalAttachments[14] == "gbuffer_emissive");
	CHECK(Knodax::kRawReadbackOptionalAttachments[15] == "scene_hdr");
	CHECK(Knodax::isRawReadbackOptionalAttachment("rtgi_di_out"));
	CHECK(Knodax::kRawReadbackOptionalAttachments[16] == "rtgi_di_out");
	// 阶段 1B 两枚：按名点名 + 格式档（depth = d32_sfloat 4B；ao_applied = rgba16_sfloat 8B）。
	CHECK(Knodax::isRawReadbackOptionalAttachment("depth"));
	CHECK(Knodax::isRawReadbackOptionalAttachment("ao_applied"));
	CHECK(Knodax::kRawReadbackOptionalAttachments[17] == Knodax::kDepthName);
	CHECK(Knodax::kRawReadbackOptionalAttachments[18] == Knodax::kAoAppliedName);
	CHECK(Knodax::rawImageFormatBytes("d32_sfloat") == 4u);
	CHECK(Knodax::kAoAppliedFormat == "rgba16_sfloat");
	CHECK(Knodax::rawImageFormatBytes(Knodax::kAoAppliedFormat) == 8u);
	// 阶段 3B-2a 四枚：按名点名 + 格式档（upscale_out = rgba16_sfloat 8B；训练三枚 =
	// rgba32_sfloat 16B）。
	for (std::string_view name : {"upscale_out", "training_gt", "training_dloss",
		 "training_loss_readout"})
		CHECK_MESSAGE(Knodax::isRawReadbackOptionalAttachment(name), "白名单里没有它：" << name);
	CHECK(Knodax::kRawReadbackOptionalAttachments[19] == Knodax::kUpscaleOutName);
	CHECK(Knodax::kRawReadbackOptionalAttachments[20] == Knodax::kTrainingGtName);
	CHECK(Knodax::kRawReadbackOptionalAttachments[21] == Knodax::kTrainingDlossName);
	CHECK(Knodax::kRawReadbackOptionalAttachments[22] == Knodax::kTrainingLossReadoutName);
	// 第二十五枚（阶段 3B-2b-2d）：pass6 adjoint 的 mask 邻接贡献（render 网格 rgba32_sfloat）。
	CHECK(Knodax::isRawReadbackOptionalAttachment("training_instability_dmask"));
	CHECK(Knodax::kRawReadbackOptionalAttachments[24] == Knodax::kTrainingInstabilityDmaskName);
	// 第二十六~二十八枚（阶段 4 切片 2）：l2_temporal 的 prev-out / prev GT / velocity。
	CHECK(Knodax::isRawReadbackOptionalAttachment("training_prev_out"));
	CHECK(Knodax::isRawReadbackOptionalAttachment("training_prev_gt"));
	CHECK(Knodax::isRawReadbackOptionalAttachment("training_velocity"));
	CHECK(Knodax::kRawReadbackOptionalAttachments[25] == Knodax::kTrainingPrevOutName);
	CHECK(Knodax::kRawReadbackOptionalAttachments[26] == Knodax::kTrainingPrevGtName);
	CHECK(Knodax::kRawReadbackOptionalAttachments[27] == Knodax::kTrainingVelocityName);
	// 第二十九枚（阶段 4 切片 3a）：时间维 warp 转置 adjoint 的 dL_temporal/d prev_out。
	CHECK(Knodax::isRawReadbackOptionalAttachment("training_prev_out_dgrad"));
	CHECK(Knodax::kRawReadbackOptionalAttachments[28] == Knodax::kTrainingPrevOutDgradName);
	// 第三十~三十四枚（数学视图阶段 2）：逐 pass 反向邻接/贡献图，按名点名 + 下标固定。
	for (std::string_view name : {"training_rcas_dinput", "training_accum_dmask_local",
		 "training_accum_dluma_local", "training_accum_dmask", "training_accum_dluma"})
		CHECK_MESSAGE(Knodax::isRawReadbackOptionalAttachment(name), "白名单里没有它：" << name);
	CHECK(Knodax::kRawReadbackOptionalAttachments[29] == Knodax::kTrainingRcasDinputName);
	CHECK(Knodax::kRawReadbackOptionalAttachments[30] == Knodax::kTrainingAccumDmaskLocalName);
	CHECK(Knodax::kRawReadbackOptionalAttachments[31] == Knodax::kTrainingAccumDlumaLocalName);
	CHECK(Knodax::kRawReadbackOptionalAttachments[32] == Knodax::kTrainingAccumDmaskName);
	CHECK(Knodax::kRawReadbackOptionalAttachments[33] == Knodax::kTrainingAccumDlumaName);
	// 容器认识这两个格式档（rgba32_sfloat 16B / r32_sfloat 4B 单通道 luma 伴随）。
	CHECK(Knodax::rawImageFormatBytes("r32_sfloat") == 4u);
	CHECK(Knodax::rawImageFormatBytes("rgba32_sfloat") == 16u);
	{
		// 新 5 枚必须能被 mergeRawReadbackCandidates 接受并按点名顺序追加在末尾。
		const std::array<std::string_view, 5> newFive{"training_rcas_dinput",
			"training_accum_dmask_local", "training_accum_dluma_local",
			"training_accum_dmask", "training_accum_dluma"};
		const auto mergedNew = Knodax::mergeRawReadbackCandidates(newFive);
		REQUIRE(mergedNew.has_value());
		CHECK(mergedNew->size() == Knodax::kRawReadbackCandidates.size() + 5);
		for (std::size_t i = 0; i < newFive.size(); ++i)
			CHECK((*mergedNew)[Knodax::kRawReadbackCandidates.size() + i] == newFive[i]);
	}
	CHECK(Knodax::kUpscaleFormat == "rgba16_sfloat");
	CHECK(Knodax::rawImageFormatBytes(Knodax::kUpscaleFormat) == 8u);
	CHECK(Knodax::kTrainingGtFormat == "rgba32_sfloat");
	CHECK(Knodax::rawImageFormatBytes(Knodax::kTrainingGtFormat) == 16u);
	CHECK_MESSAGE(Knodax::kRtgiMomentFormat == "rgba32_sfloat",
		"矩档不再是 rgba32_sfloat（accum2 / fixed_variance 的申报格式变了，解析侧按 16B/px 解会错位）");
	CHECK_MESSAGE(Knodax::rawImageFormatBytes(Knodax::kRtgiMomentFormat) == 16u,
		"容器不认矩档或字节数变了：读回侧按错的 bpp 解 = 有偏的矩");
	CHECK_MESSAGE(Knodax::rawImageFormatBytes(Knodax::kRtgiSignalFormat)
			!= Knodax::rawImageFormatBytes(Knodax::kRtgiMomentFormat),
		"signal 档与矩档字节数撞上了：按名取档的离线解析会整片错位");

	// 反向：白名单外必须认不出来（含固定三项与"图里真有但落盘侧不认识"的名字）
	for (const std::string_view name : {std::string_view{"ao"},
		 std::string_view{"gbuffer_position"}, std::string_view{"gbuffer_normal"},
		 std::string_view{"probe_irradiance"}, std::string_view{"swapchain"},
		 std::string_view{"probe_irradiance_2"}, std::string_view{"rtgi_fixed_full"},
		 std::string_view{"RTGI_FIXED"}, std::string_view{}}) {
		CHECK_FALSE(Knodax::isRawReadbackOptionalAttachment(name));
	}
	// 白名单 ∩ 固定/条件名单 = ∅（相交就会有两份产物抢同一个文件名）
	for (const auto fixed : Knodax::kRawReadbackCandidates)
		CHECK_FALSE(Knodax::isRawReadbackOptionalAttachment(fixed));
}

TEST_CASE("raw_image: rawImageFormatBytes 认容器认识的全部格式，未知给 0（imgqa 的采集预算吃它）") {
	// 为什么钉在**无设备**子集：这张表的第二个消费方是工具侧（`/state` 的 format → 每像素字节数
	// ⟹ 采前的磁盘量估算）。它抄一份不会算错数，只会把预算算少 —— 那种错只在跑一半时炸。
	CHECK(Knodax::rawImageFormatBytes("r8_unorm") == 1u);
	CHECK(Knodax::rawImageFormatBytes("rg16_snorm") == 4u);
	CHECK(Knodax::rawImageFormatBytes("rg16_sfloat") == 4u);   // 与上一行一字之差、同字节数（不是笔误）
	CHECK(Knodax::rawImageFormatBytes("rgba16_sfloat") == 8u);
	CHECK(Knodax::rawImageFormatBytes("rgba32_sfloat") == 16u);
	CHECK(Knodax::rawImageFormatBytes("r16_sfloat") == 2u);
	CHECK(Knodax::rawImageFormatBytes("r32_sfloat") == 4u);   // 数学视图阶段 2：单通道 luma 梯度伴随
	// 🔴 P4 加的两枚 G-buffer 材质通道：字节数相同、**语义不同**（一条 sRGB 颜色、一条线性数据），
	//   所以各自点名；容器只回答"几字节"，语义由 `rawReadbackPngMapping` 与 manifest 的标注回答。
	CHECK(Knodax::rawImageFormatBytes("rgba8_srgb") == 4u);
	CHECK(Knodax::rawImageFormatBytes("rgba8_unorm") == 4u);
	// 反向：未知格式 = 0（不是"猜一个"），调用侧据此拒；空串同样给 0。
	// ⚠ `rgb8_srgb`（无 alpha）与 `rgba8`（少后缀）都**不**在表里：它们与上面那条
	//   `rgba8_srgb` 只差一两个字符，正是"看着认识其实是猜"的形态，留在这里当哨兵。
	CHECK(Knodax::rawImageFormatBytes("rgb8_srgb") == 0u);
	CHECK(Knodax::rawImageFormatBytes("rgba8") == 0u);
	CHECK(Knodax::rawImageFormatBytes({}) == 0u);
}

// ── debug 附件的 PNG 映射档（P4 这一刀新立的判据）────────────────────────────────────────────
//
// 为什么单独一条用例：白名单成员身份原来**同时**决定两件事（"落盘侧认识它" + "按辐亮度 log 拉伸
// 画它"）。P4 把 8-bit 的 G-buffer 材质通道加进名单，第二条就跟不上了 —— 喂给
// `255·log2(1+v/scale)/…` 的 `v` 已经是量化到 [0,1] 的字节，那张图既不是原值也不是辐亮度，
// 而图上没有任何东西说明它是猜的。于是档位改由 `rawReadbackPngMapping` 显式声明。
//
// 🔴 这条用例的**由来不是推演**：P4 第一版把映射档做成了两值枚举、"白名单外"留给调用方判，
//   于是固定三项（`ao` 的 `r8_unorm`）被送进数据观察档，实机 `/readback` 立刻 500
//   （`capture_sink: no debug view mapping for attachment 'ao' (format 9)`，
//   留档 `/home/robin/program/p4/log/cap_static_W.log`）。下面"白名单外必须走交付外观档"
//   那一段就是为那次故障补的锚——它不需要 GPU，`just test` 里就能拦住。
//
// 变异红线（前三条已实测：改坏 `rawReadbackPngMapping` 后 `just test` 变红，见
//   `/home/robin/program/p4/log/mut/M1_test.log`：1274 passed / 1 failed，红的正是这条用例）：
//   · 把 `kChannelBytes` 那两枚改回浮点档 → 「材质两枚必须走字节档」红；
//   · 新加一枚白名单成员却不归档 → 「名单里每一枚都被显式归过档」红（覆盖性那条吃条数相等）；
//   · 把 `ao` 这类白名单外的名字归进任何一档 debug 映射 → 「固定三项 + 条件追加项走交付外观档」红；
//   · 把 `rtgi_hitdist`（米制、跨数量级）误归成字节档 → 它那条点名红。
TEST_CASE("raw_image: debug 附件的 PNG 映射档逐枚点名（含白名单外那一档）") {
	using Knodax::RawPngMapping;
	// 只有 G-buffer 那两枚是 8-bit 量化通道。
	CHECK(Knodax::rawReadbackPngMapping("gbuffer_metalrough") == RawPngMapping::kChannelBytes);
	CHECK(Knodax::rawReadbackPngMapping("gbuffer_albedo") == RawPngMapping::kChannelBytes);
	// 浮点族逐枚点名（含米制的 hitdist、P4 新加的四枚半分辨率面、矩对失配批的两张矩/方差）：
	// 它们才吃 log 拉伸。
	for (std::string_view name : {"rtgi_fixed", "rtgi_fixed2", "rtgi_denoise_radiance",
		 "rtgi_denoise_accum", "rtgi_diffuse", "rtgi_diffuse_full", "rtgi_hitdist",
		 "rtgi_denoise_guides0", "rtgi_denoise_len",
		 "rtgi_denoise_accum2", "rtgi_fixed_variance", "velocity",
		 "gbuffer_emissive", "scene_hdr", "depth", "ao_applied",
		 "upscale_out", "training_gt", "training_dloss", "training_loss_readout",
		 "training_dparams_readout", "training_instability_dmask",
		 "training_prev_out", "training_prev_gt", "training_velocity",
		 "training_prev_out_dgrad",
		 "training_rcas_dinput", "training_accum_dmask_local", "training_accum_dluma_local",
		 "training_accum_dmask", "training_accum_dluma"})
		CHECK_MESSAGE(Knodax::rawReadbackPngMapping(name) == RawPngMapping::kFloatRadianceLog,
			"这枚是浮点面，不该走字节直存档：" << name);
	// 🔴 白名单**外**也是答案的一种：固定三项必须走那条从没变过的交付外观档。
	//   （`ao` = `r8_unorm`、`gbuffer_position`/`gbuffer_normal` 是 G-buffer 几何两枚：
	//    它们的 PNG 是 `imgqa readback` J2 的对拍对象，落进任何一档 debug 映射都是拆判据。）
	for (const auto name : Knodax::kRawReadbackAttachments)
		CHECK_MESSAGE(Knodax::rawReadbackPngMapping(name) == RawPngMapping::kDeliveryAppearance,
			"固定三项被送进 debug 映射档了（这就是实机 500 的那条路）：" << name);
	// 🔴 覆盖性（不写死枚数比对，写"名单里每一枚都出现在上面两组的并集里"）：
	//   加了成员忘了归档 = 它会落到函数末尾的默认档，而默认档也在这两组里 ⟹ 这条要吃的
	//   是"点名清单与名单**条数相等**"，否则默认值把漏档藏起来。
	std::size_t accounted = 0;
	for (const auto name : Knodax::kRawReadbackOptionalAttachments)
		accounted += (name == "gbuffer_metalrough" || name == "gbuffer_albedo"
			|| name == "gbuffer_emissive" || name == "scene_hdr" || name == "depth"
			|| name == "ao_applied" || name == "upscale_out" || name == "training_gt"
			|| name == "training_dloss" || name == "training_loss_readout"
			|| name == "training_dparams_readout"
			|| name == "training_instability_dmask"
			|| name == "training_prev_out" || name == "training_prev_gt"
			|| name == "training_velocity" || name == "training_prev_out_dgrad"
			|| name == "training_rcas_dinput" || name == "training_accum_dmask_local"
			|| name == "training_accum_dluma_local" || name == "training_accum_dmask"
			|| name == "training_accum_dluma"
			|| name == "velocity" || std::string_view{name}.starts_with("rtgi_")) ? 1u : 0u;
	CHECK_MESSAGE(accounted == Knodax::kRawReadbackOptionalAttachments.size(),
		"白名单里有附件没被显式归过 PNG 档（accounted " << accounted << " / 名单 "
			<< Knodax::kRawReadbackOptionalAttachments.size() << "）");
	// 反向：名单外的东西不该享受任何一档 debug 映射（白名单是语义闸，档位不能反过来当名单用）。
	for (std::string_view name : {"gbuffer_position", "gbuffer_normal",
		 "swapchain", "object_id"})
		CHECK_MESSAGE(Knodax::rawReadbackPngMapping(name) == RawPngMapping::kDeliveryAppearance,
			"白名单外的名字落进了 debug 档：" << name);
}

TEST_CASE("raw_image: 不点名 = 候选四项逐字不变（imgqa readback 的顺序契约没被本刀动过）") {
	const auto merged = Knodax::mergeRawReadbackCandidates({});
	REQUIRE(merged.has_value());
	REQUIRE(merged->size() == Knodax::kRawReadbackCandidates.size());
	for (std::size_t i = 0; i < merged->size(); ++i)
		CHECK((*merged)[i] == Knodax::kRawReadbackCandidates[i]);
	// 空数组与不传该字段同解（"给了 [] 但结果变了"是没人会去查的那类漂）
	const std::vector<std::string_view> none;
	const auto again = Knodax::mergeRawReadbackCandidates(none);
	REQUIRE(again.has_value());
	CHECK(*again == *merged);
}

TEST_CASE("raw_image: 点名的 debug 附件只追加在末尾（前三项下标与请求内容无关）") {
	const std::array<std::string_view, 2> requested{"rtgi_diffuse_full", "rtgi_fixed"};
	const auto merged = Knodax::mergeRawReadbackCandidates(requested);
	REQUIRE(merged.has_value());
	REQUIRE(merged->size() == Knodax::kRawReadbackCandidates.size() + 2);
	// 固定三项逐字在前，顺序 = 候选名单
	for (std::size_t i = 0; i < Knodax::kRawReadbackCandidates.size(); ++i)
		CHECK((*merged)[i] == Knodax::kRawReadbackCandidates[i]);
	// 追加段 = 点名顺序（不是字典序、不是图里顺序：客户端按自己点的顺序读回包）
	CHECK((*merged)[3] == "rtgi_diffuse_full");
	CHECK((*merged)[4] == "rtgi_fixed");
	// 反向半边：把同一个名字点两次必须拒，而不是产出两份同名 .bin（后者覆盖前者）
	const std::array<std::string_view, 2> dup{"rtgi_fixed", "rtgi_fixed"};
	const auto bad = Knodax::mergeRawReadbackCandidates(dup);
	REQUIRE_FALSE(bad.has_value());
	CHECK(bad.error().find("rtgi_fixed") != std::string::npos);
	CHECK(bad.error().find("twice") != std::string::npos);
}

TEST_CASE("raw_image: 白名单外的名字一律拒，且文案点名那一项并给出白名单") {
	for (const std::string_view name : {std::string_view{"ao"},
		 std::string_view{"swapchain"}, std::string_view{"gbuffer_normal"},
		 std::string_view{"zzz_not_in_graph"}}) {
		const std::array<std::string_view, 1> requested{name};
		const auto merged = Knodax::mergeRawReadbackCandidates(requested);
		REQUIRE_FALSE(merged.has_value());
		CHECK(merged.error().find(std::string(name)) != std::string::npos);  // 点名被拒的那一项
		CHECK(merged.error().find("rtgi_denoise_accum") != std::string::npos);   // 顺带给出收哪些
	}
	// 正向锚（只钉反向 = "什么都拒"的实现也能让上面四条绿）：白名单**每一枚**逐项都能通过
	for (const auto name : Knodax::kRawReadbackOptionalAttachments) {
		const std::array<std::string_view, 1> requested{name};
		const auto merged = Knodax::mergeRawReadbackCandidates(requested);
		REQUIRE(merged.has_value());
		CHECK(merged->size() == Knodax::kRawReadbackCandidates.size() + 1);
		CHECK(merged->back() == name);
	}
}
