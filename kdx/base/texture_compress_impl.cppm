module;
#include "basisu_bridge.h"  // C ABI 边界（**全仓唯一 include 点**，理由 → texture_compress.cppm 文件头）
/**
 * texture_compress 的实现分区（module texture_compress:impl;）。
 *
 * 【缝 = BMI 暴露面】接口侧是纯 C++（`BcImage` 里只有 `std::vector` / `std::array`），本分区
 * 才 include 那份 C 头并碰 `KdxBcImage` 与 malloc/free。先例 = asset_cache 的「接口不吃
 * `<filesystem>`/`<fmt>` 的 GMF，实现分区吃」。
 *
 * 【缓存格式、角色映射、确定性】→ `texture_compress.cppm` 文件头，此处不重述。
 */
module texture_compress:impl;

import texture_compress;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import timing_util;  // steadyNowNs（编码墙钟口径，同 asset_cache 的读盘口径）

namespace Knodax {

// 🔴 两侧常量的等式**由编译器钉**（AGENTS 哲学 §4：让错的东西编不过 > 让错的东西被看见）。
// 接口侧为了不往 BMI 里塞 C 结构体而把 16 写成字面量，这里就是它唯一的对账点。
static_assert(kBcMaxLevels == KDX_BC_MAX_LEVELS,
	"texture_compress 的 kBcMaxLevels 与 C 头 KDX_BC_MAX_LEVELS 分家（缓存头的定长段会写歪）");
static_assert(static_cast<uint32_t>(BcFormat::bc7) == KDX_BC_FORMAT_BC7
		&& static_cast<uint32_t>(BcFormat::bc5) == KDX_BC_FORMAT_BC5,
	"BcFormat 的枚举值与 C 头 KDX_BC_FORMAT_* 分家（缓存文件里的 format 字段会被读成另一种解释）");
static_assert(kBcBlockBytes == 16, "BC7/BC5 都是 16B / 4×4 像素，缓存头的字节数算式靠它");

namespace {

/** 把 C 侧的 `KdxBcImage` 搬进值语义的 `BcImage`（一次 memcpy，随后立刻 free 掉 C 侧的块）。 */
BcImage take(KdxBcImage& src) {
	BcImage out;
	out.blocks.assign(src.blocks, src.blocks + src.blocksSize);
	out.width = src.width;
	out.height = src.height;
	out.levels = src.levels;
	out.format = static_cast<BcFormat>(src.format);
	for (uint32_t i = 0; i < kBcMaxLevels; ++i) {
		out.levelOffset[i] = src.levelOffset[i];
		out.levelBlocks[i] = src.levelBlocks[i];
	}
	kdxBasisuFree(&src);
	return out;
}

}  // namespace

std::optional<BcImage> encodeBc(const uint8_t* rgba, uint32_t w, uint32_t h, BcFormatSpec spec,
	std::string& err) {
	err.clear();
	KdxBcImage img{};
	char raw[256] = {};
	const uint64_t t0 = steadyNowNs();
	const bool ok = spec.format == BcFormat::bc5
		? kdxBasisuEncodeBc5(rgba, w, h, &img, raw, sizeof(raw)) != 0
		: kdxBasisuEncodeBc7(rgba, w, h, spec.srgb ? 1 : 0, &img, raw, sizeof(raw)) != 0;
	bcEncodeCounters().encodeSeconds += static_cast<double>(steadyNowNs() - t0) / 1e9;
	bcEncodeCounters().encodes++;
	if (!ok) {
		// 空原因 = "该出声没出声"，正是本项目最贵的那类静默失效；当场造一条，绝不让它静默。
		err = raw[0] != '\0' ? raw : "basisu 桥接返回失败且未给出原因";
		return {};
	}
	return take(img);
}

BcEncodeCounters& bcEncodeCounters() {
	// 函数内静态（同 assetCacheCounters / diagnostics 的先例）：namespace 作用域可变全局会被
	// ECS 护栏 R-EC4 当成"拿全局变量携带状态"点名，而这里携带的是进程内诊断计数。
	static BcEncodeCounters counters;
	return counters;
}

}  // namespace Knodax
