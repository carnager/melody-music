// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "workspace/tagger_session.hpp"

#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QWidget>

#include <optional>
#include <vector>

class QLabel;
class QLayout;
class QPlainTextEdit;
class QPushButton;
class QSplitter;

namespace trackknife::bench {

// Full-height "Text" tab in the tag editor for editing any multiline metadata
// field (LYRICS, Comment, Description, or arbitrary custom fields added via
// "+ Other field…"). Stays live with the file selection on the left so you can
// step through tracks of an album and commit all edits in one Apply.
class MetadataTextSection final : public QWidget {
    Q_OBJECT

  public:
    explicit MetadataTextSection(TaggerSession* session, QWidget* parent = nullptr);

    // Refreshes available field chips and the active field's draft/original
    // text from the session (selection change, Undo/Redo, or external edits).
    void syncFromSession();

    // Selects `field_name` (adding a chip for it if custom), optionally stages
    // `prefill` as the draft value, and focuses the text editor.
    void selectField(const QString& field_name, std::optional<QString> prefill = std::nullopt);

  private:
    struct ChipEntry {
        QString field_name;
        QString canonical_name;
        int row{-1};
        QString meta;
        bool staged{false};
    };

    void rebuildChips();
    void loadActiveField();
    void commitEditorText();
    void replaceEditorTextUndoable(const QString& replacement);
    void pasteAndClean();
    void cleanCurrent();
    void revertCurrent();
    void promptOtherField();
    void showFeedback(const QString& message);
    void refreshChrome();
    [[nodiscard]] int rowOfField(const QString& field_name) const;
    [[nodiscard]] std::vector<ChipEntry> collectChips() const;

    QPointer<TaggerSession> session_;
    QString active_field_name_{QStringLiteral("LYRICS")};
    QString active_canonical_{QStringLiteral("lyrics")};
    QStringList custom_fields_;

    // Cached state of the currently loaded field so chrome updates stay exact.
    bool is_lyrics_{true};
    QString original_text_;
    bool original_uniform_{true};
    bool has_notice_{false};
    QString google_query_;
    bool syncing_{false};

    QWidget* chip_container_{nullptr};
    QLayout* chip_layout_{nullptr};
    QLabel* title_label_{nullptr};
    QWidget* kind_pill_{nullptr};
    QWidget* draft_pill_{nullptr};
    QPushButton* paste_clean_{nullptr};
    QPushButton* clean_{nullptr};
    QPushButton* compare_{nullptr};
    QPushButton* revert_{nullptr};
    QPushButton* google_{nullptr};
    QLabel* notice_label_{nullptr};
    QSplitter* splitter_{nullptr};
    QWidget* original_pane_{nullptr};
    QPlainTextEdit* original_view_{nullptr};
    QLabel* draft_heading_{nullptr};
    QPlainTextEdit* editor_{nullptr};
    QLabel* stats_label_{nullptr};
    QLabel* feedback_label_{nullptr};
    QTimer feedback_timer_;
};

} // namespace trackknife::bench
