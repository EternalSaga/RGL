-- 场景配置（启动时加载，字段均可选，缺省回落默认值）
-- model 为空字符串 = 不加载模型，仅渲染 cube
-- pipelines 每条: name（管线表条目名）+ mesh/frag 的 SPV 相对路径（相对 build/rgl/）
return {
    -- model = "models/grass_variations.glb",  -- 快速排查模型（4 primitive / 1 张内嵌 PNG，全 BLEND）
    -- model = "models/castle_of_loarre.glb",  -- Loarre 城堡：11 primitive / 1 纹理，包围球 center=(-3.4,0.6,17.7) r=59.7
    -- model = "models/kyoto_fushimi_inari_taisha_temple.glb",  -- 伏见稻荷大社：18 primitive / 3 纹理，包围球 center≈(0,0,0) r=73.3
    model = "models/bistro_exterior.glb",  -- Phase 7 D1 测试主场景。它的**资产固有事实**
                                           -- （primitive/材质计数、包围球、单位修正、材质风格
                                           -- 登记）全在同名 sidecar models/bistro_exterior.rgl.lua，
                                           -- 本文件不抄（抄一份 = 第二个会漂的副本，债-161）

    -- Phase 6 批次 5：entities 列表（非空 = 权威场景构成，覆盖 model/cube 旧字段；
    -- 缺省 = 由旧字段合成，行为不变）。type = "model"（file 必填）| "cube"；
    -- position/rotation(欧拉角度 X→Y→Z)/scale(均匀) 全可选，缺省 identity。
    -- scale = **实例缩放**（债-161 批 B 归位）：bistro 的厘米单位修正不是实例属性，
    -- 住 models/bistro_exterior.rgl.lua 的 asset.unitScale = 0.01，两者经 applyUnitScale 相乘
    -- （无 sidecar 的资产 = 1.0 ⟹ 逐位不变）。
    entities = {
        { type = "model", file = "models/bistro_exterior.glb" },
    },

    -- Phase 6 批次 5：entities 列表（非空 = 权威场景构成，覆盖 model/cube 旧字段；
    -- 缺省 = 由旧字段合成，行为不变）。type = "model"（file 必填）| "cube"；
    -- position/rotation(欧拉角度 X→Y→Z)/scale(均匀) 全可选，缺省 identity
    -- entities = {
    --     { type = "model", file = "models/kyoto_fushimi_inari_taisha_temple.glb" },
    --     { type = "model", file = "models/grass_variations.glb", position = { 47.3, 0, -169.3 }, rotation = { 0, 174.6, 0 }, scale = 0.32 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 163.0, 0, 0.5 }, rotation = { 0, 169.3, 0 }, scale = 0.44 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -119.9, 0, 122.7 }, rotation = { 0, 98.2, 0 }, scale = 0.45 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -18.1, 0, -142.0 }, rotation = { 0, 193.8, 0 }, scale = 0.42 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 54.1, 0, 144.5 }, rotation = { 0, 289.8, 0 }, scale = 0.32 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 54.2, 0, -155.7 }, rotation = { 0, 303.9, 0 }, scale = 0.33 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 145.1, 0, 96.1 }, rotation = { 0, 289.7, 0 }, scale = 0.36 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 104.6, 0, 69.9 }, rotation = { 0, 228.6, 0 }, scale = 0.32 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 149.8, 0, -47.2 }, rotation = { 0, 72.3, 0 }, scale = 0.41 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -118.0, 0, 142.0 }, rotation = { 0, 327.4, 0 }, scale = 0.38 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -102.0, 0, -130.8 }, rotation = { 0, 290.0, 0 }, scale = 0.49 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 136.7, 0, 24.7 }, rotation = { 0, 216.6, 0 }, scale = 0.33 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -99.3, 0, -62.3 }, rotation = { 0, 316.8, 0 }, scale = 0.38 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 121.0, 0, 109.2 }, rotation = { 0, 112.4, 0 }, scale = 0.3 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -120.4, 0, 12.3 }, rotation = { 0, 75.6, 0 }, scale = 0.47 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -35.5, 0, -105.2 }, rotation = { 0, 280.1, 0 }, scale = 0.25 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -90.8, 0, 158.2 }, rotation = { 0, 223.3, 0 }, scale = 0.33 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -101.3, 0, 98.3 }, rotation = { 0, 45.7, 0 }, scale = 0.5 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 135.7, 0, 47.7 }, rotation = { 0, 268.7, 0 }, scale = 0.35 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 128.7, 0, -15.5 }, rotation = { 0, 352.5, 0 }, scale = 0.47 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -87.1, 0, -158.9 }, rotation = { 0, 161.0, 0 }, scale = 0.46 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 43.2, 0, -145.0 }, rotation = { 0, 169.5, 0 }, scale = 0.43 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -98.3, 0, 63.2 }, rotation = { 0, 268.7, 0 }, scale = 0.32 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -172.2, 0, 13.4 }, rotation = { 0, 62.0, 0 }, scale = 0.26 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 112.2, 0, 110.1 }, rotation = { 0, 130.0, 0 }, scale = 0.31 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -175.7, 0, 55.2 }, rotation = { 0, 91.7, 0 }, scale = 0.35 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 115.4, 0, -109.3 }, rotation = { 0, 96.5, 0 }, scale = 0.37 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -120.3, 0, 16.3 }, rotation = { 0, 135.9, 0 }, scale = 0.33 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 45.8, 0, -127.9 }, rotation = { 0, 237.3, 0 }, scale = 0.49 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 124.0, 0, -65.1 }, rotation = { 0, 217.1, 0 }, scale = 0.33 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -119.6, 0, 88.9 }, rotation = { 0, 285.6, 0 }, scale = 0.48 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -28.0, 0, 106.9 }, rotation = { 0, 161.8, 0 }, scale = 0.26 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 168.8, 0, 32.3 }, rotation = { 0, 40.4, 0 }, scale = 0.43 },
    -- { type = "model", file = "models/grass_variations.glb", position = { -119.8, 0, 141.1 }, rotation = { 0, 307.3, 0 }, scale = 0.27 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 65.5, 0, 173.9 }, rotation = { 0, 220.8, 0 }, scale = 0.36 },
    -- { type = "model", file = "models/grass_variations.glb", position = { 35.3, 0, -171.5 }, rotation = { 0, 177.0, 0 }, scale = 0.37 },
    -- },

    -- 4K 黑屏 UAF 复验（2026-08-28）：真实 4K 纹理（非合成 TEXTURE_FORCE_SIZE）+ 目标 <2048（llm 1280x720）
    -- = §十 4K 黑屏的精确配置；master（TexturePool 生命周期已修）上复跑，黑 = 独立内核问题，正常 = §十 定性改写为 UAF
    -- model = "models/transparent.glb",  -- Phase 5 透明排序测试（无纹理，4 primitive：2 OPAQUE + 2 BLEND α=0.25）
    pipelines = {
        {
            name = "cube",
            mesh = "generated_shaders/cube.mesh.spv",
            frag = "generated_shaders/cube.frag.spv",
        },
        {
            name = "deferred_geometry_vegetation",
            mesh = "generated_shaders/model.mesh.spv",  -- Phase 8 批次 F：植被 deferred 几何变体（class 1 → emissive.a）
            frag = "generated_shaders/deferred_geometry_vegetation.frag.spv",
        },
        {
            name = "deferred_geometry_light",
            mesh = "generated_shaders/model.mesh.spv",  -- Phase 8 批次 F：光源 deferred 几何变体（class 2 → emissive.a）
            frag = "generated_shaders/deferred_geometry_light.frag.spv",
        },
        {
            name = "deferred_geometry_unlit",
            mesh = "generated_shaders/model.mesh.spv",  -- class 3 → emissive.a：unlit 本色（KHR_materials_unlit；2026-10-18 补 D1 破口）
            frag = "generated_shaders/deferred_geometry_unlit.frag.spv",
        },
    },
    -- forward 规格（model/model_pbr/model_phong/model_pbr_ibl/model_vegetation/model_light）、
    -- skybox 规格与 styles 表已随图变体收敛刀②.2 删除（docs/archive/图变体收敛_plan.md §5）。
    -- 本段非空 = 整表覆盖 C++ 默认集；deferred_geometry 本体与 transparent 族四条经 findSpec 的
    -- C++ 回落词表（kMeshFragSpecs）命中，不必在此列出。

    -- 材质风格（deferred_styles 的键）的第一来源 = **资产 sidecar 的精确名登记**：
    -- models/<name>.rgl.lua 的 materials 段，装载期并进图元（GltfPrimitive::style，债-161）。
    -- bistro 的 22 条（12 light + 10 vegetation，按实测全量枚举）已登记进它的 sidecar，
    -- 本块随之删除；C++ 默认集也一并清空 ⟹ 出厂态回落面为空。
    -- material_styles 保留为**未登记资产的兜底**（有序首个命中；命中会被装载期审计一次一个
    -- 材质名点名，pattern 表清零即删）。写它 = 靠材质名子串猜分类，能登记就别回落。
    -- ⚠ light.frag 的 isLamp 分支（×1/4 自发光电平，取值已裁 → 债-131）入口 = 风格键 "light"，
    --   现在吃的是登记，不再是名字猜测。
    -- Phase 8 批次 F：风格→deferred 路线规格名（未列风格回落 deferred_geometry 本体；
    -- 变体把类别写进 G-buffer emissive.a，light pass 按类分支——当年对齐的是 forward 专属
    -- 视觉（历史对偶，forward 已随刀②.2 删除）。
    -- ⚠ unlit 2026-10-18 起**必须在榜**：KHR_materials_unlit 材质回落 deferred_geometry
    --   = 被静默当 PBR 打光（D1 破口，aa-coverage 电平自检实测抓出，见类 3 变体头注）
    deferred_styles = {
        unlit = "deferred_geometry_unlit",
        vegetation = "deferred_geometry_vegetation",
        light = "deferred_geometry_light",
    },
    -- 透明混合管线刀1（docs/透明混合管线_plan.md §1-3）：**同一批风格键**在透明族里的落点。
    -- 为什么两张表而不是一条命名约定：约定 = 靠字符串猜的第二个真相源，加风格/改名时没有
    -- 任何东西替你核对两族是否同数；表是显式的，缺哪一格回落哪一格写在 resolvePipelineSpecName。
    -- 分工：材质名经 sidecar 登记（未登记时 material_styles 兜底）得**风格键**，
    -- alphaMode=="BLEND" 决定查**哪张表**
    --（blend 图元永不查 deferred_styles —— 透明 pass 只挂一张色附件，5-MRT 条目画进去是
    -- VVL 才炸的形态），风格键决定族内哪一支。pbr 不上榜 = 两族的回落值本身。
    transparent_styles = {
        unlit = "transparent_unlit",
        vegetation = "transparent_vegetation",
        light = "transparent_light",
    },

    -- Phase 5.5 环境 cubemap（缺段 = 不启用）。faces 按 Vulkan 层序 0-5 = (+X,−X,+Y,−Y,+Z,−Z)
    -- 排列，素材面顺序定案表见 git:phase5_5_plan.md（rainbow 方案 B：ft,bk,up,dn,rt,lf；
    -- nightSky 层序 = 1,3,5,6,2,4）。intensity 进 scene data @48（deferred 的天穹总闸 =
    -- intensity，=0 连天穹一起关；原 skybox 背景天穹开关已随刀②.2 删除）。
    -- Phase 8 批次 ②b：hdr 非空 = 优先走 Radiance .hdr 环境（CPU 等距柱状→RGBA16F cubemap
    -- 重投影，官方 Bistro 素材 san_giuseppe_bridge）；素材 gitignore，文件缺失自动告警回落
    -- faces PNG 路径。hdr_size = 重投影面边长（2 的幂，默认 2048）。
    -- intensity：官方 Falcor 配方为 10，但那是对其 irradiance 卷积归一后的校准值；本工程
    -- 简化 IBL 直接采 cubemap top-mip 平均（env 线性均值本就 ≈0.56），×10 必过曝。实测
    -- 1.0 时 forward/deferred 建筑与背景曝光正常（docs/archive/phase8_plan.md ②b/③a 记录）。
    environment = {
        hdr = "env/night_sky_2k.hdr",  -- DI 测试：GI 烘焙的天空表也用夜景（强度仍 0 = 不显示）
        hdr_size = 2048,
        dir = "skybox/rainbow",
        faces = { "rainbow_ft.png", "rainbow_bk.png", "rainbow_up.png",
                  "rainbow_dn.png", "rainbow_rt.png", "rainbow_lf.png" },
        intensity = 0.0,      -- ReSTIR DI 测试: 环境关（④a 后 = SH 卷积全量天空辐照，p50≈4 的天空 π 卷积
                              -- ≈13；1.0 时天光 ≈14× 太阳光 = 影面全蓝，故历史一度压到 0.2）。
                              -- **2026-09-29 按"同材质阴影/受光比"重标定回 1.0**：0.2 时阴影面
                              -- 只有受光的 0.2%（线性域）——墙面 albedo 浅灰 150 却渲成 p50=13，
                              -- 即"楼房背光面过暗"的根因。户外散射光合理带 0.03~0.10，
                              -- 1.0 实测 0.037，1.3 起过曝。IBL 通路本身无故障（env 响应单调线性）。
        -- 债-175 量具（受控偏差注入）：环境 radiance SH9 的三带增益 { l0, l1, l2 }。
        -- 默认全 1 = 恒等 = 出厂画面逐位不变（引擎侧走恒等早退分支，一次乘法都不做）。
        -- 为什么能"缩辐亮度带 = 缩辐照度带"：scene.slang::irradianceSH 的余弦卷积是**逐带
        -- 对角**的（A = [pi, 2pi/3 x 3, pi/4 x 5]），E 的第 l 项只含 c 的第 l 项 ⟹ 乘在系数上
        -- 与乘在辐照度那一带上是同一个数。也因此这一档真实造成的辐照度相对误差 k **不等于**
        -- |g-1|（还取决于该带在总辐照度里的占比），k 由量具独立算，不由 g 推。
        -- 🔴 射程只有**漫反射 IBL**：作用点 = renderListSystem 每帧拷 irradianceSH 那一句；
        -- 天空盒背景与镜面立方图吃的是 env cubemap 资产，一个 bit 都不经过这里。
        -- 刻意作用在**每帧**而不是 env 装载期：这样它可热重载（改本文件下一帧生效 ≈0.3s/档，
        -- 不必重开进程 ≈13s/档），tools/rtgi_band_threshold.py 靠这条扫整张阶梯。
        -- 量具（只报数、不判可见性）：python3 tools/rtgi_band_threshold.py
        -- 手敲单档：--set 'scene:environment.sh_band_gain={ 1.0, 2.0, 1.0 }'
        sh_band_gain = { 1.0, 1.0, 1.0 },  -- 债-175：l0 / l1 / l2 三带增益（1.0 = 恒等）
    },

    -- ReSTIR DI 点光源测试：方向光保留在 index 0（强度 0，前向/主灯仍占位），
    -- 一盏点光在 index 1（只进 DI 数组；`fillLightData(pointLightsViaDi=true)` 会把点光
    -- 从前向数组拿走 ⟹ 不与 DI 双计）。点放在相机前方空地：验证 DI 链本身的光照/尺度；
    -- 若把点放到灯球质心，可见性射线会先打中球面/灯罩 ⟹ DI 输出≈0（代理点必须在几何外）。
    lights = {
        { type = 0, direction = { 0.5, -0.75, -0.45 }, color = { 1.0, 0.98, 0.95 }, intensity = 0.0 },
        -- 干净单灯：放在相机前方空地（不被灯罩/雨棚包住），先验证 DI 链本身的光照与尺度。
        { type = 1, position = { -4.0, 4.0, 4.8 }, color = { 1.0, 0.45, 0.15 }, intensity = 5.0, range = 30.0 },
    },

    -- Phase 5 批次 2：定向光（全字段可选回落 scene.cppm Light 默认值；世界空间）
    light = {
        direction = { 0.5, -0.75, -0.45 },  -- 照射方向（消费时归一化；从相机侧上方照）
        color = { 1.0, 0.98, 0.95 },
        intensity = 0.0,  -- ReSTIR DI 测试: 方向光关：15→12。env 抬到 1.0 后天空补光变足，太阳相对降一档
                           -- 保住对比（扫描表：sun12/env1.0/exp1.0 → 墙阴影 46、饱和 0.26%）
        ambient = { 0.0, 0.0, 0.0 },
    },

    spin = false,  -- 场景整体时间旋转（true 便于肉眼判断渲染对错；false 静止便于排查遮挡）
    -- 帧驱动 spin（诊断激励门，默认关 = 逐位今天）：spin_frame_angle ≠ 0（rad/帧）时
    -- angle = spin_frame_angle × 帧号（**纯函数**，与帧时长无关 ⟹ 跨进程可复现的帧序列，
    -- 时域判据的参考图才能与候选图逐帧对齐；dt 累积随帧时长漂 = 不可复现，
    -- tools/imgqa/temporal.cpp 头注释）。spin_axis 覆写旋转轴（默认 (0.5,1,0) = 今天；
    -- 诊断激励用绕 up 轴 yaw = {0,1,0}）。消费方 = imgqa temporal-motion。
    -- 🔴 2026-11-11：显式写出 0.0（默认关）。`just smoke --set scene:spin_frame_angle=...`
    --    要求键在文件里**恰好出现一次**；原先整行注释掉时无法用 --set 做帧确定性的
    --    motion-vector A/B（dt 累积的 `spin=true` 跨进程不可复现）。
    spin_frame_angle = 0.0,
    spin_axis = { 0.5, 1.0, 0.0 },
    cube = false,  -- 是否渲染硬编码 cube（Phase 1 遗留，原点 ±0.5，与模型互穿时建议关掉）
    exposure = 4.0,  -- ReSTIR DI 测试: 夜景曝光 曝光（ACES 前线性倍率，缺省 1.0 = 直通）。2026-09-29：1.2→1.0。
                     -- env 从 0.2 抬到 1.0 后画面整体亮度本就上来，曝光回到中性 1.0，
                     -- 避免双重提亮把全图推到过曝区（饱和像素 0.78%→0.26%）。

    -- Phase 11 批 11.4：SSAO（ambient occlusion）施加强度。ao pass（state="ao"）读深度
    -- 重建世界坐标算**可见度**（1 = 通透）写 r8_unorm RT，tonemap 以 lerp(1, ao, strength)
    -- 在曝光前相乘。strength = 0 → 逐位旁路（实测三个 shader 版本间 strength=0 截图 sha256
    -- 相同 = BIT-IDENTICAL 基线成立）；0..1 之间连续可调。
    -- 0.5 = 2026-09-29 Bistro 外景 look-dev 值：灌木体块/雨篷接触/踏板车接地的分离感出来
    -- 而不过火（1.0 时深色立面与灌木被压得太死）。
    -- 半径/采样数/增益等**形状**参数是 ao.frag.slang 内的常量（look-dev 值），不走配置。
    -- 🔴 2026-11-06：**施加点不在这块里**（原 `in_lighting` 布尔已删）。施加点由「走哪条 AO 通道」
    --   决定，而通道是**图形态**，归 runtime.lua 的 `ao.mode`（ssao → 乘 IBL 漫反射 /
    --   rtao → 乘 GI 间接漫反射）。留在本块的两个真相源就是债-184 的病灶：`in_lighting=true`
    --   的 AO 只乘 IBL 漫反射，而出厂 `rtgi.enabled=true` 把那一项整项置 0 ⟹ AO 对成片零贡献。
    ao = {
        strength = 0.5,
    },

    -- 批 12.6 TAA 时域抗锯齿的**调参**块。批 14.6：**开关不在本文件**——「TAA 在不在图里」
    -- 是图形态问题，收进 runtime.lua 的 `aa` 三态（选 "taa" = decorateTaaPass 进图，比
    -- 「pass 常驻 + shader 旁路」更强的逐位不变，因为连 jitter 注入与一次全屏 blit 都不发生；
    -- 改选路要重启）。本块只剩调参：缺段 = 全默认。
    --
    -- 2026-10-03 曾拍板默认开，**当天实测后撤回**。两条账（本机 = AMD Radeon 8060S /
    -- RADV STRIX_HALO，bistro 1280x720 headless，同构建同会话 A/B；数字绑机器）：
    -- ① 性能不是障碍：frame p50 26.72 → 27.06ms（+0.335ms = +1.3%），gpu.frame 仅
    --    +0.064ms（GPU 侧几乎免费），代价全在 CPU record（+0.42ms，新增 zone 只有
    --    taa_commit blit）；该机 CPU-bound 余量 16.2ms。
    -- ② 画质**不合格**（真实场景首测；此前判据全跑在合成靶 + env 关闭上，外推失败）：
    --    · **震**：静止场景 TAA 关逐帧 15/15 对逐位相同，开则逐帧平均 |Δ| 2.36/255、
    --      57% 像素每帧在变（用户肉眼 = "地震"）。不是 AO（ao.strength=0 只降到 2.20）、
    --      不是随帧漂移（8 帧 vs 150 帧 −48.5% vs −49.5%）。
    --    · **糊且糊过头**：梯度能量 −49.2%。用 `feedback=1.0` 连拍 16 帧取平均构造出
    --      **理想 16 相位超采样**作独立参考——它只该糊 −24.2%，实测 TAA 糊 −49.2%
    --      （梯度比 0.671）⟹ **比自身应收敛到的结果还糊 1.5 倍**，多出来的不是抗锯齿代价。
    --    · 合成靶的 √16=4.00× 抑制在真实场景只有 2.22×（不同算子，不直接对标，但方向一致）。
    --    · 消融：`jitter_scale=0` 时糊只剩 −3.4% ⟹ 代价随抖动幅度而来。
    --    · 已修（2026-10-03）：**历史重采样复利糊化**——历史就是累积图，每帧一次双线性
    --      重采样 = 老贡献被反复低通。改精确 4×4 Catmull-Rom 后糊度对历史年龄的依赖**消失**
    --      （feedback 0.12/0.02：−49.7/−57.0% → −32.4/−32.4%），出厂值 −49.7% → −32.4%。
    --    · **仍在震**（CR 后逐帧 |Δ| 反升到 4.0/255）：主因是**输出本就长在抖动空间**
    --      ——out_t = O_t(uv − jitter_t)，整幅图随 jitter 相位每帧平移 ≤1px，植被类高频
    --      场景下这就是"地震"。⚠ 曾据「实机/软件EMA = 8.66×」判为多余机制，**该参考无效**
    --      （软件 EMA 在未抖基空间累积，引擎在抖动空间，不是同一个量）；已撤回。
    --      ✅ 2026-10-03 批 13.1d **该机制已用绝对口径独立证实**（不再是推测）：见下面
    --      「整幅游动 = 机制不是 bug」那条与 docs/archive/phase13_plan.md §1.9。
    --    · 次因 = resolve 端零锐化补偿（sharpen/unsharp 零命中），只能解释部分糊、不解释震。
    -- 开的前置 = phase13 批 13.1（判据 = 上面那条「理想 N 相位平均」参考）+ 13.3。
    --
    -- 2026-10-03 批 13.1c/d 实测更新（两条根因，全案见 docs/archive/phase13_plan.md §1.8/§1.9）：
    --  · 「边缘闪烁」= **Catmull-Rom 历史核写成奇函数**（三次项 a³ 应为 |a|³）⟹ t=0 权重
    --    (0,1,−3,8)、Σ=6 ⟹ 2D 直流增益 36× ⟹ 历史被 saturate 顶界后 AABB 判越界 ⟹ 98.3% 像素
    --    每帧拒收历史 = 输出退化单帧。**已修**（判据 = imgqa taa-swim 的 temporal-identity：
    --    零抖动 + 静止 ⟹ TAA 开必须等价于关；修复前离零抖动基图 1.337/255，修复后 0.016）。
    --  · 「整幅游动」= **机制不是 bug**：输出在抖动空间，out_t(uv) = F(uv − jitter_t) ⟹ 整幅
    --    画面随抖动相位平移。实测现行工作点相邻帧游动 **0.717px 均值 / 1.051px 最大**（闭式期望
    --    0.667px），且 feedback=1（完全不累积）时 0.674px ⟹ **时域累积压不掉它**。
    --    已消（2026-10-04 批 13.2）：`base_space = true`（默认）把偏移折进 tonemap 采样坐标，
    --    输出落回基网格，实测游动 0.643 → **0.060px**（判据 `imgqa taa-swim` 的 temporal-base-space）。
    --  · 口径更正（2026-10-04，此前本注释方向写反）：**图像内容位移 c_t = jitter_scale·(+jx, −jy)**
    --    （glm 列主序 `proj[2][0]` = clip.x 的 v.z 系数 + clip.w=−v.z 翻号 ⟹ Δndc=+2j/W；y 被
    --    负高视口再翻一次）。探针 `jitterDeltaPx` 返回的是 **−c_t**（`freeShift` 口径，模长一致
    --    所以历次读数不受影响）。裁决依据 = 门开态游动归零（符号若反会**翻倍**到 ~1.33px）。
    --  · ⚠ **批 13.5：上面「已消」只消了显示那一半，`base_space` 语义已改义**。
    --    13.2 把偏移折进 tonemap ⟹ 输出落回基网格，但**历史仍住抖动空间** ⟹ 累积内部每帧按
    --    `δ_t = c_t − c_{t−1}`（闭式 0.667px）亚像素重采样历史 ⟹ 静止机位仍有「**固定频率
    --    （= 抖动周期 16）+ 固定位置（边缘）**」的 shimmer（实测交付相邻帧 9.07% 像素 >2LSB，
    --    且 lag-16 同相位逐位相同 ⟹ 变化 100% 由相位索引决定）。
    --    13.5 = 把 un-jitter **前移到 taa pass 输入侧** + 历史采样修正 c_{t−1} ⟹ 累积发生在
    --    基空间 ⟹ 静止机位历史**点采样零重采样**。tonemap 侧偏移已删（留着 = 双重 un-jitter）。
    --    `base_space` 现义 = **基空间累积开关**（门关 = 改前的 `base_space=false` 形态，
    --    同构建可 A/B）。全案 → `docs/archive/taa_history_space_plan.md`。
    -- 2026-10-05 补记：**默认关的现行真实理由 = BIT-IDENTICAL 可预测性，不是画质。**
    -- 上面那两条画质账（震 / 糊 −49.2%）已在 13.1c/d · 13.1e · 13.2 · 13.5 修到游动 0.060px，
    -- "画质不合格"这个理由**已经不成立**，留着会让人去修一个修好的东西。真卡点是：TAA 开 =
    -- 抖动相位每帧变 ⟹ 「单帧 vs 固定基准」的位比必然失效。
    -- 2026-10-09 更正（用户口径 + 实测）：**这条卡点不是待解的债，是终点**。曾记"三个位级出口
    -- 实测都在（① lag-16 同相位逐位相同 ⇒ 序列可位比 / ② temporal-identity 恒等式门 /
    -- ③ 预热无关性）"，其中 ① 落地成 `just regress burst --lag 16` 后**实测判红**：同相位仍差
    -- 1-2 像素 / 恰 1 LSB（跨进程亦然）⟹ 原"逐位相同"是从残差指标（0.0064 / >2LSB 0.000%）
    -- 推断的，**残差 ≠ 位比**。而带时域历史的档本来就不该立位比闸门——对时域抗锯齿做
    -- bit-identical 无意义，要测时域行为走 imgqa 统计判据。⟹ **别再拿"序列可位比"当 TAA
    -- 转正的前提**。唯一还站得住的是 ②：它是**恒等式测试**（jitter_scale=0 + feedback=1 ⟹
    -- 开必须=关），不是位比；真要动 TAA 时先把它做成基准。SSIM/PSNR 仍按总账 §3 否决。
    taa = {
        -- feedback = 0.01,        -- 本帧权重（taa.frag: lerp(clipped, cur, x) ⟹ **调小 =
        --                             -- 更信历史**；0.01 ⇒ 等效累积窗 ≈100 帧）。原 static
        --                             -- boost 的静止地板现在是**唯一档位**（boost 机制已删）。
        --                             -- 扫档依据 → rgl/scene_config.cppm `taaFeedback` 注释。
        -- jitter_scale = 1.0,     -- 抖动幅度倍率，1 = ±0.5px
        -- motion_compensation = true,  -- prevSpin 刚体重投影（关 = 纯相机重投影）
        -- reprojection = true,      -- 重投影消融门（诊断，默认开 = 逐位今天）：关 = 历史按
        --                             -- 「同基位置」采样（prevViewProj := 本帧矩阵 + 位移清零
        --                             -- + motion 单位阵）。相机运动激励下读数必须显著变差
        --                             -- （imgqa temporal-motion 的 M3）；静止机位下关与不关逐位相同。
        --                             -- ⚠ 与 motion_compensation 的分工：那条只关 prevSpin 场景旋转
        --                             -- 补偿（相机不动时是恒等阵 = 消融无效），本条关相机重投影本身。
        -- diag_reject = false,      -- 历史拒收诊断门（默认关）：开 = taa.frag 把逐像素「历史怎么了」
        --                             -- 码编进 taa_out 的 alpha（0 收下 / 0.25 盒裁剪 / 0.5 盒拒收 /
        --                             -- 0.75 重投影拒收 / 1 无历史），RGB 逐位不变。回读 =
        --                             -- POST /shot {"attachment":"taa_out"}（消费方 = imgqa temporal-motion）。
        -- ── 历史裁剪消融门（批 13.11，默认 clip_mode=0 = **逐位今天**）──
        -- 根因（`git:调试历史` 2026-10-06 实测）：`clipToAabb` 在 **blend 之前**替换历史，而混合是
        -- `lerp(clipped, cur, α)` ⟹ **一次裁剪 = 一次历史重置**（clipped 的权重是 1−α）。1px 高对比
        -- 细线的 box5 在 16 个抖动相位间**双峰**（有杆 / 没杆）⟹「历史是否被重置」由相位决定
        -- ⟹ 相位依赖方差以 100% 权重注入输出。用户机位实测：盒裁剪 6.60% 帧均面积扛 **97.8%**
        -- 残余质量（`塌回 centroid` 恰 0.00%），抑制比 ρ = 0.2501 vs 闭式 0.0827。
        -- 上面那句「唯一保护 = 既有邻域盒裁剪」因此是**双刃**：它既是鬼影的唯一保护，也是静止
        -- 闪烁的主要来源——所以本门是**消融/修法实验位**，不是给用户调画质用的。
        clip_mode = 13,             -- ★ **开 TAA 时的交付档位（批 14.5 转正）** = 13「α 也吃 gate」。
        --   ⚠ 措辞纪律（`docs/archive/phase13_plan.md` §红线B 已澄清，别再写"交付默认"）：本键**不是**
        --   交付默认——出厂 `aa = "off"`（批 14.6 三态），**TAA 至今没有默认开**，卡点是位级基准
        --   不是画质（而 2026-10-09 已裁定：带时域历史的档**不做位比**，见上面那段更正）。说"交付态"要么指**出厂默认（TAA 关）**，要么指**开 TAA 时的那套配置**。
        --   转正判据（债-69 / 批 13.15b，`temporal-tail-step-arm13-fixes`）：臂 11 在去遮挡处
        --   **比现行盒更鬼**（AUC 1.169 > 1，只加了"记忆"而"遗忘"那条线一直没人接），臂 13 把鬼影
        --   AUC 1.073→0.011（好 79×）。机制 = 去遮挡**就发生在 `motion` 大的那一帧** ⟹ gate=0
        --   ⟹ α_eff=1 ⟹ 历史当场冲掉。
        --   ✅ **转正的像素代价 = 零（2026-10-09 实测，不是推理）**：红线 A（出厂默认 `fdece9d0…`）
        --   与红线 B（开 TAA + 本档位 `360ce0d2…`）**两条都逐位不变 ⟹ 无需重立基线**。原因 = 静止
        --   机位 + 抖动下 Halton 相邻帧差 ≤ 1px ⟹ `gate = saturate(2 − motion) = 1` ⟹ `1 − gate`
        --   恰为 `+0` ⟹ `α_eff ≡ α_long` 精确。批 13.15b 当时只敢说"物理上是零（≪1 LSB），但
        --   『逐位』二字不成立"——截图实测把它坐实到了逐位。阳性对照 `clip_mode = 0` = `37b6a5f2…`
        --   ≠ 上两者 ⟹ 档位键在截图流程里确实生效，本条不是空立。
        --   判据：静止机位下与臂 8 **逐位相同**（可证明，非测量）⟹ 闪烁 ρ 0.0814（六机位 + 合成靶
        --   全覆盖）；鬼影 frac 0.342 vs 臂 8/10 的 0.647（**低 47%**）且尾会散。→ `git:调试历史` 批 13.13
        --   消融参照（改回这些值做实验）：0 硬盒 / 1 关盒 / 2 扩1.5× / 3 box9 / 4 软裁剪 / 5 扩K× / 6 信任门
        --                           -- 7 luma 记忆（🔴 自带极限环）/ 8 mem 门控软裁剪（🔴 鬼影否决）
        --                           -- 9 mem 接受 + ext 斜率（🔴 债-62 结案：单标量接受域无解）
        --                           -- 10 臂 8 接受域 + **α 交还逐像素证据**（🔴 鬼影反而更糟：场景
        --                             转动时 ext 撑大 mem ⟹ w 塌 0 ⟹ α 耦合恰好失效）
        --                           -- 11 **记忆挂重投影位移**（**上一版**交付档，批 13.13 定稿，批 14.5
        --                             起由 13 接替；静止机位下 motion **恰为 0** ⟹
        --                             gate=1 ⟹ 与臂 8 逐位相同（这条可证明）；motion≥2 记忆清零=臂 0 的
        --                             无记忆硬盒。🔴 旧措辞「motion≤1 由抖动调度推」**已收回**=保守选择
        --                             非导出量；🔴 每帧位移 ≠ 整窗累积位移 ⟹ 慢速运动是已知洞）
        --                           -- 13 = **当前档位** = 臂 11 的记忆 + **α 也吃 gate**：
        --                             `α_eff = α_long + (α_short − α_long)·(1 − gate)`，α_short = 1.0
        --                             复用已接线的 `clipCtl.z` ⟹ **零新常数**（不是又一个调出来的旋钮）。
        --                             ⚠ 如实记代价：`motion ≥ 2px` 期间 gate=0 ⟹ α_eff=1 ⟹ **TAA 不提供
        --                             抗锯齿**（那是"让开的内容必须回得来"的另一侧，不是免费的）
        -- clip_soft = 1.0,          -- mode=4→λ · mode=5→扩盒倍数 K · mode=6→γ_up 覆盖 · mode=7~11→decay
        --   （mode=7/8/9 的 0 = 用**推导值 1 − 1/16**：记忆覆盖一整个抖动周期 = 全体相位的支撑集）
        --   （**无量纲**）。弹簧不是墙：单个相位的误判只能搬动 λ 份历史，而真鬼影仍收敛、只慢 1/λ 帧。
        --   ⚠ 选值安全线：鬼影衰减 ≈ 1/λ 帧 vs 累积窗 ≈ 1/α 帧 ⟹ **λ < α 时盒不再是鬼影刹车**
        --   （那时鬼影由混合决定 = 债-49 风险区）。判据消费方 = `imgqa temporal-residual --clip`。
        -- 首轮 A/B 实测（2026-10-06，brickfence）：关盒 ρ = 0.0804 vs 闭式 ρ* = 0.0827（偏 0.97×）
        -- ⟹ 拿掉裁剪后 TAA **精确**按 EMA 闭式工作；而绕 centroid 扩 1.5× 与 box9 几乎无效
        -- （ρ 只从 0.2501 到 0.22/0.21）⟹ 被夹的历史不是「差一点出盒」而是**出盒很远**：高频细节上
        -- 5 抽头空间盒的尺度远小于累积历史的时域变化量。所以「把盒放大一点」这条路已被证伪，
        -- 需要的是让盒**记住近几帧出现过什么**（时域），不是把空间邻域撑大。
        -- mode=6 **历史信任门**（当前主推修法）：把「本位置最近有多常通过本测试」存进 taa_out.a
        -- （既有 taa_out→taa_hist blit 携带 ⟹ 零新附件），按 lerp(hist, hardClip, 1−trust) 调校
        -- 裁剪咬合深度。γ_up = 1/16（= **抖动周期**：相位没走完一个周期无从估计误报率）、
        -- γ_dn = 0.5（≈2 帧塌，须远快于最短累积窗 1/α，否则鬼影先于保护出现）。
        -- 为什么通用：单帧信息**原理上**分不开「合法亚像素细线」与「陈旧历史」（单帧里逐字节
        -- 同形）⟹ 只能引入时域状态；而"最近多常通过本测试"就是本测试自己的误报率，与场景无关。
        -- ⚠ 与 diag_reject **互斥**（抢同一个 alpha）：diag 开时信任门失效、退化成 mode 0。
    },
}
