# Konvoy design

Konvoy is one KDE window that runs several Claude Code or omp sessions side by
side and shows at a glance which of them is waiting for you.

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

Konvoy works with any number of Claude accounts, one or more. Nothing
in the code assumes a fixed count. Each account is an entry in the config
with a letter, a colour, the command that starts it and its config dir
(`CLAUDE_CONFIG_DIR`); an account that runs omp only has neither, but an
`OmpLogin` (see "Harnesses"). Accounts without a colour get the next one from a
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

An account runs two harnesses, Claude Code and omp, or omp only. The new pane
dialog picks one for each pane. The pane keeps its harness for its whole life,
through a restart and a restore: a restored omp pane stays one also while omp
is not found, says so and keeps its chat for Restart. Only a restored Claude
Code pane of an account that has become omp-only comes back as an omp pane,
and without its chat, which belongs to Claude Code. Claude Code stays the
primary one: the factory default, listed first.

* **What an account offers.** Claude Code, unless the account has an
  `OmpLogin` and neither `ConfigDir` nor `Command`: such an account runs omp
  only. An old config that relies on the `~/.claude` default keeps offering
  Claude Code. omp, whenever it is installed. When `omp` is not found, the
  drop-down leaves it out, except on an omp-only account, where it shows
  greyed with "omp not found". There is no list of harnesses per account.
* **Which one comes first.** The first that works, in this order: the
  account's `Harness`, `[General] Harness` (`claude` when missing), the other
  one. Claude Code works whenever it is offered, even without a login: it logs
  in by itself. omp works when the account's login can be named and omp keeps
  it (see "Logins"). `--open A:<folder>` takes the same rule, with no syntax of
  its own.
* **Where omp is.** Konvoy's own PATH often lacks omp's folder (`~/.bun/bin`,
  added in `~/.zshrc`). So Konvoy asks the user's interactive shell once at
  start, in the background, as the panes would run it, for its PATH,
  `XDG_DATA_HOME`, `PI_CONFIG_DIR`, `TMPDIR`, `TMP` and `TEMP`. When Konvoy
  finds `omp` itself, it keeps its own PATH and takes only the variables. It
  runs omp with that PATH (omp is a bun script and needs to find bun too) and
  with those variables, which pick omp's store and the temp folder its chat
  folder names start from (see the chats row and "Logins"). Until the shell has
  told the PATH, omp is pending; the shell is given 5 s at most, then Konvoy
  goes on with its own PATH. Detection, the login check and logging in run `omp` itself, not
  `OmpCommand`, so `omp` must be on Konvoy's PATH or the interactive shell's;
  `OmpCommand` only changes what the pane runs. Konvoy unsets `OMP_PROFILE` and
  `PI_PROFILE` at start, since an omp profile would move omp to another store,
  and a pane's command empties them again, and sets `PI_CODING_AGENT_DIR` to
  `OmpDir` again, after the shell's start files.
* **Which omp.** 19.0.0 or newer: the first with the background handoff
  (`compact` in `handoff` mode) the extension uses. An omp too old for `omp
  usage accounts` (it points to its help instead, or gives no list) is
  refused with that version in the reason; one in between is not detected.
  When the login check fails otherwise, the reason is omp's own error, cut to
  one short line and without emails.

| | Claude Code | omp |
|---|---|---|
| Command | `Command` | `OmpCommand`, `omp` by default (only what the pane runs; `omp` must still be on the PATH) |
| Chats | `ConfigDir/projects` | `OmpDir/sessions`, `OmpDir` is `~/.omp/agent` by default; for the default agent folder (`~/.omp/agent`, or `~/$PI_CONFIG_DIR/agent` when the shell sets `PI_CONFIG_DIR`) `$XDG_DATA_HOME/omp/sessions` once `omp config init-xdg` made `$XDG_DATA_HOME/omp`, both as the shell has them |
| Process | `claude` | `omp` (omp renames itself from `bun` at start) |
| Title | `◐`/`◑` while working, `✳` otherwise | `π ⠋ label` while working, `π > label` on your turn, `π ! label` while it waits for you |
| Events | Konvoy's hooks in the account's `settings.json` | Konvoy's omp extension |
| Login | the account's (`ConfigDir`) | the account's Claude login, else `OmpLogin`, picked from omp's logins |
| Usage | its status line | Konvoy's omp extension, from omp's own numbers |

### Logins

An omp pane is bound to its account's login, as a Claude pane is. The Claude
login in `ConfigDir/.claude.json` (`~/.claude.json` for `~/.claude`) decides;
`OmpLogin` counts only when there is none. Its email and organization pick
the matching one of omp's stored logins. omp keeps
all its logins in one place, and on its own it moves a session to another
login when the one it uses runs low (its reserve, the last 10 % by default),
runs out or sits idle for an hour. Every move sends the whole chat again,
because a prompt cache belongs to one login. Konvoy's extension restricts each
session to the account's login (omp's `sessions.restrict`): the main session
when it starts or switches, each subagent before its first request, since
subagents do not inherit a restriction. omp then never moves it, not even at
the limit: requests fail until the window resets, unless omp spends a saved
reset on that login (its `claudeResets` settings). Moving a chat to another
account is the user's choice: continue it in a new pane of that account.

`OmpLogin` is an email, or `<email>|org:<id>`; the `email:` in front is
optional, so omp's identity key can be pasted as it is. Organization names are
not taken. Only Claude logins (omp's `anthropic` provider) are bound; the
syntax leaves room for a provider in front later. `konvoy --omp-logins` prints
one ready `OmpLogin=` line per login omp keeps, with its organization's name
and the accounts bound to it, for each `OmpDir` the accounts use.

Konvoy refuses omp for an account when no login can be named, when omp does
not keep it, when an `OmpLogin` email has several organizations in omp and
names none, when the account's Claude login matches several of omp's logins,
when omp is not installed (once Konvoy knows where omp is), and when Konvoy's
extension cannot be read, as omp would start without it and use any of its
logins. In the dialog a refused entry is greyed with the reason below the
drop-down, and Open stays off when it is the account's only harness. A
restored pane, one from `--open` and a restart do not start omp: the pane's
shell prints the reason and the pane shows exited.

Only omp lacking the login is mended by logging in, so only that refusal
offers it; every other one stays as it is. In the dialog such an omp entry
stays choosable, the line below says while it is chosen that Open leads to
the login, and Open opens a pane whose shell logs in to omp instead of
starting it:
`PI_CODING_AGENT_DIR=<OmpDir> omp login anthropic`, the same omp and agent
folder the check runs (not `OmpCommand`), so the login lands where the check
looks. omp prints the sign-in link and opens it in the browser; the user signs
in with the account's login there. The login runs in `sh` in place of the
pane's shell, as a Ctrl-C that cancels it would also end the rest of the
shell's command line, or the pane's first shell itself. When omp's login ends,
whatever came of it, `sh` appends a `LoginEnded` line to the pane's event file
and starts a fresh shell, and the pane checks again as Restart does: with the
login in omp, omp starts in a fresh shell, bound as always. Unlike a click on
Restart, this check waits up to 10 s for the shell to have nothing in its
foreground, as the fresh shell's start files may still run programs; past
that the pane stays exited, and Restart starts omp. A login cancelled or
failed, or one the account is not bound to (another email, or another
organization than the one it names; omp keeps it, Konvoy leaves it there),
leaves the check as it was: the pane says what came of the login, and logs in
again only on Restart. It compares omp's logins before and after. With one new
login it names that and the one the account needs, by email, and by
organization only when the emails are the same. With no login in omp at all
the login did not finish. Else the list does not tell a cancelled login from
one that renewed another login omp had, so the pane only names the login still
missing. These lines go through a file next to the pane's event file, which
the shell prints and removes: typed as a command, their emails could end up in
the window title and the shell's history.
Restored panes and ones from `--open` print the reason with "Restart in the
header logs in to it here" rather than logging in at once, as several at once
would each open the browser; their Restart logs in. While omp's login runs the
pane shows exited, and its Restart does nothing until the login ends.

Restart checks again, and looks for omp
again in a fresh run of the shell, so an omp installed since is found; it
starts omp in a fresh interactive shell too (`exec $SHELL -i -c ...`), which
reads the PATH its start files set now. Restart's lookup does not make it
wait. The dialog and `--open` look in the PATH found before. The dialog never
waits for the shell: until it has answered, an omp choice shows as pending
("Looking for omp…", Open off) and fills in when it answers. Nor does a
restore: the window comes up at once and Claude Code panes start. An omp pane
shows starting, with "Looking for omp…" in the terminal's place, until the
shell has answered, failed or been given up; then it is checked and started
like any other, or says that omp was not found. A save meanwhile keeps its
harness and chat. Only `--open` waits before the window shows, up to about
5 s for that answer, and up to 15 s for omp's login check (see "Logins").

The check runs `PI_CODING_AGENT_DIR=<OmpDir> omp usage accounts --json` with the shell's PATH, `XDG_DATA_HOME` and `PI_CONFIG_DIR`, which
lists omp's logins (`{"accounts": [{"provider", "identityKey", "orgName"}]}`)
from its own store. It revalidates omp's credentials and can reach an auth
broker if one is configured. It runs when the dialog opens and before an omp
pane starts; panes restored together share one run per `OmpDir`. A layout
without omp panes never runs it. When Konvoy finds omp in its own PATH, the
check waits for the shell's variables all the same (5 s at most): they pick
the store, and the chat a restored pane continues, which is looked for only
after the check.

The only login problem outside the dialog: a set `OmpLogin` that differs from
the account's Claude login, which wins. The usage block shows "OmpLogin
ignored" on that account, with both logins in the tooltip and no email in the
row itself, checked again with every refresh (30 seconds), and omp warns once
when such a pane starts.

A chat that waits out a limit is sent again in full too: the cache lasts at
most an hour. So once the login has used `[Omp] HandoffAt5h` percent (95 by
default) of its 5 hour window or `HandoffAt7d` percent (99 by default) of its
7 day window (0 never, for that window), and the chat holds at least
`HandoffMinTokens` tokens (100000 by default), the extension runs omp's
handoff compaction after the turn, while the login still serves and its cache
is warm. It checks after every turn, also in the middle of a run: one run of
many turns would otherwise go from below the mark into the limit unchecked.
omp writes the handoff in the background and applies it between two turns,
so the run goes on meanwhile. The chat goes on from the handoff document and
the latest messages, which is what gets sent again later. Once per window
and chat, subagents included: a task subagent or vibe worker shares the
extension and the login of its omp process. A subagent's answer that calls
no tool, or only `yield`, ends its run and is not checked; once its run has
ended, a subagent is left out of the checks below until a new prompt or
directive starts it again, so a task subagent that waits to be parked gets
no handoff, while a vibe worker is checked for every directive. A chat
that ends no turn for a
while (a director waiting for its vibe workers, a session waiting for its
background jobs or in a long tool call, an idle worker) is checked once a
window shows past the mark in an answer of any session of the process, or in
omp's usage report, which the extension reads every 5 minutes and which also
counts what other panes on that login used. That check leaves a chat alone
whose cache is not warm: the handoff would send all of it. Warm means that
the chat's latest answer came in this omp process, on the pane's login and
from the model the chat still runs on, and that its cache has not run out
since. So a chat just restored, or taken up from another pane with `/resume`,
is left alone until its next answer, as is one that was idle too long or
switched to another model. How long the cache lasts comes from omp:
the kind of cache the answers wrote (`usage.cttl`) and the lifetime omp's
catalog gives the model for it, an hour or 5 minutes. omp's own refreshes of
an idle cache are not seen, so such a chat counts as cold early. The pane then
also says, once per window, how much of which window its account has used and
when it resets, whether or not a chat is handed off, and once more when the
window is used up. The numbers come from the
rate-limit headers of the latest answer in the omp process
(`anthropic-ratelimit-unified-5h-utilization` and `-reset`, the same for
`7d`) while they are at most 2 minutes old, else from omp's usage report for
that login, the cache entry omp's own sessions read and keep current from
those headers. A login that has already hit a limit, by those numbers or by a
429 answer, gets no handoff, which would be refused too, nor does a chat omp
is compacting already (by itself, or by a typed `/compact` or `/handoff`, until
it is done or the next input, or a run omp does not go on with by itself): a later turn or
check tries again. omp's title stays
still during a compaction, so at the end of a run,
while the extension checks the usage of a long chat and hands it off, it
shows omp's static working title (`π : label`), and it reports the turn over
after the handoff: the pane stays working until then. The check waits 5
seconds at most for omp's report, which is usually cached; without it the
turn has no handoff and the next turn checks again. A single turn that runs
from below the mark into the limit gets no handoff.

An omp pane's card and header show the title as `omp · <title>`.

### omp

omp runs no Claude Code hooks. Konvoy's extension, `konvoy-omp.ts` next to the
hook script, stands in for them: an omp pane's command gets
`--extension <path>` added, so nothing needs installing in omp. Outside a
Konvoy pane the extension does nothing. It writes the same lines to the
pane's event file as the hook:

| omp event | Konvoy event |
|---|---|
| `session_start`, `session_switch`, `session_branch` | `SessionStart`, with the session id once omp has written the chat |
| `agent_start` | `UserPromptSubmit` |
| `tool_approval_requested` | `PermissionRequest` |
| `tool_execution_start` of the `ask` tool | `PreToolUse` as `AskUserQuestion`: question |
| `plan_review_requested` | `PreToolUse` as `ExitPlanMode`: question |
| `agent_end`, unless another run follows at once | `Stop` with the background jobs still running |
| `auto_retry_start` waiting a minute or longer (a used-up window with omp's `retry.waitForUsageReset`, or a long retry-after), in any session | `Paused` with the end of the wait in epoch seconds in the background_tasks field |
| `auto_retry_end` of a paused session, once no session waits | `Resumed` |
| `session_shutdown` | `SessionEnd` |
| `session_start`, `session_switch`, `session_branch`, `before_agent_start`, `before_provider_request` | (binds the session to the account's login, see "Logins") |
| `turn_end`, `agent_end` | (checks for a handoff, see "Logins") |
| `after_provider_response` | (the login's windows from the rate-limit headers, for the handoff; a window past the mark has every session check and the pane say so) |
| `input` of a typed `/compact` (during a run: from the run's end) or `/handoff` (at once), `session_compact`, `auto_compaction_start`, `auto_compaction_end` | (holds omp's working title while omp compacts; a run that starts ends a handoff's hold, as omp shows it working then) |

The extension gets the account from Konvoy in the environment:
`KONVOY_ACCOUNT_DIR` (empty for an omp-only account), `KONVOY_ACCOUNT_NAME`,
`KONVOY_ACCOUNT_KEY`, `KONVOY_OMP_LOGIN`, `KONVOY_OMP_HANDOFF_AT_5H`, `KONVOY_OMP_HANDOFF_AT_7D` and
`KONVOY_OMP_HANDOFF_MIN_TOKENS`. omp itself gets `PI_CODING_AGENT_DIR=<OmpDir>`,
so it uses the logins and chats Konvoy checked. The extension takes the login in
Konvoy's order, Claude login first, and restricts each session to the one
stored login that matches, by the identity key omp gives it in its credential
snapshot: the same key `omp usage accounts` lists and `sessions.restrict`
matches (a login stored before omp kept organizations has the email alone).
Should none or several match after all, or the lookup fail, it restricts the
session to no Claude login, says so once, and looks again at the session's
next run or request, so a `/login` in the pane takes effect at once. When omp
refuses the restriction itself, omp may use any login, and the extension says
that once too. Requests
that omp sends under a provider session id of their own are restricted at
their first request, which names that id: those of side agents (its
advisor), and the main chat's first after a `/clear` or `/fresh`, which give
it a new random id that omp tells extensions of only in that request. omp
picks that request's login before extensions see it, so the first one can
still go out on another login. Its rate-limit headers are left out when the
answer names another organization than the login's, or when their resets do
not match the login's own usage report, which also catches a login of the
same organization. The restrictions stay when a session ends: omp sends
`session_shutdown` before it stops the run and the memory backends' last
requests, and lifts its own account pools only after them. All sessions of
the process share the one login, so a session omp revives under its id is
bound rightly.

It writes the bound login's 5 hour and 7 day windows and saved resets as the
pane's usage report (see "Usage block") from two sources. From the rate-limit
headers of each Claude answer of any session in the omp process, when the
numbers change and else once a minute at most, with `as_of` the time of the
answer: so the usage bar shows the numbers the handoff goes by. And after each
run and every 5 minutes from omp's usage report, only when it changed, with
`as_of` when omp fetched it; such a report older than the latest headers is not
written. omp's usage cache keeps each login's report for 5 minutes for all omp
processes; when it is stale, the read can make omp fetch fresh numbers. The
usage helper ranks the report by `as_of`, so numbers omp fetched minutes ago do
not replace newer ones from a Claude pane of the same account. The saved
resets come from omp's report; a report from headers carries the last ones it
had, or none before the first usage report, which leaves the helper's as they
are. Once Konvoy has closed the pane (its event file is gone), the extension
writes no more reports, also not one whose numbers were still on their way.

omp binds an extension to each of its subagents too; only the main session
counts, and a dialog only when the session has the terminal UI. A subagent's
dialog goes out without a session id, so the pane keeps the main chat. After a `Stop`
with jobs (`bash` shows as shell, `task` as subagent) the extension checks
them every 2 seconds, reports each change of the list, and an empty list once
it has stayed empty for 4 seconds. Its config dir field stays empty, so an omp
pane keeps its account.

The title gives working as for Claude, and `!` also says that omp waits for
the user, for the dialogs the extension does not hear of. Any other symbol
after `!` means the dialog closed, answered or declined, so the keys that end
a Claude dialog do not count in an omp pane. omp leaves the label out before
the session has a title or folder; the pane keeps the title it had. With omp's
`tui.titleState` setting off, the title is `π: label` with no state: the pane
takes the label, and its state comes from the extension's events alone. omp's
`tui.titlePrefix` (omp 19.4.3 on) puts its text and a space before either form
(`🔵 π > label`); the first `π` is the brand. Such a title counts only while omp
runs in the pane, and never one that starts with Claude Code's `◐`, `◑` or `✳`,
so a shell's or Claude's title with a `π` in it is not taken for omp's. A turn
ended with Esc still ends with `agent_end`, so it counts as ended like any other.

omp also goes on when it cannot load the extension, and then uses any of its
logins. It sets its title once its extensions are loaded and starts the
session right after, so an omp title for 15 s without a `SessionStart` from
the extension means it does not run: the pane says so above the terminal, and
its title says `omp without its login binding`. A dialog of another extension
holds up that start, so the time counts anew while omp shows `!`. omp is not
stopped. A `SessionStart` that comes after all takes the notice away, and so
does the end of omp. Each omp in the pane counts by itself, also one typed by
hand after the pane's own has ended, which runs without the extension unless
the user adds it. Without titles there is no notice.

A restart and a restore run `OmpCommand --extension <path> --resume <session
id>`, with `--allow-home` in the home folder, which omp would otherwise swap
for a temp folder.

omp writes a session file only once the chat has its first answer, and
`omp --resume` cannot find a chat before that. So the extension sends the
session id only once the file exists (every event carries it from then on),
and a `SessionStart` without one clears the pane's id: a new chat (`/new`)
has nothing to continue yet. A restart or restore continues an omp chat only
when its file is in `OmpDir/sessions`, and otherwise starts omp fresh. It
looks in the pane folder's project first, then in the other projects, as omp
does: `/move`, `/wt` or `/resume` can take a chat to another one. omp then
works in that chat's folder; when that folder is gone, it asks first whether
to move the chat into the pane's.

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
program has run, the shell back in front means it ended, and the pane shows
exited with the Restart button, which starts the command again.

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
* **Folder**: pinned folders first (a star pins or unpins, they keep the
  order they were pinned in), then recent folders, then a browse button.
  The last used folder is selected.
* **Conversation**: new chat (default), or continue one of the 15 latest
  chats in that folder, newest first, with their title and age. The list
  comes from the chosen account's `projects` folder (all accounts' before
  one is chosen), or its `OmpDir/sessions` folder for omp. A chat's title is
  its `/rename` name, else Claude's own title, else its last prompt, read
  from the end of the chat file. An omp chat's title is the one omp keeps in
  the first line of the session file, else its newest `title_change`, else
  its last prompt. Chats already open in a pane are listed but greyed out.
* **Harness**: a drop-down at the bottom with the harnesses the chosen account
  offers, the first that works selected (see "Harnesses"). An account with one
  harness shows that single entry, greyed out. omp's logins are read in the
  background when the dialog opens; until omp's place is known, an omp choice
  says "Looking for omp…" and Open stays off; until its logins are in, it says
  "Checking omp's logins…" and Open waits. The result only changes a
  drop-down the user has not touched: a choice made by hand stays while
  that harness can start (a refused one falls back to the preferred
  harness). A refused
  entry is greyed with the reason below. omp lacking the account's login is
  the exception: it stays choosable, though not picked first, and its pane
  logs in to omp before it starts omp (see "Logins"). A program greys the
  drop-down out with the folder and the conversation.

## States

| State | Icon | Meaning |
|---|---|---|
| working | animated | Claude is running |
| in background | blue, three dots | the turn is over, but background shells, monitors or subagents still run |
| paused | purple, pause bars | omp waits for a limit to reset before it retries; the card says until when |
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
   and goes back to in background after. In an omp pane a spin that starts
   while the pane is idle or done (omp compacting by itself, or a handoff of
   an idle chat) gives the pane back its state from before when it stops, so
   no turn counts as done and nothing notifies.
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
   - Every event from a claude that runs inside another agent, a claude, an omp
     or omp's daemon (`omp daemon`, which runs services and PTYs with the
     environment of the omp that asked), such as a `claude -p` that a chat
     starts. It inherits the pane's environment but is not the pane's chat. One
     whose parent has gone (started detached) cannot be told from the pane's own
     and counts. So does one whose process tree ends before Konvoy, as in a
     sandbox with its own PID namespace (`bwrap --unshare-pid`). In tmux or a
     container the hook may run too, but the pane shows exited: it finds no
     claude below its shell (see "The processes").
   - Every event in an omp pane: Konvoy sets `KONVOY_HARNESS` (`claude`, `omp`
     or `program`) for every pane, and no claude is an omp pane's own chat,
     also not one typed into its shell after omp ended.
3. **The processes.** Every 2 seconds a pane checks whether its claude process
   is still the same. A new one means an account switch, none means exited.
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
5. **omp's pauses.** A `Paused` event from Konvoy's extension shows paused
   until the time it carries, even while omp's title spins: the run stays
   open while omp sleeps until a limit resets, but nothing happens. At that
   time the pane goes back to what the title and the hooks say. `Resumed`,
   a `Paused` whose time is over, `UserPromptSubmit`, `Stop`, `StopFailure`,
   `SessionStart`, `SessionEnd` and omp gone without one end the pause
   earlier. A dialog that waits for you (of another session) shows over the
   pause. Closing a paused pane asks first.

A dialog hook older than the last start of work is ignored, it was answered.
A pane that finishes while it has focus in the active window goes straight
to idle. A pane that shows `exited` offers a Restart button in its header,
which starts the account command again with `--resume` and the last session
id. It does nothing while something else runs in the pane's shell (a claude
typed into an omp pane, which the pane does not take for its own), which
would get the command as its input.

### Hooks setup

This is for Claude Code. omp needs no setup: Konvoy passes its extension on
omp's command line (see "Harnesses"). The three commands skip omp-only
accounts with a note, and with no Claude Code account at all they end
successfully with nothing to do.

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
start. When no pane of an account is open, its bars are dimmed and its name
row says from when the numbers are.

* A small helper, `konvoy-usage` (Python, standard library only), collects
  the numbers and writes them to `$XDG_RUNTIME_DIR/konvoy/usage.json`. **It
  sends no requests, and neither does the window.** Every number comes from
  Claude Code or omp itself.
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
* **omp panes.** Konvoy's omp extension writes the same report for the
  login its pane is bound to, with the account's key in place of the config
  dir, when its numbers are from (`as_of`: the answer whose rate-limit headers
  it read, or omp's fetch, which omp caches for minutes), and the saved resets
  omp knows (their count, when the first expires, and each credit's expiry and
  count, from omp's `resetCredits`):

  ```
  {"account": "B", "as_of": 1791944712.4,
   "five_hour": {"percent": 32.1, "resets_at": 1791945000},
   "seven_day": {"percent": 68, "resets_at": 1792393200},
   "resets": {"available": 2, "expires_at": 1793000000,
              "expiring": [[1793000000, 1], [1794000000, 1]]}}
  ```

  The helper matches a report by its account key first, else by its config
  dir: Claude Code's reports know only `CLAUDE_CONFIG_DIR` and must keep
  following `/switch`. The newest numbers of an account win: an omp report
  counts from its `as_of`, a status line's from when its file was written.
  The saved resets come from the newest omp report that has the `resets` key
  (`"available": 0` when there are none; a report without the key does not
  know them yet and changes nothing). A credit whose expiry passed is taken
  off the count; the resets go when the account's only live report is a
  status line, and the extra command's resets win over omp's. An omp-only
  account has no config dir, so Konvoy passes it as `--account KEY=`: no
  saved numbers, no extra command, only its omp panes.

## Closing and restoring

* Closing a pane or the window asks first only while Claude works, waits
  for an answer or runs background tasks there. Middle click on a card or a header closes a pane.
* On the next start Konvoy restores the panes with their order, slot sizes,
  folders, accounts and harnesses, and continues each chat with `--resume`
  and the last session id the pane saw. A program pane starts its command anew. Focus mode, the current pane, the minimized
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
