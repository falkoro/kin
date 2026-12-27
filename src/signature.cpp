#include "signature.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUrl>
#include <algorithm>
#include <array>
#include <cmath>

#include "outbound.h"
#include "writer.h"

using Stored = StoredSignature;

namespace {

const QString muted = "#767676";   // grey that reads on white and on black

const char *keptName = "[0-9a-f]{32}\\.(png|jpg|gif)";   // a picture's file in signature/

bool isColour(const QString &s) {
    static const QRegularExpression shape(QRegularExpression::anchoredPattern("#[0-9A-Fa-f]{6}"));
    return shape.match(s).hasMatch();
}

// --- Contrast -----------------------------------------------------------------

using Rgb = std::array<int, 3>;

Rgb rgb(const QString &colour) { return {colour.mid(1, 2).toInt(nullptr, 16), colour.mid(3, 2).toInt(nullptr, 16), colour.mid(5, 2).toInt(nullptr, 16)}; }

double luminance(const Rgb &c) {
    const auto part = [](int v) {
        const double s = v / 255.0;
        return s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * part(c[0]) + 0.7152 * part(c[1]) + 0.0722 * part(c[2]);
}

double contrast(const Rgb &a, const Rgb &b) {
    const double x = luminance(a), y = luminance(b);
    return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

// --- Links --------------------------------------------------------------------

// A host as it is compared: in ASCII, lower case, without www.
QString bareHost(const QString &host) {
    const QString ascii = QString::fromLatin1(QUrl::toAce(host)).toLower();
    return ascii.startsWith("www.") ? ascii.mid(4) : ascii;
}

QString trimmedPath(QString path) {
    static const QRegularExpression end("[/.,;:!?)\\]]+$");
    return path.remove(end);
}

bool italian(const QString &phone) {
    static const QRegularExpression country("\\+\\W*39|^\\W*00\\W*39");
    return phone.contains(country);
}

QString digitsOf(QString phone) {
    static const QRegularExpression other("[^0-9]");
    // +31 (0)20 …: the 0 is only for a call from inside the country. Not so in Italy, where it is part of the number.
    if ((phone.contains('+') || phone.trimmed().startsWith("00")) && !italian(phone))
        phone.remove("(0)");
    return phone.remove(other);
}

// What a number dials: +31205550123 from abroad, or 0205550123 from inside the country.
QString dials(const QString &phone) {
    const QString digits = digitsOf(phone);
    return phone.contains('+') ? '+' + digits : digits.startsWith("00") ? '+' + digits.mid(2) : digits;
}

QUrl webAddress(const QString &target) { return QUrl(target, QUrl::StrictMode); }

// What is wrong with where a link goes, or "".
QString targetProblem(const QString &target) {
    static const QRegularExpression phone(QRegularExpression::anchoredPattern("tel:\\+?[0-9]{3,20}"));
    static const QRegularExpression host(QRegularExpression::anchoredPattern("(?:[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\\.)+(?:[a-z]{2,63}|xn--[a-z0-9-]{1,59})"));
    static const QRegularExpression more("[?&%]");
    if (hiddenCharacters(target) || target.contains(' '))
        return "it has a space, a line break or a hidden character";
    if (target.size() > 500)
        return "it is longer than 500 characters";
    if (target.startsWith("tel:"))
        return phone.match(target).hasMatch() ? QString() : "a phone link is tel: and digits only, like tel:+31201234567";
    if (target.startsWith("mailto:"))
        // After a ? it could name more receivers, and %3F is one too.
        return isMailAddress(target.mid(7)) && !target.contains(more) ? QString() : "a mail link is mailto: and one plain address, like mailto:me@example.com";
    if (!target.startsWith("https://"))
        return "a link starts with https://, mailto: or tel:";
    const QUrl url = webAddress(target);
    if (!url.isValid() || !host.match(url.host(QUrl::FullyEncoded).toLower()).hasMatch())
        return "it isn't a web address, like https://www.example.com";
    if (!url.userInfo().isEmpty() || target.section('/', 2, 2).contains('@'))
        return "a web address with a name or password before the host isn't allowed";
    return {};
}

// Where it goes, in ASCII, so a look-alike letter shows.
QString encoded(const QString &target) {
    return target.startsWith("https://") ? QString::fromLatin1(webAddress(target).toEncoded()) : target;
}

// https:// and a lone slash left out, as an address is read out.
QString shownAddress(QString website) {
    if (website.startsWith("https://"))
        website.remove(0, 8);
    if (website.count('/') == 1 && website.endsWith('/'))
        website.chop(1);
    return website;
}

} // namespace

QString linkProblem(const QString &target, const QString &text) {
    if (const QString problem = targetProblem(target); !problem.isEmpty())
        return problem;
    // The text as a reader sees it: joiners show nothing, and there is more
    // than one character that looks like a dot.
    static const QRegularExpression unseen("[\\x{200C}-\\x{200F}\\x{061C}\\x{034F}\\x{FE00}-\\x{FE0F}\\x{180B}-\\x{180F}]"), dots("[\\x{3002}\\x{FF0E}\\x{FF61}]");
    QString seen = QString(text).remove(unseen).replace(dots, ".").normalized(QString::NormalizationForm_KC);
    static const QString label = "[\\p{L}\\p{N}](?:[\\p{L}\\p{M}\\p{N}_-]*[\\p{L}\\p{M}\\p{N}])?";
    static const QRegularExpression mail("[^\\s<>\"(),;:@]+@(?:" + label + "\\.)*" + label);
    static const QRegularExpression web("(?<![\\p{L}\\p{N}])(?:[a-z][a-z0-9+.-]*://)?((?:" + label + "\\.)+(?:[\\p{L}\\p{M}]{2,}|xn--[a-z0-9-]+)|\\d{1,3}(?:\\.\\d{1,3}){3})(:\\d+)?([/?#]\\S*)?",
                                        QRegularExpression::CaseInsensitiveOption);
    const auto other = [&](const QString &named) { return "the text says \"" + named + "\", but the link goes to " + encoded(target); };
    const bool toMail = target.startsWith("mailto:"), toPhone = target.startsWith("tel:");
    for (auto it = mail.globalMatch(seen); it.hasNext();) {
        const QString named = it.next().captured();
        if (!toMail || named.compare(target.mid(7), Qt::CaseInsensitive) != 0)
            return other(named);
    }
    seen.remove(mail);
    const QUrl url = toMail || toPhone ? QUrl() : webAddress(target);
    for (auto it = web.globalMatch(seen); it.hasNext();) {
        const auto m = it.next();
        const QString path = trimmedPath(m.captured(3));
        QString there = url.path(QUrl::FullyDecoded);
        if (path.contains('?') || path.contains('#'))
            there = QUrl::fromPercentEncoding(target.mid(target.indexOf('/', 8)).toUtf8());
        const bool same = !toMail && !toPhone && bareHost(m.captured(1)) == bareHost(url.host()) && m.captured(2) == (url.port() < 0 ? QString() : ":" + QString::number(url.port()))
                          && (path.isEmpty() || QUrl::fromPercentEncoding(path.toUtf8()) == trimmedPath(there));
        if (!same)
            return other(m.captured().trimmed());
    }
    if (toPhone) {
        // A text without the country may leave it out, and nothing more: it has 3 digits at most.
        const QString named = dials(seen), dialled = dials(target), local = named.startsWith('0') ? named.mid(1) : named;
        const bool same = named.startsWith('+') ? named == dialled : dialled.endsWith(local) && digitsOf(dialled).size() - local.size() <= 3;
        if (digitsOf(named).size() >= 5 && !same)
            return other(text.trimmed());
    }
    return {};
}

// --- What a signature may hold ------------------------------------------------

namespace {

// Goes through a layout and notes what is wrong, each with the field it is in.
struct Checker {
    const QVector<SignatureImage> &images;
    QVector<SignatureError> errors;

    void wrong(const QString &field, const QString &message) { errors << SignatureError{field, message}; }

    // Only the keys Kin knows, so that a typing error isn't lost in silence.
    void keys(const QJsonObject &o, const QString &at, const QStringList &known) {
        for (const QString &key : o.keys()) {
            if (!known.contains(key))
                wrong(at + key, "Kin doesn't know this one; here it can be " + known.join(", "));
        }
    }
    bool text(const QJsonObject &o, const QString &at, const char *key, int most, bool needed) {
        const QJsonValue v = o[QLatin1String(key)];
        if (v.isUndefined() && !needed)
            return true;
        const QString s = v.toString();
        if (!v.isString())
            wrong(at + key, v.isUndefined() ? "it is needed" : "it is a text");
        else if (needed && s.trimmed().isEmpty())
            wrong(at + key, "it is empty");
        else if (hiddenCharacters(s))
            wrong(at + key, "it has a line break or a hidden character; give each line a block of its own");
        else if (s.size() > most)
            wrong(at + key, QString("it is longer than %1 characters").arg(most));
        else
            return true;
        return false;
    }
    void whole(const QJsonObject &o, const QString &at, const char *key, int least, int most) {
        const QJsonValue v = o[QLatin1String(key)];
        if (!v.isUndefined() && (!v.isDouble() || v.toDouble() != std::floor(v.toDouble()) || v.toDouble() < least || v.toDouble() > most))
            wrong(at + key, QString("it is a whole number from %1 to %2").arg(least).arg(most));
    }
    void choice(const QJsonObject &o, const QString &at, const char *key, const QStringList &choices) {
        const QJsonValue v = o[QLatin1String(key)];
        if (!v.isUndefined() && !choices.contains(v.toString()))
            wrong(at + key, "it is " + choices.mid(0, choices.size() - 1).join(", ") + " or " + choices.last());
    }
    void yesNo(const QJsonObject &o, const QString &at, const char *key) {
        if (!o[QLatin1String(key)].isUndefined() && !o[QLatin1String(key)].isBool())
            wrong(at + key, "it is true or false");
    }
    void colour(const QJsonObject &o, const QString &at, const char *key, bool grey) {
        const QJsonValue v = o[QLatin1String(key)];
        if (!v.isUndefined() && !isColour(v.toString()) && !(grey && v.toString() == "muted"))
            wrong(at + key, QString("it is a colour like #1f6f5c") + (grey ? ", or muted" : ""));
    }
    const SignatureImage *picture(const QJsonObject &o, const QString &at) {
        const QString id = o["image"].toString();
        for (const SignatureImage &i : images) {
            if (i.id == id)
                return &i;
        }
        QStringList ids;
        for (const SignatureImage &i : images)
            ids << i.id;
        wrong(at + "image", id.isEmpty() ? "it is the id of a picture"
                                         : "there is no picture \"" + id.left(40) + "\"" + (ids.isEmpty() ? ", nor any other; add it first" : "; there is " + ids.join(", ")));
        return nullptr;
    }

    void details(const QJsonObject &d) {
        const QString at = "details.";
        keys(d, at, {"name", "role", "organisation", "phone", "email", "website", "address", "note", "accent", "image"});
        text(d, at, "name", 100, true);
        for (const auto &[key, most] : {std::pair{"role", 100}, {"organisation", 100}, {"phone", 40}, {"address", 200}, {"note", 300}})
            text(d, at, key, most, false);
        if (text(d, at, "email", 254, false) && !d["email"].toString().isEmpty() && !isMailAddress(d["email"].toString()))
            wrong(at + "email", "it isn't one plain e-mail address");
        if (text(d, at, "website", 200, false) && !d["website"].toString().isEmpty()) {
            const QString site = d["website"].toString();
            if (const QString problem = targetProblem(site.contains("://") ? site : "https://" + site); !problem.isEmpty())
                wrong(at + "website", problem);
        }
        colour(d, at, "accent", false);
        if (!d["image"].isUndefined())
            picture(d, at);
    }

    // The width a block needs whatever its text does.
    int block(const QJsonObject &b, const QString &at, bool first, bool afterText) {
        const QString type = b["type"].toString();
        whole(b, at, "space", 0, 40);
        if (type == "text" || type == "link") {
            const bool link = type == "link";
            keys(b, at, QStringList{"type", "text", "size", "weight", "color", "space", "inline"} + (link ? QStringList{"href", "underline"} : QStringList()));
            const bool readable = text(b, at, "text", 300, true);
            whole(b, at, "size", 10, 24);
            choice(b, at, "weight", {"normal", "semibold", "bold"});
            colour(b, at, "color", true);
            if (isColour(b["color"].toString()) && contrast(rgb(b["color"].toString()), {255, 255, 255}) < 2)
                wrong(at + "color", b["color"].toString() + " can't be read on white, and a dark mail program would still show it");
            yesNo(b, at, "inline");
            yesNo(b, at, "underline");
            if (b["inline"].toBool() && (first || !afterText))
                wrong(at + "inline", "it can only follow a text or a link in the same column");
            if (b["inline"].toBool() && b.contains("space"))
                wrong(at + "space", "a block on the line of the one before it has no space above it");
            if (link && text(b, at, "href", 500, true) && readable) {
                if (const QString problem = linkProblem(b["href"].toString(), b["text"].toString()); !problem.isEmpty())
                    wrong(at + "href", problem);
            }
            return 0;
        }
        if (type == "image") {
            keys(b, at, {"type", "image", "alt", "width", "radius", "background", "href", "space"});
            const SignatureImage *i = picture(b, at);
            whole(b, at, "width", 8, maxSignatureWidth);
            whole(b, at, "radius", 0, 160);
            colour(b, at, "background", false);
            if (b["alt"].isUndefined())
                wrong(at + "alt", "say what the picture shows, for whoever doesn't see it; \"\" when it only decorates");
            const bool readable = text(b, at, "alt", 200, false);
            if (!b["href"].isUndefined() && text(b, at, "href", 500, true) && readable) {
                if (const QString problem = linkProblem(b["href"].toString(), b["alt"].toString()); !problem.isEmpty())
                    wrong(at + "href", problem);
            }
            if (!i || !(b["width"].isUndefined() || b["width"].isDouble()))
                return 0;
            const QSize shown = shownSize(b, *i);
            if (shown.height() > maxSignatureWidth)
                wrong(at + "width", QString("the picture would be %1 pixels high; %2 is the most").arg(shown.height()).arg(maxSignatureWidth));
            return shown.width();
        }
        if (type == "divider") {
            keys(b, at, {"type", "width", "thickness", "color", "space"});
            whole(b, at, "width", 1, maxSignatureWidth);
            whole(b, at, "thickness", 1, 4);
            colour(b, at, "color", true);
            if (isColour(b["color"].toString()) && contrast(rgb(b["color"].toString()), {255, 255, 255}) < 1.1)
                wrong(at + "color", b["color"].toString() + " can't be seen on white, and a dark mail program would still show it");
            return b["width"].toInt(28);
        }
        wrong(at + "type", "it is text, link, image or divider");
        return 0;
    }

    void rows(const QJsonValue &value) {
        const QJsonArray rows = value.toArray();
        if (!value.isArray() || rows.isEmpty() || rows.size() > 12)
            return wrong("rows", "it is a list of 1 to 12 rows");
        bool said = false;
        qsizetype characters = 0;
        for (int r = 0; r < rows.size(); ++r) {
            const QString row = QString("rows[%1]").arg(r);
            if (!rows[r].isObject()) {
                wrong(row, "it is an object with columns");
                continue;
            }
            const QJsonObject o = rows[r].toObject();
            keys(o, row + '.', {"columns", "space"});
            whole(o, row + '.', "space", 0, 40);
            const QJsonArray columns = o["columns"].toArray();
            if (columns.isEmpty() || columns.size() > 3) {
                wrong(row + ".columns", "it is a list of 1 to 3 columns");
                continue;
            }
            int across = 0;
            for (int c = 0; c < columns.size(); ++c) {
                const QString column = row + QString(".columns[%1]").arg(c);
                const QJsonObject k = columns[c].toObject();
                keys(k, column + '.', {"blocks", "width", "gap", "align", "valign"});
                whole(k, column + '.', "width", 1, maxSignatureWidth);
                whole(k, column + '.', "gap", 0, 40);
                choice(k, column + '.', "align", {"start", "center", "end"});
                choice(k, column + '.', "valign", {"top", "middle", "bottom"});
                const QJsonArray blocks = k["blocks"].toArray();
                if (blocks.isEmpty() || blocks.size() > 12)
                    wrong(column + ".blocks", "it is a list of 1 to 12 blocks");
                int needs = 0;
                for (int b = 0; b < blocks.size() && b < 12; ++b) {
                    const QString at = column + QString(".blocks[%1].").arg(b), before = b ? blocks[b - 1]["type"].toString() : QString();
                    needs = std::max(needs, block(blocks[b].toObject(), at, b == 0, before == "text" || before == "link"));
                    const QString type = blocks[b]["type"].toString();
                    said |= type == "text" || type == "link";
                    for (const char *key : {"text", "alt", "href"})
                        characters += blocks[b][QLatin1String(key)].toString().size();
                }
                if (const int width = k["width"].toInt(); width && needs > width)
                    wrong(column + ".width", QString("something in it is %1 pixels wide").arg(needs));
                across += std::max(needs, k["width"].toInt()) + (c ? k["gap"].toInt(16) : 0);
            }
            if (across > maxSignatureWidth)
                wrong(row, QString("its columns take %1 pixels; %2 is the most that fits a phone").arg(across).arg(maxSignatureWidth));
        }
        if (characters > maxSignatureText)
            wrong("rows", QString("its texts and links are %1 characters together; %2 is the most, since every mail carries them").arg(characters).arg(maxSignatureText));
        if (!said && errors.isEmpty())
            wrong("rows", "it needs at least one text or link; many mail programs don't show pictures");
    }

    static QSize shownSize(const QJsonObject &b, const SignatureImage &i) {
        const QSize own = i.picture.size;
        const int width = std::clamp(b["width"].toInt(std::min(own.width(), 160)), 1, maxSignatureWidth);
        return {width, std::max(1, int(std::lround(double(own.height()) * width / own.width())))};
    }
};

// Kin's own layout: the name leads, what someone does under it, then a line
// for each way to reach them. A square picture stands beside it, a wide one below.
QJsonArray laidOut(const QJsonObject &d, const SignatureImage *image) {
    const auto has = [&](const char *key) { return !d[QLatin1String(key)].toString().trimmed().isEmpty(); };
    const auto get = [&](const char *key) { return d[QLatin1String(key)].toString().trimmed(); };
    QJsonArray lines;
    lines << QJsonObject{{"type", "text"}, {"text", get("name")}, {"size", 16}, {"weight", "semibold"}};
    if (has("role") || has("organisation")) {
        const QString role = get("role"), comma = !role.isEmpty() && role.back().script() == QChar::Script_Arabic ? QString(u"\u060C ") : QString(", ");
        lines << QJsonObject{{"type", "text"}, {"text", role + (has("role") && has("organisation") ? comma : QString()) + get("organisation")}, {"size", 14}, {"space", 1}};
    }
    if (has("accent"))
        lines << QJsonObject{{"type", "divider"}, {"width", 28}, {"thickness", 2}, {"color", get("accent")}, {"space", 9}};
    int space = has("accent") ? 8 : 10;
    const auto small = [&](QJsonObject line) {
        line["size"] = 13;
        line["space"] = space;
        space = 1;
        lines << line;
    };
    const QString site = !has("website") ? QString() : get("website").startsWith("https://") ? get("website") : "https://" + get("website");
    if (has("phone")) {
        const QString digits = digitsOf(get("phone")), target = QString("tel:") + (get("phone").startsWith('+') ? "+" : "") + digits;
        static const QRegularExpression letters("\\p{L}");
        // An Italian number with (0): some write it for a 0 to dial, others for one to leave out.
        const bool dialled = !get("phone").contains(letters) && !(italian(get("phone")) && get("phone").contains("(0)")) && linkProblem(target, get("phone")).isEmpty();
        small(dialled ? QJsonObject{{"type", "link"}, {"text", get("phone")}, {"href", target}} : QJsonObject{{"type", "text"}, {"text", get("phone")}});
    }
    if (has("email")) {
        const QString target = "mailto:" + get("email");
        small(targetProblem(target).isEmpty() ? QJsonObject{{"type", "link"}, {"text", get("email")}, {"href", target}} : QJsonObject{{"type", "text"}, {"text", get("email")}});
    }
    if (has("website"))
        small({{"type", "link"}, {"text", shownAddress(site)}, {"href", site}});
    if (has("address"))
        small({{"type", "text"}, {"text", get("address")}});

    QJsonArray rows;
    QJsonObject text{{"blocks", lines}};
    if (image) {
        const QSize own = image->picture.size;
        const bool wide = own.width() > own.height() * 1.6;
        QJsonObject shown{{"type", "image"}, {"image", image->id}, {"alt", get(has("organisation") ? "organisation" : "name")},
                          {"width", std::max(8, wide ? std::min({own.width(), 160, 48 * own.width() / own.height()}) : std::min({own.width(), 72, 96 * own.width() / own.height()}))}};
        if (image->picture.seeThrough)
            shown["background"] = "#ffffff";   // a dark logo stays readable in a dark mail program
        if (has("website") && linkProblem(site, shown["alt"].toString()).isEmpty())
            shown["href"] = site;
        if (wide) {
            rows << QJsonObject{{"columns", QJsonArray{text}}}
                 << QJsonObject{{"space", 14}, {"columns", QJsonArray{QJsonObject{{"blocks", QJsonArray{shown}}}}}};
        } else {
            rows << QJsonObject{{"columns", QJsonArray{QJsonObject{{"blocks", QJsonArray{shown}}, {"width", shown["width"]}}, text}}};
        }
    } else {
        rows << QJsonObject{{"columns", QJsonArray{text}}};
    }
    if (has("note"))
        rows << QJsonObject{{"space", 14}, {"columns", QJsonArray{QJsonObject{{"blocks", QJsonArray{QJsonObject{
                                                {"type", "text"}, {"text", get("note")}, {"size", 12}, {"color", "muted"}}}}}}}};
    return rows;
}

template <typename Do> void eachBlock(const QJsonArray &rows, Do &&act) {
    for (int r = 0; r < rows.size(); ++r) {
        const QJsonArray columns = rows[r]["columns"].toArray();
        for (int c = 0; c < columns.size(); ++c) {
            const QJsonArray blocks = columns[c]["blocks"].toArray();
            for (int b = 0; b < blocks.size(); ++b)
                act(blocks[b].toObject(), QString("rows[%1].columns[%2].blocks[%3]").arg(r).arg(c).arg(b));
        }
    }
}

// --- Colours ------------------------------------------------------------------

// The colour for a dark mail program: lighter until it reads on one.
QString inTheDark(const QString &colour) {
    const Rgb from = rgb(colour), dark{0x1e, 0x1e, 0x1e};
    Rgb now = from;
    for (int step = 1; step <= 20 && contrast(now, dark) < 5; ++step) {
        for (int i = 0; i < 3; ++i)
            now[i] = from[i] + (255 - from[i]) * step / 20;
    }
    return QString("#%1%2%3").arg(now[0], 2, 16, QChar('0')).arg(now[1], 2, 16, QChar('0')).arg(now[2], 2, 16, QChar('0'));
}

QString realColour(const QJsonObject &b) {
    const QString c = b["color"].toString();
    return c == "muted" ? muted : c.toLower();
}

// The colour behind a picture. One with transparent parts always has one: what
// can't be seen on white, as the owner sees it, could be read in a dark mail program.
QString behind(const QJsonObject &b, const SignatureImage &i) { return b["background"].toString(i.picture.seeThrough ? "#ffffff" : ""); }

QString colourClass(const QString &colour, bool line = false) { return (line ? "kin-line-" : "kin-") + colour.mid(1); }

// Whether the text is the address itself, so there is nothing more to say. Not
// when that has letters that may only look like others: then the ASCII form says more.
bool showsItsAddress(const QJsonObject &b) {
    const QString target = b["href"].toString(), text = b["text"].toString().trimmed();
    if (target.startsWith("tel:"))
        return dials(text) == dials(target);
    if (encoded(target).compare(target, Qt::CaseInsensitive) != 0)
        return false;
    return text.compare(target.startsWith("mailto:") ? target.mid(7) : shownAddress(target), Qt::CaseInsensitive) == 0 || text == target;
}

bool rightToLeft(const Signature &s) {
    const QString direction = s.layout["direction"].toString();
    if (direction == "ltr" || direction == "rtl")
        return direction == "rtl";
    QString all;
    eachBlock(s.rows(), [&](const QJsonObject &b, const QString &) { all += b["type"] == "text" ? b["text"].toString() + ' ' : QString(); });
    return all.isRightToLeft();
}

const QString table = "<table role=\"presentation\" cellpadding=\"0\" cellspacing=\"0\" border=\"0\">";

} // namespace

QString fromMail(const SignatureImage &image, QSize, int) { return "cid:" + image.contentId(); }
QString embedded(const SignatureImage &image, QSize, int) { return "data:" + image.picture.type + ";base64," + image.picture.data.toBase64(); }

QString SignatureImage::hash() const { return QString::fromLatin1(QCryptographicHash::hash(picture.data, QCryptographicHash::Sha256).toHex().left(32)); }
QString SignatureImage::contentId() const { return id + '.' + hash().left(16) + "@kin"; }

QString signaturePath() { return "signature.json"; }
QString signatureImagePath(const SignatureImage &image) { return "signature/" + image.hash() + '.' + image.picture.extension(); }

QVector<SignatureError> Signature::check(const QJsonObject &layout, const QVector<SignatureImage> &images) {
    Checker c{images, {}};
    c.keys(layout, {}, {"font", "direction", "details", "rows"});
    c.choice(layout, {}, "font", {"sans", "serif"});
    c.choice(layout, {}, "direction", {"auto", "ltr", "rtl"});
    if (layout.contains("details") == layout.contains("rows")) {
        c.wrong({}, "a signature has details, which Kin lays out, or rows of your own: one of the two");
    } else if (layout.contains("rows")) {
        c.rows(layout["rows"]);
    } else if (!layout["details"].isObject()) {
        c.wrong("details", "it is an object with a name");
    } else {
        c.details(layout["details"].toObject());
        // What Kin makes of them goes by the same rules as anyone's rows.
        if (c.errors.isEmpty())
            c.rows(Signature{layout, images}.rows());
    }
    return c.errors;
}

const SignatureImage *Signature::image(const QString &id) const {
    const auto it = std::find_if(images.begin(), images.end(), [&](const SignatureImage &i) { return i.id == id; });
    return it == images.end() ? nullptr : &*it;
}

QJsonArray Signature::rows() const {
    if (!layout.contains("details"))
        return layout["rows"].toArray();
    const QJsonObject d = layout["details"].toObject();
    return laidOut(d, image(d["image"].toString()));
}

QVector<SignatureImage> Signature::used() const {
    QSet<QString> ids;
    eachBlock(rows(), [&](const QJsonObject &b, const QString &) { ids << b["image"].toString(); });
    QVector<SignatureImage> out;
    for (const SignatureImage &i : images) {
        if (ids.contains(i.id))
            out << i;
    }
    return out;
}

QString Signature::version() const {
    if (isEmpty())
        return {};
    QByteArray all = QJsonDocument(layout).toJson(QJsonDocument::Compact);
    for (const SignatureImage &i : used())
        all += '\n' + i.id.toLatin1() + ' ' + i.hash().toLatin1();
    return QString::fromLatin1(QCryptographicHash::hash(all, QCryptographicHash::Sha256).toHex().left(32));
}

QString Signature::plain() const {
    QStringList lines;
    QSet<QString> named;
    eachBlock(rows(), [&](const QJsonObject &b, const QString &) {
        const QString target = b.contains("href") ? encoded(b["href"].toString()) : QString();
        if (b["type"] == "text" || b["type"] == "link") {
            QString line = b["text"].toString().trimmed();
            if (!target.isEmpty() && !showsItsAddress(b))
                line += ": " + (target.startsWith("https://") ? target : target.section(':', 1));
            named << target;
            if (b["inline"].toBool() && !lines.isEmpty())
                lines.last() += ' ' + line;
            else
                lines << line;
        }
    });
    // A picture says nothing here, but where it leads may be nowhere else.
    eachBlock(rows(), [&](const QJsonObject &b, const QString &) {
        const QString target = b["type"] == "image" && b.contains("href") ? encoded(b["href"].toString()) : QString();
        if (target.isEmpty() || named.contains(target))
            return;
        named << target;
        const QString alt = b["alt"].toString().trimmed();
        lines << (alt.isEmpty() ? QString() : alt + ": ") + (target.startsWith("https://") ? target : target.section(':', 1));
    });
    return lines.join('\n');
}

QVector<SignatureLink> Signature::links() const {
    QVector<SignatureLink> out;
    eachBlock(rows(), [&](const QJsonObject &b, const QString &) {
        if (b.contains("href"))
            out << SignatureLink{b[b["type"] == "image" ? "alt" : "text"].toString().trimmed(), encoded(b["href"].toString()), b["type"] == "link" && showsItsAddress(b)};
    });
    return out;
}

QVector<SignatureAlt> Signature::alts() const {
    QVector<SignatureAlt> out;
    eachBlock(rows(), [&](const QJsonObject &b, const QString &) {
        const SignatureAlt alt{b["image"].toString(), b["alt"].toString().trimmed()};
        if (!alt.text.isEmpty() && std::none_of(out.begin(), out.end(), [&](const SignatureAlt &a) { return a.image == alt.image && a.text == alt.text; }))
            out << alt;
    });
    return out;
}

QVector<SignatureError> Signature::warnings() const {
    QVector<SignatureError> out;
    eachBlock(rows(), [&](const QJsonObject &b, const QString &at) {
        const bool words = b["type"] == "text" || b["type"] == "link";
        if (words && b.contains("color") && contrast(rgb(realColour(b)), {255, 255, 255}) < 4.5)
            out << SignatureError{at + ".color", realColour(b) + " is hard to read on white"};
        const SignatureImage *i = b["type"] == "image" ? image(b["image"].toString()) : nullptr;
        if (i && Checker::shownSize(b, *i).width() > i->picture.size.width())
            out << SignatureError{at + ".width", QString("the picture is only %1 pixels wide, so it will look blurred").arg(i->picture.size.width())};
        if (i && i->picture.seeThrough && !b.contains("background"))
            out << SignatureError{at + ".background", "the picture has transparent parts, so Kin puts white behind it; name a background for another colour"};
    });
    if (layout.contains("details")) {
        for (SignatureError &e : out)
            e.field = "details";
    }
    return out;
}

QString Signature::darkStyles() const {
    QStringList rules;
    eachBlock(rows(), [&](const QJsonObject &b, const QString &) {
        if (!b.contains("color"))
            return;
        const bool line = b["type"] == "divider";
        const QString rule = '.' + colourClass(realColour(b), line) + (line ? " { background-color: " : " { color: ") + inTheDark(realColour(b)) + " !important }";
        if (!rules.contains(rule))
            rules << rule;
    });
    return rules.isEmpty() ? QString() : "@media (prefers-color-scheme: dark) { " + rules.join(' ') + " }";
}

// Tables and inline styles, as mail programs want it, and within what Qt's
// rich text shows, so the window shows the same: space is padding on a cell, a
// divider is a small coloured cell, and Kin puts the columns in order itself
// for right to left. Main text names no colour, so a dark mail program's own suits it.
QString Signature::html(const ImageSource &source) const {
    if (isEmpty())
        return {};
    const bool rtl = rightToLeft(*this);
    const QString direction = rtl ? "rtl" : "ltr", start = rtl ? "right" : "left", end = rtl ? "left" : "right";
    const QString font = layout["font"] == "serif" ? "Georgia,'Times New Roman',serif" : "-apple-system,'Segoe UI',Roboto,'Helvetica Neue',Arial,sans-serif";

    const auto piece = [&](const QJsonObject &b) {
        const bool link = b["type"] == "link";
        const QString weight = b["weight"].toString("normal"), colour = b.contains("color") ? realColour(b) : QString();
        QString style = QString("font-size:%1px").arg(b["size"].toInt(14));
        if (weight != "normal")
            style += weight == "bold" ? ";font-weight:700" : ";font-weight:600";
        if (link || !colour.isEmpty())
            style += ";color:" + (colour.isEmpty() ? QString("inherit") : colour);
        if (link)
            style += b["underline"].toBool(!showsItsAddress(b)) ? ";text-decoration:underline" : ";text-decoration:none";
        const QString named = colour.isEmpty() ? QString() : " class=\"" + colourClass(colour) + '"';
        // A number or an address keeps its own direction between right-to-left words.
        const QString words = (rtl && link && showsItsAddress(b) ? QString(u"\u200E") : QString()) + b["text"].toString().trimmed().toHtmlEscaped();
        return link ? "<a href=\"" + encoded(b["href"].toString()).toHtmlEscaped() + '"' + named + " style=\"" + style + "\">" + words + "</a>"
                    : "<span" + named + " style=\"" + style + "\">" + words + "</span>";
    };
    const auto cell = [&](int above, const QString &align, const QString &inner) {
        return "<tr><td dir=\"" + direction + "\" align=\"" + align + "\" style=\"padding-top:" + QString::number(above) + "px;font-family:" + font + ";word-break:break-word\">" + inner + "</td></tr>\n";
    };
    const auto column = [&](const QJsonObject &k) {
        const QString align = k["align"] == "center" ? "center" : k["align"] == "end" ? end : start;
        const QJsonArray blocks = k["blocks"].toArray();
        QString out;
        for (int i = 0; i < blocks.size(); ++i) {
            const QJsonObject b = blocks[i].toObject();
            const int above = b["space"].toInt();
            if (b["type"] == "divider") {
                const QString colour = b.contains("color") ? realColour(b) : muted;
                const int thick = b["thickness"].toInt(1);
                out += cell(above, align, table + QString("<tr><td class=\"%4\" width=\"%1\" height=\"%2\" bgcolor=\"%3\" style=\"font-size:1px;line-height:%2px\">&nbsp;</td></tr></table>")
                                                      .arg(b["width"].toInt(28)).arg(thick).arg(colour, colourClass(colour, true)));
            } else if (b["type"] == "image") {
                const SignatureImage *picture = image(b["image"].toString());
                if (!picture)
                    continue;
                const QSize shown = Checker::shownSize(b, *picture);
                const int radius = b["radius"].toInt();
                QString img = "<img src=\"" + source(*picture, shown, radius).toHtmlEscaped() + QString("\" width=\"%1\" height=\"%2\" alt=\"").arg(shown.width()).arg(shown.height())
                              + b["alt"].toString().toHtmlEscaped() + "\" style=\"display:block;border:0;font-size:12px" + (radius ? QString(";border-radius:%1px").arg(radius) : QString()) + "\">";
                if (b.contains("href"))
                    img = "<a href=\"" + encoded(b["href"].toString()).toHtmlEscaped() + "\" style=\"color:inherit;text-decoration:none\">" + img + "</a>";
                if (const QString colour = behind(b, *picture); !colour.isEmpty())
                    img = table + "<tr><td bgcolor=\"" + colour + '"' + (radius ? QString(" style=\"border-radius:%1px\"").arg(radius) : QString()) + '>' + img + "</td></tr></table>";
                out += cell(above, align, img);
            } else {
                QStringList line{piece(b)};
                int size = b["size"].toInt(14);
                for (; i + 1 < blocks.size() && blocks[i + 1]["inline"].toBool(); ++i) {
                    line << piece(blocks[i + 1].toObject());
                    size = std::max(size, blocks[i + 1]["size"].toInt(14));
                }
                out += cell(above, align, QString("<p dir=\"%1\" align=\"%2\" style=\"margin:0;font-size:%3px;line-height:%4px\">").arg(direction, align).arg(size).arg(qRound(size * 1.45)) + line.join(' ') + "</p>");
            }
        }
        return table + '\n' + out + "</table>";
    };

    QString out = "<div dir=\"" + direction + "\" align=\"" + start + "\">\n" + table + '\n';
    const QJsonArray all = rows();
    for (const QJsonValue &row : all) {
        const QJsonArray columns = row["columns"].toArray();
        QStringList cells;
        for (int c = 0; c < columns.size(); ++c) {
            const QJsonObject k = columns[c].toObject();
            const int gap = c ? k["gap"].toInt(16) : 0;
            const QString width = k.contains("width") ? QString(" width=\"%1\"").arg(k["width"].toInt() + gap) : QString();
            const QString shown = "<td" + width + " valign=\"" + k["valign"].toString("top") + "\" align=\"" + (k["align"] == "center" ? "center" : k["align"] == "end" ? end : start)
                                  + "\" style=\"padding-" + start + ':' + QString::number(gap) + "px\">" + column(k) + "</td>";
            rtl ? cells.prepend(shown) : cells.append(shown);
        }
        out += "<tr><td align=\"" + start + "\" style=\"padding-top:" + QString::number(row["space"].toInt()) + "px\">"
               + (columns.size() == 1 ? column(columns[0].toObject()) : QString(table).replace("<table", "<table dir=\"ltr\"") + "<tr>" + cells.join('\n') + "</tr></table>") + "</td></tr>\n";
    }
    return out + "</table>\n</div>\n";
}

// --- The file -----------------------------------------------------------------

QString imageIdProblem(const QString &id) {
    static const QRegularExpression shape(QRegularExpression::anchoredPattern("[a-z0-9][a-z0-9-]{0,31}"));
    return shape.match(id).hasMatch() ? QString() : "it is 1 to 32 lower case letters, digits and dashes, like logo";
}

QString imagesProblem(const QVector<SignatureImage> &images) {
    qsizetype bytes = 0;
    for (const SignatureImage &i : images)
        bytes += i.picture.data.size();
    if (images.size() > maxSignatureImages)
        return QString("a signature has %1 pictures at most").arg(maxSignatureImages);
    if (bytes > maxSignatureBytes)
        return QString("its pictures are %1 KB together; %2 KB is the most").arg((bytes + 1023) / 1024).arg(maxSignatureBytes / 1024);
    return {};
}

namespace {

QString readImage(const QJsonObject &o, const QByteArray &bytes, QVector<SignatureImage> *images) {
    const QString id = o["id"].toString();
    if (!imageIdProblem(id).isEmpty() || std::any_of(images->begin(), images->end(), [&](const SignatureImage &i) { return i.id == id; }))
        return "a picture has no id of its own";
    QString problem;
    const SignatureImage image{id, readPicture(bytes, &problem)};
    if (!problem.isEmpty())
        return "the picture \"" + id + "\": " + problem;
    *images << image;
    return {};
}

// The last word on any signature: its pictures and layout together.
Signature checked(const QJsonObject &layout, const QVector<SignatureImage> &images, QString *problem) {
    if (problem->isEmpty())
        *problem = imagesProblem(images);
    if (problem->isEmpty() && !layout.isEmpty())
        *problem = signatureProblem(Signature::check(layout, images));
    return problem->isEmpty() ? Signature{layout, images} : Signature();
}

} // namespace

StoredSignature storedSignature(const QString &folder) {
    Stored s;
    QFile file(folder + '/' + signaturePath());
    if (!file.exists())
        return s;
    QJsonDocument doc;
    if (!file.open(QIODevice::ReadOnly))
        s.problem = file.errorString();
    else if (doc = QJsonDocument::fromJson(file.readAll()); !doc.isObject())
        s.problem = "it isn't a JSON object";
    if (!s.problem.isEmpty()) {
        s.readable = false;
        return s;
    }
    s.signature.layout = doc.object();
    static const QRegularExpression name(QRegularExpression::anchoredPattern(keptName));
    for (const QJsonValue &v : s.signature.layout.take("images").toArray()) {
        // Only a name Kin gave it, so it never reads a file elsewhere.
        const QString kept = v["file"].toString();
        QFile in(folder + "/signature/" + kept);
        QString wrong;
        QVector<SignatureImage> read = s.signature.images;
        if (!name.match(kept).hasMatch() || QFileInfo(in).isSymLink() || in.size() > maxPictureBytes || !in.open(QIODevice::ReadOnly))
            wrong = "the picture \"" + v["id"].toString().left(40) + "\" is gone from " + folder.section('/', -1) + "/signature";
        else if (wrong = readImage(v.toObject(), in.readAll(), &read); wrong.isEmpty() && !kept.startsWith(read.last().hash()))
            wrong = "the picture \"" + read.last().id + "\" was changed outside Kin";
        if (wrong.isEmpty()) {
            s.signature.images = read;
        } else {
            s.lost << v["id"].toString();
            s.problem = s.problem.isEmpty() ? wrong : s.problem;
        }
    }
    return s;
}

Signature Signature::read(const QString &folder, QString *problem) {
    const Stored s = storedSignature(folder);
    *problem = s.problem;
    const Signature usable = checked(s.signature.layout, s.signature.images, problem);
    if (!problem->isEmpty())
        *problem = "your signature (" + signaturePath() + ") can't be used: " + *problem;
    return usable;
}

Signature Signature::fromJson(const QJsonObject &answer, QString *problem) {
    *problem = answer["problem"].toString();
    QVector<SignatureImage> images;
    for (const QJsonValue &v : answer["images"].toArray()) {
        if (problem->isEmpty())
            *problem = readImage(v.toObject(), QByteArray::fromBase64(v["data"].toString().toLatin1()), &images);
    }
    return checked(answer["signature"].toObject(), images, problem);
}

QString Signature::fileText() const {
    if (isEmpty() && images.isEmpty())
        return {};
    QJsonObject o = layout;
    QJsonArray list;
    for (const SignatureImage &i : images)
        list << QJsonObject{{"id", i.id}, {"file", signatureImagePath(i).section('/', 1)}};
    if (!list.isEmpty())
        o["images"] = list;
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Indented));
}

QString lostSignatureImage(const QString &folder, const QString &fileText) {
    for (const QJsonValue &v : QJsonDocument::fromJson(fileText.toUtf8()).object()["images"].toArray()) {
        if (!QFile::exists(folder + "/signature/" + v["file"].toString().section('/', -1)))
            return v["id"].toString();
    }
    return {};
}

QJsonArray signatureErrors(const QVector<SignatureError> &errors) {
    QJsonArray out;
    for (const SignatureError &e : errors)
        out << QJsonObject{{"field", e.field}, {"message", e.message}};
    return out;
}

QJsonArray signatureLinks(const Signature &signature) {
    QJsonArray out;
    for (const SignatureLink &l : signature.links())
        out << QJsonObject{{"text", l.text}, {"target", l.target}, {"named", l.named}};
    return out;
}

QJsonArray signatureAlts(const Signature &signature) {
    QJsonArray out;
    for (const SignatureAlt &a : signature.alts())
        out << QJsonObject{{"image", a.image}, {"text", a.text}};
    return out;
}

QString signatureProblem(const QVector<SignatureError> &errors) {
    if (errors.isEmpty())
        return {};
    return (errors[0].field.isEmpty() ? QString() : errors[0].field + ": ") + errors[0].message
           + (errors.size() > 1 ? QString(" (and %1 more)").arg(errors.size() - 1) : QString());
}

QJsonObject signatureSchema() {
    QFile file(":/kin/signature.schema.json");
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

QJsonObject signatureJson(const QString &folder, const Journal &journal, bool data) {
    QString problem;
    const Signature s = Signature::read(folder, &problem);
    QJsonArray images;
    for (const SignatureImage &i : s.images) {
        QJsonObject o{{"id", i.id}, {"type", QString::fromLatin1(i.picture.type)}, {"width", i.picture.size.width()}, {"height", i.picture.size.height()},
                      {"bytes", i.picture.data.size()}};
        if (data)
            o["data"] = QString::fromLatin1(i.picture.data.toBase64());
        images << o;
    }
    QJsonObject o{{"signature", s.isEmpty() ? QJsonValue() : QJsonValue(s.layout)}, {"rows", s.rows()}, {"plain", s.plain()}, {"links", signatureLinks(s)}, {"alts", signatureAlts(s)}, {"images", images},
                  {"warnings", signatureErrors(s.warnings())}, {"version", s.version()}, {"problem", problem}};
    // Whoever changed it last; when the file isn't as Kin left it, that was done outside Kin.
    QFile file(folder + '/' + signaturePath());
    const QString now = file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
    const QVector<Change> all = journal.all();
    for (auto it = all.crbegin(); it != all.crend(); ++it) {
        const auto edit = std::find_if(it->edits.begin(), it->edits.end(), [](const Edit &e) { return e.file == signaturePath(); });
        if (it->status != "applied" || edit == it->edits.end())
            continue;
        if (edit->after == now) {
            o["changed_by"] = it->actor;
            o["changed"] = it->at.toString(Qt::ISODate);
            return o;
        }
        break;
    }
    if (file.isOpen()) {
        o["changed_by"] = "";
        o["changed"] = QFileInfo(file).lastModified().toString(Qt::ISODate);
    }
    return o;
}

// --- The writes ---------------------------------------------------------------

namespace {

// Kept by the hash of its bytes and never changed, so an undo finds the one
// it had. Those no longer used go once there are more than 20.
bool keepImage(const QString &folder, const Signature &now, const SignatureImage &image, QString *reason) {
    QDir().mkpath(folder + "/signature");
    const QString path = folder + '/' + signatureImagePath(image);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(image.picture.data) != image.picture.data.size() || !file.commit()) {
        *reason = "Picture not saved: can't write " + signatureImagePath(image) + ": " + file.errorString();
        return false;
    }
    QFileInfoList kept = QDir(folder + "/signature").entryInfoList(QDir::Files, QDir::Time | QDir::Reversed);
    static const QRegularExpression ours(QRegularExpression::anchoredPattern(keptName));
    kept.removeIf([](const QFileInfo &i) { return !ours.match(i.fileName()).hasMatch(); });   // whatever else is there is yours
    for (qsizetype i = 0, over = kept.size() - 20; i < kept.size() && over > 0; ++i) {
        const bool shown = kept[i].filePath() == path || std::any_of(now.images.begin(), now.images.end(), [&](const SignatureImage &x) { return signatureImagePath(x).endsWith(kept[i].fileName()); });
        if (!shown && QFile::remove(kept[i].filePath()))
            --over;
    }
    return true;
}

QString unreadable(const Stored &now) { return signaturePath() + " can't be read (" + now.problem + "); set the signature again, or reset it"; }

} // namespace

Result Writer::changeSignature(const QString &op, const QJsonObject &call, const Source &source, const Actor &actor,
                               const std::function<QString(Stored &, QVector<SignatureError> &)> &change) {
    QVector<SignatureError> errors;
    bool same = false, mended = false;
    Result result = commit(start(op, actor, source, call), [&](Change &c, Files &files, QString *reason) {
        Stored now = storedSignature(m_folder);
        c.echo = change(now, errors);
        if (errors.isEmpty() && !imagesProblem(now.signature.images).isEmpty())
            errors << SignatureError{"data", imagesProblem(now.signature.images)};
        if (!errors.isEmpty()) {
            *reason = "Signature not changed: " + signatureProblem(errors) + (errors.size() > 1 ? "" : ".");
            return false;
        }
        const bool exists = files.exists(signaturePath());
        PersonText *p = exists ? files.open(signaturePath(), reason) : nullptr;
        QString before = p ? p->text() : QString();
        const QString after = now.signature.fileText();
        if (exists && !p) {
            // One that isn't even text can still be replaced; the journal keeps what can be read of it.
            QFile broken(m_folder + '/' + signaturePath());
            if (!reason->endsWith("is not valid UTF-8") || !broken.open(QIODevice::ReadOnly))
                return false;
            before = QString::fromUtf8(broken.readAll());
        }
        for (const SignatureImage &i : std::as_const(now.signature.images)) {
            QFile kept(m_folder + '/' + signatureImagePath(i));
            if (kept.open(QIODevice::ReadOnly) && kept.readAll() == i.picture.data)
                continue;
            if (!keepImage(m_folder, now.signature, i, reason))
                return false;
            mended = true;
        }
        if (before == after && exists == !after.isEmpty()) {
            same = true;
            c.status = "error";   // so that nothing is written
            return false;
        }
        if (after.isEmpty())
            files.remove(signaturePath());
        else if (p)
            *p = PersonText(after);
        else
            files.create(signaturePath(), after);
        c.edits << Edit{signaturePath(), {}, "file", "signature", before, after};
        return true;
    });
    if (same)
        return {"applied", {}, mended ? "Signature: put the picture back" : "The signature already was like that", {}, {}, {}, {}};
    if (!errors.isEmpty())
        result.extra["errors"] = signatureErrors(errors);
    return result;
}

Result Writer::setSignature(const QJsonObject &layout, const Source &source, const Actor &actor) {
    return changeSignature("set_signature", {}, source, actor, [&](Stored &now, QVector<SignatureError> &errors) {
        Signature &s = now.signature;
        errors = Signature::check(layout, s.images);
        s.layout = layout;
        return errors.isEmpty() ? "Signature: " + s.plain().section('\n', 0, 0).left(80) : QString();
    });
}

Result Writer::addSignatureImage(const QString &id, const QByteArray &bytes, const Source &source, const Actor &actor) {
    return changeSignature("add_signature_image", {{"image", id}}, source, actor, [&](Stored &now, QVector<SignatureError> &errors) {
        Signature &s = now.signature;
        QString problem;
        if (!now.readable)
            errors << SignatureError{{}, unreadable(now)};
        if (const QString wrong = imageIdProblem(id); !wrong.isEmpty())
            errors << SignatureError{"id", wrong};
        const SignatureImage added{id, readPicture(bytes, &problem)};
        if (!problem.isEmpty())
            errors << SignatureError{"data", problem};
        if (!errors.isEmpty())
            return QString();
        const bool replaced = s.images.removeIf([&](const SignatureImage &i) { return i.id == id; }) || now.lost.contains(id);
        s.images << added;
        std::sort(s.images.begin(), s.images.end(), [](const SignatureImage &a, const SignatureImage &b) { return a.id < b.id; });
        if (!s.isEmpty())   // another shape may not fit where the old one did
            errors = Signature::check(s.layout, s.images);
        return QString(replaced ? "Signature: replaced the picture " : "Signature: added the picture ") + id;
    });
}

Result Writer::removeSignatureImage(const QString &id, const Source &source, const Actor &actor) {
    return changeSignature("remove_signature_image", {{"image", id}}, source, actor, [&](Stored &now, QVector<SignatureError> &errors) {
        Signature &s = now.signature;
        const QVector<SignatureImage> used = s.used();
        if (!now.readable)
            errors << SignatureError{{}, unreadable(now)};
        else if (!s.images.removeIf([&](const SignatureImage &i) { return i.id == id; }) && !now.lost.contains(id))
            errors << SignatureError{"id", "there is no picture \"" + id.left(40) + "\""};
        else if (std::any_of(used.begin(), used.end(), [&](const SignatureImage &i) { return i.id == id; }))
            errors << SignatureError{"id", "the signature still shows \"" + id + "\"; set it without that picture first"};
        else if (!s.isEmpty())
            errors = Signature::check(s.layout, s.images);
        return "Signature: removed the picture " + id;
    });
}

Result Writer::resetSignature(const Source &source, const Actor &actor) {
    return changeSignature("reset_signature", {}, source, actor, [](Stored &now, QVector<SignatureError> &) {
        now.signature = {};
        return QString("Signature: removed");
    });
}
