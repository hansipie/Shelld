#include "PTYSession.hpp"

#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <ctime>
#include <algorithm>
#include <stdexcept>
#include <regex>
#include <iomanip>
#include <sstream>

#include <unistd.h>
#include <fcntl.h>
#include <fstream>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <dirent.h>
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
        //  - __shelld_end: runs as PROMPT_COMMAND, i.e. each time bash is back
        //    at its prompt. If a command is in progress ($__shelld_id), it
        //    reports the exit code (OSC 133;D), cwd (OSC 7) and the end marker,
        //    then restores $? for the next command. Running from the prompt
        //    rather than at the end of the command line means the end marker
        //    is also emitted when SIGINT makes bash abandon the line.
        //  - PROMPT_COMMAND is read-only so a command cannot disable the markers
        const char *SHELL_INIT_SCRIPT =
            "__shelld_urlenc() { local LC_ALL=C s=\"$1\" o='' c i; "
            "for ((i=0; i<${#s}; i++)); do c=\"${s:i:1}\"; "
            "case \"$c\" in [a-zA-Z0-9/._~-]) o+=\"$c\";; "
            // Keep the last two hex digits: bytes >= 0x80 may be sign-extended
            "*) printf -v c '%02X' \"'$c\"; o+=\"%${c: -2}\";; esac; done; "
            "printf '%s' \"$o\"; }\n"
            "__shelld_end() { local rc=$?; "
            "if [ -n \"$__shelld_id\" ]; then "
            "printf '\\033]133;D;%d\\007\\033]7;file://%s%s\\007\\033]6973;E;%s\\007' "
            "\"$rc\" \"${HOSTNAME:-localhost}\" \"$(__shelld_urlenc \"$PWD\")\" \"$__shelld_id\"; "
            "__shelld_id=; fi; return $rc; }\n"
            "readonly PROMPT_COMMAND=__shelld_end\n";

        // Delay between termination steps (SIGINT -> SIGTERM -> SIGKILL -> give up)
        constexpr auto TERMINATION_GRACE = std::chrono::seconds(3);

        // EXEC blocks its caller for at most this long
        constexpr auto EXEC_TIMEOUT = std::chrono::seconds(30);

        // How long the shell has to answer the resync probe sent after a command
        // was released without its end marker
        constexpr auto PROBE_TIMEOUT = std::chrono::seconds(5);

        // Once the shell is gone, how long its last output is read while a
        // background process keeps writing to the terminal
        constexpr auto EXIT_DRAIN = std::chrono::seconds(1);

        // terminate(): time left to exit after SIGHUP, then after SIGKILL
        constexpr auto HANGUP_GRACE = std::chrono::seconds(1);
        constexpr auto KILL_GRACE = std::chrono::seconds(2);

        /// Returns true if a process is alive and belongs to a kernel session, or
        /// nullopt if we lack the resources to tell
        std::optional<bool> in_session(pid_t pid, pid_t session_id)
        {
            // Plain read(): the process may vanish at any time, and an ifstream
            // would turn the resulting ESRCH into an exception
            std::string path = "/proc/" + std::to_string(pid) + "/stat";
            int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0)
            {
                if (errno == EMFILE || errno == ENFILE || errno == ENOMEM)
                {
                    return std::nullopt;
                }
                // Exited (getsid fails), or unreadable (hidepid=1, program of another user)
                return getsid(pid) == session_id;
            }
            char buf[1024]; // The line is at most ~50 numbers and a 64-byte name
            ssize_t len = read(fd, buf, sizeof(buf) - 1);
            close(fd);
            if (len <= 0)
            {
                return false;
            }
            buf[len] = '\0';

            // "pid (comm) state ppid pgrp session ...": comm may contain anything,
            // so parse from the last ')'
            const char *fields = std::strrchr(buf, ')');
            char state = 0;
            int session = 0;
            long threads = 0;
            if (fields == nullptr ||
                std::sscanf(
                    fields + 1,
                    " %c %*d %*d %d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %ld",
                    &state, &session, &threads) != 3)
            {
                return false;
            }
            // The state is the main thread's: it may have exited before the others
            bool exited = (state == 'Z' || state == 'X') && threads <= 1;
            return session == session_id && !exited;
        }

        /// Pids of the live processes of a kernel session, or nullopt if /proc
        /// cannot be used (out of descriptors, /proc of another pid namespace...).
        /// With hidepid=2, programs of other users are not listed at all.
        std::optional<std::vector<pid_t>> session_processes(pid_t session_id)
        {
            std::unique_ptr<DIR, int (*)(DIR *)> proc(opendir("/proc"), &closedir);
            char self[32] = {};
            if (!proc || readlink("/proc/self", self, sizeof(self) - 1) <= 0 ||
                std::to_string(getpid()) != self)
            {
                return std::nullopt;
            }
            std::vector<pid_t> pids;
            while (const dirent *entry = readdir(proc.get()))
            {
                char *end = nullptr;
                long pid = std::strtol(entry->d_name, &end, 10);
                if (pid <= 0 || *end != '\0')
                {
                    continue;
                }
                auto member = in_session(static_cast<pid_t>(pid), session_id);
                if (!member)
                {
                    return std::nullopt;
                }
                if (*member)
                {
                    pids.push_back(static_cast<pid_t>(pid));
                }
            }
            return pids;
        }

        /// Reaps a shell, now or, if it has not exited yet (SIGKILL is delayed by
        /// uninterruptible I/O), when a later session is destroyed
        void reap_shell(pid_t pid)
        {
            static std::mutex mutex;
            static std::vector<pid_t> unreaped;

            std::lock_guard<std::mutex> lock(mutex);
            unreaped.push_back(pid);
            unreaped.erase(std::remove_if(unreaped.begin(), unreaped.end(), [](pid_t shell)
                                          { return waitpid(shell, nullptr, WNOHANG) != 0; }),
                           unreaped.end());
        }

        constexpr const char *SHELL_PATH = "/bin/bash";

        /// Executable of a running process, without the " (deleted)" suffix the
        /// kernel adds when the file was replaced (e.g. bash upgraded). Empty if
        /// it cannot be read (process gone).
        std::string process_exe(pid_t pid)
        {
            char buf[4096];
            std::string link = "/proc/" + std::to_string(pid) + "/exe";
            ssize_t n = readlink(link.c_str(), buf, sizeof(buf) - 1);
            if (n <= 0)
            {
                return {};
            }
            std::string exe(buf, static_cast<size_t>(n));
            const std::string deleted = " (deleted)";
            if (exe.size() > deleted.size() &&
                exe.compare(exe.size() - deleted.size(), deleted.size(), deleted) == 0)
            {
                exe.resize(exe.size() - deleted.size());
            }
            return exe;
        }

        bool write_all(int fd, const char *data, size_t len)
        {
            while (len > 0)
            {
                ssize_t n = write(fd, data, len);
                if (n < 0)
                {
                    if (errno == EINTR)
                    {
                        continue;
                    }
                    return false;
                }
                data += n;
                len -= static_cast<size_t>(n);
            }
            return true;
        }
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

    const char *session_state_name(SessionState state)
    {
        switch (state)
        {
        case SessionState::ALIVE:
            return "ALIVE";
        case SessionState::DESYNC:
            return "DESYNC";
        case SessionState::DEAD:
            return "DEAD";
        }
        return "UNKNOWN";
    }

    PTYSession::PTYSession(const std::string &name) : name_(name)
    {
        // Path the kernel reports in /proc/<pid>/exe for the shell: if it changes
        // while a command runs, the command replaced the shell with `exec`
        if (char *resolved = realpath(SHELL_PATH, nullptr))
        {
            shell_exe_ = resolved;
            std::free(resolved);
        }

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
        // Close-on-exec: later sessions' shells must not inherit this master
        master_fd_ = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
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

            // Keep only the standard streams: daemon sockets, pipes and other
            // sessions' PTY masters must not leak into the shell. Everything is
            // already close-on-exec; this also covers descriptors opened by
            // other threads without that flag.
            if (close_range(STDERR_FILENO + 1, ~0U, 0) < 0)
            {
                for (int fd = STDERR_FILENO + 1; fd < 65536; ++fd)
                {
                    close(fd);
                }
            }

            // The daemon ignores SIGPIPE; the shell and its programs must not.
            // Signal masks survive exec, so also unblock everything.
            signal(SIGPIPE, SIG_DFL);
            signal(SIGHUP, SIG_DFL); // Ignored if the daemon was started with nohup
            sigset_t no_signals;
            sigemptyset(&no_signals);
            sigprocmask(SIG_SETMASK, &no_signals, nullptr);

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
            execl(SHELL_PATH, "bash", "--norc", "--noprofile", "--noediting", nullptr);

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
        shell_running_ = true;
        reader_thread_ = std::make_unique<std::thread>(&PTYSession::reader_thread_func, this);

        // Start scheduler thread
        scheduler_thread_ = std::make_unique<std::thread>(&PTYSession::scheduler_thread_func, this);

        // Define the shell helpers used by the command markers. Written before
        // any command can be queued, so bash reads it first.
        std::string init_script = SHELL_INIT_SCRIPT;
        if (!write_all(master_fd_, init_script.c_str(), init_script.size()))
        {
            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' failed to send init script: %s\n", name_.c_str(),
                         strerror(errno));
        }

        // Give bash a moment to start
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        // Wait (briefly) for the child to have exec'd bash, so that a first
        // command replacing it with `exec` is detected too (see check_sync)
        for (int i = 0; i < 50 && !shell_exe_.empty(); ++i)
        {
            if (process_exe(bash_pid_) == shell_exe_)
            {
                std::lock_guard<std::mutex> lock(output_mutex_);
                shell_confirmed_ = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' created with PID %d\n", name_.c_str(), bash_pid_);
    }

    PTYSession::~PTYSession()
    {
        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' destroying\n", name_.c_str());

        // While the threads still run: the reader drains the terminal and wakes
        // the EXEC waiters when the shell exits
        terminate();

        // Signal threads to stop
        {
            std::lock_guard<std::mutex> lock(output_mutex_);
            stopping_ = true;
            scheduler_cv_.notify_all();
        }

        // Join reader thread
        if (reader_thread_ && reader_thread_->joinable())
        {
            reader_thread_->join();
        }

        // Join scheduler thread
        if (scheduler_thread_ && scheduler_thread_->joinable())
        {
            scheduler_thread_->join();
        }

        // Release the shell's pid, now that nothing uses it any more
        reap_shell(bash_pid_);

        // Close master fd
        if (master_fd_ >= 0)
        {
            close(master_fd_);
            master_fd_ = -1;
        }

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' destroyed\n", name_.c_str());
    }

    std::optional<size_t> PTYSession::count_processes() const
    {
        auto pids = session_processes(bash_pid_);
        return pids ? std::make_optional(pids->size()) : std::nullopt;
    }

    void PTYSession::signal_session(int signum) const
    {
        auto pids = session_processes(bash_pid_);
        if (!pids)
        {
            // At least the shell: its pid is reserved, so this cannot hit another process
            kill(bash_pid_, signum);
            return;
        }
        for (pid_t pid : *pids)
        {
            if (pid == bash_pid_)
            {
                kill(pid, signum);
                continue;
            }
            // Any other pid may be reused since the scan: hold the process with a
            // pidfd, then check again that it is one of ours
            int fd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
            if (fd < 0)
            {
                continue; // Exited, or no pidfd (Linux < 5.3): terminate() reports it
            }
            // getsid() and not /proc: it resolves the pid in the same namespace
            if (getsid(pid) == bash_pid_)
            {
                syscall(SYS_pidfd_send_signal, fd, signum, nullptr, 0);
            }
            close(fd);
        }
    }

    std::optional<size_t> PTYSession::terminate()
    {
        std::call_once(terminate_once_,
                       [this]
                       {
                           {
                               std::lock_guard<std::mutex> lock(output_mutex_);
                               terminating_ = true;
                               fail_pending(); // Also wakes the EXEC waiters
                               scheduler_cv_.notify_all();
                           }

                           // As for a closed terminal. SIGCONT: a stopped process only handles
                           // SIGHUP once it runs again.
                           signal_session(SIGHUP);
                           signal_session(SIGCONT);

                           auto wait_gone = [this](int signum, std::chrono::milliseconds grace)
                           {
                               auto deadline = std::chrono::steady_clock::now() + grace;
                               while (true)
                               {
                                   if (signum != 0)
                                   {
                                       signal_session(signum);
                                   }
                                   // Twice: a process that forks and exits during a scan can
                                   // hide its child from that scan
                                   if (count_processes() == 0 && count_processes() == 0)
                                   {
                                       return true;
                                   }
                                   if (std::chrono::steady_clock::now() >= deadline)
                                   {
                                       return false;
                                   }
                                   std::this_thread::sleep_for(std::chrono::milliseconds(10));
                               }
                           };

                           // SIGKILL is repeated: a process may fork between scan and signal
                           if (!wait_gone(0, HANGUP_GRACE) && !wait_gone(SIGKILL, KILL_GRACE))
                           {
                               survivors_ = count_processes();
                               std::fprintf(stderr,
                                            "[WARNING] PTYSession '%s': processes may be left\n",
                                            name_.c_str());
                           }
                       });
        return survivors_;
    }

    void PTYSession::reader_thread_func()
    {
        char buffer[4096];
        std::optional<std::chrono::steady_clock::time_point> exit_seen;

        while (!stopping_)
        {
            // Background processes can keep the PTY open after bash exits, so EOF
            // may never come. Only this thread declares the exit, once everything
            // the shell wrote has been read.
            if (!exit_seen && !is_alive())
            {
                exit_seen = std::chrono::steady_clock::now();
            }
            if (exit_seen && std::chrono::steady_clock::now() - *exit_seen >= EXIT_DRAIN)
            {
                break;
            }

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
                break;
            }

            if (select_result == 0 && exit_seen)
            {
                break; // Drained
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
                    break;
                }
                else if (errno != EAGAIN && errno != EINTR)
                {
                    std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                    std::fprintf(stderr, "'%s' read error: %s\n", name_.c_str(), strerror(errno));
                    break;
                }
            }
        }

        // Left the loop without being asked to: the shell is gone
        if (!stopping_ && shell_running_.exchange(false))
        {
            on_shell_exit();
        }
    }

    std::optional<CommandResult> PTYSession::execute(const std::string &command, std::string *error)
    {
        auto fail = [error](const std::string &reason) -> std::optional<CommandResult>
        {
            if (error)
            {
                *error = reason;
            }
            return std::nullopt;
        };

        std::string unavailable = unavailable_error();
        if (!unavailable.empty())
        {
            return fail(unavailable);
        }

        uint64_t id = ++marker_counter_;

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' executing: %s\n", name_.c_str(), command.c_str());

        // Register the capture before the command can produce output
        {
            std::lock_guard<std::mutex> lock(output_mutex_);
            captures_[id] = Capture{};
        }

        enqueue_command(id, command, {CommandOrigin::Kind::EXEC, 0});

        // Wait for the end marker. The timeout includes time spent queued behind
        // other commands, so the caller never blocks longer than EXEC_TIMEOUT.
        auto deadline = std::chrono::steady_clock::now() + EXEC_TIMEOUT;
        std::unique_lock<std::mutex> lock(output_mutex_);
        while (true)
        {
            auto it = captures_.find(id);
            if (it != captures_.end() && it->second.finished)
            {
                bool failed = it->second.failed;
                CommandResult result{std::move(it->second.output), it->second.exit_code};
                captures_.erase(it);
                if (failed && terminating_)
                {
                    return fail(current_error());
                }
                if (failed)
                {
                    return fail(desync_reason_.empty()
                                    ? "the session shell exited or could not receive the command"
                                    : desync_error());
                }
                return result;
            }

            if (terminating_)
            {
                remove_pending(id);
                captures_.erase(id);
                return fail(current_error());
            }

            if (std::chrono::steady_clock::now() >= deadline)
            {
                std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
                std::fprintf(stderr, "'%s' command timeout\n", name_.c_str());
                // Never run it later if it is still queued; stop it if it runs
                if (!remove_pending(id) && busy_marker_ == id)
                {
                    request_termination();
                }
                captures_.erase(id);
                return fail("command timed out after 30s and was interrupted (EXEC blocks for "
                            "at most 30s); use EXEC_ASYNC for long-running or interactive "
                            "commands");
            }

            // If the shell exits, on_shell_exit() or dispatch_next() finishes the
            // capture as failed
            output_cv_.wait_for(lock, std::chrono::milliseconds(100));
        }
    }

    bool PTYSession::send_wrapped_command(uint64_t marker_id, const std::string &command)
    {
        // Start: $__shelld_id names the command in progress, OSC 6973;S;<id>
        // marks where the output begins, OSC 133;C tells the terminal a command
        // is running. End: when bash is back at its prompt, __shelld_end
        // (PROMPT_COMMAND) reports the exit code (OSC 133;D), the cwd (OSC 7)
        // and OSC 6973;E;<id> -- even if the line was abandoned after SIGINT.
        //
        // The command sits in a { ... } group so bash reads every line before
        // running it: a program reading stdin (or waiting for a terminal reply)
        // cannot swallow part of the wrapper.
        std::string id = std::to_string(marker_id);
        std::string full_cmd = "__shelld_id=" + id +
                               "; printf '\\033]6973;S;%s\\007\\033]133;C\\007' " + id + "; {\n" +
                               command + "\n}\n";

        if (!write_all(master_fd_, full_cmd.c_str(), full_cmd.size()))
        {
            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' write failed: %s\n", name_.c_str(), strerror(errno));
            return false;
        }
        return true;
    }

    std::string PTYSession::enqueue_command(uint64_t marker_id, const std::string &command,
                                            CommandOrigin origin)
    {
        std::string error;
        {
            std::lock_guard<std::mutex> lock(output_mutex_);
            error = current_error();
            pending_.push_back(PendingCommand{marker_id, command, origin});
        }
        dispatch_next();
        return error;
    }

    void PTYSession::record_command_end(std::optional<int> exit_code)
    {
        if (busy_marker_ != 0 && busy_origin_.kind != CommandOrigin::Kind::INTERNAL)
        {
            last_command_exit_ = exit_code;
            last_activity_ = std::chrono::steady_clock::now();
        }
    }

    void PTYSession::dispatch_next()
    {
        PendingCommand next;
        {
            std::lock_guard<std::mutex> lock(output_mutex_);
            if (!desync_reason_.empty() || exit_handled_)
            {
                fail_pending(); // Queued while the session went out of sync or died
                return;
            }
            if (busy_marker_ != 0 || pending_.empty() || !shell_running_ || terminating_ ||
                !is_alive())
            {
                return; // If the shell is gone, on_shell_exit() fails the queue
            }
            next = std::move(pending_.front());
            pending_.pop_front();

            // Claim the shell before writing: nothing else is dispatched until
            // this command's end marker arrives.
            busy_marker_ = next.marker_id;
            busy_origin_ = next.origin;
            termination_stage_ = 0;
            if (next.probe)
            {
                probe_marker_ = next.marker_id;
                probe_deadline_ = std::chrono::steady_clock::now() + PROBE_TIMEOUT;
            }
            auto cap = captures_.find(next.marker_id);
            if (cap != captures_.end())
            {
                cap->second.dispatched_at = std::chrono::steady_clock::now();
            }
        }

        // Written without the lock: the reader thread keeps draining output
        if (send_wrapped_command(next.marker_id, next.command))
        {
            return;
        }

        std::lock_guard<std::mutex> lock(output_mutex_);
        if (busy_marker_ == next.marker_id)
        {
            record_command_end(std::nullopt);
            busy_marker_ = 0;
        }
        if (next.probe)
        {
            enter_desync("the resync probe could not be written to the shell");
            return;
        }
        auto cap = captures_.find(next.marker_id);
        if (cap != captures_.end())
        {
            cap->second.started = true;
            cap->second.finished = true;
            cap->second.failed = true;
        }
        output_cv_.notify_all();
        scheduler_cv_.notify_all();
    }

    bool PTYSession::remove_pending(uint64_t marker_id)
    {
        for (auto it = pending_.begin(); it != pending_.end(); ++it)
        {
            if (it->marker_id == marker_id)
            {
                pending_.erase(it);
                return true;
            }
        }
        return false;
    }

    void PTYSession::request_termination()
    {
        if (busy_marker_ == 0 || termination_stage_ != 0)
        {
            return; // Nothing running, or already being terminated
        }
        termination_stage_ = 1;
        next_escalation_ = std::chrono::steady_clock::now() + TERMINATION_GRACE;
        signal_foreground(SIGINT);
    }

    void PTYSession::escalate_termination()
    {
        if (busy_marker_ == 0 || termination_stage_ == 0 ||
            std::chrono::steady_clock::now() < next_escalation_)
        {
            return;
        }

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        switch (termination_stage_)
        {
        case 1:
            std::fprintf(stderr, "'%s' command %lu ignored SIGINT, sending SIGTERM\n",
                         name_.c_str(), busy_marker_);
            signal_foreground(SIGTERM);
            break;
        case 2:
            std::fprintf(stderr, "'%s' command %lu ignored SIGTERM, sending SIGKILL\n",
                         name_.c_str(), busy_marker_);
            signal_foreground(SIGKILL);
            break;
        default:
            // The shell never reported the end (nested shell, a program that
            // replaced it with `exec`...). Bash may not be at its prompt: before
            // anything else is sent, a probe (empty command with its own marker)
            // must come back, else the session goes out of sync. Late output of
            // the released command goes to no capture.
            std::fprintf(stderr, "'%s' command %lu did not report its end, releasing the shell%s\n",
                         name_.c_str(), busy_marker_,
                         desync_reason_.empty() ? " and probing it" : "");
            if (active_capture_id_ == busy_marker_)
            {
                active_capture_id_ = 0;
            }
            record_command_end(std::nullopt);
            busy_marker_ = 0;
            termination_stage_ = 0;
            if (desync_reason_.empty())
            {
                pending_.push_front(PendingCommand{++marker_counter_, ":", {}, true});
            }
            scheduler_cv_.notify_all();
            return;
        }
        termination_stage_++;
        next_escalation_ = std::chrono::steady_clock::now() + TERMINATION_GRACE;
    }

    void PTYSession::enter_desync(const std::string &reason)
    {
        if (!desync_reason_.empty())
        {
            return;
        }
        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' out of sync: %s\n", name_.c_str(), reason.c_str());
        desync_reason_ = reason;
        probe_marker_ = 0;
        fail_pending();
        scheduler_cv_.notify_all();
    }

    void PTYSession::fail_pending()
    {
        for (const auto &pending : pending_)
        {
            auto cap = captures_.find(pending.marker_id);
            if (cap != captures_.end())
            {
                cap->second.started = true;
                cap->second.finished = true;
                cap->second.failed = true;
            }
        }
        pending_.clear();
        output_cv_.notify_all();
    }

    std::string PTYSession::desync_error() const
    {
        return "session is out of sync (" + desync_reason_ +
               "): it accepts no more commands, destroy and recreate it";
    }

    void PTYSession::check_sync()
    {
        if (!desync_reason_.empty() || !shell_running_)
        {
            return;
        }
        if (probe_marker_ != 0 && busy_marker_ == probe_marker_ &&
            std::chrono::steady_clock::now() >= probe_deadline_)
        {
            busy_marker_ = 0;
            enter_desync("the shell did not answer after a command was released without "
                         "reporting its end (nested shell, stdin wait...)");
            return;
        }
        // A command that runs `exec` replaces bash: nothing will ever report
        // the end of a command again. Until the child has exec'd bash, its exe
        // is still ours, so only a change after bash was seen counts.
        if (shell_exe_.empty() || (shell_confirmed_ && busy_marker_ == 0))
        {
            return;
        }
        std::string exe = process_exe(bash_pid_);
        if (exe.empty())
        {
            return; // Gone: the shell exit path handles it
        }
        if (exe == shell_exe_)
        {
            shell_confirmed_ = true;
        }
        else if (shell_confirmed_)
        {
            enter_desync("the shell was replaced by `exec " + exe + "`");
        }
    }

    void PTYSession::signal_foreground(int signum)
    {
        // With job control, bash runs each command in its own process group and
        // makes it the terminal's foreground group: signal that whole group, as
        // the terminal driver does for Ctrl+C.
        pid_t foreground = tcgetpgrp(master_fd_);
        if (foreground > 0 && foreground != bash_pid_)
        {
            kill(-foreground, signum);
            return;
        }

        // Bash itself is in the foreground (builtin loop, or no job control)
        kill_bash_children(signum);
        if (signum == SIGINT)
        {
            // Interactive bash abandons the current command line on SIGINT. It
            // ignores SIGTERM, and SIGKILL would destroy the session.
            kill(bash_pid_, SIGINT);
        }
    }

    void PTYSession::on_shell_exit()
    {
        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' shell exited, failing unfinished commands\n", name_.c_str());

        auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> jobs_lock(jobs_mutex_);
        std::lock_guard<std::mutex> output_lock(output_mutex_);

        pending_.clear();
        record_command_end(std::nullopt);
        busy_marker_ = 0;
        termination_stage_ = 0;
        active_capture_id_ = 0;

        // Keep what each command displayed, and wake EXEC waiters
        for (auto &[id, capture] : captures_)
        {
            if (!capture.finished)
            {
                capture.output = render_capture(capture);
                capture.terminal.reset();
                capture.started = true;
                capture.finished = true;
                capture.failed = true;
            }
        }

        for (auto &[job_id, job] : jobs_)
        {
            if (job.state != JobState::RUNNING)
            {
                continue;
            }
            auto cap = captures_.find(job.marker_id);
            if (cap != captures_.end())
            {
                job.accumulated_output = std::move(cap->second.output);
                captures_.erase(cap);
            }
            job.state = JobState::FAILED;
            job.end_time = now;
            job.output_ready = true;
        }
        exit_handled_ = true;

        output_cv_.notify_all();
        scheduler_cv_.notify_all();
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

        // End marker: the shell is back at its prompt, send the next command
        if (active_capture_id_ == marker.id)
        {
            active_capture_id_ = 0;
        }
        if (busy_marker_ == marker.id)
        {
            record_command_end(last_exit_code_);
            busy_marker_ = 0;
            termination_stage_ = 0;
            scheduler_cv_.notify_all();
        }
        if (marker.id == probe_marker_)
        {
            probe_marker_ = 0;
            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' shell answered the probe, back in sync\n", name_.c_str());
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

        // Kept even if the directory no longer exists: the shell is still in it
        if (!new_pwd.empty())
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

    void PTYSession::set_env(const std::string &key, const std::string &value)
    {
        // Validate key: only alphanumeric and underscore, must start with letter or underscore
        static const std::regex key_pattern("^[A-Za-z_][A-Za-z0-9_]*$");
        if (!std::regex_match(key, key_pattern))
        {
            throw std::invalid_argument("Invalid environment variable name: " + key);
        }

        std::string unavailable = unavailable_error();
        if (!unavailable.empty())
        {
            throw std::runtime_error(unavailable);
        }

        // Store in our map
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            env_vars_[key] = value;
        }

        // Queue the export like any command (no capture: its output is dropped),
        // so it never reaches the stdin of a program that is still running
        std::string safe_value = escape_shell_single_quotes(value);
        std::string error =
            enqueue_command(++marker_counter_, "export " + key + "='" + safe_value + "'", {});
        if (!error.empty())
        {
            throw std::runtime_error(error);
        }
    }

    bool PTYSession::interrupt()
    {
        // With job control the running command is in its own process group,
        // not bash's: signalling bash's group would miss it.
        std::lock_guard<std::mutex> lock(output_mutex_);
        if (busy_marker_ == 0 || !shell_running_)
        {
            return false;
        }
        signal_foreground(SIGINT);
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

        // WNOWAIT: look at the exit status without reaping (see the declaration)
        siginfo_t status{};
        return waitid(P_PID, static_cast<id_t>(bash_pid_), &status, WEXITED | WNOHANG | WNOWAIT) ==
                   0 &&
               status.si_pid == 0;
    }

    void PTYSession::wait_exit_handled(std::unique_lock<std::mutex> &lock)
    {
        // The reader always gets there: within its 100ms poll, or after EXIT_DRAIN
        // if a background process keeps writing
        if (!is_alive())
        {
            output_cv_.wait(lock, [this] { return exit_handled_; });
        }
    }

    SessionState PTYSession::current_state() const
    {
        if (exit_handled_)
        {
            return SessionState::DEAD;
        }
        return desync_reason_.empty() ? SessionState::ALIVE : SessionState::DESYNC;
    }

    std::string PTYSession::current_error() const
    {
        if (terminating_)
        {
            return "session is being destroyed";
        }
        // Refused as soon as the process is gone, even if DEAD is not published yet
        if (exit_handled_ || !is_alive())
        {
            return "session is dead (its shell exited): it accepts no more commands, "
                   "destroy and recreate it";
        }
        return desync_reason_.empty() ? std::string() : desync_error();
    }

    SessionState PTYSession::state()
    {
        std::unique_lock<std::mutex> lock(output_mutex_);
        wait_exit_handled(lock);
        return current_state();
    }

    std::string PTYSession::unavailable_error()
    {
        std::unique_lock<std::mutex> lock(output_mutex_);
        wait_exit_handled(lock);
        return current_error();
    }

    SessionInfo PTYSession::info()
    {
        state(); // Let a shell exit be handled first

        std::optional<size_t> processes;
        if (auto pids = session_processes(bash_pid_))
        {
            processes = pids->size() - std::count(pids->begin(), pids->end(), bash_pid_);
        }

        std::lock_guard<std::mutex> jobs_lock(jobs_mutex_);
        std::lock_guard<std::mutex> output_lock(output_mutex_);
        auto now = std::chrono::steady_clock::now();
        auto ms_since = [now](std::chrono::steady_clock::time_point since)
        { return std::chrono::duration_cast<std::chrono::milliseconds>(now - since); };

        SessionInfo info{};
        info.state = current_state();
        info.pid = info.state == SessionState::DEAD ? 0 : bash_pid_;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            info.cwd = working_directory_;
        }
        info.processes = processes;
        info.age = ms_since(created_at_);
        info.last_exit_code = last_command_exit_;
        info.queue_depth = pending_.size();

        bool active = false;
        info.running = "none";
        if (busy_marker_ != 0)
        {
            switch (busy_origin_.kind)
            {
            case CommandOrigin::Kind::EXEC:
                info.running = "exec";
                active = true;
                break;
            case CommandOrigin::Kind::JOB:
                info.running = "job:" + std::to_string(busy_origin_.job_id);
                active = true;
                break;
            case CommandOrigin::Kind::INTERNAL:
                info.running = "internal";
                break;
            }
        }
        for (const auto &pending : pending_)
        {
            active = active || pending.origin.kind != CommandOrigin::Kind::INTERNAL;
        }
        info.idle = active ? std::chrono::milliseconds(0) : ms_since(last_activity_);

        for (const auto &[_, job] : jobs_)
        {
            ++info.jobs[reported_state(job)];
        }
        return info;
    }

    // Async job execution API implementation

    uint64_t PTYSession::start_job(const std::string &command, std::chrono::milliseconds timeout)
    {
        std::string unavailable = unavailable_error();
        if (!unavailable.empty())
        {
            throw std::runtime_error(unavailable);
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
            std::lock_guard<std::mutex> output_lock(output_mutex_);
            // Checked again under the locks on_shell_exit() takes: it either
            // finalizes this job or the job is refused
            unavailable = current_error();
            if (!unavailable.empty())
            {
                throw std::runtime_error(unavailable);
            }
            jobs_[job_id] = job;
            captures_[marker_id] = Capture{};
        }

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' starting job %lu: %s\n", name_.c_str(), job_id, command.c_str());

        // Runs as soon as the shell is free; a write failure marks the job FAILED
        enqueue_command(marker_id, command, {CommandOrigin::Kind::JOB, job_id});

        return job_id;
    }

    JobState PTYSession::reported_state(const Job &job) const
    {
        if (job.state == JobState::RUNNING)
        {
            auto cap = captures_.find(job.marker_id);
            if (cap != captures_.end() && !cap->second.dispatched_at)
            {
                return JobState::QUEUED;
            }
        }
        return job.state;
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
            info.state = reported_state(job);
        }

        return info;
    }

    std::optional<JobOutput> PTYSession::get_job_output(uint64_t job_id, bool partial)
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
            return JobOutput{job.accumulated_output, job.state, job.exit_code};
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
            return JobOutput{std::string(), job.state, std::nullopt};
        }
        return JobOutput{render_capture(cap->second), reported_state(job), std::nullopt};
    }

    bool PTYSession::cancel_job(uint64_t job_id)
    {
        std::lock_guard<std::mutex> lock(jobs_mutex_);
        auto it = jobs_.find(job_id);
        if (it == jobs_.end())
        {
            return false;
        }

        Job &job = it->second;
        if (job.state != JobState::RUNNING)
        {
            return false;
        }

        std::lock_guard<std::mutex> output_lock(output_mutex_);
        auto cap = captures_.find(job.marker_id);
        if (cap != captures_.end() && cap->second.finished)
        {
            return false; // Already done; the scheduler collects its result
        }

        // A queued job is simply dropped: it never reaches the shell. Only the
        // command actually running in the shell is interrupted.
        bool was_queued = remove_pending(job.marker_id);
        if (!was_queued && busy_marker_ == job.marker_id)
        {
            request_termination();
        }

        // Keep what was displayed until now, then drop the capture
        if (cap != captures_.end())
        {
            job.accumulated_output = render_capture(cap->second);
            captures_.erase(cap);
        }
        job.state = JobState::CANCELLED;
        job.end_time = std::chrono::steady_clock::now();
        job.output_ready = true;

        std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
        std::fprintf(stderr, "'%s' cancelled job %lu (%s)\n", name_.c_str(), job_id,
                     was_queued ? "removed from queue" : "interrupted");
        return true;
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
            // An untracked job must not run later
            remove_pending(it->second.marker_id);
            captures_.erase(it->second.marker_id);
        }
        jobs_.erase(it);
        return true;
    }

    void PTYSession::kill_bash_children(int signum)
    {
        // Send signal only to bash's direct children (not bash itself) using
        // /proc/PID/task/PID/children so that bash keeps running for future jobs.
        // Only children in bash's own process group belong to the running
        // command: background jobs (`cmd &`) have their own group and must be
        // left alone, as with Ctrl+C in a real terminal.
        std::string path = "/proc/" + std::to_string(bash_pid_) + "/task/" +
                           std::to_string(bash_pid_) + "/children";
        std::ifstream f(path);
        if (f.is_open())
        {
            pid_t child_pid;
            while (f >> child_pid)
            {
                if (getpgid(child_pid) == bash_pid_)
                {
                    kill(child_pid, signum);
                }
            }
        }
    }

    void PTYSession::scheduler_thread_func()
    {
        while (!stopping_)
        {
            {
                std::unique_lock<std::mutex> lock(output_mutex_);
                scheduler_cv_.wait_for(lock, std::chrono::milliseconds(200),
                                       [this]
                                       {
                                           return stopping_ ||
                                                  (busy_marker_ == 0 && !pending_.empty() &&
                                                   shell_running_);
                                       });
                if (stopping_)
                {
                    break;
                }
                if (exit_handled_)
                {
                    break; // Every job is final, and no other one is accepted
                }
                escalate_termination();
                check_sync();
            }

            dispatch_next();

            std::lock_guard<std::mutex> jobs_lock(jobs_mutex_);

            // Check each running job for completion
            for (auto &[job_id, job] : jobs_)
            {
                if (job.state == JobState::RUNNING)
                {
                    check_job_completion(job);
                }
            }

            // Auto-cleanup jobs completed more than 1 hour ago. A DESYNC or DEAD
            // session keeps them for diagnosis until it is destroyed.
            {
                std::lock_guard<std::mutex> output_lock(output_mutex_);
                if (current_state() != SessionState::ALIVE)
                {
                    continue;
                }
            }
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
            bool failed = cap->second.failed;
            captures_.erase(cap);

            // A non-zero exit status reported by the shell means failure
            job.state = (failed || (job.exit_code && *job.exit_code != 0)) ? JobState::FAILED
                                                                           : JobState::COMPLETED;
            job.end_time = std::chrono::steady_clock::now();
            job.output_ready = true;

            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' job %lu finished (exit code %d)\n", name_.c_str(), job.id,
                         job.exit_code.value_or(-1));
            return;
        }

        // Timeout counts execution time only: a queued job has not started yet
        if (!cap->second.dispatched_at)
        {
            return;
        }
        auto elapsed = std::chrono::steady_clock::now() - *cap->second.dispatched_at;
        if (elapsed >= job.timeout && is_alive()) // else on_shell_exit() finalizes it
        {
            // Stop the command, not just its bookkeeping
            if (busy_marker_ == job.marker_id)
            {
                request_termination();
            }
            job.accumulated_output = render_capture(cap->second);
            captures_.erase(cap);
            job.state = JobState::TIMEOUT;
            job.end_time = std::chrono::steady_clock::now();
            job.output_ready = true;

            std::fprintf(stderr, "[DEBUG] [%s] PTYSession", get_timestamp().c_str());
            std::fprintf(stderr, "'%s' job %lu timed out, interrupting it\n", name_.c_str(),
                         job.id);
        }
    }

} // namespace shelld
