// libdbus, loaded by name the first time a reservation is wanted, with the declarations of the dozen and a half
// functions the device reservation calls written out here: nothing is linked and no D-Bus header is included, so a
// machine without libdbus (or a build without its development package) runs as any other, and a reservation there is
// simply no reservation (docs/audio/device-reservation.md, decisions 4 and 5). The types are D-Bus's own, restated: a
// message is an opaque pointer, and the two structures a caller allocates (an error and a message iterator) are given
// room enough for any libdbus 1.x, which keeps their size to itself behind a stable ABI.
#pragma once

#include <cstdint>

namespace reckless::audio::dbus
{
/** libdbus's `DBusError`: its first two members, and room for the rest (it is 32 bytes in every libdbus 1.x). */
struct Error
{
    const char   *name;         ///< the error's name, null when none is set
    const char   *message;      ///< its message
    unsigned char reserved[48]; ///< libdbus's own bits and padding
};

/** libdbus's `DBusMessageIter`, opaque: 14 pointers' worth in libdbus 1.x, given more. */
struct MessageIterator
{
    alignas(8) unsigned char bytes[128]; ///< libdbus's own members
};

struct Connection; ///< `DBusConnection`, opaque
struct Message;    ///< `DBusMessage`, opaque

/** libdbus's `DBusHandleMessageFunction`. */
using FilterFunction = int (*)(Connection *, Message *, void *);

/** libdbus's `DBusFreeFunction`. */
using FreeFunction = void (*)(void *);

inline constexpr int kTypeInvalid    = 0;   ///< the end of the arguments
inline constexpr int kTypeArray      = 'a'; ///< an array
inline constexpr int kTypeBoolean    = 'b'; ///< a boolean, a 32-bit word on the wire
inline constexpr int kTypeDictEntry  = 'e'; ///< a dictionary entry
inline constexpr int kTypeInt32      = 'i'; ///< a signed 32-bit integer
inline constexpr int kTypeString     = 's'; ///< a string
inline constexpr int kTypeUint32     = 'u'; ///< an unsigned 32-bit integer
inline constexpr int kTypeVariant    = 'v'; ///< a variant
inline constexpr int kTypeObjectPath = 'o'; ///< an object path

inline constexpr int kMessageMethodCall   = 1; ///< a method call
inline constexpr int kMessageMethodReturn = 2; ///< a method's return
inline constexpr int kMessageError        = 3; ///< an error reply

inline constexpr unsigned kNameAllowReplacement = 1; ///< `RequestName` flag: another may take the name from its owner
inline constexpr unsigned kNameReplaceExisting  = 2; ///< `RequestName` flag: take the name from an owner that allows it
inline constexpr unsigned kNameDoNotQueue       = 4; ///< `RequestName` flag: never wait in line for the name

inline constexpr int kRequestPrimaryOwner = 1; ///< `RequestName` reply: the name is ours
inline constexpr int kRequestAlreadyOwner = 4; ///< `RequestName` reply: it already was

inline constexpr int kHandlerHandled       = 0; ///< a filter's answer: the message is dealt with
inline constexpr int kHandlerNotYetHandled = 1; ///< a filter's answer: pass it on

/** The functions of libdbus the reservation calls, each null where the library or the symbol is missing. */
struct Functions
{
    int (*threads_init_default)()                                 = nullptr; ///< `dbus_threads_init_default`
    void (*error_init)(Error *)                                   = nullptr; ///< `dbus_error_init`
    void (*error_free)(Error *)                                   = nullptr; ///< `dbus_error_free`
    Connection *(*connection_open_private)(const char *, Error *) = nullptr; ///< `dbus_connection_open_private`
    void (*connection_set_exit_on_disconnect)(Connection *,
                                              unsigned)   = nullptr; ///< `dbus_connection_set_exit_on_disconnect`
    unsigned (*connection_get_is_connected)(Connection *) = nullptr; ///< `dbus_connection_get_is_connected`
    void (*connection_close)(Connection *)                = nullptr; ///< `dbus_connection_close`
    void (*connection_unref)(Connection *)                = nullptr; ///< `dbus_connection_unref`
    unsigned (*connection_add_filter)(Connection *, FilterFunction, void *,
                                      FreeFunction)       = nullptr; ///< `dbus_connection_add_filter`
    void (*connection_remove_filter)(Connection *, FilterFunction,
                                     void *)              = nullptr;         ///< `dbus_connection_remove_filter`
    unsigned (*connection_read_write_dispatch)(Connection *, int) = nullptr; ///< `dbus_connection_read_write_dispatch`
    unsigned (*connection_send)(Connection *, Message *, std::uint32_t *) = nullptr; ///< `dbus_connection_send`
    void (*connection_flush)(Connection *)                                = nullptr; ///< `dbus_connection_flush`
    Message *(*connection_send_with_reply_and_block)(Connection *, Message *, int, Error *) =
        nullptr; ///< `dbus_connection_send_with_reply_and_block`
    unsigned (*bus_register)(Connection *, Error *)                        = nullptr; ///< `dbus_bus_register`
    int (*bus_request_name)(Connection *, const char *, unsigned, Error *) = nullptr; ///< `dbus_bus_request_name`
    int (*bus_release_name)(Connection *, const char *, Error *)           = nullptr; ///< `dbus_bus_release_name`
    Message *(*message_new_method_call)(const char *, const char *, const char *,
                                        const char *) = nullptr; ///< `dbus_message_new_method_call`
    Message *(*message_new_method_return)(Message *)  = nullptr; ///< `dbus_message_new_method_return`
    Message *(*message_new_error)(Message *, const char *, const char *) = nullptr; ///< `dbus_message_new_error`
    void (*message_unref)(Message *)                                     = nullptr; ///< `dbus_message_unref`
    int (*message_get_type)(Message *)                                   = nullptr; ///< `dbus_message_get_type`
    const char *(*message_get_path)(Message *)                           = nullptr; ///< `dbus_message_get_path`
    const char *(*message_get_interface)(Message *)                      = nullptr; ///< `dbus_message_get_interface`
    const char *(*message_get_member)(Message *)                         = nullptr; ///< `dbus_message_get_member`
    unsigned (*message_iter_init)(Message *, MessageIterator *)          = nullptr; ///< `dbus_message_iter_init`
    void (*message_iter_init_append)(Message *, MessageIterator *)       = nullptr; ///< `dbus_message_iter_init_append`
    int (*message_iter_get_arg_type)(MessageIterator *)                = nullptr; ///< `dbus_message_iter_get_arg_type`
    void (*message_iter_get_basic)(MessageIterator *, void *)          = nullptr; ///< `dbus_message_iter_get_basic`
    void (*message_iter_recurse)(MessageIterator *, MessageIterator *) = nullptr; ///< `dbus_message_iter_recurse`
    unsigned (*message_iter_next)(MessageIterator *)                   = nullptr; ///< `dbus_message_iter_next`
    unsigned (*message_iter_append_basic)(MessageIterator *, int,
                                          const void *)                = nullptr; ///< `dbus_message_iter_append_basic`
    unsigned (*message_iter_open_container)(MessageIterator *, int, const char *,
                                            MessageIterator *)  = nullptr; ///< `dbus_message_iter_open_container`
    unsigned (*message_iter_close_container)(MessageIterator *,
                                             MessageIterator *) = nullptr; ///< `dbus_message_iter_close_container`
    bool is_available = false; ///< true when the library and every function above loaded
};

/** libdbus's functions, loaded on the first call (`libdbus-1.so.3`, then `libdbus-1.so`) and kept for the process's
    life.
    @return  the functions; `is_available` false and each pointer possibly null where the library is not there */
const Functions &Library();
} // namespace reckless::audio::dbus
