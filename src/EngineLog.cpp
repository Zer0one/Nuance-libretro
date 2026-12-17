#include "EngineLog.h"

#include <cstdarg>
#include <cstdio>

namespace {
void StderrMessage(const char *text) { fprintf(stderr, "%s\n", text); }
void StderrLine(const char *text) { fputs(text, stderr); }

void (*messageHandler)(const char *) = StderrMessage;
void (*lineHandler)(const char *) = StderrLine;
void (*noticeHandler)(const char *) = StderrMessage;
}

void EngineNotice(const char *text)
{
  noticeHandler(text);
}

void SetEngineNoticeHandler(void (*notice)(const char *))
{
  noticeHandler = notice ? notice : StderrMessage;
}

void EngineLog(const char *text)
{
  messageHandler(text);
}

void EngineLogf(const char *fmt, ...)
{
  char line[2048];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  lineHandler(line);
}

void SetEngineLogHandlers(void (*message)(const char *), void (*line)(const char *))
{
  messageHandler = message ? message : StderrMessage;
  lineHandler = line ? line : StderrLine;
}
