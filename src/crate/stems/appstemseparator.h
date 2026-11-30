#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <functional>
#include <memory>

#include "crate/inference/inferenceruntime.h"
#include "crate/stems/stemjobs.h"
#include "crate/stems/stemseparator.h"

namespace crate {

class ModelStore;

/// Local separation in the application (STEM-D7): StemSeparator with the
/// htdemucs model of the ModelStore, on the GPU when the preference allows
/// it and one can run it, else on the CPU.
///
/// The model is not in the installer. The first time a track needs it, the
/// user is asked, with its size (Options::confirmDownload), and it is
/// downloaded only on a yes. A no lasts for the run: tracks without server
/// stems then stay without stems. Never downloads silently.
///
/// ONNX Runtime is in the installer, loaded at run time. Where it does not
/// load, nothing is offered: the model could never run.
///
/// GPU provider libraries are never in the installer (ST4.PR4, Diego
/// 2026-11-30). Before the first separation, with the GPU preference on and
/// no GPU provider available, the one a download would enable comes through
/// the ModelStore:
/// - CUDA's provider library (Linux, when the system has CUDA 13 and cuDNN
///   9), without a question;
/// - DirectML.dll (Windows) after a question, the same one as the model's
///   when that is missing too. A no lasts for the run: the CPU separates.
/// A failed download leaves the CPU, with the reason in the log.
class AppStemSeparator : public QObject, public LocalStemSeparator {
    Q_OBJECT
  public:
    /// What Options::confirmDownload asks to download.
    struct DownloadQuestion {
        /// The separation model, or 0 when it is installed.
        qint64 modelBytes = 0;
        /// The GPU provider library asked for ("DirectML"), or empty.
        QString gpuProvider;
        qint64 gpuBytes = 0;
    };

    struct Options {
        /// Not owned.
        ModelStore* pModels = nullptr;
        /// Asks whether to download what `question` lists, in one dialog.
        std::function<void(const DownloadQuestion& question,
                std::function<void(bool accepted)> answer)>
                confirmDownload;
        /// Whether to separate on the GPU when there is one (preference).
        std::function<bool()> useGpu;
        /// Whether ONNX Runtime loads here. Defaults to
        /// OnnxRuntimeLibrary::load(); tests replace it.
        std::function<bool()> runtimeLoads;
        /// The status of a provider. Defaults to the runtime's, with the
        /// ModelStore's models directory for downloaded libraries; tests
        /// replace it.
        std::function<InferenceProviderStatus(InferenceProvider provider)> providerStatus;
        /// Creates the model from its file, on the separator's thread.
        /// Defaults to createHtdemucsModel() on the runtime; tests replace it.
        std::function<std::unique_ptr<StemModel>(
                const QString& modelPath, InferenceProvider provider, QString* pError)>
                modelFactory;
    };

    explicit AppStemSeparator(Options options, QObject* parent = nullptr);
    ~AppStemSeparator() override;

    bool isAvailable() const override;
    void separate(const TrackPointer& pTrack,
            std::shared_ptr<StemSink> pSink,
            std::function<void(bool done, const QString& error)> finished) override;
    void cancel() override;

  private:
    struct Request {
        TrackPointer pTrack;
        std::shared_ptr<StemSink> pSink;
        std::function<void(bool, const QString&)> finished;
    };

    QString modelPath() const;
    bool runtimeLoads() const;
    InferenceRuntime* runtime();
    InferenceProviderStatus providerStatus(InferenceProvider provider);
    /// The GPU provider library to download before the first separation,
    /// or empty.
    QString gpuDownload();
    qint64 downloadSize(const QString& name) const;
    void startDownloads(const QStringList& names);
    void onModelDownloaded(const QString& name, const QString& path, const QString& error);
    /// Runs the waiting request.
    void runWaiting();
    void failWaiting(const QString& error);
    void run(Request request);
    InferenceProvider provider();

    const Options m_options;
    std::unique_ptr<InferenceRuntime> m_pRuntime;
    std::unique_ptr<StemSeparator> m_pSeparator;
    /// Waiting for an answer or downloads.
    std::optional<Request> m_waiting;
    bool m_asking = false;
    /// The model was declined in this run.
    bool m_declined = false;
    /// The GPU downloads were decided in this run: done, declined or
    /// failed.
    bool m_gpuDecided = false;
    /// The downloads in progress, by ModelStore name.
    QStringList m_downloading;
    /// Why the model download failed.
    QString m_modelError;
    /// The separation in progress.
    StemSeparator::JobId m_job = 0;
    std::function<void(bool, const QString&)> m_finished;
};

} // namespace crate
