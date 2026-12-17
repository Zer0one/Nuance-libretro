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

// A short notice for the user: a function the selected mode does not offer, in the form
// "<function> not supported with <selector>: <value>". The libretro core shows it in RetroArch's
// notification overlay; by default (the standalone app) it goes to stderr, the app's log.
void EngineNotice(const char *text);
void SetEngineNoticeHandler(void (*notice)(const char *text));

// message receives EngineLog text, line receives formatted EngineLogf output.
// A null handler restores the stderr default.
void SetEngineLogHandlers(void (*message)(const char *text), void (*line)(const char *text));
