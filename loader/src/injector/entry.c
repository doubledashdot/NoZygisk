#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>

#include "daemon.h"
#include "hook.h"
#include "logging.h"
#include "misc.h"
#include "registers.h"

struct self_phdr_ctx {
  uintptr_t entry_addr;
  void *base_addr;
  size_t total_size;
  bool found;
};

static int find_self_phdr_cb(struct dl_phdr_info *info, size_t size, void *data) {
  (void)size;
  struct self_phdr_ctx *ctx = (struct self_phdr_ctx *)data;

  uintptr_t min_vaddr = UINTPTR_MAX;
  uintptr_t max_vaddr = 0;
  bool contains_entry = false;

  for (ElfW(Half) i = 0; i < info->dlpi_phnum; i++) {
    const ElfW(Phdr) *phdr = &info->dlpi_phdr[i];
    if (phdr->p_type != PT_LOAD)
      continue;

    uintptr_t seg_start = (uintptr_t)info->dlpi_addr + phdr->p_vaddr;
    uintptr_t seg_end = seg_start + phdr->p_memsz;

    if (ctx->entry_addr >= seg_start && ctx->entry_addr < seg_end)
      contains_entry = true;

    if (phdr->p_vaddr < min_vaddr)
      min_vaddr = phdr->p_vaddr;
    if (seg_end > max_vaddr)
      max_vaddr = seg_end;
  }

  if (contains_entry && min_vaddr != UINTPTR_MAX) {
    long page_sz = sysconf(_SC_PAGESIZE);
    size_t ps = page_sz > 0 ? (size_t)page_sz : 4096;
    uintptr_t start = ((uintptr_t)info->dlpi_addr + min_vaddr) & ~(ps - 1);
    uintptr_t end = (max_vaddr + ps - 1) & ~(ps - 1);

    ctx->base_addr = (void *)start;
    ctx->total_size = (size_t)(end - start);
    ctx->found = true;
    return 1;
  }

  return 0;
}

__attribute__((visibility("default")))
void entry(void *dl_handle, int tango_flag) {
  (void)tango_flag;
  LOGD("NoZygisk%s library injected, version %s", tango_flag ? " [TANGO]" : "", ZKSU_VERSION);

  self_handle = dl_handle;
  dlclose_fn = (int (*)(void *, size_t))dlsym(RTLD_DEFAULT, "dlclose");

  struct self_phdr_ctx phdr_ctx = {
    .entry_addr = (uintptr_t)(void *)entry,
    .base_addr = NULL,
    .total_size = 0,
    .found = false
  };
  dl_iterate_phdr(find_self_phdr_cb, &phdr_ctx);

  Dl_info dli = { 0 };
  if (dladdr((void *)entry, &dli)) {
    if (!phdr_ctx.found)
      start_addr = dli.dli_fbase;
    else
      start_addr = phdr_ctx.base_addr;

    block_size = phdr_ctx.total_size;

    if (dli.dli_fname) {
      struct stat self_stat;
      if (stat(dli.dli_fname, &self_stat) == 0) {
        self_dev = self_stat.st_dev;
        self_ino = self_stat.st_ino;
      }
    }
  } else if (phdr_ctx.found) {
    start_addr = phdr_ctx.base_addr;
    block_size = phdr_ctx.total_size;
  }

  LOGD("start plt hooking (base=%p, size=%zu, handle=%p)", start_addr, block_size, self_handle);
  hook_functions();

  if (!rezygiskd_zygote_injected()) {
    LOGE("Failed to notify kernel driver of zygote injection");
    registers_clear();
    return;
  }

  LOGD("Zygisk library initialization done");
  registers_clear();
}
