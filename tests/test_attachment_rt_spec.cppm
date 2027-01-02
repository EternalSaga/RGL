module;
/**
 * test_attachment_rt_spec —— 图属 RT 规格（多 mip / 自定义 usage / 多描述符）与唯一转换器
 *
 * ## 被测契约（四句话）
 *
 *  1. `RgAttachmentDesc` 尾追加的 `mipLevels` / `usage` / `descriptors` 由 `registerAttachment`
 *     校验并逐字段透传进 `RgCompiledAttachment`；默认值 = 既有声明行为逐位不变。
 *  2. `graph_rt_spec::rtSpecFor` 是图附件 → `RtAttachmentSpec` 的**唯一**转换点：默认档与老四参
 *     入口构造的规格逐字段相同；多 mip / usage / 描述符原样透传；采样项可带预发槽号。
 *  3. `graph_rt_spec::needsPreCreatedRtEntry` 点名「执行器不得首建」的附件形态（显式描述符链）：
 *     首建会领新槽，与已烘进 shader object 的槽号错配且不崩不报。
 *  4. 拒绝面：非法 mip 段 / 类型 / 布局 / 重复采样项 / 深度档 storage / 双源 storage /
 *     usage 缺位，逐条由 `validateAttachmentRtSpec` 点名。
 *
 * ## 为什么值得测
 *
 * 这些字段的失效形态全是静默的：mip 段越界 = 描述符指到不存在的子资源；槽号错配 = 节点体读写
 * 自己的图看不见的 view；usage 缺位 = `vkCreateImageView` 才报或驱动静默。编译期拒绝面和纯
 * 转换器是唯一能在 `just test` 里钉住它们的地方（设备级 ensure 在 gpu 套件，本文件不拖设备）。
 *
 * ## 变异红线（哪个变异让我红；答不出 = 摆设）
 *
 *  - **M1** `rtSpecFor` 丢掉 `spec.mipLevels = att.mipLevels` → 「多 mip/多描述符」用例红。
 *  - **M2** `rtSpecFor` 丢掉 `spec.usage = att.usage` → 「usage 原样透传」用例红。
 *  - **M3** `rtSpecFor` 把 `preIssuedSampleSlot` 发给所有描述符（不只采样项）→ 同一用例的
 *    「storage 项 heapSlot 仍为 nullopt」段红。
 *  - **M4** `validateAttachmentRtSpec` 删掉 `mipLevels == 0` 检查 → 拒绝面那条红。
 *  - **M5** mip 段越界检查改成不升位的 32 位加法并去掉上界 → 回绕用例红。
 *  - **M6** `needsPreCreatedRtEntry` 恒 false → 谓词用例红。
 */
#include <doctest/doctest.h>
#include <array>
#include <initializer_list>  // modules 坑：vector 的花括号初始化要真 STL 头
#include <optional>
#include <string>
#include <string_view>
#include <vector>

export module test_attachment_rt_spec;

import kdxstd;
import kdxvk;
import vkerror;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_target_cache;  // RtAttachmentSpec（转换器的返回类型）
import graph_rt_spec;        // 被测者：rtSpecFor / needsPreCreatedRtEntry

namespace Knodax::testing::attspec {

/** 一枚描述符声明（字段序 = 声明序）。 */
RgAttachmentDescriptorDesc desc(uint32_t mipLevel, uint32_t mipCount, vk::DescriptorType type,
	vk::ImageLayout layout) {
	return RgAttachmentDescriptorDesc{
		.mipLevel = mipLevel, .mipCount = mipCount, .type = type, .layout = layout};
}

/** 颜色图属附件（可带描述符链）。 */
RgAttachmentDesc colorRt(std::vector<RgAttachmentDescriptorDesc> descriptors = {}) {
	RgAttachmentDesc a{
		.name = "rt", .kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat"};
	a.descriptors = std::move(descriptors);
	return a;
}

/** 深度图属附件（可带描述符链）。 */
RgAttachmentDesc depthRt(std::vector<RgAttachmentDescriptorDesc> descriptors = {}) {
	RgAttachmentDesc a{
		.name = "rt", .kind = RgAttachmentKind::depthOffscreen, .format = "d32_sfloat"};
	a.extent = {1024u, 1024u};
	a.descriptors = std::move(descriptors);
	return a;
}

/** 只含一枚附件的图（注册期校验最先开火，不受 pass 规则干扰）。 */
RgGraphDesc singleAttachment(RgAttachmentDesc att) {
	RgGraphDesc d;
	d.attachments.push_back(std::move(att));
	return d;
}

/** 编译一张图并取错误消息；成功 = 空串（期望它必然失败的用例用）。 */
std::string errOf(const RgGraphDesc& d) {
	const auto g = compileRenderGraph(d);
	return g.has_value() ? std::string{} : g.error().message;
}

/** @see errOf（单附件图版）。 */
std::string errOfSingle(const RgAttachmentDesc& att) {
	return errOf(singleAttachment(att));
}

/** 转换器输入的编译后附件（kind/aspect 由 registerAttachment 推导，这里手填同值）。 */
RgCompiledAttachment compiledColor() {
	RgCompiledAttachment a;
	a.name = "rt";
	a.kind = RgAttachmentKind::offscreen;
	a.format = "rgba16_sfloat";
	a.aspect = vk::ImageAspectFlagBits::eColor;
	return a;
}

/** @see compiledColor（深度档）。 */
RgCompiledAttachment compiledDepth() {
	RgCompiledAttachment a = compiledColor();
	a.kind = RgAttachmentKind::depthOffscreen;
	a.format = "d32_sfloat";
	a.aspect = vk::ImageAspectFlagBits::eDepth;
	return a;
}

/** 规格逐字段相等（RtAttachmentSpec 没有 operator==；期望值由用例手写，不抄实现）。 */
void checkSpecEquals(const RtAttachmentSpec& got, const RtAttachmentSpec& want) {
	CHECK(got.aspect == want.aspect);
	CHECK(got.mipLevels == want.mipLevels);
	CHECK(got.usage == want.usage);
	CHECK(got.dedicatedMemory == want.dedicatedMemory);
	CHECK(std::string{got.allocationName} == std::string{want.allocationName});
	CHECK(got.storageImage == want.storageImage);
	REQUIRE(got.descriptors.size() == want.descriptors.size());
	for (size_t i = 0; i < want.descriptors.size(); ++i) {
		INFO("descriptor index " << i);
		CHECK(got.descriptors[i].range == want.descriptors[i].range);
		CHECK(got.descriptors[i].type == want.descriptors[i].type);
		CHECK(got.descriptors[i].layout == want.descriptors[i].layout);
		CHECK(got.descriptors[i].heapSlot == want.descriptors[i].heapSlot);
	}
}

}  // namespace Knodax::testing::attspec

namespace Knodax {

using testing::attspec::checkSpecEquals;
using testing::attspec::colorRt;
using testing::attspec::compiledColor;
using testing::attspec::compiledDepth;
using testing::attspec::depthRt;
using testing::attspec::desc;
using testing::attspec::errOf;
using testing::attspec::errOfSingle;
using testing::attspec::singleAttachment;

TEST_CASE("rtSpecFor 默认档：与老四参入口的规格逐字段相同（颜色 / 深度 / storageImage）") {
	// 期望值是手写的老规格，不是「调一遍 ensure 再比」——那样两边同源，改坏也一起坏。
	{
		const RtAttachmentSpec got = Knodax::rtSpecFor(compiledColor());
		RtAttachmentSpec want{};
		want.aspect = vk::ImageAspectFlagBits::eColor;
		want.mipLevels = 1;
		want.descriptors.push_back(RtDescriptorSpec{
			.range = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
			.type = vk::DescriptorType::eSampledImage,
			.layout = vk::ImageLayout::eShaderReadOnlyOptimal,
			.heapSlot = std::nullopt});
		checkSpecEquals(got, want);
	}
	{
		const RtAttachmentSpec got = Knodax::rtSpecFor(compiledDepth());
		RtAttachmentSpec want{};
		want.aspect = vk::ImageAspectFlagBits::eDepth;
		want.mipLevels = 1;
		want.descriptors.push_back(RtDescriptorSpec{
			.range = {vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1},
			.type = vk::DescriptorType::eSampledImage,
			.layout = vk::ImageLayout::eShaderReadOnlyOptimal,
			.heapSlot = std::nullopt});
		checkSpecEquals(got, want);
	}
	{
		// storageImage 只置规格位：storage 描述符由 RT 缓存归一化追加，转换器不自己加
		//（自己加 = 缓存再判一次「已有同类型项」的归一化口径被绕过，两处项数对账漂移）。
		RgCompiledAttachment att = compiledColor();
		att.storageImage = true;
		const RtAttachmentSpec got = Knodax::rtSpecFor(att);
		CHECK(got.storageImage);
		REQUIRE(got.descriptors.size() == 1);
		CHECK(got.descriptors[0].type == vk::DescriptorType::eSampledImage);
	}
}

TEST_CASE("rtSpecFor 多 mip / usage / 描述符：逐项透传，预发号只给采样项") {
	RgCompiledAttachment att = compiledColor();
	att.mipLevels = 8;
	att.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
	for (uint32_t mip = 0; mip < 8; ++mip)
		att.descriptors.push_back(
			desc(mip, 1, vk::DescriptorType::eStorageImage, vk::ImageLayout::eGeneral));
	// 采样项刻意不在首尾：预发号若「发给第 0 项」或多发，下面的逐项断言分得出来。
	att.descriptors.insert(att.descriptors.begin() + 3,
		desc(0, 8, vk::DescriptorType::eSampledImage, vk::ImageLayout::eGeneral));

	const RtAttachmentSpec got = Knodax::rtSpecFor(att, 4242u);
	CHECK(got.aspect == vk::ImageAspectFlagBits::eColor);
	CHECK(got.mipLevels == 8);  // M1：丢掉这行即红
	// usage 原样透传：转换器不悄悄补位（M2：丢掉这行即红）
	CHECK(got.usage == (vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled));
	CHECK_FALSE(got.storageImage);
	REQUIRE(got.descriptors.size() == att.descriptors.size());
	for (size_t i = 0; i < att.descriptors.size(); ++i) {
		INFO("descriptor index " << i);
		CHECK(got.descriptors[i].range
			== vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor,
				att.descriptors[i].mipLevel, att.descriptors[i].mipCount, 0, 1});
		CHECK(got.descriptors[i].type == att.descriptors[i].type);
		CHECK(got.descriptors[i].layout == att.descriptors[i].layout);
		// M3：预发号发给所有项时，storage 项的这条红（它们的槽归缓存首建领）。
		const bool isSampled = att.descriptors[i].type == vk::DescriptorType::eSampledImage;
		CHECK(got.descriptors[i].heapSlot == (isSampled ? std::optional<uint32_t>{4242u}
		                                               : std::nullopt));
	}
}

TEST_CASE("rtSpecFor 预发号：默认档采样项；显式链无采样项时不吞槽号") {
	{
		const RtAttachmentSpec got = Knodax::rtSpecFor(compiledDepth(), 77u);
		REQUIRE(got.descriptors.size() == 1);
		CHECK(got.descriptors[0].heapSlot == std::optional<uint32_t>{77u});
	}
	{
		// 反向：没有采样项时预发号无处可落（不当成"发给第一项"）
		RgCompiledAttachment att = compiledColor();
		att.descriptors.push_back(
			desc(0, 1, vk::DescriptorType::eStorageImage, vk::ImageLayout::eGeneral));
		const RtAttachmentSpec got = Knodax::rtSpecFor(att, 77u);
		REQUIRE(got.descriptors.size() == 1);
		CHECK_FALSE(got.descriptors[0].heapSlot.has_value());
	}
}

TEST_CASE("needsPreCreatedRtEntry / checkPreCreatedRtEntry：只有显式描述符链要求预建条目") {
	CHECK_FALSE(Knodax::needsPreCreatedRtEntry(compiledColor()));
	RgCompiledAttachment mips = compiledColor();
	mips.mipLevels = 8;
	CHECK_FALSE(Knodax::needsPreCreatedRtEntry(mips));  // 无显式链 = 首建领号仍是老行为
	RgCompiledAttachment chain = compiledColor();
	chain.descriptors.push_back(
		desc(0, 1, vk::DescriptorType::eSampledImage, vk::ImageLayout::eShaderReadOnlyOptimal));
	CHECK(Knodax::needsPreCreatedRtEntry(chain));

	// 执行器判据的三段：活动条目在 / 退役条目在（重建继承槽）/ 都不在（响亮失败）。
	CHECK(Knodax::checkPreCreatedRtEntry(chain, /*cacheEntryExists=*/true, false).has_value());
	CHECK(Knodax::checkPreCreatedRtEntry(chain, /*cacheEntryExists=*/false, /*retiredPending=*/true)
		.has_value());
	const auto missing = Knodax::checkPreCreatedRtEntry(chain, /*cacheEntryExists=*/false, false);
	REQUIRE_FALSE(missing.has_value());
	CHECK(missing.error().message.find("pre-created") != std::string::npos);
	CHECK(missing.error().message.find(chain.name) != std::string::npos);
	// 反向配对：没有显式链时两个查询都 false 也必须放行（否则拒绝面变成「永远拒绝」）。
	CHECK(Knodax::checkPreCreatedRtEntry(compiledColor(), false, false).has_value());
}

TEST_CASE("图属多 mip 规格编译：字段透传 + aspect 仍由 kind 推导（颜色 / 深度）") {
	{
		RgAttachmentDesc att = colorRt();
		att.mipLevels = 8;
		att.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
		for (uint32_t mip = 0; mip < 8; ++mip)
			att.descriptors.push_back(
				desc(mip, 1, vk::DescriptorType::eStorageImage, vk::ImageLayout::eGeneral));
		att.descriptors.push_back(
			desc(0, 8, vk::DescriptorType::eSampledImage, vk::ImageLayout::eGeneral));
		const auto g = compileRenderGraph(singleAttachment(att));
		const std::string err = g.has_value() ? std::string{} : g.error().message;
		REQUIRE_MESSAGE(g.has_value(), err.c_str());
		const RgCompiledAttachment& c = g->attachments.at(0);
		CHECK(c.kind == RgAttachmentKind::offscreen);
		CHECK(c.aspect == vk::ImageAspectFlagBits::eColor);
		CHECK(c.mipLevels == 8);
		CHECK(c.usage == att.usage);
		REQUIRE(c.descriptors.size() == 9);
		for (uint32_t mip = 0; mip < 8; ++mip) {
			CHECK(c.descriptors[mip].mipLevel == mip);
			CHECK(c.descriptors[mip].type == vk::DescriptorType::eStorageImage);
		}
		CHECK(c.descriptors[8].type == vk::DescriptorType::eSampledImage);
		CHECK(c.descriptors[8].mipCount == 8);
	}
	{
		RgAttachmentDesc att = depthRt();
		att.mipLevels = 4;
		att.usage = vk::ImageUsageFlagBits::eDepthStencilAttachment
			| vk::ImageUsageFlagBits::eSampled;
		att.descriptors.push_back(
			desc(0, 4, vk::DescriptorType::eSampledImage, vk::ImageLayout::eShaderReadOnlyOptimal));
		const auto g = compileRenderGraph(singleAttachment(att));
		const std::string err = g.has_value() ? std::string{} : g.error().message;
		REQUIRE_MESSAGE(g.has_value(), err.c_str());
		const RgCompiledAttachment& c = g->attachments.at(0);
		CHECK(c.kind == RgAttachmentKind::depthOffscreen);
		CHECK(c.aspect == vk::ImageAspectFlagBits::eDepth);
		CHECK(c.mipLevels == 4);
		REQUIRE(c.descriptors.size() == 1);
		CHECK(c.descriptors[0].mipCount == 4);
	}
}

TEST_CASE("validateAttachmentRtSpec 拒绝面：kind / 格式 / mip 段") {
	// 非图属 kind 带规格：声明一个执行器不会兑现的意图
	auto swap = RgAttachmentDesc{.name = "rt", .kind = RgAttachmentKind::swapchain};
	swap.mipLevels = 8;
	CHECK(errOfSingle(swap).find("only allowed on offscreen or depthOffscreen")
		!= std::string::npos);
	auto nonRtDepth = RgAttachmentDesc{.name = "rt", .kind = RgAttachmentKind::depth};
	nonRtDepth.usage = vk::ImageUsageFlagBits::eSampled;
	CHECK(errOfSingle(nonRtDepth).find("only allowed on offscreen or depthOffscreen")
		!= std::string::npos);

	// mipLevels 下界（M4：删这条检查即红）
	auto zeroMips = colorRt();
	zeroMips.mipLevels = 0;
	CHECK(errOfSingle(zeroMips).find("mipLevels must be >= 1") != std::string::npos);

	// 显式描述符要求显式格式：inherit = 后缓冲格式，描述符链的格式不可归因
	auto inheritFormat = colorRt(
		{desc(0, 1, vk::DescriptorType::eSampledImage, vk::ImageLayout::eShaderReadOnlyOptimal)});
	inheritFormat.format = "inherit";
	CHECK(errOfSingle(inheritFormat).find("explicit format") != std::string::npos);

	// mipCount 下界与 mip 段上界（M5：不升位会回绕，上界会被绕过）
	auto zeroCount = colorRt(
		{desc(0, 0, vk::DescriptorType::eSampledImage, vk::ImageLayout::eShaderReadOnlyOptimal)});
	CHECK(errOfSingle(zeroCount).find("mipCount 0") != std::string::npos);
	auto overflow = colorRt(
		{desc(3, 2, vk::DescriptorType::eSampledImage, vk::ImageLayout::eShaderReadOnlyOptimal)});
	overflow.mipLevels = 4;
	CHECK(errOfSingle(overflow).find("exceeds mipLevels") != std::string::npos);
	// 回绕形态：mipLevel + mipCount 在 32 位里会回到 0，不升位就判不出越界
	auto wrap = colorRt(
		{desc(0xFFFFFFFFu, 2, vk::DescriptorType::eSampledImage,
			vk::ImageLayout::eShaderReadOnlyOptimal)});
	wrap.mipLevels = 4;
	CHECK(errOfSingle(wrap).find("exceeds mipLevels") != std::string::npos);
}

TEST_CASE("validateAttachmentRtSpec 拒绝面：描述符类型 / 布局 / 深度 / 双源") {
	// 类型只准 sampled / storage
	auto badType = colorRt(
		{desc(0, 1, vk::DescriptorType::eUniformTexelBuffer, vk::ImageLayout::eGeneral)});
	CHECK(errOfSingle(badType).find("unsupported type") != std::string::npos);
	// storage 必须 GENERAL
	auto storageSro = colorRt(
		{desc(0, 1, vk::DescriptorType::eStorageImage, vk::ImageLayout::eShaderReadOnlyOptimal)});
	CHECK(errOfSingle(storageSro).find("STORAGE_IMAGE layout must be eGeneral")
		!= std::string::npos);
	// sampled 只准 SRO / GENERAL
	auto sampledColor = colorRt(
		{desc(0, 1, vk::DescriptorType::eSampledImage, vk::ImageLayout::eColorAttachmentOptimal)});
	CHECK(errOfSingle(sampledColor).find("sampled layout") != std::string::npos);
	// 深度档不得有 storage 描述符
	auto depthStorage = depthRt(
		{desc(0, 1, vk::DescriptorType::eStorageImage, vk::ImageLayout::eGeneral)});
	CHECK(errOfSingle(depthStorage).find("depthOffscreen attachment") != std::string::npos);
	// 至多一个采样项（heapSlot(name) 的语义前提）
	auto twoSampled = colorRt({
		desc(0, 1, vk::DescriptorType::eSampledImage, vk::ImageLayout::eShaderReadOnlyOptimal),
		desc(0, 1, vk::DescriptorType::eSampledImage, vk::ImageLayout::eShaderReadOnlyOptimal)});
	CHECK(errOfSingle(twoSampled).find("SAMPLED_IMAGE descriptors") != std::string::npos);
	// storageImage=true 与显式 storage 项 = 同一 view 的双源
	auto doubleStorage = colorRt(
		{desc(0, 1, vk::DescriptorType::eStorageImage, vk::ImageLayout::eGeneral)});
	doubleStorage.storageImage = true;
	CHECK(errOfSingle(doubleStorage).find("double source") != std::string::npos);
}

TEST_CASE("validateAttachmentRtSpec 拒绝面：usage 覆盖（描述符 / 深度目标必需的位）") {
	// 空 usage + 显式 storage：默认档没有 STORAGE 位
	auto emptyUsage = colorRt(
		{desc(0, 1, vk::DescriptorType::eStorageImage, vk::ImageLayout::eGeneral)});
	CHECK(errOfSingle(emptyUsage).find("leaves usage empty") != std::string::npos);
	// 有采样项但 usage 缺 SAMPLED
	auto missingSampled =
		colorRt({desc(0, 1, vk::DescriptorType::eSampledImage,
			vk::ImageLayout::eShaderReadOnlyOptimal)});
	missingSampled.usage = vk::ImageUsageFlagBits::eStorage;
	CHECK(errOfSingle(missingSampled).find("does not include SAMPLED") != std::string::npos);
	// 有 storage 项但 usage 缺 STORAGE
	auto missingStorage = colorRt(
		{desc(0, 1, vk::DescriptorType::eStorageImage, vk::ImageLayout::eGeneral)});
	missingStorage.usage = vk::ImageUsageFlagBits::eSampled;
	CHECK(errOfSingle(missingStorage).find("does not include STORAGE") != std::string::npos);
	// depthOffscreen 的 usage 必须含 DEPTH_STENCIL_ATTACHMENT
	auto depthUsage = depthRt(
		{desc(0, 1, vk::DescriptorType::eSampledImage, vk::ImageLayout::eShaderReadOnlyOptimal)});
	depthUsage.usage = vk::ImageUsageFlagBits::eSampled;
	CHECK(errOfSingle(depthUsage).find("DEPTH_STENCIL_ATTACHMENT") != std::string::npos);

	// 阳性锚点：同一批附件补上缺的位就必须编译通过（否则上面的拒绝可以靠「永远拒绝」通过）
	emptyUsage.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
	CHECK(errOfSingle(emptyUsage).empty());
	depthUsage.usage = vk::ImageUsageFlagBits::eDepthStencilAttachment
		| vk::ImageUsageFlagBits::eSampled;
	CHECK(errOfSingle(depthUsage).empty());
}

}  // namespace Knodax
