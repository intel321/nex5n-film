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
- **[Research](research/NOTES.md)**: toward a film OS on the camera itself. Early.

Not affiliated with HNGSeries, Perry76 or Sony. GPL-2.0, like M-Film.
