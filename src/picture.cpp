#include "picture.h"

#include <QSet>
#include <array>

namespace {

// `bytes` of `in` as one number, the highest first; the caller has checked they are there.
qint64 number(const QByteArray &in, qsizetype at, int bytes) {
    qint64 n = 0;
    for (int i = 0; i < bytes; ++i)
        n = n << 8 | uchar(in[at + i]);
    return n;
}

quint32 crc32(const QByteArray &bytes) {
    static const std::array<quint32, 256> table = [] {
        std::array<quint32, 256> t{};
        for (quint32 n = 0; n < 256; ++n) {
            quint32 c = n;
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    quint32 c = 0xFFFFFFFFu;
    for (const char b : bytes)
        c = table[(c ^ uchar(b)) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// The chunks that make up a still picture; text, dates and a camera's notes are
// left behind. So is what says how to read its colours: Kin's window doesn't go
// by that, a browser does, and a picture must look the same in both.
QByteArray cleanPng(const QByteArray &in, Picture *p) {
    static const QSet<QByteArray> keep{"IHDR", "PLTE", "IDAT", "IEND", "tRNS"};
    QByteArray out = in.left(8);
    bool data = false;
    for (qsizetype at = 8; at + 12 <= in.size();) {
        const qsizetype length = number(in, at, 4), whole = length + 12;
        const QByteArray type = in.mid(at + 4, 4);
        if (whole > in.size() - at || (at == 8) != (type == "IHDR") || (type == "IHDR" && length != 13) || (type == "IEND" && length != 0)
            || number(in, at + 8 + length, 4) != crc32(in.mid(at + 4, 4 + length)))
            return {};
        if (type == "IHDR") {
            p->size = QSize(int(number(in, at + 8, 4)), int(number(in, at + 12, 4)));
            p->seeThrough = in[at + 17] == 4 || in[at + 17] == 6;
        }
        p->seeThrough |= type == "tRNS";
        data |= type == "IDAT";
        if (keep.contains(type))
            out += in.mid(at, whole);
        if (type == "IEND")
            return data ? out : QByteArray();
        at += whole;
    }
    return {};
}

// Which way up a camera held the picture (1 is upright), from its Exif notes.
int turned(const QByteArray &segment) {
    if (!segment.startsWith(QByteArray("Exif\0\0", 6)) || segment.size() < 14)
        return 1;
    const QByteArray tiff = segment.mid(6);
    const bool little = tiff.startsWith("II");
    const auto read = [&](qsizetype at, int bytes) -> qint64 {
        if (at < 0 || at + bytes > tiff.size())
            return 0;
        QByteArray part = tiff.mid(at, bytes);
        if (little)
            std::reverse(part.begin(), part.end());
        return number(part, 0, bytes);
    };
    const qsizetype directory = read(4, 4);
    const qint64 count = std::min<qint64>(read(directory, 2), tiff.size() / 12);   // no more than fit
    for (qint64 i = 0; i < count; ++i) {
        if (read(directory + 2 + i * 12, 2) == 0x0112)
            return int(read(directory + 2 + i * 12 + 8, 2));
    }
    return 1;
}

// The same for a JPEG: only the segments a decoder needs, its tables, frame and
// scans, and of the applications' own what says which kind of colours it has.
QByteArray cleanJpeg(const QByteArray &in, Picture *p, QString *problem) {
    QByteArray out = in.left(2);
    bool framed = false, scanned = false;
    for (qsizetype at = 2; at + 2 <= in.size();) {
        const uchar marker = uchar(in[at + 1]);
        if (uchar(in[at]) != 0xFF || marker == 0)
            return {};
        if (marker == 0xFF) {   // padding
            ++at;
            continue;
        }
        if (marker == 0xD9)   // the end
            return scanned && !p->size.isEmpty() ? out + in.mid(at, 2) : QByteArray();
        if (at + 4 > in.size())
            return {};
        const qsizetype length = number(in, at + 2, 2);
        if (length < 2 || at + 2 + length > in.size())
            return {};
        const QByteArray body = in.mid(at + 4, length - 2);
        const bool frame = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
        if (frame) {
            if (framed || length < 8)   // with two sizes, who knows which one a decoder takes
                return {};
            framed = true;
            p->size = QSize(int(number(in, at + 7, 2)), int(number(in, at + 5, 2)));
        }
        if (const int way = marker == 0xE1 ? turned(body) : 1; way > 1 && way <= 8) {
            *problem = "this photo is stored on its side or mirrored, which mail programs show differently; turn it upright, save it and try again";
            return {};
        }
        if (marker == 0xE0 && body.startsWith(QByteArray("JFIF\0", 5)) && body.size() >= 14)
            out += QByteArray("\xff\xe0\0\x10", 4) + body.left(12) + QByteArray(2, 0);   // without its thumbnail
        else if (marker == 0xEE && body.startsWith("Adobe") && body.size() >= 12)
            out += QByteArray("\xff\xee\0\x0e", 4) + body.left(12);
        else if (frame || marker == 0xC4 || marker == 0xCC || marker == 0xDA || marker == 0xDB || marker == 0xDD)
            out += in.mid(at, 2 + length);
        at += 2 + length;
        if (marker != 0xDA)
            continue;
        scanned = true;
        // The picture itself runs until a marker that isn't part of it.
        const qsizetype from = at;
        while (at + 1 < in.size() && !(uchar(in[at]) == 0xFF && in[at + 1] != 0 && (uchar(in[at + 1]) < 0xD0 || uchar(in[at + 1]) > 0xD7)))
            ++at;
        out += in.mid(from, at - from);
    }
    return {};
}

// And a GIF: its first picture stays, comments and other programs' notes go.
// What moves goes too, since the window shows one picture and what it shows is what is sent.
QByteArray cleanGif(const QByteArray &in, Picture *p) {
    const auto colours = [](uchar flags) { return flags & 0x80 ? qsizetype(3) << ((flags & 7) + 1) : 0; };
    if (in.size() < 13)
        return {};
    p->size = QSize(uchar(in[6]) | uchar(in[7]) << 8, uchar(in[8]) | uchar(in[9]) << 8);
    qsizetype at = 13 + colours(uchar(in[10]));
    QByteArray out = in.left(at);
    // Past the sub-blocks at `from`, or -1.
    const auto past = [&](qsizetype from) {
        while (from < in.size() && in[from] != 0)
            from += 1 + uchar(in[from]);
        return from < in.size() ? from + 1 : qsizetype(-1);
    };
    while (at + 1 < in.size()) {
        const bool extension = in[at] == 0x21;
        if (!extension && in[at] != 0x2C)
            return {};
        qsizetype blocks = at + 2;
        if (!extension) {
            if (at + 11 > in.size())
                return {};
            const auto side = [&](qsizetype i) { return uchar(in[at + i]) | uchar(in[at + i + 1]) << 8; };
            if (side(1) + side(5) > p->size.width() || side(3) + side(7) > p->size.height())
                return {};   // larger than it says it is
            blocks = at + 11 + colours(uchar(in[at + 9]));
        }
        const qsizetype next = past(blocks);
        if (next < 0)
            return {};
        const uchar label = uchar(in[at + 1]);
        if (extension && label == 0xF9 && next - at >= 8)
            p->seeThrough |= in[at + 3] & 1;
        if (!extension || label == 0xF9)
            out += in.mid(at, next - at);
        if (!extension)
            return out + char(0x3B);
        at = next;
    }
    return {};
}

} // namespace

Picture readPicture(const QByteArray &bytes, QString *problem) {
    problem->clear();
    Picture p;
    if (bytes.startsWith("\x89PNG\r\n\x1a\n")) {
        p.type = "image/png";
        p.data = cleanPng(bytes, &p);
    } else if (bytes.startsWith("\xff\xd8\xff")) {
        p.type = "image/jpeg";
        p.data = cleanJpeg(bytes, &p, problem);
    } else if (bytes.startsWith("GIF87a") || bytes.startsWith("GIF89a")) {
        p.type = "image/gif";
        p.data = cleanGif(bytes, &p);
    } else {
        *problem = "it isn't a PNG, JPEG or GIF picture";
    }
    if (problem->isEmpty()) {
        if (p.data.isEmpty() || p.size.isEmpty())
            *problem = "the picture is damaged";
        else if (p.size.width() > maxPictureSide || p.size.height() > maxPictureSide)
            *problem = QString("it is %1 by %2 pixels; %3 by %3 is the most").arg(p.size.width()).arg(p.size.height()).arg(maxPictureSide);
        else if (p.data.size() > maxPictureBytes)
            *problem = QString("it is %1 KB; %2 KB is the most, since every mail carries it").arg((p.data.size() + 1023) / 1024).arg(maxPictureBytes / 1024);
    }
    return problem->isEmpty() ? p : Picture();
}
