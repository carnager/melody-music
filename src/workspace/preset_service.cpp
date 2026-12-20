// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/preset_service.hpp"
#include "trackknife/persistence/list_repository.hpp"
#include "trackknife/persistence/saved_encoder_preset.hpp"
#include "trackknife/persistence/saved_profiles.hpp"
#include "trackknife/persistence/saved_transformation.hpp"
#include "trackknife/persistence/workspace_backup.hpp"

#include <QMetaObject>
#include <QPointer>
#include <QSettings>
#include <QString>
#include <QThread>

#include <optional>
#include <type_traits>
#include <utility>

#if defined(MELODY_THREAD_SANITIZER)
extern "C" void __tsan_acquire(void* address);
extern "C" void __tsan_release(void* address);
#endif

namespace trackknife::bench {
namespace {

using Repository = persistence::ListRepository;

void threadSanitizerAcquire(void* const address) noexcept {
#if defined(MELODY_THREAD_SANITIZER)
    __tsan_acquire(address);
#else
    static_cast<void>(address);
#endif
}

void threadSanitizerRelease(void* const address) noexcept {
#if defined(MELODY_THREAD_SANITIZER)
    __tsan_release(address);
#else
    static_cast<void>(address);
#endif
}

[[nodiscard]] QString errorText(const core::Error& error) {
    return QString::fromStdString(error.message);
}

[[nodiscard]] QString settingsErrorText(const QSettings::Status status) {
    switch (status) {
    case QSettings::NoError:
        return {};
    case QSettings::AccessError:
        return QStringLiteral("Settings storage could not be accessed");
    case QSettings::FormatError:
        return QStringLiteral("Settings storage has an invalid format");
    }
    return QStringLiteral("Settings storage failed");
}

// The system Qt libraries are not ThreadSanitizer-instrumented, so their
// queued-event synchronization is invisible to TSan. Model the real
// enqueue/dequeue happens-before edge around each callable without suppressing
// accesses in project code.
template <typename Callable> class QueuedInvocation final {
  public:
    explicit QueuedInvocation(Callable callable) : callable_(std::move(callable)) { release(); }
    QueuedInvocation(const QueuedInvocation& other) : callable_(other.callable_) { release(); }
    QueuedInvocation(QueuedInvocation&& other) noexcept(
        std::is_nothrow_move_constructible_v<Callable>)
        : callable_(std::move(other.callable_)) {
        release();
    }

    QueuedInvocation& operator=(const QueuedInvocation&) = delete;
    QueuedInvocation& operator=(QueuedInvocation&&) = delete;

    void operator()() {
        acquire();
        std::invoke(callable_);
    }

  private:
    void release() noexcept { threadSanitizerRelease(&synchronization_); }
    void acquire() noexcept { threadSanitizerAcquire(&synchronization_); }

    char synchronization_{0};
    Callable callable_;
};

template <typename Callable> void invokeQueued(QObject* receiver, Callable&& callable) {
    static_cast<void>(QMetaObject::invokeMethod(
        receiver, QueuedInvocation<std::decay_t<Callable>>{std::forward<Callable>(callable)},
        Qt::QueuedConnection));
}

template <typename Callable> void invokeBlocking(QObject* receiver, Callable&& callable) {
    char completion{0};
    threadSanitizerRelease(&completion);
    static_cast<void>(QMetaObject::invokeMethod(
        receiver,
        QueuedInvocation{[callable = std::forward<Callable>(callable), &completion]() mutable {
            std::invoke(callable);
            threadSanitizerRelease(&completion);
        }},
        Qt::BlockingQueuedConnection));
    threadSanitizerAcquire(&completion);
}

} // namespace

struct PresetService::State {
    std::filesystem::path path;
    std::optional<Repository> repository;

    core::Result<Repository*> open() {
        if (!repository) {
            std::error_code ignored;
            std::filesystem::create_directories(path.parent_path(), ignored);
            auto result = Repository::open(path);
            if (!result) {
                return std::unexpected(std::move(result.error()));
            }
            repository.emplace(std::move(*result));
        }
        return &*repository;
    }
};

PresetService::PresetService(std::filesystem::path path, QObject* parent, CompletionCallback opened)
    : QObject(parent), thread_(new QThread(this)), worker_(new QObject),
      state_(std::make_unique<State>(std::move(path), std::nullopt)) {
    worker_->moveToThread(thread_);
    connect(thread_, &QThread::finished, worker_, &QObject::deleteLater);
    thread_->setObjectName(QStringLiteral("trackknife-persistence"));
    thread_->start();
    invokeQueued(worker_, [self = QPointer{this}, state = state_.get(),
                           opened = std::move(opened)] {
        const auto result = state->open();
        if (self && opened) {
            invokeQueued(self, [opened, error = result ? QString{} : errorText(result.error())] {
                opened(error);
            });
        }
    });
}

PresetService::~PresetService() {
    // Drain queued writes and close the connection on its owning thread.
    invokeBlocking(worker_, [state = state_.get()] { state->repository.reset(); });
    thread_->quit();
    thread_->wait();
}

template <class Work, class Callback> void PresetService::submit(Work work, Callback callback) {
    invokeQueued(worker_, [self = QPointer{this}, state = state_.get(), work = std::move(work),
                           callback = std::move(callback)]() mutable {
        auto opened = state->open();
        using Result = std::invoke_result_t<Work, Repository&>;
        Result result =
            opened ? std::invoke(work, **opened) : Result{std::unexpected(opened.error())};
        if (!self || !callback) {
            return;
        }
        invokeQueued(self, [callback = std::move(callback), result = std::move(result)]() mutable {
            const auto error = result ? QString{} : errorText(result.error());
            if constexpr (std::is_void_v<typename Result::value_type>) {
                callback(error);
            } else {
                callback(std::move(result).value_or(typename Result::value_type{}), error);
            }
        });
    });
}

void PresetService::backupDatabase(std::filesystem::path destination, CompletionCallback callback) {
    submit(
        [path = state_->path, destination = std::move(destination)](Repository&) {
            return persistence::create_workspace_database_backup(path, destination)
                .transform([](auto&&) {});
        },
        std::move(callback));
}

void PresetService::savedSearches(std::optional<persistence::SavedSearch> edit, bool remove,
                                  SearchesCallback callback) {
    submit(
        [edit = std::move(edit),
         remove](Repository& repository) -> core::Result<std::vector<persistence::SavedSearch>> {
            if (edit) {
                auto result =
                    remove ? repository.remove_search(*edit) : repository.save_search(*edit);
                if (!result) {
                    return std::unexpected(std::move(result.error()));
                }
            }
            return repository.load_saved_searches();
        },
        std::move(callback));
}

void PresetService::loadMetadataTransformationChains(TransformationChainsCallback callback) {
    submit(&Repository::load_metadata_transformation_chains, std::move(callback));
}

void PresetService::saveMetadataTransformationChain(
    persistence::SavedMetadataTransformationChain preset, CompletionCallback callback) {
    submit(
        [preset = std::move(preset)](Repository& repository) {
            return repository.upsert_metadata_transformation_chain(preset);
        },
        std::move(callback));
}

void PresetService::removeMetadataTransformationChain(core::StableId id,
                                                      CompletionCallback callback) {
    submit(
        [id](Repository& repository) {
            return repository.remove_metadata_transformation_chain(id);
        },
        std::move(callback));
}

void PresetService::loadOutputProfiles(OutputProfilesCallback callback) {
    submit(&Repository::load_output_layout_profiles, std::move(callback));
}

void PresetService::saveOutputLayoutProfile(persistence::SavedOutputLayoutProfile preset,
                                            CompletionCallback callback) {
    submit([preset = std::move(preset)](
               Repository& repository) { return repository.upsert_output_layout_profile(preset); },
           std::move(callback));
}

void PresetService::removeOutputLayoutProfile(core::StableId id, CompletionCallback callback) {
    submit([id](Repository& repository) { return repository.remove_output_layout_profile(id); },
           std::move(callback));
}

void PresetService::loadEncoderPresets(EncoderPresetsCallback callback) {
    submit(&Repository::load_encoder_presets, std::move(callback));
}

void PresetService::saveEncoderPreset(persistence::SavedEncoderPreset preset,
                                      CompletionCallback callback) {
    submit([preset = std::move(preset)](
               Repository& repository) { return repository.upsert_encoder_preset(preset); },
           std::move(callback));
}

void PresetService::removeEncoderPreset(core::StableId id, CompletionCallback callback) {
    submit([id](Repository& repository) { return repository.remove_encoder_preset(id); },
           std::move(callback));
}

void PresetService::loadUiState(QString key, UiStateCallback callback) {
    const QPointer self{this};
    invokeQueued(worker_, [self, key = std::move(key), callback = std::move(callback)]() mutable {
        QSettings settings;
        auto value = settings.value(key).toByteArray();
        auto error = settingsErrorText(settings.status());
        if (!self || !callback) {
            return;
        }
        invokeQueued(self, [callback = std::move(callback), value = std::move(value),
                            error = std::move(error)]() mutable {
            callback(std::move(value), std::move(error));
        });
    });
}

void PresetService::saveUiState(QString key, QByteArray value, CompletionCallback callback) {
    const QPointer self{this};
    invokeQueued(worker_, [self, key = std::move(key), value = std::move(value),
                           callback = std::move(callback)]() mutable {
        QSettings settings;
        settings.setValue(key, value);
        settings.sync();
        auto error = settingsErrorText(settings.status());
        if (!self || !callback) {
            return;
        }
        invokeQueued(self, [callback = std::move(callback), error = std::move(error)]() mutable {
            callback(std::move(error));
        });
    });
}

} // namespace trackknife::bench
