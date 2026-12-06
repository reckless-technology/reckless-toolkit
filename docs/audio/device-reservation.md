# Device reservation on Linux: asking a sound server for the card

Piece 1 (the reservation) and piece 2 (a busy device listed) of this design are built, on the branch
`466-device-reservation`; what building them found is marked **Built:** where it changed or settled the design. On a Linux desktop a sound server - PipeWire today, PulseAudio before it - holds every sound
card. A program that opens `hw:<card>` directly finds the card busy whenever the desktop is playing through it, and
finds it free only by luck when the desktop is silent. The freedesktop device reservation protocol
(`org.freedesktop.ReserveDevice1`) is how a program asks the sound server to hand one card over and how the server
learns when to take it back; JACK and Ardour both use it. This document says how the toolkit's ALSA back end
(`audio/linux/AlsaDevice.cpp`) is to use it, what the person sees, and what is built in which order.

It was asked for by Reckless Studio (its issue 466): its ALSA open of a USB interface failed with "the device is in
use - another program, or a sound server such as PipeWire, has it open" because the interface was the desktop's default
sink and a desktop program had a stream on it; and, the same day, a device held by a second program was missing from
the device list altogether instead of being listed as busy.

**Read with it:** [native-backends.md](native-backends.md) (the back ends and their seam) and
[device-tests.md](device-tests.md) (the device suites and what a runner needs).

## Contents

1. [The protocol](#the-protocol)
2. [What the others do](#what-the-others-do)
3. [What this machine showed](#what-this-machine-showed)
4. [Decisions](#decisions)
5. [The interface](#the-interface)
6. [The acquire and the release, step by step](#the-acquire-and-the-release-step-by-step)
7. [What the person sees](#what-the-person-sees)
8. [Opening through PipeWire instead](#opening-through-pipewire-instead)
9. [Tests](#tests)
10. [The pieces](#the-pieces)
11. [Decided by the owner](#decided-by-the-owner)
12. [Sources](#sources)

## The protocol

From the specification (Lennart Poettering, 2009, "A simple device reservation scheme with D-Bus"; source 1):

- **Where.** The session bus. Bus activation is not used: a name is owned by whoever holds the card and by nobody else.
- **The names.** Service `org.freedesktop.ReserveDevice1.<device>`, object `/org/freedesktop/ReserveDevice1/<device>`,
  interface `org.freedesktop.ReserveDevice1`. For a kernel sound card `<device>` is `Audio<n>`, `n` the numeric ALSA
  card index: `Audio0`, `Audio2`. **A whole card is reserved, never one direction or one PCM of it.**
- **Taking a free card.** `RequestName` with `DO_NOT_QUEUE` and `ALLOW_REPLACEMENT`, without `REPLACE_EXISTING`.
  Owning the name is the right to open the card.
- **Taking a held card.** Call the owner's `RequestRelease(int32 priority) -> bool`. An owner whose priority is lower
  closes the card **and then** answers true; the asker then requests the name again with `REPLACE_EXISTING` added. An
  owner that answers false is not to be asked further. `UnknownMethod`, `NoReply` and `TimedOut` are a "no", not an
  error.
- **Priorities.** The whole int32 range, higher wins. 0 is a normal application, negative is "unimportant", positive is
  a system service. `INT32_MAX` always wins: such an owner requests the name without `ALLOW_REPLACEMENT` and need not
  implement `RequestRelease` at all. The specification calls this the trivial implementation.
- **Properties (optional).** `Priority` (int32), `ApplicationName` (string) and `ApplicationDeviceName` (string, the
  card as the owner names it). They exist for the sentence "Application X is blocking device Y".
- **Losing it.** An owner watches for `NameLost` and gives the card up if the name is taken from it by force.
- **A crash.** The bus releases a dead connection's names itself, so a crashed owner's card is free again at once.

## What the others do

| Program | Priority | On a request to release | How it is built |
|---|---|---|---|
| WirePlumber (PipeWire's session manager) | -20, configurable (`alsa.reserve.priority`) | Refuses a lower priority; otherwise destroys its device object, then releases the name (answering true) | GDBus, in its `reserve-device` module; the ALSA monitor script drives it (sources 4, 5) |
| PulseAudio | 0 | Suspends the card and yields to a higher priority | libdbus, the reference `reserve.c` (source 6) |
| JACK2 | `INT32_MAX` | Never yields: no callback is given, so the name is not replaceable | libdbus, a copy of `reserve.c`; application name "Jack audio server"; `RequestRelease` waits 5 s for its answer and treats a timeout as denied (sources 2, 3) |
| Ardour (its ALSA back end) | `INT32_MAX` by default | Never yields at that priority | libdbus in a **helper process**, `ardour-request-device`, started before the open and killed after the close; Ardour waits up to 5 s for the helper to print that it has the card (sources 7, 8) |

**What PipeWire's ALSA monitor does**, read from WirePlumber's `alsa.lua` (0.4.17 as installed, and the same logic on
its main branch):

- For every card it creates a reservation `Audio<card>`, application name "WirePlumber", priority -20, and acquires it
  before creating the card's device. It "keeps the device acquired at all times".
- On `RequestRelease` from a priority that is not lower than its own it destroys its device object (the card's sinks
  and sources leave the graph, and streams on them move to another sink) and releases the name.
- While somebody else owns the name its reservation is in the state `busy` and the device stays destroyed.
- **When the name becomes free its state turns `available`, it acquires again and recreates the device.** That is the
  take-back: nothing has to tell PipeWire, releasing the name is enough, and a crash releases it too.

Two consequences worth stating. A program that opens the card **without** the reservation while PipeWire's device is
idle (PipeWire closes an idle PCM after a few seconds) succeeds, and PipeWire then fails to open its own sink the next
time the desktop plays: the reservation is what makes the handover clean, not only what makes it possible. And the
reservation is advisory: nothing in the kernel enforces it, so an open can still find the card busy.

## What this machine showed

Read on a Linux Mint 22 desktop, PipeWire 1.0.5, WirePlumber 0.4.17, on 2026-11-30, with a USB interface as the default
sink and a stream playing:

- `busctl --user list` shows `org.freedesktop.ReserveDevice1.Audio0` to `Audio4`, every one owned by `wireplumber`,
  each with `ApplicationName` "WirePlumber", `Priority` -20 and `ApplicationDeviceName` such as
  `alsa_card.usb-<vendor>_<model>-00`.
- `/proc/asound/card2/pcm0p/sub0/status` reads `state: RUNNING` and `owner_pid : <the pipewire daemon's>`, and
  `hw_params` beside it reads `channels: 12`, `rate: 48000`. **The process that has the PCM open is `pipewire`, not
  `wireplumber`**, which owns the name: two processes.
- `/proc/asound/card2/pcm0p/info` reads `subdevices_count: 1`, `subdevices_avail: 0`: a PCM is busy when none of its
  substreams is available, which ALSA's control interface reports without opening anything
  (`snd_pcm_info_get_subdevices_avail`).
- `libdbus-1.so.3` is installed (267 installed packages depend on it); `libsystemd.so.0` is installed with no
  development files; the Studio binary links none of libdbus, libsystemd or GIO today.

**Measured by piece 1** (2026-11-30, the same machine, a development machine: Linux Mint 22, PipeWire 1.0.5, WirePlumber
0.4.17; a USB interface that was the default sink, held by `pipewire` alone, one idle desktop stream on it and silence on
its monitor; the card taken with `CardReservation` on the real session bus, the PCM then opened every 2 ms and held 4 s):

- **The PCM closes at once.** WirePlumber's `RequestRelease` answered true 6.0 ms after it was asked; the first
  `snd_pcm_open` that succeeded came **4.1 ms after the answer**, on its second try (the first, immediately, was
  `EBUSY`). Decision 9's second is a ceiling a hundred and more times what was seen, one machine and one run.
- **The sink goes within 30 ms of the name being released and comes back as a new node.** Released at the 4 s mark, the
  card, its sink and its sources reappeared in 30 ms (`pactl subscribe`: `new` on card, sink and sources, the
  `new` on the sink at +30 ms). **But the desktop does not come back by itself.** When the card was taken, the
  default sink moved to the next sink (the onboard analog output), its two streams moved with it, and nothing moved
  any of it back. The returned sink is named `...multichannel-output.2`, not `...multichannel-output`:
  WirePlumber 0.4 de-duplicates a node name it has used before. `default.configured.audio.sink` still names the original
  sink exactly, so it matches nothing. The desktop's sound stays on the onboard output until a person (or `pactl
  set-default-sink`) puts it back, and a later cycle may name it `.3`. The run's own side effect was undone
  by hand, with `pw-metadata -n default 0 default.audio.sink ...` (the live default only; the configured one was
  not touched), after which both streams moved back at once. The desktop's sound therefore **does not return by itself**,
  which is why the back end puts it back ("What the desktop does after the release"). A second cycle did count the suffix
  up (WirePlumber's own state on this machine holds `.2` and `.3`). Not measured: PipeWire 1.2 or WirePlumber 0.5
  (which keep the name differently).

## Decisions

**1. The reservation lives in the ALSA back end, around the open and the close of a card's own PCM.** `AlsaSystem::Open`
acquires `Audio<card>` for each card the stream opens, before the first `snd_pcm_open`; `AlsaSystem::Close` releases
after the last `snd_pcm_close`.
*Why:* the specification's order is name first, then device, and device closed before the name is given up. Every
Reckless program that opens a card directly wants it, and no other back end does: JACK's server reserves for itself,
and Windows and macOS have no such arrangement. A plugin PCM (`default`, `pulse`) is no card and reserves nothing.

**2. A product asks for it; it is off unless asked.** A new member of `StreamRequest`, appended:
`reservation_application_name`, empty by default. Empty means the open is exactly what it is today.
*Why:* a shared class never changes behavior once a product has shipped with it, and five products have shipped on
this open. It is also where the holder's name comes from - the toolkit knows no product, so the product says what
`ApplicationName` reads ("Reckless Studio").

**3. The priority is `INT32_MAX`: a held card is never given up while the stream is open.** The name is requested
without `ALLOW_REPLACEMENT`, and `RequestRelease` answers false to everybody.
*Why:* it is what JACK2 and Ardour do, and for the same reason: a recording in progress must not have its device
pulled by another program starting up. It is also the specification's trivial implementation, so there is no
cross-thread teardown of a running stream to build and test. A product that one day wants to yield gets a second
member of the request then; nothing shipped changes. Decided by the owner on 2026-11-30
([Decided by the owner](#decided-by-the-owner), 1).

**4. D-Bus is spoken through libdbus, loaded by name at run time, with the declarations written out in the loader.**
A new `audio/linux/DBusLoader.cpp` opens `libdbus-1.so.3` with `dlopen` the first time a reservation is wanted and
looks up the two dozen functions used; nothing is linked and no development package is needed to build.
*Why:* it is the toolkit's own way twice over - libjack (`JackLoader.cpp`) and libcurl (`net/linux/TransportLinux.cpp`,
which declares curl's types itself and includes none of its headers). Weighed against the others:

| Choice | For | Against |
|---|---|---|
| **libdbus, loaded at run time** | On every desktop that has a session bus at all; a stable C ABI since 1.0; what JACK2, PulseAudio and Ardour use for this very protocol; AFL-2.1 or GPL-2.0-or-later, and never linked or shipped | A low-level API; needs a thread to dispatch (decision 6) |
| sd-bus (`libsystemd.so.0`) | A better API | Absent on a distribution without systemd; no gain for six calls |
| GDBus (GIO) | What WirePlumber uses | Brings GLib's object system and a main loop into a program that has neither |
| A wire client of the toolkit's own | No library at all | The authentication handshake and the marshaling become ours to keep correct for ever: machinery, for no behavior a person can see |
| A helper process, Ardour's way | Isolates the bus from the program | A second binary to build, sign, package and find at run time, and a pipe protocol between the two |

**5. No library, no bus, or a bus that will not answer: the card is opened without a reservation, as it is today.**
The loader finding no libdbus, no session bus address, a connection refused: each is "no reservation", never a failed
open. The session bus is found only where it is declared - `DBUS_SESSION_BUS_ADDRESS`, else the socket
`$XDG_RUNTIME_DIR/bus` - and connected to by address (`dbus_connection_open_private`, then `dbus_bus_register`).
*Why:* an ssh session, a container and a CI runner have no session bus and must keep working. libdbus's own
`dbus_bus_get` may **start** a bus daemon when it finds none (autolaunch under X11); opening by address cannot.

**6. One private connection, exit-on-disconnect off, served by one small thread while a card is held.** The connection
is the back end's own (`dbus_connection_open_private`), `dbus_connection_set_exit_on_disconnect(connection, false)` is
called before anything else, and a thread of ordinary priority runs `dbus_connection_read_write_dispatch` for as long
as a name is held. **Built: the wait is 20 ms, not 200, and the thread and the calls take the connection by turns
(a mutex).** With a 200 ms wait and no lock, a blocking call made from the message thread while the service thread sat
in its wait (`ReleaseName` at close, a second card's `RequestName`) came back after one, three, even twenty-five
200 ms periods - measured 0.2 s to 5.4 s for a `ReleaseName` that takes 2 ms alone, on a loaded machine - because libdbus
lets the thread that is dispatching own the reading. With the lock and a 20 ms wait the same call took 2 to 21 ms in 15
runs of 15. It answers `RequestRelease` (false), `Properties.Get` and `GetAll`, and
`Introspect`.
*Why:* a private connection, because a hosted plugin or a file dialog in the same process may be using libdbus's
shared one. Exit-on-disconnect, because libdbus's default is to call `_exit` when the bus goes away, which would take
a session's unsaved work with it. A thread, because an owner that never reads its socket leaves every caller of its
properties waiting for a timeout - and the properties are how the next program names us to its user. JACK2 does the
same from its server loop (`audio_reserve_loop`, the same 200 ms). The audio thread never touches the bus.

**7. Asking takes at most 2.5 seconds (Built: the design said 2), and a refusal is final for that open.** The 2 s is the
`RequestRelease` call's; the holder's `ApplicationName` is read first, for the sentence and for `reserved_from` (a holder
that yields has no object left to read afterwards), with its own 500 ms, which a holder that never reads its socket
spends too. Every other bus call is bounded the same way - Hello, `RequestName` and `ReleaseName` go through the same
call with 500 ms, not libdbus's `dbus_bus_*` helpers' 25 s - and an `autolaunch:` address is refused outright (decision 5).

**7 (as designed).** `RequestRelease` is sent with a 2000 ms
timeout from the thread that called `Open`. False, `UnknownMethod`, `NoReply` and `TimedOut` all mean refused, and the
open fails with the sentence of [What the person sees](#what-the-person-sees) without touching the device.
*Why:* the specification says the method "is supposed to return quickly" and that the three errors are a no. JACK2
waits 5 s; WirePlumber answers at once, and 2 s is as long as a settings card should hang on a program that is stuck.
Refusing without opening is the point of the protocol: opening behind the back of a JACK server that said no would
either fail anyway or break it.

**8. A stream on two cards reserves both, and gives the first back if the second is refused.**
*Why:* a whole card is reserved, and an input on one interface with an output on another is two cards. Holding one
while failing to open is a card taken from the desktop for nothing.

**9. After a card is taken from another holder, a busy open is retried for up to one second.** Only then: `EBUSY` from
`snd_pcm_open` is retried every 5 ms (**Built:** 50 ms in the design; 4 ms measured) until it opens or a second has passed. A card that was free, or held by nobody,
is opened once.
*Why:* WirePlumber owns the name and answers true once it has destroyed its device object, but the PCM is open in the
PipeWire daemon, another process (measured: `owner_pid` is `pipewire`'s), so the close can land a moment after the
answer. Ardour's helper allows 500 ms on its own yield path. The second is a ceiling to be checked against the measured
handover on the first machine it runs on, and written here with the figure. **Built: measured at 4.1 ms** (above), so
the second is kept as a ceiling and costs nothing when the PCM closes at once.

**10. A reopen onto the same cards keeps the reservation (Built, from review).** `Open` closes the PCMs and keeps the
bus and the names; after the new PCMs are open it gives back only the cards the new stream does not use
(`CardReservation::ReleaseExcept`), and a card already held is neither asked for nor displaced again. Without it every
change of rate or block in a settings card was a full release and re-acquire: WirePlumber took the card back, the
desktop's streams moved off and on, and (0.4) the sink's name took another suffix each time.

**10 (continued). The reservation is released when the stream closes, when the system is destroyed, and by the bus when the
process dies.** `Close` closes the PCMs, then calls `ReleaseName`, stops the service thread and closes the connection.
`~AlsaSystem` calls `Close`. Nothing is registered with `atexit` and no signal handler is installed.
*Why:* the specification's order (device, then name). A normal exit destroys the system; an abnormal one - a crash, a
kill, a debugger's stop - closes the socket, and the bus daemon releases a dead connection's names itself, so the card
goes back to PipeWire exactly as fast either way. A signal handler would add risk and no coverage.

**11. Listing a device never reserves and never asks anybody to release.** `Devices()` and the probe behind it stay as
they are: a card that is idle is opened for a moment to be probed, with no name requested.
*Why:* listing runs every time a settings card opens. Taking every card from the desktop to draw a menu would stop
the person's music to show them a list.

**12. A device that is present but busy is listed, marked busy, with its holder named where the system says who.**
`DeviceInfo` gains `is_busy` and `busy_holder`, appended after `is_usb`. Today `Enumerate()` drops a PCM that will not
open either way ("in use since before the program started"); instead, where a card's PCM reports no available
substream it is listed from what reads without opening it:

- its directions, from `snd_ctl_pcm_info` for each stream;
- its channels each way (**a limit found on the loopback card:** a PCM that declares no channel map and has no configured stream
  has no channels to read without opening it, and is listed with 0 that way, so not selectable until it is free or running;
  a USB interface's driver declares its maps), from the largest channel map the driver declares (`snd_pcm_query_chmaps_from_hw`, which the
  channel names already use), else the `channels:` line of the running substream's `hw_params` in `/proc/asound`;
- its rates left empty, which `DeviceInfo::Lists` already reads as "takes any";
- `is_busy` read fresh on every listing (a control read, no open), for a cached device as for a new one, and false for
  a PCM this process has open itself;
- `busy_holder`: the holder's own `ApplicationName` where the reservation's owner **is** the process that has the PCM
  open (the bus's `GetConnectionUnixProcessID` equal to `/proc/asound`'s `owner_pid`: "Reckless Studio", "Jack audio
  server"), else that process's name from `/proc/<pid>/comm` ("pipewire"), else empty.

**Built, from review:** a device this program has open is **never dropped** from the list - its probe cannot run with its
own stream holding the only substream, so it is listed from the declared channel maps as a busy one is, and `is_busy`
stays false for it. A probe is **not cached while any direction of the PCM is in use** (a half-busy PCM's probe has no
channels for the busy way), and the probe after a reserved open is tried again for up to a second until it opens every
way the device has, and is **never kept partial** (inputs = 0 cached would hide the input for the program's life).
When a reserved open succeeds on a device that was listed busy, it is probed in full at that moment - after the name
is held, before the stream's own open - and the cache takes the real channels and rates. **Built (piece 2):** a listing
made for an open asks the bus nothing (`Enumerate(false)`); only `Devices()` names holders. A busy device's listing is
not cached, so it is probed for real the first time it is listed free.
*Why:* a device that vanishes reads as a fault in the interface or the cable; "in use by pipewire" is the truth and
tells the person what to do. The holder rule keeps the two cases apart: PipeWire's name is owned by `wireplumber`
while `pipewire` has the PCM, and "WirePlumber" means nothing to somebody who knows it as PipeWire. A product that
does not read the new fields lists the device and learns it is busy when the open says so, which is what happens today
for a device that became busy after it was first probed.

**13. A busy device is still a choice.** `is_busy` describes; it disables nothing. With a reservation asked for, opening
a device PipeWire holds is the normal case and succeeds.
*Why:* on a desktop every card is PipeWire's most of the time. Graying out what the open would be given defeats the
feature.

**14. No PipeWire back end, and no falling back to PipeWire by itself.** See
[Opening through PipeWire instead](#opening-through-pipewire-instead).

## The interface

Four additions to `audio/AudioDevice.h` - the three below and `StreamFormat::reserved_from`
([What the person sees](#what-the-person-sees)) - each appended so that a positional initializer of the older
members still means what it did:

```cpp
struct StreamRequest
{
    // ... the members there today ...

    /** The name this program reserves the stream's cards under (org.freedesktop.ReserveDevice1's ApplicationName), as
        a person knows it: "Reckless Studio". Empty - the default - reserves nothing and opens as before. Read by the
        ALSA back end for a card's own PCM; every other back end and a plugin PCM ignore it. */
    std::string reservation_application_name;
};

struct DeviceInfo
{
    // ... the members there today, is_usb the last ...

    /** True when another process has the device open now and the back end can tell (ALSA). */
    bool is_busy{false};

    /** Who has it, as the system names them, or empty where it does not say: "Jack audio server", "pipewire". */
    std::string busy_holder;
};
```

New files, all under `audio/linux/`, none of them including a D-Bus header:

| File | What it holds |
|---|---|
| `DBusLoader.h`, `DBusLoader.cpp` | libdbus opened by name and its functions looked up once, in a library of its own (`reckless_dbus_loader`, as `reckless_jack_loader` is); each call answers "no bus" where the library or a symbol is missing |
| `ReservationBus.h` | The seam the logic is written against: request a name, release it, call `RequestRelease`, read a property, ask who owns a name and what its process is, serve the object. Two implementations: the real one and a test's |
| `DBusReservationBus.cpp` | The seam on the loader: the private connection, the service thread, the object's three interfaces |
| `CardReservation.h`, `CardReservation.cpp` | The protocol's logic on the seam, with no D-Bus and no ALSA in it: acquire a card, release it, describe a holder. Its result is one of held, no bus, or refused with the holder's `ApplicationName` |

`AlsaDevice.cpp` gains the calls in `Open` and `Close`, the retry of decision 9, the sentences, and the busy listing in
`Enumerate()`. `Candidate::card` already carries the numeric card index the name is built from.

## The acquire and the release, step by step

`Open`, for each distinct card among the stream's devices, when `reservation_application_name` is not empty:

1. Connect, if not connected. No library or no bus: go on to the open with no reservation (decision 5).
2. `RequestName("org.freedesktop.ReserveDevice1.Audio<n>", DO_NOT_QUEUE)`. Primary owner, or already owner: held, and
   nobody was displaced. Export the object and start the service thread.
3. Otherwise read the owner's `ApplicationName` (for the sentence, kept even if the next step fails), then call
   `RequestRelease(INT32_MAX)` with the 2 s timeout.
4. False or one of the three errors: refused. Release any card already taken for this open and fail.
5. True: `RequestName` again with `REPLACE_EXISTING | DO_NOT_QUEUE`. Not primary owner now: refused, as step 4 (another
   program took it in between).
6. Held, and somebody was displaced: the open that follows retries a busy device for a second (decision 9).

`Close`: stop the stream, close both PCMs, `ReleaseName` for each card, stop the service thread, close the connection.

If the bus connection is lost while a stream runs, the stream keeps running: the bus has released the name, PipeWire
will try to take the card back and find it busy until the stream closes. Nothing is torn down for it.

## What the person sees

The toolkit's `LastError()` texts, which a product shows as they are or wraps. `X` is the device's listed name.

| Case | The sentence |
|---|---|
| The holder refused, and says who it is | `'X' would not open on ALSA: Jack audio server is using it and would not release it` |
| The holder refused and exports no name | `'X' would not open on ALSA: another program has reserved it and would not release it` |
| Busy, nobody holds a reservation, and `/proc/asound` names the process | `'X' would not open for output on ALSA: pipewire (process 1467) has it open` |
| Busy and nothing says who (today's sentence, kept) | `'X' would not open for output on ALSA: the device is in use - another program, or a sound server such as PipeWire, has it open` |
| The holder released it and it stayed busy for the whole second | `'X' would not open for output on ALSA: WirePlumber released it, but pipewire (process 1467) still has it open` |

The back end sets no error when the reservation simply works, and none when there is no bus: the open either
succeeds or fails with one of the last three. In a device list a product shows `busy_holder` beside the name -
"in use by pipewire" - and leaves the device selectable (decision 13).

**The one thing said when it works.** A product that took a card from a sound server tells the person where the
desktop's sound went (the owner's decision 3 below). The back end reports it for that: `StreamFormat` gains
`reserved_from`, appended, the `ApplicationName` of the holder that released the card for this stream ("WirePlumber"),
empty where the card was free or nothing was reserved. Studio's Audio card then reads, under the device, "The
desktop's sound has moved off this device while Reckless Studio uses it." - naming no holder, since "WirePlumber" is
not a name its user knows. It shows for as long as the stream is open and goes when it closes.

## What the desktop does after the release, and putting it back

**Built (from review, after piece 1 measured it).** Releasing the name gives PipeWire its card back, but not the desktop's
sound. When a card is reserved away, WirePlumber 0.4's ALSA monitor destroys the device with
`parent:store_managed_object(id, nil)`, which emits no per-node `object-removed`, so each node's `node.name` stays in its
deduplication table; when the name is free again it creates the nodes anew and finds their names taken, so the sink is
`...output.2`, the next cycle `.3`, up to `.99`. The configured default sink names the old node and matches nothing, so
the desktop stays on the onboard output, and the new node comes up with none of the old one's per-name state. **This is
WirePlumber's bug, fixed upstream in commit `ada687a4cc` (2024-12-19, "monitors/alsa: decouple name deduplication from
node objects"; first release 0.5.8); Mint 22 ships 0.4.17**, so until a desktop has the fix a program that reserves a card
must put the sound back itself. A client cannot stop the rename (it is inside WirePlumber's process).

The ALSA back end therefore does it (`audio/linux/DesktopSound.cpp`, `PulseServer.cpp`):

- **Before acquiring** a card it does not already hold, it records the card's sinks and sources - found by the node's
  `alsa.card`, with its `device.profile.name`, per-channel volumes, mute, and whether it was the server's default sink or
  source - through libpulse, loaded by name as libdbus is (`PulseLoader.cpp`; pipewire-pulse answers it on every PipeWire
  desktop; the connection never autospawns a server, and each wait is bounded at 1.5 s).
- **After the name is released** (at `Close`, or for a card a reopen leaves) it looks for the card's nodes for up to
  1.5 s (30 ms measured), **matching them by card, profile and kind, never by name**. **If a returned node's name is the
  recorded one it does nothing** - WirePlumber 0.5.8 or later and its own state put everything back. If the name changed it
  sets the recorded volumes (where the channel count is the same and they differ) and the mute, and, if the old node was
  the default, makes the new one the **live** default only: the `default.audio.sink` (or `.source`) key of PipeWire's
  "default" metadata, which is what decides where streams go now, written with `pw-metadata` (libpulse has no call for
  it). **It never writes `default.configured.audio.sink`**: that is the person's saved choice, `pactl set-default-sink`
  (libpulse's `set_default_sink`) overwrites it with the suffixed name, and the suffix is WirePlumber 0.4's artifact,
  absent after a restart (the studio issue 488: each use also pushed the real name one place further down
  WirePlumber's eight-entry history). Without `pw-metadata` nothing is set and the desktop stays where WirePlumber put it.
- **Other cards' defaults.** Taking one card must leave every other card's nodes, and the default sink and source that
  were on them, as they were (Reckless Studio's issue 595: a webcam's microphone, on another card, was the default
  source). Before the first card is taken it also records the server's live default sink and source
  (`CaptureDefaults`). After the release (`RestoreDefaults`), where a default that was on another card has moved onto the
  returned card's nodes - a session manager re-picking the highest-priority input - and the recorded node still exists,
  it makes the recorded node the live default again. A default now on any other card is the person's choice and is left.
  Measured on one machine (PipeWire 1.0.5, WirePlumber 0.4.17, 2026-12-06): a USB interface taken and given back left a
  webcam's source, its state, priorities, volume and the default source exactly as they were, so this is a guard for the
  session managers that do move the default, not a repair of a measured fault there.
- **No libpulse, no server, or a node that does not return** means no restore, and one line on standard error
  ("reckless audio: ..."). A crash or SIGKILL restores nothing: the bus frees the name with nobody left to restore, and
  the desktop stays where WirePlumber left it until a person moves it back or WirePlumber restarts; a product could repair
  at its next start from a small record, which is not built.
- The suites never touch the desktop's sound server: `audio_devices` points `PULSE_SERVER` at a socket nothing listens
  on, as it does the bus address; the logic is tested on an in-memory server (`tests/test_desktop_sound.cpp`).

**Proved on the Loopback card's own PipeWire nodes** (2026-11-30, a development machine, never on the interface): reserving card 0
from WirePlumber and closing gave `alsa_output.platform-snd_aloop.0.analog-stereo.2` and its source `.2`, matched and
reported in 134 ms; the sink's 40 % and no mute came back by themselves (WirePlumber's route state), so nothing needed
setting. With the loopback sink made the default first, the close left the **default on the returned node** (`.3`) where
it had been left on the onboard output before; every sink's volume and mute, and the default, were put back by hand
after the case. **The configured default after a reboot** (reasoned, not rebooted): WirePlumber keeps
`default.configured.audio.sink` and a history `.0`..`.7` in `~/.local/state/wireplumber/default-nodes`, in order of
use, and its `default-nodes` module takes the first of them that is an available node. Node names reset when WirePlumber
restarts, so after a reboot the original name exists again and is found - as the configured value if it is still that, or
else from the history, where it stays until eight later settings push it out. Setting the configured default to `.N`
pushes the previous value down the history rather than losing it, **which is why the restore does not write it**.
**The live default alone holds** (loopback sink only, 2026-12-01, WirePlumber 0.4.17 on PipeWire 1.0.5): writing
`default.audio.sink` with `pw-metadata -n default 0` moved the default and the streams, it was still there six seconds
later (WirePlumber did not recompute it from the configured value), and `default.configured.audio.sink` and the whole
`default-nodes` file were byte-identical before and after.

**The owner's decision 3, kept honest:** the desktop's sound comes back when Studio closes - on a normal close, and where
libpulse, a pipewire-pulse server and `pw-metadata` are present, by the back end setting the live default, the volumes and
the mute back (the saved, configured default is never touched, and so is what it was before Studio ran); not after a crash, and not on a desktop
with neither. Studio's Audio card may say the sound moves off while Studio uses the device, and that it returns when
Studio closes; it must not promise more.

## Opening through PipeWire instead

**Studio should not grow a PipeWire back end, and should not fall back to PipeWire by itself; it already lists two
ways through PipeWire, and its refusal sentence should name the first of them.**

What exists today, with no new code:

- **"Default ALSA Device"** - the `default` PCM, which on a PipeWire desktop is PipeWire's ALSA plugin (`aplay -L` on
  the machine above: "Default ALSA Output (currently PipeWire Media Server)"). The ALSA back end lists it first.
- **JACK** - the JACK back end loads `libjack.so.0` by name, and where that library is PipeWire's (`pipewire-jack`) the
  program is a PipeWire client with JACK's semantics. The loader already knows which it loaded.

Why no more than that:

- **It is the wrong default for a recorder.** Through the graph the block is PipeWire's quantum (1024 frames at 48 kHz
  by default, 21 ms, where a direct open runs 64 to 256), the rate is the graph's and other rates are resampled, and
  the channels are the card's profile's - two, unless the person has chosen the Pro Audio profile - where a direct open
  has all eighteen of an eighteen-input interface. A person tracking wants the card; the reservation gives it to them.
- **It is the right answer in one case**, and the person can already choose it: the holder will not release (a JACK
  server), or they want the desktop's sound and Studio's on one card at once, to listen or to mix. So when an open is
  refused and "Default ALSA Device" is listed, Studio's message adds one sentence naming it.
- **A silent fallback would be a lie about latency and channels.** The stream would open, at a quarter of the
  channels and four times the buffer, with nothing to say why. No feature over an unreliable one.
- **A native PipeWire back end** (libpipewire) would be a third way to the same graph, with a library, a main loop and
  a device suite of its own to keep, and nothing the JACK back end on `pipewire-jack` does not already give.

## Tests

All on Linux. **None of them touches the real session bus**: a test that did would take the developer's sound cards
from their desktop. Every case below runs against a fake or against a bus daemon of the test's own.

**The faked bus** - `tests/test_card_reservation.cpp`, in `reckless_audio_test` (no device, no daemon, so it runs on
the hosted runners too). `CardReservation` on an in-memory `ReservationBus`:

1. A free name: held, nobody asked, the object exported with `ApplicationName` as given and `Priority` `INT32_MAX`.
2. A holder that yields: `RequestRelease` called once with `INT32_MAX`, the name requested again with
   `REPLACE_EXISTING`, held, and the displaced holder's `ApplicationName` reported (decision 9, and `reserved_from`).
3. A holder that answers false: refused, carrying the holder's `ApplicationName`; the name never requested a second
   time.
4. `UnknownMethod`, `NoReply`, `TimedOut`: each refused, none an error.
5. A holder with no `ApplicationName`: refused with an empty holder (the second sentence).
6. The name taken by a third party between the yes and the second request: refused.
7. No bus: "no bus", and nothing else called.
8. Two cards, the second refused: the first released again, in that order.
9. Release: `ReleaseName` called once per held card; a second release does nothing.
10. Our own `RequestRelease` handler answers false to every priority, `INT32_MAX` included.
11. The name: card 0 is `org.freedesktop.ReserveDevice1.Audio0` and `/org/freedesktop/ReserveDevice1/Audio0`; card 12
    likewise.

**A real bus of the test's own** - `tests/test_reservation_bus.cpp`, a CTest `reservation_bus`. The fixture starts
`dbus-daemon --session --nofork --print-address` on a socket in the test's scratch folder, points the code at that
address, and kills the daemon in its teardown; it is skipped with its reason where there is no `dbus-daemon` or no
libdbus, and fails instead where `RECKLESS_AUDIO_REQUIRE` lists `Reservation` (CI's Linux job, which installs the
`dbus-daemon` package). A second connection in the test plays the other program, on a card number no machine has
(`Audio999`):

12. Free name: `busctl`-visible ownership is ours (asserted through the second connection's `GetNameOwner`), and our
    properties read back over the bus.
13. The other program holds at -20 and yields: we end up owner; it saw exactly one `RequestRelease(INT32_MAX)`.
14. The other program holds at `INT32_MAX` and answers false: refused, with its name in the result.
15. The other program holds and never reads its socket: refused after the timeout, in under 3 s.
16. The other program asks us to release: it is answered false and we still own the name.
17. **A crash**: a child process acquires the name and is killed with `SIGKILL`; the name has no owner within a second.
18. The daemon is killed while we hold a name: the process is still alive (exit-on-disconnect is off), and release
    and a later acquire both return "no bus" without hanging.
19. With no address in the environment and no `$XDG_RUNTIME_DIR/bus`: "no bus", and **no `dbus-daemon` process was
    started** (decision 5's autolaunch).

**The ALSA back end** - cases added to `tests/test_audio_devices.cpp`, on the loopback card, with the private bus:

20. A stream opened with a reservation name owns `Audio<loopback's card>` while open and not after `Close`, nor after
    the system is destroyed without `Close`.
21. A stream opened with the name empty requests nothing (the bus saw no `RequestName`): the shipped behavior.
22. A fake holder that refuses: `Open` is false, `LastError()` is the first sentence, and the PCM was never opened
    (the loopback's substream still reads `closed`).
23. The `default` PCM with a reservation name: nothing requested.
24. Busy listing: with the loopback PCM's every substream held open by a child process, `Devices()` still lists the
    device, `is_busy` true, `busy_holder` the child's process name, channels as when free; after the child exits,
    `is_busy` false on the next listing.
25. The sentences: `Describe` for a busy PCM held by a known process gives the third sentence; with `/proc/asound`
    unreadable, the fourth.

**By hand, on a PipeWire desktop with a USB interface as the default sink** (the Linux machine that has one; nothing
in CI has a sound server), written into [device-tests.md](device-tests.md) with what was measured and on what:

26. Desktop audio playing; open the interface from the device suite's tool with a reservation name. The open
    succeeds; `pactl list short sinks` no longer lists the interface; the desktop's stream has moved to another sink.
    Record the time from `RequestRelease`'s answer to the first successful `snd_pcm_open` (decision 9's figure).
27. Close. The sink is back, and how long that took; whether it is the default again and the stream returned to it.
28. Kill the program with `SIGKILL` while it holds the card: the sink comes back as in 27.
29. With a JACK server (`jackd -d alsa`) holding the interface: the open is refused with "Jack audio server is using
    it and would not release it", and the server is undisturbed.

## The pieces

Each is one pull request. The toolkit's are in order; Studio's follows the second.

**Piece 1 - toolkit: the reservation.**
Files: `audio/linux/DBusLoader.h`, `DBusLoader.cpp`, `ReservationBus.h`, `DBusReservationBus.cpp`,
`CardReservation.h`, `CardReservation.cpp` (new); `audio/AudioDevice.h` (`StreamRequest::reservation_application_name`,
`StreamFormat::reserved_from`);
`audio/linux/AlsaDevice.cpp` (`Open`, `Close`, `OpenSide`'s retry, `Describe`); `CMakeLists.txt`
(`reckless_dbus_loader`, the new sources, the two suites); `tests/test_card_reservation.cpp`,
`tests/test_reservation_bus.cpp`, `tests/test_audio_devices.cpp`; `tools/audio-test-devices.sh` (the `dbus-daemon`
package); `.github/workflows/build.yml` (`Reservation` in the Linux job's `RECKLESS_AUDIO_REQUIRE`);
`docs/audio/native-backends.md`, `docs/audio/device-tests.md`, this document (the measured figures in place of "not
yet measured"); `NOTICE` if a line for a run-time library is the custom (libjack's and libcurl's are the precedent).
Done means: cases 1 to 23 and 25 green; the toolkit's CI green, its `consumers` job included; no product's behavior
changed (case 21, and every existing device case untouched); Doxygen's warnings log empty; by-hand cases 26 to 29 run
once and their figures written into `device-tests.md` with the machine's description and the date.

**Piece 2 - toolkit: a busy device is listed.**
Files: `audio/AudioDevice.h` (`DeviceInfo::is_busy`, `busy_holder`); `audio/linux/AlsaDevice.cpp` (`Enumerate`, the
probe cache's re-probe on a reserved open); `tests/test_audio_devices.cpp`; `docs/audio/native-backends.md`.
Done means: case 24 green; a device held by another process appears in `Devices()` with its channels; a product that
ignores the new members lists it as an ordinary device; CI green.

**Piece 3 - Studio: the pull and the sentence.**
Files (in `reckless-studio`): `external/reckless-toolkit` (by `tools/toolkit-pull.sh`); `src/session/AudioHost.cpp`
(the request's `reservation_application_name` set to the product's name); `src/session/AudioHost.h` and
`src/app/shell/AudioDevices.h`, `AudioDevices.cpp` (`DeviceChoice` carrying `is_busy` and `busy_holder`);
`src/app/shell/DialogHost.cpp` (the Audio card's list showing "in use by ..." beside a busy device, still
selectable, and the line saying the desktop's sound has moved off the device, shown while the open stream's
`reserved_from` is not empty);
`src/app/shell/ShellController.cpp` (on a refusal, the added sentence naming "Default ALSA Device" where it is listed);
`src/session/SimulatedAudio.cpp` and the test doubles that build a `DeviceChoice`; their tests under `tests/session/`
and `tests/app/shell/`; Studio's user guide where it describes choosing a device on Linux.
Done means: with desktop audio playing through the interface, choosing it in Studio's Audio card opens it and the
desktop's sound moves away, with the Audio card's line saying so and no dialog asking; quitting
Studio returns the card to the desktop; a second Studio lists the interface as
"in use by Reckless Studio" and its open is refused with that name; Studio's suites green on the three platforms
(Windows and macOS unchanged: the members are ignored there).

## Decided by the owner

Three questions this design left open were put to the owner, who decided each on 2026-11-30 as recommended.

**1. A Reckless program never gives a card up to another program that asks while its stream is open.** Priority
`INT32_MAX`, as JACK and Ardour (decision 3). The cost is that a JACK server started while Studio has the card is
refused until Studio lets go, which is what a person recording would want.

**2. Studio holds the card for as long as its device is open, even stopped or in the background.** The desktop has no
sound on that card while Studio has it, exactly as with ASIO on Windows. A "release the device when Studio is in the
background" setting is a later backlog item, since it has to be safe against a record-armed session.

**3. Studio takes the card from PipeWire silently, and says so in its Audio card.** Choosing the device is the request:
no dialog asks first. Whatever was playing on the card moves to another output or goes quiet, and comes back when
Studio closes. While Studio holds a card it took from a sound server, its Audio card carries a line saying the
desktop's sound has moved off the device while Studio uses it
([What the person sees](#what-the-person-sees)).

## Sources

Read on 2026-11-30.

1. The specification, `reserve.txt`, Lennart Poettering, 2009: `http://git.0pointer.net/reserve.git/tree/reserve.txt`
   (read through the Internet Archive's copy, the site being unreachable that day).
2. JACK2, `dbus/reserve.c` (the reference implementation, with the 5 s `RequestRelease` timeout and the three errors
   treated as denied): `https://github.com/jackaudio/jack2/blob/develop/dbus/reserve.c`
3. JACK2, `dbus/audio_reserve.c` (`audio_acquire`: "Jack audio server", `INT32_MAX`, no callback; `audio_reserve_loop`):
   `https://github.com/jackaudio/jack2/blob/develop/dbus/audio_reserve.c`
4. WirePlumber, `modules/module-reserve-device/reserve-device.c` (the refusal of a lower priority, the name flags, the
   forced release on a lost name):
   `https://gitlab.freedesktop.org/pipewire/wireplumber/-/blob/master/modules/module-reserve-device/reserve-device.c`
5. WirePlumber, `src/scripts/monitors/alsa.lua` (priority -20, "keeps the device acquired at all times", acquire again
   on `available`): `https://gitlab.freedesktop.org/pipewire/wireplumber/-/blob/master/src/scripts/monitors/alsa.lua`;
   and the installed 0.4.17 copy, `/usr/share/wireplumber/scripts/monitors/alsa.lua`, with
   `main.lua.d/50-alsa-config.lua` (`alsa.reserve = true`).
6. PulseAudio, `src/modules/reserve-wrap.c` (priority 0, "PulseAudio Sound Server"):
   `https://github.com/pulseaudio/pulseaudio/blob/master/src/modules/reserve-wrap.c`
7. Ardour, `libs/ardouralsautil/request_device.c` (the helper: `INT32_MAX` by default, the 500 ms on its yield path):
   `https://github.com/Ardour/ardour/blob/master/libs/ardouralsautil/request_device.c`
8. Ardour, `libs/backends/alsa/alsa_audiobackend.cc` (`AlsaDeviceReservation::acquire_device`: the helper started with
   `Audio<n>`, the 5 s wait, the release after the close):
   `https://github.com/Ardour/ardour/blob/master/libs/backends/alsa/alsa_audiobackend.cc`
