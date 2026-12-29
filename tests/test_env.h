#pragma once

// Setting and removing environment variables in tests. setenv is POSIX-only; the Windows CRT has
// _putenv_s (same effect for std::getenv).

#include <cstdlib>

namespace gt3r::test {

inline void set_env(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

inline void unset_env(const char* name) {
#ifdef _WIN32
    _putenv_s(name, ""); // an empty value removes it from the CRT environment
#else
    unsetenv(name);
#endif
}

} // namespace gt3r::test
