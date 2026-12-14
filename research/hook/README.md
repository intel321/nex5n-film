# The im.elf hook (offline, firmware 1.00)

`libnex5nhook.so` is preloaded into the camera program `im.elf`. It draws the film overlay
(`overlay.h`, `overlay.c`) into each OSD frame just before GRM hands the frame to the display.
**It runs on the camera (2026-12-13):** see `research/NOTES.md`, "Stage 2: first live run". At the frame call the
bitmap is always locked (`-8`), so the hook draws through `/dev/mem` into the plane the real call
named (the two known planes only).

| File | What |
|---|---|
| `nex5n_hook.c` | The hook: interposes `GRM_bitmapGetPhysicalAddress` |
| `overlay.h`, `overlay.c`, `font/` | The renderer: the strip, and the film shelf below it (`OVERLAY.md`) |
| `shelf.h` | The shelf's keys, for whatever delivers key presses: `shelf_key(key)` |
| `films.h`, `gen_films.py` | The shelf's 68 films (name, box ISO, kind), generated from M-Film's `films.py` |
| `build.sh` | Builds `research/tools/build/hook/libnex5nhook.so` in `nex5n-arm:1` |
| `test/run.sh` | Every offline proof: mock libObj, the real im.elf, ELF checks |
| `test/mock_libobj.c` | A stand-in `libObj.so`: GRM wrappers, Bitmap vtables, two PLT call sites |
| `test/t_grm.c` | Test program that drives the mock and checks the results |
| `test/t_count.c` | Test program for the counter and the shelf: photos, frames, frame dumps, two threads |
| `test/overlay_stub.c` | Used if `overlay.c` is missing: fills one small rectangle |
| `test/to_png.py` | Frame dump (RGBA4444) to PNG, on magenta |

    sh research/hook/build.sh          # ~3 s
    sh research/hook/test/run.sh       # ~40 s; exit status = failed scenario groups

## How it works

libObj.so calls its own `GRM_*` exports through its PLT, so our `GRM_bitmapGetPhysicalAddress`
wins. On each call:

1. Call the real function (`dlsym(RTLD_NEXT)`, resolved in the constructor; re-resolved on the
   call if that failed, and if it is still missing, the hook does the wrapper's job itself:
   vtable slot `+0x30`, return 0).
2. If the return address isn't `libObj base + 0x59edef` (the `blx` at `0x59edea` in
   `FUN_0059edc2`, Thumb), return the real result. The base comes from `dladdr` on the real
   function, once, in the constructor. libObj is the only object that spans that address, so this
   is the same test as `dladdr(ra)` plus an offset compare, with one compare per call.
3. The frame: format from vtable slot `+0x28` (an `int`, must be 1 or 7). The rectangle from
   slot `+0x10`, which writes an `int16_t *` to `{x, y, w, h}` (must be 640 × 480). Row pixels
   from `GRM_bitmapGetRowPixelCount` (640..4096).
4. `GRM_bitmapWriteLockBits(bmp, 0, &bits)`: try only. -8 (busy) or anything else means skip.
5. `nex5n_overlay_draw(bits, rowPixels, 640, 480, fmt, &state)`, then
   `GRM_bitmapWriteUnlockBits(bmp)`. Return the real result.

Read in libObj's code for this (objdump, 2026-12-13): the object's vptr points 8 bytes into the
vtable symbol. So `BitmapImpl` (`0xdb4d84`) slots `+0x10/+0x1c/+0x28/+0x30/+0x44/+0x48` are
`0x59c421/0x59c47d/0x59c665/0x59c67d/0x59c7d1/0x59c8d5`. WriteLockBits is a reader/writer lock:
with timeout 0 it returns -8 if anyone holds it, and never waits. WriteUnlockBits signals a
condition and an event; it doesn't wait. A `BitmapFrameBuffer`'s slot `+0x30` calls
`GRM_bitmapGetPhysicalAddress` again for its inner bitmap, through the PLT. So the hook runs
nested inside its own real call, with return address `libObj+0x59bf7f`, which isn't the frame.
That is safe: the hook keeps no locks and no per-call state.

Rules it keeps: no malloc, no locks held, no waiting, no libc in the frame path except the
diagnostics. Counters are atomic (ARMv6K `ldrex/strex`, inlined). The total call count is a plain
`++`, so it is approximate across threads. Built with `-fvisibility=hidden`, so only
`GRM_bitmapGetPhysicalAddress` is exported.

## Environment (read once, in the constructor)

| Variable | Effect |
|---|---|
| `NEX5N_OFF` | Set to anything: forward only, never draw or lock |
| `NEX5N_LOG` | File to append to (`-` = stderr). Logs one line at load (pid, libObj base, real addresses), the first 8 calls (return address as `libObj+offset`), frames #0–3 and every 256th, each photo, each roll loaded, and the counters at exit. Each line opens, appends and closes the file. At most 2000 lines per process; at `im.elf`'s start (a cold boot) the last log moves to `NEX5N_LOG.1`, because the camera's `/tmp` is flash and survives restarts. Unset: silent |
| `NEX5N_FILM` | Film name for the overlay, upper-cased, up to 23 characters. Default `PORTRA 400`. The state is `{film, 0, 36}` |
| `NEX5N_ROLL` | The roll file, `frame roll lastkey FILM` padded to 64 bytes (the installer creates it). Read at load, at each photo and every 64 drawn frames; rewritten in place after each photo, never created or resized. Its film wins over `NEX5N_FILM` |
| `NEX5N_ARM` | One-shot arm file: deleted at load (unset or missing: forward only), written back after 300 drawn frames |
| `NEX5N_FRAME_RA` | **Test only.** Hex offset of the frame call's return address in libObj (default `59edef`). The mock's frame site can't sit at `0x59edef`; `run.sh` reads its offset with objdump |
| `NEX5N_TEST_KEYS` | **Test only.** Shelf keys, `open down ok` (`shelf.h`; `-` = none), one after each drawn frame, through `shelf_key` as a key thread would. Spaces, not commas: qemu's `-E` splits on commas |

`getenv` works in the constructor: Sony's loader (NetBSD `ld.elf_so`) sets `environ` before it
runs init functions. This was proven with im.elf and with the test program.

## Proven under qemu (`test/run.sh`, 2026-12-13)

- **Mock libObj** (Thumb, `--use-blx`, so its exports have odd values like libObj's). Both call
  sites `bl GRM_bitmapGetPhysicalAddress@plt`. The frame site's return offset is `+0x587`.
  - Hook on: the other site is left alone. The frame site gets the overlay: one try-lock with
    timeout 0, one unlock, and the real physical address passes through. Format 7 is drawn.
    Format 2, 720 × 480 and 640 × 240 are skipped before any lock. A stride of 704 is drawn,
    with the row padding untouched. A forced -8 skips with no unlock. A lock held by someone
    else gives -8 and is skipped with no wait. A FrameBuffer bitmap re-enters the hook and is
    drawn once. 300 frames give 300 locks and 300 unlocks.
  - `NEX5N_OFF=1`, the default offset (no match), and no hook: nothing changes.
  - `NEX5N_FILM=tri-x 400` reaches the overlay (`film=TRI-X 400`, a different pixel count).
  - The frame dump is at `research/tools/build/hook/frame_on.png`.
- **Real im.elf**, hook preloaded. All libraries resolve (`LD_TRACE_LOADED_OBJECTS`). The
  constructor runs and logs
  `libObj=0x3f1da000 frame_ra=0x3f778def GetPhys=0x3f4e22a3 Lock=0x3f4e230b Unlock=0x3f4e2331 RowPix=0x3f4e21f9`.
  These are base + `0x3082a3/0x30830b/0x308331/0x3081f9`, libObj's own symbols | 1. qemu
  `-strace` shows libObj.so mapped at `0x3f1da000`. Then im.elf stops at `open /dev/uipc`, as
  expected. With `NEX5N_OFF=1` the log line says `OFF frame_ra=0x0`.
- **ELF:** about 25.6 KB (21.7 KB stripped) with the shelf; 2 PT_LOADs; NEEDED only
  `libsonydl.so` and `libsonyc.so`; no symbol versioning. `Tag_CPU_arch: v6K`, soft float, no
  ARMv7 instructions. Imports: `access close dladdr dlsym getenv getpid mmap open read rename
  unlink write` (and `raise`, from libgcc's divide-by-zero handler). All are in libsonyc or
  libsonydl. The shelf added none.

## Settled on the camera (2026-12-13)

- **The frame call:** it returns to `libObj+0x59edef`, format 1 (RGBA4444), 640 × 480, stride 640.
- **The lock:** the frame is always locked at that point (`-8`). The `/dev/mem` path draws every
  frame instead.

## The frame counter (2026-12-13)

The probe (`probe/`) found the once-per-photo point on the camera: 3 photos gave exactly 3 calls
of `MprMonCtrl::ConPutWriteStill`, libmpr's "still written" callback, each after its file was
written and carrying its path (`ms:/DCIM/102MSDCF/DSC00287.JPG`). `MprIf::WriteStill` also fired
3 times, but before the write. The hook now wraps the callback too:

- It forwards first, then counts if the write succeeded (`cb[0] == 0`) and the path has a number.
- Its key is folder × 10000 + file number, so the RAW and JPEG of one photo count once.
- It stops at the roll's end, where the strip turns amber.
- It writes the roll file in place after each photo. Disarmed, it counts nothing.

`test/run.sh` 1j–1l test it, chained with the probe as well.

**On the camera (2026-12-13, `live-26.txt`):** the owner shot through a power-off and on, and the
strip counted up. Each photo gave one `[nex5n] photo` line: 6 in all, `DSC00290`–`DSC00295`, with
consecutive keys. The roll file then read `6 36 1020295 PORTRA 400`. Uptime ran on through the
power-off (268 s at the check), so the camera kept running rather than resuming an old snapshot.

The owner then loaded `--roll "TRI-X 400" 24`. The next shot read `TRI-X 400 1/24`
(`roll loaded at=photo`). The strip hadn't changed before that shot: the hook re-read the roll file
only every 512 drawn frames, and the screen redraws only when something on it changes. It is 64
frames now.

RAW + JPEG and burst (`live-33.txt`): 8 shots gave 8 consecutive keys (`DSC00297`–`DSC00304`),
and the strip read `TRI-X 400 9/24`, as the owner saw. Neither setting counts a shot twice.

## The film shelf (offline, 2026-12-13; no key source yet)

A list of M-Film's 68 films (`films.h`) below the strip: 5 at a time around the selection, with
the selected film's ISO and kind, and the roll length (24 or 36). Keys (`shelf.h`): OPEN shows it
at the loaded film; UP/DOWN move and **wrap** (first ↔ last); LEFT = 24, RIGHT = 36, ROLL
toggles; OK loads a roll and closes; BACK closes. Closed, only OPEN is used (`shelf_key` returns
0 for the rest, so they can go on to Sony). Nothing calls `shelf_key` on the camera yet: that
waits for a key-press hook point.

- **OK** loads frame 0 of a roll of the selected film, with `lastkey` = the last photo's key, so the
  next photo counts as 1. It goes through `roll_write` and logs
  `[nex5n] roll loaded at=shelf frame=0/24 film=EKTAR 100 lastkey=1020300`.
- **Threads.** `shelf_key` (the key thread) only sets the shelf's state and, on OK, `load_req`.
  The roll is changed by one thread at a time, the photo thread or the frame thread, which takes
  it with `roll_claim` (`roll_gen` odd, a compare-and-swap) and never waits: a thread that finds it
  taken leaves its work queued (a photo's key in an 8-slot ring, or the load) and the holder does
  it before letting go. So a load happens at the next drawn frame or the next photo, whichever is
  first, and a photo written after OK is 1 on the new roll. The 64-frame re-read takes the roll
  the same way.
- **Clearing.** The renderer can't read the frame, so after the shelf closes or the roll changes,
  4 drawn frames write transparent pixels over the shelf's box and the strip's widest box
  (`state.clear`). That also erases whatever Sony drew there, until Sony redraws it.
- **Tests** (`test/run.sh` 1n–1s): opens at the loaded film, moves, wraps both ways, 24/36, OK
  loads (file, log line), BACK changes nothing, keys pass through while closed, OK then a photo
  with no frame between (the photo thread loads first), a film not in the table, the roll read
  back at the next start, off and disarmed. 1s runs two threads (a raw `clone`: Sony's
  `pthread_create` makes threads qemu-user refuses): 300 photos while the frame thread loads 100
  rolls; every photo is counted once, in order, and the file agrees with the log. With the claim
  broken on purpose, 1s fails. Frame dumps: `shelf_open.png`, `shelf_24.png`.

## Keys and the film shelf (2026-12-13)

The key probe (`keyprobe/`) ran on the camera (`live-50.txt`). Every key reaches the app through
libObj's `AbstractUtilityManager::pushEvent(Event *)` as id `0x15GGKKKA`, with `A` = 2 for a
press, 1 for a release and 4 for a repeat. The keys seen:

| Key | Code | Key | Code |
|---|---|---|---|
| shutter, half-press | `0x1501001_` | MENU | `0x1501007_` |
| shutter, full press | `0x1501003_` | arrows: up, down, right, left | `0x1501009_`, `0x150100a_`, `0x150100b_`, `0x150100c_` |
| centre | `0x1501008_` | lower-right soft key | `0x150100d_` |

- PLAY never came this way.
- On the shooting screen, the lower-right soft key opens Sony's Help Guide.

The hook wraps `pushEvent` too:

- **Loading a film sets the camera** (2026-12-14, not yet tried on the camera): ISO, white
  balance (C.Temp./Filter at 5500 K or 3200 K) and Creative Style with its contrast, saturation
  and sharpness, the values `presets/PRESETS.md` gives. `films.h`'s `nex5n_film_set` holds them;
  `gen_films.py` works them out with `presets/make_presets.py`. Each one goes as the request
  Sony's menu makes (`setprobe/README.md`), pushed like a key; the hook logs `[nex5n] set ...
  sent=3`. Test 1x; `NEX5N_SET=0` turns it off.
- **Opening the shelf:** the lower-right soft key belongs to the shelf. One press opens it and
  another closes it, and Sony never sees the key, so its Help Guide and playback delete are gone.
  That was the owner's choice, made after a timed hold failed: the key's release came about 0.3 s
  after the press however long it was held.
- **While it's open:**
  - Up/down and the wheel move through the films.
  - Left/right pick a roll of 24 or 36.
  - The centre loads the roll.
  - MENU or the soft key closes it.
  - The shutter closes it and still goes on to Sony.
  - Every other key goes on to Sony.
- **Dropped events:** freed with `Event::~Event` and then `operator delete`, as InputService's own
  error path frees them.
- **Redrawing:** the key thread redraws the shelf at once into the last plane shown, because Sony
  only redraws when something of its own changes.
- **Off switches:** `NEX5N_KEYS=0`, `NEX5N_OFF` or a disarmed boot pass every key through untouched.

Tests 1t–1w cover opening, the shelf's keys and OK, the shutter, closing with the soft key,
and all keys passing when off.

## Still open

- What uncached writes cost on each frame (the camera feels normal).
- No redraw when nothing on screen changes, by design.
- The strip covers Sony's top-left icons, and on opaque Sony screens it shows as a window onto live view.
- The shelf shows at the next drawn frame, and Sony draws one only when its screen changes
  (~1 a second idle). The key hook may need to make Sony redraw.
- The shelf adds ~32k px of uncached writes a frame while it's open, ~47k px on a clearing frame.
