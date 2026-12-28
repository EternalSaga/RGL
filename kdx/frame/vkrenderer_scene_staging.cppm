module;
#include <stddef.h>  // offsetof 宏（不经 import 传递）
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（与 vkrenderer:impl 同源；kdxvk 不含宏）
#include <vk_mem_alloc.h>   // VmaAllocationCreateInfo
module vk_renderer:scene_staging;
import kdxglm;
import kdxfmt;

import vk_renderer;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import izb_service;  // IzbService::shadow/extent（IZB scene data 段的在场与网格）
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import vk_device;
import vk_resources;
import scene_data;  // kSceneData* 布局常量
import scene_data_writes;  // 写端接缝：writeSceneSentinels + write*Region（P2a 自 scene_data 拆出）
import light_predicates;  // hasEffectiveForwardPointLightOf（前向点光为零时 header words=0 精确旁路）
import velocity_field;  // D 批：kVelocityHistory* 容量/毒值（与 scene_data 交叉断言同源）
import frame_draw_list;  // FrameDrawList / SceneFrameData / writeRtgiRegion
import scene_forward_types_generated;  // SceneHeaderBlock / ObjectMatrix / 各类 typed block
import lights_types_generated;  // GpuLight（DI 首帧日志）
import material_types_generated;  // DrawArgs
import VmaRaii;
import profiler;  // zone("drawFrame.staging")

// scene data staging 写入分区（B1a 按职责拆出；先例 = vkrenderer:draws 从 :passrec 拆出）。
//
// ## 为什么这是一条缝（判据 = 数据流的输入/输出类型 + 失效形态，不是文件余量）
// 本分区只回答一件事：**每帧 FrameDrawList.sceneData 怎么变成 host-visible staging 的字节**
//（分配 ring + 一次性哨兵 + 逐区写入 + DI 灯 buffer 门控写）。`:impl` 的其余部分是**帧与 pass
// 的编舞 / 设备对象生命周期**：失效形态是命令流顺序错、资源没建/早析构；这里的失效形态是
// 某个区写到错基址、越界踩哨兵、逐字段布局漂移——两者的归因路径与测试入口都不同（后者有
// scene_data / frame_draw_list 的无设备写端接缝可单测）。
// 触发点 = `:impl` 实测 489/500 代码行贴线，而 B1a 又要在 staging 里追加两张表的写入。
// 纯搬移：三个函数的非注释行多重集与搬前逐行一致（落盘快照 /tmp/opencode/b1a_before_staging_lines.txt）。
// 拆出的理由同时登记在 kdx/CMakeLists.txt 的 kdxframe FILE_SET。

namespace Knodax {

// D 批（债-35 ②）上一帧历史 buffer 的容量必须逐字镜像 scene data 的两张表——两侧各自 import
// velocity_field 的同一组常量，任何单边改动都在这里编译期炸，而不是运行期读到错长度。
// 落点选在**同时消费两张布局的 staging 写端**：scene_data.cppm 已贴 500 代码行上限（职责 =
// 布局常量与写端接缝），把"消费侧交叉对账"塞进去只会把它推过护栏；这里是两份容量的真正交汇处。
static_assert(kVelocityHistoryPaletteBytes == kSceneDataJointPaletteBytes
	&& kVelocityHistoryMatrixBytes == kSceneDataObjectMatrixBytes
	&& kVelocityHistoryPaletteCapacity == kSceneDataJointPaletteCapacity
	&& kVelocityHistoryMatrixCapacity == kSceneMatrixCapacity,
	"velocity history buffer capacity drifted from scene data tables (single source = velocity_field)");

namespace {

/** 分配一档 mapped transfer-src staging ring（每帧槽一份；forward/DI/velocity 共用）。 */
template <size_t N>
void createTransferStagingRing(std::array<Knodax::VmaBuffer, N>& ring,
	Knodax::Resources& vkResources, const vk::raii::Device& dev, vk::DeviceSize bytes,
	const char* name) {
	for (auto& staging : ring) {
		vk::BufferCreateInfo info{};
		info.size = bytes;
		info.usage = vk::BufferUsageFlagBits::eTransferSrc
			| vk::BufferUsageFlagBits::eShaderDeviceAddress;
		VmaAllocationCreateInfo alloc{};
		alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
		alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
			| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
		VmaAllocationInfo allocData{};
		auto result = vkResources.getAllocator().createBufferWithAddress(
			dev, info, alloc, &allocData, name);
		if (!result)
			throw std::runtime_error(fmt::format(
				"Renderer: {} staging alloc failed: {}", name, result.error().describe()));
		staging = std::move(*result);
	}
}

/** P2-I I1：头区 SceneHeaderBlock 构造（旧三字段 + 运行期灯/可见度元数据）。 */
SceneHeaderBlock buildSceneHeaderBlock(const FrameDrawList& list, const Resources& resources) {
	const auto& sd = list.sceneData;
	const uint32_t lightCount = sd.lightCount;
	// 空跑裁剪（2026-12-28）：前向灯表里没有有效点光（DI 接管点光 / 灯全零）时 words=0，
	// shadeLights 的点光可见度读与 point_shadow pass 的写都按精确旁路跳过。
	const uint32_t pointShadowWords = resources.pointVisibilityActive()
		&& hasEffectiveForwardPointLightOf(sd.lightArray) ? (lightCount + 3u) / 4u : 0u;
	return SceneHeaderBlock{
		.light = sd.light,
		.envParams = glm::vec4 {sd.envParams.x, sd.envParams.y, sd.exposure, sd.aoStrength},
		.skyInvVP = ObjectMatrix {.c0 = sd.skyInvViewProj[0], .c1 = sd.skyInvViewProj[1],
			.c2 = sd.skyInvViewProj[2], .c3 = sd.skyInvViewProj[3]},
		.lightCount = lightCount,
		.pointShadowWords = pointShadowWords,
		.renderWidth = static_cast<uint32_t>(std::max(0.0f, sd.transmissionViewport.x)),
		.renderHeight = static_cast<uint32_t>(std::max(0.0f, sd.transmissionViewport.y)),
	};
}

}  // namespace

void Renderer::createSceneStaging(Knodax::Resources& vkResources) {
		for (auto& staging : sceneStaging) {
			vk::BufferCreateInfo info{};
			info.size = kSceneDataBytes;
			// eShaderDeviceAddress：createBufferWithAddress 无条件查询地址（staging 实际
			// 不用，usage 缺位会被 VVL 拦下 vkGetBufferDeviceAddress 报错）
			info.usage = vk::BufferUsageFlagBits::eTransferSrc |
				vk::BufferUsageFlagBits::eShaderDeviceAddress;
			VmaAllocationCreateInfo alloc{};
			alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
				VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
			VmaAllocationInfo allocData{};
			auto result = vkResources.getAllocator().createBufferWithAddress(
				vkDevice.getDevice(), info, alloc, &allocData, "renderer/scene_staging");
			if (!result)
				throw std::runtime_error(fmt::format(
					"Renderer: scene staging alloc failed: {}", result.error().describe()));
			staging = std::move(*result);
			// 批 T0（§9.9 替代护栏）：表尾毒化哨兵元素**只在这里写一次**。之后 writeSceneStaging
			// 每帧只写各区有效段、永不碰哨兵字节，而每帧是 kSceneDataBytes 全量 vkCmdCopyBuffer
			// ⟹ 毒值随每次拷贝进 device buffer（GPU-AV 在本架构不可用，越界读只能靠这个变"必炸"）。
			writeSceneSentinels(
				std::span<std::byte> { static_cast<std::byte*>(staging.getMappedData()),
					kSceneDataBytes });
		}
		// P2-I I1：前向灯 staging ring（容量运行期；每帧槽一份，recordFixedDataPath 帧内拷进
		// 灯 device buffer）。未领 buffer（不应发生）时不分配。
		if (vkResources.forwardLightBytes() > 0)
			createTransferStagingRing(forwardLightStaging, vkResources, vkDevice.getDevice(),
				vkResources.forwardLightBytes(), "renderer/forward_light_staging");
		// DI 灯 staging ring（门 rtgi.di 才建）：每帧槽一份，CPU 写本帧槽，
		// recordFixedDataPath 在帧内拷进单份 device buffer。门关 = 零分配、零字节。
		if (rtgiDi)
			createTransferStagingRing(diLightStaging, vkResources, vkDevice.getDevice(),
				vkResources.diLightBytes(), "renderer/di_light_staging");
		// D 批：上一帧历史 staging ring（门 velocity.object_motion 开才建；裸指针门判据 =
		// velocityHistory != nullptr）。门关 = 一份都不分配，逐位不变是构造性的。
		if (velocityHistory != nullptr)
			createTransferStagingRing(velocityHistoryStaging, vkResources, vkDevice.getDevice(),
				vkResources.velocityHistoryBytes(), "renderer/velocity_history_staging");
	}
// （recreateSwapchainAndDepth 已随手术 4 迁 frame_session_impl.cppm）
 	/** drawFrame 定义（整体流程见接口声明 + 类头；逐步骤注记见体内 ①~⑮）：
	 * 双 fence wait/reset → acquire（100ms 超时跳帧）→ ③.5 scene staging 写
	 *（头 128B + 矩阵表 + 灯数组尾区）→ ⑥ heap barrier（3 dst flag）+ ⑥.5 scene 拷贝
	 *（kSceneDataBytes 全量——**字节数不在注释里抄**，真相源 = scene_data.cppm 的
	 * `static_assert(kSceneDataBytes == …)`，抄一份就多一个会漂的真相）
	 * → ⑦ heap/sampler heap 绑定 → ⑤ 逐 pass（barrier 物化 /
	 * beginRendering / applyDynamicState / 段内逐 draw / blit / drawLight）→ ⑪.5 帧内
	 * 捕获回读 → ⑫ presentTransition → ⑬ submit（waitStage = 图派生）→ 捕获搬移 →
	 * ⑭ present（present fence）→ ⑮ 帧 slot 推进。 */
	std::expected<void, Error> Renderer::updateDiLightsIfEnabled(const FrameDrawList& list,
		uint32_t frameSlot) {
	// 门关 = 首行早退：不读字段、不碰 buffer（buffer 也未分配）。构造性保证同 denoise 门关。
	if (!rtgiDi)
		return {};
	if (auto updated = resources->updateDiLightBuffer(
			list.sceneData.diLightArray, list.sceneData.diLightCount,
			diLightStaging[frameSlot], list.renderOrigin); !updated)
		return updated;
	if (!diLightsLogged) {
		diLightsLogged = true;
		const auto& dl = list.sceneData.diLightArray;
		const GpuLight z{};
		const GpuLight& l0 = dl.size() > 0u ? dl[0] : z;
		const GpuLight& l1 = dl.size() > 1u ? dl[1] : z;
		if (auto* logger = KDXLogger::getInstance())
			logger->info("rtgi: di lights first frame count={} / capacity={} / slot {} / "
				"slot0.type={} color=({},{},{}) / slot1.type={} color=({},{},{})"
				"（门 rtgi.di；light.frag binding 57 消费点光直出）",
				list.sceneData.diLightCount, resources->diLightCapacity(),
				resources->diLightSlot(), l0.params.y, l0.color.x, l0.color.y, l0.color.z,
				l1.params.y, l1.color.x, l1.color.y, l1.color.z);
	}
	return {};
}

std::expected<void, Error> Renderer::writeVelocityHistoryIfEnabled(const FrameDrawList& list,
	uint32_t frameSlot) {
	// 门关 = 首行早退：不读字段、不碰 buffer（buffer/staging 也未分配）。同 updateDiLightsIfEnabled。
	if (velocityHistory == nullptr)
		return {};
	const auto& staging = velocityHistoryStaging[frameSlot];
	auto* dst = static_cast<std::byte*>(staging.getMappedData());
	if (dst == nullptr)
		return std::unexpected(Error{ErrorCode::Unknown,
			"velocity: 帧层没有为本帧分配历史 staging（门开却缺环，装配漏了）"});
	std::memset(dst, 0, kVelocityHistoryBytes);
	const auto& sd = list.sceneData;
	constexpr uint32_t kNoOffset = ~uint32_t{0};  // = render_list::kNoPaletteOffset（本层不 import render_list）
	// palette 区：按**本帧** ObjectSkin.paletteOffset 把上一帧调色板重排到同一下标，使 shader
	// 用同一个 s.paletteOffset 读本帧（scene data binding 59）与上一帧（binding 60）两张表。
	// 重排而非按 prev 偏移直写，是为了"某帧蒙皮实例增删导致 offset 漂移"时也不会读错位。
	for (uint32_t slot = 0; slot < sd.objectSkins.size(); ++slot) {
		const auto& skin = sd.objectSkins[slot];
		if (skin.jointCount == 0u || slot >= sd.prevPaletteOffsetBySlot.size())
			continue;
		const uint32_t prevOff = sd.prevPaletteOffsetBySlot[slot];
		if (prevOff == kNoOffset || prevOff + skin.jointCount > sd.prevJointPalettes.size())
			continue;  // 首帧 / 采样失败 = 保持零（零矩阵 ⟹ 该物体速度退化，不污染别的像素）
		const uint32_t curOff = skin.paletteOffset;
		if (curOff + skin.jointCount > kVelocityHistoryPaletteCapacity)
			return std::unexpected(Error{ErrorCode::Unknown,
				"velocity: prev palette 重排越界（paletteOffset + jointCount > 2048）"});
		std::memcpy(dst + static_cast<size_t>(curOff) * kVelocityHistoryPaletteStride,
			sd.prevJointPalettes.data() + prevOff,
			static_cast<size_t>(skin.jointCount) * kVelocityHistoryPaletteStride);
	}
	// matrix 区：上一帧对象矩阵按 objectSlot 直写，容量守卫同场景表。
	const auto matricesBytes = sd.prevObjectMatrices.size() * kVelocityHistoryMatrixStride;
	if (matricesBytes > kVelocityHistoryMatrixCapacity * kVelocityHistoryMatrixStride)
		return std::unexpected(Error{ErrorCode::Unknown,
			"velocity: prevObjectMatrices exceeds capacity (same contract as objectMatrices)"});
	if (matricesBytes > 0)
		std::memcpy(dst + kVelocityHistoryMatrixOffset, sd.prevObjectMatrices.data(), matricesBytes);
	// 毒值哨兵（memset 之后重新写回；两区尾元素各自 = 容量下标那一格）。
	const uint32_t poison[4]{kVelocityHistorySentinelWord, kVelocityHistorySentinelWord,
		kVelocityHistorySentinelWord, kVelocityHistorySentinelWord};
	std::memcpy(dst + static_cast<size_t>(kVelocityHistoryPaletteCapacity)
		* kVelocityHistoryPaletteStride, poison, sizeof(poison));
	std::memcpy(dst + kVelocityHistoryMatrixOffset
		+ static_cast<size_t>(kVelocityHistoryMatrixCapacity) * kVelocityHistoryMatrixStride,
		poison, sizeof(poison));
	vmaFlushAllocation(staging.allocatorBlock->handle, staging.allocation, 0, kVelocityHistoryBytes);
	return {};
}

/**
 * P2b：透射参数区（1×vec4 viewport，binding 56）的 typed block 写端（自 `writeSceneStaging`
 * 拆出 = 函数体 100 行护栏；先例 = 同一次拆分里的 `writeSceneBulkRegions`）。与其余尾区同一条
 * 纪律：无条件写、按契约 `TransmissionParamsBlock` 整块 memcpy，字段位置只在反射生成物一处。
 * viewport 的单一来源 = RenderExtent（经 SceneFrameData），shader 不抄第二份分辨率。
 */
void writeTransmissionParamsRegion(std::byte* stage, const SceneFrameData& sd) {
	static_assert(sizeof(TransmissionParamsBlock) == kSceneDataTransmissionBytes,
		"TransmissionParamsBlock 字节形态与透射参数区容量不同源（子范围描述符 range 会失同步）");
	const TransmissionParamsBlock transmissionBlock{.viewport = sd.transmissionViewport};
	std::memcpy(stage + kSceneDataTransmissionOffset, &transmissionBlock,
		sizeof(transmissionBlock));
}

/**
 * I2 Phase 1b：点光阴影策略区（192B，binding 73）的 typed block 写端（同
 * `writeTransmissionParamsRegion` 的拆法/纪律）。整块拷 `SceneFrameData::pointShadowPolicy`
 * ——该字段已由 `fillPointShadowPolicy` 每帧编码（off/rt = 全零），本函数不再解释字段。
 */
void writePointShadowPolicyRegion(std::byte* stage, const SceneFrameData& sd) {
	static_assert(sizeof(PointShadowPolicyBlock) == kSceneDataPointShadowPolicyBytes,
		"PointShadowPolicyBlock 字节形态与点光阴影策略区容量不同源（子范围描述符 range 会失同步）");
	std::memcpy(stage + kSceneDataPointShadowPolicyOffset, &sd.pointShadowPolicy,
		sizeof(PointShadowPolicyBlock));
}

/**
 * I2 Phase 3a：点光 EVSSM face 数据区（4352B，binding 74）的 typed block 写端（同
 * `writePointShadowPolicyRegion` 的拆法/纪律）。整块拷 `SceneFrameData::pointShadowFaces`
 * ——该字段已由 `render_list_point_shadow::selectPointEvssmLights` 每帧填好
 * （off/rt/rt_ssp = 全零灯数据 + lightTileBase 全 −1），本函数不再解释字段。
 */
void writePointShadowFaceRegion(std::byte* stage, const SceneFrameData& sd) {
	static_assert(sizeof(PointShadowFaceBlock) == kSceneDataPointShadowFaceBytes,
		"PointShadowFaceBlock 字节形态与点光 face 数据区容量不同源（子范围描述符 range 会失同步）");
	std::memcpy(stage + kSceneDataPointShadowFaceOffset, &sd.pointShadowFaces,
		sizeof(PointShadowFaceBlock));
}


/**
 * scene data 的**表/数组类区**写端接缝（从 writeSceneStaging 按职责拆出）：对象矩阵 / MVP /
 * ObjectDraw / 灯数组 / B1a 蒙皮表 + 调色板 / 辐照度 SH9。与上面的 typed block 写端不同，这些区
 * 的失败形态是**容量越界**（超容量必须抛并点名，不静默截断），故返回 expected<void,Error>。
 * 纯搬移，数据与判据不变；只把 `list.sceneData.` 收成形参 `sd.`。
 */
static std::expected<void, Error> writeSceneBulkRegions(std::byte* stage, const SceneFrameData& sd) {
	// 批 11.3-1e 的 IZB 消费段（原独立 16B 区）已并入上面 ShadowParamsBlock（迁移批 S-2）。
	const auto matricesBytes = sd.objectMatrices.size() * sizeof(glm::mat4);
	if (matricesBytes > kSceneMatrixCapacity * kSceneMatrixStride)
		return std::unexpected(Error{ErrorCode::Unknown,
			"scene objectMatrices exceeds capacity (Phase 5 contract, main startup check bypassed)"});
	std::memcpy(stage + kSceneDataObjectMatrixOffset, sd.objectMatrices.data(),
		matricesBytes);
	// Phase 7b+（NV DGC 规避）：per-object MVP 表上传（尾区 @kSceneDataMvpTableOffset，
	// scene.slang readObjectMvp 消费；值 = 原 DrawArgs.mvp，位级一致）
	const auto mvpsBytes = sd.objectMvps.size() * sizeof(glm::mat4);
	if (mvpsBytes > kSceneMatrixCapacity * kSceneMatrixStride)
		return std::unexpected(Error{ErrorCode::Unknown,
			"scene objectMvps exceeds capacity (same contract as objectMatrices)"});
	std::memcpy(stage + kSceneDataMvpTableOffset, sd.objectMvps.data(), mvpsBytes);
	// Phase 7b+（续）：per-object 材质/几何表上传（@kSceneDataDrawTableOffset，
	// scene.slang readObjectDraw 消费；DrawArgs 仅剩 objectIndex）
	const auto drawsBytes = sd.objectDraws.size() * sizeof(ObjectDraw);
	if (drawsBytes > kSceneMatrixCapacity * kSceneDrawStride)
		return std::unexpected(Error{ErrorCode::Unknown,
			"scene objectDraws exceeds capacity (same contract as objectMatrices)"});
	std::memcpy(stage + kSceneDataDrawTableOffset, sd.objectDraws.data(), drawsBytes);
	// 骨骼动画 B1a：对象蒙皮表 + 关节调色板区（写端接缝在 scene_data，无设备可单测；
	// 越界即抛并点名，哨兵字节由 writeSceneSentinels 独占，写端止于容量之前）。
	if (!writeObjectSkinRegion(std::span<std::byte> {stage, kSceneDataBytes},
	                           sd.objectSkins))
		return std::unexpected(Error{ErrorCode::Unknown,
			"scene objectSkins exceeds capacity (same contract as objectDraws)"});
	if (!writeJointPaletteRegion(std::span<std::byte> {stage, kSceneDataBytes},
	                             sd.jointPalettes))
		return std::unexpected(Error{ErrorCode::Unknown,
			"scene jointPalettes exceeds capacity (same contract as objectDraws)"});
	// P2a：per-object 材质扩展表（clearcoat/sheen/透射参数/法线 Y 约定，按 objectSlot 索引）。
	// 空 span = 整区全 0 ⟹ shader 侧 normalYSign 0 归标准 +1、hasShadingExt 假 = 老场景路径。
	if (!writeObjectMaterialExtRegion(std::span<std::byte> {stage, kSceneDataBytes},
	                                  sd.objectMaterialExts))
		return std::unexpected(Error{ErrorCode::Unknown,
			"scene objectMaterialExts exceeds capacity (same contract as objectDraws)"});
	// Phase 8 批次 ④a：漫反射辐照度 SH9 上传（scene data 尾区 kSceneDataIrradianceOffset，
	// 迁移批 2 起消费端 = scene.slang binding 27 的 IrradianceBlock；静态数据，随每帧 mirror
	// 拷入）。**按生成 struct 整块写**：尺寸取 sizeof(IrradianceBlock)（与区字节数的同步
	// 由 scene_data.cppm 的 static_assert 钉死），源 = SceneFrameData::irradianceSH
	// （std::array<glm::vec4, 9> 与生成字段同型同布局）。
	std::memcpy(stage + kSceneDataIrradianceOffset, sd.irradianceSH.data(),
		sizeof(IrradianceBlock));
	// 水面 v0：参数区（P1-E2 起 16×vec4，binding 53）。与其余尾区同一条纪律：无条件写、
	// 按契约 `WaterParamsBlock` 整块 memcpy，字段位置只在反射生成物一处。
	static_assert(sizeof(WaterParamsBlock) == kSceneDataWaterBytes,
		"WaterParamsBlock 字节形态与水面区容量不同源（子范围描述符 range 会失同步）");
	const WaterParamsBlock waterBlock {
		.view = sd.waterView, .optics = sd.waterOptics, .shallow = sd.waterShallow,
		.deep = sd.waterDeep, .absorption = sd.waterAbsorption,
		.reflection = sd.waterReflection,
		.maskShapes = sd.waterMaskShapes, .maskRadii = sd.waterMaskRadii,
		.maskRadii2 = sd.waterMaskRadii2, .maskParams = sd.waterMaskParams,
	};
	std::memcpy(stage + kSceneDataWaterOffset, &waterBlock, sizeof(waterBlock));
	writeTransmissionParamsRegion(stage, sd);
	writePointShadowPolicyRegion(stage, sd);
	writePointShadowFaceRegion(stage, sd);
	return {};
}

	std::expected<void, Error> Renderer::writeSceneStaging(const FrameDrawList& list,
		uint32_t frameSlot) {
	// ③.5 scene data 上传（Phase 5 批次 2；手术 5：块体提为私有方法，语义零改动）。
	auto z = zone("drawFrame.staging");  // 批 9.5 观测：scene data 逐字段 memcpy 进 mapped 块
	auto* stage = static_cast<std::byte*>(sceneStaging[frameSlot].getMappedData());
	// 头区（144B）：契约 SceneHeaderBlock（binding 22）+ P2-I I1 尾追灯/可见度元数据。
	static_assert(sizeof(SceneHeaderBlock) == kSceneDataHeaderBytes
			&& sizeof(ObjectMatrix) == sizeof(glm::mat4),
		"SceneHeaderBlock 字节形态与头区容量不同源（列直拷前提失效）");
	const SceneHeaderBlock headerBlock = buildSceneHeaderBlock(list, *resources);
	std::memcpy(stage + kSceneDataHeaderOffset, &headerBlock, sizeof(headerBlock));
	// Phase 11 批 11.2：阴影光空间 VP 区（尾区追加，4 槽）+ 采样参数子区（3 个 vec4）
	// 迁移批 S-1：读端已换 `ConstantBuffer<ShadowViewProjBlock>`（binding 28，元素 ObjectMatrix
	// 列主序），**写端逐字节不变**——源数组尺寸与区字节数由下面这条 assert 钉死
	//（区字节数又与反射生成物 sizeof(ShadowViewProjBlock) 同源，见 scene_data.cppm）。
	static_assert(sizeof(decltype(list.sceneData.shadowViewProj)) == kSceneDataShadowMatrixBytes,
		"SceneFrameData::shadowViewProj 字节数与阴影 VP 区容量失同步");
	std::memcpy(stage + kSceneDataShadowMatrixOffset, list.sceneData.shadowViewProj.data(),
		kSceneDataShadowMatrixBytes);
	// 迁移批 S-2：阴影采样参数（splits/texel/params/atlas/pcss/evssm/evssmConst + 债-157 的
	// 逐级 depthBias）+ IZB 消费段
	// 合并成一个 `ShadowParamsBlock`（binding 29 载体），**按生成 struct 整块写**（同批 3 灯
	// 数组的做法）：字段偏移只存在于反射生成物一处，写端不再手抄 8 个基址常量（旧
	// kSceneDataShadow{Splits,Texel,Params,Atlas}Offset / Izb / Pcss / Evssm / EvssmConst 已删）。
	// IZB 段 (flag, W, H, 保留)：flag = IzbShadow 已构造（门关恒空 = 全 0 → ×1.0 逐位旁路），
	// W/H = mask 位图行距——原本就是**无条件写**（写全 0 也写），合并后仍无条件，逐位同。
	// 对象归 IzbService：本处只问「在不在 / 网格多大」，不持有它（resize 重建对它透明）。
	const auto izbExtent = izbService.shadow() ? izbService.extent() : vk::Extent2D {};
	const glm::vec4 izbParams = izbService.shadow()
		? glm::vec4 {1.0f, static_cast<float>(izbExtent.width), static_cast<float>(izbExtent.height), 0.0f}
		: glm::vec4 {};
	const ShadowParamsBlock shadowBlock {
		.splits = list.sceneData.shadowSplits,
		.texelSizes = list.sceneData.shadowTexelSizes,
		.params = list.sceneData.shadowParams,
		.atlas = list.sceneData.shadowAtlas,
		.izb = izbParams,
		.pcss = list.sceneData.shadowPcss,
		.evssm = list.sceneData.shadowEvssm,
		.evssmConst = list.sceneData.shadowEvssmConst,  // x = c（kEvssmExponent 同源）
		.depthBias = list.sceneData.shadowDepthBias,  // 逐级 NDC 偏置（债-157）
	};
	static_assert(sizeof(shadowBlock) == kSceneDataShadowParamsBytes,
		"ShadowParamsBlock 尺寸与区容量失同步（scene_data.cppm）");
	std::memcpy(stage + kSceneDataShadowParamsOffset, &shadowBlock, sizeof(shadowBlock));
	// 批 12.6 TAA 区：上一帧**抖动后** viewProj / 全场景刚体运动补偿 / 参数四元组。
	// 迁移批 S-4 起六段合并成契约 `TaaParamsBlock`（binding 30 载体），**按生成 struct 整块
	// 写**（同批 S-3 SSR 的做法）：旧的六个基址常量（kSceneDataTaa{,Motion,Params,
	// PrevContentShift,InputKernel,ClipControl}Offset）删除，字段偏移只在反射生成物一处。
	// 无条件写（192B）——TAA 关时前三段值本身无消费者（图里没有 taa pass），
	// 写它不改任何像素，且省下「按门分支写」的第二条路径（同 shadow 尾区纪律）。
	// 第四段（批 13.2 基空间输出偏移）**有**常驻消费者（tonemap 三条路线都在），但门关时
	// 值 = 全 0 ⟹ `uv + 0` 逐位 = `uv`，红线仍成立。
	// mat4 → ObjectMatrix 的**列直拷**与旧的「memcpy 64B」逐字节同（glm 是 col_major）。
	static_assert(sizeof(TaaParamsBlock) == sizeof(glm::mat4) * 2 + 4 * sizeof(glm::vec4),
		"TaaParamsBlock 字节形态与「2×mat4 + 4×vec4」不同源（契约 struct 出现 padding？）");
	const TaaParamsBlock taaBlock {
		.prevViewProj = ObjectMatrix {.c0 = list.sceneData.taaPrevViewProj[0],
		                              .c1 = list.sceneData.taaPrevViewProj[1],
		                              .c2 = list.sceneData.taaPrevViewProj[2],
		                              .c3 = list.sceneData.taaPrevViewProj[3]},
		.motion = ObjectMatrix {.c0 = list.sceneData.taaMotion[0], .c1 = list.sceneData.taaMotion[1],
		                        .c2 = list.sceneData.taaMotion[2], .c3 = list.sceneData.taaMotion[3]},
		.params = list.sceneData.taaParams,
		.prevContentShift = list.sceneData.taaPrevContentShift,
		.inputKernel = list.sceneData.taaInputKernel,
		.clipControl = list.sceneData.taaClipControl,
	};
	static_assert(sizeof(taaBlock) == kSceneDataTaaBytes,
		"TaaParamsBlock 尺寸与 TAA 区容量失同步（scene_data.cppm）");
	std::memcpy(stage + kSceneDataTaaOffset, &taaBlock, sizeof(taaBlock));
	// Phase 15 批 15.1 SSR 区：本帧**抖动后** proj·view（与 @64 skyInvViewProj 严格互逆）
	// + 参数 vec4 + 门控 vec4。迁移批 S-3 起三段合并成契约 `SsrParamsBlock`（binding 31
	// 载体），**按生成 struct 整块写**：旧的三个基址常量（kSceneDataSsr{,Params,Gate}Offset）
	// 删除，字段偏移只在反射生成物一处。无条件写（96B，交付时无消费者也不改像素，同 shadow/
	// TAA 尾区纪律：门关路径也保证值正确，省「按门分支写」的第二条路径）。
	// mat4 → ObjectMatrix 的**列直拷**与旧的「memcpy 64B」逐字节同（glm 是 col_major，
	// mat[i] = 第 i 列；下面第一条 assert 钉住两者同尺寸，viewProj 在偏移 0 由生成物 assert 钉）。
	static_assert(sizeof(ObjectMatrix) == sizeof(glm::mat4)
			&& sizeof(SsrParamsBlock) == sizeof(glm::mat4) + 2 * sizeof(glm::vec4),
		"ObjectMatrix 与 glm::mat4 字节形态不同源，或契约 struct 出现 padding（列直拷前提失效）");
	const SsrParamsBlock ssrBlock {
		.viewProj = ObjectMatrix {.c0 = list.sceneData.ssrViewProj[0], .c1 = list.sceneData.ssrViewProj[1],
		                          .c2 = list.sceneData.ssrViewProj[2], .c3 = list.sceneData.ssrViewProj[3]},
		.params = list.sceneData.ssrParams,
		.gate = list.sceneData.ssrGate,
	};
	static_assert(sizeof(ssrBlock) == kSceneDataSsrBytes,
		"SsrParamsBlock 尺寸与 SSR 区容量失同步（scene_data.cppm）");
	std::memcpy(stage + kSceneDataSsrOffset, &ssrBlock, sizeof(ssrBlock));
	// Phase 15 批 15.2 子步 A：湿面参数区（身份调制系数 + 空间变化形状参数，2×vec4）。
	// 无条件写（同 ssrParams/ssrGate 尾区纪律：门关路径也保证值正确，省第二条分支）。
	// 🔴 迁移批复补（scene data 收口后补做批 1 明确 defer 的**写侧半截**）：改成按契约
	// `WetParamsBlock` **整块写**，与其余 11 个区同形。旧写法是两次 memcpy，用
	// `kSceneDataWetSpatialOffset = 区首 + 16u` 这个**字面量 16** 表达 spatial 的位置，
	// 而同一事实的另一份在反射生成物 `offsetof(WetParamsBlock, spatial)` 里——两源之间
	// 当时**没有任何 assert 相连**（`scene_data.cppm` 旧注释声称的"双钉"第二钉实际不存在，
	// 那种"文档说有护栏"比"没护栏"更坏）。整块写之后字面量与子区常量一起消失，
	// 字段位置只剩契约一处；调换 shader 侧字段序 ⟹ 写端自动跟随，不再有读错成员的形态。
	static_assert(sizeof(WetParamsBlock) == kSceneDataWetBytes
		, "WetParamsBlock 字节形态与湿面区容量不同源（子范围描述符 range 会失同步）");
	const WetParamsBlock wetBlock {
		.params = list.sceneData.wetParams, .spatial = list.sceneData.wetSpatial };
	std::memcpy(stage + kSceneDataWetOffset, &wetBlock, sizeof(wetBlock));
	// 簇化轴 ★1-a1i：per-object 簇区间表（尾区 @724224，stride 16 × 4096）。表由装配层启动期
	// 扫产物 groups 得到、经 registry ctx 走到这里（生产者与索引口径 → SceneFrameData::clusterRanges）。
	// 写入本体在 scene_data::writeClusterRangeRegion（**无设备 ⟹ 可单测**：门关整区全 0 /
	// 有效段之外清零两条都在 tests/test_meshlet_ranges 里逐字节验）。
	// 🔴 本批零消费者（读取点归 ★1-a1 的 mesh shader），写它不改任何像素。
	if (!writeClusterRangeRegion(std::span<std::byte> {stage, kSceneDataBytes},
	                             list.sceneData.clusterRanges))
		return std::unexpected(Error {
			ErrorCode::Unknown,
			"scene clusterRanges exceeds capacity (same contract as objectDraws)" });
	// RTGI 探针网格参数区（尾区 @790016，144B = 9×vec4）：light.frag 的 GI 项（9 均 3D 纹理 +
	// 本块；surfaceParams = 阶段 3 表面探针消费门 + RT 原点平移；后三条 = 布局占位 + 共享平移 + final 门）。
	// 无条件写（同尾区纪律：门关 = consume 0，shader 早退，不读采样坐标的物理含义）。
	// 🔴 写入本体在 `frame_draw_list::writeRtgiRegion`（**整块拷贝**，不在这里逐字段拼
	// `RtgiParamsBlock`）——这里曾经就是那个拼块列表，M1-B 加了三条字段而它没跟上，
	// 结果那条 GI 分支静默失效而画面照出。为什么必须整块 + 判据在哪 → 那个函数头。
	writeRtgiRegion(std::span<std::byte> {stage, kSceneDataBytes}, list.sceneData);
	// 表/数组类区（容量闸门 + 抛错口径 → writeSceneBulkRegions 头注）
	if (auto written = writeSceneBulkRegions(stage, list.sceneData); !written)
		return written;
	// P2-I I1：前向灯表写进本帧槽 staging（超运行期容量 = 显式 Error，不截断）。
	if (auto written = resources->updateForwardLightBuffer(
			list.sceneData.lightArray, list.sceneData.lightCount,
			forwardLightStaging[frameSlot]); !written)
		return written;
	// ReSTIR DI Stage 2：门开 = 把本帧 DI 灯表写进独立 host-visible storage buffer。门关 =
	// 一个字段都不碰（buffer 也根本没分配）。消费者 = deferred `light` pass binding 57；
	// 这里保证它读到的是**本帧**的灯表（不是上一帧残值）。
	if (auto updated = updateDiLightsIfEnabled(list, frameSlot); !updated)
		return updated;
	// D 批：门开 = 把上一帧调色板/矩阵写进独立历史 staging（门关首行早退、零命令）。
	if (auto updated = writeVelocityHistoryIfEnabled(list, frameSlot); !updated)
		return updated;
	return {};
}

}  // namespace Knodax
