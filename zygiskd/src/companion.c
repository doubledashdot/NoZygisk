#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <linux/limits.h>

#include "../../loader/src/include/nozygisk_uapi.h"
#include "companion.h"

#ifdef ZYGISK_ENABLE_LOGCAT
  #include <android/log.h>
  #ifdef __LP64__
    #define LOG_TAG "nz-c64"
  #else
    #define LOG_TAG "nz-c32"
  #endif
  #define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
  #define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#else
  #define LOGI(...) ((void)0)
  #define LOGE(...) ((void)0)
#endif

typedef void (*zygisk_companion_entry)(int);

struct companion_module_thread_args {
  int fd;
  zygisk_companion_entry entry;
};

static zygisk_companion_entry load_module(int fd) {
  char path[PATH_MAX];
  snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);

  void *handle = dlopen(path, RTLD_NOW);
  if (!handle) {
    LOGE("Failed to dlopen module: %s", dlerror());
    return NULL;
  }

  void *entry = dlsym(handle, "zygisk_companion_entry");
  if (!entry) {
    LOGE("Failed to dlsym zygisk_companion_entry: %s", dlerror());
    dlclose(handle);
    return NULL;
  }

  /* NOTE: ISO C forbids direct object-to-function pointer cast under -Wpedantic */
  zygisk_companion_entry fn = NULL;
  memcpy(&fn, &entry, sizeof(fn));
  return fn;
}

static void *entry_thread(void *arg) {
  struct companion_module_thread_args *args = (struct companion_module_thread_args *)arg;
  int fd = args->fd;
  zygisk_companion_entry module_entry = args->entry;

  struct stat st0 = { 0 };
  if (fstat(fd, &st0) == -1) {
    LOGE("Failed to stat client fd %d: %s", fd, strerror(errno));
    close(fd);
    free(args);
    return NULL;
  }

  module_entry(fd);

  struct stat st1;
  if (fstat(fd, &st1) != -1 && st0.st_ino == st1.st_ino) {
    close(fd);
  }

  free(args);
  return NULL;
}

static bool dispatch_client_fd(int client_fd, zygisk_companion_entry module_entry, const char *name) {
  (void)name;
  uint8_t ack = 1;
  ssize_t written = write(client_fd, &ack, sizeof(ack));
  if (written != (ssize_t)sizeof(ack)) {
    LOGE("Failed to send companion ack for %s: %s", name, strerror(errno));
    close(client_fd);
    return false;
  }

  struct companion_module_thread_args *args = malloc(sizeof(*args));
  if (!args) {
    LOGE("Failed to allocate thread args for %s", name);
    close(client_fd);
    return false;
  }

  args->fd = client_fd;
  args->entry = module_entry;

  pthread_t thread;
  if (pthread_create(&thread, NULL, entry_thread, args) != 0) {
    LOGE("Failed to create companion thread for %s", name);
    close(client_fd);
    free(args);
    return false;
  }

  pthread_detach(thread);
  return true;
}

void companion_entry(uint64_t req_id) {
  struct nozygisk_companion_claim claim;
  memset(&claim, 0, sizeof(claim));

  if (prctl(NOZYGISK_PRCTL_OPTION, (unsigned long)NOZYGISK_CMD_CLAIM_COMPANION,
            (unsigned long)req_id, (unsigned long)&claim, 0) != 0) {
    LOGE("Failed to claim companion req %llu: %s",
         (unsigned long long)req_id, strerror(errno));
    return;
  }

  LOGI("Claimed companion for \"%s\" (idx=%u, 64=%u, lib_fd=%d, sock_fd=%d)",
       claim.name, claim.module_index, claim.is_64bit, claim.lib_fd, claim.sock_fd);

  zygisk_companion_entry module_entry = load_module(claim.lib_fd);
  close(claim.lib_fd);

  if (!module_entry) {
    LOGI("Module \"%s\" has no zygisk_companion_entry", claim.name);
    close(claim.sock_fd);
    return;
  }

  struct sigaction sa = { .sa_handler = SIG_IGN };
  sigaction(SIGPIPE, &sa, NULL);

  if (!dispatch_client_fd(claim.sock_fd, module_entry, claim.name)) {
    return;
  }

  for (;;) {
    int32_t next_fd = -1;
    if (prctl(NOZYGISK_PRCTL_OPTION, (unsigned long)NOZYGISK_CMD_WAIT_COMPANION,
              (unsigned long)claim.module_index, (unsigned long)claim.is_64bit,
              (unsigned long)&next_fd) != 0) {
      if (errno == EINTR)
        continue;
      LOGI("Companion loop ended for \"%s\": %s", claim.name, strerror(errno));
      break;
    }

    if (next_fd >= 0) {
      dispatch_client_fd(next_fd, module_entry, claim.name);
    }
  }
}
