module;
#include <filesystem>
export module material_wiring;

import kdxstd;
import vkerror;
import lua_config;
import render_mode;  // WiringRoute::mode（唯一数值渲染模式通道；装载期把显示名一次转成枚举）

/**
 * material_wiring —— 「渲染模式 × 渲染族 → 管线规格 → SPV」接线表的装载器与纯判据。
 *
 * ## 为什么是一条缝（职责边界，不是"文件有空位"）
 * 接线数据（哪几格、指向哪个 SPV）住在数据档 `configs/material_wiring.lua`，由 lua_cpp 的
 * 配置层 VM 读取；接线**逻辑**（blend 永不查 deferred 族、缺格回落到哪）住在 C++ 的
 * `resolveSpecName` / 既有 `scene_config::resolvePipelineSpecName`。运行期查表按数值
 * `RenderMode`；数据档里的可读 `mode` 名只在装载边界一次转成枚举（未知值拒启动）。
 *
 * ## 强校验 = 这刀的判据本体（替代被搬走的编译期表长）
 * 坏档一律 `unexpected(ConfigLoadFailed)`，消息带「第 N 条 + 键名」，绝不静默回落缺省：
 * 未知顶层/条目键 · 必填键缺或非串 · spec 名重 · route 的 mode×family 重 ·
 * family 非枚举值 · mode 不在 RenderMode 清单 · route 指向不存在的 spec。
 * 旧版"两族同数成对"已随材质类别运行时化作废（deferred 无风格维度），见 validateRoutes。
 *
 * ## 已知盲区（留文本层，不假装解决）
 * 真 Lua 表构造器同名键会折叠，解析后的 `LuaTable` 数不出重复。若哪天数据档把 `fallback`
 * 写两遍，本装载器只会看到后写的那张。文本层重复键守卫（`countTableKeyHits` 同类机制）
 * 属于刀 2 的 fail-fast 接线面，届时补；当前数据档由单测钉住逐字节形态。
 */
namespace Knodax {

/** 渲染族：不透明（5-MRT G-buffer，一份覆盖所有类别）与透明（单色附件前向混合，按风格分变体）。 */
export enum class WiringFamily { Deferred, Transparent };

/** 一条规格：规格名 → mesh/frag 两枚 SPV 相对路径。 */
export struct WiringSpec {
	std::string name;
	std::string mesh;
	std::string frag;
};

/** 一条接线：数值 RenderMode × family（族）→ 规格名。 */
export struct WiringRoute {
	RenderMode mode = RenderMode::OpaquePbr;
	WiringFamily family = WiringFamily::Deferred;
	std::string spec;
};

/** 完整接线表：两族回落 + 两段数据（材质名 pattern 兜底已删除，不得再决定渲染）。 */
export struct MaterialWiring {
	/** 两族缺格回落值（OpaquePbr 不上 routes，就是这两枚本身）。 */
	struct Fallback {
		std::string deferred;
		std::string transparent;
	};
	Fallback fallback;
	std::vector<WiringSpec> specs;
	std::vector<WiringRoute> routes;
};

/// 接线数据档文件名（引擎相对 CWD=build/kdx，imgqa 从源码树 projectRoot 拼，内容同源）。
export inline constexpr std::string_view kWiringFileName = "configs/material_wiring.lua";

/**
 * 装载 + schema 校验。文件读失败 / 解析失败 / 任一校验不过 = unexpected，点名原因。
 * 含**文本层重复键守卫**：真 Lua 表构造器同名键会折叠（`{name="a", name="b"}` 解析后
 * 只有一个 name），故解析后的 LuaTable 数不出重复；这里在原始文本上数键出现次数，
 * 与解析后的条目数对账，抓出"被折叠的重复键"——这是 schema 校验之外的第二道闸。
 */
export std::expected<MaterialWiring, Error> loadMaterialWiring(std::string_view path);

/**
 * 从源码文本装载（供单测喂合成文本 / 工具读取已读好的源）。语义同 loadMaterialWiring，
 * 但不读盘；`name` 只用于错误消息。
 */
export std::expected<MaterialWiring, Error> loadMaterialWiringText(std::string_view source,
	std::string_view name);

/**
 * 纯函数：RenderMode + family → 规格名（按数值查表，无字符串匹配）；该族没登记这个 mode
 * （含 OpaquePbr）= 该族 fallback。
 * 🔴 本函数只做"按族查表"这一维；"blend 永不查 deferred 族"那道护栏不在这里——它在
 * `scene_config::resolvePipelineSpecName` 的查序里，结构上不可能绕过。两处别混。
 */
export std::string_view resolveSpecName(const MaterialWiring& wiring, RenderMode mode,
	WiringFamily family);

/** 规格名 → SPV 路径对；未登记 = nullptr。 */
export const WiringSpec* findSpec(const MaterialWiring& wiring, std::string_view name);

/**
 * imgqa 合成 profile 用的模式表段（deferred_styles + transparent_styles，按 RenderMode 显示名）。
 * 从数据档派生而非手写第二份：合成 profile 与工厂真相同源。
 */
export std::string syntheticStyleLua(const MaterialWiring& wiring);

/** dump 产物（imgqa wiring 的逐字节金标准）。 */
export struct WiringDump {
	std::string text;
	size_t routeCount = 0;
	bool allSpvPresent = false;
};

/**
 * 生成 dump 文本。`spvBaseDir` 非空时，每条 spec 的 mesh/frag 路径在该目录下查存在性 +
 * 报字节数（缺 = allSpvPresent=false 且文本里打 MISSING）；空 = 纯文本 dump 不查盘。
 * 顺序严格按数据档数组序，跨进程逐字节可复现。
 */
export WiringDump dumpWiring(const MaterialWiring& wiring, std::string_view spvBaseDir);

}  // namespace Knodax
