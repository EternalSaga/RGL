module;
#include <fmt/format.h>  // diagnoseUploadableModel 的可归因消息（GMF include，同 asset_profile 惯例）
/**
 * procedural_model —— 把 `ProceduralMesh` 转成引擎模型路吃的一份 `GltfModel`
 *（**纯 CPU、零设备、确定性**，kdxbase）。
 *
 * ## 为什么需要这一步转换
 *
 * `docs/rtgi_plan.md` §8.2 定的路线是「先用程序化场景把 GI 判据立起来」。几何生成器
 * `procedural_geometry` 产出的是**分离属性数组**（positions / normals / uvs / indices），
 * 而引擎把实体画出来的那条路吃的是 `GltfModel` + **48B 交错的 `ModelVertex` 去索引展开**
 *（`uploadModelMeshes` → `AssetTable::addMesh` → `registerScene`）。本模块就是这两者之间
 * 唯一的那一步——它自己不接线、不进场景、不碰设备，因此可以整份在 `just test` 里判对错。
 *
 * 🔴 **必须走模型路**：模型路的 groupCount = ceil(tri / kTrianglesPerGroup) 本来就是任意
 * 复杂度几何的路 ⟹ 零新 shader、零文件依赖。旧的内建索引几何路把 mesh 输出写死 8 顶点 /
 * 12 三角形、groupCount 恒 1，喂更大的网格**从第 13 个三角形起静默截断**（当年实测症状
 * 「整屏只剩画板一角，黑屏排查半天」，记在 `kdx/aa_target.cppm` 头）；那条路及其 shader 已随
 * 内建 cube 子系统删除，这段是它不该回来的理由，不是还活着的备选。程序化球上千三角形，
 * 更只有模型路可走。
 *
 * ## 本模块的**全部难点**：`procedural_geometry` 的三条光追依赖性质，转换后必须仍然成立
 *
 *   ① **绕序朝外** ② **全局索引**（转换后索引消失，性质退化成「三角形顶点连续存放」）
 *   ③ **UV 手性一致**
 *
 * 转换本身是"搬运"，但搬运方式有两种长得一样、后果完全不同的写法：按索引展开（对）与
 * 排序/去重/合并顶点（错）。后者是顶点缓冲的常规优化，它**不报错、不改变像素以外的任何东西**，
 * 而它把 ① 和 ③ 直接抹掉——光追开 `CULL_BACK_FACING` 后物体从外面看全是背面 ⟹ 消失。
 * ⟹ 判据不是"顺便测一下"，判据就是本模块的存在理由：`tests/test_procedural_model.cppm`
 * 把 ① 与 ③ 的检查**在转换产物上重跑一遍**（不是检查源网格——源网格的性质由
 * `tests/test_procedural_geometry.cppm` 负责，两份判据各自独立）。
 *
 * ## 为什么没有 `name` 参数（接口形状相对任务书的一处偏离）
 *
 * 任务书给的形状是 `makeProceduralModel(const ProceduralMesh&, std::string_view name)`。
 * 落不下去：`GltfModel` 里**没有任何字段承载"这份模型叫什么"**（只有 primitives / bounds /
 * bufferData / images），唯一的字符串槽是 `GltfPrimitive::materialName`（资产官方元数据 /
 * sidecar 精确名查表键 + 显示）——把模型名塞进材质名 = 让一个"叫什么"的元数据污染资产身份；
 * 渲染模式走数值 `RenderMode` 通道，名字不再有改管线规格的权力，但这条接口纪律仍成立。
 * 先例也站在"名字不住模型里"：`aa_target` 的 `GltfModel` 不设 materialName，去重键
 * `aaTarget::kModelKey` 住模块常量。**⟹ 键归调用方**（下一个刀在 `main:assets` 里给）。
 *
 * ## 为什么有 `_impl` 分区
 *
 * 判据 = 数据流方向 + GMF 归属：接口这一侧进出全是**值语义的契约**（`ProceduralMesh` →
 * `GltfModel`），一行顶点算术都没有；实现那一侧要 GMF 进 `<glm/glm.hpp>` 做逐分量搬运、
 * 手性行列式、包围球 min/max。把函数体留在接口 = 每个 importer（下一个刀的 `main:assets`、
 * `tests/`）都连带把 glm 的 AST 付一遍。同款先例 = 本模块的输入方 `procedural_geometry`。
 *
 * ## 确定性
 *
 * 同输入两次调用**逐字节相同**（判据钉住）。实现上：无随机、无容器遍历序依赖、包围球取
 * **顶点盒中心**而不是 loader 的质心式——质心是浮点累加序的函数（`gltf_loader_impl.cppm`
 * 的 `enclosingSphere` 自己就写着「调用方须保证与旧实现顺序一致」），而盒中心与遍历序无关，
 * 把"确定性"从纪律变成结构。两种球心都是保守界（半径 = 到最远点的距离，宁可大不可小）。
 */
export module procedural_model;

import kdxstd;
import procedural_geometry;   // ProceduralMesh（输入形态：分离属性数组 + 全局索引）
import gltf_loader;           // GltfModel / GltfPrimitive / BoundingSphere
import model_types_generated; // ModelVertex（48B 交错契约；model_schema.lua 是单一真相源）

namespace Knodax {

/**
 * 把一份 `ProceduralMesh` 转成引擎模型路吃的一份 `GltfModel`：**单 primitive、去索引展开、
 * 48B 交错**（`ModelVertex` 的 position / normal / uv 逐点搬，tangent 现算）。
 *
 * 转换规则（逐条有判据，见 `tests/test_procedural_model.cppm`）：
 *   - 三角形 i 的三个顶点 = 输出数组的 `i*3 .. i*3+2`，逐点**逐位**等于按索引取到的源顶点；
 *     `triangleCount = 源索引数 / 3`，`vertices.size() == triangleCount * 3`（引擎闭式契约）。
 *   - 🔴 **绕序原样保留**：不排序、不去重、不合并顶点（见文件头「全部难点」）。
 *   - 🔴 **UV 手性原样保留**：uv 逐点搬，不重参数化。
 *   - `tangent.xyz` = Frisvad 2012 解析正交基（源数据没有切线，引擎对无 TANGENT 属性的资产
 *     也是这么兜的：`gltf_loader.cppm::frisvadTangent`）；`tangent.w` 按 UV Jacobian 的 det
 *     符号**逐三角形**推（`det < 0 → −1，否则 +1`，含 det==0 与 NaN 走 +1 的现行语义）。
 *   - `nodeWorld` = 单位阵；`hasUv` = true；材质类字段全取默认值（本模块不管外观）。
 *
 * @param mesh 源网格。**自洽性不信任其构造方**：索引越界 / 属性数组长度不匹配 / 索引数不是
 *        3 的倍数 ⟹ 返回**空模型**（`primitives.empty()`），与 `procedural_geometry` 对退化
 *        输入「返回空网格、不抛」是同一条出口的下游——调用方据此区分"没东西可画"与"画错了"。
 *        ⚠ 空模型**不许**送进 `uploadModelMeshes`（它会为一个 0 字节的块去建 buffer）。
 * @return 单 primitive 的 `GltfModel`；`bounds` = 该 primitive 的节点局部保守包围球
 *         （`nodeWorld` 是单位阵 ⟹ 局部球就是世界球，"各 primitive 包围球的并"退化成它自己）。
 *         `bufferData` / `images` 留空：`uploadModelMeshes` 全程只读 `primitives[]` 的
 *         `vertices`（分块算字节数 + memcpy）与 `triangleCount`（注册 MeshAsset），不碰这两样；
 *         纹理侧 `texture_pool::uploadImageSlot` 与 `model_importer::resolveMaterialTexture`
 *         都在 `imageIndex < 0` 处先返回回落纹理，**不会**去索引 `images`（本模块四个贴图下标恒 -1）。
 */
export [[nodiscard]] GltfModel makeProceduralModel(const ProceduralMesh& mesh);

/**
 * 上传前对账：「这份模型能不能进 `uploadModelMeshes`」，能则返回 nullopt，不能则返回一条
 * **可直接进异常/日志的可归因消息**（判据本体，零设备 ⟹ `just test` 打得到）。
 *
 * ## 为什么需要它（上一刀点名留给本刀的那道闸）
 *
 * 本模块对畸形输入返回**空模型**（`primitives.empty()`，见 `makeProceduralModel` 的 `@param`），
 * 而 `uploadModelMeshes` 收到空模型**不报错**：它的 `computeChunks` 无条件
 * `chunkBytes.push_back(0)` ⟹ 会为一个 **0 字节**的块去建 buffer。两种坏法叠在一起才是本闸的理由：
 *  - 上游"输入畸形"是**静默**的（转换器不抛，这是刻意的：判据要能区分"空"与"错"）；
 *  - 下游"0 字节 buffer"也是**静默**的（VVL 未必报，画面只是少一个东西）。
 * ⟹ 中间必须有人出声，而"出声"的位置在**接线层**（它有 key 与启动语义），"判据"住在这里
 *（kdxbase，可测）。分开的理由与 `aa_target` 把键归调用方同一条：机制不越界去管启动语义。
 *
 * @param model   待上传的模型（合成模型或 loader 产物皆可——判据只看"空不空"这一条结构事实）
 * @param modelKey 去重表里的键（只用于消息可归因：`builtin:proc_sphere` 还是某个 `.glb` 路径）
 * @return 可上传 = `nullopt`；不可上传 = 点名 key 与实得 primitives 数的消息
 */
export [[nodiscard]] inline std::optional<std::string> diagnoseUploadableModel(
	const GltfModel& model, std::string_view modelKey) {
	if (!model.primitives.empty())
		return {};
	return fmt::format(
		"模型 '{}' 是**空模型**（primitives = 0）—— 空模型会让 uploadModelMeshes 为一个 0 字节的块"
		"建 buffer（computeChunks 无条件 push_back(0)），拒启动。合成模型只在几何参数畸形时到这里"
		"（检查 makeBox 半轴 / makeUVSphere 半径与分段是否全部 > 0）；文件模型则检查该资产有没有图元。",
		modelKey);
}

}  // namespace Knodax
