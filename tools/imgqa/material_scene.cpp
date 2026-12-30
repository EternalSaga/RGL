//
// material_scene.cpp —— material_scene.h 的实现（scene.lua → 多 glb 全局 primitive 表）。
//
#include "material_scene.h"
#include "engine_profile_camera.h"  // deliveryEffectiveSceneProfileName（playground profile / scene_profile）
#include "imgqa.h"
#include "imgqa_lua_data.h"

#include <filesystem>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace Knodax::imgqa {
std::vector<std::string> sceneModelFiles(const LuaValue& sceneRoot)
{
    const LuaValue* entities = sceneRoot.find("entities");
    if (entities == nullptr || entities->kind != LuaValue::Kind::Table || entities->items.empty())
        throw std::invalid_argument("material-scene: scene.lua 缺非空 entities 表");
    std::vector<std::string> files;
    for (size_t i = 0; i < entities->items.size(); ++i) {
        const LuaValue& ent = entities->items[i];
        if (ent.kind != LuaValue::Kind::Table)
            throw std::invalid_argument("material-scene: entities[" + std::to_string(i) + "] 不是表");
        const LuaValue* file = ent.find("file");
        if (file == nullptr)
            continue;  // 灯 / 纯实体：不占 objectSlot
        if (file->kind != LuaValue::Kind::String || file->str.empty())
            throw std::invalid_argument("material-scene: entities[" + std::to_string(i)
                + "].file 必须是非空字符串");
        files.push_back(file->str);
    }
    if (files.empty())
        throw std::invalid_argument("material-scene: entities 里没有任何带 file 的模型实体");
    return files;
}

std::vector<GlbPrim> loadScenePrimitives(const std::string& scenePath,
    const std::string& modelsDir)
{
    // scene.lua 的 entities 可能已下沉到场景档（且声明 shader_playground 时由 playground
    // profile 选档）——与引擎同一生效口径，而不是直接读 scene.lua 顶层 entities。
    const std::filesystem::path sceneFile(scenePath);
    const std::string profile
        = deliveryEffectiveSceneProfileName(sceneFile.parent_path().string());
    const std::string effectivePath = profile.empty()
        ? scenePath
        : (sceneFile.parent_path() / "scenes" / (profile + ".lua")).string();
    const LuaValue root = parseLuaFile(effectivePath,
        profile.empty() ? LuaDataRole::ConfigEngine : LuaDataRole::ConfigScene);
    const std::vector<std::string> files = sceneModelFiles(root);
    const std::filesystem::path dir = modelsDir.empty()
        ? std::filesystem::path(projectRoot()) / "build/kdx/models"
        : std::filesystem::path(modelsDir);
    std::map<std::string, std::vector<GlbPrim>> cache;
    std::vector<GlbPrim> out;
    int32_t nextIndex = 0;
    for (const std::string& file : files) {
        const std::string path = (dir / std::filesystem::path(file).filename()).string();
        auto it = cache.find(path);
        if (it == cache.end())
            it = cache.emplace(path, parseGlbPrimitives(path)).first;
        for (GlbPrim prim : it->second) {
            prim.index = nextIndex++;  // 全局 objectSlot；局部 index 只在该 glb 内有效
            out.push_back(std::move(prim));
        }
    }
    return out;
}

}  // namespace Knodax::imgqa
