#include <iostream>
#include <csignal>
#include <cerrno>
#include <cstring>
#include <memory>
#include <unistd.h>
#include <sys/wait.h>
#include "Daemon.hpp"
#include "Version.hpp"

namespace
{
    // Write end of the daemon's wake pipe, or -1 when no daemon is running
    volatile sig_atomic_t g_stop_fd = -1;

    extern "C" void termination_handler(int signal_number)
    {
        // Async-signal-safe only: hand the signal to Daemon::run(), which logs
        // it and shuts down from normal thread context.
        int saved_errno = errno;
        int fd = g_stop_fd;
        if (fd >= 0)
        {
            unsigned char byte = static_cast<unsigned char>(signal_number);
            ssize_t ignored = write(fd, &byte, 1);
            (void)ignored;
        }
        errno = saved_errno;
    }

    extern "C" void sigchld_handler(int)
    {
        // Reap zombie child processes
        int saved_errno = errno;
        while (waitpid(-1, nullptr, WNOHANG) > 0)
        {
            // Continue reaping
        }
        errno = saved_errno;
    }

    void install_handler(int signal_number, void (*handler)(int), int flags)
    {
        struct sigaction sa{};
        sa.sa_handler = handler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = flags;
        if (sigaction(signal_number, &sa, nullptr) < 0)
        {
            std::cerr << "Warning: Failed to set handler for signal " << signal_number << ": "
                      << strerror(errno) << std::endl;
        }
    }
} // namespace

int main(int argc, char *argv[])
{
    if (argc > 1 && (std::strcmp(argv[1], "--version") == 0 || std::strcmp(argv[1], "-V") == 0))
    {
        std::cout << shelld::version_string() << std::endl;
        return 0;
    }

    // Graceful shutdown on SIGINT/SIGTERM
    install_handler(SIGINT, termination_handler, SA_RESTART);
    install_handler(SIGTERM, termination_handler, SA_RESTART);

    // Ignore SIGPIPE to prevent daemon termination when writing to closed sockets.
    // Session shells restore the default disposition before exec.
    std::signal(SIGPIPE, SIG_IGN);

    // Reap zombie processes
    install_handler(SIGCHLD, sigchld_handler, SA_RESTART | SA_NOCLDSTOP);

    std::string socket_path = "/tmp/shelld.sock";
    bool legacy_replies = false;
    bool have_path = false;
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--legacy-replies") == 0)
        {
            legacy_replies = true;
        }
        else if (argv[i][0] != '-' && !have_path)
        {
            socket_path = argv[i];
            have_path = true;
        }
        else
        {
            std::cerr << "Usage: shelld [--legacy-replies] [SOCKET_PATH]\n"
                         "       shelld --version\n";
            return 2;
        }
    }

    std::cout << "Starting " << shelld::version_string() << " (PTY mode) on " << socket_path
              << std::endl;
    if (legacy_replies)
    {
        std::cout << "EXEC and JOB_OUTPUT use the legacy reply format (deprecated, will be "
                     "removed in the next release)"
                  << std::endl;
    }

    int exit_code = 0;
    std::unique_ptr<shelld::Daemon> daemon;
    try
    {
        daemon = std::make_unique<shelld::Daemon>(socket_path, legacy_replies);
        g_stop_fd = daemon->stop_notify_fd();
        daemon->run();
    }
    catch (const std::exception &e)
    {
        std::cerr << "Error: " << e.what() << std::endl;
        exit_code = 1;
    }

    // Detach the signal handler from the daemon before destroying it
    g_stop_fd = -1;
    daemon.reset();
    return exit_code;
}
