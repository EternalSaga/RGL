module render_graph:usage_semantics;

import render_graph;
import offgraph_sync;

// usage → {layout, stage, access} 推导分区（Stage 1b，债-242 前置）。
//
// 本分区只做「图侧 RgUsage 枚举 → offgraph_sync 的 Vulkan 语义原子」映射；实际的
// layout/stage/access 数值只住 `offgraph_sync_semantics.cppm` 的单一表。单独成实现分区
// 是为了不把 offgraph_sync 导入闭包塞进既有 `render_graph:usage` 分区（角色/kind 谓词
// 不需要它）。主接口声明 usageInfo，编译器/执行器经 `import render_graph` 消费。

namespace Knodax {

/**
 * usage → {layout, stage, access} 推导表（接口注释速览的权威实现，单一真相源）：
 * colorWrite→CAO/ColorAttachmentOutput/读+写；depthWrite→DSAO/读+写/Early+LateFragmentTests；
 * sampleRead→SRO/ShaderRead/AllGraphics|ComputeShader；transferRead→TsrcO/TransferRead/Transfer；
 * transferWrite→TdstO/TransferWrite/Transfer；
 * storageImageRead→General/ShaderRead/AllGraphics|ComputeShader；
 * storageImageWrite→General/ShaderWrite/AllGraphics|ComputeShader；
 * storageImageReadWrite→General/ShaderRead|ShaderWrite/AllGraphics|ComputeShader。
 *
 * 🔴 **colorWrite 的 access 是读+写**（P2b 实测补的，与 depthWrite 同形）：一个颜色附件
 *   在一个 pass 里既可能被 load（读，`LOAD_OP_LOAD`）又可能被 store/clear（写）。只给
 *   WRITE 时，若前一个使用者在别的布局（例：透射背景副本 sampleRead 之后），那条
 *   SRO→CAO 的布局转换会写图，而紧随其后的 `vkCmdBeginRendering` 以 LOAD 读它 →
 *   syncval 报 `READ_AFTER_WRITE ... must allow COLOR_ATTACHMENT_READ`（two_story +
 *   `--sync` 实测 10 条）。多给 READ 位只多一次无谓等待、不改像素，与 depthWrite 已经
 *   含 read 的口径一致。
 *
 * 🔴 **sampleRead 的 stage 必须是 AllGraphics | ComputeShader**（渲染图 compute pass 档
 * 第一刀改宽，此前只有 AllGraphics）：`VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT` **不包含**
 * compute 阶段（spec synchronization-pipeline-stages 的位定义），而 compute pass 以
 * sampleRead 采样深度/法线/G-buffer 是内建形态（rtgi_trace 读 G-buffer 就是这一档）。
 * dst 侧漏 compute ⟹ barrier 不覆盖 compute shader 的读 = **静默漏同步**（VVL syncval 对
 * "布局对、缺顺序"本就是实测盲区，§4/N3）；src 侧漏 compute ⟹ 上一档 usage 作 src 时
 * 同样漏。改宽的代价 = 图形-only 消费者的 barrier 宽一档（多一次跨阶段等待，无正确性
 * 影响、无像素变化）；本表同时喂 barrier 的 src 与 dst，两侧一起被修。
 *
 * 🔴 depthWrite 的 stage 必须是 **Early | Late 两段并集**（syncval 实测：只给 Early 时
 * VVL 报 `WRITE_AFTER_WRITE hazard ... layout transition ... previously written at the end
 * of the render pass instance by the attachment storeOp`）。依据 spec
 * `synchronization-pipeline-stages`：EARLY_FRAGMENT_TESTS 覆盖早期深度测试与该格式附件的
 * **load**（clear）操作，LATE_FRAGMENT_TESTS 覆盖晚期深度测试与该格式附件的 **store** 操作
 * ——本表同时当 barrier 的 src（上次 usage）与 dst（本次 usage）用，作 src 时漏掉 Late
 * 就等于"深度写入不需要等"，作 dst 时漏掉 Late 就等于"本 pass 不在晚期写深度"。
 * 两段并集是 spec 允许的最小覆盖（不是兜底 AllGraphics；IZB 图外 barrier 用 AllGraphics
 * 是另一条路径，见 izb_shadow_impl）。
 * @param u 附件角色
 * @return 推导三元组（枚举穷尽，末条 return 不可达）
 */
UsageInfo usageInfo(RgUsage u) {
	VkAccessSemantic semantic = VkAccessSemantic::sampleRead;
	switch (u) {
		case RgUsage::colorWrite: semantic = VkAccessSemantic::colorWrite; break;
		case RgUsage::depthWrite: semantic = VkAccessSemantic::depthWrite; break;
		case RgUsage::sampleRead: semantic = VkAccessSemantic::sampleRead; break;
		case RgUsage::transferRead: semantic = VkAccessSemantic::transferRead; break;
		case RgUsage::transferWrite: semantic = VkAccessSemantic::transferWrite; break;
		case RgUsage::storageRead: semantic = VkAccessSemantic::storageRead; break;
		case RgUsage::storageWrite: semantic = VkAccessSemantic::storageWrite; break;
		case RgUsage::storageImageRead: semantic = VkAccessSemantic::storageImageRead; break;
		case RgUsage::storageImageWrite: semantic = VkAccessSemantic::storageImageWrite; break;
		case RgUsage::storageImageReadWrite:
			semantic = VkAccessSemantic::storageImageReadWrite;
			break;
		case RgUsage::asRead: semantic = VkAccessSemantic::asRead; break;
		case RgUsage::asBuildWrite: semantic = VkAccessSemantic::asBuildWrite; break;
		case RgUsage::asCopyWrite: semantic = VkAccessSemantic::asCopyWrite; break;
	}
	const VkAccessSemantics facts = vkAccessSemantics(semantic);
	return {facts.layout, facts.stage, facts.access};
}

}  // namespace Knodax
