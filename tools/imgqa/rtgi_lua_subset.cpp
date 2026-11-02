// rtgi_lua_subset.cpp —— lua 表字面量子集解析器的实现（接口与边界 → rtgi_lua_subset.h）。
#include "rtgi_lua_subset.h"

#include <cctype>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace RGL::imgqa {
namespace {

[[noreturn]] void luaFail(const std::string& file, const std::string& msg)
{
    throw std::runtime_error(file + ": lua 解析失败 —— " + msg);
}

struct LuaParser {
    const std::string& file;
    const std::string& src;
    size_t pos = 0;

    void skipWs()
    {
        for (;;) {
            while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos])))
                ++pos;
            if (pos + 1 < src.size() && src[pos] == '-' && src[pos + 1] == '-') {
                if (pos + 3 < src.size() && src[pos + 2] == '[' && src[pos + 3] == '[')
                    luaFail(file, "不支持长注释 --[==[（被消费的三份文件都没有它，出现 = 先读再扩）");
                while (pos < src.size() && src[pos] != '\n')
                    ++pos;
                continue;
            }
            return;
        }
    }

    bool eat(char c)
    {
        skipWs();
        if (pos < src.size() && src[pos] == c) {
            ++pos;
            return true;
        }
        return false;
    }

    void expect(char c)
    {
        if (!eat(c))
            luaFail(file, "期望 '" + std::string(1, c) + "'，位置 " + std::to_string(pos));
    }

    std::string ident()
    {
        skipWs();
        const size_t start = pos;
        while (pos < src.size() && (std::isalnum(static_cast<unsigned char>(src[pos]))
                                       || src[pos] == '_'))
            ++pos;
        if (pos == start)
            luaFail(file, "期望标识符，位置 " + std::to_string(start));
        return src.substr(start, pos - start);
    }

    LuaValue number()
    {
        skipWs();
        const size_t start = pos;
        if (pos < src.size() && (src[pos] == '-' || src[pos] == '+'))
            ++pos;
        while (pos < src.size() && (std::isdigit(static_cast<unsigned char>(src[pos]))
                                       || src[pos] == '.' || src[pos] == 'e' || src[pos] == 'E'
                                       || ((src[pos] == '-' || src[pos] == '+')
                                              && (src[pos - 1] == 'e' || src[pos - 1] == 'E'))))
            ++pos;
        LuaValue v;
        v.kind = LuaValue::Kind::Number;
        try {
            v.number = std::stod(src.substr(start, pos - start));
        } catch (const std::exception&) {
            luaFail(file, "数字解析失败：'" + src.substr(start, pos - start) + "'");
        }
        return v;
    }

    LuaValue stringLit()
    {
        const char quote = src[pos];
        LuaValue v;
        v.kind = LuaValue::Kind::String;
        ++pos;
        while (pos < src.size() && src[pos] != quote) {
            if (src[pos] == '\\') {
                ++pos;
                if (pos >= src.size())
                    break;
            }
            v.str.push_back(src[pos]);
            ++pos;
        }
        expect(quote);
        return v;
    }

    /// 表的一项：命名字段（`name = value`）或位置项（value，含裸布尔）。
    void item(LuaValue& v)
    {
        std::string key;
        LuaValue val = LuaValue {};
        bool ready = false;
        if (pos < src.size() && (std::isalpha(static_cast<unsigned char>(src[pos]))
                                   || src[pos] == '_')) {
            key = ident();
            skipWs();
            if (pos < src.size() && src[pos] == '=') {
                ++pos;
            } else if (key == "true" || key == "false") {
                // 裸布尔 = 位置项（`{ true, false }`；被消费的三份文件没有它，但它是
                // 子集内的合法 lua，读对它零成本，读错它才是坑）
                val.kind = LuaValue::Kind::Bool;
                val.boolean = key == "true";
                ready = true;
                key.clear();
            } else {
                luaFail(file, "标识符 '" + key + "' 后既不是 '=' 也不是布尔字面量"
                                 "（方法调用/索引语法不在子集里）");
            }
        }
        if (!ready)
            val = value();
        if (key.empty())
            v.items.push_back(std::move(val));
        else {
            v.names.push_back(std::move(key));
            v.vals.push_back(std::move(val));
        }
    }

    LuaValue table()
    {
        LuaValue v;
        v.kind = LuaValue::Kind::Table;
        expect('{');
        for (;;) {
            skipWs();
            if (eat('}'))
                return v;
            // 位置项 or 命名字段？（`name =` 之外的都是位置项；`[数字] =` 索引形态与函数
            // 调用被消费的三份文件都没有，出现即抛——见文件头）
            item(v);
            if (eat(','))
                continue;
            skipWs();
            if (eat('}'))
                return v;
            luaFail(file, "表项后期望 ',' 或 '}'，位置 " + std::to_string(pos));
        }
    }

    LuaValue value()
    {
        skipWs();
        if (pos >= src.size())
            luaFail(file, "值缺失（文件截断？）");
        if (src[pos] == '{')
            return table();
        if (src[pos] == '"' || src[pos] == '\'')
            return stringLit();
        if (src.compare(pos, 4, "true") == 0) {
            pos += 4;
            LuaValue v;
            v.kind = LuaValue::Kind::Bool;
            v.boolean = true;
            return v;
        }
        if (src.compare(pos, 5, "false") == 0) {
            pos += 5;
            LuaValue v;
            v.kind = LuaValue::Kind::Bool;
            v.boolean = false;
            return v;
        }
        if (std::isdigit(static_cast<unsigned char>(src[pos])) || src[pos] == '-'
            || src[pos] == '.')
            return number();
        luaFail(file, "不认识的 token，位置 " + std::to_string(pos) + "（子集 = 数字/字符串/布尔/表）");
    }

    LuaValue topLevel()
    {
        skipWs();
        if (src.compare(pos, 6, "return") == 0)
            pos += 6;
        LuaValue v = value();
        skipWs();
        eat(';');
        skipWs();
        if (pos != src.size())
            luaFail(file, "return 值之后还有内容（多返回值不在子集里）");
        return v;
    }
};

std::string readFileOrThrow(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到数据档: " + path);
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

}  // namespace

LuaValue parseLuaFile(const std::string& path)
{
    const std::string text = readFileOrThrow(path);
    LuaParser p {path, text};
    return p.topLevel();
}

}  // namespace RGL::imgqa
