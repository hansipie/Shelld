#pragma once

#include <string>
#include <memory>
#include <atomic>
#include <unordered_map>
#include <mutex>
#include <vector>
#include <list>
#include <thread>
#include "PTYSession.hpp"
#include "UnixSocket.hpp"

namespace shelld
{

    /// Main daemon managing connections and sessions
    /// Uses multi-threading for concurrent client handling
    class Daemon
    {
    public:
        explicit Daemon(const std::string &socket_path);
        ~Daemon();

        // Non-copyable
        Daemon(const Daemon &) = delete;
        Daemon &operator=(const Daemon &) = delete;

        void run();
        void stop();

        // Session management
        std::shared_ptr<PTYSession> create_session(const std::string &name);
        std::shared_ptr<PTYSession> get_session(const std::string &name);
        bool destroy_session(const std::string &name);
        std::vector<std::string> list_sessions();

    private:
        void handle_client(int client_fd);
        void process_command(int client_fd, const std::string &command);
        void cleanup_finished_handlers();

        std::string socket_path_;
        std::unique_ptr<UnixSocket> socket_;
        std::atomic<bool> running_{false};

        // Session storage with mutex protection
        std::mutex sessions_mutex_;
        std::unordered_map<std::string, std::shared_ptr<PTYSession>> sessions_;

        // Thread pool for client handlers
        std::mutex handlers_mutex_;
        std::list<std::thread> client_handlers_;
        std::atomic<size_t> active_handlers_{0};
        static constexpr size_t MAX_HANDLERS = 10;
    };

} // namespace shelld
