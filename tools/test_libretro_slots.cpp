// Build with C++17 and link the core under test. Pass absolute paths.
// Usage: test_libretro_slots SYSTEM_DIR EMPTY_SAVE_DIR CONTENT SAME_CONTENT OTHER_CONTENT
// SAME_CONTENT may be renamed or in another supported image container.
#include "../src/libretro.h"

#include <cstdio>
#include <cstring>
#include <vector>

static const char *systemDirectory;
static const char *saveDirectory;

static bool environment(unsigned cmd, void *data)
{
    switch (cmd) {
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        *static_cast<const char **>(data) = systemDirectory;
        return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        *static_cast<const char **>(data) = saveDirectory;
        return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        auto &option = *static_cast<retro_variable *>(data);
        if (std::strcmp(option.key, "nuance_renderer") != 0) return false;
        option.value = "software";
        return true;
    }
    default:
        return false;
    }
}

static bool load(const char *path)
{
    const retro_game_info game{path, nullptr, 0, nullptr};
    if (retro_load_game(&game)) return true;
    std::fprintf(stderr, "Could not load content: %s\n", path);
    return false;
}

static bool check(const char *path, const std::vector<unsigned char> &slot, bool expected)
{
    if (!load(path)) return false;
    const bool restored = retro_unserialize(slot.data(), slot.size());
    retro_unload_game();
    if (restored == expected) return true;
    std::fprintf(stderr, "Unexpected slot %s for %s\n", restored ? "acceptance" : "rejection", path);
    return false;
}

int main(int argc, char **argv)
{
    if (argc != 6) {
        std::fprintf(stderr, "Usage: %s SYSTEM_DIR EMPTY_SAVE_DIR CONTENT SAME_CONTENT OTHER_CONTENT\n", argv[0]);
        return 2;
    }
    systemDirectory = argv[1];
    saveDirectory = argv[2];
    retro_set_environment(environment);
    retro_set_video_refresh([](const void *, unsigned, unsigned, size_t) {});
    retro_set_audio_sample_batch([](const int16_t *, size_t frames) { return frames; });
    retro_set_input_poll([] {});
    retro_set_input_state([](unsigned, unsigned, unsigned, unsigned) -> int16_t { return 0; });
    retro_init();
    bool ok = load(argv[3]);
    if (ok) {
        std::vector<unsigned char> slot(retro_serialize_size());
        ok = !slot.empty() && retro_serialize(slot.data(), slot.size());
        retro_unload_game();
        if (ok) ok = check(argv[4], slot, true) && check(argv[5], slot, false);
        else std::fprintf(stderr, "Could not save initial machine state\n");
    }
    retro_deinit();
    if (ok) std::puts("PASS: matching content restored, different content rejected.");
    return ok ? 0 : 1;
}
