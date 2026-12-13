"""Runs the M-Film darkroom (Perry76/mfilm-sony, darkroom/app/server.py) inside the Linux container.

Three things differ from running it on Windows. They are changed here, so the upstream files stay
as they are:

- the engine is the Linux build, engine/mfilm-engine (upstream runs engine/mfilm-engine.exe);
- in a container the server has to listen on every interface, or Docker can't reach it.
  Start-Darkroom.ps1 publishes the port on 127.0.0.1 only, so it stays on this computer;
- the SD card (or a folder holding DCIM) is mounted at /card, so the page offers it as the card
  and reads it by itself. Upstream looks for Windows drive letters instead.

    python docker_main.py --out /out --no-browser
"""

import os
import sys

APP = "/opt/mfilm-sony/darkroom/app"
sys.path.insert(0, APP)
os.chdir(APP)

import server  # noqa: E402  (upstream darkroom)

server.ENGINE = os.path.join(server.ENGINE_DIR, "mfilm-engine")

CARD = os.environ.get("DARKROOM_CARD", "/card")
CARD_LABEL = os.environ.get("DARKROOM_CARD_LABEL", "SD card")


def drives():
    """The mounted card, when there is one with something on it."""
    try:
        if os.path.isdir(CARD) and os.listdir(CARD):
            return [{"path": CARD, "label": CARD_LABEL}]
    except OSError:
        pass
    return []


server.drives = drives


class AllInterfaces(server.Server):
    """server.main() asks for 127.0.0.1; inside the container that would shut Docker out."""

    def __init__(self, address, handler):
        super().__init__(("0.0.0.0", address[1]), handler)


server.Server = AllInterfaces

if __name__ == "__main__":
    server.main()
