#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "../../loader/src/include/nozygisk_uapi.h"
#include "ksu_sync.h"

#ifdef ZYGISK_ENABLE_LOGCAT
  #include <android/log.h>
  #ifdef __LP64__
    #define LOG_TAG "nz-h64"
  #else
    #define LOG_TAG "nz-h32"
  #endif
  #define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
  #define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
  #define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#else
  #define LOGI(...) ((void)0)
  #define LOGW(...) ((void)0)
  #define LOGE(...) ((void)0)
#endif

#define KSU_INSTALL_MAGIC1 (int)0xDEADBEEF
#define KSU_INSTALL_MAGIC2 (int)0xCAFEBABE

struct ksu_get_manager_uid_cmd {
  uint32_t uid;
};

struct ksu_set_feature_cmd {
  uint32_t feature_id;
  uint64_t value;
};

struct ksu_new_get_allow_list_cmd {
  uint16_t count;
  uint16_t total_count;
  uint32_t uids[];
};

struct ksu_add_try_umount_cmd {
  uint64_t arg;
  uint32_t flags;
  uint8_t mode;
};

#define KSU_UMOUNT_GETSIZE_NEW 3
#define KSU_UMOUNT_GETLIST_NEW 4
#define KSU_UMOUNT_GETSIZE_TK  107
#define KSU_UMOUNT_GETLIST_TK  108

#define KSU_IOCTL_NEW_GET_ALLOW_LIST _IOWR('K', 6, struct ksu_new_get_allow_list_cmd)
#define KSU_IOCTL_NEW_GET_DENY_LIST  _IOWR('K', 7, struct ksu_new_get_allow_list_cmd)
#define KSU_IOCTL_GET_MANAGER_UID    _IOC(_IOC_READ, 'K', 10, 0)
#define KSU_IOCTL_SET_FEATURE        _IOC(_IOC_WRITE, 'K', 14, 0)
#define KSU_IOCTL_ADD_TRY_UMOUNT     _IOC(_IOC_WRITE, 'K', 18, 0)

static void fetch_uid_list(int ksu_fd, unsigned int ioctl_cmd,
                           uint32_t **out_uids, uint32_t *out_count) {
  *out_uids = NULL;
  *out_count = 0;

  uint16_t cap = 256;
  size_t bytes = sizeof(struct ksu_new_get_allow_list_cmd) + (size_t)cap * sizeof(uint32_t);
  struct ksu_new_get_allow_list_cmd *cmd = calloc(1, bytes);
  if (!cmd)
    return;

  cmd->count = cap;
  if (ioctl(ksu_fd, ioctl_cmd, cmd) == -1) {
    free(cmd);
    return;
  }

  if (cmd->total_count > cap) {
    cap = cmd->total_count;
    free(cmd);
    bytes = sizeof(struct ksu_new_get_allow_list_cmd) + (size_t)cap * sizeof(uint32_t);
    cmd = calloc(1, bytes);
    if (!cmd)
      return;
    cmd->count = cap;
    if (ioctl(ksu_fd, ioctl_cmd, cmd) == -1) {
      free(cmd);
      return;
    }
  }

  if (cmd->count > 0) {
    uint32_t *arr = malloc((size_t)cmd->count * sizeof(uint32_t));
    if (arr) {
      memcpy(arr, cmd->uids, (size_t)cmd->count * sizeof(uint32_t));
      *out_uids = arr;
      *out_count = cmd->count;
    }
  }

  free(cmd);
}

static void sync_ksu_umount_paths(int ksu_fd) {
  static const struct {
    uint8_t getsize;
    uint8_t getlist;
  } modes[] = {
    { KSU_UMOUNT_GETSIZE_TK, KSU_UMOUNT_GETLIST_TK },
    { KSU_UMOUNT_GETSIZE_NEW, KSU_UMOUNT_GETLIST_NEW },
  };

  size_t total_size = 0;
  uint8_t getlist_mode = KSU_UMOUNT_GETLIST_TK;
  bool got_size = false;

  for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
    total_size = 0;
    struct ksu_add_try_umount_cmd sz_cmd = {
      .arg = (uint64_t)(uintptr_t)&total_size,
      .flags = 0,
      .mode = modes[i].getsize
    };
    if (ioctl(ksu_fd, KSU_IOCTL_ADD_TRY_UMOUNT, &sz_cmd) == 0) {
      getlist_mode = modes[i].getlist;
      got_size = true;
      break;
    }
    if (errno != EINVAL)
      return;
  }

  if (!got_size || total_size == 0)
    return;

  char *buf = calloc(1, total_size + 1);
  if (!buf)
    return;

  struct ksu_add_try_umount_cmd list_cmd = {
    .arg = (uint64_t)(uintptr_t)buf,
    .flags = 0,
    .mode = getlist_mode
  };

  if (ioctl(ksu_fd, KSU_IOCTL_ADD_TRY_UMOUNT, &list_cmd) == 0) {
    prctl(NOZYGISK_PRCTL_OPTION, (unsigned long)NOZYGISK_CMD_CLEAR_UMOUNT_PATHS, 0, 0, 0);

    size_t off = 0;
    while (off < total_size) {
      const char *p = buf + off;
      size_t len = strnlen(p, total_size - off);
      if (len > 0) {
        struct nozygisk_umount_path up;
        memset(&up, 0, sizeof(up));
        snprintf(up.path, sizeof(up.path), "%s", p);
        prctl(NOZYGISK_PRCTL_OPTION, (unsigned long)NOZYGISK_CMD_ADD_UMOUNT_PATH,
              (unsigned long)&up, 0, 0);
      }
      off += len + 1;
    }
  }

  free(buf);
}

bool ksu_sync_to_kernel(bool disable_kernel_umount) {
  int ksu_fd = -1;
  syscall(SYS_reboot, KSU_INSTALL_MAGIC1, KSU_INSTALL_MAGIC2, 0, (void *)&ksu_fd);
  if (ksu_fd < 0) {
    LOGW("KernelSU fd unavailable (%s); relying on kernel-side KSU symbols", strerror(errno));
    return false;
  }

  if (disable_kernel_umount) {
    struct ksu_set_feature_cmd feat = {
      .feature_id = 1, /* kernel_umount */
      .value = 0
    };
    if (ioctl(ksu_fd, KSU_IOCTL_SET_FEATURE, &feat) == -1) {
      LOGW("KSU_IOCTL_SET_FEATURE(kernel_umount=0) failed: %s", strerror(errno));
    }
  }

  uint32_t manager_appid = (uint32_t)-1;
  struct ksu_get_manager_uid_cmd mgr_cmd = { .uid = 0 };
  if (ioctl(ksu_fd, KSU_IOCTL_GET_MANAGER_UID, &mgr_cmd) == 0) {
    manager_appid = mgr_cmd.uid;
  }

  uint32_t *allow_uids = NULL, allow_count = 0;
  uint32_t *deny_uids = NULL, deny_count = 0;
  fetch_uid_list(ksu_fd, KSU_IOCTL_NEW_GET_ALLOW_LIST, &allow_uids, &allow_count);
  fetch_uid_list(ksu_fd, KSU_IOCTL_NEW_GET_DENY_LIST, &deny_uids, &deny_count);

  struct nozygisk_ksu_state st = {
    .manager_appid = manager_appid,
    .allow_count = allow_count,
    .deny_count = deny_count,
    .allow_uids_ptr = (uint64_t)(uintptr_t)allow_uids,
    .deny_uids_ptr = (uint64_t)(uintptr_t)deny_uids
  };

  if (prctl(NOZYGISK_PRCTL_OPTION, (unsigned long)NOZYGISK_CMD_SET_KSU_STATE,
            (unsigned long)&st, 0, 0) != 0) {
    LOGE("NOZYGISK_CMD_SET_KSU_STATE failed: %s", strerror(errno));
  } else {
    LOGI("Synced KSU state (mgr=%u, allow=%u, deny=%u)",
         manager_appid, allow_count, deny_count);
  }

  sync_ksu_umount_paths(ksu_fd);

  free(allow_uids);
  free(deny_uids);
  close(ksu_fd);
  return true;
}
