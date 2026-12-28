/**
 * vfx_graph_contracts —— VFX 图侧 buffer 附件的**注册**（P2 图形侧）。
 *
 * ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
 *
 * `render_graph:contracts` 只装纯名字/格式常量（它刻意只 import kdxstd，搬移无损的口径写在
 * 那个分区头注释里）；本模块回答的是另一类问题：「这几张 buffer 怎么登记进图侧注册表」。
 * 它必须吃到两样 contracts 不该吃的东西：
 *  - `vfx_pool_contract`（kdxbase）的容量/字节数（= 生成契约 sizeof × 生成常量）；
 *  - `render_graph` 的 buffer 注册表（`registerBufferAttachment`）。
 * 失效形态也不同轴：名字漂 = 「图说写 A、描述符指 B」；容量/字节数漂 = 图编译的写上界
 * 对账与 GPU 池分配各算一份，越界写不报错。
 *
 * ## 单一来源
 *
 * 容量与字节数是 `vfx_pool_contract` 的一份事实（设备侧 GPU 池在同一模块取同一组数），
 * 本模块 `export import` 它们（既有调用点的名字不变），只额外负责注册。**不写第二份公式。**
 *
 * ## 注册口径
 *
 * 图注册表是**进程级、幂等**的（同名替换 = 尺寸漂移的正常路径），必须在首编译之前注册。
 * lambda **按值捕获字节数**，不捕获任何模块 `this`：注册表活得比模块久（同 DI 灯 buffer
 * 的 `[lightCapacity]` 先例）。名字/容量常量之后会被 `main_graph.cppm` 与测试共用。
 */

export module vfx_graph_contracts;

import kdxstd;
import kdxvk;
import render_graph;  // k*Name 契约常量 + registerBufferAttachment（图侧 buffer 注册表）
import vfx_pool_contract;  // 容量/字节数（单一来源；本模块 re-export 给既有调用点）

// 容量常量与字节数函数的唯一声明点在 kdxbase（kdxgfx 的粒子池同吃这一份）：
// re-export 保持 `import vfx_graph_contracts;` 的既有调用点零改动。
export import vfx_pool_contract;

namespace Knodax {

/**
 * 把 VFX 的四张 buffer 附件登记进图侧注册表（**唯一登记口径**）。
 *
 * 调用点 = 启动期 `registerGraphResourceNames`（首编译之前）；门关时无人引用，无害
 * （同 IZB / DI 灯 buffer）。字节数在调用时算一次并按值捕获进 lambda。
 * 句柄不在这里注册：资源 owner 是 GPU 粒子池（`registerBufferHandle` 由它做）。
 */
export void registerVfxGraphResources() {
	const vk::DeviceSize particles = vfxParticlesBufferBytes();
	const vk::DeviceSize spawn = vfxSpawnBufferBytes();
	const vk::DeviceSize emitters = vfxEmittersBufferBytes();
	const vk::DeviceSize lut = vfxLutBufferBytes();
	registerBufferAttachment(kVfxParticlesBufferName, [particles] { return particles; });
	registerBufferAttachment(kVfxSpawnBufferName, [spawn] { return spawn; });
	registerBufferAttachment(kVfxEmittersBufferName, [emitters] { return emitters; });
	registerBufferAttachment(kVfxLutBufferName, [lut] { return lut; });
}

}  // namespace Knodax
