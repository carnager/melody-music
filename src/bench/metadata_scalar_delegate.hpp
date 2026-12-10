// SPDX-License-Identifier: GPL-3.0-only

#pragma once

class QAbstractItemDelegate;
class QModelIndex;
class QObject;

namespace trackknife::bench {

// True when a metadata field holds multiline text (lyrics, comments,
// descriptions, or any value containing line breaks) and should open in the
// tagger's Text tab rather than an inline single-line editor.
[[nodiscard]] bool isMultilineMetadataField(const QModelIndex& index);

[[nodiscard]] QAbstractItemDelegate* createMetadataScalarDelegate(QObject* parent = nullptr);

} // namespace trackknife::bench
