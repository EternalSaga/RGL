--!role config engine
-- VFX 验收场景的渲染图：**显式 preset = "builtin_deferred"（plan base）**。
--
-- vfx 的三枚 pass 由 Lua plan（kdx/data/plans/vfx_plan.lua）挂进内建图（门 = runtime.lua
-- 的 vfx.enabled）：vfx_copy → vfx_sim → vfx_draw，最后把色消费者 redirect 到 vfx_out。
-- 本目录不需要自定义图形态（那是 VFX 的 P2 判据，另有 golden）；这里验证的是「内建图 +
-- 真实效果数据 + 真机渲染」这条验收链。
return { preset = "builtin_deferred" }
