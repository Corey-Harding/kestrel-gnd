# AnalogAscention's engine

The analog 5.8 GHz receiver's engine from [AnalogAscention](https://github.com/abdukir/AnalogAscention)
(GPL-3.0-or-later, `LICENSE`), at commit 3f592df (2026-12-12, release v0.1.0-beta8, its `main`): `engine/aa_engine.{c,h}`,
`engine/ardsp.{c,h}` as committed (its `frame_v3.inc` is not taken: `ardsp.c` has it spliced in, and at this commit
`ardsp.c` is the newer of the two - the colour gate's strong-signal thresholds are only in `ardsp.c`), the DMA stream's
stage 1 (`engine/frame_dma.inc`, `dma_wide.inc`, `dma_audio.inc`, `dma_l45.inc`, which `ardsp.c` includes, and
`engine/dma_tl.{c,h}`, `dma_tl4.{c,h}`, `dma_l5.h`), the fast decoder (`engine/aa_fast.{c,h}`, `engine/aaf.{c,h}`),
`engine/aa_latdbg.{c,h}`, `engine/aa_rxlog.{c,h}` and `engine/arlink_uapi.h` (ar_libre's driver interface, unchanged).
They are built as its Makefile builds them: `-O3 -ffast-math`, `aaf.c` without `-ffast-math` (its reference arithmetic
models the CPU's half-precision floats exactly).

Since v0.1.0-beta4 (the copy before, at 90c63e0), as its `CHANGELOG.md` has it:
- the fast decoder: STREAM mode 59 (Sample path DMA with antenna diversity, radio image `analogascention-dmadiv.img`)
  decoded on one thread as the frames are read - AnalogAscention measured the whole receiver at 57 to 66 % of the
  box's 400 % CPU instead of 336 to 338 % for the classic decoder, a field ready 4.4 ms after its last row instead of
  5.5. The classic decoder still decodes the other stream modes (the CPU path of `analogascention.img`, the narrow
  filter); `AA_DECODER=classic` in the environment gives it for mode 59 too;
- the DMA stream variants of the radio image (mode 43, 16 MHz of antenna A: `-dmawide`; mode 59 with diversity:
  `-dmadiv`), the sample path chosen with `aa_config_t.sample_path` (1 = DMA; on a radio image without it the CPU path);
- the colour gate's second pair of thresholds on a strong signal (by CapnBry), faster recovery after a channel change
  or pit mode, the gain control fed the right antenna's amplitude;
- the FM sound subcarrier (`aa_set_audio`, off by default; kestrel-gnd does not call it), the radio's temperature
  (`aa_radio_temp_c`), the thermal cap (`aa_set_cpu_capped`), more `aa_status_t` fields at its end.
The API only grew: nothing kestrel-gnd called changed.

Not taken: its copy of ar_libre's client library (`engine/arlink.c`). The engine runs on the client kestrel-gnd
already links (ar_libre's `libar8030_client`), which has the three calls AnalogAscention added to its copy
(`arlink_post`, `arlink_set_heartbeat`, `arlink_devfd`) from ar_libre's `analog-native` branch on. `arlink.h` here is
that library's header. The engine calls no other function of it than before. (Its copy's change since beta4 - its
timed waits on the monotonic clock instead of the wall clock - is that library's business, not the engine's.)

Not changed for kestrel-gnd: the files are AnalogAscention's as they are. What kestrel-gnd needs (HD and analog in
one process) is AnalogAscention's own now: each `aa_start()` starts from scratch (queue, sequence counters, threads,
counters, gain, search, the receive filter, the AFC and the narrow filter's AUTO), `aa_stop()` closes the sample
socket (without that, arlink.ko stays in use and the radio cannot be reloaded for HD), frees the demodulator, joins
each thread once and may be called again, and a start that fails after connecting lets the radio go (see
`aa_engine.h`). AnalogAscention tests it with `engine/tests/restart_test.c` (`make apptest`).

kestrel-gnd's side is `analog/` (the receiver: the radio switch, the engine, its fields to the renderer) and
`system/gnd/analog.hpp` (the part the HUD sees).
