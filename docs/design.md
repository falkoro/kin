# How Kin works

This is the design for contributors: what Kin is, the rules it keeps, and how
the pieces fit. The code is the final word; when the two disagree, fix one of
them.

## What Kin is

Kin is a personal CRM for one person, kept as a folder of plain Markdown files.
It is built for agents: you tell the agent you already use what happened, in
one sentence, and the agent records it in Kin with one call. Kin answers in
about a millisecond, says in words what it wrote, and keeps the change so you
can undo it.

Kin itself contains no language model. Agents call Kin; Kin calls an agent only
to hand over a sentence you typed into Kin's own command line (`kin tell`).

Kin runs in one of two ways, and every command works the same in both:

- **On one computer.** `kin` reads and writes a folder (`~/Kin` by default).
- **As a server.** `kin serve` runs the same binary in a container on a machine
  you own. Every computer and agent reaches it with its own device token, so
  there is one copy and nothing to sync.

## Principles

- **The files are the truth.** People and orgs are Markdown with front matter.
  Anyone can read them without Kin, and the index is rebuilt from them.
- **Kin patches; it never re-serialises.** A write inserts, ticks or changes
  exactly the lines it means to. Unknown keys, odd lines and your own
  formatting survive. The core tests check that a write changes only the lines
  it meant to.
- **Every line Kin writes says where it came from** (`[via:: …]`) and has a
  stable id (`^k-…`), so a change can be traced and undone.
- **No silent agent changes.** Every write, refused attempt and pending
  question goes to the journal. When Kin isn't sure who is meant, nothing is
  written: the change waits for you to choose.
- **Agents never confirm their own guesses.** Someone new who looks like
  someone already in Kin becomes a pending choice, not a near-duplicate.
- **Private stays on the computer it was written on.** See "Privacy".
- **No nagging.** Going quiet is capped at five people, and late follow-ups
  can be cleared in one action.

## The folder

```
Kin/
  people/sanne-bakker.md
  orgs/acme.md
  .kin/changes-<host>.jsonl     the journal, one file per machine that writes
  kin.toml                      shared settings: the kinds of people and their labels
```

A person file:

```markdown
---
id: p-7f3k
name: Sanne Bakker
kind: client
org: o-acme
aliases:
  - Sanne
emails:
  - sanne@acme.example
rhythm: 3w
how_we_met: Omarchy meetup, Utrecht, Oct 2026
---

## Next
- [ ] 2027-01-10 Send quote for 40 seats [via:: said 2026-12-14 09:12] ^k-81

## Facts
- Wants: about 25 seats → quote for 40 seats (2026-12-14) [via:: said 2026-12-14 09:12] ^k-82

## Timeline
- 2026-12-14 coffee: Wants a quote for 40 seats before 10 Jan. [via:: said 2026-12-14 09:12] ^k-80
- 2026-11-02 mail in: Asked about pricing. [via:: email <CA+x12@acme.example>] ^k-41

## Notes
Kin and agents never write below this heading.
```

The rules:

- **Front matter** is flat keys, block lists and bare `YYYY-MM-DD` dates, the
  way Obsidian writes it. Kin reads `id`, `name`, `kind`, `org`, `aliases`,
  `emails`, `phones`, `rhythm` (`2w`, `3w`, `1m`, `2m`…) and `how_we_met`, and
  leaves every other key alone.
- **The id is separate from the file name**, so renaming a file or an org
  keeps every link.
- **Timeline lines have a type:** `call`, `meeting`, `coffee`, `mail in`,
  `mail out`, `message` or `note`. Only two-way contact (call, meeting, coffee,
  mail out, message) resets the going-quiet clock.
- **A changed fact keeps its old value** on the same line:
  `Wants: about 25 seats → quote for 40 seats (2026-12-14)`.
- **Facts about an org go on the org's file.**
- **One bad file is reported and skipped**; it never stops the index.
  `kin lint` lists problems, and `kin lint --fix` repairs what it safely can.

## Writing: `record`

One sentence becomes one `record` call, which carries its whole effect:

```json
{
  "who": "Sanne from Acme",
  "entry": {"type": "coffee", "date": "2026-12-14", "text": "Wants a quote for 40 seats before 10 Jan."},
  "followups": [{"due": "2027-01-10", "text": "Send quote for 40 seats"}],
  "facts": [{"key": "Wants", "value": "quote for 40 seats"}],
  "source": {"kind": "said", "quote": "Had coffee with Sanne from Acme, she wants a quote for 40 seats before 10 Jan."}
}
```

Kin resolves `who` itself: an exact email or phone first, then the name with
accents, case and word order folded, then aliases, then the org ("Jan from
Acme"). It answers with one of these:

- `applied`, with the change id and an echo in words ("Coffee with Sanne
  Bakker, follow-up Sun 10 Jan 2027").
- `pending`, with the candidates, when it can't tell who is meant. The change
  waits until you choose (`kin choose`, or 1 2 3 in the window).
- `already_recorded`, when the same source was recorded before, so logging the
  same mail twice does nothing.
- `refused`, with the reason: a due date in the past without `allow_past`, a
  fact name with a colon, nothing to record. Each says in a sentence what
  wasn't saved and why. Refusals are journaled too.

Smaller calls exist for edits: `add_followup`, `complete_followup`,
`set_fact` and `create_person`.

A source is `{kind, quote, ref, title, at}`, where `kind` is `said`, `email`,
`calendar`, `github`, `import` or `typed`, and `ref` is something you can open:
a mail's Message-ID, an event id or a URL.

## The journal and undo

Every call that changes, or tries to change, the folder appends one line to
`.kin/changes-<host>.jsonl`. The line holds the time, the actor (who made the
call: "claude-code on laptop"), the source, the call itself, the status, and
for each edited line its file, id, and text before and after.

- One `record` is one change, so everything a sentence did is undone together.
- **Undo** finds lines by id and compares their text, so it survives lines
  moving. If you edited a line since, Kin says so and asks before restoring.
- **Merge** (`kin merge <keep> <gone>`) joins two people's Next, Facts and
  Timeline, keeps every source and rewrites links. It is one undoable change.
- **Forget** (`kin forget <person> --yes`) deletes the file and replaces that
  person's text in every journal with `[forgotten]`. It can't be undone. Its
  answer says plainly, with the date in words, that they stay in the nightly
  backups for 30 more days, until the last backup that holds them is pruned;
  Kin does not rewrite backups.
- **Seen** marks the changes you have looked at, so the window can show what
  agents did since.

## Importing contacts

`kin import vcard <file.vcf>` (or `i` in the window) reads a vCard file:
versions 2.1, 3.0 and 4.0, folded lines, quoted-printable and other
character sets, as phones and webmail export them. It takes each card's
name (`FN`, or `N` put together), emails, phones and organisation.

- The file is read on the client. Only the cards go to Kin, so a server
  never opens a file on anyone's computer.
- Nothing is written. Each card waits for a choice, with the people it may
  be: by email first, then phone (`+31 6…` and `06…` are the same number),
  then the whole name.
- Choosing someone adds the card's emails and phones they don't have yet.
  Choosing "New person" makes one, without a rhythm.
- `kin add-new` (Shift+A in the window) adds every card that matched no
  one. The rest still wait, since only you can say who they are.
- In the window the import is one group in To review, "212 people from
  contacts.vcf", a card at a time; Enter moves to the next card.
- Each choice is its own change, so it can be undone like any other.

### From another system

`kin import records <file.jsonl> --title "Imported from …"` moves people, orgs
and dated entries over from another system, one JSON object per line. The
format is described above `Writer::importRecords` in `src/writer.cpp`.

- It is written at once, not staged: the file is the operator's own, so
  there is nothing to choose. It runs on the folder itself, never through a
  server.
- It is one change, with source kind `import` and the title, so
  `kin undo <change>` takes the whole import back.
- Each item keeps its id from the other system as a ref, in `import_ref` and
  in each line's marker, so running it again adds only what is new. Nothing is
  matched by name: two people with one name stay two people.
- An entry's text may run to 4000 characters, since notes from elsewhere are
  often longer than a line Kin writes itself.

## Commands

The CLI is the API. Every command takes `--json`. The rule for exit codes:

- **0**: it worked.
- **1, with JSON on stdout**: the command ran but didn't succeed (refused,
  pending). Agents read the JSON.
- **1, with `kin: …` on stderr**: a plain error (bad arguments, no server).

| Read | Write | Upkeep |
|---|---|---|
| `today`, `due`, `quiet`, `who`, `show`, `search`, `people`, `changes` | `record`, `log`, `follow-up`, `fact`, `done`, `snooze`, `not-now`, `drop-rhythm`, `clear-deck`, `new`, `choose`, `seen`, `import`, `add-new` | `undo`, `merge`, `forget`, `lint` |

`kin --help` lists them with their arguments.

## The server

`kin serve` is the same binary, headless. It serves three things:

- `/api/<command>`: a POST with the command's JSON, answering exactly what
  `kin <command> --json` prints. A refused or pending write answers 422 with
  its JSON; a plain error answers 400.
- `/mcp`: the MCP tools over Streamable HTTP.
- `/health`: the only path that needs no token.

The CLI and the window send every command through one dispatch: to the folder
when no server is set, over HTTP when one is. There is one client path.

**Tokens.** Each computer gets its own device token (`kin token add laptop`),
sent as `Authorization: Bearer …`. The server stores only a hash. A lost
laptop is `kin token revoke laptop`. The token's name becomes the device in
the actor ("claude-code on laptop"), so the journal shows which computer did
what.

**One writer.** The server applies writes one at a time. In local mode a lock
file next to the cache does the same for the processes on one computer.

**HTTP.** The server is a small hand-written HTTP/1.1 parser that takes only
what Kin needs: a body with exactly one `Content-Length` (no
`Transfer-Encoding`), at most 8 MB. Anything else is refused with 400 or 413.
Before Kin is put behind any public hostname, check the parser against what
your proxy actually sends.

**Backups.** At 03:15 each night (the container's `TZ`) the server copies the
folder to `backups/<date>/` and keeps 30. `kin backup` makes today's copy on
demand. An offsite copy is up to you.

## Self-hosting with compose

```sh
cp .env.example .env              # set KIN_DATA to a folder of its own, and KIN_TZ
mkdir -m 700 <that folder>
docker compose up -d --build --wait
docker compose exec kin kin token add laptop
```

The container binds to `127.0.0.1` only, runs as the data folder's owner
(`KIN_UID`/`KIN_GID`), restarts unless stopped, and has a health check. On an
empty volume it creates the folder and prints how to add the first token.

On each computer:

```
~/.config/kin/kin.toml     [server] url = "https://…" (and [agent] command, model, own_settings)
~/.config/kin/token        this computer's token, mode 600
```

Reaching the server from other computers (a tunnel, a VPN, a reverse proxy) is
your choice; Kin only listens on loopback. Per-token scopes are planned before
Kin is ever offered on a public hostname.

## Privacy

- **Private facts** live in `~/.local/share/kin/private/<id>.md` on the
  computer where they were written, with mode 600. They are never sent to the
  server or to an agent. No command reads them except `kin private`, which
  prints only the path. A person's Markdown file holds no trace of them, so another
  computer simply doesn't show them, and the server's backups don't include
  them.
- `kin skill install` adds a Claude Code `permissions.deny` rule for that
  folder.
- The journal never holds private text.
- **The limit:** everything else an agent reads from Kin goes to that agent's
  model provider. The window says so.

## MCP

`kin serve` offers MCP at `/mcp`; `kin mcp` offers the same tools over stdio
for a local folder.

- **Read:** `find_person`, `get_person`, `list_due`, `list_going_quiet`,
  `search`.
- **Write:** `record`, `add_followup`, `complete_followup`, `set_fact`,
  `create_person`.
- **Upkeep:** `undo`, `merge` and `forget` only appear with `--scope upkeep`
  (or `/mcp?scope=upkeep`).

The server's instructions tell agents to resolve before writing, write only
what a source states, name the source and prefer `record`. Free text in
results is marked as quoted data, since Kin holds text other people wrote.

The upkeep scope is a guard rail against an agent doing something sweeping by
mistake, not authorization: any valid token can ask for it. Per-token scopes
come before any public hostname.

`kin skill [install]` prints or installs a short agent skill for Claude Code
(`~/.agents/skills/kin`, linked from `~/.claude/skills/kin`), adds the deny
rule, and registers Kin's MCP server at user scope. With a server, the entry is
handed to `claude mcp add-json` on stdin, so the token never appears in a
process list.

## The short form and `kin tell`

`kin tell "<sentence>"` records a sentence in the short form itself, at once:

```
[who ":"] type [past date] [text] (";" clause)*
clause: "follow up" when ["]text["]  |  "fact" key ":" value

Sanne: coffee; follow up fri "send quote"
```

Anything else goes to an agent as a job:

```
claude -p --setting-sources "" --strict-mcp-config --mcp-config <a 0600 file with Kin only>
  --tools "" --allowedTools "mcp__kin__*" --no-session-persistence
  --output-format stream-json --verbose --model haiku
  --append-system-prompt "<today's date, the timezone, Kin's rules>"
```

- The sentence goes on stdin, never on the command line.
- With a server, `kin tell` first registers the sentence (`/api/sentence`) and
  gives the agent `/mcp?sentence=<id>`. The id is single-use, tied to the
  device and valid for an hour, and the server stamps the exact sentence as
  the source of every write the agent makes, whatever the agent passes.
- Jobs run one at a time from `$XDG_STATE_HOME/kin/jobs`. The outcome is one
  of: applied, asked (the agent asked a question instead), not logged in, rate
  limited, partial (the part that was done is kept, with undo) and failed.
- The agent command and model are set in `kin.toml`. `--max-budget-usd` is
  added only when `ANTHROPIC_API_KEY` is set.
- `--setting-sources ""` leaves out your own Claude Code settings and hooks:
  they would slow every job's start and add their own text to what the agent
  reads. A login kept in those settings (an API key helper, say) is left out
  too; Kin then answers "not logged in" and names `own_settings = true` under
  `[agent]` in `kin.toml`, which gives the plain invocation.

**Speed.** `record` takes a median of 1.4 ms over HTTP on loopback, and 17 ms
as a `kin record` process. For the agent path, Claude Code's start-up up to a
connected Kin server takes a median of 0.12 s as Kin starts it, and 0.39 s
with your own settings and hooks (`own_settings = true`). A full run with a
model has not been measured yet. `tools/measure_agent.py` measures both ways
on a computer where Claude Code is logged in, with the board fixture and a
throwaway server, and writes the medians to `results.json`.

## The window

`kin` with no arguments opens the window: Today (Owed, Going quiet, To
review), People, Changes, and a person's page. It is Qt Quick over the same
commands as everything else: `Backend` calls `Dispatch`, so the window works
the same on a local folder and through a server, and never writes a file
itself.

- **Keyboard first.** Every action has a key, and `?` lists them all. Single
  keys rest while the line at the top has the keyboard.
- **No pushing, little polling.** While the window is active it asks for the
  newest change every 3 seconds, and reloads only when it changed. It stops
  when the window is inactive.
- **Private facts** are read from this computer's private folder, and only
  here.
- **Out of reach.** When the server doesn't answer, the window shows only
  that, with the address it tried, and tries again every 3 seconds. It never
  shows stale people as if they were current.
- It follows Omarchy's theme (light or dark, the accent, window rounding,
  text size) and language, live.

## Translations

Every visible string is `qsTr` in QML or `tr` in C++. `src/i18n/en.json`
lists them all, and one catalog per language maps English to its
translation, with plural forms where a count is shown. The window follows
the language picked under Omarchy's Setup > Region > Language, falling back
to English per string.

Danish and Arabic were written alongside the window and checked in its looks
(Arabic reads right to left). The other languages are machine translations,
made with `scripts/i18n-sync.py` (`pending`, then `translate` per language),
which checks every placeholder and plural form before it writes a catalog.
A correction from someone who speaks the language is welcome. The catalog
tests in `kin_tests` fail when a string has no English entry, a catalog
holds a string Kin no longer has, or a translation drops a placeholder.

Dates are written through four Qt date patterns, `d MMM`, `ddd d MMM`,
`dddd d MMMM` and `ddd d MMM yyyy`, which are translated like text, so each
language orders the day and month its own way (`M月d日`, `d. MMM`). A test
formats a date with every translated pattern and fails when one doesn't show
the day once and the month.

In a right-to-left language the window mirrors, and every cell in a row sets
its alignment, so a name or line written left to right still lines up with
the cells around it. A path inside a sentence is embedded left to right, so
its slashes stay put.

## Tests

`bin/test` builds and runs every suite offscreen:

- `core_tests`: front matter, person files, dates, the index, the writer and
  `record`, undo, merge, forget, lint, the private store, settings, the short
  form, agent jobs, backups and reading vCards.
- `test_cli.py`: the binary as an agent drives it, including `kin tell` with a
  fake agent (`tests/fake_agent.py`), `kin skill install` in a temporary
  home, and `tools/measure_agent.py` with the fake agent.
- `test_mcp.py`: MCP over stdio.
- `test_server.py`: `kin serve` over HTTP, tokens, MCP over HTTP, the HTTP
  parser's refusals, forget and backups.
- `kin_tests`: the window, driven by keys on the board fixture, locally and
  through a throwaway server, failing on any QML warning; and the catalogs.

`tests/container_test.sh` builds the image and checks it end to end, and CI
runs it as its own job. `tests/fixtures/board` is a folder of made-up people,
as of Mon 14 Dec 2026, used by the window's looks and for timing the agent
path. Every person in the tests is made up, and addresses use `.example`.

## Prior art

Other projects keep people in plain files or reach them through agents, and
are worth reading:

- **orbit** (github.com/tobiaswuerth/orbit) keeps a Markdown CRM that agents
  write over MCP, with sources and a duplicate guard, and uses Obsidian as its
  window. Kin's file conventions follow similar lines.
- **people-context** has a privacy gate and an audit trail for what agents may
  read, kept in SQLite.
- **Monica** is a long-running open-source personal CRM with a web app.
