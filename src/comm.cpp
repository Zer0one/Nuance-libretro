#include "basetypes.h"
#include <cstdio>
#include "EngineLog.h"
#include "byteswap.h"
#include "mpe.h"
#include "comm.h"
#include "mpeg_hw.h"
#include "player_rom.h"
#include "AriesAudioDma.h"
#include "AriesBoard.h"
#include "AriesDisplayDma.h"
#include "SamsungSpb.h"
extern SamsungSpb samsungSpb;
#include "video.h"
#include "NuonEnvironment.h"
#include "pe_loader.h"
#include "MachineScheduler.h"

extern NuonEnvironment nuonEnv;
extern uint32 vdgCLUT[];

#ifdef LOG_COMM
FILE *commLogFile;
#endif

static uint32 currentTransmitID = 0;
void (*onMissingCommDevice)(uint32, uint32) = nullptr;
uint32 GetCommTransmitter() { return currentTransmitID; }
void RestoreCommTransmitter(uint32 id) { currentTransmitID = id & 3; }

// A packet takes this many cycles to cross the comm bus: four 32-bit transfers. The figure is an
// estimate; what matters is that it is not zero. A sender waiting for a full receive buffer does
// not land its packet in the cycle the receiver reads commrecv, before the receiver has read the
// comminfo and commctl of the packet it took. The Samsung DVD-N501 firmware reads comminfo after
// commrecv in MPE1's CD handler; a packet from MPE0 in between made it drop a CD packet.
static constexpr uint64 COMM_PACKET_TRANSFER_CYCLES = 4;
static uint64 commRecvRead[4];

void CommRecvBufferEmptied(uint32 mpe)
{
  if(mpe < 4) commRecvRead[mpe] = MachineCycle() + MpeTurnCycles(nuonEnv.mpe[mpe]);
}

uint64 CommRecvReadyCycle(uint32 mpe, uint64 cycle)
{
  return std::max(cycle, commRecvRead[mpe & 3] + COMM_PACKET_TRANSFER_CYCLES);
}

uint64 (&CommRecvReadCycles())[4] { return commRecvRead; }

struct BusRegister
{
  uint32 *value;
  uint32 latchedBits;
};

// Return only configuration registers whose access is modeled. Writes that
// request additional hardware actions must reach the unsupported-device path.
static BusRegister FindBusRegister(uint32 target, uint32 address, bool write, uint32 data)
{
  AriesBusConfig &bus = nuonEnv.busConfig;
  if(target == COMM_ID_MISC_IO)
  {
    switch(address)
    {
      case 0x00: // Accepted hardware timer prescale for the microsecond scheduler.
        if(write && data == 53) return {&bus.timerPrescale, 0xffu};
        break;
      case 0x202: case 0x212: // ctrlStat1/2 share clock and delivery configuration.
        if(!write || !(data & 0x18000000u))
          return {&bus.controllerClock, AriesBusConfig::ControllerClockMask};
        break;
      case 0x10: return {&nuonEnv.romCtrl, NuonEnvironment::RomCtrlMask};
      case 0x23: return {&bus.gpio, AriesBusConfig::GpioMask};
      case 0x30:
        if(write && (data & (1u << 5))) break; // External host interrupt pulse.
        return {&bus.system, AriesBusConfig::SystemMask};
      case 0x31: return {&bus.memory, AriesBusConfig::MemoryMask};
      case 0x32: return {&bus.sdram, AriesBusConfig::SdramLatchedMask};
    }
  }
  if(target == COMM_ID_SPB && address == 1)
    return {&bus.spbMasterControl, AriesBusConfig::SpbControlMask};
  if(target == COMM_ID_DEBUG && address == 0)
  {
    const uint32 actions = data & (0xffu & ~NuonEnvironment::DebugCtrlConfigMask);
    if (nuonEnv.executePlayerFlash && write && actions == NuonEnvironment::SystemReset)
      return {&nuonEnv.debugCtrl, NuonEnvironment::DebugCtrlConfigMask | NuonEnvironment::SystemReset};
    if(!write || actions == 0)
      return {&nuonEnv.debugCtrl, NuonEnvironment::DebugCtrlConfigMask};
  }
  if(target == COMM_ID_AUDIO && address == 0)
  {
    if(write && (bus.iecControl & AriesBusConfig::IecEnable) &&
       (data & AriesBusConfig::FramingReset) != AriesBusConfig::FramingReset)
      return {nullptr, 0}; // Releasing the framing counters starts the transmitter.
    return {&bus.serialAudio, AriesBusConfig::SerialAudioMask};
  }
  if(target == COMM_ID_AUDIO && address == 0x2c && !write && PlayerDrivesAriesDevices())
    return {&bus.audioDmaControl, 0};
  if(target == COMM_ID_AUDIO && write)
  {
    if(address == 0x0c || address == 0x10)
      return {&bus.iecChannelStatus[(address - 0x0c) / 4], 0xffffffffu};
    // In slave mode capture advances only on external bit/word clocks.
    if(address == 0x204 && !(data & 0x80000000u))
      return {&bus.audioInput2Format, AriesBusConfig::ExternalInputFormatMask};
    // With CDI disabled it can be selected as the destination without
    // delivering bytes. Active streams and the power-on-only lock need a device.
    if(address == 0x208 && !(data & ~0xffu) &&
       (!(data & 4u) || AriesBusConfig::CdiDisabled(bus.cdiConfig)))
      return {&bus.audioInput2Route, 0xffu};
  }
  return {nullptr, 0};
}

// The VDG sets the window and display mode. Field DMA supplies the source.
struct AriesScanout
{
  AriesDisplayDma main;
  struct Window {
    uint32 left, right, top, bottom;
  } mainWindow;
  uint32 originX, originY; // of the full display
  uint32 mode;
  bool videoEnabled, mainEnabled, fieldComplete;
};
static AriesScanout scanout = {};
void ResetAriesScanout()
{
  PE_ResetDisplay();
  scanout = {};
}

static void UpdateAriesScanout()
{
  const auto &v = scanout;
  // Once the field list ends, leave its picture on screen as the next
  // field's registers arrive. An explicit VDG disable still blanks video.
  if((v.fieldComplete || v.mode >= 16) && v.videoEnabled && v.mainEnabled) return;
  const auto &w = v.mainWindow;
  if(!v.videoEnabled || !v.mainEnabled ||
     !VidShowDisplayChannel(v.mode, v.main, {w.left, w.right, w.top, w.bottom}, v.originX, v.originY))
    ShowPresentationMain(false);
}

// The VDG's and the DMA controller's registers are kept in one place (pe_loader.cpp) for both ways
// of starting the player.
static void ReadDisplayRegisters()
{
  auto &v = scanout;
  const auto vdg = PE_VDGRegister;
  v.main = PE_DisplayChannelDMA(0);
  PE_DisplayOrigin(v.originX, v.originY);
  v.videoEnabled = (vdg(0) & 16) != 0;
  v.mode = vdg(1) & 31;
  v.mainEnabled = (vdg(1) & 0x80u) != 0;
  v.mainWindow = {vdg(0x0d), vdg(0x0e), vdg(0x13), vdg(0x14)};
}

static bool ApplyDisplayDmaPacket(const uint32 (&words)[4])
{
  bool fieldEnd = false;
  PE_SetDisplayRegisters(COMM_ID_MAIN_DMA, words);
  for(uint32 word : words)
  {
    const uint32 data = word & 0x00ffffffu;
    switch(word >> 24)
    {
      case 0x09: scanout.fieldComplete = false; break;
      case 0x19: break;
      case 0x50: break;
      case 0x52: break; // one line of the film's list
      case 0x58: // bit n: channel n's list ends
        if(!(data & 1)) break;
        scanout.fieldComplete = fieldEnd = true;
        break;
      default:
        if(word >> 30) return false;
        break;
    }
  }
  ReadDisplayRegisters();
  UpdateAriesScanout();
  if (fieldEnd)
  {
    if (scanout.videoEnabled && scanout.mainEnabled && scanout.mode >= 16 && !PE_ShowFilm())
      VidLogUnsupportedDisplay("main", scanout.mode, scanout.main);
    PE_ShowOverlay();
    if (!scanout.videoEnabled) ShowPresentationOverlay(false);
  }
  return true;
}

static void ApplyVideoControlPacket(const uint32 (&words)[4])
{
  // The packed form can update four VDG registers in a single packet.
  if ((words[0] >> 30) == 1) {
    for (uint32 word : words) {
      const uint32 reg = (word >> 24) & 63;
      if (reg == 0x0a || reg == 0x0c || reg == 0x23 || reg == 0x24)
        WriteAriesRasterTiming(reg, word & 0x00ffffffu);
    }
  } else {
    switch (words[0]) {
      case 0x80000088u: WriteAriesRasterTiming(0x0a, words[1]); break;
      case 0x80000090u: WriteAriesRasterTiming(0x0c, words[1]); break;
      case 0x80000128u: WriteAriesRasterTiming(0x23, words[1]); break;
      case 0x8000012cu: WriteAriesRasterTiming(0x24, words[1]); break;
    }
  }
  PE_SetDisplayRegisters(COMM_ID_VDG, words);
  // The display's switches and the main channel's window. The OSD and the subpicture are drawn at the end
  // of the field. Most packets only move the interrupt line.
  const auto display = [](uint32 reg) { return reg <= 1 || reg == 0x0d || reg == 0x0e || reg == 0x13 || reg == 0x14; };
  if ((words[0] >> 30) == 1) {
    if (std::none_of(std::begin(words), std::end(words), [&](uint32 word) { return display((word >> 24) & 63); })) return;
  } else if (!(words[0] >> 31) || (words[0] & 0xffffu) == 0x12c || ((words[0] & 0xffffu) >= 0x200 && (words[0] & 0xffffu) < 0x300)) return;
  ReadDisplayRegisters();
  // The generator temporarily closes its windows during vertical blanking.
  // The last completed field's overlay stays until the next one or a disable of OSD and subpicture.
  if (!scanout.videoEnabled || !(PE_VDGRegister(1) & 0x808000u)) ShowPresentationOverlay(false);
  UpdateAriesScanout();
}

// One communication packet carries four independent DMA register operations.
// Decode all four before committing, so an unsupported packet remains pending
// without partially applying the words preceding the unsupported operation.
static bool DecodeMainDmaPacket(const uint32 (&words)[4], MainDmaConfig &next, bool &readControl, uint32 &reply)
{
  for(uint32 word : words)
  {
    const uint32 data = word & 0x00ffffffu;
    switch(word >> 24)
    {
      case 0x50: // DREG_NOP
        if(data != 0) return false;
        break;
      case 0x60: // DREG_DMA0
        next.control = data;
        break;
      case 0xe0: // DREG_DMA0 read: one response scalar per packet.
        if(data || readControl) return false;
        reply = next.control;
        readControl = true;
        break;
      case 0x61: // DREG_MEM0: chip configuration and memory timings
        next.memory = data;
        break;
      case 0x68: // DREG_REFRESH: automatic refresh configuration
        next.refresh = data;
        break;
      case 0x69: // DREG_DIRECT: drive or release the SDRAM command lines
      {
        if(data == 0) break;
        // The firmware drives the command, leaves two NOPs for timing, then
        // releases the lines. Precharge and refresh preserve RAM contents.
        if(!(data & 0x800000u) || (data & ~0x83ffffu)) return false;
        const uint32 operation = data & 0x38000u;
        if(operation == 0x28000u) // MODE REGISTER SET
          next.mode[(data >> 14) & 1u] = data & 0x3fffu;
        else if(operation != 0x30000u && operation != 0x38000u)
          return false;
        break;
      }
      case 0x6a: // DREG_INIT
        // NIC11 ends its SDRAM setup with a zero write. The preceding direct
        // commands have completed synchronously, so the bus can accept it.
        if(data != 0) return false;
        break;
      default:
        return false;
    }
  }
  return true;
}

// A packet from a device into the receive buffer of an MPE, which the caller has found free.
static void ReceiveCommReply(MPE &receiver, uint32 source, const NuonEnvironment::CommReply &reply)
{
  std::copy_n(reply.data, 4, receiver.commrecv);
  receiver.comminfo = (receiver.comminfo & 0xffu) | (reply.comminfo << 16);
  receiver.commctl = (receiver.commctl & ~COMM_SOURCE_ID_BITS) | (source << 16) | COMM_RECV_BUFFER_FULL_BIT;
  receiver.TriggerInterrupt(INT_COMMRECV);
}

static bool DeliverHeldCommReply()
{
  for(uint32 i = 0; i < 16; i++)
  {
    auto &reply = nuonEnv.commReplies[i];
    if(!reply.held) continue;
    MPE &receiver = nuonEnv.mpe[reply.receiver & 3u];
    // The transfer begins when the receiver reads the packet before this one, after the waits of its
    // turn. The player's new boot stage clears the receive interrupt two packets after such a read; it
    // must not find the one of this packet already.
    if((receiver.commctl & COMM_DISABLED_BITS) ||
       CommRecvReadyCycle(reply.receiver, MachineCycle()) != MachineCycle()) continue;
    ReceiveCommReply(receiver, 0x40u + i, reply);
    reply.held = 0;
    nuonEnv.pendingCommRequests--;
    return true;
  }
  return false;
}

void DoCommBusController(void)
{
  // The bus carries one packet at a time.
  if(DeliverHeldCommReply())
    return;

  bool bLocked = false;
  bool bPending = false;

  if(!(nuonEnv.mpe[currentTransmitID].commctl & COMM_LOCKED_BIT))
  {
    for(uint32 i = 0; i < 4; i++)
    {
      const uint32 idx = (currentTransmitID + i) & 0x03U;
      if(nuonEnv.mpe[idx].commctl & COMM_XMIT_BUFFER_FULL_BIT)
      {
        currentTransmitID = idx;
        bPending = true;
        break;
      }
    }
  }
  else
  {
    bLocked = true;
    bPending = (nuonEnv.mpe[currentTransmitID].commctl & COMM_XMIT_BUFFER_FULL_BIT);
  }

  if(!bPending)
    return;

  const uint32 target = nuonEnv.mpe[currentTransmitID].commctl & COMM_TARGET_ID_BITS;

  {
    static const bool tracePackets = getenv("NUANCE_PERF_EVENTS") != nullptr;
    if(tracePackets && PlayerDrivesAriesDevices())
    {
      const MPE &sender = nuonEnv.mpe[currentTransmitID];
      char line[160];
      snprintf(line, sizeof(line), "N501 bus MPE%u PC=%08x target=%02x packet=%08x %08x %08x %08x txStatus=%02x",
               currentTransmitID, sender.pcexec, target, sender.commxmit[0], sender.commxmit[1],
               sender.commxmit[2], sender.commxmit[3], sender.comminfo & 0xffu);
      EngineLog(line);
    }
  }

  // Logical targets 00-3F are MPEs (OEM Rev. 26, pp. 161-163).
  // A packet to an unassigned ID has no receiver, for the player's firmware and for games (Ballistic
  // sends one on its title): the same transmit failure/retry path as a disabled receive buffer. The
  // devices end at 4B. The receive interrupt of the player's firmware turns a target such as 45 into
  // 65 on purpose, for the sender that it interrupted to send its packet again.
  if(target < 0x40 || target > COMM_ID_SPB)
  {
    // The turn of the target that empties its buffer has been run, but it gets to the read only
    // after its waits: until then the buffer is full.
    const bool unread = target < 4 && MachineCycle() < commRecvRead[target];
    // The bus is still moving a packet into the target's receive buffer.
    if(target < 4 && !unread && CommRecvReadyCycle(target, MachineCycle()) != MachineCycle())
      return;
    if(target < 4 && !unread && !(nuonEnv.mpe[target].commctl & COMM_DISABLED_BITS))
    {
      nuonEnv.mpe[currentTransmitID].commctl &= ~(COMM_XMIT_BUFFER_FULL_BIT);
      nuonEnv.mpe[target].commrecv[0] = nuonEnv.mpe[currentTransmitID].commxmit[0];
      nuonEnv.mpe[target].commrecv[1] = nuonEnv.mpe[currentTransmitID].commxmit[1];
      nuonEnv.mpe[target].commrecv[2] = nuonEnv.mpe[currentTransmitID].commxmit[2];
      nuonEnv.mpe[target].commrecv[3] = nuonEnv.mpe[currentTransmitID].commxmit[3];
      nuonEnv.mpe[target].comminfo &= 0xFFU;
      nuonEnv.mpe[target].comminfo |= (nuonEnv.mpe[currentTransmitID].comminfo << 16);
      nuonEnv.mpe[target].commctl &= ~(COMM_SOURCE_ID_BITS);
      nuonEnv.mpe[target].commctl |= (COMM_RECV_BUFFER_FULL_BIT | (currentTransmitID << 16));

      nuonEnv.mpe[currentTransmitID].TriggerInterrupt(INT_COMMXMIT);
      nuonEnv.mpe[target].TriggerInterrupt(INT_COMMRECV);
      nuonEnv.pendingCommRequests--;

#ifdef LOG_COMM
      fprintf(commLogFile,"Comm packet sent: MPE%ld->MPE%ld, packet contents = {$%lx,$%lx,$%lx,$%lx, comminfo = $%lx\n",
        currentTransmitID,
        target,
        nuonEnv.mpe[currentTransmitID].commxmit[0],
        nuonEnv.mpe[currentTransmitID].commxmit[1],
        nuonEnv.mpe[currentTransmitID].commxmit[2],
        nuonEnv.mpe[currentTransmitID].commxmit[3],
        nuonEnv.mpe[currentTransmitID].comminfo);
      fflush(commLogFile);
#endif
    }
    else
    {
      //xmit failed
      if(nuonEnv.mpe[currentTransmitID].commctl & COMM_XMIT_RETRY_BIT)
      {
#ifdef LOG_COMM
        fprintf(commLogFile,"Comm packet failed: MPE%ld->MPE%ld, will retry\n",currentTransmitID,target);
#endif
      }
      else
      {
        //No Retry

        //Set Transmit Failed bit
        nuonEnv.mpe[currentTransmitID].commctl |= COMM_XMIT_FAILED_BIT;
        //Clear Transmit Buffer full bit
        nuonEnv.mpe[currentTransmitID].commctl &= ~(COMM_XMIT_BUFFER_FULL_BIT);
        nuonEnv.pendingCommRequests--;

#ifdef LOG_COMM
        fprintf(commLogFile,"Comm packet failed: MPE%ld->MPE%ld, no retry\n",currentTransmitID,target);
#endif
      }
    }
  }
  else
  {
    MPE &sender = nuonEnv.mpe[currentTransmitID];
    // A device that still holds the answer to a read has its own receive buffer full (OEM Rev. 26,
    // p. 164), and so has the host port until it is drained.
    auto &deviceReply = nuonEnv.commReplies[target & 15u];
    if(deviceReply.held || (target == COMM_ID_EXTERNAL_HOST && nuonEnv.busConfig.hostReceive.full))
    {
      if(!(sender.commctl & COMM_XMIT_RETRY_BIT))
      {
        sender.commctl = (sender.commctl & ~COMM_XMIT_BUFFER_FULL_BIT) | COMM_XMIT_FAILED_BIT;
        --nuonEnv.pendingCommRequests;
      }
      if(!bLocked)
        currentTransmitID = (currentTransmitID + 1) & 3u;
      return;
    }
    // The player's firmware, LLE or HLE, drives the Aries devices: the VDG's raster, the scanout and the
    // audio DMA. PE_CommDevice keeps the official models for a PE a program loads itself ([PresentationEngine]).
    const bool playerDevices = PlayerDrivesAriesDevices();
    if (!playerDevices && PE_CommDevice(currentTransmitID, target, sender.commxmit))
    {
      sender.commctl &= ~COMM_XMIT_BUFFER_FULL_BIT;
      sender.TriggerInterrupt(INT_COMMXMIT);
      --nuonEnv.pendingCommRequests;
      if (!bLocked) currentTransmitID = (currentTransmitID + 1) & 3u;
      return;
    }
    const uint32 command = sender.commxmit[0];
    // CDI configuration and SPB select the operation in the TX status byte.
    const uint32 tag = sender.comminfo & 0xffu;
    const bool cdiConfig = target == COMM_ID_CDI && (tag == 0x80 || tag == 0x90);
    const bool spb = target == COMM_ID_SPB;
    const bool write = cdiConfig ? tag == 0x90 :
                       spb ? !(tag & 0x80) : (command & 0x80000000u) != 0;
    const uint32 address = spb ? sender.comminfo & 0x7fu : command & 0xffffu;
    uint32 data = cdiConfig ? command : sender.commxmit[spb ? 3 : 1];
    BusRegister reg = FindBusRegister(target, address, write, data);
    if(target == COMM_ID_AUDIO && playerDevices && write && address == 8)
    {
      auto &bus = nuonEnv.busConfig;
      const bool held = (bus.serialAudio & AriesBusConfig::FramingReset) == AriesBusConfig::FramingReset;
      if(!(data & ~AriesBusConfig::IecControlMask) && (!(data & AriesBusConfig::IecEnable) || held ||
          (data == AriesBusConfig::IecEnable && AriesBusConfig::N501AudioClockSupported(bus.serialAudio))))
      {
        // bCntRst is a strobe for the next data pair or DMA transfer. A
        // subsequent zero write cannot cancel it before that transfer.
        data |= bus.iecControl & AriesBusConfig::IecBlockReset;
        reg = {&bus.iecControl, AriesBusConfig::IecControlMask};
      }
    }
    if(target == COMM_ID_MISC_IO && write && (address == 0x28 || address == 0x29))
    {
      // Each nibble holds two clear/set pairs. Set wins on simultaneous strobes.
      uint32 &pins = nuonEnv.busConfig.gpioOutputs[address - 0x28];
      const uint32 clear = (data & 0x11111111u) | ((data >> 1) & 0x22222222u);
      const uint32 set = ((data >> 1) & 0x11111111u) | ((data >> 2) & 0x22222222u);
      data = (pins & ~clear) | set;
      reg = {&pins, 0x33333333u};
    }
    if(cdiConfig && (!write || AriesBusConfig::SupportedCdiConfig(data)))
      reg = {&nuonEnv.busConfig.cdiConfig, 0x7fffffffu};
    // CDI info 0xa0 selects register I/O. CtrlReg bit 0 holds the CSS
    // subunit in reset; it does not reset or enable the stream interface.
    const bool cdiIo = target == COMM_ID_CDI && tag == 0xa0;
    const uint32 cdiAddress = command & 0x7fffffffu;
    const bool cdiControl = cdiIo && cdiAddress == 4;
    const auto &cdi = nuonEnv.busConfig;
    const unsigned cdiReceiver = (cdi.cdiConfig >> 5) & 0x7fu;
    // A command result is independent of the sector receiver enable (bit 1).
    const bool getIntermediateMaster = cdiIo && write && cdiAddress == 3 &&
        data == AriesBusConfig::CdiGetIntermediateMaster && DiscDriveCdiModelled() &&
        (cdi.cdiCssControl & ~0x10u) == 0 && (cdi.cdiConfig & 0x8000001du) == 4 &&
        cdiReceiver < 4 && DiscDriveHasModeledLeadIn();
    if(getIntermediateMaster && cdi.pendingCdiReceiver != AriesBusConfig::NoCdiReceiver)
    {
      if(!bLocked) currentTransmitID = (currentTransmitID + 1) & 3u;
      return;
    }
    if(cdiIo && cdiAddress == 3)
    {
      auto &bus = nuonEnv.busConfig;
      // rdSector arms the input filter. There is no RX packet until the
      // external drive clocks a matching sector into the CDI.
      if(!write || data == AriesBusConfig::CdiHalt || getIntermediateMaster ||
         (data == AriesBusConfig::CdiReadSector && !(bus.cdiCssControl & 1u) &&
          !AriesBusConfig::CdiDisabled(bus.cdiConfig)))
        reg = {&bus.cdiCommand, 0x0fu};
    }
    if(cdiIo && cdiAddress == 0)
      reg = {&nuonEnv.busConfig.cdiSectorId, 0x00ffffffu};
    if(cdiIo && cdiAddress == 8)
    {
      // CSS soft reset clears PostFilter, including while reset remains asserted.
      if(write && (nuonEnv.busConfig.cdiCssControl & 1u)) data = 0;
      reg = {&nuonEnv.busConfig.cdiPostFilter, 7u};
    }
    if(cdiControl && (!write || AriesBusConfig::SupportedCssControl(data)))
      reg = {&nuonEnv.busConfig.cdiCssControl, 0xffu};
    MainDmaConfig nextDma;
    bool readDmaControl = false;
    uint32 dmaControlReply = 0;
    bool dmaConfigPacket = false;
    if(target == COMM_ID_MAIN_DMA)
    {
      nextDma = nuonEnv.busConfig.mainDma;
      dmaConfigPacket = DecodeMainDmaPacket(sender.commxmit, nextDma, readDmaControl, dmaControlReply);
    }
    const bool dmaReply = dmaConfigPacket && readDmaControl;
    const bool mainDmaAccepted = target == COMM_ID_MAIN_DMA && (dmaConfigPacket
        || (playerDevices && ApplyDisplayDmaPacket(sender.commxmit))
        );
    (void)mainDmaAccepted; // Unsupported-device reporting is provided by the frontend.
    extern bool WriteAriesTimer0(uint32 reload);
    bool timerWrite = false;
    uint32 timerValue = data;
    if(playerDevices && target == COMM_ID_MISC_IO && address <= 1)
    {
      reg = {nullptr, 0};
      if(AccessAriesTimer0(address, write, timerValue))
      {
        if(write) timerWrite = true;
        else reg = {&timerValue, 0};
      }
    }
    else if(target == COMM_ID_MISC_IO && write && address == 1 && nuonEnv.busConfig.timerPrescale == 53)
      timerWrite = WriteAriesTimer0(data);
    // vinCtrl uses the high byte of payload word zero to select the register.
    const bool videoInputOff = target == 0x42 && command == 0;
    const bool spbCommand = playerDevices && spb && address == 0;
    if(playerDevices && target == COMM_ID_MISC_IO && write &&
       (address == 0x210 || address == 0x211))
    {
      nuonEnv.busConfig.controller2Command = address == 0x210;
      reg = {&nuonEnv.busConfig.controller2Tx, 0xffffffffu};
    }
    const bool controllerStart = playerDevices && target == COMM_ID_MISC_IO &&
                                 write && address == 0x200 && StartAriesControllers(data);
    uint32 controllerStatus = 0;
    if(playerDevices && target == COMM_ID_MISC_IO && !write &&
       (address == 0x202 || address == 0x212))
    {
      controllerStatus = nuonEnv.busConfig.controllerClock | AriesControllerStatus();
      reg = {&controllerStatus, 0};
    }
    bool spbWrite = false;
    if(spbCommand && !(nuonEnv.busConfig.spbMasterControl & (1u << 31)))
    {
      if(write)
      {
        spbWrite = samsungSpb.Transfer(sender.commxmit);
        StoreSamsungEeprom();
      }
      else if(samsungSpb.completed || samsungSpb.eeprom.present) reg = {&samsungSpb.command[0], 0};
    }
    bool audioWrite = false;
    if(playerDevices && target == COMM_ID_AUDIO)
    {
      if(write && (address == 0x28 || address == 0x2c || (address == 0 && ((nuonEnv.busConfig.audioDmaControl & 1) ||
             (nuonEnv.busConfig.iecControl == AriesBusConfig::IecEnable && AriesBusConfig::N501AudioClockSupported(data)))) ||
           (AriesAudioDma::IsSampleRegister(address) && (nuonEnv.busConfig.audioDmaControl & 1))))
      {
        reg = {nullptr, 0};
        audioWrite = WriteAriesAudioDma(address, data);
      }
      else if(!write && address == 0x30)
      {
        timerValue = ReadAriesAudioPointer();
        reg = {&timerValue, 0};
      }
    }
    // Soft reset clears both halves of the CDI key input (OEM 26, p. 315).
    // Rewriting zero to the implemented bits completes on TX alone.
    const bool clearCdiKeyInput = target == COMM_ID_CDI && tag == 0xa0 &&
                                  AriesBusConfig::SupportedCssReset(nuonEnv.busConfig.cdiCssControl) &&
                                  ((command == 0x80000001u && !(data & 0x00ffffffu)) ||
                                   (command == 0x80000002u && !(data & 0x0000ffffu)));
    const bool hostPacket = playerDevices && target == COMM_ID_EXTERNAL_HOST;
    if(onMissingCommDevice && !hostPacket && !clearCdiKeyInput && !controllerStart && !spbWrite && !audioWrite && !timerWrite && !videoInputOff && !mainDmaAccepted && !reg.value && target != COMM_ID_VDG && target != COMM_ID_BDU)
    {
      // With the IEC958 transmitter disabled no digital samples are emitted.
      // Audio DMA mode changes outside the existing IRQ support need a device.
      const bool idleIec = !playerDevices && address == 8 && !(data & 0xc0000000u);
      // During idle initialization the guest clears the direct sample words.
      // Writing zero leaves each holding register at zero and produces no
      // audible sample. The DMA and empty-buffer IRQ paths remain separate.
      const bool sampleWord = AriesAudioDma::IsSampleRegister(address);
      const bool silentSample = playerDevices && sampleWord && !data &&
                                !(nuonEnv.busConfig.iecControl & (AriesBusConfig::IecEnable | AriesBusConfig::IecBlockReset));
      const bool channelMode = !playerDevices && address == 0x2c &&
          !((data ^ nuonEnv.nuonAudioChannelMode) & ~(ENABLE_WRAP_INT | ENABLE_HALF_INT));
      // ain1Data (write only): dataDelay=63 disables capture; ainEna=0
      // leaves the bit/word clocks as inputs. Complete the transmit without
      // issuing a receive packet or changing the independent output channel.
      // Other format bits are dormant and are replaced by the next full write.
      const bool idleInput = address == 0x104 && ((data >> 24) & 0x3fu) == 63 &&
                              !(data & (1u << 31));
      // ain1Clock is write-only. With internClk clear, the clock pins are
      // external inputs regardless of aoutTiming or the divider fields.
      // No internal clock runs and there is no read response.
      const bool externalInputClock = (address == 0x100 || address == 0x200) && !(data & (1u << 31));
      if(target != COMM_ID_AUDIO || !write || !(idleIec || silentSample || channelMode || idleInput || externalInputClock))
      {
        onMissingCommDevice(currentTransmitID, target);
        return;
      }
    }
    // Complete the outgoing packet before delivering any read response.
    nuonEnv.mpe[currentTransmitID].commctl &= (~COMM_XMIT_BUFFER_FULL_BIT);
    nuonEnv.mpe[currentTransmitID].TriggerInterrupt(INT_COMMXMIT);

    if(dmaConfigPacket)
      nuonEnv.busConfig.mainDma = nextDma;
    if(dmaReply || (reg.value && !write))
    {
      NuonEnvironment::CommReply reply{};
      reply.receiver = currentTransmitID;
      if(dmaReply)
      {
        // NIC11 reads the response vector and saves its first scalar.
        reply.data[0] = dmaControlReply;
      }
      else if(spbCommand)
      {
        std::copy_n(samsungSpb.command.begin(), 4, reply.data);
        static const bool traceSpb = getenv("NUANCE_PERF_EVENTS") != nullptr;
        if(traceSpb)
        {
          char line[128];
          snprintf(line, sizeof(line), "N501 SPB readback MPE%u: %08x %08x %08x %08x",
                   currentTransmitID, reply.data[0], reply.data[1], reply.data[2], reply.data[3]);
          EngineLog(line);
        }
      }
      else if(cdiIo || cdiConfig)
      {
        reply.data[0] = *reg.value;
      }
      else
      {
        reply.data[0] = (spb || target == COMM_ID_DEBUG) ? 0 : address << 16;
        reply.data[1] = spb ? 0 : *reg.value;
        reply.data[3] = spb ? *reg.value : 0;
      }
      reply.comminfo = (cdiIo || cdiConfig) ? 0x80u : 0;
      // The read is complete for the sender. Its answer waits in the device while an unread packet is
      // in the receive buffer.
      if(sender.commctl & COMM_DISABLED_BITS)
      {
        reply.held = 1;
        deviceReply = reply;
        nuonEnv.pendingCommRequests++;
      }
      else
        ReceiveCommReply(sender, target, reply);
    }
    else if(reg.value)
    {
      *reg.value = data & reg.latchedBits;
      if(spb && address == 1 && (data & (1u << 31)))
      {
        samsungSpb.eeprom.pending.reset();
        samsungSpb.encoderNext.reset();
      }
      if(cdiControl && (data & 1u)) nuonEnv.busConfig.cdiPostFilter = 0;
      if((cdiControl || cdiConfig) && (data & 1u))
      {
        nuonEnv.busConfig.cdiCommand = AriesBusConfig::CdiHalt;
        nuonEnv.busConfig.pendingCdiReceiver = AriesBusConfig::NoCdiReceiver;
      }
      if(cdiIo && cdiAddress == 3 && data == AriesBusConfig::CdiReadSector)
        ++nuonEnv.busConfig.cdiReadGeneration;
      if(getIntermediateMaster) nuonEnv.busConfig.pendingCdiReceiver = cdiReceiver;
    }
    else if (hostPacket)
    {
      auto &host = nuonEnv.busConfig.hostReceive;
      std::copy_n(sender.commxmit, 4, host.data);
      host.source = currentTransmitID;
      host.full = true;
      host.interruptPending = true;
    }
    else if(target == COMM_ID_AUDIO
            && !audioWrite
            )
    {
      //audio target
      uint32 cmdValue = nuonEnv.mpe[currentTransmitID].commxmit[0];
      switch(cmdValue >> 31)
      {
        case 0:
          break;
        case 1:
          cmdValue &= 0x7FFFFFFF;
          if(cmdValue == 0x2C)
          {
            //write channel mode register: update NuonEnviroment variable only for now
            //!! TODO modify SetChannelMode to recreate the sound buffer only if the new
            //channel mode buffer size differs from the previous value.
            assert((nuonEnv.mpe[currentTransmitID].commxmit[1] & ~(ENABLE_WRAP_INT | ENABLE_HALF_INT | ENABLE_SAMP_INT)) == (nuonEnv.nuonAudioChannelMode & ~(ENABLE_WRAP_INT | ENABLE_HALF_INT | ENABLE_SAMP_INT))); // for now we only support a change in these three flags
            nuonEnv.nuonAudioChannelMode = nuonEnv.mpe[currentTransmitID].commxmit[1];
          }
          break;
      }
    }
    else if(target == COMM_ID_BDU)
    {
      MpegHW_CommBDU(currentTransmitID, nuonEnv.mpe[currentTransmitID].commxmit);
    }
    else if(target == COMM_ID_VDG)
    {
      if(playerDevices) ApplyVideoControlPacket(sender.commxmit);
      //vdg target
      uint32 cmdValue = nuonEnv.mpe[currentTransmitID].commxmit[0];
      switch(cmdValue >> 31)
      {
        case 0:
          break;
        case 1:
          cmdValue &= 0x7FFFFFFF;
          if((cmdValue >= 0x200) && (cmdValue < 0x300))
          {
            //write VDG clut entry
            vdgCLUT[cmdValue - 0x200] = SwapBytes(nuonEnv.mpe[currentTransmitID].commxmit[1]);
          }
          break;
      }
    }

    nuonEnv.pendingCommRequests--;
  }

  if(!bLocked)
  {
    currentTransmitID = ((currentTransmitID + 1) & 0x03U);
  }
}
