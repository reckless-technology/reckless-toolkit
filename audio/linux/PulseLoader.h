// libpulse, loaded by name the first time the desktop's sound is to be read or put back (DesktopSound.h): nothing is
// linked and no PulseAudio header is included, so a machine without libpulse - or a build without its development
// package - runs as any other and simply does not restore. PipeWire answers the same protocol (pipewire-pulse), which
// is how a client without libpipewire reaches the nodes' volumes, mutes and defaults. The structures a callback is
// handed are restated here to the field a caller reads, in libpulse's own order; the sizes of the ones a caller
// allocates are not needed, as libpulse allocates them.
#pragma once

#include <cstdint>

namespace reckless::audio::pulse
{
struct MainLoop;     ///< `pa_mainloop`, opaque
struct MainLoopApi;  ///< `pa_mainloop_api`, opaque
struct Context;      ///< `pa_context`, opaque
struct Operation;    ///< `pa_operation`, opaque
struct PropertyList; ///< `pa_proplist`, opaque

/** `pa_sample_spec`. */
struct SampleSpec
{
    int           format;   ///< the sample format
    std::uint32_t rate;     ///< the rate
    std::uint8_t  channels; ///< the channels
};

/** `pa_channel_map`. */
struct ChannelMap
{
    std::uint8_t channels; ///< the channels
    int          map[32];  ///< each one's position
};

/** `pa_cvolume`: a volume for each channel, 65536 being 100 %. */
struct ChannelVolumes
{
    std::uint8_t  channels;   ///< the channels
    std::uint32_t values[32]; ///< each one's volume
};

/** `pa_sink_info` and, with `monitor_of_sink` in the place of `monitor_source`, `pa_source_info`, as far as the
    properties: the same layout to there. */
struct NodeInfo
{
    const char    *name;         ///< the node's name
    std::uint32_t  index;        ///< its index
    const char    *description;  ///< its description
    SampleSpec     sample_spec;  ///< its sample spec
    ChannelMap     channel_map;  ///< its channel map
    std::uint32_t  owner_module; ///< the module that made it
    ChannelVolumes volume;       ///< its volumes
    int            mute;         ///< non-zero when muted
    std::uint32_t  monitor;      ///< a sink's monitor source, or a source's monitored sink (-1: none)
    const char    *monitor_name; ///< the same by name
    std::uint64_t  latency;      ///< its latency
    const char    *driver;       ///< its driver
    int            flags;        ///< its flags
    PropertyList  *proplist;     ///< its properties
};

/** `pa_server_info`. */
struct ServerInfo
{
    const char *user_name;           ///< the user
    const char *host_name;           ///< the host
    const char *server_version;      ///< the server's version
    const char *server_name;         ///< the server's name
    SampleSpec  sample_spec;         ///< its default sample spec
    const char *default_sink_name;   ///< the default sink
    const char *default_source_name; ///< the default source
};

using InfoCallback = void (*)(Context *, const NodeInfo *, int, void *); ///< `pa_sink_info_cb_t`, for sinks and sources
using ServerCallback  = void (*)(Context *, const ServerInfo *, void *); ///< `pa_server_info_cb_t`
using SuccessCallback = void (*)(Context *, int, void *);                ///< `pa_context_success_cb_t`

inline constexpr int kContextReady      = 4; ///< `PA_CONTEXT_READY`
inline constexpr int kContextFailed     = 5; ///< `PA_CONTEXT_FAILED`
inline constexpr int kContextTerminated = 6; ///< `PA_CONTEXT_TERMINATED`
inline constexpr int kOperationRunning  = 0; ///< `PA_OPERATION_RUNNING`
inline constexpr int kNoAutospawn       = 2; ///< `PA_CONTEXT_NOAUTOSPAWN`: never start a server

/** The functions of libpulse the restore calls, each null where the library or the symbol is missing. */
struct Functions
{
    MainLoop *(*mainloop_new)()                                        = nullptr; ///< `pa_mainloop_new`
    void (*mainloop_free)(MainLoop *)                                  = nullptr; ///< `pa_mainloop_free`
    MainLoopApi *(*mainloop_get_api)(MainLoop *)                       = nullptr; ///< `pa_mainloop_get_api`
    int (*mainloop_iterate)(MainLoop *, int, int *)                    = nullptr; ///< `pa_mainloop_iterate`
    Context *(*context_new)(MainLoopApi *, const char *)               = nullptr; ///< `pa_context_new`
    int (*context_connect)(Context *, const char *, int, const void *) = nullptr; ///< `pa_context_connect`
    int (*context_get_state)(const Context *)                          = nullptr; ///< `pa_context_get_state`
    void (*context_disconnect)(Context *)                              = nullptr; ///< `pa_context_disconnect`
    void (*context_unref)(Context *)                                   = nullptr; ///< `pa_context_unref`
    Operation *(*get_sink_info_list)(Context *, InfoCallback, void *)  = nullptr; ///< `pa_context_get_sink_info_list`
    Operation *(*get_source_info_list)(Context *, InfoCallback,
                                       void *)                         = nullptr; ///< `pa_context_get_source_info_list`
    Operation *(*get_server_info)(Context *, ServerCallback, void *)   = nullptr; ///< `pa_context_get_server_info`
    Operation *(*set_sink_volume_by_name)(Context *, const char *, const ChannelVolumes *, SuccessCallback,
                                          void *)   = nullptr; ///< `pa_context_set_sink_volume_by_name`
    Operation *(*set_source_volume_by_name)(Context *, const char *, const ChannelVolumes *, SuccessCallback,
                                            void *) = nullptr; ///< `pa_context_set_source_volume_by_name`
    Operation *(*set_sink_mute_by_name)(Context *, const char *, int, SuccessCallback,
                                        void *)     = nullptr; ///< `pa_context_set_sink_mute_by_name`
    Operation *(*set_source_mute_by_name)(Context *, const char *, int, SuccessCallback,
                                          void *)   = nullptr; ///< `pa_context_set_source_mute_by_name`
    Operation *(*set_default_sink)(Context *, const char *, SuccessCallback,
                                   void *)          = nullptr; ///< `pa_context_set_default_sink`
    Operation *(*set_default_source)(Context *, const char *, SuccessCallback,
                                     void *)        = nullptr;                  ///< `pa_context_set_default_source`
    int (*operation_get_state)(const Operation *)   = nullptr;                  ///< `pa_operation_get_state`
    void (*operation_unref)(Operation *)            = nullptr;                  ///< `pa_operation_unref`
    const char *(*proplist_gets)(const PropertyList *, const char *) = nullptr; ///< `pa_proplist_gets`
    bool is_available = false; ///< true when the library and every function above loaded
};

/** libpulse's functions, loaded on the first call (`libpulse.so.0`, then `libpulse.so`) and kept for the process's
   life.
    @return  the functions; `is_available` false where the library is not there */
const Functions &Library();
} // namespace reckless::audio::pulse
