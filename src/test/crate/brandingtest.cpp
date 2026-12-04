#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QDomDocument>
#include <QDomElement>
#include <QFile>
#include <QGuiApplication>
#include <QHash>
#include <QImage>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QString>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QUrl>

#include "crate/appidentity.h"
#include "defs_urls.h"
#include "dialog/dlgabout.h"
#ifdef __BROADCAST__
#include "preferences/broadcastprofile.h"
#endif
#include "preferences/configobject.h"
#include "preferences/dialog/dlgprefrecord.h"
#include "preferences/upgrade.h"
#include "recording/defs_recording.h"
#include "test/mixxxtest.h"
#include "util/cmdlineargs.h"
#include "util/versionstore.h"

namespace {

const QString kMixxxSettingsDir = QStringLiteral(".mixxx");

QDir resourceDir() {
    return QDir(ConfigObject<ConfigValue>::computeResourcePath());
}

/// Keys of the [Desktop Entry] group of a freedesktop .desktop file.
QHash<QString, QString> readDesktopEntry(const QString& path) {
    QHash<QString, QString> entry;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return entry;
    }
    bool inDesktopEntry = false;
    while (!file.atEnd()) {
        const QString line = QString::fromUtf8(file.readLine()).trimmed();
        if (line.startsWith(QChar('['))) {
            inDesktopEntry = line == QStringLiteral("[Desktop Entry]");
            continue;
        }
        const int separator = line.indexOf(QChar('='));
        if (inDesktopEntry && separator > 0) {
            entry.insert(line.left(separator).trimmed(), line.mid(separator + 1).trimmed());
        }
    }
    return entry;
}

QString appIconPath(int size) {
    return resourceDir().filePath(QStringLiteral("images/icons/%1x%1/apps/%2.png")
                    .arg(QString::number(size), QString::fromUtf8(crate::kDesktopFileName)));
}

class CrateBrandingTest : public testing::Test {
  protected:
    void SetUp() override {
        m_organizationName = QCoreApplication::organizationName();
        m_organizationDomain = QCoreApplication::organizationDomain();
        m_desktopFileName = QGuiApplication::desktopFileName();
        m_applicationVersion = QCoreApplication::applicationVersion();
        m_applicationName = QCoreApplication::applicationName();
    }

    void TearDown() override {
        // Other tests must keep seeing the identity of mixxx-test.
        QCoreApplication::setOrganizationName(m_organizationName);
        QCoreApplication::setOrganizationDomain(m_organizationDomain);
        QGuiApplication::setDesktopFileName(m_desktopFileName);
        QCoreApplication::setApplicationVersion(m_applicationVersion);
        QCoreApplication::setApplicationName(m_applicationName);
    }

  private:
    QString m_organizationName;
    QString m_organizationDomain;
    QString m_desktopFileName;
    QString m_applicationVersion;
    QString m_applicationName;
};

// Diego, 2026-11-15: the product is called Decks, no longer Crate Decks.
TEST_F(CrateBrandingTest, ApplicationNameIsDecks) {
    EXPECT_QSTRING_EQ(QStringLiteral("Decks"), VersionStore::applicationName());
}

TEST_F(CrateBrandingTest, ApplyApplicationIdentitySetsCrateIdentity) {
    crate::applyApplicationIdentity();

    EXPECT_QSTRING_EQ(QStringLiteral("Crate"), QCoreApplication::organizationName());
    EXPECT_QSTRING_EQ(QStringLiteral("cratemusic.app"), QCoreApplication::organizationDomain());
#ifdef __LINUX__
    EXPECT_QSTRING_EQ(QStringLiteral("app.cratemusic.decks"), QGuiApplication::desktopFileName());
#endif
    // QCommandLineParser prints this version for --version.
    EXPECT_QSTRING_EQ(crate::buildVersion(VersionStore::gitDescribe()),
            QCoreApplication::applicationVersion());
}

TEST_F(CrateBrandingTest, ProductVersionDoesNotReplaceTheConfigVersion) {
    // Upgrade::versionUpgrade() stores VersionStore::version() in mixxx.cfg
    // and compares it with Mixxx versions, so it must stay Mixxx's.
    // The first release is decks-v1.0.0-beta (Diego, 2026-11-30)
    EXPECT_QSTRING_EQ(QStringLiteral("1.0.0-beta"), QString::fromUtf8(crate::kApplicationVersion));
    EXPECT_NE(QString::fromUtf8(crate::kApplicationVersion), VersionStore::version());
}

TEST_F(CrateBrandingTest, BuildVersionComesFromDecksTags) {
    const QString product = QString::fromUtf8(crate::kApplicationVersion);
    const struct {
        QString gitDescribe;
        QString version;
    } cases[] = {
            // Built from a decks-vX.Y.Z tag, or from commits after one.
            {QStringLiteral("decks-v0.1.0"), QStringLiteral("0.1.0")},
            {QStringLiteral("decks-v0.2.0-beta"), QStringLiteral("0.2.0-beta")},
            {QStringLiteral("decks-v0.1.0-modified"), QStringLiteral("0.1.0-modified")},
            {QStringLiteral("decks-v0.1.0-5-ge9ea8313bd"),
                    QStringLiteral("0.1.0-5-ge9ea8313bd")},
            {QStringLiteral("decks-v0.1.0-5-ge9ea8313bd-modified"),
                    QStringLiteral("0.1.0-5-ge9ea8313bd-modified")},
            {QStringLiteral("decks-v1.0.0-beta-5-ge9ea8313bd"),
                    QStringLiteral("1.0.0-beta-5-ge9ea8313bd")},
            // No decks-v tag yet: the product version and the commit.
            {QStringLiteral("e9ea8313bd"), product + QStringLiteral("-dev+ge9ea8313bd")},
            {QStringLiteral("e9ea8313bd-modified"),
                    product + QStringLiteral("-dev+ge9ea8313bd-modified")},
            // Unknown, which a Mixxx version also is.
            {QString(), product + QStringLiteral("-unknown")},
            {QStringLiteral("2.7-alpha-463-gbc801a2dfe"), product + QStringLiteral("-unknown")},
    };
    for (const auto& testCase : cases) {
        SCOPED_TRACE(qPrintable(testCase.gitDescribe));
        EXPECT_QSTRING_EQ(testCase.version, crate::buildVersion(testCase.gitDescribe));
    }
}

// TEST_GAP: the package file names come from packaging/CPackConfig.cmake,
// which computes the version like crate::buildVersion() and is not visible to
// the tests. The AppImage job of .github/workflows/crate-decks-build.yml
// checks that the AppImage is named after the version that --version prints.
TEST_F(CrateBrandingTest, BuildIsVersionedOnlyByDecksTags) {
    const QString gitDescribe = VersionStore::gitDescribe();
    if (gitDescribe.isEmpty()) {
        GTEST_SKIP() << "Built without git information";
    }
    const QString version = crate::buildVersion(gitDescribe);

    // The Mixxx tags in the history (2.7-alpha) do not version the build.
    const QString mixxxVersion = QStringLiteral("%1.%2").arg(
            QString::number(VersionStore::versionNumber().majorVersion()),
            QString::number(VersionStore::versionNumber().minorVersion()));
    EXPECT_FALSE(gitDescribe.startsWith(mixxxVersion)) << qPrintable(gitDescribe);
    EXPECT_FALSE(version.startsWith(mixxxVersion)) << qPrintable(version);
    const QString tagPrefix = QStringLiteral("decks-v");
    if (gitDescribe.startsWith(tagPrefix)) {
        EXPECT_QSTRING_EQ(gitDescribe.mid(tagPrefix.size()), version);
    } else {
        // Without a decks-v tag, `git describe --always` gives the commit.
        static const QRegularExpression kCommitOnly(QStringLiteral("^[0-9a-f]+(-modified)?$"));
        EXPECT_TRUE(kCommitOnly.match(gitDescribe).hasMatch()) << qPrintable(gitDescribe);
        EXPECT_QSTRING_EQ(QString::fromUtf8(crate::kApplicationVersion) + QStringLiteral("-dev+g") +
                        gitDescribe,
                version);
    }
}

TEST_F(CrateBrandingTest, DefaultSettingsPathIsNotMixxxs) {
#if defined(__LINUX__) || defined(__BSD__)
    const CmdlineArgs args;

    EXPECT_FALSE(args.getSettingsPathSet());
    EXPECT_QSTRING_EQ(QDir::homePath() + QStringLiteral("/.cratedecks/"), args.getSettingsPath());
    EXPECT_FALSE(args.getSettingsPath().contains(kMixxxSettingsDir));
#else
    // TEST_GAP: on macOS and Windows the default comes from
    // QStandardPaths::AppLocalDataLocation in the folder that
    // crate::dataLocation() keeps (DataFoldersKeepTheirNameWhenThe
    // ApplicationIsRenamed); this build only runs the Linux branch. On
    // Windows, .github/workflows/crate-decks-release-windows.yml starts the
    // installed Decks without --settingsPath and checks that it writes to
    // %LOCALAPPDATA%\Crate\Crate Decks and leaves Mixxx's folder as it was.
    GTEST_SKIP() << "The default settings path is only fixed at compile time on Linux";
#endif
}

// Plan F9.PR2: on macOS the settings folder is fixed in the App Sandbox
// container of Decks' bundle id, sandboxed or not, so that signed and
// unsigned builds share it. Mixxx's Sandbox::migrateOldSettings() fixed it in
// Mixxx's container and moved Mixxx's old settings folder there: Decks would
// have taken over the settings and the library of an installed Mixxx.
// TEST_GAP: Sandbox::migrateOldSettings(), which reads the user name and
// calls this, only builds on macOS; the macOS job of
// .github/workflows/crate-decks-release-macos.yml starts the bundle with
// a Mixxx settings folder in place and checks that it stays untouched.
TEST_F(CrateBrandingTest, MacosSettingsPathIsDecksOwnContainer) {
    EXPECT_QSTRING_EQ(QStringLiteral("app.cratemusic.decks"),
            QString::fromUtf8(crate::kBundleIdentifier));
    EXPECT_QSTRING_EQ(
            QStringLiteral("/Users/dj/Library/Containers/app.cratemusic.decks/Data/"
                           "Library/Application Support/Crate/Crate Decks"),
            crate::macosSettingsPath(QStringLiteral("dj")));

    const QString path = crate::macosSettingsPath(QStringLiteral("dj"));
    EXPECT_FALSE(path.contains(QStringLiteral("mixxx"), Qt::CaseInsensitive))
            << qPrintable(path);

    // No user, or a name that would leave /Users: no folder at all
    EXPECT_TRUE(crate::macosSettingsPath(QString()).isEmpty());
    EXPECT_TRUE(crate::macosSettingsPath(QStringLiteral("../dj")).isEmpty());
    EXPECT_TRUE(crate::macosSettingsPath(QStringLiteral("dj/x")).isEmpty());
    EXPECT_TRUE(crate::macosSettingsPath(QStringLiteral("..")).isEmpty());
}

// Plan BR2: Decks never reads, moves or deletes the settings of a Mixxx
// installed on the same computer. Mixxx's upgrade moved its pre-1.7 files
// from the home folder into the settings folder (and on macOS and Windows
// switched to Mixxx's old settings folders) when the settings had no
// version, which is every first start of Decks.
TEST_F(CrateBrandingTest, UpgradeReadsNoMixxxInstall) {
    QTemporaryDir home;
    QTemporaryDir settings;
    ASSERT_TRUE(home.isValid());
    ASSERT_TRUE(settings.isValid());
#ifdef __WINDOWS__
    const QStringList mixxxFiles = {QStringLiteral("mixxx.cfg"), QStringLiteral("mixxxtrack.xml")};
#else
    const QStringList mixxxFiles = {
            QStringLiteral(".mixxx.cfg"), QStringLiteral(".mixxxtrack.xml")};
#endif
    for (const QString& name : mixxxFiles) {
        QFile file(QDir(home.path()).filePath(name));
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        file.write("[Config]\nVersion 1.6.0\n");
    }
    const QByteArray previousHome = qgetenv("HOME");
    qputenv("HOME", home.path().toLocal8Bit());
    ASSERT_EQ(home.path(), QDir::homePath());

    Upgrade upgrade;
    const UserSettingsPointer pConfig = upgrade.versionUpgrade(settings.path() + QChar('/'));
    qputenv("HOME", previousHome);

    for (const QString& name : mixxxFiles) {
        EXPECT_TRUE(QFile::exists(QDir(home.path()).filePath(name))) << qPrintable(name);
    }
    EXPECT_FALSE(QFile::exists(QDir(settings.path()).filePath(QStringLiteral("mixxxtrack.xml"))));
    EXPECT_NE(QStringLiteral("1.6.0"),
            pConfig->getValueString(ConfigKey(QStringLiteral("[Config]"),
                    QStringLiteral("Version"))));
    EXPECT_TRUE(upgrade.isFirstRun());
}

TEST_F(CrateBrandingTest, SettingsPathOptionOverridesDefault) {
#ifdef MIXXX_DEBUG_ASSERTIONS_ENABLED
    // TEST_GAP: CmdlineArgs::parse() asserts that there is no
    // QCoreApplication yet, and mixxx-test always has one. The smoke test
    // with --settingsPath covers the option in debug builds.
    GTEST_SKIP() << "CmdlineArgs::parse() requires that no QCoreApplication exists";
#else
    const QTemporaryDir settingsDir;
    ASSERT_TRUE(settingsDir.isValid());
    QByteArray program = QByteArrayLiteral("crate-decks");
    QByteArray path = QDir::toNativeSeparators(settingsDir.path()).toLocal8Bit();

    for (const char* option : {"--settings-path", "--settingsPath"}) {
        SCOPED_TRACE(option);
        QByteArray optionName(option);
        char* argv[] = {program.data(), optionName.data(), path.data()};
        CmdlineArgs args;

        ASSERT_TRUE(args.parse(3, argv));

        EXPECT_TRUE(args.getSettingsPathSet());
        EXPECT_QSTRING_EQ(QDir::toNativeSeparators(settingsDir.path() + QStringLiteral("/")),
                args.getSettingsPath());
    }
#endif
}

// Diego, 2026-11-15: the application is called Decks, but the folders that
// Qt names after it (the audio cache, the settings folder on Windows and
// macOS) keep the name they were created with, so no user data moves.
TEST_F(CrateBrandingTest, DataFoldersKeepTheirNameWhenTheApplicationIsRenamed) {
    const QString crate = QStringLiteral("Crate");
    const QString decks = QStringLiteral("Decks");
    const struct {
        QString path;
        QString expected;
    } cases[] = {
            // Linux, the cache
            {QStringLiteral("/home/dj/.cache/Crate/Decks"),
                    QStringLiteral("/home/dj/.cache/Crate/Crate Decks")},
            // Windows, the settings folder and the cache inside it
            {QStringLiteral("C:/Users/dj/AppData/Local/Crate/Decks"),
                    QStringLiteral("C:/Users/dj/AppData/Local/Crate/Crate Decks")},
            {QStringLiteral("C:/Users/dj/AppData/Local/Crate/Decks/cache"),
                    QStringLiteral("C:/Users/dj/AppData/Local/Crate/Crate Decks/cache")},
            // macOS
            {QStringLiteral("/Users/dj/Library/Application Support/Crate/Decks"),
                    QStringLiteral("/Users/dj/Library/Application Support/Crate/Crate Decks")},
            // Only the application's folder, not one in the home folder
            {QStringLiteral("/home/Crate/Decks/.cache/Crate/Decks"),
                    QStringLiteral("/home/Crate/Decks/.cache/Crate/Crate Decks")},
            // Qt added no application folder
            {QStringLiteral("/home/dj/.cache"), QStringLiteral("/home/dj/.cache")},
            {QStringLiteral("/home/dj/.cache/Crate/Decksy"),
                    QStringLiteral("/home/dj/.cache/Crate/Decksy")},
    };
    for (const auto& testCase : cases) {
        SCOPED_TRACE(qPrintable(testCase.path));
        EXPECT_QSTRING_EQ(testCase.expected, crate::inDataFolder(testCase.path, crate, decks));
    }
    EXPECT_QSTRING_EQ(QStringLiteral("/home/dj/.cache/Decks"),
            crate::inDataFolder(QStringLiteral("/home/dj/.cache/Decks"), crate, QString()));
    EXPECT_QSTRING_EQ(QStringLiteral("/home/dj/.cache/Crate Decks"),
            crate::inDataFolder(QStringLiteral("/home/dj/.cache/Decks"), QString(), decks));
    // The name before the rename is already the folder's
    EXPECT_QSTRING_EQ(QStringLiteral("/home/dj/.cache/Crate/Crate Decks"),
            crate::inDataFolder(QStringLiteral("/home/dj/.cache/Crate/Crate Decks"),
                    crate,
                    QStringLiteral("Crate Decks")));

    crate::applyApplicationIdentity();
    QCoreApplication::setApplicationName(QString::fromUtf8(crate::kApplicationName));
    for (const auto type : {QStandardPaths::CacheLocation, QStandardPaths::AppLocalDataLocation}) {
        const QString location = crate::dataLocation(type);
        SCOPED_TRACE(qPrintable(location));
        EXPECT_TRUE(location.contains(QStringLiteral("/Crate/Crate Decks")));
    }
}

TEST_F(CrateBrandingTest, BroadcastKeychainPrefixIsNotMixxxs) {
    EXPECT_STREQ("Crate - ", crate::kBroadcastKeychainPrefix);
}

// Plan "Own brand", BR.PR2: what leaves the window names Decks. A new
// broadcast profile streams as the application, with Crate's website, which
// listeners and Preferences see.
TEST_F(CrateBrandingTest, DefaultStreamNameIsTheApplication) {
#ifdef __BROADCAST__
    const BroadcastProfile profile(QStringLiteral("Test"));
    EXPECT_QSTRING_EQ(QStringLiteral("Decks"), profile.getStreamName());
    EXPECT_QSTRING_EQ(QStringLiteral("https://cratemusic.app"), profile.getStreamWebsite());
#else
    GTEST_SKIP() << "Built without broadcasting";
#endif
}

// Plan "Own brand", BR.PR2: the default recordings folder, which Preferences
// shows and the file manager too, is named after the application
TEST_F(CrateBrandingTest, RecordingsFolderIsNamedAfterTheApplication) {
    QTemporaryDir settings;
    ASSERT_TRUE(settings.isValid());
    auto pConfig = UserSettingsPointer(
            new UserSettings(settings.filePath(QStringLiteral("mixxx.cfg"))));
    const DlgPrefRecord page(nullptr, pConfig);
    const QString folder = pConfig->getValueString(ConfigKey(RECORDING_PREF_KEY, "Directory"));
    EXPECT_TRUE(folder.endsWith(QStringLiteral("/Decks/Recordings"))) << qPrintable(folder);
    EXPECT_FALSE(folder.contains(QLatin1String("Mixxx"))) << qPrintable(folder);
}

// TEST_GAP: whether the icon looks right is a human decision. The files are
// drawn by tools/crate-design/logo.py, which has its own tests.
TEST_F(CrateBrandingTest, AppIconExistsInEveryInstalledSize) {
    for (const int size : {16, 32, 64, 128, 256, 512, 1024}) {
        const QString path = appIconPath(size);
        SCOPED_TRACE(qPrintable(path));
        const QImage icon(path);

        ASSERT_FALSE(icon.isNull());
        EXPECT_EQ(QSize(size, size), icon.size());
    }
}

TEST_F(CrateBrandingTest, WindowIconIsTheAppIcon) {
    const QImage windowIcon(QStringLiteral(MIXXX_ICON_PATH));
    const QImage appIcon(appIconPath(256));
    ASSERT_FALSE(windowIcon.isNull());
    ASSERT_FALSE(appIcon.isNull());

    EXPECT_EQ(appIcon.size(), windowIcon.size());
    EXPECT_TRUE(appIcon.convertToFormat(QImage::Format_ARGB32) ==
            windowIcon.convertToFormat(QImage::Format_ARGB32))
            << "MIXXX_ICON_PATH is " << MIXXX_ICON_PATH;
}

TEST_F(CrateBrandingTest, AboutShowsAppIconAndNoMixxxLogo) {
    const DlgAbout about;

    const auto* pMixxxLogo = about.findChild<QWidget*>(QStringLiteral("mixxx_logo"));
    ASSERT_NE(nullptr, pMixxxLogo);
    EXPECT_TRUE(pMixxxLogo->isHidden());
    const auto* pAppIcon = about.findChild<QLabel*>(QStringLiteral("crate_app_icon"));
    ASSERT_NE(nullptr, pAppIcon);
    EXPECT_FALSE(pAppIcon->pixmap().isNull());
}

// TEST_GAP: the executable name (OUTPUT_NAME in CMakeLists.txt) is not
// visible to the tests; `cmake --install` shows bin/crate-decks.
TEST_F(CrateBrandingTest, DesktopEntryMatchesDesktopFileName) {
    const QString desktopFileName = QString::fromUtf8(crate::kDesktopFileName);
    const QString path = resourceDir().filePath(
            QStringLiteral("linux/%1.desktop").arg(desktopFileName));
    const QHash<QString, QString> entry = readDesktopEntry(path);
    ASSERT_FALSE(entry.isEmpty()) << qPrintable(path);

    EXPECT_QSTRING_EQ(QStringLiteral("Application"), entry.value(QStringLiteral("Type")));
    EXPECT_QSTRING_EQ(QStringLiteral("Decks"), entry.value(QStringLiteral("Name")));
    EXPECT_QSTRING_EQ(desktopFileName, entry.value(QStringLiteral("Icon")));
    // Docks and window managers match it with the windows' WM_CLASS on X11
    // and XWayland (crate::applyWindowClass()); "crate-decks" matched none
    EXPECT_QSTRING_EQ(desktopFileName, entry.value(QStringLiteral("StartupWMClass")));
    const QString exec = entry.value(QStringLiteral("Exec"));
    EXPECT_TRUE(exec.contains(QStringLiteral("crate-decks"))) << qPrintable(exec);
    EXPECT_FALSE(exec.contains(QStringLiteral("mixxx"))) << qPrintable(exec);
}

// The window class of X11 and XWayland is the desktop file name, both as
// the instance and as the class, like the Wayland app_id.
// TEST_GAP: writing it on the windows needs an X server (the tests run
// offscreen); checked by hand with xprop under QT_QPA_PLATFORM=xcb.
TEST_F(CrateBrandingTest, WindowClassIsTheDesktopFileName) {
    const QByteArray name(crate::kDesktopFileName);
    EXPECT_EQ(name + '\0' + name + '\0', crate::windowClassProperty());
    if (QGuiApplication::platformName() != QLatin1String("xcb")) {
        EXPECT_FALSE(crate::applyWindowClass(qobject_cast<QGuiApplication*>(
                QCoreApplication::instance())));
    }
    EXPECT_FALSE(crate::applyWindowClass(nullptr));
}

TEST_F(CrateBrandingTest, MetainfoMatchesDesktopFileName) {
    const QString desktopFileName = QString::fromUtf8(crate::kDesktopFileName);
    const QString path = resourceDir().filePath(
            QStringLiteral("linux/%1.metainfo.xml").arg(desktopFileName));
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly)) << qPrintable(path);
    QDomDocument metainfo;
    ASSERT_TRUE(metainfo.setContent(&file));
    const QDomElement component = metainfo.documentElement();

    EXPECT_QSTRING_EQ(desktopFileName,
            component.firstChildElement(QStringLiteral("id")).text());
    EXPECT_QSTRING_EQ(desktopFileName + QStringLiteral(".desktop"),
            component.firstChildElement(QStringLiteral("launchable")).text());
    EXPECT_QSTRING_EQ(QStringLiteral("Decks"),
            component.firstChildElement(QStringLiteral("name")).text());
    EXPECT_QSTRING_EQ(QStringLiteral("hello@cratemusic.app"),
            component.firstChildElement(QStringLiteral("update_contact")).text());
    EXPECT_QSTRING_EQ(QStringLiteral("crate-decks"),
            component.firstChildElement(QStringLiteral("provides"))
                    .firstChildElement(QStringLiteral("binary"))
                    .text());
}

TEST_F(CrateBrandingTest, SourceCodeUrlPointsAtTheBuiltSource) {
    const QString repository = QString::fromUtf8(crate::kSourceRepositoryUrl);
    const struct {
        QString gitDescribe;
        QString url;
    } cases[] = {
            {QStringLiteral("decks-v0.1.0"), repository + QStringLiteral("/tree/decks-v0.1.0")},
            {QStringLiteral("decks-v0.1.0-5-ge9ea8313bd"),
                    repository + QStringLiteral("/tree/e9ea8313bd")},
            {QStringLiteral("2.6-beta-3815-ge9ea8313bd"),
                    repository + QStringLiteral("/tree/e9ea8313bd")},
            {QStringLiteral("2.6-beta-3815-ge9ea8313bd-modified"),
                    repository + QStringLiteral("/tree/e9ea8313bd")},
            {QStringLiteral("e9ea8313bd"), repository + QStringLiteral("/tree/e9ea8313bd")},
            {QString(), repository},
    };
    for (const auto& testCase : cases) {
        SCOPED_TRACE(qPrintable(testCase.gitDescribe));
        EXPECT_QSTRING_EQ(testCase.url, crate::sourceCodeUrl(testCase.gitDescribe).toString());
    }
}

TEST_F(CrateBrandingTest, AboutCreditsMixxxAndLinksTheSourceCode) {
    const DlgAbout about;

    EXPECT_QSTRING_EQ(QStringLiteral("About Decks"), about.windowTitle());
    const auto* pVersion = about.findChild<QLabel*>(QStringLiteral("version_label"));
    ASSERT_NE(nullptr, pVersion);
    EXPECT_QSTRING_EQ(QStringLiteral("Decks ") +
                    crate::buildVersion(VersionStore::gitDescribe()),
            pVersion->text());
    const auto* pBasedOn = about.findChild<QLabel*>(QStringLiteral("crate_based_on"));
    ASSERT_NE(nullptr, pBasedOn);
    const QString basedOn = pBasedOn->text();
    EXPECT_TRUE(basedOn.contains(QStringLiteral("is based on"))) << qPrintable(basedOn);
    EXPECT_TRUE(basedOn.contains(QStringLiteral(MIXXX_WEBSITE_URL))) << qPrintable(basedOn);
    EXPECT_TRUE(basedOn.contains(QStringLiteral("</a> ") + VersionStore::version()))
            << qPrintable(basedOn);
    EXPECT_TRUE(basedOn.contains(QStringLiteral("GNU General Public License")))
            << qPrintable(basedOn);
    const QString sourceCodeUrl =
            crate::sourceCodeUrl(VersionStore::gitDescribe()).toString();
    EXPECT_FALSE(sourceCodeUrl.isEmpty());
    EXPECT_TRUE(basedOn.contains(sourceCodeUrl)) << qPrintable(basedOn);

    // The Mixxx credits and its copyright notice stay.
    const auto* pCredits = about.findChild<QTextBrowser*>(QStringLiteral("textBrowser"));
    ASSERT_NE(nullptr, pCredits);
    EXPECT_TRUE(pCredits->toPlainText().contains(QStringLiteral("Mixxx")));
    const auto* pLicense = about.findChild<QTextBrowser*>(QStringLiteral("licenseText"));
    ASSERT_NE(nullptr, pLicense);
    EXPECT_TRUE(pLicense->toPlainText().contains(QStringLiteral("Mixxx Development Team")));
}

TEST_F(CrateBrandingTest, AboutOffersNoDonation) {
    const DlgAbout about;

    // Of Mixxx, About keeps only the legal line, the credits and the
    // licence (design D2); Decks asks for no donations to Mixxx
    const auto* pDonate = about.findChild<QPushButton*>(QStringLiteral("btnDonate"));
    if (pDonate) {
        EXPECT_TRUE(pDonate->isHidden());
    }
    const QList<QPushButton*> buttons = about.findChildren<QPushButton*>();
    for (const QPushButton* pButton : buttons) {
        if (!pButton->isHidden()) {
            EXPECT_FALSE(pButton->text().contains(QStringLiteral("Donate"), Qt::CaseInsensitive))
                    << qPrintable(pButton->text());
        }
    }
}

TEST_F(CrateBrandingTest, AboutCreditsTheSolarIcons) {
    const DlgAbout about;

    // CC BY 4.0 asks for visible credit, its licence and what changed
    // (design 14.3)
    const auto* pAttribution = about.findChild<QLabel*>(QStringLiteral("crate_attribution"));
    ASSERT_NE(nullptr, pAttribution);
    const QString text = pAttribution->text();
    EXPECT_TRUE(text.contains(QStringLiteral("Solar Icons Set"))) << qPrintable(text);
    EXPECT_TRUE(text.contains(QStringLiteral("480 Design"))) << qPrintable(text);
    EXPECT_TRUE(text.contains(QStringLiteral("https://creativecommons.org/licenses/by/4.0/")))
            << qPrintable(text);
    EXPECT_TRUE(text.contains(QStringLiteral("recoloured"))) << qPrintable(text);
    // And the fonts' licence
    EXPECT_TRUE(text.contains(QStringLiteral("SIL Open Font License"))) << qPrintable(text);
    EXPECT_TRUE(pAttribution->openExternalLinks());
}

#ifdef __CRATE_INFERENCE__
TEST_F(CrateBrandingTest, AboutCreditsOnnxRuntimeWhenItShips) {
    const DlgAbout about;

    // The packages bundle ONNX Runtime (MIT) for local stem separation
    const auto* pAttribution = about.findChild<QLabel*>(QStringLiteral("crate_attribution"));
    ASSERT_NE(nullptr, pAttribution);
    const QString text = pAttribution->text();
    EXPECT_TRUE(text.contains(QStringLiteral("ONNX Runtime"))) << qPrintable(text);
    EXPECT_TRUE(text.contains(QStringLiteral("Microsoft"))) << qPrintable(text);
    EXPECT_TRUE(text.contains(QStringLiteral("MIT License"))) << qPrintable(text);
}
#endif

#ifdef __CRATE__
TEST_F(CrateBrandingTest, AboutHasTheFirstStartLook) {
    const DlgAbout about;

    // No window frame: the dialog draws its own, as the first start
    EXPECT_TRUE(about.windowFlags().testFlag(Qt::FramelessWindowHint));
    EXPECT_NE(nullptr, about.findChild<QWidget*>(QStringLiteral("CrateDialogFrame")));
    const auto* pTitle = about.findChild<QLabel*>(QStringLiteral("CrateAboutTitle"));
    ASSERT_NE(nullptr, pTitle);
    EXPECT_QSTRING_EQ(QStringLiteral("Decks"), pTitle->text());
    EXPECT_NE(nullptr, about.findChild<QLabel*>(QStringLiteral("MonoAboutKicker")));
}
#endif

} // namespace
