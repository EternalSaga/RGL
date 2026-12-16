# 网格编辑器 doc 与序列化计划

> **状态（2026-12-16）**：P0（编辑器层拆分）、P1（Lua doc 格式契约与解析健壮性）、
> P2（地形归 doc、保存路径、哈希脏判断）、P3（两个真实村庄 + 1500² 合成图测量）均已落地；
> P0–P2 已跑过 `just gates` 六步。
>
> **范围**：只服务网格编辑器（CellMap）的 doc（内存 / 磁盘）与 Lua 序列化。**不设计通用场景
> 编辑器、通用文档格式或通用序列化框架**；通用性以后真出现第二个消费者再说。
>
> **上游**：`docs/网格编辑器_语义与进度.md`（当前实现与读数）· `docs/网格回合编辑器_plan.md`
> §1（四种真相）· `docs/网格编辑器_网格尺度与摆放_研究.md`（大地图存储/发布候选）·

---

## 0. 已拍板（2026-12-16）

| # | 拍板 | 含义 |
|---|---|---|
| D1 | **当前序列化格式继续用 Lua** | 格式还会频繁改，先不换二进制 / JSON；不固化一份现在就要翻修的二进制布局 |
| D2 | **优先使用 lua_cpp 的聚合与生命周期语义** | doc 的 C++ 模型仍 typed；凡跨 Lua 暴露/操作聚合对象，按 `Aggregate` / `Borrowed` / `Shared` / `Owned`+`Close` 等语义建模，不把未类型化的 table 当隐式结构体 |
| D3 | **地形归属 doc** | 地形列、连接件与地形身份是 doc 的一部分；sidecar 不再做与 doc 并列的第二真相源，只作导入期输入/中间产物 |
| D4 | **DCC 资产推荐分离导出** | 地形、建筑、植被分开成各自资产，不推荐一个 glb 里把地形+建筑+植被一股脑烘在一起（详见 §4） |
| D5 | **暂时不做 ticket 通道** | 编辑器除了帧数之外要什么一次性操作还不清楚；先不造票据邮箱，保存/操作回执等真实需求出现再评估 |
| D6 | **不增加序列化库** | 继续用 `lua_cpp`/`lua_config`；不引入 FlatBuffers / protobuf / MessagePack / cereal 等；需要压缩时优先已有 zlib |
| D7 | **用 hash 判断脏** | 对规范化 doc 字节算非加密内容哈希，记录上次保存哈希；撤销回到保存点时也能判回干净 |

---

## 1. 当前分层（这一刀已落地）

```text
rgl/app                组合根：只接线
   ├─ rleditor        编辑器层（生产 / 工具 / 协议 / UI）
   │    game/editor/  ...
   └─ rlgame          游戏领域层（doc 模型 + 序列化 + 规则/投影/试玩）
        game/mesh_editor/ ...
```

- **`rlgame`（游戏领域层）**：`mesh_cell_map`、`mesh_cell_map_io`、`mesh_terrain_io` 是 doc 模型
  与序列化；`mesh_play_rules`、`mesh_cell_apply`、`play_script` 是规则/投影/玩法。依赖只有
  `rlbase`；不 import 编辑器层，不链接 imgui/wx。
- **`rleditor`（编辑器层）**：编辑生产（`mesh_cell_session`、`mesh_cell_edit`）、摆放工具
  （`mesh_placement_tool`）、驱动支撑与叠加（`mesh_cell_support`、`mesh_cell_overlay`）、
  通道与协议（`editor_channel`、`editor_protocol`、`editor_ui_link`）、面板与参数 UI。
  依赖方向 `rleditor → rlgame/rlframe/rlscene/rlbase`。
- **边界适配**：`mesh_cell_apply` 只返回游戏领域的 `CellMapApplyResult`（`ok` /
  `failedItemId` / `reason`）；`editor_channel` 的 `ApplyReport` 与发布序号由 app 适配层补上。
  doc 模型/序列化代码不 import 编辑器通道、会话、协议或 UI 类型。
- 分层的机器约束：`rgl/CMakeLists.txt` 的七份模块清单与
  `tools/checks/config.py` 的 `LIB_LAYER_ORDER` 同源；低层 import 高层报逆向依赖错误。
  `.cppm` 按 `game/mesh_editor` 与 `game/editor` 两个目录前缀分别归 `rlgame`/`rleditor`。

---

## 2. 当前 doc 序列化现状与差距

| 面 | 落地状态（2026-12-16） |
|---|---|
| 文本格式 | P1 完成：单源 `wire_keys`（reader/writer/白名单共用）、`kCellMapKeys`/`kPlacementKeys`/`kLinkKeys` 导出对账；规范化字节契约（键序/缩进/RLE 合并/placement 与 link 排序/`std::to_chars` 最短往返 + 整数形态补 `.0`/Lua 字符串转义）与 golden 测试 |
| 地形 | P2 完成：doc 自包含地形三列 + links + 可选 provenance `terrain_mesh`/`terrain_mesh_hash`（成对、hash 40 位小写 hex）；旧式 `terrain_source` doc 仍可经 `mergeTerrainDoc(docRoot, TerrainSidecar)` 导入/迁移，合并产物写回自包含 doc（不再依赖 sidecar 作为运行时真相）；`parseCellMap` 对 `terrain_source` 仍响亮拒绝并指路导入 |
| 解析成本 | P1 完成：`LuaTable` 拷贝期建立 0-based 数组索引（O(1) 下标）；200×200 最坏交替 4 万 run 用例保持线性。P3 完成：真实 32×32/64×64 村庄 payload 4.7/40.5 KiB、完整源码装载 0.22/1.98 ms；1500² 平滑 722 B/2.5 ms；1500² 最坏交替 18.0 MB/2.1 s（默认上限拒绝）。读数见 §3 P3 |
| 保存 | P2 完成：`mesh_cell_map_doc::writeCellMapFile` 规范化 → 同目录 `.tmp` → `rename` 原子替换（失败删 tmp、错误带路径）；编辑器保存目标 = 当前配置目录 `data/cell_map.lua`（`just wx-editor`/`RGL_CONFIG_DIR` 下是源树/QA 目录）；面板「保存」按钮 / Ctrl+S / `EditorCommandKind::Save`；暂不做 ticket |
| 脏判断 | P2 完成：`cellMapContentHash` = FNV-1a 64；会话 `currentHash`/`savedHash`/`dirty`，创建时按解析后重新规范化字节算保存点（不信磁盘旧文本），撤销回保存点变干净；`EditorObservation.dirty` 供面板显示 |
| 版本 | P1 完成：`cell_map_version` = 整份 doc 格式/语义版本，当前 v1（已含 terrain provenance 可选字段）；旧/未来版本都响亮拒绝并点名，不自动迁移；sidecar 的 `terrain_version` 仅属导入输入格式 |
| 第三方 | P1 完成：不新增库；流数字用 `std::to_chars`（`rlstd` 导出），`fmt` 只用于错误消息；固定 double 向量（-0/次正规/极值/非有限拒绝）测试 |

---

## 3. 分阶段计划

### P0（已完成，2026-12-16）编辑器层拆分

- 新增 `rleditor` 静态库承载全部 `rgl/game/editor/` 模块；`rlgame` 只留网格编辑器游戏领域层。
- `mesh_cell_edit`、`mesh_cell_session` 移入 `rgl/game/editor/`；`mesh_cell_apply` 的返回类型改为
  `CellMapApplyResult`，删除游戏领域对 `editor_channel` 的依赖。
- `rgl/CMakeLists.txt` 目录归属闸门、`tools/checks` 分层清单、`tests/CMakeLists.txt` 同步更新。
- 验收：`just build` 通过；`just test` 1939 例全过；`just checks --strict` 风格/doc 0 警告。

### P1 Lua doc 格式契约（只做网格编辑器）——已完成（2026-12-16）

1. **明确单文件 doc 的权威与字段表**：`mesh_cell_map` 是内存模型，`mesh_cell_map_io` 是唯一
   writer/reader；把顶层/嵌套字段白名单做成单源或由测试对账（目前白名单、writer 键名、
   reader 读取点三处手写，容易漂）。
2. **版本与兼容**：明确 `cell_map_version` 表示格式/语义整体版本，新增字段何时升版本、
   未知键保持响亮拒绝、旧版本先明确拒绝并给可读原因（需要迁移时再写迁移函数）；
   `terrain_version` 等子格式若保留则各自说清归属，避免一个号管两线。
3. **规范化字节契约**：固定键序、缩进、RLE 合并、placement/link 排序、浮点最短往返表示
   和字符串转义；钉死 double 表示来源（显式登记 `fmt` 并锁版本，或改 `std::to_chars` +
   固定测试向量，覆盖负零、次正规、最大/最小有限值和非有限输入拒绝）；保证同一份 doc
   两次序列化逐字节相同、读回逐字段相等。
4. **lua_cpp 聚合语义（D2）**：doc 文本仍作为 Lua 值表由 `lua_config` 读取；凡把 doc 对象/
   聚合数据接到 Lua 的类型化接口（后续挂脚本/事件等），按 lua_cpp 语义设计，不用未登记
   table 当隐式结构体：
   - `Aggregate`：≤16B 平凡可复制值类型按值拷贝，按字段复制，不能对副本字段赋值；
   - `Borrowed<T>`：C++ 拥有对象的调用期借用句柄（epoch 管生命周期），不能当表键、不能跨
     宿主调用保存；空借用不是 nil，可能缺失/失败用 `Result<T, E>` 表达；
   - `Shared<T>`：C++/Lua 共主（`shared_ptr`），`close`/GC 只释放 Lua 那一份，建议继承
     `lua::SharedObject<T>`；
   - `Owned<T>` + `Close<T>`：VM 拥有的对象，控制块带 `closed` 检查，`close` 幂等，关闭后
     方法返回明确错误而不是 UAF；
   - 不在 Lua/C++ 间塞自由形态中间 table 或字符串命令流；跨边界用类型化 extern/method。
5. **解析健壮性与上限**：修掉整数键线性扫描造成的二次复杂度（按数组顺序遍历或改索引），
   给 run 数、格数、placement/link 数量、解析指令设置显式上限；超过上限点名拒绝，不一次性
   分配不可控内存。增加最坏交替图/畸形输入/未知键/版本错/超限的测试。
6. **验收**：上述契约的单元测试（往返、逐字节稳定、拒绝分支、上限、变异红线）；模块拆分
   后保持 `just gates` 全绿。

**落地形态**：`mesh_cell_map_io` 拆为接口 + `:parse`/`:write` 两个实现分区（避免接口超过
500 行）：`mesh_cell_map_io_parse.cppm` 管白名单/版本/RLE/摆放/link/上限，`mesh_cell_map_io_write.cppm`
管固定格式输出。默认上限（`CellMapParseLimits`）：源码 32 MiB、指令 50M、VM 内存 256 MiB、
格数 `kMaxCellMapCells`、单列 run 100 万、摆放 65534、links 100 万；测试用缩小上限逐项触发。
`LuaParseLimits`/`parseLuaConfigWithLimits` 在 `lua_config` 提供源码字节/指令预算/堆上限。
D2 的 lua_cpp 聚合语义目前只约束后续类型化 Lua 接口：本刀没有把 doc table 暴露成 C++ 结构体，
doc 文本仍由 `lua_config` 读取，模块头固定了 `Aggregate`/`Borrowed`/`Shared`/`Owned+Close` 规则。

### P2 地形归属 doc、保存目标与脏哈希——已完成（2026-12-16）

1. **地形合并进 doc 权威**：按 D3 把地形（三列：层/标志/外观、links、必要的地形身份/导入
   元数据）定义为 doc 自身的数据；启动/运行期只经一份 doc 解析入口。现有
   `terrain.rgl.lua` 降级为 DCC/导入中间输入（或保留为可选导入源，但不再与 doc 并列真相）。
   先定迁移/导入策略：已有 `terrain_source` doc 如何转成自包含 doc、`mesh_hash` 是否作为
   doc 的可选来源记录保留；`toLuaSource` 与引擎解析路径必须对同一份文件达成一致，不再出现
   「写侧删键、读侧拒绝」或「启动合并、帧首不认识」。
2. **保存路径**：明确写哪个文件（源树配置目录里的项目文件，不写会被 `just build` 覆盖的
   build 副本）、临时文件写完再原子改名、失败原因可读；单文档单次保存，先按同步实现测耗时，
   明显阻塞再考虑后台写盘。D5：暂不引入 ticket；保存结果先用现有观测/状态字段
   （若以后要另存、后台并发、取消，再按 ticket 开工条件评估）。
3. **hash 脏判断（D7）**：对规范化 doc 字节用仓库已有做法的非加密 64 位哈希（FNV-1a 一类，
   不用 `std::hash`、不把哈希写进 doc 文件格式本身）算内容摘要；会话记录
   `currentHash`、`savedHash`（成功保存时更新），`dirty = currentHash != savedHash`。
   撤销回到保存点应重新变干净；加载文件后的 `savedHash` 从**解析后重新规范化的 doc**算，
   不直接信磁盘上的旧文本字节，避免 writer 契约演进出假脏。哈希计算放会话发布或保存路径，
   不引入每帧额外全图扫描。
4. **验收**：地形归属后的往返/加载测试；保存→重读逐字段相等与失败归因；脏判断测试（编辑脏、
   保存干净、撤销回保存点干净、重开干净、加载旧格式按策略迁移或拒绝）。

**落地形态**：新增 `mesh_cell_map_doc`（`cellMapContentHash` + `writeCellMapFile`）；`CellMap`
增加可选 `terrainMesh`/`terrainMeshHash`，wire 键 `terrain_mesh`/`terrain_mesh_hash`；
`mergeTerrainDoc(docRoot, TerrainSidecar)` 是旧式 `terrain_source` doc 的迁移/导入入口（结果
带 provenance、自包含），`mergeTerrainDoc(docRoot, CellMap)` 保留旧测试半边。编辑器会话新增
`saveToFile`/`currentHash`/`savedHash`/`dirty`，保存失败不改保存点；`EditorCommandKind::Save`
走现有命令 FIFO + `EditorObservation.dirty`/状态行（不造 ticket）。`configs/input*.lua` 与
`rgl/base/input_map.cppm` 增 `editor.save`（Ctrl+S）动作；`qa/configs/village*` 仍是旧式
`terrain_source` 配置（作为旧式导入路径夹具，编辑器保存后即变自包含 doc）。判据 =
`tests/test_mesh_cell_map_doc.cppm`、`tests/test_mesh_cell_map_io.cppm`、
`tests/test_mesh_terrain_io.cppm`、`tests/test_mesh_cell_session.cppm`、`tests/test_editor_protocol.cppm`。

### P3 测量与后续——已完成（2026-12-16）

**测量工具**：`tools/cell_map_bench/main.cpp`（`just cell-map-bench`，EXCLUDE_FROM_ALL，不进
gates）。真实资产按 data 目录读入（旧式 `terrain_source` 走 `parseTerrainSidecar` +
`mergeTerrainDoc` 合并成自包含整图），固定跑两张 1500×1500 合成图。计时口径：Release，
预热一次后按目标 100 ms 自适应迭代 2–1000 次，报平均/最小毫秒；读数是本机墙钟（绑机器），
不作跨机红线。`toLuaSource` 内含一次 `validateCellMap`；`applyCellMap` 夹具为单图元池
（每条摆放一个实体、统一 1×1×1 资产尺寸；多图元组的成员写矩阵按成员数线性，量级不变）。

**测量读数**（strixhalo-gentoo，Release，2026-12-16）：

| 场景 | 规模 / 摆放 / links / RLE runs (L/F/T) | canonical payload | toLuaSource | parseCellMap | parseCellMapLua | validateCellMap | applyCellMap |
|---|---|---:|---:|---:|---:|---:|---:|
| 小村庄（`qa/configs/village`，旧式迁移） | 32×32 = 1024 格 / 30 / 2 / 17/11/77 | 4,817 B（4.70 KiB） | 0.0061 ms | 0.0153 ms | 0.2194 ms | 0.0016 ms | 0.0031 ms |
| 大村庄（`village_fantasy`，旧式迁移） | 64×64 = 4096 格 / 326 / 6 / 45/125/245 | 41,455 B（40.48 KiB） | 0.2243 ms | 0.3560 ms | 1.9827 ms | 0.1574 ms | 0.0428 ms |
| 1500² 平滑（9 带合成） | 2,250,000 格 / 1 / 1 / 9/1/1 | 722 B（0.71 KiB） | 2.0000 ms | 2.3037 ms | 2.5347 ms | 0.5145 ms | 0.0002 ms |
| 1500² 最坏交替（逐格 0/1） | 2,250,000 格 / 0 / 0 / 2,248,501/1/1 | 17,988,432 B（17.15 MiB） | 22.9067 ms | 118.6510 ms | 2,100.2831 ms | 0.5123 ms | 0.0000 ms |

- 前两行原磁盘文件：小村庄 3,919 B doc + 1,680 B sidecar；大村庄 37,437 B doc + 4,661 B sidecar
  （旧式拆分迁移为自包含后分别 4,817 / 41,455 B，无重复列）。`qa/configs/village_play` 同
  32×32、31 摆、2 links，自包含 4,927 B，耗时与小村庄同量级。
- 最坏交替行：默认 `CellMapParseLimits`（VM 内存 256 MiB）在 `parseCellMapLua` 直接拒绝
  （`解析超过内存上限 268435456 字节`；单列 run 上限 100 万也会挡）。上表耗时是放宽上限
  （run 250 万 / 源码 64 MiB / 指令 10 亿 / 内存 4 GiB）后测得的真实开销。
- 数值口径：表内为平均毫秒（最小毫秒约低 5–23%，见工具输出）；`parseCellMap` 是
  `LuaTable → CellMap`（不含 Lua VM），`parseCellMapLua` 是 `Lua 源码 → CellMap` 的完整
  装载入口（生产路径）。

**结论（为什么不马上换编码/分块）**：

- 真实村庄完全便宜：大村庄 64×64 / 326 摆只 40.5 KiB，整份源码装载约 2 ms，校验 0.16 ms、
  apply 0.043 ms。继续用现行 Lua 整图 doc，不引入二进制/压缩/通用序列化库（D1/D6）。
- payload 由 **RLE run 数 + 摆放/links** 主导，不是由格数主导：1500² 平滑图只有 722 B，
  整份装载 2.5 ms；1500² 最坏交替图 17.99 MB、完整装载 2.1 s，其中主要成本是 Lua VM 解析
  225 万张小表（`parseCellMap` 仅 119 ms），默认上限已把它挡在不可控内存之前。
- 分块存储/发布（P4 候选）维持**以后再说**：目前没有真实大地图需求；只有出现「真实大图
  + 高异质 RLE 密度导致整图成本不可接受」的量测证据时，才按计划做块内同一份规范化 doc
  语义的分块方案。热重载、links 编辑、多可站立面、剧本/事件序列化仍不在当前范围。

---

## 4. DCC 资产导出形态推荐（文档化）

> 这不是引擎内部格式；是对网格编辑器所吃 DCC 资产的组织建议。现有网格编辑器的 doc
> 只描述「这张图里有什么、在哪、怎么连」，网格/视觉资产由 DCC 侧导出。

推荐 **地形 / 建筑 / 植被分离**：

- **地形**：单独导出地形网格（及后续对应的逻辑地形数据）；地形有自己的尺度、分块/LOD、
  碰撞/可走性/连接件关系，不要把它和所有建筑/植被烘成一张不可拆的巨网。
- **建筑**：每类可摆放建筑（或建筑组）单独成资产，带自身 `asset.size`/分组等 sidecar
  元数据；编辑器的摆放、替换、缩放、实例复用都引用资产 ID，而不是从一张合并网格里切。
- **植被**：单独资产（可按种类或性能需要再分组），利用实例/摆放复用；不要把每棵树都
  烘进地形网格，否则改一棵树、换一种配置都要重导整张图。
- **不推荐**：一个 glb 里「地形 + 建筑 + 植被全部合在一起」交付。它会让地形编辑、建筑
  替换、植被密度调整、资产复用、加载粒度、LOD/碰撞和美术迭代互相绑架；这类内容应作为
  DCC 中的源场景，由导出流程拆成独立资产后再给引擎。
- 每个独立资产仍按其 sidecar 契约登记自身的固有事实（尺寸、材质、分组等）；doc 只记录
  「引用了哪个资产、放在哪、怎么连」，继续守住 doc 与资产 sidecar 的边界。

> **DCC 侧执行版（2026-12-16 落地）**：给 Blender / MCP agent 读的操作手册 =
> `goldensun_assets/.opencode/skills/dcc-asset-export/SKILL.md`（地形 / 建筑 / 植被分离导出、
> 每类可摆放资产单独 glb + sidecar、多部件 `groupId`、坐标/AABB/动画与校验流程）；
> `goldensun_assets/README.md` 顶部已指向该 skill。本节保留为引擎侧设计理由与边界说明。

---

## 5. 明确不做（当前范围）

- 不做通用编辑器 doc 格式 / 通用序列化框架 / 通用组件检查器。
- 暂时不换二进制、JSON 或自研 IR；D1 下先让 Lua 文本格式在网格编辑器里稳定演进。
- 不新增序列化/序列化绑定库；不把 `zstd`/`lz4` 传递依赖当可用依赖（需要压缩先用已登记的
  zlib，且到真实大 payload 需求再做）。
- 暂时不做 ticket 通道（D5）。
- 不改 glb 本体去承载全量编辑器状态；DCC 侧只做资产组织建议（§4），不造 glb 替代格式。
