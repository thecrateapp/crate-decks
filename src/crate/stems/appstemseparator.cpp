#include "crate/stems/appstemseparator.h"

#include <utility>

#include "crate/inference/modelstore.h"
#include "util/logger.h"

namespace crate {

namespace {

const mixxx::Logger kLogger("crate::AppStemSeparator");

} // namespace

AppStemSeparator::AppStemSeparator(Options options, QObject* parent)
        : QObject(parent),
          m_options(std::move(options)) {
    if (m_options.pModels) {
        connect(m_options.pModels,
                &ModelStore::downloadFinished,
                this,
                &AppStemSeparator::onModelDownloaded);
    }
}

AppStemSeparator::~AppStemSeparator() {
    m_finished = nullptr;
    m_pSeparator.reset();
}

QString AppStemSeparator::modelPath() const {
    return m_options.pModels ? m_options.pModels->installedPath(kHtdemucsModel) : QString();
}

bool AppStemSeparator::runtimeLoads() const {
    if (m_options.runtimeLoads) {
        return m_options.runtimeLoads();
    }
    // Logs why once, when it does not load
    return OnnxRuntimeLibrary::load();
}

bool AppStemSeparator::isAvailable() const {
    if (!m_options.pModels || !runtimeLoads()) {
        return false;
    }
    if (!modelPath().isEmpty()) {
        return true;
    }
    // Downloadable, unless the user said no in this run
    for (const ModelManifestEntry& entry : m_options.pModels->manifest()) {
        if (entry.name == kHtdemucsModel) {
            return !m_declined;
        }
    }
    return false;
}

void AppStemSeparator::separate(const TrackPointer& pTrack,
        std::shared_ptr<StemSink> pSink,
        std::function<void(bool done, const QString& error)> finished) {
    Request request{pTrack, std::move(pSink), std::move(finished)};
    if (!runtimeLoads()) {
        request.finished(false, QStringLiteral("ONNX Runtime does not load on this computer"));
        return;
    }
    if (m_pSeparator) {
        // The model and the provider were settled by the first separation
        run(std::move(request));
        return;
    }
    const bool needModel = modelPath().isEmpty();
    if (needModel && (m_declined || !m_options.pModels)) {
        request.finished(false, QStringLiteral("No separation model"));
        return;
    }
    const QString gpu = gpuDownload();
    if (!needModel && gpu.isEmpty()) {
        run(std::move(request));
        return;
    }
    m_waiting = std::move(request);
    if (m_asking || !m_downloading.isEmpty()) {
        return;
    }
    QStringList downloads;
    if (needModel) {
        downloads.append(kHtdemucsModel);
    }
    if (!gpu.isEmpty()) {
        downloads.append(gpu);
    }
    // CUDA's provider library comes without a question when the system has
    // CUDA (Diego, 2026-11-30); the model and DirectML.dll only after one
    const bool askForGpu = gpu == kDirectMlModel;
    if (!needModel && !askForGpu) {
        startDownloads(downloads);
        return;
    }
    DownloadQuestion question;
    question.modelBytes = needModel ? downloadSize(kHtdemucsModel) : 0;
    if (askForGpu) {
        question.gpuProvider = inferenceProviderName(InferenceProvider::DirectMl);
        question.gpuBytes = downloadSize(gpu);
    }
    m_asking = true;
    const auto answer = [this, needModel, downloads](bool accepted) {
        m_asking = false;
        if (accepted) {
            startDownloads(downloads);
            return;
        }
        if (needModel) {
            m_declined = true;
            failWaiting(QStringLiteral("The separation model was not downloaded"));
            return;
        }
        kLogger.info() << "The GPU provider library was declined: separating on the CPU";
        m_gpuDecided = true;
        runWaiting();
    };
    if (m_options.confirmDownload) {
        m_options.confirmDownload(question, answer);
    } else {
        // Nobody to ask: never download silently
        answer(false);
    }
}

qint64 AppStemSeparator::downloadSize(const QString& name) const {
    if (!m_options.pModels) {
        return 0;
    }
    for (const ModelManifestEntry& entry : m_options.pModels->manifest()) {
        if (entry.name == name) {
            // What comes over the network: the compressed member of an
            // archive
            return entry.archiveMember ? entry.archiveMember->compressedSize : entry.size;
        }
    }
    return 0;
}

void AppStemSeparator::startDownloads(const QStringList& names) {
    m_downloading = names;
    for (const QString& name : names) {
        kLogger.info() << "Downloading" << name;
        m_options.pModels->download(name);
    }
}

void AppStemSeparator::onModelDownloaded(
        const QString& name, const QString& path, const QString& error) {
    if (!m_downloading.removeOne(name)) {
        return;
    }
    if (name == kHtdemucsModel) {
        if (path.isEmpty()) {
            kLogger.warning() << "Cannot download the separation model:" << error;
            m_modelError = error;
        }
    } else {
        m_gpuDecided = true;
        if (path.isEmpty()) {
            kLogger.warning() << "Cannot download" << name << ", separating on the CPU:" << error;
        } else if (m_pRuntime) {
            // Detect the provider again, with its library there
            m_pRuntime->forgetProviders();
        }
    }
    if (!m_downloading.isEmpty()) {
        return;
    }
    if (!m_modelError.isEmpty()) {
        const QString modelError = std::exchange(m_modelError, QString());
        failWaiting(modelError);
        return;
    }
    runWaiting();
}

void AppStemSeparator::runWaiting() {
    if (!m_waiting) {
        return;
    }
    Request request = std::move(*m_waiting);
    m_waiting.reset();
    run(std::move(request));
}

void AppStemSeparator::failWaiting(const QString& error) {
    if (!m_waiting) {
        return;
    }
    const auto finished = std::move(m_waiting->finished);
    m_waiting.reset();
    finished(false, error);
}

InferenceRuntime* AppStemSeparator::runtime() {
    if (!m_pRuntime) {
        InferenceRuntime::Options options;
        if (m_options.pModels) {
            // Where the ModelStore puts the GPU provider libraries
            options.providerLibraryDirectory = m_options.pModels->modelsDirectory();
        }
        m_pRuntime = std::make_unique<InferenceRuntime>(options);
    }
    return m_pRuntime.get();
}

InferenceProviderStatus AppStemSeparator::providerStatus(InferenceProvider provider) {
    if (m_options.providerStatus) {
        return m_options.providerStatus(provider);
    }
    return runtime()->providerStatus(provider);
}

QString AppStemSeparator::gpuDownload() {
    if (m_gpuDecided || !m_options.pModels || (m_options.useGpu && !m_options.useGpu())) {
        return QString();
    }
    const QList<InferenceProvider> gpus = {
            InferenceProvider::Cuda,
            InferenceProvider::DirectMl,
            InferenceProvider::CoreMl,
            InferenceProvider::WebGpu,
    };
    QString download;
    for (const InferenceProvider gpu : gpus) {
        const InferenceProviderStatus status = providerStatus(gpu);
        if (status.available) {
            // A GPU runs without anything more
            return QString();
        }
        if (download.isEmpty() && !status.download.isEmpty() && downloadSize(status.download) > 0) {
            download = status.download;
        }
    }
    if (download.isEmpty()) {
        m_gpuDecided = true;
    }
    return download;
}

InferenceProvider AppStemSeparator::provider() {
    if (m_options.useGpu && !m_options.useGpu()) {
        return InferenceProvider::Cpu;
    }
    const QList<InferenceProvider> gpus = {
            InferenceProvider::Cuda,
            InferenceProvider::DirectMl,
            InferenceProvider::CoreMl,
            InferenceProvider::WebGpu,
    };
    for (const InferenceProvider gpu : gpus) {
        if (providerStatus(gpu).available) {
            return gpu;
        }
    }
    return InferenceProvider::Cpu;
}

void AppStemSeparator::run(Request request) {
    if (!m_pSeparator) {
        const QString path = modelPath();
        const InferenceProvider preferred = provider();
        auto factory = m_options.modelFactory;
        InferenceRuntime* pRuntime = factory ? nullptr : runtime();
        m_pSeparator = std::make_unique<StemSeparator>(
                [factory, pRuntime, path, preferred](QString* pError) {
                    if (factory) {
                        return factory(path, preferred, pError);
                    }
                    return createHtdemucsModel(*pRuntime, path, preferred, pError);
                });
        connect(m_pSeparator.get(),
                &StemSeparator::finished,
                this,
                [this](StemSeparator::JobId id, const StemSeparationResult& result) {
                    if (id != m_job || !m_finished) {
                        return;
                    }
                    const auto finished = std::move(m_finished);
                    m_finished = nullptr;
                    m_job = 0;
                    finished(result.status == StemSeparationResult::Status::Done, result.error);
                });
    }
    m_finished = std::move(request.finished);
    m_job = m_pSeparator->separate(request.pTrack, std::move(request.pSink));
}

void AppStemSeparator::cancel() {
    m_waiting.reset();
    if (m_pSeparator && m_job != 0) {
        m_pSeparator->cancel(m_job);
    }
    m_job = 0;
    m_finished = nullptr;
}

} // namespace crate

#include "moc_appstemseparator.cpp"
