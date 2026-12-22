#ifndef timerH
#define timerH

class MPE;

struct _currenttime {
    int32 sec;
    int32 min;
    int32 hour;
    int32 wday;
    int32 mday;
    int32 month;
    int32 year;
    int32 isdst;     /* flag: for definitions, see below */
    int32 timezone;  /* minutes west of Greenwich */
    int32 reserved[3]; /* reserved for future expansion */
};

void InitializeTimingMethod();
void DeInitTimingMethod();

uint64 useconds_since_start();

// Deterministic timing: with a non-zero cyclesPerUs, useconds_since_start() counts emulation loop cycles
// (NuonEnvironment::loopCycles / cyclesPerUs) instead of host time, so the timers, the video field rate,
// _TimeElapsed and _TimeOfDay advance with the emulation and a run repeats exactly. 0 = host clock (default)
void SetDeterministicTiming(const uint32 cyclesPerUs);
uint32 GetDeterministicTiming();

// These timestamps share the guest epoch, including a timer already due when saved.
struct GuestClockState {
  uint64 elapsedUs;
  uint64 timer2DeadlineUs;
  uint32 timer2PeriodUs;
  // _TimeOfDay: the host's date and time when the machine started (UTC seconds), the local offset east of UTC
  // in seconds, the zone in seconds west of UTC as the official core reports it, and daylight saving time
  int64 timeOfDayStart;
  int32 timeOfDayUtcOffset;
  int32 timeOfDayZoneWest;
  int32 timeOfDayDst;
};
GuestClockState CaptureGuestClock(uint64 hostNow);
void RestoreGuestClock(const GuestClockState &state, uint64 hostNow);
uint64 GuestTimeUs(uint64 hostNow);
void StartGuestClock(uint64 hostNow); // at the first field after Init; later calls do nothing
bool SetFrameClock(bool enabled); // returns the previous setting
void AdvanceFrameClock(uint64 deltaUs);
void SetSystemTimer2Period(uint32 periodUs);
void PollSystemTimer2(uint64 nowUs);

void TimeElapsed(MPE &mpe);
void TimeOfDay(MPE &mpe);
void TimerInit(const uint32 whichTimer, const uint32 rate);
void TimerInit(MPE &mpe);

#endif
