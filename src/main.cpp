#include <iostream>
#include <csignal>
#include <cerrno>
#include <cstring>
#include <sys/wait.h>
#include "Daemon.hpp"
#include "Version.hpp"

std::unique_ptr<shelld::Daemon> g_daemon;

void signal_handler(int signal)
{
    std::cout << "\nReceived signal " << signal << ", shutting down..." << std::endl;
    if (g_daemon)
    {
        g_daemon->stop();
    }
}

void sigchld_handler(int)
{
    // Reap zombie child processes
    int saved_errno = errno;
    while (waitpid(-1, nullptr, WNOHANG) > 0)
    {
        // Continue reaping
    }
    errno = saved_errno;
}

int main(int argc, char *argv[])
{
    if (argc > 1 && (std::strcmp(argv[1], "--version") == 0 || std::strcmp(argv[1], "-V") == 0))
    {
        std::cout << shelld::version_string() << std::endl;
        return 0;
    }

    // Setup signal handlers for graceful shutdown
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    // Ignore SIGPIPE to prevent daemon termination when writing to closed sockets
    // This is critical: when a client disconnects before we send a response,
    // write() would trigger SIGPIPE and kill the entire daemon process.
    // With SIG_IGN, write() will return -1 with errno=EPIPE instead.
    std::signal(SIGPIPE, SIG_IGN);

    // Setup SIGCHLD handler to reap zombie processes
    struct sigaction sa;
    sa.sa_handler = sigchld_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    if (sigaction(SIGCHLD, &sa, nullptr) < 0)
    {
        std::cerr << "Warning: Failed to set SIGCHLD handler" << std::endl;
    }

    std::string socket_path = "/tmp/shelld.sock";
    if (argc > 1)
    {
        socket_path = argv[1];
    }

    std::cout << "Starting " << shelld::version_string() << " (PTY mode) on " << socket_path
              << std::endl;

    try
    {
        g_daemon = std::make_unique<shelld::Daemon>(socket_path);
        g_daemon->run();
    }
    catch (const std::exception &e)
    {
        std::cerr << "Error: " << e.what() << std::endl;
        return 1;
    }

    return 0;
}
