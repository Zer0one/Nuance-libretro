#include "basetypes.h"
#include <sys/types.h>
#include <sys/stat.h>
#include <cerrno>
#include <fcntl.h>
#include <io.h>
#ifdef _WIN32
#include <share.h> // _SH_DENYNO
#endif
#include <cstdlib>
#include <map>
#include <string>
#include <vector>
#ifdef ENABLE_EMULATION_MESSAGEBOXES
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include <filesystem>
#include <algorithm>
#include <array>
#include <utility>
#include "LibretroStateIO.h"
#include "miniz.h"
#ifdef _WIN32
#include <windows.h>
#endif
#include "byteswap.h"
#include "file.h"
#include "mpe.h"
#include "NuonEnvironment.h"
#include "player_rom.h"

extern NuonEnvironment nuonEnv;

/*
int _FileOpen(const char *path, int access, int mode, int *errnum);
int _FileClose( int fd, int *errnum );
int _FileIoctl(int fd, int request, void *argp, int *errnum);
int _FileFstat(int fd, struct stat *buf, int *errnum);
int _FileLseek(int fd, int offset, int whence, int *errnum);
int _FileIsatty ( int fd, int *errnum );
int _FileStat(const char *path, struct stat *buf, int *errnum);
int _FileWrite(int fd, char *buf, int len, int *errnum);
int _FileRead(int fd, char *buf, int len, int *errnum);
int _FileLink(const char *oldpath, const char *newpath, int *errnum);
int _FileLstat(const char *file_name, struct stat *buf, int *errnum);
int _FileUnlink(const char *pathname, int *errnum);

struct stat
{
  dev_t		st_dev; //short
  ino_t		st_ino; //unsigned long
  mode_t	st_mode; //int
  short		st_nlink; //short
  uid_t		st_uid; //short
  gid_t		st_gid; //short
  dev_t		st_rdev; //short
  off_t		st_size; //long
  time_t	st_atime; //long
  int	st_spare1;
  time_t	st_mtime; //long
  int	st_spare2;
  time_t	st_ctime; //long
  int	st_spare3;
  long		st_blksize;
  long		st_blocks;
  long	st_spare4[2];
};
*/

static int fileDescriptors[16] = {-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1};

// Files of the DVD player's firmware ROM ("/rom/<name>", see player_rom.h), read from memory.
// Their descriptors count from ROM_FD_BASE, out of the range of host file descriptors.
constexpr int32 ROM_FD_BASE = 0x4000;
struct RomFile
{
  const uint8* data; // nullptr: free
  uint32 size;
  uint32 pos;
};
static RomFile romFiles[8];
// "/rom/" opened as a file: the ROM file system
static const uint8 romDevice = 0;
// Files of the disc in the player ("/udf/<path>"), read whole when they are first opened
static std::map<std::string, std::vector<uint8>> discFiles;

static RomFile* FindRomFile(const uint32 fd)
{
  const uint32 i = fd - ROM_FD_BASE;
  return (i < (uint32)_countof(romFiles) && romFiles[i].data) ? &romFiles[i] : nullptr;
}

static int32 OpenRomFile(const uint8* const data, const uint32 size)
{
  for(uint32 i = 0; i < _countof(romFiles); i++)
    if(!romFiles[i].data)
    {
      romFiles[i] = { data, size, 0 };
      return ROM_FD_BASE + (int32)i;
    }
  return -1;
}

struct GuestFileInfo {
  std::string path; // Relative to the loaded program, including after extraction.
  uint8 mode = 0;   // Read only, write only, read/write.
  bool append = false;
};
static std::array<GuestFileInfo, 16> guestFileInfo;

static bool GuestFilePath(const std::string &name, std::string &native)
{
  namespace fs = std::filesystem;
  if (name.empty() || name.size() > 4096 || name.find('\0') != std::string::npos ||
      name.find_first_of("\\:") != std::string::npos) return false;
  const fs::path rel(name);
  if (rel.is_absolute() || rel.has_root_name()) return false;
  std::error_code ec;
  const auto base = fs::canonical(nuonEnv.GetDVDBase(), ec);
  if (ec) return false;
  const auto path = fs::weakly_canonical(base / rel, ec);
  if (ec) return false;
  const auto within = path.lexically_relative(base);
  if (within.empty() || within == "." || *within.begin() == "..") return false;
  native = path.string();
  return true;
}

#ifdef _WIN32
static auto GuestSeek = _lseeki64;
#else
static auto GuestSeek = lseek;
#endif

// Check the bytes of the actual open file without disturbing its guest offset.
// An independent read handle also works for files originally opened write-only.
static bool FileFingerprint(int fd, const std::string &path, uint64 &size, uint32 &crc)
{
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) return false;
  std::unique_ptr<FILE, decltype(&fclose)> reader(fopen(path.c_str(), "rb"), fclose);
  if (!reader) return false;
#ifdef _WIN32
  BY_HANDLE_FILE_INFORMATION live{}, source{};
  if (!GetFileInformationByHandle(reinterpret_cast<HANDLE>(_get_osfhandle(fd)), &live) ||
      !GetFileInformationByHandle(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(reader.get()))), &source) ||
      live.dwVolumeSerialNumber != source.dwVolumeSerialNumber ||
      live.nFileIndexHigh != source.nFileIndexHigh || live.nFileIndexLow != source.nFileIndexLow) return false;
#else
  struct stat live{}, source{};
  if (::fstat(fd, &live) || ::fstat(fileno(reader.get()), &source) ||
      !S_ISREG(live.st_mode) || live.st_dev != source.st_dev || live.st_ino != source.st_ino) return false;
#endif
  std::array<uint8, 65536> block;
  mz_ulong sum = MZ_CRC32_INIT;
  size = 0;
  while (const size_t n = fread(block.data(), 1, block.size(), reader.get())) {
    sum = mz_crc32(sum, block.data(), n);
    size += n;
  }
  crc = uint32(sum);
  return !ferror(reader.get());
}

bool WriteGuestFiles(StateIO &io)
{
  for (size_t i = 0; i < guestFileInfo.size(); ++i) {
    const int fd = fileDescriptors[i];
    bool open = fd >= 0;
    io.scalar(open);
    if (!open) continue;
    auto &info = guestFileInfo[i];
    int64_t offset = GuestSeek(fd, 0, SEEK_CUR);
    uint64 size;
    uint32 crc;
    std::string path;
    if (offset < 0 || !GuestFilePath(info.path, path) || !FileFingerprint(fd, path, size, crc)) return false;
    io.blob(info.path, 4096);
    io.fields(info.mode, info.append, offset, size, crc);
  }
  return io.good();
}

class PreparedGuestFiles {
public:
  std::array<int, 16> descriptors;
  std::array<GuestFileInfo, 16> info;
  PreparedGuestFiles() { descriptors.fill(-1); }
  ~PreparedGuestFiles() { for (int fd : descriptors) if (fd >= 0) _close(fd); }
};

GuestFiles PrepareGuestFiles(StateIO &io)
{
  auto files = std::make_shared<PreparedGuestFiles>();
  for (size_t i = 0; i < files->info.size(); ++i) {
    bool open = false;
    io.scalar(open);
    if (!io.good()) return {};
    if (!open) continue;
    auto &info = files->info[i];
    int64_t offset = 0;
    uint64 size = 0, actualSize;
    uint32 crc = 0, actualCrc;
    io.blob(info.path, 4096);
    io.fields(info.mode, info.append, offset, size, crc);
    std::string path;
    if (!io.good() || offset < 0 || info.mode > 2 || !GuestFilePath(info.path, path)) return {};
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return {};
    const int modes[] = {_O_RDONLY, _O_WRONLY, O_RDWR};
    const int flags = modes[info.mode] | O_BINARY | (info.append ? _O_APPEND : 0);
    int &fd = files->descriptors[i];
    if (_sopen_s(&fd, path.c_str(), flags, _SH_DENYNO, 0) != 0 ||
        !FileFingerprint(fd, path, actualSize, actualCrc) || actualSize != size || actualCrc != crc ||
        GuestSeek(fd, offset, SEEK_SET) != offset) return {};
  }
  return files;
}

void InstallGuestFiles(GuestFiles files)
{
  for (size_t i = 0; i < guestFileInfo.size(); ++i) {
    if (fileDescriptors[i] >= 0) _close(fileDescriptors[i]);
    fileDescriptors[i] = files ? std::exchange(files->descriptors[i], -1) : -1;
    guestFileInfo[i] = files ? std::move(files->info[i]) : GuestFileInfo{};
  }
}

bool HasOpenGuestFiles()
{
  for (int fd : fileDescriptors)
    if (fd >= 0) return true;
  return false;
}

static uint32 ConvertFlags(uint32 nuonFlags)
{
  uint32 result = nuonFlags & (_O_RDONLY|_O_WRONLY|O_RDWR);
  if (nuonFlags & _FAPPEND) result |= _O_APPEND;

  if(nuonFlags & _FCREAT)
  {
    result |= O_CREAT;
  }
  if(nuonFlags & _FTRUNC)
  {
    result |= O_TRUNC;
  }
  if(nuonFlags & _FEXCL)
  {
    result |= O_EXCL;
  }
  if(nuonFlags & _FBINARY)
  {
    result |= O_BINARY;
  }

  return (result | O_BINARY) & ~O_TEXT;
}

static int FindFileDescriptorIndex(const int fd)
{
  if (fd >= 3 && fd < 19 && fileDescriptors[fd-3] >= 0) return fd-3;
  return -1;
}

static uint32 ConvertIFMT(uint32 hostIFMT)
{
  uint32 result = 0;

  //Convert MSVC file type flags to newlib format (fstat)
  if(hostIFMT & _S_IFCHR)
  {
    result |= NUON_IFCHR;
  }
  if(hostIFMT & _S_IFIFO)
  {
    result |= NUON_IFIFO;
  }
  if(hostIFMT & _S_IFREG)
  {
    result |= NUON_IFREG;
  }
  if(hostIFMT & _S_IREAD)
  {
    result |= NUON_S_IRUSR;
  }
  if(hostIFMT & _S_IWRITE)
  {
    result |= NUON_S_IWUSR;
  }
  if(hostIFMT & _S_IEXEC)
  {
    result |= NUON_S_IXUSR;
  }

  return result;
}

static void ConvertSeparatorCharacters(char *pathname)
{
  if(pathname)
  {
    while(*pathname)
    {
      if(*pathname == '/')
      {
        *pathname = '\\';
      }
      
      pathname++;
    }
  }
}

void FileOpen(MPE &mpe)
{
  const uint32 path = mpe.regs[0];
  uint32 access = mpe.regs[1];
  uint32 mode = mpe.regs[2];
  const uint32 errnum = mpe.regs[3];

  int index;
  for (index = 0; index < 16 && fileDescriptors[index] >= 0; ++index) {}
  if (index < 16)
  {
    access = ConvertFlags(access);
    //Windows will set the read-only flag after opening the file if _S_IWRITE is not specified within the mode bits
    mode = (mode & _S_IREAD) | _S_IWRITE;

    char* pPath = (char*)nuonEnv.GetPointerToBiosParam(mpe, path);
    if(!strcmp("/rom/",pPath))
    {
      //the ROM file system itself, for FileIoctl
      const int32 fd = OpenRomFile(&romDevice, 0);
      if(fd >= 0)
      {
        mpe.regs[0] = fd;
        return;
      }
    }
    else if(!strncmp("/rom/",pPath,5))
    {
      uint32 size;
      const uint8* const data = PlayerROM_File(pPath + 5, size);
      const int32 fd = data ? OpenRomFile(data, size) : -1;
      if(fd >= 0)
      {
        mpe.regs[0] = fd;
        return;
      }
    }
    else if(!strncmp("/udf/",pPath,5) && !PlayerROM_Disc().empty())
    {
      auto it = discFiles.find(pPath + 5);
      if(it == discFiles.end())
      {
        std::vector<uint8> data;
        if(PlayerROM_ReadDiscFile(pPath + 5, data))
          it = discFiles.emplace(pPath + 5, std::move(data)).first;
      }
      const int32 fd = (it != discFiles.end()) ? OpenRomFile(it->second.data(), (uint32)it->second.size()) : -1;
      if(fd >= 0)
      {
        mpe.regs[0] = fd;
        return;
      }
    }
    else if(!strncmp("/iso9660/",pPath,9))
    {
      pPath += 9;
    }
    else if(!strncmp("/udf/",pPath,5))
    {
      pPath += 5;
    }

    GuestFileInfo info;
    size_t length = 0;
    while (length <= 4096 && pPath[length]) ++length;
    if (length <= 4096) info.path.assign(pPath, length);
    std::replace(info.path.begin(), info.path.end(), '\\', '/');
    std::string nativePath;
    if (!GuestFilePath(info.path, nativePath)) {
      *static_cast<uint32 *>(nuonEnv.GetPointerToMemory(mpe.mpeIndex, errnum)) = SwapBytes(uint32(EINVAL));
      mpe.regs[0] = uint32(-1);
      return;
    }
    const char *name = nativePath.c_str();
    info.mode = access & O_RDWR ? 2 : (access & _O_WRONLY ? 1 : 0);
    info.append = (access & _O_APPEND) != 0;
    int fd;
    if(_sopen_s(&fd, name, access, _SH_DENYNO, mode & (_S_IWRITE | _S_IREAD)) == 0 && fd != -1)
    {
      fileDescriptors[index] = fd;
      guestFileInfo[index] = std::move(info);
      mpe.regs[0] = uint32(index + 3);
      return;
    }
  }

  uint32* pErr = (uint32 *)nuonEnv.GetPointerToBiosParam(mpe, errnum, sizeof(uint32));
  *pErr = errno;
  SwapScalarBytes(pErr);
  mpe.regs[0] = -1;
}

void FileClose(MPE &mpe)
{
  const int32 fd = mpe.regs[0];
  const uint32 errnum = mpe.regs[1];

  if(RomFile* const rom = FindRomFile(fd))
  {
    rom->data = nullptr;
    mpe.regs[0] = 0;
    return;
  }

  int index;
  if((index = FindFileDescriptorIndex(fd)) >= 0)
  {
    int result = _close(fileDescriptors[index]);
    if(result != -1)
    {
      fileDescriptors[index] = -1;
      mpe.regs[0] = 0;
      return;
    }
  }

  uint32* pErr = (uint32 *)nuonEnv.GetPointerToBiosParam(mpe, errnum, sizeof(uint32));
  *pErr = EINVAL;
  SwapScalarBytes(pErr);
  mpe.regs[0] = -1;
}

void FileRead(MPE &mpe)
{
  const uint32 fd = mpe.regs[0];
  const uint32 buf = mpe.regs[1];
  const uint32 len = mpe.regs[2];
  const uint32 errnum = mpe.regs[3];

  if(RomFile* const rom = FindRomFile(fd))
  {
    const uint32 n = (len < rom->size - rom->pos) ? len : rom->size - rom->pos;
    memcpy(nuonEnv.GetPointerToBiosParam(mpe, buf, n), rom->data + rom->pos, n);
    rom->pos += n;
    mpe.regs[0] = n;
    return;
  }

  int32 index;
  if((index = FindFileDescriptorIndex(fd)) >= 0)
  {
    void* pBuf = nuonEnv.GetPointerToBiosParam(mpe, buf, len);
    int32 result = _read(fileDescriptors[index], pBuf, len);
    if(result != -1)
    {
      mpe.regs[0] = result;
      return;
    }
  }

  uint32* pErr = (uint32 *)nuonEnv.GetPointerToBiosParam(mpe, errnum, sizeof(uint32));
  *pErr = EBADF;
  SwapScalarBytes(pErr);
  mpe.regs[0] = -1;
}

void FileWrite(MPE &mpe)
{
  const uint32 fd = mpe.regs[0];
  const uint32 buf = mpe.regs[1];
  const uint32 len = mpe.regs[2];
  const uint32 errnum = mpe.regs[3];

  if((fd == NUON_FD_STDOUT) || (fd == NUON_FD_STDERR))
  {
    nuonEnv.WriteFile(mpe,fd,buf,len);
    mpe.regs[0] = len;
  }
  else
  {
    int32 index;
    if((index = FindFileDescriptorIndex(fd)) >= 0)
    {
      const void *pBuf = nuonEnv.GetPointerToBiosParam(mpe, buf);
      int32 result = _write(fileDescriptors[index], pBuf, len);
      if(result != -1)
      {
        mpe.regs[0] = result;
        return;
      }
    }

    uint32* pErr = (uint32 *)nuonEnv.GetPointerToBiosParam(mpe, errnum, sizeof(uint32));
    *pErr = errno;
    SwapScalarBytes(pErr);
    mpe.regs[0] = -1;
  }
}

// FileIoctl request for a ROM file: its address in the flash
constexpr uint32 FILE_IOCTL_ROM_ADDRESS = 0x30000;
// FileIoctl request on "/rom/": the ROM disk at the address in argp serves /rom/ (-1: the flash's own)
constexpr uint32 FILE_IOCTL_ROM_DISK = 0x30003;

void FileIoctl(MPE &mpe)
{
  if(const RomFile* const rom = FindRomFile(mpe.regs[0]))
  {
    if(mpe.regs[1] == FILE_IOCTL_ROM_DISK && rom->data == &romDevice)
    {
      mpe.regs[0] = PlayerROM_MountDisk(mpe.regs[2]) ? 0 : (uint32)-1;
      return;
    }
    if(mpe.regs[1] == FILE_IOCTL_ROM_ADDRESS)
    {
      *(uint32*)nuonEnv.GetPointerToBiosParam(mpe, mpe.regs[2], sizeof(uint32)) = SwapBytes(PlayerROM_Address(rom->data));
      mpe.regs[0] = 0;
    }
    else
      mpe.regs[0] = (uint32)-1;
    return;
  }

  //uint32 fd = mpe.regs[0];
  //uint32 request = mpe.regs[1];
  //uint32 argp = mpe.regs[2];
  //uint32 errnum = mpe.regs[3];

#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL,"This handler does nothing","Unimplemented File Call: FileIoctl",MB_OK);
#endif
}

void FileFstat(MPE &mpe)
{
  const uint32 fd = mpe.regs[0];
  const uint32 buf = mpe.regs[1];
  const uint32 errnum = mpe.regs[2];

  nuon_stat *pBuf = (nuon_stat *)nuonEnv.GetPointerToBiosParam(mpe, buf, sizeof(nuon_stat));

  if(const RomFile* const rom = FindRomFile(fd))
  {
    memset(pBuf, 0, sizeof(nuon_stat));
    pBuf->nuon_st_mode = SwapBytes((uint32)(NUON_IFREG | NUON_S_IRUSR | NUON_S_IRGRP | NUON_S_IROTH));
    pBuf->nuon_st_nlink = (int16)SwapBytes((uint16)1);
    pBuf->nuon_st_size = SwapBytes(rom->size);
    pBuf->nuon_st_blksize = SwapBytes((uint32)2048);
    pBuf->nuon_st_blocks = SwapBytes((rom->size + 2047) >> 11);
    mpe.regs[0] = 0;
    return;
  }

  if(fd <= NUON_FD_STDERR)
  {
    mpe.regs[0] = -1;

    switch(fd)
    {
      case NUON_FD_STDIN:
        pBuf->nuon_st_mode = NUON_IFCHR | NUON_S_IRUSR | NUON_S_IRGRP | NUON_S_IROTH;
        pBuf->nuon_st_dev = pBuf->nuon_st_rdev = NUON_FD_STDIN;
        SwapWordBytes((uint16 *)&pBuf->nuon_st_dev);
        SwapWordBytes((uint16 *)&pBuf->nuon_st_rdev);
        SwapScalarBytes((uint32 *)&pBuf->nuon_st_mode);
        mpe.regs[0] = 0;
        break;
      case NUON_FD_STDOUT:
        pBuf->nuon_st_mode = NUON_IFCHR | NUON_S_IWUSR | NUON_S_IWGRP | NUON_S_IWOTH;
        pBuf->nuon_st_dev = pBuf->nuon_st_rdev = NUON_FD_STDOUT;
        SwapWordBytes((uint16 *)&pBuf->nuon_st_dev);
        SwapWordBytes((uint16 *)&pBuf->nuon_st_rdev);
        SwapScalarBytes((uint32 *)&pBuf->nuon_st_mode);
        mpe.regs[0] = 0;
        break;
      case NUON_FD_STDERR:
        pBuf->nuon_st_mode = NUON_IFCHR | NUON_S_IWUSR | NUON_S_IWGRP | NUON_S_IWOTH;
        pBuf->nuon_st_dev = pBuf->nuon_st_rdev = NUON_FD_STDERR;
        SwapWordBytes((uint16 *)&pBuf->nuon_st_dev);
        SwapWordBytes((uint16 *)&pBuf->nuon_st_rdev);
        SwapScalarBytes((uint32 *)&pBuf->nuon_st_mode);
        mpe.regs[0] = 0;
        break;
    }
  }
  else
  {
    if (const int index = FindFileDescriptorIndex(fd); index >= 0)
    {
#if defined(_MSC_VER)
      struct _stat32 st;
      int32 result = _fstat32(fileDescriptors[index], &st);
#elif defined(_WIN32)
      // MinGW's msvcrt exports _fstat / _stat (no _fstat32 symbol)
      struct _stat st;
      int32 result = _fstat(fileDescriptors[index], &st);
#else
      struct stat st;
      int32 result = fstat(fileDescriptors[index], &st);
#endif
      if(result != -1)
      {
        pBuf->nuon_st_atime = st.st_atime;
        pBuf->nuon_st_blksize = 1;
        pBuf->nuon_st_blocks = st.st_size;
        pBuf->nuon_st_ctime = st.st_ctime;
        pBuf->nuon_st_dev = st.st_dev;
        pBuf->nuon_st_gid = st.st_gid;
        pBuf->nuon_st_ino = st.st_ino;
        pBuf->nuon_st_mode = ConvertIFMT(st.st_mode);
        pBuf->nuon_st_mtime = st.st_mtime;
        pBuf->nuon_st_nlink = st.st_nlink;
        pBuf->nuon_st_rdev = st.st_rdev;
        pBuf->nuon_st_size = st.st_size;
        pBuf->nuon_st_uid = st.st_uid;

        SwapWordBytes((uint16 *)&pBuf->nuon_st_dev);
        SwapWordBytes((uint16 *)&pBuf->nuon_st_nlink);
        SwapWordBytes((uint16 *)&pBuf->nuon_st_gid);
        SwapWordBytes((uint16 *)&pBuf->nuon_st_uid);
        SwapWordBytes((uint16 *)&pBuf->nuon_st_rdev);
        SwapScalarBytes((uint32 *)&pBuf->nuon_st_atime);
        SwapScalarBytes((uint32 *)&pBuf->nuon_st_ctime);
        SwapScalarBytes((uint32 *)&pBuf->nuon_st_mtime);
        SwapScalarBytes((uint32 *)&pBuf->nuon_st_ino);
        SwapScalarBytes((uint32 *)&pBuf->nuon_st_mode);
        SwapScalarBytes((uint32 *)&pBuf->nuon_st_size);
        SwapScalarBytes((uint32 *)&pBuf->nuon_st_blocks);
        SwapScalarBytes((uint32 *)&pBuf->nuon_st_blksize);
        mpe.regs[0] = 0;

        return;
      }
    }

    uint32* pErr = (uint32 *)nuonEnv.GetPointerToBiosParam(mpe, errnum, sizeof(uint32));
    *pErr = errno;
    SwapScalarBytes(pErr);
    mpe.regs[0] = -1;
  }
}

void FileStat(MPE &mpe)
{
  const uint32 path = mpe.regs[0];
  //uint32 buf = mpe.regs[1];
  //uint32 errnum = mpe.regs[2];

#ifdef ENABLE_EMULATION_MESSAGEBOXES
  const char * const pPath = (char *)nuonEnv.GetPointerToBiosParam(mpe, path);
  MessageBox(NULL,pPath,"Unimplemented File Call: FileStat",MB_OK);
#endif

  mpe.regs[0] = 0;
}

void FileIsatty(MPE &mpe)
{
  const uint32 path = mpe.regs[0];
  //uint32 errnum = mpe.regs[1];

#ifdef ENABLE_EMULATION_MESSAGEBOXES
  const char * const pPath = (char *)nuonEnv.GetPointerToBiosParam(mpe, path);
  MessageBox(NULL,pPath,"Unimplemented File Call: FileIsatty",MB_OK);
#endif
}

void FileLseek(MPE &mpe)
{
  const uint32 fd = mpe.regs[0];
  const uint32 offset = mpe.regs[1];
  const uint32 whence = mpe.regs[2];
  const uint32 errnum = mpe.regs[3];

  if(RomFile* const rom = FindRomFile(fd))
  {
    const int64 base = (whence == SEEK_SET) ? 0 : ((whence == SEEK_CUR) ? (int64)rom->pos : (int64)rom->size);
    const int64 pos = base + (int32)offset;
    if(pos >= 0 && pos <= (int64)rom->size)
    {
      rom->pos = (uint32)pos;
      mpe.regs[0] = rom->pos;
      return;
    }
  }
  else if((/*index =*/ FindFileDescriptorIndex(fd)) >= 0)
  if (const int index = FindFileDescriptorIndex(fd); index >= 0)
  {
    int32 result = _lseek(fileDescriptors[index], int32(offset), whence);
    if(result != -1)
    {
      mpe.regs[0] = result;
      return;
    }
  }

  uint32* pErr = (uint32 *)nuonEnv.GetPointerToBiosParam(mpe, errnum, sizeof(uint32));
  *pErr = EBADF;
  SwapScalarBytes(pErr);
  mpe.regs[0] = -1;
}

void FileLink(MPE &mpe)
{
  //uint32 oldpath = mpe.regs[0];
  //uint32 newpath = mpe.regs[1];
  //uint32 errnum = mpe.regs[2];

#ifdef ENABLE_EMULATION_MESSAGEBOXES
  MessageBox(NULL,"This handler does nothing","Unimplemented File Call: FileLink",MB_OK);
#endif
}

void FileLstat(MPE &mpe)
{
  const uint32 file_name = mpe.regs[0];
  //uint32 buf = mpe.regs[1];
  //uint32 errnum = mpe.regs[2];

#ifdef ENABLE_EMULATION_MESSAGEBOXES
  const char * const pFilename = (char *)nuonEnv.GetPointerToBiosParam(mpe, file_name);
  MessageBox(NULL,pFilename,"Unimplemented File Call: FileLstat",MB_OK);
#endif
}

void FileUnlink(MPE &mpe)
{
  const uint32 pathname = mpe.regs[0];
  //uint32 errnum = mpe.regs[1];

#ifdef ENABLE_EMULATION_MESSAGEBOXES
  const char * const pPathname = (char *)nuonEnv.GetPointerToBiosParam(mpe, pathname);
  MessageBox(NULL,pPathname,"Unimplemented File Call: FileUnlink",MB_OK);
#endif
}
