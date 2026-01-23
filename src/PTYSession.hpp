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
#include <unordered_map>
#include <vector>

namespace shelld {

/// Validates a session name (alphanumeric, underscore, hyphen, 1-64 chars)
bool validate_session_name(const std::string& name);

/// Escapes a string for use in single-quoted bash strings
std::string escape_shell_single_quotes(const std::string& input);

/// Escapes a string for use in double-quoted bash strings
std::string escape_shell_double_quotes(const std::string& input);

/// Strips ANSI escape codes from a string
std::string strip_ansi_codes(const std::string& input);

/// Returns current timestamp in format "YYYY-MM-DD HH:MM:SS.mmm"
std::string get_timestamp();

/// Job state enumeration for async command execution
enum class JobState {
    RUNNING,
    COMPLETED,
    FAILED,
    TIMEOUT,
    CANCELLED
};

/// Job structure for tracking async command execution
struct Job {
    uint64_t id;
    std::string command;
    JobState state;
    std::chrono::steady_clock::time_point start_time;
    std::chrono::steady_clock::time_point end_time;
    std::string start_marker;
    std::string end_marker;
    std::string accumulated_output;  // Output accumulated since start_marker
    bool output_ready;
    std::chrono::milliseconds timeout;
};

/// Job information structure for client queries
struct JobInfo {
    uint64_t id;
    std::string command;
    JobState state;
    uint64_t elapsed_ms;
    bool has_output;
};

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

    // Async job execution API

    /// Starts an async job and returns its ID
    /// @param command Command to execute
    /// @param timeout Maximum execution time (default: 10 minutes)
    /// @return Job ID for tracking
    uint64_t start_job(const std::string& command,
                       std::chrono::milliseconds timeout = std::chrono::minutes(10));

    /// Gets the current state of a job
    /// @param job_id Job ID to query
    /// @return Job state or nullopt if job not found
    std::optional<JobState> get_job_state(uint64_t job_id);

    /// Gets detailed information about a job
    /// @param job_id Job ID to query
    /// @return Job info or nullopt if job not found
    std::optional<JobInfo> get_job_info(uint64_t job_id);

    /// Gets the output of a job
    /// @param job_id Job ID to query
    /// @param partial If true, returns partial output for running jobs
    /// @return Output string or nullopt if job not found or not ready
    std::optional<std::string> get_job_output(uint64_t job_id, bool partial = false);

    /// Cancels a running job by sending SIGINT
    /// @param job_id Job ID to cancel
    /// @return true if job was cancelled, false if not found or already finished
    bool cancel_job(uint64_t job_id);

    /// Lists all job IDs in this session
    /// @return Vector of job IDs
    std::vector<uint64_t> list_jobs();

    /// Removes a finished job from the tracking map
    /// @param job_id Job ID to cleanup
    /// @return true if job was removed, false if not found
    bool cleanup_job(uint64_t job_id);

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

    /// Job monitor thread function - checks job completion status
    void job_monitor_thread_func();

    /// Checks if a specific job has completed
    void check_job_completion(Job& job);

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

    // Async job tracking
    std::mutex jobs_mutex_;
    std::unordered_map<uint64_t, Job> jobs_;
    std::atomic<uint64_t> job_counter_{0};
    std::unique_ptr<std::thread> job_monitor_thread_;
};

} // namespace shelld
