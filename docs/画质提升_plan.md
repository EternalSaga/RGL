# 画质提升计划（village_fantasy 起手，不追求逐像素对齐 Cycles）

> 状态（2026-12-19）：**§1 对齐与首轮实拍完成；P0-A1/A2/B1/C1、P1-D1/E1/E2/E3/F1（E3 = 水面共享 SSR 场景反射 + 预滤波环境 cubemap + 主方向光 GGX + 多频帧号确定性波纹，夜景水面痤疮与桥反射修复）、P2-H1（夜景基线 + RTGI 能量解耦 + 可选软点光阴影）、P2-H3/H4（可选 HDR bloom、夜景色调/曝光/水面夜空反射、夜景多机位与动态验收）、P2-I I1（灯数据/可见度运行期容量解耦、8/16/32 灯验收）、P2-I I2（点光双后端：多 SSP RT + 点光 EVSSM 直接光/DI 阴影，策略留给编辑器，2026-12-21 落地）与 P2-J（自发光发射面烘焙进独立 SH9 探针场，默认关、realtime/baked 两路径可叠）已落地（§4/§7）；继续按 §3 推进 P2-G 等。**
> 目标不是复刻 Blender 离线渲染，而是把当前 Knodax 光栅 + 光线查询骨架的观感拉到接近离线参考：
> 先修能看出错的（RTGI 烘焙时序、EVSSM 转正、ReSTIR 动态降噪、SSR 正确性/可用域、水面与后处理链），
> 再补增益项（色调、bloom、透射、天空资产）。每批给出可验的读数与回归，不靠“看着好”。
> **验收口径（2026-12-18 更新）**：全景只做 sanity；主验收 = **Blender 参考机位多机位取景 + imgqa
> 机检 + 原图目检**，详见 §5。**ReSTIR 动态降噪单独立项（§4.C）**，不许只拿静态截图验收。

## 0. 已定原则 / 非目标

- **不做路径追踪**（已裁决，失效条件见 `docs/rtgi_plan.md` §6）；不逐像素对齐 Cycles。
- **不做 planar reflection**（成本 ≫ SSR，`docs/phase15_plan.md` §5）。
- **不把水面做成单独编辑器对象**（债-228 先记账，本轮仍在全局 `water` 块内推进）。
- 默认交付档的红线锚（`just shot --start-frame 64` 等）只在拍板翻默认时重立，不能在中间批顺手改。
- 依赖方向与文件归属照旧：着色器在 `kdx/shaders/`，特性接线在 `kdx/scene/` 的 plan/catalog，
  参数在 `configs/` / `runtime_config`，**资产侧只交付标准 glTF / sidecar / 配置，不改引擎迁就资产**。

---

## 1. 本轮已做的设置对齐与首轮实拍（2026-12-18）

### 1.1 原 `preview_config` 的漂移

村庄自带的 `preview_config/` 是 12 月上旬从旧程序化场景抄来的快照，与当前 `configs/` 默认值、
以及 Cycles 参考设定都不对齐：

| 项 | 原村庄 `preview_config` | Cycles 参考 | 对齐后（本轮） |
|---|---|---|---|
| 环境来源 | `env/san_giuseppe_bridge_4k.hdr`（运河照片） | Nishita 天空（照明 0.55 / 相机 0.24） | 用同一组 Nishita 参数渲出 `village_sky.hdr`（相机亮度 0.24），`environment.intensity=2.2917`（补 0.55/0.24） |
| 太阳 | 8.0 | 4.6×1.55≈7.13 | 7.2 |
| 曝光 / tonemap | 1.05 / ACES 近似 | 0.0 / AgX Medium High Contrast | 1.0 / ACES（tonemap 曲线仍是差异项，见 §4.F1） |
| 抗锯齿 `aa` | 缺键 → 默认 `"off"` | 96spp 路径追踪 | `"taa"` |
| 阴影 | `mode="csm"`（4 抽头 PCF） | 路径追踪软影（太阳角 1.6°） | **`mode="evssm"`**（试水，EVSSM 语义对齐见 §4.B） |
| 接触 / 点光阴影 | 缺键 → 默认 off | 有 | `contact_shadow="rt"`、`point_shadows="rt"` |
| RTGI | `realtime=false`（只剩探针 bake） | 路径追踪多弹射 | `realtime/denoise_shape/denoise_split_tail=true`，网格按村庄 AABB `[-16,0,-16]..[16,12,16]`、res `16×8×16` |
| SSR | 缺键 → 默认关 | 路径追踪反射/折射 | `ssr.enabled=true` |
| 水面 | 开（`water.enabled=true`） | Principled 透射 BSDF | 全后处理档先关；另一份保留水面的档另拍（见 1.2） |
| 湿面 | `wet.strength=0` | — | 保持 0 |

产物落盘：

- 对齐配置副本（不覆盖原 `preview_config/`）：
  - `.../village_fantasy/preview_config_aligned/`（全后处理：TAA + SSR + RTGI/RTAO + EVSSM + RT 接触/点光阴影，水面关）
  - `.../village_fantasy/preview_config_aligned_water/`（水面开；因 water v0 与 TAA/SSR/ao_apply 互斥，AA=off、SSR 关）
- 天空 HDR：`.../village_fantasy/sky/village_sky.hdr` + 生成脚本 make_sky.py（已拷入 `build/kdx/env/village_sky.hdr`）
- Blender 参考图（同一资产目录 `previews/`）：`overview.png` / `plaza.png` / `chapel.png` /
  `windmill.png` / `bridge_river.png` / `tree_closeup.png`；机位定义同源 = `scene_layout.CAMERAS`。
  本轮只拍了 overview 一张做设置对齐判读；后续验收按 §5 跑多机位。
- 截图（1280×720，`build/kdx/screenshots/`）：
  - `village_aligned_full.png` —— 全后处理（水面关）
  - `village_aligned_water.png` —— 水面开（AA/SSR 关）
  - 对照臂：`village_aligned_full_nossr.png`、`village_aligned_full_csm.png`

复现命令（先确认 `build/kdx/env/village_sky.hdr` 在位）：

```bash
python3 tools/smoke.py shot --config-base .../village_fantasy/preview_config_aligned --name village_aligned_full --ssr --aa taa
python3 tools/smoke.py shot --config-base .../village_fantasy/preview_config_aligned_water --name village_aligned_water
```

### 1.2 首轮读数

- **观感**：`village_aligned_full.png` 相比旧截图，天空/环境光、阴影软度、边缘锯齿、整体明暗关系一次性
  接近 Cycles 参考（轮廓对齐、光影自然）；但整体仍偏暗一点（亮度统计 p50 52.8 / p90 117.7，Cycles
  overview p50 73.6 / p90 148.5），且水面档仍是平涂蓝 + 地形边缘漏蓝圈。
- **EVSSM 有效**：同配置 EVSSM vs CSM 差分 **175204 px / 19.01%**，mean |Δ|=2.11，max 124 LSB；
  软影/接触阴影肉眼可见，可作为转正候选（§4.B）。
- **SSR 在村庄当前几乎零作用**：`ssr.enabled` 开/关差分只有 **15 px / 0.002%**。不是 SSR 坏了，
  是它当前的可作用域为空：村庄地表 roughness 0.72–0.95 全在 `rough_cutoff=0.40` 之外，`wet.strength=0`，
  玻璃走 transparent 不在 G-buffer，水面不在 G-buffer。**SSR 要有观感先要有可反射的表面**
  （见 §4.D / §4.E）。
- **发现一个前置正确性问题（必须先修，否则 RTGI 相关读数不可信）**：启动期顺序是
  **先建 TLAS + 烘焙 RTGI 探针/网格，再 Apply CellMap 摆放**：
  - 日志时间戳（`build/kdx/smoke_run.log`）：`rtgi: TLAS 装配` 19:01:24.398、`grid bake` 19:01:24.592、
    `cell_map: ApplyReport` **19:01:25.395**；
  - 同帧 `rtgi: TLAS 与主画面真分叉`：残差 `1.575e+01`（槽 217），阈值 1e-6；
  - 即：RTGI 烘焙 / RTAO / 接触阴影 rt / 点光阴影 rt 都追的是**摆放前**的 `scene.lua` 初始实体
    （池子全在 `(0,-3,0)`），不是 CellMap 摆好的村庄。对齐图里的 RTGI 只是碰巧还像样（主要来自天空表），
    不是有效 GI。
- 其它：`shadow_proxy` 的“无 MustL0 段”、meshlet 叠加回落等 warning 是既有资产/构建边界，本轮未变。

---

## 2. 差距归因（以此为排序依据）

1. **直接观感最大、成本最低**：阴影（EVSSM 软影已证有效）、色调（ACES vs AgX + 曝光）、天空 HDR 对齐。
2. **正确性/基础设施**：RTGI 与 CellMap 的启动顺序（不修则 GI/RT 阴影后三样都建立在错的 TLAS 上）。
3. **ReSTIR 动态降噪**：实时 GI 在相机/物体运动下的拖影/鬼影/闪烁是默认交付形态的硬伤；
   `docs/denoiser_completion_plan.md` 已证明 legacy 尾在运动下不可用，自研尾（`denoise_shape`）
   只是静态可用，动态还欠账（重投影按粗糙度/镜面权门控、历史处理、逐物体运动矢量等）。
4. **SSR**：实现本体已有，但（a）物理/能量口径有已知不一致与半分辨率采样偏差；（b）当前没有
   合适的反射面（水/玻璃/湿石都不在 SSR 域内）。需要先“正确”，再“有地方用”。
5. **水面**：v0 是屏幕空间占位实现，互斥 TAA/SSR/ao_apply；没有场景反射/太阳高光，折射是整数像素
   偏移，地图边缘漏蓝圈，波纹时间恒 0。是仅次于阴影/色调的观感短板。
6. **其余**：透射玻璃 v1、bloom/自发光、环境重载后 RTGI 天空表刷新、ORM 的 R 通道、**夜景照明体系（§4.H，P2-H 必做）**。

---

## 3. 优先级总表（建议实施顺序）

| 批 | 内容 | 收益 | 成本 | 依赖 |
|---|---|---|---|---|
| **P0-A** | CellMap ↔ RTGI/TLAS/烘焙顺序修复 + 对齐档/多机位基线固化 | 正确性（否则 GI 不可信） | 小 | — |
| **P0-B** | EVSSM 转正试用（评估 → 调参 → 若过则翻默认 + 重立锚） | 观感最大单点 | 小-中 | A（RT 阴影若同开关） |
| **P0-C** | ReSTIR 动态降噪（推拉/转向下不拖影不闪烁）+ 运动量具 | 动态观感底线 | 中 | A |
| **P1-D** | SSR 正确性修复 + 可反射表面打通（与 E 协同） | 反射真实感 | 中 | A、E1 |
| **P1-E** | 水面 v0 → v2（链整合、边界、折射、反射、动态波纹） | 观感最大短板 | 中 | D 的 trace 复用、C 的时域稳定性 |
| **P1-F** | 色调/天空/曝光收口（AgX 试验、HDR 归档、环境重载刷新 RTGI） | 整体观感 | 小-中 | A |
| **P2-G** | bloom + 自发光、透射 v2、植物透光、ORM AO | 细节与夜间辉光 | 中-大 | 主链稳定后 |
| **P2-H** | **夜景照明体系（必做）**：RTGI 能量解耦、点光/自发光照明、夜曝光/色调/bloom、夜景动态稳定性（债-195 收口） | 夜景可用、夜间观感 | 中-大 | A1、G1、C（动态噪声） |
| **P2-I** | **点光源阴影模型与灯数量解耦**：移除前向 8 / DI 16 / 点光阴影 3 盏的固定槽位上限，灯数据与可见度按运行期数量分配；点光软阴影模型升级。**I1 已落地（2026-12-19）**：前向/DI/RTGI/参数页改运行期容量，点光可见度改按灯数伸缩的 packaging storage buffer；**I2 已落地（2026-12-21）**：五档 `off/rt/rt_ssp/evssm/hybrid` + 双独立后端（多 SSP RT + 点光 EVSSM）+ 编辑器可覆盖 `PointShadowPolicy` 数据策略，旧 `off/rt` 逐位不变（§4.I、`docs/I2_混合阴影_plan.md` §8）** | 多灯可扩展、夜间光影自然 | 中-大 | P2-H1、现有 RTGI/TLAS |

---

## 4. 工作包明细

### A. 前置修复（P0，先做）

1. **A1 CellMap 与 RTGI/光追初始化顺序**
   - 目标：所有 RT 消费者（TLAS、RTGI 探针/网格/SH9/天空表、RTAO、contact_shadow rt、point_shadows rt）
     看到的是 **Apply CellMap 之后**的 Transform 与环境。
   - 做法候选（择一，按最小侵入）：(a) 启动流里把 CellMap 的 placements/style 应用提前到
     `main_scene_world` 的 RT 装配之前；(b) 若 apply 必须晚于场景 world，则在 apply 完成后重建 TLAS /
     重跑烘焙；同时支持 style 更换 HDR 时失效并重烘 RTGI 天空表（当前 P6 环境切换的已知缺口）。
   - 验收：对齐档启动日志不再出现 `TLAS 与主画面真分叉`（残差回到 float32 噪声底）；对齐档截图里
     RTGI 的 GI 项与 `rtgi.realtime=false` 静态烘焙差异有结构可解释；`just smoke --sync` errors=0。
   - 涉及文件：`kdx/app/runtime/main_scene_world.cppm` / `main_impl.cppm` / `main_rtgi_boot.cppm` /
     `kdx/frame/ecs/ecs_impl.cppm`（对账 WARN 只是证据，不是根因）。
2. **A2 对齐档、多机位参考与工具**
   - 把 §1 的两份 aligned 配置作为“参考对齐档”保留在资产目录；后续每批截图都从它派生，
     不要回头改原 `preview_config`（等计划落地后再决定是否替换）。
   - **多机位取景落地**：把 `scene_layout.CAMERAS` 的 6 个机位（overview / plaza / chapel / windmill /
     bridge_river / tree_closeup）做成可一次跑完的取景档（每机位一份 camera 配置或批量脚本，
     机位参数直接取自资产单一真相源，勿手抄）；同时拍同机位对照用 Cycles 参考图（先修 Cycles
     脚本的旋转 bug：glTF 导入对象 `rotation_mode=QUATERNION`，写 `rotation_euler` 无效，当前 6 张
     参考图资产 yaw 全是 0；修后重渲 `previews/`）。
   - `tools/smoke.py` 的 SSR 能力判据目前只看 CLI `--ssr`，遇到 `--config-base` 里自带的
     `ssr.enabled=true` 会误报 FAIL；建议改为从 staging 的配置事实/或 `GET /state` 判定期望（小工具项）。
   - 多机位脚本应输出原图到 `build/kdx/screenshots/<批>/<cam>.png`（以及需要机检时落 raw 附件），
     供 §5 验收使用。
3. **A3 基准读数固化**
   - 记录对齐档 6 机位截图 + 每机位关注域（见 §5）；后续每批做同机位前后差分，
     不再拿旧 `kdx_village_fantasy.png` 或 overview 当主判据。

### B. EVSSM 转正试用（P0）

事实基础：现有 `configs/shadow.lua` 默认 `mode="csm"`；`evssm` 一档已能跑通（本轮实测），已知历史：
`docs/evssm_plan.md` §6 / `docs/shadow_routes_plan.md` §5.2（半影/变黑度权衡、薄物体 mip 稀释、
太阳角 0.53° 下物理半影 < 1 纹素靠 `min_footprint_texels=16` 补软度、O(1) 成本）。

- **B1 评估**：在村庄多机位（尤其 `plaza` 阴影接触、`tree_closeup` 细枝、`chapel` 大面影、
  `bridge_river` 桥洞）+ bistro 交付机位对比 `evssm` / `csm`：
  - 画质：树/栅栏/窗棂等细杆在 EVSSM 下是否被 mip 稀释丢影（必要时扫
    `min_footprint_texels` 8/12/16 与 `sun_degrees`，同时盯“本影被冲淡”上限）；
  - 稳定性：静态机位 `--start-frame 64` 连跑；相机平移时阴影不泳动/不闪烁（含时间序列）；
  - 成本：profiler 读 `shadow` 与图外 moments/mip 增量（历史 ~+0.34ms，量具按当前构建重测）。
- **B2 转正**：若 B1 通过，翻 `configs/shadow.lua` 的默认 `mode="evssm"`（以及必要时
  `evssm.*` 出厂值），保留 `csm` 作为消融/回退档；同步更新依赖默认值的单测字面量、重立交付截图锚、
  更新相关文档记录。若细杆问题不可接受，则结论写成“EVSSM 留在可选档”，**不要**为了转正
  用 IZB 混接（IZB 已知结构性缺陷仍默认关）。
- 现成护栏：`just imgqa shadow-softness` / `shadow-kernel-scale`；补村庄合成测试场景（细杆 + 大面半影）
  或直接复用多机位 + `imgqa` 的差分/区域读数。

### C. ReSTIR 动态降噪（P0/P1，重点，不许只看静态图）

**现状（读自 `docs/denoiser_completion_plan.md` / `git:docs/denoise_shape_plan.md`）**：
- ReSTIR（`rtgi.realtime=true`）是当前交付默认 GI；`denoise_shape=true` 的自研尾（**不是** NVIDIA NRD，
  vendor 路径已删）静态观感可用，但**运动下**的验证/机制仍欠账：历史遗留问题包括
  legacy à-trous 尾在推拉下“纯扭曲噪点”；自研尾当前重投影用整体 velocity（相机/自旋/渲染原点差，
  `aa=taa`/`off` 时 `velocity.object_motion` 默认关 → 无逐物体运动矢量）、`M4` 一致性加权双线性重投影
  需按粗糙度/镜面权门控（湿石板/自发光反而 +7–13% lag）、时间窗/双速历史（slow=12/fast=6/clip=2）、
  推拉 lag vs 噪声的权衡；历史上大量“单刀改善静态、运动回退”的记录。
- 现有运动量具不是为村庄/水面准备的全套：`imgqa rtgi-dolly`（推拉逐档）、`imgqa rtgi-motion`
  （逐帧时域残差/尖峰）、`imgqa temporal-tail --motion step --denoise --camera doorframe`
  （鬼影尾长）、`imgqa diffblock`/`diffstruct`；运动激励用户已定 = **相机前后推移（dolly）**，
  不是纯偏航（纯旋转无视差，测不出鬼影/滞后）。注意这些工具有机位/尺度/帧锚约束
  （见 completion plan §2 / denoise_shape_plan §6.1.0.5），别照抄旧命令参数到村庄。

**工作项**：
- **C1 村庄多机位运动激励测试**：在 §4.A2 的多机位里建立运动测试（dolly 前后、横向 truck、纯 yaw 各一条；
  至少 `plaza`（广场纵深/近景）、`tree_closeup`（细枝叶高频）、`bridge_river`（水面/桥洞遮挡）三机位），
  帧驱动（`--start-frame` 绝对帧、相机位移为帧号纯函数，可复现）。同时测静态参考，记录地板
  （同构建 A/A、同帧）。
- **C2 机制/正确性收口**：
  1. **默认尾与配置**：确认 `rtgi.realtime` 与 `denoise_shape` / `denoise_split_tail` 出厂默认组合
     没有“打开 ReSTIR 却落到 bad 尾”的路径；`configs/runtime.lua` 与 `runtime_config` 默认一致。
  2. **重投影/历史**：按材质（粗糙度/镜面权）给一致性加权重投影做门控或退回流；逐物体运动矢量：
     `velocity.object_motion` 与 `aa` 的蕴含关系要覆盖动态物体场景（村庄目前静态摆件，移动实体出现时
     不能静默无 MV）；渲染原点 rebase / 相机运动下的 MV 口径回归（先例见 `docs/还债总账.md` 相对坐标批）。
  3. **历史与噪声**：慢/快历史帽、clamp-to-fast、`confidence_extra` 等出厂值用村庄运动激励测试重测；
     避免把“安静”建立在吃细节/lag 上；对推拉往返（进场/出场）检查残留拖影。
  4. **关联面**：ReSTIR 的 GI 输入先依赖 A1 时序修复；RTAO/TAA 与本尾的交互（`taa` 的 velocity
     与 denoise 的 motion 同源）、SSR/水面的时域稳定性（水面是后处理，别把动态波纹写进 GI 历史）。
- **C3 验收（机检 + 目检，成对）**：
  - 机检：用现有 `rtgi-dolly` 的 `lag/signal`（逐像素归一化）、`rtgi-motion` 的逐帧残差/尖峰/边宽；
    每一项先跑 A/A 地板自检；不把 SSIM 当画质判据；任何一列改善不算数，必须静态读数不退化 +
    运动列改善（成对证明）。
  - 目检：按 §5 把运动序列（或关键帧拼图）与静态参考并排看；重点看：遮挡边缘拖影、亮面/湿面
    残留块、树叶/细杆闪烁、水边/倒影区色块；目检发现而机检不敏感 → 补量具，反之亦然。
  - 结果记入本计划 §7 与 `docs/denoiser_completion_plan.md`（若动机制/默认）并更新相关锚。

### D. SSR 正确性审计与修复（P1，和 E 协同）

现状：`ssr_trace.frag.slang`（半分辨率 DDA）+ `ssr_apply.frag.slang`（全分辨率金角螺旋模糊）
都已在；本轮对齐档实测 **SSR 开/关差分 15 px（0.002%）**，原因在可作用域为空，不是 shader 挂掉。
已有文档记录的已知点：`docs/phase15_plan.md`（§3.2/§3.5/§3.6）、`docs/还债总账.md`
（债-171 半分辨率读 G-buffer 偏差、债-145 env 预滤波 LOD 标定、债-77 时域 SSR、债-79 bloom 次序）。

按“先正确、再有面、再美化”拆：

- **D1 正确性修复（不依赖水面）**
  1. **半分辨率采样口径**：`ssr_trace` 以半分辨率左上纹素 `int2(pos)*2` 读 G-buffer/position/depth，
     且 `sampleAlong` 用连续 `uv` 查近邻纹素深度后拿连续 uv 重建世界点（`worldFromDepth(uv,d)`）；
     边缘会混合前景/背景（债-171 记录的 462 px/2.1% 偏差）。统一为精确纹素中心采样/重建，
     加一个全分辨率参考对拍的单元测试场景（同像素同 roughness 的解析场景）。
  2. **IBL specular 替换口径统一**：trace 里重算的 `iblSpec` 与 `pbr.shadeAmbient` 目前只在
     基础 PBR 路径全对齐；clearcoat/sheen 的额外 env 项、植被/光源类归零未跟；要么抽公共函数
     （建议 Slang 里抽共享实现，禁止第二份算式），要么门控外显式排除，别留“目前场景恰好遇不到”。
  3. **透明/不透明边界**：当前 SSR 在 transparent 之后执行，trace 读的 `scene_hdr` 含透明混合结果，
     但 G-buffer/深度只有不透明。建议改成“不透明反射源副本”（或把 SSR 插到 transparent 之前、
     透明之后只做合成），让反射/替换都只看不透明场景；透明表面（玻璃）的反射另由 transparent 侧
     接（可后置 P2）。
  4. **DDA/厚度/偏移按村庄场景标定并加测试**：`thickness_px=12`、`bias_px=0.6`、`max_distance_radii=0.52`
     是 bistro 标定值；用村庄尺度（32 m 场景）做凸包/镜面测试复测，并修复已有 1.47% 两端行带漏检
     （如果它在新场景可见）。把“反射位置”做成闭式投影判据（水/镜面面片几何位置已知）。
  5. **伪影治理**：SSR 结果有 ~400–500 px 进程级 run-to-run 漂移（DDA 边界翻转）；
     评估是否加一致性/确定性处理（固定采样序列/边界钳制）或接受为噪声带；HDR firefly 加安全
     钳制（先测是否真的有），半分辨率格保持确定性。
  6. **性能**：记录 SSR 两 pass 的 GPU 时间（历史 bistro 720p ≈ 0.123ms；村庄应更低），
     作为后续质量提升（全分辨率、更多 tap、时域）的预算依据。
- **D2 让 SSR 在村庄“有面可反”**
  - 现状村庄 dry roughness 0.72–0.95，全部过不了 `rough_full/cutoff`（0.15/0.40），
    `wet.strength=0` 且湿面门控语义是“已经粗糙度低才算湿”，对干石头不会生效；
    玻璃走透明、水不在 G-buffer。故 SSR 观感只能来自：
    - **水面**：见 E（复用 trace 或独立反射 pass）；
    - **玻璃/灯罩**：transparent 前向或透明专用反射（P2）；
    - **湿/抛光表面**：若要做雨后石板/湿屋顶，需要新的 wetness 来源（资产 roughness 标定或
      独立 wetness 通道/噪声掩码），不要把干石头靠调低 roughness 硬凑。
  - 给出明确的 SSR 覆盖读数：目标表面像元中 SSR 命中率 ≥ 某阈值（参考 `docs/phase15_plan.md` §1.1
    的“命中率 = 开关差分/过门控光滑面”口径），并把该读数做成常驻工具别靠手算。

### E. 水面 W4/v2 与后处理链整合（P1，本轮重点之二）

现状（`kdx/shaders/water.comp.slang`、`render_graph_feature_compiler_plans_water.cppm`）：
- 屏幕空间 compute pass，从 depth 求视线与 `y=level` 水平面交点，只允许在相机上方；
- **互斥** `aa.taa` / `aa.fsr` / `ssr` / `ao_apply`（plan 里硬拒绝）→ 开了水面就不能用 TAA/SSR；
- 折射 = 全分辨率 scene color 整数像素偏移；反射 = 常量色乘竖直梯度（无 SSR/平面反射/太阳高光）；
- 波纹时间恒 0；泡沫仅深度阈值；无水体边界掩码：地图边缘与低于水位的侧壁/地形边缘被当作水
  （截图显眼的亮蓝圈）；不写深度/无法进入 G-buffer；无 TAA reactive mask。

分批：

- **E1 解除链互斥（结构性，先做）**
  - 目标：water 与 `TAA/FSR/SSR/ao_apply` 可同时开启，不再拒绝。
    - 建议顺序：`… → SSR → TAA/FSR → ao_apply → water → tonemap`（water 读 tonemap 当前色输入，
      即 `taa_out / ao_applied / ssr_applied / scene_hdr` 按链解析，而不是硬写 `scene_hdr`）；
      水面渲染在 TAA 之后 = 水面不产生历史拖影（水波是逐帧变化的，没有速度场，v0 也有同样
      不能进 TAA 的结论）；代价是水面本身不受 TAA 抗锯齿，后续如需要再加 reactive mask 另议。
    - 需要改：`render_graph_feature_compiler_plans_water.cppm`（去掉互斥、按 tonemap 动态色输入接线）、catalog 边、
      相应测试；并验证 FSR 外部消费者/upscale 与 water 的先后（FSR 在 tonemap 外部读取，要保证
      它读的是 water 之后的最终色或把水安排在 FSR 之后，逐档冒烟）。
  - 验收矩阵：water+aa=off / taa / fsr；water+ssr；water+rtgi/rtao；water+contact/point shadows；
    各 `just smoke --sync` errors=0；静态帧确定性（wave time 按帧号）；**并进 §4.C 的相机运动测试**
    （水波随时间 + 相机推拉时无鬼影/闪烁）。
- **E2 水面边界/折射/吸收正确性（先“不假”）**
  - **水体掩码**：不再用无限水平面；用显式水体范围（地块/河道掩码纹理或由地形资产导出的 water
    mask，配合 d≥0 的车削/深度测试），只在陆地/河床低于水位且在掩码内时合成水；直接修掉地图
    边缘亮蓝圈与侧壁当水问题。
  - **折射**：改采不包含水自身的低分辨率场景色副本（或全分辨率但确保无反馈）、按法线/深度缩放
    屏幕偏移、对偏移后的深度做有效性检查（防把前景物体折进水里）；线性过滤而非整数 Load。
  - **软岸线**：用水下距离/深度差做平滑过渡（已有 foam 参数可复用/扩展），岸线不硬切。
  - **吸收/散射**：Beer–Lambert 分通道吸收 + 浅/深水色按深度插值；确认浅水河床可见、深水才偏暗。
  - **相机低于水面**：正式定义行为（全屏水下滤镜或禁止），不留“简单分支不保证”。
- **E3 反射与高光（把“水像水”补上）**（2026-12-19 已落地：共享 SSR 求交 + 预滤波环境 cubemap + 主方向光 GGX + 多频帧号确定性波纹，夜景水面痤疮与桥反射修复；读数见 §7/§8）
  - **场景反射**：复用 SSR 的 DDA trace（建议把 `ssr_trace` 的射线-深度求交抽成共享 Slang 模块，
    禁止复制第二份实现），从水面点按法线反射方向在深度图/场景色副本上求交；未命中回落
    预滤波环境 cubemap（按水面 roughness），命中给真实建筑/树/天空倒影；
  - **Fresnel**：F0≈0.02 的 Schlick，按 N·V 混合折射色与反射色（掠射角镜面更强）；
  - **太阳镜面高光**：水面法线接入 GGX 直接高光（太阳方向/颜色来自 SceneLight），给出波光；
  - **波纹**：`waveSpeed` 接确定性帧时间（帧号纯函数，自动截图可复现；交互实时播放）；两层/多频
    波叠加或法线贴图，法线同时驱动折射偏移、反射与高光；按需求补法线强度/波长/流向参数。
  - 验收：设定镜面/桥洞倒影的闭式几何投影（反射像位置 = 相机关于水面平面的镜像投影），
    用 `imgqa` 或脚本核算命中像素位置；开关对比有可见倒影/高光/菲涅尔梯度；多机位（尤其
    `bridge_river`/`plaza`）对比 Cycles 参考；水面帧驱动确定性哈希在固定 `--start-frame` 下一致；
    与 Cycles water 参考对比不要求像素一致，要求透射/反射/岸线性质一致。
  - **2026-12-19 夜景目检归因（先记原因，同日晚 E3 修复已落地并验收，见 §7）**：复现 = 夜景派生配置副本
    （`preview_config_aligned_night` + 可选 `rtgi.emissive_bake/scale`）、1920×1080、
    `--start-frame 64`；截图 `build/kdx/screenshots/wd_*.png`，副本在 `/tmp/opencode/water_diag/`
    （均不入库）。目检红框里的“水面痤疮”不是单一来源，拆成三项：
    - ① **亮白颗粒斑 = 河床材质在月光下的镜面高光/法线贴图混叠，不是水着色器**：
      `water.enabled=false` 同画面河床上已有同一片白色颗粒斑（`wd_user_off`）；把月光关掉后
      斑块消失（须同时改 `scene.lua` 的 `lights[0]` 与 `data/cell_map.lua` 的
      `style.light.intensity`；只改前者整图仅 max 1 LSB 差分 = doc.style 覆盖未生效）。
      非实时 GI 噪声：`rtgi.realtime=false`（关 denoise）烘焙臂与实时臂该区域平均差仅
      0.30/0.15/0.05；非 SSR/TAA/AO：`ssr.enabled=false` 整图 0 差、`aa=off` 与
      `ao.strength=0`/`ssao` 斑块仍在。河床材质 `M_RiverMud` 的 ORM 实测
      roughness≈0.42（G≈106/255）、metallic=0、normal map scale=0.7，直射月光 GGX 在
      法线贴图上产生 sparkle；水体透明时它被水色叠加/染蓝，看起来像水面长痘。
    - ② **水面上的蓝/暗椭圆大斑 = 水面自身反射项**：`water.comp.slang` 只用两条正弦波
      （夜档 `wave_scale=2.8`/`normal_strength=0.12`）算法线，反射取
      `irradianceSH(R) * envIntensity / π`（SH9 低频天空）并随 Schlick Fresnel 与水体色混合；
      法线起伏让高 Fresnel 区偏蓝天空反射、低 Fresnel 区露出水体色/河床，形成规则椭圆斑。
      证据：`data/cell_map.lua` 的 `style.environment.intensity=0` + `scene.lua` 环境强度改 0
      后椭圆变成纯黑（证明它来自天空反射项）；`normal_strength=0` 椭圆消失（这正是“调某个
      水面参数能缓解”的那枚）但①的亮斑仍在；`absorption_distance=80` 水体不透明后只剩椭圆
      （证明椭圆不是河床纹理）；`refraction=0` 与开档在该区域平均差仅 0.13/0.15/0.21、max 15，
      折射不是主因。
    - ③ **桥洞/近岸细碎麻点 = 高透明水体把河床纹理（含 12 处 waterweed）透上来**：
      夜档 `absorption_color={0.55,0.22,0.10}`、`absorption_distance=3.0`，shader 里
      `trans = exp(-absorption.rgb * waterDepth * absorption_distance)` 对绿/蓝吸收弱，
      浅水/掠射处 `trans` 仍高，`behind * trans` 直接把 `M_RiverMud` 粗纹理和水草细节带出，
      再叠 `refraction=0.008`（≤16px 偏移）晃动成“水面麻点”；调大 `absorption_distance` /
      调潜水色能遮掉但会同时抹掉真实水体感。不透明水区逐行像素是 1 LSB 平滑梯度，说明水
      shader 自身没有 dither/随机噪声。
    - **桥反射缺失 = 结构上未实现，不是参数问题**：`water.comp.slang` 的反射分支只读
      `irradianceSH(R)`（环境缺失时回落 `reflection_color` 常量），没有任何“沿反射方向在场景
      色/深度上求交”的路径，也没有环境 cubemap 采样，因此桥/房屋/灯不可能出现在水里。现有
      SSR（`ssr_trace.frag` + `ssr_apply.frag`）是 deferred-only：只对 G-buffer roughness
      `< rough_cutoff=0.40` 的光滑面 march（村庄地表 roughness 0.72–0.95 全不通过），且水
      不写 G-buffer/深度、water pass 在 TAA/SSR 之后读场景色，所以 `ssr.enabled` 开关在夜档
      整图 0 差（max 1 LSB），与 §7 记录的 15 px / 0.002% 同因。
    - **E3 落地要点（由归因更新）**：把 `ssr_trace` 的 DDA/深度求交抽成共享 Slang 模块供水
      pass 复用（禁止复制第二份实现）；水面从交点 S 按反射方向 trace 全分辨率 depth/场景色
      （与 `worldFromDepth` 同用抖动后 `sceneSsr.viewProj`，hit 取真实桥/建筑/灯颜色），未命中
      回落预滤波环境 cubemap（按 roughness 选 mip，而非 SH9 辐照度）；`WaterPass` 需补
      `sceneSsr`（binding 31）与 env cubemap/sky sampler 映射（当前只映射 22/27/53；compute
      映射当前只走 resource heap，需补 sampler heap 槽或等价路径）；Fresnel 已有 F0≈0.02
      Schlick 可复用，另补主方向光 GGX 高光与多频/帧号确定性波纹。河床 sparkle 的根治还要
      单独处理法线贴图镜面抗锯齿或水体散射/吸收标定——单靠水参数只能缓解、不能根除。
    - **2026-12-19 E3 已落地（主 agent 实现与验收）**：已落共享 `kdx/shaders/ssr_trace.slang`
      给 SSR trace 与水面共用；`WaterPass` 补 `sceneSsr`/`lightArray`/env cubemap + sky sampler
      映射；`water.comp.slang` 改用预滤波环境 cubemap（roughness 选 mip）+ 屏幕空间反射命中
      混合 + `pbr::shadeLight` 主方向光 GGX + 四频帧号确定性波纹；折射微扩散 + 水下场景色
      `trans²` 压制河床 sparkle；`roughness`/`reflection_gain` 入 WaterTuning（默认 0.08/20，
      写 `reflection.w`/`absorption.w`，256B 区块不变）。夜档 1920×1080 `--start-frame 64`：
      旧椭圆大斑消失、河面暗蓝反射、桥下可见石桥倒影；水面帧驱动确定性哈希两跑一致、帧 65
      与帧 64 有波纹差分；详细读数与残留见 §7 P1-E3 条。
- **E4 水体对象/编辑语义（P2，可延后）**
  - 债-228：当前 `water` 是全局单块水平面；要做多水体/河流流向/编辑器点选时再把水体变成 doc
    实体（边界/水位/流向/参数），渲染侧按水体生成 mask/平面；本轮不做。

### F. 色调、天空与曝光收口（P1，小步）

- **F1 色调映射**：当前 `tonemap.frag.slang` 固定 Narkowicz ACES（高饱和、暗部压得重），Cycles 是 AgX
  Medium High Contrast。建议加一个可选曲线（实现 AgX 或更温和的 filmic，默认仍 ACES 保红线；
  通过配置选档）并在村庄多机位对比：看亮度分布/p50/p90 与过曝/死黑率，而非只看像不像。对齐档
  还可把曝光从 1.0 提到标定值（当前仍比 Cycles 偏暗）。
- **F2 环境/天空**：把 `sky/village_sky.hdr` 与生成脚本纳入资产交付（并写入预览配置的基线与
  cell_map style，保持两处同值）；`cell_style` 运行期更换环境来源时同步失效/重烘 RTGI 天空表
  （与 A1 同批考虑）。长期可选：引擎侧支持简单解析天空模型或环境生成工具，减少外部 HDR 依赖。
- **F3 其它光照项**：contact_shadow rt / point_shadows rt 依赖 A1 的 TLAS 时机；确认村庄里 RT 接触
  阴影不会引入白缝/黑斑；`ao.strength=0.5` 的 SSAO 在 rtao 档已不生效，保留默认 RAO 即可。

### G. 观感增益（P2，主链稳定后）

- **G1 bloom / 自发光**：给灯罩（`M_LampGlow`）、彩窗、炉火加辉光；先修 `light.frag` 里光源类自发光
  被压 1/4 的已知问题（债-131，透明同族同步），再定 bloom 与 TAA/FSR 的先后（债-79 ✅ 2026-12-29）。（2026-12-19 P2-H3 已落地可选 `bloom` 后处理链：默认关、夜景派生档显式开启；TAA/FSR 先后已收口 = bloom 在 tonemap 前、FSR 读 `bloom_out`；债-131 默认电平未翻，见 §8 边界）
  自发光参与照明与夜景光源体系见 §4.H（夜景照明体系，P2-H 必做）。
- **G2 透射 v1 → v2**：玻璃窗现在是已打光成片副本 × Beer–Lambert，无折射位移/模糊；后续做屏幕
  空间折射偏移、粗糙玻璃模糊、薄壳厚度；与 E2 的折射实现共享思路。
- **G3 材质细节**：ORM 的 R（AO）通道是否施加；植被透光近似（夏天树叶）；透射/体积参数；
  高光抗锯齿（normalFiltering 已有）；纹理采样（BC7/BC5 已有全 mip + 16×anisotropy，不是瓶颈）。
- **G4 性能**：给对齐档出 per-pass GPU 时间表（EVSSM、TAA、SSR、RTGI 尾、RTAO、水体），
  确认质量提升不把 1280×720 推离实时预算；超预算按 pass 削减而不是砍状态。

### H. 夜景照明体系（P2，明确要做；追加 2026-12-18 用户拍板）

**目标**：日景对齐档不退化，同时产出可用的夜景（村庄夜景 + Bistro 室内夜景）：
灯是光源而不只是亮点，暗部有层次不死黑，RTGI 开/关都能随夜环境能量正确变暗，夜景动态推拉
下 ReSTIR 不拖影/不把夜灯抹成色块。**债-195 在本包收口**（不再列为暂缓）。

现状事实（`docs/还债总账.md` 债-195 / 债-131、`docs/点光阴影_plan.md`、`docs/场景档_plan.md`）：
- **RTGI 能量解耦（债-195 根因①）**：体探针/网格烘焙把命中面当“常数发射面”= 命中实例的
  `baseColorFactor`（启动日志实测 1591/1591 纯白）⟹ GI 项几乎不随太阳/环境能量变。
  实测：夜景下太阳 0.05、ambient 0.005、曝光 4.0，**RTGI 关**是正常夜景（纯黑 57.3%，三盏灯可见）；
  **RTGI 开**即使把 scene light/environment 都清 0，画面仍是白天亮度（p50=96.7/99.2，纯黑 0.15%）。
  天空表本身对该夜空的平均辐亮度是对的（0.00336）；`projectFacesSH9` 在 2048² 六面面上还有
  立体角累加漂移（Σw 12.2176 vs 4π，512² 无碍）。
- **光源种类**：Bistro 室内已有显式 `lights` 数组点光（灯开/关 A/B = 730,288 px / 79.241%），
  点光 RT 硬影已通（`shadow.point_shadows="rt"`，门开/门关 A/B = 40.383%，SSIM 0.9211）；
  但软影/PCF 与透明段未接，自发光面仍不参与 GI/照明（`light.frag` 的 ×0.25 只是电平）。
- **资产与配置**：已有夜天空 `assets/env/night_sky_2k.hdr`、`qa/configs/rtgi_night/`；
  Bistro 官方夜景配方是自发光 ×1000 + 折射（当前入库 baseline 的 5 个自发光材质 strength=1.0），
  六面天空→等距柱状映射 = Vulkan 层序 (+X,−X,+Y,−Y,+Z,−Z)，nightSky 对应 1→+X,2→+Z,3→−X,4→−Z,5→+Y,6→−Y。
- **交互项**：`rtgi_night` 只覆盖到“RTGI 关的正常夜景”；夜景与 ReSTIR 动态噪声（§4.C）、
  bloom/自发光电平（§4.G1）、水面/反射（§4.E，灯在水面的倒影高光）、点光阴影软硬（§4.H2）耦合。

工作项：

- **H1 夜景基线档与多机位取景**
  - 建夜景对齐档（资产侧配置，不覆盖日景对齐档）：`preview_config_aligned_night/`（村庄：
    沿用对齐档后处理链，环境换夜天空 HDR，太阳降到夜景档位/可关，灯/点光与曝光按夜景单独标定；
    AA/SSR/水面按 §4.A2 与 §4.E 的链状态配置）。（原 `rtgi.enabled=false` 夜景基线臂已不可构造：
    RT 恒前置，`rtgi.enabled` 键已删。）
  - Bistro 室内夜景档复用现有 `configs/scenes/bistro_interior.lua` + `qa/configs/rtgi_night` 的
    夜天空/点光方法，补一张 `aligned_night` 对照图。
  - 多机位：村庄夜景至少拍 `plaza` / `chapel` / `windmill` / `bridge_river` / `tree_closeup`
    5 机位（`overview` 仅 sanity）；机位参数来源保持单一真相源（先做 §4.A2 的机位脚本/配置）。
  - 出图前先跑 RTGI 关/开两臂，确认复现债-195 的“白天亮度”症状作为阳性锚（修复前红、修复后绿）。
- **H2 RTGI 夜景能量解耦与自发光参与照明（债-195 根因①②，先修正确性）**
  - **命中面/探针发射口径**：让体探针/网格/回退 SH9 的 GI 输入由实际入射光与材质决定，
    不再把 `baseColorFactor` 当常数发光；太阳/环境强度变为 0 时 GI 必须趋近 0，按档位打开时
    场景亮度单调响应。若要计入自发光，走真实材质 emissive 强度/颜色而不是把所有面标白。
  - **天空表/初始化**：夜天空 HDR 走与 A1 同一套环境/天空表生命周期（换 HDR 后失效重烘，不沿用
    日景天空表）；检查 `projectFacesSH9` 高分辨率六面累加漂移，若继续支持六面输入则修精度/护栏，
    否则配置只交付等距柱状 HDR 并在文档写清口径。
  - **自发光照明**：先给村庄灯罩/火炬/彩窗等发光体在资产 sidecar/标准 glTF 补显式点光或发光强度
    （优先标准 `KHR_materials_emissive_strength` + `lights`，不改引擎迁就资产）；再评估自发光面
    进入 GI/探针或屏幕空间注入，目标“灯亮且照亮周围墙面/地面”，不是只有灯罩像素亮。
  - **点光阴影/DI 硬度（用户 2026-12-19 追加重点）**：夜间最大观感毛病是“DI 太硬、光追阴影太硬”。
    审计并量化直接照明/Light DI 链路（点光线性衰减、`restir_di_*` 点光直出、`pbr.slang::shadeLights`、
    灯罩遮挡）与 `point_shadow.frag` 二值可见度 / `contact_shadow rt` 硬边；补软点光阴影
    （PCF/盘采样/灯半径半影，夜景档可配优先，默认改动与锚按授权记录）与更自然的距离/高光衰减，
    做灯开/关、点光阴影 off/rt/软档、DI 路径对照读数与目检；不要只靠 bloom 糊硬边。
    保留 `shadow.point_shadows` 门控与回退臂，透明段见 `docs/点光阴影_plan.md`。
    点光阴影模型与灯数量固定上限的专项工作包见 §4.I（先列计划，路线待定）。
  - **电平纪律**：债-131 的 ×0.25 仍是日景交付锚，不在本包顺手在全场景翻默认；若夜间需要
    更亮灯/更亮自发光，放到夜景档 sidecar/配置并给出独立读数，避免污染日景逐位基线。
- **H3 夜景观感：曝光/色调/bloom/水面/材质**（2026-12-19 已落地，读数与边界见 §7/§8）
  - 与 §4.F1 协同选夜景色调/曝光：夜档独立曝光标定，看纯黑率、p50/p90、饱和像素比例与暗部
    层次（暗部可辨材质而不抬成白天）；ACES/AgX 选择用同一多机位对比，不靠“调亮”掩盖。
  - G1 bloom：灯罩/彩窗/火光/月光有克制辉光（先测 halo 半径与灯芯不过曝），与 TAA/FSR 的
    先后已按债-79 收口（bloom 在 tonemap 前、FSR 读 `bloom_out`；残余 = FSR+bloom 运动/稳定性
    专项与输出分辨率 bloom，见 §8 边界）；不能让 bloom 把夜景整体抬灰。
  - 水面/湿面反射（依赖 §4.E3/§4.D）：夜景灯在水面的反射高光/倒影与波纹扰动可见且不闪烁；
    无 SSR 时至少 IBL 夜天空反射正确（不沿用日天空环境）。
  - 材质：暗色石头/木头/树叶在低照度下仍有层次；避免自发光/点光把局部炸白；透明玻璃/
    灯罩与水体透射在夜景下不变成黑块。
- **H4 夜景验收（机检 + 目检，成对）**（2026-12-19 已执行，读数与未覆盖项见 §7/§8）
  - **回归**：日景对齐档 6 机位读数不退化（§4.A3 基准）；`just smoke --sync` errors=0；
    改默认（若未来把夜景档/曲线翻默认）单独重立红线锚并写台账，不在本包夹带。
  - **机检**（`imgqa` 现有量具优先，缺算子补进 `tools/imgqa`；`--start-frame` 钉帧）：
    ① 能量耦合：太阳/环境 0/0.25/0.5/1.0 扫描，RTGI on/off 两臂的 mean/p50/p90、纯黑率与
      差分单调性——修复前复现“清 0 仍白天”，修复后 RTGI on 随能量变暗且无全屏死灰；
    ② 灯开/灯关 A/B（点光/自发光分别隔离）：影响域、p50/p90/饱和像素、点光阴影开关差；
    ③ 夜景多机位：黑位/过曝/暗部材质可辨度读数，与 Cycles/参考夜景并排看；
    ④ ReSTIR 动态（复用 §4.C 运动测试的夜景臂）：夜景 dolly/推拉与灯光变化下 `rtgi-dolly`/
      `rtgi-motion`/`temporal-tail --motion step --denoise` 的 lag/尖峰/拖影列不退化；
    ⑤ 水面/反射夜景：灯倒影/高光位置与闭式投影判据（若 §4.E3 已落）。
  - **目检**：按 §5 每机位原图 + 局部放大并排记录：灯是否照亮周围墙面/地面、灯罩发光不过曝、
    阴影方向/软硬、暗部层次、夜空不灰、水面倒影/高光、无块状色斑/闪烁。机检发现不了而目检
    看到的（如灯周围噪点/色斑）必须补成量具或阳性锚再收口。
  - **性能**：夜景新增点光阴影/bloom/自发光 GI 成本进 §4.G4 时间表，超预算按 pass 取舍。

---

### I. 点光源阴影模型与灯数量解耦（P2，用户 2026-12-19 追加；I1 已落地、I2 已落地 2026-12-21）

**立项时现状（P2-I I1 前，代码契约实测，已由 2026-12-19 I1 解除）**：当时渲染管线对点光数量的上限来自几处固定容器，不是物理或架构上的必然：
- 前向灯数组 `GpuLight[kMaxLights]` 固定 **8** 盏（`kdx/shaders/lights.slang` / `LightArrayBlock` 嵌在
  scene data 尾区 UBO 528B；`kdx/scene/scene_runtime/render_list_impl.cppm` 的 `fillLightData` 对 `index >= 8` 不落槽但计数
  封顶 = 静默截断；`kdx/base/config/scene_config_profile.cppm` 在 `lights.size() > 8` 时直接拒启动；
  `kdx/frame/debug/param_pages_impl.cppm` 也是 8 槽）；
- ReSTIR DI 独立灯 buffer 固定 **16** 盏（`kDiLightMaxLights`，`kdx/gfx/resources/vkresources_di_lights.cppm`）；
- 点光阴影可见度附件是单张 **RGBA8**，4 通道里通道 0 恒 1.0 留给太阳，实际最多 **3** 盏点光有阴影
  （`kdx/shaders/pbr.slang` 对 `i >= 4` 直接按可见度 1.0；`kdx/shaders/point_shadow.frag.slang` 只循环
  槽 1..3）；其余点光只有直接光、照穿遮挡；
- RTGI 命中面着色与探针网格烘焙读同一份 8 灯数组（`kdx/shaders/rtgi_hit_lighting.slang`、
  `kdx/gfx/backends/rtgi_bake.cppm` 的 `RtgiBakeInput::lights`）。

用户 2026-12-19 裁决：**理论上当前渲染管线不应该有点光源数量限制**；上限只应由显存/性能预算决定，不应是
3/8/16 这种写死的槽数。点光阴影具体走哪条路线（光追随机采样 + 时域/空域降噪或 PCSS 式遮挡搜索 vs 点光
阴影贴图/立方体图集 + PCF/PCSS）**本包先不拍板**，等标定读数后再选。

用户 2026-12-19 补充裁决：**性能不作为点光阴影模型选型的硬门槛**——后续可通过「部分 DI 走烘焙、
部分 DI 走实时」分担成本；更重要的是让灯与阴影接口能承接光追之外的其他光照模型（点光阴影贴图/PCSS、
烘焙光照等）以后继续补充，不因当前光追路径把模型固定死。I2 路线仍待低成本标定后选型；I1 不依赖
具体阴影实现，先把数据容量与可见度存储解耦。

工作项：

- **I1 灯数据与可见度的数量解耦（优先，独立于阴影模型路线）**
  - 灯数据改成运行期数量：用动态容量的 storage buffer（或等价 bindless 容器）承载 `GpuLight`，计数由场景/
    帧决定；移除 `kdx/base/config/scene_config_profile.cppm` 的 `lights.size() > 8` 启动拒绝与
    `kdx/scene/scene_runtime/render_list_impl.cppm` 的静默截断（超资源预算时显式报错/告警）；`kMaxLights` /
    `kDiLightMaxLights` 不再作为渲染语义上限（若保留编译期兜底，须只是资源上限并在配置/测试中显式说明）。
    前向/延迟/透明着色、RTGI 命中着色与烘焙、DI 路径、参数页与错误信息、反射生成物同步改为读动态计数；
    scene data 固定 UBO 布局变化对旧逐位校验值的影响单独列出。
  - 可见度按灯数量伸缩：替换 `pbr.slang::shadeLights` 的 `float4 pointVisibility` 通道打包（及
    `point_shadow` 单张 RGBA8 附件）；可见度存储容量随灯数/实际启用阴影的灯数分配（候选：按灯层/纹理数组/
    图集/存储纹理，或按灯 pass 累积；与 I2 的阴影路线选型一起定）。`point_shadows="off"` 的精确旁路与门关态
    逐位基准保持。
  - 验收：场景配置分别放 8/16/32 盏点光（含仅 3 盏与全部带阴影的臂）可加载运行、无截断/丢灯；每盏灯的
    亮灭 A/B 与阴影开关作用域可归因；超旧上限的夜景多灯场景有截图/读数；不作为默认交付场景，默认日景/
    校验值边界单独记录（若改 scene data 默认布局触及旧校验值，按授权记录旧/新值与影响面）。
  - **I1 已落地（2026-12-19）**：
    - 前向灯表 = `Resources` 运行期 `StructuredBuffer<GpuLight>`（binding 24；`ensureForwardLightBuffer` /
      `updateForwardLightBuffer` / `recordForwardLightCopy`，容量 = 场景灯数）；`fillLightData` 前向与 DI
      数组改 `std::vector<GpuLight>`（槽数 = `max(实体数, 最大 Light.index+1)`，重复 index 后写覆盖先写、
      空槽零辐亮度，无静默截断）；`FrameDrawList` 新增 `SceneHeaderBlock` 运行期元数据（头区 128→144B：
      `lightCount` @128 / `pointShadowWords` @132 / `renderWidth` @136 / `renderHeight` @140）。
    - DI 灯 buffer `ensureDiLightSlot(capacity)` 按场景灯数运行期分配（旧 16 槽固定容量删）；DI initial
      push `maxLights` 取 `Resources::diLightCapacity()`；超容量显式 Error 不截断。
    - RTGI 命中面着色/烘焙改读运行期灯 storage buffer（烘焙新增灯头 `SceneHeaderBlock` UBO 快照，
      binding 22+24）；`param_pages` 灯光页按实际存在的 `Light.index` 升序生成控件；
      `scene_config_profile` 的 `lights.size() > 8` 启动拒绝删除；反射 schema 删 `kMaxLights` /
      `kDiLightMaxLights` / `kSceneDataLightArrayBase` / `LightArrayBlock`。
    - 点光可见度 = `PointShadowWord { uint packed }` 运行期 storage buffer（binding 63）：`Resources` 按
      `extent × ceil(lightCapacity/4) × 4B` 分配（inactive 仅 16B 占位），resize 重分配并重写同槽描述符；
      `point_shadow.frag` 写端对全部灯打包（每 uint 4 盏灯 8-bit、尾字节 0xFF），`pbr.slang::shadeLights`
      读端按灯下标读取；`Renderer::pointShadowPassPre` 在 `point_shadow`/`light` pass 前发 WAR/RAW buffer
      屏障。`point_shadows="off"` / 无灯由 header `pointShadowWords=0` 精确旁路（不读 buffer、因子恒 1.0）；
      旧 RGBA8 颜色附件保留作图形态/调试观察，不再是消费源。
    - scene data 布局：移除旧尾区固定 8 槽灯数组区（528B）后下游区基址整体前移 768B；
      `kSceneDataHeaderBytes=144`、`kSceneDataMvpTableOffset=262656`、`kSceneDataDrawTableOffset=525056`、
      `kSceneDataTaaOffset=739072`、`kSceneDataSsrOffset=739328`、`kSceneDataClusterRangeOffset=739840`、
      `kSceneDataRtgiOffset=805632`、`kSceneDataObjectSkinOffset=805888`、`kSceneDataJointPaletteOffset=871680`、
      `kSceneDataWaterOffset=1003008`、`kSceneDataObjectMaterialExtOffset=1003264`、
      `kSceneDataTransmissionOffset=1265664`、`kSceneDataBytes=1265680`（旧值各 +768，旧
      `kSceneDataBytes=1266448`）；相关 `static_assert` 与单测同步，默认日景锚仍 `35a0a30d2c01cddd`（§7）。
- **I2 点光阴影模型升级（已落地 2026-12-21：两个后端都做——多 SSP RT + 点光 EVSSM 直接光/DI 阴影；近远/质量/预算策略交给编辑器数据策略，不写死；计划与实测 → `docs/I2_混合阴影_plan.md`）**
  - **I2 已落地**：`point_shadows` 五档 `off/rt/rt_ssp/evssm/hybrid`；`point_shadow_policy` 配置块 +
    `PointShadowPolicyBlock`(binding 73) / `PointShadowFaceBlock`(binding 74) scene data 契约，编辑器/配置可改
    后端、视深阈值、SSP、EVSSM 灯预算/面分辨率、per-light 覆盖；`rt_ssp` 与 `evssm` 两后端独立可用，
    `hybrid` 默认 preset 为近 `rt_ssp`(16 SSP)/远 `evssm`(4 灯×256 面、18m 分界)。前向/透明与 ReSTIR DI final
    共用统一可见度出口；`off`/`rt` 原版 SPV 与行为逐位不变。B50 夜景五档冒烟全 PASS `errors=0`；策略覆盖
    只改配置即切全 RT/全 EVSSM/阈值/8 灯预算；`imgqa motion-noise` 水井 FOCUS `swingMean/p95`：基线 `rt`
    0.00438/0.01589 → `rt_ssp` 0.00299/0.01130、`hybrid` 0.00299/0.01132、`evssm` 0.00430/0.01567。
    细节/像素差/边界读数 → `docs/I2_混合阴影_plan.md` §8。
  - 目标：消除当前 8 条固定射线（9 个亮度级）与小有效半径带来的硬半影/台阶感，让阴影过渡在夜景多机位
    和室内可辨、运动下稳定（无闪烁/拖影）；同时评估高光/衰减的自然度（delta 光 GGX、线性 `1−d/range`
    截断）。
  - 候选路线（不改默认、不在本包前置拍板，按读数 + 目检比较）：
    - (a) 继续光线追踪：随机旋转采样 + 更多样本 + 复用/新建时域或空间可见度降噪；PCSS 式 blocker 搜索按
      遮挡距离调半影宽度；更大有效发光半径 + 平滑衰减/环境补光配合；成本主要是噪声/时域稳定性、灯数量伸缩
      与测试；
    - (b) 点光阴影贴图：立方体 6 面/双抛物面 + 阴影图集 + PCF/PCSS，含光源视锥/图集管理、偏置与漏光/接缝、
      透明裁剪、自发光灯泡排除；与现有 CSM/EVSSM、渲染图/图资源申报和测试栈整合；
    - (c) 混合/分层：近场高精度 RT 软影 + 远场/多灯低精度或阴影图集，先给灯数预算和画质分级留接口。
  - 先做低成本归因实验（不改架构）：最终夜景档对比有效半径 0.5/1.0/1.5 m、8 条固定射线 vs 16–32 条旋转
    采样（+ 滤波）、衰减改为平方反比/平滑窗口、阴影区环境补光，局部放大并记录过渡宽度/亮度读数，区分
    「半影宽度」「采样级数」「衰减/材质硬边」各自贡献，再决定 I2 路线。
  - 验收：目标夜景机位阴影边缘过渡带宽/相邻像素梯度读数（用现有 `imgqa` 算子或补算子）较当前改善；多灯
    （接 I1）开启的容量与稳定性可运行、同帧重跑确定性/时域稳定性（运动推拉）满足现有纪律；不靠 bloom
    掩盖硬边。性能读数随灯数/采样数记录，但不作为选型硬门槛（用户 2026-12-19：可用部分 DI 烘焙/部分实时
    吸收，预留非光追光照模型后续接入）；接口上不假设阴影实现只有光追一种。
  - 依赖：I1 的灯数据/可见度容量（否则软阴影仍受 3 灯通道限制）、现有 `point_shadows` 门控与透明段/自发光
    约定、TAA/时域降噪基础设施；H3 的夜景色调/补光同步收口。

---

### J. 自发光发射面烘焙探针场（P2，2026-12-19 用户拍板走「烘焙进探针/光照数据」路线）

- **选型**：不在运行期把任意自发光网格当面积光、也不生成显式灯；启动期把材质 `emissive` 非零的图元
  按面积分层采成 `RtgiEmissiveSample`（每实例 ≤64、全场景 ≤2048；位置/法线在 RT 原点空间，色 =
  emissiveFactor × `KHR_materials_emissive_strength`），独立 compute
  `kdx/shaders/rtgi_emissive_probe.comp.slang` 对每探针求面积-辐亮度贡献 `L·Ω·Y_l(dir)` + TLAS 可见性，
  烘成与主网格同几何的独立 SH9 3D 纹理（`Resources::ensureRtgiEmissiveGridSlots` /
  `installRtgiEmissiveGridImages`，图像本体归 Resources 保活；light/transparent binding 64..72，避开
  0..63 既有槽）。主探针网格/`imgqa rtgi-grid` 闭式口径与旧 `rtgi_grid_*` 产物不动。
- **消费**：`light.frag` / `transparent.frag` 在 GI 之外叠加 `rtgiEmissiveDiffuse`（Lambert，
  rtao 档乘 `aoOnGi`），realtime ReSTIR 与 baked GI 两条路径都能吃到；独立于 ReSTIR 出射与主网格，
  不与显式点光结构互斥（美术可并用；需避免同一灯既给 emissive 又给点光导致双计）。
- **入口/控制**：`rtgi.emissive_bake`（默认 false；设备无 RT 能力 = 启动硬失败并点名）、`rtgi.emissive_scale`（默认 1.0，线性倍率，<0 在 shader 钳 0）、
  `rtgi.emissive_range`（默认 0 = 平方反比不截断；>0 丢弃超范围样本并在 [0,range] 乘
  `(1-(d/range)²)²` 平滑衰减）。材质 emissive 仍控制颜色与逐材质强度；门关 = 不采样 9 张占位图、
  零新烘焙命令/零纹理覆写，默认日景锚 `35a0a30d2c01cddd` 仍命中。
- **实测（夜景派生配置副本，1280×720，`--start-frame 64`，0 errors）**：
  - `cfg_off` vs `emissive_bake=true, scale=60`：日志 `rtgi: 自发光样本采集 14 盏发光实例 → 896 个发射面
    样本`、`rtgi: 自发光烘焙完成 emitters=896 / probes 1452/2048 非零 / 9×3D 16x8x16 纹理
    （binding 64..72，filterLinear=yes）`；差分 95580 px = 10.37%（off vs on 99.36% 变暗方向 → on
    更亮），线性亮度 mean=0.001412 / max=0.581954；`imgqa luma-stats` mean 14.50→15.37、
    p50 10.23→10.95、p95 45.68→50.78、纯黑 0.461%→0.425%、纯白 0%。
  - 倍率标定：`scale=20` 差分 72674 px=7.89%、p95 48.28；`scale=1` 只 21505 px=2.33%、mean +0.02
    → 物理单位下灯罩面积小（M_LampGlow 无 emissive 贴图），艺术上要可见需调 scale 或材质强度。
  - 两路径一致：baked 臂（`rtgi.realtime=false`，关 denoise 子键）off vs on 差分 95716 px=10.39%，
    方向/幅度与 realtime 一致；`range=6.0`（scale=60）非零探针降到 142/2048、相对 off 差分
    21382 px=2.32%、相对无 range 的 scale=60 有 92771 px=10.07% 变化（范围截断生效）。
  - 截图：`build/kdx/screenshots/p2em_{off,on,on_s20,on_s60,baked_off,baked_on,range_on}.png`；配置
    副本 `/tmp/opencode/emissive_accept/`（不入库；默认交付配置/默认场景/原夜景派生配置未改）。
- **边界/未做**：每材质独立 scale/range、运行期热改/重烘未做；粗 16×8×16 网格会把发光玻璃/
  灯罩抹成低频大块（依赖美术按材质强度/scale/range 收敛）；不覆盖「任意自发光运行期实时进 ReSTIR」
  ——以主烘焙探针场之外的独立探针数据落地。
- **2026-12-27 更新**：自发光采样补 `emissiveTexture`（CPU 按 UV 双线性采样，sRGB→线性后乘
  emissiveFactor；18/19 带贴图实例生效）；出厂 `configs/runtime.lua` 开启
  `rtgi.emissive_bake=true, emissive_scale=1500`；Bistro 室内移除六盏合成点光后由真实灯具 +
  窗外天光照明（anchor_int p50 105.1 / 纯黑 3.54%）。次级命中/探针烘焙直接光已补遮挡射线
  （透射面穿透），外景/室内双基线锚同步为 `a5eec76489e65eaf` / `281bf0a907204437`。
- **2026-12-27 补**：修复 `envIntensity` 漫反射天空漏乘并收敛到唯一入口——`buildSkyTableData`
  建表时由 `scaleSkyTableRadiance` 把强度乘进 `cells`/`unocc` SH 一次（体/镜面/表面三处建表同传），
  删除 `rtgi_probe_grid`/`restir_init` miss/`restir_resolve` NEE/`rtgi_specular_probe` 里的
  逐 shader 乘法与两个 push 的死 `envIntensity` 字段；自发光场辐照度接入 `restir_init`
  次级命中（`E_emissive` 并入 `rtgiHitRadiance`，binding 64..72 映射），灯具开始贡献一跳 GI；
  室内 sidecar env 20→2.0。关灯 A/B 实测：env=1 p50 0.4/纯黑 40.0% vs env=20 p50 48.0/2.17%
  （旧版只采到 ×1 天光）；新标定 pose3 74.7/2.60%、poseA 96.9/0.80%、poseB 103.8/0.85%、
  anchor_int 67.9/2.09%；双基线重锚 `38956f12536d388f` / `e6c439e652b0ffbd`。
  `rtgi_probe_grid`/`rtgi_specular_probe` push 随之 128B→124B / 124B→120B；测试新增
  `scaleSkyTableRadiance`、收敛单一消费点与自发光弹射源树契约。
- **2026-12-27 点光阴影接入**：`configs/shadow.lua` / `qa/configs/bistro_inner/shadow.lua`
  的 `point_shadows` 翻为 `rt_ssp`（多 SSP 光追）；场景档新增 `emissive_fixture_lights` /
  `rtgi_emissive_scale`，启动期从真实 emissive 图元自动导出 17 盏点光（`rtgi_fixture_light`），
  ownerSlot 写进 `GpuLight.params.w`，前向点光阴影与 DI final 候选循环跳过灯具自身实例；
  `rtgiHitRadiance` 跳过这类点光防与 `E_emissive` 双计。室内 scale=600（外景仍 1500，外景锚
  不变）；anchor_int p50 71.5 / 纯黑 2.863% / p95 232.8，anchor 更新代表值
  `44a854e84e55c18b`（DI 多灯下约 70 px/≤13 LSB 位漂移，旁证）。

---

## 5. 验收与读法（多机位 + imgqa 机检 + 原图目检；贯穿各批）

**全景只做 sanity，不作验收主图**（总览里看不出叶影、岸线、接触影、倒影位置等局部缺陷）。
主验收 = **Blender 同源参考机位多机位取景**：

| 机位（`scene_layout.CAMERAS` / `previews/*.png`） | 主要看什么 |
|---|---|
| `plaza` | 广场纵深：集市摊布/木桶/井/旅店；接触阴影、AO/GI 颜色溢出、材质层次 |
| `chapel` | 教堂正面与钟楼、彩窗/透射、沿街小屋；大面影、天空/轮廓、玻璃 |
| `windmill` | 圆塔/茅草/回廊/四帆；曲面法线与高光、曲线轮廓 AA、树影 |
| `bridge_river` | 桥洞遮挡、水面反射/折射/泡沫/岸线边界（本轮水面重点机位） |
| `tree_closeup` | 叶片/枝干近景：植被光照、细枝阴影（EVSSM 细杆）、贴图/法线细节 |
| `overview` | 只作整体曝光/构图 sanity，不出验收结论 |

每批固定流程：
1. **同机位出图**：对齐档 vs 改动档同机位、同 `--start-frame`（时域/ReSTIR 档必须钉帧），
   落 `build/kdx/screenshots/<批>/<cam>.png`；有时域/运动的另落 raw 附件与序列。
2. **imgqa 机检**：先用现有子命令按缺陷选（不要新写 /tmp 脚本，先查 `imgqa -h` / `imgqa args <cmd>`；
   缺算子就补进 `tools/imgqa`）：`switch`（影响域）、`diffstruct`/`diffblock`（结构对比度/块状）、
   `attribution`/`faces`（材质/几何归因）、`shadow-softness`/`shadow-kernel-scale`、
   `rtgi-dolly`/`rtgi-motion`/`temporal-tail --motion step --denoise`（ReSTIR 动态）、
   `ssim`（仅变化检测，不当画质判据）；每台量具先跑 selftest / A/A 地板。
   水面/反射类补闭式投影位置判据（反射像 = 相机关于平面的镜像投影；折射=河床特征点位置），
   SSR 命中率按“开关差分 ÷ 过门控光滑面像素”口径做常驻读数。
3. **目检**：机位原图（必要时局部裁切放大）与同机位 Cycles 参考并排看，逐项记录“过/不过 + 区域”；
   重点看表内列出的缺陷类型。目检与机检结论不一致时：先查量具是否对该缺陷敏感（补阳性锚点），
   再谈结论；两者都必须记录，不互相替代。
4. **回归纪律**：改动 shader/契约 `just reflect` + 提交生成物；`just smoke --sync` errors=0；
   改默认值（EVSSM 转正、tonemap 默认、SSR/water 默认）单独列“重立哪些锚”，写进
   `docs/还债总账.md` 红线块与受影响测试，不夹带。

---

## 6. 明确暂缓 / 不做

- 时域 SSR 去噪（债-77，触发条件=空间去噪后仍不可接受）。
- planar reflection（成本不划算，先 SSR/共享 trace）。
- 水体的后期处理（运动模糊/景深/体积光/厚雾；需求出现再立项）。
- 与 Blender 逐像素对齐（修完旋转后的参考图也只作观感参照；不追求逐像素）。

## 7. 本轮实测记录（2026-12-18，strixhalo-gentoo / 8060S / RADV）

- 对齐档（全后处理，水面关）`village_aligned_full.png`：PASS errors=0 warnings=9
  （警告=既有输入文件缺失/TANGENT 回退/meshlet 汇总/RTGI TLAS 对账，后者见 A1）。
  亮度（Rec.709 字节域）：mean 61.3 / p50 52.8 / p90 117.7；Cycles overview：mean 83.9 /
  p50 73.6 / p90 148.5；旧 Knodax：mean 68.1 / p50 53.7 / p90 138.3。
- SSR 开/关差分：15 px / 0.002%（max 13 LSB，mean 0.0008）。
- EVSSM vs CSM：175204 px / 19.011%（max 124 LSB，mean 2.108）。
- RTGI 烘焙先于 CellMap Apply：日志 TLAS 19:01:24.398 / grid 24.592 / ApplyReport 25.395；
  TLAS 对账残留 15.75（槽 217）。
- 本轮未修改仓库源码；资产目录新增 `preview_config_aligned/`、`preview_config_aligned_water/`、
  `sky/`；构建目录新增 `build/kdx/env/village_sky.hdr` 与 `build/kdx/screenshots/village_aligned_*.png`。
- **2026-12-18 P0-A1 已落地**（worker 实现 + 主 agent 复核）：CellMap 首版 doc 拆出
  `wireCellMapStartup` 在 `runRtgiStartupPasses` 之前就地应用（`main_scene_world.cppm`），
  `wireCellMapDrain` 只做试玩接线与后续帧首 drain；`cellStyleEnvSource` 统一启动期天空表三处
  来源（网格烘焙 / GT / 表面烘焙）到生效环境 HDR。对齐档启动日志顺序变为
  `cell_map: ApplyReport` → `TLAS 装配` → `grid bake`；`TLAS/光栅对账` 残差
  `1.575e+01 → 0.000e+00`（槽 217 的分叉告警消失），grid bake hits `144733→578614` /
  `206298→824483`（修复后烘的是摆放后的村庄）。验证：`just build` / `just test`
  （2039 cases / 374526 assertions）/ 对齐档 `smoke --sync` / `rtgi-gate-on` 默认锚
  `649ede97e5f6d2f7` 命中 / `velocity-check` / cell_map 探针与 env-style 哈希正反锚；
  `just checks --strict` 已随文档修正通过。残留：运行期烘焙后换 HDR 仍由 P6 冻结拒绝
  （留 §F2 重烘）；与 RT 无关的物理/阴影 proxy/meshlet 表仍在 doc 应用之前捕获（刻意最小面）。
- **2026-12-18 P0-A2 已落地**（worker 实现 + 主 agent 复核）：资产侧 scene_layout.py 新增
  `tree_camera/resolve_camera` 单一真相源（Blender 与 Knodax 共用），render_previews_blender.py
  在写 `rotation_euler` 前切 `rotation_mode="XYZ"`，6 张 Cycles 参考图已重渲（sha256 全变）；
  run_kdx_cameras.py（stdlib-only）逐机位调 smoke；`tools/smoke.py` 的 SSR/AA 期望改从
  staging 后的配置事实读回，并补自检（selftest 28 项通过）。对齐档 6 机位基准图落盘
  `build/kdx/screenshots/p0a2/<cam>.png`，每张 PASS errors=0、1280×720；p50/p95（Rec.709 字节域）：
  overview 51.1/134.0 · plaza 117.7/239.1 · chapel 146.5/240.1 · windmill 157.3/241.1 ·
  bridge_river 107.3/242.3 · tree_closeup 95.2/237.7（P0-B1 后对齐档 pin EVSSM foot=2 重拍）；
  同帧两次运行像素级稳定（个别 LSB 差）。
  已用 plaza 同机位并排目检 Knodax vs Cycles 参考图，构图/朝向一致。残留：`previews/stats.json`
  与 README 的旧亮度表未重算；smoke 的 FSR 参数期望仍只从旗标/--set 推。
- **2026-12-18 P0-B1 EVSSM 多机位评估完成（只读评估，57 次引擎运行全部 rc=0）**：
  - foot=16（旧出厂）vs CSM：村庄 5 机位变化像素 28.7–49.8%，tree_closeup 的细枝/灌木影、
    plaza 灯柱/摊棚杆影、windmill 树冠影几乎被 mip 稀释掉，本影变浅；bistro 影边变浅、变糊。
  - 低核宽扫描（tree_closeup）：foot 0/2/4/6/8/12/16 变化像素 14.7/17.6/24.5/30.9/37.2/45.5/49.8%，
    差分区厚度 p90 3.7/4.1/6.1/…/16.2 px；foot=2 细杆影/本影仍在、软度接近 CSM；foot=16
    太阳角项失效（0.53° vs 1.6° 0 px），foot=0–2 才承重。`sun_degrees=1.6°`+foot2 最接近
    Cycles 参考的柔影形态，但 1.6° 是资产艺术值、非物理 0.53°。
  - 稳定性：同帧重复 CSM plaza 逐字节同、EVSSM plaza 2 px / tree 1 px（≤1 亮度台阶）；
    `imgqa swim --evssm` 零位移失配 0/63835 PASS。成本：gpu.frame +0.58 ms（+4.4%），
    显存 +42.69 MiB。`imgqa shadow-softness` 全 PASS（带核比 3.19、覆盖率比 1.09）。
  - **建议**：EVSSM 留在可选档（不翻 `mode` 默认）；对齐档显式用 foot=2。
    评估与取舍记录见 §8；出厂默认仍 16（保 QA 软度门，见 §8 边界）。
- **2026-12-18 P0-C1 ReSTIR 村庄运动基线完成（只量不改算法）**：
  - 装置：资产侧 run_kdx_motion.py（stdlib-only，机位来自 scene_layout.py 单一真相源；生成逐机位
    配置副本到 `build/kdx/screenshots/p0c/configs/`，原对齐档未改）；`imgqa rtgi-dolly` 新增
    `--camera-pose`（spec 串解析 + 拒绝形态 selftest 1785 条）；`imgqa` 交付 profile 的 `headless`
    覆写从裸 find 改为只改未注释键行（原会把覆写打进 runtime.lua 头注释导致窗口 2800×1575，边宽列
    失效）；合成 profile 补 `sim.lua`（B1 已补一半，C1 用于 `imgqa` 多命令）。
  - 读数（plaza/tree_closeup/bridge_river/chapel；交付面）：推拉节奏 0.3 px/帧@目标深度、累计 ≈26%
    深度；`rtgi-motion` 推拉/静止边缘带本底同量级（plaza 15.37/13.95 · tree 17.45/17.46 · bridge
    12.49/13.41 · chapel 8.89/10.35），尖峰突出度 max/median ≤1.69、尖峰帧 0/15；`rtgi-dolly`
    （ref-warm 40 对齐抖动相位）lag/signal mean：plaza 0.0116 · tree **0.0193**（最高）· bridge
    0.0122 · chapel 0.0122；往返 Δ(b) max 0.0045–0.0178 LSB。
  - A/A 地板：同配置两跑进程交付面 changed 0–1 px（plaza/tree/bridge），chapel 静止 9/28/49 px
    （幅度 ≤1 LSB，薄散布末位漂移，非结构块；工具 8 px 地板会红，实际 meanD<0.001 LSB）。
  - 目检（关键帧原图）：三机位推拉序列无拖影/色块/纯扭曲噪点/大片糊，窗棂、时钟、灯柱、桥拱、
    细枝边缘干净；tree 滞后比最高是唯一机检弱信号。GI 链尾 `rtgi_diffuse_full` 在 tree 上 lag/signal
    ~0.099（交付面的 5 倍；该臂 G5 黑比例守卫红，仅线索不作结论）。
  - 残留：高速连续推拉（>0.3 px/帧）需要振荡/逐帧 RPC 装置；引擎无 `frame_truck`；`temporal-tail`
    未跑（机位表只认 bistro）；`velocity.object_motion` 在 aa=taa 下生效值 false（来源 aa 蕴含，
    本批不改）；chapel 静止 A/A 末位非确定性根因未定。
- **2026-12-18 P1-D1 SSR 正确性修复已落地（worker 实现 + 主 agent 复核）**：
  - `ssr_trace`：`sampleAlong` 重建改用实际采到的深度纹素中心 `(tp+0.5)/px`（不再用连续射线 uv），
    命中取色显式 `SampleLevel(0)`；IBL 相减改调 `pbr.slang::ambientSpecularOnly`（`shadeAmbient`
    diffuseWeight=0 的唯一共享算式，覆盖 clearcoat/sheen/植被归零/光源强制电介质）；新增
    binding 13 = G-buffer emissive（MaterialClass tag）、binding 54 对象材质扩展；unlit 早退。
    `ssr_apply` 模糊中心补 `+0.5/px` 相位对齐（泄漏 306→159 px）。
  - 图次序：`planSsr` 把 trace 插到 **transparent 之前**（无透明段回落消费者之前），apply 仍在
    消费者/tonemap 前；透明混合结果不被 trace 读入，透明自身反射留 D2；`tests/test_render_graph_feature_compiler`
    补 golden/反向用例。
  - 读数：ssr_rig 闭式几何测试场景覆盖率 99.4→99.5%、凸包外泄漏 346→306→159 px（仍 FAIL 但仅 4–5px 解析尾带，
    未改阈值）；两端行带漏检仅剩掠射端；bistro SSR 开/关 4577 px/0.50%（变暗 3099，max|Δ| 0.0352，
    dark-anchor PASS，SSR+sync errors=0）；村庄 SSR 开/关 6 px/0.001%（可反射面仍空，D2）；钉帧
    `--start-frame 100` bistro/ssr_rig 两进程逐位相同（未钉帧差 128029 px 来自帧相位）；SSR GPU
    耗时 bistro 0.133 ms / 村庄 0.0655 ms；97 个 SPV 与 HEAD 逐位一致、`rtgi-gate-on` 锚
    `649ede97e5f6d2f7` 命中；`just gates` 六步 rc=0（2040 cases / 389309 assertions）。
  - 残留：凸包外 159 px 泄漏（4–5 px 带）；透明覆盖像素仍按下方不透明面 G-buffer 门控/相减；
    透明表面自身反射归 P2；`ssr_apply` 相位口径未做更细上采样核；profiler CPU zone 名悬空字节
    （既有、独立项）。
- **2026-12-18 P1-E1 水面链接入后处理链完成（worker 实现 + 主 agent 复核）**：
  - `water` 目录边从 `before={aa.taa,aa.fsr,ssr,ao_apply}` 改为 `after={...}`；`planWater` 删互斥门，
    读 tonemap 当前色输入（`scene_hdr/ssr_applied/taa_out/ao_applied`）并 redirect 到 `water_out`；
    Lua `water_plan.lua` 与 C++ oracle 同步；`WaterPass` 色输入槽由装配层按同一图事实传入；
    `graphFsrColorInput` 增第五档 `water_out`（32 组合单测），`diagnostics.highlight` 补 `water.before`。
  - 验证：`tests/test_water_params` 同链正向矩阵 + 三档形状拒绝；`test_lua_graph_plan` Lua/C++ 落图等价；
    组合矩阵 water+aa off/TAA/FSR/SSR/rtgi-rtao/contact+point shadows 全部 `--sync` errors=0/hazard 0；
    钉帧 300 两跑逐位相同；`just test` 2046 cases 全绿、`lua-graph-api-check`/`just gates` 通过、
    出厂锚 `649ede97e5f6d2f7` 命中。产物 `build/kdx/screenshots/p1e1/`。
  - 边界：E2/E3（相机水下、边界掩码、折射/反射、Fresnel/太阳高光、帧号波纹）未做；`WaterPush.time`
    仍常量 0；运行期图编辑器改链时 WaterPass 色输入槽不重建会脱钩（与 ao_apply 同类，启动期矩阵已验）。
- **2026-12-19 P1-F1 色调映射可选曲线 + 曝光标定完成**：
  - 配置键 `runtime.lua` `tonemap = { curve = "aces" | "filmic" }`（新枚举 `TonemapCurve`，未知值
    fail-fast）；`tonemap.frag.slang` 新增自有 filmic（AgX-like：pivot 0.18 + γ=1.4 趾 + 合理
    长肩，逐通道去饱和；非标准 AgX、未抄 GPL 实现），SDR/scRGB 各一条特化 SPV；默认 aces 路径
    逐位不变（`rtgi-gate-on` 锚 `649ede97e5f6d2f7` 命中，ACES e1.0 六机位 p50/p95 与 p0a2 原值同）。
  - 六机位 × 曲线 × 曝光（1.0/1.25/1.5）读数与目检：推荐 **filmic + exposure 1.0**（对齐档
    均值与 Cycles 差 overview −4.1 / plaza −1.9 / chapel −1.3 / windmill −0.4 / bridge −1.5 /
    tree −3.0 字节，p95 差 ≤3，clip≥250 全 0；曝光 1.25/1.5 会把多机位均值顶到参考之上）。
  - 产物：资产新增派生配置 `preview_config_aligned_tone/`（仅 `runtime.lua` 与基线差一行
    `tonemap={curve="filmic"}`），原 `preview_config_aligned` 未动；图/日志/亮度 JSON 在
    `build/kdx/screenshots/p1f/`（终版 `p1f/final/`；`imgqa luma-stats` 新量具 + 自检 1804 条）。
  - `just reflect`、`just build`、`just test`（2049 cases）、`just tools-check`、`just checks --strict`、`just rtgi-gate-on`、`just gates`
    全绿；出厂默认保持 `aces` 不改锚。残留：p05 暗部仍偏高 10–22 字节（辐亮度/对比度差，非曲线
    单因）；overview 天空比参考暗（F2）；运行期换 HDR 重烘未做（A1/F2 残留）；scRGB×filmic 仅编译级。
- **2026-12-19 P1-E2 水面正确性修复完成（worker 实现 + 主 agent 复核）**：
  - `WaterParamsBlock` 尾区 96B→256B（仍填满 256B 对齐间隙，后续区基址不变）：`maskShapes[7]`
    世界 XZ 胶囊/圆盘并集 + `maskRadii/maskRadii2/maskParams`；配置键 `water.mask_feather` /
    `water.mask_shapes`（数组）；资产脚本 emit_water_mask.py 从 scene_layout.water_mask 生成并
    自检覆盖率 1.0000；`preview_config_aligned_water/runtime.lua` 写入 7 形状，新增
    `preview_config_aligned_water_full/`（对齐全链+水面）用于实机；原 `preview_config_aligned/` 未动。
  - `water.comp.slang`：掩码软边透传（修岛缘蓝圈）、折射按法线/水下深度缩放 + 上限 16px +
    手写双线性 + 折射深度有效性检查、Beer–Lambert 分通道吸收/smoothstep 浅深/软岸线泡沫、
    相机水下正式分支（掩码内逐像素路径吸收；掩码外恒等透传）、`refraction=0` 逐位旁路。
  - 读数：掩码开/关 overview 差分 11877 px=1.29%（11120 变亮 = 蓝圈被去掉，18 连通域全贴岛缘）；
    水开/关影响域 overview 2.34% / bridge_river 7.70%；折射 0 vs 默认 bridge_river 40776 px=4.42%；
    水下过滤 p50=31.2/p95=32.4；同帧两跑 PNG 逐位相同；水下掩码外与水面关逐位相同。
  - 验证：`just gates` 六步 rc=0（含锚 `649ede97e5f6d2f7`）；全链水档 `smoke --sync` errors=0/
    hazard 0；`qa/configs/water_proc` 空掩码仍 errors=0；`just test` 2050 例绿；`checks --strict`
    0 警告。产物 `build/kdx/screenshots/p1e2/`。
  - 残留：E3 反射仍常量色近似（无 SSR 场景反射/GGX 太阳高光/Fresnel 大改）、`push.time` 仍常量 0
    （未接帧号波纹）；水面不进 TAA（无 MV）；掩码容量 7、多水体/流向归 E4；掩码/折射/水下分支
    无设备端代数探针（仅图像 A/B）。
- **2026-12-19 P2-H1 夜景基线与 RTGI 能量解耦 + 可选软点光阴影完成（worker 实现 + 主 agent 复核）**：
  - **夜景基线档**：资产新增 `.../village_fantasy/preview_config_aligned_night/`（派生自 filmic 对齐档；夜天空
    `env/night_sky_2k.hdr`、环境强度 1.2、曝光 3.0、1 盏方向月光 + 3 盏灯柱点光：intensity 3 / range 10 /
    radius 0.5；`scene.lua` 顶层 light 的 direction/color/intensity 在 lights 非空时只作 ambient 源，月光本体
    是 `lights[0]` 的 type=0 条目）；仓库新增 `qa/configs/bistro_night/`（Wine 室内、2 吊灯 radius 0.35、
    点光阴影开，出图 `build/kdx/screenshots/p2h1_bistro_night_final_on.png` 与同名 `_off.png`）。出厂场景/默认
    配置仍为日景，一律未翻默认。
  - **RTGI 能量解耦（债-195 根因①）**：新增 `kdx/shaders/rtgi_hit_lighting.slang` 的 `rtgiHitRadiance`（唯一实现：
    `L_out = albedo × (E/π + ambient)`，`E = 环境 SH 辐照度×envIntensity + Σ灯 color×atten×max(N·L,0)`）；
    `kdx/shaders/restir_init.comp.slang` 与 `kdx/shaders/rtgi_probe_grid.comp.slang` 同调这一份，不再把命中实例
    baseColorFactor 当常数发光。ReSTIR init 新增 `sceneIrradiance`(27)/`lightArray`(24) 绑定，命中点经
    `rtSpaceToScene` 回渲染相对空间；探针网格烘焙改 push 光照值快照（84B）+ 独立 UBO 灯数组（启动期 scene data
    尚未写，不能绑；来源仍走 `fillLightData` 唯一换算点）；`kdx/gfx/backends/rtgi_bake.cppm` 等烘焙装配、
    `kdx/app/render_features/main_rtgi_boot.cppm`、`kdx/generated/` 生成物同步。
  - **能量耦合读数**（`qa/configs/rtgi_night`，第 64 帧，`imgqa luma-stats`，mean/p50/p95/纯黑）：
    RTGI 关正常夜光 4.13/2.86/11.03/9.62% 不变；RTGI 开（体探针）正常夜光修复前 **51.36/7.45/196.35/0.017%**
    → 修复后 **4.29/2.86/11.72/8.71%**；太阳+环境清 0 修复前 **47.29/0/188.49(p90)/69.17%** → 修复后
    **0/0/0/99.996%**；RTGI 开 ReSTIR 清 0 修复前 46.67/p90 184.85/190.63 → 修复后 0/0/0/99.456%。
    能量扫描（ReSTIR，sun×env = 0/0.25/0.5/1.0）：mean **0 → 5.08 → 6.51 → 9.30**、p50 0→3.79→5.73→6.44、
    p90 0→10.09→11.72→20.72，严格单调；修复前「清 0 仍白天」阳性对照红、修复后绿。
  - **DI/点光阴影硬度修复**（用户追加重点）：新增场景档键 `lights[].radius`（scene.lua 与场景档两解析路；
    `Light.radius` → `GpuLight.params.z`）；`kdx/shaders/point_shadow.frag.slang` 在 radius>0 时于灯球张开的
    锥内按黄金角圆盘取 **8** 条可见度射线平均（9 个亮度电平，4 条只有 5 级可见阶梯），radius=0 仍单条射线
    逐位不变。夜景档灯组收敛为 **1 方向月光（slot 0）+ 3 盏点光（slot 1..3）**：前向 `point_shadow` 只有
    槽 1..3 有点光阴影（RGBA8 通道 0 恒 1.0），原先 7 盏点光占槽 0..6 导致 4 盏无阴影穿墙泛光；软半影半径取
    0.5 m（艺术量，非灯泡物理尺寸）、range 10 收短灯池局部化、曝光 3.0 下夜景不再像泛光灯白天。读数：radius
    键缺失与基线 0 px 差；radius=0.15/0.30 相对基线 39.53%/46.05% 像素变；点光阴影 off vs rt 45.20% 像素变
    （off 时 99.7% 变化像素更亮，p50 54.3→78.7）；接触阴影 off vs rt 夜景 0 px（只乘定向光、月光 0.1）；
    `rtgi.di` 出厂 false，点光走前向 `shadeLights`（delta 光 GGX + 线性衰减），不是 ReSTIR DI。
  - **多机位夜景读数**（`build/kdx/screenshots/p2h1/night_final/`，p50/p95/纯黑，全部 PASS errors=0）：
    overview 7.4/32.9/0.80% · plaza 12.2/104.9/0.65% · chapel 8.3/79.2/0.52% · windmill 7.4/28.7/0.91% ·
    bridge_river 16.5/130.5/0.78% · tree_closeup 3.7/32.8/8.99%。Bistro 室内夜景 RTGI 开
    mean/p50/p95/黑 = 90.34/78.12/187.04/0.03%，关 = 60.22/48.19/—/17.09%（SSIM 0.5556 = 变化检测）。
    目检：灯池局部化并照亮桥面/土路/木桶/墙面，棚/柱/桶/木梁的投影有可见软过渡，灯罩不过曝、夜空深蓝不灰；
    tree_closeup 离灯最远、树近剪影是暗部层次最弱的一格；Bistro 开 RTGI 后吧台/酒瓶有间接补光与阴影层次。
  - **日景回归与校验值换代**：GI 口径修正使出厂 bistro 第 64 帧变化（旧校验图 mean/p50/p95 81.42/58.42/228.0 →
    85.80/59.69/228.0，纯白 0%，曝光带自动判过，SSIM 0.96705、27.07% 像素变、90% 变暗像素在变化集里）；
    `just rtgi-gate-on` 逐位校验值由 `649ede97e5f6d2f7` 换代 `35a0a30d2c01cddd`（`tools/rtgi_gate_on.py` 及
    相关注释同步；已记 §8 与 `docs/还债总账.md` 红线块）。村庄对齐档 6 机位 vs `build/kdx/screenshots/p1f/final`：
    p50 +1.0…+10.4、p05 +3…+10、p95 基本不动，SSIM 0.952…0.992。
  - **验证**：`just reflect`、`just build`、`just test`（2050 cases / 376881 assertions）、`just checks --strict`
    （0 警告，含新 `qa/configs/bistro_night/`）、`just gates` 六步全绿（含新校验值 `rtgi-gate-on` 与
    `velocity-check`）；注释同步后再跑 `just build`、`just checks --strict`、`just rtgi-gate-on` 仍命中新值。
    主 agent 复核补：`kdx/CMakeLists.txt` 给 `rtgi_probe_grid.comp` 的 DEP 补登 `material_class`（否则
    `just build` 的 shader-dep-check 报错）；`kdx/shaders/restir_init.comp.slang` 一处被合并的注释行拆回；
    重跑 `just reflect` + `just build`（rc=0，`restir_init.comp.spv` / `rtgi_probe_grid.comp.spv` 字节哈希
    与改前一致）与 `just checks --strict`（0 警告）。
  - **残留**：① 次级命中处太阳/点光未追可见性射线（间接光可能漏墙；能量耦合判据不受影响）；② 自发光面仍只上屏、
    不进 GI（夜景照亮靠显式点光；Bistro 官方 emissive×1000 配方与 `light.frag` ×0.25 未动）；③ 点光阴影容量仍
    3 盏（槽 1..3；第 4 盏起点光只有直光无阴影，扩容量需多 pass/图集/层数组）；④ `rtgi.di=true` 时点光路由到
    DI 数组而 GI 命中着色只读前向灯数组 → GI 会丢点光（本批未跑该臂）；⑤ 点光高光仍是 delta 光 GGX、衰减仍是
    `1−d/range` 线性截断（无面积代表点/窗函数）；⑥ `imgqa rtgi-grid` 深臂（常数发光闭式重放 + l=0/l=1 精确矩层）
    被新 L 公式结构性作废待重设计；GT/`rt_gt_*` 仍按常数发光约定（验机器，不是物理光照）；⑦ 夜景动态稳定性
    （`rtgi-dolly`/`rtgi-motion` 夜景臂）、夜景水面反射、H3 bloom/夜景色调尚未做；tree_closeup 暗部层次最弱。
- **2026-12-19 P2-H3/H4 夜景曝光/色调/bloom/水面夜空反射与验收完成（worker 实现 bloom + 主 agent 标定/复核）**：
  - **G1 HDR bloom 链（默认关）**：新增正交图特性 `bloom`（`kdx/shaders/bloom_prefilter.comp.slang` / `bloom_blur.comp.slang` / `bloom_apply.comp.slang`、`kdx/frame/passes/bloom_pass.cppm`、`kdx/scene/render_graph/render_graph_feature_compiler_plans_bloom.cppm`）：1/4 分辨率 4×4 box 平均 + 曝光后亮度软阈值（`threshold=1.0` 默认，`knee=0.5`；`threshold<=0` 全过）→ 可分离 17-tap Gaussian 横/纵两段（sigma = clamp(radius_px/4, 0.5, 8) 个 1/4 texel，`radius_px` 为全分辨率像素）→ 手写双线性上采样 `bloom_out = color + bloom·intensity`（预曝光 HDR 域，alpha 透传）。图序在 TAA/FSR（FSR 为图外锚点读 tonemap 当前色输入）/SSR/ao_apply/water 之后、tonemap 之前；色链优先级 `bloom_out > water_out > ao_applied > taa_out > ssr_applied > scene_hdr`；tonemap 变体 `tonemap_bloom`、highlight before 七枚、`graphFsrColorInput` 首档均同步。`BloomTuning` 默认 `enabled=false` / `threshold=1.0` / `knee=0.5` / `intensity=0.25` / `radius_px=12`；门关 = 图里无四条 pass/四张附件、不领 RT、不建节点体（结构性逐位不变）；`intensity=0` 为精确旁路；出厂日景校验值仍 `35a0a30d2c01cddd`。配置键 `bloom.*` 入 runtime_config 键表与 `configs/runtime.lua`；测试新增 `tests/test_bloom_params.cppm` 并更新图/装配/词表/绑定/push 用例。
  - **夜景 bloom 标定与 A/B**：夜档显式 `bloom = { enabled=true, threshold=0.35, knee=0.30, intensity=0.18, radius_px=12.0 }`。同夜档开/关（plaza/chapel/bridge_river/tree_closeup）差分（`imgqa diffstruct`/`meandiff`）：无变暗像素（Δ<0 = 0），差分像素占比 40.09% / 19.88% / 33.55% / 6.79%，全图线性均值 +9.34% / +13.16% / +9.40% / +7.29%，亮区 5% +6.23% / +6.30% / +6.55% / +5.56%；`imgqa luma-stats` 纯白 0%，纯黑 final / off = 0.123/0.395% · 0.157/0.357% · 0.178/0.568% · 3.941/4.094%，clip(≥250) 0.054/0.053% · 0.060/0.059% · 0.056/0.054% · 0.014/0.013%，p50 final / off = 19.62/17.46 · 10.95/10.23 · 22.26/21.57 · 7.15/6.78。目检：灯罩有柔和克制辉光、灯芯纯白 0%、不发灰；窗格/彩窗只有轻微辉光（应急不刺眼）；`radius_px=12` 对应 sigma 12 px，未建独立 halo 半径量具（按 sigma 参数 + 局部放大目检）。
  - **夜景色调/曝光/补光**：夜档派生配置 `preview_config_aligned_night` 更新（doc style 与 scene.lua 同值）：environment intensity 1.2→1.35、light.ambient {0.004,0.006,0.012}→{0.007,0.010,0.018}、slot0 月光 intensity 0.10→0.22、exposure 3.0→3.25、tonemap 保持 `filmic`。同光照/曝光/ bloom 下 ACES vs filmic（chapel/plaza/tree_closeup）：ACES p50 = 2.86/5.93/0.79、纯黑 5.544/4.708/36.843%、dark≤10 78.00/55.12/91.59%；filmic p50 = 9.09/14.86/3.93、纯黑 0.223/0.226/7.660%、dark≤10 53.74/41.02/78.47% → 选 filmic（ACES 暗部压死）。最终 6 机位 `build/kdx/screenshots/p2h3/night_final/`（全 PASS errors=0，纯白 0%，luma-stats mean/p50/p95/纯黑/clip/dark）：overview 14.50/10.23/45.68/0.461%/0.001%/47.24% · plaza 39.53/19.62/120.79/0.123%/0.054%/28.95% · chapel 24.27/10.95/99.12/0.157%/0.060%/45.18% · windmill 13.57/10.16/44.75/0.313%/0.016%/48.07% · bridge_river 42.41/22.26/144.00/0.178%/0.056%/19.46% · tree_closeup 12.12/7.15/48.50/3.941%/0.014%/69.09%。较 P2-H1 夜档：p50 7.4→10.2 / 12.2→19.6 / 8.3→10.9 / 7.4→10.2 / 16.5→22.3 / 3.7→7.2，tree_closeup 纯黑 8.99→3.94%、暗部≤10 78.6→69.1%，仍为夜景（天空深蓝、无白天化）。
  - **水面夜空反射（H3 最小面）**：`kdx/shaders/water.comp.slang` 反射在环境在场时改读 `irradianceSH(R) * readEnvIntensity() / π`（当前环境 SH 低频辐亮度，夜档不沿用日天空/固定常量；`WaterPass` 补 `sceneIrradiance` binding 27 映射）；环境缺失仍回落 `reflection_color × 竖直梯度`。夜档 runtime 开 `water.enabled=true`（掩码形状沿用资产侧 emit_water_mask.py 产出的 7 形状），`foam_strength=0`（避免白色岸线泡沫在曝光+bloom 下成硬亮圈）、`normal_strength=0.30→0.12`、浅/深/回落色压暗（浅 `{0.02,0.06,0.075}`、深 `{0.003,0.009,0.022}`）。`bridge_river` 水面开/关 A/B：差分像素 7.72%（Δ>0 65980 / Δ<0 5153 = 0.559% 画面），线性均值 +1.67%、亮区 5% 不变；p50 22.26 vs 19.11、p95 144 不变。目检：夜间河面出现蓝灰夜空反射与波纹带、无白色硬泡沫线；E3 的 SSR 场景倒影/GGX 太阳高光/帧号波纹仍待。
  - **H4 灯光/阴影 A/B（同夜档 4 机位，diffstruct/meandiff/luma-stats）**：
    - 点光阴影 off vs on：plaza p50 28.55 vs 19.62、p95 144.89 vs 120.79；chapel 12.09 vs 10.95、129.12 vs 99.12；bridge 30.68 vs 22.26、158.79 vs 144.00；tree 7.44 vs 7.15、57.26 vs 48.50；差分像素 56.94/36.09/66.14/22.49%，线性均值（off 相对 on）+47.82/+39.86/+31.50/+40.64% → 点光阴影压住大面积穿遮挡泛光。
    - 3 盏点光 off（只留月光+自发光）vs on：plaza mean 12.06 / p50 8.79 / p95 32.90 / 纯黑 2.414%；chapel 11.77/8.23/29.87/2.169%；bridge 12.30/10.16/34.15/3.708%；tree 8.01/6.15/24.51/7.744%；差分像素 69.76/40.02/70.17/39.74%，线性均值 A−B +586/+243/+810/+148% → 灯池仍是夜景主照明；windmill/tree 偏暗是因为 11 盏灯柱只有 3 盏能发光（RGBA8 通道 0 恒给太阳、仅槽 1..3），与 P2-I 数量解耦直接相关。
    - 灯罩自发光 off（点光保留）vs on：plaza p50 18.69 vs 19.62、差分 8.13%、线性均值 +4.41%；chapel 10.95/10.95、2.26%、+5.54%；bridge 21.97/22.26、7.12%、+3.12%；tree 7.00/7.15、3.11%、+7.70%；clip(≥250) 从 0.014–0.060% 降到 0.000% → 自发光只贡献局部屏幕亮芯/bloom，换环境照明几乎不变（仍不进 GI，债-195 根因②）。
  - **H4 能量耦合复测（`qa/configs/rtgi_night` 第 64 帧）**：同构建 RTGI 关正常夜光 mean 4.13 / p50 2.86 / p95 11.03 / 纯黑 9.616%；RTGI 开 4.26 / 2.86 / 11.03 / 9.415%；清 0 时 RTGI 开 mean 0 / p50 0 / p95 0 / 纯黑 99.752%，关 100.000%（H2 的 sun×env 0/0.25/0.5/1.0 扫描 0→5.08→6.51→9.30 仍成立；默认首页 bloom 关、水体关，不受 H3 影响）。
  - **H4 动态夜景 ReSTIR（`build/kdx/screenshots/p2h3/night_motion/`，4 机位串行 12 条全 rc=0）**：`rtgi-motion` 推拉/静止 A/A changed 全 0 px（meanD ≤0.000139 LSB），边缘尖峰 ≥1.8× 本底 0/15、整帧尖峰 plaza/bridge 各 1/15（其余 0/15）；`rtgi-dolly` lag/signal mean（plaza/tree/bridge/chapel）= 0.0089/0.0268/0.0088/0.0076，Δ(a) absMean 0.0035/0.0016/0.0023/0.0021，Δ(b) max 0.0086/0.0039/0.0067/0.0088 LSB，守卫全绿；tree 滞后比 0.0268 较日景 P0-C1 的 0.0193 略高，但绝对量仍在 0.03 内、静止 A/A 0。`temporal-tail --motion step --denoise` 夜景臂未跑（工具硬编码交付 configs/，当前无 --config 注入）；灯光动态变化臂未做。
  - **性能（夜档 plaza 1280×720，`diagnostics.profiler=120`、`--start-frame 160`，profiles 存档 `/tmp/opencode/p2h3/prof_*.json`）**：bloom 开 `gpu.frame` mean/p50/p95 = 15.764/15.328/17.632 ms，bloom 关 15.802/15.555/17.734 ms（差在噪声内；compute 节点体无逐 pass GPU 时间戳，bloom 无独立 gpu zone）；点光阴影关 7.971/7.954/8.788 ms；开时 `point_shadow` pass = mean 8.748 / p50 8.532 / p95 10.120 ms（占整帧 55%），其余 `rtao` 1.663、`restir_init` 1.094、`light` 0.742、`geometry` 0.452、`contact_shadow` 0.354、`restir_resolve` 0.335、`restir_temporal` 0.286 ms；自发光不在 GI，无额外 pass 成本。软点光 8 射线半影是当前夜景最大 GPU 项，P2-I 选型/调优优先。
  - **Bistro 夜档**：`qa/configs/bistro_night/runtime.lua` 增同档 bloom 块（enabled=true / threshold=0.35 / knee=0.30 / intensity=0.18 / radius_px=12）并出图 `build/kdx/screenshots/p2h3_bistro_night_bloom_on.png`（点光阴影 TLAS 恒在；PASS errors=0，luma mean 45.06 / p50 18.38 / p95 172.47 / 纯黑 18.591% / clip 0.001%）。
  - **验证**：`just reflect` rc=0、`just build` rc=0、`just test`（2060 cases / 378014 assertions 全绿）、`just checks --strict` 0 警告、`just smoke --sync` errors=0 / hazard 0、`just rtgi-gate-on` 出厂日景锚 `35a0a30d2c01cddd` 命中/GT 全链路、`just gates` 六步全绿；夜档 6 机位与 A/B 臂全部 PASS errors=0。
  - **残留**：① Bloom 固定 17-tap 1/4 分辨率模糊 + 固定 sigma 映射，无多 mip/bloom 链；FSR 档 bloom 在 FSR 升频/时域之前（FSR 读 bloom_out），未做输出分辨率 bloom 与 FSR+bloom 运动/稳定性专项；bloom 参数改值需重启（无热载回调）；② 夜档水面反射是 SH 低频近似，无 SSR 场景倒影、Fresnel/GGX 太阳高光、帧号波纹（E3 待做），白岸线泡沫只能靠配置置 0；③ 点光阴影仍只有槽 1..3（RGBA8 通道0给太阳）、3 盏灯点亮 11 盏灯柱，windmill/tree 仍暗（P2-I 数量解耦）；软点光 8 射线 `point_shadow` 8.75 ms/720p 是主要性能债；④ 自发光仍不进 GI（screen-only，债-195 根因②），自发光材质未加逐配置强度档；⑤ H4 未跑 `temporal-tail --motion step --denoise` 夜景臂与灯光动态变化臂；tree_closeup 夜间动态 lag 0.0268 为已知弱项；⑥ 夜景未做 Cycles 夜景参考图并排（资产无夜景参考），目检以原图/局部裁切 + 夜档基线对比为准。
- **2026-12-19 P2-I I1 灯数据/可见度运行期容量解耦完成（worker 实现 + 主 agent 复核 + 多灯验收）**：
  - **运行期容量**：前向灯 `StructuredBuffer<GpuLight>`（binding 24）与 DI 灯 buffer（`ensureDiLightSlot(capacity)`）容量 = 场景灯数；`fillLightData` 前向/DI 数组改 `std::vector<GpuLight>`，无 8/16 槽截断（8/12/16/32 盏与旧上限外 index 单测覆盖；重复 index 后写覆盖、空槽零辐亮度）；RTGI 烘焙/命中着色、`restir_init`、参数页同步；`scene_config_profile` 的灯数拒绝删除；`kMaxLights` / `kDiLightMaxLights` / `kSceneDataLightArrayBase` / `LightArrayBlock` 从 schema/生成物删除。`SceneHeaderBlock` 头区 128→144B（尾追 `lightCount / pointShadowWords / renderWidth / renderHeight`），旧尾区固定 8 槽灯数组（528B）删除后下游区基址整体前移 768B（新值见 §4.I）；默认日景锚 `35a0a30d2c01cddd` 仍命中。
  - **点光可见度**：`PointShadowWord { uint packed }` storage buffer（binding 63）按 `extent × ceil(lightCapacity/4) × 4B` 分配；每像素 `words = ceil(lightCount/4)` 个 uint、每 uint 4 盏灯 8-bit（尾字节 0xFF）；`point_shadow.frag` 对所有灯打包，`pbr.slang::shadeLights` 按灯下标读取；`Renderer::pointShadowPassPre` 在 `point_shadow` / `light` pass 前发 WAR/RAW buffer 屏障；`point_shadows="off"` / 无灯由 header `pointShadowWords=0` 精确旁路（门关仅 16B 占位、不读 buffer、因子恒 1.0）。旧 RGBA8 颜色附件保留图形态/调试观察（前 4 通道），不再有采样消费者。
  - **多灯夜档验收（派生夜景配置副本，1280×720，`--start-frame 64`；70 条出图/对照臂全部 rc=0、PASS errors=0）**：
    - 4/9/17/33 总灯数（3/8/16/32 点光 + 1 月光）分别成功加载运行：启动日志 `lights.forward` = 4/9/17/33 slots ×64B = 256/576/1088/2112B；`lights.point_visibility` = 4/9/17/33 容量、words=1/3/5/9、3,686,400 / 11,059,200 / 18,432,000 / 33,177,600B（active=yes）。`rtgi.di=true` 的 33 灯臂亦 PASS：DI 灯 buffer 33 slots ×64B = 2112B，首帧 `count=33 / capacity=33`，DI initial/temporal/spatial/final 四条 pass 建图（`p2i_cap_v32_di.png`）。
    - 画面亮度随点亮灯数单调上升（`imgqa luma-stats` Rec.709 字节域 mean/p50/p95）：3 点光 14.94/10.16/41.44；8 点光 19.87/10.95/92.51；16 点光 23.76/11.02/141.37；32 点光 28.88/12.02/177.20；3 vs 32 差分 217194 px = 23.57%（99.78% 变暗方向 = 多灯更亮），纯黑 0.657%→0.145%，无新增纯白（0.000%）。
    - 逐灯亮灭 A/B：8/16/32 盏全部 56 个单灯关闭臂与满灯臂对照全部 PASS；单灯关闭差分像素占比范围 = 8 灯 7.89–11.89%、16 灯 7.38–12.60%、32 灯 6.40–13.07%（含第 1 盏与第 32 盏）；关灯更暗占差分 99.31–99.76%，`min Δ` 最轻 −0.048 / 最重 −0.432 → **无一盏被截断/丢灯**（16/32 盏全臂逐盏可归因）。
    - 阴影开关作用域：3/8/16/32 全部点光 `point_shadows` on vs off 差分 7.86 / 14.74 / 17.30 / 22.23%，其中 99.71–99.88% 变暗（on 更暗，min Δ −0.693…−0.741）；尾灯臂（关掉前 4/8/16 盏，仅第 5..8 / 9..16 / 17..32 盏点亮）shadow on vs off 仍差分 11.36 / 15.39 / 20.29%，其中 99.72–99.87% 变暗（min Δ −0.615…−0.681）→ 旧 4 通道之外的灯确实参与投影与可见度读取，不只是前 4 槽生效。
  - **验证**：`just reflect` rc=0、`just build` rc=0（0 警告）、`just test`（2059 cases / 378704 assertions 全过 / 81 skipped）、`just checks --strict` 0 警告、`just smoke --sync` PASS errors=0 / hazard 0、`just rtgi-gate-on` 出厂日景锚 `35a0a30d2c01cddd` 命中 / GT 全链绿、`just gates` 六步全绿。
  - **产物/边界**：截图 `build/kdx/screenshots/p2i_v{3,8,16,32}.png`、`p2i_v{3,8,16,32}_sh_off.png`、`p2i_v{8,16,32}_off{1..N}.png`、`p2i_v{8,16,32}_tail_sh_{on,off}.png`、`p2i_cap_v32_di.png`（构建产物不入库）；衍生夜档多灯配置在 `/tmp/opencode/p2i_cfgs/`（不入库；默认交付配置/出厂场景未改）。I1 只解容量与可见度打包，未改软影采样模型（I2 待选型）；`transparent` 透射分支接点光可见度、非透射 BLEND 仍走旧旁路；极值灯数/窗口拖拽 resize 未做手工验收。
- **2026-12-19 P1-E3 水面反射/高光/确定性波纹与夜景痤疮+桥反射修复（主 agent 实现与验收）**：
  - **共享 SSR 求交**：新增 `kdx/shaders/ssr_trace.slang`（`SsrMarchSample`/`SsrTraceShape`/`SsrTraceResult`/`ssrSampleAlong`/`ssrNextCrossT`/`traceSsrRay`），`ssr_trace.frag.slang` 与 `water.comp.slang` 共用同一份 DDA/投影精确 t/世界空间 along 命中判据；SSR 权重式保持 `roughGate * edgeFade * distanceFade * singularityFade` 原序，`ssr.enabled=false` 默认日景锚未变。
  - **compute sampler heap 映射与拆分**：`shader.cppm` 增 `HeapSamplerSlot`/`resolveComputeSamplerBindings`/混合 `makeMappedCompute(resource+sampler)`；实现按职责拆到 `kdx/gfx/pipeline/shader_compute.cppm`（`shader.cppm` 回到 500 行内，不压行）。`WaterPass` 新映射 `envMapL`(4)/`envSamplerL`(5, sampler heap)/`lightArray`(24)/`sceneSsr`(31)，从 `Environment` 取 cubemap 槽与 sky sampler（无环境回落槽 0）；`FrameDrawList::frameId` 接 `WaterPass::setFrameContext`，`push.time = frameId / 60`（不读墙钟）。
  - **水面 shader**：`water.comp.slang` 四频确定性波（主涌浪+斜交+碎波+细纹，振幅标定 0.10 防倒影撕碎）；反射 = 预滤波环境 cubemap（`SampleLevel` 按 `WaterTuning::roughness` 选 mip）× envIntensity 与共享 SSR 从 S 沿 R 全分辨率 depth/scene color 求交结果按三条 fade 混合（未命中回落 env，环境缺失回落 `reflection_color`）；Fresnel 保持 Schlick F0，`reflectionGain`（默认 20，`saturate(F×gain)`）作夜景可读性标定，`0` = 关反射消融；主方向光 GGX 复用 `pbr::shadeLight`（F0=shallow.a，albedo/metallic=0）；折射加 5-tap 微扩散（半径 ∝ roughness×深度，逐 tap 检查前景视深）；水下场景色按 `trans²`（月光下行+上行两次穿水）计并保持水体色混合。配置新增 `water.roughness`（默认 0.08 写入 `reflection.w`）与 `water.reflection_gain`（默认 20 写入 `absorption.w`，保持 16×vec4 区块 256B 不变）；`WaterTuning`/`WaterParamsBlock`/解析键表/runtime.lua/测试同步（`absorption.w` 语义明确为反射权重倍率）。
  - **夜景验收（派生配置副本 `cfg_user_on`：夜景 + emissive_bake/scale=60 + 机位 15,11.5,17.5；1920×1080，`--start-frame 64`；产物 `build/kdx/screenshots/e3_final_a.png`，不入库）**：
    - 与旧水面 `wd_user_on.png` 在含河/桥区域 (0,480)-(760,1080) 差分：89,352 px 变、>8 LSB 65,572 px、max 116、mean(nonzero) 10.62；目检旧大块蓝/暗椭圆斑消失，河面变暗蓝反射、无白色 sparkle；桥下水面出现石桥倒影。
    - 反射消融对照 `reflection_gain=0`（同配置副本）：含河区域差分 89,660 px、>8 LSB 85,472、max 114、mean 19.58；桥下框 (320,960)-(650,1080) 差分 32,373/39,600 px、max 61、mean 12.03 → 桥下石桥倒影确实由 SSR/反射项贡献（gain=0 时为平涂青色水面）。
    - 确定性：同配置 `--start-frame 64` 两次独立进程 `e3_final_a/b` 水面区域 (0,480)-(760,1080) 哈希同为 `6b136144cae12832`（0 px 差；整图仅 4 px / max 2 LSB 差异落在水面外露台/灯区，已存 RTGI/时域既有）；`--start-frame 65` 水面区域哈希 `b3a5490337c9963e`、差分 56,654 px（>8 4,723 / max 115 / mean 1.73）→ 波随帧号（确定性时钟）演进且可复现。
    - 验证：`just reflect`、`just build`（0 warning；doc-check 0 warning）、`just test`（2064 cases / 379622 assertions 全绿，含新增 compute sampler 映射解析用例与 roughness/reflection_gain 参数用例）、夜档 `smoke --sync` PASS errors=0 / hazard 0、`just smoke --sync` 默认档 PASS errors=0 / hazard 0；基础夜档 `preview_config_aligned_night` 第 64 帧 PASS errors=0 warnings=8；`just gates` 六步全绿（含 `rtgi-gate-on` 出厂日景锚 `35a0a30d2c01cddd` 与 `velocity-check`）。
  - **残留/边界**：水面仍后处理（TAA/SSR/ao_apply 之后），不写 G-buffer/无运动矢量，不参与 TAA；屏幕空间反射命中仅覆盖屏幕内可见几何，出屏/屏幕外回落预滤波环境；波纹振幅标定 0.10 与 `reflectionGain=20` 均按夜景可读性调参（偏风格化），可调配置键；河床法线贴图 sparkle 仅在水覆盖区用 `trans²` + 折射微扩散压制，`water.enabled=false` 时河床原始 sparkle 仍在（根治需法线贴图镜面 AA 或材质 roughness 调整，另账）；`water` 仍单块全局水平面（E4/债-228 未做）；采样器映射扩展仅加在 compute 路径、图形 RenderPipeline 原逻辑未动；未做 `bridge_river` Cycles 夜景参考并排（资产无夜景参考）；性能未单独量（夜间水 pass 多 SSR trace，后续如成热点再量 `water` GPU zone）。

- **2026-12-20 P1-E3 水面反射时域稳定性修复（主 agent 实现与验收）**：
  - **根因**：水面 pass 位于 TAA 之后且自身无时域滤波；E3 落地的水面直接读抖动深度并用**动画波纹法线**驱动共享 SSR 求交，TAA 抖动相位与波纹让反射命中边界在「命中场景 / 回落天空环境」间翻转、桥影轮廓随时间持续扩散（默认动画档静止相机 64→1864 含河区域差分 177,700 px / >8 LSB 22,883 px）；静水档下 SSR 求交、深度重建与岸线轮廓边界同样随 TAA 相位翻边。
  - **修复**：
    - `water.comp.slang`：SSR 求交改用**静水面镜面法线** `Nmirror=(0,1,0)`（命中区域与桥拱轮廓固定可辨认），环境天空反射仍用扰动法线 `R`，涟漪只对命中后的采样 UV 做 `N.xz * 24px` 轻微扰动；基空间对齐：`waterBaseDepth` 把抖动深度双线性采到基空间、`waterBaseUvOffset` 用 `c_t` 把重建/折射 tap 校验对齐基空间射线，SSR 命中色减 `c_t` 落回基网格后再采；`refractionTapValid` 保持逐 tap 视深有效性。
    - **静水静态累积**：新增 `water_hist` 跨帧历史附件与帧末 `water_commit` blit（`kdx/data/plans/water_plan.lua` + C++ oracle `planWater` + 目录申报 `providesPasses/Attachments` + `ensureWaterHistorySlot` + Lua 词表重新生成）；`WaterPass` 映射 `g_waterHist`(binding 3) 与 `sceneTaa`(30)，`WaterPush` 扩为 32B（`flags`/`historyWeight`，push 反射生成物同步）；`fillTaaData` 填 `cameraStatic`/`temporalHistoryValid`，`taaSystem` 用未抖 `view/projUnjittered` 判相机静止。仅在 **TAA 基空间 + 相机静止 + 历史有效 + 静水档（`wave_speed==0` 或 `normal_strength==0`）** 时与上一帧同像素历史按 0.98 权重混合（首次进入累积档只写本帧；水体掩码投影外的普通场景像素不混，避免在 TAA 上再叠滞后）；动相机/动画波纹保持逐帧输出不拖影。`registerWaterPass` 抽为 `main_scene` 私有装配 helper（主干函数体回到 100 行内）；目录名称映射拆到 `render_graph_features_catalog_names.cppm`（`:catalog` 不越 500 行）。
  - **验收读数**（1920×1080；`cfg_official_close` 派生自 `preview_config_aligned_night` 仅移动机位到 15,11.5,17.5；静水档 = 仅改 `wave_speed=0` 或 `normal_strength=0`；产物 `build/kdx/screenshots/e3_fin_*` 不入库）：
    - 静水相邻帧 `64→65`：`wave_speed=0` max 28 LSB / >8 LSB 25 px（平均 7 px）；`normal_strength=0` max 28 / 24 px → 与同配置水面关闭的 TAA 本底同量级，水面不再引入逐帧可察抖动。
    - 静水 `64→604`：水面配置 max 50 / >8 LSB 3410 px；同机位水面关闭本底 max 50 / 2992 px（净增 418 px，属 TAA 自身长窗启动收敛，非水面逐帧闪动）。
    - 默认动画档 64/604/1864（约 30 秒）：静水面法线求交使桥拱/命中区域前后一致，目检倒影轮廓不随时间扩散、可辨认，仅波纹轻微起伏；64→604 / 604→1864 差分（>8 LSB 16,430 / 19,674 px）来自确定性波纹动画本身。
    - 验证：`just reflect`、`just build`（0 警告）、`just test`（2064 cases / 386,014 assertions 全绿）、官方近景档 `smoke --sync` PASS errors=0 / hazard 0、`just gates` 六步全绿（含出厂日景锚 `35a0a30d2c01cddd`）；日景默认档未改。
  - **残留/边界**：动画波纹档不做时域累积（避免波纹拖影；SSR 求交仍在抖动投影空间逐帧采样，但静水面镜面法线固定命中方向/区域）；静水历史只覆盖静止相机，动相机走逐帧输出；`water_hist` 混合覆盖水体投影内的岸线/桥拱边界带与水面像素，水体掩码投影外的场景不混；水面仍后处理不参与 TAA，屏幕空间命中仅覆盖屏内几何；`waterBaseDepth` 每个折射 tap 需 4 次 depth Load，性能未单独量；水仍全局单块水平面（E4/债-228）。
- 待补：EVSSM 相机推拉时间序列稳定性（逐帧闪烁/爬边）；ReSTIR 高速运动/横移与 GI 链尾滞后机制项。

---

- **2026-12-21 P2-I I2 点光双后端落地（worker 实现 + 主 agent 复核 + B50 验收）**：
  - 五档 `point_shadows` + `PointShadowPolicy` 数据策略（binding 73）与 `PointShadowFaceBlock`（binding 74）；
    RT 多 SSP（`point_shadow.frag`/`rtgi_di_final` 编译期 `POINT_SHADOW_POLICY` 变体，确定性像素旋转锥采样；
    原版 `off`/`rt` SPV sha256 不变）+ 点光 EVSSM（6 面 D32 立方体深度图集 → 透视线性距离 EVSSM 矩 mip 链 →
    共享采样 helper，预算外回退 RT 单射线）。
  - B50 夜景 1280×720 `--start-frame 64` 五档冒烟全 PASS `errors=0`；`bistro_interior` 前向路径三新档也 PASS；
    策略覆盖验证（全 RT/全 EVSSM/`near_distance=0`/`1e6`/`evssm_max_lights=8`）只改配置即按预期切换；
    `imgqa motion-noise`（0.5m/16f/4cyc，FOCUS 水井）`swingMean/p95`：`rt` 0.00438/0.01589，`rt_ssp`
    0.00299/0.01130，`evssm` 0.00430/0.01567，`hybrid` 0.00299/0.01132；ALL 0.00884/0.04170 →
    `rt_ssp` 0.00712/0.03395、`evssm` 0.00876/0.04109、`hybrid` 0.00730/0.03463。
  - 边界：`evssm` 档临时仍要求 RT/TLAS（共享策略 SPV 内含 RayQuery，后续可拆非 RT SPV）；transmission/体积透射在
    远景按 EVSSM 深度近似；灯半径/阈值/SSP/面分辨率的正式标定与 GPU ms 曲线留后续。读数全文 →
    `docs/I2_混合阴影_plan.md` §8。

## 8. 代拍板与边界记录（2026-12-18 夜间授权：主 agent 可先拍板推进，事后补记录）

- **P0-A1 选方案 (a)**：把 CellMap 首版 doc 应用提前到 RT 启动 pass 之前，而不是建完 TLAS/烘焙后再重建。
  - 边界：运行期（烘焙之后）换 HDR 仍被 P6 冻结拒绝（留 §F2 重烘）；物理/阴影 proxy/meshlet 等
    与 RT 无关的启动消费者仍在 doc 应用前捕获 Transform（刻意最小改动面，未改）。
- **P0-A2 取舍**：机位公式放资产 scene_layout.py，Blender 与 Knodax 共用；smoke 能力期望改为读
  staging 后配置事实。
  - 边界：smoke 的 FSR `temporal/jitter` 期望仍只从旗标/`--set` 推（config-base
    自带这些值时同类问题仍在，对齐档 aa=taa 不触发）；`previews/stats.json` 与 README 旧亮度表
    未重算；run_kdx_cameras.py 通过条件写死 1280×720；同帧两次运行存在个别 LSB 级非逐位稳定。
- **P0-B EVSSM 裁决（2026-12-18 夜间代拍板）**：
  - `configs/shadow.lua` 的 `mode` 保持 `csm`，EVSSM 留在可选/消融档（不重立交付锚）。
    理由：合理核宽下 EVSSM 相对 CSM 无可见收益却仍 +0.58 ms / +42.69 MiB 且本影更浅；
    `sun_degrees=1.6°`+foot2 更好看是艺术取舍，不写成默认。
  - **核宽默认的最终取舍（先试过改出厂默认，因 QA 门而收回）**：
    - 先改了 `ShadowTuning`/`configs/shadow.lua` 的 `min_footprint_texels` 16→2；重建与
      `just test` 2039/2039 通过，但 `just imgqa shadow-softness` 的 J3 红：
      coverage 比 0.818 / band-core 比 **0.691**（判据 ≥0.9）——它如实报告 foot=2 时 EVSSM
      相对 CSM 已不是“软影档”。不静默放宽该门。
    - **落地方案 = 出厂默认保持 16**（`kdx/base/config/shadow_config.cppm` / `configs/shadow.lua`
      原样）；**村庄对齐档显式 pin `evssm = { min_footprint_texels = 2.0 }`**
      （`preview_config_aligned/shadow.lua` 与 `_water/shadow.lua`）。交付默认 csm 不受影响，
      QA 软度门继续测原 16 演示档；村庄多机位用用户认可的 foot=2。`p0a2/` 基准图已按 foot=2 重拍。
    - 边界：若日后要把**出厂默认**也改 2，必须同步重定 `imgqa shadow-softness` 的 J3 判据
      （或让该门显式 pin 16 的测试档并写清它测算法而非出厂预设）——不能只改默认让门变红/变绿；
      `qa/configs/*/shadow.lua` 是历史冻结副本仍 16；`docs/shadow_routes_plan.md` 的 0.736/3.48
      等表是 16 档历史读数，不改写。
  - B1 工具顺带修补：`imgqa diffstruct` 增全图 mean/max 只报读数（+selftest 闭合锚）；
    `imgqa` 合成 profile 补 sim.lua 与关闭默认 denoise_shape（否则 `swim --evssm` 起不来）。
  - **用户夜间目检 foot=2**：认可（“至少不比 PCSS 差”）；本影变浅/能量守恒不想当拦路虎，
    作为后续研究课题记录（不阻塞 EVSSM 留在可选档与当前主线）。
- **P0-C1 判定（夜间授权）**：正常可及速度下的推拉运动，当前交付面（ReSTIR+自研尾+TAA）在村庄
  三机位无可见拖影/色块/大片糊，先不改机制；留置机制项 = 高速运动装置、横移、GI 链尾滞后
  0.099、`velocity.object_motion` 在 aa=taa 下关闭、chapel 静止 A/A 末位漂移。推进 P1 主线。
- **P1-D1 取舍**：SSR trace 插到 transparent 之前、apply 留 tonemap 前；相减统一走 `ambientSpecularOnly`
  共享函数并补 emissive/ext 绑定；不改 SSR 默认(工厂门口仍关)/红线锚。残留 159px 凸包外泄漏与
  透明下表面相减边界未强行调阈值/加机制，转记 §7/§8 待 D2 面接通后复测。
- **P1-E1 取舍**：水面改接后处理链尾（TAA/FSR/SSR/ao_apply 之后、tonemap 之前），读 tonemap 当前色输入；
  五档 FSR 色输入链 32 组合钉住；不改出厂 `water.enabled=false`/红线锚。边界：E2/E3 算法未动，
  图编辑期色输入槽脱钩留作后续 compute 变体。
- **P1-F1 取舍**：出厂默认 `tonemap.curve` 保持 `aces`（红线锚逐位不变）；新增自有 `filmic`
  仅作可选档，推荐展示配置写进资产派生副本 `preview_config_aligned_tone/`，原 `preview_config_aligned`
  与 p0a2 ACES 基线保留不覆盖；曝光暂定 1.0（抬到 1.25/1.5 多机位过亮，且对齐档实际曝光受
  CellMap `style.exposure=1.0` 覆盖，`--set scene:exposure` 是空操作——已记残留）。
- **P1-E2 取舍**：水体边界先落成**配置数据的胶囊/圆盘并集**（`water.mask_shapes` + 软边，
  容量 7，空掩码 = 旧行为），不做通用蒙版纹理加载（省 water pass 新纹理槽/上传面；村庄
  emit_water_mask.py 从 scene_layout 水域定义生成并自检覆盖）；掩码刻意比真实水域放宽
  0.3–0.8m，是否出水交给深度测试。折射无 sampler 绑定所以手写双线性；出水/水下边界定义明确。
  反射/Fresnel 大改/帧号波纹留 E3。
  - **待复核的仪器疑点（用户 2026-12-19 睡前目检）**：用户看村庄树冠阴影“明显很软”，
    与 `imgqa shadow-softness` J3 在 bistro 上给 foot=2 判“不软（0.691）”相冲突。J3 的
    band/core 是**绝对 8–40 LSB 像素占比**，而 EVSSM 会整体抬高暗部（meanDark 4.26→3.66，
    −14%），可能把柔和梯度像素推出 8 LSB 门槛、把“本影变浅”误读成“边缘不软”；且 bistro
    大建筑影与村庄树冠高频影的尺度/材质域不同。后续需复查该量具（最好加 village 机位或
    用相对对比度/梯度宽度口径），在复核前**不拿 J3 的 foot=2 红灯当作“视觉不软”的定论**，
    仅当作“bistro 交付配置下该门当前不适用 foot=2”的记录。
- **P2-H1 取舍（2026-12-19，用户夜间授权）**：
  - **出厂默认截图校验值换代 = 正确性变化**：`just rtgi-gate-on` 的出厂 bistro 第 64 帧校验值从
    `649ede97e5f6d2f7` 变为 `35a0a30d2c01cddd`，原因是债-195 根因① GI 命中面从「baseColor 常数发光」改为
    「albedo × 实际入射光」；旧公式与太阳/环境/灯强无关，属错误能量。影响面 = RTGI 开的所有画面（出厂日景
    mean 81.42→85.80、p50 +1.27、p95 不变、无新增过曝，SSIM 0.96705；村庄对齐档 p50 +1.0…+10.4）；未改任何
    出厂默认配置/场景（仍是白天，`point_shadows`/`contact_shadow`/`tonemap.curve`/`rtgi` 各门/灯 radius=0 均
    不变），也没有为夜景另造第二条 RTGI 实现。`docs/还债总账.md` 红线块与 `tools/rtgi_gate_on.py` 已同步。
  - **点光阴影硬度取舍**：只有 `radius > 0` 走 8 射线软半影，默认 0 单条射线逐位不变；8 条（9 电平）而非
    4 条（5 级有可见阶梯）也不做时域抖动（保持确定性/逐位可测，不依赖 TAA 相位）。夜景档把灯组收敛成
    **1 盏方向月光占 slot 0 + 3 盏点光占 slot 1..3**（前向 `point_shadow` 只有槽 1..3 有阴影），避免多出的
    点光占槽 0/4..6 无阴影穿墙形成泛光；半径 0.5 m 是艺术用的有效发光体尺寸、range 10 收窄灯池；代价 = 村庄
    11 盏灯模型里只有 3 盏实际发光，夜间远景/树机位偏暗（tree_closeup p50 3.7、纯黑 8.99%）——H3 若需更强
    暗部层次优先补冷色环境/月光而不是重加无阴影点光。扩点光阴影容量（多 pass/图集/层数组）留后续性能/资源刀。
  - **债-195 收口范围**：根因①（GI 能量与场景光/环境解耦）已修，显式点光照明可用；根因②（任意自发光面
    自动进 GI）未做，仅显式灯与 emissive 上屏；次级命中可见性未追（间接漏墙靠后续每命中每灯射线刀）。
- **P2-H3/H4 取舍（2026-12-19）**：
  - **Bloom 形态与默认**：四段 1/4 分辨率 compute 链（4×4 box+曝光后软阈值→17-tap 可分离 Gaussian→手写双线性加回）；默认 `enabled=false` 结构性旁路，不改日景锚；夜档/夜室内档显式开启并标定 `threshold=0.35`/`knee=0.30`/`intensity=0.18`/`radius_px=12`（sigma=12 px）。保留 `bloom_out > water_out` 链序与 FSR 读 `bloom_out` 的口径（bloom 在 FSR 升频/时域之前），未做输出分辨率 bloom。阈值在曝光后判、输出回预曝光域，改曝光不改变辉光相对比例；`intensity=0` 为精确旁路；compute 节点无逐 pass GPU zone，bloom 成本以 gpu.frame A/B 校核在噪声内。
  - **夜景色调/曝光**：保留 `filmic`（同条件 ACES 把夜景暗部压死：纯黑 5.5–36.8% vs 0.2–7.7%）；夜档曝光 3.25、env 1.35、ambient 0.007/0.010/0.018、月光 0.22（doc style 与 scene.lua 同改；只改派生夜档，日景/出厂默认不动）。`tree_closeup` 当时是最暗机位（受 3 灯上限影响；已由 I1 解除）。
  - **水面**：只落最小 `irradianceSH` 夜空反射（不写第二份反射算式，复用 scene.slang 共享求值）；夜档泡沫置 0 + 法线强度降 0.12 + 深/浅色压暗。E3 全量（SSR 倒影、GGX 高光、帧号波纹、粗糙度）留后续，不把未做的项伪装为已收口。
  - **性能取舍**：实测 `point_shadow` 8.748 ms 占夜档 15.76 ms 帧的 55%（3 灯×8 射线全屏），远超 bloom（噪声内）与再入 GI 的 0 成本；本批不改软影模型/不改默认，当时作为 P2-I 选型与性能预算的首要输入（后续 2026-12-19 用户补充裁决：性能不是硬门槛，见下）；不能在 H3 内偷降半影质量。自发光隔离 A/B 证明其仅贡献屏幕亮芯与 bloom、不参与 GI（债-195 根因②仍在）；同时 11 盏灯柱只有 3 盏可点亮，暴露 P2-I 灯数量固定槽位的观感代价（用户点出「限制死光源数量的恶果」）。
  - **验收边界**：夜档 6 机位全部 PASS errors=0；A/B 与动态读数落 `build/kdx/screenshots/p2h3/`；未跑夜景 `temporal-tail --motion step --denoise`（工具限定交付 configs/）与灯光动态臂；资产侧无夜景 Cycles 参考图，未做并排；夜档资产配置与 asset 脚本（`run_kdx_motion.py --batch`、水面掩码脚本）不在 git 仓库，README/stats 旧表仍待重算。
- **P1-E3 水面取舍（2026-12-19）**：共享求交放 `ssr_trace.slang` 而非宏/第二份复制；`traceSsrRay` 的格/步数/边缘淡出由调用方给（SSR 4px 全分辨率等效、水面 4px/256 步）。Fresnel 保持 `f0` 物理端点但以 `reflection_gain=20` 提高混合权重（夜景桥倒影可读性；`0` 为消融档），`roughness` 同时驱动 env mip/GGX/折射微扩散，`absorption.w` 复用为 reflectionGain、未扩 `WaterParamsBlock` 256B 布局；波幅内标定 0.10。边界同上：水面不进 TAA、SSR 屏幕空间、河床 off 状态 sparkle 未根治、水仍全局单块（E4）；`reflection_gain` 默认偏风格化，后续若需物理标定以配置覆盖。
- **P2-I 计划立项（用户 2026-12-19 追加）**：用户点出当前渲染管线的点光数量上限（前向 8 / DI 16 / 点光
  阴影仅 3）是固定容器槽位而非理论必然，要求列入画质提升计划；上限只应由资源/性能预算决定。点光阴影模型
  路线（光追随机采样 + 降噪/PCSS vs 点光阴影贴图 + PCF/PCSS）**暂不拍板**，先做标定实验和灯数量解耦，
  具体拆解见 §4.I。
- **P2-I I1 落地与边界（2026-12-19）**：
  - **scene data 布局换代**：头区 128→144B（尾追 `lightCount / pointShadowWords / renderWidth /
    renderHeight`），旧尾区固定 8 槽灯数组（528B）删除，下游区基址整体前移 768B（旧/新值见 §4.I I1
    落地条）；相关 `static_assert`、哨兵/反射/RTGI 单测同步。默认日景/出厂配置/交付场景未改（点光槽位
    约束取消只在代码与派生夜景多灯验收里体现）；出厂日景锚 `35a0a30d2c01cddd` 仍命中。
  - **可见度存储选型**：按灯数伸缩的 `PointShadowWord` storage buffer（binding 63，每像素
    `ceil(lightCount/4)` uint，8-bit/灯；门关 inactive 16B 占位）替代旧 RGBA8 4 通道采样；旧 RGBA8
    颜色附件仍写前 4 通道仅供图形态/调试观察，不参与着色。`pointShadowWords=0` 精确旁路。
  - **性能与后续模型裁决（用户 2026-12-19）**：当下不再把 `point_shadow` 成本当路线硬门槛——后续可
    一部分 DI 烘焙、一部分实时分担；I2 模型选型需同时为光追之外的光照/阴影模型（阴影贴图/PCSS、烘焙光照、
    其他延迟/前向模型）保留接入位，不锁死在 RT。I2 仍先做低成本标定（半径/采样数/衰减/补光）再选型。
  - **尚未覆盖/残留**：I1 只解容量与可见度打包，不提升软影采样质量；`point_shadow` 仍为 radius>0 时 8 条
    固定圆盘射线 / radius=0 单条硬影；`transparent` 透射分支接点光可见度但非透射 BLEND 仍走旧旁路；
    未做 100+ 灯极值/窗口拖拽 resize 手工验收；自发光面自动进 GI（债-195 根因②）、次级命中可见性射线仍待后续。
