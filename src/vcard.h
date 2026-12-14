#pragma once

#include <QJsonObject>
#include <QStringList>
#include <QVector>

// One contact from a .vcf file: only what Kin keeps of it.
struct Card {
    QString name;
    QStringList emails, phones;
    QString org;
    QJsonObject toJson() const;
    static Card fromJson(const QJsonObject &);
};

// Every card in a .vcf file, versions 2.1, 3.0 and 4.0: FN (or N), EMAIL,
// TEL and ORG, with folded lines, QUOTED-PRINTABLE and CHARSET. A card
// without a name is skipped, with a line in `problems`. Read on the client,
// so a server never opens a file.
QVector<Card> readVcards(const QByteArray &data, QStringList *problems);
