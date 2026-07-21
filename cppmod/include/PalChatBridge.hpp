#pragma once

#include <Mod/CppUserModBase.hpp>
#include <String/StringType.hpp>

#include <atomic>
#include <string>
#include <thread>
#include <mutex>
#include <queue>
#include <vector>
#include <chrono>

namespace RC::LuaMadeSimple { class Lua; }

class PalChatBridgeMod : public RC::CppUserModBase
{
public:
    PalChatBridgeMod();
    ~PalChatBridgeMod() override;

    auto on_update() -> void override;
    auto on_lua_start(RC::StringViewType mod_name,
                      RC::LuaMadeSimple::Lua& lua,
                      RC::LuaMadeSimple::Lua& main_lua,
                      RC::LuaMadeSimple::Lua& async_lua,
                      RC::LuaMadeSimple::Lua* hook_lua) -> void override;

    bool IsEnabled() const { return m_config.enabled; }
    void EnqueueMessage(const std::string& player, const std::string& message);

private:
    struct Config {
        bool        enabled             = true;
        bool        debug_mode          = false;
        std::string webhook_url         = "";
        std::string server_name         = "Palworld Server";
        std::string avatar_url          = "";
        std::string message_format      = "**[{server}] {player}:** {message}";
        bool        send_system_messages = false;
        int         max_message_length  = 1900;
        int         rate_limit_ms       = 1000;
        std::string server_log_file     = "";
        std::vector<std::string> ignore_prefixes = {"!", "/"};
        bool        send_online_message = true;
        std::string online_message      = ":green_circle: **{server}** is back online!";
        // Event forwarding toggles and formats
        bool        send_join_events    = true;
        std::string join_message        = ":arrow_right: **{player}** joined **{server}**";
        bool        send_leave_events   = true;
        std::string leave_message       = ":arrow_left: **{player}** left **{server}**";
        bool        send_broadcast_events = true;
        std::string broadcast_message   = ":loudspeaker: **[{server}] Broadcast:** {message}";
        bool        send_save_events    = false;
        std::string save_message        = ":floppy_disk: **{server}** auto-saved the world";
        bool        use_stdout_capture  = true;
    };

    struct PendingMessage {
        std::string player;
        std::string message;
    };

    Config                      m_config;
    std::atomic<bool>           m_running{true};
    std::thread                 m_send_thread;
    std::mutex                  m_queue_mutex;
    std::queue<PendingMessage>  m_message_queue;
    std::chrono::steady_clock::time_point m_last_send;

    // Log file watcher state (runs on the same background thread as SendWorker)
    std::string                 m_log_file_path;
    std::streampos               m_log_read_pos{0};
    bool                        m_log_watcher_ready = false;

    // Stdout capture state (Linux: intercept console output via pipe)
    int                         m_orig_stdout{-1};
    int                         m_stdout_pipe[2]{-1, -1};
    std::string                 m_stdout_buffer;
    bool                        m_use_stdout_capture{false};

    void LoadConfig();
    void SendWorker();
    void SendToDiscord(const std::string& player, const std::string& message);
    void SendServerStatus(const std::string& text);
    void SendEventToDiscord(const std::string& format, const std::string& player, const std::string& message);
    static std::string JsonEscape(const std::string& s);
    static bool HttpPost(const std::string& url, const std::string& payload);

    bool FindServerLog();
    void PollLogFile();
    void PollStdout();
    void ProcessLogLine(const std::string& line);
    bool ShouldIgnore(const std::string& msg) const;
};
