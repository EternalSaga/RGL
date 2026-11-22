module;
#include <fmt/format.h>
#include <chrono>             // env hdr 重投影耗时日志（GMF 例外清单成员）
#include <glm/glm.hpp>        // 重投影向量/角度数学（clamp/mix 核心面）
#include <glm/gtc/packing.hpp>  // packHalf2x16（RGBA16F 半精度打包）
#include <glm/gtc/type_ptr.hpp>  // make_vec3（源图 float 指针 → vec3）
export module texture_pool;

import rlstd;
import rlvk;  // vk::Format（env faces 回落 SH 的 sRGB 口径判据，2026-10-21）
import rllogger;
import env_sh;  // env SH 投影纯数学（债-141 工作包 1，rlbase）：cubeFaceDir / projectRadianceSH9 / projectFacesSH9 / srgb 查表已搬出，此处只留调用点
import image_codec;  // 图片解码（PNG/JPEG → RGBA8，替代旧 stb_image）
import asset_cache;  // 资产衍生产物的磁盘缓存（P2a 纹理解码 + P2b 环境重投影 + P2c BC 压缩，rlbase）：键 = 源字节内容哈希
import texture_compress;  // P2c：TextureRole / bcFormatForRole / encodeBc（RGBA8 → BC7/BC5 全 mip 链）
import texture_upload;     // bcFormatForVk / bcFormatSupported / uploadTextureBc（BC 上传路径）
import diagnostics;  // texture_force_* 诊断单例（configs/diagnostics.lua）
import vkerror;
import vk_device;
import vk_resources;
import sampler_library;  // mip-gen 供给透传（架构债务续账步骤 4a/4b）
import environment;  // env 服务透传（架构债务续账步骤 3）
import asset_table;
import gltf_loader;
import model_types_generated;

namespace RGL {

// 纹理公共 API（启动期一次性）：纹理解码（image_codec：libpng/libjpeg，2026-09-11 替代
// stb_image）+ 白纹理契约 + 模型纹理批量上传 + env cubemap 文件加载。2026-09-02 拆为薄壳：
// GPU 上传核心（uploadTexture/uploadCubeMap，linear staging → optimal 拷贝 + mipmap 链
// blit，~530 行）在 texture_upload 模块；本模块只管"解码/校验/调用序契约/去重"。
//
// 批次 1 重构（2026-08-28）：原 TexturePool 类持有资产 + 描述符存储（main 局部对象 = UAF
// 根因：块尾析构第 0 帧前释放纹理 BO，git:docs/archive/heap_texture_research.md §12.6）。现为无状态
// 工具函数，注册产物（TextureAsset）落 main 装配层持有的 AssetTable（所有权规则
// §12.7 ① 在此首次落地）；共享 sampler 同步移入 SamplerLibrary::ensureShared。


/**
 * DIAG texture_force_* 近邻强制上采（loadEmbedded 抽出）：任一边 < target 时放大到
 * target×target（nearest；forceWhite 时全白填充，否则逐目标像素取源最近邻）。
 * @param rgba 源像素（w×h×4B，已解码）
 * @param w 源宽
 * @param h 源高
 * @param target 目标边长（>0）
 * @param forceWhite true = 输出全白（跳过采样）
 * @return target×target×4B 像素缓冲
 */
static std::vector<uint8_t> forceUpsampleNearest(const uint8_t* rgba, uint32_t w, uint32_t h,
	uint32_t target, bool forceWhite) {
	std::vector<uint8_t> up(static_cast<size_t>(target) * target * 4,
		forceWhite ? 255 : 0);
	if (forceWhite)
		return up;
	for (uint32_t y = 0; y < target; ++y)
		for (uint32_t x = 0; x < target; ++x) {
			const uint8_t* s = rgba + (static_cast<size_t>(y * h / target) * w + x * w / target) * 4;
			std::copy_n(s, 4, up.data() + static_cast<size_t>(y) * target * 4 + x * 4);
		}
	return up;
}

/**
 * 诊断门是否要求**整条绕开 BC**（三枚 `texture_force_*` 任一开着）。
 *
 * 🔴 为什么 BC 这一层必须绕、而 P2a 解码缓存那一层不用绕：解码缓存的写盘发生在诊断门**之前**、
 * 存的是纯解码产物 ⟹ 诊断图污染不了它（`asset_cache.cppm` 文件头那条）。而 BC 这层的输入是
 * **诊断门之后的图**（force_size 上采过 / force_white 填过），键却仍是**源字节**哈希 ⟹ 不绕
 * 就会把"白图编出来的 BC"存进源字节那个条目里，关掉诊断门后照样命中，且没有任何一条日志会说
 * 这件事。绕开的代价 = 诊断跑要付一遍全量编码（冷档 ≈9 s），而诊断档本来就不是快档。
 */
static bool textureDiagActive() {
	const uint32_t target = diagnostics().textureForceSize;
	return target > 0 || diagnostics().textureForceWhite || diagnostics().textureForceUnorm;
}

/**
 * 源像素 = P2a 解码缓存命中，或解码 + 写盘（两条出口不合并：读不到缓存 ≠ 解不开图）。
 * @param data 源图片字节（glb buffer view span）
 * @param size 字节数
 * @param key 源字节内容键
 * @param name 纹理名（仅日志用）
 * @return 解码结果；**解码**失败 → nullopt（调用方返回 TextureDecodeFailed）
 */
static std::optional<DecodedImage> sourcePixels(const uint8_t* data, size_t size,
	const AssetCacheKey& key, const char* name) {
	if (auto cached = assetCacheLoad(key, name))
		return cached;
	auto image = decodeRgba8(data, size);
	if (!image)
		return {};
	assetCacheStore(key, *image, name);  // 失败只 warn 不阻断：缓存是加速器，不是依赖
	return image;
}

/**
 * BC 磁盘缓存条目 → 上传输入（纯形态转换）。
 *
 * 为什么缓存侧不直接存 `BcImage`：那是**编码器的产物类型**，让磁盘容器分区 include 它就把两件
 * 不相干的事焊在一起（缓存只管字节与身份，不管字节是谁编的）。
 * @param entry 已逐字段校验过的缓存条目
 * @param format 目标格式（取自键；entry 里的 format 已在头部核对过等于键）
 * @return 上传侧输入
 */
static BcImage bcImageOf(const BcCacheEntry& entry, BcFormat format) {
	BcImage out;
	out.blocks = entry.blocks;
	out.width = entry.info.width;
	out.height = entry.info.height;
	out.levels = entry.info.levels;
	out.format = format;
	out.levelOffset = entry.info.levelOffset;
	out.levelBlocks = entry.info.levelBlocks;
	return out;
}

/**
 * 源像素 alpha 的 256 桶直方图 + 1B/texel 平面（M1b 对拍与烘焙自检要的第二份数据）。
 *
 * 🔴 **永远从源像素算，绝不从 BC 解码结果算**：判据要回答的是"资产原本长什么样"，拿压缩后的
 * 副本去判"压缩有没有改变 alpha-test 的判定"是恒真（同 asset_cache 文件头那条纪律）。
 * 只给 MASK 材质引用的纹理开：一遍扫描 1024² 约 1 ms，全量开 bistro 要多花几百毫秒。
 */
static void fillAlphaProbe(const uint8_t* rgba, uint32_t w, uint32_t h,
	std::array<uint32_t, 256>& hist, std::vector<uint8_t>& plane) {
	const size_t px = static_cast<size_t>(w) * h;
	plane.resize(px);
	for (size_t i = 0; i < px; ++i) {
		const uint8_t a = rgba[i * 4u + 3u];
		plane[i] = a;
		++hist[a];
	}
}

/** 记一笔"这张最终以 BCx 入库"（`纹理编码:` 汇总行的 BC7/BC5 张数，命中与现编都算）。 */
static void countBcUpload(BcFormat format) {
	auto& counters = bcEncodeCounters();
	if (format == BcFormat::bc5)
		counters.bc5Textures++;
	else
		counters.bc7Textures++;
}

/** BC 上传的公共收尾：计数 + 调 uploadTextureBc + 失败 warn（两条路共用同一段，不各写一遍）。 */
static std::optional<uint32_t> finishBcUpload(RGL::Resources& resources, RGL::AssetTable& assets,
	RGL::DeviceContext& device, const BcImage& bc, vk::Format vkFormat, BcFormatSpec spec,
	const char* name, const std::array<uint32_t, 256>& alphaHist, bool wantAlphaHist,
	std::vector<uint8_t> alphaPlane) {
	countBcUpload(spec.format);
	auto uploaded = uploadTextureBc(resources, assets, device, bc, vkFormat, name, alphaHist,
		wantAlphaHist, std::move(alphaPlane));
	if (uploaded)
		return *uploaded;
	if (auto* logger = RLLogger::getInstance())
		logger->warn("纹理: {} BC 上传失败（{}），回退未压缩路径", name, uploaded.error().describe());
	return {};
}

/**
 * BC 缓存**命中**这一条（loadEmbedded 的两条 BC 出口之一）。
 *
 * 命中路径上 alphaHist 是**空**的（没解码就算不出直方图）——这正是 loadEmbedded 对 MASK 纹理
 * 强制解码的原因：判据在这里断掉比多读 4 MB 贵得多（逐条 → loadEmbedded 头注释）。
 * @param cached 缓存条目（调用方只 load 一次，见 loadEmbedded）
 * @return 纹理资产 id；nullopt = 回退未压缩
 */
static std::optional<uint32_t> bcUploadFromCache(RGL::Resources& resources,
	RGL::AssetTable& assets, RGL::DeviceContext& device, const BcCacheEntry& cached,
	BcFormatSpec spec, vk::Format vkFormat, const char* name, bool wantAlphaHist) {
	return finishBcUpload(resources, assets, device, bcImageOf(cached, spec.format), vkFormat,
		spec, name, {}, wantAlphaHist, {});
}

/**
 * BC 缓存**未命中**这一条：编码 → 写缓存 → 上传。
 *
 * 两种不走 BC：① 设备不支持目标格式（查 `getFormatProperties` 的 sampled + transferDst，缺一条
 * 都不试——编码是这条路径上最贵的一步，不支持就别白编 199 张）；② **编码失败**（🔴 不写缓存：
 * 把坏编码写进缓存 = 一次失败永久化成错误产物，而它的症状是"画面糊"不是"报错"）。两者都只
 * warn **一次**（405 张各报一条会把启动日志淹掉，而它们自始至终是同一条原因），计数照常进
 * `纹理编码:` 行。
 * @return 纹理资产 id；nullopt = 回退未压缩
 */
static std::optional<uint32_t> bcEncodeAndUpload(RGL::Resources& resources,
	RGL::AssetTable& assets, RGL::DeviceContext& device, const BcCacheKey& key, BcFormatSpec spec,
	vk::Format vkFormat, const DecodedImage& pixels, const char* name, bool wantAlphaHist) {
	auto* log = RLLogger::getInstance();
	if (!bcFormatSupported(device, spec)) {
		static bool warnedUnsupported = false;
		if (!warnedUnsupported && log) {
			warnedUnsupported = true;
			log->warn("纹理: 设备不支持 BC 格式（optimalTiling 缺 sampled/transferDst，"
				"format={}），本次启动全部走未压缩路径", static_cast<uint32_t>(vkFormat));
		}
		bcEncodeCounters().fallbacks++;
		return {};
	}
	std::array<uint32_t, 256> alphaHist{};
	std::vector<uint8_t> alphaPlane;
	if (wantAlphaHist)
		fillAlphaProbe(pixels.rgba.data(), pixels.width, pixels.height, alphaHist, alphaPlane);
	std::string err;
	auto bc = encodeBc(pixels.rgba.data(), pixels.width, pixels.height, spec, err);
	if (!bc) {
		static bool warnedEncode = false;
		if (!warnedEncode && log) {
			warnedEncode = true;
			log->warn("纹理: {} BC 编码失败（{}），本次启动其余失败只计数不再逐张点名", name, err);
		}
		bcEncodeCounters().fallbacks++;
		return {};  // 🔴 不写缓存（见函数头）
	}
	BcCacheInfo info;
	info.width = bc->width;
	info.height = bc->height;
	info.levels = bc->levels;
	info.format = static_cast<uint32_t>(bc->format);
	info.role = key.role;
	info.levelOffset = bc->levelOffset;
	info.levelBlocks = bc->levelBlocks;
	info.alphaHist = alphaHist;
	bcCacheStore(key, info, bc->blocks, name);
	return finishBcUpload(resources, assets, device, *bc, vkFormat, spec, name, alphaHist,
		wantAlphaHist, std::move(alphaPlane));
}

/**
 * 走 BC 路径上传（loadEmbedded 的唯一 BC 出口；返回 nullopt = **回退未压缩路径**）。
 *
 * 只做选路：命中 → `bcUploadFromCache`，未命中 → `bcEncodeAndUpload`。两条路的失效形态、
 * 计数口径与日志文案都不同轴（逐条 → 各自的函数头），混在一起时认知复杂度只是症状。
 *
 * @param cached BC 缓存探测结果（**调用方只 load 一次**——两次 load 会把同一次未命中计成两次，
 *   汇总行的"未命中"就不是个数了）
 * @param pixels 源像素；`nullopt` = 这次没解码（只有命中时才可能成功）
 */
static std::optional<uint32_t> bcUpload(RGL::Resources& resources, RGL::AssetTable& assets,
	RGL::DeviceContext& device, const BcCacheKey& key, BcFormatSpec spec, vk::Format vkFormat,
	const std::optional<BcCacheEntry>& cached, const std::optional<DecodedImage>& pixels,
	const char* name, bool wantAlphaHist) {
	if (cached)
		return bcUploadFromCache(resources, assets, device, *cached, spec, vkFormat, name,
			wantAlphaHist);
	if (!pixels)
		return {};  // 未命中又没像素 ⟹ 交给调用方解码后重来（本函数不自己解码，保持单一职责）
	return bcEncodeAndUpload(resources, assets, device, key, spec, vkFormat, *pixels, name,
		wantAlphaHist);
}

/**
 * 源像素（P2a 缓存 → 解码），**解不开就返回 Error**（loadEmbedded 里这条出口出现三次，
 * 抽出来免得第四次把错误码或文案写歪）。
 * @param data 源图片字节
 * @param size 字节数
 * @param key 源字节内容键
 * @param name 纹理名（错误文案用）
 * @return 解码结果；解码失败 → TextureDecodeFailed
 */
static std::expected<DecodedImage, Error> requirePixels(const uint8_t* data, size_t size,
	const AssetCacheKey& key, const char* name) {
	if (auto image = sourcePixels(data, size, key, name))
		return *image;
	return std::unexpected(Error{ErrorCode::TextureDecodeFailed,
		fmt::format("image_codec decode failed: {}", name)});
}

/**
 * **诊断档**的 loadEmbedded（三枚 `texture_force_*` 任一开着时走这条；BC 整条不碰）。
 *
 * 【为什么单独成一个函数，而不是 loadEmbedded 里的一个 if】这两条路的**缓存语义是相反的**：
 * 现行档「BC 不读不写、P2a 照用」，诊断档「P2a 照用、BC 整个不存在」。把它们写在同一个函数体
 * 里，下一个人加缓存层时只会看到一条主干，很容易把新缓存接到诊断分支上——那正是
 * `texture_force_white` 编出一张白 BC 存进源字节键的那类事故。分开写，两条路各自一眼看完。
 *
 * DIAG（configs/diagnostics.lua texture_force_*，原 TEXTURE_FORCE_* env 2026-09-08 转配置）：
 *   texture_force_size=N   近邻缩放强制 N×N（测尺寸阈值）
 *   texture_force_white    全白填充（测"均匀内容不 fault"假设）
 *   texture_force_unorm    强制 UNORM 上传（格式侧，在 uploadTexture 里生效）
 */
static std::expected<uint32_t, Error> loadEmbeddedDiag(RGL::Resources& resources,
	RGL::SamplerLibrary& samplers, RGL::AssetTable& assets, RGL::DeviceContext& device,
	const uint8_t* data, size_t size, const AssetCacheKey& key, TextureRole role,
	const char* name, bool wantAlphaHist) {
	auto image = sourcePixels(data, size, key, name);
	if (!image) {
		return std::unexpected(Error{ErrorCode::TextureDecodeFailed,
			fmt::format("image_codec decode failed: {}", name)});
	}
	const uint32_t w = image->width;
	const uint32_t h = image->height;
	uint8_t* rgba = image->rgba.data();
	const bool linear = roleIsLinear(role);
	const uint32_t target = diagnostics().textureForceSize;
	const bool forceWhite = diagnostics().textureForceWhite;
	if (target > 0 && (w < target || h < target)) {
		auto up = forceUpsampleNearest(rgba, w, h, target, forceWhite);
		return uploadTexture(resources, samplers, assets, device, up.data(), target, target,
			linear, name, wantAlphaHist);
	}
	if (forceWhite) {
		std::fill(rgba, rgba + static_cast<size_t>(w) * h * 4, 255);
	}
	return uploadTexture(resources, samplers, assets, device, rgba, w, h, linear, name,
		wantAlphaHist);
}

/**
 * glb 内嵌图（buffer view byte span）→ 纹理资产 id；解码强制 RGBA8 4 通道（image_codec，
 * 替代旧 stb_image）。
 *
 * ## 两层磁盘缓存在这条路径上**串联**（顺序是承重的）
 *
 * - **P2a 解码缓存**（`asset_cache:impl`）：键 = 源字节内容哈希，命中即跳过 PNG/JPEG 解码。
 *   写盘发生在诊断门**之前**、存的是原始解码 ⟹ 三枚 `texture_force_*` 污染不了它，也不需要绕。
 * - **P2c BC 缓存**（`asset_cache:bc`）：键 = 源字节 + 格式 + 角色，命中即**连解码都不做**
 *   （这才是省时间的来源）。未命中才回头取 P2a，再编码。
 *
 * 🔴 **BC 编码不能排在 P2a 解码缓存之前**：那样每次启动都得先拿到像素才能判断 BC 是否命中，
 * P2a 的"省解码"就被 BC 这一层吃掉了（两层都在，读数却只有一层的效果）。
 *
 * ## 诊断门开着时整条绕开 BC
 *
 * `texture_force_size` / `texture_force_white` / `texture_force_unorm` 任一非默认 ⟹ BC **不读
 * 也不写**，走原未压缩路径。逐条理由 → `textureDiagActive` 注释。绕开的是 BC，不是 P2a：
 * 诊断图照样污染不了 P2a（写盘在门之前）。
 *
 * ## 角色 → 格式
 *
 * baseColor/emissive → BC7 sRGB、orm → BC7 UNORM、normal → BC5（唯一映射点
 * `bcFormatForRole`；alpha 由 BC7 RGBA 保住，MASK 材质靠它 discard）。
 *
 * @param resources 资源层（VMA 分配器 + 资产表 + slot 分配器 + descriptor heap）
 * @param device 设备层（格式查询 / 命令池 / 队列 / fence）
 * @param data 图片字节数据（glb buffer view span）
 * @param size 数据字节数
 * @param role 语义角色（决定 sRGB/UNORM 与 BC7/BC5）
 * @param name 资产 / slot / 日志名
 * @param wantAlphaHist true = 顺带算 alpha 直方图与平面（M1b 对拍；只给 MASK 材质引用的纹理开）
 * @return 纹理资产 id；image_codec 解码失败 / 上传失败 → Error
 */
export [[nodiscard]] std::expected<uint32_t, Error> loadEmbedded(RGL::Resources& resources,
	RGL::SamplerLibrary& samplers, RGL::AssetTable& assets, RGL::DeviceContext& device,
	const uint8_t* data, size_t size, TextureRole role, const char* name,
	bool wantAlphaHist = false) {
	const bool linear = roleIsLinear(role);
	// 键 = **源字节内容**（不是路径 / mtime）。同一张图被多个 primitive、或被不同语义槽
	//（base 与 emissive 共用一图）引用时键相同 ⟹ 第二次直接命中刚落盘的文件，既不重复解码
	// 也不重复写盘。读盘失败（无文件 / 坏文件）与解码失败是两条出口，不合并（后者才返回 Error）。
	const auto key = assetCacheKey(data, size);
	if (textureDiagActive())
		return loadEmbeddedDiag(resources, samplers, assets, device, data, size, key, role, name,
			wantAlphaHist);
	const auto spec = bcFormatForRole(role);
	const auto bcKey = bcCacheKey(data, size, static_cast<uint32_t>(spec.format),
		static_cast<uint32_t>(role));
	// 🔴 **MASK 材质引用的 baseColor 不走 BC**（实测归因，不是预防性让步）：BC7 的 alpha 精度是
	// mode-dependent（cTFBC7_RGBA 对 UASTC 源可用 mode 1/2/3/5/6/7，其中 mode 5 只有 **3 bit**
	// alpha），而 bistro 的 10 张 MASK 纹理有 2.4–21.5% 的**软边** alpha（0<a<255，实测扫描
	// P2a 解码缓存的 199 张）。首跑实测：BC 化后 `MASK alpha 自检` 报 **8 条违例 / 7083 条接受
	// 射线**，首条 alpha=0.439 而 cutoff≈0.5 ⟹ 压缩误差把软边像素推过了阈值。
	//
	// 为什么不放宽那条判据：它判的是「GPU 接受了这条射线 ⟹ 纹理里这个 texel 必须不透明」，
	// 是 M1b 唯一能抓「9% 射线读错纹理」（NonUniform 索引缺失）的机器判据，也是 `just gates`
	// 第五步的 grep 目标。改成"允许 N 条"就是把它从判据降级成噪声地板，而那正是本项目最贵的
	// 「看起来已完工」形态。
	//
	// 为什么 carve-out 是对的形状：自检要的是 **CPU 副本 == GPU 里的那份**，而 BC7 之后这个
	// 等式按构造就不成立（除非在 CPU 侧再写一个 BC7 解码器——那是另一刀的工作量与风险）。
	// 代价实测很小：10 张留在 RGBA8 = 56 MB / 1061 MB（**5.3%**），显存收益仍拿到 94.7%。
	// 同一条理由也顺带保住了 `just imgqa shadow-cutout`（阴影镂空采的正是这张 alpha）。
	const bool maskAlpha = role == TextureRole::baseColor && wantAlphaHist;
	// BC 缓存**只 load 一次**（两次 load 会把一次未命中计成两次，汇总行的"未命中"就不是个数了）。
	const auto cached = maskAlpha ? std::optional<BcCacheEntry>{} : bcCacheLoad(bcKey, name);
	// 命中这条快路**一个像素都不解**——这才是 P2c 省启动时间的来源（未命中才回头吃 P2a 缓存）。
	std::optional<DecodedImage> pixels;
	if (!cached) {
		auto decoded = requirePixels(data, size, key, name);
		if (!decoded)
			return std::unexpected(std::move(decoded).error());
		pixels = std::move(*decoded);
	}
	if (!maskAlpha) {
		if (auto id = bcUpload(resources, assets, device, bcKey, spec, bcFormatForVk(spec),
				cached, pixels, name, wantAlphaHist))
			return *id;
		if (!pixels) {  // 命中但 BC 上传失败 ⟹ 回退未压缩需要像素，现在补
			auto decoded = requirePixels(data, size, key, name);
			if (!decoded)
				return std::unexpected(std::move(decoded).error());
			pixels = std::move(*decoded);
		}
	}
	return uploadTexture(resources, samplers, assets, device, pixels->rgba.data(),
		pixels->width, pixels->height, linear, name, wantAlphaHist);
}

/**
 * 1×1 白纹理（无纹理/无 uv primitive 的共用特例，D4）。
 * 幂等（纹理首槽 = 白，调用序契约：先于任何图片纹理取；已存在纹理资产 → 直接返回 0）。
 * 布局契约断言（段隔离后）：白纹理 slot = Resources 纹理段首槽（纹理段起点固定，运行时段
 * 辅助槽不再插入纹理段；几何段容量与纹理段起点由 Resources 统一维护）。
 * @param resources 资源层（资产表 + slot 分配器 + descriptor heap + VMA 分配器）
 * @param device 设备层
 * @return 白纹理资产 id（= 0，纹理首槽）
 * @note 布局漂移抛 runtime_error（"heap slot layout drift"）
 */
export uint32_t ensureWhiteTexture(RGL::Resources& resources, RGL::SamplerLibrary& samplers,
	RGL::AssetTable& assets, RGL::DeviceContext& device) {
	if (assets.textureSize() > 0)
		return 0;  // 首个纹理资产 = 白（调用序契约）
	const uint8_t rgba[4] = {255, 255, 255, 255};
	// 白纹理走 sRGB 路：(1,1,1,1) 是 sRGB 解码不动点（采样后仍 1），base/orm 回落共用
	auto result = uploadTexture(resources, samplers, assets, device, rgba, 1, 1, false, "texture.white");
	if (!result)
		throw std::runtime_error(fmt::format("white texture: {}", result.error().describe()));
	const uint32_t expected = resources.segmentBegin(RGL::SlotSegment::Texture);
	const uint32_t slot = assets.getTexture(*result).heapSlot;
	if (slot != expected)
		throw std::runtime_error(fmt::format(
			"heap slot layout drift: texture.white (slot {} != expected {})", slot, expected));
	return *result;
}

/**
 * 模型纹理上传产物（Phase 8 批次 ③a；③ 扩 emissive）：per-primitive 纹理资产 id 四元组，
 * 四向量均与 model.primitives 下标对齐（供管线烘焙 binding 1/6/7/8 + registerScene 材质注册消费）：
 *   base     = baseColorTexture image（无纹理/无 uv → 白纹理）
 *   normal   = material.normalTexture image（无 normal 贴图/无 uv → 中性法线纹理，
 *              (0.5,0.5,1,1) flip-G 解码不动点，shader 端零特判）
 *   orm      = pbrMetallicRoughness.metallicRoughnessTexture image（glTF ORM 约定
 *              R=Occlusion/G=Roughness/B=Metalness；无贴图/无 uv → 白纹理 orm=(1,1,1,1)，
 *              metallic/roughness 回落材质 factor）
 *   emissive = material.emissiveTexture image（Phase 8 ③：无贴图/无 uv → 白纹理；白×
 *              emissiveFactor，factor=0 时该项恒黑 = 不发光正确）
 */
export struct ModelTextureIds {
	std::vector<uint32_t> base;
	std::vector<uint32_t> normal;
	std::vector<uint32_t> orm;
	std::vector<uint32_t> emissive;  // Phase 8 ③：emissiveTexture（binding 8，白纹理回落）
};

/**
 * 1×1 中性法线纹理（Phase 8 批次 ③a：无 normal 贴图的 primitive 回落槽，RGBA8
 * (128,128,255,255) = (0.5,0.5,1,1)）：是 shader "flip-G 后 *2-1" 解码（normalmap.slang
 * decodeNormalDx）的不动点（flip 后仍 (0.5,0.5) → (0,0) → z=1），导数 TBN 退化时亦回落
 * 顶点法线——无 normal 贴图的 primitive 绑它 = shader 路径单一。
 * 幂等（调用序契约：紧随 ensureWhiteTexture——纹理第 2 槽；textureSize() > 1 = 已建，
 * 直接返回 1）。
 * @param resources 资源层（资产表 + slot 分配器 + descriptor heap + VMA 分配器）
 * @param device 设备层
 * @return 中性法线纹理资产 id（= 1，纹理第 2 槽）
 * @note 调用序违例（白纹理未先建）抛 runtime_error
 */
export uint32_t ensureNeutralNormalTexture(RGL::Resources& resources, RGL::SamplerLibrary& samplers,
	RGL::AssetTable& assets, RGL::DeviceContext& device) {
	if (assets.textureSize() > 1)
		return 1;  // 已建（幂等；调用序契约保证第 2 纹理槽 = 中性法线）
	if (assets.textureSize() != 1)
		throw std::runtime_error("heap slot layout drift: 中性法线纹理须紧随白纹理（调用序契约）");
	const uint8_t rgba[4] = {128, 128, 255, 255};
	// 中性法线 = 线性数据纹理（UNORM）：sRGB 解码会把 (0.5,0.5,1) 变成 (0.216,0.216,1)，
	// 破坏 flip-G 解码不动点契约
	auto result = uploadTexture(resources, samplers, assets, device, rgba, 1, 1, true, "texture.normal.neutral");
	if (!result)
		throw std::runtime_error(fmt::format("neutral normal texture: {}", result.error().describe()));
	return *result;
}

/**
 * 单类纹理上传（Phase 8 批次 ③a 自 uploadModelTextures 拆出）：image 下标 → 纹理资产
 * id（cache 按 image 下标去重，同图不重复上传）；无 image（下标 -1）/ 无内嵌数据
 *（多 buffer .gltf 不支持，warn）→ fallback id。
 * @param resources 资源层
 * @param device 设备层
 * @param model 已解析 glTF 模型（images 内嵌数据）
 * @param imageIndex image 下标（-1 = 无此类贴图）
 * @param role 语义角色（normal/orm = 线性数据纹理；同时决定 BC 目标格式 → `bcFormatForRole`）
 * @param cache image 下标 → 纹理资产 id 去重缓存（base/normal/orm 各自独立）
 * @param fallback 无贴图回落 id（白 / 中性法线）
 * @param primitiveIndex 请求 primitive 下标（仅 warn 日志用）
 * @param wantAlphaHist true = 顺带算 alpha 直方图（M1b 对拍；调用方按 image 下标预先判定，
 *   不看 cache 命中与否——同一张图被 MASK 与非 MASK 共用时结果不能取决于谁先上传）
 * @return 纹理资产 id（回落 = fallback）；解码/上传失败 → Error
 */
static std::expected<uint32_t, Error> uploadImageSlot(RGL::Resources& resources, RGL::SamplerLibrary& samplers,
	RGL::AssetTable& assets, RGL::DeviceContext& device, const RGL::GltfModel& model, int imageIndex,
	TextureRole role,
	std::map<int, uint32_t>& cache, uint32_t fallback, size_t primitiveIndex,
	bool wantAlphaHist = false) {
	if (imageIndex < 0)
		return fallback;
	auto cached = cache.find(imageIndex);
	if (cached != cache.end())
		return cached->second;
	const auto& image = model.images[imageIndex];
	if (image.data.empty()) {
		auto* logger = RLLogger::getInstance();
		if (logger)
			logger->warn("纹理: image {} 无内嵌数据（多 buffer .gltf 不支持），primitive {} 用回落纹理",
				imageIndex, primitiveIndex);
		return fallback;
	}
	auto textureResult = loadEmbedded(resources, samplers, assets, device,
		image.data.data(), image.data.size(), role,
		fmt::format("texture.image.{}", imageIndex).c_str(), wantAlphaHist);
	if (!textureResult)
		return std::unexpected(std::move(textureResult).error());
	cache[imageIndex] = *textureResult;
	return *textureResult;
}

/** 单槽上传：失败 → unexpected；成功 → 写入 out 并返回。 */
std::expected<void, Error> uploadOneSlot(std::expected<uint32_t, Error>& r, uint32_t& out) {
	if (!r)
		return std::unexpected(std::move(r).error());
	out = *r;
	return {};
}

/**
 * 打**一条** BC 汇总（照 `纹理缓存:` 那行的风格）：
 * `纹理编码: BC7 x 张 / BC5 x 张 / 编码 X s / 读盘 Y s`，随后把两份计数清零。
 *
 * 🔴 两份计数（`bcEncodeCounters` / `bcCacheCounters`）**各读各的、绝不合并**：`编码` 是编码器
 * 墙钟（冷跑的主读数，热跑恒为 0），`读盘` 是 BC 缓存命中读盘墙钟（热跑的主读数）。合成一个数
 * 就等于把"这次启动到底在忙什么"这个问题问不出答案。
 * `本次编码` / `回退` / `损坏` 三段只在非零时出现：正常热跑的读数形状与任务书口径逐字一致。
 */
static void logBcEncodeSummary() {
	auto& enc = bcEncodeCounters();
	auto& cache = bcCacheCounters();
	if (enc.bc7Textures + enc.bc5Textures + enc.encodes + enc.fallbacks == 0)
		return;  // 一张 BC 都没走（诊断门开着 / 极小场景）——不出声
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	std::string line = fmt::format("纹理编码: BC7 {} 张 / BC5 {} 张 / 编码 {:.2f} s / 读盘 {:.2f} s",
		enc.bc7Textures, enc.bc5Textures, enc.encodeSeconds, cache.readSeconds);
	if (enc.encodes > 0)
		line += fmt::format(" / 本次编码 {} 张", enc.encodes);
	if (enc.fallbacks > 0)
		line += fmt::format(" / 回退未压缩 {} 张", enc.fallbacks);
	if (cache.corrupt > 0)
		line += fmt::format(" / BC 缓存损坏 {}", cache.corrupt);
	logger->info("{}", line);
	enc = {};
	cache = {};
}

/** 上传完成后打统计日志（带纹理的 primitive 计数）。 */
void logModelTextureStats(const RGL::AssetTable& assets, const ModelTextureIds& ids,
	uint32_t whiteId, uint32_t neutralNormalId, size_t n) {
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	const uint32_t textureCount = assets.textureSize();
	uint32_t basePrims = 0, normalPrims = 0, ormPrims = 0, emissivePrims = 0;
	for (size_t i = 0; i < n; ++i) {
		if (ids.base[i] != whiteId) basePrims++;
		if (ids.normal[i] != neutralNormalId) normalPrims++;
		if (ids.orm[i] != whiteId) ormPrims++;
		if (ids.emissive[i] != whiteId) emissivePrims++;
	}
	logger->info("textures: {} 资产（白 + 中性 normal + {} 图片），{}/{} primitive 带 base / "
		"{} normal / {} orm / {} emissive",
		textureCount, textureCount - 2, basePrims, n, normalPrims, ormPrims, emissivePrims);
	// 解码缓存的汇总读数（照上面那行的风格，一条；每张图一行的话启动日志要被刷掉 405 行）
	logAssetCacheSummary();
	logBcEncodeSummary();
}

/**
 * 模型纹理上传（批次 1：main.cpp 循环迁入；Phase 8 批次 ③a 扩三元组 base/normal/orm；
 * ③ 再扩 emissive 成四元组）：模型顶点槽分配完（importer）后调用——先取白纹理 + 中性法线
 * 纹理，再按 primitive 的 baseColorTexture/normalTexture/metallicRoughnessTexture/
 * emissiveTexture 分别加载（四类各自独立 image 下标去重缓存，同图不重复上传）；无纹理/无 uv
 * → 各自回落（白 / 中性法线 / 白 / 白）。
 * 返回 ModelTextureIds（四向量与 model.primitives 下标对齐，供管线烘焙 binding 1/6/7/8 +
 * registerScene 材质注册消费）。
 * @param resources 资源层
 * @param device 设备层
 * @param model 已解析 glTF 模型（primitives 的四个 TextureIndex/hasUv + images 内嵌数据）
 * @return per-primitive 纹理资产 id 四元组（与 primitives 下标对齐；回落规则见
 *   ModelTextureIds 注释）；解码/上传失败 → Error
 * @note 多 buffer .gltf（image 无内嵌数据）不支持 → warn 日志 + 该 primitive 回落
 */
export [[nodiscard]] std::expected<ModelTextureIds, Error> uploadModelTextures(
	RGL::Resources& resources, RGL::SamplerLibrary& samplers, RGL::AssetTable& assets,
	RGL::DeviceContext& device, const RGL::GltfModel& model) {
	const uint32_t whiteId = ensureWhiteTexture(resources, samplers, assets, device);
	const uint32_t neutralNormalId = ensureNeutralNormalTexture(resources, samplers, assets, device);
	const size_t n = model.primitives.size();
	ModelTextureIds ids{std::vector<uint32_t>(n, whiteId),
		std::vector<uint32_t>(n, neutralNormalId), std::vector<uint32_t>(n, whiteId),
		std::vector<uint32_t>(n, whiteId)};  // emissive 回落白（白×factor，factor=0 = 黑）
	// image 下标 → 纹理资产 id（去重）；四类贴图各自独立缓存（同 image 下标空间 =
	// model.images，但 base/normal/orm/emissive 语义独立）
	std::map<int, uint32_t> baseCache, normalCache, ormCache, emissiveCache;
	// M1b：先扫一遍"哪些 image 被 MASK 材质引用"，再决定给哪次上传算 alpha 直方图。
	// 预扫（而不是"上传时看当前 prim 是不是 MASK"）是因为 baseCache 按 image 下标去重：
	// 同一张图被 MASK 与非 MASK 共用时，先上传的那个决定一切——结果会取决于遍历序。
	std::set<int> maskImages;
	for (size_t i = 0; i < n; ++i) {
		const auto& prim = model.primitives[i];
		if (prim.alphaModeMask && prim.baseColorTextureIndex >= 0)
			maskImages.insert(prim.baseColorTextureIndex);
	}
	for (size_t i = 0; i < n; ++i) {
		const auto& prim = model.primitives[i];
		if (!prim.hasUv)
			continue;  // 无 uv = 无纹理（base 白 / normal 中性 / orm 白 / emissive 白，初值即回落）
		// 格式语义（glTF）：baseColor/emissive = sRGB（硬件解码颜色），normal/ORM = 线性数据
		//（UNORM 上传，sRGB 解码会污染数值——批次 ③a G-buffer 实证）。P2c 起这一句同时决定
		// BC 目标格式（normal → BC5、其余 → BC7），唯一映射点 = texture_compress::bcFormatForRole。
		auto r = uploadImageSlot(resources, samplers, assets, device, model, prim.baseColorTextureIndex,
			TextureRole::baseColor, baseCache, whiteId, i, maskImages.contains(prim.baseColorTextureIndex));
		if (auto e = uploadOneSlot(r, ids.base[i]); !e) return std::unexpected(std::move(e).error());
		r = uploadImageSlot(resources, samplers, assets, device, model, prim.normalTextureIndex,
			TextureRole::normal, normalCache, neutralNormalId, i);
		if (auto e = uploadOneSlot(r, ids.normal[i]); !e) return std::unexpected(std::move(e).error());
		r = uploadImageSlot(resources, samplers, assets, device, model, prim.metallicRoughnessTextureIndex,
			TextureRole::orm, ormCache, whiteId, i);
		if (auto e = uploadOneSlot(r, ids.orm[i]); !e) return std::unexpected(std::move(e).error());
		// Phase 8 ③：emissive 是颜色 → sRGB 路（同 baseColor），回落白纹理
		//（白×emissiveFactor，factor=0 时该项恒黑 = 不发光正确）
		r = uploadImageSlot(resources, samplers, assets, device, model, prim.emissiveTextureIndex,
			TextureRole::emissive, emissiveCache, whiteId, i);
		if (auto e = uploadOneSlot(r, ids.emissive[i]); !e) return std::unexpected(std::move(e).error());
	}
	logModelTextureStats(assets, ids, whiteId, neutralNormalId, n);
	return ids;
}

/**
 * 环境 cubemap 加载（Phase 5.5）：6 个图片文件路径（已按 Vulkan 层序 0-5 排列）→
 * image_codec 解码 RGBA8 + 校验（方形/2 的幂/六面同尺寸）→ uploadCubeMap。面文件顺序权威记录
 * = git:phase5_5_plan.md 素材定案表（nightSky: 1,3,5,6,2,4；rainbow 方案 B:
 * ft,bk,up,dn,rt,lf）。
 * @param resources 资源层（VMA 分配器 + env 单例 + sky sampler）
 * @param device 设备层
 * @param paths 6 个面文件路径（Vulkan 层序 0-5 = +X,−X,+Y,−Y,+Z,−Z）
 * @param name 日志名
 * @return void（成功）；解码失败 / 非方形非 2 的幂 / 六面不同尺寸 → Error
 */
export [[nodiscard]] std::expected<void, Error> loadEnvCubeMapFiles(RGL::Resources& resources,
	RGL::Environment& env, RGL::DeviceContext& device, const std::array<std::string, 6>& paths,
	const char* name);

namespace {

/** 圆周率（M_PI 是 <cmath> 宏、不随 import 传播，本地常量替代）。 */
constexpr float kPi = 3.14159265358979323846f;

/**
 * 等距柱状 float RGB 图双线性采样（经度环绕、纬度钳制，像素中心对齐）。
 * @param src 源图（top-down，W×H×3 float）
 * @param dir 采样方向（任意长度）
 * @return 采样 rgb（越界钳制，无 NaN 源假设）
 */
glm::vec3 sampleEquirect(const DecodedImageF& src, glm::vec3 dir) {
	dir = glm::normalize(dir);
	const float lon = std::atan2(dir.x, -dir.z);           // [−π, π]
	const float u = (lon + kPi) / (2.0f * kPi);
	const float v = 0.5f - std::asin(std::clamp(dir.y, -1.0f, 1.0f)) / kPi;
	const float W = static_cast<float>(src.width);
	const float H = static_cast<float>(src.height);
	const float cx = u * W - 0.5f;
	const float cy = v * H - 0.5f;
	const float fx = cx - std::floor(cx);
	const float fy = cy - std::floor(cy);
	const auto wrap = [W](float c) { return static_cast<uint32_t>(std::fmod(std::fmod(c, W) + W, W)); };
	const auto rowY = [H](float c) {
		return static_cast<uint32_t>(std::clamp(std::floor(c), 0.0f, H - 1.0f));
	};
	const uint32_t x0 = wrap(cx);
	const uint32_t x1 = wrap(cx + 1.0f);
	const uint32_t y0 = rowY(cy);
	const uint32_t y1 = rowY(cy + 1.0f);
	const auto at = [&](uint32_t x, uint32_t y) {
		return glm::make_vec3(&src.rgb[(static_cast<size_t>(y) * src.width + x) * 3]);
	};
	return glm::mix(glm::mix(at(x0, y0), at(x1, y0), fx),
		glm::mix(at(x0, y1), at(x1, y1), fx), fy);
}

/**
 * env 单例已入库边长与本次 faceSize 不符的防御性提示（理论不可达——env 启动期只建一次，
 * resize 留后）。缓存命中/未命中两条路共用这一份文案（P2b 前 miss 路内联同一段，抽出后
 * 文本单源；行为逐字不变）。
 */
void warnEnvFaceSizeDrift(const RGL::Environment& env, uint32_t faceSize) {
	if (const auto* prev = env.get(); prev && prev->width != faceSize) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("env: {}² 与已入库 env {}² 不一致，以后者为准", faceSize, prev->width);
	}
}

/**
 * 等距柱状 → 6 面 RGBA16F CPU 重投影（`loadEnvCubeMapHdr` 的原双重循环**逐字搬移**，
 * 拆函数 = 认知复杂度护栏要求，数学一个符号没动，P2b 缓存的产物与此前逐位同）：
 * 逐 texel `sampleEquirect` 双线性 → 钳位 → `packHalf2x16`，面序 = Vulkan 层序 0..5。
 * @param src 源图（decodeHdr 产物，等距柱状 float RGB）
 * @param faceSize 重投影面边长
 * @return 6 面 × faceSize²×8 B（RGBA16F）
 */
std::array<std::vector<uint8_t>, 6> reprojectFacesRgba16F(const DecodedImageF& src,
	uint32_t faceSize) {
	std::array<std::vector<uint8_t>, 6> faces;
	for (uint32_t face = 0; face < 6; ++face) {
		faces[face].resize(static_cast<size_t>(faceSize) * faceSize * 8);
		auto* dst = reinterpret_cast<glm::u32vec2*>(faces[face].data());
		for (uint32_t y = 0; y < faceSize; ++y)
			for (uint32_t x = 0; x < faceSize; ++x) {
				// 太阳等超亮 texel（RGBE 指数 255 → float32 天文值）packHalf2x16 溢出成 inf →
				// 三线性混合 inf×0 = NaN → 反射命中处 radiance NaN → ACES NaN → 黑块（git:调试历史 2026-09-13）。
				// 钳到 half 安全域 6e4（天空 p50 的 ~1.4 万倍，视觉无损）。
				glm::vec3 rgb = glm::clamp(
					sampleEquirect(src, cubeFaceDir(face, x, y, faceSize)), 0.0f, 60000.0f);
				*dst++ = glm::u32vec2{glm::packHalf2x16({rgb.x, rgb.y}),
					glm::packHalf2x16({rgb.z, 1.0f})};
			}
	}
	return faces;
}

}  // namespace

/**
 * HDR 环境加载（Phase 8 批次 ②b）：Radiance .hdr（等距柱状 float RGB，decodeHdr 产物）→
 * CPU 重投影 6 面 RGBA16F（面边长 faceSize，双线性）→ uploadCubeMap16F。启动期一次性
 * （2048²×6 texel 双线性 ≈ 秒级）。源非等距柱状（W ≠ 2H）也按 u/v ∈ [0,1] 全图映射处理。
 * **重投影结果过一层磁盘缓存**（asset_cache P2b）：键 = HDR 文件字节内容哈希 + faceSize +
 * 重投影版本，命中即跳过 decode/SH/重投影，缓存的 SH9 直接 setIrradianceSH、6 面字节直接
 * 喂 uploadCubeMap16F（上传是设备侧，不进缓存）；未命中原流程不变，上传成功后写盘
 * （逐条理由 → asset_cache.cppm 文件头 env 一节）。
 * @param resources 资源层（VMA 分配器 + env 单例 + sky sampler）
 * @param device 设备层
 * @param hdrPath .hdr 文件路径（CWD 相对，同 configs 惯例）
 * @param faceSize 重投影面边长（2 的幂）
 * @param name 日志名
 * @return void（成功）；解码失败 / 上传失败 → Error
 */
export [[nodiscard]] std::expected<void, Error> loadEnvCubeMapHdr(RGL::Resources& resources,
	RGL::Environment& env, RGL::DeviceContext& device, const std::string& hdrPath,
	uint32_t faceSize, const char* name) {
	auto* logger = RLLogger::getInstance();
	const auto t0 = std::chrono::steady_clock::now();
	const auto elapsed = [&t0] {
		return std::chrono::duration<float>(std::chrono::steady_clock::now() - t0).count();
	};
	// 键 = HDR 文件字节的内容哈希（envCacheKeyFromFile 读一次文件；读不了 = 无缓存路径，
	// 真错误由下面的 decodeHdr 报）。命中路径不 decode、不 reproject、不重新算 SH。
	const auto key = envCacheKeyFromFile(hdrPath, faceSize);
	if (key) {
		if (auto cached = envCacheLoad(*key, name)) {
			env.setIrradianceSH(cached->sh);
			warnEnvFaceSizeDrift(env, faceSize);
			auto hit = uploadCubeMap16F(resources, env, device, cached->facePointers(), faceSize,
				name);
			if (hit && logger)
				logger->info("env hdr: {} ({}) → {}²×6 RGBA16F 重投影+上传 {:.2f}s", hdrPath,
					cached->srcWidth, faceSize, elapsed());
			logAssetCacheSummary();  // env 段汇总行（与纹理段同一个计数器，纹理段那条已清零）
			return hit;
		}
	}
	auto src = decodeHdr(hdrPath);
	if (!src)
		return std::unexpected(Error{ErrorCode::TextureDecodeFailed,
			fmt::format("hdr decode failed: {}", hdrPath)});
	// Phase 8 ④a：等距柱状 radiance → 漫反射辐照度 SH9（存 Resources，renderListSystem 每帧
	// 拷进 scene data 尾区 irradiance(N) 消费）。
	const auto sh = projectRadianceSH9(*src);
	env.setIrradianceSH(sh);
	warnEnvFaceSizeDrift(env, faceSize);
	auto faces = reprojectFacesRgba16F(*src, faceSize);
	std::array<const uint8_t*, 6> ptrs;
	for (uint32_t face = 0; face < 6; ++face) ptrs[face] = faces[face].data();
	auto result = uploadCubeMap16F(resources, env, device, ptrs, faceSize, name);
	if (result && logger)
		logger->info("env hdr: {} ({}) → {}²×6 RGBA16F 重投影+上传 {:.2f}s", hdrPath,
			src->width, faceSize, elapsed());
	// 写盘在**上传成功之后**（上传失败 = 这次启动本来就要抛，不落盘没验证过的产物）；
	// 耗时读数已在上面取过——写盘不计进 `env hdr:` 行，未命中档的读数与加缓存前同口径。
	if (result && key)
		envCacheStore(*key, sh, ptrs, src->width, name);
	logAssetCacheSummary();
	return result;
}

/** 定义（契约见上方声明）：6 面 image_codec 解码 → 逐面方形 2 的幂 + 同尺寸校验（违例立即
 * 返回）→ uploadCubeMap（mipmap 链 + env 单例入库，见 texture_upload）。 */
[[nodiscard]] std::expected<void, Error> loadEnvCubeMapFiles(RGL::Resources& resources,
	RGL::Environment& env, RGL::DeviceContext& device, const std::array<std::string, 6>& paths,
	const char* name) {
	std::array<std::vector<uint8_t>, 6> pixels;
	uint32_t size = 0;
	for (uint32_t face = 0; face < 6; ++face) {
		auto image = decodeRgba8File(paths[face]);
		if (!image)
			return std::unexpected(Error{ErrorCode::TextureDecodeFailed,
				fmt::format("image_codec decode failed: {}", paths[face])});
		const uint32_t w = image->width;
		const uint32_t h = image->height;
		const bool squarePow2 = w == h && w > 0 && (w & (w - 1)) == 0;
		if (!squarePow2 || (size != 0 && w != size)) {
			return std::unexpected(Error{ErrorCode::TextureDecodeFailed,
				fmt::format("{}: face {} ({}x{}) 须为方形 2 的幂且六面同尺寸", name, face, w, h)});
		}
		size = w;
		pixels[face] = std::move(image->rgba);
	}
	std::array<const uint8_t*, 6> ptrs;
	for (uint32_t face = 0; face < 6; ++face) ptrs[face] = pixels[face].data();
	// 先上传拿到**实际生效格式**（sRGB 优先 / UNORM 回落 / DIAG 强制 UNORM），SH 再按它决定
	// 要不要做 sRGB→线性——两处口径同源，避免"GPU 解码了、CPU 没解码"的分家（2026-10-21）。
	auto uploaded = uploadCubeMap(resources, env, device, ptrs, size, name);
	if (!uploaded)
		return std::unexpected(std::move(uploaded).error());
	const auto* asset = env.get();
	const bool srgb = asset && asset->viewCreate.format == vk::Format::eR8G8B8A8Srgb;
	env.setIrradianceSH(projectFacesSH9(ptrs, size, srgb));  // Phase 8 ④a：回落面近似 SH
	return {};
}

}  // namespace RGL
