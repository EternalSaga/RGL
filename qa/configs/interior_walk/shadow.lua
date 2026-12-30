--!role experimental config engine
-- 程序化场景的阴影门（RTGI 批 2）：**开**（交付形态 mode = "csm"）。
--
-- 与 qa/configs/analytic 的差别是刻意的、且是反过来的：那份要 `sampleShadow1Tap` 恒 1.0
-- （无遮挡）好让闭式解只剩直接光一项，而本场景的**被观测量就是地面上那几块暗斑**
-- （docs/rtgi_plan.md §8.2 的差分判据 ①「球挪 ⟹ 暗斑跟着挪」）。关阴影 = 把判据载体擦掉，
-- 而画面依然"合理"——正是本项目反复登记的那种"两个错误互盖"的形态，故显式写出来，
-- 不靠"缺文件回落默认"兜（回落的是交付形态，今天恰好也是 csm，但语义要的是"我开了它"）。
--
-- izb 保持关（= 交付默认）：它是**光空间硬影 mask**，开了会换掉 light pass 的 frag SPV 变体
-- （IZB_CONSUME）= 换被测对象；本场景不需要它来产生暗斑。
--
-- ⚠ 键名口径提醒（analytic 探针踩过的坑还在）：键名写错 = 解析器不读 = 静默用默认值 =
-- 在默认值上下判据。旧键（shadow_pass / izb_shadow / pcss_*）出现在任何配置文件里都会立刻报错。
return {
    mode = "csm",
    izb = { on = false },
}
