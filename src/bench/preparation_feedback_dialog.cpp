// SPDX-License-Identifier: GPL-3.0-only

#include "bench/preparation_feedback_dialog.hpp"

#include "trackknife/core/local_sources.hpp"
#include "workspace/workspace_types.hpp"

#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSet>
#include <QSettings>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <vector>

namespace trackknife::bench {

QDialog* createPreparationFeedbackDialog(const QString& window_title, const QString& summary,
                                         const std::vector<PreparationFeedbackRow>& rows,
                                         QWidget* parent) {
    auto* dialog = new QDialog(parent);
    dialog->setObjectName(QStringLiteral("bench-preparation-feedback"));
    dialog->setWindowTitle(window_title);
    dialog->setWindowModality(Qt::WindowModal);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(720, rows.empty() ? 140 : 340);

    auto* layout = new QVBoxLayout(dialog);
    auto* summary_label = new QLabel(summary, dialog);
    summary_label->setObjectName(QStringLiteral("bench-preparation-feedback-summary"));
    summary_label->setWordWrap(true);
    layout->addWidget(summary_label);

    if (!rows.empty()) {
        auto* table = new QTreeWidget(dialog);
        table->setObjectName(QStringLiteral("bench-preparation-feedback-table"));
        table->setAccessibleName(QStringLiteral("Files that need attention"));
        table->setColumnCount(2);
        table->setHeaderLabels({QStringLiteral("File"), QStringLiteral("Problem")});
        table->setRootIsDecorated(false);
        table->setAlternatingRowColors(true);
        table->setUniformRowHeights(true);
        table->setTextElideMode(Qt::ElideMiddle);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        table->header()->setSectionResizeMode(1, QHeaderView::Stretch);
        for (const auto& row : rows) {
            auto* item = new QTreeWidgetItem(table, {row.file, row.detail});
            item->setToolTip(0, row.file);
            item->setToolTip(1, row.detail);
        }
        layout->addWidget(table, 1);
    }

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    buttons->setObjectName(QStringLiteral("bench-preparation-feedback-buttons"));
    if (auto* close = buttons->button(QDialogButtonBox::Close)) {
        close->setObjectName(QStringLiteral("bench-preparation-feedback-close"));
    }
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    layout->addWidget(buttons);
    return dialog;
}

QDialog* interruptedFilesDialog(const std::vector<EngineInterruption>& interruptions,
                                QWidget* parent) {
    if (interruptions.empty()) {
        return nullptr;
    }
    constexpr auto acknowledged_key = "workspace/acknowledged-interrupted-operations-v2";
    QSettings settings;
    auto acknowledged_list = settings.value(QLatin1String{acknowledged_key})
                                 .toString()
                                 .split(QChar{','}, Qt::SkipEmptyParts);
    QSet<QString> acknowledged{acknowledged_list.begin(), acknowledged_list.end()};
    std::vector<PreparationFeedbackRow> rows;
    const auto collect = [&acknowledged, &rows](const core::StableId& id,
                                                const std::string& raw_path, QString detail) {
        const auto key = QString::fromStdString(id.to_string());
        if (acknowledged.contains(key)) {
            return;
        }
        acknowledged.insert(key);
        rows.push_back(PreparationFeedbackRow{
            .file = QString::fromStdString(core::display_raw_path(raw_path)),
            .detail = std::move(detail),
        });
    };
    for (const auto& interruption : interruptions) {
        collect(interruption.id, interruption.raw_path, interruption.detail);
    }
    // Keep acknowledgements even when a transient database/open error omits an
    // incident from one startup scan. Replacing the list with only the current
    // scan made old terminal journal entries reappear later. Sync before the
    // dialog is shown so even a forced shutdown after Close cannot lose it.
    acknowledged_list = acknowledged.values();
    acknowledged_list.sort(Qt::CaseInsensitive);
    settings.setValue(QLatin1String{acknowledged_key}, acknowledged_list.join(QChar{','}));
    settings.sync();
    if (rows.empty()) {
        return nullptr;
    }
    return createPreparationFeedbackDialog(
        QStringLiteral("Interrupted file work"),
        QStringLiteral("Melody could not finish or safely undo %1 earlier %2. The listed "
                       "files were left as they are — check them before editing further.")
            .arg(rows.size())
            .arg(rows.size() == 1U ? QStringLiteral("operation") : QStringLiteral("operations")),
        rows, parent);
}

} // namespace trackknife::bench
