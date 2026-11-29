// SPDX-License-Identifier: GPL-3.0-only
// The frame wait's due moments (frame_due.h): kept on the runtime's own clock, and never hours ahead.
#include "galaxy/frame_due.h"

#include <cstdint>
#include <cstdio>

namespace {

int failures = 0;
void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAILED: %s\n", what);
        ++failures;
    }
}

constexpr std::int64_t kPeriod = 16'666'667;
constexpr std::int64_t kHour = 3'600'000'000'000;

}  // namespace

int main() {
    // A healthy wait: due one period after the first reading, then one period after each due moment.
    {
        galaxy::FrameDue clock;
        std::int64_t now = 1'000 * kHour / 3600;  // an arbitrary start on the runtime's clock
        auto due = clock.due(now, kPeriod);
        expect(!due.cut && due.ns == now + kPeriod, "the first frame is due one period after the first reading");
        now = due.ns + 200'000;  // woke 0.2 ms late
        clock.waited(now, kPeriod);
        due = clock.due(now, kPeriod);
        expect(!due.cut && due.ns == (1'000 * kHour / 3600) + 2 * kPeriod, "the next frame is one period after the one just due");
    }
    // A late wake-up skips the frames it missed: one period from now, not a run of frames to catch up.
    {
        galaxy::FrameDue clock;
        std::int64_t now = 5'000'000'000;
        (void)clock.due(now, kPeriod);
        now += 100 * kPeriod;  // a stop of 100 frames
        clock.waited(now, kPeriod);
        expect(clock.next() == now + kPeriod, "a late wake-up starts again one period from now");
    }
    // The beta's fault: the moment kept was a steady_clock reading, hours ahead of the runtime's clock on a Mac that had slept.
    // A moment so far ahead is cut to one period, said by `cut` and `ahead_ns`; the wait is then one period, not 5 hours.
    {
        galaxy::FrameDue clock;
        const std::int64_t now = std::int64_t{40} * 1'000'000'000;
        clock.set_next(now + 5 * kHour);  // what the conversion of a steady_clock time point gave
        const auto due = clock.due(now, kPeriod);
        expect(due.cut, "a moment 5 hours ahead is cut");
        expect(due.ns == now + kPeriod, "the cut wait is one period");
        expect(due.ahead_ns == 5 * kHour, "the cut says how far ahead it was");
        expect(!clock.due(now, kPeriod).cut, "the cut moment is the next one: no second cut");
    }
    // The bound: what a healthy wait may be ahead (a period or two, a display's phase correction) passes; the boot's 2 ms period
    // still has the 250 ms floor; a long period (a 30 Hz step) has eight of itself.
    {
        galaxy::FrameDue clock;
        clock.set_next(1'000'000'000 + 3 * kPeriod);
        expect(!clock.due(1'000'000'000, kPeriod).cut, "three periods ahead is a wait");
        clock.set_next(1'000'000'000 + 240'000'000);
        expect(!clock.due(1'000'000'000, 2'000'000).cut, "240 ms ahead on the boot's 2 ms period is within the floor");
        clock.set_next(1'000'000'000 + 260'000'000);
        expect(clock.due(1'000'000'000, 2'000'000).cut, "260 ms ahead on the boot's period is cut");
        clock.set_next(1'000'000'000 + 7 * 33'333'334);
        expect(!clock.due(1'000'000'000, 33'333'334).cut, "seven 30 Hz periods ahead is within eight periods");
    }
    // The fixed tick's catch-up (docs/fixed-tick.md): a wake-up on time runs one tick; a late one runs the ticks it missed and
    // keeps the next on the grid; past the cap the rest is dropped and the grid starts again from now.
    {
        galaxy::FrameDue clock;
        const std::int64_t due = 2'000'000'000;
        expect(clock.catch_up(due, due + kPeriod / 4, kPeriod, 4) == 1u, "on time: one tick");
        expect(clock.next() == due + kPeriod, "on time: the next tick one period on");
        expect(clock.catch_up(due, due + 2 * kPeriod + kPeriod / 2, kPeriod, 4) == 3u, "2.5 periods late: three ticks");
        expect(clock.next() == due + 3 * kPeriod, "the next tick stays on the grid, not one period from the wake-up");
        expect(clock.catch_up(due, due + 3 * kPeriod, kPeriod, 4) == 4u, "exactly three periods late: four ticks");
        expect(clock.next() == due + 4 * kPeriod, "and the fifth is next");
        const std::int64_t late = due + 10 * kPeriod + 7;
        expect(clock.catch_up(due, late, kPeriod, 4) == 4u, "ten periods late: the cap");
        expect(clock.next() == late + kPeriod, "past the cap the grid starts again one period from now");
        // Real time is kept: a thousand wake-ups each a third of a period late run a thousand ticks, one each.
        galaxy::FrameDue steady;
        std::int64_t next = due;
        std::uint64_t ticks = 0;
        for (int i = 0; i < 1000; ++i) {
            ticks += steady.catch_up(next, next + kPeriod / 3, kPeriod, 4);
            next = steady.next();
        }
        expect(ticks == 1000u && next == due + 1000 * kPeriod, "late wake-ups lose no time");
    }
    if (failures != 0) {
        std::printf("frame due tests FAILED\n");
        return 1;
    }
    std::printf("frame due tests passed\n");
    return 0;
}
