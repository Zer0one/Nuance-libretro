#ifndef SAMSUNG_SALLY_H
#define SAMSUNG_SALLY_H

#include "basetypes.h"
#include "LibretroStateIO.h"
#include <array>
#include <algorithm>

// External dual SIO on Aries 2. NIC11 uses a byte in bits 23:16 of each
// CS0 scalar. Control and transmit registers alias receive registers on reads.
struct SamsungSally
{
  uint8 panelModeRx = 0;
  uint8 panelDataRx = 0;
  uint8 status = 0;
  uint8 count = 0;
  uint8 frontPanelMode = 0;
  uint8 receiveCount = 0;
  uint8 tx[5] = {};
  uint8 txSize = 0;
  std::array<uint8, 5> driveStatus{};
  bool haveDriveStatus = false;
  std::array<uint8,5> secondReply{};
  bool positionAvailable = false;
  void TransferState(StateIO& io)
  {
    io.fields(panelModeRx, panelDataRx, status, count, frontPanelMode, receiveCount);
    io.values(tx);
    io.scalar(txSize);
    io.values(driveStatus);
    io.scalar(haveDriveStatus);
    io.values(secondReply);
    io.scalar(positionAvailable);
    if (txSize > sizeof(tx)) io.reject();
  }
  void ReceivePosition(const std::array<uint8,10>& reply)
  {
    if (status & 1) return;
    std::copy_n(reply.begin(),5,driveStatus.begin());
    std::copy_n(reply.begin()+5,5,secondReply.begin());
    haveDriveStatus=true;
    positionAvailable=true;
    status|=1;
  }

  bool ReceivePanel(uint8 mode, uint8 data)
  {
    if ((status & 8) && !(status & 0x20)) return false;
    panelModeRx = mode & 7;
    panelDataRx = data;
    status |= 8;
    return true;
  }

  void ReceiveDriveStatus(const std::array<uint8, 5> &reply)
  {
    if(receiveCount || (status & 1)) return;
    positionAvailable=false;
    driveStatus = reply;
    haveDriveStatus = true;
    status |= 1;
  }

  bool Access(bool read, uint32 offset, uint32 &value)
  {
    if(read)
    {
      // NIC11 copies CS0 +0x10 to byte 4 and +0x00 to byte 0.
      if(haveDriveStatus && offset <= 0x10 && !(offset & 3))
      {
        value = uint32(driveStatus[offset / 4]) << 16;
        return true;
      }
      if (positionAvailable && offset >= 0x24 && offset <= 0x34 && !(offset & 3)) {
        value=uint32(secondReply[(offset-0x24)/4])<<16;
        return true;
      }
      if (offset == 0x18 || offset == 0x14) {
        value = uint32(offset == 0x18 ? panelModeRx : panelDataRx) << 16;
        return true;
      }
      if(offset != 0x20) return false;
      value = uint32(status) << 16;
      return true;
    }
    const uint8 byte = uint8(value >> 16);
    switch(offset)
    {
      case 0x20:
        if(byte & 0x10) *this = {};
        else status = (byte & 0x20) | (status & 0x0f & ~byte);
        return true;
      case 0x18: frontPanelMode = byte & 15; return true;
      case 0x14: count = byte & 15; return true;
      case 0x1c: receiveCount = byte & 1; return true;
      case 0x00: case 0x04: case 0x08: case 0x0c:
        tx[4 - offset / 4] = byte;
        return true;
      case 0x10:
      {
        const bool panel = (count & 8) != 0;
        const unsigned length = panel ? (count & 7) + 1 : (count & 7);
        if(!length || (!panel && length > sizeof(tx)))
          return false;
        tx[0] = byte;
        // The front panel knows messages of 1 and of 4 bytes. NIC11's driver can send another length: it keeps
        // the count it has written, (length - 1) | 8, as the length of the message, and sends a message twice
        // when a timer interrupt gets into its list of free ones ($8076EBBE). The bytes go, the panel ignores them.
        txSize = panel && length != 1 && length != 4 ? 0 : uint8(length);
        // Outgoing bytes have left Sally. Only a separate incoming message
        // from the front panel or the drive can set FPReceived or statReady.
        status |= panel ? 4 : 2;
        return true;
      }
    }
    return false;
  }
};

#endif
