#include "personfile.h"

#include <QRandomGenerator>
#include <QRegularExpression>

namespace {

const QRegularExpression &idTail() {
    static const QRegularExpression re("(?:^|\\s)\\^([A-Za-z0-9-]+)\\s*$");
    return re;
}

const QRegularExpression &viaTail() {
    static const QRegularExpression re("\\s*\\[via::\\s*([^\\]]*)\\]\\s*$");
    return re;
}

// A line split into its text, its via and its id.
struct Tail { QString body; Via via; QString id; };

Tail splitTail(const QString &line) {
    Tail tail;
    QString rest = line;
    if (const auto m = idTail().match(rest); m.hasMatch()) {
        tail.id = m.captured(1);
        rest = rest.left(m.capturedStart()).trimmed();
    }
    if (const auto m = viaTail().match(rest); m.hasMatch()) {
        tail.via = parseVia(m.captured(1));
        rest = rest.left(m.capturedStart());
    }
    tail.body = rest.trimmed();
    return tail;
}

QString withTail(const QString &body, const QString &via, const QString &id) {
    QString line = body;
    if (!via.isEmpty())
        line += " [via:: " + via + "]";
    return line + " ^" + id;
}

bool isHeading(const QString &line) {
    static const QRegularExpression re("^#{1,2}\\s");
    return re.match(line).hasMatch();
}

Section headingSection(const QString &line) {
    const QString name = line.mid(line.indexOf(' ') + 1).trimmed().toLower();
    if (!line.startsWith("## "))
        return Section::Other;
    if (name == "next") return Section::Next;
    if (name == "facts") return Section::Facts;
    if (name == "timeline") return Section::Timeline;
    if (name == "notes") return Section::Notes;
    return Section::Other;
}

const QRegularExpression &taskLine() {
    static const QRegularExpression re("^- \\[([ xX-])\\] ?(.*)$");
    return re;
}

const QRegularExpression &datedBody() {
    static const QRegularExpression re("^(\\d{4}-\\d{2}-\\d{2})(?:\\s+(.*))?$");
    return re;
}

const QRegularExpression &factLine() {
    static const QRegularExpression re("^- ([^:\\[\\]]{1,60}?):\\s+(.*)$");
    return re;
}

const QRegularExpression &changeDate() {
    static const QRegularExpression re("\\s*\\((\\d{4}-\\d{2}-\\d{2})\\)$");
    return re;
}

} // namespace

const QStringList &entryTypes() {
    static const QStringList types = {"call", "meeting", "coffee", "mail in", "mail out", "message", "note"};
    return types;
}

bool isTwoWay(const QString &type) {
    static const QStringList twoWay = {"call", "meeting", "coffee", "mail out", "message"};
    return twoWay.contains(type);
}

const QStringList &outreachStatuses() {
    static const QStringList statuses = {"to contact", "contacted", "replied", "not interested"};
    return statuses;
}

QString outreachStatus(const QString &text) {
    const QString s = text.toLower().replace('-', ' ').replace('_', ' ').simplified();
    return outreachStatuses().contains(s) ? s : QString();
}

bool maybeNo(const QString &outreach) {
    const QString status = outreachStatus(outreach);
    return status == "not interested" || (status.isEmpty() && !outreach.trimmed().isEmpty());
}

QString Via::text() const {
    return detail.isEmpty() ? kind : kind + ' ' + detail;
}

Via parseVia(const QString &text) {
    const QString t = text.trimmed();
    const qsizetype space = t.indexOf(' ');
    return space < 0 ? Via{t, {}} : Via{t.left(space), t.mid(space + 1).trimmed()};
}

QString cleanText(const QString &text, int limit) {
    static const QRegularExpression breaks("[\\r\\n\\t\\x{2028}\\x{2029}\\x{85}]+");
    static const QRegularExpression via("\\[via::[^\\]]*\\]?", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression spaces("\\s{2,}");
    QString t = text;
    t.replace(breaks, " ");
    // Repeat, or "[via[via::x]::y]" would leave a marker put back together.
    while (t.contains(via))
        t.remove(via);
    t = t.trimmed();
    for (auto m = idTail().match(t); m.hasMatch(); m = idTail().match(t))
        t = t.left(m.capturedStart()).trimmed();
    t.replace(spaces, " ");
    if (t.size() > limit)
        t = t.left(limit).trimmed();
    return t;
}

QString newId(const QString &prefix, const QSet<QString> &taken) {
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    for (int length = 4;; ++length) {
        for (int attempt = 0; attempt < 50; ++attempt) {
            QString id = prefix;
            for (int i = 0; i < length; ++i)
                id += QChar(alphabet[QRandomGenerator::global()->bounded(36)]);
            if (!taken.contains(id))
                return id;
        }
    }
}

QString sectionName(Section section) {
    switch (section) {
    case Section::Next: return "Next";
    case Section::Facts: return "Facts";
    case Section::Timeline: return "Timeline";
    case Section::Notes: return "Notes";
    default: return {};
    }
}

QString viaText(const Source &source, const QDateTime &at) {
    QDateTime when = QDateTime::fromString(source.at, Qt::ISODate);
    if (!when.isValid())
        when = at;
    const QString kind = source.kind.isEmpty() ? QString("said") : source.kind;
    QString detail = when.toString("yyyy-MM-dd HH:mm");
    if (!source.ref.isEmpty() && kind != "said" && kind != "typed") {
        detail = source.ref;
        if (kind == "email" && !detail.startsWith('<'))
            detail = '<' + detail + '>';
    }
    QString text = kind + ' ' + detail;
    text.replace('[', '(').replace(']', ')');
    return cleanText(text);
}

PersonText::PersonText(const QString &text) {
    if (text.contains("\r\n"))
        m_eol = "\r\n";
    m_finalNewline = text.isEmpty() || text.endsWith('\n');
    m_lines = text.split('\n');
    if (m_finalNewline)
        m_lines.removeLast();
    for (QString &line : m_lines) {
        if (line.endsWith('\r'))
            line.chop(1);
    }
}

QString PersonText::text() const {
    QString out = m_lines.join(m_eol);
    if (m_finalNewline && !m_lines.isEmpty())
        out += m_eol;
    return out;
}

FrontMatter PersonText::frontMatter() const {
    return readFrontMatter(m_lines);
}

QPair<int, int> PersonText::range(Section section) const {
    const FrontMatter fm = frontMatter();
    int heading = -1;
    for (int i = fm.present ? fm.close + 1 : 0; i < m_lines.size(); ++i) {
        if (!isHeading(m_lines[i]))
            continue;
        const Section here = headingSection(m_lines[i]);
        if (heading >= 0)
            return {heading, i};
        if (here == section)
            heading = i;
        if (here == Section::Notes && section != Section::Notes)
            break;   // nothing below Notes is Kin's
        if (here == Section::Notes)
            return {heading, int(m_lines.size())};
    }
    return {heading, int(m_lines.size())};
}

Section PersonText::sectionAt(int line) const {
    const FrontMatter fm = frontMatter();
    if (fm.present && line <= fm.close)
        return Section::None;
    Section current = Section::None;
    for (int i = fm.present ? fm.close + 1 : 0; i <= line && i < m_lines.size(); ++i) {
        if (isHeading(m_lines[i])) {
            current = headingSection(m_lines[i]);
            if (current == Section::Notes)
                return Section::Notes;
        }
    }
    return current;
}

QVector<Task> PersonText::next() const {
    QVector<Task> tasks;
    const auto [heading, end] = range(Section::Next);
    for (int i = heading + 1; heading >= 0 && i < end; ++i) {
        const auto m = taskLine().match(m_lines[i]);
        if (!m.hasMatch())
            continue;
        const Tail tail = splitTail(m.captured(2));
        Task task{tail.id, i, m.captured(1).toLower()[0], {}, tail.body, tail.via};
        if (const auto d = datedBody().match(tail.body); d.hasMatch()) {
            task.due = QDate::fromString(d.captured(1), Qt::ISODate);
            task.text = d.captured(2).trimmed();
        }
        tasks << task;
    }
    return tasks;
}

QVector<Fact> PersonText::facts() const {
    QVector<Fact> facts;
    const auto [heading, end] = range(Section::Facts);
    for (int i = heading + 1; heading >= 0 && i < end; ++i) {
        const Tail tail = splitTail(m_lines[i]);
        const auto m = factLine().match(tail.body);
        if (!m.hasMatch())
            continue;
        Fact fact{tail.id, i, m.captured(1).trimmed(), {}, {}, {}, tail.via};
        const QStringList parts = m.captured(2).split(" → ");
        for (int p = 0; p < parts.size(); ++p) {
            QString value = parts[p].trimmed();
            if (p > 0) {
                if (const auto d = changeDate().match(value); d.hasMatch()) {
                    fact.changed = QDate::fromString(d.captured(1), Qt::ISODate);
                    value = value.left(d.capturedStart()).trimmed();
                }
            }
            if (p + 1 < parts.size())
                fact.earlier << value;
            else
                fact.value = value;
        }
        facts << fact;
    }
    return facts;
}

QVector<Entry> PersonText::timeline() const {
    QVector<Entry> entries;
    const auto [heading, end] = range(Section::Timeline);
    for (int i = heading + 1; heading >= 0 && i < end; ++i) {
        if (!m_lines[i].startsWith("- "))
            continue;
        const Tail tail = splitTail(m_lines[i].mid(2));
        const auto d = datedBody().match(tail.body);
        if (!d.hasMatch())
            continue;
        Entry entry{tail.id, i, QDate::fromString(d.captured(1), Qt::ISODate), "note", d.captured(2).trimmed(), tail.via};
        QString rest = entry.text;
        for (const QString &type : entryTypes()) {
            if (rest.compare(type, Qt::CaseInsensitive) == 0 || rest.startsWith(type + ':', Qt::CaseInsensitive)) {
                entry.type = type;
                entry.text = rest.mid(type.size() + 1).trimmed();
                break;
            }
        }
        entries << entry;
    }
    return entries;
}

QString PersonText::notes() const {
    const auto [heading, end] = range(Section::Notes);
    if (heading < 0)
        return {};
    return m_lines.mid(heading + 1, end - heading - 1).join('\n').trimmed();
}

QSet<QString> PersonText::ids() const {
    QSet<QString> ids;
    for (const QString &line : m_lines) {
        if (const auto m = idTail().match(line); m.hasMatch())
            ids << m.captured(1);
    }
    return ids;
}

int PersonText::lineOf(const QString &id) const {
    if (id.isEmpty())
        return -1;
    for (int i = 0; i < m_lines.size(); ++i) {
        if (const auto m = idTail().match(m_lines[i]); m.hasMatch() && m.captured(1) == id)
            return i;
    }
    return -1;
}

QString PersonText::freshId() const {
    return newId("k-", ids());
}

int PersonText::ensureSection(Section section) {
    if (const int heading = range(section).first; heading >= 0)
        return heading;
    static const QVector<Section> order = {Section::Next, Section::Facts, Section::Timeline, Section::Notes};
    for (qsizetype i = order.indexOf(section) + 1; i < order.size(); ++i) {
        if (const int later = range(order[i]).first; later >= 0) {
            m_lines.insert(later, "");
            m_lines.insert(later, "## " + sectionName(section));
            return later;
        }
    }
    if (!m_lines.isEmpty() && !m_lines.last().trimmed().isEmpty())
        m_lines << "";
    m_lines << "## " + sectionName(section);
    return int(m_lines.size()) - 1;
}

int PersonText::insertAt(Section section, int at, const QString &line) {
    const auto [heading, end] = range(section);
    if (at < 0) {
        at = heading + 1;
        for (int i = heading + 1; i < end; ++i) {
            if (!m_lines[i].trimmed().isEmpty())
                at = i + 1;
        }
    }
    m_lines.insert(at, line);
    return at;
}

bool PersonText::insertLine(Section section, const QString &line) {
    if (section != Section::Next && section != Section::Facts && section != Section::Timeline)
        return false;
    ensureSection(section);
    int at = -1;
    if (section == Section::Next) {
        const auto m = taskLine().match(line);
        const QDate due = m.hasMatch() ? QDate::fromString(datedBody().match(m.captured(2)).captured(1), Qt::ISODate) : QDate();
        for (const Task &task : next()) {
            if (due.isValid() && task.state == ' ' && task.due.isValid() && task.due > due) {
                at = task.line;
                break;
            }
        }
    } else if (section == Section::Timeline) {
        const QDate date = QDate::fromString(datedBody().match(line.mid(2)).captured(1), Qt::ISODate);
        for (const Entry &entry : timeline()) {
            if (date.isValid() && entry.date <= date) {
                at = entry.line;
                break;
            }
        }
    }
    insertAt(section, at, line);
    return true;
}

Edit PersonText::addTask(QDate due, const QString &text, const QString &via) {
    const QString id = freshId();
    const QString line = withTail("- [ ] " + due.toString(Qt::ISODate) + ' ' + cleanText(text), via, id);
    insertLine(Section::Next, line);
    return {{}, {}, id, "followup", {}, line};
}

Edit PersonText::addEntry(QDate date, const QString &type, const QString &text, const QString &via, int limit) {
    const QString id = freshId();
    const QString clean = cleanText(text, limit);
    const QString body = "- " + date.toString(Qt::ISODate) + ' ' + type + (clean.isEmpty() ? QString() : ": " + clean);
    const QString line = withTail(body, via, id);
    insertLine(Section::Timeline, line);
    return {{}, {}, id, "entry", {}, line};
}

Edit PersonText::setFact(const QString &key, const QString &value, const QString &via, QDate today) {
    const QString cleanKey = cleanText(key);
    const QString cleanValue = cleanText(value);
    for (const Fact &fact : facts()) {
        if (fact.key.compare(cleanKey, Qt::CaseInsensitive) != 0)
            continue;
        const QString before = m_lines[fact.line];
        if (fact.value == cleanValue)
            return {{}, {}, fact.id, "fact", before, before};
        const QString id = fact.id.isEmpty() ? freshId() : fact.id;
        const QString history = factLine().match(splitTail(before).body).captured(2).trimmed();
        const QString line = withTail("- " + fact.key + ": " + history + " → " + cleanValue + " (" + today.toString(Qt::ISODate) + ')', via, id);
        m_lines[fact.line] = line;
        return {{}, {}, id, "fact", before, line};
    }
    const QString id = freshId();
    const QString line = withTail("- " + cleanKey + ": " + cleanValue, via, id);
    insertLine(Section::Facts, line);
    return {{}, {}, id, "fact", {}, line};
}

Edit PersonText::ensureId(int line) {
    const QString before = m_lines.value(line);
    if (const auto m = idTail().match(before); m.hasMatch())
        return {{}, {}, m.captured(1), "id", before, before};
    const QString id = freshId();
    m_lines[line] = before.trimmed() + " ^" + id;
    return {{}, {}, id, "id", before, m_lines[line]};
}

Edit PersonText::setState(int line, QChar state) {
    const QString before = m_lines.value(line);
    Edit edit = ensureId(line);
    QString now = m_lines[line];
    if (taskLine().match(now).hasMatch())
        now[3] = state;
    m_lines[line] = now;
    return {{}, {}, edit.line, "state", before, now};
}

Edit PersonText::setDue(int line, QDate due) {
    const QString before = m_lines.value(line);
    Edit edit = ensureId(line);
    const auto m = taskLine().match(m_lines[line]);
    if (!m.hasMatch())
        return {{}, {}, edit.line, "due", before, before};
    QString body = m.captured(2);
    if (const auto d = datedBody().match(splitTail(body).body); d.hasMatch())
        body = due.toString(Qt::ISODate) + body.mid(10);
    else
        body = due.toString(Qt::ISODate) + ' ' + body;
    m_lines[line] = "- [" + m.captured(1) + "] " + body;
    return {{}, {}, edit.line, "due", before, m_lines[line]};
}

QString PersonText::keyText(const QString &key) const {
    const FrontMatter fm = frontMatter();
    if (!fm.spans.contains(key))
        return {};
    const auto [first, last] = fm.spans.value(key);
    return m_lines.mid(first, last - first + 1).join('\n');
}

Edit PersonText::setKey(const QString &key, const QString &value) {
    const QString before = keyText(key);
    m_lines = value.isEmpty() ? removeKey(m_lines, key) : setScalar(m_lines, key, value);
    return {{}, {}, "fm:" + key, "key", before, keyText(key)};
}

Edit PersonText::setListKey(const QString &key, const QStringList &items) {
    const QString before = keyText(key);
    m_lines = items.isEmpty() ? removeKey(m_lines, key) : setList(m_lines, key, items);
    return {{}, {}, "fm:" + key, "key", before, keyText(key)};
}

bool PersonText::restoreKey(const QString &key, const QString &lines) {
    const FrontMatter fm = frontMatter();
    m_lines = removeKey(m_lines, key);
    if (lines.isEmpty())
        return true;
    const QStringList block = lines.split('\n');
    const FrontMatter after = frontMatter();
    int at = fm.spans.contains(key) ? fm.spans.value(key).first : after.close;
    if (!after.present) {
        m_lines = QStringList({"---"}) + block + QStringList({"---"}) + m_lines;
        return true;
    }
    for (int i = 0; i < block.size(); ++i)
        m_lines.insert(at + i, block[i]);
    return true;
}

bool PersonText::replaceLine(const QString &id, const QString &now) {
    const int line = lineOf(id);
    if (line < 0)
        return false;
    if (now.isEmpty())
        m_lines.removeAt(line);
    else
        m_lines[line] = now;
    return true;
}

void PersonText::appendToNotes(const QStringList &lines) {
    if (range(Section::Notes).first < 0) {
        if (!m_lines.isEmpty() && !m_lines.last().trimmed().isEmpty())
            m_lines << "";
        m_lines << "## Notes";
    }
    if (!m_lines.last().trimmed().isEmpty() && !m_lines.last().startsWith("## "))
        m_lines << "";
    m_lines << lines;
}

QStringList PersonText::sectionLines(Section section) const {
    QStringList out;
    const auto [heading, end] = range(section);
    for (int i = heading + 1; heading >= 0 && i < end; ++i) {
        if (!m_lines[i].trimmed().isEmpty())
            out << m_lines[i];
    }
    return out;
}

QStringList PersonText::addMissingHeadings() {
    QStringList added;
    for (Section s : {Section::Next, Section::Facts, Section::Timeline, Section::Notes}) {
        if (range(s).first < 0) {
            ensureSection(s);
            added << sectionName(s);
        }
    }
    return added;
}
