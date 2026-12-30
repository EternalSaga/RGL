--!role config engine
-- 阴影门：整条阴影路关掉。**本靶里这条是承重的，不是省事**（与 blend_sort 的"双保险"不同）。
--
-- 🔴 **这条承重是做过实验的，不是推理**：把本文件的 `mode` 在**副本**里改成 `"pcss"`
--    （变异 4，2026-10-24 本机），`imgqa blend-lit` 的 `blend-lit-confined` 立刻红 ——
--    footprint **之外**出现 **49371** 个 changed 像素、最大 119 LSB，而其余五条判据**全部照绿**
--    （条数仍是 3 / 0，footprint 内仍是 187212 像素不同）。
--    ⟹ "透明段一条都没多画，但两臂在背景板上已经不一样"是**实测事实**，不是假想的旁路。
--
-- 理由（删掉它判据就失效）：`collectShadowCasters` 的第二条判据就是**排除 blend 图元**
-- （见 kdx/main_meshlet_tables.cppm:283 的口径注）。于是开着阴影时：
--   OPAQUE 臂的三支 pane = 不透明 ⟹ 投出影子；BLEND 臂的同三支 = blend ⟹ 不投。
-- 「双臂交付像素不同」在**透明段一条都没画**的情况下也照样成立（影子没了也是不同）
-- ——那是一条恒真的判据，正好是本项目最忌的"加了东西反而让判据失效"的形态。
-- 关掉阴影把这个旁路**结构性**摘掉：两臂的阴影因子都恒 1.0，双臂之差只剩混合本身。
--
-- ⚠ 代价（写进 honesty，imgqa 侧的 whyTol 也要引它）：transparent.frag 的
-- sampleShadow1Tap 因此只走「因子恒 1.0」那一支，本靶**不覆盖**透明体的阴影遮挡。
--
-- 键名口径提醒（analytic 探针踩过的坑还在）：键名写错 = 解析器不读 = 静默用默认值。
-- 旧键 shadow_pass 写在本目录 diagnostics.lua 里即启动失败（键已迁出到这里）。
return {
    mode = "none",
    izb = { on = false },
}
