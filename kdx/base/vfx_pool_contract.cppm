/**
 * vfx_pool_contract —— VFX 粒子池的**容量与字节数**（kdxbase，零设备、零文件 IO）。
 *
 * ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
 *
 * 同一组「池有多大」的事实有两个消费者，且它们住在不同层：
 *  - 图侧（kdxscene 的 `vfx_graph_contracts`）：把四张 buffer 附件登记进图注册表，
 *    并给编译器的写上界对账；
 *  - 设备侧（kdxgfx 的 GPU 粒子池）：真的按这组字节数分配 VMA buffer 与 descriptor 槽。
 *
 * kdxgfx **不能** import kdxscene（分层只向下），所以公式不能只住在 `vfx_graph_contracts`。
 * 在这里声明一次、两边各自 import，是「单一来源」在该分层下的唯一形态；kdxscene 那份
 * 只做 `vk::DeviceSize` 的收窄并负责注册，不再写第二份公式。
 *
 * ## 单一来源
 *
 * 所有字节数 = `sizeof(生成结构体) × 容量常量`，**不手抄任何字节数**。
 * `kVfxMaxParticles` / `kVfxLutSamples` 来自 shader 契约生成物（`vfx_particles_schema.lua`
 * → `just reflect`）；`kVfxMaxSpawnCommands` / `kVfxMaxEmitters` / `kVfxLutChannels` 是
 * CPU 侧每帧批量上限，声明在这里。
 *
 * 返回值是 `uint64_t` 而不是 `vk::DeviceSize`：kdxbase 整层不允许 import kdxvk
 *（分层红线），调用点收窄（两者同为 64 位无符号，收窄零损失）。
 */

export module vfx_pool_contract;

import kdxstd;
import vfx_particles_types_generated;  // sizeof(Vfx*) 与 kVfxMaxParticles / kVfxLutSamples

namespace Knodax {

/** 每帧 spawn 指令表的容量（条）。CPU 每帧只写小批量指令，256 条覆盖多实例一帧的峰值。 */
export inline constexpr uint32_t kVfxMaxSpawnCommands = 256;
/** 每帧 emitter 参数表的容量（个）。与生成指令表同档，按活动效果峰值留量。 */
export inline constexpr uint32_t kVfxMaxEmitters = 256;
/** overLife LUT 的通道数：size / color / spin 三组 offset+count（见 `VfxEmitterGpu` 字段）。 */
export inline constexpr uint32_t kVfxLutChannels = 3;
/** LUT 键总数 = emitter 数 × 通道数 × 每通道采样数（最后一个来自 shader 契约生成物）。 */
export inline constexpr uint32_t kVfxLutMaxKeys = kVfxMaxEmitters * kVfxLutChannels
	* kVfxLutSamples;

/**
 * 粒子池的四张 GPU buffer（稳定下标：槽表、上载与描述符写共用同一序）。
 *
 * 顺序即 `docs/粒子特效_plan.md` §4.2 的数据流：粒子池本体 → 生成指令 → emitter 参数 →
 * 曲线 LUT。`count` 是遍历哨兵，不是一张 buffer。
 */
export enum class VfxPoolBuffer : uint8_t {
	particles,  ///< 持久粒子池（GPU 唯一持有逐粒子状态；图内 sim 写、draw 读）
	spawn,      ///< 每帧生成指令表（CPU 写，spawn 读）
	emitters,   ///< 每帧 emitter 参数表（CPU 写，spawn/simulate/task/mesh 读）
	lut,        ///< overLife 曲线 LUT（CPU 启动期烘焙，simulate 读）
	count,      ///< 张数（遍历哨兵）
};

/**
 * 粒子池字节数：`kVfxMaxParticles` 个 `VfxParticle`（默认总容量 32768，计划 §4.2）。
 * @return 字节数（生成常量 × 生成 sizeof，不手抄）
 */
export uint64_t vfxParticlesBufferBytes() {
	return static_cast<uint64_t>(kVfxMaxParticles) * sizeof(VfxParticle);
}

/**
 * spawn 指令表字节数：`kVfxMaxSpawnCommands` 个 `VfxSpawnCommand`。
 * @return 字节数
 */
export uint64_t vfxSpawnBufferBytes() {
	return static_cast<uint64_t>(kVfxMaxSpawnCommands) * sizeof(VfxSpawnCommand);
}

/**
 * emitter 参数表字节数：`kVfxMaxEmitters` 个 `VfxEmitterGpu`。
 * @return 字节数
 */
export uint64_t vfxEmittersBufferBytes() {
	return static_cast<uint64_t>(kVfxMaxEmitters) * sizeof(VfxEmitterGpu);
}

/**
 * 曲线 LUT 字节数：`kVfxLutMaxKeys` 个 `VfxLutKey`。
 * @return 字节数
 */
export uint64_t vfxLutBufferBytes() {
	return static_cast<uint64_t>(kVfxLutMaxKeys) * sizeof(VfxLutKey);
}

}  // namespace Knodax
