#pragma once
// A session bus of the suite's own, for the device reservation's cases (docs/audio/device-reservation.md, "Tests"): a
// `dbus-daemon` started on a socket in the process's scratch folder, and a second connection that plays the other
// program - the one that holds a card at its priority and yields it, refuses, or never reads its socket. Nothing of it
// touches the desktop's session bus: the suites point DBUS_SESSION_BUS_ADDRESS at the daemon's socket, or at a dead
// one while no daemon is wanted (NoSessionBus). Linux only; included by the suites that need it.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "DBusLoader.h"
#include "ReservationBus.h"
#include "ScratchPath.h"

namespace reckless::audio::test
{
/** The session bus address the whole process uses, set to a socket nothing listens on, so that no case can reach the
    desktop's bus by accident: a case that wants a bus starts a daemon and points the variable at it.
    @return  the address */
inline std::string DeadBusAddress()
{
    return "unix:path=" + (reckless::test::ProcessScratch() / "no-bus-here").string();
}

/** DBUS_SESSION_BUS_ADDRESS set for the scope of this object and put back after. */
class ScopedBusAddress
{
  public:
    /** @param address  the address; empty to unset the variable */
    explicit ScopedBusAddress(const std::string &address)
    {
        const char *before = std::getenv("DBUS_SESSION_BUS_ADDRESS");
        had_before_        = before != nullptr;
        if (had_before_)
        {
            before_ = before;
        }
        if (address.empty())
        {
            unsetenv("DBUS_SESSION_BUS_ADDRESS");
        }
        else
        {
            setenv("DBUS_SESSION_BUS_ADDRESS", address.c_str(), 1);
        }
    }

    /** The variable put back as it was. */
    ~ScopedBusAddress()
    {
        if (had_before_)
        {
            setenv("DBUS_SESSION_BUS_ADDRESS", before_.c_str(), 1);
        }
        else
        {
            unsetenv("DBUS_SESSION_BUS_ADDRESS");
        }
    }

    ScopedBusAddress(const ScopedBusAddress &)            = delete;
    ScopedBusAddress &operator=(const ScopedBusAddress &) = delete;

  private:
    bool        had_before_{false}; ///< whether the variable was set before
    std::string before_;            ///< its value then
};

/** A `dbus-daemon` on a socket of its own, killed when this goes. */
class PrivateBusDaemon
{
  public:
    /** Starts the daemon. `Address()` is empty, and `Why()` says why, where it would not start.
        @param base  the socket's name in the scratch folder, made unique per daemon */
    explicit PrivateBusDaemon(const std::string &base = "bus")
    {
        static std::atomic<int> made{0};
        const std::string       name = base + "-" + std::to_string(made.fetch_add(1)); // never a dead daemon's socket
        if (!dbus::Library().is_available)
        {
            why_ = "no libdbus-1 on this machine";
            return;
        }
        const std::filesystem::path socket = reckless::test::ProcessScratch() / name;
        const std::string           listen = "--address=unix:path=" + socket.string();
        log_path_                          = socket.string() + ".log";
        process_                           = fork();
        if (process_ == 0)
        {
            // Its complaints kept in a file, which a failure to start or to answer quotes: a hosted machine's reason
            // is otherwise nowhere to be read.
            if (FILE *log = std::fopen(log_path_.c_str(), "w"))
            {
                dup2(fileno(log), 2);
            }
            // Not the run's standard output: a daemon that outlived the run would hold ctest's pipe open and turn a
            // finished or failed run into a timeout. And it dies with the process that started it.
            if (FILE *none = std::fopen("/dev/null", "w"))
            {
                dup2(fileno(none), 1);
            }
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            execlp("dbus-daemon", "dbus-daemon", "--session", "--nofork", listen.c_str(), nullptr);
            _exit(127);
        }
        if (process_ < 0)
        {
            why_ = "fork failed";
            return;
        }
        for (int tries = 0; tries < 200; ++tries)
        {
            struct stat status{};
            if (stat(socket.c_str(), &status) == 0 && S_ISSOCK(status.st_mode))
            {
                address_ = "unix:path=" + socket.string();
                if (!IsAnswering())
                {
                    why_ = "dbus-daemon made its socket but would not answer a connection in 3 s" + LogText();
                    address_.clear();
                    Kill();
                }
                return;
            }
            int         state = 0;
            const pid_t done  = waitpid(process_, &state, WNOHANG);
            if (done == process_)
            {
                process_ = -1;
                why_     = "dbus-daemon is not installed or would not start" + LogText();
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        why_ = "dbus-daemon did not make its socket in 5 s" + LogText();
        Kill();
    }

    /** The daemon killed. */
    ~PrivateBusDaemon()
    {
        Kill();
    }

    PrivateBusDaemon(const PrivateBusDaemon &)            = delete;
    PrivateBusDaemon &operator=(const PrivateBusDaemon &) = delete;

    /** @return the address to connect to, empty where the daemon did not start */
    const std::string &Address() const
    {
        return address_;
    }

    /** @return why it did not start */
    const std::string &Why() const
    {
        return why_;
    }

    /** The daemon killed and reaped (case 18). */
    void Kill()
    {
        if (process_ > 0)
        {
            kill(process_, SIGKILL);
            int state = 0;
            waitpid(process_, &state, 0);
            process_ = -1;
        }
    }

  private:
    /** Whether the daemon accepts a connection and answers Hello, tried with the toolkit's own bounded connect for up
        to three seconds (a socket exists the moment it is bound, before the daemon serves it).
        @return  true when it answered */
    bool IsAnswering() const
    {
        const char       *before = std::getenv("DBUS_SESSION_BUS_ADDRESS");
        const std::string saved  = before != nullptr ? before : "";
        setenv("DBUS_SESSION_BUS_ADDRESS", address_.c_str(), 1);
        bool is_up = false;
        for (int tries = 0; tries < 30 && !is_up; ++tries)
        {
            is_up = reservation::MakeSessionBus()->Connect();
            if (!is_up)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
        if (before != nullptr)
        {
            setenv("DBUS_SESSION_BUS_ADDRESS", saved.c_str(), 1);
        }
        else
        {
            unsetenv("DBUS_SESSION_BUS_ADDRESS");
        }
        return is_up;
    }

    /** What the daemon wrote to its standard error, for a reason.
        @return  ": <its first lines>", or empty where it said nothing */
    std::string LogText() const
    {
        std::ifstream file(log_path_);
        std::string   text, line;
        for (int lines = 0; lines < 5 && std::getline(file, line); ++lines)
        {
            text += (text.empty() ? ": " : " / ") + line;
        }
        return text;
    }

    std::string log_path_;    ///< where the daemon's standard error went
    pid_t       process_{-1}; ///< the daemon, -1 for none
    std::string address_;     ///< its socket's address, empty where it did not start
    std::string why_;         ///< why it did not start
};

/** What the other program does when asked to release. */
enum class OtherAnswer
{
    kYieldsIfLower, ///< releases the name and answers true if the asker's priority is not lower than its own
    kRefuses,       ///< answers false
    kNeverReads     ///< never reads its socket: the call times out
};

/** A second connection on the bus playing the program that holds a card: it owns `Audio<card>`, serves its three
    properties and answers `RequestRelease` as `answer` says, on a thread of its own (none for `kNeverReads`). */
class OtherProgram
{
  public:
    /** @param address     the bus
        @param card        the card's number, one no machine has (999)
        @param application the `ApplicationName` it exports, empty for a holder that exports none
        @param priority    the priority it holds the card at
        @param answer      what it does when asked to release */
    OtherProgram(const std::string &address, int card, std::string application, std::int32_t priority,
                 OtherAnswer answer)
        : card_(card), application_(std::move(application)), priority_(priority), answer_(answer)
    {
        const dbus::Functions &d = dbus::Library();
        dbus::Error            error;
        d.error_init(&error);
        connection_ = d.connection_open_private(address.c_str(), &error);
        if (connection_ == nullptr)
        {
            d.error_free(&error);
            return;
        }
        d.connection_set_exit_on_disconnect(connection_, 0);
        if (d.bus_register(connection_, &error) == 0)
        {
            d.error_free(&error);
            return;
        }
        const unsigned flags = dbus::kNameDoNotQueue | (priority < INT32_MAX ? dbus::kNameAllowReplacement : 0u);
        const int      got   = d.bus_request_name(connection_, ServiceName().c_str(), flags, &error);
        if (got < 0)
        {
            d.error_free(&error);
            return;
        }
        is_owner_ = got == dbus::kRequestPrimaryOwner;
        if (answer_ != OtherAnswer::kNeverReads)
        {
            d.connection_add_filter(connection_, &OtherProgram::Filter, this, nullptr);
            thread_ = std::thread([this] {
                // By turns with the calls the cases make over this connection (Block): libdbus loses the wake-up of a
                // blocking call made while another thread sits in dispatch, which on a hosted two-core machine hung
                // the first case for ever.
                bool is_alive = true;
                while (is_alive && !is_stopping_.load())
                {
                    {
                        const std::lock_guard lock(connection_mutex_);
                        is_alive = dbus::Library().connection_read_write_dispatch(connection_, 20) != 0;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            });
        }
    }

    /** The connection closed. */
    ~OtherProgram()
    {
        is_stopping_.store(true);
        if (thread_.joinable())
        {
            thread_.join();
        }
        if (connection_ != nullptr)
        {
            dbus::Library().connection_close(connection_);
            dbus::Library().connection_unref(connection_);
        }
    }

    OtherProgram(const OtherProgram &)            = delete;
    OtherProgram &operator=(const OtherProgram &) = delete;

    /** @return true when it holds the name */
    bool IsOwner() const
    {
        return is_owner_;
    }

    /** @return the service name it holds */
    std::string ServiceName() const
    {
        return "org.freedesktop.ReserveDevice1.Audio" + std::to_string(card_);
    }

    /** Called, on the thread that serves it, each time it yields the card: after the name is released and before the
        answer. A case uses it to let go of what else it holds a moment after, as PipeWire does.
        @param on_yield  what to call */
    void SetOnYield(std::function<void()> on_yield)
    {
        on_yield_ = std::move(on_yield);
    }

    /** @return how many times it was asked to release */
    int Asked() const
    {
        return asked_.load();
    }

    /** @return the priority of the last ask */
    std::int32_t LastAskedPriority() const
    {
        return last_priority_.load();
    }

    /** The name of who owns a service, as the bus says, asked over this connection.
        @param service  the service name
        @return         the unique name of the owner, empty where none */
    std::string OwnerOf(const std::string &service)
    {
        const dbus::Functions &d       = dbus::Library();
        dbus::Message         *request = d.message_new_method_call("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                                   "org.freedesktop.DBus", "GetNameOwner");
        dbus::MessageIterator  arguments;
        d.message_iter_init_append(request, &arguments);
        const char *text = service.c_str();
        d.message_iter_append_basic(&arguments, dbus::kTypeString, &text);
        dbus::Error error;
        d.error_init(&error);
        dbus::Message *reply = Block(request, error);
        d.message_unref(request);
        std::string owner;
        if (reply == nullptr)
        {
            d.error_free(&error);
            return owner;
        }
        dbus::MessageIterator iterator;
        if (d.message_iter_init(reply, &iterator) != 0 && d.message_iter_get_arg_type(&iterator) == dbus::kTypeString)
        {
            const char *value = nullptr;
            d.message_iter_get_basic(&iterator, &value);
            owner = value != nullptr ? value : "";
        }
        d.message_unref(reply);
        return owner;
    }

    /** One property of the object a service serves, read over this connection.
        @param service   the service name
        @param card      the card's number, for the path
        @param property  `ApplicationName`, `Priority` or `ApplicationDeviceName`
        @return          the value as text, empty where it could not be read */
    std::string ReadProperty(const std::string &service, int card, const std::string &property)
    {
        const dbus::Functions &d       = dbus::Library();
        dbus::Message         *request = d.message_new_method_call(
            service.c_str(), ("/org/freedesktop/ReserveDevice1/Audio" + std::to_string(card)).c_str(),
            "org.freedesktop.DBus.Properties", "Get");
        dbus::MessageIterator arguments;
        d.message_iter_init_append(request, &arguments);
        const char *interface = "org.freedesktop.ReserveDevice1";
        const char *name      = property.c_str();
        d.message_iter_append_basic(&arguments, dbus::kTypeString, &interface);
        d.message_iter_append_basic(&arguments, dbus::kTypeString, &name);
        dbus::Error error;
        d.error_init(&error);
        dbus::Message *reply = Block(request, error);
        d.message_unref(request);
        std::string value;
        if (reply == nullptr)
        {
            d.error_free(&error);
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
                value = text != nullptr ? text : "";
            }
            else if (d.message_iter_get_arg_type(&inner) == dbus::kTypeInt32)
            {
                std::int32_t number = 0;
                d.message_iter_get_basic(&inner, &number);
                value = std::to_string(number);
            }
        }
        d.message_unref(reply);
        return value;
    }

    /** `RequestRelease` called on whoever serves `service`, over this connection.
        @param service   the service name
        @param card      the card's number, for the path
        @param priority  the priority to ask with
        @return          "true" or "false" as answered, "error" for an error or no answer */
    std::string CallRequestRelease(const std::string &service, int card, std::int32_t priority)
    {
        const dbus::Functions &d       = dbus::Library();
        dbus::Message         *request = d.message_new_method_call(
            service.c_str(), ("/org/freedesktop/ReserveDevice1/Audio" + std::to_string(card)).c_str(),
            "org.freedesktop.ReserveDevice1", "RequestRelease");
        dbus::MessageIterator arguments;
        d.message_iter_init_append(request, &arguments);
        d.message_iter_append_basic(&arguments, dbus::kTypeInt32, &priority);
        dbus::Error error;
        d.error_init(&error);
        dbus::Message *reply = Block(request, error);
        d.message_unref(request);
        if (reply == nullptr)
        {
            d.error_free(&error);
            return "error";
        }
        std::string           answer = "error";
        dbus::MessageIterator iterator;
        if (d.message_iter_init(reply, &iterator) != 0 && d.message_iter_get_arg_type(&iterator) == dbus::kTypeBoolean)
        {
            std::uint32_t value = 0;
            d.message_iter_get_basic(&iterator, &value);
            answer = value != 0 ? "true" : "false";
        }
        d.message_unref(reply);
        return answer;
    }

  private:
    /** A call sent and its reply waited for, with the connection to itself, for at most two seconds.
        @param request  the call
        @param error    set where it fails
        @return         the reply, or null */
    dbus::Message *Block(dbus::Message *request, dbus::Error &error)
    {
        const std::lock_guard lock(connection_mutex_);
        return dbus::Library().connection_send_with_reply_and_block(connection_, request, 2000, &error);
    }

    /** libdbus's filter.
        @param connection  the connection
        @param message     the message
        @param data        this
        @return            handled, or not */
    static int Filter(dbus::Connection *connection, dbus::Message *message, void *data)
    {
        return static_cast<OtherProgram *>(data)->Handle(connection, message);
    }

    /** One message: `RequestRelease` and the properties.
        @param connection  the connection
        @param message     the message
        @return            handled, or not */
    int Handle(dbus::Connection *connection, dbus::Message *message)
    {
        const dbus::Functions &d = dbus::Library();
        if (d.message_get_type(message) != dbus::kMessageMethodCall || d.message_get_member(message) == nullptr)
        {
            return dbus::kHandlerNotYetHandled;
        }
        const std::string member = d.message_get_member(message);
        dbus::Message    *reply  = nullptr;
        if (member == "RequestRelease")
        {
            std::int32_t          asker = 0;
            dbus::MessageIterator arguments;
            if (d.message_iter_init(message, &arguments) != 0)
            {
                d.message_iter_get_basic(&arguments, &asker);
            }
            asked_.fetch_add(1);
            last_priority_.store(asker);
            bool yes = answer_ == OtherAnswer::kYieldsIfLower && asker >= priority_;
            if (yes)
            {
                dbus::Error error;
                d.error_init(&error);
                d.bus_release_name(connection, ServiceName().c_str(), &error); // the card first, then the answer
                d.error_free(&error);
                if (on_yield_)
                {
                    on_yield_();
                }
            }
            reply = d.message_new_method_return(message);
            dbus::MessageIterator out;
            d.message_iter_init_append(reply, &out);
            const std::uint32_t value = yes ? 1u : 0u;
            d.message_iter_append_basic(&out, dbus::kTypeBoolean, &value);
        }
        else if (member == "Get" && !application_.empty())
        {
            reply = d.message_new_method_return(message);
            dbus::MessageIterator out, variant;
            d.message_iter_init_append(reply, &out);
            d.message_iter_open_container(&out, dbus::kTypeVariant, "s", &variant);
            const char *text = application_.c_str();
            d.message_iter_append_basic(&variant, dbus::kTypeString, &text);
            d.message_iter_close_container(&out, &variant);
        }
        else
        {
            reply = d.message_new_error(message, "org.freedesktop.DBus.Error.UnknownMethod", "no such method");
        }
        d.connection_send(connection, reply, nullptr);
        d.connection_flush(connection);
        d.message_unref(reply);
        return dbus::kHandlerHandled;
    }

    int                       card_;                ///< the card it holds
    std::string               application_;         ///< the `ApplicationName` it exports
    std::int32_t              priority_;            ///< the priority it holds the card at
    OtherAnswer               answer_;              ///< what it does when asked to release
    std::mutex                connection_mutex_;    ///< the connection, taken by turns by the thread and the calls
    std::function<void()>     on_yield_;            ///< called when it yields the card
    dbus::Connection         *connection_{nullptr}; ///< its connection
    bool                      is_owner_{false};     ///< whether it got the name
    std::thread               thread_;              ///< the thread that serves its object
    std::atomic<bool>         is_stopping_{false};  ///< set to end that thread
    std::atomic<int>          asked_{0};            ///< the `RequestRelease` calls it has answered
    std::atomic<std::int32_t> last_priority_{0};    ///< the priority of the last
};
} // namespace reckless::audio::test
