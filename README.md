# NEX-5N film camera

Shoot a Sony NEX-5N like a film camera, after [M-Film](https://github.com/HNGSeries/mfilm-canon-film-simulation)
by HNGSeries: load a film, shoot without looking, develop the roll with that film's look.

The NEX-5N can't run M-Film itself: it can't install camera apps, and nobody has ported M-Film to
it. So this does the rest:

- **[Presets](presets/PRESETS.md)**: what M-Film sets when it loads each of its 68 films (ISO,
  white balance, picture style), in the NEX-5N's menus. Printable [roll cards](presets/cards.html).
- **[Camera guide](docs/CAMERA-SETUP.md)**: set the camera up once, load a roll, shoot, develop.
- **[Darkroom](darkroom/)**: M-Film's own darkroom code with its 68 films, from the open-source
  darkroom of [M-Film X-Pan for Sony](https://github.com/Perry76/mfilm-sony), run in Docker.
  Double-click `darkroom\Start-Darkroom.bat` with the card in the PC.
- **[On the camera](research/hook/README.md)**: a library the camera loads (Sony's firmware is
  untouched). It adds a film strip with a frame counter, and a film shelf on the lower-right soft
  key to load a roll of any of the 68 films. It runs on the owner's NEX-5N; installing it needs
  service mode over USB (`research/stage1_live.py`). Research log: [NOTES](research/NOTES.md).

Not affiliated with HNGSeries, Perry76 or Sony. GPL-2.0, like M-Film.
