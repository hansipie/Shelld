#include <iostream>
#include <csignal>
#include "Daemon.hpp"

std::unique_ptr<shelld::Daemon> g_daemon;

void signal_handler(int signal) {
    std::cout << "\nReceived signal " << signal << ", shutting down..." << std::endl;
    if (g_daemon) {
        g_daemon->stop();
    }
}

int main(int argc, char* argv[]) {
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    std::string socket_path = "/tmp/shelld.sock";
    if (argc > 1) {
        socket_path = argv[1];
    }

    std::cout << "Starting shelld daemon on " << socket_path << std::endl;

    try {
        g_daemon = std::make_unique<shelld::Daemon>(socket_path);
        g_daemon->run();
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << std::endl;
        return 1;
    }

    return 0;
}
