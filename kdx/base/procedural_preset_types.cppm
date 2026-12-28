module;
#include <glm/glm.hpp>  // baseColor 是 glm::vec4（与 GltfPrimitive::baseColor 同型；GMF include，同 asset_profile 惯例）
/**
 * procedural_preset_types —— 程序化预设的**内存形态 + 判据本体**（**纯 CPU、零设备**，kdxbase）。
 *
 * ## 这条缝为什么在这儿（拆的判据 = 职责边界，不是"哪个文件有空位"）
 *
 * 三件事的**输入形态**不同，失效形态也不同：
 *
 * | 职责 | 模块 | 输入 | 坏了的症状 |
 * |---|---|---|---|
 * | 参数**是什么**、多坏算坏（判据 + 阈值） | **本模块** | 内存里的预设表 | 判据是空壳 / 阈值漂了 |
 * | 参数**从哪来**（读文件、沙箱解析、出声） | `procedural_preset_data` | 磁盘上的 lua | 该炸没炸 |
 * | 参数**变成什么**（网格 → 模型 → 外观） | `procedural_presets` | 加载值 | 网格少一个三角形 |
 *
 * 判据与阈值住在这里，才能被**装载器**（值域校验）、**引擎启动路径**（可用性校验）与
 * `tests/`（同一组判据跑在加载值上）**同一个函数**消费——这正是本刀的全部风险所在：
 * 参数一旦从 constexpr 变成装载值，"访问路径必须消费那个来源"只剩两种实现，
 * 要么判据跟着搬到加载值上，要么判据留在原地变成一份**看起来还在**的空壳。
 *
 * ⚠ 阈值（色度距离下限、地面暗一档、薄板比）是**判据**，刻意**不进数据档**：档能改值，
 * 不该能改"多坏算坏"。写进档里就等于让被检查的那一方给自己出题。
 *
 * ## 本模块零解析依赖（判据因此可独立于文件被单测）
 *
 * 只 `import kdxstd` + glm 的 `vec4`：不吃 lua_config、不吃 fmt、不吃文件系统。
 * ⟹ "谓词恒真 / 恒假"这类判据自身的失效，能在毫秒级、不碰磁盘的情况下被抓到
 * （反半用例见 `tests/test_procedural_preset_data.cppm`）。
 */
export module procedural_preset_types;

import kdxstd;

namespace Knodax {

/** 预设的几何形态（数据档 `shape` 字段的三个拼写；新增形态 = 加枚举 + 解析 + 生成器分支）。*/
export enum class ProcShapeKind {
	box,     ///< `makeBox(h, h, h)`：单位盒，形状靠实体 scale 变
	box3,    ///< `makeBox(hw, hh, ht)`：三个半轴各异的竖直薄板（墙）
	uvSphere ///< `makeUVSphere(r, stacks, slices)`：UV 球
};

/** 数据档 `shape` 字段的拼写 → 形态（未知拼写 = nullopt，由调用方报启动错误）。 */
export std::optional<ProcShapeKind> procShapeKindOf(std::string_view name);

/** 形态 → 数据档 `shape` 字段的拼写（与 `procShapeKindOf` **同一张映射**；日志与 tests 用）。 */
export std::string_view shapeNameOf(ProcShapeKind shape);

/** 判据角色的两个合法拼写（其余预设 role 为空 = 不担任任何判据对象）。 */
export constexpr std::string_view kProcRoleGround = "ground";  ///< 唯一：「地面明显暗于其余每枚」的判据对象
export constexpr std::string_view kProcRoleWall = "wall";      ///< 至少一枚：「墙是薄板」的判据对象

/** 一枚预设的外观（线性域；字段与数据档 `appearance` 段一一对应）。 */
export struct ProceduralPresetAppearance {
	glm::vec4 baseColor{0.0f, 0.0f, 0.0f, 1.0f};  ///< 线性 baseColorFactor（loader 原样透传）
	float metallic = 0.0f;                        ///< 电介质恒 0（glTF 缺省 1.0 = 钝金属，本场景摆出来是一片黑）
	float roughness = 0.5f;                       ///< [0,1]
};

/**
 * 一枚预设（数据档的一个条目）。
 *
 * 🔴 `type` / `key` 是**对外契约**而不是实现细节：`type` 是 `configs/scene.lua` 里人写的那个
 * 字符串（白名单本体在 `scene_config_entity.cppm::kEntityTypes`，绊线 = `tests/test_scene_config.cppm`
 * 的白名单用例按本表的 `type` 拼配置），`key` 是 `UploadedAssets::modelOf` 的去重键。
 */
export struct ProceduralPreset {
	std::string type;    ///< scene.lua 里 entity 的 type 值
	std::string key;     ///< UploadedAssets 去重表里的键（`builtin:` 前缀）
	ProcShapeKind shape = ProcShapeKind::box;
	/**
	 * 判据角色（`""` / `"ground"` / `"wall"`）。🔴 可用性判据**按角色**找判据对象，
	 * 不按 type 的字面拼写、也不按表下标——"地面明显暗于其余每枚"要的是"那枚地面"，
	 * 而"少一枚预设"（brief 的变异 ③）必须炸：装载器要求**恰好一枚** ground、**至少一枚** wall。
	 */
	std::string role;
	// ── 几何参数（按 shape 取用；未用到的保持默认值，值域校验只管 shape 用到的那些）──
	float halfExtent = 0.0f;      ///< box：三向共用半轴
	float halfWidth = 0.0f;       ///< box3：半宽（x）
	float halfHeight = 0.0f;      ///< box3：半高（y）
	float halfThickness = 0.0f;   ///< box3：半厚（z，未旋转时墙的法向轴）
	float radius = 0.0f;          ///< uvSphere：半径
	uint32_t stacks = 0u;         ///< uvSphere：纬度带数
	uint32_t slices = 0u;         ///< uvSphere：经度段数
	ProceduralPresetAppearance appearance;
};

/** 整张预设表（顺序 = 数据档登记序；`proceduralPresetOf` 与 tests 都按这个顺序消费）。 */
export struct ProceduralPresetTable {
	std::vector<ProceduralPreset> presets;  ///< 枚数由数据档决定（内置档 = 4；装载器不写死枚数）
};

/**
 * 按**角色**取一枚预设（判据对象的唯一取法；tests 与启动校验同源）。
 * @param table 已装载的表
 * @param role  `kProcRoleGround` / `kProcRoleWall`
 * @return 指向表内条目的指针（生命周期随表）；没有 = nullptr（调用方**不许**当成"通过"）
 */
export const ProceduralPreset* findPresetByRole(const ProceduralPresetTable& table, std::string_view role);

// ── 判据阈值（**判据本体**，不进数据档；tests 与启动校验吃同一组数）───────────────────
export inline constexpr double kProcMinLuma = 0.10;             ///< 线性 Rec.709 亮度下界（≈ sRGB 0.35 的深灰）
export inline constexpr double kProcMinChromaDistance = 0.10;   ///< 两两色度距离下界（与明度无关的"是不是同一种颜色"）
export inline constexpr double kProcGroundDarknessFactor = 2.0; ///< 地面亮度须 ≤ 其余每枚的 1/2（一档曝光）
export inline constexpr float kProcWallThinFactor = 10.0f;      ///< 墙半厚 × 该倍数仍须 < 另两个半轴（"薄板"而非"厚砖"）
/** UV 球分段数下界：小于此值的 stacks/slices 生成不出闭合球面（生成器的既定值域）。 */
export inline constexpr uint32_t kProcMinSphereSegments = 3u;

/**
 * 单枚预设的**值域**判据（纯函数；装载器逐条跑，tests 也直接跑它）。
 * @param p 待判的预设
 * @return 违例的人话描述（点名是哪个预设、哪个键、实得多少）；合法 = 空串
 */
export std::string checkProceduralPresetValues(const ProceduralPreset& p);

/**
 * Rec.709 亮度（**线性域**：baseColorFactor 是线性量，不经 sRGB 解码）。
 * @param color 线性 baseColor
 * @return 0.2126 R + 0.7152 G + 0.0722 B
 */
export double procLuma(const glm::vec4& color);

/**
 * 两色的**色度**距离（线性 RGB 各自归一化后取前两个分量的欧氏距离）。
 *
 * 🔴 为什么钉色度而不是亮度差：除以自身和之后，颜色整体乘 2 或乘 0.25 都**逐位不变**
 * ⟹ 这个量里**没有明度**，剩下的正是"这是墙这是盒"所依赖的色相 + 饱和度。
 * @param a 线性 baseColor
 * @param b 线性 baseColor
 * @return ≥ 0；同色 = 0（分母 ≤ 0 的退化色返回极大值，让"两枚都黑"也判成不同色而不是 nan）
 */
export double procChromaDistance(const glm::vec4& a, const glm::vec4& b);

/** 墙是薄板（三半轴互不相等 + 厚度 ≪ 另两轴 + 宽 > 高 > 厚）；理由见 `checkProceduralPresetsUsable`。 */
export bool procWallIsThin(const ProceduralPreset& wall);

/**
 * baseColor 两两可辨（逐位不同 **且** 色度距离 ≥ `kProcMinChromaDistance`）。
 * ⚠ 单元素表上"两两"循环恒真 ⟹ 本函数返回 true。**空集合的守卫不在这里**，
 * 在 `checkProceduralPresetsUsable`（那条有枚数前提守卫）。
 */
export bool procColorsAreSeparable(const ProceduralPresetTable& table);

/** 地面明显暗于其余每枚（线性域数值比 ≤ 1 / `kProcGroundDarknessFactor`），且地面自己不太暗。 */
export bool procGroundIsDarkened(const ProceduralPresetTable& table);

/**
 * 整张表的**可用性**判据（启动期在装载成功后跑；违反即抛）。
 *
 * 三条（缺任何一条，画面**照样是满的**，只有判据载体失效）：
 *  ① 预设两两不同色（分的是色度不是明度）——`procColorsAreSeparable`；
 *  ② 地面明显暗于其余每枚——`procGroundIsDarkened`；
 *  ③ 墙是薄板（不是正方体、也不是厚砖）——`procWallIsThin`。
 * 另加一条前提守卫：表至少两枚（否则上面两条在空/单元素集合上恒真 = 假绿）。
 * @param table 已装载并过值域校验的表
 * @return 违例清单（人话，逐条点名是哪两枚 / 哪个角色）；全部通过 = 空
 */
export std::vector<std::string> checkProceduralPresetsUsable(const ProceduralPresetTable& table);

}  // namespace Knodax
