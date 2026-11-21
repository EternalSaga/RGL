-- configs/runtime.lua — 运行/窗口模式（2026-09-08 起环境变量全面转配置）
-- 全部字段可选，缺文件/缺段 = 回落默认（交互窗 800x600）。
-- 注：驱动级 env（VK_DRIVER_FILES / prime offload）不在此列——由 Justfile run-* 配方注入，
-- 非应用配置。Mesa ≥26.2.3 起 RADV 无需 RADV_EXPERIMENTAL。
return {
    -- headless：VK_EXT_headless_surface，脱 SDL/compositor（CI/agent 冒烟/截图）
    headless = false,
    headless_size = { 1280, 720 },

    -- 交互窗尺寸（headless 用 headless_size，此值不参与）
    win_size = { 800, 600 },
    -- render_scale（Phase 14 批 14.3）：内部渲染分辨率倍率 = 渲染网格 / 窗口像素。
    --   1.0  = 默认，渲染网格与后缓冲逐像素相同（**交付路径逐位不变**）
    --   0.75 / 0.5 = 内部按 3/4、1/2 分辨率渲染，由 tonemap pass 采样 scene_hdr 时
    --                线性放大到窗口（该 pass 是全屏大三角 + linear sampler，归一化 uv
    --                采样 ⟹ 放大免费，没有额外的 pass 或 RT）
    -- 合法区间 [0.25, 1.0]（越界 = 钳制 + warn，非有限值 = 回落 1.0；上限不给 >1 是
    -- 因为超采样没有任何批次需要，留着只会多一条永不被测的路径）。
    -- **创建期量**：RT / 深度图按它分配，改它要走重启，热重载不生效。
    -- 与 imgui / 点选 / 鼠标**无关**（那些恒在窗口像素空间）。
    -- 与债-37 的 Wayland 分数缩放正交：那条管「逻辑点 → 窗口像素」，本键管「窗口像素 → 渲染像素」。
    -- 生效现场看启动日志 "render scale = ... → render WxH (swapchain WxH)"。
    render_scale = 1.0,

    -- ── 批 14.6：抗锯齿三态开关——「谁做抗锯齿」是**一个槽位**，不是两个布尔 ──
    --   "off" = 出厂默认：无 TAA 无 FSR（**红线 A 那张图** `fdece9d0…`，逐位不变回归基准）
    --   "fsr" = FSR3-upscaler 做抗锯齿（vendor context + 图外 compute + 四张私有图；
    --           隐含打开逐像素速度场——velocity 由本键派生，**不再是独立配置键**
    --           （债-129 S2.5-C 撤并，旧 velocity_field 键已删）；调参在下面 `fsr` 块里）
    --   "taa" = 自研 TAA 做抗锯齿（图形态开关；原 scene.lua 的 taa.enabled 键已删，
    --           调参留在 scene.lua 的 `taa` 块：clip_mode / feedback / jitter_scale / …）
    -- 缺键 = "off"。未知值 = **启动 fail-fast**（present_mode 的既有纪律，不静默回落：
    -- 回落的失效形态 = 你以为开着抗锯齿在量图、其实跑在关档，而画面只是"糊了一点"）。
    -- 为什么是三态互斥而不是两个布尔（拍板记录）：两个布尔的失效形态 = 「两个都开然后
    -- 引擎静默关掉一个」（旧 resolveFsrTemporal 强制 FSR 时域关，配置里却还写着 true）
    -- ——申报值与生效值分家，看配置会以为开着；三态让这种写法**结构上不存在**。
    -- 生效现场看启动日志 "fsr temporal: …" / "taa (RGBA16F): …" / "FsrUpscaler: context 就绪"；
    -- 速度场生效现场 = "velocity (RGBA16F, 像素单位 prev−cur): WxH slot N"（仅 aa="fsr" 时出现）。
    aa = "off",

    -- FSR 自己的调参（批 14.6 收块：原扁平的 fsr_upscaler / fsr_temporal / fsr_jitter 三键
    -- **已删且无双读兼容**——两个真相源是本项目反复登记的反模式；upscaler 总开关的语义
    -- 由上面 aa 的槽位承担）。仅 aa 为 fsr 时被消费；默认 true/true = FSR 的**设计点**：
    --   temporal  true = 让 vendor 累积历史；false = 每帧 reset = 纯空间 EASU+RCAS，
    --            输出是帧号纯函数（⟹ 可做逐位回归）。纯空间是**消融臂**，要显式写 false。
    --   jitter    true = 把亚像素 Halton 抖动接进投影并申报给 FSR。FSR3-upscaler 是
    --            **抖动相机**时域升频器，没有亚像素抖动的输入不在它的设计点上；周期取
    --            vendor 内部相位数 = 8·(上屏宽/渲染宽)²（0.75 档实测 14），幅度满幅 ±0.5px
    --            ——不走 taa.jitter_scale，那是 TAA 的调参旋钮（两个独立旋钮）。
    -- ⚠ 申报给 FSR 的不是抖动注入量，而是经 `contentShiftPx` 换算的**内容位移**
    --   （两者 **Y 轴反号**：本引擎投影注入符号与官方伪码相反，再叠加负高视口）；
    --   地面真值实测的裁决与完整推导链 → `docs/FSR输入契约.md` §3。
    -- 历史教训（防反复）：temporal 曾长期默认关，理由「实测在我们的输入口径下退化」——
    --   **该结论已作废**（根因 = Lanczos LUT 缺陷 §1.18 + 申报 Y 反号 §1.19，都已修）。
    --   修好后 0.75 档两轴判据（对原生 1.0 参照取 L1 / 边缘，小=好/大=好）：
    --     时域+抖动 L1 **3.763** / 边缘 9.48 ← 最好；纯空间 4.234 / 8.49；双线性 4.335 / 8.68。
    --   ⚠ 别拿 mean|∇| 单指标判好坏：`render_scale < 1` 时它与质量**反相关**（块状伪影
    --   本身就是大梯度），全文 → phase14_plan §1.19。
    fsr = {
        temporal = true,
        jitter = true,
    },

    -- ── 批 15.1：SSR（屏幕空间反射）总开关——与上面 aa 三态键**正交** ──
    -- aa 管「谁做抗锯齿」（TAA/FSR），本块管 SSR 这个独立特性；两键可任意组合
    --（SSR 开 × aa 三档都要分别冒烟，默认档不覆盖非默认组合）。
    --   enabled = false（默认）= 渲染图里**根本没有** ssr pass（装饰器不被调用），不领
    --     ssr_trace / ssr_applied RT、不建管线条目 ⟹ 交付路径逐位不变（**结构性**旁路，
    --     不是"有但旁路"——运行时分支挡不住 slang 对源码差异的浮点重排，教训 = light.frag
    --     的 IZB_CONSUME 注释）。
    --   enabled = true = 每帧多**两个**全屏 pass（批 15.3 子步 B 拆 trace + apply）：
    --     trace 半分辨率 march 写 premultiplied ssr_trace，apply 全分辨率做粗糙度感知
    --     模糊后加进成片写 ssr_applied，下游 tonemap/taa/ao_apply 自动改读它。
    --     **deferred-only**：forward 图无 G-buffer，装饰器跳过并 warn（D1 对等豁免 →
    --     docs/phase15_plan.md §0.1）。
    -- **创建期量**：改它要走重启。生效现场看启动日志 "ssr_trace (RGBA16F, …): WxH slot N"
    -- 与 "ssr (RGBA16F, …): WxH slot N" 两行。
    ssr = {
        enabled = false,

        -- ⚠ 本块并存**两类量**（Phase 15 批 15.1 参数面起）：上面 `enabled` 是**创建期量**（决定渲染
        -- 图里有没有 ssr pass、要不要领 ssr_applied RT，改它要重启）。下面六项是**每帧量**——
        -- 每帧经 FrameDrawList 写进 scene data 尾区的**类型化 UBO `SsrParamsBlock`**（binding 31，
        -- 批 S-3；键 → 字段的映射唯一真相源 = `vkrenderer_impl.cppm` 的 `writeSceneStaging`），
        -- shader 读内存：不重编译着色器、不重建管线、不改图形态。
        -- 但 runtime.lua **没有热重载**（RuntimeConfig 只在启动期 load() 一次，热重载只套
        -- scene.lua / camera.lua / log_level.json）⟹ 改这六项同样要重启进程才读得到，
        -- 只是"生效"这一步不需要重建任何东西。
        -- 默认值唯一真相源 = C++ 的 SsrTuning 成员初始化器（rgl/runtime_config.cppm）；本文件
        -- 不写 fallback 常量，缺块/缺键 = 直接用那份默认值（两处定义迟早漂移）。
        --
        -- 下面前五项 = 批 15.1 那五枚 shader 常量的原值（行尾常量名 = 它当初住在哪）。口径与
        -- 两条不变式（bias_px < thickness_px、rough_full < rough_cutoff）→ ssr_trace.frag.slang
        -- 头注释；越界**不钳制**——退化档是反向消融的诊断手段，clamp 掉 = 消融静默失效。
        max_distance_radii = 0.52,  -- kMaxDistanceRadii：射线长度上限 = sceneRadius × 本值（0.52 = bistro 饱和判据定，非靶反推）
                                    -- 🔴 判定 = **场景半径比例**（无量纲）⟹ 世界 ×100 时不动；
                                    --    物理上限随 sceneRadius 一起变（旧 0.52×1.16 = 0.60 单位 ≈ 60 m
                                    --    → 新 0.52×116.26 = 60.5 m，同一把尺）
        -- 🔴 判定 = **像素（NDC/屏幕域），不 ×100**：消费点 `ssr_trace.frag::sampleAlong` 拿它
        --    与投影后的深度差比，全程在屏幕空间；世界 ×100 时投影把距离归一化掉了 ⟹ 不动。
        thickness_px = 12.0,        -- kThicknessPx：命中判据的屏幕空间厚度容差，单位 = 像素
                                    -- （15.3C 重定 6.0→12.0：窗口须跟住 march 网格，15.3B 半分辨率
                                    -- 后一步穿深翻倍；读数与反向消融 → runtime_config.cppm 字段注释）
        -- 🔴 判定 = **像素**，不 ×100（同上一条：消费点 `bias0 = ssrParams.w × (2·C0.w·tanHalfFovY/px.y)`
        --    = 把像素折成视深度，分子分母同尺度）。任务书说"SSR 的 maxDistance/thickness/bias
        --    注释称它们是场景半径比例，核实" —— 核实结论：**只有 maxDistance 是半径比例**，
        --    thickness/bias 两枚是像素，三枚不是同一族，不能一起 ×100。
        bias_px = 0.6,              -- kBiasPx：命中点外推防自粘，单位 = 像素（须 < thickness_px）
        rough_full = 0.15,          -- kRoughFull：粗糙度低于此 = 满强度反射
        rough_cutoff = 0.40,        -- kRoughCutoff：粗糙度高于此 = 不反射（中间 smoothstep 过渡）
        blur_scale = 8.0,           -- 批 15.3B：粗糙度感知模糊半径 = roughness × 本值（**全分辨率 px**，
                                    -- ssr_apply 螺旋 taps；0.05→0.4px ≈ 无模糊、0.35→2.8px）。
                                    -- 0 = 合法消融档（纯双线性上采样）。写进 `gate.z`
    },

    -- ── 批 15.2 湿面参数（6 枚全部是**每帧量**；子步 B 起消费者已接线）──
    -- 本块**没有创建期开关**：湿面调制不是独立 pass，是 deferred_geometry 内的 G-buffer 调制
    -- （压暗 albedo / 粗糙度端点 / 法线扰动写进 G-buffer，light 与 ssr 读 G-buffer 自动同源），不改图形态；
    -- `strength = 0` 就是它的门关档（合法消融档，配置层不校验不 clamp，理由 → readWetBlock）。
    -- 消费者 = deferred_geometry.frag.slang「湿面调制」段（15.2B 接线，**默认开**）：出厂画面
    -- 含湿面调制（红线 A = `54e40665…`）；`strength = 0` 实测逐位 = 换锚前的旧图（`5ff793bf…`）。
    -- 消融/扫描注入 = `just shot --set strength=0`（tools/smoke.py，不碰配置副本）。
    -- 湿面**身份**（哪些面湿）不占本块键 = 1 − smoothstep(ssr.rough_full, ssr.rough_cutoff,
    -- roughness)，与 SSR 粗糙度门控同区间同源（资产已标定 → docs/phase15_plan.md §2.4 修正块）。
    -- 默认值唯一真相源 = C++ 的 WetTuning 成员初始化器（rgl/runtime_config.cppm）；本文件
    -- 不写 fallback 常量，缺块/缺键 = 直接用那份默认值（两处定义迟早漂移）。
    wet = {
        strength = 1.0,            -- 总开关兼强度：0 = 关（消融档写得出来是判据前提）；**默认开**（用户拍板）
        dark = 0.6,                -- 湿区 albedo 压暗系数（×0.5–0.7 区间取中；结案「只加高光不压暗」的旋钮）
        rough_lo = 0.05,           -- 水洼粗糙度（水膜表面；须 < rough_hi，shader 侧不变式，配置层不校验）
        rough_hi = 0.35,           -- 湿石粗糙度（资产湿面均匀 0.122 给不了空间结构，由程序化调制）
        ripple_amp = 0.3,          -- 水膜法线扰动幅度（0 = 无扰动）
        puddle_freq_radii = 12.0,  -- 水洼噪声频率 = 本值 / sceneRadius（尺度无关；bistro r≈116.26 m
                                    --    → 特征尺寸 ≈9.7 m = 旧世界的 ≈0.1 个单位，同一物理尺寸）
                                    -- 🔴 判定 = **场景半径比例**（无量纲）⟹ 世界 ×100 时不动
    },

    -- ── ★0-b1 簇化渲染路径（meshlet 产物）资源门，🔴 **★18-C 起默认开** ──
    -- 🔴 **资源门 ≠ 块内各键的总门**（拍板 A(a) 的语义本体）：本键决定簇条目烘不烘、4 段簇 buffer
    --    与描述符槽在不在；生效前置**不含**它的只有 `mode = "overlay"` 档一枚（它的宿主是叠加段自己，
    --    只经「条目烘不烘」间接受本键影响），其余各键与 mode 的 `"switch"` 档各自还带额外宿主条件
    --    （逐键 → rgl/gate_lint_impl.cppm 的 kMeshletKeys）；
    --    路径选择的语义归 `meshlet.mode`（债-129 S2 已把两布尔合并成它），不归本键。
    -- 🔴 门关 = 逐位不变**仍是硬护栏**（docs/mdi_plan.md P5），但**出厂不再是门关态**（2026-10-12
    -- 拍板默认开，当时 D=5；N10 起 D=7 + shadow_proxy = true，2026-10-20 拍板）⟹ 要门关必须
    -- **三枚显式给** `assets = false` + `shadow_lod = -1` + `shadow_proxy = false`（少第三脚不坏
    -- 画面——proxy 无宿主是 no-op——但 gate_lint 按「键在而宿主不在」出声，smoke 的 warnings=0
    -- 判据会红；「门关 grep meshlet = 0」护栏靠三脚齐全维持）。
    -- 出厂默认截图锚随之从 54e40665…（门关）换成 95edc8cc…（本态）；两锚与三条已明写代价
    -- （+175.5MiB 显存 / +1.2s 启动 / 连带 α 叠加段白付 1.59ms）→ docs/mdi_plan.md §18.11。
    -- 逐资产门**不在本键** = 「该资产有没有簇产物」（§7.8 拍板 3：产物构建期生成、缺失 → 回落现行路径）。
    -- ★1-a1ii-α 起 assets 开 = 恒 L0 簇**影子叠加**（同 objectIndex 重画一遍，正常档与底
    -- 共面 + eLess ⟹ 零像素写入）；默认值唯一真相源 = RuntimeConfig 成员初始化。
    -- 🔴 ★1-a1ii-β-1 起本块**全部布尔键**走严格类型读：写成字符串/数字 = 启动失败并点名键，
    --   不再静默当键缺失（实测旧行为：`cull = "yes"` 跑完整程 errors=0 warnings=0，而实际
    --   跑的是关档 = 截图哈希判据整批假绿）。coplanar 的未知值 fail-fast 同纪律。
    meshlet = {
        assets = true,
        -- 🔴 债-105 + 债-129 S2：簇路径**选路**档（原 `overlay` + `switch` 两布尔 → 一枚三值键，
        -- `aa` 三态先例复刻；原「同真 ⟹ 运行期裁决、switch 赢」的互斥态**写不出来**，
        -- 互斥告警两条随合并结构性消失——合并前实测：同开截图与 switch 单开逐位同而
        -- warnings 1→2，消灭的是真实可达态，不只像素同值）：
        --   "off"     = 出厂态（原两布尔全 false）：旧路径照画、叠加段零采（债-105「不白付」：
        --               ★18-C 翻默认后 assets = true 出厂，而叠加段没有独立档时白付
        --               +1571 draws / +4713 vkCmd / +1.59ms 每帧买一个一像素不写的验证脚手架）
        --   "overlay" = ★1-a1ii-α α 影子叠加段采 draw。🔴 生效条件**不含** `assets`（它的宿主是
        --               叠加段自己，同 `mdi_shadow` 定性），但 `overlay` + `assets = false`
        --               = 没有条目可采 ⟹ 装配层按事实出声，不静默空开关（该组合**合法**，
        --               gate_lint 不判它死值——按档分立 → rgl/gate_lint_impl.cppm kMeshletKeys）
        --   "switch"  = ★1-a1ii-β-1 原位取代档：门开资产在主 opaque 段里由簇路径 draw **1:1 原位**
        --               顶掉旧 mesh draw（同 objectIndex / 同 pushData / 同段内位置，只换管线
        --               条目与 task 数 = 2×L0 簇数），而不是 α 那种「旧路径照画 + 共面影子叠加」。
        --               原位而非另开一段的理由 = opaque 段序被 GPU culling 候选序对账强依赖。
        --               🔴 **需 assets**（簇条目没烘 ⟹ 无 draw 可原位取代）；只在
        --               diagnostics.cull_replay = "cpu"（默认档）生效，非默认档不切 + 启动 warn
        --               （gpu_sync 档 opaque 段由候选表重放，段内换管线不在那条路上）。
        --               边界（β-1 不做）：阴影/CSM、picking、IZB mask 重放、透明排序仍走旧路径。
        -- 未知值 = 启动 fail-fast（aa/present_mode 纪律：静默回落 = 选错路而截图判据全绿）。
        mode = "off",
        -- ★1-a1ii-α + ★0.5-b2 阳性对照仪器位（债-129 S2：原 debug/tint 两布尔 → 一枚三值键，
        -- `aa` 三态先例复刻；原「同真 ⟹ tint 优先」的让位形态**写不出来**，让位规则已删）：
        --   "none"   = 正常叠加（base SPV：共面 + eLess ⟹ 零写入）
        --   "offset" = DEBUG_OFFSET SPV 变体（clip.z 拉向相机 + 翻法线）⟹ 叠加真正赢得深度
        --              测试并写像素、图像必变 = 判据 3 的区分器（原 debug = true）
        --   "tint"   = TINT SPV 变体（着色输入 = 常数：normal/uv/tangent 全写死，clip 一 bit
        --              不动 ⟹ 深度与覆盖集与底逐位同，只有"写回的颜色"不同 ⟹ 逐 primitive
        --              平色块）= 共面双臂的阳性对照：coplanar=equal + tint 图必须变 = equal
        --              臂的非空洞证明；coplanar=off + tint 必须 = 基线（eLess 共面全拒）
        -- 未知值 = 启动 fail-fast（aa/present_mode 纪律：静默回落 = 仪器臂根本没跑而判据全绿）。
        -- 🔴 本键**条目级**变体位（三档全部）在 `mode != "overlay"` 时一律取 base（它会改取代档
        --   共用的条目 = 叠加仪器渗进产品取代路），且偏离默认时 warn 出声。
        -- ⚠ 想跑 α 的四臂判据（coplanar / instrument=offset/tint）必须显式 `mode = "overlay"`，
        --   否则仪器没有消费者。assets 关时无意义（条目根本不建）。
        instrument = "none",
        -- ★0.5-b2 共面双臂：叠加那批 draw 自带的深度比较档（动态状态，只作用叠加 draw，
        -- pass 与旧路径状态序列不动；off = 不碰 = 与门关逐 bit 同 = A1 构造性保证）。
        --   "off"   = 现行 eLess（共面 ⟹ 全拒零写入）
        --   "equal" = eEqual：共面像素放行写回 ⟹ 截图与门关逐位相同 = 簇路径属性/材质/
        --             切线手性与旧路径逐位同（盲区 = 不共面像素，EQUAL 不通过不写）
        -- 🔴 "ne" = eNotEqual：**不是判据，只能人工看**。它原本想验"位置逐位同 + 覆盖集同"，
        --   但叠加画的是该资产的**全套 primitive（含被遮挡面）**，而被遮挡面的深度永远 ≠ buffer
        --   里那个正面的深度 ⟹ NOT_EQUAL 在被遮挡区**恒放行**（实测放行 29.6% 屏 = 被遮挡面积，
        --   且链式写到最后画的 primitive 赢）。要救它得先把叠加限制到前向可见像素（stencil/prepass）。
        --   位置逐位同这条改由 equal 臂的**放行集**承担：实测 32.74% ≈ offset 覆盖足迹 34.27%。
        -- 未知值 = 启动 fail-fast（aa/present_mode 纪律：静默回落 = 四臂假绿的地基事故）。
        -- 与 instrument 正交；assets 关时无意义（叠加零 draw）。
        -- 🔴 债-105 起**还要 mode = "overlay" 才有消费者**：叠加段不开 = 一条叠加 draw 都不采 ⟹ 本档
        --   没有作用对象（生效档 INFO 会当场点出来，别把"双臂在跑"读进日志）。
        coplanar = "off",
        -- ★1-a2-i 逐簇视锥剔除：= true（且 assets = true 且 mode = "switch"）时每帧一次 compute
        -- 逐 L0 簇
        -- 做保守视锥测试（与 CPU 参考剔除器 cullClustersLinear 同式），mesh shader 对不可见簇
        -- 早退。判据（🔴 主判据是零阈值的「cull=on 逐位 = cull=off」——保守剔除按构造不可能
        -- 改变交付图像）与定价 → docs/mdi_plan.md §17。单独开 = 无消费者，装配层 warn 出声。
        cull = false,
        -- ★18-B1 阴影段**簇路径**的 uniform 选级 D（docs/mdi_plan.md §18.5/§18.6/§18.7）：
        --   -1        = 本档关 ⟹ 一条阴影条目都不建、一行日志都不打，阴影全走既有旧 mesh 管线
        --               （逐位不变护栏，P5 拍板；🔴 出厂**不再是** -1，要它必须显式给）
        --    0        = 🔴 阳性对照 L0 臂（§18.6 判据 2）：同一新管线画每 prim 的 L0 前缀，
        --               先证明「管线画的是对的几何」，再谈 level D
        --    N >= 1    = uniform 选级 D=N：每 prim 画 min(D, 本 prim 最深级) 那一段连续子区间
        -- 🔴 **N10 起默认 7**（2026-10-20 用户拍板转默认；★18-C 曾定 5，2026-10-12）。换档依据 =
        -- `shadow_proxy_plan.md` 数 8 四臂实测：D=7 + 钉段比出厂 D=5 的阴影 c1..3 合计快
        -- 0.121ms（VVL 开）/ 0.140ms（关），画质判据全套不劣化（存活率两态 1.000、毫米尺逐字节
        -- 同、跨级缝 J1 不涨、D 扫描单调 FAIL→PASS）。D=7 会丢的最细部件投影由 shadow_proxy 兜
        -- （二者是一对默认，拆开转会把 D=7 的画质风险裸露出来）。生效需要 assets = true（簇四段
        -- buffer 的描述符槽由 assets 的接线提供）；只给本键不给 assets 时装配层**出声**，不静默
        -- 空开关。画质/成本对照表 → §18.9 末。
        -- 🔴 必须是整数（写成字符串/浮点 = 启动失败点名键）。
        shadow_lod = 7,
        -- ★18-B2 阴影段簇路径的**近级（级联 c0）选级 D**：只改 c0 那一级的区间，c1..c3 继续用
        -- 上面的 shadow_lod。三态与 shadow_lod 同形，但**只作用于 c0**：
        --    6（本行）= 出厂档（2026-11-20 用户拍板）。c0 用 D=7 时，阴影投射体与它要落到的真实面
        --               （路缘石立面 / 排水沟沿）不再是同一个面，高差在近级纹素上远大于一个纹素
        --               ⟹ 街面机位沿路缘出现成片假自遮挡梳齿（shadow acne）。
        --   -1        = 继承 shadow_lod（近/远同档）= 本键引入前的旧形态，回退用。
        --    0        = c0 画每 prim 的 L0 前缀（最细臂）
        --    N >= 1    = c0 画 min(N, 本 prim 最深级) 那一段
        -- 🔴 **实测选档**（街面机位，`v_none` 无阴影为地板；假条纹能量以 D=7 为 100%）：
        --   D=7 100% → **D=6 9.5%** → D=5 7.2% → D=3 3.5% → D=0 0%（真值地板）；
        --   c0 `gpu:shadow` 增量 = +0.009 / +0.031 / +0.191 / +1.234 ms（6/5/3/0，同臂漂移 ≤0.013）。
        --   6 的代价落在远级排序偏置内（实测不出），所以选 6；想更贴地板就按上表往细调。
        -- 出厂机位（`just shot --start-frame 64`）：c0 +0.002 / frame +0.008 ms（漂移内），
        --   画面移动 369 px / 0.040%（357 变暗 = 补上的接触阴影），锚 `d4e53613…` → `649ede97…`。
        -- 整条阴影簇路径的门**仍是 shadow_lod**：shadow_lod = -1 时本键没有任何消费者
        -- （gate_lint 的 meshlet.shadow_lod_near 规则申报这条；-1 = 继承也不申报）。
        -- 🔴 必须是整数（写成字符串/浮点 = 启动失败点名键，与 shadow_lod 同一条严格面）。
        shadow_lod_near = 6,
        -- ★18-B1 回落策略（D 超过某 prim 自身最深级时怎么办）："deepest" | "l0"。
        -- 🔴 它比 D 更主导成本（§18.2：D=7 下 deepest = 3.32% 而 l0 = 34.97% 的 L0 三角），
        -- 故未知值 = 启动 fail-fast（coplanar/aa/present_mode 纪律：静默回落 = 成本判据整批读错臂）。
        shadow_lod_fallback = "deepest",
        -- ★M-0（docs/mdi_plan.md §19.2 D2）阴影段**真 MDI** 档：= true 时 c1..c3 的簇路径 draw 由
        -- 「逐候选一条 draw」换成「每级联一次 drawMeshTasksIndirectEXT」（行表 = rgl/mdi_rows.cppm
        -- 的 24B 行数组，不可见候选写 gcX=0 而不是删行 ⟹ 行序 = 候选序，逐位不变的前提）。
        -- 🔴 **★M-0 本批零消费者**：行表构建器已落地但没人调用它，本键被读到也不改变任何一帧的
        -- 行为（出厂默认态截图锚 95edc8cc… 必须逐位不变 = 本批判据之一）。消费者 = ★M-1
        -- （GPU 载体 MeshletShadowArgsService + MDI_SHADOW SPV 变体 + 执行器 drawOne 分支）。
        -- 门 = 选 SPV 变体 / 选管线条目，不是运行时 flag（§12/§13 的 2026-10-02 教训）⟹ 门关用的
        -- 还是今天那份 SPV 与那条条目，一字节不动。🔴 必须是布尔（写成字符串/数字 = 启动失败点名键）。
        mdi_shadow = false,
        -- 债-140 §26/§27 **直派模拟**三态键（gfx1151 workaround，上游 issue 已投 Mesa#16670，
        -- 2026-10-23）。gfx1151 上「MDI 间接命令 × mesh 真取数链」概率性 CP 卡死
        -- （引擎外复现 12/14，判据 → docs/债140_跨驱动与上游取证.md §26/§27）；本键把阴影段
        -- 每级联的派发换成语义等价的 vkCmdDrawMeshTasksEXT(rowCount,1,1)（行表/push/task 取数
        -- 全保留，400 帧截图与 MDI 版 sha256 逐位相同 = §26.2 + §28 复跑）。
        --   "auto"（默认）= 仅 PCI 1002:1586（本机 Radeon 8060S，gfx1151 家族）命中时启用；
        --                   其它设备 = 关，出厂行为逐位不变。
        --   "true"  = 无视设备强制启用（排查/对照）；"false" = 强制关（回到 MDI 形态）。
        -- 宿主 = mdi_shadow 的宿主（行表载体在位）；mdi_shadow=false 时本键无消费者（gate_lint
        -- 申报）。未知值 = 启动 fail-fast（笔误把 workaround 读丢比崩更糟；shadow_lod_fallback
        -- 三态键同族纪律）。
        mdi_shadow_direct = "auto",
        -- N10 P3 阴影代理**钉段表**档：= true 时启动期把簇产物 v2 的 MustL0 段读成
        -- per-objectSlot 的 ShadowProxyTable（rgl/shadow_proxy_types.cppm）+ 打 INFO 读数，
        -- 且**画面会变**：c1..c3 对过 texel 门的候选多发一条选级恒 0 的 draw，保住"只有级 0
        -- 还留着"的细附属结构（花箱/牛腿/窗棂类）的投影——没有它，本键默认配不上 D=7。
        -- 默认 true = 2026-10-20 用户拍板（依据 → 上面 shadow_lod 那条 + 数 8；bistro 上画质
        -- 收益为 0 是"这台机器没有该救之物"，机制价值在通用性：任何带 MustL0 段的产物自动获
        -- 同一保护，零逐资产调参）。
        -- 门关 = **连表都不建**（一行日志都不打，与 meshlet.assets 的早退同构）。
        -- 生效前置两脚 = assets = true（MustL0 段住在簇产物里）+ shadow_lod ≥ 0（钉段 draw 是
        -- 簇 draw，旧管线没有能画它的条目）；孤立组合由 gate_lint 启动期申报。
        -- 🔴 必须是布尔（写成字符串/数字 = 启动失败点名键，meshlet 块专用严格读法）。
        shadow_proxy = true,
    },

    -- ── 相对坐标原点 rebase（docs/相对坐标地基_plan.md 批 3 / 批 5；债-85 已拍板要做）──
    -- 渲染管线把「绝对 → 相对」的减法收敛在唯一入口 toRelative，原点作为它的显式参数
    --（每个坐标消费者各自携带一份原点，不是全局单例 → rgl/scene_context.cppm 的 RenderOrigin）。
    --   rebase = true（**默认，门开**）= 每帧把相机位置 snap 到「本帧级联纹素粒度」
    --     （rebaseOriginGranularity；债-85 ②：粒度取最粗消费者纹素尺度而不是相机精度）。
    --     粒度算不出来（NaN）时 projectionSystem 抛错点名本键、进程退出——刻意不做
    --     「true 静默按 false 跑」：配置开了却没生效是本项目最忌的假绿形态
    --     （单测 tests/test_render_origin.cppm 钉住这两条）。
    --   rebase = false（门关）= projectionSystem 把渲染原点钉为 (0,0,0) ⟹ 减法恒等。
    --     🔴 **门关态没有消失，只是不再是默认**：`--set coordinate.rebase=false` 就到得到，
    --     做**阴影图像归因**（门开 vs 门关到底差多少像素）时用它当对照臂；批 5 那三台仪器
    --     （`just imgqa shadow-edge-rebase` / `shadow-swim-flat` / `material-swim`）的每一臂
    --     都**自己显式写这枚键**、不读默认值，所以翻默认不会改变它们的读数——但别把这件事
    --     当成「门关态没人守」，守它的是那三台仪器的显式双臂，不是这里的默认值。
    -- 🔴 翻默认的依据（2026-10-26）= 批 5 的两条图像判据都已转绿：出厂点「不坏」+ 远点
    --   「变好」（`shadow-edge-rebase` 的 benefit 在界未动的前提下自己转绿），另有
    --   `shadow-swim-flat` 的时间稳定性四格（远点·门关比门开差 31.8 倍）。
    coordinate = {
        rebase = true,
    },

    -- ── RTGI（光线查询路线的全局光）总门 ——🔴 **设备创建期**门，不是运行期开关 ──
    -- 🔴 出厂态 = **开**（`enabled = true`，2026-11-02 转正，见下面本键那行）。下面说的
    --   「关」是 `enabled = false` 那一档（QA 靶目录与回落值仍是它），不是出厂态。
    -- 关 = 逻辑 device **一个 RT 扩展都不启用、一个 RT 特性结构都不链接**，
    --   不是"启了但没用"。为什么必须做到这一层：运行期分支挡不住着色器/驱动对源码差异的
    --   重排，而"启用了扩展但没用"本身就改变了设备形态 ⟹ 门关态必须与"RT 代码不存在"
    --   逐位相同（docs/rtgi_plan.md §8 的硬性要求；与上面 ssr.enabled「图里根本没有那个
    --   pass」是同一种结构性旁路）。
    -- 开 = 请求启用三条扩展（VK_KHR_acceleration_structure + VK_KHR_ray_query +
    --   VK_KHR_deferred_host_operations，第三条是前两条的 depends 前置，必须一起启用）与
    --   两个特性结构（accelerationStructure / rayQuery）。
    --   🔴 **整组**启用：三项能力缺一即整体不启用（部分启用 = 启了扩展永不使用），回落到与
    --   门关完全相同的形态，不坏启动。判定条件唯一住在 rgl/features.cppm 的 rtgiSupported，
    --   本文件不重述它，只看配置这一枚布尔。
    --   生效现场看启动日志 `Device rtgi gate: wanted=… -> enabled=…` 那一行，三种形态一眼可分：
    --   wanted=false（门没要）/ wanted=true enabled=false（门要了但这台设备能力不齐）/
    --   enabled=true（三条扩展已出现在上面的扩展清单里）。
    -- 本键**只到设备形态**：渲染图里还没有任何 RT pass，开了它画面逐位不变（RTGI 批 2 起
    -- 才建加速结构）。改它要走重启（创建期量，RuntimeConfig 只在启动期读一次）。
    -- 默认值唯一真相源 = RuntimeConfig::rtgiEnabled 成员初始化（rgl/runtime_config.cppm）；
    -- 本文件不写 fallback 常量，缺块/缺键 = 直接用那份默认值（两处定义迟早漂移）。
    rtgi = {
        -- ⚠ **2026-11-19 交付默认（用户拍板）**：`restir` / `nrd_shape` / `nrd_split_tail` /
        --   `denoise.wet_spec_filter` 四枚转 true（ReSTIR 分通道尾 + 湿面 spec 后置滤波）。
        --   本块下面各条注释里写的"默认 false / 门关"是**历史**（那几刀落地时的事实）；
        --   当前交付 = 这四枚全开。legacy 尾回退 = `--set rtgi.restir=false --set
        --   rtgi.nrd_shape=false --set rtgi.nrd_split_tail=false --set
        --   rtgi.denoise.wet_spec_filter=false`（湿面门蕴含 split：不显式关 = 启动期拒启动）；
        --   门关锚 `a8b65653` = `--set rtgi.restir=true --set rtgi.nrd_shape=true --set
        --   rtgi.nrd_split_tail=false --set rtgi.denoise.wet_spec_filter=false`
        --   （wet_spec_filter 出厂 true 且蕴含 split；不显式关 = 启动期蕴含判据拒启动）；
        --   legacy 锚 `68a09034` = `--set rtgi.nrd_shape=false --set rtgi.nrd_split_tail=false
        --   --set rtgi.denoise.wet_spec_filter=false`（都与出厂锚同帧 64）；
        --   门开/出厂锚 = `649ede97…`（`just shot --start-frame 64`；近级 shadow_lod_near=6 后）。
        -- 🔴 **2026-11-02 出厂默认翻 on**（转正）：探针网格烘焙 + 不透明段消费 + 透明段消费
        -- 三件都已接线并有判据（`imgqa rtgi-grid` / `shadow-cutout` / `rtgi-gate-on` 的门开锚），
        -- 出厂交付图从此含 GI。上一版（滚回关闭）= `enabled = false`，两枚旧锚随之改叫
        -- 「RT 关锚」（配方见 `docs/还债总账.md` 红线块）。
        -- 开 = 设备能力必须齐备（三条扩展 + 两个特性），**缺任一项 = 启动期硬失败并点名缺哪条**
        --（2026-11-01 转正裁决：本仓不承诺无 RT 设备，不设计静默降级——静默回落会让同一份配置
        -- 在不同机器上出两种画面）。
        -- ⚠ **已知折衷（债-169 的声明）**：间接光的发射色取材质 `baseColorFactor`，而 bistro 的
        -- 132 枚材质**全部只带 baseColorTexture、没写 factor** ⟹ 隐式纯白 ⟹ **出厂场景的间接光
        -- 无色**（红遮阳篷不会把地面染红）。直接光仍然有色（纹理正常采样）。选择「接受 + 显式
        -- 声明」而不是「命中处采纹理」：后者要 BLAS 加 UV/tangent + 命中采样 + 新的闭式判据。
        -- 启动日志 `rtgi: 发射色来源 …` 会打印本场景有多少实例是纯白。
        enabled = true,
        -- GT 离线参考路径追踪的门（RTGI GT 刀 6-A）：开 = 额外启用 VK_KHR_ray_tracing_pipeline
        -- + rayTracingPipeline 特性（允许建 ray tracing pipeline）。🔴 独立一枚门而不并进
        -- enabled：多启一个扩展会改变驱动内部布局选择，而 GT 是永不进交付路径的离线通路，
        -- 不该让实时侧付设备形态变化的代价（全文 → docs/rtgi_gt_参考路径追踪.md §5 前置 2）。
        -- 嵌在 enabled 之内：enabled=false 时本键为 true 也不启用任何东西。
        reference = false,
        -- 🔴 **debug-only**（默认 false = 出厂 bake 逐位不变，`just shot` 锚 224096bd… 钉住）：
        -- 开 = light.frag 的 GI 项不再采上面的 SH9 探针网格，改采 `/gt-direct` 产出的**屏幕空间
        -- 逐像素直接辐照度**（RGBA32F 纹理，light 条目 binding 47；帧边界由 RtGtPixel 的 out
        -- buffer 拷入）。用途 = 2AFC「真 GT 渲染」出图；**出厂/判据 profile 不写本键 = false**。
        -- ⚠ 门开但没先调 /readback + /gt-direct ⟹ GI 项 = 0/旧值（图像明显异常）——这是工具
        -- 时序的责任，shader 刻意不静默回落 SH9（回落 = 2AFC 两臂混源）。语义全文 →
        -- runtime_config.cppm `rtgiDirectGt` 声明处。
        direct_gt = false,
        -- RTGI **表面探针播种**门（表面探针阶段 1，默认 false = 门关）：开 = 启动期在 TLAS 建好后
        -- 多跑一条一次性 compute 播种 pass——网格 AABB 内密格点（固定种子 LCG 抖动）各发一条
        -- ray query，命中表面点从顶点解几何法向、CPU 哈希格去重后落 `rtgi_surface_probes.bin`。
        -- 🔴 阶段 1 **只播种、零消费者**：不做半球烘焙、不接 rtgi.slang 消费路径、不改交付图。
        -- 门关 = 连播种对象都不构造（零分配零 shader object 零 dispatch）⟹ 出厂锚 224096bd… 逐位
        -- 不变。嵌在 enabled 之内（要 TLAS + ray query 能力）。全文 → runtime_config.cppm
        -- `rtgiSurfaceProbes` 声明处。
        surface_probes = false,
        -- RTGI **表面探针消费**门（表面探针阶段 3，默认 false = 门关）：开 = light.frag /
        -- transparent.frag 的 GI 项改从「表面探针 + 最近 K 查找」求值（哈希格 3×3×3 邻域，
        -- binding 48..51），体探针三线性路径原样保留为回退项与消融对照。
        -- 🔴 本门为 true 而 `surface_probes` 为 false（或 enabled 为 false）= **启动期硬失败
        -- 并点名两枚门**——静默回落会让图看起来正常而 GI 来源不明（本仓反复踩的假绿形态）。
        -- 两枚都关 = 出厂锚 224096bd… 逐位不变。全文 → runtime_config.cppm
        -- `rtgiSurfaceProbesConsume` 声明处。
        surface_probes_consume = false,
        -- RTGI **实时链 trace** 门 —— 🔴 **出厂态 = 开**（2026-11-06 转正，用户拍板「先看效果」；
        -- 本键的**回落值**（`RuntimeConfig::rtgiRealtime`）仍是 false，QA 靶目录不写本键 = 仍是门关）：
        -- 开 = 渲染图里多一条 `rtgi_trace` **计算 pass**（半分辨率、每像素 8 条余弦加权射线；唯一真相源 =
        -- `rtgi_trace.comp.slang::kRaysPerPixel`，本文件与启动日志里的数字都是抄它的），写 `rtgi_signal`
        -- （rgba16_sfloat，rgb = 入射**辐亮度 L**、a = 有效样本标志），且 light / transparent 的
        -- GI 项**改采它**（`rtgi.slang::rtgiIrradiance` 的实时分支，π 的唯一乘处在那一行）。
        -- ⚠ **出厂态的画质代价（转正要认的账）**：实时链 = 8 ray/pixel + 半分辨率 + 时域累积（α 地板 0.03）
        -- + atrous 去噪 + 上采样。与「实时关」（静态 SH9 探针烘焙）相比，出厂图 **32.6 % 像素变化 /
        -- 最大 160 LSB / 均值亮度 −1.89 %**（2×2 因子实测，同第 64 帧，`--start-frame` 口径），
        -- 且**帧与帧之间仍在长**（第 64 帧 vs 第 72 帧差 25.9 % 像素 / 均值亮度 +0.065 %）
        -- ⟹ 静止机位下它没有「收敛到一张定图」这回事，交付的是随时间累积的形态。
        -- ⚠ 上面那组差值是**转正那一代（1 spp + α 地板 0.05）**量的；2026-11-06 噪声修复（→ 8 ray/pixel +
        -- α 地板 0.03）把静止机位的帧间抖动压到 mean |Δluma| **0.145 → 0.064 LSB**（静态连拍 16 帧，空臂
        -- `rtgi.realtime=false` 逐位相同 ⟹ 抖动全在实时链），但**与实时关态的逐像素差未重量**。
        -- 读数 → `docs/还债实测数据.md` §3.10。
        -- 判据沿革（通路对 + 亮度量级比 + 与 GT 空间相关为正）→ 本文件 git 历史与
        -- `docs/rtgi_realtime_plan.md` §4 表；时域累积与去噪已落地（§6 刀 4 起）。
        -- 门关 = 装饰器根本不调 = 图里没有这个 pass（**结构性**逐位不变，与 ssr/taa/表面探针同一
        -- 套门纪律；运行时分支挡不住 slang 的浮点重排）。
        -- 🔴 本门**蕴含** `enabled`：trace 追的是烘焙持有的那枚 TLAS，并复用它的颜色表 / 天空表
        -- 堆槽。门开而烘焙没跑（`enabled = false`、或烘焙失败）= **启动期硬失败并点名缺什么**，
        -- 不静默回落（回落 = 图看起来正常而 GI 来源不明）。全文 → runtime_config.cppm `rtgiRealtime`。
        -- 🔴 **门开态的逐位锚必须钉住绝对帧号**（2026-11-06 转正时实测修正了原口径）：样本随
        -- `frameIndex` 变 ⟹ 用 `just shot`（轮询 `frame >= N` 取实际收单帧号，见
        -- `tools/regress.py::_wait_frame`）连跑 6 次出 **4 种哈希**；但那是**采集口径**的问题，不是
        -- 「时域档不能立逐位锚」。改走 `just shot --start-frame 64`（= `POST /shotburst
        -- {"start_frame": N}`，债-89 的绝对锚点）后**逐位相同**（当代锚 `a7f66306a94ffb6e…` = 噪声修复后
        -- 两次独立进程；转正那一代 `40fc6a8d96c18496…` = 当时五次）⟹ 出厂实时档照样有逐位红线，不需要降级成统计判据。
        -- 原话「门开态不做逐位锚」记在 `runtime_config.cppm::rtgiRealtime` 声明处，它当时的
        -- 前提是「锚 = `/shot` 的哈希锚」；前提没了，结论跟着改（锚与配方 → `docs/还债总账.md` 红线块）。
        realtime = false,  -- DI 测试：隔离实时 GI
        -- 实时链的**探针先验**（history-fix 后半，默认 true）：开 = `rtgi_history_fix` 对历史
        -- 长度低的像素用世界空间探针场补初值；关 = 该 pass 逐字节拷贝。只在 realtime=true 时
        -- 有意义；静态收敛态两者逐位相同（len ≫ trustLen）。A/B 量具 `imgqa rtgi-motion` 用
        -- 它做对照臂（`--config-b` 的副本写 false）。
        history_fix = true,
        -- 实时链的**天空亮格显式采样**（门 `rtgi.sky_nee`，默认 false = 门关）：开 = 图里在
        -- `rtgi_trace` 之后、`rtgi_temporal` 之前多一条 `rtgi_skynee` compute pass + 一张半分辨率
        -- 附件 `rtgi_signal_nee`，temporal 改读后者。做法 = 启动期扫天空表挑出**通量最大那一格**
        -- （L×Ω，bistro 出厂 env 约占四成天空通量、约 0.3% 立体角），把它从 trace 的余弦采样里拿掉
        -- （trace 改绑 B-only 天空表），改由这一条 pass 发**一根确定性阴影射线**补回。那一格的逐帧
        -- 方差恒为 0 ⟹ 治的是大面积平墙上「随时间流动的低频波纹」，不是颗粒噪声。
        -- 🔴 蕴含 `realtime`（本 pass 是插进实时链的，链不在图里就没有上下游可接）**且**与
        --   `gi_source = "ddgi"` **互斥**（两条 GI 来源不能同时消费）。两条判点都在图侧
        --   `decorateRtgiTraceOrThrow`，不满足 = 启动期硬失败并点名，不静默回落。
        -- 门关 = 装饰器既不插 pass 也不落附件，trace 仍绑原天空表 ⟹ 出厂四枚锚逐位不变。
        -- ⚠ 第 6 刀：本门**不再是**天空亮格划分的唯一开关 —— `rtgi.restir = true` 也点亮它
        --   （ReSTIR 分支自己补 A 格）。本门此后只决定对照臂那条 `rtgi_skynee` pass 在不在图里。
        --   `restir = true` 时写本门为 true 不改变任何事（那条 pass 在实验臂里没有上下游）。
        -- ⚠ 门开但天空**没有集中亮源**（均匀阴天，集中度 < 0.10）时判据自己会退场：trace 绑回原表、
        --   本 pass 的 push sunEnabled=0 退化成逐字节拷贝（能量与门关逐位同）。图在烘焙之前就编完了，
        --   编译期拿不到这个结论，所以「pass 在场但什么都不加」是必然形态；烘焙汇总行会打实际判据。
        -- 全文 → runtime_config.cppm `rtgiSkyNee` 声明处。
        sky_nee = false,
        -- RTGI **ReSTIR GI 第 1 段**门（默认 false = 门关）：开 = 用 `restir_init` → `restir_resolve`
        -- **替换**掉实时链的生产段（trace / skynee / temporal / history_fix 那三条），去噪尾
        -- （à-trous ×3 + upsample）与消费者一个字不改 —— 两条臂都写既有的 rtgi_fixed / rtgi_fixed2。
        -- 第 1 段**只**做「K=4 余弦候选建初始 reservoir + final shading」：无时间复用、无空间复用、
        -- 无 final visibility、无 MIS。目的 = 钉住 reservoir 的数学/单位/能量，**不是**消波纹
        -- （没有时域复用，噪声只会更高，那是预期）。
        -- 🔴 蕴含 `realtime`；与 `gi_source = "ddgi"` **互斥**。两条判点都在图侧
        --   `decorateRtgiTraceOrThrow`，不满足 = 启动期硬失败并点名，不静默回落。
        -- ⚠ 本臂**自带**天空亮格 NEE（第 6 刀）：开本门就点亮天空亮格划分（init 绑 B-only 表 +
        --   `restir_resolve` 那根确定性阴影射线），**不需要**也**不受** `rtgi.sky_nee` 控制。
        --   原来这里写的"与 `sky_nee` 互斥"是第 1 段的限制，那条 pass 在本臂确实没有输入输出，
        --   但那件事第 5 刀已换到 resolve 内部落地。为什么不给本臂留一个关闭旋钮：那一格留在
        --   随机候选里的后果是**全帧能量偏低 5.10%**（朝它的那 32.2% 像素平均少 21.6 LSB），
        --   属正确性项而非去噪档。`sky_nee` 此后只管 `restir = false` 那条 legacy pass。
        -- 门关 = 装饰器既不落附件也不插 pass ⟹ 出厂四枚锚逐位不变。
        -- 全文 → runtime_config.cppm `rtgiRestir` 声明处；单位契约与闭式解推导 → shaders/restir_gi.slang。
        restir = false,  -- DI 测试：隔离 ReSTIR GI
        -- ReSTIR **初始候选数 K**（默认 4，合法域 1..8；只在 `restir = true` 时有意义）。
        -- 为什么做成配置：第 2 段（temporal）的公平对照是「K=8 无复用 vs K=4 有复用」，
        -- 钉死在 shader 里的基线跑不了第二次，就不成其为对照。
        -- (★) 对任意 K 成立 ⟹ 调 K **不**改变无偏性，只改变方差与耗时，故无正确性风险。
        -- 🔴 合法域判点在**唯一消费点** `RtgiRestirInit`（非法 = 拒启动并点名），不在配置层：
        --   配置层拦不住 RPC/直调那条路，只校验一层 = 给人"已经防住"的错觉。
        --   上界 8 = 与 `rtgi_trace` 的 `kRaysPerPixel` 同值（超过它就不是"与对照臂同量级的采样"）。
        -- ⚠ K 是运行期值 ⟹ 候选循环不被 slang 展开，K=4 的毫秒数与它还是编译期常量时不可直接比。
        -- 全文 → runtime_config.cppm `rtgiRestirCandidates` 声明处。
        restir_candidates = 4,
        -- ReSTIR **第 3 段：同帧空间重采样**门（默认 **false** = 门关）。
        -- 开 = 在 `restir_temporal` 与 `restir_resolve` 之间插一条 `restir_spatial`（同帧邻居
        -- 重采样，图案见下面两枚参数），并把 resolve 的四张输入改指 spatial 的输出；门关 = 那条
        -- pass 与它的四张附件**都不在图里**，resolve 读 temporal 的四张。
        -- 🔴 **为什么它不跟着 `restir` 一起开**（本键存在的全部理由）：用户实测开 `restir = true`
        --   看到满屏**黄色大斑块**，而斑块是这一刀的不是 temporal 的 —— 门的粒度必须与"能被
        --   单独否证的那一刀"对齐。第 3 段的读数已把它否证（交付面 p99 47.3 LSB vs 不加 spatial
        --   的 6.39，推拉瞬态 13.5 vs 2.95）→ `build/rgl/restir_gi/stage3/stage3.md`。
        -- 🔴 蕴含 `restir`（本门只合并 temporal 的输出，restir 关时它没有输入也没有读者），
        --   判点在图侧 `decorateRtgiTraceOrThrow`，不满足 = 启动期硬失败并点名。
        -- 全文 → runtime_config.cppm `rtgiRestirSpatial` 声明处。
        restir_spatial = false,
        -- spatial 的**邻居样本数**（默认 **2** = 规格 §5.2 的默认档；合法域 **1..8**；只在
        -- `restir_spatial = true` 时有意义）。
        -- 出处：规格 §5.2 的 spatial 组的 `neighborCount = 2`
        --   （与下面那枚半径同一组、同一次对齐）。
        -- 🔴 合法域判点在唯一消费点 `RtgiRestirSpatial`（非法 = 拒启动并点名），配置层不校验。
        --   上界 8 的来历 = shader 里那个"两轮必须对同一批邻居求值"的位掩码只有 8 位，
        --   **不是**"8 是个合理的样本数"。
        -- 历史：本仓此前跑的是 **8**（固定 3×3 / 半径 1），不是标准。
        -- ⚠ 旧口径**不能**靠把本键写 8、下面那键写 1 配回来：新表是**单位圆盘**坐标
        --   （最大半径 0.9998984），乘 1 再向零截断 ⟹ 8192 项全部截成 (0,0) ⟹ 八个"邻居"
        --   全是本像素自己（同一条 reservoir 被 Combine 八次，M 双计、有偏）。旧那张表是
        --   整数 3×3 直接乘半径，半径 1 在它身上有意义、在这张表上没有。要跑旧口径只能
        --   把整数表接回来（另一刀）。实测 8/1 的 64 帧读数与 spatial=false 同档。
        restir_spatial_samples = 2,
        -- spatial 的**邻居半径**，单位 = **半分辨率像素**（默认 **32.0** = 规格 §5.2 的默认档；
        -- 合法域 **> 0**）。同上一条的出处与判点纪律。
        -- ⚠ **32 实际是最远约 31 像素**，不是 16：偏移表是**单位圆盘**坐标（半径上界精确
        --   1.0，Halton(2,3) → 同心映射、float2 无量化；本表实测最大半径 0.9998984），
        --   所以实际最大偏移 = `32 × 0.9998984 = 31.99`，向零截断后是 **31** 个半分辨率像素。
        --   图案构造 → `rtgi_restir_offsets.cppm::makeRestirNeighborOffsets`。
        restir_spatial_radius = 32.0,
        -- ReSTIR **时域窗长**（默认 **8** = 规格 §5.2 的 `maxHistoryLength`；合法域 **0..20**；只在
        -- `restir = true` 时有意义）。`0` = 历史权重归零（`restir_temporal` 透传 = **k4n**）；
        -- `8` = 标准 temporal 臂（新样本权重 K/(K+M) = 4/12 ≈ 33%）；`20` = 旧默认/长窗档。
        -- 🔴 2026-11-09 对齐标准，默认从 20 改 8：先接标准再调参（偏差表 →
        --   docs/restir_standard_adoption.md）。旧机位（交付面，帧 128..143）读数：
        --   · M=0（k4n）  p99 5.17 / 32×32 块 1.03 / 相邻帧 0.6404  = 同机位 EMA 的 **28 倍**
        --   · M=20 + 天空 NEE  p99 1.95 / 块 0.524 / 相邻帧 0.1570  = EMA 的 **7 倍**
        --   · M=8 介于两者之间：比 20 噪、比 0 稳。
        -- 🔴 M=0 仍是运动那一头的对照臂（推拉瞬态 2.947 < EMA 4.163）⟹ 跑运动实验显式写 0。
        -- ⚠ 默认 8 **不等于** D 可用：它静态仍比 EMA 抖、运动比 EMA 差；先接完标准再谈可用性。
        -- 🔴 单一来源：shader 里 `kMaxHistoryLength` 常量已删除，算式吃 push 的 `historyWindow`；
        --   合法域判点在唯一消费点 `RtgiRestirTemporal`（非法 = 拒启动并点名），配置层不校验。
        -- 全文 → runtime_config.cppm `rtgiRestirHistory` 声明处。
        restir_history = 8,
        -- RTGI **NRD 形状去噪尾**门（默认 **false** = 门关）。
        -- 🔴 本门**不链 NRD**、仓内也没有 NRD SDK：它承载的是把去噪尾改成 NRD 形状的**输入/输出
        --   契约**——`rtgi_nrd_pack` 在 à-trous 前把 rtgi_fixed 抄成 rtgi_nrd_radiance（`.w` 是
        --   **假 hitDist** 0.5，只为通道占位），`rtgi_nrd_unpack` 在它之后把 rtgi_diffuse 逐字节
        --   抄成 rtgi_nrd_diffuse。语义/通道的单一来源 = shaders/rtgi_nrd_shape.slang（那份文件头
        --   逐条写着我们和 NRD v4.18 真实 ABI 还差哪些，别把这里的 float4 当它的 ABI）。
        -- 为什么先做两条**恒等** pass：要验的第一件事是"换图不换数值"，判据 = 把 à-trous/upsample
        --   的输入切到新图之后**不接滤波时逐位不变**。真滤波器是后面几刀，届时它有自己的画质判据。
        -- 🔴 蕴含 `rtgi.restir`（两条 pass 夹的是 ReSTIR 臂的去噪尾），判点在图侧
        --   `decorateRtgiTraceOrThrow`，不满足 = 启动期硬失败并点名，不静默回落。
        -- 门关 = 旧 à-trous 尾**逐位不变**（装饰器既不落两张新附件也不插两条 pass，节点体也不注册）。
        -- 全文 → runtime_config.cppm `rtgiNrdShape` 声明处。
        nrd_shape = false,  -- DI 测试：隔离 NRD 形状尾
        -- ── 降噪尾的 4 枚**可调常数**（2026-11-17；语义全文 → runtime_config.cppm
        --    `RtgiDenoiseTuning` 声明处，本文件只写"键 / 今天哪一档 / 怎么扫"）──
        -- 为什么要有这一块：进入"按材质 × 距离调参"阶段后，瓶颈是**一次实验的成本**，不是想不出
        -- 机制（→ docs/denoiser_completion_plan.md §10）。这四枚此前是 shader 里的 `static const`
        -- ⟹ 改一档 = 改 .slang + `just reflect` + 重编译（分钟级）；搬进配置那一版 = 改一个键 +
        -- 重启（实测 ~6 s）；**2026-11-17 起 = 改一个键即可**（本块四枚是 runtime.lua 里唯一走
        -- 热重载的一族：`diagnostics.config_reload=true` + 改本文件 → 帧边界生效，日志点名四枚
        -- 生效值；判点仍在解析期，非法档 = 解析失败 = 保留旧值。载体 → `RtgiDenoiseLive`）。
        -- 通路不是新造的：`step` / `copyOnly` / `lumaSigmaCalibrated` 早就是 push。
        -- 🔴 **不搬**的：核形状（5×5 孔洞核）、轮数、step 序列、绑定布局、半/全分辨率换算、
        --   `copyOnly` / `outAlphaViewZ` 那两枚语义位——它们决定"图长什么样"，不是旋钮。
        -- 🔴 值域（下面逐条写着）在**解析期点名拒绝**，不夹取、不静默回落：钳制 = 静默换档，
        --   而扫参表里那一列记的是"我请求的档"。判点 → runtime_config_failfast.cppm
        --   `readRtgiDenoiseBlock`（这与同块里 restir_* 那几枚"透传 + 消费点拒"**刻意相反**，
        --   差别在 restir 的构造期本来还要按值做资源决定、这里不用，→ 上面那个结构体的 🔴）。
        -- ⚠ 本块**不受 `nrd_shape` 管辖**：`sigma_luma` 走 à-trous，而它门关也在跑 ⟹ 出厂图
        --   与三枚门关逐位锚吃的就是这四枚的默认值。**改默认值 = 动锚**，不是"改一个实验档"。
        denoise = {
            -- **慢历史**帧数帽 `A_s`（默认 **12.0**；合法域 **≥ 1**）。落点 =
            -- `rtgi_nrd_temporal` 的 `push.slowHistory`：`A_s = min(A_s_prev+1, 本值)` 而
            -- `alpha = 1/A_s` ⟹ 本值**就是**稳态混入比例（12 ⟹ 1/12 ≈ 0.0833）。
            -- 12 是 M2b（2026-11-16）实测收回来的：放到 32 那一档三列一起说明过长（块 std p99
            -- 只剩 HEAD 的 0.12×、DCR 细节 −15%、推拉 lag 湿面 +31% / 门洞 +73%）。
            -- ⚠ 1/12 不是二进制精确的 float（1/32 曾经是）⟹ 扫档时别拿"两档逐位相等"当判据。
            slow_history = 12.0,
            -- **快历史**帧数帽 `A_f`（默认 **6.0**；合法域 **≥ 1** 且 **≤ slow_history**）。
            -- 快历史是慢历史裁剪的**界来源**，必须明显短于慢历史才当得起"最近的真相"；
            -- `A_f > A_s` 被拒是**机制**约束不是笔误面（界比被约束的历史更慢 ⟹ 界恒等于历史自己
            -- ⟹ 裁剪静默失效，画面上只表现为"更糊一点"）。12 : 6 这条比是规格 §4.1 给的整数值，
            -- 不是扫出来的。
            fast_history = 6.0,
            -- clamp-to-fast 的**宽窄档** γ（默认 **2.0**；合法域 **> 0**）。慢历史混入前被钳进
            -- 「快历史 3×3 邻域的 μ ± γ·σ」（YCoCg 逐通道）。只改界的多宽，不改"混多少"——
            -- 与上面两枚帽子是两个正交自由度。§4.1 给的是"1..3 可调，先 2"；⚠ §4.5 预登记的
            -- 处置：若"裁剪方向对但太松"，先把 γ 降到 1 再判，**不要去动帽子**。
            clip_gamma = 2.0,
            -- σ_l 的**亮度系数** K（默认 **1.0**；合法域 **> 0**）。落点 = `rtgi_atrous` 的
            -- `push.sigmaLumaK`：`σ_l = K · sqrt(亮度加权 var) · 尺度 + 1e-3`（尺度那一支由
            -- `lumaSigmaCalibrated` 选：门关恒 1.0 且不读 len，nrd 尾吃逐像素 `1/√max(A,1)`）。
            -- 🔴 四枚里**只有这一枚直接进交付图**（à-trous 门关也在跑）；写 2.0 = 边缘停止整档
            -- 放宽（该断的边不断 = 前景/背景的 GI 混在一起），不是"亮度阈值翻倍"。
            -- 出厂 1.0 逐位安全：`1.0 * x` 逐位 = `x`。
            sigma_luma = 1.0,
            -- 命中距离归一化的**米刻度** s（默认 **1.0**；合法域 **> 0**；P1.5 立、2026-11-17
            --    随**世界单位归一到米**改回 1.0，`docs/world_units_plan.md`）。
            -- 语义 = **引擎单位 / 真实米**。落点 = 两条消费路同一个数：`rtgi_nrd_pack` 的
            -- `radiance.w`（自研尾）与 `restir_resolve` 写进 `rtgi_fixed2.a` 的那一份（外部 NRD
            -- 臂）。算式：`f = (3·s + 0.1·|viewZ|) · lerp(20, 1, specMagic(rough))`、
            -- `h = saturate(hitDist / f)`（`s` 只乘 A=3，因为只有它带长度量纲；B=0.1 无量纲、
            -- C=20 在 lerp 里 —— 推导全文在 `rgl/shaders/rtgi_nrd_shape.slang::nrdNormHitDist`）。
            -- 🔴 **为什么是 1.0**：世界归一到米之后 1 引擎单位 = 1 真实米 ⟹「引擎单位 / 真实米」
            --    的字面值就是 1，本键退化成**恒等**，标准档 `(3 + 0.1·|viewZ|)·lerp(20,1,smc)`
            --    逐字回来（IEEE 下 `3.0 * 1.0` 精确 = 3.0 ⟹ 与"没有这枚参数"的构建逐位同）。
            -- 🔴 **这条义务已履行**（三处都写着它）：`unitScale 0.01 → 1.0` 与**本键 0.01 → 1.0**
            --    必须同批落地，否则同一件事抵消两次 ⟹ 分母反而小 100 倍、`h` 大面积顶到 1。
            --    出处 = `rgl/shaders/rtgi_nrd_shape.slang` / `rgl/base/runtime_config.cppm` /
            --    本文件三处注释 + `docs/denoiser_completion_plan.md` §14.7 + `docs/world_units_plan.md`。
            -- 历史（**已作废的旧标定**，留着是为了别再走一遍）：世界还是 1:100 微缩时
            --    （`unitScale = 0.01`，1 单位 ≈ 100 m），s=1 的后果实测为 `h` 的 p50 = 1.6e-4 ~
            --    2.3e-3、W 机位 11.85% 的格子落进 fp16 次正规区（§6.1.0.21/22）——那是"世界被
            --    压扁"造成的，不是 s=1 本身有问题；当时取 0.01 = 把 f 从 60 引擎单位拉回 ~1 引擎
            --    单位。**归一之后那把被压扁的尺已经不存在，所以抵消项必须撤掉。**
            -- ⚠ **换资产 / 改 unitScale / 改实例 scale 仍得重看这一枚**：它标的从来不是画质，
            --    而是"这个世界的引擎单位有多长"。逃生口 `unitScale` 填 0.01（厘米资产）的模型，
            --    本键就得跟着填 0.01 —— 两枚是**同一个事实的两次声明**，不是两个旋钮。
            hitdist_meter_scale = 1.0,
            -- **慢历史帽的置信度加成**（默认 **0.0**；合法域 **≥ 0**；P3 立，2026-11-18）。
            -- 落点 = `rtgi_nrd_temporal` 的 `push.confidenceExtra`：
            --    `slowCap = slow_history + 本值 · conf` → `A_s = min(A_s_prev+1, slowCap)` → `alpha = 1/A_s`。
            -- `conf` ∈ [0,1] 由 pack 现算（`rtgi_nrd_shape.slang::nrdHistoryConfidence`：上一帧历史的
            --    线性视深 vs `prevViewProj` 的预测 + 法向点积，幂 4）。🔴 **不读辐射**——把单帧噪声
            --    读成"历史不可信"那条已在 2026-11-12（空间梯度）与 2026-11-14（时域梯度 A2）各被
            --    否决一次，负读数 → `docs/nrd_shape_plan.md` §6.1.0.5，不许重做。
            -- 🔴 **0 = 出厂档，语义是"帽子不加成"，不是"这条机制没接"**：本刀的全部逐位判据
            --    （分通道档 extra=0 与 P2b 归档逐位相同）就落在"0 合法且是默认"上。
            -- 为什么不直接把 `slow_history` 调大（M2b 已实测判死全局抬帽）：帽子 12→32 那一档
            --    块 std p99 只剩 0.12×、DCR −15%（纹理被抹平）、推拉 lag 湿面 +31% / 门洞 +73%。
            --    本枚要的是**逐像素**：几何对得上的格子多记几帧，遮挡边缘/新露出的格子照旧快遗忘。
            -- ⚠ 它改的是**帽**（帧数上界），不是 alpha 的式子；把 conf 乘进 alpha 那一族
            --    （`max(alphaBase, 1/n)` / 常数 0.1）被源树锚点禁着。
            -- 🔴 **2026-11-18 七臂矩阵裁决：出厂保持 0.0，别开。** W/SP 静态上
            --    `block32_std` / 高通残差只降 **1.1–1.7%**，而 `dcr_rms`（细节保持）掉
            --    **3.5%(4) / 5.2%(8) / 7.3%(16)**；mid 的噪声反而升 2.7–3.0%、far 火点
            --    204→294（+44%）。`E8` 与 `G8`（全局 `slow_history=20`）逐项相等 ⟹ 当前
            --    机位/位移下置信度门控**没有区分度**（视线深 30.5 m、fast 总位移 0.35 m ≈ 10 px）。
            --    要开必须先换激励（更大 truck 幅度 / 近处掠射机位）并重测；不要把这份读数
            --    读成"再调大一点就好了"。全文 → `docs/denoiser_replay_plan.md` §4 P3。
            confidence_extra = 0.0,
            -- specular 那一路**自己的**同名加成（默认 **0.0**；合法域 **≥ 0**；P3）。
            -- 为什么要分两枚：spec 从 P2b 起有**自己的**四张跨帧历史（`rtgi_nrd_hist_spec` 等），
            --    而两路交给滤波器的信号除过不同的材质项（diffuse 除 albedo·(1−metallic)、spec 除 F0）
            --    ⟹ 同一份加成换算到两条链上不是同一个时域响应。docs §9.3「spec 历史与 diffuse
            --    共享 alpha」那条残留的出口就在这里。取值唯一入口 =
            --    `rtgi_nrd_impl.cppm::nrdConfidenceExtra(tuning, specPath)`。
            confidence_extra_spec = 0.0,
            -- ── P4c（2026-11-19）第八枚：**可热载**。远处湿面空间滤波的平台高度 ∈ [0,1]，默认 **0.0**
            -- 0 = 远处不做空间滤波（= 出厂档 = 当前交付图逐位不变）。为什么需要它：P4a 的距离门把
            --    远处整条掐掉，远处只剩 P4b 的中值 clamp（只治单格火点），**普通颗粒没人管**
            --    ⟹ 用户开着 firefly 的现场反馈"近/中差不多，远景湿面噪点不够"（P4b 读数：far 的
            --    块 std 0.162 = near 0.0248 的 6.5 倍）。
            -- 而"把空间滤波直接铺回远处"= P4a 第 1 档那条**已被否决**的路（mid/far dcr −43~48%）
            --    ⟹ 中间那一档 = 远处**部分强度**：0.25 / 0.5 是本刀给用户现场热载看的两档。
            -- 生效点 = `rtgi_wet_weight.x` 的距离因子（`max(1−sm(5,12), 本值·(1−sm(12, 下一枚 wet_far_end)))`，
            --    公式住 `rgl/shaders/rtgi_nrd_shape.slang::nrdWetDistanceWeight`；端点 = 下一枚）；
            --    `.y`（火点抑制的强度）**不乘**距离因子，所以本键不动火点那条路。
            -- ⚠ **本值不是"只管 12 m 之外"**（sm 左端 clamp ⟹ 它是全距离的地板）：实测 0.25 档从
            --    9.72 m 起、0.5 档从 8.50 m 起把权重抬到本值；near 带（≤8.33 m）两档都逐格不变。
            --    ⟹ 边看边调时"抬高本值"与"把滤波推近"是同一件事，别当纯远处旋钮用。
            -- 🔴 与上面三枚 `wet_spec_*` 不同：那三枚改图形态（重启才生效），本枚只是乘子 ⟹ 热重载
            --    白名单内（改完下一帧生效，日志回声"九枚生效值"那一行会跟着变）。
            -- ⚠ 值域 [0,1]：>1 会叫距离因子越过 1、而它是直接当 lerp 系数用的 ⟹ 远处过度混合且
            --    没有任何一处会报错（解析期拒，不做钳制）。
            -- 🔴 P4d（2026-11-19）追加：0.5 档在用户机位 U 买到 yaw 相邻帧 wet_mid **−8.7%**
            --    （`>8` 闪点占比 −16.2%），代价 = mid dcr −2.2%（石板浮雕更平）+ 干面/植被按
            --    0.5 强度被拖进滤波（变化格 128→226 / 16→38）；而 8–12 m 已在地板上的格子
            --    时域 +0.2%（抬系数压不动）。⟹ 0.5 只当试验档，不翻默认；读数 → p4/p4d/。
            wet_far_weight = 0.0,
            wet_far_end = 30.0,
            -- ── P4d（2026-11-19）第九枚：**可热载**。上面那条地板的**衰减终点**（米），默认 **30.0**
            -- 与上一枚**正交**：`wet_far_weight` = 平台**高度**（强度），本枚 = 衰减**终点**（覆盖距离）。
            -- 为什么加它：30 m 是按 W/SP 机位（湿面 6–20 m）标的；更远的取景（湿面铺到 30–60 m）
            --    在 30 m 外拿不到任何权重（farWeight=0.25 时 d=40 m = 0），需要一个范围旋钮。
            -- 🔴 **它不是用户机位中景颗粒的出口**（P4d 实测，读数 → /home/robin/program/p4/p4d/）：
            --    用户机位 U 的湿面 viewZ p10/p50/p67/p90 = 9.4/11.7/13.6/19.9 m，**79.5% ≤16 m**，
            --    那里权重早就是 0.22–0.27；E100 相对 E30 只买到静态 mid −0.4% / yaw mid −2.0%
            --    （16–30 m 只占 17.5%；40–60 m 的权重从 0 抬到 0.12）。那一档该动的是
            --    `wet_far_weight`（0.5 的 yaw mid −8.7%）或核，不是端点。
            -- 生效点 = `farFloor = wet_far_weight · (1 − smoothstep(12, 本枚, viewZ))`；d ≤ 12 m 处它恒
            --    = `wet_far_weight`、与本枚无关 ⟹ **拉远端点不动近处**，代价只落在远处那一段。
            -- 🔴 合法域 **> 12**（= 12 让 smoothstep 分母为 0）；不封顶、不钳制（越远覆盖越远，代价是
            --    远处纹理被拉进滤波 —— 这个取舍看 p4d 的表，不靠解析期报错兜）。
            -- 🔴 出厂 30.0 = **交付锚**：与 P4c 逐字同式 ⟹ 出厂图与 P4c 的 A25 归档逐位不变。
            -- ── P4a 能力组两枚（默认关 = 出厂逐位不变；**改这两枚要重启**，它们不在热重载白名单里）──
            -- 开 = spec 那一路三轮 à-trous 之后多一条 `rtgi_wet_spec_filter`（只对湿面那一族格子
            --    再压一次空间噪声，非湿面**逐位不变**），而 unpack 的 specular 输入改读它的输出。
            -- 蕴含 rtgi.nrd_split_tail（不满足 = 拒启动并点名）。
            -- ⚠ 权重阈值（0.20 / 0.45）与距离门（5 / 12 m）**不在这里**：那是 Bistro 资产的标定，
            --   唯一声明处 = `rgl/shaders/rtgi_nrd_shape.slang::nrdWetSpecWeight`（不是旋钮）。
            -- 🔴 **第 2 档读数（2026-11-19，W/SP，step=4 + 5–12 m 距离门；读数 → /home/robin/program/p4/p4a/）**：
            --   W wet near 块 std −6.9% / dcr −5.4% / 火点 #>4 2→1；mid −6.2% / −5.7%；
            --   **far 0.0%**（距离门 = 0，远处一块没动）；非湿面 metal/wall/foliage/glass/wood/other
            --   **逐像素 0**，dry 仅 266 px 变（max 0.0035）；SP 全 0（方斑机位在距离门之外）。
            --   第 1 档（step=8、无距离门）mid/far 的 dcr 掉 **43–48%**、交付图肉眼发软 ⟹ 已否决。
            --   ⚠ 第 2 档仍是**轻度降噪换轻度软化**（near/mid 各 −5~7%），没有到"一眼干净"；
            --   远处那颗 103 的湿面高光在第 1 档被压到 52，第 2 档的距离门把它放过了 —— 若用户觉得
            --   远处仍刺眼，下一步是**全距离的火点抑制（中值/截尾）**，不是把空间滤波铺回远处。
            --   出厂保持 false：先让用户开一档目检，眼睛说值再谈默认。
            wet_spec_filter = false,  -- DI 测试：隔离湿面滤波
            -- 抽头步长（**半分辨率像素**；5×5 最外抽头 = 跨 `4·step` 个全分辨率像素）。
            -- 与 à-trous 的逐轮 step（1/2/4）无关，本 pass 只有一轮。合法域 ≥ 1 的整数。
            -- 第 1 档 8 实测 mid/far dcr −43–48%（远处覆盖的世界尺度太大）⟹ 第 2 档收回 **4**。
            wet_spec_step = 4,
            -- ── P4b 火点抑制档（2026-11-19，默认 **false** = 与 P4a 逐位同）──────────────────
            -- 开 = 上面那条 `rtgi_wet_spec_filter` 里多两条分支：
            --   ① **全距离**把中心格换成它 5×5 邻域的 luma **中值**（按 中心/中值 的比值在 [4,8]
            --      过渡），强度乘 `rtgi_wet_weight.y`（= 只含 roughness 因子、**不**乘距离门）；
            --   ② 近/中的 5×5 **均值**改成**截尾均值**（丢 luma 最大/最小各 3 个，其余按原
            --      深度/法向权重）——目的不是"更聪明地摊平"，是**不让均值把火点摊到邻域**。
            -- 实测动机（P4a 第 2 档遗留）：远处那颗湿面 spec 火点完全没被碰（W 全分辨率 (566,168)
            --   交付 103.31，输入 rtgi_fixed2 = 31064.2），而 5×5 均值把它摊成邻域 >1 的晕
            --   （W near `#>1` 12→14）⟹ 火点要的是**替换**，不是再平均一次。
            -- 🔴 蕴含 rtgi.denoise.wet_spec_filter（不满足 = 拒启动并点名：它是那条 pass 里的
            --   分支，能力组整条关着时没有读者）。**不改图形态**（附件/pass/绑定一条都不多），
            --   所以消融它时两侧的画面差里不掺任何接线变化。
            -- ⚠ 阈值 4/8、窗口 5×5、截尾 3+3 **都不是旋钮**：唯一声明处 =
            --   `rgl/shaders/rtgi_wet_spec_filter.comp.slang` 的 kFireflyRatioLo / kFireflyRatioHi
            --   / kWetWindowTaps（Bistro 标定、换资产要重测）。出厂保持 false，等读数与目检。
            wet_spec_firefly = false,
        },
        -- **自研尾的分通道档**（P2a，默认 false = 门关）：`restir_resolve` 三出 ——
        -- `g_out` = diffuseDemod、`g_out2` = specularDemod、`g_out3` = **纯方差**
        -- `var·weightSum²`（附件 `rtgi_fixed_variance`，第 1 步叫 `rtgi_fixed_moments`）；去噪尾
        -- 两路各自滤波（共享 guides 与同一份方差；specular **没有跨帧历史**，只走空间滤波），
        -- unpack 出口按块左上材质重建**出射**（滤波器里不再有 albedo 纹理）。
        -- 蕴含 rtgi.restir 与 rtgi.nrd_shape；不满足 = 拒启动并点名，不静默回落。
        -- 🔴 **门关档逐位不变**是硬判据（`just regress ab --set restir=true --set nrd_shape=true`
        --   → `93be0118…`）；门开档是**真实画质改动**（W 机位交付图 −0.72% vs N0，2026-11-18），
        --   它的全部读数必须从零采。设计/读数 → `docs/denoiser_replay_plan.md` §4。
        nrd_split_tail = false,  -- DI 测试：隔离分通道尾
        -- ReSTIR DI 子系统的门（Stage 2 = **独立 DI 灯 buffer**，容量 16 覆盖 bistro 12 盏；默认
        -- **false**）。门关 = 不分配 buffer / 不领槽 / 不写 descriptor（构造性保证）。
        -- 🔴 四条 pass（initial / temporal / spatial / final）**已接图**（门开 = 全链跑并写
        --   `rtgi_di_out`）；**没有消费者的是输出 `rtgi_di_out`**：它不写 `rtgi_fixed`、不进 GI
        --   的任何附件，也不参与成片链（见 rgl/frame/rtgi_di.cppm 文件头）。它不蕴含 restir / nrd。
        -- 前向 kMaxLights = 8 与 scene data 布局一个字节都不改。全文 → docs/restir_di_plan.md。
        di = true,  -- ReSTIR DI 测试门
        -- RTGI **逐帧 refit TLAS** 门（拍板 ⑥ 的一小步，默认 false = 门关）：开 = 每帧在帧首段
        -- （与逐簇剔除同相位、`rtgi_trace` 之前）对**同一枚 TLAS 句柄**重发一次实例数组 + AS 构建，
        -- 于是 `spin` / 任何写进 `Transform` 的动画都能被**射线**看到，而不只是被光栅看到。
        -- ⚠ 只还「实例矩阵逐帧跟住场景」那一格：**没还**「RT 原点随相机走」——`rtOrigin` 全程不变
        --   （烘焙 / 网格 / 天空表都在那个空间）。剩余边界 → `RtAssembly::rtOrigin()` 注释。
        -- 为什么默认关：出厂 spin 关 ⟹ 每帧 refit 结果与启动那次逐位相同，纯属白付一次 AS 重建。
        -- 门关 = `Renderer::tlasRefit` 恒 nullptr ⟹ 零命令零分配（四枚截图锚逐位不变的前提）。
        -- 🔴 本门**蕴含** `enabled`（要那枚 TLAS 在）**且** `realtime`（否则没有任何逐帧射线消费者，
        -- refit 白做）；不满足 = **启动期硬失败并点名缺哪一枚**，不静默回落（回落 = "动态到底生效
        -- 没有"无从判断，而本门的判据正是 TLAS/光栅对账的 WARN 从有到无）。
        -- 判据与读数 → `docs/rtgi批2_场景TLAS.md`；全文 → runtime_config.cppm `rtgiDynamicTlas`。
        dynamic_tlas = false,
        -- **GI 来源选路**（DDGI 移植 M1-A）：两档**互斥**，回答的是「间接漫反射的 E 从哪来」。
        -- 为什么是一枚枚举而不是两个布尔（`ao.mode` / `aa` 同一条理由）：两布尔的失效形态 =
        --   「两个都开、引擎静默关掉一个」，申报值与生效值分家；一个槽位只有一个值，那种写法不存在。
        -- "sh9"  🔴 **出厂态** = 现有 3D SH9 探针场（`shaders/rtgi_volume_field.slang` 的 9 图采样，
        --   由 `rtgi.enabled` 那套启动期烘焙产出）。四枚截图锚与 `qa/configs/` 各靶的判据画面
        --   全按这一档标定。
        -- "ddgi" = 世界空间探针网格 + 逐帧射线更新（`docs/ddgi_plan.md`）。两条路径返回的都是
        --   **辐照度 E**，π 契约不变（π 的唯一出处仍是 `rtgi_units.slang`）。
        -- 🔴 **M1-A 本键零消费者**：本刀只落地地基（枚举 + fail-fast 解析 + 八面体/铺法纯函数 +
        --   CPU 侧尺寸真相源 `rgl/ddgi_volume.cppm`），**一条 pass 都不接** ⟹ 写 "ddgi" 今天不改变
        --   任何一帧。接消费者 = M1-B（届时补「ddgi 而探针网格资源不在场 = 启动期硬失败并点名」的
        --   蕴含判点，判点在装配层，照 `ao.mode` 的 `rtaoTlasSlotOrThrow` 先例）。
        -- 🔴 **没有 "off" 档**（写了 = 未知值 = 启动报错）：关掉 GI 的逐位口径是 `rtgi.enabled =
        --   false` 那条既有路径，本键只选来源、不选要不要。
        -- 未知值 = 启动 fail-fast（aa/ao.mode 纪律：静默回落 = DDGI 臂根本没跑而截图判据全绿）。
        -- 选路在**装配期**（运行时 flag 挡不住 slang 的浮点重排）⟹ **改它要走重启**。
        -- 回落值唯一真相源 = RuntimeConfig::giSource 成员初始化（rgl/runtime_config.cppm，仍是 sh9）；
        --   🔴 成员默认刻意不动、本文件写的也是同一个值，与 `rtgi.enabled` / `ao.mode` 同一条裁决
        --   （`qa/configs/` 不写本键 = 按出厂档标定，翻成员默认会把它们一并翻掉）。
        gi_source = "sh9",
        -- SH9 探针网格烘焙参数（RTGI 批 2 刀 5，决定 F）：**没有自己的门**——烘焙与探针同档
        -- （enabled 开才跑），本块只给参数。默认值唯一真相源 = RuntimeConfig::rtgiGrid* 成员
        -- 初始化（rgl/runtime_config.cppm），本文件不写 fallback；缺子表 = 全用那份默认。
        -- 🔴 网格 AABB 属**场景配置**（哪个场景烘哪块空间），要显式写在场景那份 runtime.lua 里
        -- ——闭式侧（imgqa rtgi-grid）解析同一份，任何一侧"自动算包围盒"都是第二个来源。
        -- 键形如：grid = { aabb_min = {-3.5,3.5,-4.5}, aabb_max = {2.5,5.5,1.5},
        --               res = {8,4,8}, rays_per_probe = 256 }（现值示例 = qa/configs/proc_scene）
        -- 🔴 本块的值全部由实测定（债-168，2026-10-28；推导链与踩过的错见批文档 §1.12.7）。
        -- **尺度事实**（2026-11-17 世界单位归一到米之后重写；旧世界那一份「世界半径 = 116.26 ×
        -- unitScale 0.01 = 1.1626」已随 `docs/world_units_plan.md` 那一批作废，不在这里留双层）：
        --   · 世界半径 = 116.26 × unitScale **1.0** = **116.26 m**。sidecar
        --     `assets/bistro_exterior.rgl.lua` 的 `bounds.radius = 116.26` 明写「不含 entity
        --     scale」⟹ 归一后它**就是**世界半径（旧微缩世界里直接拿它会大 100 倍）。
        --   · `rebase = true` ⟹ 几何被平移到**以原点为中心**（日志
        --     「TLAS/光栅首帧对账 … 渲染原点=(…)」= 交付机位本身）。
        --     所以 AABB 绕**原点**，不是绕 sidecar 那个 (14.37, 8.56, 2.98)。
        --   · 街道地面层不能被切掉（地面反弹是室外 GI 最大的一笔）⟹ y 下界在场景半径之外留余量：
        --     旧盒 y 下界 −0.1（= 场景半径 1.1626 之外 0.1 单位）×100 = 本盒的 −10.0。
        -- 现值 = **旧盒逐分量 ×100**（对账：跨度 2.3252/1.2626/2.3252 → 232.52/126.26/232.52，
        --   三轴比值恰 100.0000；res 不动 ⟹ 格子 0.15501/0.18037 → 15.50133/18.03714，比值同
        --   100.0000）⟹ 与旧世界**同一个物理盒子、同一物理间距**，不是重新标定。
        -- 🔴 **射线数已实测收敛，别再抬**：低档 256 射线 max|系数| 3.544923 vs 高档 1024 射线
        -- 3.544900（差 2.3e-5）⟹ 本场景 256 条/探针就够，抬 rays_per_probe 是纯付钱。
        -- 成本账（本机 8060S 实测，**旧微缩世界那一代**）：2048 枚探针 / 启动期 A 16.22 + B 62.07 =
        -- **78 ms** / rays 48.00MB cells 216.0KB planes 288.0KB。命中率 271345/2097152 = 12.9%、
        -- **2048 枚探针全部有命中**（默认盒下是 254/256）。⚠ 归一后格子物理尺寸不变（0.155 单位
        -- ×100 = 14.5 m），成本与命中率**未重量**——这条账要翻新尺度读数得重跑 `imgqa rtgi-grid`。
        -- ⚠ 命中率**不是优化目标**：盒子缩到物理 0.2 见方时命中率能涨到 73%，但网格只覆盖
        -- 那么点空间，什么都照不到（本轮实测扫过六档，全文 → 批文档 §1.12.7）。
        -- 🔴 **尺度事实**（世界单位归一到米之后，2026-11-17；`docs/world_units_plan.md`）：
        --   · 世界半径 = 116.26 × unitScale **1.0** = **116.26 m**（旧微缩世界：116.26 × 0.01
        --     = 1.1626 个单位，而 1 单位 ≈ 100 m，同一个物理尺寸换了一把尺子）。
        --     sidecar `assets/bistro_exterior.rgl.lua` 的 `bounds.radius = 116.26` 明写「不含
        --     entity scale」⟹ 直接拿它当世界尺寸在**旧世界**里会大 100 倍；归一后两者相等。
        --   · `rebase = true` ⟹ 几何被平移到**以原点为中心**（日志
        --     「TLAS/光栅首帧对账 … 渲染原点=(…)」= 交付机位本身）。
        --     所以 AABB 绕**原点**，不是绕 sidecar 那个 (14.37, 8.56, 2.98)。
        --   · 街道地面在 y ≈ 6 m（SSR 参考机位的相机高度，camera.lua 注释；旧世界读作 0.06）。
        -- 现值 = 实测场景包围盒 ×100（与旧世界**同一物理盒子**，y 下界留 10 m 余量防切地面），
        --   res 保持 16×8×16 ⟹ 格子 = 14.5 m（旧 0.155 单位 ×100 = 同一物理间距）。
        -- DI 测试：把 SH9 探针盒挪到场景外（远处全 miss），并配夜景天空表（辐亮度极低）
        -- ⟹ GI 项≈0，DI 的点光贡献不再被「命中=baseColor 常数发射面」的假日光淹掉。
        grid = { aabb_min = { 10000.0, 10000.0, 10000.0 }, aabb_max = { 10001.0, 10001.0, 10001.0 },
                 res = { 2, 2, 2 }, rays_per_probe = 16 },
    },

    -- ── AO 通道选路（2026-11-06 双通道重构）——两档**互斥**，各是一条完整通道 ──
    -- 为什么是一枚枚举而不是两个布尔（`aa` 三态同一条理由）：两布尔的失效形态 = 「两个都开、
    --   引擎静默关掉一个」，申报值与生效值分家；一个槽位只有一个值，那种写法根本不存在。
    -- "ssao"（**回落值**，非出厂态）= pass state "ao" / 条目 ao / shaders/ao.frag（深度图屏幕空间采样）
    --   ⟹ 施加点 = **IBL 漫反射**（light.frag 的 shadeAmbient）。⚠ 它在出厂 GI 下**按设计无贡献**
    --   （`rtgi.enabled=true` 时 IBL 漫反射整项置 0，而 SSAO 的施加点就是那一项 → `docs/rtao_plan.md` §4），
    --   且 `docs/rtgi_realtime_plan.md` 的实时链也不吃它 ⟹ 选 "rtao" 之前，AO 在出厂图上是看不见的。
    --   （选路在装配期，非出厂那份 SPV 连管线都不进 = 结构性旁路，不是"有但旁路"。）
    -- "rtao" 🔴 **出厂态**（2026-11-06 转正）= pass state "rtao" / 条目 rtao / shaders/rtao.frag（从 G-buffer 重建 P/N，
    --   沿法向正半球发 4 条余弦加权短射线，追启动期那枚 TLAS）
    --   ⟹ 施加点 = **GI 间接漫反射**（light 与透明段同口径）。两档写**同一张** R8 可见度附件
    --   （附件名恒 `ao`，`/readback` 名单不变），但施加点不同 ⟹ 成片必须不同。
    -- 🔴 本键**蕴含** `rtgi.enabled`（rtao 档要烘焙那枚 TLAS，与 rtgi_trace 同一枚，不另建）：
    --   不满足 = **启动期硬失败并点名**，不静默回落（回落 = 画面照样出而"这块暗的到底是 SSAO
    --   还是 RTAO"无从判断）。判点在装配层 `rtaoTlasSlotOrThrow`，配置层看不见烘焙在不在场。
    -- 🔴 **没有 "off" 档**（写了 = 未知值 = 启动报错）：`scene.lua` 的 `ao.strength = 0` 就是
    --   唯一的关法，而且是**逐位**的关法（两枚 AO shader 都早退写 1.0、消费者乘 1）。
    -- ✅ rtao 档**逐位可复现**（实测 2026-11-06，与 `runtime_config.cppm::aoMode` 声明处「不做逐位锚」
    --   的原话相反——那条的理由是「它是另一套 AO、语义与四枚 ssao 档锚不同」，不是「它不可复现」；
    --   本键的样本按**像素哈希**取低差异序列，不吃帧号 ⟹ 逐帧同图）：实时关时同配置两次独立进程
    --   同为 `f2de982afcf545d6`。转正后它并进出厂默认锚（当代 `a7f66306a94ffb6e…`，上一版 `40fc6a8d96c18496…`；
    --   那一枚要钉绝对帧号，因为**实时链**吃帧号，与本档无关——同日两次换代（转正、噪声修复）动的都是实时链，
    --   本档自身形态未变）。
    --   4 射线二值命中 ⟹ 可见度只有 5 个台阶，仍是本档的已知画质代价（无时域、无去噪）；
    --   画质判据（零 VVL + 接触区更暗 + 平坦区 ≈ 1 + 成片与 ssao 档不同）→ rgl/shaders/rtao.frag.slang 头注释。
    -- 生效现场看启动日志 `pipeline entry: rtao（…）` 或 `pipeline entry: ao（SSAO…）`；
    --   改它要走重启（选哪条通道在装配时定）。
    -- 回落值唯一真相源 = RuntimeConfig::aoMode 成员初始化（rgl/runtime_config.cppm，仍是 ssao）；
    --   🔴 **成员默认刻意不动、只翻本文件**，与上面 `rtgi.enabled` 同一条裁决（741-744 行那段）：
    --   `qa/configs/` 各靶目录都不写 `ao.mode`，翻成员默认会把它们一并翻成 rtao，而那些判据的画面
    --   与阈值是按 ssao 档标定的（实测确认：qa/configs 下无一处写 `ao.mode` 或 `rtgi.realtime`）。
    ao = {
        mode = "ssao",  -- DI 测试：不叠加 RTAO
    },

    -- DIAG：隐藏窗启动、第 N 帧后显示（可见窗 fault 排查；-1 = 立即显示）
    show_after = -1,

    -- present_mode：窗口交换链 present 模式（批 9.3 用户追加，headless 恒 eFifo 忽略此键）：
    -- "immediate" = 现状（硬要求 eImmediate，Wayland compositor 管帧同步）
    -- "fifo"      = eFifo（vsync 阻塞、帧率 = 刷新率；present_timing 双模式对比测量用）
    present_mode = "immediate",

    -- imgui 面板字体（Phase 10b 批 11b.1，仅 diagnostics.imgui=true 时生效）：
    -- ui_font = 字体文件绝对路径，空 = 自动探测链（MiSans Light → MiSans → Noto CJK
    -- → 文泉驿 → Windows 微软雅黑/黑体，链表见 imgui_layer_impl kUiFontCandidates）；
    -- 中文渲染需系统字体有对应字形 + imgui[freetype]（CFF 轮廓，如 Noto CJK）。
    ui_font = "",
    ui_font_size = 18.0,   -- 字号 px（imgui 内建 13 太挤；Light 字重发虚就调大或改用 MiSans-Regular）

    -- 截图不在本文件：出图走 RPC `POST /shot`（门 diagnostics.rpc），一次性冒烟/截图用
    -- `just smoke` / `just shot`（tools/smoke.py 用 RGL_CONFIG_DIR 铺一次性配置，
    -- 不碰本文件也不碰 build 副本，因此没有需要复原的状态）。
    -- 相机位置不在本文件——编辑 camera.lua 顶层 position/target/fovDegrees。
}
