#include "../test_util.h"
#include "unity.h"

/* Regression: TcpStream/TcpListener/TlsStream/TlsListener/
   Child exposed public constructor(handle: integer), so an
   arbitrary integer could alias a live socket or child despite
   the documented "an arbitrary integer is never a socket". The
   handle constructors are private, reachable inside std
   where sibling classes build the values their operations
   return. */

void test_regression_138_internal_std_surface(void) {
    /* Raw-handle construction from user code: refused for
       every handle type. */
    expect_error(
        "import std::tcp from std as tcp\n"
        "private function main() returns void:\n"
        "\tvariable stream: tcp::TcpStream = "
        "new tcp::TcpStream(999999)\n"
        "end\n",
        "constructor 'constructor' of class 'TcpStream' "
        "is private");
    expect_error(
        "import std::tcp from std as tcp\n"
        "private function main() returns void:\n"
        "\tvariable listener: tcp::TcpListener = "
        "new tcp::TcpListener(999999)\n"
        "end\n",
        "class 'TcpListener' is private");
    expect_error(
        "import std::tls from std as tls\n"
        "private function main() returns void:\n"
        "\tvariable stream: tls::TlsStream = "
        "new tls::TlsStream(999999)\n"
        "end\n",
        "class 'TlsStream' is private");
    expect_error(
        "import std::tls from std as tls\n"
        "private function main() returns void:\n"
        "\tvariable listener: tls::TlsListener = "
        "new tls::TlsListener(999999)\n"
        "end\n",
        "class 'TlsListener' is private");
    expect_error(
        "import std::process from std as process\n"
        "private function main() returns void:\n"
        "\tvariable child: process::Child = "
        "new process::Child(999999)\n"
        "end\n",
        "class 'Child' is private");

    /* The public paths still construct the values: bind,
       connect, and close exercise both private TCP
       constructors from inside std. */
    expect_output(
        "import std::tcp from std as tcp\n"
        "private function main() returns void:\n"
        "\tvariable listener: tcp::TcpListener = "
        "tcp::TcpListener::bind(0) otherwise error\n"
        "\tvariable port: integer = listener.local_port() otherwise error\n"
        "\tvariable stream: tcp::TcpStream = "
        "tcp::TcpStream::connect(\"127.0.0.1\", port) otherwise error\n"
        "\tstream.close()\n"
        "\tlistener.close()\n"
        "\tprint(\"ok\")\n"
        "end\n",
        "ok\n");
}
