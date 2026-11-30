#include "crate/smoketest.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QByteArray>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QMessageBox>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "config.h"
#include "crate/appidentity.h"
#include "util/cmdlineargs.h"

namespace {

// The files that a start of Decks leaves in a new settings folder.
const QString kSettingsFile = QStringLiteral(MIXXX_SETTINGS_FILE);
const QString kDatabaseFile = QString::fromUtf8(crate::kDatabaseFileName);
const QString kLogFile = QString::fromUtf8(crate::kLogFileName);

void writeFile(const QDir& dir, const QString& name, const QByteArray& content) {
    QFile file(dir.filePath(name));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write(content);
}

class CrateSmokeTest : public testing::Test {
  protected:
    void SetUp() override {
        ASSERT_TRUE(m_settingsDir.isValid());
    }

    QDir settingsDir() const {
        return QDir(m_settingsDir.path());
    }

    QString settingsPath() const {
        return m_settingsDir.path() + QDir::separator();
    }

    void writeAllSettingsFiles() {
        writeFile(settingsDir(), kSettingsFile, QByteArrayLiteral("[Config]\nVersion 2.7.0\n"));
        writeFile(settingsDir(), kDatabaseFile, QByteArrayLiteral("SQLite format 3"));
        writeFile(settingsDir(), kLogFile, QByteArrayLiteral("info [Main] Decks started\n"));
    }

  private:
    QTemporaryDir m_settingsDir;
};

TEST_F(CrateSmokeTest, NeedsAnExplicitSettingsFolder) {
    // Without --settingsPath the smoke test would write to the user's real
    // settings folder.
    EXPECT_FALSE(crate::smoke::argumentsError(false).isEmpty());
    EXPECT_TRUE(crate::smoke::argumentsError(true).isEmpty());
}

TEST_F(CrateSmokeTest, ExpectsDecksOwnSettingsFiles) {
    const QStringList expected = crate::smoke::expectedSettingsFiles();
    EXPECT_TRUE(expected.contains(kSettingsFile));
    EXPECT_TRUE(expected.contains(kDatabaseFile));
    EXPECT_TRUE(expected.contains(kLogFile));
    // Named after the executable, never after the inherited files
    for (const QString& name : expected) {
        EXPECT_TRUE(name.startsWith(QStringLiteral("crate-decks."))) << name.toStdString();
    }
}

TEST_F(CrateSmokeTest, ReportsEveryMissingFileOfAnEmptyFolder) {
    EXPECT_EQ(crate::smoke::expectedSettingsFiles(),
            crate::smoke::missingSettingsFiles(settingsPath()));
}

TEST_F(CrateSmokeTest, PassesWhenTheStartLeftItsSettings) {
    writeAllSettingsFiles();

    EXPECT_TRUE(crate::smoke::missingSettingsFiles(settingsPath()).isEmpty());
    EXPECT_EQ(0, crate::smoke::result(settingsPath(), 0));
}

TEST_F(CrateSmokeTest, FailsWhenASettingsFileIsMissing) {
    writeAllSettingsFiles();
    ASSERT_TRUE(settingsDir().remove(kDatabaseFile));

    EXPECT_EQ(QStringList{kDatabaseFile}, crate::smoke::missingSettingsFiles(settingsPath()));
    EXPECT_EQ(crate::smoke::kFailedExitCode, crate::smoke::result(settingsPath(), 0));
}

TEST_F(CrateSmokeTest, AnEmptySettingsFileCountsAsMissing) {
    // The settings file is written when Decks shuts down: an empty one means
    // that the shutdown did not save it.
    writeAllSettingsFiles();
    writeFile(settingsDir(), kSettingsFile, QByteArray());

    EXPECT_EQ(QStringList{kSettingsFile}, crate::smoke::missingSettingsFiles(settingsPath()));
    EXPECT_EQ(crate::smoke::kFailedExitCode, crate::smoke::result(settingsPath(), 0));
}

TEST_F(CrateSmokeTest, KeepsTheExitCodeOfAFailedStart) {
    writeAllSettingsFiles();

    EXPECT_EQ(1, crate::smoke::result(settingsPath(), 1));
}

// --smoke-test-stems: the packaging CI separates a short file with the
// model and the ONNX Runtime of the installed package.
TEST_F(CrateSmokeTest, StemsNeedTheSmokeTestAModelAndAnAudioFile) {
    writeFile(settingsDir(), QStringLiteral("model.onnx"), QByteArrayLiteral("graph"));
    writeFile(settingsDir(), QStringLiteral("mix.wav"), QByteArrayLiteral("RIFF"));
    const QString model = settingsDir().filePath(QStringLiteral("model.onnx"));
    const QString audio = settingsDir().filePath(QStringLiteral("mix.wav"));

    // Not asked for
    EXPECT_TRUE(crate::smoke::stemsArgumentsError(true, QString(), QString()).isEmpty());
    EXPECT_TRUE(crate::smoke::stemsArgumentsError(false, QString(), QString()).isEmpty());
    // Only with --smoke-test, and with both files
    EXPECT_FALSE(crate::smoke::stemsArgumentsError(false, model, audio).isEmpty());
    EXPECT_FALSE(crate::smoke::stemsArgumentsError(true, model, QString()).isEmpty());
    EXPECT_FALSE(crate::smoke::stemsArgumentsError(true, QString(), audio).isEmpty());
    EXPECT_TRUE(crate::smoke::stemsArgumentsError(
            true, settingsDir().filePath(QStringLiteral("missing.onnx")), audio)
                    .contains(QStringLiteral("missing.onnx")));
#ifdef __CRATE_INFERENCE__
    EXPECT_TRUE(crate::smoke::stemsArgumentsError(true, model, audio).isEmpty());
#else
    // A package without ONNX Runtime fails the smoke test
    EXPECT_TRUE(crate::smoke::stemsArgumentsError(true, model, audio)
                    .contains(QStringLiteral("ONNX Runtime")));
#endif
}

TEST_F(CrateSmokeTest, FailedSeparationFailsTheSmokeTest) {
    writeAllSettingsFiles();

    EXPECT_EQ(crate::smoke::kStemsFailedExitCode,
            crate::smoke::result(settingsPath(), crate::smoke::kStemsFailedExitCode));
}

TEST_F(CrateSmokeTest, DismissesModalDialogs) {
    // A runner has no OpenGL and no sound card: the start's warnings must
    // not wait for a click that never comes.
    crate::smoke::DialogDismisser dismisser;
    qApp->installEventFilter(&dismisser);

    QDialog dialog;
    dialog.setWindowTitle(QStringLiteral("Sound Device Busy"));
    EXPECT_EQ(QDialog::Rejected, dialog.exec());
    // Returns instead of waiting for the user
    QMessageBox::warning(nullptr,
            QStringLiteral("OpenGL Direct Rendering"),
            QStringLiteral("Direct rendering is not enabled"));

    qApp->removeEventFilter(&dismisser);
    EXPECT_EQ(QStringList({QStringLiteral("Sound Device Busy"),
                      QStringLiteral("OpenGL Direct Rendering")}),
            dismisser.dismissedTitles());
}

TEST_F(CrateSmokeTest, CommandLineOptionIsParsed) {
#ifdef MIXXX_DEBUG_ASSERTIONS_ENABLED
    // TEST_GAP: CmdlineArgs::parse() asserts that there is no
    // QCoreApplication yet, and mixxx-test always has one. The CI runs the
    // packaged application with --smoke-test.
    GTEST_SKIP() << "CmdlineArgs::parse() requires that no QCoreApplication exists";
#else
    QByteArray program = QByteArrayLiteral("crate-decks");
    QByteArray option = QByteArrayLiteral("--smoke-test");
    QByteArray settingsOption = QByteArrayLiteral("--settingsPath");
    QByteArray path = settingsPath().toLocal8Bit();

    {
        char* argv[] = {program.data(), settingsOption.data(), path.data()};
        CmdlineArgs args;
        ASSERT_TRUE(args.parse(3, argv));
        EXPECT_FALSE(args.getSmokeTest());
    }
    {
        char* argv[] = {program.data(), option.data(), settingsOption.data(), path.data()};
        CmdlineArgs args;
        ASSERT_TRUE(args.parse(4, argv));
        EXPECT_TRUE(args.getSmokeTest());
        EXPECT_TRUE(args.getSettingsPathSet());
        EXPECT_TRUE(args.getSmokeTestStemsModel().isEmpty());
    }
    {
        QByteArray stemsOption = QByteArrayLiteral("--smoke-test-stems");
        QByteArray model = QByteArrayLiteral("htdemucs-onnx-1.onnx");
        QByteArray audioOption = QByteArrayLiteral("--smoke-test-stems-audio");
        QByteArray audio = QByteArrayLiteral("mix.wav");
        char* argv[] = {program.data(),
                option.data(),
                stemsOption.data(),
                model.data(),
                audioOption.data(),
                audio.data(),
                settingsOption.data(),
                path.data()};
        CmdlineArgs args;
        ASSERT_TRUE(args.parse(8, argv));
        EXPECT_EQ(QStringLiteral("htdemucs-onnx-1.onnx"), args.getSmokeTestStemsModel());
        EXPECT_EQ(QStringLiteral("mix.wav"), args.getSmokeTestStemsAudio());
    }
#endif
}

} // namespace
