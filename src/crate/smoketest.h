#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <chrono>

namespace crate::smoke {

// `--smoke-test` (F9.PR1): Decks starts as usual on a new settings folder,
// skips the first-run dialog, shuts down as soon as its event loop runs, and
// checks that the start left its settings in that folder. The packaging CI
// runs the AppImage and the installed .deb this way, with
// QT_QPA_PLATFORM=offscreen and a throwaway --settingsPath.

/// How long Decks runs once its window is initialized. With QOpenGL the
/// waveforms' windows draw their first frame after that: closing in the same
/// turn of the event loop crashes inside QOpenGLWindow on the offscreen
/// platform (inherited, and out of reach of a user).
inline constexpr std::chrono::milliseconds kRunTime{2000};

/// Exit code when the start succeeded but left the settings folder
/// incomplete. 1 and 2 are the inherited start and command line errors.
inline constexpr int kFailedExitCode = 3;

/// Exit code when the start succeeded but the separation of
/// --smoke-test-stems failed (crate/stems/stemsmoketest.h).
inline constexpr int kStemsFailedExitCode = 4;

/// Why the smoke test cannot run with these arguments, or an empty string.
/// It needs an explicit --settingsPath, so that it never writes to the
/// user's real settings folder.
QString argumentsError(bool settingsPathSet);

/// Why the separation of --smoke-test-stems cannot run with these
/// arguments, or an empty string; also empty when it is not asked for. It
/// needs --smoke-test, a model and an audio file that exist, and a build
/// with local separation (ONNX Runtime): the packaging CI must fail on a
/// package without it.
QString stemsArgumentsError(bool smokeTest, const QString& modelPath, const QString& audioPath);

/// The files that a start leaves in a new settings folder: the settings
/// file (written at shutdown), the library database and the log.
QStringList expectedSettingsFiles();

/// The expected files that are missing or empty in `settingsPath`.
QStringList missingSettingsFiles(const QString& settingsPath);

/// Application event filter that rejects every dialog as soon as it is
/// shown, and remembers its title. A runner has neither OpenGL nor a sound
/// card, and the start warns about both in modal dialogs that nobody would
/// close.
class DialogDismisser final : public QObject {
    Q_OBJECT
  public:
    using QObject::QObject;

    const QStringList& dismissedTitles() const {
        return m_dismissedTitles;
    }

  protected:
    bool eventFilter(QObject* pWatched, QEvent* pEvent) override;

  private:
    QStringList m_dismissedTitles;
};

/// The exit code of a smoke run whose application returned `exitCode`:
/// that code if the start or the separation failed, kFailedExitCode if a
/// settings file is missing, and 0 otherwise. Prints the outcome to standard
/// output.
int result(const QString& settingsPath, int exitCode);

} // namespace crate::smoke
