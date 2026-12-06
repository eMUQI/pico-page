# Resume an EPUB with KOReader

## Sub-features

Check a remote position, confirm a precise jump, save the displayed position, confirm an upload, and resume in KOReader. Use the same original EPUB bytes on both ends. Cover an unavailable or unsupported position when the change affects refusal behavior.

## How to get to it (user POV)

Configure the shared test account under Settings → KOReader sync. With the EPUB open on Read Pico, tap the middle of the page and choose Sync → Check remote position. Confirm Jump here to adopt a precise candidate. Use Upload this device's position and its confirmation to send a saved local position. Follow the [reader guide](../../../../docs/user/runtime.md#与-koreader-接续位置) for the on-screen labels.

## Driving it with the sync tools

Prepare the pinned fonts and configure the Debug host build as in the [test guide](../../../../tests/README.md). The host regressions cover mapping, synchronization state, and app actions. CTest also runs the required sync setup fixture.

```sh
cmake --build build/host --target sync_test app_test --parallel 4
ctest --test-dir build/host -N -R '^(sync|app_sync)$'
ctest --test-dir build/host -R '^(sync|app_sync)$' --no-tests=error --output-on-failure
```

For XPointer mapping against the pinned CREngine and an official macOS ARM64 KOReader round trip over loopback, follow the prerequisites in the [sync runtime guide](../../../../docs/development/sync-runtime.md#真实引擎对照与复现). Prepare the unchanged [public sample](../../../../tests/README.md#公开-epub-样本) before running the client command.

```sh
python3 tools/check_koreader_mapping.py
python3 tools/check_koreader_client.py --book .local/public-books/lu-xun-aq-25332.epub
```

The client tool uses an isolated `KO_HOME`, a one-time account and loopback HTTP. The first official artifact download requires `gh` authentication. Check the exit code and `result.json` under `.local/koreader-client-runs/` for matching XPointer and text after the pull and client restart.

For authorized Read Pico acceptance, use the same original book and HTTPS test account on Read Pico and KOReader, with different font sizes. Upload a known passage from KOReader. Follow the device UI to check it and confirm the jump, then verify the visible text and saved source anchor. Read across a chapter and backtrack once. For the return trip, confirm the device upload and compare the service readback and the passage KOReader actually resumes. Record the EPUB digest, firmware and client versions, positions, and observations for the applicable [SYNC cases](../../../../docs/development/acceptance.md#koreader-与网络).

## Gotchas

Compare source anchors and text across layouts. After upload or an ambiguous cancellation, recheck the actual remote position before attempting another upload. Some services retain the higher progress even after a successful response. Engine comparison, local client interoperability, and the Read Pico/KOReader HTTPS round trip each provide distinct evidence. Keep account credentials out of run notes and captures.
