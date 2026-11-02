-- transparent_gi 场景（债-181）：透明段「吃 GI」的常驻颜色判据靶。
--
-- 几何事实全部来自 `tools/qa_scenes.py` 的 `scene_transparent_gi()`；本文件只给运行期
-- 载荷（环境 / 直射光 / 后处理钉死项），不重抄任何世界坐标或尺寸。
--
-- ## 为什么光照参数是「填充」而不是被测对象
--
-- 判据吃的是**颜色比值**：`redness(pane)/redness(ref)`。红度来自 RTGI 探针命中的
-- `baseColorFactor`（债-169：命中发射色 = 材质 baseColorFactor，**与光照无关**），
-- 所以红块不需要被照亮也能把 GI 染红。环境与直射光在这里只负责两件事：
--   ① 环境 cubemap 是 BLEND 图元的**硬前置**（透明前向 frag 要 binding 4/5）；
--   ② 同一张 HDR 是 RTGI 天空表的输入（烘焙端直接解码，**不受** intensity 缩放）。
-- 🔴 本靶的 `intensity = 0`、直射光 `intensity = 0`：旧形态板的中性底来自**暗中性 unlit
-- 背板**（见 qa_scenes.py 的 wall piece），不是 IBL。亮 IBL/直射会给 ref 条叠加中性
-- 镜面/直射项，把 ref 的红度从 ~0.79 压到 ~0.46，J2 的对比随之消失（实测）。
return {
    entities = {
        { type = "model", file = "models/transparent_gi.glb" },
    },

    -- 环境 cubemap：BLEND 硬前置 + RTGI 天空表输入。图 = tools/qa_scenes.py 同次生成的
    -- 一张**暗中性**程序化 HDR（平均辐亮度 0.05）。暗图让红块弹射在 GI 里占主导；而
    -- intensity = 0 关掉 IBL 漫反射/镜面，避免给被测面叠加中性项（中性底由 unlit 背板给）。
    environment = {
        hdr = "env/transparent_gi_dim.hdr",
        hdr_size = 2048,
        intensity = 0.0,
    },

    -- 直射光归零：它会给墙与板同时加一大笔中性光，把 GI 的红色比值冲淡（实测 intensity=6
    -- 时红度全部回到 1/3）。本靶的被测项是间接光的颜色，不需要直射项。
    light = {
        direction = { 0.35, -0.55, -0.75 },
        color = { 1.0, 1.0, 1.0 },
        intensity = 0.0,
        ambient = { 0.0, 0.0, 0.0 },
    },

    spin = false,       -- 🔴 承重：转起来 ⟹ 板/墙的屏幕 footprint 逐帧漂，区域归因作废
    cube = false,
    exposure = 1.0,     -- 中性曝光；本靶不预测像素绝对值
    -- AO 钉死关（恒等旁路）：AO 乘在 IBL 漫反射上，会改变「旧形态的中性底有多亮」，
    -- 从而改变 1−alpha 那条闭式的稀释量。关掉它 = 少一个与判据无关的乘子。
    ao = { strength = 0.0, in_lighting = true },

    -- 湿面调制钉死关（同 blend_lit）：它按粗糙度改写 albedo/粗糙度端点，会污染区域颜色。
    wet = {
        strength = 0.0,
    },
}
