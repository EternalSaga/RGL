module;
#include <vulkan/vulkan.h>

// tbptt_gpu.cppm —— 离线 TBPTT 执行器的**训练 pass 管线/描述符/屏障层**
// （`fsr_own_oracle_tbptt_gpu`，dev-only）。
//
// ## 缝 = 职责边界
//
// 本模块只做「按 shader 文件 + binding 名建 compute pipeline、按名字绑当前资源、推 push、
// 对全部被追踪图像/buffer 发全屏障、图像拷贝/清零」；不认数据集、窗口、状态槽或数学。
// 与 `fsr_own_oracle_forward`（前向 8 pass）并列，共用 `fsr_own_oracle_gpu` 的设备脚手架。
//
// ## 绑定号/类型口径
//
//  · binding 号吃 `training_compute_bindings_generated` 的 `trainingComputeBindings(shader)`（按名字查，
//    不手抄号；shader 改名/改号 → 找不到资源即响亮抛）；
//  · 类型由 binding 名归类：`g_linearClampSampler`=sampler；训练 buffer 契约名单
//    （`g_gtBuffer`/`g_lossScalar`/`g_dparams`/`g_trainableParams`/`g_accum`）=storage buffer；
//    其余 writable=storage image、readable=sampled image。dev-only seed_add shader 走本地
//    三行 binding 表（同规则归类）。

export module fsr_own_oracle_tbptt_gpu;

import kdxstd;
import file_io;
import training_compute_bindings_generated;
import fsr_own_oracle_gpu;

namespace Knodax {

export struct BindRow {
	std::string name;
	uint32_t binding = 0;
	bool readable = false;
	bool writable = false;
	VkDescriptorType type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
};

export std::vector<BindRow> bindRowsFromGenerated(std::string_view shaderFile);
export BindRow makeBindRow(std::string_view name, uint32_t binding, bool readable, bool writable);

export struct BindValue {
	enum class Kind { image, buffer, sampler };
	Kind kind = Kind::image;
	const Image* image = nullptr;
	const HostBuffer* buffer = nullptr;
	VkSampler sampler = VK_NULL_HANDLE;
};

export struct BindList {
	std::vector<std::pair<std::string, BindValue>> items;
	BindList& image(std::string_view name, const Image& img);
	BindList& buffer(std::string_view name, const HostBuffer& hb);
	BindList& sampler(std::string_view name, VkSampler s);
	const BindValue* find(std::string_view name) const;
};

export struct TbpttGpu {
	struct Pipe {
		std::string key;
		VkShaderModule module = VK_NULL_HANDLE;
		VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
		VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
		VkPipeline pipeline = VK_NULL_HANDLE;
		uint32_t pushSize = 0;
		std::vector<BindRow> rows;
	};
	struct ViewEntry {
		VkImage image = VK_NULL_HANDLE;
		uint32_t baseMip = 0;
		uint32_t levels = 1;
		VkImageView view = VK_NULL_HANDLE;
	};
	VkCtx* c = nullptr;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	std::vector<Pipe> pipes;
	std::vector<ViewEntry> views;
	std::vector<const Image*> trackedImages;
	std::vector<const HostBuffer*> trackedBuffers;

	void track(const Image& im);
	void track(const HostBuffer& hb);
	Pipe& addPipe(std::string key, const std::string& spvPath, uint32_t pushSize,
		std::vector<BindRow> rows);
	Pipe& pipe(const std::string& key);
	VkImageView viewFor(const Image& im, uint32_t baseMip = 0, uint32_t levels = 1);
	void barrierAll(VkCommandBuffer cb);
	void dispatch(Pipe& p, const BindList& binds, const void* push, uint32_t gx, uint32_t gy,
		uint32_t gz);
	/// 重置训练描述符池（窗口/导出边界调用；每次 dispatch 都 queueWaitIdle，无在飞引用）。
	void resetPool();
	void copyImage(Image& dst, const Image& src);
	void clearImage(Image& img, const VkClearColorValue& cv);
};

export void destroyTbpttGpu(TbpttGpu& g);

}  // namespace Knodax

namespace Knodax {
namespace {

VkDescriptorType classifyRow(std::string_view name, bool readable, bool writable)
{
	if (name == "g_linearClampSampler")
		return VK_DESCRIPTOR_TYPE_SAMPLER;
	if (name == "g_gtBuffer" || name == "g_lossScalar" || name == "g_dparams"
		|| name == "g_trainableParams" || name == "g_accum")
		return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	if (writable)
		return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	if (readable)
		return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	return VK_DESCRIPTOR_TYPE_SAMPLER;
}

std::vector<uint32_t> loadSpvFile(const std::string& path)
{
	auto bytes = file_io::readBytes(std::filesystem::path(path));
	if (!bytes)
		throw std::runtime_error("fsr_own_tbptt: 读不到 SPV: " + path);
	if (bytes->size() % 4 != 0 || bytes->empty())
		throw std::runtime_error("fsr_own_tbptt: SPV 字节数非法: " + path);
	std::vector<uint32_t> words(bytes->size() / 4);
	std::memcpy(words.data(), bytes->data(), bytes->size());
	return words;
}

}  // namespace

std::vector<BindRow> bindRowsFromGenerated(std::string_view shaderFile)
{
	const auto rows = trainingComputeBindings(shaderFile);
	if (rows.empty())
		throw std::runtime_error("fsr_own_tbptt: training_compute_bindings_generated 无此 shader: "
			+ std::string{shaderFile});
	std::vector<BindRow> out;
	out.reserve(rows.size());
	for (const auto& r : rows)
		out.push_back(makeBindRow(r.name, r.binding, r.readable, r.writable));
	return out;
}

BindRow makeBindRow(std::string_view name, uint32_t binding, bool readable, bool writable)
{
	BindRow row;
	row.name.assign(name);
	row.binding = binding;
	row.readable = readable;
	row.writable = writable;
	row.type = classifyRow(name, readable, writable);
	return row;
}

BindList& BindList::image(std::string_view name, const Image& img)
{
	BindValue v;
	v.kind = BindValue::Kind::image;
	v.image = &img;
	items.emplace_back(std::string{name}, v);
	return *this;
}
BindList& BindList::buffer(std::string_view name, const HostBuffer& hb)
{
	BindValue v;
	v.kind = BindValue::Kind::buffer;
	v.buffer = &hb;
	items.emplace_back(std::string{name}, v);
	return *this;
}
BindList& BindList::sampler(std::string_view name, VkSampler s)
{
	BindValue v;
	v.kind = BindValue::Kind::sampler;
	v.sampler = s;
	items.emplace_back(std::string{name}, v);
	return *this;
}
const BindValue* BindList::find(std::string_view name) const
{
	for (const auto& [n, v] : items)
		if (n == name)
			return &v;
	return nullptr;
}

void TbpttGpu::track(const Image& im)
{
	for (const Image* p : trackedImages)
		if (p == &im)
			return;
	trackedImages.push_back(&im);
}
void TbpttGpu::track(const HostBuffer& hb)
{
	for (const HostBuffer* p : trackedBuffers)
		if (p == &hb)
			return;
	trackedBuffers.push_back(&hb);
}

TbpttGpu::Pipe& TbpttGpu::addPipe(std::string key, const std::string& spvPath, uint32_t pushSize,
	std::vector<BindRow> rows)
{
	VkCtx& c = *this->c;
	const auto spv = loadSpvFile(spvPath);
	Pipe p;
	p.key = std::move(key);
	p.pushSize = pushSize;
	p.rows = std::move(rows);
	VkShaderModuleCreateInfo smci{};
	smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	smci.codeSize = spv.size() * sizeof(uint32_t);
	smci.pCode = spv.data();
	checkVk(vkCreateShaderModule(c.device, &smci, nullptr, &p.module), "vkCreateShaderModule");

	std::vector<VkDescriptorSetLayoutBinding> layoutBindings;
	layoutBindings.reserve(p.rows.size());
	for (const auto& row : p.rows) {
		VkDescriptorSetLayoutBinding b{};
		b.binding = row.binding;
		b.descriptorType = row.type;
		b.descriptorCount = 1;
		b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		layoutBindings.push_back(b);
	}
	VkDescriptorSetLayoutCreateInfo dslci{};
	dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	dslci.bindingCount = static_cast<uint32_t>(layoutBindings.size());
	dslci.pBindings = layoutBindings.data();
	checkVk(vkCreateDescriptorSetLayout(c.device, &dslci, nullptr, &p.setLayout),
		"vkCreateDescriptorSetLayout(training)");

	VkPushConstantRange pcRange{};
	pcRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	pcRange.offset = 0;
	pcRange.size = p.pushSize;
	VkPipelineLayoutCreateInfo plci{};
	plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	plci.setLayoutCount = 1;
	plci.pSetLayouts = &p.setLayout;
	plci.pushConstantRangeCount = p.pushSize > 0u ? 1u : 0u;
	plci.pPushConstantRanges = p.pushSize > 0u ? &pcRange : nullptr;
	checkVk(vkCreatePipelineLayout(c.device, &plci, nullptr, &p.pipeLayout),
		"vkCreatePipelineLayout(training)");

	VkComputePipelineCreateInfo cpci{};
	cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	cpci.stage.module = p.module;
	cpci.stage.pName = "main";
	cpci.layout = p.pipeLayout;
	checkVk(vkCreateComputePipelines(c.device, VK_NULL_HANDLE, 1, &cpci, nullptr, &p.pipeline),
		"vkCreateComputePipelines(training)");
	pipes.push_back(std::move(p));
	return pipes.back();
}

TbpttGpu::Pipe& TbpttGpu::pipe(const std::string& key)
{
	for (auto& p : pipes)
		if (p.key == key)
			return p;
	throw std::runtime_error("fsr_own_tbptt: 找不到训练管线: " + key);
}

VkImageView TbpttGpu::viewFor(const Image& im, uint32_t baseMip, uint32_t levels)
{
	for (const auto& e : views)
		if (e.image == im.image && e.baseMip == baseMip && e.levels == levels)
			return e.view;
	ViewEntry e;
	e.image = im.image;
	e.baseMip = baseMip;
	e.levels = levels;
	e.view = createView(*c, im, baseMip, levels);
	views.push_back(e);
	return e.view;
}

void TbpttGpu::barrierAll(VkCommandBuffer cb)
{
	const VkPipelineStageFlags srcStage
		= VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT;
	const VkPipelineStageFlags dstStage
		= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	const VkAccessFlags srcAccess = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT
		| VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	const VkAccessFlags dstAccess = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT
		| VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
		| VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	std::vector<VkImageMemoryBarrier> ibs;
	ibs.reserve(trackedImages.size());
	for (const Image* im : trackedImages) {
		if (im == nullptr || im->image == VK_NULL_HANDLE)
			continue;
		VkImageMemoryBarrier b{};
		b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		b.srcAccessMask = srcAccess;
		b.dstAccessMask = dstAccess;
		b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
		b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = im->image;
		b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, im->mips, 0, 1};
		ibs.push_back(b);
	}
	std::vector<VkBufferMemoryBarrier> bbs;
	bbs.reserve(trackedBuffers.size());
	for (const HostBuffer* hb : trackedBuffers) {
		if (hb == nullptr || hb->buf == VK_NULL_HANDLE)
			continue;
		VkBufferMemoryBarrier b{};
		b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
		b.srcAccessMask = srcAccess;
		b.dstAccessMask = dstAccess;
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.buffer = hb->buf;
		b.offset = 0;
		b.size = VK_WHOLE_SIZE;
		bbs.push_back(b);
	}
	vkCmdPipelineBarrier(cb, srcStage, dstStage, 0, 0, nullptr,
		static_cast<uint32_t>(bbs.size()), bbs.data(), static_cast<uint32_t>(ibs.size()),
		ibs.data());
}

void TbpttGpu::dispatch(Pipe& p, const BindList& binds, const void* push, uint32_t gx,
	uint32_t gy, uint32_t gz)
{
	if (gx == 0u || gy == 0u || gz == 0u)
		return;
	VkCtx& c = *this->c;
	VkDescriptorSetAllocateInfo dsai{};
	dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	dsai.descriptorPool = pool;
	dsai.descriptorSetCount = 1;
	dsai.pSetLayouts = &p.setLayout;
	VkDescriptorSet set = VK_NULL_HANDLE;
	checkVk(vkAllocateDescriptorSets(c.device, &dsai, &set), "vkAllocateDescriptorSets(tbptt)");

	std::vector<VkDescriptorImageInfo> imageInfos(p.rows.size());
	std::vector<VkDescriptorBufferInfo> bufferInfos(p.rows.size());
	std::vector<VkWriteDescriptorSet> writes;
	writes.reserve(p.rows.size());
	const size_t writeCount = p.rows.size();
	for (size_t i = 0; i < writeCount; ++i) {
		const BindRow& row = p.rows[i];
		const BindValue* bv = binds.find(row.name);
		if (bv == nullptr)
			throw std::runtime_error("fsr_own_tbptt: shader '" + p.key + "' 缺绑定资源 '"
				+ row.name + "'");
		VkWriteDescriptorSet w{};
		w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w.dstSet = set;
		w.dstBinding = row.binding;
		w.descriptorCount = 1;
		w.descriptorType = row.type;
		if (row.type == VK_DESCRIPTOR_TYPE_SAMPLER) {
			if (bv->kind != BindValue::Kind::sampler || bv->sampler == VK_NULL_HANDLE)
				throw std::runtime_error("fsr_own_tbptt: '" + p.key + "' " + row.name
					+ " 需 sampler");
			imageInfos[i].sampler = bv->sampler;
			w.pImageInfo = &imageInfos[i];
		} else if (row.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
			if (bv->kind != BindValue::Kind::buffer || bv->buffer == nullptr)
				throw std::runtime_error("fsr_own_tbptt: '" + p.key + "' " + row.name
					+ " 需 storage buffer");
			bufferInfos[i].buffer = bv->buffer->buf;
			bufferInfos[i].offset = 0;
			bufferInfos[i].range = bv->buffer->size;
			w.pBufferInfo = &bufferInfos[i];
		} else {
			if (bv->kind != BindValue::Kind::image || bv->image == nullptr)
				throw std::runtime_error("fsr_own_tbptt: '" + p.key + "' " + row.name
					+ " 需 image");
			imageInfos[i].imageView = viewFor(*bv->image, 0, 1);
			imageInfos[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
			w.pImageInfo = &imageInfos[i];
		}
		writes.push_back(w);
	}
	vkUpdateDescriptorSets(c.device, static_cast<uint32_t>(writes.size()), writes.data(), 0,
		nullptr);
	submitOne(c, [&](VkCommandBuffer cb) {
		barrierAll(cb);
		vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
		vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeLayout, 0, 1, &set, 0,
			nullptr);
		if (push != nullptr && p.pushSize > 0u)
			vkCmdPushConstants(cb, p.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, p.pushSize,
				push);
		vkCmdDispatch(cb, gx, gy, gz);
	});
}

void TbpttGpu::resetPool()
{
	if (pool == VK_NULL_HANDLE || c == nullptr)
		return;
	checkVk(vkResetDescriptorPool(c->device, pool, 0), "vkResetDescriptorPool(tbptt)");
}

void TbpttGpu::copyImage(Image& dst, const Image& src)
{
	if (dst.w != src.w || dst.h != src.h || dst.fmt != src.fmt || dst.mips != 1 || src.mips != 1)
		throw std::runtime_error("fsr_own_tbptt: copyImage 尺寸/格式/mips 不一致");
	VkCtx& c = *this->c;
	submitOne(c, [&](VkCommandBuffer cb) {
		imageBarrier(cb, dst.image, 0, 1, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT
				| VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
		imageBarrier(cb, src.image, 0, 1, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT
				| VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
		VkImageCopy reg{};
		reg.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		reg.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		reg.extent = {dst.w, dst.h, 1};
		vkCmdCopyImage(cb, src.image, VK_IMAGE_LAYOUT_GENERAL, dst.image,
			VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
		imageBarrier(cb, dst.image, 0, 1, VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_SHADER_READ_BIT
				| VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
	});
}

void TbpttGpu::clearImage(Image& img, const VkClearColorValue& cv)
{
	VkCtx& c = *this->c;
	submitOne(c, [&](VkCommandBuffer cb) {
		imageBarrier(cb, img.image, 0, img.mips, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT
				| VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
		VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, img.mips, 0, 1};
		vkCmdClearColorImage(cb, img.image, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &range);
		imageBarrier(cb, img.image, 0, img.mips, VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_SHADER_READ_BIT
				| VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
	});
}

void destroyTbpttGpu(TbpttGpu& g)
{
	if (g.c == nullptr)
		return;
	VkCtx& c = *g.c;
	for (auto& e : g.views)
		if (e.view != VK_NULL_HANDLE)
			vkDestroyImageView(c.device, e.view, nullptr);
	for (auto& p : g.pipes) {
		if (p.pipeline != VK_NULL_HANDLE) vkDestroyPipeline(c.device, p.pipeline, nullptr);
		if (p.pipeLayout != VK_NULL_HANDLE)
			vkDestroyPipelineLayout(c.device, p.pipeLayout, nullptr);
		if (p.setLayout != VK_NULL_HANDLE)
			vkDestroyDescriptorSetLayout(c.device, p.setLayout, nullptr);
		if (p.module != VK_NULL_HANDLE) vkDestroyShaderModule(c.device, p.module, nullptr);
	}
	if (g.pool != VK_NULL_HANDLE)
		vkDestroyDescriptorPool(c.device, g.pool, nullptr);
	g = {};
}

}  // namespace Knodax
