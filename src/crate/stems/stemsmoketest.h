#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <memory>

#include "crate/inference/inferenceruntime.h"
#include "crate/stems/stemseparator.h"

namespace crate::smoke {

/// Why the stems of a smoke separation fail it, or an empty string: every
/// frame must be there, every value finite, and the stems not silent.
QString checkStems(const StemBuffer& stems);

/// `--smoke-test-stems <model> --smoke-test-stems-audio <file>`: with
/// --smoke-test (crate/smoketest.h), Decks also separates a short audio file
/// once its window is up, with the htdemucs model and the ONNX Runtime that
/// its package bundles, on the CPU. The packaging CI runs it on each
/// installed package (AppImage, .deb, DMGs, MSI), so that local separation
/// is proven to work right after installing.
///
/// It prints, to standard output, the ONNX Runtime it loaded, every
/// execution provider with its status, and the outcome. The model does not
/// ship with Decks: the CI passes the release asset models-htdemucs-onnx-1.
///
/// Lives on the main thread; the separation runs on StemSeparator's thread.
class StemsSmokeTest : public QObject {
    Q_OBJECT
  public:
    /// Without `modelFactory`, the htdemucs graph at `modelPath` on the CPU
    /// with ONNX Runtime; tests replace it.
    StemsSmokeTest(QString modelPath,
            QString audioPath,
            StemSeparator::ModelFactory modelFactory = nullptr,
            QObject* parent = nullptr);
    ~StemsSmokeTest() override;

    /// Starts the separation; finished() follows once.
    void start();

    bool passed() const {
        return m_passed;
    }

  signals:
    void finished(bool passed);

  private:
    void onSeparated(StemSeparator::JobId id, const crate::StemSeparationResult& result);
    void finish(bool passed, const QString& message);

    const QString m_modelPath;
    const QString m_audioPath;
    StemSeparator::ModelFactory m_modelFactory;
    std::unique_ptr<InferenceRuntime> m_pRuntime;
    std::unique_ptr<StemSeparator> m_pSeparator;
    std::shared_ptr<StemBuffer> m_pStems;
    QElapsedTimer m_timer;
    bool m_passed = false;
};

} // namespace crate::smoke
