--!role config engine
-- 阴影门：整条阴影路关掉。
--
-- 对本靶是**双保险**（三层全 unlit ⟹ frag 早退，根本不采样阴影），但**别删**：
-- ① 缺 shadow.lua = 回落交付形态 mode=csm = 真画影，那是"我关掉了它"与"别人恰好关着"
--    的区别；② 将来谁把 unlit 改成参与光照，这条会替他兜住一半。
-- 键名口径提醒（analytic 探针踩过的坑还在）：键名写错 = 解析器不读 = 静默用默认值。
return {
    mode = "none",
    izb = { on = false },
}
