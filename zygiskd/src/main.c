#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <linux/limits.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../loader/src/include/nozygisk_uapi.h"
#include "companion.h"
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

#define MODULE_BASE_DIR "/data/adb/modules/rezygisk"
#define MODULES_DIR     "/data/adb/modules"
#define STATE_JSON_PATH "/data/adb/rezygisk/state.json"
#define MODULE_PROP     MODULE_BASE_DIR "/module.prop"

#if defined(__aarch64__) || defined(__arm__)
  #define ARCH64_STR "arm64-v8a"
  #define ARCH32_STR "armeabi-v7a"
#elif defined(__x86_64__) || defined(__i386__)
  #define ARCH64_STR "x86_64"
  #define ARCH32_STR "x86"
#else
  #error "Unsupported architecture"
#endif

static long nz_prctl(unsigned long cmd, unsigned long arg3,
                     unsigned long arg4, unsigned long arg5) {
  return prctl(NOZYGISK_PRCTL_OPTION, cmd, arg3, arg4, arg5);
}

static bool ping_driver(void) {
  uint32_t ver = 0;
  if (nz_prctl(NOZYGISK_CMD_PING, (unsigned long)&ver, 0, 0) != 0) {
    LOGE("NoZygisk kernel driver not available: %s", strerror(errno));
    return false;
  }

  if (ver != NOZYGISK_UAPI_VERSION) {
    LOGW("Kernel driver UAPI version mismatch (%u != %u)", ver, NOZYGISK_UAPI_VERSION);
  }
  return true;
}

static bool register_payload_lib(bool is_64bit, const char *path) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return false;

  struct nozygisk_lib_reg reg;
  memset(&reg, 0, sizeof(reg));
  reg.is_64bit = is_64bit ? 1U : 0U;
  reg.lib_fd = fd;
  snprintf(reg.lib_path, sizeof(reg.lib_path), "%s", path);

  long ret = nz_prctl(NOZYGISK_CMD_REGISTER_LIB, (unsigned long)&reg, 0, 0);
  close(fd);

  if (ret != 0) {
    LOGE("Failed to register %s: %s", path, strerror(errno));
    return false;
  }

  LOGI("Registered %s-bit payload: %s", is_64bit ? "64" : "32", path);
  return true;
}

static void register_all_modules(void) {
  nz_prctl(NOZYGISK_CMD_CLEAR_MODULES, 0, 0, 0);

  DIR *dir = opendir(MODULES_DIR);
  if (!dir) {
    LOGE("Failed to open %s: %s", MODULES_DIR, strerror(errno));
    return;
  }

  struct dirent *entry;
  while ((entry = readdir(dir)) != NULL) {
    if (strcmp(entry->d_name, ".") == 0 ||
        strcmp(entry->d_name, "..") == 0 ||
        strcmp(entry->d_name, "rezygisk") == 0)
      continue;

    char mod_dir[PATH_MAX];
    snprintf(mod_dir, sizeof(mod_dir), "%s/%s", MODULES_DIR, entry->d_name);

    if (entry->d_type != DT_DIR) {
      if (entry->d_type != DT_UNKNOWN && entry->d_type != DT_LNK)
        continue;
      struct stat dst;
      if (stat(mod_dir, &dst) != 0 || !S_ISDIR(dst.st_mode))
        continue;
    }

    char disabled[PATH_MAX];
    snprintf(disabled, sizeof(disabled), "%s/disable", mod_dir);
    if (access(disabled, F_OK) == 0)
      continue;

    char so64[PATH_MAX];
    char so32[PATH_MAX];
    snprintf(so64, sizeof(so64), "%s/zygisk/" ARCH64_STR ".so", mod_dir);
    snprintf(so32, sizeof(so32), "%s/zygisk/" ARCH32_STR ".so", mod_dir);

    int fd64 = open(so64, O_RDONLY | O_CLOEXEC);
    int fd32 = open(so32, O_RDONLY | O_CLOEXEC);
    if (fd64 < 0 && fd32 < 0)
      continue;

    int dir_fd = open(mod_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    struct nozygisk_module_reg reg;
    memset(&reg, 0, sizeof(reg));
    if (fd64 >= 0) {
      reg.arch_flags |= NOZYGISK_MOD_ARCH_64;
      snprintf(reg.so64_path, sizeof(reg.so64_path), "%s", so64);
    }
    if (fd32 >= 0) {
      reg.arch_flags |= NOZYGISK_MOD_ARCH_32;
      snprintf(reg.so32_path, sizeof(reg.so32_path), "%s", so32);
    }
    reg.so64_fd = fd64;
    reg.so32_fd = fd32;
    reg.dir_fd = dir_fd;
    snprintf(reg.name, sizeof(reg.name), "%s", entry->d_name);
    snprintf(reg.dir_path, sizeof(reg.dir_path), "%s", mod_dir);

    if (nz_prctl(NOZYGISK_CMD_ADD_MODULE, (unsigned long)&reg, 0, 0) != 0) {
      LOGE("Failed to register module %s: %s", entry->d_name, strerror(errno));
    } else {
      LOGI("Registered module %s (arch=0x%x)", entry->d_name, reg.arch_flags);
    }

    if (fd64 >= 0) close(fd64);
    if (fd32 >= 0) close(fd32);
    if (dir_fd >= 0) close(dir_fd);
  }

  closedir(dir);
}

static void update_status_files(void) {
  struct nozygisk_info info;
  memset(&info, 0, sizeof(info));

  bool driver_ok = (nz_prctl(NOZYGISK_CMD_GET_INFO, (unsigned long)&info, 0, 0) == 0);
  bool enabled = driver_ok && ((info.config_flags & NOZYGISK_CFG_ENABLED) != 0);
  bool has64 = (access(MODULE_BASE_DIR "/lib64/libzygisk.so", F_OK) == 0);
  bool has32 = (access(MODULE_BASE_DIR "/lib/libzygisk.so", F_OK) == 0);

  /* Update module.prop description line */
  FILE *orig = fopen(MODULE_PROP, "r");
  if (orig) {
    char pre[1024] = { 0 };
    char post[1024] = { 0 };
    char line[1024];
    bool after = false;

    while (fgets(line, sizeof(line), orig) != NULL) {
      if (!after && strncmp(line, "description=", strlen("description=")) == 0) {
        strncat(pre, "description=", sizeof(pre) - strlen(pre) - 1);
        const char *desc = line + strlen("description=");
        if (desc[0] == '[') {
          const char *end_bracket = strstr(desc, "] ");
          if (end_bracket)
            desc = end_bracket + 2;
        }
        strncat(post, desc, sizeof(post) - strlen(post) - 1);
        after = true;
        continue;
      }
      if (after)
        strncat(post, line, sizeof(post) - strlen(post) - 1);
      else
        strncat(pre, line, sizeof(pre) - strlen(pre) - 1);
    }
    fclose(orig);

    FILE *prop = fopen(MODULE_PROP, "w");
    if (prop) {
      char status_text[256];
      if (!driver_ok) {
        snprintf(status_text, sizeof(status_text), "Status: ❌ (Kernel driver missing)");
      } else {
        snprintf(status_text, sizeof(status_text), "Status: %s",
                 enabled ? "✅" : "⛔");
        if (has64) {
          strncat(status_text,
                  info.zygote64_injected ? ", NoZygisk 64-bit: ✅" : ", NoZygisk 64-bit: ⚠️",
                  sizeof(status_text) - strlen(status_text) - 1);
        }
        if (has32) {
          strncat(status_text,
                  info.zygote32_injected ? ", NoZygisk 32-bit: ✅" : ", NoZygisk 32-bit: ⚠️",
                  sizeof(status_text) - strlen(status_text) - 1);
        }
      }
      fprintf(prop, "%s[%s] %s", pre, status_text, post);
      fclose(prop);
    }
  }

  /* Update state.json for WebUI */
  FILE *json = fopen(STATE_JSON_PATH, "w");
  if (json) {
    int monitor_state = !driver_ok ? 3 : (enabled ? 0 : 2);
    fprintf(json, "{\n");
    fprintf(json, "  \"root\": \"KernelSU\",\n");
    fprintf(json, "  \"monitor\": {\n");
    fprintf(json, "    \"state\": \"%d\"\n", monitor_state);
    fprintf(json, "  },\n");
    fprintf(json, "  \"rezygiskd\": {\n");

    if (has64) {
      fprintf(json, "    \"64\": {\n");
      fprintf(json, "      \"state\": %d,\n", driver_ok ? 1 : 0);
      fprintf(json, "      \"modules\": [");
      bool first = true;
      for (uint32_t i = 0; i < info.modules_count && i < NOZYGISK_MAX_MODULES; i++) {
        if ((info.module_arch_flags[i] & NOZYGISK_MOD_ARCH_64) == 0)
          continue;
        fprintf(json, "%s\"%s\"", first ? "" : ", ", info.module_names[i]);
        first = false;
      }
      fprintf(json, "]\n");
      fprintf(json, "    }%s\n", has32 ? "," : "");
    }

    if (has32) {
      fprintf(json, "    \"32\": {\n");
      fprintf(json, "      \"state\": %d,\n", driver_ok ? 1 : 0);
      fprintf(json, "      \"modules\": [");
      bool first = true;
      for (uint32_t i = 0; i < info.modules_count && i < NOZYGISK_MAX_MODULES; i++) {
        if ((info.module_arch_flags[i] & NOZYGISK_MOD_ARCH_32) == 0)
          continue;
        fprintf(json, "%s\"%s\"", first ? "" : ", ", info.module_names[i]);
        first = false;
      }
      fprintf(json, "]\n");
      fprintf(json, "    }\n");
    }

    fprintf(json, "  },\n");
    fprintf(json, "  \"zygote\": {\n");
    if (has64) {
      fprintf(json, "    \"64\": %u%s\n", info.zygote64_injected ? 1U : 0U, has32 ? "," : "");
    }
    if (has32) {
      fprintf(json, "    \"32\": %u\n", info.zygote32_injected ? 1U : 0U);
    }
    fprintf(json, "  }\n");
    fprintf(json, "}\n");
    fclose(json);
  }
}

static int cmd_init(void) {
  if (!ping_driver()) {
    update_status_files();
    return 1;
  }

  register_payload_lib(true, MODULE_BASE_DIR "/lib64/libzygisk.so");
  register_payload_lib(false, MODULE_BASE_DIR "/lib/libzygisk.so");

  register_all_modules();
  ksu_sync_to_kernel(true);

  struct nozygisk_config cfg;
  memset(&cfg, 0, sizeof(cfg));
  cfg.version = NOZYGISK_UAPI_VERSION;
  cfg.flags = NOZYGISK_CFG_ENABLED;
  snprintf(cfg.companion64_path, sizeof(cfg.companion64_path),
           "%s", MODULE_BASE_DIR "/bin/nozygisk-helper64");
  snprintf(cfg.companion32_path, sizeof(cfg.companion32_path),
           "%s", MODULE_BASE_DIR "/bin/nozygisk-helper32");

  if (nz_prctl(NOZYGISK_CMD_SET_CONFIG, (unsigned long)&cfg, 0, 0) != 0) {
    LOGE("NOZYGISK_CMD_SET_CONFIG failed: %s", strerror(errno));
    return 1;
  }

  update_status_files();
  return 0;
}

static int cmd_sync(void) {
  if (!ping_driver()) {
    update_status_files();
    return 1;
  }

  ksu_sync_to_kernel(false);
  update_status_files();
  return 0;
}

static int cmd_ctl(const char *action) {
  if (!ping_driver())
    return 1;

  struct nozygisk_info info;
  memset(&info, 0, sizeof(info));
  if (nz_prctl(NOZYGISK_CMD_GET_INFO, (unsigned long)&info, 0, 0) != 0)
    return 1;

  struct nozygisk_config cfg;
  memset(&cfg, 0, sizeof(cfg));
  cfg.version = NOZYGISK_UAPI_VERSION;
  cfg.flags = info.config_flags;

  if (strcmp(action, "start") == 0)
    cfg.flags |= NOZYGISK_CFG_ENABLED;
  else if (strcmp(action, "stop") == 0 || strcmp(action, "exit") == 0)
    cfg.flags &= ~NOZYGISK_CFG_ENABLED;
  else {
    fprintf(stderr, "Usage: nozygisk-helper ctl <start|stop|exit>\n");
    return 1;
  }

  if (nz_prctl(NOZYGISK_CMD_SET_CONFIG, (unsigned long)&cfg, 0, 0) != 0) {
    fprintf(stderr, "Failed to update config: %s\n", strerror(errno));
    return 1;
  }

  update_status_files();
  printf("NoZygisk: command '%s' applied\n", action);
  return 0;
}

static int cmd_info(void) {
  struct nozygisk_info info;
  memset(&info, 0, sizeof(info));
  if (nz_prctl(NOZYGISK_CMD_GET_INFO, (unsigned long)&info, 0, 0) != 0) {
    fprintf(stderr, "Failed to query kernel driver: %s\n", strerror(errno));
    return 1;
  }

  printf("NoZygisk Kernel Driver (UAPI v%u)\n", info.uapi_version);
  printf("Enabled: %s\n", (info.config_flags & NOZYGISK_CFG_ENABLED) ? "yes" : "no");
  printf("Zygote64: %s (pid=%d)\n",
         info.zygote64_injected ? "injected" : "not injected", info.zygote64_pid);
  printf("Zygote32: %s (pid=%d)\n",
         info.zygote32_injected ? "injected" : "not injected", info.zygote32_pid);
  printf("Modules (%u):\n", info.modules_count);
  for (uint32_t i = 0; i < info.modules_count && i < NOZYGISK_MAX_MODULES; i++) {
    printf(" - %s (arch=0x%x)\n", info.module_names[i], info.module_arch_flags[i]);
  }
  return 0;
}

int main(int argc, char *argv[]) {
  if (argc < 2) {
    printf("NoZygisk Helper %s\n", ZKSU_VERSION);
    printf("Usage: %s <init|sync|ctl <start|stop|exit>|companion <req_id>|info|version>\n",
           argv[0]);
    return 1;
  }

  if (strcmp(argv[1], "init") == 0) {
    return cmd_init();
  } else if (strcmp(argv[1], "sync") == 0) {
    return cmd_sync();
  } else if (strcmp(argv[1], "ctl") == 0) {
    if (argc < 3) {
      fprintf(stderr, "Usage: %s ctl <start|stop|exit>\n", argv[0]);
      return 1;
    }
    return cmd_ctl(argv[2]);
  } else if (strcmp(argv[1], "companion") == 0) {
    if (argc < 3) {
      LOGE("Usage: nozygisk-helper companion <req_id>");
      return 1;
    }
    uint64_t req_id = strtoull(argv[2], NULL, 10);
    companion_entry(req_id);
    return 0;
  } else if (strcmp(argv[1], "info") == 0) {
    return cmd_info();
  } else if (strcmp(argv[1], "version") == 0) {
    printf("NoZygisk Helper %s\n", ZKSU_VERSION);
    return 0;
  }

  fprintf(stderr, "Unknown command: %s\n", argv[1]);
  return 1;
}
