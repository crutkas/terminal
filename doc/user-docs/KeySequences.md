# Key sequences (tmux-style prefix keys)

A key binding can be a *key sequence*: two or more key chords pressed one after
another, like tmux's prefix keys. For instance `ctrl+b %` means "press ctrl+b,
release it, then press %".

This is opt-in. Nothing changes unless your settings define a key sequence or
turn on the tmux preset below.

## Syntax

Separate the chords with spaces. Each chord uses the usual key binding format.

```json
"keybindings": [
    { "keys": "ctrl+b %", "id": "Terminal.SplitPaneRight" },
    { "keys": "ctrl+b shift+'", "id": "Terminal.SplitPaneDown" },
    { "keys": "ctrl+k ctrl+c", "id": "Terminal.CopyToClipboard" }
]
```

* A single character like `%` or `"` is matched as the key that types it on
  your keyboard layout, so `ctrl+b %` is `ctrl+b shift+5` on a US layout.
  The settings file is saved with the latter form.
* `"keys": ["ctrl+b %"]` works too. An array with several strings is still the
  "too many keys" warning; it doesn't make a sequence.
* To unbind a sequence that another layer defines, use `"id": null`.

## How it behaves

* After the first chord of a sequence, the terminal swallows it and waits for
  the next chord. Modifier keys on their own (like the shift of `shift+5`)
  don't count.
* If the chords so far match a sequence, its action runs.
* Any other key, Esc included, cancels the sequence. That key is swallowed,
  like tmux does.
* Pressing the first chord twice (`ctrl+b ctrl+b`) sends it to the shell,
  unless you bound that sequence to something else.
* If you wait more than 2 seconds between two chords, the sequence is
  forgotten and the next key works as usual.
* Sequences work while a terminal pane has keyboard focus.

## Conflicts

If a chord is bound on its own *and* is the start of a sequence (say `ctrl+b`
and `ctrl+b %`), the sequence wins: pressing `ctrl+b` waits for the next chord,
so the `ctrl+b` binding never runs. The same goes for a sequence that is the
start of a longer one. Windows Terminal shows a warning when your settings load.
To silence it, remove one of the bindings, or unbind the shorter one:

```json
{ "keys": "ctrl+b", "id": null }
```

## The tmux preset

Add this to the root of your settings.json:

```json
"experimental.enableTmuxKeyBindings": true
```

It adds these bindings, with the prefix `ctrl+b`:

| Keys | Action |
|---|---|
| `ctrl+b "` | Split the pane down |
| `ctrl+b %` | Split the pane right |
| `ctrl+b` + arrow key | Move focus to the pane in that direction |
| `ctrl+b z` | Toggle pane zoom |
| `ctrl+b x` | Close the pane |
| `ctrl+b c` | New tab |
| `ctrl+b n` / `ctrl+b p` | Next / previous tab |
| `ctrl+b 0` ... `ctrl+b 9` | Switch to tab 0 ... 9 (0 is the first tab) |
| `ctrl+b ,` | Rename the tab |
| `ctrl+b ctrl+b` | Send ctrl+b to the shell |

Your own key bindings override the preset. The settings UI doesn't show key
sequences yet, but it keeps them when it saves your settings.

### Customizing the preset

To use another prefix or change a binding, leave the preset off and paste the
equivalent bindings into your settings.json instead. This is the whole preset;
replace `ctrl+b` with, for instance, `ctrl+a` for screen-style bindings:

```json
"actions": [
    { "command": { "action": "switchToTab", "index": 8 }, "id": "User.SwitchToTab8" },
    { "command": { "action": "switchToTab", "index": 9 }, "id": "User.SwitchToTab9" }
],
"keybindings": [
    { "keys": "ctrl+b \"", "id": "Terminal.SplitPaneDown" },
    { "keys": "ctrl+b %", "id": "Terminal.SplitPaneRight" },
    { "keys": "ctrl+b up", "id": "Terminal.MoveFocusUp" },
    { "keys": "ctrl+b down", "id": "Terminal.MoveFocusDown" },
    { "keys": "ctrl+b left", "id": "Terminal.MoveFocusLeft" },
    { "keys": "ctrl+b right", "id": "Terminal.MoveFocusRight" },
    { "keys": "ctrl+b z", "id": "Terminal.TogglePaneZoom" },
    { "keys": "ctrl+b x", "id": "Terminal.ClosePane" },
    { "keys": "ctrl+b c", "id": "Terminal.OpenNewTab" },
    { "keys": "ctrl+b n", "id": "Terminal.NextTab" },
    { "keys": "ctrl+b p", "id": "Terminal.PrevTab" },
    { "keys": "ctrl+b ,", "id": "Terminal.OpenTabRenamer" },
    { "keys": "ctrl+b 0", "id": "Terminal.SwitchToTab0" },
    { "keys": "ctrl+b 1", "id": "Terminal.SwitchToTab1" },
    { "keys": "ctrl+b 2", "id": "Terminal.SwitchToTab2" },
    { "keys": "ctrl+b 3", "id": "Terminal.SwitchToTab3" },
    { "keys": "ctrl+b 4", "id": "Terminal.SwitchToTab4" },
    { "keys": "ctrl+b 5", "id": "Terminal.SwitchToTab5" },
    { "keys": "ctrl+b 6", "id": "Terminal.SwitchToTab6" },
    { "keys": "ctrl+b 7", "id": "Terminal.SwitchToTab7" },
    { "keys": "ctrl+b 8", "id": "User.SwitchToTab8" },
    { "keys": "ctrl+b 9", "id": "User.SwitchToTab9" }
]
```
