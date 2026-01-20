#include "Daemon.hpp"
#include <iostream>
#include <sstream>
#include <cstring>
#include <unistd.h>

namespace shelld {

Daemon::Daemon(const std::string& socket_path)
    : socket_path_(socket_path)
    , socket_(std::make_unique<UnixSocket>(socket_path)) {
}

Daemon::~Daemon() {
    stop();
}

void Daemon::run() {
    running_ = true;
    socket_->bind_and_listen();

    std::cout << "Daemon listening..." << std::endl;

    while (running_) {
        int client_fd = socket_->accept_client();
        if (client_fd < 0) {
            if (running_) {
                std::cerr << "Accept failed" << std::endl;
            }
            continue;
        }

        // TODO: Gérer dans un thread séparé pour le parallélisme
        handle_client(client_fd);
        close(client_fd);
    }
}

void Daemon::stop() {
    running_ = false;
    socket_->close();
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
        auto session = create_session(name);
        response = session ? "OK: Session created\n" : "ERROR: Session exists\n";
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

        auto session = get_session(session_name);
        if (session) {
            auto result = session->execute(cmd);
            response = result.value_or("ERROR: Execution failed\n");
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
                   "  CREATE <name>       - Create a new session\n"
                   "  LIST                - List all active sessions\n"
                   "  EXEC <name> <cmd>   - Execute command in session\n"
                   "  DESTROY <name>      - Destroy a session\n"
                   "  HELP                - Show this help message\n"
                   "  EXIT                - Stop the daemon\n";
    }
    else if (action == "EXIT") {
        response = "Daemon shutting down...\n";
        write(client_fd, response.c_str(), response.size());
        stop();
        return;
    }
    else {
        response = "ERROR: Unknown command. Use HELP for available commands.\n";
    }

    write(client_fd, response.c_str(), response.size());
}

std::shared_ptr<Session> Daemon::create_session(const std::string& name) {
    // Équivalent de: let mut sessions = self.sessions.lock().unwrap();
    std::lock_guard<std::mutex> lock(sessions_mutex_);

    if (sessions_.count(name) > 0) {
        return nullptr;
    }

    auto session = std::make_shared<Session>(name);
    sessions_[name] = session;
    return session;
}

std::shared_ptr<Session> Daemon::get_session(const std::string& name) {
    std::lock_guard<std::mutex> lock(sessions_mutex_);

    auto it = sessions_.find(name);
    if (it != sessions_.end()) {
        return it->second;  // Retourne un shared_ptr (comme Arc::clone)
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
