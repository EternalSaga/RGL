// kdx/basisu_bridge.cpp —— basisu 的 C++17 侧实现（目标 kdx_basisu_bridge 的唯一源文件）。
//
// 【本文件的编译标准是 C++17，不是 C++23】CMake 里对 kdx_basisu_bridge 单独设
// `CXX_STANDARD 17`，且它**不是** modules TU（不 import 任何 .cppm）。理由见
// basisu_bridge.h 文件头：basisu 的 README 明说不支持新标准，而它的头一旦被 C++23 的
// BMI 吸收就会污染整条 import 链。本文件 include 的每一个 basisu 头都到此为止。
//
// 【为什么中间要过一道 UASTC】引擎要的是 **BC7/BC5**（Vulkan 里直接建图、零转码成本），
// basisu 不直接输出 BC：它的产品是 ETC1S/UASTC 的 KTX2，BC 是**转码目标**。所以链路是
//   RGBA8 --basis_compress(UASTC_LDR_4x4, cFlagKTX2)--> KTX2 字节
//         --ktx2_transcoder::transcode_image_level(cTFBC7_RGBA / cTFBC5_RG)--> BC 块
// UASTC 是"中间容器"，用完即弃（不落盘、不进显存）。实测单张 1024² 编码 ≈45 ms、
// 转码 ≈7 ms（BC7）/ ≈10 ms（BC5），全链产物 1.398 MB/张 vs RGBA8 全链 5.6 MB/张。
//
// 🔴 `cFlagKTX2` 是**必需**的：不带它 basis_compress 返回 .basis 容器，而
// `ktx2_transcoder::init` 对它直接失败（spike 实测）。
//
// 【失败口径】任何一步失败 = 返回 0 + 写 err 文本。**异常绝不越界**：basisu 自身走返回值，
// 但它用的 `basisu::vector` 仍可能抛 std::bad_alloc，故整个函数体包在 try 里——这是
// C ABI 边界的义务，不是给 basisu 打补丁。

#include "basisu_bridge.h"

#include <basisu/encoder/basisu_comp.h>
#include <basisu/encoder/basisu_enc.h>
#include <basisu/transcoder/basisu_transcoder.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>

namespace {

/** 一次性初始化（basisu 的编码表）。`std::call_once` 让"多线程同时首次调用"也安全。 */
void ensureEncoderInit() {
	static std::once_flag flag;
	std::call_once(flag, [] { basisu::basisu_encoder_init(); });
}

/** 写失败原因（截断而非溢出：errCap 由调用方给，NUL 一定留位）。 */
void setErr(char* err, size_t cap, const char* msg) {
	if (!err || cap == 0)
		return;
	std::snprintf(err, cap, "%s", msg);
}

/** 每 block 字节数（BC7/BC5 都是 16B / 4×4 像素）。
 * @parallel_group bc_block_bytes —— 与 `kdx/base/assets/asset_cache_bc.cppm` 的 `kBytesPerBlock` 刻意
 * 平行：BC 规范常数，容器层与 C API 桥互不 import。 */
constexpr size_t kBlockBytes = 16;

/**
 * 把 KTX2 字节逐 level 转码进一块**连续**的 BC 缓冲（全 mip 链）。
 * @param ktx2 basis_compress 的产物
 * @param ktx2Size 其字节数
 * @param fmt 转码目标（cTFBC7_RGBA / cTFBC5_RG）
 * @param[out] out 成功时填充（blocks 由 malloc 给，kdxBasisuFree 释放）
 * @return 非 0 = 成功（此时 out->blocks 有效）
 */
int transcodeAllLevels(const void* ktx2, size_t ktx2Size,
	basist::transcoder_texture_format fmt, KdxBcImage* out, char* err, size_t errCap) {
	basist::ktx2_transcoder tc;
	if (!tc.init(ktx2, static_cast<uint32_t>(ktx2Size))) {
		setErr(err, errCap, "ktx2_transcoder.init 失败（不是 KTX2？basis_compress 漏了 cFlagKTX2？）");
		return 0;
	}
	if (!tc.start_transcoding()) {
		setErr(err, errCap, "ktx2_transcoder.start_transcoding 失败");
		return 0;
	}
	const uint32_t levels = tc.get_levels();
	if (levels == 0 || levels > KDX_BC_MAX_LEVELS) {
		setErr(err, errCap, "mip 级数越界");
		return 0;
	}

	// 先扫一遍算总字节数：transcode_image_level 要求输出缓冲 >= 该 level 的 total_blocks，
	// 而逐 level 追加不能靠 realloc（一次 realloc 就把前面所有 level 整段拷一遍）。
	uint64_t offsets[KDX_BC_MAX_LEVELS];
	uint32_t blocks[KDX_BC_MAX_LEVELS];
	uint64_t total = 0;
	for (uint32_t lvl = 0; lvl < levels; ++lvl) {
		basist::ktx2_image_level_info info{};
		if (!tc.get_image_level_info(info, lvl, 0, 0)) {
			setErr(err, errCap, "get_image_level_info 失败");
			return 0;
		}
		offsets[lvl] = total;
		blocks[lvl] = info.m_total_blocks;
		total += static_cast<uint64_t>(info.m_total_blocks) * kBlockBytes;
	}

	auto* buf = static_cast<uint8_t*>(std::malloc(static_cast<size_t>(total)));
	if (!buf) {
		setErr(err, errCap, "输出缓冲分配失败");
		return 0;
	}
	for (uint32_t lvl = 0; lvl < levels; ++lvl) {
		if (!tc.transcode_image_level(lvl, 0, 0, buf + offsets[lvl], blocks[lvl], fmt, 0)) {
			std::free(buf);
			setErr(err, errCap, "transcode_image_level 失败");
			return 0;
		}
	}

	out->blocks = buf;
	out->blocksSize = static_cast<size_t>(total);
	out->width = tc.get_width();
	out->height = tc.get_height();
	out->levels = levels;
	out->format =
		(fmt == basist::transcoder_texture_format::cTFBC5_RG) ? KDX_BC_FORMAT_BC5 : KDX_BC_FORMAT_BC7;
	for (uint32_t lvl = 0; lvl < levels; ++lvl) {
		out->levelOffset[lvl] = offsets[lvl];
		out->levelBlocks[lvl] = blocks[lvl];
	}
	for (uint32_t lvl = levels; lvl < KDX_BC_MAX_LEVELS; ++lvl) {
		// 未用的槽位**必须清零**：缓存头把这两段整体写盘并计入校验和，留着 malloc 垃圾
		// 会让"同一份像素编码两次"产出不同字节 ⟹ 校验和判据变成每次启动都重建。
		out->levelOffset[lvl] = 0;
		out->levelBlocks[lvl] = 0;
	}
	return 1;
}

/**
 * RGBA8 → UASTC KTX2 → BC 的公共中段（BC7 与 BC5 只差转码目标格式与是否 sRGB）。
 * @param rgba 源像素（w×h×4B，top-down；pitch = w）
 * @param srgb 输入是否 sRGB（同时决定 basisu 的色差度量与 mip 生成加权）
 */
int encodeUastcToBc(const uint8_t* rgba, uint32_t w, uint32_t h, bool srgb,
	basist::transcoder_texture_format fmt, KdxBcImage* out, char* err, size_t errCap) {
	ensureEncoderInit();
	if (!rgba || w == 0 || h == 0 || !out) {
		setErr(err, errCap, "参数非法（空指针或零尺寸）");
		return 0;
	}
	const uint32_t flags = basisu::cFlagThreaded | basisu::cFlagGenMipsClamp | basisu::cFlagKTX2 |
		(srgb ? basisu::cFlagSRGB : 0u);
	size_t ktx2Size = 0;
	void* ktx2 = basisu::basis_compress(basist::basis_tex_format::cUASTC_LDR_4x4, rgba, w, h, w,
		flags, 0.0f, &ktx2Size);
	if (!ktx2 || ktx2Size == 0) {
		if (ktx2)
			basisu::basis_free_data(ktx2);
		setErr(err, errCap, "basis_compress(UASTC_LDR_4x4) 失败");
		return 0;
	}
	const int ok = transcodeAllLevels(ktx2, ktx2Size, fmt, out, err, errCap);
	basisu::basis_free_data(ktx2);
	return ok;
}

/** 失败收尾的统一出口：释放可能已分配的输出块，返回 0（异常路径与正常失败共用）。 */
int failWith(KdxBcImage* out, char* err, size_t errCap, const char* msg) {
	setErr(err, errCap, msg);
	if (out) {
		std::free(out->blocks);
		std::memset(out, 0, sizeof(*out));
	}
	return 0;
}

}  // namespace

extern "C" int kdxBasisuEncodeBc7(const uint8_t* rgba, uint32_t w, uint32_t h, int srgb,
	KdxBcImage* out, char* err, size_t errCap) {
	if (out)
		std::memset(out, 0, sizeof(*out));
	try {
		return encodeUastcToBc(rgba, w, h, srgb != 0,
			basist::transcoder_texture_format::cTFBC7_RGBA, out, err, errCap);
	} catch (const std::exception& e) {
		return failWith(out, err, errCap, e.what());
	} catch (...) {
		return failWith(out, err, errCap, "basisu 编码抛出未知异常");
	}
}

extern "C" int kdxBasisuEncodeBc5(const uint8_t* rgba_packed, uint32_t w, uint32_t h,
	KdxBcImage* out, char* err, size_t errCap) {
	if (out)
		std::memset(out, 0, sizeof(*out));
	try {
		if (!rgba_packed || w == 0 || h == 0 || !out)
			return failWith(out, err, errCap, "参数非法（空指针或零尺寸）");
		// 🔴 X/Y 重排**只在这一处**（约定全文 → basisu_bridge.h 的 kdxBasisuEncodeBc5 注释）：
		// cTFBC5_RG 读 R 作 X、读 **A** 作 Y，而 glTF 法线贴图的 Y 在 G。
		const size_t px = static_cast<size_t>(w) * h;
		uint8_t* swizzled = static_cast<uint8_t*>(std::malloc(px * 4));
		if (!swizzled)
			return failWith(out, err, errCap, "法线重排缓冲分配失败");
		for (size_t i = 0; i < px; ++i) {
			swizzled[i * 4 + 0] = rgba_packed[i * 4 + 0];  // R = X
			swizzled[i * 4 + 1] = 0;
			swizzled[i * 4 + 2] = 0;
			swizzled[i * 4 + 3] = rgba_packed[i * 4 + 1];  // A = Y
		}
		const int ok = encodeUastcToBc(swizzled, w, h, /*srgb = */false,
			basist::transcoder_texture_format::cTFBC5_RG, out, err, errCap);
		std::free(swizzled);
		return ok;
	} catch (const std::exception& e) {
		return failWith(out, err, errCap, e.what());
	} catch (...) {
		return failWith(out, err, errCap, "basisu 编码抛出未知异常");
	}
}

extern "C" void kdxBasisuFree(KdxBcImage* img) {
	if (!img)
		return;
	std::free(img->blocks);
	img->blocks = nullptr;
	img->blocksSize = 0;
}
