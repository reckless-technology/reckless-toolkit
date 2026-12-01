// Who has an ALSA PCM open, read from /proc/asound without opening anything, and the sentences a busy PCM is
// described in (docs/audio/device-reservation.md, "What the person sees"). Header only; the root of /proc is a
// parameter so a suite can point it at a folder of its own.
#pragma once

#include <cstdint>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>

namespace reckless::audio::busy
{
/** A process that has a PCM open. */
struct Holder
{
    std::int64_t process{0}; ///< its process id
    std::string  name;       ///< its name from /proc/PID/comm, empty where unreadable
};

/** The first line of a file, without its newline.
    @param path  the file
    @return      the line, empty where the file is unreadable */
inline std::string FirstLine(const std::string &path)
{
    std::ifstream file(path);
    std::string   line;
    std::getline(file, line);
    return line;
}

/** The value of `key : value` in a /proc/asound status file.
    @param path  the file
    @param key   the name before the colon, trimmed
    @return      the value, trimmed, or nullopt where the file or the key is not there */
inline std::optional<std::string> Field(const std::string &path, const std::string &key)
{
    std::ifstream file(path);
    std::string   line;
    while (std::getline(file, line))
    {
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos)
        {
            continue;
        }
        const auto trim = [](std::string text) {
            const std::size_t first = text.find_first_not_of(" \t");
            const std::size_t last  = text.find_last_not_of(" \t\r");
            return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
        };
        if (trim(line.substr(0, colon)) == key)
        {
            return trim(line.substr(colon + 1));
        }
    }
    return std::nullopt;
}

/** The folder of a PCM's one direction under /proc/asound.
    @param proc_root   "/proc" (or a test's)
    @param card        the card
    @param device      the PCM device on the card
    @param is_capture  capture rather than playback
    @return            `<root>/asound/card<n>/pcm<d>p` or `c` */
inline std::string PcmFolder(const std::string &proc_root, int card, int device, bool is_capture)
{
    return proc_root + "/asound/card" + std::to_string(card) + "/pcm" + std::to_string(device) +
           (is_capture ? "c" : "p");
}

/** The process that has a PCM direction open: the first substream whose status names an `owner_pid`.
    @param proc_root   "/proc" (or a test's)
    @param card        the card
    @param device      the PCM device
    @param is_capture  the direction
    @return            the process and its name, or nullopt where none is named (closed, or /proc unreadable) */
inline std::optional<Holder> ProcessHolding(const std::string &proc_root, int card, int device, bool is_capture)
{
    for (int substream = 0; substream < 32; ++substream)
    {
        const std::string status =
            PcmFolder(proc_root, card, device, is_capture) + "/sub" + std::to_string(substream) + "/status";
        if (!std::ifstream(status).good())
        {
            break;
        }
        if (const std::optional<std::string> owner = Field(status, "owner_pid"))
        {
            Holder holder;
            try
            {
                holder.process = std::stoll(*owner);
            }
            catch (...)
            {
                continue;
            }
            holder.name = FirstLine(proc_root + "/" + std::to_string(holder.process) + "/comm");
            return holder;
        }
    }
    return std::nullopt;
}

/** The channels of the running substream, from its `hw_params`: for a busy device whose channel map is not declared.
    @param proc_root   "/proc" (or a test's)
    @param card        the card
    @param device      the PCM device
    @param is_capture  the direction
    @return            the channels, 0 where it is not running or unreadable */
inline int RunningChannels(const std::string &proc_root, int card, int device, bool is_capture)
{
    for (int substream = 0; substream < 32; ++substream)
    {
        const std::string params =
            PcmFolder(proc_root, card, device, is_capture) + "/sub" + std::to_string(substream) + "/hw_params";
        if (!std::ifstream(params).good())
        {
            break;
        }
        if (const std::optional<std::string> channels = Field(params, "channels"))
        {
            try
            {
                return std::stoi(*channels);
            }
            catch (...)
            {
            }
        }
    }
    return 0;
}

/** The words for a PCM that would not open because it is in use.
    @param holder       who has it open, or nullopt where /proc does not say
    @param released_by  the `ApplicationName` of a holder that released the card for this stream, or empty
    @return             the reason, to follow "would not open for output on ALSA: " */
inline std::string Sentence(const std::optional<Holder> &holder, const std::string &released_by)
{
    std::string who;
    if (holder)
    {
        who = (holder->name.empty() ? std::string("another program") : holder->name) + " (process " +
              std::to_string(holder->process) + ")";
    }
    if (!released_by.empty())
    {
        return released_by + " released it, but " + (holder ? who : std::string("another program")) +
               " still has it open";
    }
    if (holder)
    {
        return who + " has it open";
    }
    return "the device is in use - another program, or a sound server such as PipeWire, has it open";
}
} // namespace reckless::audio::busy
