[
  # Test basic data types
  (builtins.fromLua ''
    return {
      bool_true = true,
      bool_false = false,
      number_int = 42,
      number_float = 3.14,
      string_value = "hello world",
      empty_table = {}
    }
  '')

  # Test arrays (tables with consecutive integer keys starting at 1)
  (builtins.fromLua ''
    return {
      simple_array = {1, 2, 3},
      mixed_array = {1, "two", true},
      nested_array = {{1, 2}, {3, 4}},
      string_array = {"hello", "world", "from", "lua"}
    }
  '')

  # Test dictionary tables
  (builtins.fromLua ''
    return {
      simple_dict = {
        name = "John",
        age = 30,
        city = "New York"
      },
      nested_dict = {
        person = {
          name = "Alice",
          details = {
            age = 25,
            hobbies = {"reading", "coding"}
          }
        }
      }
    }
  '')

  # Test mixed structures
  (builtins.fromLua ''
    return {
      x = 1,
      y = "hello",
      nested = { a = true },
      list = {1, 2, 3},
      complex = {
        users = {
          {name = "Alice", id = 1},
          {name = "Bob", id = 2}
        },
        config = {
          debug = true,
          timeout = 30.5
        }
      }
    }
  '')

  # Test computation in Lua
  (builtins.fromLua ''
    local result = {}
    for i = 1, 5 do
      result[i] = i * i
    end
    return {
      squares = result,
      sum = 1 + 2 + 3 + 4 + 5
    }
  '')
]