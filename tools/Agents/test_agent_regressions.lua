-- Offline regression tests. Run with Ludo's Lua 5.2 interpreter from the repo root.
local json = json or require("json")
local agent = dofile("tools/Agents/deepseek-v4.1-flash.lua")
local tools = dofile("tools/Agents/agent_tools.lua")

local function call(name, args)
    return agent.execute_tool(name, json.encode(args))
end

local function check_file_policy()
    assert(not agent.tools_registry.fs_write)
    assert(agent.resolve_safe_path("tools/Agents/Generate Plugin.lua"))
    assert(not agent.resolve_safe_path("plugins/../outside.lua"))
    assert(not agent.resolve_safe_path("plugins/invalid:name.lua"))
    assert(not agent.resolve_safe_path("plugins/100%off/"))
    assert(not call("fs_read", { path = "plugins/cookies.txt" }))
    assert(not call("http_get", { url = "file:///not-a-network-url" }))
    assert(not agent.execute_tool("fs_read", "[]"))
end
check_file_policy()
tools.register_all(agent)
check_file_policy()

local former_http, former_ludo = http, ludo
local url = "https://example.invalid/"
http = { get = function() return "example text", 200, {} end }
assert(call("http_get", { url = url }))
assert(call("body_slice", { url = url }):find("example text", 1, true))
http.get = function() return "image body", 200, { ["content-type"] = "image/png" } end
assert(call("http_get", { url = url }):find("BINARY", 1, true))
assert(not call("body_slice", { url = url }))
ludo = { addURL = function() return false end }
assert(not call("ludo_process_url", { url = url }))
ludo.addURL = function() return true end
assert(call("ludo_process_url", { url = url }))

local empty = '{"choices":[{"finish_reason":"length","message":{"content":null,"tool_calls":null}}]}'
local tool_reply = '{"choices":[{"message":{"content":null,"reasoning_content":"reason",' ..
    '"tool_calls":[{"id":"call_1","type":"function","function":{"name":"test_echo","arguments":"{}"}}]}}]}'
local final = '{"choices":[{"message":{"content":"done"}}]}'
assert(agent.parse_response(empty).content == "")
assert(not agent.parse_response("null"))
assert(not agent.parse_response('{"choices":[{"message":{"tool_calls":[null]}}]}'))
-- Malformed shapes must return an error, never raise: an exception here would
-- escape before the async completion callback and leave the UI waiting.
for _, body in ipairs({
    '{"choices":null}',
    '{"choices":[]}',
    '{"choices":"str"}',
    '{"choices":[null]}',
    '{"choices":[{"message":null}]}',
    '{"choices":[{"message":"str"}]}',
}) do
    local ok, resp, err = pcall(agent.parse_response, body)
    assert(ok, "parse_response raised for " .. body)
    assert(resp == nil and type(err) == "string", "expected error for " .. body)
end
agent.register_tool("test_echo", "function_", { type = "object" }, function() return "echo" end)
local function mock_rounds()
    local requests = 0
    return function(_, body)
        requests = requests + 1
        local req = json.decode(body)
        if requests == 1 then
            assert(req.max_tokens == 256)
            for _, tool in ipairs(req.tools) do
                if tool["function"].name == "test_echo" then
                    assert(tool["function"].description == "function_")
                end
            end
            return empty, 200
        end
        assert(req.max_tokens == agent.max_tokens)
        if requests == 2 then return tool_reply, 200 end
        assert(req.messages[2].reasoning_content == "reason")
        assert(req.messages[3].tool_call_id == "call_1" and req.messages[3].content == "echo")
        return final, 200
    end
end
local opts = { enable_tools = true, max_tokens = 256, use_plugin_rules = false }
http.post = mock_rounds()
assert(assert(agent.ask("test", opts)).content == "done")
local pending, async_post = nil, mock_rounds()
http.post_async = function(endpoint, body, _, cb)
    local response, status = async_post(endpoint, body)
    pending = function() cb(response, status) end
end
local result
agent.ask_async("test", opts, function(resp, err) result = assert(resp, err) end)
while pending do
    local cb = pending
    pending = nil
    cb()
end
assert(result.content == "done")
http.post_async = function() return false, "queue full" end
local rejected
agent.ask_async("test", opts, function(resp, err)
    assert(not resp and err == "queue full")
    rejected = true
end)
assert(rejected)
http.post = function() return tool_reply, 200 end
local limited, limit_err = agent.ask("test", { enable_tools = true, max_tool_rounds = 0 })
assert(limited and limit_err == nil)
assert(limited.tool_round_limit and limited.content:find("stopped after 0 tool rounds", 1, true))

-- The async path must apply the same notice: a tool-only reply at the limit
-- must not reach the UI looking like a blank success.
local async_limited
http.post_async = function(_, body, _, cb)
    pending = function() cb(tool_reply, 200) end
    return true
end
agent.ask_async("test", { enable_tools = true, max_tool_rounds = 0 },
    function(resp, err) async_limited = { resp = resp, err = err } end)
while pending do
    local cb = pending
    pending = nil
    cb()
end
assert(async_limited and async_limited.resp and async_limited.err == nil)
assert(async_limited.resp.tool_round_limit)
assert(async_limited.resp.content:find("stopped after 0 tool rounds", 1, true))

-- A malformed reply in the async path must complete with an error, not hang.
assert(agent.parse_response('{"error":null,"choices":[{"message":{"content":"ok"}}]}').content == "ok")
for _, body in ipairs({
    '{"choices":null}',
    '{"error":42}',
    '{"choices":[{"message":{"tool_calls":[{"id":"call_1","function":null}]}}]}',
    '{"choices":[{"message":{"tool_calls":[{"id":"call_1","function":{"name":"test_echo","arguments":null}}]}}]}',
}) do
    local async_bad
    http.post_async = function(_, _, _, cb)
        pending = function() cb(body, 200) end
        return true
    end
    agent.ask_async("test", opts, function(resp, err) async_bad = { resp = resp, err = err } end)
    while pending do
        local cb = pending
        pending = nil
        cb()
    end
    assert(async_bad and async_bad.resp == nil and type(async_bad.err) == "string")
end

http, ludo = former_http, former_ludo
print("Agent offline regression tests passed")
