# ReSTIR GI 标准实现接入（对账 / 验收）

> 状态：**现行**（2026-11-09 起）。目标不是“把画面调好”，而是**先按规格把标准 resampling
> 设计完整接上**，再用规格 §8 记录的设计自带缺陷当验收基线。
> 规格 = `docs/restir_spec.md`（§3 GI 算法 / §5.2 默认值 / §6.1 pass 顺序），是这次对账的
> 唯一来源；关键章节见 §0。
> 本文件是这次对账的**任务台账**：偏差表、标准清单、读数、下一步都在这里；代码细节仍以
> `.cppm` / `.slang` 文件头为准，不在这里复述。

## 0.5 接续点（2026-11-12；新会话 / 上下文压缩后先读）

> 这一节只回答“现在在哪、下一步做什么、哪些结论别再重推”。逐格读数 → §3/§6；偏差 → §2；
> 规格章节 → §0。代码细节仍以 `.cppm` / `.slang` 文件头为准。

### 当前基线
- `master` HEAD = `c950cb8`（2026-11-12：DI Stage 4c-3b = pairwise MIS + visibility
  shortcut（均非默认档）；本文件随后提交）。工作树干净。进场仍先
  `git status` / `git log --oneline -3`，不要预设下一轮也干净。
- 本轮相关提交（按时间）：
  - ReSTIR 标准件：`40440dc`（B′ 裸 L）→ … → `e76b28e`（标准 BRDF target/final + final MIS）。
  - 真 NRD vendor / 接线：`2e8725f` / `bb2c341` / `7063db3` / `9bd046d` / `8b07f37` /
    `2fcc483`（NRD 形状台账）。
  - 2026-11-11 收尾：`fcfa716`（速度场同帧性 / 自旋门控 / NRD 历史 reset）、
    `0567299`（NRD CommonSettings 矩阵语义）、`4dc2947`（测试构建 clang 崩溃重试）、
    `b91c5b5`（specular 分离 + demodulation + 归一化 hitDist）。
  - 2026-11-12：`7721b01`（spatial 标准材质相似，第 12 条）、
    `3233c55`（temporal 材质相似 + 上一帧材质历史，第 13 条）、
    `97799cc`（候选集方差搬到出射域，第 14 条）。
  - 2026-11-12 远端主线合并：`dad954c`（`origin/master` 的 lua_cpp 判据表试点 4 个提交 +
    `third_party/lua_cpp` `2c70757`→`3275f2b`；合并后 `just gates` 五绿）。
  - 2026-11-12 DI 子系统（独立台账 → `docs/restir_di_plan.md`）：`078de5a` Stage 1 灯采样契约、
    `c479d8e` Stage 2 独立灯 buffer 16 槽、`eb53714` Stage 3a initial sampling、
    `6166c81` Stage 3b reservoir + final shading、`876e9f4` Stage 4a temporal reuse、
    `505a8ca` Stage 4b spatial + final visibility。
  - 细节与逐项偏差 → `docs/nrd_shape_plan.md` §0.5 / §2.6（NRD）、
    `docs/restir_di_plan.md` §4（DI）；本文件只保留 ReSTIR 主线与路由。
- 配置层已从 sol2 迁到姊妹项目的 `lua_cpp`（merge `5dd3d9a`，子模块 `third_party/lua_cpp`）；
  新克隆后先 `git submodule update --init --recursive`。
- 验证基线（2026-11-12 DI Stage 4c-3b 之后重测）：`just test` **1242/1242、519418 断言**；
  `just test-gpu` **76/76、36467 断言**；`just gates` 五绿；`just checks --strict` 与
  `just doc-check` 各 0 警告。`just rtgi-gate-on` 仍是门关逐位锚；DI 全链由默认 false 的
  `rtgi.di` 门控，门关不落图、不分配，不改出厂 `rtgi.restir_spatial=false` 路径
  （原文还列了 vendor 外部尾门，该门 2026-11-20 已删）。
- ✅ clang 编译崩溃（llvm/llvm-project#170099）已修：2026-11-12 安装 binhost 的
  `clang-22.1.8` **build 3**（`BUILD_ID=3`，user patch）后，旧 20/20 必崩的最小复现变为
  **20/20 通过**；全量测试 TU 强制重编两轮均 **0 重试 / 0 崩溃**（其中一轮
  `RGL_CLANG_RETRY_MAX=0`，重试关闭）；`test_taa_cross_frame` / `test_render_list_light`
  各直编 12 次 **0 崩**；`just test` 1225/1225、`just test-gpu` 72/72。
  `tools/clang_crash_retry.sh` **保留给未打补丁的机器**，本机 build 3 上已空转；
  **不要再用 `-j1` 或降优化去绕**。逐项读数 → `docs/还债实测数据.md` §6；
  机制与旧 build 2 的复现 → `docs/技术概念.md` §测试构建的编译器崩溃重试。

### 已完成（本轮标准件）
1. **B′ 裸 L**（`40440dc`）：`reservoir.radiance = L`；target 在接收面现算；resolve 乘 p̂ 回
   入射 L；删 `qNew/qOld` / `f_new` / `kMinBiasPdf`。
2. **真密度**（`91a6a06`）：`p = cos/π`，Jacobian 与 p 同测度；退化 J 返回 0（由 ±1/10 丢弃）；
   π 唯一出处 = `rtgi_units::cosToSolidAnglePdf`。
3. **spatial 代数判定**：RGL 与规格 §3.3 的代数同构（23,526 例随机几何，
   最大相对差 6.6e-16）；30× 不是漏因子，是 `J·p_B/p_A` 在掠射处的无界方差。
4. **~~boiling filter~~（`de090e2`，2026-11-13 已删除）**：当时默认开 / `strength = 0.2` / 41×，
   组内非零权重平均；41× 对 spatial 无效果（30.3028→30.3143 p99），`strength=1` 对照证明路径
   有效（p99→~60）⟹ 本场景 spatial 噪声不是沸腾型。**该机制是参考实现特有、公开论文没有的**，
   已整条删除（规格 §9 第 30 行）；下面是**删除前**的读数。
5. **spatial 历史提交**（`3128e03`，2026-11-09）：`restirCommits(spatial)` 在 spatial 门开时
   把四条 `restir_commit*` 的源从 temporal 四张换成 spatial 四张（标准 `TemporalAndSpatial`
   的 buffer 乒乓），下一帧 temporal 读上一帧最终的 spatial 输出。**已接，但默认仍关**
   （`restir_spatial=false`）：读数还差一个量级，不转正。
6. **spatial 标准邻居图案**（2026-11-11）：2 样本 / 半径 32 / 8192 项低差异圆盘表
   （当时那版是整数量化口径，有效半径 `125/127`；2026-11-13 净室复查已换表，见规格 §2.7）、越界反射夹回（§2.7 / §3.3）、表走 binding 13 的 host-visible buffer
   （64 KiB，门关零分配）。用户机位 64 帧：标准 2/32 p99 **24.3210** / W8 **2.7486** /
   mean 127.710；仍比 `spatial=false`（2.1145 / 0.7267）差一个量级 ⟹ **图案对齐没有修好
   spatial**，下一步不是继续调半径/样本数。⚠ 旧 `8/1` 不能复现旧 3×3 档：新表是归一化
   坐标，乘 1 再向零截断 ⟹ 8192 项全变 (0,0)，读数 2.1156 与 `spatial=false` 同档；
   要跑旧整数表只能把表接回来（另一刀）。
7. **表面匹配标准口径**（2026-11-11）：spatial 阈值 `0.9 / 0.02` → 标准 `0.6 / 0.1`；temporal/
   spatial 的深度项从“世界距离相对误差代理”改成标准 **线性视深**（`clip.w` = `sceneViewDepth`，
   temporal 的期望上一帧深度用 `prevViewProj * P` 的 `.w`，等价于标准的 `current + motion.z`）。
   ⚠ **读数变差**：标准 spatial 2/32 p99 **48.9544** / W8 **3.8825** / mean 125.974，
   改前（旧阈值 + 世界距离）24.3210 / 2.7486 / 127.710。隔离臂（旧阈值 0.9/0.02 + 新深度判据）
   = 40.5361 / 3.6336 ⟹ 主要是标准深度判据更松，阈值再叠加一点。**不调回旧档凑绿**；
   下一步是补材质相似（规格 §2.8 的 roughness + specularF0 判据）把坏邻居拒掉
   ——已由第 12 条落地（2026-11-12），p99 42.7752 / W8 4.1201。

8. **标准 BRDF target + 出射 radiance final**（2026-11-11）：target 从 `lum(L)·cos/π` 换成
   `lum(BRDF·L·cos)`，final 从 `shade·p̂`（入射 L）换成 `BRDF·(radiance·weightSum)·visibility`
   （**出射** radiance），四份 pass（init/temporal/spatial/resolve）的 target 全部吃 G-buffer 的
   albedo + metallic/roughness。要点与坑：
   - **一条 BRDF 两侧共用**：`restirGiBrdfTimesNoL`（漫反射 Lambert + GGX，Smith-Schlick 与
     `pbr.slang::shadeLight` 同式，含 `1e-7·a2` / `1e-4` 两处 epsilon）被 `restirGiBrdfReflectedRadiance`
     调一次，而 target 与 final 都调后者 ⟹ "选择用的 BRDF"与"着色用的 BRDF"结构上写不出分叉。
     机器判据 = 源树对账数 `restirGiBrdfReflectedRadiance(` 恰好出现 **3** 次（定义 + target + final）。
   - **不 import `pbr.slang`**：它带 scene/lights 绑定，import 进来就是给 resolve 多加一堆
     没映射的描述符。注释写明"与 `pbr.slang::shadeLight` 同式，等 pbr 拆出无绑定的着色核再合并"。
   - **π 没有新增字面量**：BRDF 的 π 走 `rtgi_units::brdfPi()`（新增，返回同一个 `kPi`），
     密度的 π 走 `cosToSolidAnglePdf`。源树判据 = `restir_gi.slang` 里 `brdfPi(` 恰好 2 次
     （GGX 的 D、Lambert 的漫反射），且五份 restir shader 的 `3.14159` 仍为 0。
   - **`NdotL <= 0` 必须早退返回 0**：`H = normalize(V + L)` 在 `L = -V` 时是 `normalize(0)` = NaN，
     而 NaN 进 `luminance` ⟹ target 变 NaN ⟹ `Combine` 的选中判据恒假 ⟹ 症状是"某些邻居/历史
     从不被复用"，不崩不 VVL 响。粗糙度下限 `0.03`（规格 §5.2 的 `kMinRoughness` 同值）**钳在构造点**
     `restirGiMakeMaterial`，不散进 GGX。
   - **消费者门位 = 图事实**：`RtgiParamsBlock` 加第九条 vec4 `finalParams`（区宽 128→**144B**，
     `kSceneDataBytes` 790144→**790160**）。`x = rtgiTraceDecorated && rtgi.restir`，
     `light.frag` / `transparent.frag` 的 GI 分支按它选 `rtgiRealtimeRadiance`（直接加）或
     旧的 `rtgiDiffuse`（乘 π 与 albedo/π）。🔴 两代口径**双乘 albedo** 的失效形态是"GI 暗一个
     albedo 倍、画面照动、不报错"，所以这一位不许是配置意图（配置说要用 restir 而图里没跑 = 静默变暗）。
   - **代价：p 不再相消**（旧结论被推翻，见上「别再重推」）。旧 B′ 的 target 含一个 p，
     `risWeight = t/p = lum(L)`，任意全局常数完全相消；现在 target 不含 p ⟹ 密度整体乘 s
     让输出按 `1/s` 缩放。⟹ 换来一条**新的正向判据**（`test_restir_gi` 的
     「采样密度的全局常数**不再**相消」，实测最大相对差 3.8e-7），同时把旧那条
     「完全相消」用例反过来写。旧用例不是白写的：它当时是"改 π 口径不动 no-spatial 读数"的
     机器形式，只是那个性质随口径一起没了。
   - **CPU 镜像走「灰 Lambert」特化**（`b = albedo·cos/π`，无 GGX、visibility = 1）：
     `albedo = 1` 那一档与旧 B′ 的闭式**逐位相同** ⟹ 既有的 (★) / temporal 闭式 / spatial
     合成锚全部原样保留（只把 `p̂` 换成 `b̂`）；GGX 本体不在 CPU 再实现一遍（那会是第三个
     容易自己错自己的副本），它的判据在设备侧 op17。
   - **没做**：二阶矩换域（`var` 仍在入射 L 域，见 §2 那行）；接收面材质的历史那份
     （见 §2 那行）。final MIS 已在第 9 条接上。
   - 读数 → §6「本刀读数的归因状态」。**结论：画质变差，根因已定位**——spatial 臂 p99 略降
     （48.95→48.35）而 W8 升 23%（3.88→4.77），**nospatial 臂 p99 差 5.7 倍**（2.11→12.09）。
     根因不是 target 接线、也不是纯 specular：**彩色材质进入 final 出射 radiance 后，legacy
     à-trous/upsample 的权重与 L 域方差不再匹配**（尾域错配）。隔离读数：
     - 只去掉 GGX specular → p99 11.08（**只降 8%**）⟹ specular 不是主因；
     - 只把 **target** 的 albedo 去饱和、final 保留彩色 → p99 12.10 ⟹ target 单侧不是主因；
     - **彩色 albedo + 无 spec + metallic=0** → p99 **10.88**；
     - **灰 albedo + 无 spec + metallic=0** → p99 **2.21** ⟹ 同一估计量在纯灰漫反射下回到旧档，
       证明"线接对了"；彩色材质进入 final 后才把方差放大。
     ⟹ 这是**去噪尾的域错配**，不是 target/final 的估计量错。final MIS 不是它的解药
       （MIS 仍会把彩色 radiance 喂给同一条尾）；真正修法是让尾按出射 radiance 重定权重/方差，
       或换 NRD。
9. **final MIS**（2026-11-11）：按规格 §3.4 的三次方启发式混合接了 final reservoir
   与 initial sample 的混合。**initial sample 来源是已知偏离**：标准从
   `u_SecondaryGBuffer`/DI 读单条初始样本；本仓没有 DI/secondary G-buffer，最近的可用来源 =
   `restir_init` 本帧写的初始 reservoir（K 个余弦候选 RIS 后的那一份）。图侧给 resolve 加了
   init 四张输入（binding 11..14），节点体同名映射；`kMISRoughness = 0.3` 与
   `1 − w(final)` / `w(initial)` 的三次方混合权重形状按 §3.4。
   **读数**：nospatial p99 **12.2458** / W8 **2.1737** / mean 126.315（MIS 前 12.0895 / 2.2126）；
   p99 略升 1.3%、W8 略降 1.8% ⟹ **MIS 没有修掉这个 5.7×**，与"尾域/上游方差"的判断一致。
   文档与判据 → §2「final shading」、§6。

10. **真 NRD 接线第一版**（2026-11-11，`9bd046d` + `fcfa716` + `0567299` + `b91c5b5`）：
   门 ~~`rtgi.nrd_external`~~（当时的键，vendor 路径 **2026-11-20 已删除**，以下整段为历史记录）
   曾把去噪尾换成
   `pack → adapter → external → external_unpack → upsample`；NRD 后端 `REBLUR_DIFFUSE_SPECULAR`，
   两路 demodulated 信号 + `REBLUR_FrontEnd_GetNormHitDist` 归一化 hitDist + `AREA_3X3`；
   unpack 用逐像素 albedo/F0 乘回。自研尾在 `splitSpecular=0` 时逐像素不变。
   静态 64 帧（doorframe 用户机位）：p99 **0.4737**、低频 max **0.5507**、p99.9 **3.1494**、
   相邻帧 **0.0130**、mean **124.29**（自研 1.5509 / 1.0119 / 4.8437 / 0.0610 / 125.750）。
   🔴 **不是最终接入**：半分辨率 NRD 输出用全分辨率 albedo remod，窗框/材质边缘有暗斑
   （p99.9 3.15）；confidence 仍未接；默认路径仍是自研 à-trous 尾。逐项 → `docs/nrd_shape_plan.md`
   §0.5 / §2.6。**别把 0.4737 当成“NRD 已调好”**。

11. **门洞 dolly 全屏亮度量具**（2026-11-11，`tools/imgqa/rtgi_dolly*`）：`just imgqa rtgi-dolly`
    = doorframe 机位 + 沿视线 RPC 推拉（position/target 同步、朝向不变），每行一次
    `POST /camera` + 一次绝对帧锚 `/shotburst`，出全屏逐帧 `meanLuma` / 相邻 `|Δluma|` /
    同档静态参考差 Δ(a) / 往返差 Δ(b)；A/A 自检 = 同一份配置跑两次进程，G7 判同源。
    **只出数，无画质阈值**。默认 step 0.002 m（≈6.4 px@720p）、8 跳往返、stride 32、
    dwell 8、warm 256、ref-warm 48、采集面 = 交付后缓冲。
    **首跑读数（2026-11-11，doorframe，A/A 两臂守卫全绿，取臂 A）**：
    - 自研尾：全屏相邻 `|Δluma|` mean **19.35** / p99 **20.99** LSB；Δ(a) absMean **0.7347**；
      lag/signal p50 **0.0811**；Δ(b) absMean **0.3387** / max **0.8602**。
    - `--nrd` 尾（`RGL_NRD=ON`）：mean **14.12** / p99 **15.57**；Δ(a) absMean **0.5685**；
      lag/signal p50 **0.0645**；Δ(b) absMean **0.4952** / max **0.8975**。
    🔴 这些是**量具读数**，不是画质结论：dolly 本身让透视亮度真实变化，Δ(a)/Δ(b) 只拆其中
    一部分。G6（历史在场性）在 doorframe 上实测**判不了**（`--probe -1` 与 `-40` 的大跳首帧
    spN 与同位姿沉降差 <0.07），所以本批**不能**声称「历史一定活着」；硬守卫是 G1（只平移）/
    G3（锚点逐行兑现）/G7（A/A 同源）。复现与口径 → `tools/imgqa/cli_table_rtgi.cpp` 的长帮助
    + `tools/imgqa/rtgi_dolly.cpp` 头注。

12. **spatial 标准材质相似**（2026-11-12，`7721b01`）：`restir_gi.slang` 新增
    `restirGiSpecularF0`（`lerp(0.04, albedo, metallic)` 的**唯一**换算点）与
    `restirGiSameSurfaceKey`（roughness 相对差 0.5 + specularF0 亮度绝对差 0.25 +
    diffuseAlbedo 亮度绝对差 0.25，与规格 §2.8 的阈值同值）。spatial 邻居判据从
    albedo 逐通道 0.1 近似换成完整 `RestirGiMaterial`；删除 `kAlbedoThreshold` 与
    `SpatialSurface::albedo` 第二份数据。GPU op18 把三条子判据分别交回，并钉住
    “标准比亮度、不比逐通道”（`{1,0,0}` vs `{0,0,1}` 收）。
    **读数**（用户机位 64 帧、绝对帧锚 128、1566×1080）：spatial p99 **42.7752** /
    W8 **4.1201** / mean **123.368**（改前 48.3455 / 4.7680 / 123.494；p99 −11.5%、
    W8 −13.6%）；nospatial 对照 **12.2458 / 2.1737 / 126.315** 与基线同档 ⟹ 本刀只在
    spatial 里生效。**仍差 nospatial 3.5×**：材质相似拒掉了一部分跨材质邻居，但没修掉
    spatial 的测度比方差；下一刀不是调阈值/半径。

13. **temporal 材质相似 + 上一帧材质历史**（2026-11-12，`3233c55`）：primary 接收面从两张图扩到
    三张，第三张 = `(albedo.rgb, packedMetalRough)`，metallic/roughness 各 12 bit
    （`(m<<12)|r`；12+12=24 位，float32 精确；16+16 会丢低位），无效写 `-1` 哨兵。
    有效性 = 三张图一起判（`p.w > 0 && n.w > 0.5 && m.w >= 0`），commit 从 6 条变 7 条。
    temporal 在 normal/depth 之后先把两侧材质各折成一枚表面键再比
    （`restirGiSameSurfaceKey(restirGiSurfaceKeyOf(cur.material), restirGiSurfaceKeyOf(s.material))`），
    **fallback 也过**；bias correction 的 `temporalP` 改吃 `hist.material` 与
    `normalize(eyePos - hist.pos)`，补掉“没有上一帧材质 G-buffer”的已知偏离。
    GPU op19 钉 12+12 往返 / 哨兵 / 金属度 / 粗糙度边界；`just test` 1225/1225（517635 断言）、
    `just test-gpu` 74/74（32065 断言）、`just gates` 五绿。
    **读数**（同机位 64 帧）：nospatial p99 **12.24595** / W8 **2.17289** / mean **126.31505**；
    spatial p99 **42.76647** / W8 **4.12006** / mean **123.36673** —— 与第 12 条同档
    （p99 ≤0.02%）。dolly（`just imgqa rtgi-dolly`，七道仪器守卫全绿）：全屏相邻
    mean **19.3498** / p99 **20.9929** LSB、Δ(a) absMean **0.7360**、lag/signal p50
    **0.0811**、Δ(b) absMean **0.3387** / max **0.8602**，与 2026-11-11 首跑同档。
    ⟹ **本刀在静止/平移机位上没有可归因变化**：历史材质≈当前材质，材质判据几乎不拒样本；
    这是“静态机位对材质相似不敏感”的预期，不是“功能没接上”——机器判据是 op18/op19、
    图契约（第三张历史 + 第七条 commit）与源树契约。要观察它，需要材质编辑 / 材质边界
    运动 / 逐物体动画；当前场景没有这些激励。

14. **候选集方差搬到出射域**（2026-11-12，`97799cc`）：`restir_init` 的方差累加从裸 `L` 改成
    `outgoingSample = BRDF·L`（方向走 `restirGiSampleDir`，与 target 同一口径；仍不折 pdf），
    `restir_resolve` 写 `g_out2 = O² + var·weightSum²`（方差是二次量，补 `weightSum` 刻度）；
    `visibility` 刻意不进刻度（不可见像素 `O=0` 但保留 `var>0` 的不确定性）。源树契约钉
    正向（outgoingSample / BRDF·L / weightSum²）与反向（裸 L / `L*pdf` / 旧 `O*O+var`）。
    **读数**（同机位 64 帧）：nospatial p99 **6.4032** / W8 **1.7774** / mean **125.2183**；
    spatial p99 **26.4572** / W8 **3.2227** / mean **121.6294**（改前 12.2460 / 2.1729 / 126.315、
    42.7665 / 4.1201 / 123.367）。**隔离臂**（`varScale=1`，只搬 BRDF 不补 `weightSum²`）：
    nospatial **7.6492 / 1.6093 / 125.352**、spatial **49.2185 / 3.6420 / 122.112** ⟹
    乘 `weightSum²` 是为了 spatial 臂（p99 −46%、W8 −11.5%），代价是 nospatial W8 +0.17、
    两臂更暗（−0.13 / −0.48 LSB）；取舍写在 `restir_resolve.comp.slang` 头注。
    **仍不是尾域的解药**：nospatial 6.40 仍比门关 2.11 高 ~3×，legacy 尾的**权重域**仍按
    入射 L 调；这一步只把方差放回同域。

### DI 子系统（独立台账 → `docs/restir_di_plan.md`）

- **已落（2026-11-12）**：Stage 1 灯采样契约（`078de5a`）、Stage 2 独立 DI 灯 buffer
  16 槽（`c479d8e`，前向 `kMaxLights=8` 未动）、Stage 3a initial sampling + `rtgi_di_out`
  （`eb53714`）、Stage 3b reservoir + final shading（`6166c81`）、Stage 4a temporal reuse +
  finalized reservoir（`876e9f4`）、Stage 4b spatial reuse（1 邻居 / 半径 32 / 材质相似）+
  final visibility 一根（`505a8ca`）。
- **Stage 4c-1（已落地 2026-11-12）**：temporal **9 邻域** + `historyLimit` M 钳制 +
  **basic bias correction** + surface history 改 `(prevWorldPos, valid)` /
  `(normal, viewDepth)`。细节与读数 → `docs/restir_di_plan.md` 的 Stage 4c-1 节。
- **Stage 4c-2（已落地 2026-11-12；其中 visibility 打包 / final visibility reuse 已于 2026-11-13 删除）**：
  reservoir 改成两张 `rgba32_uint`（当时的通道布局逐位对齐外部实现；**2026-11-13 已换成自研编码**，
  见本节末条）+ **final visibility reuse**（age ∈ (0,4]、`\|spatialDistance\| < 16`；未命中追一根并
  写回；**2026-11-13 已删除**，见本节"可见性复用删除"条）+ final 写回 `rtgi_di_shade_res0/1`
  （commit 源 → shade）+ spatial 邻居筛选（**2026-11-13 起只剩表面/材质/有效性**：当时的
  boost 8 / targetHistoryLength 0 / discountNaiveSamples 1 三条启发式已删除，见下条）+ 灯集合
  **身份** hash（count/color/range/type，不含位置/方向；变 ⟹ 丢一帧历史）。细节 →
  `docs/restir_di_plan.md` 的 Stage 4c-2 节。
- **Stage 4c-3a（已落地 2026-11-12）**：标准默认档的三件 —— temporal permutation sampling
  （`jenkinsHash(frameIndex)`，仅 `i==0`；**2026-11-13 已删除**，见下条）、temporal boiling
  filter（0.2 ⟹ 41×，组内 barrier 重构；**2026-11-13 已删除**，见下方"删沸腾"那条与
  `docs/restir_di_plan.md`）、spatial Basic bias correction（两轮 `pi/piSum`）。
  细节 → `docs/restir_di_plan.md` 的 Stage 4c-3a 节。
- **Stage 4c-3b（已落地 2026-11-12；其中 visibility shortcut 已于 2026-11-13 删除）**：两件**非默认档**
  —— spatial pairwise MIS（`rtgi.di_pairwise`，默认 false = Basic）与 `enableVisibilityShortcut`
  （`rtgi.di_visibility_shortcut`，默认 false；**键与消费面 2026-11-13 已删除**）；pairwise 关闭时
  与 4c-3a 逐位相同。**ray-traced bias correction 仍 blocked by previous TLAS**（不写"已对齐"）。
  细节 → `docs/restir_di_plan.md` 的 Stage 4c-3b 节。
- **temporal 换回论文口径（2026-11-13）**：DI 时域复用从"参考实现特有的 9 邻域抖动搜索 +
  `i==0` 的 permutation sampling"换成**单像素重投影**（`prevPos` 是唯一候选，表面匹配不过就
  原样写 cur）。`jenkinsHash` / `diApplyPermutationSampling` 删除，push 里
  `enablePermutationSampling` 字段当时为布局稳定保留、2026-11-14 已删（无消费者）。判决 = **scope cut**（论文口径本来就只做
  单像素；何时接回 = 需要更强的解遮挡处理时），登记 → 规格 §9 第 29 行；细节 →
  `docs/restir_di_plan.md` Stage 4c-3c。四张门锚逐位不变（DI 产物无消费者）。
- **编码换轨（2026-11-13）**：DI reservoir 的两张图换成**本仓自己的通道布局**（规格 §2.4）——
  第一张 = 样本身份与权重 `(asuint(weightSum), asuint(targetPdf), lightIndex, uvPacked)`，
  第二张 = `(uint32(M), uint32(age), 0, 0)`；**没有有效位**，有效性解码后现算；函数
  `diReservoirEncode`/`diReservoirDecode`（"包 0/包 1" 那套命名删除）。四张门锚
  （交付档 / restir / restir_spatial / di）逐位不变（DI 产物无消费者）。
- **可见性复用删除（2026-11-13）**：reservoir 不再存可见性三通道/屏幕距离/可见性年龄
  （字段回到六个），`diReservoirStoreVisibility` / `diReservoirReuseVisibility` 与两个 8-bit
  量化函数删除；spatial 不再累加 `spatialDistance`；final **每帧无条件追恰好一根**（无复用窗口、
  无 `enableVisibilityShortcut`）；`age` 改为**样本年龄**（initial 0、temporal +1，本仓自定上限
  `kMaxSampleAge = 32`）。判决 = **scope cut**（论文没有复用），登记 → 规格 §9 第 31 行；
  细节 → `docs/restir_di_plan.md` Stage 4c-2 的历史注记。四张门锚逐位不变（DI 产物无消费者）。
- **之后**：Stage 5 = 把 DI 对次级面的着色接 GI 初始样本（替换/补充 K=4 余弦候选）。
- **全链都在渲染图内**：DI 的 pass/附件/commit 全部由 `rtgi.di` 门控的图声明产生，没有
  离线/测试专用路径；门关 = 15 张附件 + 4 条 pass + 4 条 commit 都不在。

### 进行中 / 下一步
- **没有进行中的 dolly 量具**：已落（第 11 条），命令与读数都在上面；下一步回到第 10 条之后
  的标准件清单。
- **没有进行中的 ReSTIR GI 标准件**：BRDF target/final、final MIS、材质相似（spatial +
  temporal）、二阶矩换域都已落（第 8/9/12/13/14 条）。**DI 子系统**在独立台账
  `docs/restir_di_plan.md` 推进：Stage 1-4c-2 已落；自研 GI 链上剩下的
  **previous TLAS** 是架构约束。下一刀按 `docs/restir_di_plan.md` 的 Stage 5 走，
  不要回到 NRD confidence 调参。
- 🔴 **尾域债仍未结（权重域）**：本刀把方差搬到出射域后 nospatial 12.25→**6.40**、
  spatial 42.77→**26.46**，但 nospatial 6.40 仍比门关 2.11 高 ~3×；legacy 尾的**权重**
  仍按入射 L 调（σ_l 已同域）。修法仍是让尾按出射 radiance 重定权重，或接 NRD；
  不要把 final MIS 当成这个剩余差距的解药。当时的对照选项 vendor 真 NRD 尾实验门已于
  2026-11-20 全删，现只有自研尾一条路。读数与隔离表 → §6「本刀读数的归因状态」。
- **下一步（标准件）**：
  1. ~~标准 target：补 albedo + specular（GGX）~~ ✅ 2026-11-11（第 8 条）。
  2. ~~final MIS（标准默认开）~~ ✅ 2026-11-11（第 9 条）；initial 来源是 init reservoir，
     不是标准 DI secondary G-buffer（见 §2）。读数未改善 ⟹ 它没有盖住尾域/上游方差。
  3. 材质相似：✅ spatial（第 12 条）+ ✅ temporal（第 13 条，含上一帧材质历史与
     bias correction 的材质来源）。静态/dolly 读数无可归因变化；要观察它需要材质编辑 /
     材质边界运动 / 逐物体动画。它仍**不是** 5.7× 的根因解药（根因是尾域，灰/彩色对照
     已把材质相似排除在根因之外；跨材质历史仍是独立偏置）。
  4. ~~二阶矩换域~~ ✅ 2026-11-12（第 14 条）：init 累 `BRDF·L`、resolve 乘 `weightSum²`。
     读数 nospatial 12.25→6.40、spatial 42.77→26.46；隔离臂与代价见第 14 条。
     剩余 = 空间合并后的方差仍复用 init 的 K 候选散布，不是 spatial 输出的真实散布。
  5. **完整 ReSTIR DI / secondary surface**：独立台账 → `docs/restir_di_plan.md`。
     2026-11-12 已落 Stage 1-4c-3b（灯采样、独立 16 槽灯 buffer、initial/temporal/spatial/
     final-visibility reuse、规格位打包、spatial 三参数、灯身份 hash、spatial Basic、
     pairwise MIS 与 visibility shortcut 两个非默认档；其中 permutation 与 boiling 两个
     参考实现特有的增强均已于 2026-11-13 删除，规格 §9 第 29/30 行；**final-visibility reuse /
     规格位打包里的可见性通道 / visibility shortcut 也于 2026-11-13 删除**，规格 §9 第 31 行）；
     ray-traced 纠正仍 blocked by previous TLAS。Stage 5 才把 DI 对次级面的着色接 GI
     初始样本，替换/补充本仓的 K=4 余弦候选。
  6. previous TLAS / Raytraced bias correction：架构约束；Basic 已对齐，记债。
     ⚠ 上一帧材质 G-buffer 已在第 13 条补上（`temporalP` 不再吃当前材质）；
     previous TLAS 仍没有，Raytraced bias correction 仍不可用。
  7. **下一刀顺序**：Stage 5（DI 次级面接 GI）→ previous TLAS（架构约束，解锁 ray-traced
     bias correction）→ NRD confidence / full-res。自研 ReSTIR GI 链已到架构边界。
- **NRD 形状尾不再是暂停，但 confidence 仍要等 DI 完整**：真 NRD 第一版已接（第 10 条），
  仍是**实验门**。⚠ 2026-11-12 的 confidence v1（空间梯度）与 full-res remod 两次尝试均被
  读数否决、**未落地**（读数与裁决 → `docs/nrd_shape_plan.md` §0.5「2026-11-12 尝试」节）。
  confidence 的根因是它要吃**按灯索引跨帧比较**的梯度；DI Stage 1-4c-2 已有灯索引样本，但
  **Stage 5 还没接进 GI/confidence 的消费面**。先按 `docs/restir_di_plan.md` 把 Stage 5
  走完，再谈 confidence；不要回到空间梯度调 sensitivity，也不要调 NRD 参数。

### 别再重推的结论
- ~~B′ 保留入射 L 消费者是刻意选择；不要为了"全标准"直接把消费者换成出射 radiance（架构决定）。~~
  🔴 **2026-11-11 推翻**：消费者已换成出射 radiance，且**没有**架构障碍——真正的约束是
  "两代口径不能双乘 albedo"，而它由**图事实**（`finalParams.x` = `rtgiTraceDecorated && rtgi.restir`）
  而不是配置意图守。旧那句话的残留风险（"配置说要用 restir 但图里没跑"）已由门位消掉。
- **`p = cos/π` 与 J 必须同测度**这条**不变**；但**"target 里也乘一个 p"已作废**——
  那是旧 B′ 为了让 `risWeight` 退化成 `lum(L)` 的替身。现在 target 里乘的是 BRDF，
  p 只在 `weightSum = 1/p` 出现一次 ⟹ **p 不再相消**（改 π 口径会动输出，见 §3 第 8 条）。
- spatial 30× 不是代数 bug；不要加非标准 p-ratio clamp。标准邻居图案已对齐，读数变成
  ~24×，但**不要**为这个数继续调 radius/samples（标准默认就是 2/32）。
- 新表下 `8/1` 是**退化档**（8192 项全截成 (0,0)），不是旧 3×3 档；旧图案要复现必须
  接回整数表，不是改两个配置键。
- 沸腾过滤已删除（2026-11-13）：别再用"默认开 / 41×"的旧口径衡量它，也别按参考实现的阈值
  形状把它抄回来——要接回 firefly 抑制得先有本仓画质读数 + 一条能红的判据（规格 §9 第 30 行）。
- spatial 材质相似把 p99 从 48.35 拉到 42.78、W8 从 4.77 拉到 4.12，是**真实改善但不是解药**：
  随后第 14 条把方差搬到出射域，两臂变成 spatial **26.46** / nospatial **6.40**，仍差 ~4×。
  不要因此调 radius/samples/阈值，也不要把这条读数读成“spatial 已修好”；它只是把跨材质
  邻居拒掉了一部分。
- temporal 材质相似（第 13 条）在静止/平移机位上读数与上一刀同档，**不要**因此判“没接上”
  或去加激励调参：机器判据是 op18/op19 + 图契约（第三张历史 + 第七条 commit）+ 源树契约；
  要观察效果需要材质编辑 / 材质边界运动 / 逐物体动画。
- 二阶矩的 `weightSum²` 是**实测取舍**：不乘时 nospatial W8 更好（1.61 vs 1.78）、均值更亮
  （125.35 vs 125.22），但 spatial p99 从 26.46 退到 49.22。当前选乘（spatial 是主战场），
  代价已写在第 14 条；**不要**为了 nospatial 的 W8 把 `weightSum²` 删掉或改成 `weightSum`，
  也不要调 `kSigmaLumaK` / eps / à-trous 核来压读数——那会把方差域的结论重新搅浑。
- 标准 spatial 阈值/线性视深（0.6/0.1）已落地，但读数**变差**（24.32→48.95 p99）；
  这是标准默认更松 + 材质相似仍缺的结果，**不要**调回 0.9/0.02 凑绿，先补材质相似。
- 🔴 **别拿 §5 第 6 条（"低粗糙度 specular：ReSTIR GI 不擅长，需要 final MIS"）解释本刀的
  5.7× 变噪** —— 去掉 GGX specular 只把 nospatial p99 从 12.09 拉到 11.08（8%）。
  根因是**彩色出射 radiance × legacy 去噪尾（按入射 L 调的权重/σ_l）**：同条件灰 2.21 vs
  彩色 10.88。specular / target 单侧都不是主因；别再把它当现成答案抄过来。
- `W8` = 32×32 块均值时序 std 的 max，**不是 8 帧滑动平均**。
- `readBoolKey` / `readFloatKey` 类型不符仍静默保默认（待拍板，未改）。
- Lua 测试 runner 是实验性后续，等 `lua_cpp` FFI 深度测试。

### 复现
- 门禁：`just test`、`just test-gpu`、`just gates`。
- 用户机位：`{0.628196,0.174497,0.305885} → {0.267147,0.016088,-0.103488}`，fov 45，
  1566×1080，start_frame 128，64 帧；`restir=true`、`history=8`、`nrd_shape=false`、`sky_nee=true`。
- 读数锚（LSB，2026-11-11，**沸腾过滤删除前**测的；boiling 那一档的差别见下面 `boiling off` 旧锚）：
  nospatial p99 **2.1145** / W8 **0.7267** /
  mean **128.238**；spatial 标准 2/32 p99 **24.3210** / W8 **2.7486** / mean **127.710**；
  spatial 8/1（退化）p99 **2.1156** / W8 **0.7267**。旧整数 3×3 的台账锚 p99 **30.3028** /
  W8 **2.9220**（旧图案已不在代码里）；boiling off 的 nospatial 旧锚 p99 **2.1068** /
  W8 **0.7262**。

## 0. 规格的关键位置

| 内容 | 规格章节 |
|---|---|
| GI reservoir 代数 / Make / Combine / Finalize | §2.1（逻辑结构）、§3.1 |
| temporal resampling | §3.2 |
| spatial resampling | §3.3 |
| boiling filter（**本仓不实现**，2026-11-13 删除） | §3.5、§9 第 30 行 |
| 默认参数 / buffer 乒乓 / 历史提交 | §5.2、§6.1 |
| sample 的 pass 顺序 / final shading | §6.1、§3.4 |
| 噪声 / 偏置 / 缺陷的说明 | §8 |
| 邻居偏移表生成 | §2.7 |

## 1. 标准默认值（对账基准）

- temporal：`maxHistoryLength = 8`、`maxReservoirAge = 30`（temporal pass 里按随机数在
  `[0.5,1]×max` 间变化）、`normalThreshold = 0.6`、`depthThreshold = 0.1`（**线性视深**）、
  5 个重投影样本 + fallback、`biasCorrectionMode = Basic`、`enablePermutationSampling = false`。
- spatial：`numSamples = 2`、`samplingRadius = 32`、`normalThreshold = 0.6`、
  `depthThreshold = 0.1`、`biasCorrectionMode = Basic`、邻居从预生成圆盘表随机取。
- 历史：`TemporalAndSpatial` 档 `temporalInput = 上一帧 spatial 输出`、
  `temporalOutput = 0`、`spatialInput = 0`、`spatialOutput = 1`、`finalShading = 1`。
- boiling filter：标准默认是**开启**、`strength = 0.2`（组内非零权重平均，超过
  `10/strength − 9 = 41×` 平均的 reservoir 清空）；**本仓 2026-11-13 已整条删除**（公开论文
  没有这条机制；规格 §9 第 30 行）。这一行只说明标准那一档是什么，不是本仓现状。
- final shading：`enableFinalVisibility = true`、`enableFinalMIS = true`。
- target PDF：标准的 GI target = `luminance(BRDF·L·cos)`（§3.1）；
  reservoir 存**裸 L**。`weightSum` 在 Finalize 后是「有效目标密度的倒数」——规格里它带
  sr（因为 p 是真立体角密度），`radiance·weightSum` 本身不是 radiance，必须再乘一次 BRDF
  才是；本仓 B′ 的 `radiance` 同为裸 L，采样密度**也是真立体角密度** `p = cos/π`（2026-11-10
  第二刀，此前是无量纲 `cos`），所以 `weightSum` 同带 sr、`shade·p̂` 直接是入射 L
  （本链没有 BRDF，那一乘由消费者 `rtgi.slang` 做）。

## 2. 偏差表（我们 vs 标准）

判决口径：**架构约束** = 规格能做但本仓的既有契约/设备/子系统确实不能直接照搬；
**scope cut / 偷懒** = 规格能做、本仓也能做，只是没做或为了实验隔离；
**混合** = 有架构成分，但也有可以去掉的过度设计。

| 特性 | 标准行为 | 本仓当前 | 判决 | 状态 |
|---|---|---|---|---|
| reservoir radiance | 裸 `L` | **裸 `L`（B′，2026-11-10）**；q 不存进 reservoir | **已对齐**（2026-11-10 第二刀：采样密度改成真立体角密度 `p = cos/π`，与 Jacobian 同测度） | 已落地 |
| target PDF | `luminance(BRDF·L·cos)` | **`luminance(BRDF·L·cos)`（2026-11-11）**：`restirGiTargetPdf` = `lum(restirGiBrdfReflectedRadiance(...))`，BRDF = 漫反射 Lambert + GGX（与 `pbr.slang::shadeLight` 的 Smith-Schlick 同式），四份 pass 都吃 G-buffer 的 albedo + metallic/roughness | **已对齐**（2026-11-11 标准 BRDF target） | 已落地；⚠ 历史/邻居那条吃的是**当前**接收面的材质，见下方「接收面材质来源（当前 vs 历史）」 |
| final shading | 出射 radiance + BRDF + MIS | **`BRDF·(radiance·weightSum)·visibility` = 出射 radiance（2026-11-11）**；消费者门位 `finalParams.x`，不再乘 albedo/π；final MIS 已接（第 9 条），initial sample 来源 = init reservoir | 已对齐（BRDF/visibility/MIS 接口）；**initial 来源偏离标准 DI** | 已落地（2026-11-11）；读数未改善 |
| 接收面材质来源（当前 vs 历史） | 历史/邻居样本用**当前**接收面（§3.2）；bias correction 的 `temporalP` 用**历史**面 | **已对齐（2026-11-12）**：target 仍吃当前面；`temporalP` 吃历史面材质 + 历史视向；历史材质 = 第三张接收面历史图 | **已对齐** | 已落地；静态/dolly 读数无可归因变化 |
| 二阶矩的域 | 标准不写（m2 由 denoiser 侧管） | **已对齐（2026-11-12）**：init 累 `BRDF·L`（出射域，方向走 `restirGiSampleDir`），resolve 乘 `weightSum²` 后加进 `O²`；visibility 刻意不进（保留不确定性） | **已对齐（主项）**；剩余 = 空间合并后的方差仍复用 init 的 K 候选散布，不是 spatial 输出的真实散布 | 已落地；读数 nospatial 12.25→6.40、spatial 42.77→26.46；隔离臂与取舍见第 14 条 |
| 去噪尾的域 | 标准用 NRD/DLSS-RR 吃**出射 radiance** | legacy à-trous/upsample 的**权重**仍按**入射 L** 调；σ_l 已搬到出射域（第 14 条），但尾核的权重域没改 | **架构约束 / 尾域错配（权重域剩余）** | 灰+无 spec+metal0 2.21 vs 彩色同条件 10.88；第 14 条只修了方差域，权重域仍是下一步/接 NRD |
| 换接收面重加权 | 只乘 Jacobian | B′ 只乘 Jacobian；`qNew/qOld` 已删 | **已对齐**（密度与 J 同测度之后，这一乘才成立） | 2026-11-10 改 |
| Jacobian 退化 | 返回 0 → 被 `±1/10` 丢弃 | **返回 0 → 被丢弃**（此前返回 1 = 把"测度比算不出"当成"测度比是 1"） | **已对齐** | 2026-11-10 改；GPU op13 成对钉 |
| spatial 合并/归一化 | §3.3 的代数 | **代数与规格同构**（23,526 组随机几何，最大相对差 6.6e-16；`p_cur≠p_nb` 的合成锚也过）；30.30 / 2.92 是该估计量在 `p_cur≠p_nb` 下的方差 | **已对齐（不是漏因子）** | 下一步 = 标准 target / final MIS；邻居图案已对齐（见下一行） |
| temporal 阈值 | 0.6 / 线性视深 10% | **0.6 / 线性视深 10%（`sceneViewDepth` = clip.w；期望上一帧用 `prevViewProj * P` 的 `.w`）** | **已对齐（2026-11-11）** | 已落地 |
| spatial 表面阈值 | 0.6 / 线性视深 10% | **0.6 / 线性视深 10%** | **已对齐（2026-11-11）**；读数变差（48.95）是标准默认更松 + 材质相似仍缺 | 已落地，不调回旧档 |
| temporal 窗长/age | 8 / 30（随机化） | 8 / 30（随机化） | 已对齐 | 2026-11-09 改 |
| temporal 可见性 | Basic 不追样本可见性 | 曾每像素追一根 | **非标准多余机制** | 已删（2026-11-09） |
| fallback 样本 | 有，跳过相似度 | **2026-11-13 起刻意偏离**：候选保留（排最后、与中心重合时跳过），但**取消**几何判据豁免 ⟹ 四条判据对所有候选同一条路径。实测占比照旧 0% | **刻意偏离**（净室第四阶段 W5；理由与代价 → 规格 §9 第 20 行） | 已落地 |
| temporal 候选图案 | 5 个抖动样本 + fallback、8 项 3×3 环、半径 1 | **2026-11-13 换成自研构造**：低差异圆盘 5 条（面积分层半径 + 黄金角推进）、半径 2、**由近及远**、首条命中即停 | **刻意偏离**（图案与扫描次序都是工程选择；规格 §3.2.1 / §3.2.2 已改成本仓设计，§9 第 28 行） | 已落地；静止档逐位不变 ⟹ 这条搜索在静止机位下不被行使 |
| spatial 邻居 | 2 样本 / 半径 32 / 圆盘表 | **已对齐（2026-11-11）：2 / 32 / 8192 项低差异圆盘表（§2.7 的 int8 量化）+ 反射 clamp**；读数 p99 24.32 / W8 2.75（仍差 nospatial 一个量级） | **已对齐（图案）**；不修好 spatial 方差 | 已落地 |
| spatial 历史提交 | spatial 输出进历史 | **已接（`3128e03`）：门开时 `restirCommits(spatial)` 把四条 commit 源切到 spatial 四张** | **已对齐** | 已落地；默认仍关（读数差一个量级） |
| temporal 材质相似 | 材质相似判据（roughness + specularF0 + diffuseAlbedo，§2.8） | **已对齐（2026-11-12）**：上一帧材质走第三张接收面历史（albedo + 12+12 bit metallic/roughness）；normal/depth 之后调用 `restirGiSameSurfaceKey`，**fallback 也过** | **已对齐** | 已落地；静态/dolly 读数无可归因变化（历史材质≈当前材质） |
| spatial 材质相似 | 材质相似判据（roughness + specularF0 + diffuseAlbedo，§2.8） | **已对齐（2026-11-12）**：`restirGiSameSurfaceKey` = roughness 相对差 0.5 + specularF0 亮度差 0.25 + albedo 亮度差 0.25；spatial 邻居循环调用完整 `RestirGiMaterial` | **已对齐** | 已落地；读数 p99 48.3455→**42.7752** / W8 4.7680→**4.1201** / mean 123.494→123.368；仍差 nospatial 3.5× |
| spatial 可见性 | Basic 不追 | 曾每邻居追一根 | **非标准多余机制** | 已删（2026-11-09） |
| spatial 越界 | clamp 到画面 | **反射 clamp（§2.7 / §3.3）** | **已对齐（2026-11-11）** | 已落地 |
| boiling filter | 默认开，strength 0.2 | **已删除（2026-11-13）**：`restirGiShouldBoil`/`diReservoirShouldBoil` 两条判据、两处 `groupshared` 归约、push 两格、配置两键全部移除。删除前的读数（2026-11-10，默认开 / 0.2 / 41×）：41× 对本场景 spatial **无效果**（30.30→30.31），但 `strength=1` 对照证明路径有效（nospatial p99 2.11→60.03、spatial 30.31→60.25）⟹ 本场景 spatial 噪声不是沸腾型 | **多余机制（已删）** —— 论文没有这条机制；本场景也证明它不治这里的病 | 要接回需先有本仓画质读数 + 能红的判据（规格 §9 第 30 行） |
| final visibility | 默认开，选中样本追一根 | 原无 | **偷懒** | 已加（2026-11-09） |
| final MIS | 默认开 | **已接（2026-11-11）**：三次方混合（§3.4），initial 来源 = `restir_init` reservoir（非标准 DI secondary G-buffer） | 接口已对齐；initial 来源架构偏离 | 已落地；p99 12.09→12.25（未改善） |
| disocclusion boost | 有（参考实现给 DI 的启发式，不在公开论文） | 无（DI 侧 2026-11-13 判决不实现，机制已删；GI 侧本来就没有） | **已删除（论文口径）** | 需要时按本仓读数自研 + 配能红的判据 |
| 初始采样 | ReSTIR DI 的次级面着色喂 GI（§9 第 1 行） | K=4 余弦候选；DI 子系统 Stage 1-4c-3b 已落（独立台账 `docs/restir_di_plan.md`），Stage 5 才接 GI 初始样本 | 架构 + scope（DI 子系统正在补） | 记录为偏差；DI 完成后替换/补充 |
| previous TLAS/BLAS | 有则 Raytraced bias correction | 无 → 只能 Basic | **架构约束** | Basic 是标准默认；记录缺陷 → **债-194**（等蒙皮动画再加） |
| denoiser | NRD / DLSS-RR | à-trous ×3 | 架构（外部依赖），但需验证等价性 | 记录 |
| checkerboard / permutation | 可选；GI 默认 permutation=false | 无 / 无 | 默认对齐；可选 | 不阻塞 |

## 3. 已完成（滚动；2026-11-09 起）

- **亮度 cap 否证并回退**：用户门洞机位 cap=2 vs no-cap D 的白墙 p99 0.96 vs 0.46、
  W8 0.62 vs 0.26（EMA 0.38 / 0.06）；cap 是场景调参，已回退（`c3cc883`）。
- **可见性按标准挪位置**：temporal/spatial 的逐样本可见性删除，`restir_resolve` 对
  **被选中**的那一条追 final visibility（绑定 6 的 meta `.z` 提供 sky flag）。
  `just test` 1205/1205、516198 断言通过。
- **读数**（用户机位 `0.628196,0.174497,0.305885 → 0.267147,0.016088,-0.103488`，
  1566×1080，64 帧静止）：
  - temporal-only（`spatial=false`）：挪可见性前后 **白墙指标逐位相同**（p99 0.458 /
    W8 0.264；全图 p99 1.664 vs 1.663）——这个机位的历史样本本来就可见。
  - 当前 radius-1 spatial：白墙 p99 4.17、全图 26.27、W8 2.47。**比删可见性前更差**，证明
    per-sample 可见性此前一直在**掩盖坏的 spatial 合并**，不是它本身有用。
- **spatial 诊断（2026-11-09，B′ 前）**：
  - `kSpatialSampleCount=0`（只做 self 复制）与 temporal-only **逐位相同** ⟹ self/finalize
    路径没问题，噪声全来自邻居。
  - `kSpatialSampleCount=1`：白墙 p99 2.61、全图 19.42、门板 25.29 ⟹ **单个邻居就炸**，
    不是"多邻居叠加"。
- 加 q 下限 `kMinBiasPdf=1e-3`：读数逐位不变 ⟹ 当时只能说明分母下界不是问题。
  ⚠ **B′ 后这条已作废**：`qNew/qOld` 整项删除，q 下限与 `selectedPdf` 分支一起消失；
  剩下的 spatial 噪声是另一个原因（见 2026-11-10 诊断）。
  - 按标准把历史提交改成 **spatial 输出**：全图 p99 26.27 → **36.98**、W8 2.47 → 4.39
    ⟹ 坏邻居被历史反馈放大；**在 spatial 代数是错的之前，commit 不能开**。
  - 补材质相似（`g_albedo`，阈值 0.1）：全图 p99 36.98 → 35.20，门板仍 40；**没有解决
    根因**。它保留为标准特性（跨材质复用本来就不该发生），但不能替代代数对账。

- **temporal 默认值对齐（2026-11-09）**：`restir_history` 20→8、`kMaxReservoirAge`
  1024→30（每像素 0.5..1 倍随机化）、法向 0.9→0.6、深度容差 2%→10%（当时仍是世界位置距离，2026-11-11 已改线性视深，
  规格用线性视深——这一条留到明天）。`configs/runtime.lua`、`runtime_config.cppm`
  与默认档对账用例同步。实测（用户机位 64 帧）：标准默认白墙 p99 **0.789** / W8 **0.481** /
  全图 **2.106**；显式 history 20 + 新阈值/age = 0.497 / 0.280 / 1.782；旧档（20 + 旧阈值）
  = 0.458 / 0.264 / 1.663。**history 8 更噪是预期**（标准默认就是它；20 仍可显式配置）。

- **裸 L / B′ 落地（2026-11-10）**：reservoir 改存**裸 L**；target 在接收面现算
  `luminance(L)·q`；final shading 乘 `q̂` 回入射 L；删 `f_new`、`qOld/qNew`、`kMinBiasPdf`
  与掠射拒绝。等价性锚实测：B′ vs 旧 `(★)` 最大相对差 **3.1e-7**；同一样本换两个接收面
  `radiance` 逐位不变。`just test` 1210/1210、516824 断言；四门绿。
  无 spatial 臂的 64 帧读数与改前**逐项一致**：p99 **2.1067**、W8 **0.7263**、均值 **128.238**。
  ⚠ **spatial 臂仍坏**：`restir_spatial=true` 的 64 帧 p99 **30.3**、W8 **2.92**，而
  `spatial=false` 是 2.107 / 0.726 ⟹ B′ 去掉了 `qNew/qOld` 这个无界因子，但 spatial 的
  合并/归一化还有另一个错，下一刀单独对账；在它修好前不把 `restir_spatial` 打开当标准件。
- **shader 正确性 GPU 单测（2026-11-10）**：`tests/shaders/restir_gi_algebra.comp.slang`
  用 `import restir_gi;` 编**引擎真模块**（`compile_slang_imports` 新增 `-I rgl/shaders`），
  `tests/test_restir_gi_algebra.cppm` 用共享 `Fixture` + R32_SFLOAT storage image 跑逐 case
  线程的 dispatch，覆盖 Make 三态 / Combine 选中与不选中 / Finalize basic+bias+零分母 /
  Shade+Empty / Pack 与 Unpack 两个方向。**GPU 套件 5/5 绿（1198 断言）**；变异实测
  M1/M3/M4/M5/M6/M7/M8 全红，还原后基线全绿。跑法 `just test-gpu`（无设备 FAIL 不 SKIP）。
  输出选 R32_SFLOAT 而不是 RGBA32F：复用 `test_device_primitives` 已验证的
  `bytesPerPixel`/`readImage` 回读链路，不为了一个格式改共享夹具。

- **测度口径改成真立体角密度 + Jacobian 退化丢弃（2026-11-10 第二刀）**：
  采样密度从无量纲 `q = cos` 改成**真立体角密度** `p = cosToSolidAnglePdf(cos) = cos/π`（sr⁻¹），
  换算的唯一出处 = `rtgi_units.slang`（新增具名函数，π 仍只有一个字面量）；`weightSum = 1/p`、
  `target = lum(L)·p`、final `= shade·p̂` 三处同源，与规格 §3.1 的 Make（`overall_PDF = cos/π`）
  + §3.2 的 Jacobian 对齐。同时把 `restirGiJacobian` 的退化分支从 **返回 1** 改成
  **返回 0**（按规格的退化约定 `isinf||isnan ⟹ 0`；0 被 `restirGiKeepJacobian` 的
  `j < 1/10` 丢弃 = "测度比算不出来"就丢这条复用，而不是当成 1 接进来）。
  四门绿；`just test` **1211/1211、516933 断言**；`just test-gpu` **67/67、29713 断言**
  （新增 op13 Jacobian 五档 + 退化、op14 TargetPdf 三格同交）。
  变异实测（每条还原后重跑基线全绿）：CPU 撤 `/π` → 2 例 9 断言红（**接口**断言）；
  shader 撤 `/π` → 源树对账 1 断言红 + GPU op14 6 断言红；Jacobian 退化改回 1 → 源树 2 断言红
  + GPU op13 3 断言红；删 spatial 的 `weightSum *= j` → CPU 合成锚 6 断言红。
  ⚠ **踩过的坑记一笔**：第一次跑 shader 侧变异时 `just build` 后直接跑测试**全绿**——因为
  `tests/` 是 `EXCLUDE_FROM_ALL`，测试 SPV 不在 `just build` 里，拿到的是**过期代数**。
  shader 侧变异必须 `just reflect && just test-gpu`（或 `just gates`）才算数。

  🔴 **读数：spatial 没修好**（用户机位 64 帧、绝对帧锚 128、1566×1080、history 8、
  `sky_nee=true`、`nrd_shape=false`；落盘 `/tmp/opencode/restir_spike/readings/pi_*.json`，
  原始帧 `build/rgl/doorway_metric/user_wall/pi_{nospatial,spatial}/`）：

  | 臂 | 全图逐像素 std p99 | 32×32 块 std max | 全帧均值 | 改前 |
  |---|---:|---:|---:|---:|
  | `restir_spatial=false` | **2.1069** | **0.7262** | **128.238** | 2.1067 / 0.7263 / 128.238 |
  | `restir_spatial=true` | **30.3027** | **2.9220** | 127.583 | 30.3045 / 2.9220 / 127.583 |

  no-spatial 逐项一致（差在 4~5 位小数 = float 舍入）⟹ 与预期相符；spatial **几乎没动**
  ⟹ **「差一个 π」不是 spatial 噪声的根因**。

  ⚠ **这不是"改错了"，是"这条假设本身不成立"，而且改前就能证明**：链上 p 只以
  `t_i/p_i`、`1/p_i`、`·p̂` 出现，任意**全局**常数在 Make→Combine→Finalize→Shade 上完全相消
  （`risWeight = t·(1/p) = lum(L)` 里 p 整个消失；bias correction 的 `pi/piSum` 是 p 的零次齐次式；
  最后 `·p̂` 把剩下的一次补掉）。spatial 合并**没有跳出这个结构**——J 只乘在 `weightSum` 上，
  而 J 本身不含 p。所以把 `cos` 换成 `cos/π` 在**任何**臂上都只能是恒等变换。
  ⟹ 这条口径**该改**（它让 `weightSum` 与 J 的量纲对账成立、让源树上没有"绕过具名换算"的口子），
  但**它不是判据**：`tests/test_restir_gi.cppm` 的「全局常数因子完全相消」那条把这件事写成了
  会响的断言，而 spatial 合成锚的注释里明写了"输出面测不出 π"——**不许把那条锚当成 π 的判据**。

  🔴 **下一刀的线索（推导，不是读数）**：spatial 里真正无界的那个因子不是 J，而是
  **接收面侧的密度比** `p_cur(样本)/p_nb(样本)`：
  `risWeight_nb = t_nb(cur)·w_nb·J = lum(L_nb)·J·p_cur/p_nb`（`w_nb = 1/p_nb` 是邻居在自己面上
  Finalize 的产物）。半径 1 的两个相邻面 `d²` 与样本侧 cos 几乎相同 ⟹ **J ≈ 1**，
  而 `p_cur/p_nb` 用的是**接收面法向**，邻居恰好掠射时 `p_nb → 0` ⟹ 这一项**发散**，
  且 J 管不到它（两者用的 cos 不是同一个）。这与 `kSpatialSampleCount=1` 就炸
  （p99 24.5）以及"per-sample 可见性此前在掩盖它"的实测同向。
  规格为什么没事：它的 `biasCorrectionMode = Basic` 里 `piSum` 吃的正是
  `ps = t(被选样本, 邻居面)`，也就是**同一个** `p_nb` —— 归一化把它除回去。本仓 `piSum` 的
  形状相同，但 `pi` 的取值条件（`selected == i`）与 `selfM` 那一项是否配平，值得逐行重算。
  **不要再动半径/样本数/阈值。**

- **NRD 形状契约（2026-11-10）**：先落形状、不链库。`rgl/shaders/rtgi_nrd_shape.slang`
  落 NRD 语义的纯函数单一来源（normal+roughness / radiance+hitDist / motion / confidence /
  demodulation），`tests/shaders/restir_gi_algebra.comp.slang` 的 op 8..12 做设备端往返，
  `tests/test_restir_gi_algebra.cppm` 新增「NRD 形状契约」用例：**7 case / 456 断言全绿**；
  三条变异（normal 换序 / extent.yx / confidence 去 clamp）全红。真 NRD v4.18 的 ABI、
  REBLUR/RELAX 选型、descriptor space、许可与假数据表 → `docs/nrd_shape_plan.md`。
  最小 RELAX-like temporal 已接图（2026-11-10）：pack 产出真 viewZ/normal/roughness；第四刀起
  motion `.xy` 也是真 MV（来源 = `aa=fsr` 或 `rtgi.nrd_shape`，只含相机运动 + 场景自旋，
  无逐物体运动），temporal 把 `.w=0` 当拒绝混历史的否决票。`rtgi_nrd_temporal` 做
  `alpha = max(alphaBase, 1/n)` 的 EMA（第六刀起带逐像素 history length 爬坡，`n ≤ 10`，稳态仍
  0.1）+ 简化 disocclusion，m1/m2 同一条 EMA 与同一个 n，帧末三条 commit；门开 24 pass/42 附件，
  门关 18/31。
  用户机位 64 帧（门开 vs 门关）：全图 p99 2.106→**0.431**、白墙 p99 0.789→**0.418**、
  全图 W8 0.726→**0.167**、白墙 W8 0.481→**0.146**；均值 −0.404 LSB 已归因（EMA 的显示域
  分布效应；不是历史拒绝/边缘或 NRD 尾丢能量 → `docs/nrd_shape_plan.md` §6.1.0.3）。
  剩余 = confidence/邻域 clamp；hitDist=0.5、confidence=1、mvZ=0 仍是假数据。
  移动机位读数（`imgqa rtgi-motion`，无 GT、不判优劣）→ `docs/nrd_shape_plan.md` §6.1.0.1。

- **~~boiling filter 接入~~（2026-11-10；**2026-11-13 整条删除**）**：标准默认开 /
  `strength = 0.2`（阈值 41×），
  temporal 末尾按 workgroup 非零权重平均清空。四组 64 帧（用户机位）读数：
  nospatial 2.1068→2.1149 p99 / 0.7262→0.7267 W8；spatial 30.3028→30.3143 /
  2.9220→2.9166。**41× 档没有压住 spatial 的 30×**；`strength=1` 对照把 p99 推到 ~60，
  证明归约/清空路径确实在跑，只是本场景 spatial 噪声不是“单条极亮样本被传播”的沸腾型。
  ⟹ 当时的结论是"boiling 作为标准件保留（默认开），但不指望它修 spatial"。
  ⚠ **该结论已被推翻**（2026-11-13）：沸腾过滤不在公开论文里，按净室口径整条删除
  （规格 §9 第 30 行）。上面这串读数是**删除前**测的，保留只作历史对照。
- **表面匹配标准口径（2026-11-11）**：把 spatial 阈值从旧实验档 `0.9 / 0.02` 改成标准
  默认 `0.6 / 0.1`，并把 temporal/spatial 的深度项从“世界距离相对误差代理”改成标准
  的 **线性视深**（`clip.w`，§2.3）。本仓新增
  `scene.slang::sceneViewDepth(P)` 作为唯一换算点；temporal 没有 motion 向量，但
  `prevViewProj * P` 的 `.w` 就是标准式子里的 `expectedPrevLinearDepth`，所以直接取它，
  不再需要合成 `motion.z`。读数：标准 spatial 2/32 p99 **48.9544** / W8 **3.8825** /
  mean 125.974；改前（旧阈值 + 世界距离）24.3210 / 2.7486 / 127.710。隔离臂（旧阈值
  0.9/0.02 + 新深度判据）= 40.5361 / 3.6336 ⟹ 主要是标准深度判据更松，阈值再叠加一点。
  这不是实现错，而是**标准默认更松 + 材质相似仍缺**；下一步补材质相似判据（§2.8）
  的 roughness/specularF0，不把阈值调回旧档凑绿。
- **spatial 标准邻居图案（2026-11-11）**：把旧的固定 3×3 / 半径 1 / 8 样本换成标准的
  2 样本 / 半径 32 / 8192 项低差异圆盘表。表本体 = `rtgi_restir_offsets.cppm` 的
  `makeRestirNeighborOffsets`（纯 CPU，`just test` 直接测）。**2026-11-13 净室复查**：整张表
  换成自研构造（Halton(2,3) + 同心映射、无量化、半径上界 1），原来"照着低差异序列 + 整数量化
  生成、连 `250` 与 `/127` 不配对一起复现"的做法已删除；半径 32 的实测最远仍是 31 像素，
  但原因是 `int2` 截断，不再是量化口径。表是 8192×8B 的 host-visible buffer（binding 13），
  节点体构造期生成、门关零分配；越界走反射 clamp。**下面这些读数是换表前测的**：标准 2/32
  p99 **24.3210** / W8 **2.7486**（改前旧图案 30.3028 / 2.9220）；`spatial=false` 2.1145 / 0.7267。
  ⟹ 图案换了、方差小了一点，但**没有修好 spatial**；下一步是 target/MIS，不是调半径。
  ⚠ `8/1` 在新表下是退化档（全部偏移截成 (0,0)，读数 2.1156 = 与 `spatial=false` 同档），
  **不是**旧 3×3 档 —— 旧表是整数坐标，半径 1 在它身上才有意义。
- **spatial 代数判定（2026-11-10）**：用两接收面 + 同一次级点的合成几何，把 RGL 与
  规格 §3.3 的公式各展开一遍；`p_cur≠p_nb`、含掠射/背面/退化，
  23,526 组随机几何的 `weightSum` 与最终估计最大相对差 **6.6e-16**。结论 = **RGL 代数
  与规格同构**；30× 是 `J·p_B/p_A` 在掠射处的无界方差（89.9° 时 754×），不是漏乘因子。
  `W8` 在本台账 = burst_measure.py 的 `block_std_max`（32×32 块均值时序 std 的 max），
  **不是 8 帧滑动平均**；名字是历史原因，引用时别拿错尺子。

## 4. 下一步（按依赖顺序，不跳步）

1. **target PDF 补 BRDF**：✅ 已切回裸 L + 真立体角密度 `p = cos/π`（2026-11-10 两刀）；
   剩 albedo/镜面（GGX）未进 `lum(BRDF·L·cos)`。这条现在优先级最高：**不要再为 spatial 的
   24.3 p99 调 radius/samples**，先让选择权重吃到材质。
2. **final MIS**：按规格 §3.4 的三次方启发式接；如果本链消费者口径决定不接，
   必须在任务文档写明理由和读数。标准默认开。
3. **材质相似**：标准阈值/线性视深已落地（2026-11-11）；当前缺的是 temporal 完全没有、
   spatial 只有 albedo 的材质相似。按 §2.8 补 roughness + specularF0 +
   diffuseAlbedo，两段共用 G-buffer 材质数据；这是把 spatial 48.95 p99 压回来的下一刀。
4. **完整 ReSTIR DI / 灯 buffer 扩容**（`kMaxLights=8` vs bistro 12）+ secondary surface pass；
   标准 GI 的初始 reservoir 来自 DI 对次级面的着色（§9 第 1 行），
   不是本仓的 K=4 余弦候选。
5. **spatial 历史提交**：✅ 已接（`3128e03`，`restirCommits(spatial)`）；默认仍关，等
   target/MIS 把方差压下来再转正。
6. **temporal 默认值**：✅ 已对齐（8 / 30 / 0.6 / 0.1）；fallback 与 permutation 按规格默认。
7. **previous TLAS / Raytraced bias correction**：架构约束；Basic 已对齐，记债。
8. 全部接完后，逐条对照标准承认的缺陷（见 §5）出读数。
9. **NRD 形状去噪尾**：temporal 已接图（逐像素 history length 爬坡 + 简化 disocclusion + 真
   viewZ/normal/roughness；假 hitDist/confidence/MV）；**m1 与 m2 已共用同一条 EMA 与同一个 n**
   （第三刀 / 第六刀）。
   下一步 = confidence、邻域 clamp、可变 spatial 半径，再考虑真 NRD；契约、读数与风险 →
   `docs/nrd_shape_plan.md`。

## 5. 标准自己承认的缺陷（验收基线）

规格 §8 记录的条目（逐条照录，一条不删）：

1. **temporal-only**：静态“过于稳定” → blotch；运动时样本粘成亮团；缩短历史增加噪声。
   标准解法 = spatial + denoiser。预期在我们的读数里：temporal-only 静态白墙低频偏大、
   运动 p99 上升；spatial 应降低低频但可能增加偏置/火点。
2. **spatiotemporal reuse bias**：Basic 只做 MIS 式归一化，**不完全纠正**；几何/阴影边界
   会偏暗或偏亮。标准默认就是 Basic；Raytraced 才能完全纠正。
3. **visibility reuse bias**：丢弃不可见样本、复用可见性**无法纠正**；边界处暗/亮。
   我们已把可见性挪到 final，仍需观察边界。
4. **spatial 样本越多 → 偏置越强**；fused spatiotemporal 比分开的 temporal+spatial 更偏。
5. **火点/闪点（firefly/boiling）**：极亮样本经复用被传播。标准实现用 boiling filter 抑制；
   **本仓没有这条机制**（2026-11-13 删除），所以这是**接受**的失效形态，只能靠更多/更好的
   初始样本或另立自研方案（规格 §8 第 6 行、§9 第 30 行）。
6. **低粗糙度 specular**：ReSTIR GI 不擅长；需要 final MIS 与输入信号混合。
7. **denoiser 依赖**：ReSTIR 输出不是最终图；没有 NRD/DLSS-RR 时，raw 噪声是预期缺陷。
8. **初始采样质量**：初始样本太少/太差会导致 boiling；ReSTIR DI 与预采样表是标准缓解。
9. **previous frame 数据不完整**：没有 previous TLAS/BLAS/material 时，动态场景会偏暗；
   规格把这种折衷列为可接受。

验收不是“比标准好看”，而是：**标准特性都在、默认值对齐、非退化测试通过、读数和上述
缺陷的预期形态对得上**。如果我们的结果明显好于标准承认的缺陷，先怀疑还有隐藏偏离。

## 6. 读数台账

| 臂 / 机位 | 白墙 p99 | 白墙 W8 | 全图 p99 | 备注 |
|---|---:|---:|---:|---|
| EMA，用户机位 | 0.378 | 0.064 | 0.363 | 对照 |
| D 旧默认（history 20 / 旧阈值），用户机位 | 0.458 | 0.264 | 1.663 | 旧档，仍可显式配置 |
| D 标准默认（history 8 + 0.6/10% + age30），用户机位 | 0.789 | 0.481 | 2.106 | 标准对齐后更噪，预期 |
| D 标准默认 + NRD 形状尾（temporal+m2，门 `rtgi.nrd_shape`） | **0.418** | **0.146** | **0.431** | 实验门；均值略暗 0.4 LSB；hitDist/confidence/MV 仍是假数据 |
| D history 20 + 新阈值/age，用户机位 | 0.497 | 0.280 | 1.782 | 阈值/age 的净效应很小 |
| cap=2，用户机位 | 0.964 | 0.619 | 2.484 | 否证 |
| M0，用户机位 | 3.189 | 0.816 | 4.624 | 无历史 |
| spatial radius1，用户机位 | 4.17 | 2.47 | 26.27 | 删可见性后暴露坏代数 |
| spatial N=1，用户机位 | 2.61 | 1.64 | 19.42 | 单邻居就炸 |
| spatial N=8 + commit，用户机位 | 5.46 | 4.39 | 36.98 | 坏邻居被历史反馈放大 |
| spatial + 材质相似，用户机位 | 待补 | 4.52 | 35.20 | 只小幅改善，根因未解 |
| 标准 spatial 2/32（旧尝试，整数表） | 9.1–21.1 | 0.4–2.0 | 30.6 | 旧整数表/未 port；已被下面 2026-11-11 行取代 |
| 标准 spatial 2/32（圆盘表，2026-11-11） | — | — | **24.3210** | W8 2.7486 / mean 127.710；旧阈值 0.9/0.02 + 世界距离判据 |
| 标准 spatial 2/32 + 标准阈值/线性视深（2026-11-11） | — | — | **48.9544** | W8 3.8825 / mean 125.974；标准默认更松 + 材质相似仍缺 |
| 🔴 同上 + **标准 BRDF target/final**（2026-11-11，本刀） | — | — | **48.3455** | W8 **4.7680** / mean 123.494 / errors=0。**p99 略降、W8 升 23%**；落盘 `/tmp/opencode/spatial_pattern/readings/std_2_32.json`（10:31:43） |
| 🔴 同上 + **标准材质相似**（2026-11-12，本刀） | — | — | **42.7752** | W8 **4.1201** / mean **123.368** / errors=0。p99 −11.5%、W8 −13.6%；nospatial 对照 **12.2458 / 2.1737 / 126.315** 同档。落盘 `/tmp/opencode/restir_spike/readings/spatial_matsim.json` |
| 🔴 同上 + **temporal 材质相似 + 上一帧材质历史**（2026-11-12，本刀） | — | — | **42.7665** | W8 **4.1201** / mean **123.367** / errors=0；nospatial 对照 **12.2460 / 2.1729 / 126.315**。两臂与上一刀同档（静止机位历史材质≈当前材质）。落盘 `/tmp/opencode/restir_spike/readings/{nospatial_histmat,spatial_histmat}.json` |
| 🔴 同上 + **候选集方差搬到出射域**（2026-11-12，本刀） | — | — | **26.4572** | W8 **3.2227** / mean **121.629** / errors=0；nospatial 对照 **6.4032 / 1.7774 / 125.218**。落盘 `/tmp/opencode/restir_spike/readings/{nospatial_varout,spatial_varout}.json` |
| 隔离臂：只搬 `BRDF·L`、不补 `weightSum²`（`varScale=1`） | — | — | spatial **49.2185** | W8 3.6420 / mean 122.112；nospatial 7.6492 / 1.6093 / 125.352。归因用，不提交默认 |
| 🔴 **nospatial** + **标准 BRDF target/final**（2026-11-11，本刀） | — | — | **12.0895** | W8 **2.2126** / mean 126.251 / errors=0。**比改前（2.1145 / 0.7267）差 5.7× / 3.0×**；落盘 `…/nospatial.json`（10:32:27） |
| nospatial + **final MIS**（2026-11-11，initial = init reservoir） | — | — | **12.2458** | W8 **2.1737** / mean 126.315；p99 +1.3%、W8 −1.8% ⟹ MIS 没修掉 5.7× |
| 标准 spatial 2/32 + 旧阈值 + 新深度判据（隔离臂） | — | — | 40.5361 | W8 3.6336 / mean 126.710；归因用，不提交默认 |
| spatial 8/1（新表退化档，2026-11-11） | — | — | 2.1156 | W8 0.7267；8192 项全截成 (0,0)，**不是旧 3×3 档** |
| nospatial（boiling 默认开，2026-11-11；**删除前**） | — | — | 2.1145 | W8 0.7267 / mean 128.238；对照 |

### 本刀读数的归因状态（**根因已定位：彩色出射 radiance × legacy 尾域**）

nospatial 臂从 2.1145 涨到 12.0895（5.7×）。隔离刀都跑过（每刀 `just reflect && just build`
后同尺子同机位 64 帧），且全部还原：

| 隔离臂 | 改了什么 | nospatial p99 | W8 | mean |
|---|---|---:|---:|---:|
| 现行（BRDF 全量） | — | **12.0895** | 2.2126 | 126.251 |
| 只去 GGX specular | 保留彩色 albedo / metallic | **11.0847** | 2.0595 | 120.693 |
| 只灰 target | target 的 albedo 去饱和，final 保留彩色 | **12.0979** | 2.2135 | 126.250 |
| **彩色 albedo + 无 spec + metallic=0** | 只留彩色 Lambert | **10.8819** | 2.0595 | 121.619 |
| **灰 albedo + 无 spec + metallic=0** | 只留灰 Lambert | **2.2146** | 0.9263 | 150.982 |
| 改前旧 B′ | target=`lum(L)·p`、final=`shade·p̂` | **2.1145** | 0.7267 | 128.238 |

读法：

- **specular 不是主因**：只去掉 GGX，p99 只降 8%。§5 第 6 条的标准缺陷是真的，
  但不是本场景这一刀的主因，别拿它当现成解释。
- **target 单侧不是主因**：只把 target 的 albedo 去饱和，p99 12.10 ≈ 不动。
- **彩色材质进入 final 才是主因**：同样去掉 spec、把 metallic 钉 0 之后，
  **彩色** 10.88、**灰** 2.21。这是同一估计量、同一 target/final 结构，唯一差是 albedo 颜色。
  灰的那一档回到旧档（2.21 vs 2.11）⟹ **target/final 的接线与估计量没有错**。
- **机制**：final 现在把 `BRDF(material)·radiance` 的**彩色**结果写进 `rtgi_fixed`，
  而 legacy à-trous/upsample 的权重与 `σ_l` 仍按**入射 L** 调（`g_out2 = O·O + var`，
  `var` 还是 L 域）。逐像素彩色缩放不是与滤波器可交换的常数：滤波权重本身吃 luminance/var，
  彩色 albedo 改变了权重，尾不再"先滤 L 再乘 albedo"。这不是调参能补的，是**尾域错配**。
- **`var=0` 隔离**：把 `g_out2` 的 var 归零，p99 11.11（只降 8%）⟹ 方差换域是正确方向，
  但不是唯一因子；尾的**权重域**同样要改。

⚠ **所有隔离刀已还原**：`restir_gi.slang` / `restir_resolve.comp.slang` / `restir_temporal.comp.slang`
与进场备份逐字节相同，`just reflect` 重跑后 manifest 一致，门开逐位锚 `a7f66306a94ffb6e`
在还原重建后复现。

⟹ **本刀验收**：标准 BRDF target/final 的**契约与判据已落地**（出厂逐位不变、门禁全绿、
闭式与设备端对拍全绿），**画质变差是真实的尾域错配**，不是 target/final 接错。
下一刀不是 final MIS，而是**让去噪尾吃出射 radiance**（重定权重/σ_l）或接 NRD；
final MIS 仍要接，但不能用它盖住这个 5.7×。

（原始 64 帧在 `build/rgl/doorway_metric/user_wall/`；旧尝试 patch 在
`build/rgl/doorway_metric/std_spatial_attempt.patch`。）
