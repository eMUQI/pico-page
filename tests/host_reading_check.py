import hashlib
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

SETTINGS = """schema_version = 1
[reader]
font = "Fonts/LXGWWenKai-Regular.ttf"
font_size_px = 38
line_height = 1.5
margin_x_px = 36
[library]
view = "list"
"""
FIRST_LIST_ROW = "tap 110 252"
READING_VIEW = 2
MANUAL_REFRESH_PURPOSE = 2


def fail(message):
    sys.exit(f"host_reading: {message}")


def run_reader(reader, card, output, name, steps):
    script = output / f"{name}.script"
    script.write_text("\n".join(steps) + "\n")
    result = subprocess.run([str(reader), "--card", str(card), "--headless", "--script", str(script)],
                            capture_output=True, text=True, timeout=120)
    (output / f"{name}.stdout.log").write_text(result.stdout)
    (output / f"{name}.stderr.log").write_text(result.stderr)
    if result.returncode != 0:
        fail(f"{name} exited with {result.returncode}; see {output / (name + '.stderr.log')}")
    return result.stdout


def main():
    if len(sys.argv) != 5:
        sys.exit("usage: host_reading_check.py READER VALID_EPUB FONT_TTF OUTPUT_DIR")
    reader, fixture, font, output = (Path(arg).resolve() for arg in sys.argv[1:])
    if not font.is_file():
        fail(f"missing font {font}; run tools/setup_fonts.py")
    output.mkdir(parents=True, exist_ok=True)
    (output / "result.json").unlink(missing_ok=True)

    with tempfile.TemporaryDirectory() as temporary:
        card = Path(temporary)
        for folder in ("Books", "Fonts", "PicoPage"):
            (card / folder).mkdir()
        shutil.copy(fixture, card / "Books/valid.epub")
        shutil.copy(font, card / "Fonts/LXGWWenKai-Regular.ttf")
        (card / "PicoPage/settings.toml").write_text(SETTINGS)
        progress = card / "Books/valid.epub.picopage/progress.json"

        read_log = run_reader(reader, card, output, "read", [
            f"capture {output / 'library.bmp'}", FIRST_LIST_ROW,
            f"capture {output / 'before-turn.bmp'}", "k3",
            f"capture {output / 'after-turn.bmp'}", "k2",
            f"capture {output / 'after-refresh.bmp'}", "sleep"])
        if not progress.is_file():
            fail(f"no progress was saved; check that `{FIRST_LIST_ROW}` still opens the book in library.bmp")
        saved_text = progress.read_text()
        resume_log = run_reader(reader, card, output, "resume", [
            f"capture {output / 'resume-library.bmp'}", FIRST_LIST_ROW,
            f"capture {output / 'resumed.bmp'}"])
        reopened_text = progress.read_text()
        if (card / "Books/valid.epub").read_bytes() != fixture.read_bytes():
            fail("the reader modified the book file")

    for name, log in (("read", read_log), ("resume", resume_log)):
        if not re.search(r"^frame 1 full view=0 ", log, re.MULTILINE):
            fail(f"{name} did not start with a full library frame")
    press = re.search(r"^key k2 before=(\d+) after=(\d+)$", read_log, re.MULTILINE)
    if not press:
        fail("missing K2 input in the reading script")
    before, after = map(int, press.groups())
    full_refresh = next((frame for frame in re.finditer(
        rf"^frame (\d+) full view={READING_VIEW} saved=\d+ purpose={MANUAL_REFRESH_PURPOSE}$",
        read_log, re.MULTILINE) if before < int(frame.group(1)) <= after), None)
    if not full_refresh:
        fail("K2 did not produce a full frame in the reading view")

    library, first, turned, refreshed, resumed = (
        (output / f"{name}.bmp").read_bytes()
        for name in ("library", "before-turn", "after-turn", "after-refresh", "resumed"))
    if library == first or first == turned:
        fail("opening or turning the page left the canvas unchanged")
    if not turned == refreshed == resumed:
        fail("K2 or reopening changed the displayed page")

    saved = json.loads(saved_text)
    if saved != json.loads(reopened_text):
        fail("reopening changed the saved position or revision")
    anchor = saved["anchor"]
    if (anchor["resource"], anchor["offset"]) != ("EPUB/chapter2.xhtml", 0):
        fail(f"unexpected saved anchor {anchor}")

    (output / "result.json").write_text(json.dumps({
        "status": "pass",
        "fixture_sha256": hashlib.sha256(fixture.read_bytes()).hexdigest(),
        "full_refresh": full_refresh.group(),
        "anchor": anchor,
        "local_revision": saved["local_revision"],
    }, indent=2) + "\n")
    print(f"host_reading passed; evidence in {output}")


if __name__ == "__main__":
    main()
