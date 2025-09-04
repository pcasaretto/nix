#pragma once
///@file

#include <string_view>

namespace nix {

struct EvalState;
struct Value;

/**
 * Parse a string containing Lua code and create a corresponding Nix value.
 *
 * The Lua code is executed in a sandboxed environment with limited access
 * to system functions. The return value is converted to a Nix value according
 * to these rules:
 *
 * - nil -> null
 * - boolean -> boolean
 * - number -> int or float
 * - string -> string
 * - table (array) -> list
 * - table (dictionary) -> attrs
 *
 * @param state The evaluation state
 * @param s The Lua source code
 * @param v The value to store the result in
 */
void parseLua(EvalState & state, const std::string_view & s, Value & v);

/**
 * Exception thrown when Lua parsing fails.
 */
class LuaParseError : public std::exception {
    std::string message;
public:
    LuaParseError(const std::string & msg) : message(msg) {}
    const char* what() const noexcept override { return message.c_str(); }
};

} // namespace nix