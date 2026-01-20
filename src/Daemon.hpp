#pragma once

#include <string>
#include <memory>
#include <atomic>
#include <unordered_map>
#include <mutex>
#include <vector>
#include "Session.hpp"
#include "UnixSocket.hpp"

namespace shelld {

/// Daemon principal gérant les connexions et sessions
/// Équivalent Rust: struct avec Arc<Mutex<HashMap<String, Session>>>
class Daemon {
public:
    explicit Daemon(const std::string& socket_path);
    ~Daemon();

    // Non-copiable (comme un type Rust sans Clone)
    Daemon(const Daemon&) = delete;
    Daemon& operator=(const Daemon&) = delete;

    void run();
    void stop();

    // Gestion des sessions
    std::shared_ptr<Session> create_session(const std::string& name);
    std::shared_ptr<Session> get_session(const std::string& name);
    bool destroy_session(const std::string& name);
    std::vector<std::string> list_sessions();

private:
    void handle_client(int client_fd);
    void process_command(int client_fd, const std::string& command);

    std::string socket_path_;
    std::unique_ptr<UnixSocket> socket_;
    std::atomic<bool> running_{false};

    // Équivalent de Arc<Mutex<HashMap>>
    // shared_ptr = Arc (compteur de référence atomique)
    // mutex = Mutex (exclusion mutuelle)
    std::mutex sessions_mutex_;
    std::unordered_map<std::string, std::shared_ptr<Session>> sessions_;
};

} // namespace shelld
