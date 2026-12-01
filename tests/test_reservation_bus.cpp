// The device reservation on a real bus: a `dbus-daemon` of the suite's own (tests/devices/PrivateBus.h), the toolkit's
// libdbus code on one connection and a second connection playing the other program. docs/audio/device-reservation.md,
// "Tests", cases 12 to 19. None of it touches the desktop's session bus: the address the code reads is the daemon's, or
// a dead one. Skipped, with the reason, where there is no dbus-daemon or no libdbus - and a failure where
// RECKLESS_AUDIO_REQUIRE names `Reservation`, which CI's Linux job does.
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

#include <gtest/gtest.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "CardReservation.h"
#include "devices/PrivateBus.h"

namespace
{
using namespace reckless::audio;
using namespace reckless::audio::reservation;
using namespace reckless::audio::test;

constexpr int kNobodysCard = 999; ///< a card no machine has

/** Whether RECKLESS_AUDIO_REQUIRE lists `Reservation`. */
bool IsRequired()
{
    const char *list = std::getenv("RECKLESS_AUDIO_REQUIRE");
    return list != nullptr && std::string(list).find("Reservation") != std::string::npos;
}

/** An environment variable set for a scope. */
class ScopedEnvironment
{
  public:
    /** @param name   the variable
        @param value  its value, empty to unset it */
    ScopedEnvironment(std::string name, const std::string &value) : name_(std::move(name))
    {
        const char *before = std::getenv(name_.c_str());
        had_               = before != nullptr;
        if (had_)
        {
            before_ = before;
        }
        value.empty() ? unsetenv(name_.c_str()) : setenv(name_.c_str(), value.c_str(), 1);
    }

    ~ScopedEnvironment()
    {
        had_ ? setenv(name_.c_str(), before_.c_str(), 1) : unsetenv(name_.c_str());
    }

    ScopedEnvironment(const ScopedEnvironment &)            = delete;
    ScopedEnvironment &operator=(const ScopedEnvironment &) = delete;

  private:
    std::string name_;
    bool        had_{false};
    std::string before_;
};

/** The processes on the machine called `dbus-daemon` or `dbus-launch`.
    @return  how many */
int BusProcesses()
{
    int count = 0;
    for (const auto &entry : std::filesystem::directory_iterator("/proc"))
    {
        std::ifstream comm(entry.path() / "comm");
        std::string   name;
        std::getline(comm, name);
        count += name == "dbus-daemon" || name == "dbus-launch";
    }
    return count;
}

/** A hard limit on every case: when one runs past it the run ends at once, saying which, so a case that waits on a bus
    for ever is a named failure in seconds and never a suite that hangs until the runner's own timeout. */
class CaseWatchdog final : public ::testing::EmptyTestEventListener
{
  public:
    CaseWatchdog() : thread_([this] { Watch(); })
    {
    }

    ~CaseWatchdog() override
    {
        {
            const std::lock_guard lock(mutex_);
            is_stopping_ = true;
        }
        changed_.notify_all();
        thread_.join();
    }

    void OnTestStart(const ::testing::TestInfo &info) override
    {
        const std::lock_guard lock(mutex_);
        name_     = std::string(info.test_suite_name()) + "." + info.name();
        deadline_ = std::chrono::steady_clock::now() + kCaseLimit;
        changed_.notify_all();
    }

    void OnTestEnd(const ::testing::TestInfo &) override
    {
        const std::lock_guard lock(mutex_);
        name_.clear();
        changed_.notify_all();
    }

  private:
    /** The thread that ends the run when a case outlives its limit. */
    void Watch()
    {
        std::unique_lock lock(mutex_);
        while (!is_stopping_)
        {
            if (name_.empty())
            {
                changed_.wait(lock);
            }
            else if (changed_.wait_until(lock, deadline_) == std::cv_status::timeout && !name_.empty() &&
                     std::chrono::steady_clock::now() >= deadline_)
            {
                std::fprintf(stderr, "[  TIMEOUT ] %s ran past its limit of %d s: the run is ended\n", name_.c_str(),
                             static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(kCaseLimit).count()));
                DumpThreads();
                std::fflush(stderr);
                std::_Exit(124);
            }
        }
    }

    /** What each of this process's threads is doing, from /proc: its name, the system call it sits in and where in the
        kernel it waits - enough to tell a wait on a socket from one on a lock. */
    static void DumpThreads()
    {
        for (const auto &task : std::filesystem::directory_iterator("/proc/self/task"))
        {
            const auto line = [&](const char *file) {
                std::ifstream in(task.path() / file);
                std::string   text;
                std::getline(in, text);
                return text;
            };
            std::fprintf(stderr, "  thread %s %s: syscall %s, waiting in %s\n", task.path().filename().c_str(),
                         line("comm").c_str(), line("syscall").c_str(), line("wchan").c_str());
        }
    }

    static constexpr std::chrono::seconds kCaseLimit{30}; ///< a case's hard limit: the longest takes about 3 s

    std::mutex                            mutex_;              ///< guards the members below
    std::condition_variable               changed_;            ///< signalled when they change
    std::string                           name_;               ///< the case running, empty between cases
    std::chrono::steady_clock::time_point deadline_;           ///< when it must be done
    bool                                  is_stopping_{false}; ///< the run is over
    std::thread                           thread_;             ///< the watching thread
};

/** The fixture: a private daemon, the code pointed at it. */
class ReservationOnABus : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        daemon_ = std::make_unique<PrivateBusDaemon>();
        if (daemon_->Address().empty())
        {
            if (IsRequired())
            {
                FAIL() << "Reservation is required (RECKLESS_AUDIO_REQUIRE) and there is no private bus: "
                       << daemon_->Why();
            }
            GTEST_SKIP() << daemon_->Why();
        }
        address_  = std::make_unique<ScopedBusAddress>(daemon_->Address());
        observer_ = std::make_unique<OtherProgram>(daemon_->Address(), 998, "Observer", 0, OtherAnswer::kRefuses);
    }

    void TearDown() override
    {
        observer_.reset();
        address_.reset();
        daemon_.reset();
    }

    std::unique_ptr<PrivateBusDaemon> daemon_;
    std::unique_ptr<ScopedBusAddress> address_;
    std::unique_ptr<OtherProgram>     observer_; ///< a connection that asks the bus what ours did
};
} // namespace

TEST_F(ReservationOnABus, OwnsAFreeNameAndServesItsPropertiesOverTheBus)
{
    auto            bus = MakeSessionBus();
    CardReservation reservation(*bus, "Reckless Test");
    const Result    result = reservation.Acquire({kNobodysCard});
    ASSERT_EQ(result.outcome, Outcome::kHeld);
    const std::string service = ServiceName(kNobodysCard);
    EXPECT_FALSE(observer_->OwnerOf(service).empty());
    EXPECT_EQ(observer_->ReadProperty(service, kNobodysCard, "ApplicationName"), "Reckless Test");
    EXPECT_EQ(observer_->ReadProperty(service, kNobodysCard, "Priority"), std::to_string(INT32_MAX));
    EXPECT_EQ(observer_->ReadProperty(service, kNobodysCard, "ApplicationDeviceName"), "hw:999");
    reservation.Release();
    EXPECT_TRUE(observer_->OwnerOf(service).empty());
}

TEST_F(ReservationOnABus, TakesTheNameFromAHolderAtALowerPriorityThatYields)
{
    OtherProgram other(daemon_->Address(), kNobodysCard, "WirePlumber", -20, OtherAnswer::kYieldsIfLower);
    ASSERT_TRUE(other.IsOwner());
    auto            bus = MakeSessionBus();
    CardReservation reservation(*bus, "Reckless Test");
    const Result    result = reservation.Acquire({kNobodysCard});
    ASSERT_EQ(result.outcome, Outcome::kHeld);
    EXPECT_TRUE(result.was_displaced);
    EXPECT_EQ(result.holder, "WirePlumber");
    EXPECT_EQ(other.Asked(), 1);
    EXPECT_EQ(other.LastAskedPriority(), INT32_MAX);
    EXPECT_EQ(observer_->ReadProperty(ServiceName(kNobodysCard), kNobodysCard, "ApplicationName"), "Reckless Test");
}

TEST_F(ReservationOnABus, IsRefusedByAHolderAtTheGreatestPriorityAndNamesIt)
{
    OtherProgram other(daemon_->Address(), kNobodysCard, "Jack audio server", INT32_MAX, OtherAnswer::kRefuses);
    ASSERT_TRUE(other.IsOwner());
    auto            bus = MakeSessionBus();
    CardReservation reservation(*bus, "Reckless Test");
    const Result    result = reservation.Acquire({kNobodysCard});
    EXPECT_EQ(result.outcome, Outcome::kRefused);
    EXPECT_EQ(result.holder, "Jack audio server");
    EXPECT_EQ(other.Asked(), 1);
}

TEST_F(ReservationOnABus, IsRefusedWithinThreeSecondsByAHolderThatNeverReadsItsSocket)
{
    OtherProgram other(daemon_->Address(), kNobodysCard, "Stuck", 0, OtherAnswer::kNeverReads);
    ASSERT_TRUE(other.IsOwner());
    auto            bus = MakeSessionBus();
    CardReservation reservation(*bus, "Reckless Test");
    const auto      start   = std::chrono::steady_clock::now();
    const Result    result  = reservation.Acquire({kNobodysCard});
    const double    seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    EXPECT_EQ(result.outcome, Outcome::kRefused);
    EXPECT_GE(seconds, 1.9) << "the 2 s timeout";
    EXPECT_LT(seconds, 3.0);
}

TEST_F(ReservationOnABus, AnswersAnotherProgramsRequestToReleaseWithFalseAndKeepsTheName)
{
    auto            bus = MakeSessionBus();
    CardReservation reservation(*bus, "Reckless Test");
    ASSERT_EQ(reservation.Acquire({kNobodysCard}).outcome, Outcome::kHeld);
    const std::string service = ServiceName(kNobodysCard);
    EXPECT_EQ(observer_->CallRequestRelease(service, kNobodysCard, INT32_MAX), "false");
    EXPECT_EQ(observer_->CallRequestRelease(service, kNobodysCard, 0), "false");
    EXPECT_FALSE(observer_->OwnerOf(service).empty());
    EXPECT_TRUE(reservation.Holds(kNobodysCard));
}

TEST_F(ReservationOnABus, LosesTheNameTheMomentTheHoldingProcessIsKilled)
{
    int ready[2];
    ASSERT_EQ(pipe(ready), 0);
    const std::string address = daemon_->Address();
    const pid_t       child   = fork();
    if (child == 0)
    {
        // The other program, in a process of its own: holds the name, says so, waits to be killed.
        OtherProgram                   other(address, kNobodysCard, "Doomed", 0, OtherAnswer::kRefuses);
        const char                     mark    = other.IsOwner() ? 'k' : 'n';
        [[maybe_unused]] const ssize_t written = write(ready[1], &mark, 1);
        pause();
        _exit(0);
    }
    ASSERT_GT(child, 0);
    char mark = 0;
    ASSERT_EQ(read(ready[0], &mark, 1), 1);
    ASSERT_EQ(mark, 'k');
    const std::string service = ServiceName(kNobodysCard);
    EXPECT_FALSE(observer_->OwnerOf(service).empty());
    kill(child, SIGKILL);
    int state = 0;
    waitpid(child, &state, 0);
    bool is_free = false;
    for (int tries = 0; tries < 20 && !is_free; ++tries)
    {
        is_free = observer_->OwnerOf(service).empty();
        if (!is_free)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    EXPECT_TRUE(is_free) << "the bus releases a dead connection's names itself, within a second";
    close(ready[0]);
    close(ready[1]);
}

TEST_F(ReservationOnABus, SurvivesTheBusDaemonDyingAndThenSaysThereIsNoBus)
{
    auto            bus = MakeSessionBus();
    CardReservation reservation(*bus, "Reckless Test");
    ASSERT_EQ(reservation.Acquire({kNobodysCard}).outcome, Outcome::kHeld);
    observer_.reset();
    daemon_->Kill(); // libdbus would _exit this process on the disconnect, were exit-on-disconnect left on
    const auto start = std::chrono::steady_clock::now();
    reservation.Release();
    bus->Disconnect();
    EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), 2.0);
    CardReservation again(*bus, "Reckless Test");
    EXPECT_EQ(again.Acquire({kNobodysCard}).outcome, Outcome::kNoBus);
}

TEST(ReservationWithNoBus, SaysNoBusAndStartsNoDaemonWhereNoAddressIsDeclared)
{
    const std::filesystem::path empty_runtime = reckless::test::ProcessScratch() / "empty-runtime";
    std::filesystem::create_directories(empty_runtime);
    const ScopedEnvironment address("DBUS_SESSION_BUS_ADDRESS", "");
    const ScopedEnvironment runtime("XDG_RUNTIME_DIR", empty_runtime.string());
    const int               before = BusProcesses();
    auto                    bus    = MakeSessionBus();
    CardReservation         reservation(*bus, "Reckless Test");
    EXPECT_EQ(reservation.Acquire({kNobodysCard}).outcome, Outcome::kNoBus);
    EXPECT_EQ(BusProcesses(), before) << "autolaunch is never the way a bus is found";
}

TEST(ReservationWithNoBus, RefusesAnAutolaunchAddressAndStartsNoDaemon)
{
    const int before = BusProcesses();
    for (const char *declared :
         {"autolaunch:", "unix:path=/nonexistent/none;autolaunch:scope=*install-prefix", "AUTOLAUNCH:"})
    {
        const ScopedBusAddress address(declared);
        auto                   bus = MakeSessionBus();
        CardReservation        reservation(*bus, "Reckless Test");
        EXPECT_EQ(reservation.Acquire({kNobodysCard}).outcome, Outcome::kNoBus) << declared;
    }
    EXPECT_EQ(BusProcesses(), before) << "no bus daemon is ever started by libdbus's autolaunch";
}

TEST(ReservationWithNoBus, GivesUpWithinASecondOnABusThatTakesTheSocketAndNeverAnswers)
{
    // A listening socket nobody reads: the connection is made and Hello is never answered, where libdbus's own helper
    // would wait 25 s.
    const std::filesystem::path path     = reckless::test::ProcessScratch() / "mute-bus";
    const int                   listener = socket(AF_UNIX, SOCK_STREAM, 0);
    ASSERT_GE(listener, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::snprintf(address.sun_path, sizeof address.sun_path, "%s", path.c_str());
    ASSERT_EQ(bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof address), 0);
    ASSERT_EQ(listen(listener, 4), 0);
    const ScopedBusAddress declared("unix:path=" + path.string());
    auto                   bus = MakeSessionBus();
    CardReservation        reservation(*bus, "Reckless Test");
    const auto             start   = std::chrono::steady_clock::now();
    const Result           result  = reservation.Acquire({kNobodysCard});
    const double           seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    EXPECT_EQ(result.outcome, Outcome::kNoBus);
    EXPECT_LT(seconds, 1.5);
    close(listener);
}

/** The run: every case under its limit, and the exit code ctest reads as "skipped" (77) where a case could not run - no
    dbus-daemon, no libdbus, a daemon that will not answer - rather than 0, which would read as a pass for cases that
   never ran. */
int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::UnitTest::GetInstance()->listeners().Append(new CaseWatchdog);
    const int                  result = RUN_ALL_TESTS();
    const ::testing::UnitTest &run    = *::testing::UnitTest::GetInstance();
    if (result == 0 && run.skipped_test_count() > 0)
    {
        std::printf("the device reservation's bus suite was skipped: nothing here could run it (see above)\n");
        return 77;
    }
    return result;
}
