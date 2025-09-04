#include "nix/expr/lua-to-value.hh"
#include "nix/expr/eval.hh"
#include "nix/expr/value.hh"

#include <lua.hpp>
#include <unordered_set>
#include <memory>

namespace nix {

namespace {

// Custom allocator to track memory usage
struct LuaAllocatorData {
    size_t totalAllocated = 0;
    static constexpr size_t MAX_MEMORY = 32 * 1024 * 1024; // 32MB limit
};

void* luaAllocator(void* ud, void* ptr, size_t osize, size_t nsize) {
    LuaAllocatorData* data = static_cast<LuaAllocatorData*>(ud);
    
    if (nsize == 0) {
        // Free
        data->totalAllocated -= osize;
        free(ptr);
        return nullptr;
    } else if (ptr == nullptr) {
        // Allocate
        if (data->totalAllocated + nsize > LuaAllocatorData::MAX_MEMORY) {
            return nullptr; // Out of memory
        }
        data->totalAllocated += nsize;
        return malloc(nsize);
    } else {
        // Realloc
        if (data->totalAllocated - osize + nsize > LuaAllocatorData::MAX_MEMORY) {
            return nullptr; // Out of memory
        }
        void* result = realloc(ptr, nsize);
        if (result) {
            data->totalAllocated = data->totalAllocated - osize + nsize;
        }
        return result;
    }
}

// Hook for limiting execution time/instructions
void luaHook(lua_State* L, lua_Debug* ar) {
    static int instructionCount = 0;
    static constexpr int MAX_INSTRUCTIONS = 1000000; // 1M instructions
    
    instructionCount++;
    if (instructionCount > MAX_INSTRUCTIONS) {
        luaL_error(L, "instruction limit exceeded");
    }
}

// Convert Lua value at stack index to Nix value
void luaValueToNixValue(lua_State* L, int index, EvalState& state, Value& v, 
                        std::unordered_set<const void*>& visited) {
    // Convert negative indices to positive
    if (index < 0) {
        index = lua_gettop(L) + index + 1;
    }
    
    int type = lua_type(L, index);
    
    switch (type) {
        case LUA_TNIL:
            v.mkNull();
            break;
            
        case LUA_TBOOLEAN:
            v.mkBool(lua_toboolean(L, index));
            break;
            
        case LUA_TNUMBER:
            if (lua_isinteger(L, index)) {
                v.mkInt(lua_tointeger(L, index));
            } else {
                v.mkFloat(lua_tonumber(L, index));
            }
            break;
            
        case LUA_TSTRING: {
            size_t len;
            const char* str = lua_tolstring(L, index, &len);
            std::string_view s(str, len);
            forceNoNullByte(s);
            v.mkString(s);
            break;
        }
        
        case LUA_TTABLE: {
            const void* tablePtr = lua_topointer(L, index);
            if (visited.count(tablePtr)) {
                throw LuaParseError("circular reference in Lua table");
            }
            visited.insert(tablePtr);
            
            // Determine if this is an array or a dictionary
            bool isArray = true;
            lua_Integer expectedIndex = 1;
            lua_Integer maxIndex = 0;
            
            // First pass: check if it's a valid array
            lua_pushnil(L);
            while (lua_next(L, index) != 0) {
                if (lua_type(L, -2) != LUA_TNUMBER || !lua_isinteger(L, -2)) {
                    isArray = false;
                    lua_pop(L, 2); // pop key and value
                    break;
                }
                
                lua_Integer key = lua_tointeger(L, -2);
                if (key > maxIndex) maxIndex = key;
                lua_pop(L, 1); // pop value, keep key for next iteration
            }
            
            // If it looks like an array, verify indices are consecutive starting from 1
            if (isArray && maxIndex > 0) {
                for (lua_Integer i = 1; i <= maxIndex; i++) {
                    lua_pushinteger(L, i);
                    int type = lua_gettable(L, index);
                    if (type == LUA_TNIL) {
                        isArray = false;
                        lua_pop(L, 1);
                        break;
                    }
                    lua_pop(L, 1);
                }
            }
            
            if (isArray && maxIndex > 0) {
                // Convert to Nix list
                auto list = state.buildList(maxIndex);
                for (lua_Integer i = 1; i <= maxIndex; i++) {
                    lua_pushinteger(L, i);
                    lua_gettable(L, index);
                    luaValueToNixValue(L, -1, state, *(list[i-1] = state.allocValue()), visited);
                    lua_pop(L, 1);
                }
                v.mkList(list);
            } else {
                // Convert to Nix attrs
                std::vector<std::pair<std::string, Value*>> attrs;
                
                lua_pushnil(L);
                while (lua_next(L, index) != 0) {
                    // Key is at -2, value is at -1
                    const char* keyStr = nullptr;
                    
                    if (lua_type(L, -2) == LUA_TSTRING) {
                        keyStr = lua_tostring(L, -2);
                    } else if (lua_type(L, -2) == LUA_TNUMBER) {
                        lua_pushvalue(L, -2);
                        keyStr = lua_tostring(L, -1);
                        lua_pop(L, 1);
                    } else {
                        lua_pop(L, 2);
                        throw LuaParseError("table keys must be strings or numbers");
                    }
                    
                    std::string key(keyStr);
                    forceNoNullByte(key);
                    
                    Value* attrValue = state.allocValue();
                    luaValueToNixValue(L, -1, state, *attrValue, visited);
                    attrs.emplace_back(std::move(key), attrValue);
                    
                    lua_pop(L, 1); // pop value, keep key for next iteration
                }
                
                auto bindings = state.buildBindings(attrs.size());
                for (auto& [key, value] : attrs) {
                    bindings.insert(state.symbols.create(key), value);
                }
                v.mkAttrs(bindings);
            }
            
            visited.erase(tablePtr);
            break;
        }
        
        default:
            throw LuaParseError("unsupported Lua type: " + std::string(lua_typename(L, type)));
    }
}

} // anonymous namespace

void parseLua(EvalState & state, const std::string_view & s, Value & v)
{
    LuaAllocatorData allocData;
    lua_State* L = lua_newstate(luaAllocator, &allocData);
    
    if (!L) {
        throw LuaParseError("failed to create Lua state");
    }
    
    // Use RAII for cleanup
    std::unique_ptr<lua_State, void(*)(lua_State*)> luaGuard(L, [](lua_State* state) {
        if (state) lua_close(state);
    });
    
    // Load safe subset of standard libraries
    luaL_openlibs(L);
    
    // Remove dangerous functions
    const char* dangerousFunctions[] = {
        "dofile", "loadfile", "require", "load", "loadstring", "rawget", "rawset",
        nullptr
    };
    
    for (const char** func = dangerousFunctions; *func; ++func) {
        lua_pushnil(L);
        lua_setglobal(L, *func);
    }
    
    // Remove dangerous modules
    const char* dangerousModules[] = {
        "io", "os", "debug", "package", nullptr
    };
    
    for (const char** mod = dangerousModules; *mod; ++mod) {
        lua_pushnil(L);
        lua_setglobal(L, *mod);
    }
    
    // Set execution hook
    lua_sethook(L, luaHook, LUA_MASKCOUNT, 1000);
    
    // Execute the Lua code
    std::string luaCode(s);
    int result = luaL_loadstring(L, luaCode.c_str());
    if (result != LUA_OK) {
        const char* error = lua_tostring(L, -1);
        throw LuaParseError("Lua syntax error: " + std::string(error ? error : "unknown error"));
    }
    
    result = lua_pcall(L, 0, 1, 0);
    if (result != LUA_OK) {
        const char* error = lua_tostring(L, -1);
        throw LuaParseError("Lua runtime error: " + std::string(error ? error : "unknown error"));
    }
    
    // Convert the result to a Nix value
    if (lua_gettop(L) == 0) {
        v.mkNull();
    } else {
        std::unordered_set<const void*> visited;
        luaValueToNixValue(L, -1, state, v, visited);
    }
}

} // namespace nix