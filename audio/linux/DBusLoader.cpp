// libdbus opened by name, once; see DBusLoader.h.
#include "DBusLoader.h"

#include <dlfcn.h>

namespace reckless::audio::dbus
{
namespace
{
/** `function` from `library` by its libdbus name, or null. A symbol's address as a function pointer is what dlsym
    exists to hand out (POSIX requires the conversion to work).
    @tparam Function  the function pointer's type
    @param library    the dlopen handle, or null for none
    @param name       the symbol's name in libdbus
    @param function   set to the symbol's address, or null */
template <typename Function> void Find(void *library, const char *name, Function &function)
{
    function = library != nullptr ? reinterpret_cast<Function>(dlsym(library, name)) : nullptr;
}

/** libdbus opened and each function looked up in it.
    @return  the functions, `is_available` true when none is missing */
Functions Load()
{
    void *library = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr)
    {
        library = dlopen("libdbus-1.so", RTLD_NOW | RTLD_LOCAL);
    }
    Functions f;
    Find(library, "dbus_threads_init_default", f.threads_init_default);
    Find(library, "dbus_error_init", f.error_init);
    Find(library, "dbus_error_free", f.error_free);
    Find(library, "dbus_connection_open_private", f.connection_open_private);
    Find(library, "dbus_connection_set_exit_on_disconnect", f.connection_set_exit_on_disconnect);
    Find(library, "dbus_connection_get_is_connected", f.connection_get_is_connected);
    Find(library, "dbus_connection_close", f.connection_close);
    Find(library, "dbus_connection_unref", f.connection_unref);
    Find(library, "dbus_connection_add_filter", f.connection_add_filter);
    Find(library, "dbus_connection_remove_filter", f.connection_remove_filter);
    Find(library, "dbus_connection_read_write_dispatch", f.connection_read_write_dispatch);
    Find(library, "dbus_connection_send", f.connection_send);
    Find(library, "dbus_connection_flush", f.connection_flush);
    Find(library, "dbus_connection_send_with_reply_and_block", f.connection_send_with_reply_and_block);
    Find(library, "dbus_bus_register", f.bus_register);
    Find(library, "dbus_bus_request_name", f.bus_request_name);
    Find(library, "dbus_bus_release_name", f.bus_release_name);
    Find(library, "dbus_message_new_method_call", f.message_new_method_call);
    Find(library, "dbus_message_new_method_return", f.message_new_method_return);
    Find(library, "dbus_message_new_error", f.message_new_error);
    Find(library, "dbus_message_unref", f.message_unref);
    Find(library, "dbus_message_get_type", f.message_get_type);
    Find(library, "dbus_message_get_path", f.message_get_path);
    Find(library, "dbus_message_get_interface", f.message_get_interface);
    Find(library, "dbus_message_get_member", f.message_get_member);
    Find(library, "dbus_message_iter_init", f.message_iter_init);
    Find(library, "dbus_message_iter_init_append", f.message_iter_init_append);
    Find(library, "dbus_message_iter_get_arg_type", f.message_iter_get_arg_type);
    Find(library, "dbus_message_iter_get_basic", f.message_iter_get_basic);
    Find(library, "dbus_message_iter_recurse", f.message_iter_recurse);
    Find(library, "dbus_message_iter_next", f.message_iter_next);
    Find(library, "dbus_message_iter_append_basic", f.message_iter_append_basic);
    Find(library, "dbus_message_iter_open_container", f.message_iter_open_container);
    Find(library, "dbus_message_iter_close_container", f.message_iter_close_container);
    f.is_available = library != nullptr && f.threads_init_default && f.error_init && f.error_free &&
                     f.connection_open_private && f.connection_set_exit_on_disconnect &&
                     f.connection_get_is_connected && f.connection_close && f.connection_unref &&
                     f.connection_add_filter && f.connection_remove_filter && f.connection_read_write_dispatch &&
                     f.connection_send && f.connection_flush && f.connection_send_with_reply_and_block &&
                     f.bus_register && f.bus_request_name && f.bus_release_name && f.message_new_method_call &&
                     f.message_new_method_return && f.message_new_error && f.message_unref && f.message_get_type &&
                     f.message_get_path && f.message_get_interface && f.message_get_member && f.message_iter_init &&
                     f.message_iter_init_append && f.message_iter_get_arg_type && f.message_iter_get_basic &&
                     f.message_iter_recurse && f.message_iter_next && f.message_iter_append_basic &&
                     f.message_iter_open_container && f.message_iter_close_container;
    if (f.is_available)
    {
        f.threads_init_default(); // before any other call that two threads may make on a connection
    }
    return f;
}
} // namespace

const Functions &Library()
{
    static const Functions functions = Load();
    return functions;
}
} // namespace reckless::audio::dbus
