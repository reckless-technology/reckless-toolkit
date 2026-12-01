// The reservation's session bus on libdbus (DBusLoader.h): one private connection by address, never autolaunched,
// exit-on-disconnect off, the object for each held card served on a thread of its own. See
// docs/audio/device-reservation.md, decisions 4 to 7.
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <sys/stat.h>

#include "CardReservation.h"
#include "DBusLoader.h"
#include "ReservationBus.h"

namespace reckless::audio::reservation
{
namespace
{
constexpr const char *kInterface  = "org.freedesktop.ReserveDevice1";   ///< the reservation protocol's interface
constexpr const char *kProperties = "org.freedesktop.DBus.Properties";  ///< the standard properties interface
constexpr const char *kPrefix     = "/org/freedesktop/ReserveDevice1/"; ///< the path every card's object starts with

/** How long a question that is not `RequestRelease` waits: a property, an owner's process. */
constexpr int kQuestionTimeoutMilliseconds = 500;

/** How long the service thread waits for traffic, with the connection locked, before it lets a caller in and looks at
    whether it is to stop. Not the 200 ms of JACK's reserve loop: measured on this design's first machine, a blocking
    call made from another thread while this one sat in a 200 ms wait took several multiples of it to be answered (up to
    5 s under load), so calls and the service now take the connection by turns and the wait is short. */
constexpr int kServiceWaitMilliseconds = 20;

/** Where the session bus is, if it is declared: `DBUS_SESSION_BUS_ADDRESS`, else the socket `$XDG_RUNTIME_DIR/bus`.
    Never a guess and never a launch (decision 5).
    @return  the address, empty where none is declared */
std::string SessionBusAddress()
{
    if (const char *declared = std::getenv("DBUS_SESSION_BUS_ADDRESS"); declared != nullptr && *declared != '\0')
    {
        // A list may end in `autolaunch:`, which libdbus answers by starting a bus daemon: never (decision 5).
        std::string lowered = declared;
        for (char &letter : lowered)
        {
            letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
        }
        return lowered.find("autolaunch:") != std::string::npos ? std::string() : std::string(declared);
    }
    if (const char *runtime = std::getenv("XDG_RUNTIME_DIR"); runtime != nullptr && *runtime != '\0')
    {
        const std::string path = std::string(runtime) + "/bus";
        struct stat       status{};
        if (stat(path.c_str(), &status) == 0 && S_ISSOCK(status.st_mode))
        {
            return "unix:path=" + path;
        }
    }
    return {};
}

/** The answer to `Introspect`, for a card's object.
    @return  the XML */
const char *IntrospectionXml()
{
    return "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\" "
           "\"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
           "<node>\n"
           " <interface name=\"org.freedesktop.ReserveDevice1\">\n"
           "  <method name=\"RequestRelease\">\n"
           "   <arg name=\"priority\" type=\"i\" direction=\"in\"/>\n"
           "   <arg name=\"result\" type=\"b\" direction=\"out\"/>\n"
           "  </method>\n"
           "  <property name=\"Priority\" type=\"i\" access=\"read\"/>\n"
           "  <property name=\"ApplicationName\" type=\"s\" access=\"read\"/>\n"
           "  <property name=\"ApplicationDeviceName\" type=\"s\" access=\"read\"/>\n"
           " </interface>\n"
           " <interface name=\"org.freedesktop.DBus.Properties\">\n"
           "  <method name=\"Get\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/>"
           "<arg type=\"v\" direction=\"out\"/></method>\n"
           "  <method name=\"GetAll\"><arg type=\"s\" direction=\"in\"/><arg type=\"a{sv}\" "
           "direction=\"out\"/></method>\n"
           " </interface>\n"
           " <interface name=\"org.freedesktop.DBus.Introspectable\">\n"
           "  <method name=\"Introspect\"><arg type=\"s\" direction=\"out\"/></method>\n"
           " </interface>\n"
           "</node>\n";
}

/** How long the connection to the bus may take, authentication included. */
constexpr int kConnectTimeoutMilliseconds = 1000;

/** A private connection opened with a time limit: libdbus authenticates inside the open and waits as long as the bus
    stays silent, which a bus that took the socket and never answers makes for ever. The open runs on a thread of its
    own; one that does not finish in time is left to, and closes what it opens when it does.
    @param address     the bus's address
    @param timeout_ms  how long to wait
    @return            the connection, or null for none in time */
dbus::Connection *OpenPrivateWithin(const std::string &address, int timeout_ms)
{
    struct Attempt
    {
        std::mutex              mutex;               ///< guards the members
        std::condition_variable done_signal;         ///< signalled when the open has returned
        bool                    is_done{false};      ///< the open returned
        bool                    is_abandoned{false}; ///< the caller stopped waiting
        dbus::Connection       *connection{nullptr}; ///< what it opened
    };

    const auto attempt = std::make_shared<Attempt>();
    std::thread([attempt, address] {
        const dbus::Functions &d = dbus::Library();
        dbus::Error            error;
        d.error_init(&error);
        dbus::Connection *connection = d.connection_open_private(address.c_str(), &error);
        if (connection == nullptr)
        {
            d.error_free(&error);
        }
        else
        {
            // Hello, which is also where libdbus authenticates and, with a bus that says nothing, waits for ever
            // whatever timeout the call is given; so it is part of what the time limit covers.
            d.connection_set_exit_on_disconnect(connection, 0); // libdbus would _exit the program when the bus goes
            dbus::Message *hello = d.message_new_method_call("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                             "org.freedesktop.DBus", "Hello");
            dbus::Message *reply =
                hello == nullptr
                    ? nullptr
                    : d.connection_send_with_reply_and_block(connection, hello, kQuestionTimeoutMilliseconds, &error);
            if (hello != nullptr)
            {
                d.message_unref(hello);
            }
            const bool is_welcome = reply != nullptr && d.message_get_type(reply) != dbus::kMessageError;
            if (reply != nullptr)
            {
                d.message_unref(reply);
            }
            else
            {
                d.error_free(&error);
            }
            if (!is_welcome)
            {
                d.connection_close(connection);
                d.connection_unref(connection);
                connection = nullptr;
            }
        }
        const std::lock_guard lock(attempt->mutex);
        attempt->is_done = true;
        if (attempt->is_abandoned && connection != nullptr)
        {
            d.connection_close(connection);
            d.connection_unref(connection);
            connection = nullptr;
        }
        attempt->connection = connection;
        attempt->done_signal.notify_all();
    }).detach();
    std::unique_lock lock(attempt->mutex);
    if (!attempt->done_signal.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return attempt->is_done; }))
    {
        attempt->is_abandoned = true;
        return nullptr;
    }
    return attempt->connection;
}

/** The real bus. */
class DBusReservationBus final : public ReservationBus
{
  public:
    DBusReservationBus() = default;

    /** The connection closed. */
    ~DBusReservationBus() override
    {
        Disconnect();
    }

    DBusReservationBus(const DBusReservationBus &)            = delete;
    DBusReservationBus &operator=(const DBusReservationBus &) = delete;

    bool Connect() override
    {
        const dbus::Functions &d = dbus::Library();
        if (connection_ != nullptr && d.connection_get_is_connected(connection_) != 0)
        {
            return true;
        }
        Disconnect(); // a connection the bus has dropped is closed before another is made
        if (!d.is_available)
        {
            return false;
        }
        const std::string address = SessionBusAddress();
        if (address.empty())
        {
            return false;
        }
        dbus::Connection *connection = OpenPrivateWithin(address, kConnectTimeoutMilliseconds);
        if (connection == nullptr)
        {
            return false;
        }
        connection_ = connection;
        return true;
    }

    void Disconnect() override
    {
        const dbus::Functions &d = dbus::Library();
        StopThread();
        if (connection_ == nullptr)
        {
            return;
        }
        if (has_filter_)
        {
            d.connection_remove_filter(connection_, &DBusReservationBus::Filter, this);
            has_filter_ = false;
        }
        d.connection_close(connection_);
        d.connection_unref(connection_);
        connection_ = nullptr;
        const std::lock_guard lock(served_mutex_);
        served_.clear();
    }

    bool IsConnected() const override
    {
        return connection_ != nullptr && dbus::Library().connection_get_is_connected(connection_) != 0;
    }

    NameResult RequestName(const std::string &name, bool does_replace) override
    {
        const dbus::Functions &d = dbus::Library();
        dbus::Message *reply = Call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                    "RequestName", kQuestionTimeoutMilliseconds, [&](dbus::MessageIterator &arguments) {
                                        const char         *text = name.c_str();
                                        const std::uint32_t flags =
                                            dbus::kNameDoNotQueue | (does_replace ? dbus::kNameReplaceExisting : 0u);
                                        d.message_iter_append_basic(&arguments, dbus::kTypeString, &text);
                                        d.message_iter_append_basic(&arguments, dbus::kTypeUint32, &flags);
                                    });
        if (reply == nullptr)
        {
            return NameResult::kFailed;
        }
        std::uint32_t         result = 0;
        dbus::MessageIterator iterator;
        if (d.message_iter_init(reply, &iterator) != 0 && d.message_iter_get_arg_type(&iterator) == dbus::kTypeUint32)
        {
            d.message_iter_get_basic(&iterator, &result);
        }
        d.message_unref(reply);
        if (result == 0)
        {
            return NameResult::kFailed;
        }
        return static_cast<int>(result) == dbus::kRequestPrimaryOwner ||
                       static_cast<int>(result) == dbus::kRequestAlreadyOwner
                   ? NameResult::kOwner
                   : NameResult::kNotOwner;
    }

    bool ReleaseName(const std::string &name) override
    {
        const dbus::Functions &d = dbus::Library();
        dbus::Message *reply = Call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                    "ReleaseName", kQuestionTimeoutMilliseconds, [&](dbus::MessageIterator &arguments) {
                                        const char *text = name.c_str();
                                        d.message_iter_append_basic(&arguments, dbus::kTypeString, &text);
                                    });
        if (reply == nullptr)
        {
            return false;
        }
        std::uint32_t         result = 0;
        dbus::MessageIterator iterator;
        if (d.message_iter_init(reply, &iterator) != 0 && d.message_iter_get_arg_type(&iterator) == dbus::kTypeUint32)
        {
            d.message_iter_get_basic(&iterator, &result);
        }
        d.message_unref(reply);
        return result == 1;
    }

    ReleaseAnswer AskToRelease(const std::string &name, std::int32_t priority, int timeout_ms) override
    {
        const dbus::Functions &d     = dbus::Library();
        dbus::Message         *reply = Call(name, ObjectPathFor(name), kInterface, "RequestRelease", timeout_ms,
                                            [&](dbus::MessageIterator &arguments) {
                                        d.message_iter_append_basic(&arguments, dbus::kTypeInt32, &priority);
                                            });
        if (reply == nullptr)
        {
            return ReleaseAnswer::kNo;
        }
        bool                  yes = false;
        dbus::MessageIterator iterator;
        if (d.message_iter_init(reply, &iterator) != 0 && d.message_iter_get_arg_type(&iterator) == dbus::kTypeBoolean)
        {
            std::uint32_t value = 0;
            d.message_iter_get_basic(&iterator, &value);
            yes = value != 0;
        }
        d.message_unref(reply);
        return yes ? ReleaseAnswer::kYes : ReleaseAnswer::kNo;
    }

    std::string ApplicationNameOf(const std::string &name) override
    {
        const dbus::Functions &d = dbus::Library();
        std::string            value;
        dbus::Message         *reply = Call(name, ObjectPathFor(name), kProperties, "Get", kQuestionTimeoutMilliseconds,
                                            [&](dbus::MessageIterator &arguments) {
                                        const char *interface = kInterface;
                                        const char *property  = "ApplicationName";
                                        d.message_iter_append_basic(&arguments, dbus::kTypeString, &interface);
                                        d.message_iter_append_basic(&arguments, dbus::kTypeString, &property);
                                            });
        if (reply == nullptr)
        {
            return value;
        }
        dbus::MessageIterator iterator;
        if (d.message_iter_init(reply, &iterator) != 0 && d.message_iter_get_arg_type(&iterator) == dbus::kTypeVariant)
        {
            dbus::MessageIterator inner;
            d.message_iter_recurse(&iterator, &inner);
            if (d.message_iter_get_arg_type(&inner) == dbus::kTypeString)
            {
                const char *text = nullptr;
                d.message_iter_get_basic(&inner, &text);
                if (text != nullptr)
                {
                    value = text;
                }
            }
        }
        d.message_unref(reply);
        return value;
    }

    std::int64_t OwnerProcess(const std::string &name) override
    {
        const dbus::Functions &d   = dbus::Library();
        std::int64_t           pid = 0;
        dbus::Message         *reply =
            Call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetConnectionUnixProcessID",
                 kQuestionTimeoutMilliseconds, [&](dbus::MessageIterator &arguments) {
                     const char *text = name.c_str();
                     d.message_iter_append_basic(&arguments, dbus::kTypeString, &text);
                 });
        if (reply == nullptr)
        {
            return pid;
        }
        dbus::MessageIterator iterator;
        if (d.message_iter_init(reply, &iterator) != 0 && d.message_iter_get_arg_type(&iterator) == dbus::kTypeUint32)
        {
            std::uint32_t value = 0;
            d.message_iter_get_basic(&iterator, &value);
            pid = value;
        }
        d.message_unref(reply);
        return pid;
    }

    void Serve(const std::string &card_name, const ServedObject &object) override
    {
        if (!IsConnected())
        {
            return;
        }
        const dbus::Functions &d = dbus::Library();
        {
            const std::lock_guard lock(served_mutex_);
            served_[card_name] = object;
        }
        if (!has_filter_)
        {
            const std::lock_guard lock(connection_mutex_);
            has_filter_ = d.connection_add_filter(connection_, &DBusReservationBus::Filter, this, nullptr) != 0;
        }
        if (!thread_.joinable())
        {
            is_stopping_.store(false, std::memory_order_relaxed);
            thread_ = std::thread([this] {
                const dbus::Functions &functions = dbus::Library();
                bool                   is_alive  = true;
                while (is_alive && !is_stopping_.load(std::memory_order_acquire))
                {
                    {
                        const std::lock_guard lock(connection_mutex_);
                        is_alive = functions.connection_read_write_dispatch(connection_, kServiceWaitMilliseconds) != 0;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1)); // a caller waiting gets the lock
                }
            });
        }
    }

    void StopServing(const std::string &card_name) override
    {
        const std::lock_guard lock(served_mutex_);
        served_.erase(card_name);
    }

  private:
    /** The service thread stopped, if it runs. */
    void StopThread()
    {
        if (thread_.joinable())
        {
            is_stopping_.store(true, std::memory_order_release);
            thread_.join();
        }
    }

    /** The object path of the device a service name is for.
        @param service  `org.freedesktop.ReserveDevice1.Audio<n>`
        @return         `/org/freedesktop/ReserveDevice1/Audio<n>` */
    static std::string ObjectPathFor(const std::string &service)
    {
        const std::string prefix = "org.freedesktop.ReserveDevice1.";
        return std::string(kPrefix) +
               (service.compare(0, prefix.size(), prefix) == 0 ? service.substr(prefix.size()) : service);
    }

    /** A method called and its reply waited for.
        @tparam Arguments  a callable taking the message's argument iterator
        @param destination the service
        @param path        the object
        @param interface   the interface
        @param method      the method
        @param timeout_ms  how long to wait
        @param arguments   appends the arguments
        @return            the reply, to be unreferenced, or null for an error, no answer or no bus */
    template <typename Arguments>
    dbus::Message *Call(const std::string &destination, const std::string &path, const char *interface,
                        const char *method, int timeout_ms, Arguments arguments)
    {
        if (!IsConnected())
        {
            return nullptr;
        }
        const dbus::Functions &d = dbus::Library();
        dbus::Message *request   = d.message_new_method_call(destination.c_str(), path.c_str(), interface, method);
        if (request == nullptr)
        {
            return nullptr;
        }
        dbus::MessageIterator iterator;
        d.message_iter_init_append(request, &iterator);
        arguments(iterator);
        dbus::Error error;
        d.error_init(&error);
        dbus::Message *reply = nullptr;
        {
            const std::lock_guard lock(connection_mutex_);
            reply = d.connection_send_with_reply_and_block(connection_, request, timeout_ms, &error);
        }
        d.message_unref(request);
        if (reply == nullptr)
        {
            d.error_free(&error);
            return nullptr;
        }
        if (d.message_get_type(reply) == dbus::kMessageError)
        {
            d.message_unref(reply);
            return nullptr;
        }
        return reply;
    }

    /** libdbus's message filter, called on the service thread: answers what is asked of the objects served.
        @param connection  the connection
        @param message     the message
        @param data        the bus
        @return            handled, or not yet handled for what is not about a served object */
    static int Filter(dbus::Connection *connection, dbus::Message *message, void *data)
    {
        return static_cast<DBusReservationBus *>(data)->Handle(connection, message);
    }

    /** One incoming message answered if it is a call to a served object.
        @param connection  the connection
        @param message     the message
        @return            handled or not yet handled */
    int Handle(dbus::Connection *connection, dbus::Message *message)
    {
        const dbus::Functions &d = dbus::Library();
        if (d.message_get_type(message) != dbus::kMessageMethodCall)
        {
            return dbus::kHandlerNotYetHandled;
        }
        const char *path = d.message_get_path(message);
        if (path == nullptr || std::string_view(path).substr(0, std::string_view(kPrefix).size()) != kPrefix)
        {
            return dbus::kHandlerNotYetHandled;
        }
        ServedObject object;
        {
            const std::lock_guard lock(served_mutex_);
            const auto            found = served_.find(path + std::string_view(kPrefix).size());
            if (found == served_.end())
            {
                return dbus::kHandlerNotYetHandled;
            }
            object = found->second;
        }
        const std::string interface =
            d.message_get_interface(message) != nullptr ? d.message_get_interface(message) : "";
        const std::string member = d.message_get_member(message) != nullptr ? d.message_get_member(message) : "";
        dbus::Message    *reply  = nullptr;
        if (interface == kInterface && member == "RequestRelease")
        {
            std::int32_t          priority = 0;
            dbus::MessageIterator arguments;
            if (d.message_iter_init(message, &arguments) != 0 &&
                d.message_iter_get_arg_type(&arguments) == dbus::kTypeInt32)
            {
                d.message_iter_get_basic(&arguments, &priority);
            }
            reply = d.message_new_method_return(message);
            dbus::MessageIterator out;
            d.message_iter_init_append(reply, &out);
            const std::uint32_t answer = AnswerRequestRelease(priority) ? 1u : 0u;
            d.message_iter_append_basic(&out, dbus::kTypeBoolean, &answer);
        }
        else if (interface == kProperties && member == "Get")
        {
            reply = AnswerGet(message, object);
        }
        else if (interface == kProperties && member == "GetAll")
        {
            reply = AnswerGetAll(message, object);
        }
        else if (member == "Introspect")
        {
            reply = d.message_new_method_return(message);
            dbus::MessageIterator out;
            d.message_iter_init_append(reply, &out);
            const char *xml = IntrospectionXml();
            d.message_iter_append_basic(&out, dbus::kTypeString, &xml);
        }
        else
        {
            reply = d.message_new_error(message, "org.freedesktop.DBus.Error.UnknownMethod", "no such method");
        }
        if (reply != nullptr)
        {
            d.connection_send(connection, reply, nullptr);
            d.connection_flush(connection);
            d.message_unref(reply);
        }
        return dbus::kHandlerHandled;
    }

    /** One property of `object` appended to `iterator` as a variant.
        @param iterator  where to append
        @param property  `Priority`, `ApplicationName` or `ApplicationDeviceName`
        @param object    what the properties read
        @return          true when `property` is one of them */
    static bool AppendProperty(dbus::MessageIterator &iterator, const std::string &property, const ServedObject &object)
    {
        const dbus::Functions &d = dbus::Library();
        dbus::MessageIterator  variant;
        if (property == "Priority")
        {
            d.message_iter_open_container(&iterator, dbus::kTypeVariant, "i", &variant);
            const std::int32_t value = object.priority;
            d.message_iter_append_basic(&variant, dbus::kTypeInt32, &value);
        }
        else if (property == "ApplicationName" || property == "ApplicationDeviceName")
        {
            d.message_iter_open_container(&iterator, dbus::kTypeVariant, "s", &variant);
            const char *value =
                property == "ApplicationName" ? object.application_name.c_str() : object.device_name.c_str();
            d.message_iter_append_basic(&variant, dbus::kTypeString, &value);
        }
        else
        {
            return false;
        }
        d.message_iter_close_container(&iterator, &variant);
        return true;
    }

    /** The answer to `Properties.Get`: the second string argument names the property.
        @param message  the call
        @param object   what the properties read
        @return         the reply, a method return or an error */
    static dbus::Message *AnswerGet(dbus::Message *message, const ServedObject &object)
    {
        const dbus::Functions &d = dbus::Library();
        std::string            property;
        dbus::MessageIterator  arguments;
        if (d.message_iter_init(message, &arguments) != 0 &&
            d.message_iter_get_arg_type(&arguments) == dbus::kTypeString && d.message_iter_next(&arguments) != 0 &&
            d.message_iter_get_arg_type(&arguments) == dbus::kTypeString)
        {
            const char *text = nullptr;
            d.message_iter_get_basic(&arguments, &text);
            property = text != nullptr ? text : "";
        }
        dbus::Message        *reply = d.message_new_method_return(message);
        dbus::MessageIterator out;
        d.message_iter_init_append(reply, &out);
        if (!AppendProperty(out, property, object))
        {
            d.message_unref(reply);
            return d.message_new_error(message, "org.freedesktop.DBus.Error.UnknownProperty", "no such property");
        }
        return reply;
    }

    /** The answer to `Properties.GetAll`: every property, as `a{sv}`.
        @param message  the call
        @param object   what the properties read
        @return         the reply */
    static dbus::Message *AnswerGetAll(dbus::Message *message, const ServedObject &object)
    {
        const dbus::Functions &d     = dbus::Library();
        dbus::Message         *reply = d.message_new_method_return(message);
        dbus::MessageIterator  out;
        dbus::MessageIterator  array;
        d.message_iter_init_append(reply, &out);
        d.message_iter_open_container(&out, dbus::kTypeArray, "{sv}", &array);
        for (const char *property : {"Priority", "ApplicationName", "ApplicationDeviceName"})
        {
            dbus::MessageIterator entry;
            d.message_iter_open_container(&array, dbus::kTypeDictEntry, nullptr, &entry);
            d.message_iter_append_basic(&entry, dbus::kTypeString, &property);
            AppendProperty(entry, property, object);
            d.message_iter_close_container(&array, &entry);
        }
        d.message_iter_close_container(&out, &array);
        return reply;
    }

    dbus::Connection                   *connection_{nullptr}; ///< the private connection, or null
    bool                                has_filter_{false};   ///< whether the filter is installed on it
    std::thread                         thread_;              ///< the service thread, while an object is served
    std::atomic<bool>                   is_stopping_{false};  ///< set to end the service thread's loop
    std::mutex                          connection_mutex_; ///< the connection, taken by turns by calls and the service
    std::mutex                          served_mutex_;     ///< guards `served_`
    std::map<std::string, ServedObject> served_;           ///< each served object, by `Audio<n>`
};
} // namespace

std::unique_ptr<ReservationBus> MakeSessionBus()
{
    return std::make_unique<DBusReservationBus>();
}

std::string HolderApplicationName(int card, std::int64_t process)
{
    DBusReservationBus bus;
    if (process <= 0 || !bus.Connect())
    {
        return {};
    }
    const std::string name = ServiceName(card);
    return bus.OwnerProcess(name) == process ? bus.ApplicationNameOf(name) : std::string();
}
} // namespace reckless::audio::reservation
