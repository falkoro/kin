# The signature: a guide for whoever builds its editor

Kin puts one signature under every mail it sends. It is data, not HTML: a small
JSON object in Kin's folder. Kin checks it, and makes the HTML and the plain
text from it. There is no editor in Kin's window. This page has what you need to
build one, or to have an agent do it.

- **The shape:** [`src/signature.schema.json`](../src/signature.schema.json), a
  JSON Schema (2020-12). `kin signature schema` prints the one your version has.
- **Three ways in, one behaviour:** the command line, the HTTP API and MCP take
  the same JSON and give the same answers.
- **Agents may change it.** Every change is in the journal under its author's
  name, shows in Changes and can be undone. The send dialog says who changed the
  signature last.

## Start here

Only a name is needed. Kin lays the rest out itself:

```json
{
  "details": {
    "name": "Robin Example",
    "role": "Projects and partnerships",
    "organisation": "Example Studio",
    "phone": "+31 (0)20 555 01 23",
    "email": "robin@studio.example",
    "website": "www.studio.example",
    "address": "Voorbeeldstraat 12, Utrecht",
    "accent": "#1f6f5c",
    "image": "portrait"
  }
}
```

A phone number, an e-mail address and a website become links by themselves. A
square picture stands beside the text, a wide one (a logo) under it. `note` is a
small line at the end, for a registration number or a disclaimer.

The calls:

| To | Command line | `POST /api/…` | MCP tool |
|---|---|---|---|
| read it | `kin signature --json` | `signature` | `get_signature` |
| try one, without saving | `kin signature preview <json\|->` | `preview-signature` | `preview_signature` |
| save it | `kin signature set <json\|->` | `set-signature` | `set_signature` |
| add or replace a picture | `kin signature image <id> <file>` | `add-signature-image` | `add_signature_image` |
| take a picture away | `kin signature remove-image <id>` | `remove-signature-image` | `remove_signature_image` |
| take it from your mails | `kin signature reset` | `reset-signature` | `reset_signature` |

`kin signature set` also takes the details as flags: `kin signature set --name
"Robin Example" --role "Projects"`. Setting replaces the whole layout, so start
from the one you read. Pictures stay when the layout changes. There is no "only if
nobody changed it since": the last one set wins, and undo brings the other back.

Over HTTP every call needs a device token (see the README's "HTTP"):

```sh
curl -s https://kin.example/api/set-signature \
  -H "Authorization: Bearer $(cat ~/.config/kin/token)" \
  -d '{"signature": {"details": {"name": "Robin Example", "phone": "+31 20 555 01 23"}}}'
```

## Reading it

`signature` answers:

| Field | What it is |
|---|---|
| `signature` | the layout as it was set, or `null` when there is none |
| `rows` | the same written out as rows, also when it was set as `details` |
| `plain` | how it reads in the plain-text version |
| `links` | each link's `text`, its real `target`, and `named`: whether the text is that address itself |
| `alts` | each `text` that stands in for a picture, with its `image`: the picture itself doesn't say it, so show it beside a preview |
| `images` | the pictures: `id`, `type`, `width`, `height`, `bytes`; with `"images": true` in the call also `data`, in base64 |
| `warnings` | it works, but may not look as meant: a colour that is hard to read, a picture that will be blurred, white that Kin puts behind a picture with transparent parts |
| `version` | changes when anything that shows does |
| `problem` | why the saved one can't be used (a file changed by hand), or `""`. Until it is fixed, no mail goes |
| `changed_by`, `changed` | who changed it last and when; `""` for a change made outside Kin |

To turn `details` into a layout of one's own, take `rows`, change it and set it
as `{"rows": …}`. A signature has `details` or `rows`, never both.

## Showing a preview

`preview-signature` takes any of these, all optional:

| Field | |
|---|---|
| `signature` | the layout to try; without it, the saved one |
| `images` | pictures to try, as an object of id to base64; saved ones are there already |
| `text` | a mail to show above it |
| `draft` | the id of a waiting draft to show above it |
| `embed_images` | `true` puts the pictures in the HTML as `data:` addresses, so a browser shows them. Without it they are `cid:` names, as in the mail |

It answers `html` (a whole page), `plain`, `links`, `alts`, `warnings` and
`version`, and saves nothing. What `set-signature` would refuse it refuses too, for
the same reasons. With a mail above it, `links` also has each address in that mail
with a letter that may only look like another. The HTML comes from the function that builds the mail, so show it
as it is: in an `<iframe sandbox srcdoc="…">` as wide as a phone, 320 to 390
pixels. It has no scripts. Set your system or your browser to dark to see the dark
version; `color-scheme` on the frame does that in Firefox only.

## When something is wrong

A layout Kin can't use changes nothing. The answer has the status `refused` (exit
code 1, HTTP 422, `isError` in MCP) and names each field:

```json
{
  "status": "refused",
  "reason": "Signature not changed: details.website: a link starts with https://, mailto: or tel: (and 1 more)",
  "errors": [
    {"field": "details.website", "message": "a link starts with https://, mailto: or tel:"},
    {"field": "details.image", "message": "there is no picture \"photo\", nor any other; add it first"}
  ]
}
```

The schema has the shape only. What a text says or a picture is, Kin checks itself:
lengths (an emoji counts as two), links that name another place, pictures that
aren't there, widths that don't fit and colours that can't be read.

In a layout of rows a field reads `rows[0].columns[1].blocks[2].href`. For a
picture it is `id` or `data`, or `images.<id>` in a preview. The messages are English sentences you can show.

## A layout of your own

Rows hold columns, and columns hold blocks. This one has a round portrait beside
the text and a logo underneath:

```json
{
  "font": "serif",
  "rows": [
    {
      "columns": [
        {
          "width": 72,
          "valign": "middle",
          "blocks": [{"type": "image", "image": "portrait", "alt": "Robin Example", "width": 72, "radius": 36}]
        },
        {
          "gap": 18,
          "valign": "middle",
          "blocks": [
            {"type": "text", "text": "Robin Example", "size": 18, "weight": "bold", "color": "#1d3a5f"},
            {"type": "text", "text": "Example Studio"},
            {"type": "text", "text": "Partnerships", "color": "muted", "inline": true},
            {"type": "divider", "width": 180, "color": "#c9a227", "space": 8},
            {"type": "link", "text": "+31 20 555 01 23", "href": "tel:+31205550123", "size": 13, "space": 8},
            {"type": "link", "text": "Book a call", "href": "https://studio.example/call", "size": 13}
          ]
        }
      ]
    },
    {
      "space": 16,
      "columns": [
        {
          "blocks": [
            {"type": "image", "image": "logo", "alt": "Example Studio", "width": 150, "background": "#ffffff", "href": "https://studio.example"}
          ]
        }
      ]
    }
  ]
}
```

| On | Field | Values |
|---|---|---|
| the signature | `font` | `sans` (default) or `serif`, each the reader's own system font |
| | `direction` | `auto` (default, from the text), `ltr` or `rtl`; right to left turns the columns round too |
| a row | `space` | pixels above it, 0 to 40 |
| a column | `width` | pixels; without it, as wide as what is in it |
| | `gap` | pixels before it, 0 to 40; 16 without it |
| | `align` | `start`, `center` or `end` |
| | `valign` | `top`, `middle` or `bottom` |
| any block | `space` | pixels above it, 0 to 40 |
| `text`, `link` | `text` | one line; each line is a block of its own |
| | `size` | pixels, 10 to 24; 14 without it |
| | `weight` | `normal`, `semibold` or `bold` |
| | `color` | like `#1f6f5c`, or `muted`; leave it out for main text. One that can't be read on white is refused |
| | `inline` | `true` puts it on the line of the text before it |
| `link` | `href` | `https://…`, `mailto:` and one address (none with `?`, `&` or `%`), or `tel:` and digits |
| | `underline` | without it, only when the text isn't the address itself |
| `image` | `image` | the id of a picture you added |
| | `alt` | what it shows, or `""` when it only decorates; it can't be left out |
| | `width` | pixels, 8 to 320; the height follows |
| | `radius` | rounded corners; half the width makes a square a circle |
| | `background` | a colour behind a picture with transparent parts; white without it |
| | `href` | where a click on it goes |
| `divider` | `width`, `thickness`, `color` | 1 to 320 (28), 1 to 4 (1), and a colour (grey) that isn't white |

A signature for text that reads from right to left needs nothing special:

```json
{
  "details": {
    "name": "ليلى مثال",
    "role": "مديرة المشاريع",
    "phone": "+31 20 555 01 23",
    "email": "layla@studio.example"
  }
}
```

### Limits

- 1 to 12 rows, 1 to 3 columns in a row, 1 to 12 blocks in a column.
- A row is 320 pixels wide at most, so it fits a phone.
- 5,000 characters in all its texts, alt texts and links together.
- At least one text or link: many mail programs hide pictures at first.
- 4 pictures, 200 KB each, 400 KB together, 2000 pixels a side. Twice the width
  they show at is sharp on every screen.

With all of these at their most, under the longest mail Kin takes, a message stays
below the 3,000,000 bytes that `kin-graph` can hand to Microsoft 365.

## Pictures

PNG, JPEG and GIF. Kin looks at the bytes, not at the file's name. A camera's notes
(where a photo was taken), comments, other programs' data and anything after its
end are left out. So are colour profiles, since a browser goes by them and Kin's
window doesn't: export a picture as sRGB. What is left is what draws it. Kin
doesn't unpack that, so a program made for it could still hide bytes there. Of an animated GIF only the first picture stays, as that is what the
send dialog shows. A photo that a camera stored on its side is refused, since mail
programs disagree on which way up it goes; save it upright first. An SVG or a
picture from the web is refused too.

An id is 1 to 32 lower case letters, digits and dashes. Adding a picture under an
id that exists replaces it, wherever it shows. A picture that shows can't be
removed; set the layout without it first. Only pictures that show travel with a
mail, inside it (by Content-ID), so nothing is loaded from the web and nobody
learns that a mail was opened. They travel as `picture-1.png`, `picture-2.jpg`,
not under their ids.

Kin's window tries each picture before it sends, and refuses a damaged one. `kin
send` can't show pictures, nor whether one is damaged, and says so; look with
`kin preview` first.

A picture with transparent parts always gets a colour behind it, white if you name
none. White letters on a transparent ground would otherwise be invisible to you and
readable in a dark mail program.

## Links

Kin refuses a link whose text names another place than it goes to: `bank.example`
on a link to `https://evil.example`, or one phone number on a link to another. A
text without an address, like "Book a call", is fine; the send dialog, `kin send`
and the plain-text version then show where it goes. So they do for an address with
letters that may only look like others, in the form that gives them away
(`https://xn--…`), and for a phone number without its country. There is no `http://`, no
address with a name or password in it, and no hidden character anywhere.

In `details` a phone number or an address that can't be a sure link stays text: an
Italian number with `(0)`, since that 0 is sometimes dialled and sometimes not, or
an e-mail address with `&` in it.

## How it looks in mail programs

The HTML is tables with inline styles and system fonts. Colours get a lighter
version for a dark mail program, main text follows the program's own colour, and
with pictures blocked the alt texts and the layout stay.

- Outlook on Windows shows rounded corners as square ones.
- Some mail programs (Gmail among them) make their own dark colours and ignore
  Kin's.
- Kin's window draws the same HTML with Qt's rich text, always on white. That
  has no dark version, and shows a `background` with square corners.
  `kin preview <draft>`, or `o` in the send dialog, opens the real page in your
  browser.

## The card

For an MCP client that shows [MCP Apps](https://modelcontextprotocol.io/extensions/apps/overview),
such as Grok Bot, Kin's server at `/mcp` adds a card to `write_draft`,
`change_draft` and `preview_signature`, and a tool `show_draft` for one waiting
draft. It shows who the mail goes to, its subject, the mail with its signature,
where its links go, what stands in for its pictures, who wrote it, and "Waiting in your outbox. Send it in Kin."

**The card is read-only, and stays that way.** It has no button and calls no tool.
A click in a card reaches Kin as a tool call from the client, and Kin can't tell
your click from an agent's. So sending is only in Kin, where it can.

- **Restyle it** in one file: [`src/mailcard.html`](../src/mailcard.html), with
  its styles, its script and nothing from elsewhere. Keep the element ids, and
  keep putting text in as text (`textContent`). Kin reads the file when it is
  built, so build Kin again after a change.
- **Its data** comes in the tool result's `_meta["kin/card"]`, which a client keeps
  from the model: the answer of `preview-signature` with `embed_images`, and
  `draft` as `kin outbox --json` has it.
- **Its policy** (CSP) allows its own script by hash, its own styles and `data:`
  pictures. It makes the mail anew from a short list of elements and attributes,
  and its links go nowhere.
- **Who gets it:** a client that says so when it connects (the extension
  `io.modelcontextprotocol/ui`, for `text/html;profile=mcp-app`). One that shows
  cards but doesn't say so can use `/mcp?cards=1`. Any other client, and `kin mcp`
  on this computer, sees no trace of it.
- **To connect Grok Bot,** add `https://<your Kin>/mcp` as a custom MCP server with
  the header `Authorization: Bearer <a device token>` (`kin token add grok`). It
  runs in the cloud, so your server must be reachable from there, and what the
  tools and the card show goes to its makers.

## Where it is kept

`Kin/signature.json` has the layout and which file each picture is, and
`Kin/signature/` the pictures, each named after its contents. Up to 20 older ones
stay there so a change can be undone. A folder without them has no signature, and
needs nothing.

Kin must be this version on every computer you send from. With a signature on the
server, an older `kin send` says each time that it changed, and sends nothing.

**What a signature said before stays on disk,** also after a reset: its text in the
journal (`Kin/.kin/changes-*.jsonl`) and its pictures in `Kin/signature/`. `kin
forget` leaves both, even when the signature named that person. To remove them,
close Kin on every computer (stop the server if you have one) and run this where the
folder is:

```sh
cd ~/Kin
sed -i -e '/"file":"signature.json"/d' -e '/"op":"[a-z_]*signature/d' .kin/changes-*.jsonl
for f in $(ls signature | grep -E '^[0-9a-f]{32}\.'); do grep -qs "$f" signature.json || rm "signature/$f"; done
```

The signature you have now stays. Its earlier changes can't be undone after that,
and Kin says it was last changed outside Kin. A server's nightly backups keep the
old ones up to 30 more days. The page that `kin preview` or `o` made stays until you
log out, in `$XDG_RUNTIME_DIR/kin-preview`.
