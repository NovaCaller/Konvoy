# Konvoy design

Konvoy is one KDE window that runs several Claude Code sessions side by side
and shows at a glance which of them is waiting for you.

## Window

```
┌──────────────┬────────────────────────┬────────────────────────┐
│ sidebar      │ ▌A  ~/project  title ● │ ▌B  ~/other   title ▲  │
│              │                        │                        │
│ pane rows    │   Konsole terminal     │   Konsole terminal     │
│              │                        │                        │
│              ├────────────────────────┼────────────────────────┤
│ usage block  │ ▌C  ~/third   title ✓  │ ▌A  ~/fourth  title ○  │
└──────────────┴────────────────────────┴────────────────────────┘
```

* **Sidebar** on the left, 290 px by default. Its width can be dragged
  (230 to 640 px), and it collapses to a 44 px strip that only shows the
  state icons, account stripes and small usage bars. Top: buttons for new
  pane, overview/focus, equal sizes and columns, and on the right collapse.
  Middle: one card per pane. Bottom: a status block for each program that
  has one, then the usage block.
* **Pane cards**: a stripe in the state colour on the left, the state icon,
  the account badge, the folder, the state text with its duration and the
  `Alt` number on the first line, the chat title on the second. Panes that
  need you get a card tinted in the state colour. The focused pane gets an
  outline in the Plasma accent colour. A minimized pane's card stays in its
  place, faded: no fill, a dashed outline, dim text and a small bar; its state
  colours stay. The collapsed strip shows it with a hollow account stripe.
* **Panes** on the right. Each pane is a real Konsole terminal embedded
  through `konsolepart`, the component Yakuake and Kate's terminal panel use.
  Every pane uses the Konsole profile `Konvoy`, so its font and colours can
  differ from normal Konsole.
* **Header bar** on every pane: the account letter in the account's colour,
  the folder, the chat title, the state icon and a minimize button at the
  right end. It is also the drag handle.
* One global window. A second launch raises the running one.

## Accounts

Konvoy works with any number of Claude Code accounts, one or more. Nothing
in the code assumes a fixed count. Each account is an entry in the config
with a letter, a colour, the command that starts it and its config dir
(`CLAUDE_CONFIG_DIR`). Accounts without a colour get the next one from a
built in palette. Its first three are bright: violet, magenta and cyan. A
badge shows the account letter in its colour, in a dark square tinted with
the colour and framed in it. The sidebar, the new pane dialog and the usage
helper all follow the list. A pane runs an interactive shell
that starts the account command, so shell functions and wrappers around
`claude` keep working. The account of a pane can change while it runs, the
hook reports the config dir it sees, and the pane follows.

An entry without its own colour gets the palette colour of its place in the
list, so giving one entry a colour leaves the others' as they were.

## Harnesses

A pane can run another coding agent than Claude Code. The config lists them
under `Harnesses`, each with a group `[Harness <key>]`:

| Key | Meaning |
|---|---|
| `Name` | shown in the new pane dialog and in front of the pane's title |
| `Command` | what the pane's shell runs |
| `Resume` | optional, the command that continues the chat `{id}` |
| `Value.<account>` | optional text for that account, such as a profile |

The new pane dialog then offers them next to Claude Code, for every account.
Without an entry nothing about a harness shows anywhere. The pane is a program
pane (see below) that has a folder and the account's badge: its state comes from
its title, and its command runs in the user's shell, with `KONVOY_ACCOUNT` set to
the account's key and `KONVOY_ACCOUNT_VALUE` to its `Value`. `KONVOY_PANE` is
empty there, so a Claude Code that the harness starts reports nothing. A
harness that is not installed shows the shell's error, then exited.

`Harness=<key>` under `[General]` is what new panes start with, and in an
account's group what that account's panes start with; `claude` stands for
Claude Code, which is the default. An entry without a command or with a key
that is taken is left out with a warning on stderr.

**A harness brings its own login.** Konvoy gives it the account's key and
`Value`, never its Claude login: the account's command and config dir do not
reach it. Variables you set yourself, such as `ANTHROPIC_API_KEY`, reach a
harness as they reach any program you start.

Restart and the next start of Konvoy run `Resume` with the id of the pane's last
chat, which the harness reports (see below). Without `Resume` or an id they run
`Command`. An id may have up to 128 letters, digits, `_` and `-` and starts with
a letter or digit; with any other the harness starts a new chat, since the id
goes into a shell command.

### Events

A title cannot tell a permission from a question or name background tasks. A
harness can say so by adding lines to the file in `KONVOY_EVENTS`, the format
Konvoy's Claude Code hook writes, tab separated:

```
time  event  chat id  tool  type  config dir  background tasks
```

`time` is in seconds since 1970, with decimals. Fields at the end can be left
out, `type` and `config dir` stay empty. A line counts once it ends with a
newline, and an unknown event changes nothing.

| Event | The pane |
|---|---|
| `SessionStart` | idle, in the chat with that id; without an id in one that cannot be continued yet |
| `UserPromptSubmit` | working, at the start of a turn and after an answered dialog |
| `PermissionRequest` | needs permission |
| `PreToolUse` with the tool `AskUserQuestion` | question |
| `Stop` | done, or in background while the last field names tasks (`shell,subagent`) |

Only the pane's own chat reports, not its subagents. The end needs no event,
the shell in the foreground tells it. The pane shows a title only with a symbol
and a space in front of its text. After the first event the symbol says no more
than whether it spins: one that did and stands still ends the turn too, one that
never does changes nothing, and `?` no longer counts. A symbol that spins always
shows working, so it has to stand still while the harness waits for you.

### Adding a harness

Nothing in Konvoy changes for it.

1. List it in `konvoyrc` and restart Konvoy. This alone lets every account's new
   panes run it. If it sets a title with the symbols a program uses (see
   "Programs"), the pane shows its states too.

   ```ini
   [General]
   Harnesses=<key>

   [Harness <key>]
   Name=<name>
   Command=<command>
   ```
2. Have a hook or plugin of it add events, for permissions, questions and
   background tasks. Outside Konvoy `KONVOY_EVENTS` is unset.

   ```sh
   [ -f "$KONVOY_EVENTS" ] && printf '%s\t%s\t%s\n' "$(date +%s.%N)" Stop "$id" >>"$KONVOY_EVENTS"
   ```
3. Once `SessionStart` reports the chat's id, `Resume=<command> --resume {id}`, or
   what it has for that, lets Restart and the next start of Konvoy continue it.

## Programs

Besides Claude Code, the config can list other terminal programs (`Programs`,
one `[Program <key>]` group each, with a name, a command and an optional
colour), such as a chat with a local assistant. A program pane runs its
command the same way, in the user's shell, but has no folder, chat list, hooks
or usage: it starts in the home folder, its card and header show the
program's name where a Claude pane shows its folder, and its terminal title
below that.

Its state comes from its title alone, with Claude Code's symbols: `◐` or `◑`
while it works, `✳` when it is done, and `?` while it waits for the user,
which shows as question. A still symbol after `?` means the user answered, and
the pane turns idle. So working, done, idle, question, the notifications and
the sound work as for Claude. The keys that end a dialog for Claude (Enter,
Esc, a digit) don't count here; the program's title says when it was answered.
Every 2 seconds the pane checks the terminal's foreground process: once the
shell that stays after the program is there, the program ended, and the pane
shows exited with the Restart button, which starts the command again. That shell
has `KONVOY_ENDED` in its environment; the one that starts the program has not,
however long it takes.

## Program status

A program can name a `Status` command in its `[Program <key>]` group. Konvoy
then gives it a block in the sidebar, above the usage block: the program's
badge and name in capitals as a heading with up to four buttons at its right
end, and below that one line with a state dot and a short text. Konvoy knows
nothing else about the program; the command says what to show.

Konvoy runs the command every `StatusEvery` seconds (10 by default, 2 to
3600) through `/bin/sh -c`, like a pane's command, with no input. It must
print one JSON object within 10 seconds and exit with 0:

```json
{"state": "busy",
 "text": "open · model 4.6 GB · documents scan",
 "tip": "lines for the block's tooltip",
 "buttons": [{"id": "release", "icon": "media-eject", "tip": "Release the model",
              "enabled": true},
             {"id": "unlock", "icon": "object-unlocked", "tip": "Open a pane",
              "pane": true}]}
```

* `state` is the dot: `ok` a green dot, `busy` the working spinner (and the
  text in the normal text colour, the others are dim), `warn` an orange dot,
  `locked` a small padlock, `off` (or anything else) a hollow circle.
* `text` is elided at the sidebar's width. `tip` is the whole block's
  tooltip.
* `buttons` are icon buttons, in this order from the left. `icon` is a theme
  icon name; `enabled` is true when left out. A click runs the same command
  with the button's `id` as its first argument (`"$1"` in the shell, so
  `Status=my-tool status` runs `my-tool status release`). That run may take
  60 seconds and prints the new state, which the block shows at once. A
  button with `"pane": true` runs nothing and opens a new pane of the program
  instead, for what needs a terminal (a password, say).

One command runs at a time: a click during a poll runs after it. When the
command fails (cannot start, too slow, an exit code other than 0, or no JSON
object), the block shows an orange dot and "no status", without buttons, and
its tooltip gives the reason with the first line the command wrote to stderr.
The collapsed sidebar hides the block, and it polls only while shown.

`Badge` sets a symbol, such as an emoji, for the program's badge in place of
its key letter, wherever the badge shows: its cards, its panes' header bars,
the new pane dialog and its status block. The symbol sits in the same dark
square tinted with the program's colour and framed in it as a letter does, so
a colourful symbol stays visible. The key still picks the program in the new pane dialog.

## Panes and layout

* **Overview mode** shows all panes in an automatic grid: 1 pane fills the
  area, 2 sit side by side, 3 are 2+1, 4 are 2×2, 6 are 3×2. The column
  count can be changed.
* The dividers can be dragged to make panes bigger or smaller. **Equal
  sizes** (button, `Ctrl+Shift+0`) restores the default. Sizes belong to the
  grid slots and are saved with the layout. Adding, removing, minimizing or
  bringing back a pane or changing the column count resets them to equal.
* **Focus mode** shows one pane big. The others keep running, hidden.
* **Minimize** (the header's button, `Ctrl+Shift+M`) takes a pane out of the
  grid. It keeps running and its card keeps its place in the sidebar. A click
  on the card, its `Alt` number or the Show button of its notification brings
  it back to its old place. Minimizing the selected pane hands the keys to the
  next pane on screen, as closing does. With every pane minimized the grid
  says so.
* **Reordering** by dragging a header bar onto another pane (the two swap),
  by pressing and holding a sidebar card until it lifts and dropping it at
  another place (dragging it right away works too), or with
  `Ctrl+Shift+arrows`. All of them change the same order. The slots keep
  their sizes, only the panes move between them. The arrows move a pane
  among the panes on screen; minimized ones keep their place.
* Focus mode keeps the overview sizes and gives them back when it ends.
* Clicking a sidebar row focuses that pane. In focus mode it also becomes
  the big one.
* **The wheel** over the sidebar steps through the panes on screen in the
  sidebar's order, one pane per notch, and stops at the first and the last.
  The pane it lands on gets the keys, and in focus mode it becomes the big
  one. Minimized panes are skipped. A touchpad's small steps add up to a notch
  first, so a swipe does not race through all panes. With none selected, the
  first notch selects the pane that was selected last. The cards scroll along
  to keep that card in view instead of scrolling by themselves.

| Key | Action |
|---|---|
| `Alt+1` … `Alt+9` | jump to pane (brings a minimized one back) |
| `Ctrl+Shift+E` | toggle overview and focus |
| `Ctrl+Shift+T` | new pane |
| `Ctrl+Shift+W` | close pane |
| `Ctrl+Shift+M` | minimize pane |
| `Ctrl+Shift+Left/Right` | move pane |
| `Ctrl+Shift+0` | equal sizes |
| `Ctrl+Shift+B` | sound on or off |

Copy, paste and search come from the embedded Konsole terminal.

## New pane dialog

* **Account**: nothing is preselected. Each account shows its current 5 hour
  and 7 day usage next to its letter. An account at its limit (a window that
  reads 100 % and has not reset yet) is greyed out, with that 100 % in red. It
  can still be picked and opened, and it turns normal again by itself when the
  window resets.
* **Program**: a row of its own below the accounts, only when the config lists
  programs. Each shows its command. Choosing one greys out the folder and the
  conversation, which a program doesn't need, and the folder list says so in
  its place (the dialog keeps its size). The letter keys pick programs
  too.
* **Harness**: Claude Code or one of the config's harnesses, at the bottom of the
  dialog and only when the config lists any. It starts at the account's default
  and stays where the user put it.
* **Folder**: pinned folders first (a star pins or unpins, they keep the
  order they were pinned in), then recent folders, then a browse button.
  The last used folder is selected.
* **Conversation**: new chat (default), or continue one of the 15 latest
  chats in that folder, newest first, with their title and age. The list
  comes from the chosen account's `projects` folder (all accounts' before
  one is chosen). A chat's title is its `/rename` name, else Claude's own
  title, else its last prompt, read from the end of the chat file. Chats
  already open in a pane are listed but greyed out.

## States

| State | Icon | Meaning |
|---|---|---|
| working | animated | Claude is running |
| in background | blue, three dots | the turn is over, but background shells, monitors or subagents still run |
| needs permission | strong colour | a permission dialog is open |
| question | strong colour | Claude asks you something (question or plan approval) |
| done | green | Claude finished and you have not looked yet |
| idle | grey | done, and the pane has had keyboard focus since |
| exited | red | Claude is gone, the shell is still open, a restart button shows |

Each sidebar row shows the state icon, the `Alt` number, the account
letter, the folder, the chat title and how long the pane has been in its
state.

A pane looks selected (card outline, accent line under its header) only
while typing goes into it: the window is active and the pane has the keyboard
focus. Another window, a dialog or a click on the sidebar's empty space leaves
none selected, and the terminal cursor turns hollow. A pane that finishes
while selected skips done and goes straight to idle; every other finish shows
done, even for a single pane on screen. With none selected, the keys that
close, minimize or move the current pane do nothing; focus mode keeps showing
the pane that was selected last. Rearranging the grid (a pane opens, closes,
moves or is minimized) never passes the keys through another pane, so it
cannot take away that pane's done.

### Where the state comes from

1. **Claude's terminal title.** Claude Code puts a status symbol in front of
   its title: it alternates `◐` and `◑` while it works and shows `✳`
   otherwise. A spinning symbol means working, a still one means the turn is
   over or Claude waits for an answer. This also catches an interrupt with
   Esc, which no hook reports. Konsole reports title changes about 2 seconds
   late, so states follow with that delay. A spin alone does not end the in
   background state: every turn starts with `UserPromptSubmit`, while a
   `/compact` spins without any hook. The pane shows working while it spins
   and goes back to in background after.
2. **Hooks** say what Claude waits for. Konvoy's hook script appends one line
   per event to `$XDG_RUNTIME_DIR/konvoy/events/<pane>`, which Konvoy watches:

   | Hook | Meaning |
   |---|---|
   | `SessionStart` | session id (for restart and restore), idle |
   | `UserPromptSubmit` | a new turn starts |
   | `PermissionRequest` | needs permission (question for `AskUserQuestion` and `ExitPlanMode`) |
   | `PreToolUse` on `AskUserQuestion` or `ExitPlanMode` | question |
   | `Notification` | `permission_prompt` and MCP elicitation dialogs as a backup |
   | `Stop`, `StopFailure` | done, or in background while its `background_tasks` list is not empty |
   | `SessionEnd` | exited |

   The script also passes the session's `CLAUDE_CONFIG_DIR`, so the account
   badge follows `/switch` right away. It leaves out events that say nothing
   about the pane's own chat:

   - `PreToolUse`, `PermissionRequest` and `StopFailure` with an `agent_id`.
     They come from a subagent or from a hidden copy of the chat that Claude
     Code runs by itself, such as the one that suggests the next prompt after
     a turn. Copies and background agents may not show dialogs: they run these
     hooks and are then refused, so nothing waits on screen. A dialog that does
     show, also a subagent's, fires `Notification` after about 6 seconds,
     which has no `agent_id`. Their API errors do not end the chat's turn.
   - `SessionStart` after a compact: the session goes on in the same process,
     with its background tasks.
   - Every event from a claude that runs inside another one in the pane, such
     as a `claude -p` that a chat starts. It inherits the pane's environment
     but is not the pane's chat.
3. **The processes.** Every 2 seconds a pane checks whether its claude process
   is still the same. A new one means an account switch, none means exited.
   A Claude over ssh, in a container or started with `exec` is not found below
   the shell: it shows exited once no shell is left or, if its hooks report,
   once a shell is in front.
   When a background task ends, Claude starts a turn by itself (it fires
   `UserPromptSubmit`), and that turn's `Stop` brings the new list. A shell
   stopped from Claude's task list may end without such a turn, so a pane in
   background whose list holds only shells turns done once no shell has run
   below claude for about 8 seconds. Command monitors count as shells there,
   because Claude Code lists them as such. Its own housekeeping tasks (dream,
   auto-mode scan, memory import) do not count.
4. **Declined dialogs.** Declining a permission fires no hook. When a dialog
   waits and the user presses Enter, Esc or a digit in that pane, and Claude
   neither starts working nor reports anything within 2 seconds, the dialog
   is taken as dismissed and the pane turns idle.

A dialog hook older than the last start of work is ignored, it was answered.
A pane that finishes while it has focus in the active window goes straight
to idle. A pane that shows `exited` offers a Restart button in its header,
which starts the account command again with `--resume` and the last session
id. The button types it into the shell, so it waits up to 10 seconds for the
shell to be in front. It knows a shell by the job control signals it ignores;
a program that ignores them too gets the command typed into it.

### Hooks setup

`konvoy --install-hooks` appends Konvoy's entries to every account's Claude
Code `settings.json` (symlinked files once) and shows what it adds first. It
never edits or removes other hooks, and Claude Code runs all hooks of an
event, so existing hooks keep working everywhere. `konvoy --remove-hooks`
removes exactly Konvoy's entries, `konvoy --hooks-status` lists them. An
account whose config folder does not exist is skipped with a message and
the install ends with an error; the folder is never created, so a typo in
`ConfigDir` cannot leave the hooks where no Claude Code reads them. The
hooks only observe. They print nothing and never return an allow or deny
decision. Outside a Konvoy pane (`KONVOY_PANE` unset) they exit at once.
They run synchronously, which keeps the events in order; each takes a few
milliseconds.

## Notifications

A KDE notification for needs permission, question and done, but only when
that pane is not on screen (hidden by focus mode or minimized) or the window
is not focused. Clicking it jumps to the pane and brings a minimized one
back. The notification itself makes no sound.

**Sound**, for stepping away from the screen while Claude works: the speaker
button in the sidebar's toolbar (also under the expand button of the collapsed
strip) or `Ctrl+Shift+B` turns it on and off, and the choice is kept for the
next start. It is off at first. While it is on, a short sound plays when a
pane stops working, that is when it goes from working or in background to
done, needs permission or question. It plays whether the pane is on screen or
not, since Konvoy cannot tell whether anyone is at the desk. In background
itself plays nothing, the done after the last task does. As with
notifications the stop must hold for 1.5 seconds, and panes that stop within
2 seconds of each other share one sound. The sound is the `sound` event in
`konvoy.notifyrc` (`completion-success` from the sound theme), so it can be
changed in KDE's notification settings for Konvoy. Do Not Disturb does not
silence it, turning off the system sounds does.

Konvoy's taskbar icon carries the number of panes that are done or wait for
a permission or an answer, sent with the `com.canonical.Unity.LauncherEntry`
signal that Plasma's task manager shows. At 0, and when Konvoy closes, the
number goes away.

## Usage block

For every account a block with the account badge and name, then one line
for the 5 hour and one for the 7 day limit. Each line has a bar in the
account colour, the percent (orange from 80, red from 95) and the reset
time. A click on any reset time switches all of them between the clock time
("04:30") and the time left ("2h 15m"), and the choice is kept for the next
start. The 7 day limit resets in a fixed rhythm, so once its reset has
passed the line shows 0 % and the next one, 7 days on, without waiting for a
session to report it. The next 5 hour window starts with a request, so until
then its line has no reset time. When no pane of an account is open, its bars
are dimmed and its name row says from when the numbers are.

* A small helper, `konvoy-usage` (Python, standard library only), collects
  the numbers and writes them to `$XDG_RUNTIME_DIR/konvoy/usage.json`. **It
  sends no requests, and neither does the window.** Every number comes from
  Claude Code itself.
* Konvoy starts it and stops it again, so it runs only while Konvoy shows the
  numbers.
* **Status line handoff.** Claude Code hands its status line the current 5
  hour and 7 day numbers after each request. `konvoy-statusline` takes that
  same input, and in a Konvoy pane (`KONVOY_PANE` is set) it writes the
  numbers to `$XDG_RUNTIME_DIR/konvoy/statusline/$KONVOY_PANE.json`, only
  when they change:

  ```
  {"config_dir": "/home/me/.claude",
   "five_hour": {"percent": 32, "resets_at": 1791945000},
   "seven_day": {"percent": 68, "resets_at": 1792393200}}
  ```

  `config_dir` is the session's `CLAUDE_CONFIG_DIR`, or `~/.claude` when it is
  unset. Konvoy removes a pane's file when the pane closes, and all of them
  when it starts, so while one exists for an account a pane of it is open and
  its numbers count as live.
* **Saved numbers.** Without such a file the helper takes the numbers Claude
  Code saved in its own state file (`cachedUsageUtilization`), or the last
  ones it had, whichever are newer. They can be hours old, hence the dimmed
  bars and the time. Claude Code saves its numbers only when `/usage` is
  opened, so they can also be days old.
* **Kept on disk.** A reboot empties the runtime folder, so the helper also
  writes its file to `konvoy-usage.json` in the XDG state folder
  (`~/.local/state`), only when the numbers change, and starts from it when
  `usage.json` is gone. A config given with `--config` keeps it as
  `<file>.usage.json` instead.
* **Extra command.** `[Usage] ExtraCommand` runs every `ExtraInterval`
  seconds (900 by default). The file keeps when it last ran, so restarting
  Konvoy does not run it again early. It prints
  `{"accounts": {"<config dir>": {...}}}`, and those fields land under `extra`
  for that account. The window shows `"resets": {"available": N,
  "expires_at": EPOCH}` as "★ 1 reset · expires 22 Oct 18:00".
* The header says when the file itself has stopped updating.

## Closing and restoring

* Closing a pane or the window asks first only while Claude works, waits
  for an answer or runs background tasks there. Middle click on a card or a header closes a pane.
* On the next start Konvoy restores the panes with their order, slot sizes,
  folders and accounts, and continues each chat with `--resume` and the
  last session id the pane saw. A program pane starts its command anew. A pane
  with a harness is saved with its `Harness`; if that is gone from the config,
  Claude Code opens in the folder with a new chat. Focus mode, the current pane, the minimized
  panes, the sidebar width and collapse and the window size come back too. The layout is saved
  a second after each change and on close, in `konvoystaterc` in the XDG
  state folder. A config given with `--config` keeps its own state next to
  it, so test runs never reopen the real panes. `--open` skips the restore.

## Build steps

| Step | Content |
|---|---|
| 0 | sidebar mockup at real size |
| 1 | window, panes, grid and focus mode, header bars, new pane dialog, shortcuts, close warning |
| 2 | state tracking, hooks setup, sidebar rows, notifications |
| 3 | usage block |
| 4 | drag resize and equal sizes, drag reorder, sidebar width and collapse, restore, continue chat list |

## Technology

C++ with Qt 6 and KDE Frameworks 6, built with CMake and extra-cmake-modules.
The usage helper and the hook script are separate small programs.
