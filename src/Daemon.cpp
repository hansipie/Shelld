#include "Daemon.hpp"
#include "Version.hpp"
#include <system_error>
#include <iostream>
#include <sstream>
#include <chrono>
#include <cstring>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <signal.h>
#include <sys/socket.h>

namespace shelld
{

    namespace
    {
        using Clock = std::chrono::steady_clock;

        /// Largest accepted request line (the command included)
        constexpr size_t MAX_REQUEST_BYTES = 64 * 1024;

        /// A client must send its whole request line within this delay
        constexpr auto REQUEST_TIMEOUT = std::chrono::seconds(10);

        /// A client must read the whole response within this delay
        constexpr auto RESPONSE_TIMEOUT = std::chrono::seconds(30);

        int remaining_ms(Clock::time_point deadline)
        {
            auto left =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
            return left.count() > 0 ? static_cast<int>(left.count()) : 0;
        }

        enum class ReadStatus
        {
            OK,
            CLOSED,     // Peer closed before sending anything
            TOO_LARGE,  // No newline within MAX_REQUEST_BYTES
            TIMEOUT,    // Request incomplete when the deadline passed
            MULTI_LINE, // Something other than whitespace follows the first line
            ERROR
        };

        /// True if text holds something other than whitespace from position from
        bool has_content(const std::string &text, size_t from)
        {
            return text.find_first_not_of(" \t\r\n", from) != std::string::npos;
        }

        /// Reads one request line (up to the first '\n', or EOF) from a
        /// non-blocking socket. A request is a single line: if non-whitespace
        /// bytes already follow the first newline (sent with the request), it is
        /// rejected instead of silently running only its first line.
        ReadStatus read_request(int fd, std::string &request)
        {
            const auto deadline = Clock::now() + REQUEST_TIMEOUT;
            std::string buffer;
            char chunk[4096];

            while (true)
            {
                size_t newline = buffer.find('\n');
                if (newline != std::string::npos)
                {
                    if (newline > MAX_REQUEST_BYTES)
                    {
                        return ReadStatus::TOO_LARGE;
                    }
                    // Look at what the client sent along with the first line,
                    // without waiting: a client may keep its end open.
                    while (!has_content(buffer, newline + 1) &&
                           buffer.size() <= 2 * MAX_REQUEST_BYTES)
                    {
                        ssize_t n = read(fd, chunk, sizeof(chunk));
                        if (n > 0)
                        {
                            buffer.append(chunk, static_cast<size_t>(n));
                        }
                        else if (n < 0 && errno == EINTR)
                        {
                            continue;
                        }
                        else
                        {
                            break; // EOF, nothing available yet, or error
                        }
                    }
                    if (has_content(buffer, newline + 1))
                    {
                        return ReadStatus::MULTI_LINE;
                    }
                    request = buffer.substr(0, newline);
                    return ReadStatus::OK;
                }
                if (buffer.size() > MAX_REQUEST_BYTES)
                {
                    return ReadStatus::TOO_LARGE;
                }

                ssize_t n = read(fd, chunk, sizeof(chunk));
                if (n > 0)
                {
                    buffer.append(chunk, static_cast<size_t>(n));
                    continue;
                }
                if (n == 0)
                {
                    // EOF ends the request even without a trailing newline
                    if (buffer.empty())
                    {
                        return ReadStatus::CLOSED;
                    }
                    if (buffer.size() > MAX_REQUEST_BYTES)
                    {
                        return ReadStatus::TOO_LARGE;
                    }
                    request = std::move(buffer);
                    return ReadStatus::OK;
                }
                if (errno == EINTR)
                {
                    continue;
                }
                if (errno != EAGAIN && errno != EWOULDBLOCK)
                {
                    return ReadStatus::ERROR;
                }

                int timeout = remaining_ms(deadline);
                if (timeout == 0)
                {
                    return buffer.empty() ? ReadStatus::CLOSED : ReadStatus::TIMEOUT;
                }
                pollfd pfd{fd, POLLIN, 0};
                if (poll(&pfd, 1, timeout) < 0 && errno != EINTR)
                {
                    return ReadStatus::ERROR;
                }
            }
        }

        /// Writes the whole response to a non-blocking socket, then half-closes
        /// it so the client sees the end of the response. Returns false if the
        /// client went away or did not read it in time.
        bool send_response(int fd, const std::string &response)
        {
            const auto deadline = Clock::now() + RESPONSE_TIMEOUT;
            size_t sent = 0;

            while (sent < response.size())
            {
                ssize_t n = send(fd, response.data() + sent, response.size() - sent, MSG_NOSIGNAL);
                if (n > 0)
                {
                    sent += static_cast<size_t>(n);
                    continue;
                }
                if (n < 0 && errno == EINTR)
                {
                    continue;
                }
                if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
                {
                    if (errno != EPIPE && errno != ECONNRESET)
                    {
                        std::fprintf(stderr, "[WARNING] Write to client failed: %s\n",
                                     strerror(errno));
                    }
                    return false;
                }

                int timeout = remaining_ms(deadline);
                if (timeout == 0)
                {
                    std::fprintf(stderr,
                                 "[WARNING] Client did not read its response in time "
                                 "(%zu of %zu bytes sent)\n",
                                 sent, response.size());
                    return false;
                }
                pollfd pfd{fd, POLLOUT, 0};
                if (poll(&pfd, 1, timeout) < 0 && errno != EINTR)
                {
                    return false;
                }
            }

            shutdown(fd, SHUT_WR); // Signal client that response is complete
            return true;
        }

        /// Reads and drops what the client still sends (extra lines, the rest of
        /// an oversized request) until it closes, for a bounded time and size.
        /// Closing a socket with unread input resets the connection, which can
        /// make the client lose the response it has not read yet.
        void discard_input(int fd)
        {
            constexpr size_t MAX_DISCARD_BYTES = 4 * 1024 * 1024;
            const auto deadline = Clock::now() + std::chrono::seconds(1);
            char chunk[4096];
            size_t discarded = 0;

            while (discarded < MAX_DISCARD_BYTES)
            {
                ssize_t n = read(fd, chunk, sizeof(chunk));
                if (n > 0)
                {
                    discarded += static_cast<size_t>(n);
                    continue;
                }
                if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
                {
                    return; // Client closed, or the connection is gone
                }
                int timeout = remaining_ms(deadline);
                if (timeout == 0)
                {
                    return;
                }
                pollfd pfd{fd, POLLIN, 0};
                if (poll(&pfd, 1, timeout) < 0 && errno != EINTR)
                {
                    return;
                }
            }
        }

        /// Only the user running the daemon may use it: any client can run
        /// arbitrary commands with the daemon's privileges.
        bool peer_is_authorized(int fd)
        {
            ucred cred{};
            socklen_t len = sizeof(cred);
            if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0)
            {
                return false;
            }
            return cred.uid == geteuid();
        }

        const char *job_state_name(JobState state)
        {
            switch (state)
            {
            case JobState::QUEUED:
                return "QUEUED";
            case JobState::RUNNING:
                return "RUNNING";
            case JobState::COMPLETED:
                return "COMPLETED";
            case JobState::FAILED:
                return "FAILED";
            case JobState::TIMEOUT:
                return "TIMEOUT";
            case JobState::CANCELLED:
                return "CANCELLED";
            }
            return "UNKNOWN";
        }

        /// Escapes a value so that it fits on one line: a path may contain any
        /// byte but NUL. Backslash becomes \\, control characters \xNN.
        std::string escape_value(const std::string &value)
        {
            std::string out;
            for (char c : value)
            {
                auto byte = static_cast<unsigned char>(c);
                if (c == '\\')
                {
                    out += "\\\\";
                }
                else if (byte < 0x20 || byte == 0x7f)
                {
                    char buf[5];
                    std::snprintf(buf, sizeof(buf), "\\x%02x", byte);
                    out += buf;
                }
                else
                {
                    out += c;
                }
            }
            return out;
        }

        /// INFO reply: one key=value per line
        std::string format_info(const std::string &name, const SessionInfo &info)
        {
            auto jobs = [&info](JobState state)
            {
                auto it = info.jobs.find(state);
                return std::to_string(it == info.jobs.end() ? 0 : it->second);
            };
            std::ostringstream out;
            out << "session=" << name << "\n"
                << "state=" << session_state_name(info.state) << "\n"
                << "pid=" << (info.pid > 0 ? std::to_string(info.pid) : "none") << "\n"
                << "cwd=" << escape_value(info.cwd) << "\n"
                << "age_ms=" << info.age.count() << "\n"
                << "idle_ms=" << info.idle.count() << "\n"
                << "last_exit_code="
                << (info.last_exit_code ? std::to_string(*info.last_exit_code) : "?") << "\n"
                << "running=" << info.running << "\n"
                << "queue_depth=" << info.queue_depth << "\n"
                << "processes=" << (info.processes ? std::to_string(*info.processes) : "?") << "\n"
                << "jobs_queued=" << jobs(JobState::QUEUED) << "\n"
                << "jobs_running=" << jobs(JobState::RUNNING) << "\n"
                << "jobs_completed=" << jobs(JobState::COMPLETED) << "\n"
                << "jobs_failed=" << jobs(JobState::FAILED) << "\n"
                << "jobs_timeout=" << jobs(JobState::TIMEOUT) << "\n"
                << "jobs_cancelled=" << jobs(JobState::CANCELLED) << "\n";
            return out.str();
        }

        /// Frames command output so that it cannot be mistaken for a protocol
        /// error: "OK <fields> exit_code=<N|?> bytes=<B>\n" followed by exactly B
        /// bytes of output. A non-empty output always ends with a newline.
        std::string frame_output(const std::string &fields, std::string output,
                                 const std::optional<int> &exit_code)
        {
            if (!output.empty() && output.back() != '\n')
            {
                output += '\n';
            }
            std::string header = "OK";
            if (!fields.empty())
            {
                header += " " + fields;
            }
            header += " exit_code=" + (exit_code ? std::to_string(*exit_code) : std::string("?"));
            header += " bytes=" + std::to_string(output.size()) + "\n";
            return header + output;
        }
    } // namespace

    Daemon::Daemon(const std::string &socket_path, bool legacy_replies)
        : socket_path_(socket_path), legacy_replies_(legacy_replies),
          socket_(std::make_unique<UnixSocket>(socket_path))
    {
        // Wake pipe: stop() and signal handlers write to it to interrupt run().
        // Non-blocking so a writer can never block, close-on-exec so shells
        // do not inherit it.
        if (pipe2(wake_pipe_, O_CLOEXEC | O_NONBLOCK) < 0)
        {
            throw std::runtime_error("Failed to create wake pipe: " + std::string(strerror(errno)));
        }
    }

    Daemon::~Daemon()
    {
        stop();
        socket_->close();

        // Wake handlers blocked on client I/O: shutting a socket down makes its
        // pending poll()/read() return. A handler running EXEC still finishes
        // that command first (at most the EXEC timeout).
        std::list<ClientHandler> handlers;
        {
            std::lock_guard<std::mutex> lock(handlers_mutex_);
            for (auto &handler : client_handlers_)
            {
                if (handler.fd >= 0)
                {
                    shutdown(handler.fd, SHUT_RDWR);
                }
            }
            // splice() keeps the nodes in place: running threads still own them
            handlers.splice(handlers.end(), client_handlers_);
        }
        for (auto &handler : handlers)
        {
            if (handler.thread.joinable())
            {
                handler.thread.join();
            }
        }

        // In parallel: each session may need its whole grace period
        std::vector<std::thread> terminators;
        for (const auto &session : list_sessions())
        {
            try
            {
                terminators.emplace_back([session] { session->terminate(); });
            }
            catch (const std::system_error &)
            {
                session->terminate(); // No more threads allowed: do it here
            }
        }
        for (auto &terminator : terminators)
        {
            terminator.join();
        }

        close(wake_pipe_[0]);
        close(wake_pipe_[1]);
    }

    void Daemon::run()
    {
        socket_->bind_and_listen();

        std::cout << "Daemon listening..." << std::endl;

        while (true)
        {
            cleanup_finished_handlers();

            // When every handler is busy, leave new clients in the listen
            // backlog and only watch the wake pipe until a slot frees up.
            bool can_accept = active_handlers_ < MAX_HANDLERS;
            pollfd fds[2] = {{wake_pipe_[0], POLLIN, 0},
                             {socket_->fd(), static_cast<short>(can_accept ? POLLIN : 0), 0}};
            int ready = poll(fds, 2, can_accept ? 1000 : 100);
            if (ready < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                std::cerr << "poll failed: " << strerror(errno) << std::endl;
                break;
            }

            if (fds[0].revents != 0)
            {
                unsigned char bytes[64];
                ssize_t n;
                int signal_number = 0;
                while ((n = read(wake_pipe_[0], bytes, sizeof(bytes))) > 0)
                {
                    for (ssize_t i = 0; i < n; ++i)
                    {
                        if (bytes[i] != 0)
                        {
                            signal_number = bytes[i];
                        }
                    }
                }
                if (signal_number != 0)
                {
                    std::cout << "Received signal " << signal_number << ", shutting down..."
                              << std::endl;
                }
                break;
            }

            if (!(fds[1].revents & POLLIN))
            {
                continue;
            }

            int client_fd = socket_->accept_client();
            if (client_fd < 0)
            {
                if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR &&
                    errno != ECONNABORTED)
                {
                    std::cerr << "Accept failed: " << strerror(errno) << std::endl;
                    // Avoid spinning when out of descriptors
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                continue;
            }

            if (!peer_is_authorized(client_fd))
            {
                std::fprintf(stderr, "[WARNING] Rejected client owned by another user\n");
                close(client_fd);
                continue;
            }

            spawn_handler(client_fd);
        }

        // The accept loop owns the listener: close it here, once
        socket_->close();
        std::cout << "Daemon stopped" << std::endl;
    }

    void Daemon::stop() noexcept
    {
        // Only async-signal-safe operations here
        int saved_errno = errno;
        unsigned char byte = 0;
        ssize_t ignored = write(wake_pipe_[1], &byte, 1); // Full pipe: a wake-up is pending
        (void)ignored;
        errno = saved_errno;
    }

    void Daemon::spawn_handler(int client_fd)
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        ClientHandler &handler = client_handlers_.emplace_back();
        handler.fd = client_fd;
        active_handlers_++;
        try
        {
            // The thread cannot reach finish_handler() before we release the lock
            handler.thread = std::thread(
                [this, &handler, client_fd]()
                {
                    handle_client(client_fd);
                    finish_handler(handler);
                });
        }
        catch (const std::system_error &e)
        {
            std::fprintf(stderr, "[WARNING] Cannot start client handler: %s\n", e.what());
            close(client_fd);
            client_handlers_.pop_back();
            active_handlers_--;
        }
    }

    void Daemon::finish_handler(ClientHandler &handler)
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        // Closed under the lock so the destructor never shuts down a reused fd
        close(handler.fd);
        handler.fd = -1;
        handler.done = true;
        active_handlers_--;
    }

    void Daemon::cleanup_finished_handlers()
    {
        std::list<ClientHandler> finished;
        {
            std::lock_guard<std::mutex> lock(handlers_mutex_);
            for (auto it = client_handlers_.begin(); it != client_handlers_.end();)
            {
                auto next = std::next(it);
                if (it->done)
                {
                    finished.splice(finished.end(), client_handlers_, it);
                }
                it = next;
            }
        }
        // Done threads are exiting: joining them is immediate
        for (auto &handler : finished)
        {
            if (handler.thread.joinable())
            {
                handler.thread.join();
            }
        }
    }

    void Daemon::handle_client(int client_fd)
    {
        std::string request;
        std::string response;
        bool stop_requested = false;

        switch (read_request(client_fd, request))
        {
        case ReadStatus::OK:
            response = process_command(request, stop_requested);
            break;
        case ReadStatus::TOO_LARGE:
            response =
                "ERROR: Request too large (max " + std::to_string(MAX_REQUEST_BYTES) + " bytes)\n";
            break;
        case ReadStatus::TIMEOUT:
            response = "ERROR: Request incomplete (no newline received in time)\n";
            break;
        case ReadStatus::MULTI_LINE:
            response = "ERROR: Multi-line requests are not supported (one request = one "
                       "line); write the commands to a script file and run it\n";
            break;
        case ReadStatus::CLOSED:
        case ReadStatus::ERROR:
            return;
        }

        if (send_response(client_fd, response))
        {
            discard_input(client_fd);
        }

        if (stop_requested)
        {
            stop();
        }
    }

    std::string Daemon::process_command(const std::string &command, bool &stop_requested)
    {
        std::istringstream iss(command);
        std::string action;
        iss >> action;

        std::string response;

        // Job commands need "<session> <job_id>". Reject a request that lacks either
        // one instead of acting on an unset job id.
        if (action == "JOB_STATUS" || action == "JOB_OUTPUT" || action == "JOB_CANCEL" ||
            action == "JOB_CLEANUP")
        {
            std::istringstream probe(command);
            std::string skipped_action, probe_session;
            uint64_t probe_job_id;
            if (!(probe >> skipped_action >> probe_session >> probe_job_id))
            {
                response = "ERROR: Usage: " + action + " <session> <job_id>" +
                           (action == "JOB_OUTPUT" ? " [partial]" : "") + "\n";
            }
        }

        if (!response.empty())
        {
            // Usage error already set; sent below.
        }
        else if (action == "CREATE")
        {
            std::string name;
            iss >> std::ws;
            std::getline(iss, name);
            // Trim trailing whitespace
            while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back())))
            {
                name.pop_back();
            }

            std::fprintf(stderr, "[DEBUG] CREATE command for session name: %s\n", name.c_str());
            if (name.empty())
            {
                response = "ERROR: Session name required\n";
            }
            else if (!validate_session_name(name))
            {
                response = "ERROR: Invalid session name (use alphanumeric, underscore, hyphen "
                           "only, max 64 chars)\n";
            }
            else
            {
                std::string error;
                auto session = create_session(name, error);
                response = session ? "OK: Session created\n" : "ERROR: " + error + "\n";
            }
        }
        else if (action == "LIST")
        {
            std::fprintf(stderr, "[DEBUG] LIST command received\n");
            response = "Sessions:\n";
            for (const auto &session : list_sessions())
            {
                response +=
                    "  - " + session->name() + " " + session_state_name(session->state()) + "\n";
            }
        }
        else if (action == "INFO")
        {
            std::string session_name;
            iss >> session_name;
            std::fprintf(stderr, "[DEBUG] INFO command for session: %s\n", session_name.c_str());
            auto session = get_session(session_name);
            response = session ? format_info(session->name(), session->info())
                               : "ERROR: Session not found\n";
        }
        else if (action == "EXEC")
        {
            std::string session_name;
            iss >> session_name;
            std::string cmd;
            std::getline(iss, cmd);

            // Trim leading whitespace from command
            size_t start = cmd.find_first_not_of(" \t");
            if (start != std::string::npos)
            {
                cmd = cmd.substr(start);
            }
            std::fprintf(stderr, "[DEBUG] EXEC command for session: %s, command: %s\n",
                         session_name.c_str(), cmd.c_str());
            auto session = get_session(session_name);
            if (session)
            {
                std::string error;
                auto result = session->execute(cmd, &error);
                if (!result)
                {
                    response = "ERROR: Execution failed: " + error + "\n";
                }
                else if (legacy_replies_)
                {
                    response = result->output;
                }
                else
                {
                    response = frame_output("", std::move(result->output), result->exit_code);
                }
            }
            else
            {
                response = "ERROR: Session not found\n";
            }
        }
        else if (action == "EXEC_ASYNC")
        {
            std::string session_name;
            iss >> session_name;
            std::string cmd;
            std::getline(iss, cmd);

            // Trim leading whitespace from command
            size_t start = cmd.find_first_not_of(" \t");
            if (start != std::string::npos)
            {
                cmd = cmd.substr(start);
            }

            std::fprintf(stderr, "[DEBUG] EXEC_ASYNC command for session: %s, command: %s\n",
                         session_name.c_str(), cmd.c_str());

            auto session = get_session(session_name);
            if (session)
            {
                try
                {
                    uint64_t job_id = session->start_job(cmd);
                    response = "OK: Job " + std::to_string(job_id) + "\n";
                }
                catch (const std::exception &e)
                {
                    response = "ERROR: " + std::string(e.what()) + "\n";
                }
            }
            else
            {
                response = "ERROR: Session not found\n";
            }
        }
        else if (action == "JOB_STATUS")
        {
            std::string session_name;
            uint64_t job_id;
            iss >> session_name >> job_id;

            std::fprintf(stderr, "[DEBUG] JOB_STATUS command for session: %s, job: %lu\n",
                         session_name.c_str(), job_id);

            auto session = get_session(session_name);
            if (session)
            {
                auto info = session->get_job_info(job_id);
                if (info)
                {
                    response = std::string(job_state_name(info->state)) +
                               " elapsed_ms=" + std::to_string(info->elapsed_ms);
                    if (info->exit_code)
                    {
                        response += " exit_code=" + std::to_string(*info->exit_code);
                    }
                    response += "\n";
                }
                else
                {
                    response = "ERROR: Job not found\n";
                }
            }
            else
            {
                response = "ERROR: Session not found\n";
            }
        }
        else if (action == "JOB_OUTPUT")
        {
            std::string session_name;
            uint64_t job_id;
            std::string mode;
            iss >> session_name >> job_id >> mode;

            bool partial = (mode == "partial");

            std::fprintf(stderr,
                         "[DEBUG] JOB_OUTPUT command for session: %s, job: %lu, partial: %d\n",
                         session_name.c_str(), job_id, partial);

            auto session = get_session(session_name);
            if (session)
            {
                auto output = session->get_job_output(job_id, partial);
                if (output && legacy_replies_)
                {
                    response = std::move(output->output);
                    if (!response.empty() && response.back() != '\n')
                    {
                        response += "\n";
                    }
                }
                else if (output)
                {
                    response = frame_output(std::string("state=") + job_state_name(output->state),
                                            std::move(output->output), output->exit_code);
                }
                else
                {
                    response = "ERROR: Job not found or not ready\n";
                }
            }
            else
            {
                response = "ERROR: Session not found\n";
            }
        }
        else if (action == "JOB_CANCEL")
        {
            std::string session_name;
            uint64_t job_id;
            iss >> session_name >> job_id;

            std::fprintf(stderr, "[DEBUG] JOB_CANCEL command for session: %s, job: %lu\n",
                         session_name.c_str(), job_id);

            auto session = get_session(session_name);
            if (session)
            {
                bool success = session->cancel_job(job_id);
                response =
                    success ? "OK: Job cancelled\n" : "ERROR: Job not found or already finished\n";
            }
            else
            {
                response = "ERROR: Session not found\n";
            }
        }
        else if (action == "JOB_LIST")
        {
            std::string session_name;
            iss >> session_name;

            std::fprintf(stderr, "[DEBUG] JOB_LIST command for session: %s\n",
                         session_name.c_str());

            auto session = get_session(session_name);
            if (session)
            {
                auto job_ids = session->list_jobs();
                response = "Jobs:\n";
                for (uint64_t id : job_ids)
                {
                    auto info = session->get_job_info(id);
                    if (info)
                    {
                        response += "  - Job " + std::to_string(id) + " (" +
                                    job_state_name(info->state) + "): " + info->command + "\n";
                    }
                }
            }
            else
            {
                response = "ERROR: Session not found\n";
            }
        }
        else if (action == "JOB_CLEANUP")
        {
            std::string session_name;
            uint64_t job_id;
            iss >> session_name >> job_id;

            std::fprintf(stderr, "[DEBUG] JOB_CLEANUP command for session: %s, job: %lu\n",
                         session_name.c_str(), job_id);

            auto session = get_session(session_name);
            if (session)
            {
                bool success = session->cleanup_job(job_id);
                response = success ? "OK: Job removed\n" : "ERROR: Job not found\n";
            }
            else
            {
                response = "ERROR: Session not found\n";
            }
        }
        else if (action == "SCREEN")
        {
            std::string session_name;
            iss >> session_name;

            std::fprintf(stderr, "[DEBUG] SCREEN command for session: %s\n", session_name.c_str());
            auto session = get_session(session_name);
            if (session)
            {
                auto snap = session->screen_snapshot();
                response =
                    "# screen=" + std::string(snap.alternate_screen ? "alternate" : "primary") +
                    " cols=" + std::to_string(snap.cols) + " rows=" + std::to_string(snap.rows) +
                    " cursor=" + std::to_string(snap.cursor_x) + "," +
                    std::to_string(snap.cursor_y) + "\n" + snap.text;
                if (!snap.text.empty() && snap.text.back() != '\n')
                {
                    response += "\n";
                }
            }
            else
            {
                response = "ERROR: Session not found\n";
            }
        }
        else if (action == "INTERRUPT")
        {
            std::string session_name;
            iss >> session_name;

            std::fprintf(stderr, "[DEBUG] INTERRUPT command for session: %s\n",
                         session_name.c_str());
            auto session = get_session(session_name);
            if (session)
            {
                response = session->interrupt() ? "OK: Signal sent\n" : "OK: No command running\n";
            }
            else
            {
                response = "ERROR: Session not found\n";
            }
        }
        else if (action == "SETENV")
        {
            std::string session_name, key, value;
            iss >> session_name >> key;
            std::getline(iss, value);

            // Trim leading whitespace from value
            size_t start = value.find_first_not_of(" \t");
            if (start != std::string::npos)
            {
                value = value.substr(start);
            }

            auto session = get_session(session_name);
            // Never log the value: environment variables often hold secrets.
            std::fprintf(stderr, "[DEBUG] SETENV command for session: %s, key: %s\n",
                         session_name.c_str(), key.c_str());
            if (session)
            {
                try
                {
                    session->set_env(key, value);
                    response = "OK: Environment variable set\n";
                }
                catch (const std::exception &e)
                {
                    response = "ERROR: " + std::string(e.what()) + "\n";
                }
            }
            else
            {
                response = "ERROR: Session not found\n";
            }
        }
        else if (action == "DESTROY")
        {
            std::string name;
            iss >> name;
            std::fprintf(stderr, "[DEBUG] DESTROY command for session name: %s\n", name.c_str());
            std::optional<size_t> survivors;
            if (!destroy_session(name, survivors))
            {
                response = "ERROR: Session not found\n";
            }
            else if (!survivors)
            {
                response = "OK: Session destroyed, but its processes could not be listed: some "
                           "may be left\n";
            }
            else if (*survivors > 0)
            {
                response = "OK: Session destroyed, but " + std::to_string(*survivors) +
                           " process(es) could not be killed\n";
            }
            else
            {
                response = "OK: Session destroyed\n";
            }
        }
        else if (action == "VERSION")
        {
            std::fprintf(stderr, "[DEBUG] VERSION command received\n");
            response = version_string() + "\n";
        }
        else if (action == "HELP")
        {
            std::fprintf(stderr, "[DEBUG] HELP command received\n");
            response =
                "Available commands:\n"
                "  CREATE <name>              - Create a new PTY session\n"
                "  LIST                       - List sessions with their state "
                "(ALIVE/DESYNC/DEAD)\n"
                "  INFO <name>                - Session state, pid, cwd, activity and job "
                "counts (key=value lines)\n"
                "  EXEC <name> <cmd>          - Execute command in session (sync, 30s timeout)\n"
                "                               reply: OK exit_code=<N|?> bytes=<B>, then the "
                "output\n"
                "  EXEC_ASYNC <name> <cmd>    - Queue a job and return its ID without waiting\n"
                "  JOB_STATUS <name> <id>     - Get job status (QUEUED/RUNNING/COMPLETED/"
                "FAILED/TIMEOUT/CANCELLED, exit_code)\n"
                "  JOB_OUTPUT <name> <id> [partial] - Get job output\n"
                "                               reply: OK state=<S> exit_code=<N|?> bytes=<B>, "
                "then the output\n"
                "  JOB_LIST <name>            - List all jobs in session\n"
                "  JOB_CANCEL <name> <id>     - Cancel a queued or running job\n"
                "  JOB_CLEANUP <name> <id>    - Remove finished job from tracking\n"
                "  SCREEN <name>              - Show what the session's terminal displays\n"
                "  INTERRUPT <name>           - Ctrl+C to the running command\n"
                "  SETENV <name> <k> <v>      - Set environment variable\n"
                "  DESTROY <name>             - Destroy a session and kill all its processes\n"
                "  VERSION                    - Show shelld and libghostty-vt versions\n"
                "  HELP                       - Show this help message\n"
                "  EXIT                       - Stop the daemon\n"
                "\n"
                "Notes:\n"
                "  - A session runs one command at a time, in order. EXEC_ASYNC does not make\n"
                "    jobs parallel: use several sessions.\n"
                "  - Any client can change, interrupt or destroy any session: use one session\n"
                "    per client or agent.\n"
                "  - Sessions and jobs live in memory: they survive a client disconnection, not\n"
                "    a daemon restart.\n"
                "  - Access to the socket is the right to run any command as the daemon's user.\n"
                "    Never share it with untrusted code or over a network.\n";
        }
        else if (action == "EXIT")
        {
            response = "Daemon shutting down...\n";
            std::fprintf(stderr, "[DEBUG] EXIT command received\n");
            // Stopping happens once the response has been sent
            stop_requested = true;
        }
        else
        {
            std::fprintf(stderr, "[DEBUG] Unknown command received: %s\n", action.c_str());
            response = "ERROR: Unknown command. Use HELP for available commands.\n";
        }

        return response;
    }

    std::shared_ptr<PTYSession> Daemon::create_session(const std::string &name, std::string &error)
    {
        // Validate session name
        if (!validate_session_name(name))
        {
            error = "Invalid session name";
            return nullptr;
        }

        std::unique_lock<std::mutex> lock(sessions_mutex_);

        auto it = sessions_.find(name);
        if (it != sessions_.end())
        {
            // state() may wait for the shell's exit to be handled: do not block
            // the other sessions meanwhile
            auto existing = it->second;
            lock.unlock();
            SessionState state = existing->state();
            error = state == SessionState::ALIVE
                        ? "Session already exists"
                        : std::string("Session name is held by a ") + session_state_name(state) +
                              " session (kept for diagnosis); DESTROY it first";
            return nullptr;
        }

        try
        {
            auto session = std::make_shared<PTYSession>(name);
            sessions_[name] = session;
            return session;
        }
        catch (const std::exception &e)
        {
            std::cerr << "Failed to create session '" << name << "': " << e.what() << std::endl;
            error = "Session creation failed: " + std::string(e.what());
            return nullptr;
        }
    }

    std::shared_ptr<PTYSession> Daemon::get_session(const std::string &name)
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);

        auto it = sessions_.find(name);
        if (it != sessions_.end())
        {
            return it->second;
        }
        return nullptr;
    }

    bool Daemon::destroy_session(const std::string &name, std::optional<size_t> &survivors)
    {
        std::shared_ptr<PTYSession> session;
        {
            std::lock_guard<std::mutex> lock(sessions_mutex_);
            auto it = sessions_.find(name);
            if (it == sessions_.end())
            {
                return false;
            }
            session = std::move(it->second);
            sessions_.erase(it);
        }
        // Explicit: other requests may still hold the session, so dropping our
        // reference does not necessarily destroy it
        survivors = session->terminate();
        return true;
    }

    std::vector<std::shared_ptr<PTYSession>> Daemon::list_sessions()
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);

        std::vector<std::shared_ptr<PTYSession>> sessions;
        sessions.reserve(sessions_.size());
        for (const auto &[_, session] : sessions_)
        {
            sessions.push_back(session);
        }
        return sessions;
    }

} // namespace shelld
