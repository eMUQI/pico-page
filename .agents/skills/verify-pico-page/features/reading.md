# Open, turn, and resume a book on host

## Sub-features

Open an EPUB from the library, turn a page across a chapter, force a full refresh, save, and resume in a new process. Capture any screen for a UI change.

## How to get to it (user POV)

Tap the book in the library. Press K3 to advance and K2 to refresh the current page. Put the reader to sleep to commit progress. Relaunch and tap Continue Reading.

## Driving it with the headless reader

The `host_reading` CTest runs this journey through the real `pico_page` binary and a fresh card. It asserts the frame log, compares the captures and checks the saved source anchor across the relaunch. Prepare fonts and the Debug build as in the [test guide](../../../../tests/README.md).

```sh
cmake --build build/host --target pico_page --parallel 4
ctest --test-dir build/host -R '^host_reading$' --no-tests=error --output-on-failure
```

Look at the captures in `build/host/host-reading/` together with `result.json`, and copy the directory into the run's evidence directory. For shared-core changes, also run the affected registered CTest entries.

## Capture a UI screen

For a UI change, write a script with the [headless commands](../../../../tools/host/README.md#脚本与截图) that reaches the changed screen and captures it with an absolute output path. Run it against a dedicated copy of a card, never a personal library:

```sh
build/host/pico_page --card "$card" --headless --script "$run_dir/ui.script"
```

Render the same script before and after the change and compare the captures. Wipe old captures first so no stale screen is reported.

## Gotchas

`host_reading` taps the first row of a one-book list view. When the library layout changes, update the coordinate in `tests/host_reading_check.py` from the new `library.bmp`. Host bitmaps establish rendered output only. Check waveforms, touch, ghosting, and power on authorized hardware.
