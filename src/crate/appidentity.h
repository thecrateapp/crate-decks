#pragma once

#include <QByteArray>
#include <QStandardPaths>
#include <QString>
#include <QUrl>

class QGuiApplication;

namespace crate {

// Identity of Decks as an application (design D3), gathered in one
// place so that it can be reviewed and changed without touching the inherited
// code that uses it. It differs from upstream's so that Decks never shares
// settings, the desktop entry or keychain entries with an installed Mixxx.
//
// The Linux settings directory (~/.cratedecks/) is fixed at compile time by
// MIXXX_SETTINGS_PATH in CMakeLists.txt; kSettingsFolderName names it for
// the texts that show it.

/// Visible name of the application: window title, dialogs, JACK client.
inline constexpr char kApplicationName[] = "Decks";
/// Product version of Decks: the version of the next release, which may be
/// a prerelease ("1.0.0-beta", the first release: Diego, 2026-11-30). Builds
/// show it with the commit until there is a decks-v tag (buildVersion()). It is
/// not VersionStore::version(), the version of the inherited code, which
/// Upgrade stores in the settings file as the version of the settings.
inline constexpr char kApplicationVersion[] = "1.0.0-beta";
inline constexpr char kOrganizationName[] = "Crate";
/// Folder of the application in the per-user folders that Qt names after
/// the organization and the application (QStandardPaths' application
/// locations): the audio cache "~/.cache/Crate/Crate Decks" on Linux and the
/// settings folder "<data>/Crate/Crate Decks" on Windows and macOS. It keeps
/// the name these folders were created with, whatever the visible name of
/// the application is, so that renaming the application moves no user data.
inline constexpr char kDataFolderName[] = "Crate Decks";
inline constexpr char kOrganizationDomain[] = "cratemusic.app";
/// Wayland app_id, which must match the basename of the .desktop file. On
/// X11 and XWayland it is also both parts of every window's WM_CLASS
/// (applyWindowClass()), which StartupWMClass in the desktop entry names.
inline constexpr char kDesktopFileName[] = "app.cratemusic.decks";
/// macOS bundle identifier (MACOS_BUNDLE_IDENTIFIER in CMakeLists.txt,
/// CFBundleIdentifier), which names the App Sandbox container of the
/// settings folder (macosSettingsPath()).
inline constexpr char kBundleIdentifier[] = "app.cratemusic.decks";
/// The Linux settings folder in the home folder (MIXXX_SETTINGS_PATH).
inline constexpr char kSettingsFolderName[] = ".cratedecks";
/// Files of the settings folder (plan BR2), named after the executable like
/// the settings file (MIXXX_SETTINGS_FILE in config.h.in). The log rotates
/// to "<name>.1" up to "<name>.10".
inline constexpr char kLogFileName[] = "crate-decks.log";
inline constexpr char kDatabaseFileName[] = "crate-decks.sqlite";
/// Decks reads and writes only its own settings folder (plan BR2):
/// upstream's migrations from its old settings folders would read, move and
/// delete the files of a Mixxx installed on the same computer.
inline constexpr bool kReadsMixxxSettings = false;
/// Folder of the installed data under share/ on Linux (MIXXX_INSTALL_DATADIR
/// in CMakeLists.txt), apart from an installed Mixxx's (plan BR2).
inline constexpr char kInstallDataDirName[] = "crate-decks";
/// Prefix of the keychain service names of the broadcast profiles.
inline constexpr char kBroadcastKeychainPrefix[] = "Crate - ";

/// Website of Crate, linked from the About dialog.
inline constexpr char kHomepageUrl[] = "https://cratemusic.app";
/// Repository with the source code of Decks (GPL, design D2).
inline constexpr char kSourceRepositoryUrl[] = "https://github.com/thecrateapp/crate-decks";

/// Link to the source code of the build described by `git describe`
/// (VersionStore::gitDescribe()): the tag, the commit or, if unknown, the
/// repository.
QUrl sourceCodeUrl(const QString& gitDescribe);

/// Version of the build described by `git describe`
/// (VersionStore::gitDescribe()), shown by About and --version.
/// GitInfo.cmake only describes the build with decks-vX.Y.Z tags, so it is:
/// - from a tag, the version of the tag: "1.0.0-beta", or
///   "1.0.0-beta-5-g<hash>" for five commits after it;
/// - without one, the product version and the commit:
///   "1.0.0-beta-dev+g<hash>";
/// - if unknown, "1.0.0-beta-unknown".
/// "-modified" marks a modified work tree. packaging/CPackConfig.cmake
/// computes the same version for the package file names.
QString buildVersion(const QString& gitDescribe);

/// The visible credits of what Decks ships from others, for About, as
/// rich text with links in `linkStyle`: the Solar icons, whose CC BY 4.0
/// licence asks for attribution and to say what changed (design 14.3, plan
/// V2.PR5), the admin's fonts under the SIL Open Font License and, in builds
/// with local separation, ONNX Runtime under the MIT License.
QString attributionText(const QString& linkStyle);

/// `path`, a location of QStandardPaths for `organization` and
/// `application`, with the application's folder named kDataFolderName:
/// "<cache>/Crate/Decks" becomes "<cache>/Crate/Crate Decks", and so does
/// Windows' "<data>/Crate/Decks/cache". Unchanged when Qt added no
/// application folder to it.
QString inDataFolder(const QString& path, const QString& organization, const QString& application);

/// The writable location of QStandardPaths `type` for the application, in
/// kDataFolderName (inDataFolder()).
QString dataLocation(QStandardPaths::StandardLocation type);

/// The settings folder on macOS for the user `userName`, used when there is
/// no --settingsPath (Sandbox::migrateOldSettings()): the application folder
/// of the App Sandbox container of kBundleIdentifier,
/// "/Users/<user>/Library/Containers/app.cratemusic.decks/Data/Library/
/// Application Support/Crate/Crate Decks". It is the folder that
/// QStandardPaths::AppLocalDataLocation gives a sandboxed build, fixed so
/// that unsandboxed (unsigned) builds use the same one. It is never another
/// application's container, and nothing is migrated into it
/// (kReadsMixxxSettings). Empty for an empty user name or one that is not a
/// single path component.
QString macosSettingsPath(const QString& userName);

/// The X11 WM_CLASS property of every window: kDesktopFileName as the
/// instance and as the class, each ending in a null byte (ICCCM 4.1.2.5).
/// Qt would write the executable and the application's visible name
/// ("crate-decks", "Decks"), which match no desktop entry, so docks and
/// window managers that group windows by WM_CLASS would guess.
QByteArray windowClassProperty();

/// On X11 (and XWayland), gives every window of `pApplication` the
/// WM_CLASS of windowClassProperty() as Qt creates it, before it is
/// mapped. Returns whether it did: false on any other platform, where
/// the desktop file name already identifies the windows.
/// Must be called after the QGuiApplication is constructed and before
/// any window is created.
bool applyWindowClass(QGuiApplication* pApplication);

/// Sets the organization, the desktop file name and the application version
/// on the Qt application.
/// Must be called before the QApplication is constructed.
void applyApplicationIdentity();

} // namespace crate
