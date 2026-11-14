#pragma once

#include <string>

namespace shelld
{

    /// Wrapper RAII pour socket Unix
    /// En Rust, cela serait implémenté via Drop trait
    class UnixSocket
    {
    public:
        explicit UnixSocket(const std::string &path);
        ~UnixSocket(); // Équivalent de impl Drop

        // Non-copiable, déplaçable uniquement
        UnixSocket(const UnixSocket &) = delete;
        UnixSocket &operator=(const UnixSocket &) = delete;
        UnixSocket(UnixSocket &&other) noexcept;
        UnixSocket &operator=(UnixSocket &&other) noexcept;

        void bind_and_listen(int backlog = 10);
        int accept_client();
        void close();

        int fd() const { return fd_; }

    private:
        std::string path_;
        int fd_{-1};
    };

} // namespace shelld
