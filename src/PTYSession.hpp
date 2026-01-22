#pragma once

#include <string>
#include <optional>
#include <mutex>
#include <map>
#include <deque>
#include <thread>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <chrono>

namespace shelld {

/// Validates a session name (alphanumeric, underscore, hyphen, 1-64 chars)
bool validate_session_name(const std::string& name);

/// Escapes a string for use in single-quoted bash strings
std::string escape_shell_single_quotes(const std::string& input);

/// Escapes a string for use in double-quoted bash strings
std::string escape_shell_double_quotes(const std::string& input);

/// Strips ANSI escape codes from a string
std::string strip_ansi_codes(const std::string& input);

/// PTY-based persistent shell session
/// Uses pseudo-terminals for full interactive program support (vim, less, etc.)
class PTYSession {
public:
    explicit PTYSession(const std::string& name);
    ~PTYSession();

    // Non-copyable
    PTYSession(const PTYSession&) = delete;
    PTYSession& operator=(const PTYSession&) = delete;

    /// Returns the session name
    const std::string& name() const { return name_; }

    /// Returns the current working directory
    const std::string& working_directory() const;

    /// Executes a command in this session
    /// Returns std::optional with output, or std::nullopt on failure
    std::optional<std::string> execute(const std::string& command);

    /// Sets the working directory
    bool set_working_directory(const std::string& path);

    /// Sets an environment variable
    /// Throws std::invalid_argument if key is invalid
    void set_env(const std::string& key, const std::string& value);

    /// Gets an environment variable
    std::optional<std::string> get_env(const std::string& key) const;

    /// Sends a signal to the bash process group (e.g., SIGINT for Ctrl+C)
    bool send_signal(int signum);

    /// Sets the terminal window size
    bool set_window_size(unsigned short rows, unsigned short cols);

    /// Returns true if the session is still active
    bool is_alive() const;

private:
    /// Reader thread function - reads from PTY master asynchronously
    void reader_thread_func();

    /// Waits for command completion by looking for markers in output
    std::optional<std::string> wait_for_completion(
        const std::string& start_marker,
        const std::string& end_marker,
        std::chrono::milliseconds timeout);

    /// Parses PWD update from command output
    void parse_pwd_update(const std::string& output);

    // PTY file descriptors
    int master_fd_{-1};
    pid_t bash_pid_{-1};
    std::string slave_name_;

    // Reader thread for asynchronous output capture
    std::unique_ptr<std::thread> reader_thread_;
    std::atomic<bool> running_{false};

    // Output management
    std::mutex output_mutex_;
    std::deque<std::string> output_buffer_;
    std::condition_variable output_cv_;

    // Session state
    std::string name_;
    mutable std::string working_directory_;
    std::map<std::string, std::string> env_vars_;
    mutable std::mutex state_mutex_;

    // Command counter for unique markers
    static std::atomic<uint64_t> command_counter_;
};

} // namespace shelld
