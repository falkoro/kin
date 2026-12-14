// Copied from Omacut (https://github.com/omacom/omacut, src/filepicker.h at d222d31),
// Copyright (c) 2026 David Heinemeier Hansson, under the MIT License.
// Kin's changes: it opens contact cards (.vcf) to import, and has no export
// dialog.

#pragma once

#include <QObject>
#include <QUrl>

class FilePicker : public QObject {
    Q_OBJECT

public:
    explicit FilePicker(QObject *parent = nullptr) : QObject(parent) {}
    virtual ~FilePicker() = default;

    virtual void openContacts() = 0;

signals:
    void openSelected(const QUrl &url);
    void failed(const QString &message);
};
