module;
#include <stddef.h>  // offsetof 宏（不经 import 传递）
#include <vulkan/vulkan.h>  // DGC C 结构体（v357 vulkan.hpp 无 vk:: 包装；C 头解析 ~0.4s）
export module vk_indirect_commands;

import kdxstd;
import kdxvk;
import kdxlogger;
import vk_device;
import shader_registry;
import gpu_cull;  // CullSequence（layout indirectStride 与 token 偏移同源；经其 export import）

namespace Knodax {

/**
 * DGC（VK_EXT_device_generated_commands）命令生成子系统（Phase 7b 批次 5；**NVIDIA 路**——
 * main 仅在 DeviceContext::getDgcSupport().graphicsIndirect = true 时构造；RADV graphics
 * 能力 = false → 不构造，Renderer 走读回重放回退）。消费与 GpuCull 同一条 cull 序列
 *（CPU args + GPU 可见性，sizeof(CullSequence) 步长），执行集/序列地址/计数全经
 * VkGeneratedCommandsInfoEXT 随 execute 传递（v357 形态——无
 * vkCmdBindIndirectExecutionSet/SetSequenceAddress 命令，见 docs/device_generated_commands_research.md）。
 * 布局契约（layout TOC，indirectStride = sizeof(CullSequence)，descriptor heap 下
 * pipelineLayout = null）：
 *   execSlotFrag EXECUTION_SET（shaderStages = MESH|FRAGMENT → 序列读 2 个连续 u32，
 *        LSB→MSB = frag@0 / mesh@4；execution set 下标 2j = 条目 j 的 frag、2j+1 = mesh，
 *        CPU writeSequenceStaging 按同约定写 execSlot）
 *   drawArgs PUSH_DATA（DrawArgs 4B = 仅 objectIndex，Phase 7b+ → 序列原始字节推入 shader push 区）
 *   meshCmdX DRAW_MESH_TASKS（VkDrawMeshTasksIndirectCommandEXT；x=0 = 被剔 no-op）
 * 三个 token.offset 全部 = offsetof(Knodax::CullSequence, …)（cull_tables 反射生成物），
 * 本文件零字节字面量；逐字段偏移的独立判据 = tests/test_cull_tables_layout.cppm。
 * 每帧单段（隐式 preprocess——isPreprocessed=FALSE 驱动内部完成生成+同步，显式两段路
 * 需为 preprocess 另备"录制中且绑好初始 shader 态"的 stateCommandBuffer，复杂度不值）：
 *   bindInitialShaders + execute：主 CB opaque pass 内（render pass 中）——
 *   VUID-11053 要求含 EXECUTION_SET token 的布局执行前，execution set 初始 shader 态
 *   （首条目 frag+mesh 对）已绑于该 CB；sequenceCountAddress = count buffer @4 =
 *   candidate 数（非紧凑，被剔序列 = x=0 no-op，仍消耗序列槽）
 */
export class DgcCommands {
   public:
	/**
	 * 构建 DGC 命令生成子系统（启动期一次性，管线表建完 + GpuCull 表定后）：
	 * layout（3 token）+ execution set（SHADER_OBJECTS，容量 = 2×管线表条目，初始态 =
	 * **首个候选条目** frag+mesh，然后**只把候选条目**按 2j=frag / 2j+1=mesh 写入）+ preprocess
	 * buffer（内存需求按序列容量查询，memoryTypeBits 严格匹配分配；**按帧槽 ×
	 * framesInFlight**——VUID-...-preprocessAddress-11142：同一 preprocess 区不得被
	 * 一条以上 execute 复用，隐式路每帧 execute 都写它）。
	 *
	 * 🔴 **execution set 成员 = 序列可能引用的条目**（`candidates` 的 pipelineIndex 集），
	 * 不是整张管线表：VUID-vkUpdateIndirectExecutionSetShaderEXT-None-11148 要求 set 里每个
	 * fragment shader 与初始态**输出接口逐位相同**，而管线表里还有 shadow（输出 []）/
	 * izb_mask / 透明 / 全屏 pass（输出 1 个）等别的 pass 的条目——早先"全条目一次写入"
	 * 在 NVIDIA 上每轮报 10 条 VUID-11148（VVL duplicate 上限截断，真实条数更多）。
	 * @param device 设备层（layout/execution set 创建 + 内存查询 + physical device 内存属性）
	 * @param registry 管线表（execution set 容量/shader 句柄/输出接口签名来源）
	 * @param candidates cull 候选表（GpuCull::entries()：execSlot 的 pipelineIndex 唯一来源）
	 * @param framesInFlight preprocess buffer 槽数（= FrameSession::kFramesInFlight）
	 * @note 容量超 maxIndirectShaderObjectCount、候选为空、或候选间 fragment 输出接口不一致
	 *       抛 std::runtime_error（main 据此回落重放路）
	 */
	DgcCommands(Knodax::DeviceContext& device, const Knodax::ShaderRegistry& registry,
		std::span<const Knodax::CullEntry> candidates, uint32_t framesInFlight);
	/** 析构：销毁 preprocess buffer/内存 + execution set + layout（main 栈对象，析构先于 DeviceContext）。 */
	~DgcCommands();
	/** 禁止拷贝（GPU 资源句柄独占，main 栈对象唯一持有）。 */
	DgcCommands(const DgcCommands&) = delete;
	/** 禁止拷贝赋值（GPU 资源句柄独占，main 栈对象唯一持有）。 */
	DgcCommands& operator=(const DgcCommands&) = delete;
	/** @return 子系统是否就绪（layout 创建成功；Renderer 据此选 DGC execute / 读回重放）。 */
	[[nodiscard]] bool active() const { return layout != VK_NULL_HANDLE; }
	/** @return 序列容量（execute 的 maxSequenceCount；= 构造期 candidateCount）。 */
	[[nodiscard]] uint32_t maxSequenceCount() const { return seqCapacity; }
	/**
	 * 绑定 execution set 初始 shader 态（首条目 frag+mesh）到命令缓冲——
	 * recordExecute 前必调（VUID-vkCmdExecuteGeneratedCommandsEXT-...-11053）。
	 * @param cmd 命令缓冲（录制期）
	 */
	void bindInitialShaders(vk::raii::CommandBuffer& cmd) const;
	/**
	 * 热重载（Phase 10 批 10.4）：把 execution set 槽 2j（frag）/2j+1（mesh）指向新句柄
	 * （与启动期写入同路 vkUpdateIndirectExecutionSetShaderEXT）。entryIndex 0 时同步刷
	 * initialShaders（bindInitialShaders 数据源）。
	 * **前置契约 = GPU idle（waitForIdle 后调）**——execution set 不得被 in-flight
	 * execute 引用时更新（VU 9322 族）；新句柄须带 INDIRECT_BINDABLE（本管线表恒带，
	 * VUID-VkWriteIndirectExecutionSetShaderEXT-shaderHandle-09329）。
	 * entryIndex 超出容量 或 **不是 cull 候选条目**（shadow/light/全屏 pass 等别的 pass
	 * 条目 = 从未写进 set，也不属于序列可引用集）= 忽略。🔴 后半条是 VUID-...-11148 的
	 * 防线：热重载会遍历整张管线表，若让非候选条目写进 set，启动期修好的接口一致性
	 * 会在第一次热重载后复发。
	 */
	void updateShaderPair(uint32_t entryIndex, vk::ShaderEXT fragHandle, vk::ShaderEXT meshHandle);
	/**
	 * 录制 execute（主 CB，render pass 内——替换 opaque 段逐 draw 循环）。
	 * @param cmd 命令缓冲（录制期）
	 * @param sequenceAddress 序列 buffer device 地址
	 * @param sequenceCountAddress 计数 u32 device 地址（count buffer @4 = candidate 数，GPU 写）
	 * @param frameSlot 本帧 in-flight slot（选 preprocess 槽，11142 跨帧不重叠）
	 */
	void recordExecute(vk::raii::CommandBuffer& cmd, VkDeviceAddress sequenceAddress,
		VkDeviceAddress sequenceCountAddress, uint32_t frameSlot) const;

   private:
	/** ① 创建 3-token layout（EXECUTION_SET + PUSH_DATA + DRAW_MESH_TASKS）。 */
	void createLayout();
	/** ② 创建 execution set（SHADER_OBJECTS）并写入**候选条目**的 shader 对（接口一致性在此断言）。 */
	void createExecutionSet(const Knodax::ShaderRegistry& registry,
		std::span<const Knodax::CullEntry> candidates, uint32_t capacity);
	/** ③ 按 memReq 严格匹配 memoryType 分配 preprocess buffer（×framesInFlight 槽）。 */
	void createPreprocessBuffer(const Knodax::DeviceContext& vkDevice, uint32_t framesInFlight);
	/**
	 * 释放已创建句柄（析构与构造失败共用；半构造对象不会走析构，构造期 throw 必须自己清）。
	 * 全部句柄 in-place 置空，可重复调用。
	 */
	void release() noexcept;

	// DGC 入口点运行时解析（loader 不导出设备级扩展全局符号——texture_upload
	// writeResourceDescriptorsEXT 同款先例：vkGetDeviceProcAddr；构造期一次性；
	// 7 入口点 = 隐式 preprocess 路所需，不含 vkCmdPreprocessGeneratedCommandsEXT）
	PFN_vkCreateIndirectCommandsLayoutEXT pfnCreateLayout = nullptr;
	PFN_vkDestroyIndirectCommandsLayoutEXT pfnDestroyLayout = nullptr;
	PFN_vkCreateIndirectExecutionSetEXT pfnCreateSet = nullptr;
	PFN_vkDestroyIndirectExecutionSetEXT pfnDestroySet = nullptr;
	PFN_vkUpdateIndirectExecutionSetShaderEXT pfnUpdateSetShader = nullptr;
	PFN_vkGetGeneratedCommandsMemoryRequirementsEXT pfnGetMemReq = nullptr;
	PFN_vkCmdExecuteGeneratedCommandsEXT pfnCmdExecute = nullptr;

	VkDevice device = VK_NULL_HANDLE;  // 原始句柄（dtor 销毁 layout/execution set/buffer）
	VkIndirectCommandsLayoutEXT layout = VK_NULL_HANDLE;
	VkIndirectExecutionSetEXT executionSet = VK_NULL_HANDLE;
	std::array<VkShaderEXT, 2> initialShaders{};  // execution set 初始态（首个候选条目；slot0=frag slot1=mesh）
	std::vector<uint8_t> candidateEntry;  // 条目下标 → 是否 cull 候选（execution set 写入/热重载的准入判据）
	uint32_t execSlotCapacity = 0;  // 槽号上界（= 2×管线表条目数；稀疏写入，未写槽保持初始态）
	VkBuffer preprocessBuffer = VK_NULL_HANDLE;  // preprocess 工作缓冲（driver 读写，地址进 info）
	VkDeviceMemory preprocessMem = VK_NULL_HANDLE;
	VkDeviceAddress preprocessAddress = 0;
	VkDeviceSize preprocessSize = 0;
	VkDeviceSize preprocessSlotStride = 0;  // 单槽大小（= preprocessSize 对齐到 req.alignment）
	uint32_t preprocessSlots = 1;           // 槽数（= framesInFlight）
	uint32_t seqCapacity = 0;  // 序列容量（maxSequenceCount，构造期冻结）
};

/**
 * 静态 shader DGC 路（spike：git:docs/archive/radv_static_dgc_spike.md）——面向"graphics 执行已实现、
 * 只缺 per-sequence shader 绑定"的设备（RADV：binding 子集仅 COMPUTE，但全集 14 stage 含
 * MESH|FRAGMENT，且 pNext 静态 shader 无子集要求，spec VU-11080）。与 DgcCommands 的差异：
 *   - layout 2 token（无 EXECUTION_SET）：@8 PUSH_DATA（DrawArgs 4B）+ @108 DRAW_MESH_TASKS；
 *   - 每管线条目一次 Execute，静态 shader 经 VkGeneratedCommandsInfoEXT.pNext 挂
 *     VkGeneratedCommandsShaderInfoEXT{frag, mesh}（VU-10241：IES 必须 NULL）；
 *   - 序列 = GpuCull fanout 的 per-entry 满槽孔洞流（120B 步长、条目内 candidate 序，
 *     孔洞 = x=0 no-op）；sequenceCount 全条目复用 count buffer @4（= candidate 数）；
 *   - preprocess 区 = entryCount × framesInFlight 槽（VU-11142 每 execute 独占，
 *     槽号 = entry×FIS + frameSlot）；
 *   - 无 bindInitialShaders（VU-11053 仅约束含 EXECUTION_SET token 的布局）。
 * main 仅 staticGraphicsIndirect && 非 graphicsIndirect && diagnostics.dgcStatic 时构造；
 * 构造抛异常 → 回落读回重放（与 DgcCommands 同契约）。
 */
export class DgcStaticCommands {
   public:
	/**
	 * 构建（启动期，管线表 C3 段后 + GpuCull 表定后）：layout + preprocess buffer
	 * （memReq 查询 IES=NULL + pNext 挂条目 0 ShaderInfo——VU-11012 对查询同样生效）。
	 * @param device 设备层
	 * @param registry 管线表（shader 句柄来源；仅前 entryCount 条）
	 * @param maxSequenceCount 序列容量（= GpuCull::candidateCount）
	 * @param entryCount per-entry 流数（= GpuCull 构造期的管线表条目数——sky/light 条目
	 *   在其后加入、非 candidate，须用同一数保证流布局一致）
	 * @param framesInFlight 帧槽数（preprocess 槽 = entryCount × framesInFlight）
	 */
	DgcStaticCommands(Knodax::DeviceContext& device, const Knodax::ShaderRegistry& registry,
		uint32_t maxSequenceCount, uint32_t entryCount, uint32_t framesInFlight);
	/** 析构：销毁 preprocess buffer/内存 + layout。 */
	~DgcStaticCommands();
	/** 禁止拷贝（GPU 资源句柄独占）。 */
	DgcStaticCommands(const DgcStaticCommands&) = delete;
	/** 禁止拷贝赋值（GPU 资源句柄独占）。 */
	DgcStaticCommands& operator=(const DgcStaticCommands&) = delete;
	/** @return 子系统是否就绪（layout 创建成功）。 */
	[[nodiscard]] bool active() const { return layout != VK_NULL_HANDLE; }
	/** @return 管线条目数（= per-entry 流数 = 帧内 Execute 次数）。 */
	[[nodiscard]] uint32_t entryCount() const { return static_cast<uint32_t>(entryShaders.size()); }
	/**
	 * 热重载（Phase 10 批 10.4）：把 entryShaders[entryIndex] 刷成新句柄（静态路 execute
	 * 直接引用 entryShaders，重建管线后必须同步，否则 pNext 挂的是已销毁旧句柄 = UAF）。
	 * 与 DgcCommands 同契约：**前置 = GPU idle（waitForIdle 后调）**。
	 * entryIndex 越界（非 candidate 条目）= 忽略。
	 */
	void updateEntryShader(uint32_t entryIndex, vk::ShaderEXT fragHandle, vk::ShaderEXT meshHandle) {
		if (entryIndex >= entryShaders.size())
			return;
		entryShaders[entryIndex] = {static_cast<VkShaderEXT>(fragHandle),
			static_cast<VkShaderEXT>(meshHandle)};
	}
	/**
	 * 录制条目 entryIndex 的 execute（主 CB，render pass 内——替换 opaque 段逐 draw 循环）。
	 * @param cmd 命令缓冲（录制期）
	 * @param entryIndex 管线条目下标（选静态 shader 对 + preprocess 槽 + 流行基址由调用方算）
	 * @param streamAddress 该条目的流行基址 device 地址（GpuCull 流 buffer + entry×容量×120）
	 * @param sequenceCountAddress 计数 u32 device 地址（count buffer @4，全条目共用）
	 * @param frameSlot 本帧 in-flight slot
	 */
	void recordExecute(vk::raii::CommandBuffer& cmd, uint32_t entryIndex,
		VkDeviceAddress streamAddress, VkDeviceAddress sequenceCountAddress,
		uint32_t frameSlot) const;

   private:
	/** ② 按 memReq 严格匹配 memoryType 分配 preprocess buffer（×framesInFlight 槽）。 */
	void createPreprocessBuffer(const Knodax::DeviceContext& vkDevice, uint32_t entryCount,
		uint32_t framesInFlight);

	// DGC 入口点（同 DgcCommands：loader 不导出设备级扩展符号，vkGetDeviceProcAddr；
	// 静态路无 execution set → 4 个）
	PFN_vkCreateIndirectCommandsLayoutEXT pfnCreateLayout = nullptr;
	PFN_vkDestroyIndirectCommandsLayoutEXT pfnDestroyLayout = nullptr;
	PFN_vkGetGeneratedCommandsMemoryRequirementsEXT pfnGetMemReq = nullptr;
	PFN_vkCmdExecuteGeneratedCommandsEXT pfnCmdExecute = nullptr;

	VkDevice device = VK_NULL_HANDLE;
	VkIndirectCommandsLayoutEXT layout = VK_NULL_HANDLE;
	std::vector<std::array<VkShaderEXT, 2>> entryShaders;  // 逐条目 {frag, mesh}（pNext 静态态）
	VkBuffer preprocessBuffer = VK_NULL_HANDLE;
	VkDeviceMemory preprocessMem = VK_NULL_HANDLE;
	VkDeviceAddress preprocessAddress = 0;
	VkDeviceSize preprocessSize = 0;
	VkDeviceSize preprocessSlotStride = 0;
	uint32_t preprocessSlots = 1;   // = entryCount × framesPerEntry
	uint32_t framesPerEntry = 1;    // preprocess 槽步长维（= framesInFlight；槽号 = entry×此值+frameSlot）
	uint32_t seqCapacity = 0;
	/** 释放已创建句柄（析构与构造失败共用；半构造对象不会走析构，构造期 throw 必须自己清）。 */
	void release() noexcept;
};

}  // namespace Knodax
