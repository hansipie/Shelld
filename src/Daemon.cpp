#include "Daemon.hpp"
#include "Version.hpp"
#include <iostream>
#include <sstream>
#include <cstring>
#include <cerrno>
#include <unistd.h>
#include <signal.h>
#include <sys/socket.h>

namespace shelld
{

    Daemon::Daemon(const std::string &socket_path)
        : socket_path_(socket_path), socket_(std::make_unique<UnixSocket>(socket_path))
    {
    }

    Daemon::~Daemon()
    {
        stop();

        // Wait for all handler threads to finish
        {
            std::lock_guard<std::mutex> lock(handlers_mutex_);
            for (auto &t : client_handlers_)
            {
                if (t.joinable())
                {
                    t.join();
                }
            }
            client_handlers_.clear();
        }
    }

    void Daemon::run()
    {
        running_ = true;
        socket_->bind_and_listen();

        std::cout << "Daemon listening..." << std::endl;

        while (running_)
        {
            // Periodically cleanup finished handlers
            cleanup_finished_handlers();

            int client_fd = socket_->accept_client();
            if (client_fd < 0)
            {
                if (running_)
                {
                    std::cerr << "Accept failed" << std::endl;
                }
                continue;
            }

            // Wait if too many active handlers
            while (active_handlers_ >= MAX_HANDLERS && running_)
            {
                cleanup_finished_handlers();
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }

            if (!running_)
            {
                close(client_fd);
                break;
            }

            // Spawn handler thread
            {
                std::lock_guard<std::mutex> lock(handlers_mutex_);
                active_handlers_++;
                client_handlers_.emplace_back(
                    [this, client_fd]()
                    {
                        handle_client(client_fd);
                        close(client_fd);
                        active_handlers_--;
                    });
            }
        }
    }

    void Daemon::stop()
    {
        running_ = false;
        socket_->close();
    }

    void Daemon::cleanup_finished_handlers()
    {
        // Note: std::thread doesn't have a way to check if finished without joining.
        // For simplicity, we don't actively clean up here - threads are joined in destructor.
        // A more sophisticated approach would use std::async with std::future.
    }

    void Daemon::handle_client(int client_fd)
    {
        char buffer[4096];
        ssize_t bytes_read = read(client_fd, buffer, sizeof(buffer) - 1);

        if (bytes_read > 0)
        {
            buffer[bytes_read] = '\0';
            process_command(client_fd, std::string(buffer));
        }
    }

    void Daemon::process_command(int client_fd, const std::string &command)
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
                auto session = create_session(name);
                response = session ? "OK: Session created\n"
                                   : "ERROR: Session exists or creation failed\n";
            }
        }
        else if (action == "LIST")
        {
            std::fprintf(stderr, "[DEBUG] LIST command received\n");
            auto names = list_sessions();
            response = "Sessions:\n";
            for (const auto &name : names)
            {
                response += "  - " + name + "\n";
            }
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
                response = result ? *result : "ERROR: Execution failed: " + error + "\n";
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
                    std::string state_str;
                    switch (info->state)
                    {
                    case shelld::JobState::RUNNING:
                        state_str = "RUNNING";
                        break;
                    case shelld::JobState::COMPLETED:
                        state_str = "COMPLETED";
                        break;
                    case shelld::JobState::FAILED:
                        state_str = "FAILED";
                        break;
                    case shelld::JobState::TIMEOUT:
                        state_str = "TIMEOUT";
                        break;
                    case shelld::JobState::CANCELLED:
                        state_str = "CANCELLED";
                        break;
                    }
                    response = state_str + " elapsed_ms=" + std::to_string(info->elapsed_ms);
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
                if (output)
                {
                    response = *output;
                    if (!response.empty() && response.back() != '\n')
                    {
                        response += "\n";
                    }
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
                        std::string state_str;
                        switch (info->state)
                        {
                        case shelld::JobState::RUNNING:
                            state_str = "RUNNING";
                            break;
                        case shelld::JobState::COMPLETED:
                            state_str = "COMPLETED";
                            break;
                        case shelld::JobState::FAILED:
                            state_str = "FAILED";
                            break;
                        case shelld::JobState::TIMEOUT:
                            state_str = "TIMEOUT";
                            break;
                        case shelld::JobState::CANCELLED:
                            state_str = "CANCELLED";
                            break;
                        }
                        response += "  - Job " + std::to_string(id) + " (" + state_str +
                                    "): " + info->command + "\n";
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
                if (session->send_signal(SIGINT))
                {
                    response = "OK: Signal sent\n";
                }
                else
                {
                    response = "ERROR: Failed to send signal\n";
                }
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
                catch (const std::invalid_argument &e)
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
            response =
                destroy_session(name) ? "OK: Session destroyed\n" : "ERROR: Session not found\n";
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
                "  LIST                       - List all active sessions\n"
                "  EXEC <name> <cmd>          - Execute command in session (sync, 30s timeout)\n"
                "  EXEC_ASYNC <name> <cmd>    - Start async job, returns job ID\n"
                "  JOB_STATUS <name> <id>     - Get job status (RUNNING/COMPLETED/FAILED/etc, "
                "exit_code)\n"
                "  JOB_OUTPUT <name> <id> [partial] - Get job output\n"
                "  JOB_LIST <name>            - List all jobs in session\n"
                "  JOB_CANCEL <name> <id>     - Cancel running job\n"
                "  JOB_CLEANUP <name> <id>    - Remove finished job from tracking\n"
                "  SCREEN <name>              - Show what the session's terminal displays\n"
                "  INTERRUPT <name>           - Send SIGINT (Ctrl+C) to session\n"
                "  SETENV <name> <k> <v>      - Set environment variable\n"
                "  DESTROY <name>             - Destroy a session\n"
                "  VERSION                    - Show shelld and libghostty-vt versions\n"
                "  HELP                       - Show this help message\n"
                "  EXIT                       - Stop the daemon\n";
        }
        else if (action == "EXIT")
        {
            response = "Daemon shutting down...\n";
            std::fprintf(stderr, "[DEBUG] EXIT command received\n");
            ssize_t written = write(client_fd, response.c_str(), response.size());
            if (written < 0 && errno != EPIPE && errno != ECONNRESET)
            {
                std::fprintf(stderr, "[WARNING] Write to client failed: %s\n", strerror(errno));
            }
            stop();
            return;
        }
        else
        {
            std::fprintf(stderr, "[DEBUG] Unknown command received: %s\n", action.c_str());
            response = "ERROR: Unknown command. Use HELP for available commands.\n";
        }

        // Write response to client with error handling
        ssize_t written = write(client_fd, response.c_str(), response.size());
        if (written < 0)
        {
            // Client disconnected or other error - log but don't crash
            // EPIPE and ECONNRESET are expected when client disconnects early (e.g., timeout)
            if (errno != EPIPE && errno != ECONNRESET)
            {
                std::fprintf(stderr, "[WARNING] Write to client failed: %s\n", strerror(errno));
            }
            return; // Don't attempt shutdown() if write failed
        }

        // Only shutdown if write succeeded
        shutdown(client_fd, SHUT_WR); // Signal client that response is complete
    }

    std::shared_ptr<PTYSession> Daemon::create_session(const std::string &name)
    {
        // Validate session name
        if (!validate_session_name(name))
        {
            return nullptr;
        }

        std::lock_guard<std::mutex> lock(sessions_mutex_);

        if (sessions_.count(name) > 0)
        {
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

    bool Daemon::destroy_session(const std::string &name)
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        return sessions_.erase(name) > 0;
    }

    std::vector<std::string> Daemon::list_sessions()
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);

        std::vector<std::string> names;
        names.reserve(sessions_.size());
        for (const auto &[name, _] : sessions_)
        {
            names.push_back(name);
        }
        return names;
    }

} // namespace shelld
