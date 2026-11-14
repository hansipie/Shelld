#pragma once

#include <string>
#include <optional>
#include <mutex>
#include <map>

namespace shelld
{

    /// Session shell persistante
    /// Équivalent Rust: struct Session avec Arc<Mutex<>> pour état partagé
    class Session
    {
    public:
        explicit Session(const std::string &name);
        ~Session();

        // Non-copiable
        Session(const Session &) = delete;
        Session &operator=(const Session &) = delete;

        const std::string &name() const { return name_; }
        const std::string &working_directory() const;

        /// Exécute une commande dans cette session
        /// Retourne std::optional (équivalent de Option<String> en Rust)
        std::optional<std::string> execute(const std::string &command);

        /// Change le répertoire de travail
        bool set_working_directory(const std::string &path);

        /// Définit une variable d'environnement
        void set_env(const std::string &key, const std::string &value);

        /// Récupère une variable d'environnement
        std::optional<std::string> get_env(const std::string &key) const;

    private:
        std::string name_;
        std::string working_directory_;

        // Mutex pour protéger l'état mutable (comme Mutex<T> en Rust)
        mutable std::mutex state_mutex_;
        std::map<std::string, std::string> env_vars_;
    };

} // namespace shelld
