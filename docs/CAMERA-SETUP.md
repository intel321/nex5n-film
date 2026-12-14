# Shooting the NEX-5N like a film camera

M-Film on a Canon gives you a film shelf, a frame counter and a lab. The NEX-5N can't run it (it
can't install camera apps), but most of the experience is in how the camera is set and how you
shoot. The film look itself comes from developing the RAWs in the M-Film darkroom on the PC.

Menu names below are from Sony's NEX-5N Instruction Manual. The Setup menu is one long list in
parts (Shooting Settings, Main Settings, Memory Card Tool …): Auto Review and Live View Display
are in its Shooting Settings part, File Number, Folder Name and New Folder in Memory Card Tool.

## Once: set the camera up

| Setting | Where | Set to | Why |
|---|---|---|---|
| Quality | MENU → Image Size → Quality | **RAW & JPEG** | The RAW is the negative the darkroom develops. The JPEG is a quick proof with the Creative Style. |
| Auto Review | MENU → Setup → Auto Review | **Off** | No picture after each shot: you don't see the frame until the roll is developed. |
| Live View Display | MENU → Setup → Live View Display | **Setting Effect ON** | The screen shows the white balance and the style, so a black-and-white roll looks black and white while you shoot. |
| DRO/Auto HDR | MENU → Brightness/Color → DRO/Auto HDR | **Off** | Steady JPEGs. Auto HDR can't record RAW anyway. |
| Picture Effect | MENU → Brightness/Color → Picture Effect | **Off** | The darkroom does the look. |
| File Number | MENU → Setup → File Number | **Series** | File names never repeat across rolls and cards. |
| Folder Name | MENU → Setup → Folder Name | **Standard Form** | Folders are 100MSDCF, 101MSDCF …: one per roll. |
| Grid Line (optional) | MENU → Setup → Grid Line | Rule of 3rds | Like a focusing screen. |
| Screen (optional) | DISP button | the least information | Less to look at, more like a viewfinder. |

## Every roll: load a film

Pick a film in [`presets/PRESETS.md`](../presets/PRESETS.md) (or print [`presets/cards.html`](../presets/cards.html)), then:

1. **MENU → Setup → New Folder.** The camera records into the new folder until you make another
   one. The darkroom treats each folder (per day) as a roll.
2. **MENU → Brightness/Color → ISO →** the film's ISO. The NEX-5N has full stops only, so the
   table gives the nearest. Films under ISO 100 use 100.
3. **MENU → Brightness/Color → White Balance → C.Temp./Filter →** 5500 K, or 3200 K for a
   tungsten film. Leave the G/M and A/B filter at zero.
4. **MENU → Brightness/Color → Creative Style →** the film's style, then **Option** for contrast,
   saturation and sharpness.
5. Optional: shoot the film's card as the first frame. When you develop, the first picture of the
   roll tells you which film it was.

## While shooting

- Don't look. Auto Review is off; leave the Play button alone until the roll is done.
- 36 exposures, or 24 or 12. Then load the next roll (New Folder) even if it's the same film.
- Expose for the film's speed. The darkroom exposes each frame like a film scanner, to a set
  average brightness, so it forgives some mistakes as a lab scan does. It can't save blown
  highlights.
- The white balance stays put. Under lamps a daylight film goes warm and a tungsten film outdoors
  goes blue. That's the point.

## On the camera: the strip, the counter and the shelf (if installed)

With the hook installed (`research/stage1_live.py --install`, then `--reboot`), the camera shows
a strip of film at the top left: the loaded film and the frame, like `TRI-X 400  9/24`.

- **Each photo advances the frame once.** RAW + JPEG and burst count once a shot. At the end of the
  roll the strip turns amber and stops counting.
- **To load a roll,** press the **lower-right soft key** (below the control wheel). The film shelf
  opens.
  - **Up/down** or the **wheel** move through M-Film's films; the bottom line shows the ISO and kind.
  - **Left/right** pick a roll of 24 or 36.
  - **The centre button** loads it. The strip reads `<film> 0/36`, and the next shot is 1.
- **To close without loading,** press the soft key or MENU. A **half-press** closes it too, and the
  camera still focuses and shoots.
- **That soft key is the shelf's now:** Sony's Help Guide and delete in playback are gone. Delete
  photos on the PC.
- **Still set by hand:** the shelf doesn't set ISO or white balance yet, so set them from
  [`PRESETS.md`](../presets/PRESETS.md) as above.

## Developing

1. Put the card in the PC.
2. Double-click `darkroom\Start-Darkroom.bat`. The first time builds the darkroom (a few
   minutes). Then the page opens and reads the card.
3. Each folder and day shows as a roll, labelled with the camera and date. Select it, pick its
   film, choose a size (Full is the whole 16 MP sensor), and **Develop**. Tick
   *contact sheet* for a sheet per roll.
4. The prints go to `Documents\M-Film Darkroom\SONY_<day>_<folder> <film>\`.
5. The darkroom never changes the card. Copy the RAWs somewhere safe before you format it: a
   roll can be developed again later, with another film too.

To stop the darkroom: `darkroom\Start-Darkroom.bat -Stop` (or quit Docker Desktop).
