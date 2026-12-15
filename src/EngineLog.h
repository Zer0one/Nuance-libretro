#pragma once

// Diagnostic lines from the emulated machine. A host can redirect them (the
// libretro core sends them to the frontend's log); by default they go to stderr.

// A message without a trailing newline.
void EngineLog(const char *text);
// A printf-style line; the caller supplies the newline.
void EngineLogf(const char *fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
  __attribute__((format(printf, 1, 2)))
#endif
  ;

// message receives EngineLog text, line receives formatted EngineLogf output.
// A null handler restores the stderr default.
void SetEngineLogHandlers(void (*message)(const char *text), void (*line)(const char *text));
