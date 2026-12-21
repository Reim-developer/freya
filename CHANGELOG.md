# Changelog

## 0.1.1

- Fix a JIT generator error-path defect that could release an
  uninitialized frame slot and segfault, most visibly on macOS x86-64.
- Bound DNS resolution by the HTTP connect and total timeouts.
- Add opt-in NTLMv2 proxy authentication; NTLMv1 is refused.
- Author each Windows MSI for its payload architecture and smoke-test
  installation and uninstallation on the Windows release runners.

## 0.1.0

- Initial public release for Linux, macOS, and Windows on x86-64 and
  ARM64.
