#ifndef FREYA_MONOMORPHIZE_INTERNAL_H
#define FREYA_MONOMORPHIZE_INTERNAL_H

#include "compiler/monomorphize.h"

/* Monomorphization internals shared by the translation units
   that split instantiation by responsibility:
     monomorphize.c         mangling, the instantiation queue,
                            and the freya_monomorphize driver
     monomorphize_clone.c   deep cloning with type parameter
                            substitution
     monomorphize_rewrite.c rewriting concrete uses to their
                            instantiations, trait dispatch, and
                            dynamic slots
   Cross-unit functions carry a freya_mono_ prefix so no
   generic names leak into the static library symbol table. */

typedef struct {
    int kind; /* 0 function, 1 struct, 2 enum */
    size_t decl_index;
    const char *mangled;
    FreyaVec args; /* FreyaType* */
    FreyaSpan span;
    const char *file;
} Request;

typedef struct {
    FreyaArena *arena;
    FreyaProgram *program;
    FreyaDiagList *diags;
    FreyaVec queue;     /* Request */
    FreyaVec requested; /* const char* mangled names */
    FreyaVec pending_lambdas; /* FreyaFunction */
    FreyaVec implement_blocks; /* FreyaImplementDecl copy, for trait dispatch */
    size_t lambda_count;
    int failed;
} Mono;

/* Declaration lookup and the instantiation queue
   (monomorphize.c). Requesting an instantiation returns its
   mangled name and queues the declaration for cloning once;
   repeat requests return the same name. */
const FreyaFunction *freya_mono_find_function_decl(
    Mono *mono, const char *name, size_t *index_out);
const FreyaStructDecl *freya_mono_find_struct_decl(
    Mono *mono, const char *name, size_t *index_out);
const FreyaEnumDecl *freya_mono_find_enum_decl(Mono *mono,
                                               const char *name,
                                               size_t *index_out);
const char *freya_mono_request_instantiation(Mono *mono, int kind,
                                             size_t decl_index,
                                             const char *base,
                                             const FreyaVec *args,
                                             FreyaSpan span,
                                             const char *file);

/* Deep cloning with substitution (monomorphize_clone.c). */
FreyaType *freya_mono_clone_type(Mono *mono, const FreyaType *type,
                                 const FreyaVec *params,
                                 const FreyaVec *args);
FreyaExpr *freya_mono_clone_expr(Mono *mono, const FreyaExpr *expr,
                                 const FreyaVec *params,
                                 const FreyaVec *args);
FreyaStmt *freya_mono_clone_stmt(Mono *mono, const FreyaStmt *stmt,
                                 const FreyaVec *params,
                                 const FreyaVec *args);

/* Rewriting concrete uses (monomorphize_rewrite.c). */
void freya_mono_rewrite_function(Mono *mono,
                                 FreyaFunction *function);
void freya_mono_rewrite_enum(Mono *mono, FreyaEnumDecl *decl);
void freya_mono_rewrite_struct(Mono *mono, FreyaStructDecl *decl);

#endif
