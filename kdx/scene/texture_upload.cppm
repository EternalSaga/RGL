export module texture_upload;

import kdxstd;
import kdxvk;        // vk::Format（BC 路径的格式映射，P2c）
import vkerror;
import vk_device;
import vk_resources;
import texture_compress;  // BcImage / BcFormatSpec（P2c：BC 上传路径吃的就是它的产物）
import sampler_library;  // mip-gen 供给（uploadTexture UNORM 链，架构债务续账步骤 4a/4b）
import environment;  // env 单例入库 + sky sampler + GGX 预滤波供给（架构债务续账步骤 3）
import asset_table;  // AssetTable（纹理资产入库，F 拆出）

namespace Knodax {

// 纹理 GPU 上传核心（启动期一次性路径）：linear staging（host-visible 填充）→ optimal
// 拷贝 + UNDEFINED→SHADER_READ_ONLY，graphics 队列一次性命令缓冲 + fence waitIdle
//（D7：启动期路径，不启用闲置 transfer queue）。2D 路径 Phase 8 ③b 起带 mip 链（全链
// 1+floor(log2(max(w,h)))，mip_gen 模块录进同一上传 CB——消除缩小采样无 mip 的走样
// speckle；双路径 = UNORM compute 链（eStorage）/ sRGB LINEAR blit 链（RADV SRGB 无
// STORAGE_IMAGE 能力，sRGB 图不能带 eStorage；spec 1.4 起 sRGB blit LINEAR 合法且
// sRGB-aware——旧 VUID-vkCmdBlitImage-filter-00239 已废除）；cubemap 路径带 blit mip
// 链（NEAREST——保守沿用旧规则，见 uploadCubeMap 注释）。2026-09-02 拆自
// texture_pool：上传实现（~530 行）与公共 API（解码/白纹理/模型纹理/env 文件加载）
// 解耦——texture_pool 是薄壳，本模块是 GPU 侧。

/**
 * RGBA8 像素 → GPU 纹理 + 资产记录（上传全流程；module-private 于 texture_pool 时代
 * 的实现，拆出后 export 供 texture_pool 薄壳调用）。流程：格式策略（sRGB 优先——
 * glTF baseColor 约定，硬件完成 sRGB→线性；不支持采样回落 UNORM (R4)；DIAG
 * texture_force_unorm 强制 UNORM）→ 2D optimal 图（全 mip 链 1+floor(log2(max(w,h)))，
 * Phase 8 ③b；独占 VkDeviceMemory；usage = sampled+transferSrc/Dst，UNORM 另加 eStorage
 * （compute 链 storage view；sRGB 不能带——RADV SRGB 无 STORAGE_IMAGE 能力）+ 全链 view
 * + linear staging（host-visible 常驻映射，rowPitch 驱动给出）逐行填充 → 一次性命令
 * 缓冲（staging UNDEFINED→SRC + mip0 UNDEFINED→TRANSFER_DST → 拷贝 → mip0 迁
 * SHADER_READ_ONLY → mipLevels>1 时 mip_gen 录 mip 链 level 1..L−1：UNORM = compute
 * 链 / sRGB = LINEAR blit 链）提交 + fence 等待 → allocSlot Texture + SAMPLED_IMAGE 描述符
 * 写入（v341 指针链模式，view 覆盖全 mip 链）→ 资产表 emplaceTexture（mipLevels 入库）。
 * 1×1 纹理（白/中性法线）= 单 mip，跳过 mip 生成。
 * @param resources 资源层（VMA 分配器 + 资产表 + 分用途 slot 分配器 + descriptor heap）
 * @param samplers 共享 sampler 库（UNORM compute mip 链供给 ensureMipGenReady）
 * @param device 设备层（格式属性查询 / 命令池 / 队列 / fence）
 * @param rgba CPU 侧 RGBA8 像素数据（w×h×4B）
 * @param w 宽度
 * @param h 高度
 * @param linear true = 线性数据纹理（eR8G8B8A8Unorm，采样无 sRGB 解码——glTF
 *   normal/metallicRoughness 等数据纹理必须线性，sRGB 传输函数会污染数值，
 *   Phase 8 批次 ③a G-buffer 实证）；false = sRGB 优先（glTF baseColor 约定）
 * @param name 资产 / slot / 日志名
 * @param wantAlphaHist true = 顺带算 alpha 直方图（`TextureAsset::alphaHist`，M1b 对拍用）。
 *   只给 MASK 材质引用的纹理开：一遍 alpha 扫描 1024² 约 1 ms，全量纹理开则 bistro 要
 *   多花几百毫秒，而判据只吃那十张
 * @return 纹理资产 id（纹理表下标 = textureSize()-1；白纹理 = 首个上传的纹理 = id 0，
 *   texture_pool::ensureWhiteTexture 调用序契约）；失败 Error（VMA 图 / 回读缓冲创建、
 *   submit / fence）
 */
export [[nodiscard]] std::expected<uint32_t, Error> uploadTexture(Knodax::Resources& resources,
	Knodax::SamplerLibrary& samplers, Knodax::AssetTable& assets, Knodax::DeviceContext& device,
	const uint8_t* rgba, uint32_t w, uint32_t h, bool linear, const char* name,
	bool wantAlphaHist = false);

/**
 * BC 块压缩纹理 → GPU 纹理 + 资产记录（P2c，与 `uploadTexture` 并列的**第二条**上传路径）。
 *
 * 与未压缩路径的四处差别（其余——独占 VkDeviceMemory、v341 指针链描述符、资产表 emplace、
 * 描述符写入——逐条相同，刻意不另立一份实现）：
 *  1. **无 staging 图**：BC 数据本来就是一块连续字节，直接进一个 host-visible buffer，
 *     逐 level `vkCmdCopyBufferToImage`（`bufferRowLength/bufferImageHeight = 0` = 紧排，
 *     `bufferOffset = levelOffset[level]`、`imageSubresource.mipLevel = level`）。未压缩那条
 *     linear staging 图有"行距可能 > w*4 / 只能单 mip"两条硬限，对块压缩是纯负担。
 *  2. **无 mip 生成链**：mip 链是**编码器**生成的（basisu `cFlagGenMipsClamp`，与 UASTC 的
 *     感知色差同一套权重），不在 GPU 上重算——重算一遍既慢又会与缓存里的字节分家。
 *  3. 🔴 **usage 不带 `eStorage`**：BC 无 compute 写路径，而 `mip_gen` 的 storage view 要求
 *     格式支持 `STORAGE_IMAGE`（BC 一律不支持）；带上就是图创建期 `FORMAT_NOT_SUPPORTED`。
 *     未压缩路径那条「sRGB 不能带 eStorage（RADV SRGB 无 STORAGE_IMAGE）」是同一族约束。
 *  4. 布局链只有三段：图 UNDEFINED→TRANSFER_DST →（逐 level 拷贝）→ SHADER_READ_ONLY。
 *
 * @param resources 资源层（VMA 分配器 + 资产表 + 分用途 slot 分配器 + descriptor heap）
 * @param assets 资产表
 * @param device 设备层（命令池 / 队列 / fence）
 * @param bc 全 mip 链（`texture_compress` 的产物，或 BC 磁盘缓存的产物——两者同形）
 * @param format 目标 Vulkan 格式（`bcFormatForVk` 的产物；**必须**与 `bc.format` 一致，
 *   不一致直接拒：把 BC5 的字节按 BC7 建图 = 整张图读成噪声，而 VVL 不报）
 * @param name 资产 / slot / 日志名
 * @param alphaHist/alphaHistValid/alphaPlane MASK 对拍三件套（语义同 `uploadTexture`；BC 路径
 *   下它们来自**源像素**而非 BC 解码结果——判据要的是"资产原本长什么样"，见 texture_pool 头注释）
 * @return 纹理资产 id；失败 Error（格式不符 / VMA / submit / fence）
 */
export [[nodiscard]] std::expected<uint32_t, Error> uploadTextureBc(Knodax::Resources& resources,
	Knodax::AssetTable& assets, Knodax::DeviceContext& device, const Knodax::BcImage& bc,
	vk::Format format, const char* name, std::array<uint32_t, 256> alphaHist, bool alphaHistValid,
	std::vector<uint8_t> alphaPlane);

/**
 * `BcFormat` + sRGB → Vulkan 格式（**唯一映射点**，与 `bcFormatForRole` 串成一条链）。
 * 设备支持性不在这里判（那是 `bcFormatSupported`），这里只回答"该建哪种格式"。
 * @param spec 格式 + sRGB
 * @return eBc7SrgbBlock / eBc7UnormBlock / eBc5UnormBlock
 */
export vk::Format bcFormatForVk(Knodax::BcFormatSpec spec);

/**
 * 设备能否把该格式当**采样纹理**用（`optimalTilingFeatures` 同时要 `SAMPLED_IMAGE` 与
 * `TRANSFER_DST`——后者是"能拷进去"，缺了它上传就是一条 VVL 而不是启动期一句可归因的话）。
 * @param device 设备层（格式属性查询）
 * @param spec 格式 + sRGB
 * @return true = 可以走 BC 路径
 */
export bool bcFormatSupported(Knodax::DeviceContext& device, Knodax::BcFormatSpec spec);

/**
 * Phase 5.5：6 份 RGBA8 面像素（已按 Vulkan 层序 0-5 = +X,−X,+Y,−Y,+Z,−Z）→ eCube image
 *（e2D + arrayLayers=6 + eCubeCompatible，单图持 6 面）+ mipmap 链（blit 降采样）+
 * eCube view + SAMPLED_IMAGE 描述符 → Resources env 单例（**非** AssetTable textures——
 * env 绑场景不绑材质，不占纹理 id 空间，白纹理 id 0 / 首槽契约不受影响）+ sky sampler
 *（maxLod = mipLevels−1）。
 * size 必须 2 的幂（mip 链 = 1+log2(size) 级），否则 TextureDecodeFailed。启动期路径，
 * 上传模式同 uploadTexture（6 张独立 2D linear staging——linear tiling 三条硬限，见 impl；
 * 一次性命令缓冲 per-face copy + 逐 level blit 链）。
 * 内建拷贝金丝雀：逐面回读 mip0 两 texel（角 (0,0) / 中心）比对 CPU 源（违例只 error
 * 日志、不改返回值；帧 N 回读版 = gpu_canary 模块 texelCanaryCheck；UAF 教训——把
 * "时好时坏"变"启动必炸"）；blit 降采样不做 CPU 比对。
 * @param resources 资源层（VMA 分配器 + 统一 slot 分配器 + descriptor heap）
 * @param env 环境服务（env 单例入库 + sky sampler，架构债务续账步骤 3）
 * @param device 设备层（格式属性查询 / 命令池 / 队列 / fence）
 * @param faces 6 面像素指针（各 size×size×4B，Vulkan 层序 0-5 = +X,−X,+Y,−Y,+Z,−Z）
 * @param size 面边长（必须 2 的幂）
 * @param name 日志名
 * @note mipmap 链 blit 降采样用 NEAREST——sRGB 格式 blit LINEAR 违 VUID-vkCmdBlitImage-
 *   filter-00239（已知近似：无 prefiltered / BRDF LUT，远期候选见 `git:docs/archive/next_roadmap.md`）
 * @return void（成功）；失败 Error（size 非 2 幂 / VMA 图创建 / submit / fence）
 */
export [[nodiscard]] std::expected<void, Error> uploadCubeMap(Knodax::Resources& resources,
	Knodax::Environment& env, Knodax::DeviceContext& device, std::span<const uint8_t* const, 6> faces,
	uint32_t size, const char* name);

/**
 * Phase 8 批次 ②b：HDR 环境 cubemap 上传——**RGBA16_SFLOAT** 版 uploadCubeMap。
 * 面像素 = 6 份 size×size×8B（每 texel 4 half，R,G,B,A，top-down，Vulkan 层序 0-5）。
 * float 格式 mip 链 blit 可用 LINEAR（sRGB VUID-00239 限制不适用；设备无
 * SAMPLED_IMAGE_FILTER_LINEAR 能力时回落 NEAREST + 警告）；无采样能力 = Error
 *（不回落——HDR 语义无法用 8-bit 面字节替代）。金丝雀/入库同 8-bit 路径。
 * @param resources 资源层（VMA 分配器 + 统一 slot 分配器 + descriptor heap）
 * @param env 环境服务（env 单例入库 + sky sampler + GGX 预滤波供给，架构债务续账步骤 3）
 * @param device 设备层（格式属性查询 / 命令池 / 队列 / fence）
 * @param faces 6 面 half 像素指针（各 size×size×8B）
 * @param size 面边长（必须 2 的幂）
 * @param name 日志名
 * @param reuseSlot P6 运行期重载：非空 = 复用该既有 env 堆槽（不 allocSlot，mapping 继续有效；
 *        调用方须先 waitIdle 再调，旧 env 于成功后析构）；空 = 启动期新分配。
 * @return void（成功）；失败 Error（size 非 2 幂 / 格式无采样能力 / VMA / submit / fence）
 */
export [[nodiscard]] std::expected<void, Error> uploadCubeMap16F(Knodax::Resources& resources,
	Knodax::Environment& env, Knodax::DeviceContext& device, std::span<const uint8_t* const, 6> faces,
	uint32_t size, const char* name, std::optional<uint32_t> reuseSlot = {});



}  // namespace Knodax
