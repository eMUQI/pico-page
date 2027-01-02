# Pico Page

[简体中文](README.md) · **English**

**Read your own books. Pick up where you left off.**

Pico Page is open-source firmware for the [Read Pico](https://dot.mindreset.tech/docs/read_0), a 4.7-inch e-paper reader. Copy EPUB and TXT files to a microSD card to read offline. You can also sync your place in an EPUB with KOReader.

[Website](https://picopage.wulu.zone/en/) · [Install Pico Page](https://picopage.wulu.zone/en/install/) · [User guide](https://picopage.wulu.zone/en/docs/) · [Changelog](https://picopage.wulu.zone/en/changelog/) · [Repository docs (Chinese)](docs/README.md)

<p align="center">
  <a href="docs/images/readme-device-gallery-en.webp">
    <img src="docs/images/readme-device-gallery-en.webp" width="880" alt="Four white Read Pico devices showing the library, a full-screen EPUB page, a font size preview, and a comparison of local and KOReader reading positions">
  </a>
</p>
<p align="center">Library · Full-screen reading · Font size preview · KOReader sync<br>These images combine a Read Pico product photo with screens rendered by the desktop reader. The sync screen uses sample data.</p>

> [!NOTE]
> Pico Page runs only on the Read Pico. See the [changelog](https://picopage.wulu.zone/en/changelog/) for details on each release.

## Features

- **Read offline.** Browse the table of contents, follow internal links, and zoom in on illustrations. See [supported formats and limitations](https://picopage.wulu.zone/en/docs/#limits).
- **Organize your library.** Move, rename, or delete books on the device. Your progress and bookmarks follow a book when you move or rename it. Pico Page stores books, fonts, settings, and reading history as ordinary files on the card.
- **Preview layout changes.** Try different fonts, weights, sizes, and margins, then save a layout for each book. By default, Pico Page opens books in full screen and respects basic CSS in EPUB files. Switch to **Uniform layout** to set line spacing, paragraph spacing, and first-line indentation.
- **Control screen refreshes.** Choose **Clear**, **Balanced**, or **Fast**. Hold `K2` on any interactive screen for a full refresh, even if you've reassigned the short press.
- **Choose your interface language.** Pico Page supports English, Simplified Chinese, Traditional Chinese, and Vietnamese.
- **[Sync with KOReader](https://picopage.wulu.zone/en/docs/#sync).** Use identical copies of the original EPUB and the same KOSync server and account on both readers. Pico Page can take you to the same passage even when page numbers differ. If it can't find an exact match, it won't guess from a percentage. Checking for progress never changes your page or overwrites the remote position. You confirm each jump or upload. Bookmarks stay local.
- **Transfer books.** Copy files with a card reader or USB cable. You can also upload books over your local Wi-Fi network or the Read Pico's hotspot.
- **Look up words offline.** Install a [StarDict dictionary](https://picopage.wulu.zone/en/docs/#dictionaries), then press and hold a word to see its definition.
- **Customize the sleep screen.** Show the book cover, keep the current page visible, or choose a simple screensaver. You can also cycle through your own images or overlay a transparent PNG on the current screen.

## Get started

You'll need a Read Pico, a FAT32-formatted microSD (TF) card, a USB data cable, and a computer running Chrome or Edge.

> [!WARNING]
> Installation erases the device's internal flash, including the existing firmware, partition table, and internal settings. Files on the microSD card are unaffected. Before you install or reinstall Pico Page, read the recovery instructions on the installation page and back up any data you want to keep.

1. Open the [web installer](https://picopage.wulu.zone/en/install/) and follow the prompts to connect your Read Pico and install the firmware.
2. Use a card reader or connect the Read Pico to your computer over USB. For USB file transfer, tap **Transfer** in the library, then **Start USB transfer**.
3. Copy books to `Books/` and fonts to `Fonts/` at the root of the card. If you read Chinese, [download a font with broader coverage](https://picopage.wulu.zone/en/#fonts). The built-in font covers only 3,500 common Chinese characters. Missing characters appear as boxes.
4. Safely eject the card on your computer. If you used a card reader, reinsert the card and restart the Read Pico. If you used USB file transfer, exit transfer mode on the device and confirm the restart.
5. To use a font you added, open a book, tap the center of the page, and choose **Layout**. Select the font, then tap **Apply to this book** or **Set as default**.

```text
microSD card/
├── Books/          EPUB and TXT files, optionally in subfolders
├── Fonts/          TTF and OTF fonts
├── LockScreens/    PNG and JPEG sleep screens (optional)
└── Dictionaries/   StarDict dictionaries (optional)
```

The Read Pico doesn't support hot-swapping. Restart it after you insert or remove the card. When you [move or back up a book](https://picopage.wulu.zone/en/docs/#files) on your computer, keep its `.picopage/` folder alongside it. For example, copy `Voyage.epub` and `Voyage.epub.picopage/` together to preserve your progress, bookmarks, and layout settings.

By default, `K1` and `K3` turn pages and `K2` refreshes the entire screen. Press the power button to put the reader to sleep or wake it up. Hold it to open the power menu.

See the user guide for [touch controls](https://picopage.wulu.zone/en/docs/#controls) and [firmware updates](https://picopage.wulu.zone/en/docs/#update). For offline help, open **Settings → Help** on the device. The repository also includes a [detailed guide](docs/user/runtime.md) and [technical notes on KOSync](docs/development/sync-runtime.md) in Chinese.

## Development

The firmware and desktop reader share a C++ reading engine. The [architecture guide](docs/development/architecture.md) and other development docs are in Chinese.

| Directory | Contents |
|---|---|
| `firmware/` | ESP-IDF project, shared reading components, and Read Pico hardware support |
| `tools/` | Desktop reader, build scripts, and diagnostic tools |
| `tests/` | Regression tests and fixtures |
| `web/` | Pico Page website |
| `docs/` | User guides, configuration examples, design decisions, and verification records |

### Build the firmware

Use **ESP-IDF v6.1**, Python 3.11 or later, and Git. Run these commands from the repository root.

```sh
python3 tools/setup_fonts.py
sh tools/build_firmware.sh
```

The scripts use your existing toolchain. On the first run, they download pinned versions of the fonts, FreeType, and the Read Pico board support package (BSP). The build produces `firmware/build/pico_page_ota7.bin` without flashing the device.

See the [firmware development guide](firmware/README.md) for dependencies, the partition table, and flashing instructions. Check the partition layout on the target device before flashing. Never reuse flash offsets from a previous installation.

### Run the desktop reader and contribute

- Run `sh tools/run_host.sh` to launch the [desktop reader](tools/host/README.md).
- Before submitting changes, read the [contributing guide](.github/CONTRIBUTING.md). Run the relevant [tests](tests/README.md) and follow the [acceptance checklist](docs/development/acceptance.md). You still need to verify hardware behavior on a Read Pico, even if the firmware builds and all desktop tests pass.
- To [report a bug](https://github.com/eMUQI/pico-page/issues), include the firmware version, steps to reproduce, what you expected, and what happened. Review logs for sensitive data before sharing them. Keep credentials, personal EPUBs, and full flash backups private.
- See the [design decisions](docs/planning/decisions.md) and [roadmap](docs/planning/roadmap.md) for the project's scope and plans.

## Acknowledgments

Thanks to MindReset for the Read Pico hardware and [BSP](https://github.com/MindReset/read_pico_firmware), to the [ESP-IDF](https://github.com/espressif/esp-idf) and epdiy contributors, and to the projects behind document parsing, font rendering, and image decoding. The public work of the KOReader, CREngine, and CrossPoint teams also informed the design. The [dependency review](docs/development/dependency-review.md) lists the components Pico Page uses and the changes made to them.

## License

Pico Page is licensed under [GPL-3.0-or-later](LICENSE) with additional permission to link against ESP-IDF's binary-only libraries. Commercial use is allowed. If you distribute the firmware or a modified version, you must provide the complete corresponding source code. Use a different name for modified versions or clearly label them as unofficial. Selling firmware or devices preloaded with it under the Pico Page name requires prior written permission from the project owner. See the [licensing terms](docs/LICENSING.md) for details.

Third-party components and bundled fonts retain their own licenses. For example, epdiy uses LGPL-3.0-or-later, and the bundled fonts use the SIL Open Font License 1.1. See the [dependency review](docs/development/dependency-review.md) and [BSP review](docs/development/bsp-review.md) for sources and pinned versions.
