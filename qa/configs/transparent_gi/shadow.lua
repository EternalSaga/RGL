--!role config engine
-- 阴影门：整条阴影路关掉。**本靶里这条是承重的，不是省事**（与 blend_lit 同一条理由）。
--
-- `collectShadowCasters` 排除 blend 图元 ⟹ 开着阴影时 OPAQUE 对照板会投出影子、BLEND 板
-- 不投，于是「不透明午对照与参照带」的亮度差里会混进阴影项，而本靶要的是**颜色**比值。
-- 关掉阴影把这一项结构性摘掉：两块的阴影因子都恒 1.0。
--
-- 代价（写进 imgqa 侧 honesty）：本靶不覆盖透明体的阴影遮挡——那已由 shadow-cutout 等
-- 仪器管，不是本债的射程。
return {
    mode = "none",
    izb = { on = false },
}
