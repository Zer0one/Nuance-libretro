#include "LibretroMachineState.h"
#include "NuonEnvironment.h"
#include "comm.h"
#include "Syscall.h"
#include <cstring>
#include <type_traits>

extern uint32 mpeFlags[4];

namespace {
struct Measure {
    size_t size = 0;
    void bytes(uint8 *, size_t count) { size += count; }
};

struct Write {
    uint8 *next;
    void bytes(uint8 *source, size_t count) {
        std::memcpy(next, source, count);
        next += count;
    }
};

struct Read {
    const uint8 *next;
    void bytes(uint8 *dest, size_t count) {
        std::memcpy(dest, next, count);
        next += count;
    }
};

// Encode numeric registers little endian. RAM already contains the guest bytes.
template<class Stream, class T>
void word(Stream &stream, T &value)
{
    uint8 bytes[sizeof(T)];
    if constexpr (std::is_same_v<Stream, Write>) {
        for (size_t i = 0; i < sizeof(T); ++i)
            bytes[i] = static_cast<uint8>(value >> (i * 8));
    }
    stream.bytes(bytes, sizeof(bytes));
    if constexpr (std::is_same_v<Stream, Read>) {
        value = 0;
        for (size_t i = 0; i < sizeof(T); ++i)
            value |= T(bytes[i]) << (i * 8);
    }
}

template<class Stream, class... T>
void words(Stream &stream, T &...values)
{
    (word(stream, values), ...);
}

template<class Stream, size_t N>
void registers(Stream &stream, uint32 (&bank)[N])
{
    for (auto &value : bank)
        word(stream, value);
}

template<class Stream>
void transfer(Stream &s, NuonEnvironment &machine)
{
    uint32 transmitter = GetCommTransmitter();
    uint32 interrupts = static_cast<uint32>(machine.schedule_intsrc);
    words(s, machine.cycleCounter, machine.pendingCommRequests, transmitter,
          interrupts, machine.MPE3wait_fieldCounter);
    for (CommRecvMark &mark : CommRecvMarks()) words(s, mark.turn, mark.read);
    for (auto &reply : machine.commReplies) {
        registers(s, reply.data);
        words(s, reply.comminfo, reply.receiver, reply.held);
    }
    registers(s, mpeFlags);
    if constexpr (std::is_same_v<Stream, Read>) {
        RestoreCommTransmitter(transmitter);
        machine.schedule_intsrc = static_cast<LONG>(interrupts);
    }
    s.bytes(machine.mainBusDRAM, sizeof(machine.mainBusDRAM));
    s.bytes(machine.systemBusDRAM, sizeof(machine.systemBusDRAM));
    for (MPE &m : machine.mpe) {
        uint32 wait = GetInterruptWaitMask(m.mpeIndex);
        word(s, wait);
        if constexpr (std::is_same_v<Stream, Read>)
            RestoreInterruptWaitMask(m.mpeIndex, wait);
        s.bytes(m.dtrom, sizeof(m.dtrom));
        registers(s, m.reg_union);
        registers(s, m.tempreg_union);
        words(s, m.mpectl, m.excepsrc, m.excepclr, m.excephalten,
              m.pcfetch, m.pcroute, m.pcexec, m.pcfetchnext,
              m.intvec1, m.intvec2, m.intsrc, m.intclr, m.intctl, m.inten1,
              m.inten1set, m.inten1clr, m.inten2sel, m.xybase, m.uvbase,
              m.linpixctl, m.clutbase, m.sp, m.dabreak, m.odmactl, m.odmacptr,
              m.mdmactl, m.mdmacptr, m.comminfo, m.commctl);
        registers(s, m.commxmit);
        registers(s, m.commrecv);
        words(s, m.configa, m.configb, m.dcachectl, m.icachectl, m.vdmactla,
              m.vdmactlb, m.vdmaptra, m.vdmaptrb, m.ecuSkipCounter,
              m.interpretNextPacket, m.cycleCounter);
        if (m.HasCaches()) {
            if constexpr (std::is_same_v<Stream, Read>) m.CachesFromRegisters();
            for (MpeCache *cache : {&m.dataCache, &m.codeCache}) {
                word(s, cache->lastWay);
                registers(s, cache->tags);
                if constexpr (std::is_same_v<Stream, Read>)
                    cache->SetLastWay(cache->lastWay < cache->ways ? cache->lastWay : 0);
            }
        }
    }
}

void discardDecodedCode(MPE &m)
{
    m.InvalidateICache();
    m.nativeCodeCache.Flush();
    // Overlay IDs refer to the current process's compiled blocks. Recompute
    // the ID from the restored IRAM on the next local instruction fetch.
    m.invalidateRegionStart = MPE_IRAM_BASE;
    m.invalidateRegionEnd = MPE_IRAM_BASE + MPE::overlayLengths[m.mpeIndex] - 1;
    m.bInvalidateInstructionCaches = m.bInvalidateInterpreterCache = false;
    m.interpreterInvalidateRegionStart = UINT32_MAX;
    m.interpreterInvalidateRegionEnd = 0;
}
} // namespace

size_t ProcessorMemoryStateSize(NuonEnvironment &machine)
{
    Measure stream;
    transfer(stream, machine);
    return stream.size;
}

bool SaveProcessorMemory(NuonEnvironment &machine, void *data, size_t size)
{
    if (!data || size != ProcessorMemoryStateSize(machine))
        return false;
    Write stream{static_cast<uint8 *>(data)};
    transfer(stream, machine);
    return true;
}

bool LoadProcessorMemory(NuonEnvironment &machine, const void *data, size_t size)
{
    if (!data || size != ProcessorMemoryStateSize(machine))
        return false;
    Read stream{static_cast<const uint8 *>(data)};
    transfer(stream, machine);
    for (MPE &m : machine.mpe)
        discardDecodedCode(m);
    return true;
}
