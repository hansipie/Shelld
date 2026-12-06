#pragma once

#include <string>
#include <optional>
#include <mutex>
#include <map>
#include <thread>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <chrono>
#include <unordered_map>
#include <vector>
#include <deque>

#include "VirtualTerminal.hpp"

namespace shelld
{

    /// Validates a session name (alphanumeric, underscore, hyphen, 1-64 chars)
    bool validate_session_name(const std::string &name);

    /// Escapes a string for use in single-quoted bash strings
    std::string escape_shell_single_quotes(const std::string &input);

    /// Returns current timestamp in format "YYYY-MM-DD HH:MM:SS.mmm"
    std::string get_timestamp();

    /// Job state enumeration for async command execution
    enum class JobState
    {
        QUEUED, // Waiting for the shell. Only reported (see PTYSession::reported_state):
                // Job::state stays RUNNING until the job is finished
        RUNNING,
        COMPLETED,
        FAILED,
        TIMEOUT,
        CANCELLED
    };

    /// Session state, as shown to clients
    enum class SessionState
    {
        ALIVE,  // Accepts commands
        DESYNC, // The shell no longer answers our markers: accepts no more commands
        DEAD    // The shell exited: jobs and screen are kept until DESTROY
    };

    /// Protocol name of a session state
    const char *session_state_name(SessionState state);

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

    /// Result of a command run through EXEC
    struct CommandResult
    {
        std::string output;           // Rendered output
        std::optional<int> exit_code; // Reported through OSC 133;D (unset if unknown)
    };

    /// Output of a job, with the state it was read in
    struct JobOutput
    {
        std::string output; // Final output, or what is displayed so far if unfinished
        JobState state;
        std::optional<int> exit_code; // Set once the job has finished, if known
    };

    /// What a session is doing and what it has accumulated
    struct SessionInfo
    {
        SessionState state;
        pid_t pid; // Shell process, 0 once it exited
        std::string cwd;
        std::chrono::milliseconds age;     // Since CREATE
        std::chrono::milliseconds idle;    // Since the last EXEC or job ended (0 if one is active)
        std::optional<int> last_exit_code; // Of the last EXEC or job, if it reported one
        std::string running;               // "none", "exec", "job:<id>" or "internal"
        size_t queue_depth;                // Commands waiting for the shell
        std::optional<size_t> processes;   // Besides the shell, nullopt if unknown
        std::map<JobState, size_t> jobs;   // Tracked jobs per state (absent = 0)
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

        /// Kills every process of the session: SIGHUP, then SIGKILL for those left
        /// after a grace period. A session owns what was started in it, `nohup` and
        /// `disown` included; only a process that called setsid() escapes. Pending
        /// EXECs fail, and no command is accepted any more. Blocks until it is
        /// done (a few seconds at most); later calls return at once.
        /// @return number of processes that could not be killed (e.g. sudo), nullopt
        ///         if the processes of the session cannot be listed
        std::optional<size_t> terminate();

        /// Returns the session name
        const std::string &name() const { return name_; }

        /// Executes a command in this session
        /// Returns the output and exit code, or std::nullopt on failure.
        /// On failure, @p error (if given) receives a human-readable reason.
        std::optional<CommandResult> execute(const std::string &command,
                                             std::string *error = nullptr);

        /// Sets an environment variable
        /// Throws std::invalid_argument if key is invalid
        void set_env(const std::string &key, const std::string &value);

        /// Sends SIGINT to the command running in the shell, as Ctrl+C would.
        /// Returns false if no command is running (nothing is signalled, so
        /// background jobs are left alone).
        bool interrupt();

        /// Returns true until the shell process exits. It stays a zombie until the
        /// session is destroyed, so that its pid, which is also the id of the
        /// kernel session, cannot be reused by an unrelated process.
        bool is_alive() const;

        /// Returns the state of the session. If the shell just exited, waits until
        /// its last output is read and its jobs are finalized. DESYNC and DEAD are final: the shell
        /// is never respawned, since its cwd, environment and functions are lost.
        SessionState state();

        /// Returns a consistent view of the session. Waits like state().
        SessionInfo info();

        /// Returns what the session's terminal currently displays (viewport only)
        ScreenSnapshot screen_snapshot();

        // Async job execution API

        /// Starts an async job and returns its ID
        /// @param command Command to execute
        /// @param timeout Maximum execution time (default: 10 minutes), counted from
        ///        the moment the shell starts the command, not while it is queued.
        ///        An expired command is interrupted (SIGINT, then SIGTERM, SIGKILL).
        /// @return Job ID for tracking
        uint64_t start_job(const std::string &command,
                           std::chrono::milliseconds timeout = std::chrono::minutes(10));

        /// Gets detailed information about a job
        /// @param job_id Job ID to query
        /// @return Job info or nullopt if job not found
        std::optional<JobInfo> get_job_info(uint64_t job_id);

        /// Gets the output of a job
        /// @param job_id Job ID to query
        /// @param partial If true, returns partial output for running jobs
        /// @return Output, state and exit code, or nullopt if job not found or not ready
        std::optional<JobOutput> get_job_output(uint64_t job_id, bool partial = false);

        /// Cancels a job. A queued job is removed before it runs; the running one
        /// is interrupted (SIGINT, then SIGTERM, SIGKILL if it does not stop).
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
        /// Created when the command is queued, filled between its start and end
        /// markers, and removed once its result has been collected.
        struct Capture
        {
            std::unique_ptr<VirtualTerminal> terminal; // Live while the command runs
            std::optional<std::chrono::steady_clock::time_point> dispatched_at;
            bool started{false};
            bool finished{false};
            bool failed{false}; // Never ran to completion (write error, shell exited)
            std::string output; // Final rendered output
            std::optional<int> exit_code;
        };

        /// Who asked for a command
        struct CommandOrigin
        {
            enum class Kind
            {
                EXEC,
                JOB,
                INTERNAL // SETENV's export, resync probe: not reported as user activity
            };
            Kind kind{Kind::INTERNAL};
            uint64_t job_id{0}; // JOB only
        };

        /// A command waiting for the shell. Only one command is in the shell at a
        /// time, so queued commands can still be cancelled before they run.
        struct PendingCommand
        {
            uint64_t marker_id;
            std::string command;
            CommandOrigin origin;
            bool probe{false}; // Resync probe: no capture, see escalate_termination()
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

        /// Queues a command (its capture, if any, must already be registered) and
        /// dispatches it right away when the shell is idle. Caller holds no lock.
        /// @return why the session cannot run it (its capture, if any, then fails),
        ///         or an empty string
        std::string enqueue_command(uint64_t marker_id, const std::string &command,
                                    CommandOrigin origin);

        /// Records the end of the command in the shell, if a client asked for it.
        /// Caller holds output_mutex_, before busy_marker_ is cleared.
        void record_command_end(std::optional<int> exit_code);

        /// Sends the next queued command if the shell is idle. Caller holds no lock.
        void dispatch_next();

        /// Wraps a command with start/end markers and writes it to the PTY.
        bool send_wrapped_command(uint64_t marker_id, const std::string &command);

        /// Removes a command that has not been dispatched yet. Returns true if it
        /// was still queued. Caller holds output_mutex_.
        bool remove_pending(uint64_t marker_id);

        /// Interrupts the command running in the shell, escalating if it does not
        /// stop. Caller holds output_mutex_.
        void request_termination();

        /// Advances a pending termination (SIGINT -> SIGTERM -> SIGKILL -> release
        /// the shell). Caller holds output_mutex_.
        void escalate_termination();

        /// Signals the foreground program (Ctrl+C equivalent for SIGINT).
        void signal_foreground(int signum);

        /// Sends a signal to every process of the session, shell included
        void signal_session(int signum) const;

        /// Number of live processes of the session, shell included (nullopt: unknown)
        std::optional<size_t> count_processes() const;

        /// Stops dispatching for good: the shell no longer answers our markers.
        /// Queued commands fail, later ones are refused. Caller holds output_mutex_.
        void enter_desync(const std::string &reason);

        /// Fails every queued command. Caller holds output_mutex_.
        void fail_pending();

        /// Error returned to clients once the session is out of sync. Caller
        /// holds output_mutex_.
        std::string desync_error() const;

        /// Why the session accepts no command, or an empty string if it is ALIVE.
        /// Waits like state(). Caller holds no lock.
        std::string unavailable_error();

        /// Waits for on_shell_exit() if the shell process is gone.
        /// @p lock holds output_mutex_; caller must not hold jobs_mutex_.
        void wait_exit_handled(std::unique_lock<std::mutex> &lock);

        /// State and error as of now, without waiting. Caller holds output_mutex_.
        SessionState current_state() const;
        std::string current_error() const;

        /// Goes out of sync if the resync probe did not come back in time, or if
        /// the shell process was replaced by `exec`. Caller holds output_mutex_.
        void check_sync();

        /// Marks every unfinished command and job as failed once the shell is gone.
        void on_shell_exit();

        /// State of a job as shown to clients: QUEUED until it is sent to the shell.
        /// Caller holds jobs_mutex_ and output_mutex_.
        JobState reported_state(const Job &job) const;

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

        /// Scheduler thread: dispatches queued commands, tracks job completion,
        /// enforces timeouts and auto-cleans old jobs
        void scheduler_thread_func();

        /// Checks if a specific job has completed. Caller holds jobs_mutex_.
        void check_job_completion(Job &job);

        /// Sends a signal to bash's child processes only (not bash itself)
        void kill_bash_children(int signum);

        // PTY file descriptors
        int master_fd_{-1};
        pid_t bash_pid_{-1};
        std::string slave_name_;

        // Threads stop when stopping_ is set; shell_running_ drops when bash exits
        std::unique_ptr<std::thread> reader_thread_;
        std::atomic<bool> stopping_{false};
        std::atomic<bool> shell_running_{false};
        std::atomic<bool> terminating_{false}; // Set by terminate(): no more commands
        std::once_flag terminate_once_;
        std::optional<size_t> survivors_{0}; // Result of terminate(), written once

        // Terminal emulation state, all guarded by output_mutex_
        std::mutex output_mutex_;
        std::condition_variable output_cv_;
        std::unique_ptr<VirtualTerminal> screen_;        // Whole session (SCREEN, replies, pwd)
        std::unordered_map<uint64_t, Capture> captures_; // Per-command output
        uint64_t active_capture_id_{0};                  // 0 = no command running
        std::optional<Marker> pending_marker_;           // Set by on_unknown_sequence
        std::optional<int> last_exit_code_;              // Set by on_semantic_prompt
        bool pwd_changed_{false};                        // Set by on_pwd_changed

        // Command scheduling, guarded by output_mutex_
        std::condition_variable scheduler_cv_;
        std::deque<PendingCommand> pending_; // Not sent to the shell yet
        uint64_t busy_marker_{0};            // Sent, end marker not seen yet (0 = idle)
        int termination_stage_{0};           // 0 = none, 1 = SIGINT, 2 = SIGTERM, 3 = SIGKILL
        std::chrono::steady_clock::time_point next_escalation_;
        uint64_t probe_marker_{0}; // Resync probe in the shell (0 = none)
        std::chrono::steady_clock::time_point probe_deadline_;
        bool exit_handled_{false};    // on_shell_exit() has finalized every command and job
        std::string desync_reason_;   // Non-empty once the session is out of sync
        std::string shell_exe_;       // Resolved path of the shell binary (set once)
        bool shell_confirmed_{false}; // The shell process was seen running shell_exe_

        // Activity reported by info(), guarded by output_mutex_
        CommandOrigin busy_origin_; // Of the command in the shell (busy_marker_ != 0)
        std::optional<int> last_command_exit_;
        const std::chrono::steady_clock::time_point created_at_{std::chrono::steady_clock::now()};
        std::chrono::steady_clock::time_point last_activity_{created_at_};

        // Session state
        std::string name_;
        mutable std::string working_directory_;
        std::map<std::string, std::string> env_vars_;
        mutable std::mutex state_mutex_;

        // Counter for unique per-command markers (shared by EXEC and jobs)
        std::atomic<uint64_t> marker_counter_{0};

        // Async job tracking (lock order: jobs_mutex_ before output_mutex_)
        std::mutex jobs_mutex_;
        std::unordered_map<uint64_t, Job> jobs_;
        std::atomic<uint64_t> job_counter_{0};
        std::unique_ptr<std::thread> scheduler_thread_;
    };

} // namespace shelld
