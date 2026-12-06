// shelld-cli - friendly command-line client for the shelld daemon.
//
// Wraps the raw text protocol (CREATE, EXEC, EXEC_ASYNC, JOB_*...) behind
// short subcommands, so users don't need `echo ... | nc -U ...`.

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{

    constexpr size_t kMaxRequest = 64 * 1024; // daemon limit (MAX_REQUEST_BYTES), newline included

    std::string g_socket_path;

    /// RAII wrapper for a client socket file descriptor.
    class Fd
    {
    public:
        explicit Fd(int fd) : fd_(fd) {}
        ~Fd()
        {
            if (fd_ >= 0)
                ::close(fd_);
        }
        Fd(const Fd &) = delete;
        Fd &operator=(const Fd &) = delete;
        int get() const { return fd_; }

    private:
        int fd_;
    };

    struct ConnectError : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    /// Send one request line to the daemon and return its full response.
    std::string request(const std::string &line)
    {
        if (line.size() + 1 > kMaxRequest)
        {
            throw std::runtime_error("request too long (max " + std::to_string(kMaxRequest - 1) +
                                     " bytes)");
        }
        if (line.find('\n') != std::string::npos)
        {
            throw std::runtime_error("multi-line commands are not supported (one request = one "
                                     "line); write them to a script file and run it");
        }

        Fd fd(::socket(AF_UNIX, SOCK_STREAM, 0));
        if (fd.get() < 0)
        {
            throw std::runtime_error(std::string("socket(): ") + std::strerror(errno));
        }

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (g_socket_path.size() >= sizeof(addr.sun_path))
        {
            throw std::runtime_error("socket path too long: " + g_socket_path);
        }
        std::strncpy(addr.sun_path, g_socket_path.c_str(), sizeof(addr.sun_path) - 1);

        if (::connect(fd.get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0)
        {
            throw ConnectError("cannot connect to " + g_socket_path + " (" + std::strerror(errno) +
                               ")\nIs the daemon running? Start it with: shelld " + g_socket_path);
        }

        std::string payload = line + "\n";
        const char *p = payload.data();
        size_t left = payload.size();
        while (left > 0)
        {
            ssize_t n = ::write(fd.get(), p, left);
            if (n < 0)
            {
                if (errno == EINTR)
                    continue;
                throw std::runtime_error(std::string("write(): ") + std::strerror(errno));
            }
            p += n;
            left -= static_cast<size_t>(n);
        }

        std::string response;
        char buf[4096];
        for (;;)
        {
            ssize_t n = ::read(fd.get(), buf, sizeof(buf));
            if (n < 0)
            {
                if (errno == EINTR)
                    continue;
                throw std::runtime_error(std::string("read(): ") + std::strerror(errno));
            }
            if (n == 0)
                break;
            response.append(buf, static_cast<size_t>(n));
        }
        return response;
    }

    bool is_error(const std::string &resp)
    {
        return resp.rfind("ERROR:", 0) == 0;
    }

    /// Normalize daemon output: the daemon already renders it through a terminal
    /// emulator, so only stray carriage returns and trailing blank lines are
    /// dropped (leading blank lines are real output).
    std::string clean(const std::string &raw)
    {
        std::string s;
        s.reserve(raw.size());
        for (char c : raw)
            if (c != '\r')
                s += c;
        auto e = s.find_last_not_of('\n');
        if (e == std::string::npos)
            return "";
        return s.substr(0, e + 1);
    }

    /// Print a response; errors go to stderr. Returns the exit code.
    int emit(const std::string &resp)
    {
        std::string out = clean(resp);
        if (is_error(out))
        {
            std::cerr << out << '\n';
            return 1;
        }
        if (!out.empty())
            std::cout << out << '\n';
        return 0;
    }

    /// Job states that are not final
    bool is_unfinished(const std::string &state)
    {
        return state == "QUEUED" || state == "RUNNING";
    }

    /// A command reply (EXEC, JOB_OUTPUT): "OK [state=S] exit_code=<N|?> bytes=<B>\n"
    /// followed by B bytes of output. A daemon started with --legacy-replies
    /// sends the bare output instead; it is then taken as is (legacy = true).
    struct CommandReply
    {
        std::string output;
        std::string state; // JOB_OUTPUT only
        std::optional<int> exit_code;
        bool legacy{false};
    };

    /// Parses a command reply. Returns nullopt for an ERROR: reply.
    std::optional<CommandReply> parse_command_reply(const std::string &resp)
    {
        if (is_error(resp))
            return std::nullopt;

        CommandReply reply;
        auto eol = resp.find('\n');
        if (resp.rfind("OK ", 0) == 0 && eol != std::string::npos)
        {
            std::istringstream header(resp.substr(3, eol - 3));
            std::optional<size_t> bytes;
            std::string field;
            while (header >> field)
            {
                auto eq = field.find('=');
                if (eq == std::string::npos)
                    continue;
                std::string key = field.substr(0, eq), value = field.substr(eq + 1);
                try
                {
                    if (key == "state")
                        reply.state = value;
                    else if (key == "exit_code" && value != "?")
                        reply.exit_code = std::stoi(value);
                    else if (key == "bytes")
                        bytes = std::stoull(value);
                }
                catch (...)
                {
                    bytes.reset();
                    break;
                }
            }
            if (bytes)
            {
                reply.output = resp.substr(eol + 1, *bytes);
                return reply;
            }
        }

        reply.output = resp;
        reply.exit_code.reset();
        reply.state.clear();
        reply.legacy = true;
        return reply;
    }

    /// Print a command reply's output (errors go to stderr). Returns the
    /// command's exit code: 0 for a legacy reply (it carries none), 1 if the
    /// daemon could not tell it.
    int emit_command(const std::string &resp)
    {
        auto reply = parse_command_reply(resp);
        if (!reply)
            return emit(resp);
        std::string out = clean(reply->output);
        if (!out.empty())
            std::cout << out << '\n';
        if (reply->legacy)
            return 0;
        if (!reply->exit_code)
        {
            std::cerr << "[exit code unknown]\n";
            return 1;
        }
        return *reply->exit_code & 0xff;
    }

    std::string join(const std::vector<std::string> &v, size_t from)
    {
        std::string out;
        for (size_t i = from; i < v.size(); ++i)
        {
            if (i > from)
                out += ' ';
            out += v[i];
        }
        return out;
    }

    std::optional<uint64_t> parse_job_id(const std::string &resp)
    {
        // "OK: Job 42"
        auto pos = resp.find("Job ");
        if (pos == std::string::npos)
            return std::nullopt;
        try
        {
            return std::stoull(resp.substr(pos + 4));
        }
        catch (...)
        {
            return std::nullopt;
        }
    }

    std::string first_word(const std::string &s)
    {
        std::istringstream iss(s);
        std::string w;
        iss >> w;
        return w;
    }

    std::vector<std::string> split_lines(const std::string &s)
    {
        std::vector<std::string> lines;
        if (s.empty())
            return lines;
        size_t start = 0;
        for (;;)
        {
            auto nl = s.find('\n', start);
            if (nl == std::string::npos)
            {
                lines.push_back(s.substr(start));
                return lines;
            }
            lines.push_back(s.substr(start, nl - start));
            start = nl + 1;
        }
    }

    /// Number of lines the job's scrollback dropped from the top between two
    /// snapshots (it keeps ~16 MiB): the smallest d such that the old lines
    /// from d on start the new snapshot. The last old line may have been
    /// rewritten since, so it is not compared. 0 if no shift fits.
    size_t dropped_lines(const std::vector<std::string> &old, const std::vector<std::string> &now)
    {
        // The 16 MiB scrollback holds thousands of 120-column rows: below this
        // size, a changed first line is a rewrite, not a drop.
        constexpr size_t kMinLinesForDrop = 1000;
        if (old.size() < kMinLinesForDrop || now.empty() || old[0] == now[0])
            return 0;
        size_t candidates = 0;
        for (size_t d = 1; d < old.size() && candidates < 64; ++d)
        {
            if (old[d] != now[0])
                continue;
            ++candidates;
            size_t n = std::min(old.size() - d, now.size());
            bool match = true;
            for (size_t i = 1; i < n && match; ++i)
                match = d + i == old.size() - 1 || old[d + i] == now[i];
            if (match)
                return d;
        }
        return 0;
    }

    /// Poll a job, printing its output as it changes. The daemon returns a
    /// snapshot of the job's terminal, not an append-only log, so snapshots are
    /// compared line by line: a new line is printed, and so is a line rewritten
    /// in place (a progress bar shows its successive states, one per poll).
    /// Returns 0 if COMPLETED, the job's exit code if it FAILED with a known
    /// one, else 1.
    int follow(const std::string &session, const std::string &job, double interval_s)
    {
        std::vector<std::string> shown; // Last snapshot, line by line
        std::string state;
        std::optional<int> exit_code;
        for (;;)
        {
            std::string status = request("JOB_STATUS " + session + " " + job);
            if (is_error(status))
            {
                std::cerr << status;
                return 1;
            }
            state = first_word(status);

            auto reply =
                parse_command_reply(request("JOB_OUTPUT " + session + " " + job + " partial"));
            if (reply)
            {
                // The output reply carries the state it was rendered in, which
                // may be more recent than JOB_STATUS's.
                if (!reply->state.empty())
                    state = reply->state;
                exit_code = reply->exit_code;
                std::vector<std::string> lines = split_lines(clean(reply->output));
                size_t dropped = dropped_lines(shown, lines);
                for (size_t i = 0; i < lines.size(); ++i)
                {
                    size_t old = i + dropped;
                    if (old >= shown.size() || shown[old] != lines[i])
                        std::cout << lines[i] << '\n';
                }
                std::cout << std::flush;
                shown = std::move(lines);
            }

            if (!is_unfinished(state))
                break;
            std::this_thread::sleep_for(std::chrono::duration<double>(interval_s));
        }

        if (state != "COMPLETED")
        {
            std::cerr << "[job " << job << " " << state;
            if (exit_code)
                std::cerr << " exit_code=" << *exit_code;
            std::cerr << "]\n";
            return state == "FAILED" && exit_code && *exit_code != 0 ? *exit_code & 0xff : 1;
        }
        return 0;
    }

    void usage(std::ostream &os)
    {
        os << "Usage: shelld-cli [-s SOCKET] <command> [args...]\n"
              "\n"
              "Sessions:\n"
              "  ls                          List sessions\n"
              "  new <session>               Create a session\n"
              "  rm <session>                Destroy a session\n"
              "  info <session>              Show state, cwd, activity and job counts\n"
              "  shell <session>             Interactive prompt (creates the session if needed)\n"
              "\n"
              "Running commands:\n"
              "  run <session> <cmd...>      Run a command, print its output, exit with its\n"
              "                              exit code (30s max)\n"
              "  bg <session> <cmd...>       Start a background job, print its ID\n"
              "  stream <session> <cmd...>   Start a job and stream its output until it ends\n"
              "                              (a line rewritten in place is printed again)\n"
              "  env <session> <KEY> <VAL>   Set an environment variable\n"
              "  int <session>               Send Ctrl-C to the session\n"
              "\n"
              "Jobs:\n"
              "  jobs <session>              List jobs\n"
              "  status <session> <id>       Show job state\n"
              "  output <session> <id>       Print job output (partial if still running)\n"
              "  follow <session> <id>       Stream job output until it ends\n"
              "  cancel <session> <id>       Cancel a job\n"
              "  clean <session> <id>        Forget a finished job\n"
              "\n"
              "Daemon:\n"
              "  stop                        Stop the daemon\n"
              "  raw <line...>               Send a raw protocol line\n"
              "\n"
              "Socket: -s PATH, else $SHELLD_SOCKET, else /tmp/shelld.sock\n"
              "Quote commands that use pipes, ;, && or redirections:\n"
              "  shelld-cli run dev 'ls | wc -l'\n";
    }

    void shell_help()
    {
        std::cout << "Type a shell command to run it (30s max). Built-ins:\n"
                     "  :bg <cmd>     run in background      :jobs         list jobs\n"
                     "  :follow <id>  stream a job's output  :cancel <id>  cancel a job\n"
                     "  :stream <cmd> run long command, streaming its output\n"
                     "  :int          send Ctrl-C            :info         session state\n"
                     "  :help         this help\n"
                     "  :quit         leave (session keeps running; Ctrl-D works too)\n";
    }

    int interactive(const std::string &session)
    {
        std::string created = request("CREATE " + session);
        if (is_error(created) && created.find("exists") == std::string::npos)
        {
            std::cerr << created;
            return 1;
        }

        const bool tty = ::isatty(STDIN_FILENO);
        if (tty)
        {
            std::cout << "Connected to session '" << session
                      << "'. Type :help for help, :quit to leave.\n";
        }

        std::string line;
        for (;;)
        {
            if (tty)
                std::cout << session << "> " << std::flush;
            if (!std::getline(std::cin, line))
            {
                if (tty)
                    std::cout << '\n';
                break;
            }
            auto start = line.find_first_not_of(" \t");
            if (start == std::string::npos)
                continue;
            line = line.substr(start);

            try
            {
                if (line[0] != ':')
                {
                    int code = emit_command(request("EXEC " + session + " " + line));
                    if (code != 0)
                        std::cerr << "[exit " << code << "]\n";
                    continue;
                }
                std::istringstream iss(line);
                std::string cmd, rest;
                iss >> cmd;
                std::getline(iss, rest);
                auto rs = rest.find_first_not_of(" \t");
                rest = rs == std::string::npos ? "" : rest.substr(rs);

                if (cmd == ":quit" || cmd == ":q" || cmd == ":exit")
                    break;
                else if (cmd == ":help" || cmd == ":h")
                    shell_help();
                else if (cmd == ":jobs")
                    emit(request("JOB_LIST " + session));
                else if (cmd == ":info")
                    emit(request("INFO " + session));
                else if (cmd == ":int")
                    emit(request("INTERRUPT " + session));
                else if (cmd == ":cancel" && !rest.empty())
                    emit(request("JOB_CANCEL " + session + " " + rest));
                else if (cmd == ":follow" && !rest.empty())
                    follow(session, rest, 0.5);
                else if ((cmd == ":bg" || cmd == ":stream") && !rest.empty())
                {
                    std::string resp = request("EXEC_ASYNC " + session + " " + rest);
                    auto id = parse_job_id(resp);
                    if (!id)
                    {
                        emit(resp);
                        continue;
                    }
                    if (cmd == ":bg")
                        std::cout << "job " << *id << " started\n";
                    else
                        follow(session, std::to_string(*id), 0.5);
                }
                else
                    std::cerr << "Unknown or incomplete built-in: " << line << " (try :help)\n";
            }
            catch (const ConnectError &e)
            {
                std::cerr << "shelld-cli: " << e.what() << '\n';
                return 1;
            }
            catch (const std::exception &e)
            {
                std::cerr << "shelld-cli: " << e.what() << '\n';
            }
        }
        return 0;
    }

    int run(std::vector<std::string> args)
    {
        if (args.empty())
        {
            usage(std::cerr);
            return 2;
        }
        const std::string cmd = args[0];

        auto need = [&](size_t n)
        {
            if (args.size() < n)
            {
                std::cerr << "shelld-cli " << cmd << ": missing argument(s)\n\n";
                usage(std::cerr);
                return false;
            }
            return true;
        };

        if (cmd == "help" || cmd == "-h" || cmd == "--help")
        {
            usage(std::cout);
            return 0;
        }

        static const std::vector<std::string> known = {
            "ls",      "list",   "stop",   "raw",  "new",    "create",    "rm",
            "destroy", "shell",  "sh",     "jobs", "int",    "interrupt", "run",
            "exec",    "bg",     "stream", "env",  "setenv", "status",    "output",
            "follow",  "cancel", "clean",  "info"};
        if (std::find(known.begin(), known.end(), cmd) == known.end())
        {
            std::cerr << "shelld-cli: unknown command '" << cmd << "'\n\n";
            usage(std::cerr);
            return 2;
        }
        if (cmd == "ls" || cmd == "list")
            return emit(request("LIST"));
        if (cmd == "stop")
            return emit(request("EXIT"));
        if (cmd == "raw")
        {
            if (!need(2))
                return 2;
            return emit(request(join(args, 1)));
        }

        if (!need(2))
            return 2;
        const std::string &s = args[1];

        if (cmd == "new" || cmd == "create")
            return emit(request("CREATE " + s));
        if (cmd == "rm" || cmd == "destroy")
            return emit(request("DESTROY " + s));
        if (cmd == "shell" || cmd == "sh")
            return interactive(s);
        if (cmd == "info")
            return emit(request("INFO " + s));
        if (cmd == "jobs")
            return emit(request("JOB_LIST " + s));
        if (cmd == "int" || cmd == "interrupt")
            return emit(request("INTERRUPT " + s));

        if (cmd == "run" || cmd == "exec")
        {
            if (!need(3))
                return 2;
            return emit_command(request("EXEC " + s + " " + join(args, 2)));
        }
        if (cmd == "bg" || cmd == "stream")
        {
            if (!need(3))
                return 2;
            std::string resp = request("EXEC_ASYNC " + s + " " + join(args, 2));
            auto id = parse_job_id(resp);
            if (!id)
                return emit(resp);
            if (cmd == "bg")
            {
                std::cout << *id << '\n';
                return 0;
            }
            return follow(s, std::to_string(*id), 0.5);
        }
        if (cmd == "env" || cmd == "setenv")
        {
            if (!need(4))
                return 2;
            return emit(request("SETENV " + s + " " + args[2] + " " + join(args, 3)));
        }

        if (!need(3))
            return 2;
        const std::string &id = args[2];
        if (cmd == "status")
            return emit(request("JOB_STATUS " + s + " " + id));
        if (cmd == "output")
        {
            std::string st = first_word(request("JOB_STATUS " + s + " " + id));
            std::string resp =
                request("JOB_OUTPUT " + s + " " + id + (is_unfinished(st) ? " partial" : ""));
            auto reply = parse_command_reply(resp);
            if (!reply)
                return emit(resp);
            // Printed as is: output that starts with ERROR: is not an error
            std::string out = clean(reply->output);
            if (!out.empty())
                std::cout << out << '\n';
            return 0;
        }
        if (cmd == "follow")
            return follow(s, id, 0.5);
        if (cmd == "cancel")
            return emit(request("JOB_CANCEL " + s + " " + id));
        if (cmd == "clean")
            return emit(request("JOB_CLEANUP " + s + " " + id));

        std::cerr << "shelld-cli: unknown command '" << cmd << "'\n\n";
        usage(std::cerr);
        return 2;
    }

} // namespace

int main(int argc, char **argv)
{
    std::vector<std::string> args(argv + 1, argv + argc);

    const char *env = std::getenv("SHELLD_SOCKET");
    g_socket_path = env && *env ? env : "/tmp/shelld.sock";
    if (args.size() >= 2 && (args[0] == "-s" || args[0] == "--socket"))
    {
        g_socket_path = args[1];
        args.erase(args.begin(), args.begin() + 2);
    }

    try
    {
        return run(args);
    }
    catch (const std::exception &e)
    {
        std::cerr << "shelld-cli: " << e.what() << '\n';
        return 1;
    }
}
