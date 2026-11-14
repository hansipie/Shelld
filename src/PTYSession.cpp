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
#include <fstream>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <signal.h>
#include <termios.h>

namespace shelld
{

    namespace
    {
        // Default terminal geometry, applied to both the PTY and the emulators
        constexpr uint16_t DEFAULT_COLS = 120;
        constexpr uint16_t DEFAULT_ROWS = 40;

        // Scrollback memory bounds (page-granular estimates, ~400KB per page)
        constexpr size_t SCREEN_SCROLLBACK_BYTES = 2 * 1024 * 1024;
        constexpr size_t CAPTURE_SCROLLBACK_BYTES = 16 * 1024 * 1024;

        // Private OSC number used for command boundary markers
        constexpr const char *MARKER_OSC_PREFIX = "6973;";

        // Unknown OSC payloads larger than this are truncated (markers are tiny)
        constexpr size_t UNKNOWN_OSC_MAX_BYTES = 256;

        // Shell helpers defined once at session start. Nothing is echoed
        // (bash runs with --noediting and the PTY has ECHO disabled).
        //  - __shelld_urlenc: percent-encodes a path for OSC 7
        //  - __shelld_end: reports exit code (OSC 133;D), cwd (OSC 7) and the
        //    end marker, then restores $? for the next command
        const char *SHELL_INIT_SCRIPT =
            "__shelld_urlenc() { local LC_ALL=C s=\"$1\" o='' c i; "
            "for ((i=0; i<${#s}; i++)); do c=\"${s:i:1}\"; "
            "case \"$c\" in [a-zA-Z0-9/._~-]) o+=\"$c\";; "
            // Keep the last two hex digits: bytes >= 0x80 may be sign-extended
            "*) printf -v c '%02X' \"'$c\"; o+=\"%${c: -2}\";; esac; done; "
            "printf '%s' \"$o\"; }\n"
            "__shelld_end() { local rc=$?; "
            "printf '\\033]133;D;%d\\007\\033]7;file://%s%s\\007\\033]6973;E;%s\\007' "
            "\"$rc\" \"${HOSTNAME:-localhost}\" \"$(__shelld_urlenc \"$PWD\")\" \"$1\"; "
            "return $rc; }\n";
    } // namespace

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

    std::string get_timestamp()
    {
        auto now = std::chrono::system_clock::now();
        auto now_time_t = std::chrono::system_clock::to_time_t(now);
        auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;

        std::tm tm_buf;
        localtime_r(&now_time_t, &tm_buf);

        std::ostringstream oss;
        oss << std::put_time(&tm_buf, "%Y-%m-%d %H:%M:%S") << '.' << std::setfill('0')
            << std::setw(3) << ms.count();
        return oss.str();
    }

    PTYSession::PTYSession(const std::string &name) : name_(name)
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

        // Give the PTY a real size (default is 0x0, which confuses programs)
        struct winsize ws{};
        ws.ws_col = DEFAULT_COLS;
        ws.ws_row = DEFAULT_ROWS;
        ioctl(master_fd_, TIOCSWINSZ, &ws);

        // Session terminal: tracks the full screen state, answers terminal
        // queries and reports cwd / exit codes / command markers
        try
        {
            screen_ = std::make_unique<VirtualTerminal>(DEFAULT_COLS, DEFAULT_ROWS,
                                                        SCREEN_SCROLLBACK_BYTES);
        }
        catch (...)
        {
            close(master_fd_);
            throw;
        }
        size_t unknown_max = UNKNOWN_OSC_MAX_BYTES;
        screen_->set_option(GHOSTTY_TERMINAL_OPT_USERDATA, this);
        screen_->set_option(GHOSTTY_TERMINAL_OPT_WRITE_PTY,
                            reinterpret_cast<const void *>(&PTYSession::on_write_pty));
        screen_->set_option(GHOSTTY_TERMINAL_OPT_PWD_CHANGED,
                            reinterpret_cast<const void *>(&PTYSession::on_pwd_changed));
        screen_->set_option(GHOSTTY_TERMINAL_OPT_SEMANTIC_PROMPT,
                            reinterpret_cast<const void *>(&PTYSession::on_semantic_prompt));
        screen_->set_option(GHOSTTY_TERMINAL_OPT_UNKNOWN_SEQUENCE,
                            reinterpret_cast<const void *>(&PTYSession::on_unknown_sequence));
        screen_->set_option(GHOSTTY_TERMINAL_OPT_UNKNOWN_MAX_BYTES, &unknown_max);

        // Fork bash process
        bash_pid_ = fork();
        if (bash_pid_ < 0)
        {
            close(master_fd_);
            throw std::runtime_error("Failed to fork bash: " + std::string(strerror(errno)));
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

            // Empty prompts to avoid interference (PS2 shows up for multi-line input)
            setenv("PS1", "", 1);
            setenv("PS2", "", 1);
            unsetenv("PROMPT_COMMAND");

            // Output is interpreted by a real terminal emulator now
            setenv("TERM", "xterm-256color", 1);

            // Change to initial working directory
            if (chdir(working_directory_.c_str()) != 0)
            {
                // Fall back to /tmp if chdir fails
                chdir("/tmp");
            }

            // Execute bash with no rc files for clean environment.
            // --noediting: no readline, so input lines are never echoed back.
            execl("/bin/bash", "bash", "--norc", "--noprofile", "--noediting", nullptr);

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
        job_monitor_thread_ =
            std::make_unique<std::thread>(&PTYSession::job_monitor_thread_func, this);

        // Define the shell helpers used by the command markers
        std::string init_script = SHELL_INIT_SCRIPT;
        if (write(master_fd_, init_script.c_str(), init_script.size()) < 0)
        {
            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' failed to send init script: %s\n", name_.c_str(),
                         strerror(errno));
        }

        // Give bash a moment to start
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' created with PID %d\n", name_.c_str(), bash_pid_);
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
                std::fprintf(stderr, "'%s' select error: %s\n", name_.c_str(), strerror(errno));
                running_ = false;
                break;
            }

            if (select_result > 0 && FD_ISSET(master_fd_, &read_fds))
            {
                ssize_t n = read(master_fd_, buffer, sizeof(buffer));

                if (n > 0)
                {
                    std::lock_guard<std::mutex> lock(output_mutex_);
                    process_output(reinterpret_cast<const uint8_t *>(buffer),
                                   static_cast<size_t>(n));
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
                    std::fprintf(stderr, "'%s' read error: %s\n", name_.c_str(), strerror(errno));
                    running_ = false;
                }
            }
        }
    }

    std::optional<std::string> PTYSession::execute(const std::string &command, std::string *error)
    {
        auto fail = [error](const char *reason) -> std::optional<std::string>
        {
            if (error)
            {
                *error = reason;
            }
            return std::nullopt;
        };

        if (!is_alive())
        {
            return fail("session shell is not running");
        }

        uint64_t id = ++marker_counter_;

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' executing: %s\n", name_.c_str(), command.c_str());

        // Register the capture before the command can produce output
        {
            std::lock_guard<std::mutex> lock(output_mutex_);
            captures_[id] = Capture{};
        }

        if (!send_wrapped_command(id, command))
        {
            std::lock_guard<std::mutex> lock(output_mutex_);
            captures_.erase(id);
            return fail("could not write the command to the session");
        }

        // Wait for the end marker (30s hard timeout)
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        std::unique_lock<std::mutex> lock(output_mutex_);
        while (true)
        {
            auto it = captures_.find(id);
            if (it != captures_.end() && it->second.finished)
            {
                std::string output = std::move(it->second.output);
                captures_.erase(it);
                return output;
            }

            if (std::chrono::steady_clock::now() >= deadline)
            {
                std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                std::fprintf(stderr, "'%s' command timeout\n", name_.c_str());
                captures_.erase(id);
                return fail("command timed out after 30s (EXEC blocks for at most 30s); "
                            "use EXEC_ASYNC for long-running or interactive commands");
            }

            if (!running_ || !is_alive())
            {
                std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                std::fprintf(stderr, "'%s' bash died during execution\n", name_.c_str());
                captures_.erase(id);
                return fail("session shell died during execution");
            }

            output_cv_.wait_for(lock, std::chrono::milliseconds(100));
        }
    }

    bool PTYSession::send_wrapped_command(uint64_t marker_id, const std::string &command)
    {
        // Start: OSC 6973;S;<id> marks where the output begins, OSC 133;C tells
        // the terminal a command is running. End: __shelld_end reports the exit
        // code (OSC 133;D), the cwd (OSC 7) and OSC 6973;E;<id>.
        //
        // The command sits in a { ...; } group so bash reads every line before
        // running it: a program reading stdin (or waiting for a terminal reply)
        // can no longer swallow the end marker line.
        std::string id = std::to_string(marker_id);
        std::string full_cmd = "printf '\\033]6973;S;%s\\007\\033]133;C\\007' " + id + "; {\n" +
                               command + "\n" + "}; __shelld_end " + id + "\n";

        ssize_t written = write(master_fd_, full_cmd.c_str(), full_cmd.size());
        if (written < 0)
        {
            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' write failed: %s\n", name_.c_str(), strerror(errno));
            return false;
        }
        return true;
    }

    void PTYSession::process_output(const uint8_t *data, size_t len)
    {
        // Feed the session terminal in slices that end on OSC boundaries, so
        // that each marker is applied exactly where it sits in the stream:
        // bytes before a start marker never reach the new capture, and bytes
        // after an end marker never reach the finished one.
        size_t offset = 0;
        while (offset < len)
        {
            bool osc_ended = false;
            size_t consumed = screen_->write_until_osc_end(data + offset, len - offset, osc_ended);
            if (consumed == 0)
            {
                break; // Defensive: never loop without progress
            }

            if (active_capture_id_ != 0)
            {
                auto it = captures_.find(active_capture_id_);
                if (it != captures_.end() && it->second.terminal)
                {
                    it->second.terminal->write(data + offset, consumed);
                }
            }
            offset += consumed;

            if (pending_marker_)
            {
                Marker marker = *pending_marker_;
                pending_marker_.reset();
                apply_marker(marker);
            }
            if (pwd_changed_)
            {
                pwd_changed_ = false;
                update_pwd_from_terminal();
            }
        }
    }

    void PTYSession::apply_marker(const Marker &marker)
    {
        if (marker.is_start)
        {
            last_exit_code_.reset();
            auto it = captures_.find(marker.id);
            if (it == captures_.end())
            {
                // Abandoned command (timed out, cancelled, cleaned up)
                active_capture_id_ = 0;
                return;
            }
            try
            {
                it->second.terminal = std::make_unique<VirtualTerminal>(
                    screen_->cols(), screen_->rows(), CAPTURE_SCROLLBACK_BYTES);
                it->second.started = true;
                active_capture_id_ = marker.id;
            }
            catch (const std::exception &e)
            {
                std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                std::fprintf(stderr, "'%s' capture allocation failed: %s\n", name_.c_str(),
                             e.what());
                it->second.started = true;
                it->second.finished = true;
                active_capture_id_ = 0;
            }
            return;
        }

        // End marker
        if (active_capture_id_ == marker.id)
        {
            active_capture_id_ = 0;
        }
        auto it = captures_.find(marker.id);
        if (it == captures_.end())
        {
            return;
        }
        it->second.output = render_capture(it->second);
        it->second.exit_code = last_exit_code_;
        it->second.terminal.reset(); // Free emulator memory as soon as possible
        it->second.started = true;
        it->second.finished = true;
    }

    std::string PTYSession::render_capture(const Capture &capture) const
    {
        if (!capture.terminal)
        {
            return capture.output;
        }
        return capture.terminal->render_all_plain();
    }

    void PTYSession::update_pwd_from_terminal()
    {
        std::string new_pwd = decode_file_uri(screen_->raw_pwd());

        // Validate path exists before updating
        if (!new_pwd.empty() && access(new_pwd.c_str(), F_OK) == 0)
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (working_directory_ != new_pwd)
            {
                working_directory_ = new_pwd;
                std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                std::fprintf(stderr, "'%s' updated pwd to: %s\n", name_.c_str(),
                             working_directory_.c_str());
            }
        }
    }

    void PTYSession::on_write_pty(GhosttyTerminal, void *userdata, const uint8_t *data, size_t len)
    {
        // Replies to terminal queries (cursor position, device attributes...)
        auto *self = static_cast<PTYSession *>(userdata);
        while (len > 0)
        {
            ssize_t n = write(self->master_fd_, data, len);
            if (n < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                return;
            }
            data += n;
            len -= static_cast<size_t>(n);
        }
    }

    void PTYSession::on_pwd_changed(GhosttyTerminal, void *userdata)
    {
        // Must not touch the terminal while it is parsing: defer the read
        static_cast<PTYSession *>(userdata)->pwd_changed_ = true;
    }

    void PTYSession::on_semantic_prompt(GhosttyTerminal, void *userdata,
                                        const GhosttyTerminalSemanticPrompt *event)
    {
        if (event->kind == GHOSTTY_SEMANTIC_PROMPT_COMMAND_END && event->has_exit_code)
        {
            static_cast<PTYSession *>(userdata)->last_exit_code_ = event->exit_code;
        }
    }

    void PTYSession::on_unknown_sequence(GhosttyTerminal, void *userdata,
                                         const GhosttyTerminalUnknownSequence *sequence)
    {
        if (sequence->tag != GHOSTTY_TERMINAL_UNKNOWN_SEQUENCE_OSC || sequence->value.osc.truncated)
        {
            return;
        }

        // Expected content: "6973;S;<id>" or "6973;E;<id>"
        std::string content(reinterpret_cast<const char *>(sequence->value.osc.content.ptr),
                            sequence->value.osc.content.len);
        const std::string prefix = MARKER_OSC_PREFIX;
        if (content.size() < prefix.size() + 3 || content.compare(0, prefix.size(), prefix) != 0 ||
            content[prefix.size() + 1] != ';')
        {
            return;
        }

        char kind = content[prefix.size()];
        if (kind != 'S' && kind != 'E')
        {
            return;
        }

        std::string id_str = content.substr(prefix.size() + 2);
        if (id_str.empty() || id_str.find_first_not_of("0123456789") != std::string::npos)
        {
            return;
        }

        try
        {
            static_cast<PTYSession *>(userdata)->pending_marker_ =
                Marker{kind == 'S', std::stoull(id_str)};
        }
        catch (const std::exception &)
        {
            // Out of range id: not one of ours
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

        if (rows == 0 || cols == 0 || ioctl(master_fd_, TIOCSWINSZ, &ws) != 0)
        {
            return false;
        }

        // Keep the emulator geometry in sync (new captures use it too)
        std::lock_guard<std::mutex> lock(output_mutex_);
        screen_->resize(cols, rows);
        return true;
    }

    ScreenSnapshot PTYSession::screen_snapshot()
    {
        std::lock_guard<std::mutex> lock(output_mutex_);
        ScreenSnapshot snap;
        snap.text = screen_->render_viewport_plain();
        snap.alternate_screen = screen_->alternate_screen_active();
        snap.cols = screen_->cols();
        snap.rows = screen_->rows();
        auto cursor = screen_->cursor();
        snap.cursor_x = cursor.x;
        snap.cursor_y = cursor.y;
        return snap;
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

        // Generate unique job ID and capture marker
        uint64_t job_id = ++job_counter_;
        uint64_t marker_id = ++marker_counter_;

        // Create job object
        Job job;
        job.id = job_id;
        job.command = command;
        job.state = JobState::RUNNING;
        job.start_time = std::chrono::steady_clock::now();
        job.marker_id = marker_id;
        job.output_ready = false;
        job.timeout = timeout;

        // Register job and its capture before any output can arrive
        {
            std::lock_guard<std::mutex> jobs_lock(jobs_mutex_);
            jobs_[job_id] = job;
            std::lock_guard<std::mutex> output_lock(output_mutex_);
            captures_[marker_id] = Capture{};
        }

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' starting job %lu: %s\n", name_.c_str(), job_id, command.c_str());

        if (!send_wrapped_command(marker_id, command))
        {
            int saved_errno = errno;
            std::lock_guard<std::mutex> jobs_lock(jobs_mutex_);
            jobs_.erase(job_id);
            std::lock_guard<std::mutex> output_lock(output_mutex_);
            captures_.erase(marker_id);
            throw std::runtime_error("Failed to write command to PTY: " +
                                     std::string(strerror(saved_errno)));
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
        auto end_time =
            (job.state == JobState::RUNNING) ? std::chrono::steady_clock::now() : job.end_time;
        auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(end_time - job.start_time);
        info.elapsed_ms = static_cast<uint64_t>(elapsed.count());
        info.exit_code = job.exit_code;
        info.has_output = !job.accumulated_output.empty();
        if (job.state == JobState::RUNNING)
        {
            std::lock_guard<std::mutex> output_lock(output_mutex_);
            auto cap = captures_.find(job.marker_id);
            info.has_output = cap != captures_.end() && cap->second.started;
        }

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

        if (job.state != JobState::RUNNING)
        {
            return job.accumulated_output;
        }

        // If not requesting partial output, only return for finished jobs
        if (!partial)
        {
            return std::nullopt;
        }

        // Render what the job has displayed so far
        std::lock_guard<std::mutex> output_lock(output_mutex_);
        auto cap = captures_.find(job.marker_id);
        if (cap == captures_.end())
        {
            return std::string();
        }
        return render_capture(cap->second);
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
            // Kill only bash's child processes (not bash itself) so subsequent jobs
            // can still run in the same session.
            kill_bash_children(SIGINT);

            it->second.state = JobState::CANCELLED;
            it->second.end_time = std::chrono::steady_clock::now();
            it->second.output_ready = true;

            // Keep what was displayed until now, then drop the capture
            {
                std::lock_guard<std::mutex> output_lock(output_mutex_);
                auto cap = captures_.find(it->second.marker_id);
                if (cap != captures_.end())
                {
                    it->second.accumulated_output = render_capture(cap->second);
                    captures_.erase(cap);
                }
            }

            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' cancelled job %lu\n", name_.c_str(), job_id);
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
        auto it = jobs_.find(job_id);
        if (it == jobs_.end())
        {
            return false;
        }
        {
            std::lock_guard<std::mutex> output_lock(output_mutex_);
            captures_.erase(it->second.marker_id);
        }
        jobs_.erase(it);
        return true;
    }

    void PTYSession::kill_bash_children(int signum)
    {
        // Send signal only to bash's direct children (not bash itself) using
        // /proc/PID/task/PID/children so that bash keeps running for future jobs.
        std::string path = "/proc/" + std::to_string(bash_pid_) + "/task/" +
                           std::to_string(bash_pid_) + "/children";
        std::ifstream f(path);
        bool found = false;
        if (f.is_open())
        {
            pid_t child_pid;
            while (f >> child_pid)
            {
                kill(child_pid, signum);
                found = true;
            }
        }
        if (!found)
        {
            // Fallback: signal the whole process group
            kill(-bash_pid_, signum);
        }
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
                    std::chrono::duration_cast<std::chrono::hours>(now - it->second.end_time)
                            .count() >= 1)
                {
                    std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                    std::fprintf(stderr, "'%s' auto-cleanup job %lu\n", name_.c_str(), it->first);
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
        std::lock_guard<std::mutex> output_lock(output_mutex_);

        auto cap = captures_.find(job.marker_id);
        if (cap == captures_.end())
        {
            // Should not happen for a running job; treat as failed
            job.state = JobState::FAILED;
            job.end_time = std::chrono::steady_clock::now();
            job.output_ready = true;
            return;
        }

        if (cap->second.finished)
        {
            job.accumulated_output = std::move(cap->second.output);
            job.exit_code = cap->second.exit_code;
            captures_.erase(cap);

            // A non-zero exit status reported by the shell means failure
            job.state =
                (job.exit_code && *job.exit_code != 0) ? JobState::FAILED : JobState::COMPLETED;
            job.end_time = std::chrono::steady_clock::now();
            job.output_ready = true;

            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' job %lu finished (exit code %d)\n", name_.c_str(), job.id,
                         job.exit_code.value_or(-1));
            return;
        }

        // Check for timeout
        auto elapsed = std::chrono::steady_clock::now() - job.start_time;
        if (elapsed >= job.timeout)
        {
            job.accumulated_output = render_capture(cap->second);
            captures_.erase(cap);
            job.state = JobState::TIMEOUT;
            job.end_time = std::chrono::steady_clock::now();
            job.output_ready = true;

            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' job %lu timed out\n", name_.c_str(), job.id);
        }
    }

} // namespace shelld
