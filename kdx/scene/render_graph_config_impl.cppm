module;
module render_graph_config:impl;
import kdxfmt;

import render_graph_config;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import file_io;  // 文件 IO 唯一出口（探测器 / 整读）
import vkerror;
import kdxlogger;
import render_graph;
import lua_config;
import lua_roles_generated;

namespace Knodax {

// loadRenderGraphConfig 定义（Lua 实现移出接口 TU；本单元是叶子边）。
// 枚举字符串解析失败即 ConfigLoadFailed（结构合法性归 compileRenderGraph）。

namespace {

/**
 * 枚举字符串 → 枚举值查表（配置字符串解析；无匹配 = ConfigLoadFailed，
 * 错误信息带配置路径与字段名 + **词表合法值清单**——只把"写错"变成"报错"还不够，
 * 报错要能指路（判据 = tests/test_attachment_buffer.cppm 组 7 与 test_compute_pass 的
 * Lua 拒绝面：消息里非法串与合法清单都要在）。
 * @tparam E 目标枚举类型
 * @param name 配置中的字符串值
 * @param table (字符串, 枚举值) 候选表
 * @param what 字段名（错误信息用）
 * @param path 配置路径（错误信息用）
 * @return 枚举值；无匹配返回 Error
 */
template <typename E>
std::expected<E, Error> parseEnum(std::string_view name,
	std::initializer_list<std::pair<std::string_view, E>> table, std::string_view what,
	std::string_view path) {
	for (const auto& [text, value] : table)
		if (text == name)
			return value;
	std::string known;
	for (const auto& [text, value] : table) {
		if (!known.empty())
			known += " / ";
		known += text;
	}
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
		fmt::format("render graph config ({}): unknown {} '{}' (expected one of: {})", path, what,
			name, known)});
}

/**
 * 可选枚举串字段读取（load/store 两段共用）：字段存在才经 parseEnum 词表解析写回
 * （缺失 = 回落默认；串非法 = 透传 parseEnum Error，消息格式逐字相同）。
 * @param item 配置表条目
 * @param key 字段名
 * @param into 写入目标（字段存在才覆盖）
 * @param table (字符串, 枚举值) 候选表
 * @param what 字段名（错误信息用）
 * @param path 配置路径（错误信息用）
 * @return 成功 = void；枚举串非法 = Error
 */
template <typename E>
std::expected<void, Error> readOptionalEnum(const LuaTable& item, const char* key, E& into,
	std::initializer_list<std::pair<std::string_view, E>> table, std::string_view what,
	std::string_view path) {
	std::optional<std::string> text = item[key].asString();
	if (!text)
		return {};
	auto result = parseEnum(*text, table, what, path);
	if (!result)
		return std::unexpected(std::move(result).error());
	into = *result;
	return {};
}

/**
 * 解析一条 outputs/inputs 条目（attachment/usage 必填，load/store/clear/clearDepth
 * 可选，缺省回落 RgPassAttachment 默认值）。
 * @param item 配置表条目
 * @param path 配置路径（错误信息用）
 * @param passName 所属 pass 名（错误信息用）
 * @param role "outputs" 或 "inputs"（错误信息用）
 * @param index 条目序号（1 起，错误信息用）
 * @return 解析出的 RgPassAttachment；缺必填字段/枚举串非法返回 Error
 */
std::expected<RgPassAttachment, Error> readPassAttachment(const LuaTable& item,
	std::string_view path, std::string_view passName, const char* role, int index) {
	RgPassAttachment att;
	std::optional<std::string> name = item["attachment"].asString();
	if (!name)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("render graph config ({}): pass '{}' {}[{}] missing 'attachment'",
				path, passName, role, index)});
	att.attachment = *name;

	std::optional<std::string> usage = item["usage"].asString();
	if (!usage)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("render graph config ({}): pass '{}' {}[{}] (attachment '{}') missing 'usage'",
				path, passName, role, index, att.attachment)});
	auto usageResult = parseEnum(*usage,
		std::initializer_list<std::pair<std::string_view, RgUsage>>{
			{"colorWrite", RgUsage::colorWrite}, {"depthWrite", RgUsage::depthWrite},
			{"sampleRead", RgUsage::sampleRead}, {"transferRead", RgUsage::transferRead},
			{"transferWrite", RgUsage::transferWrite},
			// storage 两档 = buffer 附件的唯一合法引用方式（kind 侧双向规则见
			// validateAttachmentBufferName）。词表漏一条的后果不是"配不出来"而是
			// "配置期报词表错、根因却要读到 compile 层才发现"，故与枚举同步加。
			{"storageRead", RgUsage::storageRead},
			{"storageWrite", RgUsage::storageWrite},
			// storageImage 三档 = 图像 storage（compute pass 档第一刀 + 阶段 3 小步 B parity 的
			// 单次引用读+写）：只准非 buffer 附件 + 只准 kind="compute" 或 "graphics" 的 pass
			// （三方匹配 = validateUsageKindMatch）；readwrite 只进 outputs。
			{"storageImageRead", RgUsage::storageImageRead},
			{"storageImageWrite", RgUsage::storageImageWrite},
			{"storageImageReadWrite", RgUsage::storageImageReadWrite},
			// AS 三档（§P3a1 / P3a2c2）：asRead 只准 compute pass 输入；asBuildWrite / asCopyWrite
			// 只准图外工作项声明（出现在 pass 里由 validateUsageKindMatch 编译期拒）。词表与枚举
			// 同步加，否则配置期就写不出这三档（债-122 的原始形态）。
			{"asRead", RgUsage::asRead},
			{"asBuildWrite", RgUsage::asBuildWrite},
			{"asCopyWrite", RgUsage::asCopyWrite}},
		"usage", path);
	if (!usageResult)
		return std::unexpected(std::move(usageResult).error());
	att.usage = *usageResult;

	if (auto load = readOptionalEnum(item, "load", att.loadOp,
			std::initializer_list<std::pair<std::string_view, RgLoadOp>>{
				{"clear", RgLoadOp::clear}, {"load", RgLoadOp::load}},
			"load op", path); !load)
		return std::unexpected(std::move(load).error());
	if (auto store = readOptionalEnum(item, "store", att.storeOp,
			std::initializer_list<std::pair<std::string_view, RgStoreOp>>{
				{"store", RgStoreOp::store}, {"dontCare", RgStoreOp::dontCare}},
			"store op", path); !store)
		return std::unexpected(std::move(store).error());
	// 清除值：clear={r,g,b,a}（颜色）/ clearDepth=f（深度），缺省回落 RgClearValue 默认
	if (const LuaTable clear = item.getTable("clear"); clear.valid()) {
		for (int i = 0; i < 4; ++i)
			if (std::optional<float> v = clear[i].asFloat())
				att.clear.color[i] = *v;
	}
	if (std::optional<float> clearDepth = item["clearDepth"].asFloat())
		att.clear.depth = *clearDepth;
	return att;
}

/**
 * 解析一条 outputs/inputs 列表（逐条目调 readPassAttachment）。
 * @param list 配置表数组（无效/非表 = 空列表，视为无该角色）
 * @param path 配置路径（错误信息用）
 * @param passName 所属 pass 名（错误信息用）
 * @param role "outputs" 或 "inputs"（错误信息用）
 * @return 解析出的附件引用列表；条目非表/字段错误返回 Error
 */
std::expected<std::vector<RgPassAttachment>, Error> readRoleList(const LuaTable& list,
	std::string_view path, std::string_view passName, const char* role) {
	std::vector<RgPassAttachment> out;
	if (!list.valid())
		return out;
	for (int i = 0; i < static_cast<int>(list.size()); ++i) {
		const LuaTable item = list.getTable(i);
		if (!item.valid())
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("render graph config ({}): pass '{}' {}[{}] is not a table",
					path, passName, role, i + 1)});
		auto att = readPassAttachment(item, path, passName, role, i + 1);
		if (!att)
			return std::unexpected(std::move(att).error());
		out.push_back(std::move(*att));
	}
	return out;
}

/**
 * 附件 format 的**词表前置校验**（按 kind 分派；从 readAttachments 里抽出来是为了让那条
 * 主路径的认知复杂度留在红线内 —— 但更主要的原因是"按 kind 分派词表"本身是一件独立的事，
 * 混在解析循环里正好是它当年被漏掉的那次的原因）。
 * @param att  已填好 kind 的附件描述（就地写回 format）
 * @param fmt  配置里写的格式串
 * @param path 配置路径（错误信息用）
 * @return 失败带 Error（消息含 kind 归因：同一个格式串在颜色档合法、在深度档非法）
 */
std::expected<void, Error> validateLoadedFormat(RgAttachmentDesc& att,
	const std::string& fmt, std::string_view path) {
	// 🔴 词表**必须按 kind 分派**，这是债-122 的另一半：只补 kind 词表而这里仍单查
	// 颜色表，`kind = "depthOffscreen"` 依旧写不出来（配 `d32_sfloat` 报"未知格式"，
	// 配 `inherit` 又被 compile 层的深度词表拒 ⟹ 该档在 Lua 里**根本不可表示**）。
	// 与 compile 层的 `validateAttachmentFormat` 同口径：offscreen 查颜色表、
	// depthOffscreen 查深度表、其余只认 "inherit"（那一半仍归 compile，这里不重复）。
	const bool formatOk = att.kind == RgAttachmentKind::depthOffscreen
		? isKnownDepthRgFormat(fmt)
		: isKnownRgFormat(fmt);
	if (!formatOk)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("render graph config ({}): attachment '{}' (kind={}) has unknown "
				"format '{}'",
				path, att.name, kindName(att.kind), fmt)});
	att.format = std::string(fmt);
	return {};
}

/**
 * 解析顶层 attachments 数组（name 必填；kind 走 parseEnum 词表；format 经
 * validateLoadedFormat 的按-kind 词表前置校验——结构规则如 swapchain/depth 必须 inherit
 * 仍归 compileRenderGraph）。
 * @param root 配置根表（attachments 缺失/非表 = 空列表，透传给 compile 判定）
 * @param path 配置路径（错误信息用）
 * @return 附件描述列表；缺 name/词表串非法返回 Error
 */
std::expected<std::vector<RgAttachmentDesc>, Error> readAttachments(const LuaTable& root,
	std::string_view path) {
	std::vector<RgAttachmentDesc> out;
	const LuaTable attachments = root.getTable("attachments");
	if (!attachments.valid())
		return out;
	for (int i = 0; i < static_cast<int>(attachments.size()); ++i) {
		const LuaTable item = attachments.getTable(i);
		RgAttachmentDesc att;
		std::optional<std::string> name = item["name"].asString();
		if (!name)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("render graph config ({}): attachment[{}] missing 'name'", path,
					i + 1)});
		att.name = *name;
		std::optional<std::string> kind = item["kind"].asString();
		if (kind) {
			auto kindResult = parseEnum(*kind,
				std::initializer_list<std::pair<std::string_view, RgAttachmentKind>>{
					{"swapchain", RgAttachmentKind::swapchain},
					{"depth", RgAttachmentKind::depth},
					// 债-122：`depthOffscreen` 在枚举里住了很久（阴影图类），词表却一直没挂号——
					// 症状是"配置里写 depthOffscreen 报词表错"，而内建图用同一个 kind 跑得好好的，
					// 于是"图支持这个 kind"与"配置能写出这个 kind"是两条独立的路，只通了一条。
					{"depthOffscreen", RgAttachmentKind::depthOffscreen},
					{"offscreen", RgAttachmentKind::offscreen},
					// buffer 档：不持资源的名字申报（资源归模块申请），见 render_graph.cppm 契约注释
					{"buffer", RgAttachmentKind::buffer},
					// AS 档（§P3a1）：名字由 AS 注册表校验，资源归 RtAssembly。
					{"accelerationStructure", RgAttachmentKind::accelerationStructure}},
				"attachment kind", path);
			if (!kindResult)
				return std::unexpected(std::move(kindResult).error());
			att.kind = *kindResult;
		}
		std::optional<std::string> format = item["format"].asString();
		if (format)
			if (auto r = validateLoadedFormat(att, *format, path); !r)
				return std::unexpected(std::move(r).error());
		out.push_back(std::move(att));
	}
	return out;
}

/**
 * 解析 compute 声明块（渲染图 compute pass 档第一刀）：`workgroup = {x, y, z}`（可选，
 * 缺省 = RgComputeDesc 的 8,8,1）与 `size_from = "附件名"`（compute pass 必填——但"必填"
 * 这条判据**不在配置层**，在 precheckComputePass：配置层只负责"写了就解析对"，结构规则
 * 归 compileRenderGraph，同 format/extent 的既有分工）。
 * @param item 条目表
 * @param pass 待填的 pass 声明（就地写 compute 字段）
 * @param path 配置路径（错误信息用）
 * @return 空值 = 解析成功；workgroup 某轴 < 1 = Error
 */
std::expected<void, Error> readComputeBlock(const LuaTable& item, RgPassDesc& pass,
	std::string_view path) {
	if (const LuaTable workgroup = item.getTable("workgroup"); workgroup.valid()) {
		// Lua 数组 0 起；缺哪一轴留哪一轴的默认值（不猜、不补 0——0 会被预检响亮拒掉）。
		// 🔴 负数必须在这里拒：RgComputeDesc::workgroup 是 uint32，-8 直接 static_cast 会变成
		// 4294967288，而 precheckComputePass 只拒 0 ⟹ dispatch 组数算成 1（ceil(extent/巨大)），
		// 输出图大部分 texel 从未被写 = 「看起来跑了、其实只写了角上一块」。配置期拒 + 点名轴。
		for (int axis = 0; axis < 3; ++axis)
			if (std::optional<int> v = workgroup[axis].asInt()) {
				if (*v < 1)
					return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
						fmt::format("render graph config ({}): pass '{}' workgroup axis {} must be "
							">= 1 (got {})", path, pass.name, axis, *v)});
				pass.compute.workgroup[axis] = static_cast<uint32_t>(*v);
			}
	}
	if (std::optional<std::string> sizeFrom = item["size_from"].asString())
		pass.compute.sizeFrom = *sizeFrom;
	return {};
}

/**
 * 解析单条 pass 条目（name 必填；kind 词表 draw/blit/drawLight/compute/graphics；state/draws 直取
 * 字符串；compute 档另有 workgroup/size_from（readComputeBlock）；outputs/inputs 经
 * readRoleList；错误消息逐字保持拆分前内联文案）。
 * @param item 条目表
 * @param path 配置路径（错误信息用）
 * @param index 条目序号（1 起，错误信息用）
 * @return 解析出的 RgPassDesc；缺 name/词表串非法返回 Error
 */
std::expected<RgPassDesc, Error> readPass(const LuaTable& item, std::string_view path,
	int index) {
	RgPassDesc pass;
	std::optional<std::string> name = item["name"].asString();
	if (!name)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("render graph config ({}): pass[{}] missing 'name'", path, index)});
	pass.name = *name;
	std::optional<std::string> kind = item["kind"].asString();
	if (kind) {
		auto kindResult = parseEnum(*kind,
			std::initializer_list<std::pair<std::string_view, RgPassKind>>{
				{"draw", RgPassKind::drawMesh}, {"blit", RgPassKind::blit},
				{"drawLight", RgPassKind::drawLight},
				// compute 档（第一刀）：图定节点位置、节点体 = ComputeRegistry 按 state 名取
				{"compute", RgPassKind::compute},
				// graphics 档（下一批收口第 2 刀）：节点体 = GraphicsRegistry 的完整渲染录制
				{"graphics", RgPassKind::graphics}},
			"pass kind", path);
		if (!kindResult)
			return std::unexpected(std::move(kindResult).error());
		pass.kind = *kindResult;
	}
	std::optional<std::string> state = item["state"].asString();
	if (state)
		pass.state = *state;
	std::optional<std::string> draws = item["draws"].asString();
	if (draws)
		pass.drawSource = *draws;
	if (auto r = readComputeBlock(item, pass, path); !r)
		return std::unexpected(std::move(r).error());
	auto outputs = readRoleList(item.getTable("outputs"), path, pass.name, "outputs");
	if (!outputs)
		return std::unexpected(std::move(outputs).error());
	pass.outputs = std::move(*outputs);
	auto inputs = readRoleList(item.getTable("inputs"), path, pass.name, "inputs");
	if (!inputs)
		return std::unexpected(std::move(inputs).error());
	pass.inputs = std::move(*inputs);
	return pass;
}

/**
 * 解析顶层 passes 数组（name 必填；kind 词表 draw/blit/drawLight/compute/graphics；state/draws 直取
 * 字符串；outputs/inputs 经 readRoleList；逐条目调 readPass）。
 * @param root 配置根表（passes 缺失/非表 = 空列表，透传给 compile 报"no passes"）
 * @param path 配置路径（错误信息用）
 * @return pass 描述列表；缺 name/词表串非法返回 Error
 */
std::expected<std::vector<RgPassDesc>, Error> readPasses(const LuaTable& root,
	std::string_view path) {
	std::vector<RgPassDesc> out;
	const LuaTable passes = root.getTable("passes");
	if (!passes.valid())
		return out;
	for (int i = 0; i < static_cast<int>(passes.size()); ++i) {
		const LuaTable item = passes.getTable(i);
		auto pass = readPass(item, path, i + 1);
		if (!pass)
			return std::unexpected(std::move(pass).error());
		out.push_back(std::move(*pass));
	}
	return out;
}

}  // namespace

/**
 * loadRenderGraphConfig 定义（接口注释见 render_graph_config.cppm）：Lua 沙箱
 *（luacpp `Lib::None`：无标准库、无 IO）执行脚本取根表；
 * 选路唯一规则（2026-10-18 刀②）：**有 attachments/passes 任一键 = 自定义图，否则 =
 * 内建 deferred**（variant 键出现即 ConfigLoadFailed——键已删除，静默忽略 = 用户以为
 * 切了路线而实际没有）；自定义图逐条解析 attachments/passes（format 经
 * isKnownRgFormat 词表前置校验，结构规则仍归 compileRenderGraph）；
 * 脚本/类型错误统一转 ConfigLoadFailed。
 */
std::expected<RgGraphDesc, Error> loadRenderGraphConfig(std::string_view path) {
	auto* logger = KDXLogger::getInstance();
	{
		if (!file_io::readable(path)) {
			// 缺文件不再静默换路线（旧形态缺文件 = forward 而出厂 = deferred，路径写错
			// 就换一个渲染器——本仓实测活雷，刀②随枚举一起拆）
			if (logger)
				logger->warn("Render graph config not found ({}), using built-in deferred graph",
					std::string(path));
			return deferredRenderGraphDesc();
		}
	}

	auto loaded = loadLuaConfigFile(path, kLuaRoleConfigEngine);
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("render graph config ({}): {}", path, loaded.error())});
	const LuaTable root = *loaded;

	{
		// variant 键已删除（2026-10-18 刀②，git:docs/archive/图变体收敛_plan.md §4/§6.1-2）：
		// 它本是没有消费者的真相源。出现即拒——静默忽略 = 用户以为切了路线而实际没有。
		if (root["variant"].valid())
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("render graph config ({}): 'variant' key has been removed "
					"(built-in graph = deferred; to author a custom graph use "
					"attachments/passes)", path)});

		// 选路唯一规则：两键任一到场 = 自定义图（"图是数据"路）；否则内建 deferred。
		// 只写一键的半截配置照走自定义路（空 passes 由 compileRenderGraph 报"no passes"
		// = 比静默回落内建图更可诊断，旧语义保持）。
		if (!root["attachments"].valid() && !root["passes"].valid())
			return deferredRenderGraphDesc();

		// attachments/passes 逐条解析见 readAttachments/readPasses（上方匿名 namespace）
		RgGraphDesc desc;
		if (auto atts = readAttachments(root, path))
			desc.attachments = std::move(*atts);
		else
			return std::unexpected(std::move(atts).error());
		if (auto ps = readPasses(root, path))
			desc.passes = std::move(*ps);
		else
			return std::unexpected(std::move(ps).error());

		return desc;
	}
}

}  // namespace Knodax
