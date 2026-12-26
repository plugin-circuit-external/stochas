# Stochas

WCLAP of [Stochas](https://github.com/surge-synthesizer/stochas) 1.4.0 by Andrew Shakinovsky and the Surge Synth Team (GPL-3.0-or-later).
Not an official build.

Build: `scripts/build-port.sh ../stochas` in `circuit-forge`.

## Notes

Stochas makes notes, no audio, so its notes were compared with those of the unchanged original, both built natively: 14 scenarios (start, stop,
start in the middle of a bar, loop and jump back, tempo changes, a transport without tempo, incoming notes and mapped ones, a pattern changed and a
state loaded while playing, …) with 6 patterns, at 44.1 to 192 kHz, in blocks of 1, 64, 128 and 1000. All 1344 lists of notes are the same, and so
are the saved states. No note hangs.

## What was changed

- The silent stereo output is left out, Stochas only makes notes.
- The editor runs in the page with a processor of its own and sends the parts of the pattern that were edited. `wclap/sync.h` describes it.
- Files (notes, patch, groove) are picked and downloaded by the browser.
- While the host stops the audio, the module does what the editor asks for without it, such as switching the recording on.
- The audio thread allocates no memory: the lists of mapped notes and the MIDI buffers are kept.
- The parameters have the CLAP ids that Stochas's own CLAP gives them.
- Values out of range in a state or a file are limited. A MIDI file with a time base below 4 is refused, it divided by zero.
- A key that was passed on gets its note off, also if it is released while Stochas filters incoming notes: below beat 0 everything is passed on.
  If the host stops below beat 0, the sounding notes end. In the original these notes hang.
- A note off never comes before its own note on. In the original it can when the same note starts again while the first is still waiting
  (humanised or very short notes), and that note hangs.
- A state with more MIDI mappings than Stochas has room for keeps the first 100.
- Three small icons are drawn anew, because the source of the original's isn't known.
- The font is DejaVu Sans, the original takes the system's.

## What to know

- Stochas needs a host that sends its notes on to an instrument, and a playing transport.
- The settings (the tab "Settings") belong to the plugin, not to the state. They are kept for the next session if the host gives the plugin a folder.
- The colour scheme "Custom" shows the default colours: the file with the user's colours can't be reached from the page.
- What only the standalone version has is left out (own tempo, MIDI clock).
- Edits made before the host first starts the plugin are replaced by the plugin's state.
- A note whose play button is held ends about a second after the page is closed.
- As in the original: two or more chain sources of one cell swap their order with every saved state, which changes nothing in the playing.
- As in the original, nothing plays if the host processes single samples (blocks of 1).
- Not tested: in a DAW and in openDAW.
