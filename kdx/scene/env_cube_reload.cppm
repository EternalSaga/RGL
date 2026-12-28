module;
#include <fmt/format.h>
#include <glm/glm.hpp>          // 重投影向量/角度数学
#include <glm/gtc/packing.hpp>  // packHalf2x16（RGBA16F 半精度打包）
#include <glm/gtc/type_ptr.hpp> // make_vec3
/**
 * env_cube_reload —— 环境 cubemap 的 CPU 重投影共享实现 + P6 运行期 HDR 实时重载
 * （kdxscene）。从 `texture_pool.cppm` 按文件代码行红线（P6 加 reload 后 523 > 500）拆出：
 * 两块都是环境 cubemap 专属的数学/上传编排，与模型纹理批量上传（texture_pool 主体）
 * 失效形态不同轴。启动期 `loadEnvCubeMapHdr` 与运行期 `reloadEnvCubeMapHdr` 共用同一份
 * `reprojectEnvFacesRgba16F`（不抄第二份重投影）。
 */
export module env_cube_reload;

import kdxstd;
import env_sh;         // cubeFaceDir
import image_codec;    // DecodedImageF / decodeHdr
import texture_upload; // uploadCubeMap16F
import environment;    // Environment
import vk_device;      // DeviceContext
import vk_resources;   // Resources
import vkerror;
import kdxlogger;

namespace Knodax {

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


}  // namespace

/**
 * 等距柱状 → 6 面 RGBA16F CPU 重投影（启动期 loadEnvCubeMapHdr 与 P6 运行期重载共用）。
 * 逐 texel sampleEquirect 双线性 → 钳位 → packHalf2x16，面序 = Vulkan 层序 0..5。
 * @param src 源图（decodeHdr 产物，等距柱状 float RGB）
 * @param faceSize 重投影面边长（2 的幂）
 * @return 6 面 × faceSize²×8 B（RGBA16F）
 */
export std::array<std::vector<uint8_t>, 6> reprojectEnvFacesRgba16F(const DecodedImageF& src,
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


/** P6 运行期环境 HDR 实时重载的结果（供适配层更新 SceneEnv::mipRange / 来源记录）。 */
export struct EnvCubeMapReloadStats {
	uint32_t faceSize = 0;   ///< 重投影面边长
	uint32_t mipLevels = 0;  ///< 新 cubemap mip 级数（SceneEnv::mipRange = mipLevels−1）
};

/**
 * P6 运行期环境 HDR 实时重载：解码/重投影/上传成功后**复用既有 env 堆槽**原地替换
 * （模型/光照条目 binding 4/5 烘的是槽号，不换槽 ⟹ mapping 继续有效；sky sampler 的
 * maxLod 由 `ensureSkySampler` 原地更新描述符内容）。失败保留旧环境：CPU 阶段（解码/
 * 重投影/SH）先于任何 GPU 状态变更；上传失败不调用 `registerCubeEnv`（envAsset 不动），
 * 且成功后才 `setIrradianceSH`。调用前 `waitIdle`（旧帧可能仍在采样旧 cubemap，切换是
 * 罕见显式操作，接受一次 GPU 排空成本）。
 * @param resources 资源层（VMA + heap）
 * @param env       环境服务（必须已有已上传 env；否则拒绝并提示重启）
 * @param device    设备层
 * @param hdrPath   .hdr 路径（CWD 相对）
 * @param faceSize  重投影面边长（2 的幂）
 * @param name      日志名
 * @return 成功 = 新 mip 级数与面边长；失败 = Error（旧环境/旧 SH 不变）
 */
export [[nodiscard]] std::expected<EnvCubeMapReloadStats, Error> reloadEnvCubeMapHdr(
	Knodax::Resources& resources, Knodax::Environment& env, Knodax::DeviceContext& device,
	const std::string& hdrPath, uint32_t faceSize, const char* name) {
	auto* logger = KDXLogger::getInstance();
	const auto* old = env.get();
	if (old == nullptr)
		return std::unexpected(Error{ErrorCode::TextureDecodeFailed,
			std::string{"env reload: 当前没有已上传环境（运行期不能凭空创建首个 env，需重启）"}});
	if (faceSize == 0u || (faceSize & (faceSize - 1u)) != 0u)
		return std::unexpected(Error{ErrorCode::TextureDecodeFailed,
			fmt::format("env reload: faceSize {} 必须为 2 的幂", faceSize)});
	// ── CPU 阶段：任何失败都不碰 GPU/运行期状态 ──
	auto src = decodeHdr(hdrPath);
	if (!src)
		return std::unexpected(Error{ErrorCode::TextureDecodeFailed,
			fmt::format("env reload: hdr decode failed: {}", hdrPath)});
	const auto sh = projectRadianceSH9(*src);
	auto faces = reprojectEnvFacesRgba16F(*src, faceSize);
	std::array<const uint8_t*, 6> ptrs;
	for (uint32_t face = 0; face < 6; ++face)
		ptrs[face] = faces[face].data();
	// ── GPU 阶段：排空在飞帧 → 复用旧槽上传（register 才写描述符/替换 envAsset）──
	device.getDevice().waitIdle();  // raii 版失败即抛（无返回值）
	const uint32_t reuseSlot = old->heapSlot;
	auto uploaded = uploadCubeMap16F(resources, env, device, ptrs, faceSize, name, reuseSlot);
	if (!uploaded)
		return std::unexpected(std::move(uploaded).error());
	env.setIrradianceSH(sh);
	const auto* stored = env.get();
	const uint32_t mipLevels = stored != nullptr ? stored->mipLevels : 0u;
	if (logger)
		logger->info("env reload: {} ({}) → {}²×6 RGBA16F 复用 res slot {}（mips={}；旧环境已原子替换）",
			hdrPath, src->width, faceSize, reuseSlot, mipLevels);
	return EnvCubeMapReloadStats{.faceSize = faceSize, .mipLevels = mipLevels};
}

}  // namespace Knodax
