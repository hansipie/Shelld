#include "Session.hpp"
#include <array>
#include <memory>
#include <cstdio>
#include <unistd.h>
#include <cstdlib>

namespace shelld {

Session::Session(const std::string& name)
    : name_(name) {
    // Initialiser avec le répertoire HOME de l'utilisateur, sinon /tmp
    const char* home = std::getenv("HOME");
    if (home != nullptr && access(home, F_OK) == 0) {
        working_directory_ = home;
    } else {
        working_directory_ = "/tmp";
    }
}

Session::~Session() = default;

const std::string& Session::working_directory() const {
    return working_directory_;
}

std::optional<std::string> Session::execute(const std::string& command) {
    // Construire la commande avec cd et variables d'env
    std::string full_command = "cd " + working_directory_ + " && ";

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        for (const auto& [key, value] : env_vars_) {
            full_command += key + "=\"" + value + "\" ";
        }
    }

    full_command += command + " 2>&1";

    // DEBUG: afficher la commande à exécuter
    std::fprintf(stderr, "[DEBUG] Session '%s' executing: %s\n", name_.c_str(), full_command.c_str());

    // Exécuter via popen (simplifié - en production, utiliser fork/exec ou PTY)
    std::array<char, 4096> buffer;
    std::string result;

    // Équivalent de Result<T, E> - on utilise optional pour simplifier
    // Utiliser un deleter personnalisé pour éviter les problèmes d'attributs avec decltype
    auto pipe_deleter = [](FILE* fp) { if (fp) pclose(fp); };
    std::unique_ptr<FILE, decltype(pipe_deleter)> pipe(
        popen(full_command.c_str(), "r"),
        pipe_deleter
    );

    if (!pipe) {
        return std::nullopt;  // Équivalent de None en Rust
    }

    while (fgets(buffer.data(), buffer.size(), pipe.get()) != nullptr) {
        result += buffer.data();
    }

    return result;  // Équivalent de Some(result) en Rust
}

bool Session::set_working_directory(const std::string& path) {
    // Vérifier que le chemin existe
    if (access(path.c_str(), F_OK) != 0) {
        return false;
    }
    working_directory_ = path;
    return true;
}

void Session::set_env(const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    env_vars_[key] = value;
}

std::optional<std::string> Session::get_env(const std::string& key) const {
    std::lock_guard<std::mutex> lock(state_mutex_);

    auto it = env_vars_.find(key);
    if (it != env_vars_.end()) {
        return it->second;
    }
    return std::nullopt;
}

} // namespace shelld
