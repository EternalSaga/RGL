--!role config engine
-- VFX 验收场景的阴影门：关。
--
-- 本场景只量粒子（不参与光照/阴影），背景是暗色 + 地面；开阴影只会给参考物加暗斑，
-- 增加与粒子无关的变量。键写全的理由同 qa/configs/analytic：缺文件 = 回落交付形态，
-- 「我关掉了它」与「恰好默认关」在归因上不是同一件事。
return {
    mode = "none",
    izb = { on = false },
}
