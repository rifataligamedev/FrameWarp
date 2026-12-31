# Software warp (games without Streamline, and GPUs without Reflex 2)

NVIDIA's Frame Warp (`nvngx_latewarp.dll`) only runs on RTX cards, and a game has to hand its camera and depth to
Streamline for FrameWarp to see them. For everything else — a game that does not use Streamline, or a GPU that
cannot run the runtime — there is the add-on's own **Games without Streamline** path: it reads the mouse as the game
reads it, learns how far the view turns for a mouse count, and warps the game's own frame with a compute shader.
No RTX card and no Streamline are needed.

## What the fallback path does

- **Software warp** (`src/shaderwarp.*`, `src/shaderwarp_shader.inl`): a compute shader that takes the same inputs
  as the NVIDIA runtime (picture, depth, the two cameras, the HUD picture and mask) and writes the same output:
  depth-based reprojection, or a single-step ray map when the camera only turned on the spot, with the HUD laid
  back on with the same formula:
  `out = with_hud + (warped - here) * (1 - hud alpha)`.
- **Learning the turn per mouse count** (`TurnAutoCalibrate`, on by default): the guess `TurnDegreesPerCount`
  differs for every game and every mouse setting, so each presented frame is reduced on the card to a 128 × 72
  grid of brightness values. A frame is measured against the oldest recent frame (up to 32 kept, about a second at
  30 fps) whose mouse totals differ by a baseline that, at the current guess, predicts a turn of 0.30° to 3.00°.
  Measuring over a baseline of several frames — instead of one frame against the previous one, where a 30 fps
  step is often only a fraction of a cell — is what makes the measurement accurate. The middle half of the last 49
  measurements must be tight before it counts; the value in use then moves towards it by at most 18% at a time,
  so a rough first guess settles in about half a second of turning. The measured value is saved to the ini.
  Dragging the turn slider switches auto-calibration off.
  Until the ring agrees and the value in use is within 6% of it, the fallback does not warp at all: the game's
  frames are shown as they are (and no extra frames are shown), while the pictures keep being taken and measured.
  The log says where that stands: every 5 s a line with the captures, pairs tried, measurements accepted and
  rejected, and once the ring holds 49, a line with its quarter, middle and three-quarter values and how wide the
  middle half is against the middle (it must be under 30%). Each accepted measurement is logged for the first six
  and then every twentieth (counts, the turn the picture showed, the fit and how much of it stayed in view).
- **Holding the HUD still** (`HoldHudAuto`, on by default): the fallback has no HUD-free picture, so the HUD is
  found by what it does, not by what it is. While the view turns (by at least 0.20° since the previous frame),
  the newest frame is compared with the one before it at the same pixel: pixels that stayed (no channel moved by
  more than 2 levels of 255) are marked, plus one pixel of margin around them. The whole body of an opaque HUD
  stays, so it is marked. A mark is kept for up to 1 s while the view barely turns (frames further apart than
  150 ms are never compared). It is only used once auto-calibration has settled (its ring agrees and the value in
  use is within 6% of the measured target), because a wrong camera step could make the turn check pass when it
  should not.
- **What the shader warp does with the mark**: the game's own frame is both the picture to warp and the picture
  with the HUD, and the mark is the HUD alpha. Where the mark is set, the output is the game's own pixel,
  untouched. Elsewhere the bicubic resample leaves marked texels out and scales the remaining weights to sum to
  one, so no HUD colour is ever sampled. A background pixel whose source lies in the mark keeps the game's own
  pixel at its own place — the same one-frame-old hole NVIDIA's runtime leaves. Nothing behind the HUD is
  invented, and there is no cleaned copy that could go stale: the picture is always the current frame.
- **Extra frames** (`ExtraFps`): extra frames are the game's newest frame shown again, aimed where the mouse points
  between presents. They warp that same frame with the same HUD and the same mark, so the HUD stays still and no
  second HUD picture is made. In the fallback they wait for the same trusted measurement as the warp itself; a
  frozen frame or the menu's look is not held back. The layer paces itself to the screen: it reads the desktop
  compositor's timing (`DwmGetCompositionTimingInfo`: `qpcRefreshPeriod`, `qpcVBlank`) and hands each picture
  over just after a refresh boundary, a whole number of refreshes after the one before (the Extra frames value
  rounded up to whole refreshes, a shortfall of at most half a millisecond or an eighth of a refresh counting as
  rounding). If the compositor gives no usable timing, the layer keeps its free-running timer. Every 5 s the log's
  `Frame Warp slots:` line gives the refresh period, the pacing, how far after its boundary each picture was
  handed over (least, average, most), how many were a refresh or more late, how often the layer's thread was held
  up past its boundary, and how far after a refresh boundary the game's own presents come. The pacing arithmetic
  is checked offline (`tests/refresh_slot_tests.h`) and was measured in a recorded 60 Hz session: over 29
  windows (6,500 extra pictures), pictures were handed over 0.29 to 0.50 ms after their refresh boundary on
  average window by window (worst single hand-over 13.1 ms), none was a refresh or more late, and the layer's
  thread was held up past its boundary twice in the whole session.

## Taking the mouse's raw input over (games that read it in batches)

ULTRAKILL does not hand its frames to Streamline and reads the mouse, like other Unity games, through
`GetRawInputBuffer`: its window's procedure reads the report a `WM_INPUT` message carries with `GetRawInputData`,
then empties whatever else is pending in one batch. How late that read falls decides how far the mouse is ahead of
the frame, and so how far to warp it.

- **Who reads.** At startup the add-on hooks `GetRawInputData`, `GetRawInputBuffer` and `RegisterRawInputDevices` in
  the game's exe and, for the DLLs next to it, in `UnityPlayer.dll` (and any other input DLL of the game). It counts
  the readers it finds: a module reading in batches (its own single-report reads are part of that one reader), or a
  module reading single reports. Only when that is one reader does it take the mouse's registration over; one batch
  reader plus another reader, or several batch readers, leave the game's own registration and batches alone (the
  batches are then only counted for the guessed camera).
- **What the game sees.** With the registration taken over, mouse reports arrive at a message-only window of the
  add-on's. Each report is kept, and the game's window is sent a `WM_INPUT` message carrying a made-up handle, as
  for a game that reads one report at a time. Unity's window procedure reads that report through
  `GetRawInputData` (served from the kept reports), then calls `GetRawInputBuffer`; the add-on fills that batch from
  the kept reports not yet handed out, with the same 48-byte mouse records the system would write (the real mouse
  device, foreground or sink as the posted message says), so the game reads the same reports in the same order and
  the add-on knows which report each read ended at. `GetRawInputBuffer` keeps the system's rules: nothing pending is
  0 with size 0, a null size or wrong header size is an invalid parameter, a buffer too small for one record is
  `ERROR_INSUFFICIENT_BUFFER` with nothing taken, and on success the size is the caller's again.
- **The frame's base.** The frame presented now was simulated from the reports the game had been handed by the
  present before (the game reads one frame ahead of the one on screen). The warp therefore counts the mouse from
  the report the game had been handed at the previous present, not from what had only arrived by then, up to the
  newest report that has arrived. If nothing was handed out between the two presents before, the first read after
  the previous present is taken for the frame's; if there is none, the frame's own read is not known and the mouse
  turns that frame not at all. Until auto-calibration is trusted the warp is withheld as before, so a base that
  did not match shows up as calibration not settling, not as a bad warp.
- **In the log.** `the game reads the mouse's reports on thread N` (single or in a batch, with the present's
  thread), `the game registered for the mouse's raw input ... and is handed back in batches as the game reads it`,
  the first twelve presents' `mouse base: present ...` lines (the game's read so far, the base, when and on which
  thread it was handed out, the presents before, reads since), and every 5 s `mouse reads: a batch reader whose
  mouse the add-on holds ...` with how often the base was the previous present's read, the first after it, or not
  known.

## Limits, stated plainly

- HUD parts that are see-through or anti-aliased over a moving scene do not stay unchanged, so they are not marked
  (the one-pixel margin takes in the rim next to an opaque part). Animated counters and HUD elements that move
  with the view (crosshair spread, damage numbers) change and are not held.
- Scene pixels that look the same in both frames (flat sky, edges that run along the motion) are marked too. That
  is harmless: a turn does not visibly change them.
- The un-warped strip beside the HUD is one frame old, as with NVIDIA's runtime.
- The mark is only given to the add-on's shader warp; NVIDIA's runtime expects a HUD-free picture, which this path
  does not have.
- Pixels the warp exposes at the screen edge keep the nearest edge colour, or are smeared along the motion if
  **Edge blur** is set. Moving objects ghost, as they do with NVIDIA's runtime.
- The fallback needs the game to turn the view with the mouse and draws the HUD in the same place from frame to
  frame (ULTRAKILL's HUD does; a HUD that slides in or bounces does not hold).
- The warp is only written for swap chains in `R8G8B8A8` (UNORM or sRGB), `B8G8R8A8` (UNORM or sRGB), `R10G10B10A2`
  or `R16G16B16A16_FLOAT`. Another format is not warped: the frame is shown as it is, and `Frame Warp: the swap
  chain's format <n> is not one the warp is written to here; no warp` is logged once.
- A `B8G8R8A8` (BGRA) swap chain is not written by the warp's compute passes directly (they hold RGBA pictures):
  two small bridge passes carry the buffer's texels into and out of the add-on's RGBA pictures, texel for texel
  (a compute pass that reads the buffer, a graphics pass that draws the picture into it). Their views are made as
  plain UNORM, so an sRGB buffer's stored values pass through unchanged. This has been tested on WARP offline only
  (`test_bgra_back_buffer` in `tests/cal_tests.h`); it has not yet been seen in a real game. If the bridge passes
  cannot be made, `Frame Warp: no warp: the passes that carry a BGRA back buffer across to our pictures could not
  be made` is logged once and the frame is shown as it is.

## Checking the build

### With GitHub Actions (no tools needed on your PC)

`.github/workflows/build.yml` builds the add-on on a GitHub-hosted Windows runner, where Visual Studio is already
installed, and runs the offline tests. After pushing the project to GitHub:

1. Open the repository on GitHub → **Actions** → **Build add-on** → wait for the run to finish.
2. Download **FrameWarp-addon64** from the run's **Artifacts** section (a ZIP containing `FrameWarp.addon64`).
3. Copy `FrameWarp.addon64` next to the game's executable as usual and start the game.
4. If the build fails, open the failed step's log; that is the compiler's message.

### On a Windows PC with Visual Studio 2022 and the C++ workload

1. Run `build.bat`, then `tests\run.bat`.
2. Copy `build\FrameWarp.addon64` next to the game's executable and start the game.

### In either case

Look in `ReShade.log` for one of:
   - `Frame Warp: NGX initialised for the add-on` — NVIDIA's runtime was used (RTX card),
   - `Frame Warp: shader warp ready (compute shader; no NVIDIA runtime needed)` — the replacement is in use,
   - `Frame Warp: neither NVIDIA's runtime nor the shader warp is usable here: ...` — with the reason.

While playing, the log also shows the measured turn (`turn per mouse count measured from the picture: ...`) and,
once, `holding the HUD still: marked by what stayed while the world moved`.

The offline tests that cover this path run on D3D12 WARP (no GPU needed), in `tests/cal_tests.h` and
`tests/hold.h`: the calibration on turning scenes, the exact composite formula, the mark rule and its keep/expiry,
the renormalised bicubic over unmarked texels, and the plain formula without the flag (which does smear HUD colour).
Pictures are ordered by capture count, not by the game's frame index: the fallback presents every frame with the
same index (0xFFFFFFFF), and a test drives the calibration that way to make sure it still pairs and settles.

## Notes from reflex2-warp-lab (chasmlol/reflex2-warp-lab, read 2026-12-24)

Findings worth remembering — the runtime itself is RTX-only (Turing+), so nothing here changes what runs on a
1050 Ti; these are behaviours the shader warp mirrors:

- **Edge fill**: NVIDIA's runtime does not stretch or in-paint uncovered pixels. It leaves the *unwarped*
  pixel at that screen position, and randomly dithers back to the unwarped picture near the hole edge
  (blue noise) so the boundary fades instead of cutting a hard line. Our edge-blur smear is a cosmetic
  alternative; a dithered unwarped-pixel fill is the closer match.
- **Wrapper shape**: their NGX wrapper is the minimal contract — no throwaway `IsRenderedFrame=1` call,
  `MotionVectors`/`FrameID` accepted but ignored by the kernels, and the camera can be fed through a
  128-byte GPU `MatrixBuffer` read at execution time (write it just before submit). Our wrapper already
  matches that contract; no change needed.
- **No history, no motion vectors**: the runtime keeps no earlier frames and reads no motion vectors, so
  revealed areas never get real content from prior frames and moving objects warp as if static. The
  HUD-holding path's marked-source rule follows the same choice: the game's pixel for a frame, not invention.
