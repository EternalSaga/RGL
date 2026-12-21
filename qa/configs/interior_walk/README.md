# interior_walk（三场景切换验收：village_exterior → interior_ground → interior_upper）

- 三个场景档（`scenes/`）各自带 `cell_map` 与 `play` 块；`data/` 下是对应 doc。
- 运行时模型从 NAS 拷到 `build/rgl/models/`（village_*.glb/rgl.lua 与 two_story_interior/export/*）。
- 无头验收例：
```bash
RGL_SCENE_PROBE="5:load:interior_ground;12:load:interior_upper;20:load:village_exterior;28:quit" \
python3 tools/smoke.py smoke --config-base qa/configs/interior_walk --frames 30
```
