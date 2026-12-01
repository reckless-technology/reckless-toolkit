// libpulse opened by name, once; see PulseLoader.h.
#include "PulseLoader.h"

#include <dlfcn.h>

namespace reckless::audio::pulse
{
namespace
{
/** `function` from `library` by its libpulse name, or null.
    @tparam Function  the function pointer's type
    @param library    the dlopen handle, or null for none
    @param name       the symbol's name
    @param function   set to the symbol's address, or null */
template <typename Function> void Find(void *library, const char *name, Function &function)
{
    function = library != nullptr ? reinterpret_cast<Function>(dlsym(library, name)) : nullptr;
}

/** libpulse opened and each function looked up in it.
    @return  the functions */
Functions Load()
{
    void *library = dlopen("libpulse.so.0", RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr)
    {
        library = dlopen("libpulse.so", RTLD_NOW | RTLD_LOCAL);
    }
    Functions f;
    Find(library, "pa_mainloop_new", f.mainloop_new);
    Find(library, "pa_mainloop_free", f.mainloop_free);
    Find(library, "pa_mainloop_get_api", f.mainloop_get_api);
    Find(library, "pa_mainloop_iterate", f.mainloop_iterate);
    Find(library, "pa_context_new", f.context_new);
    Find(library, "pa_context_connect", f.context_connect);
    Find(library, "pa_context_get_state", f.context_get_state);
    Find(library, "pa_context_disconnect", f.context_disconnect);
    Find(library, "pa_context_unref", f.context_unref);
    Find(library, "pa_context_get_sink_info_list", f.get_sink_info_list);
    Find(library, "pa_context_get_source_info_list", f.get_source_info_list);
    Find(library, "pa_context_get_server_info", f.get_server_info);
    Find(library, "pa_context_set_sink_volume_by_name", f.set_sink_volume_by_name);
    Find(library, "pa_context_set_source_volume_by_name", f.set_source_volume_by_name);
    Find(library, "pa_context_set_sink_mute_by_name", f.set_sink_mute_by_name);
    Find(library, "pa_context_set_source_mute_by_name", f.set_source_mute_by_name);
    Find(library, "pa_context_set_default_sink", f.set_default_sink);
    Find(library, "pa_context_set_default_source", f.set_default_source);
    Find(library, "pa_operation_get_state", f.operation_get_state);
    Find(library, "pa_operation_unref", f.operation_unref);
    Find(library, "pa_proplist_gets", f.proplist_gets);
    f.is_available = library != nullptr && f.mainloop_new && f.mainloop_free && f.mainloop_get_api &&
                     f.mainloop_iterate && f.context_new && f.context_connect && f.context_get_state &&
                     f.context_disconnect && f.context_unref && f.get_sink_info_list && f.get_source_info_list &&
                     f.get_server_info && f.set_sink_volume_by_name && f.set_source_volume_by_name &&
                     f.set_sink_mute_by_name && f.set_source_mute_by_name && f.set_default_sink &&
                     f.set_default_source && f.operation_get_state && f.operation_unref && f.proplist_gets;
    return f;
}
} // namespace

const Functions &Library()
{
    static const Functions functions = Load();
    return functions;
}
} // namespace reckless::audio::pulse
