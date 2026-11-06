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
import asset_cache;  // 资产衍生产物的磁盘缓存（P2a 纹理解码 + P2b 环境重投影，rlbase）：键 = 源字节内容哈希
import diagnostics;  // texture_force_* 诊断单例（configs/diagnostics.lua）
import vkerror;
import vk_device;
import vk_resources;
import sampler_library;  // mip-gen 供给透传（架构债务续账步骤 4a/4b）
import environment;  // env 服务透传（架构债务续账步骤 3）
import asset_table;
import texture_upload;
import gltf_loader;
import model_types_generated;

namespace RGL {

// 纹理公共 API（启动期一次性）：纹理解码（image_codec：libpng/libjpeg，2026-09-11 替代
// stb_image）+ 白纹理契约 + 模型纹理批量上传 + env cubemap 文件加载。2026-09-02 拆为薄壳：
// GPU 上传核心（uploadTexture/uploadCubeMap，linear staging → optimal 拷贝 + mipmap 链
// blit，~530 行）在 texture_upload 模块；本模块只管"解码/校验/调用序契约/去重"。
//
// 批次 1 重构（2026-08-28）：原 TexturePool 类持有资产 + 描述符存储（main 局部对象 = UAF
// 根因：块尾析构第 0 帧前释放纹理 BO，docs/archive/heap_texture_research.md §12.6）。现为无状态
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
 * glb 内嵌图（buffer view byte span）→ 纹理资产 id；解码强制 RGBA8 4 通道（image_codec，
 * 替代旧 stb_image）。**解码结果先过一层磁盘缓存**（asset_cache，P2a 第一层）：键 = 源字节
 * 内容哈希，命中即跳过解码；写盘发生在诊断门**之前**，存的是原始解码 ⟹ 三枚 texture_force_*
 * 既污染不了缓存，也不需要绕开它（逐条理由 → asset_cache.cppm 文件头）。
 * DIAG（configs/diagnostics.lua texture_force_*）：texture_force_size=N 近邻缩放强制
 * N×N（仅原图任一边小于 N 时上采，测尺寸阈值）、texture_force_white 全白填充
 *（测"均匀内容不 fault"假设）。
 * @param resources 资源层（VMA 分配器 + 资产表 + slot 分配器 + descriptor heap）
 * @param device 设备层（格式查询 / 命令池 / 队列 / fence）
 * @param data 图片字节数据（glb buffer view span）
 * @param size 数据字节数
 * @param linear 线性数据纹理（normal/ORM，UNORM 上传禁 sRGB 解码）
 * @param name 资产 / slot / 日志名
 * @param wantAlphaHist true = 顺带算 alpha 直方图（M1b 对拍；只给 MASK 材质引用的纹理开）
 * @return 纹理资产 id；image_codec 解码失败 / 上传失败 → Error
 */
export [[nodiscard]] std::expected<uint32_t, Error> loadEmbedded(RGL::Resources& resources,
	RGL::SamplerLibrary& samplers, RGL::AssetTable& assets, RGL::DeviceContext& device,
	const uint8_t* data, size_t size, bool linear, const char* name,
	bool wantAlphaHist = false) {
	// 键 = **源字节内容**（不是路径 / mtime）。同一张图被多个 primitive、或被不同语义槽
	//（base 与 emissive 共用一图）引用时键相同 ⟹ 第二次直接命中刚落盘的文件，既不重复解码
	// 也不重复写盘。读盘失败（无文件 / 坏文件）与解码失败是两条出口，不合并（后者才返回 Error）。
	const auto key = assetCacheKey(data, size);
	auto image = assetCacheLoad(key, name);
	if (!image) {
		image = decodeRgba8(data, size);
		if (!image) {
			return std::unexpected(Error{ErrorCode::TextureDecodeFailed,
				fmt::format("image_codec decode failed: {}", name)});
		}
		assetCacheStore(key, *image, name);  // 失败只 warn 不阻断：缓存是加速器，不是依赖
	}
	const uint32_t w = image->width;
	const uint32_t h = image->height;
	uint8_t* rgba = image->rgba.data();
	// DIAG（configs/diagnostics.lua texture_force_*，原 TEXTURE_FORCE_* env 2026-09-08 转配置）：
	//   texture_force_size=N   近邻缩放强制 N×N（测尺寸阈值）
	//   texture_force_white    全白填充（测"均匀内容不 fault"假设）
	const uint32_t target = diagnostics().textureForceSize;
	const bool forceWhite = diagnostics().textureForceWhite;
	if (target > 0 && (w < target || h < target)) {
		auto up = forceUpsampleNearest(rgba, w, h, target, forceWhite);
		return uploadTexture(resources, samplers, assets, device, up.data(), target, target, linear,
			name, wantAlphaHist);
	}
	if (forceWhite) {
		std::fill(rgba, rgba + static_cast<size_t>(w) * h * 4, 255);
	}
	return uploadTexture(resources, samplers, assets, device, rgba, w, h, linear, name,
		wantAlphaHist);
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
 * @param linear 线性数据纹理（normal/orm 传 true）
 * @param cache image 下标 → 纹理资产 id 去重缓存（base/normal/orm 各自独立）
 * @param fallback 无贴图回落 id（白 / 中性法线）
 * @param primitiveIndex 请求 primitive 下标（仅 warn 日志用）
 * @param wantAlphaHist true = 顺带算 alpha 直方图（M1b 对拍；调用方按 image 下标预先判定，
 *   不看 cache 命中与否——同一张图被 MASK 与非 MASK 共用时结果不能取决于谁先上传）
 * @return 纹理资产 id（回落 = fallback）；解码/上传失败 → Error
 */
static std::expected<uint32_t, Error> uploadImageSlot(RGL::Resources& resources, RGL::SamplerLibrary& samplers,
	RGL::AssetTable& assets, RGL::DeviceContext& device, const RGL::GltfModel& model, int imageIndex, bool linear,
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
		image.data.data(), image.data.size(), linear,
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
		//（UNORM 上传，sRGB 解码会污染数值——批次 ③a G-buffer 实证）
		auto r = uploadImageSlot(resources, samplers, assets, device, model, prim.baseColorTextureIndex,
			false, baseCache, whiteId, i, maskImages.contains(prim.baseColorTextureIndex));
		if (auto e = uploadOneSlot(r, ids.base[i]); !e) return std::unexpected(std::move(e).error());
		r = uploadImageSlot(resources, samplers, assets, device, model, prim.normalTextureIndex,
			true, normalCache, neutralNormalId, i);
		if (auto e = uploadOneSlot(r, ids.normal[i]); !e) return std::unexpected(std::move(e).error());
		r = uploadImageSlot(resources, samplers, assets, device, model, prim.metallicRoughnessTextureIndex,
			true, ormCache, whiteId, i);
		if (auto e = uploadOneSlot(r, ids.orm[i]); !e) return std::unexpected(std::move(e).error());
		// Phase 8 ③：emissive 是颜色 → sRGB 路（linear=false，同 baseColor），回落白纹理
		//（白×emissiveFactor，factor=0 时该项恒黑 = 不发光正确）
		r = uploadImageSlot(resources, samplers, assets, device, model, prim.emissiveTextureIndex,
			false, emissiveCache, whiteId, i);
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
