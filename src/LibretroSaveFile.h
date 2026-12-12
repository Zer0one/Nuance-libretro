#pragma once

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <string>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

inline bool WriteLibretroSaveFile(const std::string& path, const void* data, std::size_t size)
{
#ifdef _WIN32
    const int pid = _getpid();
#else
    const auto pid = getpid();
#endif
    const std::string pending = path + ".tmp-" + std::to_string(pid);
    FILE* output = fopen(pending.c_str(), "wb");
    if (!output)
        return false;

    const bool complete = fwrite(data, 1, size, output) == size;
    const bool closed = fclose(output) == 0;
    std::error_code error;
    if (complete && closed)
        std::filesystem::rename(pending, path, error);
    if (!complete || !closed || error) {
        std::filesystem::remove(pending, error);
        return false;
    }
    return true;
}
