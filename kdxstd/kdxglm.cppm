// kdxglm.cppm — GLM 包装模块（全仓唯一 glm 出口）
// 为什么单独成模块：glm 是重模板头，进各 .cppm 的 GMF 会让每个 PCM 重复携带一份 AST。
// 编译宏必须与项目一致（KDX_GLM_DEFINES，由根 CMakeLists.txt 统一挂到本 target）。
// 注意：glm 的自由运算符不是成员，必须逐个 `using glm::operator*;` 导出，否则 importer
// 只能看见类型、看不见 `a * b` / `a == b`（实测）。

module;
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

export module kdxglm;

export namespace glm {
// 向量 / 矩阵 / 四元数类型
using glm::dmat3;
using glm::dmat4;
using glm::dquat;
using glm::dvec2;
using glm::dvec3;
using glm::dvec4;
using glm::ivec2;
using glm::ivec3;
using glm::ivec4;
using glm::mat;
using glm::mat2;
using glm::mat3;
using glm::mat4;
using glm::quat;
using glm::u16vec4;
using glm::u32vec2;
using glm::uvec2;
using glm::uvec3;
using glm::uvec4;
using glm::vec2;
using glm::vec3;
using glm::vec4;
using glm::length_t;

// 数学函数
using glm::any;
using glm::clamp;
using glm::cross;
using glm::degrees;
using glm::dot;
using glm::greaterThan;
using glm::inverse;
using glm::length;
using glm::lookAt;
using glm::make_mat4;
using glm::make_vec3;
using glm::mat3_cast;
using glm::mat4_cast;
using glm::max;
using glm::min;
using glm::mix;
using glm::normalize;
using glm::ortho;
using glm::perspective;
using glm::quat_cast;
using glm::radians;
using glm::rotate;
using glm::scale;
using glm::slerp;
using glm::translate;
using glm::transpose;
using glm::value_ptr;

// packing / 常量
using glm::half_pi;
using glm::packHalf2x16;
using glm::pi;
using glm::unpackHalf1x16;
using glm::unpackHalf2x16;

// 自由运算符（ADL 不会把另一模块 GMF 里的 glm 运算符带给 importer）
using glm::operator+;
using glm::operator-;
using glm::operator*;
using glm::operator/;
using glm::operator==;
using glm::operator!=;
}  // namespace glm
