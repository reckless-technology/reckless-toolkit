// The seam the device reservation's logic (CardReservation.h) is written against: the few things it asks of a session
// bus, with nothing of D-Bus in the declarations. The real implementation speaks libdbus (DBusReservationBus.cpp);
// the suites' is an in-memory bus that records what was asked.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace reckless::audio::reservation
{
/** What a request for a name came to. */
enum class NameResult
{
    kOwner,    ///< the name is ours now (or already was)
    kNotOwner, ///< somebody else has it and is not made to give it up by this request
    kFailed    ///< the bus did not answer, or answered with an error
};

/** What asking an owner to release a name came to. */
enum class ReleaseAnswer
{
    kYes, ///< the owner closed its device and answered true
    kNo   ///< it answered false, has no such method, did not answer in time, or the call failed: a "no" in every case
};

/** What the object this program serves for a card says about it (the freedesktop device reservation protocol's three
    properties). */
struct ServedObject
{
    std::string  application_name; ///< `ApplicationName`: who holds the card, as a person knows it
    std::string  device_name;      ///< `ApplicationDeviceName`: the card as the holder names it
    std::int32_t priority{0};      ///< `Priority`
};

/** A session bus, as far as the reservation needs one. Message thread; an implementation may serve the object it was
    given on a thread of its own. */
class ReservationBus
{
  public:
    virtual ~ReservationBus() = default;

    /** The bus connected to, if it is not already. Never starts a bus.
        @return  true when there is a connection, false where there is no library, no bus address or no answer */
    virtual bool Connect() = 0;

    /** The connection closed, the object served and the thread that served it stopped; names held are gone with it. */
    virtual void Disconnect() = 0;

    /** Whether a connection is open now (it is not once the bus has gone away).
        @return  true when connected */
    virtual bool IsConnected() const = 0;

    /** A name requested, never queued, never made replaceable: it is ours or it is not.
        @param name              the service name
        @param does_replace      true to take it from an owner that allows replacement
        @return                  what came of it */
    virtual NameResult RequestName(const std::string &name, bool does_replace) = 0;

    /** A name given back.
        @param name  the service name
        @return      true when it was ours and is released */
    virtual bool ReleaseName(const std::string &name) = 0;

    /** The owner of `name` asked to release the device, with this program's priority.
        @param name        the service name
        @param priority    the priority sent
        @param timeout_ms  how long to wait for the answer
        @return            what the owner said */
    virtual ReleaseAnswer AskToRelease(const std::string &name, std::int32_t priority, int timeout_ms) = 0;

    /** The `ApplicationName` property of the object `name` owns.
        @param name  the service name
        @return      the property, empty where the owner exports none or does not answer */
    virtual std::string ApplicationNameOf(const std::string &name) = 0;

    /** The process that owns `name`.
        @param name  the service name
        @return      its process id, 0 where there is no owner or the bus does not say */
    virtual std::int64_t OwnerProcess(const std::string &name) = 0;

    /** The object for `card_name` served from now, its three properties readable and `RequestRelease` answered false.
        @param card_name  the device's reservation name: "Audio2"
        @param object     what the properties read */
    virtual void Serve(const std::string &card_name, const ServedObject &object) = 0;

    /** The object for `card_name` no longer served.
        @param card_name  the device's reservation name */
    virtual void StopServing(const std::string &card_name) = 0;
};

/** The real bus: libdbus, loaded by name, on a private connection to the session bus's address
   (DBusReservationBus.cpp).
    @return  a bus, not yet connected; it connects to nothing where there is no libdbus or no session bus */
std::unique_ptr<ReservationBus> MakeSessionBus();

/** The `ApplicationName` of whoever holds a card's reservation, if the process holding it is `process`: for a busy
    device's listing, which opens a read-only connection of its own for the one question and never requests a name.
    @param card     the card's number
    @param process  the process that has the card's PCM open, from /proc/asound
    @return         the name, empty where there is no bus, no reservation, or its owner is another process */
std::string HolderApplicationName(int card, std::int64_t process);
} // namespace reckless::audio::reservation
