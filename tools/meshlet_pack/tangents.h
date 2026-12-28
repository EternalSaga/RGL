#pragma once
//
// tangents.h —— 缺 TANGENT 时的资产合法性分流与 UV 累加切线生成（打包器的输入修复层）。
//
// 判据三档（用户拍板；材质信息由 glb_source 从 tinygltf 材质 + 同目录 sidecar 组装）：
//   ① 材质有法线贴图（glTF normalTexture）且 primitive 无 TANGENT → **抛错**，点名资产 /
//      prim 序号 / 材质名。切线基是法线贴图的前提，不自动补来掩盖（补了也掩盖不了 uv 手性
//      与贴图约定是否匹配）。
//   ② 无法线贴图 → 按 UV 累加生成切线（Lengyel）。若 sidecar 声明该材质是程序化风格
//      （proc_*）→ warning 明写「程序化法线需要切线基，已按 UV 生成」（图案高度场梯度
//      要切线基才进得了法线）。
//   ③ 两者都不是（无材质 / 无 UV）→ 同 ②，普通 warning；无 UV 时整顶点回落 Frisvad。
//
// 为什么不是 Frisvad：Frisvad 基与 UV 方向无关 ⟹ 法线贴图 / 程序化图案的梯度方向被任意
// 旋转，缝边倾斜朝向不可靠。UV 累加切线（逐三角 ∂P/∂u 求和、逐顶点正交化）才让切线空间
// 与纹理空间同向；只有 UV 退化（无信息）时才回落 Frisvad。
//
// 手性口径：本工具顶点池的 tangent.w 恒写规范值 +1（format.h 坐标系一节），因为
// meshlet.mesh.slang 在发射时按**本三角形**的 UV Jacobian 重算 w（kdx/shaders/
// meshlet.mesh.slang 的 uvTriangleHandedness + vertexTangent 调用）。生成切线只负责 xyz。
//
#include <cstddef>
#include <cstdint>
#include <string>

#include "glb_source.h"  // SourcePrim / TangentSource

namespace Knodax::meshpack {

/// 材质侧的合法性信息（glb_source 组装；本 TU 不依赖 tinygltf）。
struct MaterialLegality {
    std::string name;                  ///< glTF 材质名（错误/警告点名）
    bool hasNormalTexture = false;     ///< glTF normalTexture 在场
    std::string style;                 ///< sidecar 风格键（"proc_stone" 等；空 = 无风格信息）
    bool isProcedural() const { return style.rfind("proc_", 0) == 0; }
};

/// 对单个**缺 TANGENT** 的 primitive 执行三档判据，返回切线来源（写进 SourcePrim）。
/// ① 抛 std::runtime_error（带 assetName / primIndex / 材质名）；
/// ②③ 生成切线并向 stderr 打一行 `warning: ...`（程序化风格措辞点明切线基用途）。
TangentSource resolveMissingTangents(SourcePrim& prim, const std::string& assetName,
                                    std::size_t primIndex, const MaterialLegality& material);

/// UV 累加切线（Lengyel 2001）：逐三角由 ∂P/∂u、∂P/∂v 累加到三个顶点，再逐顶点
/// T = normalize(T − N·dot(N,T))；|det(uv)| < 1e-12 的退化三角跳过，整顶点累加为零
/// （无有效三角）时回落 Frisvad(N)。只写 tangent.xyz；tangent.w 留给调用方的规范值
/// （打包路手性由 meshlet.mesh.slang 逐三角重算，format.h 坐标系一节）。
/// @return 回落 Frisvad 的顶点数（0 = 全部由 UV 生成）
uint32_t generateUvTangents(SourcePrim& prim);

}  // namespace Knodax::meshpack
