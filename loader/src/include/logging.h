#ifndef LOGGING_H
#define LOGGING_H

#include <errno.h>
#include <string.h>

#include "misc.h"

#ifdef ZYGISK_ENABLE_LOGCAT
  #include <android/log.h>
  #ifndef LOG_TAG
    #define LOG_TAG "linker-ext" LP_SELECT("32", "64")
  #endif
  #define LOGD(...) __android_log_print(ANDROID_LOG_DEBUG, LOG_TAG, __VA_ARGS__)
  #define LOGV(...) __android_log_print(ANDROID_LOG_VERBOSE, LOG_TAG, __VA_ARGS__)
  #define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
  #define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
  #define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
  #define LOGF(...) __android_log_print(ANDROID_LOG_FATAL, LOG_TAG, __VA_ARGS__)
  #define PLOGE(fmt, args...) LOGE(fmt " failed with %d: %s", ##args, errno, strerror(errno))
#else
  #define LOGD(...) ((void)0)
  #define LOGV(...) ((void)0)
  #define LOGI(...) ((void)0)
  #define LOGW(...) ((void)0)
  #define LOGE(...) ((void)0)
  #define LOGF(...) ((void)0)
  #define PLOGE(fmt, ...) ((void)0)
#endif

#endif /* LOGGING_H */
