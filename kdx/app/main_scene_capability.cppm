module;
export module main:scene_capability;

/**
 * main:scene_capability —— 启动期**图编译能力快照**的纯构造分区（自 `main:scene_world`
 * 按职责拆出）。
 *
 * 缝 = 输入输出类型 + 生命周期阶段：只吃 (DeviceContext, RuntimeConfig, 训练能力位) 吐
 * `RgCapability` 值快照（零设备调用、零 GPU 资源、零全局状态），与 `main:scene_world`
 * 的「单个场景世界装配 + 帧循环」失效形态不重叠。直接触发 = 阶段 3B-2a 给快照加
 * `upscaleTraining` 后 `main:scene_world` 实测 508/500 代码行贴线、`runSceneWorld` 104/100
 * ——按项目硬规矩把整段能力快照构造按职责搬出（不压行数、不塞进职责不符的模块）。
 *
 * 消费点 = `main:scene_world` 在 ShaderRegistry 之前调用一次：结果同时喂
 * `setResolvedShadowModeFromAssembly` / `compileEarlyGraph` / `finalizeMeshletCullGraph`。
 */

import vk_device;            // DeviceContext（rtgiEnabled / shader16Supported）
import render_graph_features;  // RgCapability / RgCapabilityKey
import runtime_config;       // RuntimeConfig / AaMode

namespace Knodax {

/**
 * 图编译的**能力快照**（装配事实 → 值类型；resolver 不读设备）。
 * S1 只填今天有消费者的项：RT 门、加速结构、GI 烘焙在场位、FSR 请求 + 阶段 3B-2a 训练能力。
 * @param device 设备上下文（rtgiEnabled = 设备 RT 能力；RT 是硬前置，能力不齐启动就失败）
 * @param runtime runtime.lua 产物（aa 三态）
 * @param trainingActive 训练子系统已声明且训练模式激活（`subsystemTrainingActive` 唯一判据）
 * @return 只读能力快照
 */
export RgCapability graphCapabilityOf(const DeviceContext& device, const RuntimeConfig& runtime,
	bool trainingActive) {
	RgCapability capability;
	capability.set(RgCapabilityKey::rayTracing, device.rtgiEnabled());
	capability.set(RgCapabilityKey::accelerationStructure, device.rtgiEnabled());
	// RTGI 是硬前置：设备建成 ⟹ 烘焙能力在位（旧 rtgi.enabled 配置门已删）。
	capability.set(RgCapabilityKey::rtgiBake, device.rtgiEnabled());
	// 上采样节点已纳图（默认自家 8 个 `upscale_*` pass 节点体；对照 vendor `upscale` +
	// FsrPassBody）——设备缺 shaderFloat16/Int16 时节点体无法构造，把设备事实并进能力键，
	// 让 resolver/compileFeatures 结构化拒绝（不静默降级）。
	capability.set(RgCapabilityKey::fsrUpscaler, runtime.aaWantsFsr() && device.shader16Supported());
	// 阶段 3B-2a：dev-only 训练能力位 = 子系统已声明 ∧ 训练模式激活（未声明/关档 = false
	// ⟹ 训练图特性双闸之一关闭；图里零训练节点/资源）。
	capability.set(RgCapabilityKey::upscaleTraining, trainingActive);
	return capability;
}

}  // namespace Knodax
