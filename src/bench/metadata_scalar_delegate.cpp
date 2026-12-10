// SPDX-License-Identifier: GPL-3.0-only

#include "bench/metadata_scalar_delegate.hpp"

#include "bench/metadata_grid_model.hpp"

#include <QAbstractItemModel>
#include <QLineEdit>
#include <QModelIndex>
#include <QStyledItemDelegate>

#include <algorithm>

namespace trackknife::bench {

bool isMultilineMetadataField(const QModelIndex& index) {
    if (!index.isValid()) {
        return false;
    }
    const auto canonical = index.data(metadata_field_canonical_name_role).toString();
    if (canonical == QStringLiteral("lyrics") || canonical == QStringLiteral("unsyncedlyrics") ||
        canonical.startsWith(QStringLiteral("lyrics:")) || canonical == QStringLiteral("comment") ||
        canonical == QStringLiteral("description") || canonical == QStringLiteral("synopsis") ||
        canonical == QStringLiteral("linernotes")) {
        return true;
    }
    const auto has_break = [](const QString& value) {
        return value.contains(QLatin1Char('\n')) || value.contains(QLatin1Char('\r'));
    };
    const auto values = index.data(metadata_cell_values_role).toStringList();
    if (std::ranges::any_of(values, has_break)) {
        return true;
    }
    const auto baseline = index.data(metadata_cell_baseline_values_role).toStringList();
    return std::ranges::any_of(baseline, has_break);
}

namespace {

class MetadataScalarDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    [[nodiscard]] QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem&,
                                        const QModelIndex& index) const override {
        if (index.column() <= 0 || isMultilineMetadataField(index)) {
            return nullptr;
        }
        auto* editor = new QLineEdit(parent);
        editor->setFrame(false);
        return editor;
    }

    void setEditorData(QWidget* editor, const QModelIndex& index) const override {
        auto* line = qobject_cast<QLineEdit*>(editor);
        if (line == nullptr) {
            return;
        }
        const auto values = index.data(metadata_cell_values_role).toStringList();
        const auto placeholder =
            values.empty() ? QStringLiteral("Type a value")
                           : QStringLiteral("Type to replace %1 exact values").arg(values.size());
        if (values.size() == 1) {
            line->setText(values.front());
            line->selectAll();
        } else {
            line->clear();
            line->setPlaceholderText(placeholder);
        }
        line->setModified(false);
    }

    void setModelData(QWidget* editor, QAbstractItemModel* model,
                      const QModelIndex& index) const override {
        auto* line = qobject_cast<QLineEdit*>(editor);
        if (line != nullptr && line->isModified()) {
            model->setData(index, line->text(), Qt::EditRole);
        }
    }
};

} // namespace

QAbstractItemDelegate* createMetadataScalarDelegate(QObject* parent) {
    return new MetadataScalarDelegate(parent);
}

} // namespace trackknife::bench
