# Sail Focus ✦

A gentle focus timer written in **100% Vela** — pink scrapbook
style, a sail that crosses the board as your timer runs down,
tasks that are remembered between visits.

## Run it

From the repository root (needs a desktop display):

```bash
make
./vela projects/sail-focus/main.vel
```

## Use it

1. Type a task, press **＋ Add task**.
2. Slide **SAIL LENGTH** to pick your minutes.
3. Press **Set sail ▶** and do one thing at a time.
4. **Finish first ✓** lands the top task and counts your sail.

Tasks, finished sails, and your chosen length are remembered in
`sail-focus.json` beside where you run it.

## Make it a standalone app

```bash
./vela build projects/sail-focus/main.vel --name SailFocus
```

That makes `./SailFocus` — no Vela install needed to run it
(Linux; a Windows `.exe` needs a Windows/mingw build).

## How it is built

Everything is Vela: `std/gui.vel` for the window (Tk underneath,
the same toolkit Python's tkinter uses), `std/store.vel` for
memory, `std/text.vel` for the clock. The header art — sail,
sun, clouds, waves, dotted grid — is drawn on a Vela canvas.
Widget colours and fonts use the `style(%{...})` words from
`std/gui.vel`: `bg`, `fg`, `font_family`, `font_size`,
`font_weight`, `relief`, `padx`, `pady`, and friends.

Demo drive (adds a task and sets sail by itself, for screenshots):

```bash
./vela projects/sail-focus/main.vel demo
```
