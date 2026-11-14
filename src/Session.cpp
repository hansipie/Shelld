#include "Session.hpp"
#include <array>
#include <memory>
#include <cstdio>
#include <unistd.h>
#include <cstdlib>

namespace shelld
{

    Session::Session(const std::string &name) : name_(name)
    {
        // Initialiser avec le répertoire HOME de l'utilisateur, sinon /tmp
        const char *home = std::getenv("HOME");
        if (home != nullptr && access(home, F_OK) == 0)
        {
            working_directory_ = home;
        }
        else
        {
            working_directory_ = "/tmp";
        }
    }

    Session::~Session() = default;

    const std::string &Session::working_directory() const
    {
        return working_directory_;
    }

    std::optional<std::string> Session::execute(const std::string &command)
    {
        // Use a unique marker to separate command output from pwd
        const std::string pwd_marker = "__SHELLD_PWD_MARKER__";

        // Build command with cd and env vars
        std::string full_command = "cd " + working_directory_ + " && ";

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            for (const auto &[key, value] : env_vars_)
            {
                full_command += key + "=\"" + value + "\" ";
            }
        }

        // Execute the user command, then print marker and pwd to capture new working directory
        full_command += command + " 2>&1; echo '" + pwd_marker + "'; pwd";

        // DEBUG: print command being executed
        std::fprintf(stderr, "[DEBUG] Session '%s' executing: %s\n", name_.c_str(),
                     full_command.c_str());

        // Execute via popen (simplified - in production, use fork/exec or PTY)
        std::array<char, 4096> buffer;
        std::string result;

        auto pipe_deleter = [](FILE *fp)
        {
            if (fp)
                pclose(fp);
        };
        std::unique_ptr<FILE, decltype(pipe_deleter)> pipe(popen(full_command.c_str(), "r"),
                                                           pipe_deleter);

        if (!pipe)
        {
            return std::nullopt;
        }

        while (fgets(buffer.data(), buffer.size(), pipe.get()) != nullptr)
        {
            result += buffer.data();
        }

        // Extract pwd from output and update working_directory_
        size_t marker_pos = result.rfind(pwd_marker);
        if (marker_pos != std::string::npos)
        {
            // Find the pwd line after the marker
            size_t pwd_start = marker_pos + pwd_marker.length();
            // Skip the newline after marker
            if (pwd_start < result.length() && result[pwd_start] == '\n')
            {
                pwd_start++;
            }

            // Find end of pwd line
            size_t pwd_end = result.find('\n', pwd_start);
            if (pwd_end == std::string::npos)
            {
                pwd_end = result.length();
            }

            std::string new_pwd = result.substr(pwd_start, pwd_end - pwd_start);
            if (!new_pwd.empty() && access(new_pwd.c_str(), F_OK) == 0)
            {
                working_directory_ = new_pwd;
                std::fprintf(stderr, "[DEBUG] Session '%s' updated working_directory to: %s\n",
                             name_.c_str(), working_directory_.c_str());
            }

            // Remove marker and pwd from result (return only command output)
            result = result.substr(0, marker_pos);
            //// Remove trailing newline if present
            // if (!result.empty() && result.back() == '\n') {
            //     result.pop_back();
            // }
        }

        return result;
    }

    bool Session::set_working_directory(const std::string &path)
    {
        // Vérifier que le chemin existe
        if (access(path.c_str(), F_OK) != 0)
        {
            return false;
        }
        working_directory_ = path;
        return true;
    }

    void Session::set_env(const std::string &key, const std::string &value)
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        env_vars_[key] = value;
    }

    std::optional<std::string> Session::get_env(const std::string &key) const
    {
        std::lock_guard<std::mutex> lock(state_mutex_);

        auto it = env_vars_.find(key);
        if (it != env_vars_.end())
        {
            return it->second;
        }
        return std::nullopt;
    }

} // namespace shelld
