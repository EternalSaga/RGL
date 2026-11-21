// 透明 unlit 变体 = transparent.frag 本体 + RGL_TRANSPARENT_UNLIT=1（baseColor 原样出像素，
// 无光照/无自发光相加/无阴影）。独占一份 SPV 的理由 = unlit 早退在依赖偏导的算子之前，
// 用编译期 #if 折叠才能避免跨 draw 的 quad 偏导未定义（见 transparent.frag.slang 头注）。
// 入口 = prim.unlit（glTF KHR_materials_unlit）+ alphaMode="BLEND"（粒子/贴图玻璃/UI 片）。
// 路由：scene.lua transparent_styles.unlit（唯一保留的透明类别 wrapper，刀 C）。
#define RGL_TRANSPARENT_UNLIT 1
#include "transparent.frag.slang"
