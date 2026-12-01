#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <sys/prctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "logging.h"
#include "misc.h"
#include "nozygisk_uapi.h"

#include "daemon.h"

static inline long nz_prctl(unsigned long cmd, unsigned long arg3,
                          unsigned long arg4, unsigned long arg5) {
  return prctl(NOZYGISK_PRCTL_OPTION, cmd, arg3, arg4, arg5);
}

bool rezygiskd_zygote_injected(void) {
  if (nz_prctl(NOZYGISK_CMD_ZYGOTE_INJECTED, 0, 0, 0) != 0) {
    PLOGE("prctl(NOZYGISK_CMD_ZYGOTE_INJECTED)");
    return false;
  }

  return true;
}

uint32_t rezygiskd_get_process_flags(uid_t uid) {
  uint32_t flags = 0;
  if (nz_prctl(NOZYGISK_CMD_GET_PROCESS_FLAGS, (unsigned long)uid,
               (unsigned long)&flags, 0) != 0) {
    PLOGE("prctl(NOZYGISK_CMD_GET_PROCESS_FLAGS)");
    return 0;
  }

  return flags;
}

bool rezygiskd_read_modules(struct zygisk_modules *modules) {
  modules->modules = NULL;
  modules->modules_count = 0;

  uint32_t total = 0;
  if (nz_prctl(NOZYGISK_CMD_GET_MODULES_COUNT, (unsigned long)&total, 0, 0) != 0) {
    PLOGE("prctl(NOZYGISK_CMD_GET_MODULES_COUNT)");
    return false;
  }

  if (total == 0)
    return true;

  modules->modules = calloc(total, sizeof(struct zygisk_module_desc));
  if (!modules->modules) {
    PLOGE("allocating modules list");
    return false;
  }

  size_t count = 0;
  for (uint32_t i = 0; i < total; i++) {
    struct nozygisk_module_query q;
    memset(&q, 0, sizeof(q));

    if (nz_prctl(NOZYGISK_CMD_GET_MODULE_INFO, (unsigned long)i,
                 (unsigned long)&q, 0) != 0) {
      PLOGE("prctl(NOZYGISK_CMD_GET_MODULE_INFO, %u)", i);
      continue;
    }

    if (!q.active)
      continue;

    char *name_copy = strdup(q.name);
    if (!name_copy) {
      PLOGE("strdup module name");
      modules->modules_count = count;
      free_modules(modules);
      return false;
    }

    modules->modules[count].kernel_index = i;
    modules->modules[count].name = name_copy;
    count++;
  }

  modules->modules_count = count;
  return true;
}

void free_modules(struct zygisk_modules *modules) {
  if (!modules)
    return;

  for (size_t i = 0; i < modules->modules_count; i++) {
    free(modules->modules[i].name);
  }

  free(modules->modules);
  modules->modules = NULL;
  modules->modules_count = 0;
}

int rezygiskd_get_module_fd(size_t kernel_index) {
  long fd = nz_prctl(NOZYGISK_CMD_GET_MODULE_FD, (unsigned long)kernel_index, 0, 0);
  if (fd < 0) {
    PLOGE("prctl(NOZYGISK_CMD_GET_MODULE_FD, %zu)", kernel_index);
    return -1;
  }

  return (int)fd;
}

int rezygiskd_connect_companion(size_t kernel_index) {
  int sv[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == -1) {
    PLOGE("socketpair");
    return -1;
  }

  long ret = nz_prctl(NOZYGISK_CMD_CONNECT_COMPANION, (unsigned long)kernel_index,
                      (unsigned long)sv[1], 0);
  close(sv[1]);

  if (ret != 0) {
    PLOGE("prctl(NOZYGISK_CMD_CONNECT_COMPANION, %zu)", kernel_index);
    close(sv[0]);
    return -1;
  }

  uint8_t ack = 0;
  ssize_t n = read(sv[0], &ack, sizeof(ack));
  if (n != sizeof(ack) || ack != 1) {
    LOGE("Companion did not acknowledge request for module %zu (n=%zd, ack=%u)",
         kernel_index, n, ack);
    close(sv[0]);
    return -1;
  }

  return sv[0];
}

int rezygiskd_get_module_dir(size_t kernel_index) {
  long fd = nz_prctl(NOZYGISK_CMD_GET_MODULE_DIR, (unsigned long)kernel_index, 0, 0);
  if (fd < 0) {
    PLOGE("prctl(NOZYGISK_CMD_GET_MODULE_DIR, %zu)", kernel_index);
    return -1;
  }

  return (int)fd;
}

void rezygiskd_zygote_restart(void) {
  nz_prctl(NOZYGISK_CMD_ZYGOTE_RESTART, 0, 0, 0);
}

bool rezygiskd_umount_mnt_ns(void) {
  if (nz_prctl(NOZYGISK_CMD_UMOUNT_MNT_NS, 0, 0, 0) != 0) {
    PLOGE("prctl(NOZYGISK_CMD_UMOUNT_MNT_NS)");
    return false;
  }

  return true;
}

bool rezygiskd_remove_module(size_t kernel_index) {
  if (nz_prctl(NOZYGISK_CMD_REMOVE_MODULE, (unsigned long)kernel_index, 0, 0) != 0) {
    PLOGE("prctl(NOZYGISK_CMD_REMOVE_MODULE, %zu)", kernel_index);
    return false;
  }

  return true;
}

void rezygiskd_end_specialize(void) {
  nz_prctl(NOZYGISK_CMD_END_SPECIALIZE, 0, 0, 0);
}
