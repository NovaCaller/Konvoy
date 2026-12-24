<h1><img src="icons/io.github.tobias2909.konvoy.svg" width="40" height="40" align="absmiddle" alt=""> Konvoy</h1>

Konvoy runs several Claude Code or omp sessions side by side in one KDE window.
Every session is a real Konsole terminal, and a slim sidebar shows which one is
at work, which one waits for you and which one is done. Below that it shows how
much of the 5 hour and 7 day limits each of your Claude accounts has used and
when they reset.

I made Konvoy mainly for my own use, so it follows the way I work. It is shared
as it is, in case it helps someone else.

![Four Claude Code sessions in Konvoy with the sidebar on the left](docs/screenshots/overview.png)

*One session asks for a permission, one is done, one has its tests running in
the background and one is still at work.*

## Features

* Real Konsole terminals that run the unchanged `claude`, so everything Claude
  Code does works as usual
* A card per session in the sidebar with its state, whether it works, waits
  for a permission or an answer, is done, still has tasks running in the
  background, waits for its limit to reset (omp, which sleeps until then) or
  has ended
* A session only looks selected while your typing goes into it. A click on the
  sidebar's empty space deselects them all, so one that finishes in plain
  sight still shows done
* A notification when a session out of sight needs you
* A number on Konvoy's taskbar icon counts the sessions that are done or wait
  for you
* A sound when a session stops working, for when you step away from the
  screen. The speaker button in the sidebar or `Ctrl+Shift+B` turns it on and
  off
* Several Claude accounts side by side, each in its own colour. Every new
  session asks which account to use, and an account at its limit shows
  greyed out there
* Every account can run Claude Code or [omp](https://omp.sh), or omp only.
  The new pane dialog picks the harness for each session, the first one that
  can start in the order your config gives. An omp session stays on its
  account's login, and a long chat is handed off before that login runs out,
  so it is not sent again in full. omp sessions report their usage too
* Other terminal programs can get a pane too, such as a chat with a local
  assistant. Listed in your config, they show up in their own row of the new
  pane dialog and get the same states, notifications and sound when they set
  their title the way Claude Code does
* A program can have a block of its own in the sidebar: one line about its
  state and a few buttons, both from a command it names in your config
* The 5 hour and 7 day usage of every account with its reset times. A click on
  a reset time shows the time left instead
* Focus mode shows one session big while the sidebar keeps an eye on the rest
* The button at the right end of a session's header minimizes it: it keeps
  running and keeps its card in the sidebar, and a click on the card brings it
  back
* The mouse wheel over the sidebar steps through the sessions on screen
* Press and hold a card to move its session, or drag a session's header onto
  another one to swap the two
* The sidebar can shrink to a slim strip that still shows every state
* After a restart every session comes back in its place and continues its chat
* A new session starts fresh or continues one of the recent chats in its folder
* `Alt+1` to `Alt+9` jump to a session, `Ctrl+Shift+T` opens a new one,
  `Ctrl+Shift+M` minimizes the current one, `Ctrl+Shift+E` turns focus mode on
  and off and `Ctrl+Shift` with the arrow keys moves the current session
  around

<p>
<img src="docs/screenshots/focus.png" width="49%" alt="Focus mode on the session that asks for a permission">
<img src="docs/screenshots/collapsed.png" width="49%" alt="The sidebar shrunk to a slim strip">
</p>

*Focus mode, and the sidebar shrunk to a strip.*

## Install

Konvoy needs Claude Code or omp (19.0.0 or newer), KDE Frameworks 6 with
Konsole, CMake and extra cmake modules to build, and bash and Python 3 for its
helpers.

```sh
git clone https://github.com/Tobias2909/Konvoy.git
cd Konvoy
cmake -B build -DCMAKE_INSTALL_PREFIX=~/.local
cmake --build build
cmake --install build
cp konvoyrc.example ~/.config/konvoyrc
```

Then list your accounts in `~/.config/konvoyrc`. The example explains every
line, and one account is enough. If you use omp only, change the copied
example first: as it is, its account runs `claude`, and Claude Code is offered
for every account that is not omp-only, so its panes fail with
`claude: command not found`. An account is omp-only when it has an `OmpLogin`
and neither `ConfigDir` nor `Command`: drop those two lines and add
`OmpLogin=<your email>`. The first omp pane you open for it logs in to omp
there; `konvoy --omp-logins` then prints the line with its organization.

If you use Claude Code, last, Konvoy adds its hooks to the Claude Code settings
of every account in your config. They tell Konvoy what each session is doing.
It shows them before it writes, and your other hooks stay as they are. An
omp-only setup has no Claude Code account to add them to, so it can skip this
step.

```sh
konvoy --install-hooks
```

Konvoy now sits in your application menu. `konvoy --remove-hooks` takes the
hooks out again.

omp needs no hooks: Konvoy hands omp its own extension when it starts it. An
omp session runs on its account's login only, the account's Claude Code login
or else its `OmpLogin`, and omp needs that login too. When omp lacks it, an
omp pane opened from the new pane dialog logs in to it first: it runs
`omp login anthropic` in the account's `OmpDir`, you sign in in the browser,
and omp starts once it has that login. Other omp panes say what is missing,
and their Restart button logs in. `konvoy --omp-logins` prints a ready
`OmpLogin` line for each login omp has.

The usage helper and the window send no requests of their own. The omp
extension does: it starts the handoff compactions, which are model requests on
the account's login, and its usage reports can make omp refresh its usage
numbers. The login check runs `omp usage accounts`, which revalidates omp's
credentials and can reach an auth broker if one is configured. omp sessions
report the numbers omp has for their login. For Claude Code, the usage numbers
are the ones it hands to its status line after every answer. To pass them on,
add these two lines to your status line script.

```sh
input=$(cat)
printf '%s' "$input" | ~/.local/lib/libexec/konvoy-statusline
```

Without a status line of your own, `~/.local/lib/libexec/konvoy-statusline` can
be the whole status line command. It prints nothing. An account without an
open session shows the last numbers Konvoy saw, kept in `~/.local/state` so
they outlive a reboot, or the ones Claude Code saved when those are newer,
dimmed and with their time.

## Not an official anything

Konvoy is one person's own program and is not made by, endorsed by or
connected to Anthropic. Claude and Claude Code are Anthropic's.

## License

MIT. See [LICENSE](LICENSE).
