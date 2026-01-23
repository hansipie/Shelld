#include "PTYSession.hpp"

#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <ctime>
#include <stdexcept>
#include <regex>
#include <iomanip>
#include <sstream>

#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <signal.h>
#include <termios.h>

namespace shelld
{

    // Static member initialization
    std::atomic<uint64_t> PTYSession::command_counter_{0};

    bool validate_session_name(const std::string &name)
    {
        if (name.empty() || name.size() > 64)
        {
            return false;
        }
        static const std::regex name_pattern("^[A-Za-z0-9_-]+$");
        return std::regex_match(name, name_pattern);
    }

    std::string escape_shell_single_quotes(const std::string &input)
    {
        std::string result;
        result.reserve(input.size() * 2);

        for (char c : input)
        {
            if (c == '\'')
            {
                // Close quote, add escaped quote, reopen quote
                result += "'\\''";
            }
            else
            {
                result += c;
            }
        }
        return result;
    }

    std::string escape_shell_double_quotes(const std::string &input)
    {
        std::string result;
        result.reserve(input.size() * 2);

        for (char c : input)
        {
            switch (c)
            {
            case '"':
                result += "\\\"";
                break;
            case '$':
                result += "\\$";
                break;
            case '`':
                result += "\\`";
                break;
            case '\\':
                result += "\\\\";
                break;
            case '!':
                result += "\\!";
                break;
            case '\n':
                result += "\\n";
                break;
            default:
                result += c;
                break;
            }
        }
        return result;
    }

    std::string strip_ansi_codes(const std::string &input)
    {
        // Comprehensive regex for ANSI escape sequences:
        // - CSI sequences: \x1B\[[0-9;?]*[a-zA-Z]
        // - OSC sequences: \x1B\].*?\x07
        // - Simple escapes: \x1B[()][AB012]
        // - Save/restore cursor: \x1B[78]
        // - Keypad modes: \x1B[=>]
        static const std::regex ansi_pattern(
            "\x1B\\[[0-9;?]*[a-zA-Z]|" // CSI (Control Sequence Introducer)
            "\x1B\\][^\x07]*\x07|"     // OSC (Operating System Command)
            "\x1B\\][^\x1B]*\x1B\\\\|" // OSC with ST (String Terminator)
            "\x1B[()][AB012]|"         // Character set selection
            "\x1B[78]|"                // Save/restore cursor
            "\x1B[=>]"                 // Keypad modes
        );
        return std::regex_replace(input, ansi_pattern, "");
    }

    std::string get_timestamp()
    {
        auto now = std::chrono::system_clock::now();
        auto now_time_t = std::chrono::system_clock::to_time_t(now);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      now.time_since_epoch()) %
                  1000;

        std::tm tm_buf;
        localtime_r(&now_time_t, &tm_buf);

        std::ostringstream oss;
        oss << std::put_time(&tm_buf, "%Y-%m-%d %H:%M:%S")
            << '.' << std::setfill('0') << std::setw(3) << ms.count();
        return oss.str();
    }

    PTYSession::PTYSession(const std::string &name)
        : name_(name)
    {

        // Initialize working directory from HOME or /tmp
        const char *home = std::getenv("HOME");
        if (home != nullptr && access(home, F_OK) == 0)
        {
            working_directory_ = home;
        }
        else
        {
            working_directory_ = "/tmp";
        }

        // Create PTY master
        master_fd_ = posix_openpt(O_RDWR | O_NOCTTY);
        if (master_fd_ < 0)
        {
            throw std::runtime_error("Failed to create PTY: posix_openpt failed: " +
                                     std::string(strerror(errno)));
        }

        if (grantpt(master_fd_) < 0)
        {
            close(master_fd_);
            throw std::runtime_error("Failed to create PTY: grantpt failed: " +
                                     std::string(strerror(errno)));
        }

        if (unlockpt(master_fd_) < 0)
        {
            close(master_fd_);
            throw std::runtime_error("Failed to create PTY: unlockpt failed: " +
                                     std::string(strerror(errno)));
        }

        char *slave_name_ptr = ptsname(master_fd_);
        if (slave_name_ptr == nullptr)
        {
            close(master_fd_);
            throw std::runtime_error("Failed to create PTY: ptsname failed: " +
                                     std::string(strerror(errno)));
        }
        slave_name_ = slave_name_ptr;

        // Fork bash process
        bash_pid_ = fork();
        if (bash_pid_ < 0)
        {
            close(master_fd_);
            throw std::runtime_error("Failed to fork bash: " +
                                     std::string(strerror(errno)));
        }

        if (bash_pid_ == 0)
        {
            // Child process

            // Create new session, become session leader
            if (setsid() < 0)
            {
                _exit(1);
            }

            // Open the slave PTY
            int slave_fd = open(slave_name_.c_str(), O_RDWR);
            if (slave_fd < 0)
            {
                _exit(1);
            }

            // Make slave the controlling terminal
            if (ioctl(slave_fd, TIOCSCTTY, 0) < 0)
            {
                close(slave_fd);
                _exit(1);
            }

            // Redirect stdin/stdout/stderr to slave
            dup2(slave_fd, STDIN_FILENO);
            dup2(slave_fd, STDOUT_FILENO);
            dup2(slave_fd, STDERR_FILENO);

            if (slave_fd > STDERR_FILENO)
            {
                close(slave_fd);
            }

            // Close master fd in child
            close(master_fd_);

            // Apply initial environment variables
            for (const auto &[key, value] : env_vars_)
            {
                setenv(key.c_str(), value.c_str(), 1);
            }

            // Set minimal PS1 to avoid prompt interference
            setenv("PS1", "", 1);

            // Change to initial working directory
            if (chdir(working_directory_.c_str()) != 0)
            {
                // Fall back to /tmp if chdir fails
                chdir("/tmp");
            }

            // Execute bash with no rc files for clean environment
            execl("/bin/bash", "bash", "--norc", "--noprofile", nullptr);

            // If execl fails
            _exit(1);
        }

        // Parent process - disable echo on PTY
        struct termios term;
        if (tcgetattr(master_fd_, &term) == 0)
        {
            term.c_lflag &= ~ECHO; // Disable echo
            tcsetattr(master_fd_, TCSANOW, &term);
        }

        // Start reader thread
        running_ = true;
        reader_thread_ = std::make_unique<std::thread>(&PTYSession::reader_thread_func, this);

        // Start job monitor thread
        job_monitor_thread_ = std::make_unique<std::thread>(&PTYSession::job_monitor_thread_func, this);

        // Give bash a moment to start
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' created with PID %d\n",
                     name_.c_str(), bash_pid_);
    }

    PTYSession::~PTYSession()
    {
        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' destroying\n", name_.c_str());

        // Signal reader thread to stop
        running_ = false;

        // Join reader thread
        if (reader_thread_ && reader_thread_->joinable())
        {
            reader_thread_->join();
        }

        // Join job monitor thread
        if (job_monitor_thread_ && job_monitor_thread_->joinable())
        {
            job_monitor_thread_->join();
        }

        // Terminate bash process
        if (bash_pid_ > 0)
        {
            // First try SIGTERM
            kill(bash_pid_, SIGTERM);

            // Wait up to 1 second for graceful termination
            int status;
            for (int i = 0; i < 10; ++i)
            {
                pid_t result = waitpid(bash_pid_, &status, WNOHANG);
                if (result > 0)
                {
                    // Process terminated
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }

            // If still running, force kill
            if (kill(bash_pid_, 0) == 0)
            {
                std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                std::fprintf(stderr, "'%s' force killing bash\n", name_.c_str());
                kill(bash_pid_, SIGKILL);
                waitpid(bash_pid_, &status, 0);
            }
        }

        // Close master fd
        if (master_fd_ >= 0)
        {
            close(master_fd_);
            master_fd_ = -1;
        }

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' destroyed\n", name_.c_str());
    }

    void PTYSession::reader_thread_func()
    {
        char buffer[4096];

        while (running_)
        {
            fd_set read_fds;
            FD_ZERO(&read_fds);
            FD_SET(master_fd_, &read_fds);

            // 100ms timeout for responsive shutdown
            struct timeval timeout;
            timeout.tv_sec = 0;
            timeout.tv_usec = 100000;

            int select_result = select(master_fd_ + 1, &read_fds, nullptr, nullptr, &timeout);

            if (select_result < 0)
            {
                if (errno == EINTR)
                {
                    continue; // Interrupted by signal, retry
                }
                std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                std::fprintf(stderr, "'%s' select error: %s\n",
                             name_.c_str(), strerror(errno));
                running_ = false;
                break;
            }

            if (select_result > 0 && FD_ISSET(master_fd_, &read_fds))
            {
                ssize_t n = read(master_fd_, buffer, sizeof(buffer));

                if (n > 0)
                {
                    std::string chunk(buffer, static_cast<size_t>(n));

                    // Strip ANSI codes
                    chunk = strip_ansi_codes(chunk);

                    std::lock_guard<std::mutex> lock(output_mutex_);
                    output_buffer_.push_back(chunk);

                    // Ring buffer - limit to 1000 entries
                    while (output_buffer_.size() > 1000)
                    {
                        output_buffer_.pop_front();
                    }

                    output_cv_.notify_all();
                }
                else if (n == 0)
                {
                    // PTY closed (bash exited)
                    std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                    std::fprintf(stderr, "'%s' PTY closed\n", name_.c_str());
                    running_ = false;
                }
                else if (errno != EAGAIN && errno != EINTR)
                {
                    std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                    std::fprintf(stderr, "'%s' read error: %s\n",
                                 name_.c_str(), strerror(errno));
                    running_ = false;
                }
            }
        }
    }

    std::optional<std::string> PTYSession::execute(const std::string &command)
    {
        if (!is_alive())
        {
            return std::nullopt;
        }

        // Generate unique markers
        uint64_t id = command_counter_.fetch_add(1);
        std::string start_marker = "__SHELLD_START_" + std::to_string(id) + "__";
        std::string end_marker = "__SHELLD_END_" + std::to_string(id) + "__";

        // Compose command with markers and pwd capture
        // Format: echo 'START_MARKER' && COMMAND; echo 'END_MARKER'; echo '__PWD__:'$(pwd)
        std::string full_cmd =
            "echo '" + start_marker + "'\n" +
            command + "\n" +
            "echo '" + end_marker + "'\n" +
            "echo '__PWD__:'$(pwd)\n";

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' executing: %s\n",
                     name_.c_str(), command.c_str());

        // Clear any pending output
        {
            std::lock_guard<std::mutex> lock(output_mutex_);
            output_buffer_.clear();
        }

        // Write command to PTY
        ssize_t written = write(master_fd_, full_cmd.c_str(), full_cmd.size());
        if (written < 0)
        {
            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' write failed: %s\n",
                         name_.c_str(), strerror(errno));
            return std::nullopt;
        }

        // Wait for completion
        return wait_for_completion(start_marker, end_marker, std::chrono::seconds(30));
    }

    std::optional<std::string> PTYSession::wait_for_completion(
        const std::string &start_marker,
        const std::string &end_marker,
        std::chrono::milliseconds timeout)
    {

        std::string accumulated;
        auto deadline = std::chrono::steady_clock::now() + timeout;

        while (std::chrono::steady_clock::now() < deadline)
        {
            {
                std::unique_lock<std::mutex> lock(output_mutex_);

                // Wait for output or timeout
                output_cv_.wait_for(lock, std::chrono::milliseconds(100));

                // Collect all available output
                while (!output_buffer_.empty())
                {
                    accumulated += output_buffer_.front();
                    output_buffer_.pop_front();
                }
            }

            // Check for end marker
            size_t end_pos = accumulated.find(end_marker);
            if (end_pos != std::string::npos)
            {
                // Found end marker, extract output
                size_t start_pos = accumulated.find(start_marker);
                if (start_pos != std::string::npos)
                {
                    // Skip start marker and newline
                    size_t content_start = start_pos + start_marker.length();
                    if (content_start < accumulated.length() && accumulated[content_start] == '\n')
                    {
                        content_start++;
                    }

                    // Extract content between markers
                    std::string output = accumulated.substr(content_start, end_pos - content_start);

                    // Remove echo of the command itself (first line after marker)
                    size_t first_newline = output.find('\n');
                    if (first_newline != std::string::npos)
                    {
                        output = output.substr(first_newline + 1);
                    }

                    // Remove trailing newline before end marker
                    if (!output.empty() && output.back() == '\n')
                    {
                        output.pop_back();
                    }

                    // Parse and update working directory
                    parse_pwd_update(accumulated);

                    return output;
                }
            }

            // Check if bash died
            if (!is_alive())
            {
                std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                std::fprintf(stderr, "'%s' bash died during execution\n",
                             name_.c_str());
                return std::nullopt;
            }
        }

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' command timeout\n", name_.c_str());
        return std::nullopt; // Timeout
    }

    void PTYSession::parse_pwd_update(const std::string &output)
    {
        const std::string pwd_prefix = "__PWD__:";
        size_t pwd_pos = output.rfind(pwd_prefix);

        if (pwd_pos != std::string::npos)
        {
            size_t pwd_start = pwd_pos + pwd_prefix.length();
            size_t pwd_end = output.find('\n', pwd_start);
            if (pwd_end == std::string::npos)
            {
                pwd_end = output.length();
            }

            std::string new_pwd = output.substr(pwd_start, pwd_end - pwd_start);

            // Validate path exists before updating
            if (!new_pwd.empty() && access(new_pwd.c_str(), F_OK) == 0)
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                working_directory_ = new_pwd;
                std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                std::fprintf(stderr, "'%s' updated pwd to: %s\n",
                             name_.c_str(), working_directory_.c_str());
            }
        }
    }

    const std::string &PTYSession::working_directory() const
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return working_directory_;
    }

    bool PTYSession::set_working_directory(const std::string &path)
    {
        // Validate: no null bytes
        if (path.find('\0') != std::string::npos)
        {
            return false;
        }

        // Escape path for shell
        std::string safe_path = escape_shell_single_quotes(path);
        std::string cd_cmd = "cd '" + safe_path + "'\n";

        ssize_t written = write(master_fd_, cd_cmd.c_str(), cd_cmd.size());
        if (written < 0)
        {
            return false;
        }

        // Update cached working directory
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            working_directory_ = path;
        }

        return true;
    }

    void PTYSession::set_env(const std::string &key, const std::string &value)
    {
        // Validate key: only alphanumeric and underscore, must start with letter or underscore
        static const std::regex key_pattern("^[A-Za-z_][A-Za-z0-9_]*$");
        if (!std::regex_match(key, key_pattern))
        {
            throw std::invalid_argument("Invalid environment variable name: " + key);
        }

        // Store in our map
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            env_vars_[key] = value;
        }

        // Send export command to bash with escaped value
        std::string safe_value = escape_shell_single_quotes(value);
        std::string export_cmd = "export " + key + "='" + safe_value + "'\n";

        write(master_fd_, export_cmd.c_str(), export_cmd.size());
    }

    std::optional<std::string> PTYSession::get_env(const std::string &key) const
    {
        std::lock_guard<std::mutex> lock(state_mutex_);

        auto it = env_vars_.find(key);
        if (it != env_vars_.end())
        {
            return it->second;
        }
        return std::nullopt;
    }

    bool PTYSession::send_signal(int signum)
    {
        if (bash_pid_ <= 0)
        {
            return false;
        }

        // Send to process group (negative PID) to signal all child processes
        return kill(-bash_pid_, signum) == 0;
    }

    bool PTYSession::set_window_size(unsigned short rows, unsigned short cols)
    {
        if (master_fd_ < 0)
        {
            return false;
        }

        struct winsize ws;
        ws.ws_row = rows;
        ws.ws_col = cols;
        ws.ws_xpixel = 0;
        ws.ws_ypixel = 0;

        return ioctl(master_fd_, TIOCSWINSZ, &ws) == 0;
    }

    bool PTYSession::is_alive() const
    {
        if (bash_pid_ <= 0)
        {
            return false;
        }

        // Use kill with signal 0 to check if process exists (non-destructive)
        // This doesn't actually send a signal, just checks if we can signal the process
        return kill(bash_pid_, 0) == 0;
    }

    // Async job execution API implementation

    uint64_t PTYSession::start_job(const std::string &command, std::chrono::milliseconds timeout)
    {
        if (!is_alive())
        {
            throw std::runtime_error("Session not alive");
        }

        // Generate unique job ID and markers
        uint64_t job_id = ++job_counter_;
        std::string start_marker = "__SHELLD_START_" + std::to_string(job_id) + "__";
        std::string end_marker = "__SHELLD_END_" + std::to_string(job_id) + "__";

        // Create job object
        Job job;
        job.id = job_id;
        job.command = command;
        job.state = JobState::RUNNING;
        job.start_time = std::chrono::steady_clock::now();
        job.start_marker = start_marker;
        job.end_marker = end_marker;
        job.output_ready = false;
        job.timeout = timeout;

        // Register job in tracking map
        {
            std::lock_guard<std::mutex> lock(jobs_mutex_);
            jobs_[job_id] = job;
        }

        // Compose and send command to PTY (same format as execute())
        std::string full_cmd =
            "echo '" + start_marker + "'\n" +
            command + "\n" +
            "echo '" + end_marker + "'\n" +
            "echo '__PWD__:'$(pwd)\n";

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' starting job %lu: %s\n",
                     name_.c_str(), job_id, command.c_str());

        // Write command to PTY
        ssize_t written = write(master_fd_, full_cmd.c_str(), full_cmd.size());
        if (written < 0)
        {
            std::lock_guard<std::mutex> lock(jobs_mutex_);
            jobs_.erase(job_id);
            throw std::runtime_error("Failed to write command to PTY: " + std::string(strerror(errno)));
        }

        return job_id;
    }

    std::optional<JobState> PTYSession::get_job_state(uint64_t job_id)
    {
        std::lock_guard<std::mutex> lock(jobs_mutex_);
        auto it = jobs_.find(job_id);
        if (it != jobs_.end())
        {
            return it->second.state;
        }
        return std::nullopt;
    }

    std::optional<JobInfo> PTYSession::get_job_info(uint64_t job_id)
    {
        std::lock_guard<std::mutex> lock(jobs_mutex_);
        auto it = jobs_.find(job_id);
        if (it == jobs_.end())
        {
            return std::nullopt;
        }

        const Job &job = it->second;
        JobInfo info;
        info.id = job.id;
        info.command = job.command;
        info.state = job.state;

        // Calculate elapsed time
        auto end_time = (job.state == JobState::RUNNING) ? std::chrono::steady_clock::now() : job.end_time;
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            end_time - job.start_time);
        info.elapsed_ms = static_cast<uint64_t>(elapsed.count());
        info.has_output = !job.accumulated_output.empty();

        return info;
    }

    std::optional<std::string> PTYSession::get_job_output(uint64_t job_id, bool partial)
    {
        std::lock_guard<std::mutex> lock(jobs_mutex_);
        auto it = jobs_.find(job_id);
        if (it == jobs_.end())
        {
            return std::nullopt;
        }

        const Job &job = it->second;

        // If not requesting partial output, only return for finished jobs
        if (!partial && job.state == JobState::RUNNING)
        {
            return std::nullopt;
        }

        return job.accumulated_output;
    }

    bool PTYSession::cancel_job(uint64_t job_id)
    {
        std::lock_guard<std::mutex> lock(jobs_mutex_);
        auto it = jobs_.find(job_id);
        if (it == jobs_.end())
        {
            return false;
        }

        if (it->second.state == JobState::RUNNING)
        {
            // Send SIGINT to bash process group
            send_signal(SIGINT);

            it->second.state = JobState::CANCELLED;
            it->second.end_time = std::chrono::steady_clock::now();
            it->second.output_ready = true;

            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' cancelled job %lu\n",
                         name_.c_str(), job_id);
            return true;
        }

        return false;
    }

    std::vector<uint64_t> PTYSession::list_jobs()
    {
        std::lock_guard<std::mutex> lock(jobs_mutex_);

        std::vector<uint64_t> job_ids;
        job_ids.reserve(jobs_.size());

        for (const auto &[id, job] : jobs_)
        {
            job_ids.push_back(id);
        }

        return job_ids;
    }

    bool PTYSession::cleanup_job(uint64_t job_id)
    {
        std::lock_guard<std::mutex> lock(jobs_mutex_);
        return jobs_.erase(job_id) > 0;
    }

    void PTYSession::job_monitor_thread_func()
    {
        while (running_)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));

            std::lock_guard<std::mutex> jobs_lock(jobs_mutex_);

            // Check each running job for completion
            for (auto &[job_id, job] : jobs_)
            {
                if (job.state == JobState::RUNNING)
                {
                    check_job_completion(job);
                }
            }

            // Auto-cleanup jobs completed more than 1 hour ago
            auto now = std::chrono::steady_clock::now();
            for (auto it = jobs_.begin(); it != jobs_.end();)
            {
                if (it->second.state != JobState::RUNNING &&
                    std::chrono::duration_cast<std::chrono::hours>(now - it->second.end_time).count() >= 1)
                {
                    std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                    std::fprintf(stderr, "'%s' auto-cleanup job %lu\n",
                                 name_.c_str(), it->first);
                    it = jobs_.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }
    }

    void PTYSession::check_job_completion(Job &job)
    {
        // Note: jobs_mutex_ is already locked by caller

        // Build accumulated output from output buffer
        std::string accumulated;
        {
            std::lock_guard<std::mutex> output_lock(output_mutex_);
            for (const auto &chunk : output_buffer_)
            {
                accumulated += chunk;
            }
        }

        // Look for start marker
        size_t start_pos = accumulated.find(job.start_marker);
        if (start_pos == std::string::npos)
        {
            // Start marker not yet found, keep waiting
            return;
        }

        // Extract everything from start marker onwards
        size_t content_start = start_pos + job.start_marker.length();
        if (content_start < accumulated.length() && accumulated[content_start] == '\n')
        {
            content_start++;
        }

        // Store partial output (for JOB_OUTPUT partial queries)
        job.accumulated_output = accumulated.substr(content_start);

        // Look for end marker
        size_t end_pos = job.accumulated_output.find(job.end_marker);
        if (end_pos != std::string::npos)
        {
            // Command completed!
            job.accumulated_output = job.accumulated_output.substr(0, end_pos);

            // Clean output: remove echo of command (first line) and trailing newlines
            size_t first_newline = job.accumulated_output.find('\n');
            if (first_newline != std::string::npos)
            {
                job.accumulated_output = job.accumulated_output.substr(first_newline + 1);
            }
            if (!job.accumulated_output.empty() && job.accumulated_output.back() == '\n')
            {
                job.accumulated_output.pop_back();
            }

            job.state = JobState::COMPLETED;
            job.end_time = std::chrono::steady_clock::now();
            job.output_ready = true;

            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' job %lu completed\n",
                         name_.c_str(), job.id);

            // Parse PWD update from full accumulated output
            parse_pwd_update(accumulated);
            return;
        }

        // Check for timeout
        auto elapsed = std::chrono::steady_clock::now() - job.start_time;
        if (elapsed >= job.timeout)
        {
            job.state = JobState::TIMEOUT;
            job.end_time = std::chrono::steady_clock::now();
            job.output_ready = true;

            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' job %lu timed out\n",
                         name_.c_str(), job.id);
        }
    }

} // namespace shelld
