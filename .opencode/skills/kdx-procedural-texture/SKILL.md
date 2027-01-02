---
name: kdx-procedural-texture
description: Knodax 零贴图程序化延迟材质图案的设计与验收——PBR 三通道的硬约束（底色值域/粗糙度保均值/金属语义）、三层对比预算、像素足迹与法线衰减、斑点覆盖率的离线定量、G-buffer 通道读数验收、四处注册同步。触发词：程序化纹理、程序化材质、procedural pattern、proc_ 风格键、麻子、斑点、IPattern、SurfaceSample、footprint、瓦片图案、漆面剥落、图案难看、粗糙度调制、法线太弱、flat、G-buffer 读数。
---

# 程序化纹理（零贴图延迟材质图案）

住处：`kdx/shaders/procedural_patterns.slang`（图案本体）+ `procedural_noise.slang`
（哈希/噪声/Voronoi 基元）+ `procedural_geometry.frag.slang`（入口，写 G-buffer 五通道）。
资产侧每块面归哪个材质归 DCC 定；glTF 材质（名字唯一）→ sidecar 登记 style →
`configs/material_wiring.lua` 路由到一份图案特化 SPV。贴图材质走同一条接线（回落
pbr 规格），本 skill 只管零贴图图案这一支。

## 1 PBR 通道契约（图案输出必须守的硬约束）

光照侧是标准件（`pbr.slang`：电介质 F0=0.04，金属 F0=底色，漫反射 =
底色×(1−metallic)/π）。坏的从来不是光照核，是图案喂进去的数。四条：

- **底色是线性值且必须 ∈ [0,1]**。逐处乘子要「均值约 1、峰值（各乘子同时取上限）≤1.15」；
  入口 `procedural_geometry.frag.slang` 写的 clamp 是兜底不是许可证——峰值靠 clamp
  削平会让最亮的那档大片饱和白。参数表（改前峰值 → 改后）：砖 1.26→1.148、石 1.265→1.113、
  木 1.232→1.134、叶 1.31→1.15、草约 1.57→1.14。
- **粗糙度只能在材质因子周围小幅调制且保均值**，偏移上限约 ±0.11（绝对值）。理由是
  GGX 的 alpha = 粗糙度²：因子 0.90 被图案乘成 0.54 后，alpha 从 0.81 掉到 0.29，
  斑点靠镜面瓣宽差单独跳出来，比颜色对比更抢眼。图案若输出与因子无关的常数
  （如写死 0.85+0.15×噪声），等于拒绝了材质作者的值，禁止。
- **金属度是语义不是渐变带**：底材层（锈、剥落底、氧化斑、灰缝）恒为电介质 0；
  过渡带里出现半金属像素是错的（氧化了的金属不保持金属反射率）。
- **颜色禁止绝对常量**。露出层（底漆、锈、砂浆）的颜色必须从该材质底色相对派生：
  先乘暗再去饱和（如 `lerp(base, luma(base), 0.55) × 0.72`），锈再相对红移
  （乘 (1.05, 0.60, 0.38)）。写死 `(0.16, 0.15, 0.14)` 这类数在红屋顶上会得到比
  红漆还亮的绿分量——斑点发灰发绿像动物皮斑，根源就在这里。
  （机器判据：`procedural_pattern_checks`，见 §7。）

## 2 三层对比预算

认材质靠什么，按响度排序，每层有自己的上限：

1. **底色结构（最响）**：砌块/板缝/瓦行/叶簇这类 5–50cm 的色块与明度档。
2. **粗糙度（第二，只准平滑低频）**：缝比块面哑、完整漆面比剥落处光滑；幅度由 §1 封顶。
3. **法线（最弱）**：只给缝、槽、块界、斑界这类大结构的高度台阶；细颗粒不进法线。

低于 2cm 的内容只许 ≤±5% 的底色弱调制，不进法线、不进粗糙度。无贴图 = 没有 mipmap，
抗锯齿只能靠幅度随像素足迹衰减：最细一档噪声用 `footprintFade(uv, 特征周期)` 淡出，
高度梯度用同口径衰减（下限 0.25，远景只剩几何法线，结构改由底色缝带认）。

## 3 反面教材（村庄漆面三连错，改前实测）

- **周期性点阵**：`voronoi(uv*7).x` 是到最近特征点的距离，阈值切一刀 = 每个胞
  正中央必然一个同尺寸圆斑。Voronoi 返回的胞 hash 不读 = 无疏密、全覆盖（约 30%）。
  正解：hash 门控「这胞有没有斑」（<0.80 无斑）、半径再由 hash 派生、乘一层低频
  fbm 聚集掩膜（斑成片出现在受潮带）；定量目标全斑覆盖率 ≈2%、上限 5%。
- **万能图案**：屋顶、窗、灰泥墙、道具靠同色被塞进同一个剥落漆图案。图案选的是
  **材质语义**不是颜色：屋顶是瓦就给瓦行图案，漆面只管真漆面。哪个面归哪个材质
  归 DCC，引擎不重排。
- **拿眼睛验收**：前两轮都以「裁剪看起来有结构」交差，实际全景距离下斑阵列分毫未动。
  验收必须走 §5 的定量口径，目视只能作最后一眼。
- **砌墙图案铺给有机岩石 = 语义错配**：巨石/散石这类有机曲面用 `proc_stone`（砌块 + 灰缝）
  时，图案确实在跑，但半身一块砖 ⟹ 观感是低模纸球，问题在图案语义而不是图案质量；岩石要
  自己的有机图案（`proc_rock`）。G-buffer 直读能分辨「图案在跑但语义错」与「图案没跑」：
  前者有结构但结构是行/列，后者整面常数。

## 4 法线：平是常态，弱是尺度

图案法线是当场由高度场梯度算的，不是贴图文件。面内高度恒定 ⟹ 法线整面常数，
这是对的；看不出起伏的真正原因是**过渡宽度远低于像素足迹**：村庄全景约 5cm/像素，
3mm 的倒角是 0.06 像素，必然亚像素闪。处理办法（已落地口径）：

- 缝边倒角过渡放宽到 8–10mm、台阶高 3–5mm，法线强度 ×1.5。这是风格化放大
  （大于真实几何斜率），注释里必须写明，否则下一个人会「修回真实值」把它改平。
- 远景按 §2 的足迹衰减把梯度收到下限，防闪。
- **打包路的切线零填充曾静默丢弃全部图案法线**：`tools/meshlet_pack/glb_source.cpp`
  对缺 TANGENT 的 glb 只写 w=+1、xyz 全零，`applyNormalMapTBN`（normalmap.slang）遇零切线
  回落几何法线 ⟹ 高度场梯度全丢、整面常数。现在打包器与 loader 都按 UV 累加生成切线
  （Lengyel），Frisvad 只在 UV 退化时兜底；带法线贴图却缺 TANGENT 直接报错。
- 验收不看彩色图看 **G-buffer 法线通道**（`--gbuf 1`）：近景（像素足迹 ~1–2mm）
  裁剪里缝行带必须可辨；全景统计法线与高斯模糊版差 >8/255 的场景像素占比，
  改前改后同口径同机位对比。注意极窄 fov（如 3°）下 gbuf 覆盖与彩色图对不上，
  近景法线证据改用小资产预览的近景机位。

## 5 注册同步清单（加一个图案要改的四处 + 两处资产侧）

1. `kdx/CMakeLists.txt`：`kdx_shader_specialize(... XxxPattern proc_xxx.frag ...)` 一行。
2. `kdx/../configs/material_wiring.lua`：specs 加一格、routes 加一行（预设配置目录里的
   `material_wiring.lua` 是独立副本，同步加，否则该目录下风格静默回落——预览配置在
   goldensun 仓时只许改副本不许改源，分工见 Knodax 仓 configs 的消费说明）。
3. `tests/test_material_class.cppm`：登记在 `classFromStyle` 里的预期类别；植物三件套
   （leaf/grass/waterweed）必须归 Vegetation，其邻项要断言保持 Pbr。
4. `tests/test_material_wiring.cppm` 负责转发：schema 正反向、spec 存在性、重名拒绝
   都有现成红线，不另造轮子。
5. 资产侧（goldensun 仓）：建造脚本的部件材质表登记 style 键；改风格键只需文本替换
   export 的 sidecar（几何未变不重跑 Blender），再装回预览目录，校验脚本同步。

## 6 验收协议（缺一不可，回执贴数字）

1. **离线覆盖率**：复刻图案数学（移植同一份 hash/噪声函数）在米制网格上采样，报斑
   面积占比、锈占比、以及两个代表性粗糙度因子下输出的均值/极值。复刻只作一次性
   验收依据，不做长久判据（两份公式拷贝会漂移）。
2. **G-buffer 通道统计**：同机位同口径比改前改后——metalRough 通道的均值/标准差
   （均值应落在材质因子混合区间内，如全村 0.15 水面到 0.90 灰泥之间）、法线偏差
   占比。取景不同的旧图不能当基准，口径不一致就明说只报改后。
3. **三距离裁剪，自己读图**：近景（结构可辨）、中景（材料可认）、全景（高频项必须
   消失，只剩色块与行带）。只交一张近景图的验收视为未验收。
4. **回归**：`just build`、`just test` 相关组（material wiring / material class /
   scene）、`just checks` 零新增告警；出厂场景截图 PASS（已知其运行间哈希不稳定，
   只看 PASS/报错口径，不拿逐位相同当门）。

## 7 门禁现状（别误信「已有护栏」）

- **已拒绝得了的**：注册不全（四处登记少一处，wiring 测试红）、底色/粗糙度越界到
  clamp 之外（入口兜底截住，但属于削平式补救）、材质类别误分类（单测钉住）、
  **图案拒绝材质因子 / 底色写绝对颜色**（`tools/checks/rules_text.py::procedural_pattern_checks`，
  `just checks` 每次跑；判据全文 → `docs/风格检查规则.md` §21）：
  - 每个 `struct XxxPattern : IPattern` 的 `eval` **函数体**必须引用 baseColor、roughness、
    metallic（只数体内，不数形参声明行）。语义豁免只认 `config.PROCEDURAL_PATTERN_FACTOR_EXEMPT`
    的具名条目（图案名 + 理由），当前为空表 = 12 个图案全部用满。
  - `float3(...)` 的数值三元组三分量全落在 [0.03, 0.98] = 绝对颜色，报错。合法相对乘子
    至少一分量 ≥1，纯几何常数 (0,0,1) 被下限排除；`dot(...)` 实参里的亮度权重按外层
    调用名结构排除（不按行、不按名单）。
- **还没人拒绝得了的**：§1 的乘子峰值与粗糙度保均值、§3 的覆盖率上限（斑的疏密与
  覆盖率只在离线复刻里量过）——目前只活在本 skill 与代码注释里。剩下的候选补法是
  在村庄固定机位上给 G-buffer 统计定阈值做回归门。不开这条之前，「图案改了但还是麻子」
  还会重演。
- **资产合法性两层（切线基）**：判据 = 用户拍板三档，两处实现各自独立（tools 不链引擎）：
  - 打包路：`tools/meshlet_pack/tangents.cpp`（判据与 UV 累加生成）+
    `tools/meshlet_pack/glb_source.cpp`（读 tinygltf 材质 normalTexture + 同目录
    `<glb 基名>.kdx.lua` 的 style）。有 normalTexture 缺 TANGENT = **打包失败**（点名
    glb/prim/材质）；proc_* 风格缺 TANGENT = **warning**（明写「程序化法线需要切线基，
    已按 UV 生成」）；其余 = 普通 warning。`--stats` 打「切线来源」行。
  - 加载路：`kdx/base/assets/gltf_loader_impl.cppm`（判据接线）+
    `kdx/base/assets/gltf_tangent.cppm`（`resolveVertexTangents`：烘焙逐位原样 / UV 累加 /
    退化才 Frisvad）。有 normalTexture 缺 TANGENT = **加载失败**；其余缺 TANGENT =
    warn + UV 生成。判据 = `tests/test_frisvad_tangent.cppm`（UV 主向对齐 / 退化回落 /
    烘焙逐位不变三条）。
  - 资产侧清单：`goldensun_assets/*/validate_*.py` 的 warning 清单（不 fail）逐个列出
    proc_* 材质缺 TANGENT 的资产；goldensun 仓的 pack_meshlets.py 成功时透传打包器的 warning 行。
