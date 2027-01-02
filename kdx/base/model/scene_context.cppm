module;
// lookAt / ortho 属 gtc/matrix_transform.hpp（Phase 11 批 11.2 buildShadowVolume 用；
// 与 camera.cppm 同一处 include——GMF 头可达但名字不可见，不加就是"no member named"）
// glm::inverse 属 gtc/matrix_inverse.hpp（frustumBoundingSphere 的视轴球心 → 世界变换用）
export module scene_context;
import kdxentt;
import kdxglm;

import kdxstd;
import history_events;   // HistoryEvents（渲染共享底座 B2：历史 reset 事件的单一来源）
import coordinate_space;  // Origin<Tag> / Space*（原点身份 phantom tag，债-219 刀B：本模块的
                          // 原点字段（RenderOrigin / TaaState::prevOrigin / WetAnchor /
                          // RtgiTlasSnapshot::origin / RtgiGridTuning::rtOrigin）带身份，
                          // 传错原点编译期红。纯类型零设备，同属 kdxbase，无反向依赖。
import env_sh;  // ShBandGain（债-175 验收线量具）：SceneEnv 要带它，因为三带增益是**可热重载**
                // 的 env 值，与 intensity/exposure/aoStrength 同路同归属地。同层（都在 kdxbase）
                // ⟹ 不是新层边；env_sh 不 import 本模块，无反向依赖。
                // 🔴 本模块**不 import 任何 physics* 模块**（2026-11-20 第 1 段切掉的边）：
                // 渲染的场景契约不该看见物理，物理契约住 physics_types / physics_scene_types。

namespace Knodax {

// 场景上下文契约（叶子模块）：ECS 组件 + registry context 值类型 + 视锥/包围球几何工具。
// **只有值类型**——system（animation/projection/bounds/renderList/帧循环骨架）不住这里
//（ecs.cppm / render_list.cppm），场景内容也不住这里。
// 独立成模块（2026-09-08 架构债务 2：原 `scene` 模块改名至此——它本就只含值类型）
// 目的 = 让机制层（render_list）与配置层（scene_config）依赖"数据契约"而非某个背着别的东西
// 的模块；组件单独成模块还避免了 ecs ↔ model_importer 的循环 import。
// 依赖面收敛：只 import kdxstd（+ entt/glm 头），任何执行层模块都不得被本模块引用。

/**
 * 实体变换（local / absolute 两份矩阵，列主序）。
 * Phase 2 无层级嵌套（父子关系见 Relationship）：local 只表达节点局部，
 * 世界矩阵一律读 absolute。
 *
 * ## absolute 是**绝对层**（double）= 世界矩阵唯一真相源
 * `absolute` = 本实体世界矩阵在绝对坐标系下的值（相对坐标计划批 3 第一刀，
 * docs/相对坐标地基_plan.md §2.1/§3）：origin rebasing 要吃的就是它，float32 存世界
 * 矩阵既存不下也减不掉原点。历史上它旁边还并过一个 float 派生字段
 * `world = glm::mat4(absolute)`（派生点不唯一 ⟹「绝对层」只是又一份副本，AGENTS 哲学第 1 条）；
 * 该字段已在债-219 刀A 第二步彻底删除，只剩本字段。
 * 当前值 = **真绝对层**（批 3 第二刀起：根平移在 double 域合成、逐图元复合也在 double 域乘，
 * 全程不再经 float 影子；生成端 = scene_config 的 rootTransformOf，判据 =
 * tests/test_root_transform_absolute.cppm）。⚠ 本字段是 double **且**是 double 精度——
 * 第一刀那阵子它只是「换了类型的 float 影子」，那段历史见 docs/相对坐标地基_plan.md §3 批 3。
 *
 * ## local 保持 float（不是漏改）
 * 节点局部 = 资产局部空间（glTF node TRS，量级 ~1e0），与世界原点无关，float32 够用；
 * 顶点/蒙皮数据同在资产局部空间（docs/相对坐标地基_plan.md §4「划出去不做的」）。
 */
export struct Transform {
	glm::mat4 local{1.0f};       ///< 节点局部矩阵（资产局部空间，float 够用，理由见结构注释）
	glm::dmat4 absolute{1.0f};   ///< 绝对层世界矩阵（double）= 唯一真相源；生产点必须填它
};

/**
 * 刚性逐帧平移（D 批阳性锚的激励，照 Light::orbit 的先例：配置声明 + 每帧按帧号纯函数推进）。
 * 挂在该场景实体的**每个** primitive entity 上（registerScene 注册时一并挂），animationSystem
 * 每帧用 `baseAbsolute` 与帧号重算 absolute（只这一份；历史 float 派生字段已删除）——**不**在
 * 上一帧结果上累加，故跨进程同帧号逐位一致。delta = 0 的实体不会挂本组件 ⟹ 旧场景零额外组件、
 * 零命令、逐位不变。
 */
export struct RigidMotion {
	glm::dvec3 deltaPerFrame{0.0};  ///< 绝对层每帧平移（世界米，帧号驱动）
	glm::dmat4 baseAbsolute{1.0f};  ///< 注册时的绝对层矩阵（真相源，不随帧变）
};

/**
 * 对象矩阵的**世界换算**（资产局部单位 → 世界米）= 三列基向量长度的最大值。
 *
 * 为什么取 max 而不是取 X 列：scene.lua 的 scale 是均匀的（配置注释："scale(均匀) 全可选"），
 * 均匀下三列等长、取哪列都一样；非均匀时取 max 让所有"由尺寸推结论"的判据**只会偏保守**
 * （包围半径偏大 → 少剔；钉段直径偏大 → 多钉），失效方向落在安全侧。
 *
 * 收成一条式子的理由（N10 P3）：同一个量原本写了两遍（`renderListSystem` 算候选世界包围半径
 * 那三行，与 `main:shadow_proxy` 启动期读数表那三行）。两处各写一遍 = 「启动期读数表算出的
 * 活跃条目数」与「运行期真正钉不钉」可以静默分家。
 *
 * ## 两个重载 = 同一个几何量的两个数值域（债-219 刀A）
 * - `glm::mat4` 版（返回 float）：留给**本来就吃 float 矩阵**的消费者。运行期 `renderListSystem`
 *   喂的是 `toRelativeModel(spin, tf.absolute, origin)` 的产物（渲染相对系的 float 矩阵）；spin
 *   是纯旋转、不改基向量长度，所以它与绝对层尺度同值——这是"共用式子"而不是"共用输入"，别说反了。
 * - `glm::dmat4` 版（返回 double）：**绝对层**消费者（启动期播种盒/读数表、`absoluteCullSphereOf`）。
 *   大世界坐标下 float 矩阵的列长先被量化（1e6 处 ULP = 0.0625），double 入口没有这一步。
 */
export inline float worldScaleOf(const glm::mat4& m) {
	return std::max({glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])),
	    glm::length(glm::vec3(m[2]))});
}

/** `worldScaleOf` 的 double 版（绝对层/启动期用；为什么需要两版 → float 版的注释）。 */
export inline double worldScaleOf(const glm::dmat4& m) {
	return std::max({glm::length(glm::dvec3(m[0])), glm::length(glm::dvec3(m[1])),
	    glm::length(glm::dvec3(m[2]))});
}

/**
 * 父子关系：与 legacy 同款手写组件（legacy/render_core/gl/EnTTRelationship.hpp，
 * entt 3.16 无内置 Relationship 头）。parent = entt::null 表示根。
 * 单向（E5.2）：children 不存储，由 rg.view<Relationship> 按 parent 过滤派生
 *（同一关系不再存两份，一致性不靠写入方自觉）。
 */
export struct Relationship {
	entt::entity parent = entt::null;
};

/**
 * 引用已上传 GPU 的资产（asset id = Resources 资产表的下标，见 vkresources.cppm 的 AssetTable）：
 * GPU 数据 / heap slot / 三角形数 / 管线条目引用全部收敛在资产表记录里，
 * entity ↔ primitive ↔ heap slot ↔ 管线条目 ↔ draw-args 的五方约定收敛为一处映射（E1.1/E5.1）
 * objectSlot（Phase 6 instancing）：**场景实例**级对象矩阵表下标（scene data @128，
 * shader readObjectMatrix 消费）。注册期从 NextObjectSlot 单调领取，同 asset 多实例
 *（同文件重复 entity = 共享上传的 instancing）各持独立槽——资产身份与实例变换分离
 *（ECS 规范 5）。
 */
export struct MeshRef {
	uint32_t asset = 0;
	uint32_t objectSlot = 0;
};

/**
 * 场景实体级中性可见性组（可选组件，挂在有 `entities[].visibility_group` 的实体全部
 * primitive 上；缺组件 = 未分组，旧场景零额外组件）。组名只被主相机剖视隐藏策略
 * `SceneVisibilityPolicy::manualHiddenGroups` 匹配（按层隐藏整层实体时用）；阴影 caster /
 * TLAS / GI / 灯数据不读它，灯实体本来就不挂本组件所以灯不会随几何隐藏。
 */
export struct VisibilityGroup {
	std::string name;
};

/**
 * 编辑器/游戏运行时投影给渲染器的**主相机隐藏槽位掩码**（中性渲染输入，registry ctx）。
 *
 * 策略由 app 适配层/游戏运行时用 `scene_visibility` 纯函数解析成 objectSlot 列表后写入；
 * 渲染器（renderListSystem）只做成员判定，不认识 `SceneVisibilityPolicy`、`cutaway`、
 * `hide_group` 或 `visibility_group` 的语义。槽位列表必须升序去重（投影方负责排序）。
 * 只影响主相机 opaque/transparent 与 GPU cull 主相机序列；阴影 caster 收集、TLAS、GI、
 * 灯数据都不消费本 ctx。缺省不在 ctx（或空列表）= 不隐藏任何物（旧场景逐位不变）。
 */
export struct HiddenObjectSlots {
	std::vector<uint32_t> slots;
};

/**
 * 对象矩阵槽分配器（registry context，Phase 6 instancing；main 启动期 emplace）：
 * 容量契约 = kSceneMatrixCapacity（scene data @128 矩阵表，main 注册完成后检查）。
 */
export struct NextObjectSlot {
	uint32_t next = 0;
};

/**
 * 材质真引用（批次 2，E5.3 解决；roadmap Phase 2"暂时只存引用"兑现）：material =
 * Resources 资产表 materials 容器的下标（MaterialAsset，vkresources.cppm）——
 * baseColor / textureId / alphaMode 全部收敛进材质资产记录，组件只持纯数据引用
 *（项目"组件只存数据引用"约定）。每帧渲染经资产表解析（ecs.cppm renderListSystem）。
 * 无纹理/无 uv 的 primitive 有效纹理 = 白 1×1（有效选择不在组件，见 MaterialAsset 注释）。
 */
export struct MaterialRef {
	uint32_t material = 0;
};

/**
 * 点选选中的实体（Phase 10 批 10.5 picking / 10.7 高亮；registry context）。
 *
 * 住在 scene_context 而非 ecs.cppm：renderListSystem（机制层）每帧要读它展开高亮槽
 *（FrameDrawList.hasSelection/highlightSlots），若留在 ecs 会造成 ecs ↔ render_list
 * 循环 import（ecs_impl 已 import render_list）。本模块是叶子值类型层，正是它的位置。
 *
 * entity = entt::null 表示未命中/尚未点选/Esc 已取消——面板"选中"页与高亮 pass 同看
 * 这一个字段，不会出现「面板说有选中但画面不亮」的分裂态。
 *
 * 高亮的过滤键 = 选中实体的 **objectSlot 集合**（实体 + 子树，render_list 展开），
 * 不是材质：材质是共享资产，按材质过滤会让同预设的 16 根 proc_box 一起亮。
 * 写者：QA 侧 GPU 点选（pickingTick）与编辑器侧的视图快照（`view.selection` 经 doc id
 * 映射，住 kdxgame）。编辑器模式（ctx 有 EditorUiLink）里 GPU 点选不发拾取请求，视图快照是
 * 唯一写者；普通场景仍是点选写。
 */
export struct SelectedObject {
	entt::entity entity = static_cast<entt::entity>(entt::null);
	uint32_t objectSlot = 0;  // MeshRef.objectSlot 同值（GPU 回读 raw id − 1）
};

/**
 * 包围球（组件，挂在有包围球的 entity 上）：现状 = 模型整体球挂场景根（registerScene 写入）；
 * 聚合进 SceneBounds 由 boundsSystem 完成（ecs.cppm）。
 */
export struct Bounds {
	/**
	 * 球心（2026-11-24 类型升 double，债-219）。
	 * 🔴 空间由**生产点**决定，字段本身不带身份：`registerScene` 写绝对层；
	 * `frustumBoundingSphere` 写**渲染相对层**（view 减过 RenderOrigin，`buildShadowVolume`
	 * 再用 origin 把它抬回绝对层）——这正是债-219 要类型化的那类混用。
	 * 债-219 刀D：绝对层生产路径（`registerScene` / `unionBoundsSphere`）已全程 double；
	 * `buildShadowVolume` 吃的是渲染相对切片（量级小）且阴影矩阵是 float 契约，仍按旧 float
	 * 算式算（保留门关历史读数），不要把“字段是 double”读成“所有消费端都已 double”。
	 */
	glm::dvec3 center{0.0};
	float radius{0.0f};
	/** 默认构造：空球（center 原点，radius 0）。 */
	Bounds() = default;
	/**
	 * 由球心与半径构造包围球。
	 * @param c 球心（空间由调用方决定；只有 float 时先显式收窄）
	 * @param r 半径
	 */
	Bounds(glm::dvec3 c, float r) : center(c), radius(r) {}
};

/**
 * 场景内容聚合包围球（registry context，boundsSystem 每帧由全部 Bounds 组件 union 推导；
 * radius=0 = 空场景）。projectionSystem 据此自适应推导投影 near/far（ecs.cppm）。
 *
 * center 为绝对层 double（2026-11-24 债-219 类型半；2026-12-22 刀D 起 union 生产路径也
 * 在 double 域算，不再先收窄 float）。radius 仍 float（场景尺度量）。
 */
export struct SceneBounds {
	glm::dvec3 center{0.0};
	float radius{0.0f};
};

/**
 * union 两个包围球（标准公式；radius = 0 视为空球）：a 包含 b → a；b 包含 a → b；
 * 否则 r = (ra+rb+d)/2，中心从 a 向 b 滑动 t = ra/(d+r)。
 *
 * 债-219 刀D：中心、距离与滑移全程在 **double 域**算，最后只把半径收窄一次 float；
 * 大世界工作点（1e6 / 1 AU）不再因 `vec3` 回读丢掉中心尾数（旧路径在 1e6 处 ULP=0.0625 m）。
 * 放在 scene_context 而非 ecs_impl 匿名 namespace：它是纯几何值函数，供 boundsSystem 与
 * 无设备单测共享同一份实现。
 * @param a 包围球 A（空球 = radius 0，直接返回 b）
 * @param b 包围球 B（空球 = radius 0，直接返回 a）
 * @return 同时包含两者的包围球
 */
export inline SceneBounds unionBoundsSphere(const SceneBounds& a, const SceneBounds& b) {
	if (a.radius == 0.0f) return b;
	if (b.radius == 0.0f) return a;
	const glm::dvec3 ac = a.center;
	const glm::dvec3 bc = b.center;
	const double ra = static_cast<double>(a.radius);
	const double rb = static_cast<double>(b.radius);
	const double d = glm::length(bc - ac);
	if (ra >= d + rb) return a;
	if (rb >= d + ra) return b;
	const double r = 0.5 * (ra + rb + d);
	const double t = (d + r) > 0.0 ? ra / (d + r) : 0.0;
	return SceneBounds{ac + (bc - ac) * t, static_cast<float>(r)};
}

/**
 * 聚合 registry 里全部 `Bounds` 组件 → 场景内容包围球（空场景 = radius 0）。
 *
 * 唯一实现点：`boundsSystem` 每帧用它更新 ctx，启动期需要同值消费者（RTGI 网格烘焙的
 * 湿面尺度锚点 `sceneRadius`，在首帧 boundsSystem 之前跑）也调它——两处各写一遍遍历 =
 * 两个可能漂的聚合序/空球语义。顺序 = entt view 遍历序（同 CLOSED 元素，逐次确定）。
 * @param rg registry（只读 view<Bounds>）
 * @return 聚合球（center 绝对层 double，radius float）
 */
export inline SceneBounds aggregateSceneBounds(entt::registry& rg) {
	SceneBounds acc{};
	rg.view<Bounds>().each([&](const Bounds& b) {
		acc = unionBoundsSphere(acc, SceneBounds{b.center, b.radius});
	});
	return acc;
}

/**
 * Phase 7 批次 4：逐图元节点局部包围球（component，registerScene 每 primitive entity 挂一个）。
 * 与 Bounds 分离：Bounds = 模型根世界聚合球（boundsSystem union 供 near/far），CullSphere = 逐 draw
 * 图元 node-local 球（render_list 每帧 modelMatrix 变换后测视锥），互不污染。数据源 = GltfPrimitive::bounds。
 */
export struct CullSphere {
	glm::vec3 center{0.0f};   // node-local（不含 nodeWorld，render_list modelMatrix 再乘）
	float radius = 0.0f;
};

/**
 * 绝对层的逐图元包围球（`absoluteCullSphereOf` 的返回类型）。
 * 球心与半径都是 double，空间 = **绝对层**（与 `Transform::absolute` 同一层）。
 */
export struct AbsoluteSphere {
	glm::dvec3 center{0.0};
	double radius{0.0};
};

/**
 * `CullSphere`（node-local，float）经 `Transform::absolute` 换到绝对层的包围球。
 *
 * 🔴 为什么要有它（债-219 刀A）：旧的启动期路径是 `tf.world * vec4(cs.center,1)` +
 * `worldScaleOf(tf.world)`——`world` 是已删除的 float32 派生字段（此处只作旧路径说明），
 * 世界坐标到 1e6 量级时一个 ULP = 0.0625 m，球心当场被量化掉。这里球心在 **double 域**乘
 * `absolute`，半径 = float CullSphere 半径 × `absolute` 三列长度 max（`worldScaleOf(dmat4)`），
 * **不再经 float 派生矩阵**。
 *
 * 空间仍是绝对层：要进光追（RT 原点空间）由调用方再经 `coordinate_rebase::toRelative`
 * 减 rtOrigin（全仓唯一那条绝对 → 相对的减法）；本函数不做任何原点减法。
 */
export inline AbsoluteSphere absoluteCullSphereOf(const Transform& tf, const CullSphere& cull) {
	return AbsoluteSphere{
		glm::dvec3(tf.absolute * glm::dvec4(glm::dvec3(cull.center), 1.0)),
		static_cast<double>(cull.radius) * worldScaleOf(tf.absolute),
	};
}

// 🔴 **物理契约不住这里**（2026-11-20 物理模块化第 1 段）：刚体组件 `RigidBody` 住
// `physics_types`，带 entt 的那几枚（PhysicsActions / 球池 / 网格模板）住
// `physics_scene_types`。本模块只剩**渲染**侧场景契约（Transform / MeshRef / 视锥…）
// 且**不 import 物理**——原先「渲染 import 场景契约就看见物理」这条边就是被切掉的那条
//（docs/物理模块化_plan.md §1.1 第一行）。

/**
 * 视锥体（Gribb-Harman 6 平面提取，Vulkan clip z∈[0,1]——GLM_FORCE_DEPTH_ZERO_TO_ONE）。
 * 平面法线朝内，已按法线长度归一化，plane·(x,1) = 世界空间有符号距离。
 */
export struct Frustum {
	glm::vec4 planes[6];      // left/right/bottom/top/near/far
};

/**
 * 从 clip = proj·view（列主序）提取 6 面（Gribb-Harman）。第 r 行 = (m[0][r],m[1][r],m[2][r],m[3][r])。
 * near = 第 2 行（z≥0，[0,1] 约定，非 [-1,1] 的 row3+row2）。
 * @param m proj·view 矩阵（列主序，clip z∈[0,1]）
 * @return 6 平面视锥（法线朝内、按法线长度归一化；零法线平面原样保留）
 */
export inline Frustum extractFrustum(const glm::mat4& m) {
	const glm::vec4 row[4] = {
		glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]),
		glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]),
		glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]),
		glm::vec4(m[0][3], m[1][3], m[2][3], m[3][3]),
	};
	Frustum f;
	f.planes[0] = row[3] + row[0];  // left
	f.planes[1] = row[3] - row[0];  // right
	f.planes[2] = row[3] + row[1];  // bottom
	f.planes[3] = row[3] - row[1];  // top
	f.planes[4] = row[2];           // near（z≥0）
	f.planes[5] = row[3] - row[2];  // far
	for (auto& p : f.planes) {
		const float n = glm::length(glm::vec3(p));
		if (n > 0.0f)
			p /= n;
	}
	return f;
}

/**
 * 世界包围球 vs 视锥（保守：球心到任平面距离 < −r 才剔，跨界/含内含均判可见）。
 * @param f 视锥（extractFrustum 产物）
 * @param c 球心（世界空间）
 * @param r 半径
 * @return true = 可见（或跨界无法排除）
 */
export inline bool sphereInFrustum(const Frustum& f, const glm::vec3& c, float r) {
	for (const auto& p : f.planes)
		if (p.x * c.x + p.y * c.y + p.z * c.z + p.w < -r)
			return false;
	return true;
}

/**
 * 光源移动性标记（docs/raster_di_plan.md §2.2 / §3.2）：静态点光与动态点光在数据契约上
 * 显式分离，不按名字/强度猜。`Static` 走载入期烘焙阴影，`Dynamic` 走运行期预算槽。
 * 进 `GpuLight.position.w`（0.0 = Static，1.0 = Dynamic），保持 64B 零膨胀。
 */
export enum class LightMobility : uint8_t {
	Static = 0,   ///< 场景静态灯 / 静态自发光灯具
	Dynamic = 1,  ///< 移动 / 开关 / 调色 / VFX 闪光等运行期可变灯
};

/**
 * 配置字符串 → `LightMobility`（合法值只有 "static" / "dynamic"）。非法值 = nullopt，由
 * 调用方 fail-fast（scene_config_impl 抛异常、scene_config_profile 返回结构化 Error）。
 * @param value 配置里的字符串值
 * @return 合法枚举；未知/大小写不符 = nullopt
 */
export inline std::optional<LightMobility> tryParseLightMobility(std::string_view value) {
	if (value == "static")
		return LightMobility::Static;
	if (value == "dynamic")
		return LightMobility::Dynamic;
	return std::nullopt;
}

/**
 * 未显式写 `mobility` 时的派生规则：配了 `orbit` 或 `step`（运行期会移动）⟹ `Dynamic`，
 * 否则 `Static`。显式配置永远优先于本派生。
 * @param movesAtRuntime 该灯是否配有 orbit / step
 * @return 派生出的移动性
 */
export inline LightMobility defaultLightMobility(bool movesAtRuntime) {
	return movesAtRuntime ? LightMobility::Dynamic : LightMobility::Static;
}

/**
 * 点光的按帧绕圈（Y 轴、圆心固定）。帧号驱动、与墙钟无关：同一帧号同一位置。
 *
 * 这是配置/ECS 侧的数据，只描述一盏灯怎么随帧号移动；它不进 GpuLight 契约，
 * 也不参与任何 GPU 布局。算出来的位置仍是绝对层（double），由消费处收窄进 GpuLight。
 */
export struct LightOrbit {
	glm::dvec3 center{0.0};        ///< 圆心（绝对层）；场景档缺省时取该灯的 position
	double radius = 0.0;           ///< 半径（米，必须 > 0）
	float degreesPerFrame = 0.0f;  ///< **平均**每帧转过的角度（度，必须有限且非零）
	/**
	 * 角速度的非均匀程度（0 = 匀速；> 0 时角速度随相位在 `1±wobble` 之间摆动）。
	 *
	 * 为什么要它：匀速绕圈时历史里永远存着位置相近的样本，时域复用的误差很小
	 * （2026-11-23 实测无能量损失）；而**瞬移**又不是现实中常见的激励，不适合当验收。
	 * 非均匀圆周运动（摆动的吊灯、手持光源）两者都不是：灯一直在动（可积、连续），
	 * 但在快相位每帧走过的弧长大得多，历史里的样本会明显落在别处。
	 *
	 * 合法域 **[0, 1)**：`wobble = 1` 会让某些相位角速度降到 0（灯停住），那是另一回事；
	 * 解析期拒。
	 */
	float wobble = 0.0f;
};

/**
 * 点光的**跳变**激励（实验用）：从某一帧起把灯瞬移到另一个位置，之后不动。
 *
 * 为什么需要它：匀速绕圈时历史里永远存着一个位置相近的样本，时域复用的误差很小
 * （2026-11-23 实测：平滑绕圈没有可测的能量损失）。标准里的 confidence 处理的是**事件**
 * ——灯跳变、灯开关、遮挡变化。跳变才是「历史该不该作废」的激励。
 * 与 `LightOrbit` 互斥（同一个灯要么匀速转、要么跳一次），解析期就拒。
 */
export struct LightStep {
	glm::dvec3 position{0.0};  ///< 跳变后的位置（绝对层）
	uint32_t frameIndex = 0;   ///< 帧号钟到达这一帧起改用新位置
};

/**
 * 跳变判定（纯函数，`just test` 直接钉住）：步号 ≥ 跳变步就返回新位置，否则原位置。
 * 步号来自 `FrameTime::stepIndex`（T1b-1 起 `SceneLightClock` 不再自增），与墙钟无关。
 * ⚠ 门中途打开时比较的是**绝对步号**（有意的语义修正，不再是子系统本地帧号）。
 */
export inline glm::dvec3 lightSteppedPosition(const glm::dvec3& base, const LightStep& step,
	uint64_t stepIndex) {
	return stepIndex >= static_cast<uint64_t>(step.frameIndex) ? step.position : base;
}

/**
 * 光源（组件，Phase 7 灯 entity 化，ECS 规范 3：画不画 = 实体有无）。每灯一个 entity + 本组件，
 * main 启动期 C2b 段按 sceneConfig.lights 顺序创建（scene_config 保证非空：lights 段缺 → 回落
 * [light]）。index = scene.lua lights 列表位（正序契约，显式钉死不靠 view 迭代序）：
 * index 0 = 主光（写 scene data @0 头单灯）；deferred light pass 按 index
 * 落槽遍历全灯（运行期容量，无编译期槽上限）。type=0 定向（direction 有效，世界空间，
 * 消费时归一化）；type=1 点光（position 有效，range 线性衰减）。color×intensity 预乘进
 * GpuLight.color。
 */
export struct Light {
	uint32_t index = 0;                         // scene.lua lights 列表位（正序契约：index 0 = 主光）
	glm::vec3 direction{0.35f, -1.0f, 0.25f};  // 定向光照射方向（世界空间，消费时归一化）
	glm::vec3 color{1.0f, 0.98f, 0.95f};
	float intensity = 3.0f;
	glm::vec3 ambient{0.03f, 0.03f, 0.035f};   // 场景共享 ambient（仅 index 0 生效，进 scene data @36）
	// Phase 7 D3 点光扩展（定向光默认 type=0 时 position/range 不使用）
	// position 是**绝对层**（double，相对坐标计划批 2 第一刀）：与相机/实体位置同一层，
	// 写进 GpuLight（float 契约，反射生成物钉布局）前在消费处收窄。
	// direction/color/ambient **不在**绝对层——方向量与颜色平移无关，保持 float。
	glm::dvec3 position{0.0, 0.0, 0.0};
	float range = 0.0f;
	uint32_t type = 0;                          // 0=定向，1=点光
	/**
	 * 点光的**发光体半径**（米；0 = 理想点光 = 既有行为逐位不变）。进 `GpuLight.params.z`。
	 *
	 * 为什么需要它（2026-12-19 P2-H1 用户点名「DI 太硬、光追阴影太硬」）：理想点光没有面积，
	 * 半影宽度恒 0 ⟹ 可见度射线是二值的，影边是像素级硬边；同样的 delta 光在 GGX 高光里是
	 * 一枚针尖。半径 > 0 让阴影 pass 在灯球张开的锥内多采样（软半影），也是后续面积化高光的
	 * 唯一输入。默认 0 ⟹ 单条射线、旧读数逐位不变（日景锚不动的构造性保证）。
	 * 场景档键 = `lights[].radius`（scene_config_profile 白名单），不进 glTF。
	 */
	float radius = 0.0f;
	/// 自发光图元导出的灯光所属实例槽（-1 = 非模型灯具/普通点光）。写入 GpuLight.params.w
	/// （ownerSlot+1；0 = 无主）——点光阴影射线跳过该实例，避免灯位被自己的发光灯罩/灯泡遮挡。
	int32_t ownerSlot = -1;
	/// 移动性标记（docs/raster_di_plan.md §2.2）：写入 GpuLight.position.w（0 = Static, 1 = Dynamic）。
	/// 默认 Static；显式配置 / orbit|step 自动派生 / VFX 闪光（Dynamic）。
	LightMobility mobility = LightMobility::Static;
	// 配置/ECS 侧的可选绕圈参数：不进 GpuLight 契约、不参与任何 GPU 布局。
	// 只有场景档写了 orbit 的灯才带值；每帧由 animationSystem 据此改写上面的 position。
	std::optional<LightOrbit> orbit;
	// 同上，但只在某一帧跳一次（实验激励）。与 orbit 互斥，解析期拒同时出现。
	std::optional<LightStep> step;
};

/** VFX 闪光灯的固定容量余量（灯数组在场景灯之后最多追加这么多枚；单一来源）。 */
export inline constexpr uint32_t kVfxMaxFlashLights = 8;

/**
 * 一枚 VFX 闪光灯（`light_flash` 事件的运行时活动项）。
 *
 * 不进 ECS `Light` 组件（否则进 simHash/参数页/抢 index）；按值住在 registry ctx 的
 * `VfxFlashLights`，`fillLightData` 在场景灯之后把它们当额外点光追加（不参与点光阴影）。
 * 位置是绝对层（double，与 `Light::position` 同域），颜色是线性 RGB，强度按剩余时长线性衰减。
 */
export struct VfxFlashLight {
	glm::dvec3 position{0.0};  ///< 绝对层世界坐标
	glm::vec3 color{0.0f};     ///< 线性 RGB
	float intensity = 0.0f;    ///< 初始强度（衰减前）
	float range = 0.0f;        ///< 作用半径（米）
	float duration = 0.0f;     ///< 总持续（秒，>0）
	float remaining = 0.0f;    ///< 剩余展示时间（秒；≤0 = 到期）
};

/** registry ctx 值：当前帧活动的 VFX 闪光灯列表 + 丢弃计数（诊断；不静默越界）。 */
export struct VfxFlashLights {
	std::vector<VfxFlashLight> lights;  ///< 活动闪光（按生成顺序，最多 kVfxMaxFlashLights 枚）
	uint32_t dropped = 0;               ///< 最近一次生成时超容量被丢弃的枚数（诊断）
};

/** 一枚闪光灯当前的有效强度（剩余时长线性衰减到 0；duration ≤0 = 0）。 */
export inline float vfxFlashLightIntensity(const VfxFlashLight& flash) {
	if (!(flash.duration > 0.0f))
		return 0.0f;
	return flash.intensity * std::clamp(flash.remaining / flash.duration, 0.0f, 1.0f);
}

/**
 * 追加一枚闪光灯到活动表（超 `kVfxMaxFlashLights` 不越界：丢弃并累加 `dropped`）。
 * @return true = 已追加；false = 超容量被丢弃
 */
export inline bool addVfxFlashLight(VfxFlashLights& lights, const VfxFlashLight& flash) {
	if (lights.lights.size() >= kVfxMaxFlashLights) {
		++lights.dropped;
		return false;
	}
	lights.lights.push_back(flash);
	return true;
}

/**
 * 按展示时间推进活动闪光（剩余时间递减、到期移除；dt ≤ 0 不动 = 暂停冻结）。
 * @param lights 活动表（原地更新）
 * @param dtSeconds 有效展示时间差（秒）
 */
export inline void advanceVfxFlashLights(VfxFlashLights& lights, double dtSeconds) {
	if (!(dtSeconds > 0.0))
		return;
	const float dt = static_cast<float>(dtSeconds);
	size_t keep = 0;
	for (size_t i = 0; i < lights.lights.size(); ++i) {
		lights.lights[i].remaining -= dt;
		if (lights.lights[i].remaining > 0.0f)
			lights.lights[keep++] = lights.lights[i];
	}
	lights.lights.resize(keep);
}

/**
 * 按步号算点光的绕圈位置。
 *
 * 角度在 double 域由度数换成弧度再取三角函数，避免大步号下 float 丢精度；
 * 返回值仍是绝对层坐标，由下游消费点收窄进 GpuLight。
 * @param orbit 绕圈参数（圆心、半径、每步度数）
 * @param stepIndex 模拟步号（从 0 起；T1b-1 起吃 FrameTime::stepIndex）
 * @return center + radius·(cos a, 0, sin a)，a = radians(degreesPerFrame·stepIndex)
 */
export inline glm::dvec3 lightOrbitPosition(const LightOrbit& orbit, uint64_t stepIndex) {
	const double base = glm::radians(static_cast<double>(orbit.degreesPerFrame) *
		static_cast<double>(stepIndex));
	// 非均匀角速度：角度对平均相位做一次正弦弯折（θ = φ + w·sinφ ⟹ dθ/dφ = 1 + w·cosφ）。
	// w = 0 时 `sin(0)` 恰好是 0、`φ + 0` 与旧式逐位相同 ⟹ 匀速档的读数不受影响。
	const double a = base + static_cast<double>(orbit.wobble) * std::sin(base);
	return orbit.center + orbit.radius * glm::dvec3{std::cos(a), 0.0, std::sin(a)};
}

/** 前置声明：4 参版定义在 2 参版之后（2 参版委派给它，故需先见声明）。 */
export inline Bounds frustumBoundingSphere(const glm::mat4& view, const glm::mat4& proj,
	float nearPlane, float farPlane);

/**
 * 由 proj **反解** near/far 求视锥精确外接球（闭式解）。
 *
 * 视锥 8 角共球、球心在视轴上——结果只依赖 near/far/fov/aspect，**与相机姿态
 * （yaw/pitch/位置）完全无关**，这是阴影稳定性的关键：半径随相机连续变化 =
 * 光空间投影逐帧缩放 = 影子在地面上"游动"（2026-09-29 用户实测：机位平移 0.06，
 * 井盖阴影时有时无）。8 角都在球面上 → 这就是最小外接球，保证**整个视锥在球内**。
 *
 * ⚠️ **精度契约弱于 4 参重载**（大 near/far 比下反解 far 不可靠，见函数体注释）。
 * 新代码请直接用 4 参版。
 *
 * @param view 相机 view（球心视空间 → 世界用其逆）
 * @param proj 相机 proj（级联子视锥的深度重映射已烘在里面的形态；透视专用）
 * @return {center, radius}；退化 proj（正交/奇异）返回半径 0
 */
export inline Bounds frustumBoundingSphere(const glm::mat4& view, const glm::mat4& proj) {
	// 闭式解（GLM 探针验证 4 组参数 8 角距 ≡ r，含本项目的 RH_ZO 与重映射子 proj）：
	// 视空间角点 (±z·tanHalf·aspect, ±z·tanHalf, −z) 到视轴上球心 (0,0,−zc) 等距 →
	//   zc = (f² − n² + rf² − rn²) / (2(f − n))，r = √((f − zc)² + rf²)。
	// near/far 从 proj 深度行反推（RH_ZO：ndc.z = −A − B/z_eye，A=proj[2][2]、B=proj[3][2]
	// → n = B/A、f = B/(1+A)），fov/aspect = 1/proj[1][1] 与 proj[1][1]/proj[0][0]。
	//
	// **前两版的教训**（→ git:调试历史 5a-5/5a-6）：Eberly 增量法与 extractFrustum
	// 平面符号约定混用 → 球装不下视锥；改 8 角世界 AABB 法修好正确性但引入姿态依赖
	// （AABB 随 yaw 变，实测还比精确球大 16%）。闭式解既不碰符号约定也不碰姿态。
	// **精度（2026-09-30 批 12.1 单测抓出，见 tests/test_shadow_geometry
	// 「frustumBoundingSphere 覆盖性」）**：本 2 参版**从矩阵反解** near/far，在大
	// near/far 比下不可靠。`far = B/(1+A)` 里 `1+A` 是两个 ~1 的数相减，而**相消
	// 发生在 glm::perspective 把 A 存进 float32 矩阵的那一刻**：A ≈ −1 − 2n/f，
	// float32 在 1.0 附近的间隔 1.19e-7 ⟹ 1+A 的相对误差 ≈ 1.19e-7·f/(2n)，被比值
	// 线性放大。实测 near/far=8e4 时反解 far 偏小 0.4%，超过下面 ×1.001 的保守余量
	// ⟹ 球装不下真视锥（欠覆盖 0.49%）。
	//
	// 下面把反解放 double **修不了**它（信息在更上游就没了），只把"矩阵自身舍入
	// 之后"的残余挪到 double。**真解是别反解**——见 4 参重载：调用方本来就有真值。
	// 保留本 2 参版是因为它语义自洽（只吃矩阵），但**精度契约按 4 参版定**。
	const double A = proj[2][2];
	const double B = proj[3][2];
	// 有效透视（RH_ZO，f > n > 0）：w 行 = (0,0,−1,0)、A = f/(n−f) ∈ (−∞,−1)、B = A·n < 0。
	// **踩过的坑**（5a-7 首版）：把 `A < −1` 当退化条件写——恰好把所有正常透视判成退化，
	// 半径恒 0 → 全体积单位阵 → 小物件阴影全灭（恒等阵伪影还姿态无关，把对拍指标全骗过）。
	// 正确退化 = 正交（w 行非 −1）或反推 near/far 不成序（含 A=−1 除零 → far=∞ 被序判挡下）。
	if (proj[2][3] != -1.0f || B >= 0.0 || A >= 0.0)
		return Bounds{glm::dvec3{0.0}, 0.0f};
	const double nearPlane = B / A;
	const double farPlane = B / (1.0 + A);
	if (!(farPlane > nearPlane) || !(nearPlane > 0.0))
		return Bounds{glm::dvec3{0.0}, 0.0f};
	return frustumBoundingSphere(view, proj, static_cast<float>(nearPlane),
		static_cast<float>(farPlane));
}

/**
 * 由**显式** near/far 求视锥精确外接球（**首选入口**，2026-09-30 批 12.1 新增）。
 *
 * ## 为什么要有这个重载
 *
 * 见 2 参版的精度说明：矩阵反解 far 的误差被 near/far 比线性放大（float32 RH_ZO
 * 透视矩阵在比值 ≳1e3 时就编不准 far，≳1e4 时误差超过保守余量）。而**调用方本来
 * 就有真值**——级联切片用 `projWithDepthRange(proj, nearC, farC)` 造子矩阵，
 * `nearC/farC` 就在同一行代码里（render_list_impl 的级联循环）。
 *
 * 这与 `projWithDepthRange` 的既有理由一字不差（"直接拿字段不会漂；反推需要一组
 * 奇性算术，且不带来任何额外精度"）——本项目早就在那条路上走了，唯独
 * `frustumBoundingSphere` 还在反解。
 *
 * @param view 相机 view（球心视空间 → 世界用其逆）
 * @param proj 投影矩阵（**只取 fov/aspect 两行 + 透视性判定**，不用于反解 near/far）
 * @param nearPlane 近平面距离（真值）
 * @param farPlane 远平面距离（真值）
 * @return {center, radius}；非透视 proj 或 near/far 不成序返回半径 0
 */
export inline Bounds frustumBoundingSphere(const glm::mat4& view, const glm::mat4& proj,
	float nearPlane, float farPlane) {
	// 透视性判定仍看矩阵的 w 行（proj 的固有性质，与 near/far 反解无关）
	if (proj[2][3] != -1.0f)
		return Bounds{glm::dvec3{0.0}, 0.0f};
	if (!(farPlane > nearPlane) || !(nearPlane > 0.0f))
		return Bounds{glm::dvec3{0.0}, 0.0f};
	const double n = nearPlane, f = farPlane;
	const double tanHalf = 1.0 / static_cast<double>(proj[1][1]);
	const double aspect = static_cast<double>(proj[1][1]) / static_cast<double>(proj[0][0]);
	const double cornerScale = tanHalf * std::sqrt(aspect * aspect + 1.0);  // 角点离轴距/深度
	const double rn = n * cornerScale;
	const double rf = f * cornerScale;
	const double zc = (f * f - n * n + rf * rf - rn * rn) / (2.0 * (f - n));
	// ×1.001 余量：留给 float32 下"8 角距 = r"的舍入竞争（探针 ~1e-5 量级）；
	// 阴影侧的保守方向是宁大勿小（大 = 多收投影体，小 = 漏画）。
	// near/far 已是真值，这个余量不必再承担"盖反解相消误差"的职责。
	const float radius = static_cast<float>(std::sqrt((f - zc) * (f - zc) + rf * rf) * 1.001);
	const glm::vec4 center = glm::inverse(view) * glm::vec4(0.0f, 0.0f, static_cast<float>(-zc), 1.0f);
	// 切片球住在渲染相对空间（view 的平移列已减过渲染原点，量级小），且 view/proj 本身是
	// float 契约：这里仍按旧 float 式算、再无损失升 double（不改阴影视图的历史数值）；
	// 绝对层大坐标包围球的 double 化在 registerScene / unionBoundsSphere（债-219 刀D）。
	return Bounds{glm::dvec3(glm::vec3{center} / center.w), radius};
}

/**
 * 阴影级联切分用的距离量化（向上取整到 **2 的幂**）。
 *
 * 为什么要量化：自适应 near/far 随相机连续变（`projectionSystem` 按相机到场景球心的距离
 * 推导），而级联盒半径是它的**闭式函数** ⟹ 相机一动，整套纹素格就跟着缩放 = 整张阴影图
 * 重新量化到一套新格点。
 *
 * 为什么从 1/8 格改成 2 的幂（2026-10-19 债-139 实测换的）。跳变的可见代价取决于**单次跨
 * 档的纹素变化比例**，而用户看到的是**每米行走累计跳多少**。1/8 格在 far≈1.7 处每档只差
 * 7%，看着温和，代价是远界每走 **0.136m** 就跨一档。实测（同机位把量化远界钉到相邻档：
 * 相机逐位不动 ⟹ 零视差、逐位精确对应，是本债唯一没有测量地板的仪器）：
 *   每跨一档固定付出 **0.32–0.40% 像素阴影状态翻转**、**1.0–1.3% 像素亮度变化 >0.02 线性域**，
 *   且**与跨多大无关**（1.625→1.750 与 2.500→3.000 同量级）⟹ 是格点重新量化，不是精度累积。
 * ⟹ 细格 = 高频小跳 = 用户报的"飞相机时影子一跳一跳"。2 的幂把**相邻跨档点的平均间距**从
 * 0.136m 拉到 1.9m（本机位实测 d(far)/d(相机位移) = 0.0513/0.056 = 0.916/m，旧格距 0.125，
 * 新格距 = far 自身），单次幅度换成 2 倍纹素，按"每米行走累计跳多少"算净跳动降约 14 倍。
 * ⚠ 但**别把它读成"从此每 1.9m 才跳一次"**：1.9m 是跨档点之间的平均间距，而本机位
 * far=1.7135 落在 [1,2) 档的**上沿**，往外走 0.31m、往里走 0.78m 就会跨档（旧格距下分别是
 * 0.04m 与 0.09m）。改善倍数随相位在 2.3×–8× 之间，14× 是均值口径。
 * 另白赚两条：① 纹素尺寸随之成为 2 的幂 ⟹ **相邻档的纹素格互相嵌套**（粗格线必落在细格线
 * 上），跨档时影边最多挪半个粗纹素，而不是像 1/8 格那样两套互不相关的格点随机错位；
 * ② 量化因此**幂等**（`q(q(d)) == q(d)`，恰为 2 的幂时取自身而非翻倍）。
 *
 * 方向仍是**向上取整**（宁大勿小 = 覆盖性不破）。CPU 建切片与 shader 选级阈值必须同用
 * 量化值（`render_list_impl` 两处同源调用），否则选级与内容错位。
 */
export inline float quantizeShadowDistance(float d) {
	if (!(d > 0.0f) || !std::isfinite(d))
		return d;  // 0 / 负 / 非有限原样返回（旧实现对这三类同样不产生可用格点）
	int exponent = 0;
	const float mantissa = std::frexp(d, &exponent);  // d = mantissa·2^exponent，mantissa ∈ [0.5,1)
	// mantissa == 0.5 ⟺ d 恰为 2 的幂（d = 2^(exponent-1)）⟹ 取它自身，
	// 否则（d ∈ (2^(e-1), 2^e)）取上界 2^exponent。
	return std::ldexp(1.0f, mantissa == 0.5f ? exponent - 1 : exponent);
}

/**
 * 当前**生效**的级联数（与 scene data 区容量 kSceneShadowCascadeCount = 4 **分离**）。
 *
 * 为何分离：区容量是一次性预留（避免加级联时再动尾部基址），而本值是“本帧确实画出与采样
 * 哪些级”。切换 = 改这一行（图装饰插 N 个 pass + CPU 逐级剔除 + 采样端选级）。
 *
 * ## 实测定案（非计划；2026-09-29 5a-5 修复后重测）
 * 本机 GPU 侧余量约 **3.1 ms/帧**（Phase 9 判定）。bistro 阴影各级开销（GPU 时间戳，1280×720）：
 *
 * | 生效级数 | 各级 GPU 时间 | 合计 | 占 3.1 ms 余量 |
 * |---|---|---|---|
 * | 1 | 2.21 | **2.21 ms** | 71% |
 * | 2 | 2.11 + 1.91 | **4.02 ms** | 130%（超预算） |
 * | **4** | 1.10 + 2.17 + 1.91 + 1.91 | **7.10 ms** | **229%** |
 *
 * 逐级剔除：级 0 收益明显（近切片球小 → 1.10 ms），级 1-3 各 ≈ 单级全量——默认机位是**俯视
 * 微缩街景**，整个模型在视线方向上基本同一个深度带，远切片包围球又大 → 大多数对象落在每一级里。
 *
 * **定 4 级 = 画质优先的显式取舍**（2026-09-29 用户拍板：1 级 2048² 单块下投影分辨率不够，
 * 4 级近块 texel 尺寸减半）。代价 = gpu.frame 5.05 → 10.05 ms（帧率仍高于 vsync，实测无掉帧
 * 感知则接受）。换回 1 级 = 改这一行；机制（图集 + 逐级剔除 + 采样端选级）全部常驻。
 *
 * 为什么定义在本模块（阶段 2a 从 scene_data.cppm 迁来）：render_graph 侧（builtin/rtslot/
 * assembly_base 等）要消费本常量，而 render_graph 不得反向依赖 scene_runtime 的 scene_data；
 * 迁到 scene_context（共享场景契约）后 render_graph 侧改为依赖 scene_context。已知债务：
 * render_graph 侧依赖 scene_context 会在阶段 4c 图编译器边界清理中继续收敛。
 */
export inline constexpr uint32_t kActiveShadowCascades = 4;

/** 阴影 pass 名（图内通用名，不带分块号）。 */
export inline std::string_view shadowPassName() { return "shadow"; }

/** 阴影 pass 的 drawSource（FrameDrawList 段名；与 pass 名同一编号口径）。
 *  分块号进字符串而不是固定 4 个名字面量：执行器的拓扑校验与 segmentSpan 都走
 *  同一条“前缀匹配”路径，kActiveShadowCascades 从 1 改 4 时无需动任何词表。
 *  级 0 = shadow（与 `shadowPassName()` 同名，无后缀），级 ≥1 = shadow<cascade>；
 *  pass 名（`render_graph_builtin.cppm`）与本函数共用这一条口径——不再出现
 *  pass 叫 `shadow` 而段叫 `shadow0` 的两套编号（债-16 ⑤）。
 * @param cascade 分块号
 * @return 段名（小字符串，调用点在图编译/录制期即消耗）
 */
export inline std::string shadowDrawSource(uint32_t cascade) {
	if (cascade == 0)
		return std::string{shadowPassName()};
	return std::string{shadowPassName()} + std::to_string(cascade);
}

/**
 * Phase 11 批 11.2：**实用切分**与阴影矩阵构造。
 *
 * ## 切分方案：**practical split**（对数分布与等伽分布的 50/50 混合）
 * 两种纯空间分布都不可用：等伽分布让近处切片极薄（texel 粗得看不出阴影），
 * 对数分布让远处切片过薄（远景几个像素里没有一级级联）。mix = 0.5 是常见甜点。
 *
 * ## 为何不从 proj 矩阵反推 near/far 而是直接拿 ViewProjection::nearPlane/farPlane
 * 二者等价（它们就是 projectionSystem 实际生效的值），但 proj 矩阵反推需要一组奇性算术，
 * 而它不带来任何额外精度（直接拿字段不会漂）。字段由 projectionSystem 写入 = 与 proj 同源，不会漂。
 *
 * @param near 当前近截面
 * @param far 当前远截面
 * @param cascade 级号（0..count-1）
 * @param count 总级数
 * @return 该级的远截止平方距离
 */
export inline float cascadeSplitDistance(float near, float far, uint32_t cascade, uint32_t count) {
	if (cascade + 1u >= count)
		return far;
	const float fN = cascade / static_cast<float>(count);
	const float fN1 = (cascade + 1u) / static_cast<float>(count);
	const float logSplit = near * std::pow(far / near, fN);
	const float uniSplit = near + (far - near) * fN1;
	return logSplit * (1.0f - 0.5f) + uniSplit * 0.5f;
}

/**
 * 诊断仪器（**不是画质旋钮**）：把全场景钉死到第 `force` 级级联时该写进 scene data 的 splits。
 *
 * ## 为什么改四个数就等于改了选级
 *
 * 采样端选级是**三段无条件顺序覆盖**（`kdx/shaders/shadow.slang` 的
 * `if (depth > splits.x) cascade = 1u;` 那三行），不是二分也不是查表。于是
 * ```text
 * splits[i] = (i < force) ? 0.0f : 1e9f      // i = 0..3
 * ```
 * 就把每个片元都推到第 force 级：低于目标级的分界恒判"已越过"（一路推上去），本级及以远的
 * 分界恒判"未越过"（推不过去）。**shader 一个字不用动**——选级逻辑原样，动的只是它读到的数。
 * 用途 = 分别渲染"只用级 c"与"只用级 c+1"两张图做差分，量相邻两级对阴影的分歧（债-139：
 * 任何屏幕空间统计量都会被无关的真影边淹掉，只有"同一套级联几何、只换采样源"的差分无偏）。
 * 钉级之后的画面本身是**错的**（全场景用一级覆盖），出厂 -1 = 关。
 *
 * ## 为什么 0.0f 这一侧安全
 *
 * `depth = dot(worldPos - eyePos, forward)` 是**视空间深度**，可见片元恒 > 0（近截面之前已被
 * 裁剪掉），所以 `depth > 0.0f` 恒真 = "已越过该分界"，与片元实际在哪无关。
 *
 * 🔴 **但"未生效的槽不得留 0"那条红线没有被违反**——两者判的不是同一件事：那条红线防的是
 * 留 0 把片元推到**一级从未被写过的级联**（零矩阵 → clip.w = 0 → 0/0 = NaN → 阴影因子恒 0，
 * 实测整个广场全黑）。本编码推到的第 force 级由射程闸门 `force < count` 保证是**本帧真实
 * 渲染的级**，它的 viewProj 与 texel 在 fillShadowData 的循环里照常填写。完整因果链不在这里
 * 重抄 → @see render_list_impl.cppm `fillShadowData` 里"未生效的槽也必须写 kNoFar，不能留 0"。
 *
 * @param splits CPU 侧算出的**真实** splits（门关时原样返回，故按值收；级联几何不受本函数影响）
 * @param count 本帧生效级数（= kActiveShadowCascades），force 的射程上界
 * @param force 强制级号；< 0 = 关（诊断键出厂值），>= count = 越界，两者**逐位原样返回**
 * @return 覆写后的四个分量；门关 = 与入参逐位相同（写进 scene data 的字节不变）
 */
export inline glm::vec4 forceShadowCascadeSplits(glm::vec4 splits, uint32_t count, int force) {
	if (force < 0 || static_cast<uint32_t>(force) >= count)
		return splits;
	constexpr float kNoFar = 1e9f;  // = fillShadowData 的末级哨兵（那边是函数内局部量，不引它）
	const uint32_t k = static_cast<uint32_t>(force);
	// 循环上界取 splits **自身的槽位数**而不是 count：vec4 只有 4 槽，而 count 是运行期实参
	// ——写满 4 槽在任何 count 下都不越界（count > 4 时多出来的 force 射程本来也被闸门挡掉）。
	for (uint32_t i = 0; i < static_cast<uint32_t>(glm::vec4::length()); ++i)
		splits[i] = i < k ? 0.0f : kNoFar;
	return splits;
}

/**
 * Phase 11 批 11.2：把 proj 的近远平面换成另一对（供级联子视锥用）。
 *
 * GLM 零到一深度的透视 proj 深度映射为 `ndc = -A + B/t`（t = 视空间深度），
 * 其中 `A = proj[2][2] = f/(n-f)`、`B = proj[3][2] = -f·n/(f-n) = A·n`。只要把这两个系数换成
 * 新的 (n', f') 就得到与原视雾 **完全一致**的子视锥（x/y 分布不变，只换深度映射）。
 * 直接从矩阵反推需要额外的奇性分布，而这里直接重建两个系数——**且不会因为原矩阵其他部分的
 * 数值差异而静默算错**。
 *
 * @param proj 当前投影矩阵（仅读索引 2/3 的 z 行）
 * @param newNear 新近截面
 * @param newFar 新远截面
 * @return 新投影矩阵
 */
export inline glm::mat4 projWithDepthRange(const glm::mat4& proj, float newNear, float newFar) {
	glm::mat4 out = proj;
	const float A = newFar / (newNear - newFar);   // = f'/(n'-f')，与 GLM 透视同形
	out[2][2] = A;
	out[3][2] = A * newNear;                        // = A·n' = B'
	return out;
}

/** 一级阴影的**光空间体**：正交盒。XY 由该级切片球定（紧），Z 覆盖**全部投影体**。
 *
 * 为何必须把两者拆开（2026-09-29 修 bug 的要点）：盒的 XY 决定影子落在哪、贴多大，
 * 所以要贴着受光面收紧；而 Z 必须够深，装下所有**能照到这片受光面**的投影体。
 * 建筑比受光面高得多，只按视锥切片拟合的球（近距离机位下 r 仅 1.25）压根装不下它们
 * —— 那些图元会在剔除阶段被丢掉，于是没人往阴影图里画，整个广场一个投影都没有
 * （实测：阴影开关对拍只差 149 像素 / 0.016%，等于阴影没开）。
 * 另：光空间正交投影下影子沿光方向平移，**XY 不变**——所以盒的 XY 只需覆盖受光面，
 * 盒外投影体照不进盒内，无需为它们扩 XY。这是能把 XY 收紧的前提。
 */
export struct ShadowVolume {
	glm::mat4 viewProj;  // 阴影 mesh 与采样端共用（同一矩阵，否则深度比较无意义）
	glm::mat4 view;      // 仅剔除用：世界球心 → 光空间（XY 相对切片中心为 0）
	float xyRadius;      // 光空间 XY 半宽 = 切片球半径
	float eyeOffset;     // 眼点 = 切片中心 − 光向·eyeOffset
	float tMin, tMax;    // 沿光轴深度范围（相对切片中心，t = dot(P − 切片中心, 光向)）
};

/**
 * 建一级阴影的光空间正交盒。
 *
 * ## texel 吸附锚在哪个空间（相对坐标批 5 第 1 刀改的就是这句话的适用范围）
 * 把切片球心在固定光基（s = normalize(d×up)、u = s×d、d = 归一化光向——三轴只依赖太阳方向，
 * 与世界原点一样恒定）下的三坐标各 round 到 `2r/mapSize` 格点，再建盒。此前版本吸附的是
 * "中心在自己盒里的 NDC"——恒等于 (0,0)——等于没吸：盒跟着视锥球心走，**相机原地转视角**时球心
 * （= eye + forward·zc）绕 eye 划半径 zc 的弧，一次扫过几十个 texel → 纹素格整体
 * 在世界里滑 → 影子随视角游动（5a-8 只修掉了平移分量，旋转分量被这条恒等吸附掩盖）。
 * 三轴全吸（含光轴 z）：z 不吸则 eyeOffset/tMin/tMax 连滑 → 深度量化格漂 → 自阴影
 * 边缘同一步伐呼吸。吸附后体参数只经盒心依赖姿态，而盒心在格内恒定 → 完全恒定。
 *
 * 🔴 但 5a-8b 那句「**世界**锚定」只在门关态（原点恒 0）成立：它吸的是**相对**球心，
 * 盒心 = `Σ round(dot(c_rel,a)/g)·g·a`，渲染原点跨一格时 `dot(ΔO,a)` 不是 `g` 的整数倍
 * （出厂四级 `G/g` = 7.72/3.78/2.29/1.13，全非整数）⟹ 整张图集随原点**刚性平移最多半纹素**
 * （实测 0.4586 纹素 = 1.58 mm，跨格频率比债-139 已修的跨档高 490 倍）。门关态看不出这件事，
 * 因为那里 `c_rel == c_abs`——「世界锚定」当时**恰好**成立（AGENTS 哲学第 1 条点名的形态：
 * 一个看着像在消费单一来源的值，其实吃的是恰好重合的副本）。
 * 门开分支因此把每根轴的吸附值再减掉 `dot(origin, a)`，把盒心搬回「跟着几何走」：
 * ```
 * 图集坐标 = dot(p_rel,a) − ( round(dot(c_rel,a)/g)·g − dot(origin,a) )
 *          = dot(p_abs,a) − round(dot(c_rel,a)/g)·g        ← 原点被消掉
 * ```
 * ⚠ 消掉原点的是**减掉 `dot(origin,a)` 这一步**，但吸附的输入**也得换成绝对球心**
 * `c_abs = double(c_rel) + origin`（它由本函数的两个既有入参现算，**不是一条新数据通路**）。
 * 只做减法、吸附仍吃相对球心的写法跨格跳变**同样是 0**（跳变对它结构性失明：两种盒心只差
 * 整数个纹素），但它把盒心放到 `c_rel − O` —— 平移量 = |O| 而不是半纹素，超出盒半径就整批
 * 丢阴影。出厂工作点实测：少加 origin 那版 ⟹ 门关 vs 门开差 65285 像素 / 169 LSB。
 * 「整纹素平移无害」的前提是平移量 ≪ 盒半径，这条前提在 |O| 上不去的时候不成立。
 *
 * ## 🔴 门关（origin 逐位为 0）走**原式早退**，不是「加个 0」
 * 门开分支的吸附在 double 域做、盒心按 `Σ q_a·a` 重建，与上面那行 float 原式**数学恒等但
 * 逐位不同**（实测漂 2.36e−4 纹素；换盒心重建式躲不掉，根源是数值域）。⟹ **交付图的逐位
 * 不变靠的是这条早退分支，不是靠数学恒等**（先例 = coordinate_rebase::motionWithOriginShift；
 * 判据 = tests/test_shadow_texel_absolute.cppm「门关逐位不变（函数级）」那条）。
 *
 * @param light 主光（取 direction 定光空间基；只取方向，位置由 eyeOffset 定）
 * @param slice 该级子视锥的包围球（定 XY 半宽与受光面深度范围 [−r, r]；**相对**渲染原点）
 * @param casterMin 全部投影体世界 AABB 的最小角（定 Z 下界；与 slice 同空间 = 相对）
 * @param casterMax 全部投影体世界 AABB 的最大角（定 Z 上界；与 slice 同空间 = 相对）
 * @param mapSize 该级图块边长（texel 吸附格距 = 2r/mapSize）
 * @param origin **本消费者（渲染管线）自己携带的渲染原点**（绝对层，与 slice/caster 的相对
 *        空间配对；它是**参数不是全局单例** → docs/相对坐标地基_plan.md §2.1）。
 *        🔴 逐位为 0 = 门关 = 走上面那条原式早退；非零 = 门开 = 三轴各减 dot(origin,a)。
 *        传 0 与「不传」在门关**逐位相同**，但门开态漏传不会有任何东西红 —— 故无默认值。
 * @return 光空间体（slice.radius ≤ 0 时退化为零半径体 = 谁都进不来 = 无阴影）
 */
export inline ShadowVolume buildShadowVolume(const Light& light, const Bounds& slice,
	const glm::vec3& casterMin, const glm::vec3& casterMax, uint32_t mapSize,
	const glm::dvec3& origin) {
	const float r = slice.radius;
	if (r <= 0.0f)
		return ShadowVolume{glm::mat4{1.0f}, glm::mat4{1.0f}, 0.0f, 0.0f, 0.0f, 0.0f};
	// 债-219 刀D：绝对层 Bounds 生产（registerScene / unionBoundsSphere）已 double；但本函数
	// 吃的是 frustumBoundingSphere 产出的**渲染相对**切片球（量级小、阴影矩阵是 float 契约），
	// 且门关逐位判据钉在下面原式上，故仍按旧 float 路径算（centerF = 该 float 球心的精确回读）。
	// 若以后要把切片也 double，另开小刀并目检阴影视图。
	const glm::vec3 centerF = glm::vec3(slice.center);
	const glm::vec3 d = glm::normalize(light.direction);
	const glm::vec3 up = (d.y > 0.99f || d.y < -0.99f) ? glm::vec3{0.0f, 0.0f, 1.0f}
							   : glm::vec3{0.0f, 1.0f, 0.0f};
	// 世界锚定的光空间基（与 glm::lookAt(eye, eye+d, up) 的行向量基同序）：
	const glm::vec3 s = glm::normalize(glm::cross(d, up));
	const glm::vec3 u = glm::cross(s, d);
	const float texel = 2.0f * r / static_cast<float>(mapSize);
	glm::vec3 snappedCenter;
	// 门关判据取「三个分量逐位为 0」而不是 `== dvec3(0)`：语义就是「没有原点要减」，
	// 与 motionWithOriginShift 的早退同形（−0.0 走原式也逐位正确，原式本就不含原点）。
	if (origin.x == 0.0 && origin.y == 0.0 && origin.z == 0.0) {
		// 三轴 round 到格点，位移 ≤ 半 texel（±pad r·0.02 远大于它，覆盖性不破）。
		// 🔴 下面三行是**改动前的原式，逐字未动**（只把球心换成 `centerF` = 旧 float 球心的
		// 精确回读）：「门关逐位不变」这条判据钉的就是它，任何"顺手整理"都会让那条判据失去意义。
		snappedCenter = centerF + s * (std::round(glm::dot(centerF, s) / texel) * texel - glm::dot(centerF, s))
			+ u * (std::round(glm::dot(centerF, u) / texel) * texel - glm::dot(centerF, u))
			+ d * (std::round(glm::dot(centerF, d) / texel) * texel - glm::dot(centerF, d));
	} else {
		// 门开：三根光基轴**各**吸到格点、各减掉 dot(origin, a)（🔴 一根都不能漏——漏掉的那
		// 一轴图集坐标仍随原点滑；主 agent 独立验红用的「只漏 d 轴」这条弱化变异实测红 4 条）。
		// 🔴 吸附的输入必须是**绝对**球心 `c_abs = double(c_rel) + origin`，不是相对球心。
		// 少加这个 origin 的写法（`round(dot(c_rel,a)/g)·g − dot(O,a)`）**跨格跳变同样是 0**
		// ——跳变这个量对它是瞎的（两种写法的盒心都落在同一族格线上，只差整数个纹素），但它
		// 把盒心放到了 `c_rel − O`：出厂工作点 |O| ≈ 1.6 m 而级 0 的盒半宽只有 0.26 m ⟹
		// 盒整个离开场景，阴影直接消失（实测：那样写 ⟹ 门关 vs 门开差 65285 像素 / 169 LSB）。
		// 「整纹素平移无害」只在**平移量小于盒半径**时成立，而这里平移量 = |O|。
		// 吸附在 **double 域**做：格距 g 出厂四级为 5e-4…3.5e-3 m，而 |origin| 到 1e6 量级时
		// float32 的 ULP = 0.0625 m = 123 个纹素 ⟹ float 域连「吸到哪条格线」都表示不出
		// （落点硬界实测 double 0.483 / float 141.3 纹素 → tests/test_shadow_texel_absolute.cppm）。
		const glm::dvec3 axes[3] = {glm::dvec3{s}, glm::dvec3{u}, glm::dvec3{d}};
		const glm::dvec3 cAbs{glm::dvec3{centerF} + origin};
		const double g = static_cast<double>(texel);
		glm::dvec3 center{0.0, 0.0, 0.0};
		for (const glm::dvec3& a : axes)
			center += a * (std::round(glm::dot(cAbs, a) / g) * g - glm::dot(origin, a));
		snappedCenter = glm::vec3{center};  // 落 float 才进得了 glm::lookAt（ShadowVolume 是 float）
	}
	// 沿光轴取并：受光面占 [−r, r]（切片球），投影体占其 AABB 在光轴上的投影。
	// pad 一点余量，避免投影体正好压在近/远平面上被裁掉。
	// **踩过的坑**（5a-8b）：把"世界 AABB 最小角"当光轴最远点——`dot(casterMin, d)` 取到
	// 最小值要求 d 分量全正；太阳 d.y<0 时真正的极值角是 (x 按符号取 min/max, **y 取
	// max**, z 按符号取 min/max)（support function）。用错角的后果：tMin 恒被 −r 支配
	// （实测 eyeOffset 恒 = r·1.02），比切片球顶高的建筑整批被近平面裁掉不画 → 它罩到的
	// 那块地面"有没有影子"取决于受光片元落在哪一级（各级 −r 不同），旋转视角换级 →
	// 影子忽明忽暗（= 用户报的"游动"）。
	const float pad = r * 0.02f;
	const glm::vec3 casterFar(d.x >= 0.0f ? casterMin.x : casterMax.x,
		d.y >= 0.0f ? casterMin.y : casterMax.y,
		d.z >= 0.0f ? casterMin.z : casterMax.z);
	const glm::vec3 casterNear(d.x >= 0.0f ? casterMax.x : casterMin.x,
		d.y >= 0.0f ? casterMax.y : casterMin.y,
		d.z >= 0.0f ? casterMax.z : casterMin.z);
	const float tMin = std::min(-r, glm::dot(casterFar - snappedCenter, d)) - pad;
	const float tMax = std::max(r, glm::dot(casterNear - snappedCenter, d)) + pad;
	const float eyeOffset = -tMin;
	const glm::mat4 view = glm::lookAt(snappedCenter - d * eyeOffset, snappedCenter, up);
	const glm::mat4 proj = glm::ortho(-r, r, -r, r, 0.0f, tMax - tMin);
	return ShadowVolume{proj * view, view, r, eyeOffset, tMin, tMax};
}

/**
 * 投影体是否影响该级光空间体（逐级剔除）。判据 = 图元世界球投到光空间后与盒相交。
 * @param v 该级光空间体
 * @param worldCenter 图元世界球心
 * @param worldRadius 图元世界球半径
 * @return true = 该图元要画进这一级的阴影图
 */
export inline bool casterInShadowVolume(const ShadowVolume& v, const glm::vec3& worldCenter,
	float worldRadius) {
	const glm::vec3 ls = glm::vec3(v.view * glm::vec4(worldCenter, 1.0f));
	// XY：球在垂直于光向的平面上的投影仍是同半径圆盘，故直接用 ±worldRadius
	if (std::abs(ls.x) > v.xyRadius + worldRadius || std::abs(ls.y) > v.xyRadius + worldRadius)
		return false;
	// Z：view 把切片中心放在眼点前方 eyeOffset 处（view.z = −eyeOffset），故 t = −ls.z − eyeOffset
	const float t = -ls.z - v.eyeOffset;
	return t + worldRadius > v.tMin && t - worldRadius < v.tMax;
}

/**
 * 环境贴图参数（registry context，Phase 5.5；main 启动期从 configs/scene.lua
 * environment 段 + env cubemap 上传结果 emplace，仿 Light）。renderListSystem 每帧
 * 写进 scene data 头 @48（SceneFrameData.envParams），pbr.slang readEnvParams 消费。
 * mipRange = cubemap mipLevels−1（上传期才知道，故 main 在 loadEnvCubeMapFiles 后填）；
 * 默认全 0 = 无环境（env 镜面/漫反射项黑、天穹关；deferred 的天穹总闸 = intensity，
 * git:docs/archive/图变体收敛_plan.md §6.2）。
 */
export struct SceneEnv {
	float intensity = 0.0f;
	float mipRange = 0.0f;
	// Phase 8 收尾：tonemap 曝光（scene.lua 顶层 exposure；搭本 ctx 同路上传
	// scene data @56，tonemap.frag 消费——与 env 开关无关，任何变体的图都有 tonemap pass）
	float exposure = 1.0f;
	// Phase 11 批 11.4：AO 施加强度（scene.lua ao.strength；搭本 ctx 同路上传
	// scene data @60，light/transparent 的 lerp(1, ao, strength) 消费；0 = 逐位旁路）。
	// AO 是单生产者槽（`ao_producer` 选 ray/gtao，乘 GI 间接漫反射）；旧 `ao.mode` 双通道选路已删。
	float aoStrength = 0.0f;
	// 🔴 **debug-only**（configs/runtime.lua `rtgi.direct_gt`，**默认 false** = 出厂 bake 逐位不变）：
	// true ⟹ light.frag 的 GI 项改采 `/gt-direct` 的屏幕空间逐像素直接辐照度（binding 47），
	// 不再采 SH9 探针网格。scene data 侧 = `rtgiAoParams.y`（`readRtgiDirectGt`），同区同帧写入。
	// 语义与"为什么不静默回落" → runtime_config.cppm `rtgiDirectGt` 声明处。
	bool directGt = false;
	// 债-175 量具：环境 radiance SH9 的三带增益（scene.lua `environment.sh_band_gain`）。
	// 🔴 **住 ctx 而不是住 Environment 服务**，是为了让它**可热重载**：装载期作用 = 扫一档
	// 要重开一次进程（12.8s），住 ctx + 在每帧拷贝处作用 = 改配置下一帧生效（0.29s/档）。
	// 唯一作用点 = render_list_impl 拷 `sceneData.irradianceSH` 那一句（射程判据 =
	// tests/test_env_sh_band_gain.cppm 的「接线唯一」源树对账）。默认恒等 = 出厂逐位不变。
	ShBandGain shBandGain;
	// ── 批 12.6 TAA 运行参数（configs/scene.lua `taa` 段，同 aoStrength 的搭车路）──
	// enabled 决定**图形态**（`aa.taa` 落不落图，启动期读一次）+ 每帧是否抖动；
	// feedback/jitterScale/motionCompensation 每帧进 scene data @723584，imgui 可调。
	bool taaEnabled = false;
	float taaFeedback = 0.01f;   ///< 本帧权重（0.01 ⇒ 等效累积窗 ≈100 帧，扫档依据 → scene_config.cppm 同名字段）
	float taaJitterScale = 1.0f;  ///< 抖动幅度倍率（1 = ±0.5px）
	/// dev-only GT 参考采样（scene.lua `taa.jitter_only_period`，0 = 关 = 逐位今天）：
	/// >0 且 TAA/FSR 都不提供抖动时，投影按 Halton(2,3) 注入 ±0.5px 亚像素抖动（周期 = 本值）。
	uint32_t taaJitterOnlyPeriod = 0;
	bool taaMotionCompensation = true;  ///< 是否用 prevSpin 补偿全场景旋转
	// 批 13.5 基空间累积（`taa.base_space`，语义于批 13.5 改义 → scene_config.cppm 同名字段
	// 注释）：true ⟹ 每帧把「本帧内容位移 c_t」写进 scene data @723584.zw、把「上一帧内容
	// 位移 c_{t−1}」写进 @723600，由 **taa.frag** 消费（输入侧 un-jitter + 历史对齐）。
	// 唯一消费者 = taa.frag（批 13.2 时代是 tonemap）；tonemap 与 taa_commit 不认识它。
	// false = 两区恒 0 = 逐位回到改前 `base_space = false` 形态（A/B 对照点）。
	// ⚠ 默认值与 SceneConfig 的**生效默认**对齐（true）。曾写 false 而 main 总从 config 覆盖
	//   ⟹ 直接构造 SceneEnv 的测试拿到 false、生产拿到 true = 谎言行（2026-10-04 清点发现）。
	bool taaBaseSpace = true;
	// 批 13.6 AO 施加点标志（scene data @723600.z）：true ⟹ AO 已由 **taa pass** 施加，
	// tonemap 跳过（否则双施）；false ⟹ taa pass 不在图里，tonemap 是唯一施加点。
	// ⚠ 取值 = **实际图形态**（`aa.taa` plan 是否落图，main 启动期回填），**不是**上面的
	//   `taaEnabled` 配置键：自定义 blit 上屏图配置开了 TAA 也会装饰失败，拿配置派生 = AO
	//   一次都不施加。也**不得**做成 imgui 滑杆（图形态启动期定死，运行期改会让标志与
	//   图脱钩 = 双施或零施）。
	bool aoAppliedPreTemporal = false;
	/**
	 * 批 14.5 第四批：**亚像素抖动**是否由 FSR 档要求（`runtime.fsr_jitter` 且 FSR 接起来了）。
	 *
	 * 与 `aoAppliedPreTemporal` 是**同一个病灶**：抖动此前也被硬编码成 TAA 专属
	 * （`env.taaEnabled` 一关，投影就不抖），而 FSR3-upscaler 是**抖动相机**时域升频器，
	 * 没有亚像素抖动的输入根本不在它的设计点上（§1.14 那条未结案假设的验证前提）。
	 * TAA 在图里时本字段**不参与决策**（走原路径，周期 16 / 幅度 taa_jitter_scale）
	 * ⟹ TAA 档逐位不变。
	 */
	bool fsrJitter = false;
	/// 抖动序列**周期**（= `taaJitterPixels` 的 period 实参），必须等于 vendor 内部自己算的
	/// 那个 `JitterSequenceLength()`，由 `fsrJitterPhaseCount(renderW, upscaleW)` 给出。
	/// 0 = 未设置，消费侧回落 kTaaJitterPeriod。字段名刻意不叫 phaseCount：与同名自由函数
	/// 并存时 `env.fsrJitterPhaseCount(...)` 这种表达式是纯阅读陷阱。
	uint32_t fsrJitterPeriod = 0;
	/// 阶段 1B dev-only 固定 FSR frameTimeDelta（ms；0 = 墙钟）。由 main:tuning_contexts 从
	/// `RuntimeConfig::fsrFixedFrameTimeMs` 写入；消费 = `wireFsrTunables` 抄进活值载体 +
	/// `/readback` manifest 回显实际采集值（`debug_rpc_readback` 已 import 本模块，不必再拉
	/// `runtime_config` 的 import 闭包）。
	float fsrFixedFrameTimeMs = 0.0f;
	// FSR **申报侧**两枚（能力观测批 2：`/state` fsr 段的 gateOpen / temporalConfig）：
	// gateOpen = runtime.lua `aa == "fsr"` 门开没开；fsrTemporalConfig = `fsr.temporal`
	// 键原值。装配期由 assembleBackEnd 回填（与 fsrJitter 同批同时机）。**生效侧**
	// （usable / temporalEffective / context 实收尺寸）不住这里——那是 Renderer 的
	// 现状，两处各记各的，「申报了没生效」才有得查。
	bool fsrGateOpen = false;
	bool fsrTemporalConfig = false;
	// 重投影消融门（`taa.reprojection`，默认 true = 逐位今天）：false ⟹ taaSystem 把
	// 「上一帧矩阵」载荷换成本帧抖动后矩阵 + 位移清零 + motion 单位阵 ⟹ shader 的
	// prevUvBase ≡ baseUv（历史按同基位置采样）。判据消费方 = imgqa temporal-motion M3。
	bool taaReprojection = true;
	// 历史拒收诊断门（`taa.diag_reject`，默认关）：true ⟹ scene data @723600.w = 1，
	// taa.frag 把拒收码写进 taa_out.a（RGB 不动）。回读 = /shot attachment=taa_out。
	bool taaDiagReject = false;
	// 输入侧 un-jitter 的**重建核选择**（`taa.input_kernel`，批 13.8，默认 0 = 逐位今天）：
	// 0 = 双线性 / 1 = Catmull-Rom 4×4 / 2 = Lanczos3 6×6。scene data @723616.x，
	// 唯一消费者 = taa.frag `sampleInputColor`。判据消费方 = imgqa `--kernel`（temporal-flicker
	// / aa-coverage / temporal-feedback）。⚠ 非整数值按 `k<0.5` / `k<1.5` 落桶（不报错）。
	float taaInputKernel = 0.0f;
	// ── **历史裁剪消融门**（scene.lua `taa.clip_mode` / `taa.clip_soft`，批 13.11，默认 0 = 逐位今天）──
	// clip_mode：0 现行（box5 + 硬裁剪）/ 1 关盒 / 2 绕 centroid 扩 1.5× / 3 box9 / 4 软裁剪。
	// clip_soft（仅 mode=4）= **无量纲**时间常数：历史每帧最多走完「到盒边界距离」的 λ 分之一。
	//   ⚠ 选值安全线：鬼影衰减 ≈ 1/λ 帧 vs 累积窗 ≈ 1/α 帧——**λ < α 时盒不再是鬼影刹车**。
	// 为什么存在（根因：clip 在 blend 之前 ⟹ 一次裁剪 = 一次历史重置 ⟹ 相位依赖方差 100% 注入）
	// → `git:调试历史` 2026-10-06；档位全量语义 → `scene_data.cppm` TaaParamsBlock::clipControl。
	float taaClipMode = 0.0f;
	float taaClipSoft = 1.0f;
	// Phase 5.5 批次 4 天空盒（skybox / skyboxPipeline 两字段）已随 forward 绘制机制删除
	// （2026-10-18 图变体收敛刀②.2，git:docs/archive/图变体收敛_plan.md §6.2：deferred 的天穹对应物
	//  = env.intensity 总闸）。
};

/**
 * 骨骼动画播放态（registry context，main 启动期从 configs/runtime.lua `animation` 块
 * emplace；`enabled` 默认 false = 门关）。B2 起门开真正采样 clip：
 *   - `frameDriven=false`（默认）：`time += dt * speed`（墙钟累积，交互档）。
 *   - `frameDriven=true`：`time = stepIndex * frameSeconds`（T1b-1 起不再自增，
 *     直接吃 `FrameTime::stepIndex`）——姿态是**步号的纯函数**，跨进程同一步号同一姿态
 *     （时域截图判据的前提；同款先例 = SceneSpin 的 frameDrivenSpinAngle / camera.frame_yaw，
 *     理由全文 → tools/imgqa/temporal.cpp）。deterministic 档 1 步/帧，与旧帧号序列逐位相同。
 * 每个蒙皮实例按 clipName（空 = 第一个 clip）在 bundle.animations 里找片段，找不到 = 启动抛；
 * 采样错 = logger->error + 该实例退回 rest，不崩。
 *
 * 门关路径构造性不变：animationSystem 清空调色板 span、ObjectSkin.jointCount 保持 0，
 * skinning.slang 第一行早退，画面与 B1b 之前逐位相同。缺该 ctx 一律按关处理
 *（防御：部分单测 / 嵌入调用只装了 SceneSpin 没装本 ctx）。
 */
export struct SceneAnimation {
	bool enabled = false;
	std::string clipName;             ///< 空 = bundle.animations.front()（Fox = Survey）
	float speed = 1.0f;               ///< dt 累积路径的时间倍率（frameDriven 时不消费）
	bool frameDriven = false;         ///< true = 帧号纯函数时间（截图可复现）
	float frameSeconds = 1.0f / 60.0f;///< 帧驱动路径每帧的秒数
	float time = 0.0f;                ///< 当前时间（秒）；由 animationSystem 从步号推进
	/** 帧驱动时间 = stepIndex × frameSeconds；T1b-1 起不再自增，只读 FrameTime::stepIndex。 */
	uint64_t stepIndex = 0;
	/** D 批：velocity.object_motion 门。开 = animationSystem 在清空前把本帧调色板/偏移换到 prev
	 *  并快照对象矩阵；关 = 一行不碰（零分配）。与执行器侧 Renderer::velocityHistory 裸指针由
	 *  装配层**相邻两行**从同一个 RuntimeConfig 位写（同 RtgiTlasSnapshot::refitActive 惯例）。 */
	bool velocityObjectMotion = false;
};

/**
 * **逐实例**动画播放态（ECS 组件；村庄试玩 P3-play 起，`animationSystem` 在实体循环里读它）。
 *
 * ## 契约：这是**覆盖**，不是替代
 * 组件**缺席** = 该实例走全局 `SceneAnimation`（`animationSystem` 的既有路径，一条算式都不换）
 * ⟹ 门关（`enabled=false`）与所有旧场景逐位不变——旧场景根本没有这枚组件，实体视图因此
 * 一次 `try_get` 都不命中。
 *
 * ## 为什么时间字段是 `startStep` 而不是"每帧自己累加"
 * `frameDriven=true`（截图档）时本实例的时间 = `(stepIndex - startStep) × frameSeconds × speed`
 * = **步号的纯函数**，与全局那份同一个口径（跨进程同一号同一姿态 = 截图可复现的前提；同款理由
 * → `SceneSpin::frameAngle` 与 tools/imgqa/temporal.cpp 头注释）。自己每帧 `+=` 会把墙钟抖动
 * 吸进实例时间，`--start-frame` 的锚当场失效。换 clip 时由写入方把 `startStep` 置成本帧步号，
 * 于是"这段从哪一步开始播"是显式事实，不是隐式零点。
 *
 * ## `loop=false` 是给一次性片段用的（宝箱开/关盖）
 * 采样时间夹到 `duration`（**保留末帧**）而不是回卷到 0；循环片段（idle/walk）照旧 `loop=true`。
 * 判据 = tests/test_animation_state.cppm（末帧夹取 / 循环 / startStep 纯函数时间三条各配变异）。
 */
export struct AnimationState {
	std::string clipName;   ///< 空 = 该 bundle 的第一个 clip（与 SceneAnimation::clipName 同口径）
	uint64_t startStep = 0; ///< 本 clip 的起始步号（帧驱动路径的零点；换 clip 时由写入方重置）
	float time = 0.0f;      ///< dt 累积路径的自持时间（秒）；frameDriven 时不消费
	float speed = 1.0f;     ///< 时间倍率（两条路径都消费）
	bool loop = true;       ///< true = wrapTime 循环；false = 夹到 duration 保留末帧
	bool finished = false;  ///< 一次性片段已播完（animationSystem 置位，写入方读它做后续）
};

/**
 * 场景整体时间旋转（registry context，main 启动期 emplace；animationSystem 每帧更新
 * angle/matrix）：speed=0 = 静止（configs/scene.lua 的 spin 开关）。
 * 现状承载"全场景同一旋转"（MVP = proj·view·matrix·world）；per-entity 旋转需求出现时
 * 改为写 Transform 组件，结构同构无需二次重构（ecs_compliance_review E4.1）。
 *
 * 帧驱动门（`spin_frame_angle`，默认 0 = 关，诊断激励专用；判据本体 =
 * frameDrivenSpinAngle 纯函数）：门开时 angle 是**步号的纯函数**、与帧时长无关
 * ⟹ 角度序列跨运行可复现。dt 累积（speed·dt）每帧角度随帧时长漂，跨进程 A/B
 * （时域判据的参考图与候选图在两个引擎进程里渲染同一机位序列）无从对齐——
 * 理由全文写死在 tools/imgqa/temporal.cpp 头注释，本门就是它当年登记的
 * 「要做微动激励得先加按帧索引驱动的运动」那条新引擎面。
 */
export struct SceneSpin {
	glm::vec3 axis{0.5f, 1.0f, 0.0f};
	float speed = 1.0f;   // rad/s（dt 累积路径；门关态唯一路径）
	float angle = 0.0f;   // 累积角（animationSystem: angle += dt * speed）
	glm::mat4 matrix{1.0f};  // = rotate(axis, angle)，animationSystem 每帧更新
	// ── 帧驱动 spin（门 `spin_frame_angle`，默认 0 = 关；imgqa temporal-motion 诊断激励）──
	float frameAngle = 0.0f;  ///< rad/步；≠0 = 门开：angle = frameAngle·stepIndex（dt 累积停用）
	uint64_t stepIndex = 0;   ///< T1b-1：不再自增，只读 FrameTime::stepIndex（首步角 = frameAngle）
};

/**
 * 场景灯绕圈的步号钟（registry context，main 装配期 emplace；T1b-1 起不自增）。
 * 与 SceneSpin 同族：步号驱动、与墙钟无关。只有带 LightOrbit / LightStep 的灯消费它；
 * 本结构保留为「灯侧步号」的读取面，值由 animationSystem 每帧从 FrameTime 刷新。
 */
export struct SceneLightClock {
	uint64_t stepIndex = 0;  ///< 本帧步号（= FrameTime::stepIndex；首帧 = 1）
};

/**
 * 帧驱动 spin 角度（门 `spin_frame_angle` 的判据本体；提纯成自由函数的先例 =
 * taa_jitter.cppm——纯数学就该在 `just test` 里钉住）。
 *
 * angle = anglePerFrame · stepIndex——**无累积、无帧时长**：同一 stepIndex 在任何
 * 运行、任何机器上给出同一角度（跨进程 A/B 对齐的唯一前提）。float32 精度账：
 * stepIndex = 10⁴、anglePerFrame = 3.5e-3（0.2°/步）时角 ≈35 rad，ULP ≈4e-6 rad，
 * 对应像素位移 869px 焦距 × 4e-6 ≈ 0.003px——远低于任何可测信号，无需 double。
 * @param anglePerFrame 每步角增量（rad，可负 = 反向）
 * @param stepIndex 模拟步号（0 起；0 步角 = 0；T1b-1 起 u64）
 * @return 本步角（rad）
 */
export float frameDrivenSpinAngle(float anglePerFrame, uint64_t stepIndex) {
	return anglePerFrame * static_cast<float>(stepIndex);
}

/**
 * 每帧 view/proj（registry context，projectionSystem 由 Camera + SceneBounds + WindowExtent 推导）
 */
export struct ViewProjection {
	glm::mat4 view{1.0f};
	glm::mat4 proj{1.0f};
	// Phase 11 批 11.2：当前投影 near/far（**由 projectionSystem 写入**，不是配置原值）。
	// 为何需要：级联切分要按近远平分这个当前尺寸的远距区间，而 proj 矩阵里深度
	// 映射的系数反推出来需要知道它对应哪个 near/far（见 scene_context::projDepthRange）。
	// 自适应 near/far（按场景包围球与相机距离嵌）所以**不能直接拿 camera.nearPlane/farPlane**。
	float nearPlane = 0.05f;
	float farPlane = 1000.0f;
	// ── 批 12.6 TAA ──
	// `proj` = 本帧**实际渲染用**的投影（TAA 开时含亚像素抖动）。刻意抖在 proj 上：
	// 下游 objectMvps / skyInvViewProj(@64) / frustum 剔除 / picking / IZB 全部自动传染，
	// 与抖动后的深度缓冲天然自洽（AO/IZB 用 @64 重建世界坐标因此不需知道 jitter）。
	// `projUnjittered` = 未抖那份，供重投影把世界点投回**上一帧的像素中心**。
	// TAA 关：两者相同、jitterPx = 0（projectionSystem 根本不碰 proj ⇒ 逐位不变）。
	glm::mat4 projUnjittered{1.0f};
	glm::vec2 jitterPx{0.0f};  ///< 本帧抖动（像素单位，±0.5 档），进 scene data @723584.zw
};

/**
 * 材质修订号（registry context，A3c-4 第二刀；main 启动期 emplace，运行期只在**真实**
 * 材质/湿面/水面外观写入口值发生变化时经 `bump()` 推进）。
 *
 * ## 为什么是 registry ctx 而不是配置或全局变量
 * 修订号是「本场景这一世」的事实：场景 registry 重建时自动归零，且读取它的 `taaSystem`
 * 与所有写入口都住在同一条 ctx 通道上（装配层 → system）。默认值 0 = 默认启动/静态运行
 * 不发生材质变更，`historyEventsFor(..., 0, 0)` 不置 `HistoryEvent::MaterialEpoch` 位 ⟹
 * 默认双基线逐位不变。
 *
 * ## 唯一推进方式
 * `value` 只由 `MaterialEpoch::bump()`（或它的一行进面 `bumpMaterialEpoch`）推进；
 * 写入口**必须值未变时不调**（否则重复应用同值会发出假的换代通知）。
 * 语义是**通知位**（不失效时域历史，见 `history_events.cppm`），消费者经
 * `SceneDataService` 的 `HistoryEventSnapshot` 观测脉冲并计数。
 */
export struct MaterialEpoch {
	uint64_t value = 0;  ///< 单调递增修订号（0 = 从未变更）
	/** 推进一代：唯一修改 `value` 的操作（只在实际值变化时调用）。 */
	void bump() noexcept { ++value; }
};

/**
 * 材质修订号的**唯一推进入口**（registry 版）：取 ctx 里的 `MaterialEpoch` 并 `bump()`。
 * 场景未接线（ctx 缺位，例如单测裸 registry）时 no-op——消费侧 `taaSystem` 同样按 0 读，
 * 两边不会各自抛；生产装配点由 `main_scene_world.cppm` 无条件 emplace（源树契约钉住）。
 * @param rg 场景 registry（写 `MaterialEpoch::value`）
 */
export inline void bumpMaterialEpoch(entt::registry& rg) {
	if (auto* epoch = rg.ctx().find<MaterialEpoch>())
		epoch->bump();
}

/**
 * 材质修订号的指针版入口（供 `applyHotParam` 这类只拿到镜像字段、没有 registry 的写入口
 * 复用同一 `MaterialEpoch::bump()`；nullptr = 未接线的单测调用，直接 no-op）。
 * @param epoch 可空材质修订号 ctx 指针
 */
export inline void bumpMaterialEpoch(MaterialEpoch* epoch) noexcept {
	if (epoch != nullptr)
		epoch->bump();
}

/**
 * TAA 帧间状态（registry context，批 12.6；main 启动期 emplace，**taaSystem** 每帧
 * 先读后推进——它是本项目第一个跨帧 CPU 状态，与 GPU 侧 history 附件同生死）。
 *
 * 帧序（同一帧内）：① 用 prev* 算本帧 scene data 载荷 + 历史可用性 → ② 把本帧值写回
 * prev* 供下一帧。跳切/首帧/resize ⇒ `historyValid = false`（shader 走逐位旁路）。
 *
 * ## 🔴 跨帧状态里只有 `prevOrigin` 是「坐标系」而不是「内容」（批 4 第一刀）
 * 其余 prev* 记的都是上一帧**渲染了什么**（矩阵、位移、位姿）；`prevOrigin` 记的是上一帧
 * **在哪个空间里渲染**。这件事之所以单独拎出来写：原点一旦移动，上一帧的世界坐标与这一帧
 * 的世界坐标**不是同一个空间**，所有「世界坐标差 = 运动」的判据都会被骗（静止被判成运动）。
 * 正解 = 把两帧原点之差精确复合进 `payloadMotion`（闭式推导与三个退化档
 * → coordinate_rebase.cppm::motionWithOriginShift），`payloadPrevViewProj` **不**动。
 *
 * 帧序契约（批 4 第一刀立、批 5 第 1 刀改写，改 systems 列表前必读）：原点的生产者是
 * `projectionSystem`（原来那个独立的 `originSystem` 已删——粒度要吃 near/far，而 near/far
 * 只在 projection 里算），`taaSystem` 排在它之后 ⇒ taaSystem 同帧内**同时**看得到
 * 本帧原点（RenderOrigin::position，projectionSystem 刚写）与 `prevOrigin`（它自己上帧尾写）。
 * 两者缺一，ΔO 就算不出来 —— 所以 `projection` 必须始终排在 `taa` 之前。
 */
export struct TaaState {
	// ── 簿记（上一帧位姿，taaSystem 帧尾推进）──
	glm::mat4 prevViewProj{1.0f};  ///< 上一帧**抖动后** proj·view（与历史图内容同口径）
	glm::mat4 prevView{1.0f};      ///< 上一帧 world→view（外部参考实现的 worldToViewMatrixPrev 的 view 那半）
	glm::mat4 prevProjUnjittered{1.0f};      ///< 上一帧**未抖投影**（外部参考实现的 viewToClipMatrixPrev）
	glm::vec2 prevJitter{};        ///< 上一帧相机抖动（像素，外部参考实现的 cameraJitterPrev）
	glm::vec2 prevContentShift{};  ///< 上一帧**内容位移** c_{t−1}（像素；= 历史图自己那帧的位移）
	glm::mat4 prevSpin{1.0f};      ///< 上一帧 SceneSpin::matrix
	Origin<SpacePrev> prevOrigin{};  ///< 上一帧的**渲染原点**（绝对层）；门关恒 (0,0,0) ⇒ ΔO 恒 0
	                               ///< 债-219 刀B：带 `SpacePrev` 身份 tag（与 `RenderOrigin::position`
	                               ///< 的 `SpaceRender` 不同 ⟹ 跨帧赋值必须显式构造，见 taaSystem）
	glm::vec3 prevCamPos{};
	glm::vec3 prevForward{0.0f, 0.0f, -1.0f};
	glm::ivec2 prevExtent{0, 0};   ///< resize 检测（RT 重建 ⇒ 历史作废）
	uint64_t prevMaterialEpoch = 0;  ///< 上一帧材质修订号（taaSystem 帧尾推进；不等即
	                                  ///< `HistoryEvent::MaterialEpoch` 单帧通知位）
	uint32_t frameIndex = 0;       ///< jitter 序列游标（跳切**不**重置：抖动相位连续无副作用）
	// ── 本帧载荷（taaSystem 先算、renderListSystem 后读；与簿记**分开存**：同一字段
	//    既当载荷又当簿记，就会把「谁先读谁后推进」写成隐式时序耦合）──
	glm::mat4 payloadPrevViewProj{1.0f};
	glm::vec2 payloadPrevContentShift{};  ///< 本帧载荷 = 上一帧内容位移（历史基空间修正用）
	glm::mat4 payloadMotion{1.0f};  ///< 自旋比 `prevSpin·inverse(curSpin)` **复合两帧原点差**
	                                ///< （门关 = 逐位退化成那条纯旋转式子）
	/// 本帧载荷 = **上一帧渲染原点**（`taaSystem` 在推进簿记之前存的副本；债-211）。
	/// renderListSystem 排在 taaSystem 之后，彼时 `prevOrigin` 已被推进成当前帧原点 ⟹
	/// `fillRtgiParams` 要读上一帧原点必须吃这一份，不能读 `prevOrigin`（会退化成 0 差）。
	Origin<SpacePrev> payloadPrevOrigin{};
	/// 本帧历史事件位集（首帧 / resize / 相机跳切 / 原点 rebase / 材质换代）：
	/// **事件探测的唯一来源**，`taaSystem` 每帧算一次（`historyEventsFor`），下面两个
	/// bool 与全部 GPU 消费者（经 CPU 快照）都从它派生。语义 → `history_events.cppm`。
	HistoryEvents historyEvents = 0u;
	bool historyValid = false;      ///< 本帧历史可否复用（false = shader 输出本帧）
	                                ///< = `aa` 门 且 `!invalidatesTemporalHistory(historyEvents)`
	/// 本帧未抖 camera 矩阵（view / projUnjittered）与上一帧逐位相同：水面静水档
	/// 时域累积的静止判据（静帧 + 静止相机才启用，动相机不拖影）。
	bool payloadCameraStatic = false;
	/// 去噪尾的历史可用性 = `!invalidatesTemporalHistory(historyEvents)`：判据与 `historyValid`
	/// 同源（首帧 / resize / 相机跳切），但**不看 `aa` 开关**——去噪尾在 `aa=off` 下也跑，
	/// 不能把 TAA 的门当成去噪尾的门。`taaSystem` 每帧写。
	bool denoiseHistoryValid = false;
};

/**
 * 渲染原点（registry context，相对坐标计划批 3；main 启动期 emplace 配置门，
 * **projectionSystem**（ecs.cppm）每帧写 position，各消费者每帧经 coordinate_rebase 的
 * toRelative 读它：renderListSystem（实例矩阵，批 3；eyePos/灯位置，批 4 第二刀；
 * 阴影盒心回减，批 5 第 1 刀）、projectionSystem（view，批 4 第二刀）、
 * taaSystem（跨帧原点差，批 4 第一刀）。
 *
 * ## 这是「每个坐标消费者各自携带的一个参数」，不是引擎级全局单例
 * 裁决出处 = docs/相对坐标地基_plan.md §2.1：原点不是「一个值」，而是每个坐标消费者
 * 各自携带的参数。本类型是**渲染管线这一个消费者**的原点声明加它的配置门；
 * 物理 / 体积光 / 粒子模拟空间将来各自声明自己的原点（新系统 = 新增一份原点声明），
 * **不改本类型、也不与本实例共享**。把它读成「引擎的世界原点」就是用错了它。
 *
 * ## `enabled = false` ⟹ position 恒 (0,0,0)（门关）
 * toRelative 在零原点是恒等（tests/test_coordinate_rebase.cppm 钉死）⟹ 减法恒等，
 * 交付图逐位不变。门开（**出厂默认**，2026-10-26 翻）= position = 相机位置 snap 到本帧级联纹素
 * 粒度；粒度算不出来（NaN）时 projectionSystem 抛 std::runtime_error 拒跑，**不会**把
 * 「配置开了」静默按门关处理（NaN 原点会让相机凭空消失）。
 * ⚠ 本结构的 `enabled` 默认写 `false` 而配置默认写 `true` **不是漂**：前者是「还没被
 *   main 接线」的画像（tests/test_render_origin.cppm 钉那条），后者是出厂态。真实出厂态
 *   只由 `wireTuningContexts` 搬进来的配置值决定。
 * ⚠ snap 粒度**不进本结构**：它每帧由 `rebaseOriginGranularity` 现算、只有一个消费者
 * （projectionSystem 自己），存进 ctx = 给「谁写的」多开一个可错点。粒度 = 最粗消费者
 * 纹素尺度这条约束（债-85 ②）的判据在 render_list_impl 的接缝与它的单测里。
 */
export struct RenderOrigin {
	/**
	 * 当前渲染原点（绝对层坐标）。门关 ⟹ 恒 (0,0,0)。
	 * 带 `SpaceRender` 原点身份 tag（债-219 刀B）：它是「渲染这套消费者」的原点，与
	 * `RtgiTlasSnapshot::origin`（`SpaceRt`）是**两个不同的写者**——跨身份赋值/传参编不过，
	 * 要差就显式走 `originDelta`，要差进 shader 就显式 `.value`。
	 */
	Origin<SpaceRender> position{};
	bool enabled = false;   ///< 门 = configs/runtime.lua `coordinate.rebase`（**默认 true = 门开**）；
	                        ///< 本结构的 `false` 是「还没被配置接线」的画像，不是出厂态
};

/**
 * 湿面图案的世界锚（registry context，债-152）。生产 = main 装配期一次（`wireWetAnchorContext`，
 * 值 = `coordinate_rebase::wetSceneAnchor(scene.entities 各根平移)`）；唯一消费者 =
 * renderListSystem 的 `fillWetParams`（算出「原点 − 锚」写进 scene data 湿面区 spatial.zw，
 * 着色器侧 `q = (P.xz + spatial.zw) · freq`）。
 *
 * ## 它治的是什么
 *
 * 水洼噪声的自变量本该是**世界** xz，而 rebase 之后着色器手里的 `P` 是相对渲染原点的；
 * 原点每帧 snap 到级联纹素粒度并跟相机走 ⟹ 图案整片随相机滑。锚给图案一个场景固定的原点，
 * 传进着色器的只是「渲染原点离该锚多远」这个小量。🔴 不能直接把原点加回去：1e6 工作点上
 * 那会把 ~1e7 喂进 float32 值噪声（ULP ≈ 1）⟹ 噪声被毁，且毁在 rebase 专门要支持的坐标上。
 * 三条候选锚的完整裁决（相机无关 / 出厂恰零 / 离场景够近）→ `wetSceneAnchor` 的头注释。
 *
 * ## 为什么是 ctx 而不是每帧量
 *
 * 它**必须**逐帧恒量：锚若随帧变，图案就换一种方式滑。装配期写一次、运行期只读，把「恒量」
 * 变成结构事实（而不是「目前看起来没变」）。与 `ClusterRangeTable` 同一形态（启动期装配层写、
 * 每帧只搬 span/值）。缺省构造 = (0,0,0) = 出厂工作点的值，但生产路径**必须**显式 emplace：
 * renderListSystem 用 `ctx().get<WetAnchor>()`，漏接线当场抛而不是静默按零锚跑
 * （零锚 = 远工作点上图案又跟着原点走 = 债-152 复发，而 `imgqa material-swim` 的 J4 会红）。
 */
export struct WetAnchor {
	/// 场景锚（绝对层）。出厂场景（entity 不写 position）⟹ 恰 (0,0,0)。
	/// 债-219 刀B：带 `SpaceWet` 身份 tag（湿面图案空间）——与渲染原点 `SpaceRender`
	/// 不同身份，二者之差只在 `wetAnchorOffset` 里显式发生。
	Origin<SpaceWet> position{};
};

/**
 * TLAS 实例的世界矩阵快照（registry context，RTGI 批 2 刀 3 决定 B）。
 *
 * ## 它存在的全部理由：把"静默分叉"变成"出声"
 * TLAS 实例取的是 `Transform::absolute`（注册期定型的**静态**真相源）经
 * `toRelative(·, rtOrigin)` 搬进 **RT 原点空间**（债-164 起；`rtOrigin` = 构建时刻的相机位置，
 * 随 `buildTlas` 记进 `RtAssembly`）。光栅每帧吃的是
 * `RenderListState::matrices[slot]` = `toRelativeModel(spin.matrix, tf.absolute, origin.position)`
 * （**减过渲染原点**的相对空间）。两个空间各由自己的消费者声明原点：`rtOrigin` 是**未 snap**
 * 的相机位置，`RenderOrigin::position` 是 snap 到级联纹素粒度的相机位置 ⟹ 两份之间仍差**一个
 * 纯平移**（= `RenderOrigin::position − rtOrigin`，量级 ≤ 半个最粗纹素），这不是坏了。
 * ⟹ 首帧的逐槽对账**补上这一个已知平移**、只对**残差**出声（残差 ≠ 0 才是真分叉：spin 开 /
 * 动态物体 / 资产变换算错）。判据与算法住 `coordinate_rebase::reconcileTlasTransforms`
 * （那里才有全仓唯一的那条减法），检查点 = `ecs` 帧循环 systems 链之后。
 *
 * ## 为什么 ctx 住 scene_context、函数住 coordinate_rebase
 * ctx 是 registry 值类型（与 `WetAnchor` 同族）；而 `coordinate_rebase` 已经 `import scene_context`
 * （复用 `quantizeShadowDistance`），函数若留在本模块就得反向 import `coordinate_rebase`
 * ⟹ 同层循环 import（分层护栏 error）。留在 coordinate_rebase 还顺带满足另一条：对账算式
 * **必须**用引擎那一条减法，自己再写一遍就是给"渲染原点怎么参与"开第二个真相源。
 * 生产 = main 装配层（从 `RtAssembly::tlasWorldMatrices()` 拷一份，即"真正建进 TLAS 的那一份"）；
 * **门关 = 本 ctx 根本不 emplace = 检查零执行**（存在即生效）。
 */
export struct RtgiTlasSnapshot {
	/** 🔴 下标 = objectSlot；值 = 建 TLAS 实例时用的那份世界矩阵（float，已收窄，**RT 原点空间**）。 */
	std::vector<glm::mat4> worldBySlot;
	/**
	 * 上面那份矩阵所在的**空间原点**（= `RtAssembly::rtOrigin()`，构建时刻的相机位置，绝对层）。
	 * 对账拿它与 `RenderOrigin::position` 求差（double 域）得到两份空间之间的那一个纯平移。
	 * 债-219 刀B：带 `SpaceRt` 身份 tag（RT 原点空间）——与 `RenderOrigin::position` 的
	 * `SpaceRender` 不同身份，typed 对账入口因此把「传反两个原点」变成编译错误。
	 */
	Origin<SpaceRt> origin{};
	/**
	 * 本帧起 TLAS **逐帧 refit** 生效（门 `rtgi.dynamic_tlas`；默认 false = 出厂态 = 本刀之前的事实）。
	 *
	 * 存在的理由 = 采集侧（`render_list:impl::mirrorObjectTables`）要知道"要不要每帧现扫实例描述"，
	 * 而它读不到 `Renderer::tlasRefitActive()`（ECS 规范 4：渲染 system 不认识执行器）。
	 * 🔴 两格由装配层 `wireRtgiDynamicTlas` **相邻两行**从同一个 bool 写，全仓只有那一个判据点；
	 * 别处再写第三份（读配置 / 再挂个 ctx）就是给"门开着而没人扫"或"扫了而没人消费"留口子。
	 */
	bool refitActive = false;
	/**
	 * 「**实时**建进 TLAS 的那一份世界矩阵」的只读视图（refit 生效时由装配层指向
	 * `RtAssembly::tlasWorldMatrices()`；关 = nullptr ⟹ 对账退回读上面那份装配期拷贝）。
	 *
	 * 存在的理由：`worldBySlot` 是装配期拷的一份副本，而 refit 之后 TLAS 里已经是**当帧**那一份
	 * ⟹ 对账必须读实时值，否则比的是"上一帧的 TLAS vs 本帧的光栅"，spin 开时残差恒非零、
	 * 那条 WARN 永远消不掉（而它正是逐帧 refit 这一刀的主判据）。
	 * 🔴 仍然只读装配表本体、不在本模块重算一遍：决定 B 的红线是"比 TLAS 里**实际有的**那一份"，
	 * 不是"装配层打算写的那一份"。
	 *
	 * 🔴 **生命周期契约两条**（缺一条就是悬空指针，而它不报错、只在被读时给出错的矩阵）：
	 *  ① 指向的 `RtAssembly` 必须比本 registry 活得久（装配层声明序保证，AGENTS 生命周期红线）；
	 *  ② 所指 vector 在 refit 期间**只许原地覆盖、不许换存储**——这条由
	 *     `RtAssembly::updateTlasInstances` 第 ④ 步的"逐格赋值、不 clear 不 reserve"结构性保证，
	 *     而实例集合校验保证尺寸恒等。改那一处的人必须同时回来看这条。
	 */
	const std::vector<glm::mat4>* liveWorld = nullptr;
};

/**
 * RTGI 探针网格的**消费**参数（registry context，light.frag 的 GI 项）。
 *
 * ## 为什么是 ctx 而不是每帧量
 * AABB/分辨率是**启动期配置**（`configs/runtime.lua` `rtgi.grid`，与烘焙侧同一份
 * `gridParamsFrom`）；`consume` 是**烘焙是否真的成功**（`RtgiBake` 跑过且 RGBA32F 可线性
 * 过滤）。三者都不随帧变 ⟹ 装进 ctx 变成结构事实：门关 = 根本不 emplace（renderListSystem
 * 缺 ctx 即抛，而不是静默按零网格跑）。
 *
 * ## 与渲染原点的关系（唯一逐帧的部分）
 * 本结构存的是**绝对层** AABB；`fillRtgiParams` 每帧做 `aabbMin − RenderOrigin::position`
 * 收窄成相对坐标再进 scene data——G-buffer 的 P 本来就相对渲染原点，这里也必须相对，
 * 否则远工作点上 GI 整体平移（同 `RtgiTlasSnapshot` 那条已知减法，别在这里自己重写一遍）。
 *
 * ## 默认值
 * 与 `RtgiGridParams` 的默认同值（未注入配置时的兜底）；`consume = false` = 不消费
 * = 出厂画面逐位不变的构造性保证。
 */
export struct RtgiGridTuning {
	glm::dvec3 aabbMin{-4.0, 0.5, -4.0};  ///< AABB 下角（**绝对层**，与烘焙同一份配置）
	glm::dvec3 aabbMax{4.0, 4.5, 4.0};    ///< AABB 上角（绝对层）
	glm::uvec3 res{8u, 4u, 8u};           ///< 三维格点数（探针取格单元中心，同 gridProbePosition）
	bool consume = false;                 ///< 网格缓存可用于渲染（= 烘焙成功且格式可线性过滤）
	/// 自发光烘焙探针场可消费（= 门 `rtgi.emissive_bake` + 烘焙成功 + RGBA32F 线性过滤支持）。
	/// 每帧经 `fillRtgiParams` 写 scene data `reservedGi0.x`，shader 读取面 = `rtgiEmissiveBakeReady`。
	bool emissiveBakeConsume = false;
	/// 场景档 `emissive_fixture_lights` **且** 实时 GI 在跑（判定口径唯一 =
	/// `scene_config::shouldExportEmissiveFixtureLights`：纯烘焙模式 `rtgi.realtime=false`
	/// 不导出点光，自发光由并入 F_k 的体场承担）⟹ 真实发光图元已导出为点光；由
	/// `wireTuningContexts` 灌进 ctx。与 `emissiveBakeConsume` 合取后写 scene data
	/// `reservedGi0.y`（主表面抑制位：主表面不再叠加无影 `rtgiEmissiveDiffuse`，避免与灯具
	/// 点光双计；次级 GI 的 `rtgiEmissiveFieldReady` 仍只看 x）。
	bool emissiveFixtureLights = false;
	/// 自发光 SH9 场已并入主体体场（= 两张 3D 网格同尺寸、启动期把自发光 9 个 SH 平面加进
	/// `rtgiGrid0..8` 成功）。每帧经 `fillRtgiParams` 写 scene data `reservedGi0.w`，
	/// 读取面 = `rtgi_volume_field.slang::rtgiVolumeIncludesEmissive`：为真时消费端不再叠加
	/// 独立自发光场（避免双计），`restir_init` 也跳过 9 次 `rtgiEmissiveGrid` 采样。
	bool volumeIncludesEmissive = false;
	// ── 表面探针消费（阶段 3，门 rtgi.surface_probes_consume，默认全关 = 逐位不变）──
	/// 🔴 表面探针查找可用（= 门开 **且** 查找表已装进 binding 48..51 **且** consume 为真——
	/// 回退目标是体网格，两者必须同开，装配守卫见 runRtgiSurfaceConsume）。生产者 =
	/// main:rtgi_boot；每帧经 fillRtgiParams 写 scene data `surfaceParams.x`。
	bool surfaceConsume = false;
	/// **RT 原点**（= `RtAssembly::rtOrigin()`，启动期冻结的 double）。🔴 **债-187 起：由
	/// `buildSceneTlas` 在 TLAS 建成后无条件写**，与 `surfaceConsume` 无关——它是 scene data
	/// `rtgiGridShift` 的输入，而 `rtgiGridShift` 的消费者（接触阴影 rt 档 / RTAO / 点光阴影 / RTGI trace）
	/// 与这道门正交。**零值只在「没有 TLAS」（门关）时合法**；门开而零值 = `rtgiGridShift` 退化成
	/// 渲染原点本身 ⟹ 射线原点偏一整枚 rtOrigin（实测 2.4–4.5 m，见 债-187）。
	/// `fillRtgiParams` 每帧算 `渲染原点 − rtOrigin`：写进 `surfaceParams.yzw` 的那份**仍由
	/// `surfaceConsume` 门控**（门关写 0 是它有单测钉的既有契约），写进 `rtgiGridShift` 的那份**不门控**。
	/// 债-219 刀B：带 `SpaceRt` 身份 tag（RT 原点空间）——与 `RenderOrigin::position` 的
	/// `SpaceRender` 不同身份，两者之差只在 `originDelta` 里显式发生。
	Origin<SpaceRt> rtOrigin{};
	// ── 实时单帧消费（门 rtgi.realtime，默认关 = 逐位不变）──
	/// 🔴 实时 GI 可消费（= **图事实** `CompiledGraphResult::rtgiTraceDecorated`：`rtgi_trace`
	/// 那条 compute pass 真的落图了）。每帧经 `fillRtgiParams` 写 scene data `aoParams.z`，
	/// 读取面唯一 = `rtgi.slang::readRtgiRealtime`。
	///
	/// 为什么是**图事实**而不是配置意图 `rtgi.realtime`：门开而装饰没落图 = shader 去采一张
	/// 没人写的 GI 输入图（门关 fallback 的 1×1 图），GI 无声变黑；取图事实让「shader 采不采」
	/// 与「图里有没有生产者」结构上同真同假（同 `taaDecorated` / `fsrUsable` 那条既有纪律）。
	/// 生产者 = main:impl（在 `graphResult` 可用之后、渲染循环之前一次性写）。
	bool realtimeConsume = false;
	// ── ReSTIR GI 的 final 口径（2026-11-11 标准 BRDF final 那一刀加的）──
	/// 🔴 ReSTIR 的 final shading 输出的是**出射 radiance**（`BRDF·radiance·weightSum·vis`），
	/// 消费者**直接加**它，不再走 `rtgiDiffuse`（那条会再乘 π 与 albedo/π = 双乘 albedo）。
	/// 每帧经 `fillRtgiParams` 写 scene data `finalParams.x`，
	/// 读取面唯一 = `rtgi.slang::readRtgiFinalBrdf`。
	///
	/// 为什么是**图事实** `rtgiTraceDecorated` 而不是配置意图 `rtgi.realtime`：
	/// 与上面 `realtimeConsume` 逐字同一条理由 —— 门开而装饰没落图 = shader 按出射口径去消费
	/// 一张没人写的图（门关 fallback 的 1×1），GI 无声变黑。
	/// 2026-12-08 legacy 臂退役后 ReSTIR 是唯一生产段：图里有它 ⟺ 本位为真
	/// （与 `realtimeConsume` 同值，因为不再有写入射 L 的第二条链）。
	/// 生产者 = main:impl（在 `graphResult` 可用之后、渲染循环之前一次性写）。
	bool restirFinalBrdf = false;
	/// ReSTIR **DI 点光源直出**可消费（= **图事实** `rtgiDiDecorated`：四条 DI pass 真的落图了）。
	/// 每帧经 `fillRtgiParams` 写 scene data `finalParams.y`，读取面唯一 =
	/// `rtgi.slang::readRtgiDiConsume`。图事实而非配置意图 `rtgi.di`：门开而装饰没落图 =
	/// shader 采一张没人写的 `rtgi_di_out`（binding 57 的 1×1 占位），点光无声变黑。
	/// 生产者 = main:impl（`wirePreBakeConsumerSlots`，在 `graphResult` 可用之后）。
	bool diConsume = false;
	/// 光栅直接光 `di.raster` 落图（= **图事实** `CompiledGraphResult::diRasterDecorated`）。
	/// 为真时静态点光由阶段 2 静态八面体阴影图集覆盖，动态 EVSSM 槽只收
	/// `LightMobility::Dynamic` 点光（`fillPointEvssmFrameData` 把本位作为 `dynamicOnly` 传给
	/// `selectPointEvssmLights`；位为真且无动态点光 ⟹ 每帧 0 draw）。生产者 = main:scene_world
	/// （在 `graphResult` 可用之后一次性写）。默认 false = 旧调用兼容。
	bool diRaster = false;
	// ── SSGI 消费门（docs/ssgi_gtao_plan.md §7 步骤 3，默认 false = 逐位不变）──
	/// SSGI 接管 GI 漫反射（= **图事实**：`ssgi_trace` / `ssgi_apply` 真的落图了）。
	/// 每帧经 `fillRtgiParams` 写 scene data `finalParams.z`，读取面唯一 =
	/// `rtgi.slang::readRtgiSsgiConsume`。为真时 `light.frag` 不叠加 RTGI 漫反射三分支与
	/// `rtgiEmissiveDiffuse`（只输出直接光 + IBL 镜面 + 自发光），SSGI apply 在 light 后把漫反射
	/// 合入同一张 `scene_hdr`（零双计）；为假 = 原 PT/ReSTIR 路径一字不动。
	bool ssgiConsume = false;
};

}  // namespace Knodax
