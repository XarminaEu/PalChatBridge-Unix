#include "PalChatBridge.hpp"

#include <Mod/CppUserModBase.hpp>
#include <LuaMadeSimple/LuaMadeSimple.hpp>

#include <cstdio>
#include <cstring>
#include <chrono>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <netdb.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <fcntl.h>
#endif

// =============================================================================
// MINIMAL JSON PARSER (for config loading)
// =============================================================================
static std::string TrimStr(const std::string& s) {
    size_t start = s.find_first_not_of(" \t\n\r");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\n\r");
    return s.substr(start, end - start + 1);
}

static std::string ParseJsonString(const std::string& text, const std::string& key) {
    std::string search = "\"" + key + "\"";
    size_t pos = text.find(search);
    if (pos == std::string::npos) return "";
    pos = text.find(':', pos + search.size());
    if (pos == std::string::npos) return "";
    pos++;
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t')) pos++;
    if (pos >= text.size() || text[pos] != '"') return "";
    pos++;
    std::string result;
    while (pos < text.size() && text[pos] != '"') {
        if (text[pos] == '\\' && pos + 1 < text.size()) {
            pos++;
            switch (text[pos]) {
                case 'n': result += '\n'; break;
                case 'r': result += '\r'; break;
                case 't': result += '\t'; break;
                case '"': result += '"'; break;
                case '\\': result += '\\'; break;
                default: result += text[pos]; break;
            }
        } else {
            result += text[pos];
        }
        pos++;
    }
    return result;
}

static bool ParseJsonBool(const std::string& text, const std::string& key, bool default_val) {
    std::string search = "\"" + key + "\"";
    size_t pos = text.find(search);
    if (pos == std::string::npos) return default_val;
    pos = text.find(':', pos + search.size());
    if (pos == std::string::npos) return default_val;
    pos++;
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t')) pos++;
    if (pos + 3 < text.size() && text.substr(pos, 4) == "true") return true;
    if (pos + 4 < text.size() && text.substr(pos, 5) == "false") return false;
    return default_val;
}

static std::vector<std::string> ParseJsonStringArray(const std::string& text, const std::string& key) {
    std::vector<std::string> result;
    std::string search = "\"" + key + "\"";
    size_t pos = text.find(search);
    if (pos == std::string::npos) return result;
    pos = text.find(':', pos + search.size());
    if (pos == std::string::npos) return result;
    pos++;
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\n' || text[pos] == '\r')) pos++;
    if (pos >= text.size() || text[pos] != '[') return result;
    pos++;
    while (pos < text.size() && text[pos] != ']') {
        while (pos < text.size() && text[pos] != '"' && text[pos] != ']') pos++;
        if (pos >= text.size() || text[pos] == ']') break;
        pos++; // skip opening quote
        std::string item;
        while (pos < text.size() && text[pos] != '"') {
            if (text[pos] == '\\' && pos + 1 < text.size()) {
                pos++;
                item += text[pos];
            } else {
                item += text[pos];
            }
            pos++;
        }
        result.push_back(item);
        pos++; // skip closing quote
    }
    return result;
}

static int ParseJsonInt(const std::string& text, const std::string& key, int default_val) {
    std::string search = "\"" + key + "\"";
    size_t pos = text.find(search);
    if (pos == std::string::npos) return default_val;
    pos = text.find(':', pos + search.size());
    if (pos == std::string::npos) return default_val;
    pos++;
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t')) pos++;
    std::string num;
    while (pos < text.size() && (isdigit(text[pos]) || text[pos] == '-')) {
        num += text[pos];
        pos++;
    }
    if (num.empty()) return default_val;
    return std::atoi(num.c_str());
}

// =============================================================================
// CONSTRUCTOR / DESTRUCTOR
// =============================================================================
PalChatBridgeMod::PalChatBridgeMod() : CppUserModBase() {
    ModName = STR("PalChatBridge");
    ModVersion = STR("1.0.0");
    ModDescription = STR("Forwards in-game chat to Discord via webhook");
    ModAuthors = STR("Palworld Server Admin");
    ModIntendedSDKVersion = STR("0.8.0");

    try {
        LoadConfig();
    } catch (...) {
        fprintf(stderr, "[PalChatBridge] LoadConfig() threw, using defaults\n");
    }
    m_last_send = std::chrono::steady_clock::now();

#ifndef _WIN32
    if (m_config.use_stdout_capture) {
        // Intercept stdout to capture game console output (join/leave/chat/broadcast)
        // Palworld Linux server writes events to stdout, not to a log file.
        try {
            if (pipe(m_stdout_pipe) == 0) {
                m_orig_stdout = dup(STDOUT_FILENO);
                if (m_orig_stdout >= 0 && dup2(m_stdout_pipe[1], STDOUT_FILENO) >= 0) {
                    int flags = fcntl(m_stdout_pipe[0], F_GETFL, 0);
                    if (flags >= 0) {
                        fcntl(m_stdout_pipe[0], F_SETFL, flags | O_NONBLOCK);
                        m_use_stdout_capture = true;
                        fprintf(stderr, "[PalChatBridge] Stdout capture active (fd %d -> pipe)\n", m_orig_stdout);
                    } else {
                        fprintf(stderr, "[PalChatBridge] fcntl F_GETFL failed, stdout capture disabled\n");
                        dup2(m_orig_stdout, STDOUT_FILENO);
                        close(m_orig_stdout);
                        m_orig_stdout = -1;
                    }
                } else {
                    fprintf(stderr, "[PalChatBridge] dup/dup2 failed, stdout capture disabled\n");
                    if (m_orig_stdout >= 0) { close(m_orig_stdout); m_orig_stdout = -1; }
                }
            } else {
                fprintf(stderr, "[PalChatBridge] pipe() failed, stdout capture disabled\n");
            }
        } catch (...) {
            fprintf(stderr, "[PalChatBridge] Stdout capture threw, disabled\n");
            m_use_stdout_capture = false;
        }
    } else {
        fprintf(stderr, "[PalChatBridge] Stdout capture disabled by config\n");
    }
#endif

    if (m_config.enabled && !m_config.webhook_url.empty()) {
        m_running = true;
        m_send_thread = std::thread(&PalChatBridgeMod::SendWorker, this);
    }
}

PalChatBridgeMod::~PalChatBridgeMod() {
    m_running = false;
    if (m_send_thread.joinable()) {
        m_send_thread.join();
    }
#ifndef _WIN32
    if (m_use_stdout_capture && m_orig_stdout >= 0) {
        dup2(m_orig_stdout, STDOUT_FILENO);
        close(m_orig_stdout);
    }
    if (m_stdout_pipe[0] >= 0) close(m_stdout_pipe[0]);
    if (m_stdout_pipe[1] >= 0) close(m_stdout_pipe[1]);
#endif
}

// =============================================================================
// CONFIG
// =============================================================================
void PalChatBridgeMod::LoadConfig() {
    std::ifstream f("PalChatBridge.json");
    if (!f.is_open()) {
        std::printf("[PalChatBridge] Config not found, using defaults\n");
        return;
    }
    std::ostringstream buf;
    buf << f.rdbuf();
    std::string text = buf.str();

    m_config.enabled              = ParseJsonBool(text, "enabled", true);
    m_config.debug_mode           = ParseJsonBool(text, "debug_mode", false);
    m_config.webhook_url          = ParseJsonString(text, "webhook_url");
    m_config.server_name          = ParseJsonString(text, "server_name");
    if (m_config.server_name.empty()) m_config.server_name = "Palworld Server";
    m_config.avatar_url           = ParseJsonString(text, "avatar_url");
    m_config.message_format       = ParseJsonString(text, "message_format");
    if (m_config.message_format.empty()) m_config.message_format = "**[{server}] {player}:** {message}";
    m_config.send_system_messages  = ParseJsonBool(text, "send_system_messages", false);
    m_config.max_message_length    = ParseJsonInt(text, "max_message_length", 1900);
    m_config.rate_limit_ms         = ParseJsonInt(text, "rate_limit_ms", 1000);
    m_config.server_log_file       = ParseJsonString(text, "server_log_file");
    auto ignore_prefixes           = ParseJsonStringArray(text, "ignore_prefixes");
    if (!ignore_prefixes.empty()) m_config.ignore_prefixes = ignore_prefixes;
    m_config.send_online_message    = ParseJsonBool(text, "send_online_message", true);
    std::string online_msg          = ParseJsonString(text, "online_message");
    if (!online_msg.empty()) m_config.online_message = online_msg;
    // Event forwarding config
    m_config.send_join_events       = ParseJsonBool(text, "send_join_events", true);
    std::string join_msg            = ParseJsonString(text, "join_message");
    if (!join_msg.empty()) m_config.join_message = join_msg;
    m_config.send_leave_events      = ParseJsonBool(text, "send_leave_events", true);
    std::string leave_msg           = ParseJsonString(text, "leave_message");
    if (!leave_msg.empty()) m_config.leave_message = leave_msg;
    m_config.send_broadcast_events  = ParseJsonBool(text, "send_broadcast_events", true);
    std::string broadcast_msg       = ParseJsonString(text, "broadcast_message");
    if (!broadcast_msg.empty()) m_config.broadcast_message = broadcast_msg;
    m_config.send_save_events       = ParseJsonBool(text, "send_save_events", false);
    std::string save_msg            = ParseJsonString(text, "save_message");
    if (!save_msg.empty()) m_config.save_message = save_msg;
    m_config.use_stdout_capture     = ParseJsonBool(text, "use_stdout_capture", true);

    std::printf("[PalChatBridge] Config loaded: enabled=%d webhook=%s\n",
                m_config.enabled, m_config.webhook_url.c_str());
}

// =============================================================================
// JSON ESCAPE
// =============================================================================
std::string PalChatBridgeMod::JsonEscape(const std::string& s) {
    std::string out;
    for (char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"':  out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:   out += c; break;
        }
    }
    return out;
}

// =============================================================================
// HTTP POST (raw socket, no external deps)
// =============================================================================
bool PalChatBridgeMod::HttpPost(const std::string& url, const std::string& payload) {
    // Parse URL: https://discord.com/api/webhooks/...
    std::string host, path;
    int port = 443;
    bool use_tls = true;

    if (url.substr(0, 8) == "https://") {
        host = url.substr(8);
        use_tls = true;
        port = 443;
    } else if (url.substr(0, 7) == "http://") {
        host = url.substr(7);
        use_tls = false;
        port = 80;
    } else {
        host = url;
    }

    size_t slash = host.find('/');
    if (slash != std::string::npos) {
        path = host.substr(slash);
        host = host.substr(0, slash);
    } else {
        path = "/";
    }

    size_t colon = host.find(':');
    if (colon != std::string::npos) {
        port = std::atoi(host.substr(colon + 1).c_str());
        host = host.substr(0, colon);
    }

    if (use_tls) {
        // TLS not supported via raw sockets. Fall back to system curl.
        // Write payload to a temp file to avoid shell injection via message content.
        std::string tmp_path = "/tmp/palchatbridge_payload.json";
#ifdef _WIN32
        tmp_path = "palchatbridge_payload.json";
#endif
        std::ofstream tmp(tmp_path, std::ios::binary);
        if (!tmp.is_open()) return false;
        tmp << payload;
        tmp.close();

        std::string cmd = "curl -s -o /dev/null -w '%{http_code}' -H 'Content-Type: application/json' -d '@" +
                          tmp_path + "' '" + url + "' 2>/dev/null";
#ifdef _WIN32
        cmd = "start /b " + cmd;
        int rc = std::system(cmd.c_str());
        std::remove(tmp_path.c_str());
        return rc == 0;
#else
        FILE* pipe = popen(cmd.c_str(), "r");
        if (!pipe) { std::remove(tmp_path.c_str()); return false; }
        char buf[64];
        std::string http_code;
        while (fgets(buf, sizeof(buf), pipe)) http_code += buf;
        pclose(pipe);
        std::remove(tmp_path.c_str());
        // http_code is wrapped in single quotes from -w '%{http_code}'
        if (http_code.size() >= 2 && http_code.front() == '\'') http_code = http_code.substr(1);
        if (!http_code.empty() && http_code.back() == '\'') http_code.pop_back();
        // Accept any 2xx response
        return http_code.size() >= 3 && http_code[0] == '2';
#endif
    }

    // Plain HTTP via raw socket
#ifdef _WIN32
    WSADATA wsaData;
    WSAStartup(MAKEWORD(2, 2), &wsaData);
#endif

    struct hostent* he = gethostbyname(host.c_str());
    if (!he) return false;

    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return false;

    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    memcpy(&addr.sin_addr, he->h_addr, he->h_length);

    if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
#ifdef _WIN32
        closesocket(sock);
        WSACleanup();
#else
        close(sock);
#endif
        return false;
    }

    std::string request =
        "POST " + path + " HTTP/1.1\r\n"
        "Host: " + host + "\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: " + std::to_string(payload.size()) + "\r\n"
        "Connection: close\r\n"
        "\r\n" + payload;

    send(sock, request.c_str(), request.size(), 0);

    char buf[4096];
    int n = recv(sock, buf, sizeof(buf) - 1, 0);
    bool ok = (n > 0 && std::string(buf, n).find("200") != std::string::npos);

#ifdef _WIN32
    closesocket(sock);
    WSACleanup();
#else
    close(sock);
#endif
    return ok;
}

// =============================================================================
// SEND TO DISCORD
// =============================================================================
void PalChatBridgeMod::SendToDiscord(const std::string& player, const std::string& message) {
    std::string text = m_config.message_format;
    // Replace placeholders
    size_t pos;
    while ((pos = text.find("{server}")) != std::string::npos)
        text.replace(pos, 8, m_config.server_name);
    while ((pos = text.find("{player}")) != std::string::npos)
        text.replace(pos, 8, player);
    while ((pos = text.find("{message}")) != std::string::npos)
        text.replace(pos, 9, message);

    std::string payload = "{\"content\":\"" + JsonEscape(text) + "\"";
    if (!m_config.avatar_url.empty()) {
        payload += ",\"avatar_url\":\"" + JsonEscape(m_config.avatar_url) + "\"";
    }
    payload += "}";

    if (m_config.debug_mode) {
        std::printf("[PalChatBridge] Sending: %s\n", payload.c_str());
    }

    HttpPost(m_config.webhook_url, payload);
}

void PalChatBridgeMod::SendServerStatus(const std::string& text_in) {
    std::string text = text_in;
    size_t pos;
    while ((pos = text.find("{server}")) != std::string::npos)
        text.replace(pos, 8, m_config.server_name);

    std::string payload = "{\"content\":\"" + JsonEscape(text) + "\"";
    if (!m_config.avatar_url.empty()) {
        payload += ",\"avatar_url\":\"" + JsonEscape(m_config.avatar_url) + "\"";
    }
    payload += "}";

    if (m_config.debug_mode) {
        std::printf("[PalChatBridge] Sending status: %s\n", payload.c_str());
    }

    HttpPost(m_config.webhook_url, payload);
}

void PalChatBridgeMod::SendEventToDiscord(const std::string& format, const std::string& player, const std::string& message) {
    std::string text = format;
    size_t pos;
    while ((pos = text.find("{server}")) != std::string::npos)
        text.replace(pos, 8, m_config.server_name);
    while ((pos = text.find("{player}")) != std::string::npos)
        text.replace(pos, 8, player);
    while ((pos = text.find("{message}")) != std::string::npos)
        text.replace(pos, 9, message);

    std::string payload = "{\"content\":\"" + JsonEscape(text) + "\"";
    if (!m_config.avatar_url.empty()) {
        payload += ",\"avatar_url\":\"" + JsonEscape(m_config.avatar_url) + "\"";
    }
    payload += "}";

    if (m_config.debug_mode) {
        std::printf("[PalChatBridge] Sending event: %s\n", payload.c_str());
    }

    HttpPost(m_config.webhook_url, payload);
}

// =============================================================================
// LOG FILE WATCHER
// =============================================================================
// Checks whether a log file actually contains chat lines (any of our known markers).
// Used to pick the correct log when multiple candidates exist across different hosting panels.
static bool FileContainsChatMarker(const std::string& path) {
    std::ifstream f(path);
    if (!f.is_open()) return false;
    std::string line;
    int checked = 0;
    while (std::getline(f, line) && checked < 200000) {
        if (line.find("[CHAT]") != std::string::npos ||
            line.find("LogChat") != std::string::npos ||
            line.find("[Chat]") != std::string::npos ||
            (line.find("\"event\"") != std::string::npos && line.find("chat") != std::string::npos)) {
            return true;
        }
        checked++;
    }
    return false;
}

bool PalChatBridgeMod::FindServerLog() {
    if (!m_config.server_log_file.empty()) {
        std::ifstream f(m_config.server_log_file);
        if (f.is_open()) {
            m_log_file_path = m_config.server_log_file;
            std::printf("[PalChatBridge] Using configured server log: %s\n", m_log_file_path.c_str());
            return true;
        }
        std::printf("[PalChatBridge] Configured server_log_file not found: %s\n", m_config.server_log_file.c_str());
    }

#ifndef _WIN32
    // Panel-agnostic detection: UE4SS always sets its working directory to the
    // game's Binaries/Linux folder (regardless of AMP, Pterodactyl, plain systemd, etc.),
    // and always writes "UE4SS.log" there. We derive everything relative to that.
    char cwd_buf[4096];
    std::string cwd;
    if (getcwd(cwd_buf, sizeof(cwd_buf))) {
        cwd = cwd_buf;
    }
    std::printf("[PalChatBridge] Working directory: %s\n", cwd.c_str());

    std::vector<std::string> candidates;
    if (!cwd.empty()) {
        // UE4SS.log is in cwd, but chat lines typically go to the game's own log
        candidates.push_back(cwd + "/../../Saved/Logs/PalServer-Linux-Shipping.log");
        candidates.push_back(cwd + "/../../Saved/Logs/PalServer.log");
        candidates.push_back(cwd + "/../../Saved/Logs/Pal.log");
        candidates.push_back(cwd + "/UE4SS.log");
    }
    candidates.push_back("../../Saved/Logs/PalServer-Linux-Shipping.log");
    candidates.push_back("../../Saved/Logs/PalServer.log");
    candidates.push_back("UE4SS.log");

    // Phase 1: check which candidates exist AND contain chat markers
    for (const auto& path : candidates) {
        struct stat st{};
        if (stat(path.c_str(), &st) == 0 && FileContainsChatMarker(path)) {
            m_log_file_path = path;
            std::printf("[PalChatBridge] Auto-detected log with chat markers: %s\n", path.c_str());
            return true;
        }
    }

    // Phase 2: no candidate had chat markers yet (fresh server). Prefer the
    // game's own log over UE4SS.log, since chat is written there by the engine.
    for (const auto& path : candidates) {
        struct stat st{};
        if (stat(path.c_str(), &st) == 0 && path.find("UE4SS.log") == std::string::npos) {
            m_log_file_path = path;
            std::printf("[PalChatBridge] Using game log (no chat markers yet): %s\n", path.c_str());
            return true;
        }
    }
    // Last resort: UE4SS.log
    for (const auto& path : candidates) {
        struct stat st{};
        if (stat(path.c_str(), &st) == 0) {
            m_log_file_path = path;
            std::printf("[PalChatBridge] Using fallback log: %s\n", path.c_str());
            return true;
        }
    }

    // Last resort: generic recursive search rooted at cwd and the game root (cwd/../..),
    // with no assumption about any specific hosting panel path. Prefer files that
    // actually contain chat markers when several *.log files are found.
    std::vector<std::string> search_roots;
    if (!cwd.empty()) {
        search_roots.push_back(cwd);
        search_roots.push_back(cwd + "/../..");
    }
    search_roots.push_back(".");

    std::vector<std::string> found_logs;
    for (const auto& root : search_roots) {
        std::string cmd = "find '" + root + "' -maxdepth 5 -iname '*.log' -type f 2>/dev/null";
        FILE* pipe = popen(cmd.c_str(), "r");
        if (!pipe) continue;
        char buf[1024];
        while (fgets(buf, sizeof(buf), pipe)) {
            std::string line(buf);
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
            if (!line.empty()) found_logs.push_back(line);
        }
        pclose(pipe);
    }

    std::printf("[PalChatBridge] Found %zu candidate log file(s)\n", found_logs.size());
    for (const auto& path : found_logs) {
        if (FileContainsChatMarker(path)) {
            m_log_file_path = path;
            std::printf("[PalChatBridge] Using log with chat markers: %s\n", path.c_str());
            return true;
        }
    }
    // No file had a recognizable chat marker (e.g. server never had a chat message yet).
    // Fall back to the first UE4SS.log found, since that's where chat is written.
    for (const auto& path : found_logs) {
        if (path.find("UE4SS.log") != std::string::npos) {
            m_log_file_path = path;
            std::printf("[PalChatBridge] Using fallback UE4SS.log: %s\n", path.c_str());
            return true;
        }
    }
#endif

    std::printf("[PalChatBridge] Server log file not found. Set 'server_log_file' in PalChatBridge.json\n");
    return false;
}

bool PalChatBridgeMod::ShouldIgnore(const std::string& msg) const {
    for (const auto& prefix : m_config.ignore_prefixes) {
        if (!prefix.empty() && msg.size() >= prefix.size() && msg.compare(0, prefix.size(), prefix) == 0) {
            return true;
        }
    }
    return false;
}

static std::string ExtractField(const std::string& text, const std::string& key) {
    std::string search = "\"" + key + "\"";
    size_t pos = text.find(search);
    if (pos == std::string::npos) return "";
    pos = text.find(':', pos + search.size());
    if (pos == std::string::npos) return "";
    pos++;
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t')) pos++;
    if (pos >= text.size() || text[pos] != '"') return "";
    pos++;
    std::string result;
    while (pos < text.size() && text[pos] != '"') {
        if (text[pos] == '\\' && pos + 1 < text.size()) {
            pos++;
        }
        result += text[pos];
        pos++;
    }
    return result;
}

// Case-insensitive substring search
static bool ContainsCI(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    if (haystack.size() < needle.size()) return false;
    for (size_t i = 0; i <= haystack.size() - needle.size(); i++) {
        bool match = true;
        for (size_t j = 0; j < needle.size(); j++) {
            if (tolower(haystack[i + j]) != tolower(needle[j])) { match = false; break; }
        }
        if (match) return true;
    }
    return false;
}

// Case-insensitive find: returns position of needle in haystack, or npos
static size_t FindCI(const std::string& haystack, const std::string& needle, size_t start = 0) {
    if (needle.empty()) return start;
    if (haystack.size() < needle.size()) return std::string::npos;
    for (size_t i = start; i <= haystack.size() - needle.size(); i++) {
        bool match = true;
        for (size_t j = 0; j < needle.size(); j++) {
            if (tolower(haystack[i + j]) != tolower(needle[j])) { match = false; break; }
        }
        if (match) return i;
    }
    return std::string::npos;
}

// Extract player name from join/leave log patterns
// Handles: "Player <Name> has joined", "Join succeeded: <Name>", "<Name> has joined the server"
// Also handles: "[timestamp] [LOG] <Name> joined the server. (User id: ...)"
static std::string ExtractPlayerName(const std::string& line) {
    // Pattern: "<Name> joined the server" / "<Name> left the server"
    // The name is the word(s) between "] [LOG] " and " joined"/"left"
    {
        size_t jpos = FindCI(line, "joined the server");
        size_t lpos = FindCI(line, "left the server");
        size_t kw_pos = std::string::npos;
        if (jpos != std::string::npos) kw_pos = jpos;
        if (lpos != std::string::npos && (kw_pos == std::string::npos || lpos < kw_pos)) kw_pos = lpos;
        if (kw_pos != std::string::npos) {
            // Walk backwards from kw_pos to find the start of the name
            size_t end = kw_pos;
            while (end > 0 && (line[end - 1] == ' ' || line[end - 1] == '\t')) end--;
            size_t start = end;
            while (start > 0 && line[start - 1] != ' ' && line[start - 1] != '\t' &&
                   line[start - 1] != ']' && line[start - 1] != ':' && line[start - 1] != '|') {
                start--;
            }
            std::string name = TrimStr(line.substr(start, end - start));
            if (!name.empty()) return name;
        }
    }
    // Pattern: "Player <Name> has joined/left"
    {
        size_t pos = FindCI(line, "Player ");
        if (pos != std::string::npos) {
            size_t start = pos + 7;
            size_t end = FindCI(line, " has ", start);
            if (end != std::string::npos) {
                return TrimStr(line.substr(start, end - start));
            }
        }
    }
    // Pattern: "<Name> has joined/left the server"
    {
        size_t jpos = FindCI(line, "has joined");
        size_t lpos = FindCI(line, "has left");
        size_t kw_pos = std::string::npos;
        if (jpos != std::string::npos) kw_pos = jpos;
        if (lpos != std::string::npos && (kw_pos == std::string::npos || lpos < kw_pos)) kw_pos = lpos;
        if (kw_pos != std::string::npos) {
            // Walk backwards to find the start of the name
            size_t end = kw_pos;
            while (end > 0 && (line[end - 1] == ' ' || line[end - 1] == '\t')) end--;
            size_t start = end;
            while (start > 0 && line[start - 1] != ' ' && line[start - 1] != '\t' &&
                   line[start - 1] != ']' && line[start - 1] != ':' && line[start - 1] != '|') {
                start--;
            }
            std::string name = TrimStr(line.substr(start, end - start));
            if (!name.empty()) return name;
        }
    }
    // Pattern: "Join succeeded: <Name>" or "Login: <Name>" or "Disconnected: <Name>" etc.
    {
        const char* markers[] = {"Join succeeded:", "Login:", "Connected:", "Pawn created:",
                                "Disconnected:", "Disconnect:", "Connection closed:", "Logout:"};
        for (const char* m : markers) {
            size_t pos = FindCI(line, m);
            if (pos != std::string::npos) {
                pos += strlen(m);
                while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) pos++;
                size_t end = pos;
                while (end < line.size() && line[end] != '\n' && line[end] != '\r' &&
                       line[end] != '|' && line[end] != ',') {
                    end++;
                }
                std::string name = TrimStr(line.substr(pos, end - pos));
                if (!name.empty()) return name;
            }
        }
    }
    return "";
}

void PalChatBridgeMod::ProcessLogLine(const std::string& line) {
    // Skip our own log lines and UE4SS internal lines to avoid feedback loops
    if (line.find("[PalChatBridge]") != std::string::npos) return;
    if (line.find("[Lua]") != std::string::npos && line.find("PalChatBridge") != std::string::npos) return;

    // =====================================================================
    // EVENT DETECTION ORDER:
    //   1. Chat (highest priority - most specific patterns)
    //   2. Join events
    //   3. Leave events
    //   4. Broadcast events
    //   5. Save events
    // =====================================================================

    // --- CHAT EVENTS ---
    {
        std::string player, msg;
        bool matched = false;

        // Format 1: JSON chat event
        if (line.find("\"event\"") != std::string::npos && line.find("chat") != std::string::npos) {
            player = ExtractField(line, "playername");
            msg = ExtractField(line, "message");
            if (msg.empty()) {
                size_t dpos = line.find("\"details\"");
                if (dpos != std::string::npos) {
                    size_t bracket = line.find('[', dpos);
                    size_t end_bracket = line.find(']', bracket);
                    if (bracket != std::string::npos && end_bracket != std::string::npos) {
                        std::string arr = line.substr(bracket + 1, end_bracket - bracket - 1);
                        std::vector<std::string> parts;
                        std::string cur;
                        bool in_quotes = false;
                        for (char c : arr) {
                            if (c == '"') { in_quotes = !in_quotes; continue; }
                            if (c == ',' && !in_quotes) { parts.push_back(cur); cur.clear(); continue; }
                            cur += c;
                        }
                        if (!cur.empty()) parts.push_back(cur);
                        if (parts.size() >= 2) msg = TrimStr(parts[1]);
                    }
                }
            }
            matched = true;
        }
        // Format 2: LogChat: PlayerName: Message
        else if (line.find("LogChat") != std::string::npos) {
            size_t pos = line.find("LogChat");
            std::string after = line.substr(pos + 7);
            while (!after.empty() && (after[0] == ':' || after[0] == ' ')) after.erase(0, 1);
            size_t colon = after.find(':');
            if (colon != std::string::npos) {
                player = TrimStr(after.substr(0, colon));
                msg = TrimStr(after.substr(colon + 1));
            }
            matched = true;
        }
        // Format 3: [CHAT] <PlayerName> Message
        else if (line.find("[CHAT]") != std::string::npos) {
            size_t pos = line.find("[CHAT]");
            std::string after = line.substr(pos + 6);
            while (!after.empty() && after[0] == ' ') after.erase(0, 1);
            if (!after.empty() && after[0] == '<') {
                size_t close = after.find('>');
                if (close != std::string::npos) {
                    player = TrimStr(after.substr(1, close - 1));
                    msg = TrimStr(after.substr(close + 1));
                }
            }
            matched = true;
        }
        // Format 4: [Chat]/(Chat) PlayerName: Message
        else if (line.find("[Chat]") != std::string::npos || line.find("(Chat)") != std::string::npos) {
            size_t pos = line.find("[Chat]");
            size_t skip = 6;
            if (pos == std::string::npos) { pos = line.find("(Chat)"); skip = 6; }
            std::string after = line.substr(pos + skip);
            while (!after.empty() && (after[0] == ':' || after[0] == ' ')) after.erase(0, 1);
            size_t colon = after.find(':');
            if (colon != std::string::npos) {
                player = TrimStr(after.substr(0, colon));
                msg = TrimStr(after.substr(colon + 1));
            }
            matched = true;
        }

        if (matched) {
            if (player.empty()) player = "Player";
            if (msg.empty()) return;
            if (ShouldIgnore(msg)) return;
            if (m_config.debug_mode) {
                std::printf("[PalChatBridge] Chat event: [%s] %s\n", player.c_str(), msg.c_str());
            }
            EnqueueMessage(player, msg);
            return;
        }
    }

    // --- JOIN EVENTS ---
    if (m_config.send_join_events) {
        // Patterns: "has joined", "Join succeeded", "Player X joined", "connected"
        // But exclude "joined the server" from RCON broadcast echoes
        if (ContainsCI(line, "has joined") || ContainsCI(line, "joined the server") ||
            ContainsCI(line, "Join succeeded") || ContainsCI(line, "Player ") && ContainsCI(line, "joined")) {
            // Skip if it looks like a broadcast echo (contains "Broadcast:" or "RCON")
            if (ContainsCI(line, "Broadcast:") || ContainsCI(line, "RCON broadcast")) {
                // handled by broadcast section below
            } else {
                std::string player = ExtractPlayerName(line);
                if (!player.empty()) {
                    if (m_config.debug_mode) {
                        std::printf("[PalChatBridge] Join event: %s\n", player.c_str());
                    }
                    SendEventToDiscord(m_config.join_message, player, "");
                    return;
                }
            }
        }
    }

    // --- LEAVE EVENTS ---
    if (m_config.send_leave_events) {
        if (ContainsCI(line, "has left") || ContainsCI(line, "left the server") ||
            ContainsCI(line, "disconnected") || ContainsCI(line, "Connection closed") ||
            ContainsCI(line, "Player ") && ContainsCI(line, "left")) {
            if (ContainsCI(line, "Broadcast:") || ContainsCI(line, "RCON broadcast")) {
                // handled by broadcast section below
            } else {
                std::string player = ExtractPlayerName(line);
                if (!player.empty()) {
                    if (m_config.debug_mode) {
                        std::printf("[PalChatBridge] Leave event: %s\n", player.c_str());
                    }
                    SendEventToDiscord(m_config.leave_message, player, "");
                    return;
                }
            }
        }
    }

    // --- BROADCAST EVENTS ---
    if (m_config.send_broadcast_events) {
        // Patterns: "Broadcast:", "RCON broadcast", "Broadcasted:", "Server broadcast"
        if (ContainsCI(line, "Broadcast:") || ContainsCI(line, "Broadcasted:") ||
            ContainsCI(line, "RCON broadcast") || ContainsCI(line, "Server broadcast")) {
            // Extract the broadcast message text
            std::string msg;
            size_t pos = std::string::npos;
            const char* markers[] = {"Broadcast:", "Broadcasted:", "RCON broadcast:", "Server broadcast:"};
            for (const char* m : markers) {
                pos = FindCI(line, m);
                if (pos != std::string::npos) {
                    pos += strlen(m);
                    while (pos < line.size() && (line[pos] == ' ' || line[pos] == ':')) pos++;
                    msg = TrimStr(line.substr(pos));
                    break;
                }
            }
            if (!msg.empty()) {
                if (m_config.debug_mode) {
                    std::printf("[PalChatBridge] Broadcast event: %s\n", msg.c_str());
                }
                SendEventToDiscord(m_config.broadcast_message, "", msg);
                return;
            }
        }
    }

    // --- SAVE EVENTS ---
    if (m_config.send_save_events) {
        if (ContainsCI(line, "Auto-saved") || ContainsCI(line, "Auto Saved") ||
            ContainsCI(line, "Saving world") || ContainsCI(line, "Save complete")) {
            if (m_config.debug_mode) {
                std::printf("[PalChatBridge] Save event detected\n");
            }
            SendEventToDiscord(m_config.save_message, "", "");
            return;
        }
    }
}

void PalChatBridgeMod::PollStdout() {
#ifndef _WIN32
    if (!m_use_stdout_capture || m_stdout_pipe[0] < 0) return;

    // Read all available data from the pipe (non-blocking)
    char buf[8192];
    ssize_t n;
    bool got_data = false;

    while ((n = read(m_stdout_pipe[0], buf, sizeof(buf))) > 0) {
        got_data = true;
        // Write data back to original stdout so console output is preserved
        if (m_orig_stdout >= 0) {
            ssize_t written = 0;
            while (written < n) {
                ssize_t w = write(m_orig_stdout, buf + written, n - written);
                if (w <= 0) break;
                written += w;
            }
        }
        // Append to line buffer
        m_stdout_buffer.append(buf, n);
    }

    if (!got_data) return;

    // Split buffer into complete lines and process each
    size_t pos;
    while ((pos = m_stdout_buffer.find('\n')) != std::string::npos) {
        std::string line = m_stdout_buffer.substr(0, pos);
        m_stdout_buffer.erase(0, pos + 1);
        // Strip trailing \r
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) {
            if (m_config.debug_mode) {
                fprintf(stderr, "[PalChatBridge] stdout line: %s\n", line.c_str());
            }
            ProcessLogLine(line);
        }
    }
    // Prevent buffer from growing unbounded if no newlines arrive
    if (m_stdout_buffer.size() > 65536) {
        m_stdout_buffer.clear();
    }
#endif
}

void PalChatBridgeMod::PollLogFile() {
    if (m_log_file_path.empty()) {
        if (!FindServerLog()) return;
        // Start tailing from the end of the file (skip historical lines)
        std::ifstream init(m_log_file_path, std::ios::ate);
        if (init.is_open()) {
            m_log_read_pos = init.tellg();
        }
        m_log_watcher_ready = true;
        return;
    }

    std::ifstream f(m_log_file_path);
    if (!f.is_open()) return;

    f.seekg(m_log_read_pos);
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty()) {
            ProcessLogLine(line);
        }
    }
    m_log_read_pos = f.tellg();
    if (m_log_read_pos < 0) {
        // file was truncated/rotated, reset to end
        f.clear();
        f.seekg(0, std::ios::end);
        m_log_read_pos = f.tellg();
    }
}

// =============================================================================
// SEND WORKER THREAD
// =============================================================================
void PalChatBridgeMod::SendWorker() {
    if (m_config.send_online_message) {
        SendServerStatus(m_config.online_message);
    }

    int poll_counter = 0;
    while (m_running) {
        PendingMessage msg;
        {
            std::lock_guard<std::mutex> lock(m_queue_mutex);
            if (!m_message_queue.empty()) {
                auto now = std::chrono::steady_clock::now();
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - m_last_send).count();
                if (elapsed >= m_config.rate_limit_ms) {
                    msg = m_message_queue.front();
                    m_message_queue.pop();
                    m_last_send = now;
                }
            }
        }

        if (!msg.player.empty() || !msg.message.empty()) {
            SendToDiscord(msg.player, msg.message);
        }

        // Poll stdout (primary) or log file (fallback) every iteration (~100ms)
        if (m_use_stdout_capture) {
            PollStdout();
        } else {
            poll_counter++;
            if (poll_counter >= 10) {
                poll_counter = 0;
                PollLogFile();
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

// =============================================================================
// ENQUEUE MESSAGE
// =============================================================================
void PalChatBridgeMod::EnqueueMessage(const std::string& player, const std::string& message) {
    if (!m_config.enabled || m_config.webhook_url.empty()) return;
    if (player.empty() && !m_config.send_system_messages) return;
    if (message.empty()) return;

    std::string msg = message;
    if (msg.size() > static_cast<size_t>(m_config.max_message_length)) {
        msg = msg.substr(0, static_cast<size_t>(m_config.max_message_length) - 3) + "...";
    }

    std::lock_guard<std::mutex> lock(m_queue_mutex);
    m_message_queue.push({player, msg});
}

// =============================================================================
// ON UPDATE
// =============================================================================
auto PalChatBridgeMod::on_update() -> void {
    // Nothing to do here, worker thread handles sending
}

// =============================================================================
// ON LUA START - Register C++ functions into Lua
// =============================================================================
// LuaFunction is int(*)(const Lua&) - no captures allowed, so we use a global.
static PalChatBridgeMod* g_mod_instance = nullptr;

static int lua_PalChatBridge_Send(const RC::LuaMadeSimple::Lua& lua) {
    if (!g_mod_instance) { lua.set_nil(); return 0; }
    auto sv_player = lua.get_string(1);
    auto sv_msg = lua.get_string(2);
    g_mod_instance->EnqueueMessage(std::string(sv_player), std::string(sv_msg));
    lua.set_nil();
    return 0;
}

static int lua_PalChatBridge_IsEnabled(const RC::LuaMadeSimple::Lua& lua) {
    if (!g_mod_instance) { lua.set_bool(false); return 1; }
    lua.set_bool(g_mod_instance->IsEnabled());
    return 1;
}

auto PalChatBridgeMod::on_lua_start(RC::StringViewType mod_name,
                                     RC::LuaMadeSimple::Lua& lua,
                                     RC::LuaMadeSimple::Lua& main_lua,
                                     RC::LuaMadeSimple::Lua& async_lua,
                                     RC::LuaMadeSimple::Lua* hook_lua) -> void {
    g_mod_instance = this;

    lua.register_function("PalChatBridge_Send", lua_PalChatBridge_Send);
    lua.register_function("PalChatBridge_IsEnabled", lua_PalChatBridge_IsEnabled);

    if (m_config.debug_mode) {
        std::printf("[PalChatBridge] Lua functions registered for mod\n");
    }
}

// =============================================================================
// MOD ENTRY POINTS
// =============================================================================
extern "C" {
    RC::CppUserModBase* start_mod() {
        try {
            return new PalChatBridgeMod();
        } catch (...) {
            fprintf(stderr, "[PalChatBridge] start_mod() caught exception, mod will be inactive\n");
            return nullptr;
        }
    }

    void uninstall_mod(RC::CppUserModBase* mod) {
        try {
            delete static_cast<PalChatBridgeMod*>(mod);
        } catch (...) {
            fprintf(stderr, "[PalChatBridge] uninstall_mod() caught exception\n");
        }
    }
}
