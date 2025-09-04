#include "nix/expr/primops.hh"
#include "nix/expr/eval-inline.hh"
#include "nix/expr/lua-to-value.hh"

namespace nix {

static void prim_fromLua(EvalState & state, const PosIdx pos, Value ** args, Value & val)
{
    auto lua = state.forceStringNoCtx(*args[0], pos, "while evaluating the argument passed to builtins.fromLua");

    try {
        parseLua(state, lua, val);
    } catch (LuaParseError & e) {
        state.error<EvalError>("while parsing Lua: %s", e.what()).atPos(pos).debugThrow();
    }
}

static RegisterPrimOp primop_fromLua(
    {.name = "fromLua",
     .args = {"e"},
     .doc = R"(
      Convert a Lua expression to a Nix value. The Lua code is executed in a
      sandboxed environment with access to basic language features but without
      filesystem, network, or system access.

      For example,

      ```nix
      builtins.fromLua ''
        return {
          x = 1,
          y = "hello",
          nested = { a = true, b = nil },
          list = {1, 2, 3}
        }
      ''
      ```

      returns the value `{ x = 1; y = "hello"; nested = { a = true; b = null; }; list = [ 1 2 3 ]; }`.

      The following conversions are applied:
      - `nil` becomes `null`
      - `boolean` values are preserved
      - `number` values become `int` or `float`
      - `string` values are preserved
      - `table` with consecutive integer keys starting at 1 becomes a `list`
      - Other `table` values become attribute sets

      Circular references in tables are not allowed and will result in an error.
      The Lua code is subject to memory and execution time limits to prevent
      resource exhaustion.
    )",
     .fun = prim_fromLua});

} // namespace nix