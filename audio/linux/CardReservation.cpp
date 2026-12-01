#include "CardReservation.h"

#include <algorithm>
#include <utility>

namespace reckless::audio::reservation
{
std::string ServiceName(int card)
{
    return "org.freedesktop.ReserveDevice1.Audio" + std::to_string(card);
}

std::string ObjectPath(int card)
{
    return "/org/freedesktop/ReserveDevice1/Audio" + std::to_string(card);
}

CardReservation::CardReservation(ReservationBus &bus, std::string application_name)
    : bus_(bus), application_name_(std::move(application_name))
{
}

Result CardReservation::Acquire(const std::vector<int> &cards)
{
    Result all;
    bool   did_hold_already = false;
    for (const int card : cards)
    {
        if (Holds(card))
        {
            did_hold_already = true; // kept from an earlier stream: not asked, not displaced again
            continue;
        }
        const Result one = AcquireOne(card);
        if (one.outcome == Outcome::kRefused)
        {
            Release();
            return one;
        }
        if (one.outcome == Outcome::kNoBus)
        {
            Release();
            return one;
        }
        if (all.outcome != Outcome::kHeld)
        {
            all = one;
        }
        else if (one.was_displaced && !all.was_displaced)
        {
            all.was_displaced = true;
            all.holder        = one.holder;
        }
    }
    if (all.outcome != Outcome::kHeld && did_hold_already && !cards.empty())
    {
        all.outcome = Outcome::kHeld; // every card asked for is held from before
    }
    return all;
}

Result CardReservation::AcquireOne(int card)
{
    Result result;
    if (!bus_.Connect())
    {
        return result; // no bus
    }
    const std::string name  = ServiceName(card);
    NameResult        taken = bus_.RequestName(name, false);
    if (taken == NameResult::kFailed)
    {
        return result; // a bus that will not answer is no bus
    }
    if (taken == NameResult::kNotOwner)
    {
        // Somebody holds it: who, for the sentence, kept even if the next step fails; then ask them to let go.
        result.holder = bus_.ApplicationNameOf(name);
        if (bus_.AskToRelease(name, kPriority, kReleaseTimeoutMilliseconds) != ReleaseAnswer::kYes ||
            bus_.RequestName(name, true) != NameResult::kOwner)
        {
            result.outcome      = Outcome::kRefused;
            result.refused_card = card;
            return result;
        }
        result.was_displaced = true;
    }
    result.outcome = Outcome::kHeld;
    bus_.Serve("Audio" + std::to_string(card), {application_name_, "hw:" + std::to_string(card), kPriority});
    held_.push_back(card);
    return result;
}

void CardReservation::Release()
{
    for (const int card : held_)
    {
        bus_.StopServing("Audio" + std::to_string(card));
        bus_.ReleaseName(ServiceName(card));
    }
    held_.clear();
}

void CardReservation::ReleaseExcept(const std::vector<int> &cards)
{
    std::vector<int> kept;
    for (const int card : held_)
    {
        if (std::find(cards.begin(), cards.end(), card) != cards.end())
        {
            kept.push_back(card);
            continue;
        }
        bus_.StopServing("Audio" + std::to_string(card));
        bus_.ReleaseName(ServiceName(card));
    }
    held_ = kept;
}

bool CardReservation::Holds(int card) const
{
    return std::find(held_.begin(), held_.end(), card) != held_.end();
}
} // namespace reckless::audio::reservation
