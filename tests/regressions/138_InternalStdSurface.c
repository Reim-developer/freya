#include "../test_util.h"
#include "unity.h"

/* Regression: two pieces of std implementation were public
   surface. The build-executor modules (1788 lines, 77
   public functions) imported cleanly from user code with
   no stability contract, and TcpStream/TcpListener/
   TlsStream/TlsListener/Child exposed public
   constructor(handle: int), so an arbitrary int could
   alias a live socket or child despite the documented
   "an arbitrary int is never a socket". The executor
   modules are now confined like builtin:: primitives
   (std-internal imports and the build host's own entry
   load only), and the handle constructors are private,
   reachable inside std where sibling classes build the
   values their operations return. */

void test_regression_138_internal_std_surface(void) {
    /* Executor modules: refused in both import spellings,
       naming the public alternative. */
    expect_error(
        "import std::build_executor from std as executor\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "'std::build_executor' is an internal "
        "build-executor module and cannot be imported");
    expect_error(
        "import std::build_executor_model from std as model\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "internal build-executor module");
    expect_error(
        "import std::build_executor_text from std as text\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "std::build");
    expect_error(
        "uses execute from std::build_executor\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "internal build-executor module");

    /* Raw-handle construction from user code: refused for
       every handle type. */
    expect_error(
        "import std::tcp from std as tcp\n"
        "private function main() -> void:\n"
        "\tvar stream: tcp::TcpStream = "
        "new tcp::TcpStream(999999)\n"
        "end\n",
        "constructor 'constructor' of class 'TcpStream' "
        "is private");
    expect_error(
        "import std::tcp from std as tcp\n"
        "private function main() -> void:\n"
        "\tvar listener: tcp::TcpListener = "
        "new tcp::TcpListener(999999)\n"
        "end\n",
        "class 'TcpListener' is private");
    expect_error(
        "import std::tls from std as tls\n"
        "private function main() -> void:\n"
        "\tvar stream: tls::TlsStream = "
        "new tls::TlsStream(999999)\n"
        "end\n",
        "class 'TlsStream' is private");
    expect_error(
        "import std::tls from std as tls\n"
        "private function main() -> void:\n"
        "\tvar listener: tls::TlsListener = "
        "new tls::TlsListener(999999)\n"
        "end\n",
        "class 'TlsListener' is private");
    expect_error(
        "import std::process from std as process\n"
        "private function main() -> void:\n"
        "\tvar child: process::Child = "
        "new process::Child(999999)\n"
        "end\n",
        "class 'Child' is private");

    /* The public paths still construct the values: bind,
       connect, and close exercise both private TCP
       constructors from inside std. */
    expect_output(
        "import std::tcp from std as tcp\n"
        "private function main() -> void:\n"
        "\tvar listener: tcp::TcpListener = "
        "tcp::TcpListener::bind(0).expect(\"bind\")\n"
        "\tvar stream: tcp::TcpStream = "
        "tcp::TcpStream::connect(\"127.0.0.1\", "
        "listener.local_port().expect(\"port\"))"
        ".expect(\"connect\")\n"
        "\tstream.close()\n"
        "\tlistener.close()\n"
        "\tprint(\"ok\")\n"
        "end\n",
        "ok\n");
}
