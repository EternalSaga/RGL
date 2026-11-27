module;
#include <fmt/format.h>
/**
 * mesh_doc —— 网格编辑器的**最小 doc**（rlgame，纯 CPU，零设备、零 ECS）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * 编辑器线程手里的 doc 是"哪几格、各多高"的作者事实；引擎线程只投影它到 entity transform。
 * 本模块只回答"一段 Lua 数据是不是一份合法 doc、它说了什么"，进出全是值（LuaTable → MeshDoc /
 * Error），既不需要 VkDevice 也不需要 registry。按用户裁决编辑器专属模块住 `rgl/game/mesh_editor/`
 * （rlgame），内核四库零反向边；apply 侧 `mesh_doc_apply`、通道侧 `editor_channel` 同层。
 *
 * ## 为什么字段是这八枚
 * width/height 定网格形状；origin_x/origin_z/spacing 把 `(row, col)` 映射到世界 x/z；
 * heights[row*width+col] = 整数高度（0 = 空格，**不是** scale 0，apply 侧沿用"挪到 y=-50"
 * 的隐藏先例）；prop_asset/props 是**道具摆放**：props = 有道具的 cell 列表（升序、无重复），
 * prop_asset = 这些道具从场景哪个 asset 池取。两键都可缺省（缺省 = 没有道具），但 props
 * 非空而缺 prop_asset = 解析错误（道具没有池子可放）。这是 E1/E2 完整 doc 的最小切片：
 * 只承载"高度图 + 一种道具"，没有材质/机位/选中。
 *
 * ## 道具键为什么要规范化排序
 * 解析接受乱序输入，但立刻排序成升序无重复；否则逐字段 `operator==` 与 `toLuaSource`
 * 的往返恒等会被"同一份摆放的两种写法"破坏（撤销/重做与序列化比较都靠逐字段相等）。
 *
 * ## payload 的形态
 * `DocSnapshot::payload` 是不透明字节；本 spike 的 stub 编辑器直接把 `data/mesh_doc.lua`
 * 的源码文本当 payload 发布，引擎侧 `parseLuaConfig` → `parseMeshDoc` 还原。这样"doc 格式"
 * 只有这一处真相源：换一个真正的编辑器发布者时，它须发布同样能被本函数解析的字节。
 *
 * 判据 = tests/test_mesh_doc.cppm（解析正反用例 + apply 三例在 test_mesh_doc_apply 侧）。
 */
export module mesh_doc;

import rlstd;
import vkerror;
import lua_config;

namespace RGL {

/**
 * 最小高度图 doc + 一种道具。`heights.size() == width*height` 是解析期守住的硬契约；
 * 索引 = row*width+col。spacing > 0、origin_x/origin_z 任意有限数（世界米，绝对层）。
 */
export struct MeshDoc {
	uint32_t width = 0;
	uint32_t height = 0;
	double originX = 0.0;
	double originZ = 0.0;
	double spacing = 0.0;
	std::vector<uint32_t> heights;
	std::optional<uint32_t> propAsset;  ///< 道具池 asset（缺省 = 没有道具池）
	std::vector<uint32_t> props;        ///< 有道具的 cell（升序、无重复；空 = 没有道具）

	/** 逐字段相等（撤销/重做与序列化往返的判据；浮点按值比，不设容差——doc 里是作者数据）。 */
	bool operator==(const MeshDoc&) const = default;
};

/** 字段白名单（唯一一份：解析器的 lint 与对外名单同源；未知键 = Error，不静默忽略）。 */
export constexpr std::string_view kMeshDocKeys[]{
	"width", "height", "origin_x", "origin_z", "spacing", "heights", "prop_asset", "props"};

namespace {

/** 统一的 Error 构造：所有 doc 错误带同一个前缀，日志里可与其它配置错误分开。 */
Error docError(std::string_view message) {
	return Error{ErrorCode::ConfigLoadFailed, fmt::format("mesh_doc: {}", message)};
}

/** 必填无符号整数字段（缺失/非整数/负数/越界 = Error，不回落默认）。 */
std::expected<uint32_t, Error> requiredUint(const LuaTable& root, std::string_view key) {
	const std::optional<uint32_t> v = root[key].asUint32();
	if (!v)
		return std::unexpected(docError(fmt::format("字段 '{}' 缺失或不是非负整数", key)));
	return *v;
}

/** 必填 double 字段（缺失/非数/非有限 = Error）。 */
std::expected<double, Error> requiredDouble(const LuaTable& root, std::string_view key) {
	const std::optional<double> v = root[key].asDouble();
	if (!v || !std::isfinite(*v))
		return std::unexpected(docError(fmt::format("字段 '{}' 缺失或不是有限数", key)));
	return *v;
}

/** 字段白名单：未知/非字符串键直接拒（拼错 heights = 少一格，静默忽略比报错糟）。 */
std::optional<Error> lintDocKeys(const LuaTable& root) {
	for (auto&& kv : root.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key || std::ranges::find(kMeshDocKeys, std::string_view{*key})
			== std::end(kMeshDocKeys))
			return docError(fmt::format(
				"未知键 '{}'（只认 width/height/origin_x/origin_z/spacing/heights/prop_asset/props）",
				key ? *key : std::string("<非字符串键>")));
	}
	return {};
}

/** 读六个标量字段成 MeshDoc 的头（尺寸先不查，交给 readDocHeights 对着数组核）。 */
std::expected<MeshDoc, Error> readDocHeader(const LuaTable& root) {
	auto width = requiredUint(root, "width");
	if (!width)
		return std::unexpected(std::move(width).error());
	auto height = requiredUint(root, "height");
	if (!height)
		return std::unexpected(std::move(height).error());
	auto originX = requiredDouble(root, "origin_x");
	if (!originX)
		return std::unexpected(std::move(originX).error());
	auto originZ = requiredDouble(root, "origin_z");
	if (!originZ)
		return std::unexpected(std::move(originZ).error());
	auto spacing = requiredDouble(root, "spacing");
	if (!spacing)
		return std::unexpected(std::move(spacing).error());
	if (*spacing <= 0.0)
		return std::unexpected(docError("spacing 必须 > 0"));
	MeshDoc doc;
	doc.width = *width;
	doc.height = *height;
	doc.originX = *originX;
	doc.originZ = *originZ;
	doc.spacing = *spacing;
	return doc;
}

/** 读 heights 数组：尺寸必须等于 width*height（uint64 域乘，避免 32 位溢出），每格非负整数。 */
std::expected<std::vector<uint32_t>, Error> readDocHeights(const LuaTable& root, uint64_t cells) {
	const LuaTable heights = root.getTable("heights");
	if (!heights.valid())
		return std::unexpected(docError("字段 'heights' 缺失或不是表"));
	if (heights.size() != cells)
		return std::unexpected(docError(fmt::format(
			"heights 尺寸 {} != width*height {}", heights.size(), cells)));
	std::vector<uint32_t> out;
	out.reserve(static_cast<size_t>(cells));
	for (uint64_t i = 0; i < cells; ++i) {
		const std::optional<uint32_t> v = heights[static_cast<int>(i)].asUint32();
		if (!v)
			return std::unexpected(docError(fmt::format("heights[{}] 必须是非负整数", i)));
		out.push_back(*v);
	}
	return out;
}

/**
 * 读 `prop_asset` 单键（可缺省）：存在即必须是非负整数，类型错 = Error（不静默当缺省）。
 * @param root doc 根表
 * @return 道具池 asset；缺键 = nullopt
 */
std::expected<std::optional<uint32_t>, Error> readDocPropAsset(const LuaTable& root) {
	const LuaValue value = root["prop_asset"];
	if (!value.valid())
		return std::nullopt;
	const std::optional<uint32_t> asset = value.asUint32();
	if (!asset)
		return std::unexpected(docError("字段 'prop_asset' 必须是非负整数"));
	return asset;
}

/**
 * 读 `props` 数组（可缺省）：越界/非整数/重复都是 Error；乱序输入**规范化排序**，
 * 保证 `operator==` 与 `toLuaSource` 的往返恒等。
 * @param root doc 根表
 * @param cells 格数 = width*height（cell 的合法上界）
 * @return 升序无重复的 cell 列表；缺键 = 空
 */
std::expected<std::vector<uint32_t>, Error> readDocPropCells(const LuaTable& root,
	uint64_t cells) {
	const LuaValue value = root["props"];
	if (!value.valid())
		return std::vector<uint32_t>{};
	const LuaTable array = LuaTable::fromValue(value);
	if (!array.valid())
		return std::unexpected(docError("字段 'props' 必须是数组"));
	std::vector<uint32_t> props;
	props.reserve(array.size());
	for (uint64_t i = 0; i < array.size(); ++i) {
		const std::optional<uint32_t> cell = array[static_cast<int>(i)].asUint32();
		if (!cell)
			return std::unexpected(docError(fmt::format("props[{}] 必须是非负整数", i)));
		if (*cell >= cells)
			return std::unexpected(docError(fmt::format(
				"props[{}]={} 越界（格数 {}）", i, *cell, cells)));
		props.push_back(*cell);
	}
	std::ranges::sort(props);
	if (std::adjacent_find(props.begin(), props.end()) != props.end())
		return std::unexpected(docError("props 有重复 cell"));
	return props;
}

/**
 * 道具两键的交叉约束：`props` 非空却缺 `prop_asset` = Error（道具没有池子可放，不猜默认）。
 * @param root doc 根表
 * @param cells 格数 = width*height
 * @return {道具 asset（缺省为空）, 升序无重复的 cell 列表}
 */
std::expected<std::pair<std::optional<uint32_t>, std::vector<uint32_t>>, Error>
readDocProps(const LuaTable& root, uint64_t cells) {
	auto asset = readDocPropAsset(root);
	if (!asset)
		return std::unexpected(std::move(asset).error());
	auto props = readDocPropCells(root, cells);
	if (!props)
		return std::unexpected(std::move(props).error());
	if (!props->empty() && !*asset)
		return std::unexpected(docError("props 非空但缺 prop_asset（道具没有池子）"));
	return std::make_pair(*asset, std::move(*props));
}

} // namespace

/**
 * 从 Lua 根表解析出 MeshDoc。白名单 + 必填 + 尺寸契约 + 每格非负整数 + 道具两键校验，
 * 任何违例 = Error（不静默补零：补零会把"少写了一格"变成"那一格是空格"，画面照渲染、
 * 作者却无从察觉）。
 * @param root doc 根表（由 `parseLuaConfig` 得到）
 * @return 合法 doc；任何字段违例 = Error
 */
export std::expected<MeshDoc, Error> parseMeshDoc(const LuaTable& root) {
	if (!root.valid())
		return std::unexpected(docError("根表不是表"));
	if (const auto error = lintDocKeys(root); error)
		return std::unexpected(std::move(*error));
	auto doc = readDocHeader(root);
	if (!doc)
		return std::unexpected(std::move(doc).error());
	const uint64_t cells = static_cast<uint64_t>(doc->width) * doc->height;
	auto heights = readDocHeights(root, cells);
	if (!heights)
		return std::unexpected(std::move(heights).error());
	doc->heights = std::move(*heights);
	auto props = readDocProps(root, cells);
	if (!props)
		return std::unexpected(std::move(props).error());
	doc->propAsset = props->first;
	doc->props = std::move(props->second);
	return doc;
}

/**
 * MeshDoc → Lua 源码文本（通道 payload 的**唯一出口**，与 `parseMeshDoc` 成对）。
 *
 * 契约 = **往返恒等**：`parseMeshDoc(parseLuaConfig(toLuaSource(doc)))` 必须逐字段等于 doc
 *（判据 = tests/test_mesh_doc.cppm）。double 用 fmt 的最短往返表示（`{}`），**不是** `%.6f`：
 * 后者会把 `0.123456789` 写成 `0.123457`，读回来是另一个 double。
 * 输出是规范格式（固定缩进、每排一行、不带数据性注释）——两份同内容 doc 得到逐字节相同
 * 的 payload，发布序号的比较才有意义。
 * @param doc 合法 doc（`heights.size() == width*height`；本函数不重复校验，调用方来自解析/会话）
 * @return Lua 源码文本（UTF-8，末尾带换行）
 */
export std::string toLuaSource(const MeshDoc& doc) {
	std::string out = fmt::format(
		"-- 网格编辑器 doc（mesh_doc::toLuaSource 生成；字段白名单见 parseMeshDoc）\n"
		"return {{\n"
		"    width = {},\n"
		"    height = {},\n"
		"    origin_x = {},\n"
		"    origin_z = {},\n"
		"    spacing = {},\n"
		"    heights = {{\n",
		doc.width, doc.height, doc.originX, doc.originZ, doc.spacing);
	for (uint32_t row = 0; row < doc.height; ++row) {
		out += "        ";
		for (uint32_t col = 0; col < doc.width; ++col) {
			if (col != 0)
				out += ", ";
			out += fmt::format("{}", doc.heights[static_cast<size_t>(row) * doc.width + col]);
		}
		out += ",\n";
	}
	out += "    },\n";
	if (doc.propAsset) {
		out += fmt::format("    prop_asset = {},\n", *doc.propAsset);
		out += "    props = {";
		for (size_t i = 0; i < doc.props.size(); ++i) {
			if (i != 0)
				out += ", ";
			out += fmt::format("{}", doc.props[i]);
		}
		out += "},\n";
	}
	out += "}\n";
	return out;
}

}  // namespace RGL
