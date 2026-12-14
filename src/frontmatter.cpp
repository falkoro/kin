#include "frontmatter.h"

#include <QRegularExpression>

namespace {

bool isFence(const QString &line, bool first) {
    QString text = line;
    if (first && text.startsWith(QChar(0xFEFF)))
        text.remove(0, 1);
    text = text.trimmed();
    return text == "---" || (!first && text == "...");
}

QString unquote(const QString &value) {
    if (value.size() >= 2 && value.startsWith('"') && value.endsWith('"')) {
        QString out;
        for (int i = 1; i < value.size() - 1; ++i) {
            if (value[i] == '\\' && i + 1 < value.size() - 1) {
                const QChar next = value[++i];
                out += next == 'n' ? QChar('\n') : next == 't' ? QChar('\t') : next;
            } else {
                out += value[i];
            }
        }
        return out;
    }
    if (value.size() >= 2 && value.startsWith('\'') && value.endsWith('\''))
        return value.mid(1, value.size() - 2).replace("''", "'");
    return value;
}

// A value after "key:" or "- ": a quoted string up to its closing quote, or the
// text before a " #" comment.
QString scalarValue(const QString &raw) {
    const QString value = raw.trimmed();
    if (value.startsWith('"') || value.startsWith('\'')) {
        const QChar quote = value[0];
        for (int i = 1; i < value.size(); ++i) {
            if (quote == '"' && value[i] == '\\') {
                ++i;
                continue;
            }
            if (value[i] == quote) {
                if (quote == '\'' && i + 1 < value.size() && value[i + 1] == '\'') {
                    ++i;
                    continue;
                }
                return unquote(value.left(i + 1));
            }
        }
        return value.mid(1);
    }
    const qsizetype comment = value.indexOf(" #");
    return (comment >= 0 ? value.left(comment) : value).trimmed();
}

QStringList flowList(const QString &inner) {
    QStringList items;
    QString current;
    QChar quote;
    for (const QChar c : inner) {
        if (!quote.isNull()) {
            if (c == quote)
                quote = QChar();
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == ',') {
            if (const QString item = scalarValue(current); !item.isEmpty())
                items << item;
            current.clear();
            continue;
        }
        current += c;
    }
    if (const QString item = scalarValue(current); !item.isEmpty())
        items << item;
    return items;
}

bool indented(const QString &line) {
    return !line.isEmpty() && (line[0] == ' ' || line[0] == '\t');
}

} // namespace

QString FrontMatter::scalar(const QString &key) const {
    const QStringList items = values.value(key);
    return items.isEmpty() ? QString() : items.first();
}

QStringList FrontMatter::list(const QString &key) const {
    return values.value(key);
}

FrontMatter readFrontMatter(const QStringList &lines) {
    FrontMatter fm;
    if (lines.isEmpty() || !isFence(lines.first(), true))
        return fm;
    int close = -1;
    for (int i = 1; i < lines.size(); ++i) {
        if (isFence(lines[i], false)) {
            close = i;
            break;
        }
    }
    if (close < 0) {
        fm.problems << "front matter never closes";
        return fm;
    }
    fm.present = true;
    fm.open = 0;
    fm.close = close;

    enum class Mode { None, Open, List, Block, Nested } mode = Mode::None;
    QString key;
    QStringList block;
    auto finishBlock = [&] {
        if (mode == Mode::Block) {
            while (!block.isEmpty() && block.last().isEmpty())
                block.removeLast();
            fm.values[key] = {block.join('\n')};
        }
        block.clear();
    };
    for (int i = 1; i < close; ++i) {
        const QString &line = lines[i];
        const QString trimmed = line.trimmed();
        if (mode == Mode::Block && (indented(line) || trimmed.isEmpty())) {
            block << trimmed;
            if (!trimmed.isEmpty())
                fm.spans[key].second = i;
            continue;
        }
        if (trimmed.isEmpty() || (trimmed.startsWith('#') && !indented(line)))
            continue;
        const bool item = trimmed == "-" || trimmed.startsWith("- ");
        if (!key.isEmpty() && (indented(line) || (item && (mode == Mode::Open || mode == Mode::List)))) {
            if (item && mode != Mode::Nested) {
                mode = Mode::List;
                if (const QString value = scalarValue(trimmed.mid(1)); !value.isEmpty())
                    fm.values[key] << value;
            } else if (mode == Mode::Open) {
                mode = Mode::Nested;
            }
            fm.spans[key].second = i;
            continue;
        }
        finishBlock();
        const qsizetype colon = line.indexOf(':');
        if (colon <= 0 || indented(line)) {
            fm.problems << QString("line %1: not a \"key: value\" line").arg(i + 1);
            key.clear();
            mode = Mode::None;
            continue;
        }
        key = line.left(colon).trimmed();
        const QString raw = line.mid(colon + 1).trimmed();
        fm.spans[key] = {i, i};
        fm.values[key] = {};
        if (raw.startsWith('|') || raw.startsWith('>')) {
            mode = Mode::Block;
        } else if (raw.startsWith('[') && scalarValue(raw).endsWith(']')) {
            const QString inner = scalarValue(raw);
            fm.values[key] = flowList(inner.mid(1, inner.size() - 2));
            mode = Mode::None;
        } else if (raw.isEmpty() || raw.startsWith(" #") || raw.startsWith('#')) {
            mode = Mode::Open;
        } else {
            fm.values[key] = {scalarValue(raw)};
            mode = Mode::None;
        }
    }
    finishBlock();
    return fm;
}

QString yamlValue(const QString &value) {
    static const QRegularExpression keyword("^(true|false|yes|no|on|off|null|~)$", QRegularExpression::CaseInsensitiveOption);
    static const QString leading = "#&*!|>'\"%@`{[,?";
    const bool needs = value.isEmpty() || leading.contains(value[0]) || value.startsWith("- ") || value == "-"
        || value.contains(": ") || value.endsWith(':') || value.contains(" #") || value != value.trimmed()
        || value.contains('\n') || keyword.match(value).hasMatch();
    if (!needs)
        return value;
    QString escaped = value;
    escaped.replace('\\', "\\\\").replace('"', "\\\"").replace('\n', "\\n");
    return '"' + escaped + '"';
}

QStringList setScalar(QStringList lines, const QString &key, const QString &value) {
    const FrontMatter fm = readFrontMatter(lines);
    const QString line = key + ": " + yamlValue(value);
    if (!fm.present)
        return QStringList({"---", line, "---"}) + lines;
    if (fm.spans.contains(key)) {
        const auto [first, last] = fm.spans.value(key);
        lines.remove(first, last - first + 1);
        lines.insert(first, line);
    } else {
        lines.insert(fm.close, line);
    }
    return lines;
}

QStringList setList(QStringList lines, const QString &key, const QStringList &items) {
    QStringList block;
    if (items.isEmpty()) {
        block << key + ": []";
    } else {
        block << key + ":";
        for (const QString &item : items)
            block << "  - " + yamlValue(item);
    }
    const FrontMatter fm = readFrontMatter(lines);
    if (!fm.present)
        return QStringList({"---"}) + block + QStringList({"---"}) + lines;
    int at = fm.close;
    if (fm.spans.contains(key)) {
        const auto [first, last] = fm.spans.value(key);
        lines.remove(first, last - first + 1);
        at = first;
    }
    for (int i = 0; i < block.size(); ++i)
        lines.insert(at + i, block[i]);
    return lines;
}

QStringList removeKey(QStringList lines, const QString &key) {
    const FrontMatter fm = readFrontMatter(lines);
    if (fm.spans.contains(key)) {
        const auto [first, last] = fm.spans.value(key);
        lines.remove(first, last - first + 1);
    }
    return lines;
}
