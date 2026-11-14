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

#include "VirtualTerminal.hpp"

namespace shelld
{

    /// Validates a session name (alphanumeric, underscore, hyphen, 1-64 chars)
    bool validate_session_name(const std::string &name);

    /// Escapes a string for use in single-quoted bash strings
    std::string escape_shell_single_quotes(const std::string &input);

    /// Escapes a string for use in double-quoted bash strings
    std::string escape_shell_double_quotes(const std::string &input);

    /// Returns current timestamp in format "YYYY-MM-DD HH:MM:SS.mmm"
    std::string get_timestamp();

    /// Job state enumeration for async command execution
    enum class JobState
    {
        RUNNING,
        COMPLETED,
        FAILED,
        TIMEOUT,
        CANCELLED
    };

    /// Job structure for tracking async command execution
    struct Job
    {
        uint64_t id;
        std::string command;
        JobState state;
        std::chrono::steady_clock::time_point start_time;
        std::chrono::steady_clock::time_point end_time;
        uint64_t marker_id;             // Identifies the job's output capture
        std::string accumulated_output; // Rendered output, set once the job is finished
        std::optional<int> exit_code;   // Reported through OSC 133;D
        bool output_ready;
        std::chrono::milliseconds timeout;
    };

    /// Job information structure for client queries
    struct JobInfo
    {
        uint64_t id;
        std::string command;
        JobState state;
        uint64_t elapsed_ms;
        bool has_output;
        std::optional<int> exit_code;
    };

    /// Snapshot of what the session's terminal currently displays
    struct ScreenSnapshot
    {
        std::string text;      // Visible rows, rendered as plain text
        bool alternate_screen; // True while a full-screen program (vim, top...) runs
        uint16_t cols;
        uint16_t rows;
        uint16_t cursor_x;
        uint16_t cursor_y;
    };

    /// PTY-based persistent shell session
    /// Uses pseudo-terminals for full interactive program support (vim, less, etc.)
    class PTYSession
    {
    public:
        explicit PTYSession(const std::string &name);
        ~PTYSession();

        // Non-copyable
        PTYSession(const PTYSession &) = delete;
        PTYSession &operator=(const PTYSession &) = delete;

        /// Returns the session name
        const std::string &name() const { return name_; }

        /// Returns the current working directory
        const std::string &working_directory() const;

        /// Executes a command in this session
        /// Returns std::optional with output, or std::nullopt on failure.
        /// On failure, @p error (if given) receives a human-readable reason.
        std::optional<std::string> execute(const std::string &command,
                                           std::string *error = nullptr);

        /// Sets the working directory
        bool set_working_directory(const std::string &path);

        /// Sets an environment variable
        /// Throws std::invalid_argument if key is invalid
        void set_env(const std::string &key, const std::string &value);

        /// Gets an environment variable
        std::optional<std::string> get_env(const std::string &key) const;

        /// Sends a signal to the bash process group (e.g., SIGINT for Ctrl+C)
        bool send_signal(int signum);

        /// Sets the terminal window size
        bool set_window_size(unsigned short rows, unsigned short cols);

        /// Returns true if the session is still active
        bool is_alive() const;

        /// Returns what the session's terminal currently displays (viewport only)
        ScreenSnapshot screen_snapshot();

        // Async job execution API

        /// Starts an async job and returns its ID
        /// @param command Command to execute
        /// @param timeout Maximum execution time (default: 10 minutes)
        /// @return Job ID for tracking
        uint64_t start_job(const std::string &command,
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
        /// Output of one command, rendered by its own virtual terminal.
        /// Created when the command is sent, filled between its start and end
        /// markers, and removed once its result has been collected.
        struct Capture
        {
            std::unique_ptr<VirtualTerminal> terminal; // Live while the command runs
            bool started{false};
            bool finished{false};
            std::string output; // Final rendered output
            std::optional<int> exit_code;
        };

        /// Marker parsed from a private OSC sequence (OSC 6973;S|E;<id>)
        struct Marker
        {
            bool is_start;
            uint64_t id;
        };

        /// Reader thread function - reads from PTY master asynchronously
        void reader_thread_func();

        /// Feeds PTY output to the session terminal and to the active capture.
        /// Caller must hold output_mutex_.
        void process_output(const uint8_t *data, size_t len);

        /// Applies a start/end marker seen in the stream. Caller holds output_mutex_.
        void apply_marker(const Marker &marker);

        /// Updates working_directory_ from the terminal's OSC 7 value.
        void update_pwd_from_terminal();

        /// Wraps a command with start/end markers and writes it to the PTY.
        bool send_wrapped_command(uint64_t marker_id, const std::string &command);

        /// Renders the current output of a capture (empty if not started yet).
        /// Caller must hold output_mutex_.
        std::string render_capture(const Capture &capture) const;

        // libghostty-vt callbacks (installed on the session terminal only)
        static void on_write_pty(GhosttyTerminal, void *userdata, const uint8_t *data, size_t len);
        static void on_pwd_changed(GhosttyTerminal, void *userdata);
        static void on_semantic_prompt(GhosttyTerminal, void *userdata,
                                       const GhosttyTerminalSemanticPrompt *event);
        static void on_unknown_sequence(GhosttyTerminal, void *userdata,
                                        const GhosttyTerminalUnknownSequence *sequence);

        /// Job monitor thread function - checks job completion status
        void job_monitor_thread_func();

        /// Checks if a specific job has completed
        void check_job_completion(Job &job);

        /// Sends a signal to bash's child processes only (not bash itself)
        void kill_bash_children(int signum);

        // PTY file descriptors
        int master_fd_{-1};
        pid_t bash_pid_{-1};
        std::string slave_name_;

        // Reader thread for asynchronous output capture
        std::unique_ptr<std::thread> reader_thread_;
        std::atomic<bool> running_{false};

        // Terminal emulation state, all guarded by output_mutex_
        std::mutex output_mutex_;
        std::condition_variable output_cv_;
        std::unique_ptr<VirtualTerminal> screen_;        // Whole session (SCREEN, replies, pwd)
        std::unordered_map<uint64_t, Capture> captures_; // Per-command output
        uint64_t active_capture_id_{0};                  // 0 = no command running
        std::optional<Marker> pending_marker_;           // Set by on_unknown_sequence
        std::optional<int> last_exit_code_;              // Set by on_semantic_prompt
        bool pwd_changed_{false};                        // Set by on_pwd_changed

        // Session state
        std::string name_;
        mutable std::string working_directory_;
        std::map<std::string, std::string> env_vars_;
        mutable std::mutex state_mutex_;

        // Counter for unique per-command markers (shared by EXEC and jobs)
        std::atomic<uint64_t> marker_counter_{0};

        // Async job tracking
        std::mutex jobs_mutex_;
        std::unordered_map<uint64_t, Job> jobs_;
        std::atomic<uint64_t> job_counter_{0};
        std::unique_ptr<std::thread> job_monitor_thread_;
    };

} // namespace shelld
