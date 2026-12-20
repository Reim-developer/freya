#ifndef FREYA_COMPTIME_H
#define FREYA_COMPTIME_H

/* Compile-time macro evaluation. Registering installs the AST
   macro evaluator with the parser (see freya/parser.h); the
   module loader registers it automatically, so embedders who
   load through the loader need no call. Embedders who parse
   and expand macros directly call this once. Registration is
   idempotent. */
void freya_comptime_register(void);

#endif
