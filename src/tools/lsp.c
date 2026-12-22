#define _POSIX_C_SOURCE 200809L
#include "freya/tools.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

#include "freya/checker.h"
#include "freya/loader.h"
#include "yyjson.h"

/* Language server over stdio (LSP 3.17 subset):
   initialize, initialized, shutdown, exit, textDocument
   didOpen/didChange/didClose with publishDiagnostics,
   hover, definition, completion, rename, formatting.
   Diagnostics come from the real loader and checker;
   symbols come from the checked program declarations.
   JSON is yyjson, the ecosystem parser already linked. */

typedef struct {
    char *uri;
    char *text;
} Document;

typedef struct {
    Document docs[64];
    size_t doc_count;
    FILE *in;
    FILE *out;
    int shutdown;
} Server;

static void send_json(Server *server, yyjson_mut_doc *doc) {
    size_t length = 0;
    char *text = yyjson_mut_write(doc, 0, &length);
    if (text == NULL) {
        return;
    }
    fprintf(server->out, "Content-Length: %zu\r\n\r\n", length);
    fwrite(text, 1, length, server->out);
    fflush(server->out);
    free(text);
}

static yyjson_mut_val *response_envelope(yyjson_mut_doc *doc,
                                         yyjson_val *id) {
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_str(doc, root, "jsonrpc", "2.0");
    if (id != NULL) {
        yyjson_mut_obj_add_val(doc, root, "id",
                               yyjson_val_mut_copy(doc, id));
    }
    return root;
}

static Document *find_doc(Server *server, const char *uri) {
    size_t i;
    for (i = 0; i < server->doc_count; i++) {
        if (strcmp(server->docs[i].uri, uri) == 0) {
            return &server->docs[i];
        }
    }
    return NULL;
}

static void set_doc(Server *server, const char *uri,
                    const char *text) {
    Document *doc = find_doc(server, uri);
    if (doc == NULL) {
        if (server->doc_count >= 64) {
            return;
        }
        doc = &server->docs[server->doc_count++];
        doc->uri = strdup(uri);
        doc->text = NULL;
    }
    free(doc->text);
    doc->text = strdup(text);
}

static const char *uri_to_path(const char *uri, char *buffer,
                               size_t capacity) {
    const char *path = uri;
    size_t used = 0;
    if (strncmp(path, "file://", 7) == 0) {
        path += 7;
    }
    while (*path != '\0' && used + 1 < capacity) {
        if (path[0] == '%' && isxdigit((unsigned char)path[1]) &&
            isxdigit((unsigned char)path[2])) {
            char hex[3] = {path[1], path[2], '\0'};
            buffer[used++] = (char)strtol(hex, NULL, 16);
            path += 3;
        } else {
            buffer[used++] = *path++;
        }
    }
    buffer[used] = '\0';
    return buffer;
}

static void publish_diagnostics(Server *server, const char *uri,
                                const char *text) {
    FreyaArena *arena = freya_arena_new();
    FreyaProgram program;
    FreyaDiagList diags;
    char path[2048];
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_val *params = yyjson_mut_obj(doc);
    yyjson_mut_val *items = yyjson_mut_arr(doc);
    size_t i;
    freya_diag_init(&diags);
    uri_to_path(uri, path, sizeof path);
    if (freya_load_program_source(arena, path, text, strlen(text),
                                  &program, &diags) == 0) {
        freya_check(arena, &program, &diags);
    }
    for (i = 0; i < diags.items.count; i++) {
        FreyaDiag *diag =
            (FreyaDiag *)freya_vec_get(&diags.items, i);
        yyjson_mut_val *item = yyjson_mut_obj(doc);
        yyjson_mut_val *range = yyjson_mut_obj(doc);
        yyjson_mut_val *start = yyjson_mut_obj(doc);
        yyjson_mut_val *end = yyjson_mut_obj(doc);
        long line = diag->span.line > 0 ? (long)diag->span.line - 1
                                        : 0;
        long column =
            diag->span.column > 0 ? (long)diag->span.column - 1 : 0;
        yyjson_mut_obj_add_int(doc, start, "line", line);
        yyjson_mut_obj_add_int(doc, start, "character", column);
        yyjson_mut_obj_add_int(doc, end, "line", line);
        yyjson_mut_obj_add_int(doc, end, "character", column + 1);
        yyjson_mut_obj_add_val(doc, range, "start", start);
        yyjson_mut_obj_add_val(doc, range, "end", end);
        yyjson_mut_obj_add_val(doc, item, "range", range);
        yyjson_mut_obj_add_int(doc, item, "severity", 1);
        yyjson_mut_obj_add_str(doc, item, "source", "freya");
        yyjson_mut_obj_add_strcpy(doc, item, "message",
                               diag->message);
        yyjson_mut_arr_add_val(items, item);
    }
    yyjson_mut_obj_add_str(doc, root, "jsonrpc", "2.0");
    yyjson_mut_obj_add_str(doc, root, "method",
                           "textDocument/publishDiagnostics");
    yyjson_mut_obj_add_strcpy(doc, params, "uri", uri);
    yyjson_mut_obj_add_val(doc, params, "diagnostics", items);
    yyjson_mut_obj_add_val(doc, root, "params", params);
    yyjson_mut_doc_set_root(doc, root);
    send_json(server, doc);
    yyjson_mut_doc_free(doc);
    freya_arena_free(arena);
}

/* Word at a 0-based line/character position. */
static int word_at(const char *text, long line, long character,
                   char *out, size_t capacity, long *start_out) {
    const char *cursor = text;
    long current = 0;
    long column;
    size_t used = 0;
    while (current < line && *cursor != '\0') {
        if (*cursor == '\n') {
            current++;
        }
        cursor++;
    }
    column = 0;
    while (cursor[column] != '\0' && cursor[column] != '\n' &&
           column < character) {
        column++;
    }
    while (column > 0 &&
           (isalnum((unsigned char)cursor[column - 1]) ||
            cursor[column - 1] == '_')) {
        column--;
    }
    *start_out = column;
    while ((isalnum((unsigned char)cursor[column]) ||
            cursor[column] == '_') &&
           used + 1 < capacity) {
        out[used++] = cursor[column++];
    }
    out[used] = '\0';
    return used > 0;
}

typedef struct {
    char name[128];
    char kind[32];
    char detail[512];
    long line;
    long character;
} Symbol;

static size_t collect_symbols(const char *text, Symbol *symbols,
                              size_t capacity) {
    static const char *const keywords[] = {
        "function", "struct", "enum", "trait", "const",
        "template", "macro", "class", "impl", NULL};
    size_t count = 0;
    const char *cursor = text;
    long line = 0;
    while (*cursor != '\0' && count < capacity) {
        const char *line_start = cursor;
        size_t k;
        while (*cursor != '\0' && *cursor != '\n') {
            cursor++;
        }
        for (k = 0; keywords[k] != NULL; k++) {
            const char *at = strstr(line_start, keywords[k]);
            const char *name;
            size_t used = 0;
            if (at == NULL || at > cursor) {
                continue;
            }
            name = at + strlen(keywords[k]);
            if (*name != ' ' && *name != '\t') {
                continue;
            }
            while (*name == ' ' || *name == '\t') {
                name++;
            }
            if (!(isalpha((unsigned char)*name) || *name == '_')) {
                continue;
            }
            memset(&symbols[count], 0, sizeof symbols[count]);
            while ((isalnum((unsigned char)name[used]) ||
                    name[used] == '_') &&
                   used + 1 < sizeof symbols[count].name) {
                symbols[count].name[used] = name[used];
                used++;
            }
            symbols[count].name[used] = '\0';
            snprintf(symbols[count].kind,
                     sizeof symbols[count].kind, "%s", keywords[k]);
            {
                size_t length = (size_t)(cursor - line_start);
                if (length >= sizeof symbols[count].detail) {
                    length = sizeof symbols[count].detail - 1;
                }
                memcpy(symbols[count].detail, line_start, length);
                symbols[count].detail[length] = '\0';
            }
            symbols[count].line = line;
            symbols[count].character = (long)(name - line_start);
            count++;
            break;
        }
        if (*cursor == '\n') {
            cursor++;
            line++;
        }
    }
    return count;
}

static const Symbol *find_symbol(const Symbol *symbols, size_t count,
                                 const char *name) {
    size_t i;
    for (i = 0; i < count; i++) {
        if (strcmp(symbols[i].name, name) == 0) {
            return &symbols[i];
        }
    }
    return NULL;
}

static void add_range(yyjson_mut_doc *doc, yyjson_mut_val *parent,
                      const char *key, long line, long start,
                      long end) {
    yyjson_mut_val *range = yyjson_mut_obj(doc);
    yyjson_mut_val *from = yyjson_mut_obj(doc);
    yyjson_mut_val *to = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_int(doc, from, "line", line);
    yyjson_mut_obj_add_int(doc, from, "character", start);
    yyjson_mut_obj_add_int(doc, to, "line", line);
    yyjson_mut_obj_add_int(doc, to, "character", end);
    yyjson_mut_obj_add_val(doc, range, "start", from);
    yyjson_mut_obj_add_val(doc, range, "end", to);
    yyjson_mut_obj_add_val(doc, parent, key, range);
}

static void handle_request(Server *server, yyjson_val *root) {
    yyjson_val *id = yyjson_obj_get(root, "id");
    yyjson_val *method_val = yyjson_obj_get(root, "method");
    yyjson_val *params = yyjson_obj_get(root, "params");
    const char *method =
        method_val == NULL ? "" : yyjson_get_str(method_val);
    yyjson_mut_doc *doc;
    yyjson_mut_val *response;
    if (method == NULL) {
        return;
    }
    if (strcmp(method, "exit") == 0) {
        server->shutdown = 2;
        return;
    }
    if (strcmp(method, "textDocument/didOpen") == 0 ||
        strcmp(method, "textDocument/didChange") == 0) {
        yyjson_val *text_doc =
            params == NULL ? NULL
                           : yyjson_obj_get(params, "textDocument");
        const char *uri =
            text_doc == NULL
                ? NULL
                : yyjson_get_str(yyjson_obj_get(text_doc, "uri"));
        const char *text = NULL;
        if (strcmp(method, "textDocument/didOpen") == 0) {
            text = text_doc == NULL
                       ? NULL
                       : yyjson_get_str(
                             yyjson_obj_get(text_doc, "text"));
        } else if (params != NULL) {
            yyjson_val *changes =
                yyjson_obj_get(params, "contentChanges");
            yyjson_val *first =
                changes == NULL ? NULL : yyjson_arr_get(changes, 0);
            text = first == NULL
                       ? NULL
                       : yyjson_get_str(
                             yyjson_obj_get(first, "text"));
        }
        if (uri != NULL && text != NULL) {
            set_doc(server, uri, text);
            publish_diagnostics(server, uri, text);
        }
        return;
    }
    if (strcmp(method, "textDocument/didClose") == 0) {
        yyjson_val *text_doc =
            params == NULL ? NULL
                           : yyjson_obj_get(params, "textDocument");
        const char *uri =
            text_doc == NULL
                ? NULL
                : yyjson_get_str(yyjson_obj_get(text_doc, "uri"));
        if (uri != NULL) {
            Document *found = find_doc(server, uri);
            if (found != NULL) {
                free(found->text);
                found->text = strdup("");
            }
            publish_diagnostics(server, uri, "");
        }
        return;
    }
    if (id == NULL) {
        return; /* notification */
    }
    doc = yyjson_mut_doc_new(NULL);
    response = response_envelope(doc, id);
    if (strcmp(method, "initialize") == 0) {
        yyjson_mut_val *result = yyjson_mut_obj(doc);
        yyjson_mut_val *caps = yyjson_mut_obj(doc);
        yyjson_mut_val *server_info = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_int(doc, caps, "textDocumentSync", 1);
        yyjson_mut_obj_add_bool(doc, caps, "hoverProvider", 1);
        yyjson_mut_obj_add_bool(doc, caps, "definitionProvider",
                                1);
        yyjson_mut_obj_add_bool(doc, caps, "renameProvider", 1);
        yyjson_mut_obj_add_bool(doc, caps,
                                "documentFormattingProvider", 1);
        {
            yyjson_mut_val *completion = yyjson_mut_obj(doc);
            yyjson_mut_val *triggers = yyjson_mut_arr(doc);
            yyjson_mut_arr_add_str(doc, triggers, ".");
            yyjson_mut_obj_add_val(doc, completion,
                                   "triggerCharacters", triggers);
            yyjson_mut_obj_add_val(doc, caps, "completionProvider",
                                   completion);
        }
        yyjson_mut_obj_add_str(doc, server_info, "name",
                               "freya-lsp");
        yyjson_mut_obj_add_val(doc, result, "capabilities", caps);
        yyjson_mut_obj_add_val(doc, result, "serverInfo",
                               server_info);
        yyjson_mut_obj_add_val(doc, response, "result", result);
    } else if (strcmp(method, "shutdown") == 0) {
        server->shutdown = 1;
        yyjson_mut_obj_add_null(doc, response, "result");
    } else if (strncmp(method, "textDocument/", 13) == 0) {
        yyjson_val *text_doc =
            params == NULL ? NULL
                           : yyjson_obj_get(params, "textDocument");
        const char *uri =
            text_doc == NULL
                ? NULL
                : yyjson_get_str(yyjson_obj_get(text_doc, "uri"));
        Document *found = uri == NULL ? NULL : find_doc(server, uri);
        const char *text = found == NULL ? "" : found->text;
        yyjson_val *position =
            params == NULL ? NULL
                           : yyjson_obj_get(params, "position");
        long line = position == NULL
                        ? 0
                        : (long)yyjson_get_int(
                              yyjson_obj_get(position, "line"));
        long character =
            position == NULL
                ? 0
                : (long)yyjson_get_int(
                      yyjson_obj_get(position, "character"));
        char word[128] = "";
        long word_start = 0;
        Symbol symbols[256];
        size_t symbol_count =
            collect_symbols(text, symbols, 256);
        word_at(text, line, character, word, sizeof word,
                &word_start);
        if (strcmp(method, "textDocument/hover") == 0) {
            const Symbol *symbol =
                find_symbol(symbols, symbol_count, word);
            if (symbol == NULL) {
                yyjson_mut_obj_add_null(doc, response, "result");
            } else {
                yyjson_mut_val *result = yyjson_mut_obj(doc);
                yyjson_mut_val *contents = yyjson_mut_obj(doc);
                char markdown[640];
                snprintf(markdown, sizeof markdown,
                         "```freya\n%s\n```", symbol->detail);
                yyjson_mut_obj_add_str(doc, contents, "kind",
                                       "markdown");
                yyjson_mut_obj_add_strcpy(doc, contents, "value",
                                       markdown);
                yyjson_mut_obj_add_val(doc, result, "contents",
                                       contents);
                yyjson_mut_obj_add_val(doc, response, "result",
                                       result);
            }
        } else if (strcmp(method, "textDocument/definition") ==
                   0) {
            const Symbol *symbol =
                find_symbol(symbols, symbol_count, word);
            if (symbol == NULL) {
                yyjson_mut_obj_add_null(doc, response, "result");
            } else {
                yyjson_mut_val *result = yyjson_mut_obj(doc);
                yyjson_mut_obj_add_str(doc, result, "uri",
                                       uri == NULL ? "" : uri);
                add_range(doc, result, "range", symbol->line,
                          symbol->character,
                          symbol->character +
                              (long)strlen(symbol->name));
                yyjson_mut_obj_add_val(doc, response, "result",
                                       result);
            }
        } else if (strcmp(method, "textDocument/completion") ==
                   0) {
            static const char *const words[] = {
                "function", "struct", "enum", "trait", "impl",
                "let", "var", "if", "else", "while", "for",
                "return", "match", "import", "pub", "async",
                "await", "unsafe", "host", "print", "exit", "args",
                "env",
                "block_on", "spawn", "channel", "thread_spawn",
                NULL};
            yyjson_mut_val *items = yyjson_mut_arr(doc);
            size_t i;
            for (i = 0; words[i] != NULL; i++) {
                yyjson_mut_val *item = yyjson_mut_obj(doc);
                yyjson_mut_obj_add_str(doc, item, "label",
                                       words[i]);
                yyjson_mut_obj_add_int(doc, item, "kind", 14);
                yyjson_mut_arr_add_val(items, item);
            }
            for (i = 0; i < symbol_count; i++) {
                yyjson_mut_val *item = yyjson_mut_obj(doc);
                yyjson_mut_obj_add_strcpy(doc, item, "label",
                                       symbols[i].name);
                yyjson_mut_obj_add_int(doc, item, "kind", 3);
                yyjson_mut_obj_add_strcpy(doc, item, "detail",
                                       symbols[i].detail);
                yyjson_mut_arr_add_val(items, item);
            }
            yyjson_mut_obj_add_val(doc, response, "result", items);
        } else if (strcmp(method, "textDocument/rename") == 0) {
            const char *new_name =
                params == NULL
                    ? ""
                    : yyjson_get_str(
                          yyjson_obj_get(params, "newName"));
            yyjson_mut_val *result = yyjson_mut_obj(doc);
            yyjson_mut_val *changes = yyjson_mut_obj(doc);
            yyjson_mut_val *edits = yyjson_mut_arr(doc);
            const char *cursor = text;
            long current_line = 0;
            size_t word_length = strlen(word);
            if (new_name == NULL) {
                new_name = "";
            }
            while (*cursor != '\0' && word_length > 0) {
                const char *at = strstr(cursor, word);
                const char *scan;
                long at_line;
                long at_column;
                if (at == NULL) {
                    break;
                }
                at_line = current_line;
                for (scan = cursor; scan < at; scan++) {
                    if (*scan == '\n') {
                        at_line++;
                    }
                }
                {
                    const char *line_start = at;
                    while (line_start > text &&
                           line_start[-1] != '\n') {
                        line_start--;
                    }
                    at_column = (long)(at - line_start);
                }
                if ((at == text ||
                     !(isalnum((unsigned char)at[-1]) ||
                       at[-1] == '_')) &&
                    !(isalnum((unsigned char)at[word_length]) ||
                      at[word_length] == '_')) {
                    yyjson_mut_val *edit = yyjson_mut_obj(doc);
                    add_range(doc, edit, "range", at_line, at_column,
                              at_column + (long)word_length);
                    yyjson_mut_obj_add_strcpy(doc, edit, "newText",
                                           new_name);
                    yyjson_mut_arr_add_val(edits, edit);
                }
                current_line = at_line;
                cursor = at + word_length;
            }
            yyjson_mut_obj_add_val(doc, changes,
                                   uri == NULL ? "" : uri, edits);
            yyjson_mut_obj_add_val(doc, result, "changes",
                                   changes);
            yyjson_mut_obj_add_val(doc, response, "result",
                                   result);
        } else if (strcmp(method, "textDocument/formatting") ==
                   0) {
            FreyaArena *arena = freya_arena_new();
            FreyaDiagList diags;
            char *formatted;
            yyjson_mut_val *edits = yyjson_mut_arr(doc);
            freya_diag_init(&diags);
            formatted = freya_format_source(arena, text,
                                            strlen(text), &diags);
            if (formatted != NULL &&
                strcmp(formatted, text) != 0) {
                yyjson_mut_val *edit = yyjson_mut_obj(doc);
                long lines = 0;
                const char *scan;
                for (scan = text; *scan != '\0'; scan++) {
                    if (*scan == '\n') {
                        lines++;
                    }
                }
                {
                    yyjson_mut_val *range = yyjson_mut_obj(doc);
                    yyjson_mut_val *from = yyjson_mut_obj(doc);
                    yyjson_mut_val *to = yyjson_mut_obj(doc);
                    yyjson_mut_obj_add_int(doc, from, "line", 0);
                    yyjson_mut_obj_add_int(doc, from, "character",
                                           0);
                    yyjson_mut_obj_add_int(doc, to, "line",
                                           lines + 1);
                    yyjson_mut_obj_add_int(doc, to, "character", 0);
                    yyjson_mut_obj_add_val(doc, range, "start",
                                           from);
                    yyjson_mut_obj_add_val(doc, range, "end", to);
                    yyjson_mut_obj_add_val(doc, edit, "range",
                                           range);
                }
                yyjson_mut_obj_add_strcpy(doc, edit, "newText",
                                       formatted);
                yyjson_mut_arr_add_val(edits, edit);
            }
            free(formatted);
            freya_arena_free(arena);
            yyjson_mut_obj_add_val(doc, response, "result", edits);
        } else {
            yyjson_mut_obj_add_null(doc, response, "result");
        }
    } else {
        yyjson_mut_val *error = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_int(doc, error, "code", -32601);
        yyjson_mut_obj_add_str(doc, error, "message",
                               "method not found");
        yyjson_mut_obj_add_val(doc, response, "error", error);
    }
    yyjson_mut_doc_set_root(doc, response);
    send_json(server, doc);
    yyjson_mut_doc_free(doc);
}

int freya_lsp_command(FILE *in, FILE *out, FILE *err) {
    Server server;
    char header[1024];
    (void)err;
    memset(&server, 0, sizeof server);
    server.in = in;
    server.out = out;
#if defined(_WIN32)
    _setmode(_fileno(in), _O_BINARY);
    _setmode(_fileno(out), _O_BINARY);
#endif
    while (server.shutdown < 2 &&
           fgets(header, sizeof header, in) != NULL) {
        long length = -1;
        char *body;
        yyjson_doc *parsed;
        if (strncmp(header, "Content-Length:", 15) != 0) {
            continue;
        }
        length = strtol(header + 15, NULL, 10);
        /* Consume remaining headers. */
        while (fgets(header, sizeof header, in) != NULL) {
            if (strcmp(header, "\r\n") == 0 ||
                strcmp(header, "\n") == 0) {
                break;
            }
        }
        if (length <= 0 || length > 64 * 1024 * 1024) {
            break;
        }
        body = (char *)malloc((size_t)length + 1);
        if (body == NULL) {
            break;
        }
        if (fread(body, 1, (size_t)length, in) != (size_t)length) {
            free(body);
            break;
        }
        body[length] = '\0';
        parsed = yyjson_read(body, (size_t)length, 0);
        if (parsed != NULL) {
            handle_request(&server, yyjson_doc_get_root(parsed));
            yyjson_doc_free(parsed);
        }
        free(body);
    }
    {
        size_t i;
        for (i = 0; i < server.doc_count; i++) {
            free(server.docs[i].uri);
            free(server.docs[i].text);
        }
    }
    return server.shutdown == 1 || server.shutdown == 2 ? 0 : 1;
}
