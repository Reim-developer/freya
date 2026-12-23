#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string_view>

#include "lsp/core/json.hxx"
#include "lsp/core/transport.hxx"

/* LSP protocol fuzzing: hostile bytes as Content-Length
   framed JSON-RPC, through the transport reader and the
   JSON parser the server itself uses. The editor is
   untrusted input: framing confusion, oversized or
   duplicate headers, deeply nested params, and invalid
   unicode must end the session or read as absent, never
   crash the server. Frames are read until the transport
   refuses or the input ends, and every message body is
   parsed and walked shallowly through the accessor layer. */
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data,
                                      std::size_t size) {
    std::FILE *in = std::tmpfile();
    std::FILE *out = std::tmpfile();
    if (in == nullptr || out == nullptr) {
        if (in != nullptr) std::fclose(in);
        if (out != nullptr) std::fclose(out);
        return 0;
    }
    if (size > 0 &&
        std::fwrite(data, 1, size, in) != size) {
        std::fclose(in);
        std::fclose(out);
        return 0;
    }
    std::rewind(in);
    {
        freya::lsp::Transport transport(in, out);
        for (;;) {
            freya::lsp::Transport::Frame frame = transport.read();
            if (frame.status !=
                freya::lsp::Transport::Status::Message) {
                break;
            }
            std::optional<freya::lsp::JsonDocument> document =
                freya::lsp::JsonDocument::parse(frame.body);
            if (document.has_value()) {
                freya::lsp::Json root = document->root();
                (void)root.get("method").asString();
                (void)root.get("id").asInt();
                freya::lsp::Json params = root.get("params");
                (void)params.size();
                for (freya::lsp::Json item : params.items()) {
                    (void)item.asString();
                    (void)item.keys().size();
                }
            }
        }
    }
    /* The same bytes as a bare JSON document: params reach
       the parser only after framing, but the parser's own
       bounds deserve direct pressure. */
    {
        std::string_view text(
            reinterpret_cast<const char *>(data), size);
        std::optional<freya::lsp::JsonDocument> document =
            freya::lsp::JsonDocument::parse(text);
        if (document.has_value()) {
            (void)document->root().size();
        }
    }
    std::fclose(in);
    std::fclose(out);
    return 0;
}
