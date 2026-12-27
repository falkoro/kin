#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QVector>
#include <functional>

#include "journal.h"
#include "picture.h"

// The one signature under every mail: signature.json in the folder, and its
// pictures in signature/. It is data, never HTML: either `details` (a name, a
// phone number…), which Kin lays out itself, or `rows` of columns of text,
// link, image and divider blocks. src/signature.schema.json is its published
// shape and docs/signature.md explains it; check() below is what decides.
struct SignatureImage {
    QString id;        // what a block calls it: "logo"
    Picture picture;
    QString hash() const;       // of its bytes; also its file's name, so a file never changes
    QString contentId() const;  // what the HTML of a mail calls it, without the brackets
};

struct SignatureError { QString field, message; };   // "rows[0].columns[1].blocks[2].href"
struct SignatureLink { QString text, target; bool named; };   // as read, where it really goes, and whether the text is that address
struct SignatureAlt { QString image, text; };   // what stands there, or is read out, instead of the picture

// Where the HTML loads a picture from: cid:… in a mail, a data: address on a
// screen. The size it is shown at and its corner radius are for a screen that can't round one.
using ImageSource = std::function<QString(const SignatureImage &, QSize shown, int radius)>;
QString fromMail(const SignatureImage &image, QSize shown, int radius);   // cid:logo.…@kin
QString embedded(const SignatureImage &image, QSize shown, int radius);   // data:image/png;base64,…

class Signature {
public:
    QJsonObject layout;   // as it was set: font, direction, and details or rows
    QVector<SignatureImage> images;

    bool isEmpty() const { return layout.isEmpty(); }
    // Of everything that shows, the pictures too; "" when there is none.
    QString version() const;
    QJsonArray rows() const;                  // `details` written out as rows, or the rows themselves
    QString plain() const;                    // its lines, without the "-- " above them
    QString html(const ImageSource &source) const;
    QString darkStyles() const;               // the same colours for a dark mail program, for the <head>
    QVector<SignatureLink> links() const;
    QVector<SignatureAlt> alts() const;       // those that say something; no view of the mail shows them by itself
    QVector<SignatureImage> used() const;     // the pictures the layout shows; only these travel
    QVector<SignatureError> warnings() const; // it works, but may not look as meant
    const SignatureImage *image(const QString &id) const;

    // Everything that is wrong with a layout, by field. Each signature comes
    // through here, whoever wrote it and wherever it was stored.
    static QVector<SignatureError> check(const QJsonObject &layout, const QVector<SignatureImage> &images);
    // The folder's; empty with a reason in `problem` when it can't be used.
    static Signature read(const QString &folder, QString *problem);
    // From what the `signature` command answers with its pictures (known
    // spares sending those again): checked like any other.
    static Signature fromJson(const QJsonObject &answer, QString *problem);
    QString fileText() const;                 // what signature.json holds
};

// Every mail carries it, and with the longest text it must stay under the
// 3,000,000 bytes kin-graph can hand over.
const int maxSignatureImages = 4;
const int maxSignatureBytes = 400 * 1024;   // all its pictures together
const int maxSignatureText = 5000;          // characters in its texts, alts and links together
const int maxSignatureWidth = 320;          // a phone, less its margins

// What the folder holds, also when it can't be used as it is.
struct StoredSignature {
    Signature signature;
    QStringList lost;        // the ids of pictures that are gone or damaged
    QString problem;         // why it can't be used
    bool readable = true;    // false: the file itself is no use
};
StoredSignature storedSignature(const QString &folder);

QString signaturePath();                                       // "signature.json"
QString signatureImagePath(const SignatureImage &image);       // "signature/<hash>.png"
QString lostSignatureImage(const QString &folder, const QString &fileText);   // the id of one whose file is gone, or ""
QJsonArray signatureErrors(const QVector<SignatureError> &errors);
QJsonArray signatureLinks(const Signature &signature);
QJsonArray signatureAlts(const Signature &signature);
QString imageIdProblem(const QString &id);                         // why a picture can't be called that, or ""
QString imagesProblem(const QVector<SignatureImage> &images);      // too many, or too large together
QString signatureProblem(const QVector<SignatureError> &errors);   // the first, in words, and how many more
QJsonObject signatureSchema();

// What the `signature` command answers: the layout, its rows, plain text,
// pictures (with their bytes when `data`), version, and who changed it last.
QJsonObject signatureJson(const QString &folder, const Journal &journal, bool data);

// Why a link may not say `text` and go to `target`, or "". A text that names
// an address must name the one it goes to.
QString linkProblem(const QString &target, const QString &text);
