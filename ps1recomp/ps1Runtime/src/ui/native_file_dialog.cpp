// The system's own "open file" dialog, for the game-files page's mouse users
// (runtime/ui/native_file_dialog.h). Windows only (comdlg32); elsewhere the
// page offers just its own controller browser.

#include "runtime/ui/native_file_dialog.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#elif defined(__ANDROID__)
#include "runtime/platform/android.h"
#endif

namespace ps1::ui {

bool nativeFileDialogAvailable() {
#if defined(_WIN32) || defined(__ANDROID__)
  return true;
#else
  return false;
#endif
}

std::optional<std::filesystem::path> openNativeFileDialog(void *parentWindow,
                                                          const std::filesystem::path &startDir) {
#ifdef _WIN32
  wchar_t file[32768] = {};
  const std::wstring dir = startDir.wstring();
  // Double-NUL-terminated pairs: description, patterns.
  static const wchar_t kFilter[] =
      L"Disc images (*.cue;*.bin;*.iso;*.img;*.ccd;*.mds;*.mdf;*.chd;*.ecm;*.pbp;*.cso;*.ciso;*.cdi)\0"
      L"*.cue;*.bin;*.iso;*.img;*.ccd;*.mds;*.mdf;*.chd;*.ecm;*.pbp;*.cso;*.ciso;*.cdi\0"
      L"All files (*.*)\0*.*\0";
  OPENFILENAMEW ofn = {};
  ofn.lStructSize = sizeof ofn;
  ofn.hwndOwner = static_cast<HWND>(parentWindow);
  ofn.lpstrFilter = kFilter;
  ofn.nFilterIndex = 1;
  ofn.lpstrFile = file;
  ofn.nMaxFile = static_cast<DWORD>(sizeof file / sizeof file[0]);
  ofn.lpstrInitialDir = dir.empty() ? nullptr : dir.c_str();
  ofn.lpstrTitle = L"Choose your disc image";
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
  if (GetOpenFileNameW(&ofn))
    return std::filesystem::path(file);
#elif defined(__ANDROID__)
  // The system file picker (Storage Access Framework).
  (void)parentWindow;
  (void)startDir;
  if (auto p = ps1::platform::pickDiscImage())
    return std::filesystem::path(*p);
#else
  (void)parentWindow;
  (void)startDir;
#endif
  return std::nullopt;
}

} // namespace ps1::ui
