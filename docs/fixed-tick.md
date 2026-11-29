# Fixed tick: the game simulated at a fixed rate, independent of the display

Goal: the game's logic and physics run at a fixed tick rate T, chosen in the settings (120, 240 or 480 a second; 60 is
the original game), on the real-time clock. The display, the GPU and the frame rate never change what the simulation
does: the game's speed, jump heights and timings are the same at 30 fps or 1,000. Rendering is uncapped and separate.

Today (Nebula): the game steps 60 times a second; at higher refresh rates the renderer blends between the last two
steps. Nebula's audit measured 38-42 ms from input to display with VSync on, 30-34 ms off, on a 240 Hz display
(port/docs/audit-2026-11-17/F-interpolation-and-frame-unlock.md), and a game step costing about 0.65 ms of CPU.

## The loop

- **Simulation:** an accumulator on the real-time clock runs as many ticks as are due (none, one, or several after a
  slow frame, up to a cap), each advancing the game by exactly 1/T second. Input is read once per tick.
- **Rendering:** every frame is drawn at the current real time, as fast as the display and GPU allow.
  - Objects: drawn between the last two ticks at the frame's moment (interpolation, a setting: on by default). Off,
    objects show the newest tick: no extra delay, but they move in T Hz steps between frames when fps > T.
  - Camera: rotation from the newest mouse and stick input every frame (late latch), so turning shows on the next
    frame and never waits for a tick. The simulation keeps its own camera, updated each tick from the same input,
    because Mario's movement is relative to the camera: the per-frame view is the tick's camera plus the rotation
    input has added since that tick, which the next tick then takes in. The simulation never reads the per-frame view.
- **Present:** immediate flip with VSync off (tearing), mailbox as the no-tearing choice, FIFO with VSync on; the CPU
  waits for the GPU before reading input for a frame, so no frame queue builds up.
- **Later upgrade, speculative step:** each frame, copy the game state, run one tick ahead with the current input, draw
  between the real state and that tick, restore. Shows the present instead of one tick behind, using the real
  simulation; needs a whole-state snapshot, so only if the remaining tick of delay matters after measurement.

## Rules

1. **T = 60 x k, k a whole number** (120, 240, 480). Then every duration the game was authored with ("after 30 steps")
   is exactly 30 x k ticks: no rounding anywhere. T is chosen for latency and CPU cost, not to match the display.
2. **k = 1 is the original game, bit for bit.** Every converted code path reduces to the original arithmetic at k = 1
   (where a formula would not be bit-identical, e.g. `powf(f, 1.0f)`, the k = 1 path is the original expression). The
   proof is Nebula's step-hash recordings (`port/tests/replays`: the hash of every live actor after every step, 20
   galaxies): they must still match.
3. **Values keep their authored units.** Speeds stay "units per 60 Hz step", timers "60 Hz steps", factors "per 60 Hz
   step", as the game's code and data (BCSV tables, archives) say them. The conversion happens where a value is
   applied, once per tick: data and most code stay as written.
4. **The simulation is deterministic and reads no real-world clock.** Time inside the game is the tick count. That
   keeps replays exact at every k, and is what netcode needs later (rollback or server-authoritative).
5. **The clock is real time.** The tick runs on the host's clock, never the display's.

## How each kind of code converts

`tools/tick/inventory.py` finds the sites (`analysis/tick/summary.md`): 6,643 lines in 787 files. About 1,120 are
written with Nebula's `stepsOfSeconds`/`stepsOfMilliseconds`: those give 60 Hz steps (authored units, rule 3), so they
convert where they are compared (a nerve's `isStep` through `NerveUtil.cpp` centrally, a hand-kept counter at its
site), never in the helper itself: scaling both would count twice. They stay `constexpr` (many are namespace-scope
constants, fixed before the game knows k).

| Kind | Per 60 Hz step today | Per tick (k ticks per 60 Hz step) |
|---|---|---|
| Nerve timers (`MR::isStep(this, n)`, `isGreaterStep`, `calcNerveRate`...) | the nerve's step count vs n | the count counts ticks; n is compared as n x k, in `NerveUtil.cpp` for every caller. Code reading `getNerveStep()` as a number divides by k |
| Durations in seconds (`stepsOfSeconds`) | seconds x 60 | unchanged (60 Hz steps); converted where compared, as the rows above and below |
| Position from velocity (`LiveActor::movement`) | p += v | p += v / k |
| Acceleration, gravity, impulses added to a velocity | v += a | v += a / k (an impulse, a one-off change, stays whole) |
| Decay, friction (`v *= 0.9`) | x f | x f^(1/k), worked out once per value |
| Approach a target by a fraction (`x += (t - x) * 0.1`) | fraction f | 1 - (1 - f)^(1/k) |
| Hand-kept counters (`mTimer++`, `> 30`) | counts steps | counts ticks with limits x k, or counts time |
| Animation (`J3DFrameCtrl`, rates) | frame += rate | frame += rate / k |
| A chance each step (`MR::isHalfProbability`) | p per step | drawn once per 60 Hz step (on ticks divisible by k), so the random sequence and its odds are unchanged |
| An explicit 60 in arithmetic | 60 | T |
| Collision | one check per step | one per tick: finer, so less tunnelling; never worse |

A site that cannot be made rate-independent, or whose result drifts at high k (float precision: millions of tiny
additions), is recorded in `records/bugs.tsv` (`precision`, `limit`) with what it does.

## How we know a subsystem is converted

1. **k = 1:** the step-hash recordings match, every step of all 20 (`port/tools/gate/replays_software.py`,
   `port/tools/verify/step_hash.py`). They run as a code mod, so on a test build with mods (the same game code);
   later also a step-hash hook in the single executable's test build.
2. **k > 1:** scripted input plays at 60 Hz and at T compared at the same moments in real time (every k-th tick against
   every step): positions, velocities, nerve changes, jump heights, timer lengths, camera paths, within tolerances
   written per subsystem. A difference is either a missed conversion (fixed) or a ledger row.
3. Until a subsystem passes, the game stays at k = 1 for players; higher rates unlock when all of it passes.

## Order

0. The loop: the host steps the game at T on the real-time clock (accumulator) with k passed to the game, input read
   per tick, rendering per frame from the newest tick (interpolation and the per-frame camera come in step 7).
   Everything unconverted runs k times too fast: the visible to-do list. k = 1 stays the default.
1. Central helpers: `NerveUtil.cpp`, `LiveActor::movement`, the velocity helpers (`ActorMovementUtil.cpp`), animation
   frame control, NebulaFrameClock. Converts a large share of every subsystem's sites at once.
2. Player (Mario): the most hand-written physics (224 counters, 71 decays, 291 velocity sites).
3. Camera.
4. Enemy, MapObj, Boss, NPC, Ride, Map.
5. Screen and layouts (2D timers and animations), effects and particles, demos.
6. Sound timing that counts steps (the mixer itself already runs on its own real-time clock).
7. Rendering: interpolation between ticks (on/off), the per-frame camera, present modes and the GPU wait.
8. Later: the speculative step, if measurement says the remaining tick of delay matters.

## Status

| Part | State |
|---|---|
| Tick rate setting | `config.ini tick_rate` (60, 120, 240, 480), read once at start: `galaxy/game_step.h` (`game_steps_per_second()`, `game_step_ns()`), every former 60-a-second constant in the host and renderer reads it; the game gets k in `NebulaHostServices.tick_multiplier` (`NebulaFrameClock::tickMultiplier()`). Default 60 |
| Nerve timers | `Spine` counts ticks; `getNerveStep()` is the authored step (ticks / k, rounded down), `getNerveTick()` the count. `isStep`, `isIntervalStep`, `setNerveAtStep`, `calcNerveRate` and the eased values compare ticks with steps x k (`Game/System/NebulaTick.hpp`) in all four families (NerveExecutor, LiveActor, LayoutActor, MultiSceneActor) and `MapPartsFunction`; the 60 sites that tested `getNerveStep() == n` or `% n == m` themselves test the tick |
| Position from velocity | `LiveActor::updateBinder`: a tick moves velocity / k |
| Steering, gravity, friction | `ActorMovementUtil.cpp`: the accelerations added every step (`addVelocityToGravity`, the move-to/away/clockwise/keep-height helpers, the collision normal) add / k; `attenuateVelocity` and `attenuateVelocityExceptDirection` apply f^(1/k). Impulses (`addVelocityJump`, `setVelocity*`, pushes) stay whole |
| Animation | `FrameCtrl::update` (models, skeletal animation, layouts): frame += rate / k |
| Step ticks | `NebulaFrameClock::beginTick` counts the world's ticks (`GameSystem::update`, a world step); `NebulaTick::isStepTick()` is true on the tick that begins each authored step (every tick at k = 1) |
| Mario (first pass) | `MarioActor::movement` and `updateBehavior`: the tick's movement is compared with the velocity as a per-step amount (x k), so a push is what moved Mario besides his velocity (without this, every tick saw half his speed as a push against him and cut his walk speed); pulling him back by half a push moves the tick's share. Jump gravity adds / k. Walk speed's blend toward its target and the braking while turning take the k-th root. The turn is an angle per step: / k, as is the 22.5 degree fallback; the 0.1 cap on bee wall-walk turning and the second branch's blend take the approach form. Timers: 119 countdown statements (`mXTimer--`) and 37 count-up timers (`mXTimer++`, a state's `mTimer`, frame counts) advance on step ticks only; compound countdowns (`if (--mPressTimer == 30)`) decrement and test on step ticks; 17 exact-value checks that mark a moment (`mTimer == mFlipTimer1`, `mSinkTimer == 1`) test on step ticks. Event counts (coins, hits, polygons), phase indices (`mStep`, `mClimbStep`) and level checks (`mJetTimer == 0`: not jetting; a countdown's `== 0`: expired) are left as written |
| Mario, measured | a scripted play in HoneyBeeKingdomGalaxy (walk 2 s, stop, jump, run and jump, turn twice), Mario's position every 5 steps at k = 2 against k = 1 in real time: walking 900 units ends 12 units apart, top speed 12.99 against 12.99, braking curve the same, jump height 237 against 241 (2 %), turns within a few units; the largest gap, 65 units, follows a landing where k = 1 slides a few units further |
| Camera | `CameraViewInterpolator`: the view's easing (30 % a step) and the field of view's (10 %) take the approach form; a camera change's interpolation keeps its length in ticks (x k) with each tick's blend in the approach form; the target's last move is per authored step everywhere (`CameraTargetMtx` now measures it x k, as the actor and player targets already give it), and the view follows a tick's share of it. `CameraFollow`: the round turn (D-pad) and the automatic turn behind Mario are angles per step (/ k), the pitch speed's 0.99 decays per tick, the pitch spring and the distance and pitch limits take the approach form. `CameraHeightArrange` (vertical pan): the offset's ramp and the 5 % easing take the approach form. `CameraDirector`: the first-person blend counts ticks against lengths x k; the start camera's 30 steps count on step ticks. The camera's other timers follow the rule above |
| Catch-up | `FrameDue::catch_up`: after the wait for a tick, every tick due on the real-time clock runs (1, or more after a late wake-up, at most 2k + 2), and the next stays on the tick grid; the game runs them (`GameSystem::frameLoop`, through `frame_wait_ticks`, API 165) and draws once. Deterministic test runs keep one tick a frame. The boot's short frames are not ticks |
| Latency | `low_latency` (config.ini, default on): before the game reads input for a frame, the host waits until the render thread has taken and submitted every frame and the GPU has finished them (`render_api.h wait_until_caught_up`, at most a tick; the catch-up runs what the wait took), so no frame waits behind another: the queue NVIDIA Reflex and AMD Anti-Lag empty, on every GPU. Off while in-between pictures are on (their clock paces the frames). `allow_tearing` (default on): VSync off presents IMMEDIATE (each frame at once, the lowest latency), else MAILBOX |
| Everything else | runs k times too fast at k > 1: the rest of Mario (swimming, sliding, special modes are converted only where the timers above are; their speeds and blends are not), hand-kept counters elsewhere, the camera, effects, sound timing (order above) |
