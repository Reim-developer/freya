#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/declared_internal.h"
#include "build/native_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Remote execution worker declaration validation.
   The worker address comes from build.frey
   (set_remote_worker) or one --remote-worker option;
   there is no discovery, no default address, and no
   environment read beyond the declared auth variable.
   This file validates that declaration for every
   surface; dispatch lives here too, below the
   validation, once the worker protocol lands. */

static void set_error(char *error, size_t capacity,
                      const char *message) {
    if (error == NULL || capacity == 0) return;
    snprintf(error, capacity, "%s", message);
}

int freya_remote_auth_env_name_valid(const char *name) {
    size_t i;
    if (name == NULL || name[0] == '\0') return 0;
    if (!isalpha((unsigned char)name[0]) && name[0] != '_') {
        return 0;
    }
    for (i = 1; name[i] != '\0'; i++) {
        if (!isalnum((unsigned char)name[i]) &&
            name[i] != '_') {
            return 0;
        }
    }
    return 1;
}

/* Parses "host:port" or "[ipv6]:port". The host is a
   DNS name, an IPv4 literal, or a bracketed IPv6
   literal; a scheme, userinfo, path, query, or
   whitespace is a defect, never something to strip.
   allow_zero_port is the worker's --listen spelling
   (an ephemeral port the worker reports); a declared
   client address must name a real port. Returns 1 and
   fills host_out/port_out on success. */
int freya_remote_worker_parse(const char *address,
                              int allow_zero_port,
                              char *host_out,
                              size_t host_capacity,
                              int *port_out, char *error,
                              size_t error_capacity) {
    const char *host_begin;
    const char *host_end;
    const char *port_begin;
    const char *at;
    long port = 0;
    size_t host_length;
    if (address == NULL || address[0] == '\0') {
        set_error(error, error_capacity,
                  "remote worker address is empty; declare "
                  "host:port");
        return 0;
    }
    for (at = address; *at != '\0'; at++) {
        unsigned char c = (unsigned char)*at;
        if (c <= 0x20 || c == 0x7f) {
            set_error(error, error_capacity,
                      "remote worker address contains a "
                      "whitespace or control character");
            return 0;
        }
    }
    if (strstr(address, "://") != NULL) {
        set_error(error, error_capacity,
                  "remote worker address must be host:port, "
                  "not a URL");
        return 0;
    }
    if (address[0] == '[') {
        const char *close = strchr(address, ']');
        if (close == NULL || close[1] != ':') {
            set_error(error, error_capacity,
                      "remote worker IPv6 address must be "
                      "[address]:port");
            return 0;
        }
        host_begin = address + 1;
        host_end = close;
        port_begin = close + 2;
        if (host_end == host_begin) {
            set_error(error, error_capacity,
                      "remote worker address names no host");
            return 0;
        }
        for (at = host_begin; at < host_end; at++) {
            if (!isxdigit((unsigned char)*at) && *at != ':' &&
                *at != '.' && *at != '%') {
                set_error(error, error_capacity,
                          "remote worker IPv6 address "
                          "contains an invalid character");
                return 0;
            }
        }
    } else {
        const char *colon = strrchr(address, ':');
        if (colon == NULL || colon == address) {
            set_error(error, error_capacity,
                      "remote worker address must be "
                      "host:port");
            return 0;
        }
        host_begin = address;
        host_end = colon;
        port_begin = colon + 1;
        for (at = host_begin; at < host_end; at++) {
            unsigned char c = (unsigned char)*at;
            if (!isalnum(c) && c != '.' && c != '-' &&
                c != '_') {
                set_error(error, error_capacity,
                          "remote worker host contains an "
                          "invalid character; declare a DNS "
                          "name, an IPv4 literal, or a "
                          "bracketed IPv6 literal");
                return 0;
            }
        }
        if (host_begin[0] == '.' ||
            host_end[-1] == '.' ||
            strstr(address, "..") != NULL) {
            set_error(error, error_capacity,
                      "remote worker host is not a valid "
                      "name");
            return 0;
        }
    }
    if (port_begin[0] == '\0') {
        set_error(error, error_capacity,
                  "remote worker address names no port");
        return 0;
    }
    for (at = port_begin; *at != '\0'; at++) {
        if (!isdigit((unsigned char)*at)) {
            set_error(error, error_capacity,
                      "remote worker port is not a number");
            return 0;
        }
        port = port * 10 + (*at - '0');
        if (port > 65535) {
            set_error(error, error_capacity,
                      "remote worker port is out of range "
                      "1..65535");
            return 0;
        }
    }
    if (port == 0 && !allow_zero_port) {
        set_error(error, error_capacity,
                  "remote worker port is out of range "
                  "1..65535");
        return 0;
    }
    host_length = (size_t)(host_end - host_begin);
    if (host_out != NULL) {
        if (host_length + 1 > host_capacity) {
            set_error(error, error_capacity,
                      "remote worker host is too long");
            return 0;
        }
        memcpy(host_out, host_begin, host_length);
        host_out[host_length] = '\0';
    }
    if (port_out != NULL) *port_out = (int)port;
    return 1;
}

int freya_remote_worker_validate(const char *address,
                                 const char *auth_env,
                                 char *error,
                                 size_t error_capacity) {
    if (auth_env != NULL && auth_env[0] != '\0' &&
        !freya_remote_auth_env_name_valid(auth_env)) {
        set_error(error, error_capacity,
                  "remote worker auth environment variable "
                  "name is not a valid variable name");
        return 0;
    }
    if (address == NULL || address[0] == '\0') {
        if (auth_env != NULL && auth_env[0] != '\0') {
            set_error(error, error_capacity,
                      "remote worker auth environment "
                      "variable is declared without a "
                      "remote worker address to present "
                      "it to");
            return 0;
        }
        return 1;
    }
    return freya_remote_worker_parse(address, 0, NULL, 0,
                                     NULL, error,
                                     error_capacity);
}

