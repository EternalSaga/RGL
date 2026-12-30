--!role experimental config render
-- kdx/data/presets/procedural_presets.lua —— 程序化场景预设的**参数本体**（RTGI 批 2 刀 4b-0）。
--
-- ## 这份文件是什么（以及为什么它存在）
--
-- 四枚 `proc_*` 预设的**几何参数 + 外观**原先写死在 `kdx/procedural_presets.cppm` 的 C++
-- constexpr 里。那带来一个结构性缺口：`git:docs/rtgi批2_场景TLAS.md` §1.9.1 的逐像素闭式对拍
-- 需要知道半轴 / 半径 / 面数，而闭式解**不许 import 引擎**
-- （`tools/imgqa/CMakeLists.txt` 明写"别照本行推广"，理由：闭式解的价值是"独立第二实现"）。
-- ⟹ 参数搬进这份**数据档**，引擎与工具**两侧都消费同一份**。
--
-- 🔴 本仓已有的另一种绕法是"手抄 + 绊线"（`tools/imgqa/aa_coverage.h`）。本刀不走那条：
-- AGENTS 项目哲学第 1 条——单一来源不承重，**访问路径必须消费那个来源**才承重。绊线能拦
-- "抄错了"，拦不住"改一处没改另一处后绊线本身也跟着改错"。
--
-- ## 🔴 这不是运行期配置（改档要重启才生效）
--
-- 档路径是**编译期定义** `KDX_PROCEDURAL_PRESET_DATA`（`kdx/CMakeLists.txt` 里 PUBLIC 挂在
-- kdxbase），装载发生在预设首次合成之前（进程内 static，见 `procedural_preset_data.cppm`）。
-- ⟹ **`--set` 打不到这里，也没有任何运行期入口**。后来者若以为能 `--set proc_box.halfExtent=1`
-- 调几何，那是错的：几何是**源码事实**，运行期改它会让 TLAS / 包围球 / 闭式对拍三方对不上。
--
-- 🔴 **为什么它住在源码树而不是 `configs/`**：进配置系统就会被 `--config-base` 按目录复制走，
-- 于是"每份验证配置各带一份内置资产几何"= 按目录复制的**第二个真相源**。
--
-- ## 装载失败口径：炸，不回落
--
-- 文件缺失 / 解析失败 / 枚数不是 4 / 少一枚 / 键名拼错 / 数值非法（半轴 ≤ 0、metallic 越界…）
-- ⟹ 启动期抛可归因错误（先例 = 资产 sidecar 对账失败是 `throw`：登记错了炸在登记处，比带着
-- 错值渲染完再查便宜）。**没有任何缺省值**——本文件里每个键都是必填。
--
-- ## 严格面（解析器的判据，写在这里免得有人"顺手加个键"）
--
-- - 顶层只准 `presets`；条目只准 `type/key/shape/role/geometry/appearance`；
--   `geometry` 的键集**由 shape 决定**（见下），`appearance` 恒为 `baseColor/metallic/roughness`。
-- - 未知键 = 启动错误（不是 warn）：这份档没有"前向兼容的将来键"要留，
--   所以"静默忽略"在这里只会把笔误藏起来。
-- - 值域：半轴与半径 > 0；stacks/slices 是 ≥ 3 的整数；baseColor 三分量 ∈ (0, 1] 且 alpha 恰 1；
--   metallic / roughness ∈ [0, 1]。
-- - 🔴 `role` 是**判据角色**（`"ground"` 恰好一枚 / `"wall"` 至少一枚 / 其余省略）。可用性判据
--   按角色找判据对象，不按 type 拼写、不按表下标。删掉下面任何一枚带 role 的条目 ⟹ 启动炸
--   （"少一枚预设必须炸"就是被这条抓住的；只数枚数不管：删掉盒留 3 枚照样能过两两判据）。
-- - "两两不同色 / 地面明显暗于其余三枚 / 墙是薄板"这三条**不在这里判**——它们是**可用性判据**
--   （值合法但判据载体失效），住在 `procedural_preset_data.cppm` 的 `checkProceduralPresetsUsable`，
--   装载成功后同一次启动里跑，违反即抛。
--
-- ## 数值出处（改之前先读，别只看这里）
--
-- 外观是**线性域**（glTF baseColorFactor 契约，loader 原样透传），不能按 sRGB 直觉调。
-- 四枚两两不同色、且地面明显压暗——这不是审美，是判据载体的可用性：地面原先与盒同色
-- （实测 p50 ≈ 216 近纯白）⟹ 盒子的**顶面**与地面逐像素相同，主 agent 把"看不见顶面"误读成
-- "盒子缺面、渲染成开口壳"，白查一轮几何。分工：**地面靠明度**与三个物体分开（并给逐位差分
-- 留出上下余量），**墙/盒/球靠色相**互相分开。逐条实测读数（p50 / 各区域取点）
-- → `qa/configs/proc_scene/scene.lua` 的「读图红线」段与 `kdx/procedural_presets.cppm` 头注释。
--
-- 地面与盒**同几何**：那半轴 `0.5` 只写一份（在盒条目里），地面条目**不写 geometry**
-- ⟹ 装载规则「`shape = "box"` 且 geometry 缺省 = 取本档里**第一枚声明了 geometry 的 box 条目**
-- 的已加载值」（不是回落某个默认数：找不到可继承的那枚 = 启动错误）。写成两份 0.5 就是两个
-- 可漂的数，而"地面与盒同几何"正是 `tests/test_procedural_presets.cppm` 逐位对账的那条性质。
--
-- ⚠ 球的 roughness 从 0.35 抬到 0.55 是**避开** env 镜面 IBL 在掠射 + 低粗糙度下的麻点
-- （两臂对照定位过：`shadow:mode="none"` 不变 / `environment.intensity=0.0` 消失 / 换光向麻点
-- 留在球面同一处）。不是修，真判它得走 imgqa → `docs/还债总账.md` 债-145 那族。
return {
    presets = {
        -- 单位盒：1×1×1，形状靠实体 scale 变（scale 是**均匀**的单个 float）。
        {
            type = "proc_box",
            key = "builtin:proc_box",
            shape = "box",
            geometry = { halfExtent = 0.5 },
            appearance = { baseColor = { 0.190, 0.310, 0.570, 1.0 }, metallic = 0.0, roughness = 0.55 },
        },
        -- UV 球：直径 1 的单位球（与盒同尺度）。stacks/slices 决定三角形数
        -- = 2·slices + (stacks−2)·slices·2；32×48 ⟹ 2976（公式出处 = makeUVSphere 接口文档）。
        {
            type = "proc_sphere",
            key = "builtin:proc_sphere",
            shape = "uv_sphere",
            geometry = { radius = 0.5, stacks = 32, slices = 48 },
            appearance = { baseColor = { 0.720, 0.280, 0.140, 1.0 }, metallic = 0.0, roughness = 0.55 },
        },
        -- 墙 = 8m 宽 × 5m 高 × 10cm 厚的**竖直薄板**（半轴按 宽/高/厚 = x/y/z 排
        -- ⟹ 未旋转时法向是 ±z，`rotation = {0,90,0}` 那面换成 ±x）。
        -- 🔴 薄板形状**必须**住在预设的三个半轴里，而不是"单位盒 + 非均匀 scale"：
        -- `SceneEntityDesc::scale` 是单个 float，且 world 法向按 mat3 直乘假定均匀缩放
        -- （`scene_config.cppm` 的 SceneEntityDesc 注释点名了这条）⟹ 硬塞 vec3 scale 会顺手
        -- 弄坏世界法向。半厚取 0.05 而**不是 0**：`makeBox` 对任一半轴 ≤ 0 直接返回空网格，
        -- 而真零厚度在光追侧是单面几何（命中哪一面决定法向朝哪，GI 的半球判定会随命中面翻转）。
        {
            type = "proc_wall",
            key = "builtin:proc_wall",
            shape = "box3",
            role = "wall",
            geometry = { halfWidth = 4.0, halfHeight = 2.5, halfThickness = 0.05 },
            appearance = { baseColor = { 0.600, 0.470, 0.290, 1.0 }, metallic = 0.0, roughness = 0.70 },
        },
        -- 地面：**与盒同几何**（geometry 缺省 = 取盒那枚的 halfExtent，见文件头），
        -- 外观是深中性灰（线性亮度 ≈ 0.137 = 原盒值的 1/4）；roughness 0.80 比盒/墙更钝
        -- ——地面要读成"哑光混凝土"，别在暗斑旁边再叠一条镜面亮带。
        -- 为什么"几何相同"还要单开一枚预设：配置里**没有** per-entity 颜色，外观只跟着预设走；
        -- 去重键也**必须**不同（同键 = 同一份上传模型 = 同一个材质条目，颜色就分不开了）。
        {
            type = "proc_ground",
            key = "builtin:proc_ground",
            shape = "box",
            role = "ground",
            appearance = { baseColor = { 0.128, 0.138, 0.152, 1.0 }, metallic = 0.0, roughness = 0.80 },
        },
    },
}
