#include <QApplication>
#include <QDir>
#include <QPixmapCache>
#include <QString>
#include <QStringList>
#include <QStyle>
#include <QTextCodec>
#include <QThread>
#include <QTimer>
#include <QtDebug>
#include <QtGlobal>
#include <cstdio>
#include <memory>
#include <stdexcept>

#include "config.h"
#include "controllers/controllermanager.h"
#include "coreservices.h"
#include "crate/appidentity.h"
#include "crate/brand/brandtranslator.h"
#include "crate/smoketest.h"
#ifdef __CRATE__
#include "crate/crateservers.h"
#include "crate/system/gpus.h"
#include "crate/ui/cratefirstrun.h"
#include "crate/ui/updatenotice.h"
#endif
#ifdef __CRATE_INFERENCE__
#include "crate/stems/stemsmoketest.h"
#endif
#include "errordialoghandler.h"
#include "mixxxapplication.h"
#ifdef MIXXX_USE_QML
#include "mixer/playermanager.h"
#include "qml/qmlapplication.h"
#include "waveform/guitick.h"
#include "waveform/visualsmanager.h"
#include "waveform/waveformwidgetfactory.h"
#endif
#include "mixxxmainwindow.h"
#if defined(__WINDOWS__)
#include "nativeeventhandlerwin.h"
#endif
#include "skin/skin.h"
#include "skin/skinloader.h"
#include "sources/soundsourceproxy.h"
#include "util/cmdlineargs.h"
#include "util/console.h"
#include "util/logging.h"
#include "util/sandbox.h"
#include "util/versionstore.h"

namespace {

// Exit codes
constexpr int kFatalErrorOnStartupExitCode = 1;
constexpr int kParseCmdlineArgsErrorExitCode = 2;

constexpr char kScaleFactorEnvVar[] = "QT_SCALE_FACTOR";
const QString kConfigGroup = QStringLiteral("[Config]");
const QString kScaleFactorKey = QStringLiteral("ScaleFactor");
const QString kNotifyMaxDbgTimeKey = QStringLiteral("notify_max_dbg_time");

// The default initial QPixmapCache limit is 10MB.
// But this is used for all CoverArts in all used sizes and
// as rendering cache for all SVG icons by Qt behind the scenes.
// Consequently coverArt cache will always have less than those
// 10MB available to store the pixmaps.
// Profiling at 100% HiDPI zoom on Windows, that with 20MByte,
// the SVG rendering happens sometimes during normal operation.
// An indicator that the QPixmapCache was too small.
constexpr int kPixmapCacheLimitAt100PercentZoom = 32 * 1024; // 32 MByte

int runMixxx(MixxxApplication* pApp, const CmdlineArgs& args) {
    CmdlineArgs::Instance().parseForUserFeedback();

    // Crate Decks: --smoke-test closes every dialog from the start to the
    // shutdown: nobody would click them
    crate::smoke::DialogDismisser smokeDialogDismisser;
    if (args.getSmokeTest()) {
        pApp->installEventFilter(&smokeDialogDismisser);
    }

    int exitCode;
    auto pCoreServices = std::make_shared<mixxx::CoreServices>(args, pApp);
#ifdef MIXXX_USE_QML
    QString mainQmlFilePath;
    bool loadQml = args.isQml();
    if (!loadQml && args.getDeveloper()) {
        mixxx::skin::SkinLoader skinLoader(pCoreServices->getSettings());
        const mixxx::skin::SkinPointer pSkin = skinLoader.getConfiguredSkin();
        if (pSkin && pSkin->type() == mixxx::skin::SkinType::QML) {
            loadQml = true;
            mainQmlFilePath = pSkin->mainQmlFilePath();
        }
    }
    if (loadQml) {
        // This is a workaround to support Qt 6.4.2, currently shipped on
        // Ubuntu 24.04 See
        // https://github.com/mixxxdj/mixxx/pull/14514#issuecomment-2770811094
        // for further details
        qputenv("QT_QUICK_TABLEVIEW_COMPAT_VERSION", "6.4");
        mixxx::qml::QmlApplication qmlApplication(pApp, pCoreServices, mainQmlFilePath);
        if (!qmlApplication.isReady()) {
            exitCode = kFatalErrorOnStartupExitCode;
        } else {
            exitCode = pApp->exec();
        }
    } else
#endif
    {
        // This scope ensures that `MixxxMainWindow` is destroyed *before*
        // CoreServices is shut down. Otherwise a debug assertion complaining about
        // leaked COs may be triggered.
        MixxxMainWindow mainWindow(pCoreServices);
        pApp->processEvents();
        pApp->installEventFilter(&mainWindow);

#if defined(__WINDOWS__)
        WindowsEventHandler winEventHandler;
        pApp->installNativeEventFilter(&winEventHandler);
#endif

        QObject::connect(pCoreServices.get(),
                &mixxx::CoreServices::initializationProgressUpdate,
                &mainWindow,
                &MixxxMainWindow::initializationProgressUpdate);

        // Crate Decks: --smoke-test runs for a moment once the window is
        // initialized, then shuts down through the usual window close. With
        // --smoke-test-stems it first separates a file with the bundled
        // ONNX Runtime.
#ifdef __CRATE_INFERENCE__
        std::unique_ptr<crate::smoke::StemsSmokeTest> pStemsSmokeTest;
        if (args.getSmokeTest() && !args.getSmokeTestStemsModel().isEmpty()) {
            pStemsSmokeTest = std::make_unique<crate::smoke::StemsSmokeTest>(
                    args.getSmokeTestStemsModel(), args.getSmokeTestStemsAudio());
        }
#endif
        if (args.getSmokeTest()) {
            QObject::connect(&mainWindow,
                    &MixxxMainWindow::initialized,
                    &mainWindow,
                    [&] {
                        const auto close = [&mainWindow] {
                            QTimer::singleShot(crate::smoke::kRunTime,
                                    &mainWindow,
                                    &QWidget::close);
                        };
#ifdef __CRATE_INFERENCE__
                        if (pStemsSmokeTest) {
                            QObject::connect(pStemsSmokeTest.get(),
                                    &crate::smoke::StemsSmokeTest::finished,
                                    &mainWindow,
                                    close);
                            pStemsSmokeTest->start();
                            return;
                        }
#endif
                        close();
                    });
        }

        // The size of cached pixmaps increases with the square of devicePixelRatio
        // (this covers both, operating system scaling and Mixxx preferences scaling)
        QPixmapCache::setCacheLimit(static_cast<int>(kPixmapCacheLimitAt100PercentZoom *
                pow(pApp->devicePixelRatio(), 2.0f)));

        pCoreServices->initialize();

        if (pCoreServices->getSettings()->getValue(
                    ConfigKey("[Config]", "did_run_with_unstable"), false)) {
            qInfo() << "User previously ran the unstable version on this profile";
        }

#ifdef MIXXX_USE_QOPENGL
        // Will call initialize when the initial wglwidget's
        // qopenglwindow has been exposed
        mainWindow.initializeQOpenGL();
#else
        mainWindow.initialize();
#endif

        pCoreServices->getControllerManager()->setUpDevices();

        // If startup produced a fatal error, then don't even start the
        // Qt event loop.
        if (ErrorDialogHandler::instance()->checkError()) {
            exitCode = kFatalErrorOnStartupExitCode;
        } else {
            qDebug() << "Displaying main window";
            mainWindow.show();
#ifdef __CRATE__
            // Crate Decks: once, the first start over the main window:
            // connect a Crate server, the sound output and, optionally,
            // local music folders, instead of Mixxx's first-run dialogs.
            // Also, at most once a day, whether a newer release is out (plan
            // F9.PR4); not while the first start is pending.
            if (!args.getSmokeTest()) {
                QTimer::singleShot(0, &mainWindow, [&mainWindow, pCoreServices] {
                    crate::startUpdateCheck(pCoreServices->getSettings(), &mainWindow);
                    crate::offerFirstRun(pCoreServices->getSettings(),
                            crate::CrateServers::instance(),
                            crate::firstRunServices(pCoreServices.get()),
                            &mainWindow);
                });
            }
#endif

            qDebug() << "Running Mixxx";
            exitCode = pApp->exec();
#ifdef __CRATE_INFERENCE__
            if (exitCode == 0 && pStemsSmokeTest && !pStemsSmokeTest->passed()) {
                exitCode = crate::smoke::kStemsFailedExitCode;
            }
#endif
        }
    }
    return exitCode;
}

void adjustScaleFactor(CmdlineArgs* pArgs) {
    if (qEnvironmentVariableIsSet(kScaleFactorEnvVar)) {
        bool ok;
        const double f = qgetenv(kScaleFactorEnvVar).toDouble(&ok);
        if (ok && f > 0) {
            // The environment variable overrides the preferences option
            qDebug() << "Using" << kScaleFactorEnvVar << f;
            pArgs->setScaleFactor(f);
            return;
        }
    }
    // We cannot use SettingsManager, because it depends on MixxxApplication
    // but the scale factor is read during it's constructor.
    // QHighDpiScaling can not be used afterwards because it is private.
    // This means the following code may fail after down/upgrade ... a one time issue.

    // Read and parse the config file from the settings path
    auto config = ConfigObject<ConfigValue>(
            QDir(pArgs->getSettingsPath()).filePath(MIXXX_SETTINGS_FILE),
            QString(),
            QString());
    QString strScaleFactor = config.getValue(
            ConfigKey(kConfigGroup, kScaleFactorKey));
    double scaleFactor = strScaleFactor.toDouble();
    if (scaleFactor > 0) {
        qDebug() << "Using preferences ScaleFactor" << scaleFactor;
        qputenv(kScaleFactorEnvVar, strScaleFactor.toLocal8Bit());
        pArgs->setScaleFactor(scaleFactor);
    }
}

void applyStyleOverride(CmdlineArgs* pArgs) {
    if (!pArgs->getStyle().isEmpty()) {
        qDebug() << "Default style is overwritten by command line argument "
                    "-style"
                 << pArgs->getStyle();
        QApplication::setStyle(pArgs->getStyle());
        return;
    }
    if (qEnvironmentVariableIsSet("QT_STYLE_OVERRIDE")) {
        QString styleOverride = QString::fromLocal8Bit(qgetenv("QT_STYLE_OVERRIDE"));
        if (!styleOverride.isEmpty()) {
            // The environment variable overrides the command line option
            qDebug() << "Default style is overwritten by env variable "
                        "QT_STYLE_OVERRIDE"
                     << styleOverride;
            QApplication::setStyle(styleOverride);
        }
    }
}

} // anonymous namespace

#ifdef Q_OS_ANDROID
  // Currently, accessibility properties are not set, leading to a warning spam in
  // the android logcat. Furthermore, there seems to be a few issues with the default setup,
  // which leads to huge performance loss and occasional random crash.
extern "C" {
JNIEXPORT bool JNICALL
Java_org_qtproject_qt_android_QtNativeAccessibility_accessibilitySupported(JNIEnv*, jobject) {
    return false;
}
}
#endif

int main(int argc, char * argv[]) {
    Console console;

    // Crate Decks: organization, domain, Wayland desktop file name and
    // application version.
    crate::applyApplicationIdentity();

#ifdef MIXXX_USE_QOPENGL
    QApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
#endif

    // Follow whatever factor the user has selected in the system settings
    // By default the value is always rounded to the nearest int.
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
            Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);

    QCoreApplication::setApplicationName(VersionStore::applicationName());

    // Construct a list of strings based on the command line arguments
    CmdlineArgs& args = CmdlineArgs::Instance();
    if (!args.parse(argc, argv)) {
        return kParseCmdlineArgsErrorExitCode;
    }
    // Crate Decks: --smoke-test never touches the default settings folder
    if (args.getSmokeTest()) {
        const QString error = crate::smoke::argumentsError(args.getSettingsPathSet());
        if (!error.isEmpty()) {
            fprintf(stderr, "%s\n", qUtf8Printable(error));
            return kParseCmdlineArgsErrorExitCode;
        }
    }
    const QString stemsError = crate::smoke::stemsArgumentsError(args.getSmokeTest(),
            args.getSmokeTestStemsModel(),
            args.getSmokeTestStemsAudio());
    if (!stemsError.isEmpty()) {
        fprintf(stderr, "%s\n", qUtf8Printable(stemsError));
        return kParseCmdlineArgsErrorExitCode;
    }

    // Set a unique thread object name
    //
    // This is used for a check within ErrorDialogHandler::errorDialog()
    // for earlier Qt versions
    QThread::currentThread()->setObjectName("Main");

    // Create the ErrorDialogHandler in the main thread, otherwise it will be
    // created in the thread of the first caller to instance(), which may not be
    // the main thread. Issue #9130.
    ErrorDialogHandler::instance();

#ifdef __APPLE__
    Sandbox::checkSandboxed();
#endif

    adjustScaleFactor(&args);

#ifdef __CRATE__
    // Crate Decks: draw with the discrete GPU of a hybrid laptop when the
    // user asked for it, before Qt creates any OpenGL context.
    crate::system::applyDiscreteGpuPreference(args.getSettingsPath());
#endif

    MixxxApplication app(argc, argv);

    // Crate Decks: brand every translated text that names Mixxx, from the
    // first tr() lookup (--help) on and over the translations that
    // CoreServices installs later.
    crate::installBrandTranslator(&app);
    // Crate Decks: on X11 and XWayland, every window's WM_CLASS is the
    // desktop file name, as the Wayland app_id is.
    crate::applyWindowClass(&app);

#if defined(Q_OS_WIN)
    // The Mixxx style is based on Qt's WindowsVista style
    QApplication::setStyle("windowsvista");
#endif

    applyStyleOverride(&args);

    qInfo() << "Selected Qt style:" << QApplication::style()->objectName();

#if defined(Q_OS_WIN)
    if (QApplication::style()->objectName() != "windowsvista") {
        qWarning() << "Qt style for Windows is not set to 'windowsvista'. GUI might look broken!";
    }
#endif

    auto config = ConfigObject<ConfigValue>(
            QDir(args.getSettingsPath()).filePath(MIXXX_SETTINGS_FILE),
            QString(),
            QString());
    int notifywarningThreshold = config.getValue<int>(
            ConfigKey(kConfigGroup, kNotifyMaxDbgTimeKey), 10);
    app.setNotifyWarningThreshold(notifywarningThreshold);

#ifdef Q_OS_MACOS
    // TODO: At this point it is too late to provide the same settings path to all components
    // and too early to log errors and give users advises in their system language.
    // Calling this from main.cpp before the QApplication is initialized may cause a crash
    // due to potential QMessageBox invocations within migrateOldSettings().
    // Solution: Start Mixxx with default settings, migrate the preferences, and then restart
    // immediately.
    if (!args.getSettingsPathSet()) {
        CmdlineArgs::Instance().setSettingsPath(Sandbox::migrateOldSettings());
    }
#endif

#ifdef __APPLE__
    QDir dir(QApplication::applicationDirPath());
    // Set the search path for Qt plugins to be in the bundle's PlugIns
    // directory, but only if we think the mixxx binary is in a bundle.
    if (dir.path().contains(".app/")) {
        // If in a bundle, applicationDirPath() returns something formatted
        // like: .../Mixxx.app/Contents/MacOS
        dir.cdUp();
        dir.cd("PlugIns");
        qDebug() << "Setting Qt plugin search path to:" << dir.absolutePath();
        // asantoni: For some reason we need to do setLibraryPaths() and not
        // addLibraryPath(). The latter causes weird problems once the binary
        // is bundled (happened with 1.7.2 when Brian packaged it up).
        QApplication::setLibraryPaths(QStringList(dir.absolutePath()));
    }
#endif

    // When the last window is closed, terminate the Qt event loop.
    QObject::connect(&app, &MixxxApplication::lastWindowClosed, &app, &MixxxApplication::quit);

    int exitCode = runMixxx(&app, args);

    qDebug() << "Mixxx shutdown complete with code" << exitCode;
    if (args.getSmokeTest()) {
        exitCode = crate::smoke::result(args.getSettingsPath(), exitCode);
    }

    mixxx::Logging::shutdown();

    return exitCode;
}
