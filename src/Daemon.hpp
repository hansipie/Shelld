#pragma once

#include <optional>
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
        /// @param legacy_replies Answer EXEC and JOB_OUTPUT with the bare output, as
        ///        before 3.0.0, instead of an "OK exit_code=... bytes=..." header.
        ///        Kept for one release so that clients can migrate.
        explicit Daemon(const std::string &socket_path, bool legacy_replies = false);
        ~Daemon();

        // Non-copyable
        Daemon(const Daemon &) = delete;
        Daemon &operator=(const Daemon &) = delete;

        /// Accepts clients until stop() is called (or a signal is notified).
        void run();

        /// Requests shutdown. Async-signal-safe and callable from any thread:
        /// it only writes to the wake pipe watched by run().
        void stop() noexcept;

        /// Write end of the wake pipe. A signal handler may write one byte (the
        /// signal number) to it to request shutdown.
        int stop_notify_fd() const { return wake_pipe_[1]; }

        // Session management
        /// Returns nullptr on failure, with the reason in @p error. The name of a
        /// DEAD or DESYNC session is not reused: it keeps its jobs and screen for
        /// diagnosis until it is destroyed.
        std::shared_ptr<PTYSession> create_session(const std::string &name, std::string &error);
        std::shared_ptr<PTYSession> get_session(const std::string &name);
        /// Forgets a session and kills its processes. Returns false if there is no
        /// such session. @p survivors is the result of PTYSession::terminate().
        bool destroy_session(const std::string &name, std::optional<size_t> &survivors);
        std::vector<std::shared_ptr<PTYSession>> list_sessions();

    private:
        /// One client connection and the thread serving it
        struct ClientHandler
        {
            std::thread thread;
            int fd{-1};       // Closed (and set to -1) under handlers_mutex_
            bool done{false}; // Set under handlers_mutex_ when the thread is about to exit
        };

        void spawn_handler(int client_fd);
        void handle_client(int client_fd);
        void finish_handler(ClientHandler &handler);
        std::string process_command(const std::string &command, bool &stop_requested);
        void cleanup_finished_handlers();

        std::string socket_path_;
        bool legacy_replies_;
        std::unique_ptr<UnixSocket> socket_;
        int wake_pipe_[2]{-1, -1};

        // Session storage with mutex protection
        std::mutex sessions_mutex_;
        std::unordered_map<std::string, std::shared_ptr<PTYSession>> sessions_;

        // Client handler threads (list: nodes stay put while threads use them)
        std::mutex handlers_mutex_;
        std::list<ClientHandler> client_handlers_;
        std::atomic<size_t> active_handlers_{0};
        static constexpr size_t MAX_HANDLERS = 10;
    };

} // namespace shelld
