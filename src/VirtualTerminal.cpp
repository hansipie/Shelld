#include "VirtualTerminal.hpp"

#include <stdexcept>

namespace shelld
{

    VirtualTerminal::VirtualTerminal(uint16_t cols, uint16_t rows, size_t scrollback_max_bytes)
        : cols_(cols), rows_(rows)
    {
        if (ghostty_terminal_new(nullptr, &terminal_, cols, rows) != GHOSTTY_SUCCESS)
        {
            throw std::runtime_error("ghostty_terminal_new failed");
        }
        ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES,
                             &scrollback_max_bytes);
    }

    VirtualTerminal::~VirtualTerminal()
    {
        ghostty_terminal_free(terminal_);
    }

    void VirtualTerminal::write(const uint8_t *data, size_t len)
    {
        ghostty_terminal_vt_write(terminal_, data, len);
    }

    size_t VirtualTerminal::write_until_osc_end(const uint8_t *data, size_t len, bool &osc_ended)
    {
        GhosttyTerminalWriteStop stop = GHOSTTY_INIT_SIZED(GhosttyTerminalWriteStop);
        GhosttyResult result = ghostty_terminal_vt_write_until(
            terminal_, data, len, GHOSTTY_TERMINAL_BOUNDARY_OSC_END, &stop);

        if (result == GHOSTTY_SUCCESS)
        {
            osc_ended = (stop.reached & GHOSTTY_TERMINAL_BOUNDARY_OSC_END) != 0;
            return stop.consumed;
        }
        osc_ended = false;
        if (result == GHOSTTY_NO_VALUE)
        {
            return stop.consumed; // Everything consumed, no boundary reached
        }
        // Invalid arguments: fall back to a plain write so no byte is lost
        ghostty_terminal_vt_write(terminal_, data, len);
        return len;
    }

    bool VirtualTerminal::resize(uint16_t cols, uint16_t rows)
    {
        if (cols == 0 || rows == 0)
        {
            return false;
        }
        if (ghostty_terminal_resize(terminal_, cols, rows, 0, 0) != GHOSTTY_SUCCESS)
        {
            return false;
        }
        cols_ = cols;
        rows_ = rows;
        return true;
    }

    std::string VirtualTerminal::render(const GhosttySelection *selection, bool unwrap) const
    {
        GhosttyFormatter formatter = nullptr;
        if (ghostty_formatter_terminal_new(nullptr, &formatter, terminal_) != GHOSTTY_SUCCESS)
        {
            return {};
        }

        ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_UNWRAP, &unwrap);
        if (selection != nullptr)
        {
            ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_SELECTION, selection);
        }

        uint8_t *buf = nullptr;
        size_t len = 0;
        std::string out;
        if (ghostty_formatter_format_alloc(formatter, nullptr, &buf, &len) == GHOSTTY_SUCCESS &&
            buf != nullptr)
        {
            out.assign(reinterpret_cast<const char *>(buf), len);
        }
        ghostty_free(nullptr, buf, len);
        ghostty_formatter_free(formatter);
        return out;
    }

    std::string VirtualTerminal::render_all_plain() const
    {
        return render(nullptr, true);
    }

    std::string VirtualTerminal::render_viewport_plain() const
    {
        GhosttyPoint top{};
        top.tag = GHOSTTY_POINT_TAG_VIEWPORT;
        top.value.coordinate.x = 0;
        top.value.coordinate.y = 0;

        GhosttyPoint bottom{};
        bottom.tag = GHOSTTY_POINT_TAG_VIEWPORT;
        bottom.value.coordinate.x = static_cast<uint16_t>(cols_ - 1);
        bottom.value.coordinate.y = static_cast<uint32_t>(rows_ - 1);

        GhosttySelection selection{};
        selection.rectangle = false;
        if (ghostty_terminal_grid_ref(terminal_, top, &selection.start) != GHOSTTY_SUCCESS ||
            ghostty_terminal_grid_ref(terminal_, bottom, &selection.end) != GHOSTTY_SUCCESS)
        {
            return {};
        }
        return render(&selection, false);
    }

    std::string VirtualTerminal::raw_pwd() const
    {
        GhosttyString pwd{};
        if (ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_PWD, &pwd) != GHOSTTY_SUCCESS ||
            pwd.ptr == nullptr)
        {
            return {};
        }
        return std::string(reinterpret_cast<const char *>(pwd.ptr), pwd.len);
    }

    bool VirtualTerminal::alternate_screen_active() const
    {
        GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
        ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen);
        return screen == GHOSTTY_TERMINAL_SCREEN_ALTERNATE;
    }

    VirtualTerminal::CursorPosition VirtualTerminal::cursor() const
    {
        CursorPosition pos{0, 0};
        ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_CURSOR_X, &pos.x);
        ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_CURSOR_Y, &pos.y);
        return pos;
    }

    bool VirtualTerminal::set_option(GhosttyTerminalOption option, const void *value)
    {
        return ghostty_terminal_set(terminal_, option, value) == GHOSTTY_SUCCESS;
    }

    namespace
    {

        int hex_value(char c)
        {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'a' && c <= 'f')
                return c - 'a' + 10;
            if (c >= 'A' && c <= 'F')
                return c - 'A' + 10;
            return -1;
        }

    } // namespace

    std::string decode_file_uri(const std::string &uri)
    {
        const std::string scheme = "file://";
        if (uri.compare(0, scheme.size(), scheme) != 0)
        {
            return uri;
        }

        // Skip the host part: path starts at the first '/' after the scheme
        size_t path_start = uri.find('/', scheme.size());
        if (path_start == std::string::npos)
        {
            return {};
        }

        std::string path;
        path.reserve(uri.size() - path_start);
        for (size_t i = path_start; i < uri.size(); ++i)
        {
            if (uri[i] == '%' && i + 2 < uri.size())
            {
                int hi = hex_value(uri[i + 1]);
                int lo = hex_value(uri[i + 2]);
                if (hi >= 0 && lo >= 0)
                {
                    path += static_cast<char>((hi << 4) | lo);
                    i += 2;
                    continue;
                }
            }
            path += uri[i];
        }
        return path;
    }

} // namespace shelld
