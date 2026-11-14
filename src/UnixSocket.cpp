#include "UnixSocket.hpp"
#include <stdexcept>
#include <cstring>
#include <cerrno>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

namespace shelld
{

    namespace
    {
        std::runtime_error socket_error(const std::string &what, const std::string &path)
        {
            return std::runtime_error(what + " '" + path + "': " + std::string(strerror(errno)));
        }

        sockaddr_un make_address(const std::string &path)
        {
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
            return addr;
        }
    } // namespace

    UnixSocket::UnixSocket(const std::string &path) : path_(path)
    {
        if (path_.empty() || path_.size() >= sizeof(sockaddr_un::sun_path))
        {
            throw std::runtime_error("Invalid socket path (empty or longer than " +
                                     std::to_string(sizeof(sockaddr_un::sun_path) - 1) +
                                     " bytes): " + path_);
        }

        // Close-on-exec: session shells must not inherit the listener.
        // Non-blocking: the accept loop polls, so accept() must never block.
        fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd_ < 0)
        {
            throw std::runtime_error("Failed to create socket: " + std::string(strerror(errno)));
        }
    }

    UnixSocket::~UnixSocket()
    {
        close();
    }

    UnixSocket::UnixSocket(UnixSocket &&other) noexcept
        : path_(std::move(other.path_)), fd_(other.fd_), owns_path_(other.owns_path_),
          path_dev_(other.path_dev_), path_ino_(other.path_ino_)
    {
        other.fd_ = -1;
        other.owns_path_ = false;
    }

    UnixSocket &UnixSocket::operator=(UnixSocket &&other) noexcept
    {
        if (this != &other)
        {
            close();
            path_ = std::move(other.path_);
            fd_ = other.fd_;
            owns_path_ = other.owns_path_;
            path_dev_ = other.path_dev_;
            path_ino_ = other.path_ino_;
            other.fd_ = -1;
            other.owns_path_ = false;
        }
        return *this;
    }

    void UnixSocket::remove_stale_socket() const
    {
        struct stat st{};
        if (lstat(path_.c_str(), &st) < 0)
        {
            if (errno == ENOENT)
            {
                return; // Nothing there
            }
            throw socket_error("Cannot inspect socket path", path_);
        }

        if (!S_ISSOCK(st.st_mode))
        {
            throw std::runtime_error("Refusing to replace '" + path_ +
                                     "': it exists and is not a socket");
        }

        // A socket file: only replace it if nobody is listening on it
        int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (probe < 0)
        {
            throw std::runtime_error("Failed to create probe socket: " +
                                     std::string(strerror(errno)));
        }
        sockaddr_un addr = make_address(path_);
        int rc = connect(probe, reinterpret_cast<sockaddr *>(&addr), sizeof(addr));
        int connect_errno = errno;
        ::close(probe);

        if (rc == 0)
        {
            throw std::runtime_error("Another daemon is already listening on '" + path_ + "'");
        }
        if (connect_errno != ECONNREFUSED)
        {
            errno = connect_errno;
            throw socket_error("Cannot check whether the existing socket is in use", path_);
        }

        if (unlink(path_.c_str()) < 0 && errno != ENOENT)
        {
            throw socket_error("Cannot remove stale socket", path_);
        }
    }

    void UnixSocket::bind_and_listen(int backlog)
    {
        remove_stale_socket();

        sockaddr_un addr = make_address(path_);

        // Create the socket file owner-only. umask is process-wide: this runs
        // before any session or client thread exists. The chmod below enforces
        // the mode whatever the umask, and happens before listen(), so no client
        // can connect while the file is more permissive.
        mode_t old_umask = umask(0077);
        int rc = bind(fd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr));
        int bind_errno = errno;
        umask(old_umask);
        if (rc < 0)
        {
            errno = bind_errno;
            throw socket_error("Failed to bind socket", path_);
        }

        struct stat st{};
        if (lstat(path_.c_str(), &st) == 0)
        {
            owns_path_ = true;
            path_dev_ = st.st_dev;
            path_ino_ = st.st_ino;
        }

        if (chmod(path_.c_str(), S_IRUSR | S_IWUSR) < 0)
        {
            auto error = socket_error("Failed to restrict socket permissions", path_);
            close();
            throw error;
        }

        if (listen(fd_, backlog) < 0)
        {
            auto error = socket_error("Failed to listen on socket", path_);
            close();
            throw error;
        }
    }

    int UnixSocket::accept_client()
    {
        return accept4(fd_, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
    }

    void UnixSocket::close()
    {
        if (fd_ >= 0)
        {
            ::close(fd_);
            fd_ = -1;
        }

        // Remove the socket file only if it is still the one we created: another
        // instance may have replaced it since.
        if (owns_path_)
        {
            struct stat st{};
            if (lstat(path_.c_str(), &st) == 0 && S_ISSOCK(st.st_mode) && st.st_dev == path_dev_ &&
                st.st_ino == path_ino_)
            {
                unlink(path_.c_str());
            }
            owns_path_ = false;
        }
    }

} // namespace shelld
