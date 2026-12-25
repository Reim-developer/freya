#ifndef FREYA_CORE_FS_TREE_H
#define FREYA_CORE_FS_TREE_H

/* Removes a file, symlink, or directory tree. A missing path
   is already removed and reports success. Returns 1 when the
   path is gone, 0 when anything could not be removed.
   Symlinks and Windows reparse points are removed, never
   followed. Read-only entries are made writable on the way
   down, and on Windows a sharing or lock violation is
   retried for a bounded two seconds: a just-exited process
   or an antivirus scan can hold a built executable briefly,
   and deleting a build tree must not fail on that race. */
int freya_remove_tree(const char *path);

#endif
