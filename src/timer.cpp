#include "basetypes.h"
#include <ctime>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include "byteswap.h"
#include "NuonEnvironment.h"
#include "timer.h"
#include "mpe.h"

extern NuonEnvironment nuonEnv;

extern _LARGE_INTEGER tickFrequency;
_LARGE_INTEGER ticksAtBootTime;

static uint32 deterministicCyclesPerUs = 0; // 0 = host clock

// Emulated date at boot in deterministic mode (2001-01-01 00:00:00 UTC), so _TimeOfDay is the same on every run
constexpr time_t DETERMINISTIC_EPOCH = 978307200;

// _TimeOfDay starts from the host's local time when the machine starts and then follows the guest clock,
// so a run, a load, Run-Ahead and netplay see the same time of day (a deviation from the official core,
// which reads the host's clock at every call)
static int64 timeOfDayStart;
static int32 timeOfDayUtcOffset, timeOfDayZoneWest, timeOfDayDst;

static int64 DaysFromCivil(int64 y, const int64 m, const int64 d)
{
  y -= m <= 2;
  const int64 era = (y >= 0 ? y : y - 399) / 400;
  const int64 yoe = y - era * 400;
  const int64 doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int64 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

static void CivilFromDays(int64 z, int32 &y, int32 &m, int32 &d)
{
  z += 719468;
  const int64 era = (z >= 0 ? z : z - 146096) / 146097;
  const int64 doe = z - era * 146097;
  const int64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const int64 mp = (5 * doy + 2) / 153;
  d = int32(doy - (153 * mp + 2) / 5 + 1);
  m = int32(mp < 10 ? mp + 3 : mp - 9);
  y = int32(yoe + era * 400 + (m <= 2));
}

static void StartTimeOfDay()
{
  if(deterministicCyclesPerUs)
  {
    // UTC, so the result does not depend on the host's time zone either
    timeOfDayStart = DETERMINISTIC_EPOCH;
    timeOfDayUtcOffset = timeOfDayZoneWest = timeOfDayDst = 0;
    return;
  }
  const time_t now = time(nullptr);
  struct tm local;
  localtime_s(&local,&now);
  long zone;
#if defined(__MINGW32__) || defined(__MINGW64__)
  // MinGW's libmsvcrt doesn't always export _get_timezone; tzset()+_timezone is equivalent and universally available
  tzset();
  zone = _timezone;
#else
  _get_timezone(&zone);
#endif
  timeOfDayStart = (int64)now;
  // The local time's fields read as UTC, less the time itself: the offset with daylight saving time
  timeOfDayUtcOffset = int32(DaysFromCivil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday) * 86400 +
    local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec - timeOfDayStart);
  timeOfDayZoneWest = (int32)zone;
  timeOfDayDst = local.tm_isdst > 0 ? 1 : local.tm_isdst == 0 ? 0 : -1;
}

//

typedef LONG(CALLBACK* NTSETTIMERRESOLUTION)(IN ULONG DesiredTime,
	IN BOOLEAN SetResolution,
	OUT PULONG ActualTime);
static NTSETTIMERRESOLUTION NtSetTimerResolution;

typedef LONG(CALLBACK* NTQUERYTIMERRESOLUTION)(OUT PULONG MaximumTime,
	OUT PULONG MinimumTime,
	OUT PULONG CurrentTime);
static NTQUERYTIMERRESOLUTION NtQueryTimerResolution;

static HMODULE hNtDll = NULL;
static ULONG win_timer_old_period = -1;

static TIMECAPS win_timer_caps;
static MMRESULT win_timer_result = TIMERR_NOCANDO;

static void set_lowest_possible_win_timer_resolution()
{
	// First crank up the multimedia timer resolution to its max
	// this gives the system much finer timeslices (usually 1-2ms)
	win_timer_result = timeGetDevCaps(&win_timer_caps, sizeof(win_timer_caps));
	if (win_timer_result == TIMERR_NOERROR)
		timeBeginPeriod(win_timer_caps.wPeriodMin);

	// Then try the even finer sliced (usually 0.5ms) low level variant
	hNtDll = LoadLibrary("NtDll.dll");
	if (hNtDll) {
		NtQueryTimerResolution = (NTQUERYTIMERRESOLUTION)GetProcAddress(hNtDll, "NtQueryTimerResolution");
		NtSetTimerResolution = (NTSETTIMERRESOLUTION)GetProcAddress(hNtDll, "NtSetTimerResolution");
		if (NtQueryTimerResolution && NtSetTimerResolution) {
			ULONG min_period, tmp;
			NtQueryTimerResolution(&tmp, &min_period, &win_timer_old_period);
			if (min_period < 4500) // just to not screw around too much with the time (i.e. potential timer improvements in future HW/OSs), limit timer period to 0.45ms (picked 0.45 here instead of 0.5 as apparently some current setups can feature values just slightly below 0.5, so just leave them at this native rate then)
				min_period = 5000;
			if (min_period < 10000) // only set this if smaller 1ms, cause otherwise timeBeginPeriod already did the job
				NtSetTimerResolution(min_period, TRUE, &tmp);
			else
				win_timer_old_period = -1;
		}
	}
}

static void restore_win_timer_resolution()
{
	// restore both timer resolutions

	if (hNtDll) {
		if (win_timer_old_period != -1)
		{
			ULONG tmp;
			NtSetTimerResolution(win_timer_old_period, FALSE, &tmp);
			win_timer_old_period = -1;
		}
		FreeLibrary(hNtDll);
		hNtDll = NULL;
	}

	if (win_timer_result == TIMERR_NOERROR)
	{
		timeEndPeriod(win_timer_caps.wPeriodMin);
		win_timer_result = TIMERR_NOCANDO;
	}
}

//

// The worker owns this clock during a requested field. The frontend can
// change or restore it once the worker has handed the field back.
static bool frameClock;
// Guest time stands at 0 from Init to the first field: the time that the host takes to load a program
// is not the machine's, and a program that reads the clock (Iron Soldier 3) would differ in each run.
static bool guestClockStarted;
static uint64 clockBase, hostBase;
static uint32 systemTimer2PeriodUs;
static uint64 systemTimer2DeadlineUs;

uint64 GuestTimeUs(uint64 hostNow)
{
  return frameClock || !guestClockStarted ? clockBase : clockBase + (hostNow - hostBase);
}

void StartGuestClock(uint64 hostNow)
{
  if (guestClockStarted) return;
  guestClockStarted = true;
  hostBase = hostNow;
}

GuestClockState CaptureGuestClock(uint64 hostNow)
{
  return {GuestTimeUs(hostNow), systemTimer2DeadlineUs, systemTimer2PeriodUs,
          timeOfDayStart, timeOfDayUtcOffset, timeOfDayZoneWest, timeOfDayDst};
}

void RestoreGuestClock(const GuestClockState &state, uint64 hostNow)
{
  clockBase = state.elapsedUs;
  hostBase = hostNow;
  guestClockStarted = true;
  systemTimer2DeadlineUs = state.timer2DeadlineUs;
  systemTimer2PeriodUs = state.timer2PeriodUs;
  timeOfDayStart = state.timeOfDayStart;
  timeOfDayUtcOffset = state.timeOfDayUtcOffset;
  timeOfDayZoneWest = state.timeOfDayZoneWest;
  timeOfDayDst = state.timeOfDayDst;
}

bool SetFrameClock(bool enabled)
{
  const bool previous = frameClock;
  const uint64 now = useconds_since_start();
  clockBase = GuestTimeUs(now);
  hostBase = now;
  frameClock = enabled;
  return previous;
}

void AdvanceFrameClock(uint64 deltaUs)
{
  clockBase += deltaUs;
}

void InitializeTimingMethod(void)
{
  clockBase = hostBase = 0;
  guestClockStarted = false;
  StartTimeOfDay();
  set_lowest_possible_win_timer_resolution();

  const bool available = (QueryPerformanceFrequency((_LARGE_INTEGER *)&tickFrequency) != 0);
  assert(available);

  QueryPerformanceCounter((_LARGE_INTEGER *)&ticksAtBootTime);
}

void DeInitTimingMethod(void)
{
  restore_win_timer_resolution();
}

void TimeOfDay(MPE &mpe)
{
  const uint32 getset = mpe.regs[1];

  if(getset == 0)
  {
    const uint32 ptrNuonTime = mpe.regs[0];

    _currenttime *nuonTime = (_currenttime *)nuonEnv.GetPointerToBiosParam(mpe, ptrNuonTime, sizeof(_currenttime));

    //Get time and fill time structure: the local time at the start plus the guest time since

    const int64 local = timeOfDayStart + timeOfDayUtcOffset + (int64)(GuestTimeUs(useconds_since_start()) / 1000000);
    const int64 days = (local >= 0 ? local : local - 86399) / 86400;
    const int64 secs = local - days * 86400;
    CivilFromDays(days, nuonTime->year, nuonTime->month, nuonTime->mday); //according to the SDK, january = 1; the year is the actual year value, not a delta
    nuonTime->sec = int32(secs % 60);
    nuonTime->min = int32(secs / 60 % 60);
    nuonTime->hour = int32(secs / 3600);
    nuonTime->wday = int32(((days % 7) + 11) % 7); // 1970-01-01 was a Thursday
    nuonTime->timezone = timeOfDayZoneWest/60; //Nuon timezone field is in minutes rather than seconds

    //A value of -1 in the Nuon field indicates that the system doesn't keep track of DST.
    nuonTime->isdst = timeOfDayDst;

    SwapVectorBytes((uint32 *)&nuonTime->sec);
    SwapVectorBytes((uint32 *)&nuonTime->mday);
    SwapScalarBytes((uint32 *)&nuonTime->isdst);
    SwapScalarBytes((uint32 *)&nuonTime->timezone);

    mpe.regs[0] = 0;
  }
  else
  {
    //Set time using values in time structure

    //Not allowed to set the time
    mpe.regs[0] = -1;
  }
}

void SetDeterministicTiming(const uint32 cyclesPerUs)
{
  deterministicCyclesPerUs = cyclesPerUs;
}

uint32 GetDeterministicTiming()
{
  return deterministicCyclesPerUs;
}

uint64 useconds_since_start()
{
  if(deterministicCyclesPerUs)
    return nuonEnv.loopCycles / deterministicCyclesPerUs;

  _LARGE_INTEGER counter;
  QueryPerformanceCounter((_LARGE_INTEGER *)&counter);

  const unsigned long long cur_tick = (unsigned long long)(counter.QuadPart - ticksAtBootTime.QuadPart);
  return ((unsigned long long)tickFrequency.QuadPart < 100000000ull) ? (cur_tick * 1000000ull / (unsigned long long)tickFrequency.QuadPart)
        : (cur_tick * 1000ull / ((unsigned long long)tickFrequency.QuadPart / 1000ull));
}

void TimeElapsed(MPE &mpe)
{
  const uint32 ptrSecs = mpe.regs[0];
  const uint32 ptrUSecs = mpe.regs[1];

  uint64 useconds = useconds_since_start();
  useconds = GuestTimeUs(useconds);
  const uint64 seconds = useconds / 1000000;
  const uint64 mseconds = (ptrUSecs == 0) ? (5 * (useconds / 5000)) : (useconds / 1000); // if ptrUSecs == 0, then this should actually be only in 5msec steps (as granularity of system timer 0 is 5msecs)
  useconds = useconds % 1000000; // returns number of microseconds elapsed within the second

  //Store seconds if pointer is not NULL
  if(ptrSecs)
  {
    uint32 *const memPtr = (uint32 *)nuonEnv.GetPointerToBiosParam(mpe, ptrSecs, sizeof(uint32));
    *memPtr = SwapBytes((uint32)seconds);
  }

  //Store microseconds if pointer is not NULL
  if(ptrUSecs)
  {
    uint32 *const memPtr = (uint32 *)nuonEnv.GetPointerToBiosParam(mpe, ptrUSecs, sizeof(uint32));
    *memPtr = SwapBytes((uint32)useconds);
  }

  mpe.regs[0] = (uint32)mseconds;
}

void TimerInit(const uint32 whichTimer, const uint32 rate)
{
  nuonEnv.timer_rate[whichTimer] = rate;
}

// System timer 2 raises interrupt 16 independently of the video field timer.

void SetSystemTimer2Period(uint32 periodUs)
{
  systemTimer2PeriodUs = periodUs;
  systemTimer2DeadlineUs = periodUs ? GuestTimeUs(useconds_since_start()) + periodUs : 0;
}

void PollSystemTimer2(uint64 nowUs)
{
  if (!systemTimer2PeriodUs || nowUs < systemTimer2DeadlineUs)
    return;

  // Missed pulses coalesce in the interrupt latch. Preserve the timer phase.
  const uint64 elapsed = nowUs - systemTimer2DeadlineUs;
  systemTimer2DeadlineUs = nowUs + systemTimer2PeriodUs - elapsed % systemTimer2PeriodUs;
  nuonEnv.ScheduleInterrupt(INT_SYSTIMER2);
}

void TimerInit(MPE &mpe)
{
  const int32 whichTimer = mpe.regs[0];
  const int32 rate = mpe.regs[1];

  if (whichTimer == 2)
  {
    SetSystemTimer2Period(rate > 0 ? static_cast<uint32>(rate) : 0);
    mpe.regs[0] = 1;
    return;
  }
  // The video field timer is configured separately by InitBios.

  if(whichTimer != 1) // as timer0 is reserved for BIOS and running at 200Hz according to BIOS doc, and vidtimer (=2) at refresh rate
  {
    TimerInit(1,rate);
    mpe.regs[0] = 1;
  }
  else if(whichTimer == 2)
  {
    TimerInit(3,rate);
    mpe.regs[0] = 1;
  }
  else
  {
    mpe.regs[0] = 0; // reserved (0) or nonexistent timer
  }
}
