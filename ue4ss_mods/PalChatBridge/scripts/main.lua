-- =============================================================================
-- PalChatBridge - UE4SS Lua Mod
-- Sends in-game chat messages to a Discord webhook.
-- Lua-only, compatible with Linux and Windows UE4SS builds.
-- =============================================================================

local PLUGIN = {
    name = "PalChatBridge",
    version = "1.0.0",
    config = {}
}

local CONFIG_FILE = "PalChatBridge.json"

-- =============================================================================
-- LOGGING
-- =============================================================================
local LOG_FILE = "PalChatBridge.log"

local function WriteLog(line)
    local f = io.open(LOG_FILE, "a")
    if f then
        f:write(os.date("%Y-%m-%d %H:%M:%S") .. " " .. line .. "\n")
        f:close()
    end
end

local function Log(msg)
    local line = "[INFO] " .. tostring(msg)
    print(line)
    WriteLog(line)
end

local function Err(msg)
    local line = "[ERR] " .. tostring(msg)
    print(line)
    WriteLog(line)
end

local function Debug(msg)
    if PLUGIN.config and PLUGIN.config.debug_mode then
        local line = "[DEBUG] " .. tostring(msg)
        print(line)
        WriteLog(line)
    end
end

-- =============================================================================
-- MINIMAL JSON PARSER
-- =============================================================================
local function Trim(s)
    if not s then return "" end
    return s:match("^%s*(.-)%s*$") or ""
end

local function ParseJsonObject(text)
    local obj = {}
    text = text:sub(2, -2)
    local i = 1
    while i <= #text do
        -- skip whitespace and commas
        local c = text:sub(i, i)
        while c == " " or c == "\t" or c == "\n" or c == "\r" or c == "," do
            i = i + 1
            if i > #text then break end
            c = text:sub(i, i)
        end
        if i > #text or c == "" then break end

        -- read key
        if c == '"' then
            local key_end = text:find('"', i + 1)
            while key_end and text:sub(key_end - 1, key_end - 1) == "\\" do
                key_end = text:find('"', key_end + 1)
            end
            if not key_end then break end
            local key = text:sub(i + 1, key_end - 1)
            i = key_end + 1
            -- skip to colon
            while i <= #text do
                local ch = text:sub(i, i)
                if ch == ":" then i = i + 1 break end
                i = i + 1
            end
            -- skip whitespace
            while i <= #text do
                local ch = text:sub(i, i)
                if ch == " " or ch == "\t" or ch == "\n" or ch == "\r" then i = i + 1 else break end
            end

            -- parse value
            local val = nil
            local ch = text:sub(i, i)
            if ch == '"' then
                local ve = text:find('"', i + 1)
                while ve and text:sub(ve - 1, ve - 1) == "\\" do
                    ve = text:find('"', ve + 1)
                end
                if ve then
                    val = text:sub(i + 1, ve - 1)
                    i = ve + 1
                end
            elseif ch == "[" then
                -- array: collect until matching ]
                local depth = 1
                local start = i
                i = i + 1
                while i <= #text and depth > 0 do
                    local a = text:sub(i, i)
                    if a == "[" then depth = depth + 1
                    elseif a == "]" then depth = depth - 1 end
                    i = i + 1
                end
                val = text:sub(start, i - 1)
            elseif ch == "{" then
                local depth = 1
                local start = i
                i = i + 1
                while i <= #text and depth > 0 do
                    local a = text:sub(i, i)
                    if a == "{" then depth = depth + 1
                    elseif a == "}" then depth = depth - 1 end
                    i = i + 1
                end
                val = text:sub(start, i - 1)
            elseif text:sub(i, i + 3):lower() == "true" then
                val = true
                i = i + 4
            elseif text:sub(i, i + 4):lower() == "false" then
                val = false
                i = i + 5
            elseif text:sub(i, i + 3):lower() == "null" then
                val = nil
                i = i + 4
            else
                -- number
                local num_end = i
                while num_end <= #text do
                    local n = text:sub(num_end, num_end)
                    if n:match("[%-%.eE+%d]") then
                        num_end = num_end + 1
                    else
                        break
                    end
                end
                local num_str = text:sub(i, num_end - 1)
                val = tonumber(num_str)
                i = num_end
            end

            obj[key] = val
        else
            i = i + 1
        end
    end
    return obj
end

local function ParseJsonArray(text)
    local arr = {}
    text = text:sub(2, -2)
    local i = 1
    while i <= #text do
        -- skip whitespace/commas
        local c = text:sub(i, i)
        while c == " " or c == "\t" or c == "\n" or c == "\r" or c == "," do
            i = i + 1
            if i > #text then break end
            c = text:sub(i, i)
        end
        if i > #text then break end

        local ch = text:sub(i, i)
        if ch == '"' then
            local ve = text:find('"', i + 1)
            while ve and text:sub(ve - 1, ve - 1) == "\\" do
                ve = text:find('"', ve + 1)
            end
            if ve then
                table.insert(arr, text:sub(i + 1, ve - 1))
                i = ve + 1
            end
        elseif ch == "{" then
            local depth = 1
            local start = i
            i = i + 1
            while i <= #text and depth > 0 do
                local a = text:sub(i, i)
                if a == "{" then depth = depth + 1
                elseif a == "}" then depth = depth - 1 end
                i = i + 1
            end
            table.insert(arr, text:sub(start, i - 1))
        else
            -- number / boolean etc
            local end_pos = i
            while end_pos <= #text do
                local e = text:sub(end_pos, end_pos)
                if e == "," or e == " " or e == "\n" or e == "\r" or e == "\t" then break end
                end_pos = end_pos + 1
            end
            local token = Trim(text:sub(i, end_pos - 1))
            if token:lower() == "true" then
                table.insert(arr, true)
            elseif token:lower() == "false" then
                table.insert(arr, false)
            elseif token:lower() == "null" then
                table.insert(arr, nil)
            else
                table.insert(arr, tonumber(token) or token)
            end
            i = end_pos
        end
    end
    return arr
end

local function ParseJson(text)
    if not text or Trim(text) == "" then return {} end
    local s = Trim(text)
    local first = s:sub(1, 1)
    if first == "{" then
        return ParseJsonObject(s)
    elseif first == "[" then
        return ParseJsonArray(s)
    end
    return {}
end

local function JsonEscape(s)
    if not s then return "" end
    s = tostring(s)
    s = s:gsub("\\", "\\\\")
    s = s:gsub('"', '\\"')
    s = s:gsub("\n", "\\n")
    s = s:gsub("\r", "\\r")
    s = s:gsub("\t", "\\t")
    return s
end


-- =============================================================================
-- CONFIG
-- =============================================================================
local function LoadConfig()
    local defaults = {
        enabled = true,
        debug_mode = false,
        webhook_url = "",
        server_name = "Palworld Server",
        avatar_url = "",
        message_format = "**[{server}] {player}:** {message}",
        send_player_messages = true,
        send_system_messages = false,
        send_admin_prefix = "!",
        ignore_prefixes = { "!", "/" },
        max_message_length = 1900,
        rate_limit_ms = 1000,
        server_log_file = ""
    }

    local f = io.open(CONFIG_FILE, "r")
    if not f then
        PLUGIN.config = defaults
        Log("Config file not found, using defaults: " .. CONFIG_FILE)
        return
    end

    local content = f:read("*a")
    f:close()
    local parsed = ParseJson(content)
    if not parsed or next(parsed) == nil then
        parsed = {}
        Err("Config parse error, using defaults")
    end

    for k, v in pairs(defaults) do
        if parsed[k] ~= nil then
            PLUGIN.config[k] = parsed[k]
        else
            PLUGIN.config[k] = v
        end
    end

    -- Normalize ignore_prefixes to array of strings
    if type(PLUGIN.config.ignore_prefixes) ~= "table" then
        PLUGIN.config.ignore_prefixes = defaults.ignore_prefixes
    end
end

-- =============================================================================
-- DISCORD WEBHOOK
-- =============================================================================
local function BuildDiscordJson(player_name, message)
    local text = PLUGIN.config.message_format
    text = text:gsub("{server}", JsonEscape(PLUGIN.config.server_name))
    text = text:gsub("{player}", JsonEscape(player_name))
    text = text:gsub("{message}", JsonEscape(message))

    local payload = '{"content":"' .. text .. '"'
    if PLUGIN.config.avatar_url and PLUGIN.config.avatar_url ~= "" then
        payload = payload .. ',"avatar_url":"' .. JsonEscape(PLUGIN.config.avatar_url) .. '"'
    end
    payload = payload .. '}'
    return payload
end

local function ShouldSend(player_name, message)
    if not PLUGIN.config.enabled then return false end
    if not PLUGIN.config.webhook_url or PLUGIN.config.webhook_url == "" then
        Debug("No webhook_url configured, skipping")
        return false
    end

    -- Strip leading whitespace
    message = Trim(message)
    if message == "" then return false end

    -- Ignore messages starting with configured prefixes
    for _, prefix in ipairs(PLUGIN.config.ignore_prefixes) do
        if message:find(prefix, 1, true) == 1 then
            Debug("Message ignored by prefix: " .. prefix)
            return false
        end
    end

    -- System messages (no player name) optional
    if (not player_name or player_name == "") and not PLUGIN.config.send_system_messages then
        return false
    end

    return true
end

-- Rate limiting state for curl fallback
local last_send_time = 0
local pending_messages = {}

local function SendViaCurl(player_name, message)
    local payload = BuildDiscordJson(player_name, message)
    local url = PLUGIN.config.webhook_url

    local is_windows = package.config:sub(1, 1) == "\\"
    local tmp_file = is_windows and "palchatbridge_payload.json" or "/tmp/palchatbridge_payload.json"

    local f = io.open(tmp_file, "w")
    if not f then
        Err("Failed to write payload temp file: " .. tmp_file)
        return
    end
    f:write(payload)
    f:close()

    local cmd
    if is_windows then
        cmd = string.format('start /b "" curl -s -o nul -H "Content-Type: application/json" -d "@%s" "%s" > PalChatBridge_curl.log 2>&1', tmp_file, url)
    else
        cmd = string.format('(unset LD_PRELOAD; curl -s -o /dev/null -H "Content-Type: application/json" -d "@%s" "%s" > /tmp/palchatbridge_curl.log 2>&1) &', tmp_file, url)
    end

    Debug("Executing: " .. cmd)
    local ok, err = pcall(os.execute, cmd)
    if not ok then
        Err("curl send failed: " .. tostring(err))
    else
        Debug("Webhook request dispatched via curl")
    end

    os.remove(tmp_file)
end

local function SendDiscordWebhook(player_name, message)
    if not ShouldSend(player_name, message) then return end

    if PalChatBridge_Send then
        local ok, err = pcall(PalChatBridge_Send, player_name, message)
        if not ok then
            Err("PalChatBridge_Send failed: " .. tostring(err))
        else
            Debug("Message sent via C++ PalChatBridge_Send")
        end
        return
    end

    local now = os.time()
    local rate_sec = (PLUGIN.config.rate_limit_ms or 1000) / 1000
    if now - last_send_time < rate_sec then
        table.insert(pending_messages, { player_name, message })
        Debug("Rate limited, queued message")
        return
    end
    last_send_time = now

    SendViaCurl(player_name, message)

    if #pending_messages > 0 then
        local next_msg = table.remove(pending_messages, 1)
        local delay_ms = PLUGIN.config.rate_limit_ms or 1000
        if Delay then
            Delay(delay_ms, function()
                SendDiscordWebhook(next_msg[1], next_msg[2])
            end)
        end
    end
end

-- =============================================================================
-- INITIALISIERUNG
-- =============================================================================
Log("========================================")
Log(PLUGIN.name .. " v" .. PLUGIN.version)
Log("========================================")

LoadConfig()

if not PLUGIN.config.enabled then
    Log("PalChatBridge is disabled in config.")
    return
end

if PLUGIN.config.debug_mode then
    Log("Debug mode enabled")
end

if not PLUGIN.config.webhook_url or PLUGIN.config.webhook_url == "" then
    Err("webhook_url not configured. Please set it in " .. CONFIG_FILE)
    return
end

if PalChatBridge_Send then
    Log("C++ .so geladen - Chat-Log-Watcher laeuft im C++ Mod (main.cpp on_update).")
else
    Log("C++ .so NICHT geladen - Chat-Bridge ist INAKTIV. Pruefe ue4ss_mods/PalChatBridge/libs/main.so")
end

Log("PalChatBridge initialisiert (Lua-Teil).")
