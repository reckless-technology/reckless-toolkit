// The freedesktop device reservation protocol's logic (org.freedesktop.ReserveDevice1), written on the seam in
// ReservationBus.h with no D-Bus and no ALSA in it: take a card from whoever holds it, hold it while a stream is open,
// give it back. docs/audio/device-reservation.md is the design, and says why each step is what it is.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ReservationBus.h"

namespace reckless::audio::reservation
{
/** The priority a stream holds a card at: the greatest there is, so that a holder asked is never made to give it up
    while the stream is open (decision 3). */
inline constexpr std::int32_t kPriority = INT32_MAX;

/** How long to wait for a holder's answer to `RequestRelease`, in milliseconds (decision 7). */
inline constexpr int kReleaseTimeoutMilliseconds = 2000;

/** The service name for a card: `org.freedesktop.ReserveDevice1.Audio<n>`.
    @param card  the card's number
    @return      the name */
std::string ServiceName(int card);

/** The object path for a card: `/org/freedesktop/ReserveDevice1/Audio<n>`.
    @param card  the card's number
    @return      the path */
std::string ObjectPath(int card);

/** The answer this program's object gives to anybody's `RequestRelease`: never yes, whatever the priority asked
    (decision 3).
    @param priority  the asker's priority
    @return          false */
constexpr bool AnswerRequestRelease(std::int32_t priority) noexcept
{
    static_cast<void>(priority);
    return false;
}

/** What taking one card came to. */
enum class Outcome
{
    kHeld,   ///< the card is ours: nobody held it, or the holder released it
    kNoBus,  ///< there is no bus to ask: open the card as if nothing were reserved
    kRefused ///< the holder would not release it, or somebody took it meanwhile
};

/** The result of taking a card or cards. */
struct Result
{
    Outcome     outcome{Outcome::kNoBus}; ///< what came of it
    std::string holder;                   ///< kRefused: the `ApplicationName` of who would not release it, or empty;
                                          ///< kHeld: of the holder that released it, empty where it was free
    bool        was_displaced{false};     ///< kHeld: true when another holder released the card for this one
    int         refused_card{-1};         ///< kRefused: the card that was not given up
};

/** The cards a stream holds on one bus. */
class CardReservation
{
  public:
    /** @param bus               the bus; it must outlive this
        @param application_name  what the objects served say `ApplicationName` is: "Reckless Studio" */
    CardReservation(ReservationBus &bus, std::string application_name);

    /** Every card in `cards` taken, or none: a card taken before one that is refused is given back (decision 8). A
        card already held is neither asked for nor displaced again, and counts as taken.
        @param cards  the card numbers, each once
        @return       held with the first displaced holder's name; refused with the refuser's; no bus with nothing held
     */
    Result Acquire(const std::vector<int> &cards);

    /** Every card held given back, the objects no longer served; nothing to do with none held. The bus stays connected
        (the caller closes it, after the devices). */
    void Release();

    /** Every card held that is not in `cards` given back, the others kept: a stream reopened on the same cards keeps
        them through the reopen, and gives back only those the new stream does not use.
        @param cards  the card numbers the stream uses */
    void ReleaseExcept(const std::vector<int> &cards);

    /** The cards held, in the order taken.
        @return  the card numbers */
    const std::vector<int> &Held() const
    {
        return held_;
    }

    /** Whether a card is held.
        @param card  the card's number
        @return      true when held */
    bool Holds(int card) const;

  private:
    /** One card taken (steps 2 to 5 of the design's "acquire").
        @param card  the card's number
        @return      the result for this card */
    Result AcquireOne(int card);

    ReservationBus  &bus_;              ///< the bus
    std::string      application_name_; ///< what the properties say
    std::vector<int> held_;             ///< the cards held, in the order taken
};
} // namespace reckless::audio::reservation
