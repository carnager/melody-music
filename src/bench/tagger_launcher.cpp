// SPDX-License-Identifier: GPL-3.0-only
#include "bench/tagger_launcher.hpp"

#include "bench/catalogue_source.hpp"
#include "bench/engine_folder_dialog.hpp"
#include "bench/metadata_properties_dialog.hpp"
#include "bench/settings_dialog.hpp"
#include "bench/undo_location_widget.hpp"
#include "trackknife/engine/remote_file_work.hpp"
#include "workspace/file_opening.hpp"
#include "workspace/preset_service.hpp"
#include "workspace/undo_location_session.hpp"

#include <QApplication>
#include <QCloseEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QProgressBar>
#include <QPushButton>
#include <QShortcut>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <utility>

namespace trackknife::bench {

struct TaggerFiles {
    std::shared_ptr<engine::RemoteFileWork> work;
    EngineKey key;
    QString name;
    DiscoveryOutcome discovered;
    std::vector<EngineInterruption> interruptions;
};

namespace {
TaggerFiles readSelection(const std::vector<std::string>& paths,
                          const std::optional<RemoteEngineSetting>& remote,
                          const core::CancellationToken& cancelled) {
    TaggerFiles result;
    if (cancelled.is_cancellation_requested())
        return result;
    auto& error = result.discovered.failure;
    auto source = remote
                      ? std::make_unique<CatalogueSource>(remote->address, sharedEnginePassword())
                      : std::make_unique<CatalogueSource>();
    if (source->endpoint() && source->endpoint()->tcp()) {
        static_cast<void>(source->open());
    }
    if (!source->reachable()) {
        error = source->describe();
        return result;
    }
    if (remote && (source->engineId().isEmpty() ||
                   (!remote->id.isEmpty() && source->engineId() != remote->id))) {
        error = QObject::tr("The engine at this address does not match the saved engine.");
        return result;
    }
    result.key = remote ? EngineKey::fromText(source->engineId()) : EngineKey::local();
    result.name = remote ? source->name() : QObject::tr("This computer");
    result.work = std::make_shared<engine::RemoteFileWork>(*source->endpoint());
    if (cancelled.is_cancellation_requested())
        return result;
    auto report = result.work->interrupted();
    if (!report) {
        error = QString::fromStdString(report.error().message);
        return result;
    }
    result.interruptions = interruptedFiles(*report);
    configureTaggerLookups(*result.work);
    if (cancelled.is_cancellation_requested())
        return result;
    result.discovered = discoverFiles(result.work, paths);
    return result;
}

void showSettings(MetadataPropertiesDialog* editor, const TaggerFiles& target,
                  const OutputProfileStore& profiles, SettingsPage page, bool destinations) {
    const auto& work = target.work;
    auto undo = [work, key = target.key, name = target.name](QWidget* parent) {
        auto folders = key.isLocal() ? EngineFolderLister{} : taggerFolders(parent, work);
        auto* session = new UndoLocationSession(work, std::move(folders), parent);
        return new UndoLocationWidget(*session, name, parent);
    };
    auto* settings = new SettingsDialog(editor, profiles, {}, {}, {}, std::move(undo),
                                        SettingsDialog::Scope::tagger);
    QObject::connect(settings, &SettingsDialog::outputProfilesChanged, editor, [] {
        for (auto* window : QApplication::topLevelWidgets()) {
            if (auto* open = qobject_cast<MetadataPropertiesDialog*>(window)) {
                open->reloadOutputProfiles();
            }
        }
    });
    QObject::connect(settings, &QDialog::accepted, editor, [work] {
        static_cast<void>(QtConcurrent::run([work] { configureTaggerLookups(*work, true); }));
    });
    if (destinations)
        settings->showDestinationsOf(target.key.text());
    else if (page == SettingsPage::naming)
        settings->showNamingLayouts();
    else
        settings->showPage(page);
    settings->open();
}

std::vector<std::string> localPaths(const QMimeData& data) {
    std::vector<std::string> paths;
    for (const auto& url : data.urls()) {
        if (!url.isLocalFile() ||
            (!url.host().isEmpty() && url.host() != QStringLiteral("localhost")) ||
            !url.path().startsWith(QLatin1Char('/')))
            return {};
        paths.push_back(
            QByteArray::fromPercentEncoding(url.path(QUrl::FullyEncoded).toLatin1()).toStdString());
    }
    return paths;
}
} // namespace

TaggerLauncher::TaggerLauncher(PresetService& presets) : presets_(presets) {
    setWindowTitle(tr("Melody Tagger"));
    setAcceptDrops(true);
    installEventFilter(this);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->setSpacing(16);
    status_ = new QLabel(tr("Drop audio files or a folder here"), this);
    status_->setAlignment(Qt::AlignCenter);
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->setMinimumWidth(360);
    layout->addWidget(status_);
    progress_ = new QProgressBar(this);
    progress_->setRange(0, 0);
    layout->addWidget(progress_);
    cancel_ = new QPushButton(tr("Cancel"), this);
    connect(cancel_, &QPushButton::clicked, this, &QWidget::close);
    layout->addWidget(cancel_, 0, Qt::AlignCenter);
    choices_ = new QWidget(this);
    auto* choices = new QHBoxLayout(choices_);
    choices->setContentsMargins(0, 0, 0, 0);
    auto* files = new QPushButton(tr("Open files…"), choices_);
    files->setDefault(true);
    files->setShortcut(QKeySequence::Open);
    connect(files, &QPushButton::clicked, this, [this] {
        std::vector<std::string> paths;
        for (const auto& path : QFileDialog::getOpenFileNames(this, tr("Open files"))) {
            paths.push_back(QFile::encodeName(path).toStdString());
        }
        if (!paths.empty())
            openFiles(std::move(paths));
    });
    choices->addWidget(files);
    auto* folder = new QPushButton(tr("Open folder…"), choices_);
    connect(folder, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getExistingDirectory(this, tr("Open folder"));
        if (!path.isEmpty())
            openFiles({QFile::encodeName(path).toStdString()});
    });
    choices->addWidget(folder);
    const auto engines = loadRemoteEngines();
    if (!engines.empty()) {
        auto* pick = new QPushButton(tr("Open from engine…"), choices_);
        auto* menu = new QMenu(pick);
        for (const auto& engine : engines) {
            menu->addAction(engine.label(), this, [this, engine] { chooseRemoteFolder(engine); });
        }
        pick->setMenu(menu);
        choices->addWidget(pick);
    }
    retry_ = new QPushButton(tr("Retry"), choices_);
    choices->addWidget(retry_);
    layout->addWidget(choices_);
    busy(false);
    new QShortcut(QKeySequence::Cancel, this, [this] { close(); });
}

void TaggerLauncher::chooseRemoteFolder(const RemoteEngineSetting& remote) {
    auto endpoint = protocol::Endpoint::parse(remote.address.toStdString(),
                                              sharedEnginePassword().toStdString());
    if (!endpoint) {
        status_->setText(tr("Invalid engine address"));
        return;
    }
    auto work = std::make_shared<engine::RemoteFileWork>(std::move(*endpoint));
    auto folders = taggerFolders(this, work);
    folders.make = {};
    auto* picker = new EngineFolderDialog(remote.label(), std::move(folders), {}, this);
    picker->setAttribute(Qt::WA_DeleteOnClose);
    connect(picker, &EngineFolderDialog::folderChosen, this,
            [this, remote](const QByteArray& path) { openFiles({path.toStdString()}, remote); });
    picker->open();
}

void TaggerLauncher::busy(bool opening) {
    choices_->setVisible(!opening);
    retry_->hide();
    progress_->setVisible(opening);
    cancel_->setVisible(opening);
    adjustSize();
}

void TaggerLauncher::closeEvent(QCloseEvent* event) {
    if (pending_) {
        pending_->request_cancellation();
        pending_.reset();
        busy(false);
        status_->setText(tr("Drop audio files or a folder here"));
    }
    QWidget::closeEvent(event);
}

bool TaggerLauncher::eventFilter(QObject* watched, QEvent* event) {
    if ((event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove ||
         event->type() == QEvent::Drop) &&
        !pending_) {
        auto* drop = static_cast<QDropEvent*>(event);
        auto paths = localPaths(*drop->mimeData());
        if (!paths.empty() && drop->possibleActions().testFlag(Qt::CopyAction)) {
            drop->setDropAction(Qt::CopyAction);
            drop->accept();
            if (event->type() == QEvent::Drop)
                openFiles(std::move(paths));
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void TaggerLauncher::openFiles(std::vector<std::string> paths,
                               std::optional<RemoteEngineSetting> remote) {
    show();
    raise();
    activateWindow();
    if (pending_ || paths.empty())
        return;
    retry_->disconnect(this);
    const auto token = pending_.emplace().token();
    status_->setText(tr("Opening files…"));
    busy(true);
    auto* watcher = new QFutureWatcher<TaggerFiles>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, token, paths, remote] {
        watcher->deleteLater();
        if (token.is_cancellation_requested())
            return;
        pending_.reset();
        busy(false);
        status_->setText(tr("Drop audio files or a folder here"));
        auto result = watcher->future().takeResult();
        auto& found = result.discovered;
        if (!found.failure.isEmpty() || found.rows.empty()) {
            status_->setText(found.failure.isEmpty() ? tr("No audio files could be opened.")
                                                     : found.failure);
            connect(retry_, &QPushButton::clicked, this,
                    [this, paths, remote] { openFiles(paths, remote); });
            retry_->show();
            adjustSize();
            return;
        }
        if (found.unopened || found.truncated) {
            const auto warning = found.truncated
                                     ? tr("The engine reached its file limit.")
                                     : tr("%1 paths could not be opened.").arg(found.unopened);
            if (QMessageBox::question(
                    this, tr("Incomplete selection"),
                    tr("%1 Open the %2 available tracks?").arg(warning).arg(found.rows.size())) !=
                QMessageBox::Yes)
                return;
        }
        edit(std::move(result));
        hide();
    });
    watcher->setFuture(QtConcurrent::run([paths = std::move(paths), remote = std::move(remote),
                                          token] { return readSelection(paths, remote, token); }));
}

void TaggerLauncher::edit(TaggerFiles files) {
    auto opening = taggerForEngine(presets_, files.key, files.name, files.work);
    auto profiles = opening.services.output_profile_store;
    auto& rows = files.discovered.rows;
    const auto count = rows.size();
    auto reader = taggerFileSources(std::move(rows));
    auto* editor = createTaggerWindow(count, std::move(reader), std::move(opening));
    if (!files.key.isLocal())
        editor->setWindowTitle(editor->windowTitle() + tr(" · %1").arg(files.name));
    editor->enableStandaloneActions(this);
    connect(editor, &MetadataPropertiesDialog::openFilesRequested, this, [this] { openFiles({}); });
    auto* recovery = interruptedFilesDialog(files.interruptions, editor);
    files.interruptions.clear();
    auto configure = [editor, files = std::move(files), profiles = std::move(profiles)](
                         SettingsPage page, bool destinations = false) {
        showSettings(editor, files, profiles, page, destinations);
    };
    connect(editor, &MetadataPropertiesDialog::openSettingsRequested, editor, configure);
    connect(editor, &MetadataPropertiesDialog::openDestinationsRequested, editor,
            [configure] { configure(SettingsPage::naming, true); });
    connect(editor, &MetadataPropertiesDialog::statusMessage, editor,
            [editor](const QString& message) {
                QMessageBox::warning(editor, tr("Edit tags"), message);
            });
    editor->show();
    editor->raise();
    editor->activateWindow();
    if (recovery)
        recovery->show();
}
} // namespace trackknife::bench
