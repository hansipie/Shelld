#pragma once

#include <string>
#include <sys/types.h>

namespace shelld
{

    /// RAII wrapper around a listening Unix socket.
    ///
    /// The socket file is claimed only by bind_and_listen(): an existing path is
    /// replaced only when it is a stale socket nobody listens on. The file is
    /// created owner-only (0600) and removed on close() only if it is still the
    /// one this instance created.
    class UnixSocket
    {
    public:
        explicit UnixSocket(const std::string &path);
        ~UnixSocket();

        // Non-copyable, movable
        UnixSocket(const UnixSocket &) = delete;
        UnixSocket &operator=(const UnixSocket &) = delete;
        UnixSocket(UnixSocket &&other) noexcept;
        UnixSocket &operator=(UnixSocket &&other) noexcept;

        /// Claims the path, binds and listens. Throws std::runtime_error when the
        /// path is not usable (not a socket, another instance is listening...).
        void bind_and_listen(int backlog = 10);

        /// Accepts one pending client. The returned descriptor is non-blocking and
        /// close-on-exec. Returns -1 with errno set when no client could be accepted.
        int accept_client();

        void close();

        int fd() const { return fd_; }

    private:
        /// Removes a stale socket left at path_; throws if the path is in use or
        /// is not a socket.
        void remove_stale_socket() const;

        std::string path_;
        int fd_{-1};

        // Identity of the socket file this instance created (for safe cleanup)
        bool owns_path_{false};
        dev_t path_dev_{0};
        ino_t path_ino_{0};
    };

} // namespace shelld
