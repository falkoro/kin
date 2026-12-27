.pragma library

// Dates, rhythms, kinds and sources in words, in the window's language. A
// binding passes translator.language along, so it is worked out again when
// the language changes.

// Text for a label whose HTML is Kin's own.
function escaped(text) {
    return String(text).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;");
}

function parse(iso) {
    if (!iso)
        return null;
    // A bare date is a day, not midnight in UTC.
    return iso.length === 10 ? new Date(iso + "T12:00:00") : new Date(iso);
}

function isoDay(d) {
    return d.getFullYear() + "-" + String(d.getMonth() + 1).padStart(2, "0") + "-" + String(d.getDate()).padStart(2, "0");
}

function shortDate(iso) {
    const d = parse(iso);
    return d ? Qt.locale().toString(d, qsTr("d MMM")) : "";
}

function dayDate(iso) {
    const d = parse(iso);
    return d ? Qt.locale().toString(d, qsTr("ddd d MMM")) : "";
}

function longDate(iso) {
    const d = parse(iso);
    return d ? Qt.locale().toString(d, qsTr("dddd d MMMM")) : "";
}

function time(iso) {
    const d = parse(iso);
    return d ? Qt.locale().toString(d, "HH:mm") : "";
}

// "09:12" today, "Sunday 21:40" this week, else "4 Dec, 09:12".
function when(iso, today) {
    const d = parse(iso);
    if (!d)
        return "";
    const day = isoDay(d);
    const days = Math.round((parse(today).getTime() - parse(day).getTime()) / 86400000);
    if (day === today)
        return Qt.locale().toString(d, "HH:mm");
    if (days >= 1 && days < 7)
        return Qt.locale().toString(d, "dddd HH:mm");
    return qsTr("%1, %2").arg(Qt.locale().toString(d, qsTr("d MMM"))).arg(Qt.locale().toString(d, "HH:mm"));
}

// "today", "tomorrow", "Thu 17 Dec"
function due(iso, today) {
    if (!iso)
        return "";
    if (iso === today)
        return qsTr("today");
    const days = Math.round((parse(iso).getTime() - parse(today).getTime()) / 86400000);
    if (days === 1)
        return qsTr("tomorrow");
    if (days === -1)
        return qsTr("yesterday");
    return dayDate(iso);
}

function late(days) {
    return days > 0 ? qsTr("%Ln days late", "", days) : qsTr("due today");
}

// How long since: days under two weeks, then weeks, then months.
function since(days) {
    if (days < 14)
        return qsTr("%Ln days", "", days);
    if (days < 70)
        return qsTr("%Ln weeks", "", Math.round(days / 7));
    return qsTr("%Ln months", "", Math.round(days / 30.4));
}

// Days from one ISO day to another.
function days(from, to) {
    return Math.round((parse(to).getTime() - parse(from).getTime()) / 86400000);
}

// "today", "yesterday", "12 days ago", "3 weeks ago", "2 months ago".
function ago(iso, today) {
    if (!iso)
        return qsTr("never");
    const n = days(iso, today);
    if (n <= 0)
        return qsTr("today");
    if (n === 1)
        return qsTr("yesterday");
    if (n < 14)
        return qsTr("%Ln days ago", "", n);
    if (n < 70)
        return qsTr("%Ln weeks ago", "", Math.round(n / 7));
    return qsTr("%Ln months ago", "", Math.round(n / 30.4));
}

function rhythm(code) {
    const m = /^(\d+)([dwmy])$/.exec(code || "");
    if (!m)
        return "";
    const n = parseInt(m[1]);
    switch (m[2]) {
    case "d": return n === 1 ? qsTr("daily") : qsTr("every %Ln days", "", n);
    case "w": return n === 1 ? qsTr("weekly") : qsTr("every %Ln weeks", "", n);
    case "m": return n === 1 ? qsTr("monthly") : qsTr("every %Ln months", "", n);
    default: return n === 1 ? qsTr("yearly") : qsTr("every %Ln years", "", n);
    }
}

// The folder's kinds name themselves; Kin's own five are named here.
function kind(key, kinds) {
    for (let i = 0; kinds && i < kinds.length; ++i) {
        if (kinds[i].key === key && kinds[i].label)
            return kinds[i].label;
    }
    switch (key) {
    case "client": return qsTr("client");
    case "lead": return qsTr("lead");
    case "collaborator": return qsTr("collaborator");
    case "maintainer": return qsTr("maintainer");
    case "friend": return qsTr("friend");
    case "": return qsTr("other");
    default: return key;
    }
}

function kinds(key, kinds) {
    for (let i = 0; kinds && i < kinds.length; ++i) {
        if (kinds[i].key === key && kinds[i].plural)
            return kinds[i].plural;
    }
    switch (key) {
    case "client": return qsTr("Clients");
    case "lead": return qsTr("Leads");
    case "collaborator": return qsTr("Collaborators");
    case "maintainer": return qsTr("Maintainers");
    case "friend": return qsTr("Friends");
    default: return key;
    }
}

// Where someone stands in outreach.
function outreach(status) {
    switch (status) {
    case "to contact": return qsTr("To contact");
    case "contacted": return qsTr("Contacted");
    case "replied": return qsTr("Replied");
    case "not interested": return qsTr("Not interested");
    default: return status || qsTr("none");
    }
}

// Who wrote a draft, and who changed it since: "by Claude, 09:12; changed by you".
function writtenBy(draft, today) {
    const by = qsTr("by %1, %2").arg(agent(draft.by)).arg(when(draft.written, today));
    return draft.changed_by ? qsTr("%1; changed by %2").arg(by).arg(agent(draft.changed_by)) : by;
}

// Who changed the signature last: "Signature last changed by Claude, 09:12".
function signedBy(signature, today) {
    if (!signature.changed)
        return "";
    const at = when(signature.changed, today);
    return signature.changed_by ? qsTr("Signature last changed by %1, %2").arg(agent(signature.changed_by)).arg(at)
                                : qsTr("Signature last changed outside Kin, %1").arg(at);
}

// The agent's name from an actor: "claude-code on laptop" → "Claude".
function agent(actor) {
    const client = (actor || "").split(" on ")[0];
    if (client.indexOf("claude") === 0)
        return "Claude";
    if (client === "window")
        return qsTr("you");
    return client;
}

function device(actor) {
    const parts = (actor || "").split(" on ");
    return parts.length > 1 ? parts[1] : "";
}

// A path or address inside a translated sentence, kept left to right so a
// right-to-left language doesn't move its slashes. Qt's text layout ignores
// the isolate marks (U+2066, U+2069), so this embeds instead.
function ltr(text) {
    return "\u202A" + text + "\u202C";
}

// A line's [via:: …] in words: "you told Claude, 4 Dec", "typed in Kin, 30 Nov",
// "email from Wouter".

function via(text, person, language, today) {
    const m = /^(\w+)\s*(.*)$/.exec(text || "");
    if (!m)
        return "";
    // Something from today reads by its time, which says more than the date.
    const time = /^\d{4}-\d\d-\d\d \d\d:\d\d/.test(m[2]) && m[2].slice(0, 10) === today ? m[2].slice(11, 16) : "";
    const date = time ? qsTr("today %1").arg(time)
               : /^\d{4}-\d\d-\d\d/.test(m[2]) ? shortDate(m[2].slice(0, 10)) : "";
    const first = (person || "").split(" ")[0];
    switch (m[1]) {
    case "said": return date ? qsTr("you told Claude, %1").arg(date) : qsTr("you told Claude");
    case "typed": return date ? qsTr("typed in Kin, %1").arg(date) : qsTr("typed in Kin");
    case "email": return first ? qsTr("email from %1").arg(first) : qsTr("from an email");
    case "note": return qsTr("from a note");
    case "import": return qsTr("imported");
    default: return m[1];
    }
}

// A change group's source in words: "you told Claude, 09:12".
function source(group, today) {
    const s = group.source || {};
    const at = when(group.at, today);
    if (group.kind === "job")
        return qsTr("typed in Kin, %1").arg(at);
    switch (s.kind) {
    case "typed": return qsTr("typed in Kin, %1").arg(at);
    case "email": return qsTr("%1 read an email, %2").arg(agent(group.actor)).arg(at);
    case "said": return qsTr("you told %1, %2").arg(agent(group.actor)).arg(at);
    case "import": return qsTr("imported %1, %2").arg(s.ref).arg(at);
    default: return qsTr("%1, %2").arg(group.actor).arg(at);
    }
}

function icon(group) {
    const kind = group.kind === "job" ? "typed" : (group.source || {}).kind;
    return kind === "email" ? "mail" : kind === "typed" ? "keyboard" : kind === "import" ? "card" : "prompt";
}

// The words before a row: Logged, Follow-up, Fact, Done, Snoozed…
function label(item) {
    switch (item.label) {
    case "entry": return qsTr("Logged");
    case "followup": return qsTr("Follow-up");
    case "fact": return qsTr("Fact");
    case "done": return qsTr("Done");
    case "snooze": return qsTr("Snoozed");
    case "not-now": return qsTr("Not now");
    case "drop-rhythm": return qsTr("Rhythm");
    case "clear-deck": return qsTr("Cleared");
    case "new": return qsTr("New person");
    case "merge": return qsTr("Merged");
    case "forget": return qsTr("Forgotten");
    case "undo": return qsTr("Undid");
    case "choose": return qsTr("Chosen");
    case "refused": return qsTr("Refused");
    case "outreach":
    case "set_outreach": return qsTr("Outreach");
    case "draft":
    case "change_draft": return qsTr("Draft");
    case "set_signature":
    case "add_signature_image":
    case "remove_signature_image":
    case "reset_signature": return qsTr("Signature");
    case "drop_draft": return qsTr("Dropped");
    case "mail_not_sent":
    case "mail_unsure": return qsTr("Outbox");
    default: return item.label;
    }
}

// A timeline type as a heading: "Coffee.", "Mail from Sanne."
function type(t, person) {
    const first = (person || "").split(" ")[0];
    switch (t) {
    case "mail in": return qsTr("Mail from %1.").arg(first);
    case "mail out": return qsTr("Mail to %1.").arg(first);
    case "call": return qsTr("Call.");
    case "coffee": return qsTr("Coffee.");
    case "meeting": return qsTr("Meeting.");
    case "met": return qsTr("Met.");
    case "note": return qsTr("Note.");
    case "message": return qsTr("Message.");
    default: return t ? t.charAt(0).toUpperCase() + t.slice(1) + "." : "";
    }
}
