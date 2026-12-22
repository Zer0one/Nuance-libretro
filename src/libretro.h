// libretro API header - standard interface for RetroArch cores
// See: https://docs.libretro.com/

#ifndef LIBRETRO_H
#define LIBRETRO_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RETRO_API_VERSION 1

#define RETRO_DEVICE_NONE     0
#define RETRO_DEVICE_JOYPAD   1
#define RETRO_DEVICE_MOUSE    2
#define RETRO_DEVICE_KEYBOARD 3
#define RETROK_0 48
#define RETROK_KP0 256
#define RETROK_BACKSPACE 8
#define RETROK_RETURN 13
#define RETROK_SPACE 32
#define RETROK_MINUS 45
#define RETROK_PERIOD 46
#define RETROK_SLASH 47
#define RETROK_SEMICOLON 59
#define RETROK_EQUALS 61
#define RETROK_LEFTBRACKET 91
#define RETROK_BACKSLASH 92
#define RETROK_RIGHTBRACKET 93
#define RETROK_b 98
#define RETROK_c 99
#define RETROK_g 103
#define RETROK_i 105
#define RETROK_j 106
#define RETROK_l 108
#define RETROK_m 109
#define RETROK_n 110
#define RETROK_o 111
#define RETROK_p 112
#define RETROK_u 117
#define RETROK_v 118
#define RETROK_z 122
#define RETROK_UP 273
#define RETROK_DOWN 274
#define RETROK_RIGHT 275
#define RETROK_LEFT 276
#define RETROK_HOME 278
#define RETROK_END 279
#define RETROK_PAGEUP 280
#define RETROK_PAGEDOWN 281
#define RETROK_F10 291
#define RETRO_DEVICE_LIGHTGUN 4
#define RETRO_DEVICE_ANALOG   5

#define RETRO_DEVICE_ID_JOYPAD_B        0
#define RETRO_DEVICE_ID_JOYPAD_Y        1
#define RETRO_DEVICE_ID_JOYPAD_SELECT   2
#define RETRO_DEVICE_ID_JOYPAD_START    3
#define RETRO_DEVICE_ID_JOYPAD_UP       4
#define RETRO_DEVICE_ID_JOYPAD_DOWN     5
#define RETRO_DEVICE_ID_JOYPAD_LEFT     6
#define RETRO_DEVICE_ID_JOYPAD_RIGHT    7
#define RETRO_DEVICE_ID_JOYPAD_A        8
#define RETRO_DEVICE_ID_JOYPAD_X        9
#define RETRO_DEVICE_ID_JOYPAD_L       10
#define RETRO_DEVICE_ID_JOYPAD_R       11
#define RETRO_DEVICE_ID_JOYPAD_L2      12
#define RETRO_DEVICE_ID_JOYPAD_R2      13
#define RETRO_DEVICE_ID_JOYPAD_L3      14
#define RETRO_DEVICE_ID_JOYPAD_R3      15

#define RETRO_REGION_NTSC 0
#define RETRO_REGION_PAL  1

#define RETRO_MEMORY_MASK       0xff
#define RETRO_MEMORY_SAVE_RAM   0
#define RETRO_MEMORY_RTC        1
#define RETRO_MEMORY_SYSTEM_RAM 2
#define RETRO_MEMORY_VIDEO_RAM  3

enum retro_pixel_format {
   RETRO_PIXEL_FORMAT_0RGB1555 = 0,
   RETRO_PIXEL_FORMAT_XRGB8888 = 1,
   RETRO_PIXEL_FORMAT_RGB565   = 2,
   RETRO_PIXEL_FORMAT_UNKNOWN  = INT32_MAX
};

enum retro_hw_context_type {
   RETRO_HW_CONTEXT_NONE       = 0,
   RETRO_HW_CONTEXT_OPENGL     = 1,
   RETRO_HW_CONTEXT_OPENGLES2  = 2,
   RETRO_HW_CONTEXT_OPENGL_CORE = 3,
   RETRO_HW_CONTEXT_OPENGLES3  = 4,
   RETRO_HW_CONTEXT_OPENGLES_VERSION = 5,
   RETRO_HW_CONTEXT_VULKAN     = 6,
   RETRO_HW_CONTEXT_DUMMY = INT32_MAX
};

#define RETRO_ENVIRONMENT_SET_ROTATION              1
#define RETRO_ENVIRONMENT_GET_OVERSCAN              2
#define RETRO_ENVIRONMENT_GET_CAN_DUPE              3
#define RETRO_ENVIRONMENT_SET_MESSAGE               6
/* const struct retro_message * -- the message RETRO_ENVIRONMENT_SET_MESSAGE shows */
struct retro_message
{
   const char *msg;        /* Message to be displayed. */
   unsigned    frames;     /* Duration in frames of message. */
};
#define RETRO_ENVIRONMENT_SHUTDOWN                   7
#define RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL      8
#define RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY        9
#define RETRO_ENVIRONMENT_SET_PIXEL_FORMAT           10
#define RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS      11
#define RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK      12
#define RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE 13
#define RETRO_ENVIRONMENT_SET_HW_RENDER              14
#define RETRO_ENVIRONMENT_GET_VARIABLE               15
#define RETRO_ENVIRONMENT_SET_VARIABLES              16
#define RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE      (47 | 0x10000)
#define RETRO_AV_ENABLE_VIDEO                         (1 << 0)
#define RETRO_ENVIRONMENT_GET_THROTTLE_STATE           (71 | 0x10000)
struct retro_throttle_state { unsigned mode; float rate; };
#define RETRO_THROTTLE_FAST_FORWARD                   2

#define RETRO_ENVIRONMENT_GET_FASTFORWARDING          (49 | 0x10000)
#define RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT       (72 | 0x10000)
#define RETRO_SAVESTATE_CONTEXT_NORMAL                0
#define RETRO_DEVICE_INDEX_ANALOG_LEFT 0
#define RETRO_DEVICE_ID_ANALOG_X 0
#define RETRO_DEVICE_ID_ANALOG_Y 1
#define RETRO_DEVICE_ID_MOUSE_X 0
#define RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY 55
#define RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK 69
struct retro_core_option_display { const char* key; bool visible; };
struct retro_core_options_update_display_callback { bool (*callback)(void); };
#define RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE         17
#define RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME        18
#define RETRO_ENVIRONMENT_GET_LIBRETRO_PATH          19
#define RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK    21
#define RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK         22
#define RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE       23
#define RETRO_ENVIRONMENT_GET_INPUT_DEVICE_CAPABILITIES 24
#define RETRO_ENVIRONMENT_GET_LOG_INTERFACE          27
#define RETRO_ENVIRONMENT_GET_PERF_INTERFACE         28
#define RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY  30
#define RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY         31
#define RETRO_ENVIRONMENT_SET_CONTROLLER_INFO        35
#define RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO         32
#define RETRO_ENVIRONMENT_SET_GEOMETRY               37
#define RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION    52
#define RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER      56
#define RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2        67
#define RETRO_ENVIRONMENT_SET_VARIABLE               70

typedef bool (*retro_environment_t)(unsigned cmd, void *data);
typedef void (*retro_video_refresh_t)(const void *data, unsigned width, unsigned height, size_t pitch);
typedef void (*retro_audio_sample_t)(int16_t left, int16_t right);
typedef size_t (*retro_audio_sample_batch_t)(const int16_t *data, size_t frames);
typedef void (*retro_input_poll_t)(void);
typedef void (*retro_keyboard_event_t)(bool down, unsigned keycode, uint32_t character, uint16_t key_modifiers);
struct retro_keyboard_callback { retro_keyboard_event_t callback; };
typedef int16_t (*retro_input_state_t)(unsigned port, unsigned device, unsigned index, unsigned id);
typedef void (*retro_hw_context_reset_t)(void);
typedef uintptr_t (*retro_hw_get_current_framebuffer_t)(void);
typedef void *(*retro_hw_get_proc_address_t)(const char *sym);

struct retro_hw_render_callback {
   enum retro_hw_context_type context_type;
   retro_hw_context_reset_t context_reset;
   retro_hw_get_current_framebuffer_t get_current_framebuffer;
   retro_hw_get_proc_address_t get_proc_address;
   bool depth;
   bool stencil;
   bool bottom_left_origin;
   unsigned version_major;
   unsigned version_minor;
   bool cache_context;
   retro_hw_context_reset_t context_destroy;
   bool debug_context;
};

struct retro_system_info {
   const char *library_name;
   const char *library_version;
   const char *valid_extensions;
   bool need_fullpath;
   bool block_extract;
};

struct retro_game_geometry {
   unsigned base_width;
   unsigned base_height;
   unsigned max_width;
   unsigned max_height;
   float aspect_ratio;
};

struct retro_system_timing {
   double fps;
   double sample_rate;
};

struct retro_system_av_info {
   struct retro_game_geometry geometry;
   struct retro_system_timing timing;
};

struct retro_game_info {
   const char *path;
   const void *data;
   size_t size;
   const char *meta;
};


struct retro_disk_control_callback {
   bool (*set_eject_state)(bool);
   bool (*get_eject_state)(void);
   unsigned (*get_image_index)(void);
   bool (*set_image_index)(unsigned);
   unsigned (*get_num_images)(void);
   bool (*replace_image_index)(unsigned, const struct retro_game_info *);
   bool (*add_image_index)(void);
};

struct retro_disk_control_ext_callback {
   bool (*set_eject_state)(bool);
   bool (*get_eject_state)(void);
   unsigned (*get_image_index)(void);
   bool (*set_image_index)(unsigned);
   unsigned (*get_num_images)(void);
   bool (*replace_image_index)(unsigned, const struct retro_game_info *);
   bool (*add_image_index)(void);
   bool (*set_initial_image)(unsigned, const char *);
   bool (*get_image_path)(unsigned, char *, size_t);
   bool (*get_image_label)(unsigned, char *, size_t);
};

#define RETRO_NUM_CORE_OPTION_VALUES_MAX 128

struct retro_core_option_value {
   const char *value;
   const char *label;
};

struct retro_core_option_v2_category {
   const char *key;
   const char *desc;
   const char *info;
};

struct retro_core_option_v2_definition {
   const char *key;
   const char *desc;
   const char *desc_categorized;
   const char *info;
   const char *info_categorized;
   const char *category_key;
   struct retro_core_option_value values[RETRO_NUM_CORE_OPTION_VALUES_MAX];
   const char *default_value;
};

struct retro_core_options_v2 {
   struct retro_core_option_v2_category *categories;
   struct retro_core_option_v2_definition *definitions;
};

struct retro_variable {
   const char *key;
   const char *value;
};

struct retro_controller_description {
    const char *desc;
    unsigned id;
};

struct retro_controller_info {
    const struct retro_controller_description *types;
    unsigned num_types;
};

struct retro_input_descriptor {
   unsigned port;
   unsigned device;
   unsigned index;
   unsigned id;
   const char *description;
};

enum retro_log_level { RETRO_LOG_DEBUG = 0, RETRO_LOG_INFO, RETRO_LOG_WARN, RETRO_LOG_ERROR };
typedef void (*retro_log_printf_t)(enum retro_log_level level, const char *fmt, ...);

/* unsigned * -- the version of the message interface; 1 or more: RETRO_ENVIRONMENT_SET_MESSAGE_EXT */
#define RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION 57
#define RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE 58
#define RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION 59
/* const struct retro_message_ext * -- a message with a duration in ms, a level and a target */
#define RETRO_ENVIRONMENT_SET_MESSAGE_EXT 60
enum retro_message_target
{
   RETRO_MESSAGE_TARGET_ALL = 0,
   RETRO_MESSAGE_TARGET_OSD,
   RETRO_MESSAGE_TARGET_LOG
};
enum retro_message_type
{
   RETRO_MESSAGE_TYPE_NOTIFICATION = 0,
   RETRO_MESSAGE_TYPE_NOTIFICATION_ALT,
   RETRO_MESSAGE_TYPE_STATUS,
   RETRO_MESSAGE_TYPE_PROGRESS
};
struct retro_message_ext
{
   const char *msg;
   unsigned duration;      /* in ms */
   unsigned priority;
   enum retro_log_level level;
   enum retro_message_target target;
   enum retro_message_type type;
   int8_t progress;        /* -1: no progress */
};
struct retro_log_callback {
   retro_log_printf_t log;
};

#define RETRO_HW_FRAME_BUFFER_VALID ((void*)-1)

void retro_init(void);
void retro_deinit(void);
unsigned retro_api_version(void);
void retro_get_system_info(struct retro_system_info *info);
void retro_get_system_av_info(struct retro_system_av_info *info);
void retro_set_environment(retro_environment_t);
void retro_set_video_refresh(retro_video_refresh_t);
void retro_set_audio_sample(retro_audio_sample_t);
void retro_set_audio_sample_batch(retro_audio_sample_batch_t);
void retro_set_input_poll(retro_input_poll_t);
void retro_set_input_state(retro_input_state_t);
void retro_set_controller_port_device(unsigned port, unsigned device);
void retro_reset(void);
void retro_run(void);
size_t retro_serialize_size(void);
bool retro_serialize(void *data, size_t size);
bool retro_unserialize(const void *data, size_t size);
void retro_cheat_reset(void);
void retro_cheat_set(unsigned index, bool enabled, const char *code);
bool retro_load_game(const struct retro_game_info *game);
bool retro_load_game_special(unsigned game_type, const struct retro_game_info *info, size_t num_info);
void retro_unload_game(void);
unsigned retro_get_region(void);
void *retro_get_memory_data(unsigned id);
size_t retro_get_memory_size(unsigned id);

#ifdef __cplusplus
}
#endif

#endif
