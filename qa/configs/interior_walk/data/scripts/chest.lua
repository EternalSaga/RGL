--!role experimental script entity
-- 每实体脚本样本：挂在宝箱 placement 上，按 E 由实体脚本切换开/关动画并发语义事件。
local open = {}
return {
    on_start = function(id) end,
    on_interact = function(id)
        open[id] = not open[id]
        local clip = open[id] and "open" or "close"
        local ok, err = self_animation(clip, false)
        if not ok then
            log("chest.lua: self_animation 失败 code=" .. tostring(err))
        end
        emit_event("entity.chest_toggled")
    end,
}
