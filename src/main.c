/* Thin Windows launcher: the CLI lives in
   freya_runtime.dll, bundled beside freya.exe by the MSI
   and the distribution archive. */
#if defined(_WIN32)
#define FREYA_CLI_IMPORT __declspec(dllimport)
#else
#define FREYA_CLI_IMPORT
#endif

FREYA_CLI_IMPORT int freya_cli_main(int argc, char **argv);

int main(int argc, char **argv) {
    return freya_cli_main(argc, argv);
}
