#ifndef ZYGISK_H
#define ZYGISK_H

#include <stddef.h>
#include <sys/types.h>

extern void *start_addr;
extern size_t block_size;
extern void *self_handle;
extern int (*dlclose_fn)(void *, size_t);

extern dev_t self_dev;
extern ino_t self_ino;

void hook_functions(void);

#endif /* ZYGISK_H */
