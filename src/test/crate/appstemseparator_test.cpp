// Local separation in the application (plan ST5.PR2, STEM-D7): the model
// downloads on first use only after the user says yes, seeing its size, and
// then separates with it.

#include "crate/stems/appstemseparator.h"

#include <gtest/gtest.h>

#include <QCryptographicHash>
#include <QDir>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <numbers>
#include <optional>

#include "crate/db/crateserverschema.h"
#include "crate/inference/modelstore.h"
#include "crate/stems/stemdsp.h"
#include "test/crate/fakecratenetwork.h"
#include "test/crate/wavwriter.h"
#include "test/mixxxdbtest.h"
#include "test/soundsourceproviderregistration.h"
#include "track/track.h"

namespace {

using crate::AppStemSeparator;
using crate::ModelManifestEntry;
using crate::ModelStore;

const QByteArray kModelBytes = QByteArrayLiteral("a stand-in for the htdemucs graph");
const QByteArray kGpuLibraryBytes = QByteArrayLiteral("a stand-in for a GPU provider library");

ModelManifestEntry entryFor(const QString& name, const QByteArray& bytes) {
    ModelManifestEntry entry;
    entry.name = name;
    entry.version = QStringLiteral("1");
    entry.url = QUrl(QStringLiteral("https://models.crate.test/%1-1.bin").arg(name));
    entry.sha256 = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
    entry.size = bytes.size();
    return entry;
}
constexpr int kWaitMs = 20000;

/// Each source is a quarter of the mix.
class QuarterModel : public crate::StemModel {
  public:
    bool run(std::span<const float> mix,
            std::span<const float> spec,
            std::vector<float>* pSpecOut,
            std::vector<float>* pWaveOut,
            QString* pError) override {
        Q_UNUSED(pError);
        pSpecOut->assign(crate::stemdsp::kSources * spec.size(), 0.0f);
        pWaveOut->resize(crate::stemdsp::kSources * mix.size());
        for (int source = 0; source < crate::stemdsp::kSources; ++source) {
            for (std::size_t i = 0; i < mix.size(); ++i) {
                (*pWaveOut)[static_cast<std::size_t>(source) * mix.size() + i] = mix[i] / 4.0f;
            }
        }
        return true;
    }
    void abort() override {
    }
    void clearAbort() override {
    }
    QString description() const override {
        return QStringLiteral("quarter");
    }
};

/// Counts the frames of the stems it gets.
class CountingSink : public crate::StemSink {
  public:
    bool write(SINT firstFrame,
            SINT frameCount,
            std::span<const float> stems,
            QString* pError) override {
        Q_UNUSED(firstFrame);
        Q_UNUSED(stems);
        Q_UNUSED(pError);
        frames += frameCount;
        return true;
    }
    std::atomic<SINT> frames = 0;
};

class AppStemSeparatorTest : public MixxxDbTest, SoundSourceProviderRegistration {
  protected:
    AppStemSeparatorTest()
            : MixxxDbTest(true) {
    }

    void SetUp() override {
        ASSERT_TRUE(m_root.isValid());
        ASSERT_TRUE(crate::db::createCrateServerSchema(dbConnection()));
        ModelManifestEntry entry;
        entry.name = crate::kHtdemucsModel;
        entry.version = QStringLiteral("1");
        entry.url = QUrl(QStringLiteral("https://models.crate.test/htdemucs-onnx-1.onnx"));
        entry.sha256 = QCryptographicHash::hash(kModelBytes, QCryptographicHash::Sha256).toHex();
        entry.size = kModelBytes.size();
        ModelStore::Dependencies dependencies;
        dependencies.pDbConnectionPool = dbConnectionPooler();
        dependencies.pNetworkAccessManager = &m_network;
        dependencies.dataDirectory = m_root.path();
        m_pModels = std::make_unique<ModelStore>(
                QList<ModelManifestEntry>{entry,
                        entryFor(crate::kCudaProviderModel, kGpuLibraryBytes),
                        entryFor(crate::kDirectMlModel, kGpuLibraryBytes)},
                dependencies);
        m_track = QDir(m_root.path()).filePath(QStringLiteral("track.wav"));
        crate::test::writeWav(m_track, 44100, 44100, [](SINT frame, int channel) {
            Q_UNUSED(channel);
            return static_cast<int>(std::lround(
                    9000.0 * std::sin(2.0 * std::numbers::pi * 330.0 * frame / 44100.0)));
        });
    }

    std::unique_ptr<AppStemSeparator> makeSeparator(bool runtimeLoads = true) {
        AppStemSeparator::Options options;
        options.pModels = m_pModels.get();
        options.runtimeLoads = [runtimeLoads] {
            return runtimeLoads;
        };
        options.confirmDownload = [this](const AppStemSeparator::DownloadQuestion& question,
                                          std::function<void(bool)> answer) {
            m_askedBytes.append(question.modelBytes);
            m_questions.append(question);
            m_pendingAnswer = std::move(answer);
        };
        options.useGpu = [this] {
            return m_gpu.has_value();
        };
        // A machine whose only GPU provider is m_gpu, available once its
        // library is installed
        options.providerStatus = [this](crate::InferenceProvider provider) {
            crate::InferenceProviderStatus status;
            status.provider = provider;
            if (provider == crate::InferenceProvider::Cpu) {
                status.available = true;
            } else if (m_gpu && provider == *m_gpu) {
                const QString download = provider == crate::InferenceProvider::Cuda
                        ? QString(crate::kCudaProviderModel)
                        : QString(crate::kDirectMlModel);
                status.available = !m_pModels->installedPath(download).isEmpty();
                if (!status.available) {
                    status.reason = QStringLiteral("not downloaded");
                    status.download = download;
                }
            } else {
                status.reason = QStringLiteral("no such GPU");
            }
            return status;
        };
        options.modelFactory = [this](const QString& path,
                                       crate::InferenceProvider provider,
                                       QString* pError) -> std::unique_ptr<crate::StemModel> {
            Q_UNUSED(pError);
            m_modelPath = path;
            m_provider = provider;
            return std::make_unique<QuarterModel>();
        };
        return std::make_unique<AppStemSeparator>(options);
    }

    QTemporaryDir m_root;
    crate::test::FakeNetworkAccessManager m_network;
    std::unique_ptr<ModelStore> m_pModels;
    QString m_track;
    QList<qint64> m_askedBytes;
    QList<AppStemSeparator::DownloadQuestion> m_questions;
    /// The GPU provider of the machine, and the preference to use it
    std::optional<crate::InferenceProvider> m_gpu;
    std::function<void(bool)> m_pendingAnswer;
    QString m_modelPath;
    std::optional<crate::InferenceProvider> m_provider;

    /// Answers the request for `name` with its bytes.
    void respondTo(const QString& name, const QByteArray& bytes) {
        for (const auto& sent : std::as_const(m_network.sent)) {
            if (sent.request.url().path().contains(name) && sent.pReply &&
                    !sent.pReply->isFinished()) {
                sent.pReply->respond(200, bytes);
                return;
            }
        }
        ADD_FAILURE() << "No request for " << name.toStdString();
    }

    /// Installs the separation model, as an earlier run did.
    void installModel() {
        QSignalSpy finished(m_pModels.get(), &ModelStore::downloadFinished);
        m_pModels->download(crate::kHtdemucsModel);
        respondTo(crate::kHtdemucsModel, kModelBytes);
        ASSERT_TRUE(finished.wait(kWaitMs));
        ASSERT_FALSE(m_pModels->installedPath(crate::kHtdemucsModel).isEmpty());
    }

    /// Separates the track and waits for the result.
    std::optional<std::pair<bool, QString>> separate(AppStemSeparator* pSeparator,
            const std::function<void()>& whileWaiting = nullptr) {
        std::optional<std::pair<bool, QString>> result;
        pSeparator->separate(Track::newTemporary(m_track),
                std::make_shared<CountingSink>(),
                [&result](bool done, const QString& error) {
                    result = std::make_pair(done, error);
                });
        if (whileWaiting) {
            whileWaiting();
        }
        EXPECT_TRUE(QTest::qWaitFor([&] { return result.has_value(); }, kWaitMs));
        return result;
    }
};

} // namespace

// STEM-D7: models download on first use; Diego (2026-11-12): only after a
// question that shows the size, never silently. A no lasts for the run.
TEST_F(AppStemSeparatorTest, AsksBeforeDownloadingTheModel) {
    const auto pSeparator = makeSeparator();
    EXPECT_TRUE(pSeparator->isAvailable());
    std::optional<std::pair<bool, QString>> result;
    pSeparator->separate(Track::newTemporary(m_track),
            std::make_shared<CountingSink>(),
            [&result](bool done, const QString& error) {
                result = std::make_pair(done, error);
            });
    ASSERT_EQ(1, m_askedBytes.size());
    EXPECT_EQ(kModelBytes.size(), m_askedBytes.first());
    // Nothing downloads before the answer
    QTest::qWait(50);
    EXPECT_TRUE(m_network.sent.isEmpty());
    EXPECT_FALSE(result.has_value());

    m_pendingAnswer(false);
    ASSERT_TRUE(result.has_value());
    EXPECT_FALSE(result->first);
    EXPECT_TRUE(m_network.sent.isEmpty());
    // Not asked again in this run
    EXPECT_FALSE(pSeparator->isAvailable());
    result.reset();
    pSeparator->separate(Track::newTemporary(m_track),
            std::make_shared<CountingSink>(),
            [&result](bool done, const QString& error) {
                result = std::make_pair(done, error);
            });
    ASSERT_TRUE(result.has_value());
    EXPECT_FALSE(result->first);
    EXPECT_EQ(1, m_askedBytes.size());
}

// A yes downloads and checks the model, then separates with it, on the CPU
// when the preference does not allow the GPU.
TEST_F(AppStemSeparatorTest, DownloadsTheModelOnAYesAndSeparatesWithIt) {
    const auto pSeparator = makeSeparator();
    auto pSink = std::make_shared<CountingSink>();
    std::optional<std::pair<bool, QString>> result;
    pSeparator->separate(Track::newTemporary(m_track),
            pSink,
            [&result](bool done, const QString& error) {
                result = std::make_pair(done, error);
            });
    ASSERT_TRUE(m_pendingAnswer);
    m_pendingAnswer(true);
    ASSERT_EQ(1, m_network.sent.size());
    EXPECT_EQ(QUrl(QStringLiteral("https://models.crate.test/htdemucs-onnx-1.onnx")),
            m_network.last().request.url());
    m_network.last().pReply->respond(200, kModelBytes);

    ASSERT_TRUE(QTest::qWaitFor([&] { return result.has_value(); }, kWaitMs));
    EXPECT_TRUE(result->first) << result->second.toStdString();
    EXPECT_EQ(m_pModels->installedPath(crate::kHtdemucsModel), m_modelPath);
    EXPECT_EQ(crate::InferenceProvider::Cpu, m_provider);
    EXPECT_EQ(44100, pSink->frames.load());

    // Installed: the next one separates without asking
    auto pNext = std::make_shared<CountingSink>();
    result.reset();
    pSeparator->separate(Track::newTemporary(m_track),
            pNext,
            [&result](bool done, const QString& error) {
                result = std::make_pair(done, error);
            });
    ASSERT_TRUE(QTest::qWaitFor([&] { return result.has_value(); }, kWaitMs));
    EXPECT_TRUE(result->first);
    EXPECT_EQ(1, m_askedBytes.size());
    EXPECT_EQ(1, m_network.sent.size());
}

// Where ONNX Runtime does not load (a Mac older than the bundled library's
// minimum), the 174 MB model would never run: it is not offered.
TEST_F(AppStemSeparatorTest, OffersNothingWhenOnnxRuntimeDoesNotLoad) {
    const auto pSeparator = makeSeparator(false);

    EXPECT_FALSE(pSeparator->isAvailable());
    std::optional<std::pair<bool, QString>> result;
    pSeparator->separate(Track::newTemporary(m_track),
            std::make_shared<CountingSink>(),
            [&result](bool done, const QString& error) {
                result = std::make_pair(done, error);
            });

    ASSERT_TRUE(result.has_value());
    EXPECT_FALSE(result->first);
    EXPECT_TRUE(m_askedBytes.isEmpty());
    EXPECT_TRUE(m_network.sent.isEmpty());
}

// ST4.PR4 (Diego, 2026-11-30): on Windows, DirectML.dll is asked for in the
// same question as the model, with its size.
TEST_F(AppStemSeparatorTest, AsksForDirectMlTogetherWithTheModel) {
    m_gpu = crate::InferenceProvider::DirectMl;
    const auto pSeparator = makeSeparator();

    const auto result = separate(pSeparator.get(), [this] {
        ASSERT_EQ(1, m_questions.size());
        EXPECT_EQ(kModelBytes.size(), m_questions.first().modelBytes);
        EXPECT_EQ(kGpuLibraryBytes.size(), m_questions.first().gpuBytes);
        EXPECT_EQ(QStringLiteral("DirectML"), m_questions.first().gpuProvider);
        EXPECT_TRUE(m_network.sent.isEmpty());
        m_pendingAnswer(true);
        respondTo(crate::kHtdemucsModel, kModelBytes);
        respondTo(crate::kDirectMlModel, kGpuLibraryBytes);
    });

    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->first) << result->second.toStdString();
    EXPECT_EQ(crate::InferenceProvider::DirectMl, m_provider);
    EXPECT_EQ(1, m_questions.size());
}

TEST_F(AppStemSeparatorTest, SeparatesOnTheCpuWhenDirectMlIsDeclined) {
    installModel();
    m_gpu = crate::InferenceProvider::DirectMl;
    const auto pSeparator = makeSeparator();
    const qsizetype requestsBefore = m_network.sent.size();

    const auto result = separate(pSeparator.get(), [this] {
        ASSERT_EQ(1, m_questions.size());
        // Only DirectML is asked for: the model is there
        EXPECT_EQ(0, m_questions.first().modelBytes);
        EXPECT_EQ(kGpuLibraryBytes.size(), m_questions.first().gpuBytes);
        m_pendingAnswer(false);
    });

    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->first) << result->second.toStdString();
    EXPECT_EQ(crate::InferenceProvider::Cpu, m_provider);
    EXPECT_EQ(requestsBefore, m_network.sent.size());
}

// On Linux, Decks never installs CUDA; when the system has it, the provider
// library downloads once, without a question, then the GPU separates.
TEST_F(AppStemSeparatorTest, DownloadsTheCudaLibraryWithoutAsking) {
    installModel();
    m_gpu = crate::InferenceProvider::Cuda;
    const auto pSeparator = makeSeparator();

    const auto result = separate(pSeparator.get(), [this] {
        EXPECT_TRUE(m_questions.isEmpty());
        respondTo(crate::kCudaProviderModel, kGpuLibraryBytes);
    });

    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->first) << result->second.toStdString();
    EXPECT_EQ(crate::InferenceProvider::Cuda, m_provider);
    EXPECT_TRUE(m_questions.isEmpty());
}

TEST_F(AppStemSeparatorTest, AsksOnlyForTheModelWhenCudaComesWithIt) {
    m_gpu = crate::InferenceProvider::Cuda;
    const auto pSeparator = makeSeparator();

    const auto result = separate(pSeparator.get(), [this] {
        ASSERT_EQ(1, m_questions.size());
        EXPECT_EQ(kModelBytes.size(), m_questions.first().modelBytes);
        EXPECT_EQ(0, m_questions.first().gpuBytes);
        m_pendingAnswer(true);
        respondTo(crate::kHtdemucsModel, kModelBytes);
        respondTo(crate::kCudaProviderModel, kGpuLibraryBytes);
    });

    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->first) << result->second.toStdString();
    EXPECT_EQ(crate::InferenceProvider::Cuda, m_provider);
}

TEST_F(AppStemSeparatorTest, FallsBackToTheCpuWhenTheGpuDownloadFails) {
    installModel();
    m_gpu = crate::InferenceProvider::Cuda;
    const auto pSeparator = makeSeparator();

    const auto result = separate(pSeparator.get(), [this] {
        ASSERT_FALSE(m_network.sent.isEmpty());
        m_network.last().pReply->respond(404);
    });

    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->first) << result->second.toStdString();
    EXPECT_EQ(crate::InferenceProvider::Cpu, m_provider);
}

TEST_F(AppStemSeparatorTest, DownloadsNoGpuLibraryWhenThePreferenceIsOff) {
    installModel();
    const qsizetype requestsBefore = m_network.sent.size();
    const auto pSeparator = makeSeparator();

    const auto result = separate(pSeparator.get());

    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->first) << result->second.toStdString();
    EXPECT_EQ(crate::InferenceProvider::Cpu, m_provider);
    EXPECT_TRUE(m_questions.isEmpty());
    EXPECT_EQ(requestsBefore, m_network.sent.size());
}
