# SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md
"""Draw vita/error_screens/*.png, shown when the player's game files are missing or wrong (vita_splash.c)."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

OUT = Path(__file__).resolve().parent.parent / "vita/error_screens"
FOLDER = "ux0:data/driv3r/"
SCREENS = {
    "exe_missing": ("Driv3r.exe is missing", [
        f"The port needs Driv3r.exe from your own PC copy in {FOLDER}",
        "",
        "Copy the contents of your PC Driv3r folder there,",
        "including Driv3r.exe, then start the game again."]),
    "exe_wrong": ("This Driv3r.exe is not supported", [
        "The port needs the European version 1.0 exe, unchanged:",
        "6,365,184 bytes (as the disc installs it) or 4,136,960 bytes",
        "",
        "The European Update replaces it. Install the game without the",
        f"update once more and copy that Driv3r.exe to {FOLDER}"]),
    "data_missing": ("Game files are missing", [
        f"Some of the game's folders were not found in {FOLDER}",
        "",
        "Copy the whole contents of your PC Driv3r folder there",
        "(Cities, Missions, Sounds, Territory, Vehicles and the rest),",
        "not the folder itself."]),
}

def main():
    title = ImageFont.truetype("arialbd.ttf", 40)
    body = ImageFont.truetype("arial.ttf", 26)
    OUT.mkdir(parents=True, exist_ok=True)
    for name, (head, lines) in SCREENS.items():
        im = Image.new("RGB", (960, 544), (12, 12, 16))
        d = ImageDraw.Draw(im)
        d.text((60, 70), head, font=title, fill=(240, 180, 40))
        for i, s in enumerate(lines):
            d.text((60, 160 + 40 * i), s, font=body, fill=(230, 230, 230))
        d.text((60, 455), "Details are in ux0:data/driv3r/log.txt. Press any button to close.", font=body, fill=(150, 150, 150))
        im.save(OUT / f"{name}.png", optimize=True)

if __name__ == "__main__":
    main()
