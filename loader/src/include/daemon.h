#ifndef DAEMON_H
#define DAEMON_H

#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>

struct zygisk_module_desc {
  uint32_t kernel_index;
  char *name;
};

struct zygisk_modules {
  struct zygisk_module_desc *modules;
  size_t modules_count;
};

bool rezygiskd_zygote_injected(void);

uint32_t rezygiskd_get_process_flags(uid_t uid);

bool rezygiskd_read_modules(struct zygisk_modules *modules);

void free_modules(struct zygisk_modules *modules);

int rezygiskd_get_module_fd(size_t kernel_index);

int rezygiskd_connect_companion(size_t kernel_index);

int rezygiskd_get_module_dir(size_t kernel_index);

void rezygiskd_zygote_restart(void);

bool rezygiskd_umount_mnt_ns(void);

bool rezygiskd_remove_module(size_t kernel_index);

void rezygiskd_end_specialize(void);

#endif /* DAEMON_H */
