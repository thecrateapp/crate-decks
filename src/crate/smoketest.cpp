#include "crate/smoketest.h"

#include <QDialog>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QTimer>
#include <cstdio>

#include "config.h"
#include "crate/appidentity.h"

namespace crate::smoke {

QString argumentsError(bool settingsPathSet) {
    if (settingsPathSet) {
        return {};
    }
    return QStringLiteral(
            "--smoke-test needs --settingsPath with a throwaway folder: it "
            "never writes to the default settings folder");
}

QString stemsArgumentsError(bool smokeTest, const QString& modelPath, const QString& audioPath) {
    if (modelPath.isEmpty() && audioPath.isEmpty()) {
        return {};
    }
    if (!smokeTest) {
        return QStringLiteral("--smoke-test-stems only runs with --smoke-test");
    }
    if (modelPath.isEmpty() || audioPath.isEmpty()) {
        return QStringLiteral(
                "--smoke-test-stems needs the model and --smoke-test-stems-audio "
                "the audio file to separate");
    }
    for (const QString& path : {modelPath, audioPath}) {
        if (!QFileInfo(path).isFile()) {
            return QStringLiteral("--smoke-test-stems: no file %1")
                    .arg(QDir::toNativeSeparators(path));
        }
    }
#ifdef __CRATE_INFERENCE__
    return {};
#else
    return QStringLiteral(
            "--smoke-test-stems: this build has no local separation (no ONNX "
            "Runtime)");
#endif
}

QStringList expectedSettingsFiles() {
    return {
            QStringLiteral(MIXXX_SETTINGS_FILE),
            QString::fromUtf8(kDatabaseFileName),
            QString::fromUtf8(kLogFileName),
    };
}

QStringList missingSettingsFiles(const QString& settingsPath) {
    const QDir settingsDir(settingsPath);
    QStringList missing;
    const QStringList expected = expectedSettingsFiles();
    for (const QString& name : expected) {
        const QFileInfo file(settingsDir.filePath(name));
        if (!file.isFile() || file.size() == 0) {
            missing.append(name);
        }
    }
    return missing;
}

bool DialogDismisser::eventFilter(QObject* pWatched, QEvent* pEvent) {
    if (pEvent->type() == QEvent::Show) {
        if (auto* pDialog = qobject_cast<QDialog*>(pWatched)) {
            const QString title = pDialog->windowTitle();
            m_dismissedTitles.append(title);
            std::fprintf(stdout,
                    "Smoke test: dismissed the dialog \"%s\"\n",
                    qUtf8Printable(title));
            std::fflush(stdout);
            // Queued: the dialog's event loop must be running to end it
            QTimer::singleShot(0, pDialog, &QDialog::reject);
        }
    }
    return QObject::eventFilter(pWatched, pEvent);
}

int result(const QString& settingsPath, int exitCode) {
    if (exitCode == kStemsFailedExitCode) {
        std::fprintf(stdout, "Smoke test FAILED: the separation failed\n");
        std::fflush(stdout);
        return exitCode;
    }
    if (exitCode != 0) {
        std::fprintf(stdout, "Smoke test FAILED: the start ended with code %d\n", exitCode);
        std::fflush(stdout);
        return exitCode;
    }
    const QStringList missing = missingSettingsFiles(settingsPath);
    if (!missing.isEmpty()) {
        std::fprintf(stdout,
                "Smoke test FAILED: missing or empty in %s: %s\n",
                qUtf8Printable(QDir::toNativeSeparators(settingsPath)),
                qUtf8Printable(missing.join(QStringLiteral(", "))));
        std::fflush(stdout);
        return kFailedExitCode;
    }
    std::fprintf(stdout,
            "Smoke test passed: %s\n",
            qUtf8Printable(QDir::toNativeSeparators(settingsPath)));
    std::fflush(stdout);
    return 0;
}

} // namespace crate::smoke

#include "moc_smoketest.cpp"
