# Kin

![Kin's Today screen: follow-ups you owe, people going quiet, and what agents wrote since you looked](docs/screenshot.png)

Kin is a personal CRM kept as plain Markdown files, one per person. It is
built for agents: you tell Claude Code what happened, and it records the whole
sentence in Kin with one call. Every write says where it came from and can be
undone. A small window answers "who do I owe what today". Kin also keeps track
of outreach: agents and you draft e-mails, and only you send them. Kin runs on one
computer, or as a small server in a container that each of your computers and
agents reaches with its own token.

Kin contains no language model. [docs/design.md](docs/design.md) explains how
it works in depth.

The window follows Omarchy's language. Its catalogs other than English, in
`src/i18n/`, are machine translations; corrections are welcome.

- [Self-hosting](#self-hosting)
- [The client](#the-client)
- [Local mode, without a server](#local-mode-without-a-server)
- [Using Kin](#using-kin): the short form, keys, importing contacts, commands, HTTP, MCP
- [Outreach and e-mail](#outreach-and-e-mail)
- [Privacy](#privacy)
- [The files](#the-files)
- [Tests](#tests)

## Self-hosting

The server is the same `kin` program, built without the window, in a
container. It keeps one copy of your people, so there is nothing to sync.

### Start it

From a checkout of this repository:

```sh
cp .env.example .env    # then edit it, see below
mkdir -m 700 data       # the folder KIN_DATA names; it must belong to KIN_UID
docker compose up -d --build --wait
```

`.env` holds four settings:

| Setting | Default | What it is |
|---|---|---|
| `KIN_DATA` | `./data` | The folder on the host that holds `Kin/`, `backups/` and the device tokens. |
| `KIN_TZ` | `UTC` | Kin's timezone. "Today", due dates and the nightly backup follow it. |
| `KIN_UID`, `KIN_GID` | `1000` | Who the server runs as, so the files stay yours (`id -u`, `id -g`). |
| `KIN_PORT` | `7350` | The port. It is published on `127.0.0.1` only. |

The container restarts unless stopped and has a health check. On an empty data
folder it creates `Kin/` and says in its log that there are no device tokens
yet (`docker compose logs kin`).

### The first token

Each computer gets its own token. Name it after the computer:

```sh
docker compose exec kin kin token add laptop
```

It prints the token once. The server keeps only a hash of it. The token's name
shows up in the journal ("claude-code on laptop"), so you can see which
computer did what.

```sh
docker compose exec kin kin token list
docker compose exec kin kin token revoke laptop    # a lost laptop
```

### Adding a laptop

On the server, run `kin token add` with the laptop's name, as above. Then, on
the laptop, [build and install the client](#the-client) and:

```sh
mkdir -p ~/.config/kin
(umask 077; cat > ~/.config/kin/token)    # paste the token, then Ctrl+D
```

Point the client at the server in `~/.config/kin/kin.toml`:

```toml
[server]
url = "https://kin.example"
```

Check it with `kin health` (no token needed) and `kin due` (uses the token).

### Backups

At 03:15 each night, in `KIN_TZ`, the server copies `Kin/` to
`backups/<date>/` in the data folder and keeps the last 30. Each backup is a
plain, complete copy of the folder. To make today's copy now:

```sh
docker compose exec kin kin backup
```

An offsite copy is up to you. Private facts are never on the server, so they
are not in these backups (see [Privacy](#privacy)).

### A hostname in front of it

The compose file publishes Kin on `127.0.0.1` only. How other computers reach
it is your choice:
an SSH forward, a VPN, a tunnel, or a reverse proxy. For example, from a
laptop:

```sh
ssh -N -L 7350:127.0.0.1:7350 you@your-server
```

with `url = "http://127.0.0.1:7350"` in that laptop's `kin.toml`.

If you put a hostname in front of it, know this first:

- Tokens travel as `Authorization: Bearer …`, so use HTTPS.
- Every valid token can do everything, including `forget`. Per-token scopes
  are planned; until then, keep the hostname behind your own access control.
- `/health` answers without a token, with Kin's version and how many people
  it holds.
- The HTTP parser is small and strict. It takes a body only with exactly one
  `Content-Length` (no `Transfer-Encoding`), up to 8 MB, and refuses anything
  else with 400 or 413. Check that your proxy sends requests that way.

More in [docs/design.md](docs/design.md#the-server).

## The client

### Build and install

Kin needs Qt 6 (Core, Network, Gui, Qml, Quick, Quick Controls 2, DBus),
CMake 3.21 or newer, a C++20 compiler, and Python 3 for the tests. On Arch:

```sh
sudo pacman -S --needed base-devel cmake qt6-base qt6-declarative qt6-svg qt6-wayland python
```

Then:

```sh
bin/build
cmake --install build --prefix ~/.local
```

This installs `kin` to `~/.local/bin` (with `kin-graph`, for
[Microsoft 365](#send-through-microsoft-365), next to it), and a desktop entry and
icon so Kin shows in your launcher. Run `kin` with no arguments to open the window.

### Settings

`~/.config/kin/kin.toml` (all keys are optional):

```toml
[server]
url = "https://kin.example"   # leave out for local mode
edit = "kitty ssh -t you@your-server vim /srv/kin/Kin/{file}"   # KIN_DATA is /srv/kin

[agent]
command = "claude"
model = "haiku"
max_budget_usd = 0.05
own_settings = false

[mail]
from = "Robin Example <robin@example.com>"
command = "msmtp"
```

| Key | What it does |
|---|---|
| `[server] url` | The server. Without it, Kin works on a local folder. |
| `[server] edit` | With a server, the command the window runs to edit a person's file (`e`). `{file}` becomes the file's path inside the folder, such as `people/sanne-bakker.md`. Without it, the window copies that path. |
| `[agent] command` | The Claude Code command that gets sentences the short form doesn't cover. Default `claude`. |
| `[agent] model` | The model it uses. Default `haiku`. |
| `[agent] max_budget_usd` | A spending cap per sentence, passed only when `ANTHROPIC_API_KEY` is set. Default `0.05`. |
| `[agent] own_settings` | `true` starts the agent with your own Claude Code settings and hooks. Kin leaves them out by default, so a job starts faster; turn this on if your login lives in those settings (an API key helper, say). |
| `[mail] from` | Your name and address, as they go in the mails you send. Sending is off without it. |
| `[mail] command` | The sendmail-compatible program that sends them, such as `msmtp`. Sending is off without it. See [Outreach and e-mail](#outreach-and-e-mail). |

The token lives in `~/.config/kin/token`, mode 600. In the environment,
`KIN_SERVER` overrides the url, `KIN_TOKEN` the token file, and `KIN_DIR` the
local folder.

### Connect Claude Code

```sh
kin skill install
```

This does three things:

1. Installs a short agent skill in `~/.agents/skills/kin/SKILL.md`, linked
   from `~/.claude/skills/kin`. A real folder already at that link is left
   alone.
2. Adds `Read(~/.local/share/kin/private/**)` and
   `Edit(~/.local/share/kin/private/**)` to `permissions.deny` in
   `~/.claude/settings.json`. The file as it was is kept once as
   `settings.json.kin-backup`.
3. Registers Kin's MCP server with Claude Code at user scope: the server's
   `/mcp` with this computer's token, or `kin mcp` in local mode. With a
   server, the entry goes to `claude mcp add-json` on stdin, so the token never
   shows in a process list. Claude Code then keeps the token in
   `~/.claude.json`, readable only by you.

`kin skill` without `install` prints the skill.

## Local mode, without a server

Leave `[server]` out of `kin.toml` and Kin reads and writes `~/Kin` on this
computer (or the folder in `KIN_DIR`). The first write creates it. Every
command, the window and `kin skill install` work the same way. A lock
makes processes on one computer write one at a time. `kin add-new` after an
import adds everyone in one go: with thousands of new people, other writes wait
and may say that nothing was changed, and the nightly backup of a server waits
too.

After an update, restart every Kin program that uses the same folder: the
window, `kin mcp` in your agents, and a server, which has to be the same
version. An older Kin still running reads the folder before it waits for its
turn, so it can still lose a change.

The folder is plain files, so your usual backup covers it.

## Using Kin

### The short form and `kin tell`

The line at the top of the window (Space) and `kin tell` take one sentence.
A sentence in the short form is recorded at once, with no agent:

```
[who ":"] type [past date] [text] (";" clause)*
clause: "follow up" when ["]text["]  |  "fact" key ":" value
```

The type is `call`, `meeting`, `coffee`, `mail in`, `mail out`, `message` or
`note`. For example:

```sh
kin tell 'Sanne: coffee; follow up fri "send quote"'
kin tell 'Sanne: call yesterday, agreed on 40 seats; fact Seats: 40'
kin tell --about Sanne 'mail out; follow up next week send the deck'
```

A past date is a word or two such as `yesterday`, `mon`, `3 days ago`,
`10 dec` or `2026-12-10`. A follow-up date is one such as `tomorrow`, `fri`,
`next week`, `in 2 weeks`, `10 jan` or `2027-01-10`; it is never in the past.

Anything else goes to the agent as a job: `claude -p` with Kin's tools only,
the sentence on stdin, and that sentence stamped as the source of every write.
Jobs run one at a time; `kin jobs` lists them. The full rules are in
[docs/design.md](docs/design.md#the-short-form-and-kin-tell).

### Keys in the window

Press `?` in the window for this list. Single keys rest while the line has the
keyboard: Space gives it the keyboard, Esc takes it back.

**Everywhere**

| Key | Does |
|---|---|
| Space | Tell Kin what happened |
| Esc | Leave the line, or go back |
| `/` | Search people |
| `t` `p` `c` | Today, People, Changes |
| Ctrl+Z | Undo your last action |
| Ctrl+Shift+Z | Redo |
| `b` | Outreach |
| `i` | Import contacts from a .vcf file |
| `?` | Show or hide the shortcuts |
| `q` | Quit |

**Owed, Going quiet, People**

| Key | Does |
|---|---|
| ↑ ↓ | Move |
| ← → | Between Today's columns |
| Enter | Open their page |
| `d` | Done |
| `s` | Snooze to tomorrow; again for a week |
| `n` | Not now; ask again next month |
| `r` | Drop the rhythm for this person |
| `x` | Clear the deck of late items |
| Tab | Next kind of person |

**To review, Changes, a person**

| Key | Does |
|---|---|
| `1` `2` `3` | Choose who a sentence meant |
| Del | Drop a waiting sentence |
| Enter, Shift+A | Next imported card; add everyone new |
| `u` | Undo the selected change |
| Shift+U | Undo all from that sentence or email |
| `o` | Open where it came from |
| `e` | Edit their file |
| Shift+E | Edit the private facts |
| `m` | Merge with another person |
| Shift+Del | Forget this person |
| `a` | Mark all as seen |

**Outreach, and `w` and `g` on a person's page too**

| Key | Does |
|---|---|
| `w` | Write an e-mail; Ctrl+Enter puts it in the outbox |
| `g` | Set where they stand in outreach |
| ← → | Between the people and the outbox |
| Enter | Open their page, or change the draft |
| Shift+S | Read a draft as it will go; then Ctrl+Enter sends it, `p` shows its plain version and `o` opens it in the browser |
| Del | Drop the draft |

### Importing contacts

Export your address book as a vCard file (phones and webmail offer one), then
press `i` in the window or run:

```sh
kin import vcard contacts.vcf
```

Nothing is written yet. Each card waits in To review, as one group ("212
people from contacts.vcf"), with the people in Kin it may be: by email, then
phone, then the whole name. Pick one with `1` `2` `3` to add the card's
emails and phones to them, or "New person". Enter moves to the next card,
and Shift+A (or `kin add-new`) adds every card that matched no one. The file
is read on your computer; only the cards go to the server.

### Commands

Every command takes `--json`. Exit 0 means it worked. Exit 1 means either a
plain error, with the reason on stderr, or a write that was refused or is
waiting for you, with its JSON on stdout. `kin --help` lists the arguments.

| Command | What it does |
|---|---|
| `kin` | Open the window |
| `kin today` | Everything the Today screen shows |
| `kin due` | Follow-ups due today or late |
| `kin quiet [--limit N]` | People past their rhythm, at most 5 |
| `kin who <text>` | Who a name, email or id means |
| `kin show <person>` | One person |
| `kin search <text>` | Lines that mention it |
| `kin people [--kind K]` | Everyone, with the kinds and their counts |
| `kin changes [--since DATE\|ID] [--sentence ID] [--limit N]` | The journal |
| `kin record <json\|->` | An entry, follow-ups and facts in one call |
| `kin log <person> <what> [--type T] [--when W] [--follow-up WHEN WHAT] [--source TEXT]` | Log one entry |
| `kin follow-up <person> <when> <what> [--allow-past]` | Add a follow-up |
| `kin fact <person> <key> <value>` | Set a fact |
| `kin done <person> <line>` | Tick a follow-up, by its id or its text |
| `kin snooze <person> <line>` | Snooze a follow-up |
| `kin not-now <person>` | Pause their rhythm for a month |
| `kin drop-rhythm <person>` | Stop tracking their rhythm |
| `kin clear-deck [--drop]` | Move late follow-ups to next Monday, or drop them |
| `kin new <name> [--kind K] [--org O] [--email E] [--yes]` | Add a person |
| `kin choose <pending> <person\|new\|drop>` | Settle a write that waits for you |
| `kin seen` | Mark To review as read |
| `kin outreach [--status S]` | Who stands where in outreach, with their last contact and next follow-up |
| `kin set-outreach <person> <status>` | `to contact`, `contacted`, `replied`, `not interested`, or `none` |
| `kin draft <person> --subject S [--to ADDRESS] <text\|->` | Write an e-mail; it waits in the outbox |
| `kin outbox [draft]` | The drafts that wait and who wrote them, or one in full |
| `kin change-draft <draft> [--to ADDRESS] [--subject S] [--text TEXT\|-]` | Change a draft |
| `kin drop-draft <draft>` | Drop a draft |
| `kin import vcard <file.vcf>` | Stage a contacts file; nothing is written until you choose |
| `kin add-new` | Add every imported card that matched no one |
| `kin import records <file.jsonl>` | Move another system's people, orgs and notes in, at once, as one change |
| `kin undo [change] [--edit N] [--restore-anyway]` | Undo a change, the last one by default |
| `kin merge <keep> <gone>` | Join two people into one |
| `kin forget <person> --yes` | Delete a person and their text in the journal; can't be undone (nightly backups keep them up to 30 more days) |
| `kin lint [--fix]` | List problems in the files, and fix what is safe |
| `kin send <draft>` | Send one draft, from a terminal, after you read it and type `send` |
| `kin preview <draft>` | Open a draft in your browser as it would go, signature and pictures too |
| `kin signature` | The signature under every mail; `set`, `image`, `remove-image`, `preview`, `reset` and `schema` change or check it (see [the guide](docs/signature.md)) |
| `kin tell <sentence\|-> [--about P]` | The short form at once, anything else to the agent |
| `kin jobs [run]` | The agent's jobs, or run the queued ones |
| `kin private <person>` | The path of their private facts file |
| `kin mcp [--scope upkeep]` | Kin's tools for an agent, over MCP on stdio |
| `kin skill [install]` | Print the agent skill, or install it for Claude Code |
| `kin serve [--data DIR] [--port 7350] [--bind 127.0.0.1]` | Run the server |
| `kin token add\|revoke <device> [--data DIR]`, `kin token list` | Manage device tokens |
| `kin health [--url URL]` | Check that a server answers |
| `kin backup [--data DIR]` | Make today's backup now |
| `kin --help`, `kin --version` | |

### HTTP

The server answers `POST /api/<command>` for every command from `today`
through `lint` in the table above. The body is the command's arguments as
JSON, and the answer is exactly what `kin <command> --json` prints. A refused or waiting write
answers 422 with its JSON; a plain error answers 400. The signature's commands
have names of their own there: see [the guide](docs/signature.md).

```sh
curl -s https://kin.example/api/record \
  -H "Authorization: Bearer $(cat ~/.config/kin/token)" \
  -d '{"who": "Sanne", "entry": {"type": "call", "text": "Agreed on 40 seats."},
       "source": {"kind": "said", "quote": "called Sanne, agreed on 40 seats"}}'
```

Every path except `/health` needs a token. The design doc has the
[record call](docs/design.md#writing-record) in full.

### MCP

The server offers MCP over Streamable HTTP at `/mcp`. In local mode,
`kin mcp` offers the same tools over stdio. `kin skill install` registers the
right one with Claude Code. By hand, in local mode:

```sh
claude mcp add --scope user kin -- kin mcp
```

With a server, it is an HTTP entry with this computer's token, which
`kin skill install` hands to `claude mcp add-json --scope user kin -` on stdin:

```json
{"type": "http", "url": "https://kin.example/mcp",
 "headers": {"Authorization": "Bearer <this computer's token>"}}
```

- **Read:** `find_person`, `get_person`, `list_due`, `list_going_quiet`,
  `search`, `list_outreach`, `list_drafts`, `get_signature`, `preview_signature`.
- **Write:** `record`, `add_followup`, `complete_followup`, `set_fact`,
  `create_person`, `set_outreach`, `write_draft`, `change_draft`, `drop_draft`,
  `set_signature`, `add_signature_image`, `remove_signature_image`,
  `reset_signature`. No tool sends.
- **Upkeep:** `undo`, `merge` and `forget` appear only with
  `kin mcp --scope upkeep` or `/mcp?scope=upkeep`. This is a guard rail
  against a sweeping change by mistake, not a permission: any valid token can
  ask for it.

A client that shows MCP Apps cards, such as Grok Bot, gets one with a draft: the
whole mail as it would go, read-only, with no way to send it. See
[The card](docs/signature.md#the-card).

Free text in results is marked as quoted data, since Kin holds text other
people wrote.

## Outreach and e-mail

Kin keeps where someone stands in your outreach: to contact, contacted,
replied or not interested. It is one line in their file, next to the
follow-ups you already keep. E-mails are written as drafts, by you or by an
agent, and wait in the outbox until you send them, one at a time.

![Outreach: people by where they stand, and the outbox with who wrote each draft](docs/outreach.png)

### Set up sending

Kin hands a mail to a program on your computer that speaks sendmail, the way
`git send-email` does. [msmtp](https://marlam.de/msmtp/) is a small one. Set it
up for your mail account first (on Arch, `sudo pacman -S msmtp`), and check that
it sends on its own. Your password belongs in msmtp's settings; Kin never asks
for it, sees it or stores it.

`~/.config/msmtp/config`, mode 600:

```
defaults
auth on
tls on

account example
host smtp.example.com
port 587
user robin@example.com
passwordeval "secret-tool lookup mail robin"
from robin@example.com

account default : example
```

Then tell Kin, in `~/.config/kin/kin.toml` on that computer:

```toml
[mail]
from = "Robin Example <robin@example.com>"
command = "msmtp"
```

`command` may have arguments, such as `msmtp -a example`. Kin adds `-i` and the
one address, and starts the program directly, never through a shell. With a
server this is still a setting of your own computer: the server never sends.

### Send through Microsoft 365

Many organizations have turned off SMTP sign-in. `kin-graph`, installed next to
`kin`, takes msmtp's place there: it hands each mail to Microsoft Graph, which
also puts it in Sent Items. It signs in as an app of its own, without a browser
and without you, so it also works on a computer with no screen. It needs a work
or school account and, once, someone with two roles in Entra ID: Cloud Application
Administrator for steps 1 and 2, and Exchange Administrator for step 3. Personal
outlook.com accounts and the national clouds don't work with it.

An assistant can do steps 1 to 6 with you. Step 7 is yours. The addresses and
ids below are made up.

**1. Register the app.** In the [Entra admin center](https://entra.microsoft.com),
open App registrations → New registration. Name it `Kin`, keep it to this
organization only, and leave the redirect URI empty. From its Overview, note the
**Application (client) ID** and the **Directory (tenant) ID**. Under API
permissions, remove `User.Read` and add nothing: `Mail.Send` granted here would
let the app send as *everyone* in the organization. Step 3 grants it for your
mailbox alone.

**2. Give it a certificate.** On the computer that sends, make it in a new folder
that only you can open:

```sh
mkdir -p ~/.config/kin && mkdir -m 700 ~/.config/kin/new &&
(umask 077; cd ~/.config/kin/new && openssl req -x509 -newkey rsa:3072 -nodes -days 365 -subj /CN=kin-graph -keyout graph.pem -out graph.crt && cat graph.crt >> graph.pem)
```

Upload `new/graph.crt`, never `graph.pem`, under Certificates & secrets →
Certificates. `graph.pem` holds the private key: it stays on this computer, mode
600. Then put both in their place:

```sh
cd ~/.config/kin && mv new/graph.pem new/graph.crt . && rmdir new
```

If there was a `graph.pem` already, this replaces it, and it stays in use until
then. Make sure first that nothing but Kin uses it. Once step 6 works, delete the
old certificate in Entra ID. The same steps renew it, once a year. If
`mkdir` says that `new` exists, an earlier try stopped halfway: look what is in it
before you remove it.

A client secret works too. Make one under Client secrets, run this, paste its
**Value**, and press Enter and Ctrl+D. Don't paste it into a chat with an
assistant.

```sh
mkdir -p ~/.config/kin && mkdir -m 700 ~/.config/kin/new &&
(umask 077; cat > ~/.config/kin/new/graph-secret) &&
cd ~/.config/kin && mv new/graph-secret . && rmdir new
```

If kin-graph ever says that one of these files isn't closed to everyone else,
someone may have read it: make a new one instead of only running `chmod`.

**3. Let it send as chosen mailboxes only.** This is Exchange Online's
[RBAC for Applications](https://learn.microsoft.com/exchange/permissions-exo/application-rbac),
which replaced application access policies. From Entra's **Enterprise
applications** page for `Kin`, take the **Object ID**; the one under App
registrations is another and doesn't work. Then, in PowerShell 7 (any computer,
`Install-Module ExchangeOnlineManagement` first):

```powershell
Connect-ExchangeOnline -Device
New-ServicePrincipal -AppId 00000000-aaaa-bbbb-cccc-000000000001 -ObjectId 00000000-aaaa-bbbb-cccc-000000000002 -DisplayName "Kin"
New-ManagementScope -Name "Kin senders" -RecipientRestrictionFilter "UserPrincipalName -eq 'robin@mail.example'"
New-ManagementRoleAssignment -Name "Kin sends" -App 00000000-aaaa-bbbb-cccc-000000000001 -Role "Application Mail.Send" -CustomResourceScope "Kin senders"
```

If Exchange says to run `Enable-OrganizationCustomization` first, as it can in a
small or new organization, stop there. That command changes the whole
organization, so it is up to the organization's administrator; an assistant asks
first and never runs it on its own. It is needed once. After it, repeat the
command that failed.

For a second mailbox, add `-or UserPrincipalName -eq 'sales@mail.example'` to the
filter. Test it with your mailbox, and with a colleague's:

```powershell
Test-ServicePrincipalAuthorization -Identity 00000000-aaaa-bbbb-cccc-000000000001 -Resource robin@mail.example | Format-Table
```

`InScope` must be True for yours and False for the other. The test doesn't see
what was granted in Entra ID, which adds to this, so check that API permissions
is still empty. A change takes 30 minutes to 2 hours to work.

**4. Tell kin-graph.** In `~/.config/kin/graph.toml`:

```toml
[graph]
tenant = "00000000-aaaa-bbbb-cccc-000000000003"    # Directory (tenant) ID
client = "00000000-aaaa-bbbb-cccc-000000000001"    # Application (client) ID
senders = "robin@mail.example"                     # more than one: "a@mail.example, b@mail.example"
certificate = "graph.pem"                          # next to this file, or a full path
```

With a client secret, `secret_file = "graph-secret"` takes the place of
`certificate`. Or `secret_command = "secret-tool lookup kin graph"`: a command
that prints the secret, from a password manager or a key vault, without asking
you anything. It isn't run through a shell. A file with a key or a secret must be
yours and mode 600, or kin-graph refuses it.

A sender is the name the mailbox signs in with (its user principal name), which
must also be the address it sends from.

**5. Tell Kin.** In `~/.config/kin/kin.toml`:

```toml
[mail]
from = "Robin Example <robin@mail.example>"
command = "kin-graph"
```

Kin has one sender per computer. If `~/.local/bin` isn't on your desktop's
`PATH`, write the full path of `kin-graph`.

**6. Check it.** `kin-graph --check` reads the settings, signs in and sends
nothing. It says when `Mail.Send` was granted for everyone after all. It can't see
whether the mailbox exists or whether the app may send as it: `Mail.Send` has no
way to ask that. Only a mail shows it.

**7. Send yourself a mail,** at a terminal:

```sh
kin new "Robin Test" --email robin@mail.example
kin draft "Robin Test" --subject "A test from Kin" "Did this arrive?"
kin outbox           # shows the draft's id
kin send d-7f3k      # that id
```

It should be in your inbox and in Sent Items. If Kin says it isn't sent, it also
says what to do, and you can send it again. `kin forget "Robin Test" --yes`
cleans up.

**If Kin isn't sure a mail was sent,** wait a few minutes, then look in Sent Items
and also in Drafts. Microsoft takes a mail in first, keeps it in Drafts, and moves
it to Sent Items once it is on its way. In either folder, it was accepted: answer
`sent`, and don't send it again, also not from Drafts. Only when it is in neither
after a few minutes, answer `not sent`.

**To withdraw access,** delete the app registration in Entra ID: that also takes
away what it may do in Exchange. To replace a lost computer's certificate or
secret only, delete that one under Certificates & secrets. A sign-in from before
that can still work for an hour or so. Then remove `graph.toml`, `graph.pem` and
`graph-secret`, and `command` from `kin.toml`. `Remove-ManagementScope "Kin
senders"` tidies up Exchange.

**The limit.** Whatever can read the certificate's key or the secret, or can run
`secret_command`, can send as these mailboxes without Kin, from any computer, and
without you confirming anything. That includes an agent with your shell. Give the
app no more mailboxes than you send from.

### Send one

1. Someone writes a draft: `w` in the window, `kin draft`, or an agent. It goes
   to one address that person has in Kin.
2. Press `b` for Outreach, → for the outbox, and Shift+S on a draft. Kin shows
   the sender, the recipient, the subject and the mail as its receiver gets it,
   with your signature and its pictures. Under it are the things a picture or a
   link doesn't say itself: where each link goes, and the words that stand in for
   a picture.
3. Ctrl+Enter sends exactly that. In a terminal, `kin send <draft>` shows the
   plain version and those same things, and waits until you type `send`. It can't
   show a picture, nor whether one is damaged; `kin preview <draft>` shows them.

After that the draft is gone from the outbox, the Timeline has a "mail out" line
with the subject and the mail's Message-ID, someone "to contact" is "contacted",
and they are no longer going quiet. Undo can't unsend a mail, and says so.

- **It changed while you read**, the draft or your signature. Kin sends nothing
  and shows it again.
- **It failed.** Kin says why; the draft stays.
- **Kin isn't sure.** When the computer or the mail program stops halfway, or
  the program ends with an error that doesn't rule out that the mail went, the
  draft is marked unsure and can't be sent again until you say what happened.
  Look in your Sent folder (with Microsoft 365, after a few minutes, and
  [in Drafts too](#send-through-microsoft-365)), then press Shift+S or run
  `kin send` again to answer. Some providers don't put mail sent this way in Sent; msmtp's own log
  (`logfile`) also tells you.
- **Not interested.** Someone with that status can't be mailed until you change
  it. An agent may set it, but only you can take it back.

### Your signature

One signature goes under every mail, with pictures if you like, the same on every
computer. Only a name is needed; Kin makes it look right:

```sh
kin signature image portrait ./me.jpg
kin signature set --name "Robin Example" --role "Projects" --phone "+31 20 555 01 23" --image portrait
kin signature preview
```

You can also ask your agent. It may change the signature, but not in silence:
every change is in Changes under its author's name, can be undone, and the send
dialog says who changed it last. For colours, columns, a logo or another order,
and for building an editor on top, see [the guide](docs/signature.md).

Every mail goes out in two versions, plain text and HTML that Kin makes from the
same text. Drafts stay plain text; nobody can put HTML in one.

### What it doesn't do

- **Kin does not read mail.** An answer counts once it is recorded: tell Kin or
  your agent ("mail in from Sanne, she likes it"), and "contacted" becomes
  "replied".
- No sending to several people, sequences, scheduled mail, cc or bcc.
- No attachments, no HTML of your own, no tracking pixels or open tracking, and
  nothing in a mail that loads from the web.

**The limit.** Agents have no way to send through Kin: no MCP tool, no HTTP
command, no `--yes`. In a shell Kin recognises exactly two kinds of agent:
Claude Code (it sets `CLAUDECODE=1`), and any program that sets `KIN_ACTOR` to a
name other than `cli` or `window`. `kin send`, and a window they opened, refuse
those, and they can't take back a "not interested". Any other agent with a
terminal looks like you, and one that wants to can pretend to be you or run
msmtp or kin-graph itself. Kin can't stop that; what your agent may run is up to the agent's
own permissions.

## Privacy

- **Private facts** live on the computer where you wrote them, in
  `~/.local/share/kin/private/<id>.md`, mode 600. Open them with Shift+E on a
  person's page, or at the path `kin private <person>` prints. The window on
  that computer shows them; no command and no agent tool reads them, and they
  never go to the server or to an agent. Their Markdown file holds no trace of
  them, so other computers don't show them and the server's backups don't
  contain them. The journal never holds private text.
- **Everything else** an agent reads from Kin goes to that agent's model
  provider. The window says so.

**The limit.** Kin keeps private facts out of its own tools. Claude Code is a
different matter. The `permissions.deny` rules that `kin skill install` adds
fence Claude Code's Read, Edit, Grep and Glob tools. They do not stop a shell
command: an ordinary Claude Code session that can run shell commands can still
`cat` the private folder.

- The agent that the window and `kin tell` start is safe. It runs with Kin's
  tools only (`--tools ""`, `--allowedTools "mcp__kin__*"`), so it has no
  shell and no file tools.
- An ordinary Claude Code session with shell access is not fenced. Keep that
  in mind before you write something private on a computer where you run one.

## The files

A person is one Markdown file, such as `Kin/people/sanne-bakker.md`:

```markdown
---
id: p-7f3k
name: Sanne Bakker
kind: client
org: o-acme
emails:
  - sanne@acme.example
rhythm: 3w
---

## Next
- [ ] 2027-01-10 Send quote for 40 seats [via:: said 2026-12-14 09:12] ^k-81

## Facts
- Wants: about 25 seats → quote for 40 seats (2026-12-14) [via:: said 2026-12-14 09:12] ^k-82

## Timeline
- 2026-12-14 coffee: Wants a quote for 40 seats before 10 Jan. [via:: said 2026-12-14 09:12] ^k-80

## Notes
Kin and agents never write below this heading.
```

- **Front matter** is flat keys and lists. Kin reads the keys it knows and
  leaves the rest alone.
- **`## Next`** holds follow-ups, **`## Facts`** holds facts (a changed fact
  keeps its old value), and **`## Timeline`** holds what happened, newest
  first.
- **`## Notes`** is yours alone.
- Every line Kin writes says where it came from (`[via:: …]`) and has a stable
  id (`^k-…`), so it can be traced and undone. Kin changes only the lines it
  means to; your own formatting survives.
- `outreach: to contact` in the front matter is where someone stands. Drafts
  live in `Kin/drafts/`, one file each. The signature is `Kin/signature.json`,
  with its pictures in `Kin/signature/`. Folders without these need nothing.
- Orgs live in `Kin/orgs/`, the journal in `Kin/.kin/`, and the kinds of
  people in `Kin/kin.toml`.

The full format is in [docs/design.md](docs/design.md#the-folder).

## Tests

```sh
bin/test
```

This builds Kin and runs every suite offscreen: the core, the window, the
command line, MCP and the server. Arguments go to `ctest`, so `bin/test -V`
shows each test as it runs. `tests/container_test.sh` builds the server image
and checks it end to end; it needs Docker with Compose and curl.

## Prior art

Other projects keep people in plain files or reach them through agents. Two
are worth reading, with thanks:

- **orbit** (github.com/tobiaswuerth/orbit) keeps a Markdown CRM that agents
  write over MCP, with sources and a duplicate guard. Kin's file conventions
  follow similar lines.
- **people-context** has a privacy gate and an audit trail for what agents may
  read. Kin's private facts take up the same concern.

## License

MIT. See [LICENSE](LICENSE).
