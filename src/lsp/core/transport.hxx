#ifndef FREYA_LSP_TRANSPORT_HXX
#define FREYA_LSP_TRANSPORT_HXX

#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace freya::lsp {

/* LSP base protocol over stdio: Content-Length framed
   JSON-RPC messages. The reader is strict because the peer
   is untrusted input even when it is an editor: one
   Content-Length header, decimal digits only, a bounded
   body, bounded header lines, no garbage between frames.
   A protocol error ends the session; there is no resync,
   matching clangd. Clean EOF at a frame boundary is a
   normal end of session. */
class Transport {
public:
    static constexpr std::size_t kMaxMessageBytes = 64u * 1024u * 1024u;
    static constexpr std::size_t kMaxHeaderLineBytes = 8192;
    static constexpr std::size_t kMaxHeaders = 32;

    Transport(std::FILE *in, std::FILE *out) : in_(in), out_(out) {}

    enum class Status { Message, EndOfStream, ProtocolError };

    struct Frame {
        Status status;
        std::string body;
        std::string error;
    };

    Frame read();
    bool write(std::string_view body);
    void flush();

private:
    std::optional<std::string> readLine(bool &tooLong);
    std::FILE *in_;
    std::FILE *out_;
};

} // namespace freya::lsp

#endif
