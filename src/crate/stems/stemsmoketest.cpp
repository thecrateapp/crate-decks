#include "crate/stems/stemsmoketest.h"

#include <QDir>
#include <QStringList>
#include <cmath>
#include <cstdio>

#include "crate/stems/stemdsp.h"
#include "track/track.h"
#include "util/fpclassify.h"

namespace crate::smoke {

namespace {

const QList<InferenceProvider> kProviders = {
        InferenceProvider::Cpu,
        InferenceProvider::Cuda,
        InferenceProvider::DirectMl,
        InferenceProvider::CoreMl,
        InferenceProvider::WebGpu,
};

/// Stems quieter than this, about -80 dBFS RMS, count as silent.
constexpr double kSilentRms = 1e-4;

void print(const QString& line) {
    std::fprintf(stdout, "Stems smoke test: %s\n", qUtf8Printable(line));
    std::fflush(stdout);
}

} // namespace

QString checkStems(const StemBuffer& stems) {
    const SINT frames = stems.source().frames;
    if (frames <= 0) {
        return QStringLiteral("no audio");
    }
    if (stems.frames() != frames) {
        return QStringLiteral("%1 of %2 frames").arg(stems.frames()).arg(frames);
    }
    double energy = 0.0;
    for (int source = 0; source < stemdsp::kSources; ++source) {
        for (int channel = 0; channel < stemdsp::kChannels; ++channel) {
            for (const float value : stems.channel(source, channel)) {
                // std::isfinite() does not work with -ffast-math
                if (!util_isfinite(double(value))) {
                    return QStringLiteral("a value that is not a number in stem %1")
                            .arg(source);
                }
                energy += double(value) * double(value);
            }
        }
    }
    const double rms = std::sqrt(
            energy / (double(stemdsp::kSources * stemdsp::kChannels) * frames));
    if (rms < kSilentRms) {
        return QStringLiteral("silent stems (RMS %1)").arg(rms);
    }
    return {};
}

StemsSmokeTest::StemsSmokeTest(QString modelPath,
        QString audioPath,
        StemSeparator::ModelFactory modelFactory,
        QObject* parent)
        : QObject(parent),
          m_modelPath(std::move(modelPath)),
          m_audioPath(std::move(audioPath)),
          m_modelFactory(std::move(modelFactory)) {
}

StemsSmokeTest::~StemsSmokeTest() {
    // Waits for the separator's thread before the runtime goes
    m_pSeparator.reset();
}

void StemsSmokeTest::start() {
    m_timer.start();
    print(QStringLiteral("separating %1 with %2")
                    .arg(QDir::toNativeSeparators(m_audioPath),
                            QDir::toNativeSeparators(m_modelPath)));
    StemSeparator::ModelFactory factory = m_modelFactory;
    if (!factory) {
        QString error;
        if (!OnnxRuntimeLibrary::load(&error)) {
            finish(false, QStringLiteral("ONNX Runtime does not load: %1").arg(error));
            return;
        }
        print(QStringLiteral("ONNX Runtime %1 from %2")
                        .arg(InferenceRuntime::onnxRuntimeVersion(),
                                QDir::toNativeSeparators(OnnxRuntimeLibrary::path())));
        m_pRuntime = std::make_unique<InferenceRuntime>();
        QStringList available;
        for (const InferenceProvider provider : kProviders) {
            const InferenceProviderStatus status = m_pRuntime->providerStatus(provider);
            const QString name = inferenceProviderName(provider);
            if (status.available) {
                available.append(name);
                print(QStringLiteral("%1 available").arg(name));
            } else {
                print(QStringLiteral("%1 unavailable: %2").arg(name, status.reason));
            }
        }
        // One line for the CI to check
        print(QStringLiteral("providers: %1").arg(available.join(QStringLiteral(", "))));
        // The CPU, which every machine has: a GPU provider of a runner is
        // not one of a user
        const InferenceRuntime* const pRuntime = m_pRuntime.get();
        const QString modelPath = m_modelPath;
        factory = [pRuntime, modelPath](QString* pError) {
            return createHtdemucsModel(*pRuntime, modelPath, InferenceProvider::Cpu, pError);
        };
    }
    m_pSeparator = std::make_unique<StemSeparator>(std::move(factory));
    connect(m_pSeparator.get(), &StemSeparator::finished, this, &StemsSmokeTest::onSeparated);
    m_pStems = std::make_shared<StemBuffer>();
    m_pSeparator->separate(Track::newTemporary(m_audioPath), m_pStems);
}

void StemsSmokeTest::onSeparated(
        StemSeparator::JobId id, const crate::StemSeparationResult& result) {
    Q_UNUSED(id);
    if (result.status != StemSeparationResult::Status::Done) {
        finish(false,
                result.error.isEmpty()
                        ? QStringLiteral("the separation did not finish")
                        : result.error);
        return;
    }
    const QString problem = checkStems(*m_pStems);
    if (!problem.isEmpty()) {
        finish(false, problem);
        return;
    }
    finish(true,
            QStringLiteral("%1 s of audio in %2 s with %3 (model %4 ms, decode %5 "
                           "ms, DSP %6 ms, graph %7 ms)")
                    .arg(double(m_pStems->frames()) / stemdsp::kSampleRate, 0, 'f', 1)
                    .arg(double(m_timer.elapsed()) / 1000.0, 0, 'f', 1)
                    .arg(result.model)
                    .arg(result.modelMs)
                    .arg(result.decodeMs)
                    .arg(result.dspMs)
                    .arg(result.graphMs));
}

void StemsSmokeTest::finish(bool passed, const QString& message) {
    m_passed = passed;
    print(QStringLiteral("%1: %2").arg(passed ? QStringLiteral("passed") : QStringLiteral("FAILED"),
            message));
    emit finished(passed);
}

} // namespace crate::smoke

#include "moc_stemsmoketest.cpp"
