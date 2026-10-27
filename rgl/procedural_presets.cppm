module;
#include <glm/glm.hpp>  // 外观常量是 glm::vec4（GMF include，同 aa_target 惯例；rlstd 不带 glm）
/**
 * procedural_presets —— 程序化场景的**预设清单**：类型名 / 去重键 / 几何 / 外观四样住一处
 *（**纯 CPU、零设备、确定性**，rlbase）。
 *
 * ## 它在 RTGI 批 2 里到底交付了什么（不是"两个网格函数"）
 *
 * `docs/rtgi_plan.md` §8.2 把 GI 的判据载体定成「**同一枚球摆多个位置**」的差分：球挪 ⟹ 地面暗斑
 * 跟着挪、暗斑外逐位不变。这条判据成立的前提是「N 枚球 = 一份几何 + N 个实例」——若 N 枚球各自
 * 上传一份几何，"挪一枚不该改别处"就被实例间的资产耦合污染了。⟹ 本模块交付的是**一份带固定去重键
 * 的模型清单**：`main:assets` 拿 `proceduralPresetOf(ent.type)` 返回的 `key` 去喂
 * `UploadedAssets::modelOf`（同键 = 一次上传，每 entity 各领一组 primitive 实例），走的正是
 * `model` 类型按 file 去重的同一条路（ECS 规范 5：资产与实例分离）。
 *
 * ## 为什么是**新模块**，而不是塞进已有的两个地方
 *
 * - **不进 `procedural_model.cppm`**：那份文件头把话说死了——"材质类字段全取默认值（本模块不管
 *   外观）"、"键归调用方"。它的判据是**搬运无损**（把上游的绕序 / UV 手性两条在产物上重跑），
 *   上一刀已按这条立好变异红线；把外观与键加进去，那份判据就变成"转换 + 创作"两份，红线要重做。
 * - **不进 `main:assets`（接线层）**：接线住在可执行文件的模块分区里，`tests/` **打不到**
 *   （不能 import main）。而"预设到底是不是 12 / 2976 个三角形""外观是不是钝金属"恰是必须闭式
 *   可判的东西——放接线层就只剩"截图肉眼看"这一条路。
 * - ⟹ 先例 = `aa_target.cppm`：同样内存合成、同样把 `kModelKey` 与外观放 rlbase、同样有单测钉死。
 *   与它的差别只在"预设不止一枚，且 scene.lua 的类型名也是清单的一部分"。
 *
 * ## 🔴 外观为什么住这里（上一刀点名留给本刀的那一步）
 *
 * 转换器输出的 `GltfPrimitive` 材质字段全是 glTF 缺省，而其中两枚缺省是**钝金属**
 *（`metallic = 1.0` / `roughness = 1.0`）：env 反射弱的场景里摆出来就是一片黑。"这份东西长什么样"
 * 是内容决定，属于**预设**；"网格怎么变成 ModelVertex"是机制，属于**转换**。两者各自的判据不同，
 * 所以分文件——**别把外观塞进 `makeProceduralModel` 的签名**，那等于把转换改成创作。
 *
 * ## 确定性
 *
 * 同参数两次调用逐字节相同：继承自 `procedural_geometry`（无随机、无遍历序依赖）与
 * `procedural_model`（盒中心包围球）各自的确定性判据；本模块只做「取常量参数 → 转换 → 上外观」，
 * 不引入任何新算术。
 */
export module procedural_presets;

import rlstd;
import procedural_geometry;   // makeBox / makeUVSphere / ProceduralMesh
import procedural_model;      // makeProceduralModel（ProceduralMesh → GltfModel）
import gltf_loader;            // GltfModel / GltfPrimitive（预设的产物类型）

namespace RGL {

/**
 * 预设清单的全部常量（单测按名钉死，改动 = 显式决定；形态照 `namespace aaTarget`）。
 *
 * 🔴 **类型名与去重键成对住在这里**：类型名是 `configs/scene.lua` 里人写的那个字符串（白名单本体
 * 在 `scene_config_impl.cppm::parseEntityItem`，由 `tests/test_procedural_presets.cppm` 的绊线
 * 钉住两处同值），去重键是 `UploadedAssets::modelOf` 的键（内存合成模型**没有路径**，故不能用
 * `ent.file`）。两者都不是"实现细节"，改任何一个都是改对外契约。
 */
namespace procPreset {

export inline constexpr std::string_view kBoxType = "proc_box";    ///< scene.lua 里 entity 的 type 值
export inline constexpr std::string_view kSphereType = "proc_sphere";  ///< scene.lua 里 entity 的 type 值
export inline constexpr std::string_view kWallType = "proc_wall";  ///< scene.lua 里 entity 的 type 值（墙）
export inline constexpr std::string_view kGroundType = "proc_ground";  ///< 同上（地面）

export inline constexpr std::string_view kBoxKey = "builtin:proc_box";  ///< UploadedAssets 去重表里的盒键
export inline constexpr std::string_view kSphereKey = "builtin:proc_sphere";  ///< 同上（球）
export inline constexpr std::string_view kWallKey = "builtin:proc_wall";  ///< 同上（墙）
export inline constexpr std::string_view kGroundKey = "builtin:proc_ground";  ///< 同上（地面）

/** 几何参数（闭式；拓扑期望值由 `procedural_geometry` 接口文档的公式独立算出）*/
export inline constexpr float kBoxHalfExtent = 0.5f;   ///< 盒半轴 ⟹ **单位盒** 1×1×1（形状靠实体 scale 变）
export inline constexpr uint32_t kBoxTriangles = 12u;  ///< 盒三角形数（6 面 × 2，闭式）

/**
 * 墙的**三个半轴**（8m 宽 × 5m 高 × 10cm 厚的竖直薄板）。
 *
 * 🔴 为什么墙的形态**必须**做进预设、而不是"单位盒 + 非均匀 scale"：`SceneEntityDesc::scale` 是
 * 单个 float（均匀），且 world 法向按 mat3 直乘假定均匀缩放（`scene_config.cppm` 的 SceneEntityDesc
 * 注释点名了这条）。所以"一面薄板"在配置里根本写不出来，而**硬塞 vec3 scale 会顺手弄坏世界法向**
 * （非均匀缩放要取逆转置）。走 `makeBox` 的三个半轴 ⟹ 零引擎变换改动、法向保持轴对齐。
 *
 * 厚度取 10cm（半轴 0.05）而**不是 0**：`makeBox` 对任一半轴 ≤ 0 直接返回**空网格**（接口文档写明的
 * 出口），零厚度"墙"根本产不出几何；而 0 也做不出"有厚度的封闭体"——真零厚度在光追侧是单面几何，
 * 命中哪一面决定法向朝哪，GI 的半球判定会随命中面翻转。常驻判据 = 测试的「上传前对账」里那条
 * `makeBox(4.0, 2.5, 0.0f)` 必须出消息（薄板写成 0 会在上传前被拦下，而不是摆出一面隐形的墙）。
 */
export inline constexpr float kWallHalfWidth = 4.0f;     ///< 半宽（x，未旋转时墙的横向）⟹ 墙宽 8m
export inline constexpr float kWallHalfHeight = 2.5f;    ///< 半高（y）⟹ 墙高 5m（坐在地面上 ⟹ 顶在 y = 5）
export inline constexpr float kWallHalfThickness = 0.05f;  ///< 半厚（z，未旋转时墙的法向轴）⟹ 板厚 10cm
export inline constexpr uint32_t kWallTriangles = 12u;   ///< 墙三角形数（与盒同：6 面 × 2，闭式）

/**
 * 地面预设的几何参数：**与盒同为单位盒**（`kBoxHalfExtent`），形状照样靠实体 `scale` 变。
 *
 * 为什么不给它一个"24×1×24 的板"几何：那会顺带改掉地面包围球的半径（20.8 → 17.0）⟹ 级联盒覆盖
 * 与阴影纹素密度全变，而 `qa/configs/proc_scene/scene.lua` 里"暗斑边缘清晰度"那段实测读数就是
 * 按现覆盖量的。本刀要改的是**颜色**，几何一寸不动（墙不同：薄板在均匀下发不出形状）。
 */
export inline constexpr uint32_t kGroundTriangles = 12u;  ///< 地面三角形数（单位盒，同 `kBoxTriangles`）

export inline constexpr float kSphereRadius = 0.5f;    ///< 球半径 ⟹ **单位球**直径 1（与盒同尺度）
export inline constexpr uint32_t kSphereStacks = 32u;  ///< 球纬度带数
export inline constexpr uint32_t kSphereSlices = 48u;  ///< 球经度段数
/**
 * 球三角形数 = `2·slices + (stacks−2)·slices·2`（`procedural_geometry::makeUVSphere` 接口文档
 * 写明的拓扑闭式；32×48 ⟹ 96 + 2880 = **2976**）。写成公式而不是抄 2976：改分段数时它跟着走，
 * 而抄下来的数会静默变错。单测另按手算字面值 2976 独立对账（公式与文档漂了才会看不出来）。
 */
export inline constexpr uint32_t kSphereTriangles =
	2u * kSphereSlices + (kSphereStacks - 2u) * kSphereSlices * 2u;

}  // namespace procPreset

/**
 * 一枚预设的装配信息：去重键 + 模型本体（`proceduralPresetOf` 的产物）。
 *
 * 为什么把两样捆成一个返回值：调用方**必须**用同一个函数拿到的键去查/填去重表——键与模型分两次
 * 取 = 两处 `type ==` 判断，改预设时漏改其中一处就是"两个 entity 各领一份几何"或"查不到键当场抛"。
 */
export struct ProceduralPresetRef {
	std::string_view key;      ///< `UploadedAssets::modelOf` 的键（固定字符串，**不是** ent.file）
	const GltfModel* model;    ///< 预设模型（进程内单例，只读消费；生命周期 = 静态存储期）
};

// ── 外观常量（module linkage：`inline` 是**必需**的，不是风格）──────────────────
// `constexpr` 变量在 namespace 作用域隐含 `const` ⟹ 默认**内部链接**（TU-local），而下面的
// 预设访问器是 `export inline` 函数、它的函数内 static 初始化器要引用这些常量 ⟹ 正是
// `-WTU-local-entity-exposure` 点名的形态（`aa_target.cppm::appendQuad` 的头注释记着实测踩中
// 两次，只不过那次是匿名 namespace）。加 `inline` 把它们抬回 module linkage：一份实体，
// 但**不导出**——外观是预设的内部决定，不该变成对外契约（测试钉的是产物字段，不是这里）。
//
// 取值理由：baseColor 是**线性**域（glTF baseColorFactor 契约，loader 原样透传），
// metallic 一律 0（电介质）——金属度取 glTF 缺省的 1.0 又没有什么 env 反射，摆出来就是一片黑。
//
// 🔴 **四枚预设两两不同色，且地面明显压暗**——这一条不是审美，是判据载体的可用性：
// 原先地面复用盒预设（同色），而地面亮度实测 p50 ≈ 216（近纯白）⟹ 盒子的**顶面**（朝上、
// NdotL 与地面同为 0.80、同 albedo ⟹ 逐像素与地面**完全相同**）在视觉上融进地面，主 agent
// 因此把"顶面看不见"误读成"盒子缺面、渲染成开口壳"，白查一轮几何。
// ⟹ 分工：**地面靠明度**与三个物体分开（并给将来的逐位差分留出上下余量），
//         **墙/盒/球靠色相**互相分开（不是只靠明度——判据见测试的色度距离那条）。
//
// ⚠ 线性域取值**不能按 sRGB 直觉**：线性 0.55 经"方向光 8.0 + env 0.15 + ambient 0.06 + ACES +
// sRGB"之后落在 sRGB 字节 216。地面取线性亮度 ≈ 0.137（= 原值的 1/4）⟹ 实测 p50 见下方逐条读数。
// 校准口径（同构建、同机位、只改 exposure 的三臂，exposure 是 ACES **之前**的线性乘法）：
//   exposure 1.0 / 0.5 / 0.25 / 0.125 ⟹ 地面 p50 = 215.9 / 179.6 / 129.9 / 82.0。
//   取"albedo × 0.25"等价于"exposure × 0.25"（漫反射对 albedo 线性；金属度 0 ⟹ F0 = 0.04 与
//   albedo 无关，specular 项不跟着缩 ⟹ 实际略暗于该臂）⟹ 预测目标 p50 ≈ 130。
//   🔴 **实测**（2026-10-28，本机 RADV STRIX_HALO，1600×900，`tools/smoke.py shot --config-base
//   qa/configs/proc_scene`）：整幅 p50 = **136.4** / p95 = 166.4，纯白 0.000%、纯黑 0.000%；
//   逐区域取点：地面 136.4 · 墙 A 受光 165.7 · 墙 B（只吃间接）53.2 · 盒顶面 183.3 ·
//   地面落影内 16.8。逐条读数与"凹角那块近黑是影子不是天穹"的 A/B 判据
//   → `qa/configs/proc_scene/scene.lua` 的「读图红线」段。

/**
 * 盒预设的外观：**冷板岩蓝**（线性域）。
 *
 * 与地面（深中性灰）差 2.2 倍线性亮度（0.303 ↔ 0.137）、与球（暖橙）差在色相上；不再兼任地面
 *（地面另有 `proc_ground`）。
 */
inline constexpr glm::vec4 kBoxBaseColor{0.190f, 0.310f, 0.570f, 1.0f};
inline constexpr float kBoxMetallic = 0.0f;
inline constexpr float kBoxRoughness = 0.55f;

/**
 * 墙预设的外观：**暖卡其**（线性域）。
 *
 * 取暖色是为了让"两面正交的墙"在画面上**一眼分得开左右两面**：光向 (0.45,−0.80,−0.40)  ⟹
 * 未旋转那面（法向 +z）NdotL = 0.40 被照亮，转 90° 那面（法向 +x）NdotL = −0.45 **只吃间接光**
 * ⟹ 交线两侧是"亮/暗"两个色块，凹角因此不需要标注也读得出来。
 * 饱和度压在中低（sRGB ≈ 0.80/0.71/0.57）：这场景要给 GI 当参照，颜色串扰要看得见但不夸张。
 */
inline constexpr glm::vec4 kWallBaseColor{0.600f, 0.470f, 0.290f, 1.0f};
inline constexpr float kWallMetallic = 0.0f;
inline constexpr float kWallRoughness = 0.70f;

/**
 * 地面预设的外观：**深中性灰**（略冷），线性亮度 ≈ 0.137 = 原盒值的 1/4。
 *
 * 🔴 这条就是"地面必须明显比物体暗"的落点：地面原先吃盒外观（线性 0.553）⟹ p50 216 近纯白，
 * 顶面与地面逐像素同色。压到 1/4 后地面实测 p50 = **136.4**（中灰 128 附近），**上有余量给高光、
 * 下有余量给暗斑**（实测落影内 16.8）
 * ——本场景将来要跑逐位差分（球挪 ⟹ 暗斑跟挪），地面贴白就没有可分辨的余量了。
 * roughness 取 0.80（比盒/墙更钝）：地面要读成"哑光混凝土"，别在暗斑旁边再叠一条镜面亮带。
 */
inline constexpr glm::vec4 kGroundBaseColor{0.128f, 0.138f, 0.152f, 1.0f};
inline constexpr float kGroundMetallic = 0.0f;
inline constexpr float kGroundRoughness = 0.80f;

/** 球预设的外观（与盒明显不同色；比盒略光滑一点，高光带是"这是个球"最便宜的视觉证据）。 */
inline constexpr glm::vec4 kSphereBaseColor{0.72f, 0.28f, 0.14f, 1.0f};
inline constexpr float kSphereMetallic = 0.0f;
// roughness 从 0.35 抬到 0.55 的**实测**理由：0.35 时球面在"反射向量打到 env 预滤波图高频区"
// 的那块出现一片麻点（build/rgl/screenshots/proc_zoom.png）。两臂对照定位过它：
//   · `shadow:mode="none"` 麻点**不变** ⟹ 不是阴影自遮挡（不是 acne）；
//   · `environment.intensity=0.0` 麻点**消失** ⟹ 它是 env 镜面 IBL 反射出去的环境细节；
//   · 换光向后麻点留在球面**同一处**（只有反射向量决定它落在哪）⟹ 不是几何/UV 接缝缺陷。
// 0.55 把反射模糊掉，画面才读得清。⚠ 这是**避开**，不是修：env 预滤波在掠射 + 低粗糙度下的
// 表现另有债（→ docs/还债总账.md 债-145 那族），要真判它得走 imgqa，不归本模块。
inline constexpr float kSphereRoughness = 0.55f;

/**
 * 给合成模型的**全部** primitive 上外观（转换器只搬几何、材质字段留缺省，见文件头「外观为什么
 * 住这里」）。
 *
 * ⚠ module linkage（不导出）且**必须在具名 namespace 内**：export 函数的函数内 static 初始化器
 * 引用匿名 namespace 实体会触发 `-WTU-local-entity-exposure`（`aa_target.cppm::appendQuad` 同款
 * 注释，实测踩中两次）。
 */
void paintPreset(GltfModel& model, const glm::vec4& baseColor, float metallic, float roughness) {
	for (auto& prim : model.primitives) {
		prim.baseColor = baseColor;
		prim.metallic = metallic;
		prim.roughness = roughness;
	}
}

/**
 * 网格 → 模型 → 外观（预设的唯一构造式；四枚预设共用，差别只在参数）。
 *
 * 畸形几何输入时 `makeProceduralModel` 返回**空模型**（`primitives.empty()`），本函数原样透传
 * 空模型——**不在这里挡**：挡的判据与出口都在上传前那道（`procedural_model::diagnoseUploadableModel`），
 * 两处各挡一次会让"空"这条出口有两个语义。预设参数是编译期常量，正常路径下永不为空（阳性锚点
 * 见 `tests/test_procedural_presets.cppm`）。
 */
GltfModel buildPreset(const ProceduralMesh& mesh, const glm::vec4& baseColor, float metallic,
	float roughness) {
	GltfModel model = makeProceduralModel(mesh);
	paintPreset(model, baseColor, metallic, roughness);
	return model;
}

/**
 * 单位盒预设（`makeBox(0.5,0.5,0.5)` = 1×1×1，靠实体 `scale` 变形状）。
 *
 * ⚠ 实体 `scale` 是**均匀**缩放（`SceneEntityDesc::scale` 是单个 float，且 world 法线按 mat3
 * 直乘假定均匀缩放）。所以"拉平的地面"只能写成"一个大立方体，让它的**顶面**当地面"，
 * 不能写成 `scale = {20, 0.1, 20}`——那需要给配置加 vec3 scale，是另一刀的改动。
 *
 * 首调合成 + 函数内 static = 线程安全一次性（形态照 `aaTargetModel()`）。
 */
export inline const GltfModel& procBoxModel() {
	static const GltfModel model = buildPreset(
		makeBox(procPreset::kBoxHalfExtent, procPreset::kBoxHalfExtent, procPreset::kBoxHalfExtent),
		kBoxBaseColor, kBoxMetallic, kBoxRoughness);
	return model;
}

/** UV 球预设（`makeUVSphere(0.5, 32, 48)` = 直径 1 的单位球，2976 三角形）。理由同 `procBoxModel`。 */
export inline const GltfModel& procSphereModel() {
	static const GltfModel model = buildPreset(
		makeUVSphere(procPreset::kSphereRadius, procPreset::kSphereStacks, procPreset::kSphereSlices),
		kSphereBaseColor, kSphereMetallic, kSphereRoughness);
	return model;
}

/**
 * 墙预设（`makeBox(4.0, 2.5, 0.05)` = 8m 宽 × 5m 高 × 10cm 厚的竖直薄板，12 三角形）。
 *
 * 🔴 形状住在**三个半轴**里，实体 `scale` 保持 1.0：均匀缩放改不了"薄"，而给它配非均匀缩放
 * 会连带弄坏 world 法向的 mat3（`procPreset::kWallHalfWidth` 的头注释记着这条裁决）。
 * 半轴按 (宽, 高, 厚) = (x, y, z) 排 ⟹ **未旋转时墙的法向就是 ±z**，`rotation = {0,90,0}` 那面
 * 换成 ±x。两面正交的墙因此只需要一个 `rotation` 之差（配置见 `qa/configs/proc_scene/scene.lua`）。
 *
 * 与盒同为"封闭长方体"拓扑，但**不是同一份几何**（判据 = 测试的"墙 ≠ 盒"那条：撞成同一份
 * 就等于"墙"这个预设白加，而画面照样满）。
 */
export inline const GltfModel& procWallModel() {
	static const GltfModel model = buildPreset(
		makeBox(procPreset::kWallHalfWidth, procPreset::kWallHalfHeight,
			procPreset::kWallHalfThickness),
		kWallBaseColor, kWallMetallic, kWallRoughness);
	return model;
}

/**
 * 地面预设（**单位盒**，与 `procBoxModel()` 同几何、不同外观；靠实体 `scale` 拉大成地坪）。
 *
 * 为什么"几何相同"还要单开一枚预设：配置里**没有** per-entity 颜色，外观只跟着预设走
 * （`paintPreset` 在合成期上，不在注册期）。地面与盒复用同一枚预设 ⟹ 同色 ⟹ 盒顶面与地面
 * 逐像素相同（本文件「四枚预设两两不同色」记着这次误判）。去重键也**必须**不同：同键 = 同一份
 * 上传模型 = 同一个材质条目，颜色就分不开了。
 *
 * ⚠ 代价如实记在这里：几何两份（引擎按**模型**去重、不按几何去重），换来的是配置侧零新机制。
 */
export inline const GltfModel& procGroundModel() {
	static const GltfModel model = buildPreset(
		makeBox(procPreset::kBoxHalfExtent, procPreset::kBoxHalfExtent, procPreset::kBoxHalfExtent),
		kGroundBaseColor, kGroundMetallic, kGroundRoughness);
	return model;
}

/**
 * scene.lua 的 `type` → 预设（**唯一一张表**：加第五枚预设只改这里 + `kEntityTypes` 白名单）。
 *
 * 为什么导出的是"查表"而不是两个 getter：调用方（`main:assets` 的上传循环与 `main:scene` 的注册
 * 循环）要的是"这个 entity 走不走模型路、走的话键是什么"，而**两处必须算出同一个键**——两处各写
 * 一份 `type ==` 链 = 两份真相，漏改一处就是"上传了两份几何"或 `modelOf.at()` 当场抛。
 *
 * @param type `SceneEntityDesc::type`（非预设类型 = nullopt，调用方按 model / cube 分支继续）
 * @return 预设键 + 模型本体；nullopt = 不是程序化预设
 */
export inline std::optional<ProceduralPresetRef> proceduralPresetOf(std::string_view type) {
	if (type == procPreset::kBoxType)
		return ProceduralPresetRef{procPreset::kBoxKey, &procBoxModel()};
	if (type == procPreset::kSphereType)
		return ProceduralPresetRef{procPreset::kSphereKey, &procSphereModel()};
	if (type == procPreset::kWallType)
		return ProceduralPresetRef{procPreset::kWallKey, &procWallModel()};
	if (type == procPreset::kGroundType)
		return ProceduralPresetRef{procPreset::kGroundKey, &procGroundModel()};
	return {};
}

}  // namespace RGL
