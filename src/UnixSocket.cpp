#include "UnixSocket.hpp"
#include <stdexcept>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

namespace shelld
{

    UnixSocket::UnixSocket(const std::string &path) : path_(path)
    {
        // Supprimer le socket existant
        unlink(path_.c_str());

        fd_ = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd_ < 0)
        {
            throw std::runtime_error("Failed to create socket: " + std::string(strerror(errno)));
        }
    }

    UnixSocket::~UnixSocket()
    {
        // RAII: nettoyage automatique (équivalent de Drop en Rust)
        close();
    }

    UnixSocket::UnixSocket(UnixSocket &&other) noexcept
        : path_(std::move(other.path_)), fd_(other.fd_)
    {
        other.fd_ = -1; // Invalider l'ancien
    }

    UnixSocket &UnixSocket::operator=(UnixSocket &&other) noexcept
    {
        if (this != &other)
        {
            close();
            path_ = std::move(other.path_);
            fd_ = other.fd_;
            other.fd_ = -1;
        }
        return *this;
    }

    void UnixSocket::bind_and_listen(int backlog)
    {
        struct sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        strncpy(addr.sun_path, path_.c_str(), sizeof(addr.sun_path) - 1);

        if (bind(fd_, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0)
        {
            throw std::runtime_error("Failed to bind socket: " + std::string(strerror(errno)));
        }

        if (listen(fd_, backlog) < 0)
        {
            throw std::runtime_error("Failed to listen: " + std::string(strerror(errno)));
        }
    }

    int UnixSocket::accept_client()
    {
        struct sockaddr_un client_addr{};
        socklen_t client_len = sizeof(client_addr);

        return accept(fd_, reinterpret_cast<struct sockaddr *>(&client_addr), &client_len);
    }

    void UnixSocket::close()
    {
        if (fd_ >= 0)
        {
            ::close(fd_);
            unlink(path_.c_str());
            fd_ = -1;
        }
    }

} // namespace shelld
