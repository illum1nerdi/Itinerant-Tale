// Android entry point and Java bridge (runtime/platform/android.h).

#include "runtime/platform/android.h"

#define SDL_MAIN_HANDLED // `main` below is main_host.cpp's, not SDL_main
#include <SDL2/SDL.h>
#include <SDL2/SDL_system.h>
#include <android/log.h>
#include <jni.h>
#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>

// main_host.cpp's main(): SDL_MAIN_HANDLED keeps its name.
int main(int argc, char *argv[]);

namespace {

constexpr const char *kTag = "ItinerantTale";

// stdout/stderr -> logcat, a line at a time. The runtime's log ring
// (log_ring.h) takes stdout/stderr over afterwards and forwards to these
// descriptors, so logcat sees everything the desktop console would.
void forwardStdioToLogcat() {
  int fds[2];
  if (pipe(fds) != 0)
    return;
  dup2(fds[1], 1);
  dup2(fds[1], 2);
  close(fds[1]);
  std::thread([rd = fds[0]] {
    std::string line;
    char buf[4096];
    for (;;) {
      const ssize_t n = read(rd, buf, sizeof buf);
      if (n <= 0)
        break;
      for (ssize_t i = 0; i < n; ++i) {
        if (buf[i] == '\n') {
          __android_log_write(ANDROID_LOG_INFO, kTag, line.c_str());
          line.clear();
        } else {
          line += buf[i];
        }
      }
      if (line.size() > 4000) { // logcat's line limit
        __android_log_write(ANDROID_LOG_INFO, kTag, line.c_str());
        line.clear();
      }
    }
  }).detach();
}

struct MainArgs {
  int argc;
  char **argv;
  int rc;
};

void *runMain(void *p) {
  auto *a = static_cast<MainArgs *>(p);
  a->rc = main(a->argc, a->argv);
  return nullptr;
}

// The file picker's answer (nativeDiscPicked), handed to the waiting thread.
std::mutex g_pickMutex;
std::condition_variable g_pickCv;
bool g_pickDone = false;
std::optional<std::string> g_pickResult;

// TouchControls.java's buttons (nativeTouchButtons, the UI thread).
std::atomic<uint32_t> g_touchButtons{0};
// Buttons pressed since the host last looked: a tap shorter than one poll
// still counts as one press (held for that one read).
std::atomic<uint32_t> g_touchPressed{0};

} // namespace

extern "C" JNIEXPORT void JNICALL
Java_io_github_itineranttale_TouchControls_nativeTouchButtons(JNIEnv *, jclass, jint mask) {
  const uint32_t now = static_cast<uint32_t>(mask);
  const uint32_t before = g_touchButtons.exchange(now, std::memory_order_acq_rel);
  g_touchPressed.fetch_or(now & ~before, std::memory_order_acq_rel);
}

extern "C" JNIEXPORT void JNICALL
Java_io_github_itineranttale_ItinerantActivity_nativeDiscPicked(JNIEnv *env, jclass,
                                                                jstring path) {
  std::optional<std::string> result;
  if (path) {
    const char *s = env->GetStringUTFChars(path, nullptr);
    result = s;
    env->ReleaseStringUTFChars(path, s);
  }
  {
    std::lock_guard<std::mutex> lock(g_pickMutex);
    g_pickResult = std::move(result);
    g_pickDone = true;
  }
  g_pickCv.notify_all();
}

namespace ps1::platform {

std::optional<std::string> pickDiscImage() {
  auto *env = static_cast<JNIEnv *>(SDL_AndroidGetJNIEnv());
  auto activity = static_cast<jobject>(SDL_AndroidGetActivity());
  if (!env || !activity)
    return std::nullopt;
  {
    std::lock_guard<std::mutex> lock(g_pickMutex);
    g_pickDone = false;
    g_pickResult.reset();
  }
  jclass cls = env->GetObjectClass(activity);
  jmethodID pick = env->GetMethodID(cls, "pickDiscImage", "()V");
  if (pick)
    env->CallVoidMethod(activity, pick);
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();
    env->ExceptionClear();
    pick = nullptr;
  }
  env->DeleteLocalRef(cls);
  env->DeleteLocalRef(activity);
  if (!pick)
    return std::nullopt;
  std::fprintf(stdout, "[android] waiting for the file picker\n");
  std::unique_lock<std::mutex> lock(g_pickMutex);
  g_pickCv.wait(lock, [] { return g_pickDone; });
  return g_pickResult;
}

uint32_t touchButtons() {
  const uint32_t pressed = g_touchPressed.exchange(0, std::memory_order_acq_rel);
  return g_touchButtons.load(std::memory_order_acquire) | pressed;
}

void setTouchControls(bool enabled, int opacityPercent, int pictureAspectX100) {
  auto *env = static_cast<JNIEnv *>(SDL_AndroidGetJNIEnv());
  auto activity = static_cast<jobject>(SDL_AndroidGetActivity());
  if (!env || !activity)
    return;
  jclass cls = env->GetObjectClass(activity);
  if (jmethodID m = env->GetMethodID(cls, "setTouchControls", "(ZII)V"))
    env->CallVoidMethod(activity, m, static_cast<jboolean>(enabled), static_cast<jint>(opacityPercent),
                        static_cast<jint>(pictureAspectX100));
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();
    env->ExceptionClear();
  }
  env->DeleteLocalRef(cls);
  env->DeleteLocalRef(activity);
}

} // namespace ps1::platform

// SDLActivity's entry point (on its own Java thread, 1 MB of stack).
extern "C" __attribute__((visibility("default"))) int SDL_main(int argc, char *argv[]) {
  forwardStdioToLogcat();
  // The app's external files folder (Android/data/<package>/files: adb can
  // reach it, and it is removed with the app). ItinerantActivity unpacked
  // configs/ and assets/ there; memcards/, settings.toml, game_assets/ and
  // bug_reports/ are created there as relative paths, as on desktop.
  const char *home = SDL_AndroidGetExternalStoragePath();
  if (!home || chdir(home) != 0) {
    home = SDL_AndroidGetInternalStoragePath();
    if (!home || chdir(home) != 0)
      __android_log_write(ANDROID_LOG_ERROR, kTag, "no app storage folder: files go to /");
  }
  __android_log_print(ANDROID_LOG_INFO, kTag, "home: %s", home ? home : "(none)");

  // main() keeps the emulated RAM/VRAM on its stack (the desktop reserves
  // 64 MB for it): run it on a thread with that much.
  MainArgs args{argc, argv, 1};
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, ps1::platform::BigStackThread::kDefaultStack);
  pthread_t t;
  if (pthread_create(&t, &attr, runMain, &args) != 0) {
    pthread_attr_destroy(&attr);
    __android_log_write(ANDROID_LOG_ERROR, kTag, "can't start the main thread");
    return 1;
  }
  pthread_attr_destroy(&attr);
  pthread_join(t, nullptr);
  __android_log_print(ANDROID_LOG_INFO, kTag, "main() returned %d", args.rc);
  return args.rc;
}
