# Security policy

## Supported versions

| Version | Supported |
| --- | --- |
| `master` | Yes |
| 0.1.1 | Yes |
| Earlier releases | No |

## Reporting a vulnerability

Never file a security vulnerability as a public issue, pull
request, or discussion.

Report it privately:

1. GitHub private vulnerability reporting for this repository
   (the "Report a vulnerability" button under the Security tab).
2. Email to contact.kaxtr@gmail.com with "Freya security" in
   the subject.

Include a minimal reproducing Freya program or input, the exact
command, the Freya version or commit, the platform, and the
effect (crash, memory corruption, sandbox or type-system
escape, or information disclosure).

## Disclosure

There is no guaranteed response time. Coordinated disclosure
is credited in the advisory and the fix commit unless the
reporter prefers anonymity.

Memory-safety bugs in the compiler, VM, or JIT triggered by an
untrusted Freya program, and type-system escapes that let a
well-typed program corrupt memory, are security issues. A crash
on a program the type checker already rejects, or resource
exhaustion proportional to the input, is not a security issue:
file it with the bug report template.
