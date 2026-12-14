/* The film shelf's keys: what the hook's key handler (nex5n_hook.c, shelf_key) understands.
 * Whatever finds the camera's key presses maps them to these and calls shelf_key(key) from its
 * own thread; shelf_key returns 1 if the shelf used the key (keep it from Sony), 0 if not.
 *
 *   OPEN    shows the shelf at the loaded film (ignored while open)
 *   UP      the film before; from the first, the last (the list wraps)
 *   DOWN    the film after; from the last, the first
 *   LEFT    a roll of 24
 *   RIGHT   a roll of 36
 *   ROLL    24 <-> 36
 *   OK      loads a new roll of the selected film (frame 0, the last photo's key, so the next
 *           photo counts as 1) and closes the shelf
 *   BACK    closes the shelf, changing nothing
 *
 * While the shelf is closed only OPEN is used; while it's open every key here is.
 */
#ifndef NEX5N_SHELF_H
#define NEX5N_SHELF_H

enum {
    NEX5N_KEY_OPEN = 1,
    NEX5N_KEY_UP,
    NEX5N_KEY_DOWN,
    NEX5N_KEY_LEFT,
    NEX5N_KEY_RIGHT,
    NEX5N_KEY_ROLL,
    NEX5N_KEY_OK,
    NEX5N_KEY_BACK,
};

#endif
