module;
#include <glm/glm.hpp>  // 外观是 glm::vec4（GMF include，同 aa_target 惯例；rlstd 不带 glm）
/**
 * procedural_presets —— 程序化场景的**预设清单**：类型名 / 去重键 / 几何 / 外观四样住一处
 *（**纯 CPU、零设备、确定性**，rlbase）。
 *
 * ## 🔴 刀 4b-0：这四样**不再**是本文件的 constexpr，而是从数据档装载的
 *
 * 参数本体在 `rgl/data/procedural_presets.lua`，装载与校验在 `procedural_preset_data`。
 * 本文件只剩「参数 → 网格 → 模型 → 外观」这一步。为什么必须搬：`docs/rtgi批2_场景TLAS.md`
 * §1.9.1 的逐像素闭式对拍需要半轴 / 半径 / 面数，而闭式解**不许 import 引擎**
 * （`tools/imgqa/CMakeLists.txt` 明写"别照本行推广"）⟹ 参数留在 C++ 里，工具侧就只能手抄。
 * 项目哲学第 1 条：单一来源不承重，**访问路径必须消费那个来源**才承重。
 *
 * 🔴 **本文件里现在一个参数都不许写死**（半轴 / 半径 / 面数 / 颜色 / 金属度）。留一份
 * "看起来只是备用"的 C++ 常量 = 造出第二个真相源，而它比没有更坏：判据会去读它而不是读
 * 加载值，于是"改档把地面调回纯白"这件事**没有任何一行代码会红**。承重的是**访问路径**：
 * 本文件的四个构造式只吃 `procPresets()` 的加载值，没有任何一条数字常量可以读
 * （`tests/test_procedural_presets.cppm` 的「清单自洽」钉住键前缀与 type 前缀两条不变式）。
 *
 * ## 🔴 装载是**惰性**的（出厂场景对这份档零依赖）
 *
 * `proceduralPresetOf` 先做一次 `proc_` 前缀判断，不匹配就直接返回空、**不碰文件**。
 * ⟹ 出厂 bistro（全 `type = "model"`）少这份数据档**照跑**；proc 场景少了它**必须炸**。
 * 两半都有实测判据（→ `docs/rtgi批2_场景TLAS.md` §1.9.6）。为什么不能无条件装载：
 * 那等于让"一个出厂场景根本不用的调试资产参数"给出厂路径新增一条启动失败路径
 * （owner 实测：mv 走数据档 → `just smoke` RC=1）。
 *
 * 数据档的**寻址**走本仓运行期资源惯例（CWD 相对 `data/procedural_presets.lua` +
 * 构建期 `copy_if_different`，见 `cmake/RglRuntimeAssets.cmake`），**不烘源码树绝对路径**。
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
 *   与它的差别只在"预设不止一枚，且参数与类型名都是数据档里的数据，不是模块常量"。
 *
 * ## 🔴 外观为什么住这一层（而不是转换器）
 *
 * 转换器输出的 `GltfPrimitive` 材质字段全是 glTF 缺省，而其中两枚缺省是**钝金属**
 *（`metallic = 1.0` / `roughness = 1.0`）：env 反射弱的场景里摆出来就是一片黑。"这份东西长什么样"
 * 是内容决定，属于**预设**；"网格怎么变成 ModelVertex"是机制，属于**转换**。两者各自的判据不同，
 * 所以分文件——**别把外观塞进 `makeProceduralModel` 的签名**，那等于把转换改成创作。
 *
 * ## 确定性
 *
 * 同档两次装载 ⟹ 逐字节相同的模型：继承自 `procedural_geometry`（无随机、无遍历序依赖）与
 * `procedural_model`（盒中心包围球）各自的确定性判据；本模块只做「取加载参数 → 转换 → 上外观」，
 * 不引入任何新算术。⚠ 确定性的**输入**现在是文件：改档要重启才生效（没有运行期入口，
 * 见数据档文件头「这不是运行期配置」）。
 */
export module procedural_presets;

import rlstd;
import physics_types;         // 刚体形状（physicsShapeOfPreset 的产物；与渲染几何同源的碰撞体）
import procedural_preset_data;  // 刀 4b-0：参数本体（数据档装载 + 值域 + 可用性判据）
import procedural_geometry;   // makeBox / makeUVSphere / ProceduralMesh
import procedural_model;      // makeProceduralModel（ProceduralMesh → GltfModel）
import gltf_loader;            // GltfModel / GltfPrimitive（预设的产物类型）

namespace RGL {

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

// ⚠ 以下四个 helper **不导出**且刻意留在**具名 namespace RGL** 里（不是匿名 namespace）：
// `proceduralPresetOf` 是 `export inline` 函数、它调用的 `presetModels()` 是 `inline` 函数，
// 后者的函数内 static 初始化器要引用这些 helper，而 `-WTU-local-entity-exposure` 点名的正是
// "inline 函数的 static 初始化器引用 TU-local 实体"这个形态（`aa_target.cppm::appendQuad` 的
// 头注释记着实测踩中两次）。`inline` 把实体抬回 module linkage：一份实体，但不导出——
// 构造机制不是对外契约（测试钉的是产物字段，不是这里）。

/**
 * 给合成模型的**全部** primitive 上外观（转换器只搬几何、材质字段留缺省，见文件头「外观为什么
 * 住这一层」）。
 */
inline void paintPreset(GltfModel& model, const ProceduralPresetAppearance& look) {
	for (auto& prim : model.primitives) {
		prim.baseColor = look.baseColor;
		prim.metallic = look.metallic;
		prim.roughness = look.roughness;
	}
}

/**
 * 加载参数 → 网格（形态分派）。
 *
 * 🔴 **不写 `default` 分支**（AGENTS 项目哲学第 4 条 + `-Wcovered-switch-default`）：
 * 新增 `ProcShapeKind` 枚举值时这里编译期点名，而不是运行期悄悄出一个空网格。
 */
inline ProceduralMesh meshOf(const ProceduralPreset& p) {
	switch (p.shape) {
		case ProcShapeKind::box:
			// 单位盒：三向共用半轴，形状靠实体 `scale` 变（scale 是**均匀**的单个 float，
			// 且 world 法线按 mat3 直乘假定均匀缩放 ⟹ "拉平的地面"只能写成"大立方体的顶面"）。
			return makeBox(p.halfExtent, p.halfExtent, p.halfExtent);
		case ProcShapeKind::box3:
			// 墙：形状住在**三个半轴**里（均匀 scale 发不出"薄"），半轴按 (宽, 高, 厚) = (x, y, z)
			// 排 ⟹ **未旋转时墙的法向就是 ±z**，`rotation = {0,90,0}` 那面换成 ±x。
			return makeBox(p.halfWidth, p.halfHeight, p.halfThickness);
		case ProcShapeKind::uvSphere:
			return makeUVSphere(p.radius, p.stacks, p.slices);
	}
	// 不可达：枚举穷尽后没有别的值（`procShapeKindOf` 也只产出这三个）。写在这里而不在上面
	// 加 default，是为了让"新增形态"这条改动**必须**经过本行——编译器会先在上面报
	// -Wswitch 而不是让空网格流到下游。
	return ProceduralMesh{};
}

/**
 * 网格 → 模型 → 外观（预设的唯一构造式；全部预设共用，差别只在加载到的参数）。
 *
 * 畸形几何输入时 `makeProceduralModel` 返回**空模型**（`primitives.empty()`），本函数原样透传
 * 空模型——**不在这里挡**：挡的判据与出口都在上传前那道（`procedural_model::diagnoseUploadableModel`），
 * 两处各挡一次会让"空"这条出口有两个语义。值域校验（半轴 > 0）已经住在装载器里，正常路径下
 * 永不为空（阳性锚点见 `tests/test_procedural_presets.cppm`）。
 */
inline GltfModel buildPreset(const ProceduralPreset& p) {
	GltfModel model = makeProceduralModel(meshOf(p));
	paintPreset(model, p.appearance);
	return model;
}

/**
 * 全部预设的模型本体（**首调合成 + 函数内 static** = 线程安全一次性，形态照 `aaTargetModel()`）。
 *
 * 顺序与 `procPresets().presets` **逐条同下标**（构造循环直接吃那张表）⟹
 * `proceduralPresetOf` 拿到的指针在进程内恒定，"同预设两次取到同一份数据"这条判据才有着落。
 * 装载失败时 `procPresets()` 先抛，本 static 不会留下半成品。
 */
inline const std::vector<GltfModel>& presetModels() {
	static const std::vector<GltfModel> models = [] {
		std::vector<GltfModel> out;
		for (const auto& p : procPresets().presets)
			out.push_back(buildPreset(p));
		return out;
	}();
	return models;
}

/**
 * scene.lua 的 `type` → 预设（**唯一一张表**：加第五枚预设只改数据档 + `kEntityTypes` 白名单）。
 *
 * 为什么导出的是"查表"而不是逐枚 getter：调用方（`main:assets` 的上传循环与 `main:scene` 的注册
 * 循环）要的是"这个 entity 走不走模型路、走的话键是什么"，而**两处必须算出同一个键**——两处各写
 * 一份 `type ==` 链 = 两份真相，漏改一处就是"上传了两份几何"或 `modelOf.at()` 当场抛。
 *
 * 🔴 **惰性装载**（本函数是引擎侧唯一会触发装载的地方）：类型名不以 `kProcTypePrefix` 开头
 * ⟹ **先返回空、不碰装载**。于是出厂 bistro（全 `type = "model"`）对这份数据档**零依赖**：
 * 文件不在也照跑，不会因为一个它根本不用的调试资产参数多一条启动失败路径。
 * 这条惰性**安全的前提**是"每枚预设的 type 都以 `proc_` 开头"，常驻判据 =
 * `tests/test_procedural_presets.cppm`「清单自洽」里的前缀断言；两半行为判据
 * （出厂缺文件照跑 / proc 缺文件必须炸）的实测读数 → `docs/rtgi批2_场景TLAS.md` §1.9.6。
 *
 * ⚠ 首次真正命中 proc_* 时才触发装载（失败即抛，见 `procPresets()`）；这是"预设合成前多一次
 * 装载"的唯一发生点，出厂截图三锚逐位不变 = 本刀没动几何与外观的**数值**的机器判据。
 *
 * @param type `SceneEntityDesc::type`（非预设类型 = nullopt，调用方按 model / cube 分支继续）
 * @return 预设键 + 模型本体；nullopt = 不是程序化预设
 */
export inline std::optional<ProceduralPresetRef> proceduralPresetOf(std::string_view type) {
	if (!procPresetTypeMaybe(type))
		return {};  // 廉价前缀判断挡在装载之前（**不碰文件**，见上方惰性说明）
	const auto& table = procPresets();
	for (size_t i = 0; i < table.presets.size(); ++i)
		if (table.presets[i].type == type)
			return ProceduralPresetRef{table.presets[i].key, &presetModels()[i]};
	return {};
}

/**
 * 程序化预设 → **碰撞形状**（`entities[].physics.shape` 缺省时的 auto 推算）。
 *
 * 为什么必须从**同一份数据档**推算而不是在物理侧再写一遍半轴：碰撞体和渲染几何是
 * "同一个物体的两个面"，两边各抄一份数字 = 迟早一个动一个不动（画面有箱子、物理里
 * 是个更小/更大的箱子，而两者都不报错）。本函数只读 `procPresets()`，不碰模型合成。
 *
 * @param type `SceneEntityDesc::type`（仅 `proc_*`；非预设 = nullopt）
 * @param scale entity 的均匀实例缩放（半轴/半径按它放大；与 `rootTransformOf` 同口径）
 * @return 碰撞形状；nullopt = 不是程序化预设
 */
export inline std::optional<PhysicsShape> physicsShapeOfPreset(std::string_view type, float scale) {
	if (!procPresetTypeMaybe(type))
		return {};
	const auto& table = procPresets();
	for (const auto& p : table.presets) {
		if (p.type != type)
			continue;
		PhysicsShape shape;
		switch (p.shape) {
			case ProcShapeKind::box:
				shape.kind = PhysicsShapeKind::box;
				shape.halfExtents = glm::vec3(p.halfExtent * scale);
				return shape;
			case ProcShapeKind::box3:
				shape.kind = PhysicsShapeKind::box;
				shape.halfExtents = glm::vec3(p.halfWidth, p.halfHeight, p.halfThickness) * scale;
				return shape;
			case ProcShapeKind::uvSphere:
				shape.kind = PhysicsShapeKind::sphere;
				shape.radius = p.radius * scale;
				return shape;
		}
	}
	return {};
}

}  // namespace RGL
