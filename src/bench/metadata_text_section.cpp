// SPDX-License-Identifier: GPL-3.0-only

#include "bench/metadata_text_section.hpp"

#include "bench/metadata_grid_model.hpp"
#include "bench/metadata_scalar_delegate.hpp"
#include "trackknife/metadata/field_suggestions.hpp"
#include "trackknife/metadata/flac_mapping.hpp"
#include "trackknife/metadata/lyrics.hpp"
#include "uicommon/colour_mix.hpp"

#include <QClipboard>
#include <QCompleter>
#include <QDesktopServices>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLayout>
#include <QLayoutItem>
#include <QLineEdit>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QStringListModel>
#include <QTextCursor>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>

#include <algorithm>
#include <set>
#include <utility>

namespace trackknife::bench {
namespace {

// Minimal wrapping layout so field chips and tool buttons stay usable on
// narrow or tiled windows without forcing a wide minimum width.
class WrapLayout final : public QLayout {
  public:
    explicit WrapLayout(QWidget* parent = nullptr, const int h_spacing = 5, const int v_spacing = 5)
        : QLayout(parent), h_spacing_(h_spacing), v_spacing_(v_spacing) {}

    ~WrapLayout() override {
        while (auto* item = takeAt(0)) {
            delete item;
        }
    }

    void addItem(QLayoutItem* item) override { items_.push_back(item); }
    [[nodiscard]] int count() const override { return static_cast<int>(items_.size()); }
    [[nodiscard]] QLayoutItem* itemAt(const int index) const override {
        return index >= 0 && index < count() ? items_[static_cast<std::size_t>(index)] : nullptr;
    }
    QLayoutItem* takeAt(const int index) override {
        if (index < 0 || index >= count()) {
            return nullptr;
        }
        auto* item = items_[static_cast<std::size_t>(index)];
        items_.erase(items_.begin() + index);
        return item;
    }
    [[nodiscard]] Qt::Orientations expandingDirections() const override { return {}; }
    [[nodiscard]] bool hasHeightForWidth() const override { return true; }
    [[nodiscard]] int heightForWidth(const int width) const override {
        return doLayout(QRect{0, 0, width, 0}, true);
    }
    void setGeometry(const QRect& rect) override {
        QLayout::setGeometry(rect);
        static_cast<void>(doLayout(rect, false));
    }
    [[nodiscard]] QSize sizeHint() const override { return minimumSize(); }
    [[nodiscard]] QSize minimumSize() const override {
        QSize size;
        for (const auto* item : items_) {
            size = size.expandedTo(item->minimumSize());
        }
        const auto m = contentsMargins();
        size += QSize{m.left() + m.right(), m.top() + m.bottom()};
        return size;
    }

  private:
    [[nodiscard]] int doLayout(const QRect& rect, const bool test_only) const {
        const auto m = contentsMargins();
        const auto effective = rect.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
        int x = effective.x();
        int y = effective.y();
        int line_height = 0;
        for (auto* item : items_) {
            const auto* widget = item->widget();
            if (widget != nullptr && widget->isHidden()) {
                continue;
            }
            const auto hint = item->sizeHint();
            int next_x = x + hint.width() + h_spacing_;
            if (next_x - h_spacing_ > effective.right() && line_height > 0) {
                x = effective.x();
                y += line_height + v_spacing_;
                next_x = x + hint.width() + h_spacing_;
                line_height = 0;
            }
            if (!test_only) {
                item->setGeometry(QRect{QPoint{x, y}, hint});
            }
            x = next_x;
            line_height = std::max(line_height, hint.height());
        }
        return y + line_height - rect.y() + m.bottom();
    }

    std::vector<QLayoutItem*> items_;
    int h_spacing_{5};
    int v_spacing_{5};
};

// Small rounded status pill painted directly from the active palette.
class TextPill final : public QLabel {
  public:
    explicit TextPill(QWidget* parent = nullptr) : QLabel(parent) {
        auto small = font();
        small.setPointSizeF(std::max(8.0, small.pointSizeF() * 0.88));
        small.setWeight(QFont::DemiBold);
        setFont(small);
        setContentsMargins(7, 2, 7, 2);
        setAlignment(Qt::AlignCenter);
    }

    void setAccent(const bool accent) {
        if (accent_ != accent) {
            accent_ = accent;
            update();
        }
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing, true);
        const auto base = palette().color(QPalette::Window);
        const auto ink = palette().color(QPalette::WindowText);
        const auto accent = palette().color(QPalette::Highlight);
        const auto border = accent_ ? ui::mix(base, accent, 0.72) : ui::mix(base, ink, 0.22);
        const auto fg = accent_ ? accent : palette().color(QPalette::PlaceholderText);
        const auto bg = accent_ ? ui::mix(base, accent, 0.12) : ui::mix(base, ink, 0.05);
        const auto area = QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setBrush(bg);
        painter.setPen(QPen{border, 1.0});
        painter.drawRoundedRect(area, area.height() / 2.0, area.height() / 2.0);
        painter.setPen(fg);
        painter.setFont(font());
        painter.drawText(rect(), Qt::AlignCenter, text());
    }

  private:
    bool accent_{false};
};

// Field selector chip at the top of the Text tab.
class FieldChipButton final : public QPushButton {
  public:
    FieldChipButton(const QString& label, const QString& meta, const bool active, const bool staged,
                    const bool dashed, QWidget* parent)
        : QPushButton(parent), label_(label), meta_(meta), active_(active), staged_(staged),
          dashed_(dashed) {
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setAutoDefault(false);
        setText(meta_.isEmpty() ? label_ : QStringLiteral("%1  %2").arg(label_, meta_));
        auto f = font();
        f.setPointSizeF(std::max(8.5, f.pointSizeF() * 0.94));
        if (active_ || staged_) {
            f.setWeight(QFont::DemiBold);
        }
        setFont(f);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }

    [[nodiscard]] QSize sizeHint() const override {
        const auto fm = fontMetrics();
        const int extra = staged_ ? 10 : 0;
        return QSize{fm.horizontalAdvance(text()) + 20 + extra, std::max(26, fm.height() + 10)};
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing, true);
        const auto base = palette().color(QPalette::Window);
        const auto ink = palette().color(QPalette::WindowText);
        const auto accent = palette().color(QPalette::Highlight);
        const auto accent_text = palette().color(QPalette::HighlightedText);

        QColor bg;
        QColor border;
        QColor fg;
        if (active_) {
            bg = accent;
            border = accent;
            fg = accent_text;
        } else if (dashed_) {
            bg = underMouse() ? ui::mix(base, ink, 0.06) : Qt::transparent;
            border = ui::mix(base, ink, underMouse() ? 0.36 : 0.22);
            fg = underMouse() ? ink : palette().color(QPalette::PlaceholderText);
        } else {
            bg = ui::mix(base, ink, isDown() ? 0.14 : (underMouse() ? 0.09 : 0.04));
            border = ui::mix(base, staged_ ? accent : ink, staged_ ? 0.55 : 0.18);
            fg = underMouse() || staged_ ? ink : palette().color(QPalette::PlaceholderText);
        }

        const auto area = QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5);
        QPen pen{border, 1.0};
        if (dashed_) {
            pen.setStyle(Qt::DashLine);
        }
        painter.setBrush(bg);
        painter.setPen(pen);
        painter.drawRoundedRect(area, 6.0, 6.0);

        auto text_rect = rect().adjusted(10, 0, -10, 0);
        if (staged_) {
            const auto dot_color = active_ ? accent_text : accent;
            painter.setPen(Qt::NoPen);
            painter.setBrush(dot_color);
            const double dot = 5.0;
            painter.drawEllipse(QRectF{text_rect.right() - dot, (height() - dot) / 2.0, dot, dot});
            text_rect.adjust(0, 0, -10, 0);
        }

        painter.setPen(fg);
        painter.setFont(font());
        painter.drawText(text_rect, Qt::AlignVCenter | Qt::AlignLeft, text());
    }

  private:
    QString label_;
    QString meta_;
    bool active_{false};
    bool staged_{false};
    bool dashed_{false};
};

[[nodiscard]] QString canonicalize_qstring(const QString& name) {
    const auto utf8 = name.trimmed().toUtf8();
    const auto identity = metadata::resolve_text_property_identity(
        std::string_view{utf8.constData(), static_cast<std::size_t>(utf8.size())});
    return QString::fromUtf8(identity.canonical_name.data(),
                             static_cast<qsizetype>(identity.canonical_name.size()));
}

[[nodiscard]] bool is_lyrics_canonical(const QString& canonical) {
    return canonical == QStringLiteral("lyrics") || canonical == QStringLiteral("unsyncedlyrics") ||
           canonical.startsWith(QStringLiteral("lyrics:"));
}

} // namespace

MetadataTextSection::MetadataTextSection(TaggerSession* session, QWidget* parent)
    : QWidget(parent), session_(session) {
    setObjectName(QStringLiteral("bench-metadata-text-section"));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 6, 0, 0);
    root->setSpacing(8);

    // Top chip bar: built-in multiline fields + any multiline/custom fields + "+ Other field…".
    chip_container_ = new QWidget(this);
    chip_container_->setObjectName(QStringLiteral("bench-metadata-text-fields"));
    chip_layout_ = new WrapLayout(chip_container_, 5, 5);
    chip_layout_->setContentsMargins(0, 0, 0, 0);
    root->addWidget(chip_container_);

    // Header + action toolbar (wraps cleanly on narrow tiled windows).
    auto* tools_host = new QWidget(this);
    auto* tools = new WrapLayout(tools_host, 6, 5);
    tools->setContentsMargins(0, 0, 0, 0);

    title_label_ = new QLabel(active_field_name_, tools_host);
    title_label_->setObjectName(QStringLiteral("bench-metadata-text-heading"));
    auto heading_font = title_label_->font();
    heading_font.setWeight(QFont::DemiBold);
    heading_font.setPointSizeF(heading_font.pointSizeF() * 1.06);
    title_label_->setFont(heading_font);
    tools->addWidget(title_label_);

    auto* kind = new TextPill(tools_host);
    kind->setObjectName(QStringLiteral("bench-metadata-text-kind"));
    kind_pill_ = kind;
    tools->addWidget(kind);

    auto* draft = new TextPill(tools_host);
    draft->setObjectName(QStringLiteral("bench-metadata-text-draft"));
    draft->setText(QStringLiteral("Draft"));
    draft->setAccent(true);
    draft_pill_ = draft;
    tools->addWidget(draft);

    paste_clean_ = new QPushButton(QStringLiteral("Paste && clean"), tools_host);
    paste_clean_->setObjectName(QStringLiteral("bench-metadata-text-paste-clean"));
    paste_clean_->setToolTip(
        QStringLiteral("Paste from clipboard and tidy line breaks, spacing, and footers"));
    paste_clean_->setAutoDefault(false);
    tools->addWidget(paste_clean_);

    clean_ = new QPushButton(QStringLiteral("Clean"), tools_host);
    clean_->setObjectName(QStringLiteral("bench-metadata-text-clean"));
    clean_->setToolTip(
        QStringLiteral("Tidy line breaks, extra blank lines, and trailing spaces in place"));
    clean_->setAutoDefault(false);
    tools->addWidget(clean_);

    compare_ = new QPushButton(QStringLiteral("Compare original"), tools_host);
    compare_->setObjectName(QStringLiteral("bench-metadata-text-compare"));
    compare_->setCheckable(true);
    compare_->setAutoDefault(false);
    tools->addWidget(compare_);

    revert_ = new QPushButton(QStringLiteral("Revert"), tools_host);
    revert_->setObjectName(QStringLiteral("bench-metadata-text-revert"));
    revert_->setToolTip(QStringLiteral("Restore the value currently stored in the file"));
    revert_->setAutoDefault(false);
    tools->addWidget(revert_);

    google_ = new QPushButton(QStringLiteral("Search Google"), tools_host);
    google_->setObjectName(QStringLiteral("bench-metadata-text-google"));
    google_->setAutoDefault(false);
    google_->hide();
    tools->addWidget(google_);

    root->addWidget(tools_host);

    notice_label_ = new QLabel(this);
    notice_label_->setObjectName(QStringLiteral("bench-metadata-text-notice"));
    notice_label_->setWordWrap(true);
    notice_label_->setForegroundRole(QPalette::PlaceholderText);
    notice_label_->hide();
    root->addWidget(notice_label_);

    // Side-by-side original comparison (hidden by default) + full-height draft editor.
    splitter_ = new QSplitter(Qt::Horizontal, this);
    splitter_->setChildrenCollapsible(false);

    original_pane_ = new QWidget(splitter_);
    auto* orig_layout = new QVBoxLayout(original_pane_);
    orig_layout->setContentsMargins(0, 0, 0, 0);
    orig_layout->setSpacing(4);
    auto* orig_heading = new QLabel(QStringLiteral("Original (in file)"), original_pane_);
    orig_heading->setForegroundRole(QPalette::PlaceholderText);
    orig_layout->addWidget(orig_heading);
    original_view_ = new QPlainTextEdit(original_pane_);
    original_view_->setObjectName(QStringLiteral("bench-metadata-text-original"));
    original_view_->setReadOnly(true);
    original_view_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    original_view_->document()->setDocumentMargin(8.0);
    orig_layout->addWidget(original_view_, 1);
    original_pane_->hide();

    auto* draft_pane = new QWidget(splitter_);
    auto* draft_layout = new QVBoxLayout(draft_pane);
    draft_layout->setContentsMargins(0, 0, 0, 0);
    draft_layout->setSpacing(4);
    draft_heading_ = new QLabel(QStringLiteral("Draft"), draft_pane);
    draft_heading_->setForegroundRole(QPalette::PlaceholderText);
    draft_heading_->hide();
    draft_layout->addWidget(draft_heading_);
    editor_ = new QPlainTextEdit(draft_pane);
    editor_->setObjectName(QStringLiteral("bench-metadata-text-editor"));
    editor_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    editor_->setTabChangesFocus(true);
    editor_->document()->setDocumentMargin(8.0);
    draft_layout->addWidget(editor_, 1);

    splitter_->addWidget(original_pane_);
    splitter_->addWidget(draft_pane);
    splitter_->setStretchFactor(0, 1);
    splitter_->setStretchFactor(1, 1);
    root->addWidget(splitter_, 1);

    // Compact footer: line/char count + brief action feedback.
    auto* footer = new QHBoxLayout;
    footer->setContentsMargins(0, 0, 0, 0);
    footer->setSpacing(8);
    stats_label_ = new QLabel(this);
    stats_label_->setObjectName(QStringLiteral("bench-metadata-text-stats"));
    stats_label_->setForegroundRole(QPalette::PlaceholderText);
    footer->addWidget(stats_label_);
    feedback_label_ = new QLabel(this);
    feedback_label_->setObjectName(QStringLiteral("bench-metadata-text-feedback"));
    feedback_label_->setForegroundRole(QPalette::Link);
    footer->addWidget(feedback_label_);
    footer->addStretch(1);
    root->addLayout(footer);

    feedback_timer_.setSingleShot(true);
    feedback_timer_.setInterval(2'400);
    connect(&feedback_timer_, &QTimer::timeout, feedback_label_, &QLabel::clear);

    connect(editor_, &QPlainTextEdit::textChanged, this, [this] { commitEditorText(); });
    connect(paste_clean_, &QPushButton::clicked, this, [this] { pasteAndClean(); });
    connect(clean_, &QPushButton::clicked, this, [this] { cleanCurrent(); });
    connect(revert_, &QPushButton::clicked, this, [this] { revertCurrent(); });
    connect(compare_, &QPushButton::toggled, this, [this](const bool on) {
        original_pane_->setVisible(on);
        draft_heading_->setVisible(on);
        if (on) {
            const auto half = std::max(160, splitter_->width() / 2);
            splitter_->setSizes({half, half});
        }
    });
    connect(google_, &QPushButton::clicked, this, [this] {
        if (google_query_.isEmpty()) {
            return;
        }
        QUrl url{QStringLiteral("https://www.google.com/search")};
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("q"), google_query_);
        url.setQuery(query);
        QDesktopServices::openUrl(url);
    });

    syncFromSession();
}

void MetadataTextSection::syncFromSession() {
    if (syncing_) {
        return;
    }
    rebuildChips();
    loadActiveField();
}

void MetadataTextSection::selectField(const QString& field_name, std::optional<QString> prefill) {
    const auto trimmed = field_name.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }
    active_field_name_ = trimmed;
    active_canonical_ = canonicalize_qstring(trimmed);
    const bool already_custom =
        std::ranges::any_of(custom_fields_, [this](const QString& existing) {
            return canonicalize_qstring(existing) == active_canonical_;
        });
    if (!already_custom && active_canonical_ != QStringLiteral("lyrics") &&
        active_canonical_ != QStringLiteral("comment")) {
        custom_fields_.push_back(trimmed);
    }

    if (prefill && session_ != nullptr && session_->selectionReady()) {
        const auto row = session_->addField(active_field_name_);
        if (row >= 0) {
            session_->setMultilineValue(row, *prefill);
        }
    }
    syncFromSession();
    editor_->setFocus(Qt::OtherFocusReason);
    editor_->moveCursor(QTextCursor::End);
}

int MetadataTextSection::rowOfField(const QString& field_name) const {
    if (session_ == nullptr || session_->aggregateModel() == nullptr) {
        return -1;
    }
    return session_->aggregateModel()->fieldRow(field_name).value_or(-1);
}

std::vector<MetadataTextSection::ChipEntry> MetadataTextSection::collectChips() const {
    std::vector<ChipEntry> chips;
    std::set<QString> seen;

    const auto add_entry = [&](const QString& display_name, const QString& canonical,
                               const int row) {
        if (canonical.isEmpty() || !seen.insert(canonical).second) {
            return;
        }
        QString meta;
        bool staged = false;
        if (row >= 0 && session_ != nullptr && session_->aggregateModel() != nullptr &&
            session_->selectionReady()) {
            const auto* model = session_->aggregateModel();
            const auto draft_index = model->index(row, 2);
            staged = draft_index.data(metadata_cell_staged_role).toBool();
            const auto values = draft_index.data(metadata_cell_values_role).toStringList();
            if (values.size() == 1 && !values.front().isEmpty()) {
                const auto lines = values.front().count(QLatin1Char('\n')) + 1;
                meta = QStringLiteral("%1L").arg(lines);
            } else if (values.size() > 1) {
                meta = QStringLiteral("%1 vals").arg(values.size());
            } else if (session_->selectedItemCount() > 1U &&
                       draft_index.data(Qt::DisplayRole)
                           .toString()
                           .contains(QStringLiteral("various"), Qt::CaseInsensitive)) {
                meta = QStringLiteral("various");
            }
        }
        chips.push_back(ChipEntry{.field_name = display_name,
                                  .canonical_name = canonical,
                                  .row = row,
                                  .meta = std::move(meta),
                                  .staged = staged});
    };

    // Always offer LYRICS and Comment first so they are one click away.
    const auto lyrics_row = rowOfField(QStringLiteral("LYRICS"));
    add_entry(lyrics_row >= 0 && session_->aggregateModel() != nullptr
                  ? session_->aggregateModel()->index(lyrics_row, 0).data().toString()
                  : QStringLiteral("LYRICS"),
              QStringLiteral("lyrics"), lyrics_row);

    const auto comment_row = rowOfField(QStringLiteral("COMMENT"));
    add_entry(comment_row >= 0 && session_->aggregateModel() != nullptr
                  ? session_->aggregateModel()->index(comment_row, 0).data().toString()
                  : QStringLiteral("Comment"),
              QStringLiteral("comment"), comment_row);

    // Add any other multiline fields present in the current files.
    if (session_ != nullptr && session_->aggregateModel() != nullptr) {
        const auto* model = session_->aggregateModel();
        for (int row = 0; row < model->rowCount(); ++row) {
            const auto draft_index = model->index(row, 2);
            const auto canonical =
                model->index(row, 0).data(metadata_field_canonical_name_role).toString();
            if (seen.contains(canonical)) {
                continue;
            }
            const auto values = draft_index.data(metadata_cell_values_role).toStringList();
            const auto baseline =
                draft_index.data(metadata_cell_baseline_values_role).toStringList();
            const bool has_content = !values.isEmpty() || !baseline.isEmpty();
            if (has_content && isMultilineMetadataField(draft_index)) {
                add_entry(model->index(row, 0).data().toString(), canonical, row);
            }
        }
    }

    // Keep any custom fields the user explicitly chose for this tab session.
    for (const auto& custom : custom_fields_) {
        const auto canonical = canonicalize_qstring(custom);
        const auto row = rowOfField(custom);
        const auto label = row >= 0 && session_ != nullptr && session_->aggregateModel() != nullptr
                               ? session_->aggregateModel()->index(row, 0).data().toString()
                               : custom;
        add_entry(label, canonical, row);
    }

    return chips;
}

void MetadataTextSection::rebuildChips() {
    while (auto* item = chip_layout_->takeAt(0)) {
        if (auto* widget = item->widget()) {
            widget->deleteLater();
        }
        delete item;
    }

    const auto chips = collectChips();
    for (const auto& entry : chips) {
        const bool active = entry.canonical_name == active_canonical_;
        auto* button = new FieldChipButton(entry.field_name, entry.meta, active, entry.staged,
                                           false, chip_container_);
        button->setObjectName(QStringLiteral("bench-metadata-text-chip-") + entry.canonical_name);
        connect(button, &QPushButton::clicked, this,
                [this, name = entry.field_name] { selectField(name); });
        chip_layout_->addWidget(button);
    }

    auto* add = new FieldChipButton(QStringLiteral("+ Other field\u2026"), {}, false, false, true,
                                    chip_container_);
    add->setObjectName(QStringLiteral("bench-metadata-text-add-field"));
    add->setToolTip(QStringLiteral("Edit any existing or custom metadata field as multiline text"));
    add->setEnabled(session_ != nullptr && session_->selectionReady());
    connect(add, &QPushButton::clicked, this, [this] { promptOtherField(); });
    chip_layout_->addWidget(add);
}

void MetadataTextSection::loadActiveField() {
    syncing_ = true;
    const auto ready = session_ != nullptr && session_->selectionReady();
    editor_->setEnabled(ready);
    paste_clean_->setEnabled(ready);
    compare_->setEnabled(ready);

    if (!ready) {
        title_label_->setText(active_field_name_);
        is_lyrics_ = is_lyrics_canonical(active_canonical_);
        original_text_.clear();
        original_uniform_ = true;
        has_notice_ = false;
        google_query_.clear();
        notice_label_->hide();
        google_->hide();
        editor_->clear();
        original_view_->clear();
        syncing_ = false;
        refreshChrome();
        return;
    }

    const auto row = rowOfField(active_field_name_);
    const auto field = row >= 0 ? session_->multilineField(row) : std::nullopt;
    if (field) {
        active_field_name_ = field->field_name;
        active_canonical_ = field->canonical_name;
        is_lyrics_ = field->is_lyrics;
        original_text_ = field->original_text;
        original_uniform_ = field->original_uniform;
        has_notice_ = !field->notice.isEmpty();
        google_query_ = field->google_query;
        title_label_->setText(field->field_name);
        notice_label_->setText(field->notice);
        notice_label_->setVisible(has_notice_);
        if (editor_->toPlainText() != field->draft_text) {
            editor_->setPlainText(field->draft_text);
        }
        if (!original_uniform_) {
            original_view_->clear();
            original_view_->setPlaceholderText(
                QStringLiteral("(different values across the selected files)"));
        } else if (original_text_.isEmpty()) {
            original_view_->clear();
            original_view_->setPlaceholderText(QStringLiteral("(not present in file)"));
        } else if (original_view_->toPlainText() != original_text_) {
            original_view_->setPlainText(original_text_);
        }
    } else {
        // Field does not exist in the file yet (e.g., LYRICS or Comment before
        // first edit): show an empty editor ready to type or paste into.
        is_lyrics_ = is_lyrics_canonical(active_canonical_);
        original_text_.clear();
        original_uniform_ = true;
        has_notice_ = false;
        google_query_.clear();
        title_label_->setText(active_field_name_);
        notice_label_->hide();
        if (!editor_->toPlainText().isEmpty()) {
            editor_->clear();
        }
        original_view_->clear();
        original_view_->setPlaceholderText(QStringLiteral("(not present in file)"));

        // Still build a Google lyrics query if a single track is selected.
        if (is_lyrics_ && session_->gridModel() != nullptr && session_->selectedItemCount() == 1U) {
            const auto selected = session_->selectedItems();
            if (selected.size() == 1U) {
                const auto item_row = static_cast<int>(selected.front());
                const auto* grid = session_->gridModel();
                const auto first_val = [&](const QString& key) -> QString {
                    const auto col = grid->fieldColumn(key);
                    if (!col) {
                        return {};
                    }
                    const auto values =
                        grid->index(item_row, *col).data(metadata_cell_values_role).toStringList();
                    return values.isEmpty() ? QString{} : values.front().trimmed();
                };
                QStringList parts;
                auto artist = first_val(QStringLiteral("ARTIST"));
                if (artist.isEmpty()) {
                    artist = first_val(QStringLiteral("ALBUMARTIST"));
                }
                const auto title = first_val(QStringLiteral("TITLE"));
                if (!artist.isEmpty()) {
                    parts << artist;
                }
                if (!title.isEmpty()) {
                    parts << title;
                }
                if (!parts.isEmpty()) {
                    parts << QStringLiteral("lyrics");
                    google_query_ = parts.join(QLatin1Char(' '));
                }
            }
        }
    }

    editor_->setPlaceholderText(
        has_notice_ ? QStringLiteral("Type or paste to replace %1 on the selected files\u2026")
                          .arg(active_field_name_)
                    : QStringLiteral("Type or paste %1\u2026").arg(active_field_name_.toLower()));
    google_->setVisible(is_lyrics_ && !google_query_.isEmpty());
    if (!google_query_.isEmpty()) {
        google_->setToolTip(QStringLiteral("Search Google for %1").arg(google_query_));
    }

    syncing_ = false;
    refreshChrome();
}

void MetadataTextSection::commitEditorText() {
    if (syncing_ || session_ == nullptr || !session_->selectionReady()) {
        return;
    }
    syncing_ = true;
    const auto text = editor_->toPlainText();
    auto row = rowOfField(active_field_name_);
    if (row < 0 && !text.isEmpty()) {
        row = session_->addField(active_field_name_);
    }
    if (row >= 0) {
        session_->setMultilineValue(row, text);
    }
    syncing_ = false;
    rebuildChips();
    refreshChrome();
}

void MetadataTextSection::replaceEditorTextUndoable(const QString& replacement) {
    if (editor_->toPlainText() == replacement) {
        return;
    }
    auto cursor = editor_->textCursor();
    cursor.beginEditBlock();
    cursor.select(QTextCursor::Document);
    cursor.insertText(replacement);
    cursor.endEditBlock();
    editor_->setTextCursor(cursor);
}

void MetadataTextSection::pasteAndClean() {
    const auto* clipboard = QGuiApplication::clipboard();
    const auto raw = clipboard != nullptr ? clipboard->text() : QString{};
    const auto cleaned = metadata::clean_pasted_lyrics(raw.toStdString());
    if (cleaned.empty()) {
        showFeedback(QStringLiteral("Clipboard has no text"));
        return;
    }
    replaceEditorTextUndoable(QString::fromStdString(cleaned));
    showFeedback(QStringLiteral("Pasted & cleaned"));
    editor_->setFocus(Qt::OtherFocusReason);
}

void MetadataTextSection::cleanCurrent() {
    const auto current = editor_->toPlainText();
    const auto cleaned =
        QString::fromStdString(metadata::clean_pasted_lyrics(current.toStdString()));
    if (cleaned == current) {
        showFeedback(QStringLiteral("Already clean"));
        return;
    }
    replaceEditorTextUndoable(cleaned);
    showFeedback(QStringLiteral("Cleaned formatting"));
    editor_->setFocus(Qt::OtherFocusReason);
}

void MetadataTextSection::revertCurrent() {
    if (!original_uniform_) {
        return;
    }
    replaceEditorTextUndoable(original_text_);
    showFeedback(QStringLiteral("Reverted to original"));
}

void MetadataTextSection::promptOtherField() {
    if (session_ == nullptr || !session_->selectionReady()) {
        return;
    }
    auto* prompt = new QInputDialog(this);
    prompt->setObjectName(QStringLiteral("bench-metadata-text-add-field-dialog"));
    prompt->setWindowTitle(QStringLiteral("Edit field as multiline text"));
    prompt->setLabelText(QStringLiteral("Field name (existing or new custom tag):"));
    prompt->setInputMode(QInputDialog::TextInput);
    prompt->setWindowModality(Qt::WindowModal);
    prompt->setAttribute(Qt::WA_DeleteOnClose);
    auto* field_name = prompt->findChild<QLineEdit*>();
    Q_ASSERT(field_name != nullptr);
    field_name->setObjectName(QStringLiteral("bench-metadata-text-add-field-name"));
    auto* completion_model = new QStringListModel(prompt);
    auto* completer = new QCompleter(completion_model, prompt);
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    completer->setCompletionMode(QCompleter::UnfilteredPopupCompletion);
    completer->setMaxVisibleItems(12);
    field_name->setCompleter(completer);
    completion_model->setStringList(session_->fieldNameSuggestions({}));
    connect(prompt, &QInputDialog::textValueChanged, this,
            [this, prompt, field_name, completion_model, completer](const QString& text) {
                if (session_ == nullptr) {
                    return;
                }
                completion_model->setStringList(session_->fieldNameSuggestions(text));
                if (text.trimmed().isEmpty() || completion_model->rowCount() == 0) {
                    return;
                }
                QTimer::singleShot(0, prompt, [prompt, field_name, completer] {
                    if (prompt->isVisible() && field_name->hasFocus()) {
                        completer->complete();
                    }
                });
            });
    connect(prompt, &QDialog::accepted, this, [this, prompt] {
        const auto chosen = prompt->textValue().trimmed();
        if (chosen.isEmpty() || session_ == nullptr) {
            return;
        }
        static_cast<void>(session_->addField(chosen));
        selectField(chosen);
    });
    prompt->open();
}

void MetadataTextSection::showFeedback(const QString& message) {
    feedback_label_->setText(message);
    feedback_timer_.start();
}

void MetadataTextSection::refreshChrome() {
    const auto current = editor_->toPlainText();
    const bool synced = is_lyrics_ && metadata::parse_lyrics(current.toStdString()).synced;
    if (auto* kind = static_cast<TextPill*>(kind_pill_); kind != nullptr) {
        if (is_lyrics_) {
            kind->setText(synced ? QStringLiteral("Synced LRC") : QStringLiteral("Plain lyrics"));
            kind->setAccent(synced);
        } else {
            kind->setText(QStringLiteral("Multiline text"));
            kind->setAccent(false);
        }
    }

    const auto desired_font = synced ? QFontDatabase::systemFont(QFontDatabase::FixedFont) : font();
    if (editor_->font() != desired_font) {
        editor_->setFont(desired_font);
        original_view_->setFont(desired_font);
    }

    const bool differs = !original_uniform_ ? !current.isEmpty() : current != original_text_;
    draft_pill_->setVisible(differs);
    revert_->setEnabled(session_ != nullptr && session_->selectionReady() && original_uniform_ &&
                        current != original_text_);
    clean_->setEnabled(session_ != nullptr && session_->selectionReady() && !current.isEmpty());

    const auto lines = current.isEmpty() ? 0 : current.count(QLatin1Char('\n')) + 1;
    stats_label_->setText(
        has_notice_ && current.isEmpty()
            ? QStringLiteral("Various values across selected files")
            : QStringLiteral("%1 %2 · %3 chars")
                  .arg(lines)
                  .arg(lines == 1 ? QStringLiteral("line") : QStringLiteral("lines"))
                  .arg(current.size()));
}

} // namespace trackknife::bench
