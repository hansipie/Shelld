#include "Daemon.hpp"
#include <iostream>
#include <sstream>
#include <cstring>
#include <cerrno>
#include <unistd.h>
#include <signal.h>
#include <sys/socket.h>

namespace shelld {

Daemon::Daemon(const std::string& socket_path)
    : socket_path_(socket_path)
    , socket_(std::make_unique<UnixSocket>(socket_path)) {
}

Daemon::~Daemon() {
    stop();

    // Wait for all handler threads to finish
    {
        std::lock_guard<std::mutex> lock(handlers_mutex_);
        for (auto& t : client_handlers_) {
            if (t.joinable()) {
                t.join();
            }
        }
        client_handlers_.clear();
    }
}

void Daemon::run() {
    running_ = true;
    socket_->bind_and_listen();

    std::cout << "Daemon listening..." << std::endl;

    while (running_) {
        // Periodically cleanup finished handlers
        cleanup_finished_handlers();

        int client_fd = socket_->accept_client();
        if (client_fd < 0) {
            if (running_) {
                std::cerr << "Accept failed" << std::endl;
            }
            continue;
        }

        // Wait if too many active handlers
        while (active_handlers_ >= MAX_HANDLERS && running_) {
            cleanup_finished_handlers();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        if (!running_) {
            close(client_fd);
            break;
        }

        // Spawn handler thread
        {
            std::lock_guard<std::mutex> lock(handlers_mutex_);
            active_handlers_++;
            client_handlers_.emplace_back([this, client_fd]() {
                handle_client(client_fd);
                close(client_fd);
                active_handlers_--;
            });
        }
    }
}

void Daemon::stop() {
    running_ = false;
    socket_->close();
}

void Daemon::cleanup_finished_handlers() {
    // Note: std::thread doesn't have a way to check if finished without joining.
    // For simplicity, we don't actively clean up here - threads are joined in destructor.
    // A more sophisticated approach would use std::async with std::future.
}

void Daemon::handle_client(int client_fd) {
    char buffer[4096];
    ssize_t bytes_read = read(client_fd, buffer, sizeof(buffer) - 1);

    if (bytes_read > 0) {
        buffer[bytes_read] = '\0';
        process_command(client_fd, std::string(buffer));
    }
}

void Daemon::process_command(int client_fd, const std::string& command) {
    std::istringstream iss(command);
    std::string action;
    iss >> action;

    std::string response;

    if (action == "CREATE") {
        std::string name;
        iss >> name;

        if (name.empty()) {
            response = "ERROR: Session name required\n";
        } else if (!validate_session_name(name)) {
            response = "ERROR: Invalid session name (use alphanumeric, underscore, hyphen only, max 64 chars)\n";
        } else {
            auto session = create_session(name);
            response = session ? "OK: Session created\n" : "ERROR: Session exists or creation failed\n";
        }
    }
    else if (action == "LIST") {
        auto names = list_sessions();
        response = "Sessions:\n";
        for (const auto& name : names) {
            response += "  - " + name + "\n";
        }
    }
    else if (action == "EXEC") {
        std::string session_name;
        iss >> session_name;
        std::string cmd;
        std::getline(iss, cmd);

        // Trim leading whitespace from command
        size_t start = cmd.find_first_not_of(" \t");
        if (start != std::string::npos) {
            cmd = cmd.substr(start);
        }

        auto session = get_session(session_name);
        if (session) {
            auto result = session->execute(cmd);
            response = result.value_or("ERROR: Execution failed\n");
        } else {
            response = "ERROR: Session not found\n";
        }
    }
    else if (action == "INTERRUPT") {
        std::string session_name;
        iss >> session_name;

        auto session = get_session(session_name);
        if (session) {
            if (session->send_signal(SIGINT)) {
                response = "OK: Signal sent\n";
            } else {
                response = "ERROR: Failed to send signal\n";
            }
        } else {
            response = "ERROR: Session not found\n";
        }
    }
    else if (action == "SETENV") {
        std::string session_name, key, value;
        iss >> session_name >> key;
        std::getline(iss, value);

        // Trim leading whitespace from value
        size_t start = value.find_first_not_of(" \t");
        if (start != std::string::npos) {
            value = value.substr(start);
        }

        auto session = get_session(session_name);
        if (session) {
            try {
                session->set_env(key, value);
                response = "OK: Environment variable set\n";
            } catch (const std::invalid_argument& e) {
                response = "ERROR: " + std::string(e.what()) + "\n";
            }
        } else {
            response = "ERROR: Session not found\n";
        }
    }
    else if (action == "DESTROY") {
        std::string name;
        iss >> name;
        response = destroy_session(name) ? "OK: Session destroyed\n" : "ERROR: Session not found\n";
    }
    else if (action == "HELP") {
        response = "Available commands:\n"
                   "  CREATE <name>           - Create a new PTY session\n"
                   "  LIST                    - List all active sessions\n"
                   "  EXEC <name> <cmd>       - Execute command in session\n"
                   "  INTERRUPT <name>        - Send SIGINT (Ctrl+C) to session\n"
                   "  SETENV <name> <k> <v>   - Set environment variable\n"
                   "  DESTROY <name>          - Destroy a session\n"
                   "  HELP                    - Show this help message\n"
                   "  EXIT                    - Stop the daemon\n";
    }
    else if (action == "EXIT") {
        response = "Daemon shutting down...\n";
        ssize_t written = write(client_fd, response.c_str(), response.size());
        if (written < 0 && errno != EPIPE && errno != ECONNRESET) {
            std::fprintf(stderr, "[WARNING] Write to client failed: %s\n", strerror(errno));
        }
        stop();
        return;
    }
    else {
        response = "ERROR: Unknown command. Use HELP for available commands.\n";
    }

    // Write response to client with error handling
    ssize_t written = write(client_fd, response.c_str(), response.size());
    if (written < 0) {
        // Client disconnected or other error - log but don't crash
        // EPIPE and ECONNRESET are expected when client disconnects early (e.g., timeout)
        if (errno != EPIPE && errno != ECONNRESET) {
            std::fprintf(stderr, "[WARNING] Write to client failed: %s\n", strerror(errno));
        }
        return;  // Don't attempt shutdown() if write failed
    }

    // Only shutdown if write succeeded
    shutdown(client_fd, SHUT_WR);  // Signal client that response is complete
}

std::shared_ptr<PTYSession> Daemon::create_session(const std::string& name) {
    // Validate session name
    if (!validate_session_name(name)) {
        return nullptr;
    }

    std::lock_guard<std::mutex> lock(sessions_mutex_);

    if (sessions_.count(name) > 0) {
        return nullptr;
    }

    try {
        auto session = std::make_shared<PTYSession>(name);
        sessions_[name] = session;
        return session;
    } catch (const std::exception& e) {
        std::cerr << "Failed to create session '" << name << "': " << e.what() << std::endl;
        return nullptr;
    }
}

std::shared_ptr<PTYSession> Daemon::get_session(const std::string& name) {
    std::lock_guard<std::mutex> lock(sessions_mutex_);

    auto it = sessions_.find(name);
    if (it != sessions_.end()) {
        return it->second;
    }
    return nullptr;
}

bool Daemon::destroy_session(const std::string& name) {
    std::lock_guard<std::mutex> lock(sessions_mutex_);
    return sessions_.erase(name) > 0;
}

std::vector<std::string> Daemon::list_sessions() {
    std::lock_guard<std::mutex> lock(sessions_mutex_);

    std::vector<std::string> names;
    names.reserve(sessions_.size());
    for (const auto& [name, _] : sessions_) {
        names.push_back(name);
    }
    return names;
}

} // namespace shelld
