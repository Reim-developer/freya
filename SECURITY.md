# Security policy

## Supported versions

Freya is pre-1.0 and has no stable release line yet. Only the
current `master` branch receives security fixes. When a release
exists, this section will state which release lines are
supported; until then, a fix lands on `master` and ships with
the next tag.

## Reporting a vulnerability

Never file a security vulnerability as a public issue, pull
request, or discussion.

Report it privately, in order of preference:

1. GitHub private vulnerability reporting for this repository
   (the "Report a vulnerability" button under the Security tab),
   which opens a private advisory only the maintainer can see.
2. Email to the maintainer at contact.kaxtr@gmail.com with
   "Freya security" in the subject.

A useful report carries a minimal reproducing Freya program or
input, the exact command, the Freya version or commit, the
platform, and what an attacker gains (crash, memory corruption,
sandbox or type-system escape, information disclosure). The
fuzzer corpus under `fuzz/corpus/` is a good shape for a
reproducer.

## What to expect

This is a small project maintained by one person, so there is no
contractual response time. Reports are read, confirmed or
refuted with a reproducer, and fixed on `master` with a
regression test once confirmed. Please give the maintainer a
reasonable window to land a fix before disclosing publicly;
coordinated disclosure is credited in the advisory and the fix
commit unless the reporter prefers anonymity.

Memory-safety bugs in the compiler, VM, or JIT triggered by an
untrusted Freya program, and type-system escapes that let a
well-typed program corrupt memory, are treated as security
issues. A crash on a program the type checker already rejects,
or resource exhaustion proportional to the input, is a normal
bug: file it with the bug report template.
