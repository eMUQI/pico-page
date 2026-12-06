# Verify device interaction

## Sub-features

Choose `refresh` for K2, `reading-flow` for page turns, typography and reopening, `image-sync` for image decode and sync cancellation, or `image-network` for a manually started sync on an image page. Record manual observations alongside the automatic verdict.

## How to get to it (user POV)

On Read Pico, open the synthetic test book. Press K2 in the saved reading view, or turn pages, change and restore the font size, and reopen the book. For the image modes, use the Sync panel on the test book's image page with the authorized test account.

## Driving it with device_workbench

The [workbench section](../../../../docs/development/device-diagnostics.md#工作台) of the device diagnostics guide defines the modes, the required `--metadata` and `--firmware` inputs, and the result statuses. Use the IDF Python environment and an awake device running the matching diagnostic build. Check the device first with the read-only status command, then run only the affected mode into a new output directory:

```sh
python3 tools/device_console.py --port "$device_port" status
python3 tools/device_workbench.py --port "$device_port" --firmware "$firmware_dir" \
    --metadata "$conditions_json" --output "$run_dir/$mode" --mode "$mode" --book "$test_book"
```

`refresh` starts from an idle, saved reading page and ignores `--book`. `reading-flow` needs enough pages from the start position for `--rounds` and `--turns`. `image-network` waits for the operator to start the sync by hand and ends with `end`.

An automatic pass needs both a zero exit code and `result.status == "pass"` in `run.json`. `skip` also exits with zero. Read `run.json` and the raw trace even when the command fails.

## Gotchas

These scenarios can save progress and change test-book settings. Keep the port exclusive until cleanup. Record physical button, touch, and panel observations separately from injected input and the captured canvas. Use the [KOReader sync entry](sync.md) for the client/device round trip.
