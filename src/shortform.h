#pragma once

#include <QDate>
#include <QJsonObject>

// The short form, which Kin records itself, with no agent:
//   [who ":"] type [past date] [[,.:-] text] (";" clause)*
//   clause: "follow up" when ["]text["]  |  "fact" key ":" value
// payload is record's, with source {kind "typed", quote: the sentence}.
struct ShortForm { bool ok = false; QJsonObject payload; QString why; };
ShortForm parseShortForm(const QString &sentence, QDate today, const QString &aboutName = {});
