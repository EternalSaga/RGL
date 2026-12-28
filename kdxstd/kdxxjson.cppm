// kdxxjson.cppm — nlohmann::json 包装模块（全仓唯一 json 出口）
// 为什么单独成模块：nlohmann/json.hpp 是重模板头，进各 .cppm 的 GMF 会让每个 PCM 重复携带。

module;
#include <nlohmann/json.hpp>

export module kdxxjson;

export namespace nlohmann {
using nlohmann::json;
}  // namespace nlohmann
