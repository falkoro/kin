#pragma once

#include <QByteArray>
#include <QSize>
#include <QString>

// A picture for a mail: PNG, JPEG or GIF, with everything that isn't the
// picture (where a photo was taken, notes, anything after its end) left out.
struct Picture {
    QByteArray data, type;    // image/png, image/jpeg or image/gif
    QSize size;               // in its own pixels
    bool seeThrough = false;  // it may have transparent parts
    QByteArray extension() const { return type == "image/png" ? "png" : type == "image/jpeg" ? "jpg" : "gif"; }
};

const int maxPictureBytes = 200 * 1024;
const int maxPictureSide = 2000;

// Empty, with the reason in `problem`, when it isn't one Kin can use. The
// structure is checked here, not the pixels: the core has no image decoder,
// so the window decodes each one before it shows or sends it.
Picture readPicture(const QByteArray &bytes, QString *problem);
