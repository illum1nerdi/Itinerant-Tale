#pragma once

// POSIX setenv/unsetenv for the tests on Windows (MinGW lacks them).

#include <cstdlib>

#ifdef _WIN32
inline int setenv(const char *name, const char *value, int /*overwrite*/) {
  return _putenv_s(name, value);
}
inline int unsetenv(const char *name) { return _putenv_s(name, ""); }
#endif
