/**
 * vfx_sim_body —— VFX 粒子模拟的 compute 节点体（kdxframe，门 `vfx.enabled`）。
 *
 * ## 它录什么
 *
 * 一条 bodyOwned compute pass 内两段 dispatch（顺序即数据流，图不判）：
 *  1. 上传本帧三张表（生成指令 / emitter 参数 / LUT）并清零首帧粒子池（池负责拷贝，
 *     本类发 OffGraphSync 的 transfer→compute 边）；
 *  2. `vfx_spawn.comp`：一组一命令（组数 = 命令数，schema 的 kVfxSpawnThreads 跨步 count）；
 *  3. spawn→simulate 的粒子 buffer 边（写 → 读写）；
 *  4. `vfx_simulate.comp`：一线程一粒子（组数按 kVfxSimThreads 对活动区间上取整）；
 *  5. simulate→draw 的粒子 buffer 边（写 → 图形读）。
 *
 * ## 门关 = 装配层根本不构造本类
 *
 * `vfx.enabled=false` 时终图里没有 `vfx_sim` pass，`main_scene` 不建池/运行时/本类 ⟹
 * 零 buffer、零槽、零 shader object、零命令（构造性保证，不是"建了不录"）。本类内部不另写
 * 门位：图里有 pass 才有人构造它（与 water/IZB 节点体同一条纪律）。
 *
 * ## 与时间轴的分工
 *
 * 时间轴求值在 `VfxRuntime::update`（帧系统里，不在本 pass 体内）。本类只读它的本帧输出
 * （命令/表/draw 批）并做「上传 + dispatch」这一层；CPU 不在这里数粒子。
 */

export module vfx_sim_body;

import kdxstd;
import kdxvk;
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor heap 尺寸 + compute 访问日志）
import shader;                // makeMappedCompute / HeapSlot
import compute_registry;      // ComputePassBody
import compute_push_types_generated;  // VfxSpawnThreads / VfxSpawnPush / VfxSimPush
import vfx_particles_types_generated;  // kVfxMaxParticles / kVfxSimThreads
import vfx_runtime;           // VfxRuntime（本帧输出）
import vfx_particle_pool;     // VfxParticlePool（上传 + 四枚槽）
import vfx_pool_contract;     // VfxPoolBuffer
import offgraph_sync;         // OffGraphSync / RgSyncEdgeId 边名
import frame_draw_list;       // FrameDrawList（setFrameContext 注入）
import render_graph;          // RgPassPlan
import profiler;              // profilerAddCommands

namespace Knodax {

/**
 * `vfx_sim` compute pass 的节点体（bodyOwned：组数由本类按活动实例算）。
 *
 * 生命周期：池/运行时归装配层，本类只持引用；sync 归装配层（声明先于注册表 ⟹ 本类先毁）。
 */
export class VfxSimBody final : public ComputePassBody {
public:
	/**
	 * 建两枚 shader object 并烘 binding mapping（名字→号查生成接口表，不手抄）。
	 * @param device    设备层
	 * @param resources 资源层（descriptor 尺寸 + compute 访问日志）
	 * @param runtime   时间轴运行时（本帧输出的生产者）
	 * @param pool      GPU 粒子池（四枚槽与上传）
	 * @param sync      图外同步发射账（本类发自己那四条边）
	 * @throw std::runtime_error SPV 加载 / binding 名解析 / 未申报 hazard 失败
	 */
	VfxSimBody(DeviceContext& device, Resources& resources, VfxRuntime& runtime,
		VfxParticlePool& pool, OffGraphSync& sync);

	/** bodyOwned 契约：本类自己 dispatch。 */
	bool ownsDispatch() const override { return true; }

	/** 保存本帧绘制列表（本类只用它的存在性；矩阵不进 compute）。 */
	void setFrameContext(const FrameDrawList& list) override { frameList = &list; }

	/** 注入本帧帧槽（staging 环下标）。 */
	void setFrameSlot(uint32_t slot) override { frameSlot = slot; }

	/**
	 * 录上传 + 两段 dispatch 与四条图外边。
	 * @param cmd          本帧命令缓冲
	 * @param pass         编译 pass 计划（本类不用分组数）
	 * @param groups       bodyOwned 占位（不使用）
	 * @param sizeExtent   不使用（dispatch 尺寸不来自图像附件）
	 * @param renderExtent 不使用
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	vk::raii::ShaderEXT spawnShader = nullptr;     ///< vfx_spawn.comp 的 shader object
	vk::raii::ShaderEXT simulateShader = nullptr;  ///< vfx_simulate.comp 的 shader object
	VfxRuntime& runtime;      ///< 时间轴运行时（不拥有）
	VfxParticlePool& pool;    ///< GPU 粒子池（不拥有）
	OffGraphSync& sync;      ///< 图外同步账（不拥有）
	const FrameDrawList* frameList = nullptr;  ///< 仅本次 record 有效
	uint32_t frameSlot = 0;   ///< 本帧帧槽（staging 环下标）
};

VfxSimBody::VfxSimBody(DeviceContext& device, Resources& resources, VfxRuntime& runtimeCtx,
	VfxParticlePool& poolCtx, OffGraphSync& syncCtx)
	: runtime(runtimeCtx), pool(poolCtx), sync(syncCtx) {
	const uint32_t descriptorSize = resources.getDescriptorHeap().getDescriptorSize();
	const std::vector<std::pair<std::string_view, HeapSlot>> spawnBindings{
		{"particles", HeapSlot{pool.slot(VfxPoolBuffer::particles)}},
		{"spawnCommands", HeapSlot{pool.slot(VfxPoolBuffer::spawn)}},
		{"emitterParams", HeapSlot{pool.slot(VfxPoolBuffer::emitters)}},
		{"curveLut", HeapSlot{pool.slot(VfxPoolBuffer::lut)}},
	};
	spawnShader = makeMappedCompute(device.getDevice(),
		"generated_shaders/vfx_spawn.comp.spv", spawnBindings, descriptorSize,
		&resources.computeAccessLog());
	const std::vector<std::pair<std::string_view, HeapSlot>> simulateBindings{
		{"particles", HeapSlot{pool.slot(VfxPoolBuffer::particles)}},
		{"emitterParams", HeapSlot{pool.slot(VfxPoolBuffer::emitters)}},
		{"curveLut", HeapSlot{pool.slot(VfxPoolBuffer::lut)}},
	};
	simulateShader = makeMappedCompute(device.getDevice(),
		"generated_shaders/vfx_simulate.comp.spv", simulateBindings, descriptorSize,
		&resources.computeAccessLog());
}

void VfxSimBody::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& /*groups*/, vk::Extent2D /*sizeExtent*/,
	vk::Extent2D /*renderExtent*/) {
	if (frameList == nullptr)
		throw std::runtime_error("vfx_sim: 节点体被录但执行器没有注入帧上下文");
	const VfxFrameOutput& out = runtime.output();
	// 四条边与上传每帧恒发（门 = 图里有 vfx_sim pass，与 IZB 的基础边同一口径）：
	// 无活动实例时 span 为空 ⟹ 零拷贝、零 dispatch，只剩几条空 barrier。
	// 不按「本帧有没有实例」再开子门：那会让门位依赖节点体刚做过的判断（自证）。
	const VkBuffer particles = pool.bufferHandle(VfxPoolBuffer::particles);

	pool.writeFrame(out.spawnCommands, out.emitters, out.lut, frameSlot);
	profilerAddCommands(pool.recordUpload(cmd, frameSlot));
	// 上传（transfer write）→ spawn/simulate 读三张表。
	sync.emit(cmd, RgSyncEdgeId::vfxUploadToSim);
	// 粒子池跨帧写前依赖：上一帧 draw 读 + simulate 写 → 本帧 spawn 写。
	sync.emit(cmd, RgSyncEdgeId::vfxParticlesPriorToSim, vk::Buffer{particles});

	if (!out.spawnCommands.empty()) {
		const VfxSpawnPush push{
			.commandCount = static_cast<uint32_t>(out.spawnCommands.size()),
			.particleCapacity = kVfxMaxParticles,
			.emitterCount = out.emitterCount,
			.pad0 = 0u,
		};
		const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
		const std::array<vk::ShaderEXT, 1> handles = {*spawnShader};
		cmd.bindShadersEXT(stages, handles);
		cmd.pushDataEXT(vk::PushDataInfoEXT(0,
			vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		// 一组一命令（vfx_spawn.comp 用 SV_GroupID 选命令，组内线程跨步 count）。
		cmd.dispatch(static_cast<uint32_t>(out.spawnCommands.size()), 1, 1);
	}

	// spawn 写 → simulate 读写（spawn 未派时是一条空序；不另开子门，见边表行注释）。
	sync.emit(cmd, RgSyncEdgeId::vfxSpawnToSimulate, vk::Buffer{particles});

	if (out.particleCount > 0) {
		const VfxSimPush push{
			.particleBase = out.particleBase,
			.particleCount = out.particleCount,
			.dt = out.dtSeconds,
			.emitterCount = out.emitterCount,
		};
		const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
		const std::array<vk::ShaderEXT, 1> handles = {*simulateShader};
		cmd.bindShadersEXT(stages, handles);
		cmd.pushDataEXT(vk::PushDataInfoEXT(0,
			vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		// 一线程一粒子，尾线程由 shader 守卫。
		const uint32_t groupsX = (out.particleCount + kVfxSimThreads - 1u) / kVfxSimThreads;
		cmd.dispatch(groupsX, 1, 1);
	}

	// simulate 写 → vfx_draw 的 task/mesh 读（在 sim 末尾发：之后到 draw 之间无别的写者）。
	sync.emit(cmd, RgSyncEdgeId::vfxParticlesToDraw, vk::Buffer{particles});
}

}  // namespace Knodax
