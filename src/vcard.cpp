#include "vcard.h"

#include "personfile.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QStringDecoder>
#include <optional>

QJsonObject Card::toJson() const {
    return {{"name", name}, {"emails", QJsonArray::fromStringList(emails)}, {"phones", QJsonArray::fromStringList(phones)}, {"org", org}};
}

// Every card reaches Kin through here, from any client, so each value is
// made one clean line: a line break in an email must not become a new key
// in someone's front matter.
Card Card::fromJson(const QJsonObject &o) {
    Card c;
    c.name = cleanText(o["name"].toString());
    for (const QJsonValue &v : o["emails"].toArray())
        c.emails << cleanText(v.toString());
    for (const QJsonValue &v : o["phones"].toArray())
        c.phones << cleanText(v.toString());
    c.org = cleanText(o["org"].toString());
    c.emails.removeAll(QString());
    c.phones.removeAll(QString());
    return c;
}

namespace {

// Splits at `separator` where it isn't inside double quotes.
QList<QByteArray> splitOutsideQuotes(const QByteArray &text, char separator) {
    QList<QByteArray> parts{{}};
    bool quoted = false;
    for (const char c : text) {
        if (c == '"')
            quoted = !quoted;
        if (c == separator && !quoted)
            parts << QByteArray();
        else
            parts.last() += c;
    }
    return parts;
}

QByteArray fromQuotedPrintable(const QByteArray &text) {
    QByteArray out;
    out.reserve(text.size());
    for (qsizetype i = 0; i < text.size(); ++i) {
        bool ok = false;
        const int byte = text[i] == '=' && i + 2 < text.size() ? text.mid(i + 1, 2).toInt(&ok, 16) : 0;
        if (ok) {
            out += char(byte);
            i += 2;
        } else if (text[i] != '=' || i + 1 < text.size()) {
            out += text[i];
        }
    }
    return out;
}

// The components of a value split at unescaped semicolons, each unescaped
// (\n, \, \; and \\ as 3.0 and 4.0 write them).
QStringList components(const QString &value) {
    QStringList parts{{}};
    for (qsizetype i = 0; i < value.size(); ++i) {
        const QChar c = value[i];
        if (c == '\\' && i + 1 < value.size()) {
            const QChar next = value[++i];
            parts.last() += next == 'n' || next == 'N' ? QChar('\n') : next;
        } else if (c == ';') {
            parts << QString();
        } else {
            parts.last() += c;
        }
    }
    for (QString &p : parts)
        p = p.trimmed();
    return parts;
}

void addOnce(QStringList &list, const QString &item) {
    if (!item.isEmpty() && !list.contains(item, Qt::CaseInsensitive))
        list << item;
}

} // namespace

QVector<Card> readVcards(const QByteArray &data, QStringList *problems) {
    // Unfold: a line starting with a space or tab goes on the one before it,
    // and so does the line after a quoted-printable value's soft break ("=").
    QList<QByteArray> lines;
    bool softBreak = false;
    for (QByteArray line : data.split('\n')) {
        if (line.endsWith('\r'))
            line.chop(1);
        if (!lines.isEmpty() && softBreak) {
            lines.last().chop(1);
            lines.last() += line;
        } else if (!lines.isEmpty() && (line.startsWith(' ') || line.startsWith('\t'))) {
            lines.last() += line.mid(1);
        } else {
            lines << line;
        }
        const QByteArray &last = lines.last();
        softBreak = last.endsWith('=') && last.left(last.indexOf(':')).toUpper().contains("QUOTED-PRINTABLE");
    }

    QVector<Card> cards;
    std::optional<Card> card;
    QString family, given, additional;
    bool any = false;
    int number = 0;
    for (const QByteArray &line : std::as_const(lines)) {
        const QList<QByteArray> halves = splitOutsideQuotes(line, ':');
        if (halves.size() < 2)
            continue;
        const QByteArray rawValue = line.mid(halves[0].size() + 1);
        QList<QByteArray> head = splitOutsideQuotes(halves[0], ';');
        QByteArray name = head.takeFirst().trimmed().toUpper();
        if (const qsizetype dot = name.lastIndexOf('.'); dot >= 0)
            name = name.mid(dot + 1);   // "item1.EMAIL", as some phones write it
        const QByteArray upperValue = rawValue.trimmed().toUpper();
        if (name == "BEGIN" && upperValue == "VCARD") {
            card = Card{};
            family.clear(), given.clear(), additional.clear();
            any = true;
            ++number;
            continue;
        }
        if (!card)
            continue;
        if (name == "END" && upperValue == "VCARD") {
            if (card->name.isEmpty())
                card->name = QStringList{given, additional, family}.filter(QRegularExpression("\\S")).join(' ');
            if (card->name.isEmpty())
                problems->append(QString("card %1 has no name%2").arg(number).arg(card->emails.isEmpty() ? QString() : " (" + card->emails.first() + ")"));
            else
                cards << *card;
            card.reset();
            continue;
        }
        if (name != "FN" && name != "N" && name != "EMAIL" && name != "TEL" && name != "ORG")
            continue;
        bool quotedPrintable = false;
        QByteArray charset = "UTF-8";
        for (const QByteArray &param : std::as_const(head)) {
            const qsizetype eq = param.indexOf('=');
            const QByteArray key = (eq < 0 ? param : param.left(eq)).trimmed().toUpper();
            QByteArray value = eq < 0 ? QByteArray() : param.mid(eq + 1).trimmed();
            if (value.startsWith('"') && value.endsWith('"') && value.size() >= 2)
                value = value.mid(1, value.size() - 2);
            if ((key == "ENCODING" && value.toUpper() == "QUOTED-PRINTABLE") || key == "QUOTED-PRINTABLE")
                quotedPrintable = true;
            else if (key == "CHARSET" && !value.isEmpty())
                charset = value;
        }
        const QByteArray bytes = quotedPrintable ? fromQuotedPrintable(rawValue) : rawValue;
        QStringDecoder decode(charset.constData());
        if (!decode.isValid())
            decode = QStringDecoder(QStringDecoder::Utf8);
        const QString value = decode(bytes);
        const QStringList parts = components(value);
        if (name == "FN") {
            card->name = parts.join(';').simplified();
        } else if (name == "N") {
            family = parts.value(0), given = parts.value(1), additional = parts.value(2);
        } else if (name == "EMAIL") {
            QString email = parts.join(';');
            if (email.startsWith("mailto:", Qt::CaseInsensitive))
                email = email.mid(7);
            addOnce(card->emails, email.trimmed());
        } else if (name == "TEL") {
            QString phone = parts.join(';');
            if (phone.startsWith("tel:", Qt::CaseInsensitive))
                phone = phone.mid(4);
            addOnce(card->phones, phone.trimmed());
        } else if (name == "ORG" && card->org.isEmpty()) {
            card->org = parts.value(0);
        }
    }
    if (!any)
        problems->append("there is no vCard in the file");
    return cards;
}
