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
        "FROM std IMPORT tcp\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE stream: tcp::TcpStream = NEW tcp::TcpStream(999999)\n"
        "END FUNCTION main\n",
        "constructor 'constructor' of class 'TcpStream' "
        "is private");
    expect_error(
        "FROM std IMPORT tcp\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE listener: tcp::TcpListener = NEW tcp::TcpListener(999999)\n"
        "END FUNCTION main\n",
        "constructor 'constructor' of class 'TcpListener' "
        "is private");
    expect_error(
        "FROM std IMPORT tls\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE stream: tls::TlsStream = NEW tls::TlsStream(999999)\n"
        "END FUNCTION main\n",
        "constructor 'constructor' of class 'TlsStream' "
        "is private");
    expect_error(
        "FROM std IMPORT tls\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE listener: tls::TlsListener = NEW tls::TlsListener(999999)\n"
        "END FUNCTION main\n",
        "constructor 'constructor' of class 'TlsListener' "
        "is private");
    expect_error(
        "FROM std IMPORT process\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE child: process::Child = NEW process::Child(999999)\n"
        "END FUNCTION main\n",
        "constructor 'constructor' of class 'Child' "
        "is private");

    /* The public paths still construct the values: bind,
       connect, and close exercise both private TCP
       constructors from inside std. */
    expect_output(
        "FROM std IMPORT tcp\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE listener: tcp::TcpListener = tcp::TcpListener::bind(0) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE port: integer = listener.local_port() OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE stream: tcp::TcpStream = tcp::TcpStream::connect(\"127.0.0.1\", port) OTHERWISE ERROR\n"
        "\tstream.close()\n"
        "\tlistener.close()\n"
        "\tprint(\"ok\")\n"
        "END FUNCTION main\n",
        "ok\n");
}
