#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include <ghostty/vt.h>

namespace shelld
{

    /// RAII wrapper around a libghostty-vt terminal.
    ///
    /// A VirtualTerminal interprets raw PTY output (escape sequences, cursor
    /// movement, carriage returns, alternate screen...) and keeps the resulting
    /// screen state, so that what we return to clients is what a real terminal
    /// would display instead of a regex-stripped byte stream.
    ///
    /// Not thread-safe: callers must serialize access.
    class VirtualTerminal
    {
    public:
        struct CursorPosition
        {
            uint16_t x;
            uint16_t y;
        };

        /// Creates a terminal of the given size.
        /// @param scrollback_max_bytes Upper bound for scrollback memory
        ///        (page-granular estimate, see libghostty-vt docs)
        /// Throws std::runtime_error on failure.
        VirtualTerminal(uint16_t cols, uint16_t rows, size_t scrollback_max_bytes);
        ~VirtualTerminal();

        VirtualTerminal(const VirtualTerminal &) = delete;
        VirtualTerminal &operator=(const VirtualTerminal &) = delete;

        /// Feeds raw bytes to the VT parser.
        void write(const uint8_t *data, size_t len);

        /// Feeds bytes until (and including) the byte that ends an OSC string.
        /// @return number of bytes consumed; `osc_ended` tells whether an OSC
        ///         string ended on the last consumed byte.
        size_t write_until_osc_end(const uint8_t *data, size_t len, bool &osc_ended);

        /// Resizes the terminal (reflows the primary screen).
        bool resize(uint16_t cols, uint16_t rows);

        /// Renders the whole active screen, scrollback included, as plain text.
        /// Soft-wrapped lines are joined back together.
        std::string render_all_plain() const;

        /// Renders only the visible viewport as plain text, one line per row.
        std::string render_viewport_plain() const;

        /// Working directory reported through OSC 7 (raw value, may be a URI).
        std::string raw_pwd() const;

        bool alternate_screen_active() const;
        CursorPosition cursor() const;
        uint16_t cols() const { return cols_; }
        uint16_t rows() const { return rows_; }

        /// Sets a terminal option (callbacks, userdata...). See ghostty_terminal_set().
        bool set_option(GhosttyTerminalOption option, const void *value);

        GhosttyTerminal handle() const { return terminal_; }

    private:
        std::string render(const GhosttySelection *selection, bool unwrap) const;

        GhosttyTerminal terminal_{nullptr};
        uint16_t cols_;
        uint16_t rows_;
    };

    /// Decodes a `file://host/path` URI (as sent by OSC 7) into a local path.
    /// Plain paths are returned unchanged.
    std::string decode_file_uri(const std::string &uri);

} // namespace shelld
