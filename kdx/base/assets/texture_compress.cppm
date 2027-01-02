/**
 * texture_compress —— 把解码后的 RGBA8 **压成块压缩（BC7 / BC5）的全 mip 链**（P2c，
 * 纯 CPU、零设备 ⟹ kdxbase）。
 *
 * ## 这条缝是什么（为什么单开一个模块，而不是塞进 texture_pool / texture_upload）
 *
 * `texture_pool` 判「解码与调用序」、`texture_upload` 判「分配 / barrier / 提交」，两者都已经
 * 各自成套（文件头逐条写着）。本模块判的是第三件事：**「一份 RGBA8 该编成哪种 BC、编出来的字节
 * 长什么样」**——失效形态是「编错格式 / 编错通道 / 同图两次编出不同字节」，既不在解码侧也不在
 * Vulkan 侧，且**完全不需要设备**就能测（`just test` 毫秒级）。
 *
 * 它同时是 **basisu 的唯一入口**。basisu 是 C++17 库（README 明说不支持新标准），而本仓引擎侧
 * 全是 C++23 + modules ⟹ 它的头一旦被 BMI 吸收就污染整条 import 链。所以真正的 basisu 调用住
 * `kdx/basisu_bridge.cpp`（C++17 静态库，`extern "C"`），本模块只 include 那份 C 头，
 * 对外**只暴露纯 C++ 类型**（`BcImage` 里是 `std::vector`，没有 `KdxBcImage`、没有 malloc/free）。
 *
 * ## 角色 → 格式（唯一映射表在 `bcFormatForRole`）
 *
 * | 角色 | 格式 | 传输函数 | 为什么 |
 * |---|---|---|---|
 * | baseColor | BC7 RGBA | sRGB | 颜色，硬件解码；**alpha 必须保住**（MASK 材质靠它 discard） |
 * | emissive  | BC7 RGBA | sRGB | 同上（颜色） |
 * | orm       | BC7 RGBA | UNORM | 三个线性数据通道，sRGB 解码会污染数值（批次 ③a G-buffer 实证） |
 * | normal    | BC5 RG   | UNORM | 只有两个自由度：BC5 存 RG、Z 由 shader `decodeTangentNormal` 重建（零 shader 改动） |
 *
 * 🔴 **BC5 的通道约定只写在桥接层一处**：basisu 的 `cTFBC5_RG` 取 R 作 X、**A** 作 Y，而 glTF
 * 法线贴图的 Y 在 G ⟹ 重排（`R=src.R, A=src.G`）由 `kdxBasisuEncodeBc5` 内部做，调用方给
 * glTF 原样像素。**调用方再排一遍 = 双重排 = X 变成 Y**，且画面只会"稍微不对"，最难归因。
 *
 * ## 确定性（缓存校验和的前提）
 *
 * 同一份输入字节两次编码必须**逐字节相同**，否则 `asset_cache:bc` 的 payload 校验和每次启动都
 * 不匹配 ⟹ 每次都判"坏文件"、每次重建，缓存退化成纯负担。实测（`/tmp/opencode/bbtest` 跑
 * 1024² 梯度图，BC7/BC5 各连编两次）= IDENTICAL。basisu 的 `cFlagThreaded` 只并行**逐块**编码、
 * 块之间无数据依赖，故线程数不影响输出字节。
 */
export module texture_compress;

import kdxstd;

namespace Knodax {

/**
 * 纹理的**语义角色**（glTF 四类贴图）。它决定 BC 格式与传输函数，也决定要不要保 alpha。
 *
 * 为什么不是现成的 `bool linear`：linear 只分"要不要 sRGB 解码"，而 BC 化之后还需要第二个
 * 自由度（normal 走 BC5、其余走 BC7）。一个布尔表达不了三态，硬凑两个布尔 = 四种组合里有一种
 * 不存在，而编译器不会拦。
 */
export enum class TextureRole : uint32_t {
	baseColor = 0,  ///< baseColorTexture（sRGB，MASK 材质要 alpha）
	normal = 1,     ///< normalTexture（线性，BC5 RG）
	orm = 2,        ///< metallicRoughnessTexture（线性，BC7 RGBA）
	emissive = 3,   ///< emissiveTexture（sRGB）
};

/** 角色是否线性数据纹理（未压缩路径的 sRGB/UNORM 选择，与 `bcFormatForRole` 同一张表派生）。 */
export constexpr bool roleIsLinear(TextureRole role) {
	return role == TextureRole::normal || role == TextureRole::orm;
}

/**
 * BC 目标格式（**逐值等于** C 头的 `KDX_BC_FORMAT_*`，实现分区 static_assert 钉住）。
 * 刻意不直接 include C 头进接口：那会让每个 importer 的 BMI 里都出现一个 C 结构体。
 */
export enum class BcFormat : uint32_t {
	bc7 = 0,  ///< BC7 RGBA（16B / 4×4 像素）
	bc5 = 1,  ///< BC5 RG（16B / 4×4 像素）
};

/** `bcFormatForRole` 的产物：格式 + 是否按 sRGB 编码。 */
export struct BcFormatSpec {
	BcFormat format = BcFormat::bc7;
	bool srgb = false;  ///< true = 输入是 sRGB 颜色（basisu 用感知色差 + sRGB 加权生成 mip）
};

/**
 * 角色 → BC 格式与传输函数（**唯一映射点**，文件头那张表的代码形态）。
 * @param role 纹理语义角色
 * @return 格式 + sRGB 标志
 */
export constexpr BcFormatSpec bcFormatForRole(TextureRole role) {
	switch (role) {
		case TextureRole::baseColor:
			return {BcFormat::bc7, true};
		case TextureRole::emissive:
			return {BcFormat::bc7, true};
		case TextureRole::orm:
			return {BcFormat::bc7, false};
		case TextureRole::normal:
			return {BcFormat::bc5, false};
	}
	__builtin_unreachable();  // 穷尽 switch 不写 default（AGENTS 哲学 §4，-Wcovered-switch-default）
}

/**
 * mip 级数上限（与 C 头 `KDX_BC_MAX_LEVELS` **同值**，等式由实现分区的 static_assert 钉住——
 * 接口刻意不 include 那份 C 头，否则每个 importer 的 BMI 里都会多出一个 C 结构体）。
 * 16384² 的链是 15 级，留一级余量。
 */
export constexpr uint32_t kBcMaxLevels = 16;

/** 每个 BC block 的字节数（BC7/BC5 都是 16B / 4×4 像素）。 */
export constexpr uint32_t kBcBlockBytes = 16;

/**
 * 一块**连续全 mip 链**的 BC 数据（值语义、可拷贝、可进 `std::optional`）。
 *
 * 每级字节数 = `levelBlocks[level] * 16`，级间紧排无 padding；`levelOffset` 就是
 * `vkBufferImageCopy::bufferOffset` 要的值（上传侧不再算第二遍）。
 */
export struct BcImage {
	std::vector<uint8_t> blocks;                        ///< 全 mip 链（连续）
	uint32_t width = 0;                                 ///< level 0 宽
	uint32_t height = 0;                                ///< level 0 高
	uint32_t levels = 0;                                ///< mip 级数
	BcFormat format = BcFormat::bc7;                    ///< 块格式
	std::array<uint64_t, kBcMaxLevels> levelOffset{};   ///< 每级字节偏移
	std::array<uint32_t, kBcMaxLevels> levelBlocks{};   ///< 每级 block 数

	/** 该级字节数（越界 = 0，调用方的循环上界是 levels）。 */
	[[nodiscard]] uint32_t levelBytes(uint32_t level) const {
		return level < levels ? levelBlocks[level] * kBcBlockBytes : 0u;
	}
};

/**
 * RGBA8 → BC 全 mip 链（按 `spec` 选 BC7/BC5 与 sRGB）。
 *
 * 失败口径 = `nullopt` + `err` 填原因（**不抛**：调用方要 warn 一次然后回退未压缩路径，
 * 而不是让一次编码失败把启动带走）。失败时 `err` 一定非空——空 err + nullopt 是"该出声
 * 没出声"，实现分区里逐条检查过。
 * @param rgba 源像素（w×h×4B，top-down；normal 给 glTF 原样，重排在桥里）
 * @param w/h 尺寸
 * @param spec 格式 + sRGB（`bcFormatForRole` 的产物）
 * @param[out] err 失败原因（成功时不写）
 * @return BC 图；失败 → nullopt
 */
export [[nodiscard]] std::optional<BcImage> encodeBc(const uint8_t* rgba, uint32_t w, uint32_t h,
	BcFormatSpec spec, std::string& err);

/**
 * 一次启动的 BC 编码读数（`纹理编码:` 汇总行的数据源）。
 *
 * 🔴 与 `AssetCacheCounters`（解码缓存）**刻意分开**：那是"省了几次解码"，这是"压了几张图、
 * 花了多少秒"。混成一个数，冷跑的编码耗时就会被读成缓存读盘，两种口径都没了。
 */
export struct BcEncodeCounters {
	uint64_t bc7Textures = 0;   ///< 最终以 BC7 入库的纹理张数（含缓存命中）
	uint64_t bc5Textures = 0;   ///< 最终以 BC5 入库的纹理张数（含缓存命中）
	uint64_t encodes = 0;       ///< 实际调用编码器的次数（= 未命中缓存的张数）
	uint64_t fallbacks = 0;     ///< 编码失败 / 设备不支持 ⟹ 回退未压缩的张数
	double encodeSeconds = 0;   ///< 编码器墙钟累计（秒）——冷跑的主读数
};

/** 本次启动的 BC 编码计数（可写引用，只由本模块与 texture_pool 递增）。 */
export BcEncodeCounters& bcEncodeCounters();

}  // namespace Knodax
