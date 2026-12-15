#pragma once

#if defined(_MSC_VER) && !defined(__FILE_NAME__)
#include <cstring>
#define __FILE_NAME__ (std::strrchr("\\" __FILE__, '\\') + 1)
#endif

#if defined(ENABLE_LOG) && ENABLE_LOG
  #define LOG_TAG "CODEEDITOR"
  #if defined(__ANDROID__)
    #include <android/log.h>
    #define LOGD(...) __android_log_print(ANDROID_LOG_DEBUG, LOG_TAG, __VA_ARGS__)
    #define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
    #define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
    #define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
  #elif defined(__APPLE__)
    #include <os/log.h>
    #include "core/utility.h"
    #define APPLE_LOG(level, type, ...) do { \
      auto _log_message_ = huxerui::codeeditor::StrUtil::formatString(__VA_ARGS__); \
      os_log_with_type(OS_LOG_DEFAULT, type, \
                       "[%{public}s][%{public}s] \"%{public}s\"-%{public}s:%d %{public}s", \
                       level, LOG_TAG, __FILE_NAME__, __FUNCTION__, __LINE__, _log_message_.c_str()); \
    } while (0)
    #define LOGD(...) APPLE_LOG("D", OS_LOG_TYPE_DEBUG, __VA_ARGS__)
    #define LOGI(...) APPLE_LOG("I", OS_LOG_TYPE_INFO, __VA_ARGS__)
    #define LOGW(...) APPLE_LOG("W", OS_LOG_TYPE_DEFAULT, __VA_ARGS__)
    #define LOGE(...) APPLE_LOG("E", OS_LOG_TYPE_ERROR, __VA_ARGS__)
  #else
    #include <cstdio>
    #include "core/utility.h"
    #define LOG_STDERR(level, ...) do { \
      auto _log_message_ = huxerui::codeeditor::StrUtil::formatString(__VA_ARGS__); \
      std::fprintf(stderr, "[%s][%s] \"%s\"-%s:%d %s\n", level, LOG_TAG, __FILE_NAME__, __FUNCTION__, __LINE__, _log_message_.c_str()); \
    } while (0)
    #define LOGD(...) LOG_STDERR("D", __VA_ARGS__)
    #define LOGI(...) LOG_STDERR("I", __VA_ARGS__)
    #define LOGW(...) LOG_STDERR("W", __VA_ARGS__)
    #define LOGE(...) LOG_STDERR("E", __VA_ARGS__)
  #endif
#else
  #define LOGD(...) ((void)0)
  #define LOGI(...) ((void)0)
  #define LOGW(...) ((void)0)
  #define LOGE(...) ((void)0)
#endif

#if defined(ENABLE_PERF_LOG) && ENABLE_PERF_LOG
  #include <chrono>
  #include <cstdio>
  #define PERF_LOG_PRINT(fmt, ...) std::fprintf(stderr, fmt "\n", ##__VA_ARGS__)
  class ScopedTimer {
   public:
    explicit ScopedTimer(const char* label)
        : m_label_(label), m_start_(std::chrono::high_resolution_clock::now()) {}
    ~ScopedTimer() {
      const auto end = std::chrono::high_resolution_clock::now();
      const auto us = std::chrono::duration_cast<std::chrono::microseconds>(end - m_start_).count();
      if (us >= 1000) {
        PERF_LOG_PRINT("[PERF] %s: %.2f ms", m_label_, us / 1000.0);
      } else {
        PERF_LOG_PRINT("[PERF] %s: %lld us", m_label_, static_cast<long long>(us));
      }
    }
   private:
    const char* m_label_;
    std::chrono::high_resolution_clock::time_point m_start_;
  };
  #define PERF_TIMER(label) ScopedTimer _scoped_timer_##__LINE__(label)
  #define PERF_BEGIN(name) auto _perf_start_##name = std::chrono::high_resolution_clock::now()
  #define PERF_END(name, label) do { \
    auto _perf_end_##name = std::chrono::high_resolution_clock::now(); \
    auto _perf_us_##name = std::chrono::duration_cast<std::chrono::microseconds>(_perf_end_##name - _perf_start_##name).count(); \
    if (_perf_us_##name >= 1000) { \
      PERF_LOG_PRINT("[PERF] %s: %.2f ms", label, _perf_us_##name / 1000.0); \
    } else { \
      PERF_LOG_PRINT("[PERF] %s: %lld us", label, static_cast<long long>(_perf_us_##name)); \
    } \
  } while (0)
#else
  #define PERF_TIMER(label) ((void)0)
  #define PERF_BEGIN(name) ((void)0)
  #define PERF_END(name, label) ((void)0)
#endif
