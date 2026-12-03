#include "crate/ui/dlgprefcrate.h"

#include <gtest/gtest.h>

#include <QAbstractScrollArea>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QGroupBox>
#include <QJsonDocument>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSlider>
#include <QSqlQuery>
#include <QStackedWidget>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <memory>
#include <utility>

#include "crate/cache/audiocache.h"
#include "crate/client/crateserveraddress.h"
#include "crate/crateaddserverflow.h"
#include "crate/cratepreferences.h"
#include "crate/crateserverrows.h"
#include "crate/crateservers.h"
#include "crate/db/crateserverprofiles.h"
#include "crate/system/powerhelper.h"
#include "crate/system/systemcheck.h"
#include "crate/ui/cratefirstrun.h"
#include "crate/ui/crateprefsections.h"
#include "crate/ui/dialogs/cratedialog.h"
#include "crate/ui/dialogs/dialogscrim.h"
#include "crate/ui/dialogs/dialogstyle.h"
#include "skin/legacy/launchimage.h"
#include "test/crate/fakecratenetwork.h"
#include "test/crate/fakesystemtree.h"
#include "test/mixxxdbtest.h"

namespace {

using crate::parseServerAddress;
using Security = crate::ServerAddress::Security;

TEST(CratePreferencesTest, AddServerRequiresHttpsExceptLoopbackAndPrivate) {
    struct Case {
        const char* input;
        Security security;
        const char* origin;
    };
    const Case cases[] = {
            {"crate.example.com",
                    Security::Secure,
                    "https://crate.example.com"},
            {"https://Crate.Example.com/admin?x=1#top",
                    Security::Secure,
                    "https://crate.example.com"},
            {"https://crate.example.com:8443/",
                    Security::Secure,
                    "https://crate.example.com:8443"},
            {"http://localhost:8585",
                    Security::Secure,
                    "http://localhost:8585"},
            {"http://127.0.0.1:8585",
                    Security::Secure,
                    "http://127.0.0.1:8585"},
            {"http://[::1]:8585", Security::Secure, "http://[::1]:8585"},
            {"http://192.168.1.10:8585",
                    Security::LocalNetworkHttp,
                    "http://192.168.1.10:8585"},
            {"http://10.0.0.5", Security::LocalNetworkHttp, "http://10.0.0.5"},
            {"http://172.20.1.1",
                    Security::LocalNetworkHttp,
                    "http://172.20.1.1"},
            {"http://nas:8585", Security::LocalNetworkHttp, "http://nas:8585"},
            {"http://crate.local",
                    Security::LocalNetworkHttp,
                    "http://crate.local"},
            {"http://crate.home.arpa",
                    Security::LocalNetworkHttp,
                    "http://crate.home.arpa"},
            {"http://crate.example.com", Security::Rejected, ""},
            {"http://172.32.0.1", Security::Rejected, ""},
            {"http://8.8.8.8", Security::Rejected, ""},
            {"ftp://crate.example.com", Security::Rejected, ""},
            {"https://dj:secret@crate.example.com", Security::Rejected, ""},
            {"", Security::Rejected, ""},
            {"https://", Security::Rejected, ""},
    };

    for (const Case& testCase : cases) {
        const crate::ServerAddress address = parseServerAddress(QString::fromUtf8(testCase.input));
        EXPECT_EQ(testCase.security, address.security) << testCase.input;
        if (testCase.security == Security::Rejected) {
            EXPECT_FALSE(address.problem.isEmpty()) << testCase.input;
        } else {
            EXPECT_EQ(QUrl(QString::fromUtf8(testCase.origin)), address.origin) << testCase.input;
        }
    }
}

TEST(CratePreferencesTest, AddressesOfTheSameServerHaveOneOrigin) {
    EXPECT_EQ(QUrl(QStringLiteral("https://crate.example.com")),
            parseServerAddress(QStringLiteral("https://crate.example.com:443")).origin);
    EXPECT_EQ(QUrl(QStringLiteral("http://nas")),
            parseServerAddress(QStringLiteral("http://nas:80")).origin);
    EXPECT_EQ(QUrl(QStringLiteral("https://crate.example.com")),
            parseServerAddress(QStringLiteral("https://crate.example.com./")).origin);
    EXPECT_EQ(Security::Rejected,
            parseServerAddress(QStringLiteral("https://crate.example.com:0")).security);
}

using crate::AddServerFlow;
using crate::CrateServers;
using crate::test::FakeNetworkAccessManager;
using crate::test::FakeSecretStore;
using Step = crate::AddServerFlow::Step;

const QByteArray kDecksCapabilities = QByteArrayLiteral(R"({"decks": {
    "available": true, "min_client_version": "0.1.0", "contract_version": 1, "features": []}})");
const QByteArray kLoginAnswer = QByteArrayLiteral(
        R"({"id": 7, "email": "dj@crate.test", "role": "user", "token": "access-1",
            "refresh_token": "refresh-1"})");

class CrateAddServerFlowTest : public MixxxDbTest {
  protected:
    CrateAddServerFlowTest()
            : MixxxDbTest(true) {
    }

    void SetUp() override {
        ASSERT_TRUE(MixxxDb::initDatabaseSchema(dbConnection()));
        CrateServers::Dependencies dependencies;
        dependencies.pConfig = config();
        dependencies.pDbConnectionPool = dbConnectionPooler();
        dependencies.pNetworkAccessManager = &m_network;
        dependencies.pSecretStore = &m_store;
        ASSERT_TRUE(m_cacheDir.isValid());
        dependencies.audioCacheDirectory = m_cacheDir.path();
        m_pServers = std::make_unique<CrateServers>(dependencies);
        m_pServers->start();
        m_pFlow = std::make_unique<AddServerFlow>(m_pServers.get());
    }

    void TearDown() override {
        m_pFlow.reset();
        m_pServers.reset();
    }

    FakeNetworkAccessManager::Sent lastSent() const {
        return m_network.last();
    }

    QTemporaryDir m_cacheDir;
    FakeNetworkAccessManager m_network;
    FakeSecretStore m_store;
    std::unique_ptr<CrateServers> m_pServers;
    std::unique_ptr<AddServerFlow> m_pFlow;
};

TEST_F(CrateAddServerFlowTest, AddServerRejectsServerWithoutDecksCapability) {
    m_pFlow->setAddress(QStringLiteral("https://old.test"));
    ASSERT_EQ(Step::CheckingServer, m_pFlow->step());
    ASSERT_EQ(1, m_network.sent.size());
    EXPECT_EQ(QUrl(QStringLiteral("https://old.test/api/capabilities")), lastSent().request.url());
    EXPECT_FALSE(lastSent().request.hasRawHeader("Authorization"));

    lastSent().pReply->respond(200, QByteArrayLiteral(R"({"smart_mix": {"available": true}})"));

    EXPECT_EQ(Step::EnterAddress, m_pFlow->step());
    EXPECT_FALSE(m_pFlow->error().isEmpty());
    EXPECT_TRUE(m_pServers->sessions().isEmpty());
}

TEST_F(CrateAddServerFlowTest, PrivateHttpRequiresConfirmation) {
    m_pFlow->setAddress(QStringLiteral("http://192.168.1.10:8585"));

    EXPECT_EQ(Step::ConfirmLocalNetwork, m_pFlow->step());
    EXPECT_TRUE(m_network.sent.isEmpty());
    m_pFlow->confirmLocalNetwork();

    EXPECT_EQ(Step::CheckingServer, m_pFlow->step());
    ASSERT_EQ(1, m_network.sent.size());
    EXPECT_EQ(QUrl(QStringLiteral("http://192.168.1.10:8585/api/capabilities")),
            lastSent().request.url());
}

TEST_F(CrateAddServerFlowTest, PublicHttpIsRefusedBeforeAnyRequest) {
    m_pFlow->setAddress(QStringLiteral("http://crate.example.com"));

    EXPECT_EQ(Step::EnterAddress, m_pFlow->step());
    EXPECT_FALSE(m_pFlow->error().isEmpty());
    EXPECT_TRUE(m_network.sent.isEmpty());
}

TEST_F(CrateAddServerFlowTest, ServerNeedingANewerClientIsRefused) {
    m_pFlow->setAddress(QStringLiteral("https://new.test"));
    lastSent().pReply->respond(200, QByteArrayLiteral(R"({"decks": {
        "available": true, "min_client_version": "9.0.0", "contract_version": 1, "features": []}})"));

    EXPECT_EQ(Step::EnterAddress, m_pFlow->step());
    EXPECT_FALSE(m_pFlow->error().isEmpty());
    EXPECT_TRUE(m_pServers->sessions().isEmpty());
}

TEST_F(CrateAddServerFlowTest, UnreachableServerAsksForTheAddressAgain) {
    m_pFlow->setAddress(QStringLiteral("https://offline.test"));
    lastSent().pReply->failNetwork();

    EXPECT_EQ(Step::EnterAddress, m_pFlow->step());
    EXPECT_FALSE(m_pFlow->error().isEmpty());
    EXPECT_TRUE(m_pServers->sessions().isEmpty());
}

TEST_F(CrateAddServerFlowTest, AddsTheServerAfterSigningIn) {
    QSignalSpy added(m_pFlow.get(), &AddServerFlow::serverAdded);
    m_pFlow->setAddress(QStringLiteral("crate.test"));
    lastSent().pReply->respond(200, kDecksCapabilities);
    ASSERT_EQ(Step::SignIn, m_pFlow->step());

    m_pFlow->loginWithPassword(QStringLiteral("dj@crate.test"), QStringLiteral("wrong"));
    EXPECT_EQ(Step::SigningIn, m_pFlow->step());
    lastSent().pReply->respond(401, QByteArrayLiteral(R"({"detail": "Invalid credentials"})"));
    EXPECT_EQ(Step::SignIn, m_pFlow->step());
    EXPECT_FALSE(m_pFlow->error().isEmpty());
    m_pFlow->loginWithPassword(QStringLiteral("dj@crate.test"), QStringLiteral("right"));
    lastSent().pReply->respond(200, kLoginAnswer);

    EXPECT_EQ(Step::Done, m_pFlow->step());
    ASSERT_EQ(1, added.count());
    const QList<crate::ServerProfile> saved = crate::db::loadServerProfiles(dbConnection());
    ASSERT_EQ(1, saved.size());
    EXPECT_EQ(QUrl(QStringLiteral("https://crate.test")), saved.first().baseUrl);
    EXPECT_EQ(QJsonDocument::fromJson(kDecksCapabilities),
            QJsonDocument::fromJson(
                    crate::db::loadLastCapabilities(dbConnection(), saved.first().id)));
}

TEST_F(CrateAddServerFlowTest, CancellingForgetsTheServer) {
    m_pFlow->setAddress(QStringLiteral("https://crate.test"));
    lastSent().pReply->respond(200, kDecksCapabilities);
    ASSERT_EQ(1, m_pServers->sessions().size());

    m_pFlow->cancel();

    EXPECT_EQ(Step::EnterAddress, m_pFlow->step());
    EXPECT_TRUE(m_pServers->sessions().isEmpty());
    EXPECT_TRUE(crate::db::loadServerProfiles(dbConnection()).isEmpty());
}

// TEST_GAP: the page is driven here without being shown; how it looks and
// the browser sign-in are checked by hand against the dev stack (F2.C-PR3).
TEST_F(CrateAddServerFlowTest, PageAddsAServer) {
    crate::DlgPrefCrate page(nullptr, m_pServers.get());
    auto* pList = page.findChild<QListWidget*>(QStringLiteral("crateServers"));
    auto* pAdd = page.findChild<QPushButton*>(QStringLiteral("crateAddServer"));
    auto* pAddress = page.findChild<QLineEdit*>(QStringLiteral("crateServerAddress"));
    auto* pConnect = page.findChild<QPushButton*>(QStringLiteral("crateConnect"));
    auto* pEmail = page.findChild<QLineEdit*>(QStringLiteral("crateEmail"));
    auto* pPassword = page.findChild<QLineEdit*>(QStringLiteral("cratePassword"));
    auto* pSignIn = page.findChild<QPushButton*>(QStringLiteral("crateSignIn"));
    ASSERT_TRUE(pList && pAdd && pAddress && pConnect && pEmail && pPassword && pSignIn);
    EXPECT_EQ(0, pList->count());
    auto* pAddRow = page.findChild<QWidget*>(QStringLiteral("crateAddServerRow"));
    auto* pForm = page.findChild<QWidget*>(QStringLiteral("crateAddServerBox"));
    ASSERT_TRUE(pAddRow && pForm);
    EXPECT_TRUE(pForm->isHidden());

    // The form takes the place of "Add a server…" and its helper
    pAdd->click();
    EXPECT_TRUE(pAddRow->isHidden());
    EXPECT_FALSE(pForm->isHidden());
    pAddress->setText(QStringLiteral("https://crate.test"));
    pConnect->click();
    lastSent().pReply->respond(200, kDecksCapabilities);
    pEmail->setText(QStringLiteral("dj@crate.test"));
    pPassword->setText(QStringLiteral("secret-password"));
    pSignIn->click();
    EXPECT_TRUE(pPassword->text().isEmpty());
    lastSent().pReply->respond(200, kLoginAnswer);

    ASSERT_EQ(1, pList->count());
    EXPECT_TRUE(pList->item(0)->text().contains(QStringLiteral("https://crate.test")));
    EXPECT_TRUE(pForm->isHidden());
    EXPECT_FALSE(pAddRow->isHidden());
}

TEST_F(CrateAddServerFlowTest, ServerRowsShowFeaturesAndState) {
    EXPECT_TRUE(crate::serverRows(*m_pServers).isEmpty());
    const QByteArray capabilities = QByteArrayLiteral(R"({"decks": {
        "available": true, "min_client_version": "0.1.0", "contract_version": 1,
        "features": ["library_cursor", "beatmatch"]}})");
    m_pFlow->setAddress(QStringLiteral("https://crate.test"));
    lastSent().pReply->respond(200, capabilities);
    m_pFlow->loginWithPassword(QStringLiteral("dj@crate.test"), QStringLiteral("right"));
    lastSent().pReply->respond(200, kLoginAnswer);

    const QList<crate::ServerRow> rows = crate::serverRows(*m_pServers);
    ASSERT_EQ(1, rows.size());
    const crate::ServerRow& row = rows.first();
    EXPECT_QSTRING_EQ(QStringLiteral("crate.test"), row.name);
    EXPECT_QSTRING_EQ(QStringLiteral("https://crate.test"), row.meta.value(0));
    EXPECT_TRUE(row.meta.join(u' ').contains(QStringLiteral("dj@crate.test")));
    EXPECT_EQ(crate::ServerRow::State::SignedIn, row.state);
    // It answered the sign-in: online
    EXPECT_EQ(crate::Reachability::Online, row.reachability);
    EXPECT_QSTRING_EQ(QStringLiteral("online"), row.stateName());
    // Every feature of the contract, in the mockup's order, available or not
    ASSERT_EQ(6, row.features.size());
    EXPECT_EQ((crate::ServerRow::Feature{QStringLiteral("library"), true}), row.features[0]);
    EXPECT_EQ((crate::ServerRow::Feature{QStringLiteral("analysis"), false}), row.features[1]);
    EXPECT_EQ((crate::ServerRow::Feature{QStringLiteral("beatmatch"), true}), row.features[2]);
    EXPECT_FALSE(row.features[5].available);
}

// The chip of a server (Diego, 2026-11-19): signed in, whether it answers
// (Online in cyan, Offline in amber, "Signed in" muted until a request says);
// otherwise the session's own state, muted
TEST(CrateServerRowsTest, StateShowsWhetherTheServerAnswers) {
    using State = crate::ServerRow::State;
    using crate::Reachability;
    struct Case {
        State state;
        Reachability reachability;
        const char* name;
        const char* text;
    };
    const Case cases[] = {
            {State::SignedIn, Reachability::Online, "online", "Online"},
            {State::SignedIn, Reachability::Offline, "offline", "Offline"},
            {State::SignedIn, Reachability::Unknown, "signedIn", "Signed in"},
            {State::Connecting, Reachability::Online, "connecting", "Connecting"},
            {State::Connecting, Reachability::Offline, "connecting", "Connecting"},
            {State::SignedOut, Reachability::Online, "signedOut", "Signed out"},
            {State::SignedOut, Reachability::Offline, "signedOut", "Signed out"},
            {State::SignedOut, Reachability::Unknown, "signedOut", "Signed out"},
    };
    for (const Case& c : cases) {
        crate::ServerRow row;
        row.state = c.state;
        row.reachability = c.reachability;
        EXPECT_QSTRING_EQ(QLatin1String(c.name), row.stateName()) << c.text;
        EXPECT_QSTRING_EQ(QLatin1String(c.text), row.stateText()) << c.name;
    }
}

// Whether a signed-in server answers: what its requests learn, and a light
// check (GET /api/capabilities, without the session) that the page runs
// when it opens; one at a time per server, none for a signed-out one
TEST_F(CrateAddServerFlowTest, ReachabilityFollowsTheServersAnswers) {
    m_pFlow->setAddress(QStringLiteral("https://crate.test"));
    lastSent().pReply->respond(200, kDecksCapabilities);
    m_pFlow->loginWithPassword(QStringLiteral("dj@crate.test"), QStringLiteral("right"));
    lastSent().pReply->respond(200, kLoginAnswer);
    ASSERT_EQ(1, m_pServers->sessions().size());
    const QString serverId = m_pServers->sessions().constFirst()->profile().id;
    EXPECT_EQ(crate::Reachability::Online, m_pServers->reachability(serverId));
    QSignalSpy changed(m_pServers.get(), &CrateServers::reachabilityChanged);

    // The check: one request, not authenticated, and no second one while it
    // is on its way
    const qsizetype before = m_network.sent.size();
    m_pServers->checkReachability();
    m_pServers->checkReachability();
    ASSERT_EQ(before + 1, m_network.sent.size());
    FakeNetworkAccessManager::Sent check = lastSent();
    EXPECT_TRUE(check.request.url().path().endsWith(QStringLiteral("/api/capabilities")));
    EXPECT_FALSE(check.request.hasRawHeader("Authorization"));

    // Unreachable, after the Client's retries: offline, on the page too
    crate::DlgPrefCrate page(nullptr, m_pServers.get());
    // Each attempt fails as it is sent, until the Client gives up
    ASSERT_TRUE(QTest::qWaitFor(
            [&] {
                const QList<crate::test::FakeReply*> open = m_network.openReplies();
                for (crate::test::FakeReply* pOpen : open) {
                    pOpen->failNetwork();
                }
                return m_pServers->reachability(serverId) == crate::Reachability::Offline;
            },
            10000));
    EXPECT_EQ(1, changed.size());
    // The rows the page replaced go with the deferred deletes
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    auto* pBadge = page.findChild<QLabel*>(QStringLiteral("CrateStateBadge"));
    ASSERT_NE(nullptr, pBadge);
    EXPECT_QSTRING_EQ(QStringLiteral("Offline"), pBadge->text());
    EXPECT_QSTRING_EQ(QStringLiteral("offline"), pBadge->property("crateState").toString());

    // It answers again, with new features: online, and the features follow
    const QByteArray features = QByteArrayLiteral(R"({"decks": {
        "available": true, "min_client_version": "0.1.0", "contract_version": 1,
        "features": ["library_cursor"]}})");
    m_pServers->checkReachability();
    lastSent().pReply->respond(200, features);
    EXPECT_EQ(crate::Reachability::Online, m_pServers->reachability(serverId));
    EXPECT_EQ(QJsonDocument::fromJson(features),
            QJsonDocument::fromJson(m_pServers->lastCapabilities(serverId)));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    pBadge = page.findChild<QLabel*>(QStringLiteral("CrateStateBadge"));
    ASSERT_NE(nullptr, pBadge);
    EXPECT_QSTRING_EQ(QStringLiteral("Online"), pBadge->text());

    // An HTTP error is an answer too
    m_pServers->checkReachability();
    lastSent().pReply->respond(503);
    ASSERT_TRUE(QTest::qWaitFor(
            [&] { return m_network.openReplies().isEmpty(); }, 5000));
    EXPECT_EQ(crate::Reachability::Online, m_pServers->reachability(serverId));

    // Signed out: not asked
    m_pServers->session(serverId)->logout();
    const qsizetype afterLogout = m_network.sent.size();
    m_pServers->checkReachability();
    EXPECT_EQ(afterLogout, m_network.sent.size());
}

TEST(CrateServerRowsTest, FeaturesNeedAValidAnswer) {
    EXPECT_TRUE(crate::serverFeatures(QByteArray()).isEmpty());
    EXPECT_EQ(6, crate::serverFeatures(kDecksCapabilities).size());
}

TEST_F(CrateAddServerFlowTest, FirstRunDialogFollowsTheSteps) {
    std::unique_ptr<QDialog> pDialog(crate::createFirstRunDialog(m_pServers.get(), nullptr));
    auto* pStep = pDialog->findChild<QLabel*>(QStringLiteral("MonoFirstRunStep"));
    ASSERT_NE(nullptr, pStep);
    EXPECT_QSTRING_EQ(QStringLiteral("Step 1 of 3"), pStep->text());
    const QList<QFrame*> lanes = pDialog->findChildren<QFrame*>(QStringLiteral("CrateStepLane"));
    ASSERT_EQ(3, lanes.size());
    EXPECT_TRUE(lanes[0]->property("current").toBool());
    EXPECT_FALSE(lanes[1]->property("current").toBool());
    // "Not now" is the first start's cancel
    auto* pCancel = pDialog->findChild<QPushButton*>(QStringLiteral("crateCancel"));
    ASSERT_NE(nullptr, pCancel);
    EXPECT_QSTRING_EQ(QStringLiteral("Not now"), pCancel->text());

    pDialog->findChild<QLineEdit*>(QStringLiteral("crateServerAddress"))
            ->setText(QStringLiteral("crate.test"));
    pDialog->findChild<QPushButton*>(QStringLiteral("crateConnect"))->click();
    EXPECT_QSTRING_EQ(QStringLiteral("Step 2 of 3"), pStep->text());
    lastSent().pReply->respond(200, kDecksCapabilities);
    EXPECT_QSTRING_EQ(QStringLiteral("Step 3 of 3"), pStep->text());
    EXPECT_TRUE(lanes[2]->property("current").toBool());

    QSignalSpy rejected(pDialog.get(), &QDialog::rejected);
    pCancel->click();
    EXPECT_EQ(1, rejected.count());
}

TEST_F(CrateAddServerFlowTest, FirstRunDimsTheMainWindowUntilItCloses) {
    // Crate's styles on a main window, as MixxxMainWindow sets them, undone
    // for the next tests
    const auto restore = qScopeGuard([] { crate::applyStyles(nullptr, QString(), QString()); });
    QWidget mainWindow;
    mainWindow.resize(1280, 720);
    ASSERT_TRUE(crate::applyApplicationStyle(
            &mainWindow, ConfigObject<ConfigValue>::computeResourcePath()));
    mainWindow.show();
    QCoreApplication::processEvents();
    std::unique_ptr<QDialog> pDialog(crate::createFirstRunDialog(m_pServers.get(), &mainWindow));
    // As offerFirstRun() opens it, until "Not now"
    bool dimmed = false;
    QTimer::singleShot(0, pDialog.get(), [&pDialog, &dimmed] {
        const crate::DialogScrim* pScrim = crate::blockingDialogScrim();
        dimmed = pScrim && pScrim->isActive();
        pDialog->findChild<QPushButton*>(QStringLiteral("crateCancel"))->click();
    });
    EXPECT_EQ(QDialog::Rejected, pDialog->exec());
    EXPECT_TRUE(dimmed);
    ASSERT_NE(nullptr, crate::blockingDialogScrim());
    EXPECT_FALSE(crate::blockingDialogScrim()->isActive());
}

/// The first start's sound and music pages without Mixxx: devices and
/// folders the test chooses, and what the pages did with them.
struct FakeFirstRunServices {
    QList<crate::FirstRunOutput> outputs;
    QString mainOutput;
    QStringList setOutputs;
    int searches = 0;
    int preferences = 0;
    QString chosenFolder;
    QStringList addedFolders;

    crate::FirstRunServices services() {
        crate::FirstRunServices services;
        services.outputs = [this] { return outputs; };
        services.mainOutput = [this] { return mainOutput; };
        services.setMainOutput = [this](const QString& id) {
            setOutputs.append(id);
            mainOutput = id;
            return true;
        };
        services.searchOutputs = [this] { ++searches; };
        services.showSoundPreferences = [this] { ++preferences; };
        services.chooseFolder = [this](QWidget*) { return chosenFolder; };
        services.addMusicFolder = [this](const QString& folder) {
            addedFolders.append(folder);
            return true;
        };
        return services;
    }
};

QWidget* currentFirstRunPage(QDialog* pDialog) {
    auto* pPages = pDialog->findChild<QStackedWidget*>(QStringLiteral("CrateFirstRunPages"));
    return pPages ? pPages->currentWidget() : nullptr;
}

QPushButton* firstRunButton(QDialog* pDialog, const char* objectName) {
    QWidget* pPage = currentFirstRunPage(pDialog);
    return pPage ? pPage->findChild<QPushButton*>(QLatin1String(objectName)) : nullptr;
}

TEST_F(CrateAddServerFlowTest, FirstRunPagesFollowTheServerPage) {
    FakeFirstRunServices fake;
    fake.outputs = {{QStringLiteral("0"), QStringLiteral("Built-in Audio")}};
    fake.mainOutput = QStringLiteral("0");
    std::unique_ptr<QDialog> pDialog(
            crate::createFirstRunDialog(m_pServers.get(), fake.services(), nullptr));
    ASSERT_NE(nullptr, currentFirstRunPage(pDialog.get()));
    EXPECT_QSTRING_EQ(QStringLiteral("CrateFirstRunServer"),
            currentFirstRunPage(pDialog.get())->objectName());

    // "Not now" moves on to the sound page instead of closing
    QSignalSpy rejected(pDialog.get(), &QDialog::rejected);
    firstRunButton(pDialog.get(), "crateCancel")->click();
    EXPECT_EQ(0, rejected.count());
    EXPECT_QSTRING_EQ(QStringLiteral("CrateFirstRunSound"),
            currentFirstRunPage(pDialog.get())->objectName());
    auto* pMeta =
            currentFirstRunPage(pDialog.get())
                    ->findChild<QLabel*>(QStringLiteral("MonoFirstRunStep"));
    ASSERT_NE(nullptr, pMeta);
    EXPECT_QSTRING_EQ(QStringLiteral("Sound"), pMeta->text());

    // Continue keeps the device it already uses, then the music page
    firstRunButton(pDialog.get(), "crateFirstRunContinue")->click();
    EXPECT_TRUE(fake.setOutputs.isEmpty());
    EXPECT_QSTRING_EQ(QStringLiteral("CrateFirstRunMusic"),
            currentFirstRunPage(pDialog.get())->objectName());

    QSignalSpy accepted(pDialog.get(), &QDialog::accepted);
    firstRunButton(pDialog.get(), "crateFirstRunFinish")->click();
    EXPECT_EQ(1, accepted.count());
    EXPECT_TRUE(fake.addedFolders.isEmpty()) << "Local folders are optional";
}

// The pages keep the width of the GU1 mockup (first-run: 560 px with its
// padding), "Connect your Crate" included, and the dialog fits the page it
// shows, not the tallest one
TEST_F(CrateAddServerFlowTest, FirstRunPagesKeepTheMockupWidth) {
    FakeFirstRunServices fake;
    std::unique_ptr<QDialog> pDialog(
            crate::createFirstRunDialog(m_pServers.get(), fake.services(), nullptr));
    const int width = crate::DialogMetrics::installed().px("firstRunWidth");
    ASSERT_GT(width, 0);
    const auto size = [&pDialog] {
        pDialog->layout()->activate();
        return pDialog->size();
    };
    const QSize server = size();
    EXPECT_EQ(width, server.width());

    // Without an output the sound page has its three buttons
    firstRunButton(pDialog.get(), "crateCancel")->click();
    const QSize sound = size();
    EXPECT_EQ(width, sound.width());
    EXPECT_LT(sound.height(), server.height());

    firstRunButton(pDialog.get(), "crateFirstRunContinue")->click();
    const QSize music = size();
    EXPECT_EQ(width, music.width());
    EXPECT_LT(music.height(), server.height());
}

TEST_F(CrateAddServerFlowTest, FirstRunSignInStepKeepsTheMockupWidth) {
    FakeFirstRunServices fake;
    std::unique_ptr<QDialog> pDialog(
            crate::createFirstRunDialog(m_pServers.get(), fake.services(), nullptr));
    const int width = crate::DialogMetrics::installed().px("firstRunWidth");
    pDialog->findChild<QLineEdit*>(QStringLiteral("crateServerAddress"))
            ->setText(QStringLiteral("crate.test"));
    firstRunButton(pDialog.get(), "crateConnect")->click();
    lastSent().pReply->respond(200, kDecksCapabilities);
    pDialog->show();
    pDialog->layout()->activate();

    // The sign-in step has the most actions; none is cut and the dialog
    // keeps the width of the other pages
    EXPECT_EQ(width, pDialog->width());
    for (const char* name : {"crateSignIn",
                 "crateSignInGoogle",
                 "crateSignInApple",
                 "crateCancel"}) {
        QPushButton* pButton = firstRunButton(pDialog.get(), name);
        ASSERT_NE(nullptr, pButton) << name;
        ASSERT_TRUE(pButton->isVisible()) << name;
        EXPECT_GE(pButton->width(), pButton->sizeHint().width()) << name;
    }
    auto* pServer = pDialog->findChild<QWidget*>(QStringLiteral("CrateFirstRunServer"));
    ASSERT_NE(nullptr, pServer);
    auto* pLater = pServer->findChild<QLabel*>(QStringLiteral("MonoFirstRunLater"));
    ASSERT_NE(nullptr, pLater);
    EXPECT_GE(pLater->width(), pLater->sizeHint().width());
}

TEST_F(CrateAddServerFlowTest, FirstRunLocalNetworkStepKeepsTheMockupWidth) {
    FakeFirstRunServices fake;
    std::unique_ptr<QDialog> pDialog(
            crate::createFirstRunDialog(m_pServers.get(), fake.services(), nullptr));
    const int width = crate::DialogMetrics::installed().px("firstRunWidth");
    pDialog->findChild<QLineEdit*>(QStringLiteral("crateServerAddress"))
            ->setText(QStringLiteral("http://192.168.1.10:8585"));
    firstRunButton(pDialog.get(), "crateConnect")->click();
    pDialog->show();
    pDialog->layout()->activate();

    // The longest primary button, with "Not now" and the hint
    EXPECT_EQ(width, pDialog->width());
    for (const char* name : {"crateConnectAnyway", "crateCancel"}) {
        QPushButton* pButton = firstRunButton(pDialog.get(), name);
        ASSERT_NE(nullptr, pButton) << name;
        ASSERT_TRUE(pButton->isVisible()) << name;
        EXPECT_GE(pButton->width(), pButton->sizeHint().width()) << name;
    }
    auto* pLater = pDialog->findChild<QWidget*>(QStringLiteral("CrateFirstRunServer"))
                           ->findChild<QLabel*>(QStringLiteral("MonoFirstRunLater"));
    ASSERT_NE(nullptr, pLater);
    EXPECT_GE(pLater->width(), pLater->sizeHint().width());
}

TEST_F(CrateAddServerFlowTest, FirstRunSoundPageSetsTheMainOutput) {
    FakeFirstRunServices fake;
    fake.outputs = {{QStringLiteral("0"), QStringLiteral("Built-in Audio")},
            {QStringLiteral("1"), QStringLiteral("DJ Controller")}};
    fake.mainOutput = QStringLiteral("0");
    std::unique_ptr<QDialog> pDialog(
            crate::createFirstRunDialog(m_pServers.get(), fake.services(), nullptr));
    firstRunButton(pDialog.get(), "crateCancel")->click();

    auto* pOutputs = currentFirstRunPage(pDialog.get())
                             ->findChild<QComboBox*>(
                                     QStringLiteral("crateFirstRunOutput"));
    ASSERT_NE(nullptr, pOutputs);
    ASSERT_EQ(2, pOutputs->count());
    EXPECT_QSTRING_EQ(QStringLiteral("Built-in Audio"), pOutputs->currentText());
    EXPECT_FALSE(pOutputs->isHidden());
    pOutputs->setCurrentIndex(1);
    firstRunButton(pDialog.get(), "crateFirstRunContinue")->click();
    EXPECT_EQ(QStringList{QStringLiteral("1")}, fake.setOutputs);

    // "More options" opens Preferences on the sound hardware page
    std::unique_ptr<QDialog> pAgain(
            crate::createFirstRunDialog(m_pServers.get(), fake.services(), nullptr));
    firstRunButton(pAgain.get(), "crateCancel")->click();
    firstRunButton(pAgain.get(), "crateFirstRunMore")->click();
    EXPECT_EQ(1, fake.preferences);
}

TEST_F(CrateAddServerFlowTest, FirstRunSoundPageWithoutOutputsOffersToContinue) {
    FakeFirstRunServices fake;
    std::unique_ptr<QDialog> pDialog(
            crate::createFirstRunDialog(m_pServers.get(), fake.services(), nullptr));
    firstRunButton(pDialog.get(), "crateCancel")->click();
    QWidget* pPage = currentFirstRunPage(pDialog.get());
    EXPECT_TRUE(pPage->findChild<QComboBox*>(QStringLiteral("crateFirstRunOutput"))->isHidden());
    auto* pWarning = pPage->findChild<QLabel*>(QStringLiteral("crateError"));
    ASSERT_NE(nullptr, pWarning);
    EXPECT_FALSE(pWarning->isHidden());
    EXPECT_QSTRING_EQ(QStringLiteral("No output device found."), pWarning->text());

    QPushButton* pSearch = firstRunButton(pDialog.get(), "crateFirstRunSearch");
    ASSERT_NE(nullptr, pSearch);
    EXPECT_FALSE(pSearch->isHidden());
    pSearch->click();
    EXPECT_EQ(1, fake.searches);

    QPushButton* pContinue = firstRunButton(pDialog.get(), "crateFirstRunContinue");
    EXPECT_QSTRING_EQ(QStringLiteral("Continue without sound"), pContinue->text());
    pContinue->click();
    EXPECT_QSTRING_EQ(QStringLiteral("CrateFirstRunMusic"),
            currentFirstRunPage(pDialog.get())->objectName());
}

TEST_F(CrateAddServerFlowTest, FirstRunMusicPageAddsTheChosenFolders) {
    FakeFirstRunServices fake;
    fake.chosenFolder = QStringLiteral("/home/dj/Music");
    std::unique_ptr<QDialog> pDialog(
            crate::createFirstRunDialog(m_pServers.get(), fake.services(), nullptr));
    firstRunButton(pDialog.get(), "crateCancel")->click();
    firstRunButton(pDialog.get(), "crateFirstRunContinue")->click();

    firstRunButton(pDialog.get(), "crateFirstRunAddFolder")->click();
    EXPECT_EQ(QStringList{QStringLiteral("/home/dj/Music")}, fake.addedFolders);
    auto* pFolders = currentFirstRunPage(pDialog.get())
                             ->findChild<QLabel*>(
                                     QStringLiteral("crateFirstRunFolders"));
    ASSERT_NE(nullptr, pFolders);
    EXPECT_FALSE(pFolders->isHidden());
    EXPECT_TRUE(pFolders->text().contains(QLatin1String("Music")));

    // A cancelled file dialog adds nothing
    fake.chosenFolder.clear();
    firstRunButton(pDialog.get(), "crateFirstRunAddFolder")->click();
    EXPECT_EQ(1, fake.addedFolders.size());
}

TEST(CrateFirstRunTest, MenuBarIsHiddenWithoutAsking) {
    auto pConfig = UserSettingsPointer(new UserSettings(QString()));
    EXPECT_TRUE(crate::firstRunPending(pConfig));
    crate::decideMenuBar(pConfig);
    EXPECT_EQ(1, pConfig->getValue<int>(ConfigKey("[Config]", "hide_menubar"), 0));
    EXPECT_EQ(0, pConfig->getValue<int>(ConfigKey("[Config]", "show_menubar_hint"), 1));

    // A choice the user made stays
    pConfig->setValue(ConfigKey("[Config]", "hide_menubar"), 0);
    crate::decideMenuBar(pConfig);
    EXPECT_EQ(0, pConfig->getValue<int>(ConfigKey("[Config]", "hide_menubar"), 1));

    crate::markFirstRunOffered(pConfig);
    EXPECT_FALSE(crate::firstRunPending(pConfig));
}

// With OpenGL, Mixxx loads the skin and the dialog styles only after the
// event loop starts, and then shows its own startup dialogs: the first start
// waits for both, or it shows unstyled over the launch image
TEST_F(CrateAddServerFlowTest, FirstRunWaitsForTheSkinAndOtherDialogs) {
    QMainWindow mainWindow;
    mainWindow.setCentralWidget(new LaunchImage(&mainWindow, QString()));
    mainWindow.show();
    EXPECT_FALSE(crate::firstRunCanShow(&mainWindow));

    // The skin replaces the launch image
    mainWindow.setCentralWidget(new QWidget(&mainWindow));
    EXPECT_TRUE(crate::firstRunCanShow(&mainWindow));

    // Another modal dialog, as Mixxx's "No Output Devices"
    QDialog other(&mainWindow);
    other.setWindowModality(Qt::ApplicationModal);
    other.show();
    EXPECT_FALSE(crate::firstRunCanShow(&mainWindow));
    other.close();
    EXPECT_TRUE(crate::firstRunCanShow(&mainWindow));

    // A parent that is no main window has nothing to wait for
    QWidget parent;
    EXPECT_TRUE(crate::firstRunCanShow(&parent));
}

// TEST_GAP: offerFirstRun() shows a modal dialog, so it is checked by hand;
// the tests cover when it is offered and that it waits for the skin.
TEST_F(CrateAddServerFlowTest, FirstRunIsOfferedOnceWhileThereIsNoServer) {
    EXPECT_TRUE(crate::shouldOfferFirstRun(config(), *m_pServers));

    crate::markFirstRunOffered(config());

    EXPECT_FALSE(crate::shouldOfferFirstRun(config(), *m_pServers));
}

TEST_F(CrateAddServerFlowTest, FirstRunIsNotOfferedWithAServer) {
    m_pFlow->setAddress(QStringLiteral("https://crate.test"));
    lastSent().pReply->respond(200, kDecksCapabilities);
    m_pFlow->loginWithPassword(QStringLiteral("dj@crate.test"), QStringLiteral("right"));
    lastSent().pReply->respond(200, kLoginAnswer);

    EXPECT_FALSE(crate::shouldOfferFirstRun(config(), *m_pServers));
}

TEST_F(CrateAddServerFlowTest, AddingTheSameServerTwiceIsRefused) {
    m_pFlow->setAddress(QStringLiteral("crate.test"));
    lastSent().pReply->respond(200, kDecksCapabilities);
    m_pFlow->loginWithPassword(QStringLiteral("dj@crate.test"), QStringLiteral("right"));
    lastSent().pReply->respond(200, kLoginAnswer);
    ASSERT_EQ(Step::Done, m_pFlow->step());
    const qsizetype requests = m_network.sent.size();

    AddServerFlow again(m_pServers.get());
    again.setAddress(QStringLiteral("https://crate.test:443/"));

    EXPECT_EQ(Step::EnterAddress, again.step());
    EXPECT_FALSE(again.error().isEmpty());
    EXPECT_EQ(requests, m_network.sent.size());
    EXPECT_EQ(1, m_pServers->sessions().size());
}

TEST_F(CrateAddServerFlowTest, ServerThatCannotBeSavedIsNotAdded) {
    QSqlQuery drop(dbConnection());
    ASSERT_TRUE(drop.exec(QStringLiteral("DROP TABLE crateserver_servers")));

    m_pFlow->setAddress(QStringLiteral("crate.test"));
    lastSent().pReply->respond(200, kDecksCapabilities);
    m_pFlow->loginWithPassword(QStringLiteral("dj@crate.test"), QStringLiteral("right"));
    lastSent().pReply->respond(200, kLoginAnswer);

    EXPECT_NE(Step::Done, m_pFlow->step());
    EXPECT_FALSE(m_pFlow->error().isEmpty());
    EXPECT_TRUE(m_pServers->sessions().isEmpty());
}

TEST_F(CrateAddServerFlowTest, PageWarnsWhenTheKeychainIsUnavailable) {
    m_store.unavailable = true;
    crate::DlgPrefCrate page(nullptr, m_pServers.get());
    auto* pWarning = page.findChild<QLabel*>(QStringLiteral("crateKeychainWarning"));
    ASSERT_TRUE(pWarning);
    EXPECT_TRUE(pWarning->isHidden());

    page.findChild<QPushButton*>(QStringLiteral("crateAddServer"))->click();
    page.findChild<QLineEdit*>(QStringLiteral("crateServerAddress"))
            ->setText(QStringLiteral("crate.test"));
    page.findChild<QPushButton*>(QStringLiteral("crateConnect"))->click();
    lastSent().pReply->respond(200, kDecksCapabilities);
    page.findChild<QLineEdit*>(QStringLiteral("crateEmail"))
            ->setText(QStringLiteral("dj@crate.test"));
    page.findChild<QLineEdit*>(QStringLiteral("cratePassword"))->setText(QStringLiteral("pw"));
    page.findChild<QPushButton*>(QStringLiteral("crateSignIn"))->click();
    lastSent().pReply->respond(200, kLoginAnswer);

    EXPECT_FALSE(pWarning->isHidden());
}

TEST_F(CrateAddServerFlowTest, ServerTextIsShownAsPlainText) {
    crate::DlgPrefCrate page(nullptr, m_pServers.get());

    for (const char* name : {"crateError",
                 "crateBusy",
                 "crateServerStatus",
                 "crateLocalNetworkWarning"}) {
        auto* pLabel = page.findChild<QLabel*>(QLatin1String(name));
        ASSERT_TRUE(pLabel) << name;
        EXPECT_EQ(Qt::PlainText, pLabel->textFormat()) << name;
    }
}

// The cache section of the page sets the preferences that the audio cache
// follows (plan F4.C-PR4): its limit at once, and design §9's 20 GiB until
// the user chooses another.
TEST_F(CrateAddServerFlowTest, CacheLimitDrivesTheAudioCache) {
    crate::DlgPrefCrate page(nullptr, m_pServers.get());
    crate::CacheSection* pCache = page.cacheSection();
    ASSERT_NE(nullptr, pCache);
    EXPECT_FALSE(pCache->isHidden());
    crate::CratePreferences* pPreferences = m_pServers->preferences();
    EXPECT_EQ(20 * crate::cache::AudioCache::kGiB, pPreferences->cacheLimitBytes());
    // Gigabytes on the slider, from 1 GB up
    EXPECT_EQ(21, pCache->limit()->value());
    EXPECT_EQ(1, pCache->limit()->minimum());
    // Showing the page chose nothing
    EXPECT_TRUE(config()->getValueString(
                                ConfigKey(QStringLiteral("[Crate]"),
                                        QStringLiteral("CacheLimitBytes")))
                    .isEmpty());

    crate::cache::AudioCache* pAudioCache = m_pServers->audioCache();
    ASSERT_NE(nullptr, pAudioCache);
    EXPECT_EQ(20 * crate::cache::AudioCache::kGiB, pAudioCache->limitBytes());
    ASSERT_TRUE(QTest::qWaitFor([&] { return pAudioCache->isLoaded(); }, 5000));

    // Let go at 40 GB: the cache takes it at once and the settings keep it
    pCache->limit()->setValue(40);
    EXPECT_EQ(40'000'000'000, pAudioCache->limitBytes());
    EXPECT_EQ(40'000'000'000, pPreferences->cacheLimitBytes());
    EXPECT_QSTRING_EQ(QStringLiteral("40000000000"),
            config()->getValueString(ConfigKey(
                    QStringLiteral("[Crate]"), QStringLiteral("CacheLimitBytes"))));
    EXPECT_EQ(40'000'000'000, crate::CratePreferences(config()).cacheLimitBytes());
    EXPECT_EQ(QStringLiteral("40 GB"),
            pCache->findChild<QLabel*>(QStringLiteral("CrateCacheLimitValue"))->text());
    // What the cache holds, on the ring
    EXPECT_EQ(QStringLiteral("of 40 GB"),
            pCache->findChild<QLabel*>(QStringLiteral("CrateCacheOf"))->text());
}

// TEST_GAP: "Choose…" opens a modal folder dialog; the test sets the
// preference it sets.
TEST_F(CrateAddServerFlowTest, CacheLocationTakesEffectAtTheNextStart) {
    crate::DlgPrefCrate page(nullptr, m_pServers.get());
    crate::CacheSection* pCache = page.cacheSection();
    crate::cache::AudioCache* pAudioCache = m_pServers->audioCache();
    EXPECT_QSTRING_EQ(QDir::toNativeSeparators(m_cacheDir.path()), pCache->location()->text());
    EXPECT_TRUE(pCache->locationHint()->isHidden());

    QTemporaryDir chosen;
    ASSERT_TRUE(chosen.isValid());
    m_pServers->preferences()->setCacheDirectory(chosen.path());

    // The cache in use stays where it is until the next start
    EXPECT_QSTRING_EQ(m_cacheDir.path(), pAudioCache->directory());
    EXPECT_QSTRING_EQ(QDir::toNativeSeparators(chosen.path()), pCache->location()->text());
    EXPECT_FALSE(pCache->locationHint()->isHidden());
    EXPECT_QSTRING_EQ(QDir::cleanPath(chosen.path()),
            config()->getValueString(
                    ConfigKey(QStringLiteral("[Crate]"), QStringLiteral("CacheDirectory"))));

    // The next start creates the cache there
    CrateServers::Dependencies dependencies;
    dependencies.pConfig = config();
    dependencies.pDbConnectionPool = dbConnectionPooler();
    dependencies.pNetworkAccessManager = &m_network;
    dependencies.pSecretStore = &m_store;
    CrateServers nextStart(dependencies);
    ASSERT_NE(nullptr, nextStart.audioCache());
    EXPECT_QSTRING_EQ(QDir::cleanPath(chosen.path()), nextStart.audioCache()->directory());
}

// Smart Mix Stems (plan ST5.PR2, STEM-D7): the GPU when there is one, the
// model, and whether to separate while a deck plays.
TEST_F(CrateAddServerFlowTest, StemSwitchesSetThePreferences) {
    crate::DlgPrefCrate page(nullptr, m_pServers.get());
    crate::CratePreferences* pPreferences = m_pServers->preferences();
    EXPECT_FALSE(page.stemsSection()->isHidden());
    QCheckBox* pGpu = page.stemsSection()->useGpu();
    QCheckBox* pFine = page.stemsSection()->fineTunedModel();
    QCheckBox* pWhilePlaying = page.stemsSection()->separateWhilePlaying();
    // Hidden until a fine-tuned model is published
    EXPECT_TRUE(pFine->parentWidget()->isHidden());
    EXPECT_FALSE(pWhilePlaying->parentWidget()->isHidden());
    // Defaults: the GPU, htdemucs, paused while a deck plays
    EXPECT_TRUE(pGpu->isChecked());
    EXPECT_FALSE(pFine->isChecked());
    EXPECT_FALSE(pWhilePlaying->isChecked());
    EXPECT_TRUE(pPreferences->stemsOnGpu());
    EXPECT_EQ(QStringLiteral("htdemucs"), pPreferences->stemModel());
    EXPECT_FALSE(pPreferences->separateWhilePlaying());

    QSignalSpy changed(pPreferences, &crate::CratePreferences::stemsChanged);
    pGpu->click();
    pFine->click();
    pWhilePlaying->click();
    EXPECT_EQ(3, changed.size());
    EXPECT_FALSE(pPreferences->stemsOnGpu());
    EXPECT_EQ(QStringLiteral("htdemucs_ft"), pPreferences->stemModel());
    EXPECT_TRUE(pPreferences->separateWhilePlaying());
    const crate::CratePreferences saved(config());
    EXPECT_FALSE(saved.stemsOnGpu());
    EXPECT_EQ(QStringLiteral("htdemucs_ft"), saved.stemModel());
    EXPECT_TRUE(saved.separateWhilePlaying());
    crate::DlgPrefCrate again(nullptr, m_pServers.get());
    EXPECT_TRUE(again.stemsSection()->separateWhilePlaying()->isChecked());

    page.slotResetToDefaults();
    EXPECT_TRUE(pPreferences->stemsOnGpu());
    EXPECT_EQ(QStringLiteral("htdemucs"), pPreferences->stemModel());
    EXPECT_FALSE(pPreferences->separateWhilePlaying());
    EXPECT_FALSE(pWhilePlaying->isChecked());
}

TEST_F(CrateAddServerFlowTest, PrefetchAndAnalysisSwitchesSetThePreferences) {
    crate::DlgPrefCrate page(nullptr, m_pServers.get());
    crate::CratePreferences* pPreferences = m_pServers->preferences();
    QCheckBox* pPrefetch = page.cacheSection()->prefetchAutoDj();
    QCheckBox* pKey = page.analysisSection()->keyFromCrate();
    QCheckBox* pGain = page.analysisSection()->gainFromLufs();
    EXPECT_FALSE(page.analysisSection()->isHidden());
    // Defaults: prefetch on; beats, key and gain from the local analysis
    EXPECT_TRUE(pPrefetch->isChecked());
    EXPECT_FALSE(pKey->isChecked());
    EXPECT_FALSE(pGain->isChecked());
    const crate::analysis::Policy defaults = pPreferences->analysisPolicy();
    EXPECT_FALSE(defaults.crateBeats);
    EXPECT_FALSE(defaults.crateKey);
    EXPECT_FALSE(defaults.gainFromLufs);
    // Prewarm (F5) is on; progressive playback (F4b) is shown, and off
    QCheckBox* pPrewarm = page.cacheSection()->prewarm();
    EXPECT_FALSE(pPrewarm->parentWidget()->isHidden());
    EXPECT_TRUE(pPrewarm->isChecked());
    EXPECT_FALSE(page.cacheSection()->progressivePlayback()->parentWidget()->isHidden());

    QSignalSpy prefetchChanged(pPreferences, &crate::CratePreferences::prefetchAutoDjChanged);
    QSignalSpy policyChanged(pPreferences, &crate::CratePreferences::analysisPolicyChanged);
    pPrefetch->click();
    pPrewarm->click();
    pKey->click();
    pGain->click();

    EXPECT_FALSE(pPreferences->prefetchAutoDj());
    EXPECT_FALSE(pPreferences->prewarmCompatibles());
    ASSERT_EQ(1, prefetchChanged.size());
    EXPECT_EQ(2, policyChanged.size());
    const crate::analysis::Policy policy = pPreferences->analysisPolicy();
    EXPECT_FALSE(policy.crateBeats);
    EXPECT_TRUE(policy.crateKey);
    EXPECT_TRUE(policy.gainFromLufs);
    // Kept in the settings for the next start
    const crate::CratePreferences saved(config());
    EXPECT_FALSE(saved.prefetchAutoDj());
    EXPECT_FALSE(saved.prewarmCompatibles());
    EXPECT_TRUE(saved.keyFromCrate());
    EXPECT_TRUE(saved.gainFromLufs());

    // And a page opened later shows them
    crate::DlgPrefCrate again(nullptr, m_pServers.get());
    EXPECT_FALSE(again.cacheSection()->prefetchAutoDj()->isChecked());
    EXPECT_FALSE(again.cacheSection()->prewarm()->isChecked());
    EXPECT_TRUE(again.analysisSection()->keyFromCrate()->isChecked());

    // Reset to defaults puts everything back
    page.slotResetToDefaults();
    EXPECT_TRUE(pPreferences->prefetchAutoDj());
    EXPECT_TRUE(pPreferences->prewarmCompatibles());
    EXPECT_FALSE(pPreferences->keyFromCrate());
    EXPECT_FALSE(pPreferences->gainFromLufs());
    EXPECT_TRUE(pPrefetch->isChecked());
    EXPECT_FALSE(pKey->isChecked());
}

// Progressive playback (plan F4b.PR3): off by default until gate G3b, and
// the seconds a deck must have downloaded ahead of its play head, 10 by
// default.
TEST_F(CrateAddServerFlowTest, ProgressivePlaybackSwitchSetsThePreference) {
    crate::DlgPrefCrate page(nullptr, m_pServers.get());
    crate::CratePreferences* pPreferences = m_pServers->preferences();
    QCheckBox* pProgressive = page.cacheSection()->progressivePlayback();
    QButtonGroup* pAhead = page.cacheSection()->secondsAhead();
    ASSERT_NE(nullptr, pAhead);
    EXPECT_FALSE(pPreferences->progressivePlayback());
    EXPECT_EQ(10, pPreferences->progressiveSecondsAhead());
    EXPECT_FALSE(pProgressive->isChecked());
    ASSERT_NE(nullptr, pAhead->checkedButton());
    EXPECT_EQ(10, pAhead->checkedId());

    QSignalSpy changed(pPreferences, &crate::CratePreferences::progressivePlaybackChanged);
    QSignalSpy aheadChanged(pPreferences, &crate::CratePreferences::progressiveSecondsAheadChanged);
    pProgressive->click();
    pAhead->button(20)->click();

    EXPECT_TRUE(pPreferences->progressivePlayback());
    EXPECT_EQ(20, pPreferences->progressiveSecondsAhead());
    EXPECT_EQ(1, changed.size());
    EXPECT_EQ(1, aheadChanged.size());
    const crate::CratePreferences saved(config());
    EXPECT_TRUE(saved.progressivePlayback());
    EXPECT_EQ(20, saved.progressiveSecondsAhead());
    crate::DlgPrefCrate again(nullptr, m_pServers.get());
    EXPECT_TRUE(again.cacheSection()->progressivePlayback()->isChecked());
    EXPECT_EQ(20, again.cacheSection()->secondsAhead()->checkedId());

    page.slotResetToDefaults();
    EXPECT_FALSE(pPreferences->progressivePlayback());
    EXPECT_EQ(10, pPreferences->progressiveSecondsAhead());
    EXPECT_FALSE(pProgressive->isChecked());
    EXPECT_EQ(10, pAhead->checkedId());
}

// Keylock during Crate Smart Mix (F6.C-PR3, Diego, 2026-11-15): on by
// default, a switch of the Smart Mix section turns it off, and the rows of
// later plans stay hidden.
TEST_F(CrateAddServerFlowTest, SmartMixKeylockSwitchSetsThePreference) {
    crate::DlgPrefCrate page(nullptr, m_pServers.get());
    crate::CratePreferences* pPreferences = m_pServers->preferences();
    crate::SmartMixSection* pSmartMix = page.smartMixSection();
    EXPECT_FALSE(pSmartMix->isHidden());
    QCheckBox* pKeylock = pSmartMix->keylock();
    EXPECT_FALSE(pKeylock->parentWidget()->isHidden());
    EXPECT_TRUE(pSmartMix->smartMix()->parentWidget()->parentWidget()->isHidden());
    int shownSwitches = 0;
    const QList<QCheckBox*> switches = pSmartMix->findChildren<QCheckBox*>();
    for (const QCheckBox* pSwitch : switches) {
        shownSwitches += pSwitch->parentWidget()->isHidden() ? 0 : 1;
    }
    EXPECT_EQ(1, shownSwitches);
    EXPECT_TRUE(pPreferences->smartMixKeylock());
    EXPECT_TRUE(pKeylock->isChecked());

    QSignalSpy changed(pPreferences, &crate::CratePreferences::smartMixKeylockChanged);
    pKeylock->click();
    ASSERT_EQ(1, changed.size());
    EXPECT_FALSE(changed.first().first().toBool());
    EXPECT_FALSE(pPreferences->smartMixKeylock());
    EXPECT_FALSE(crate::CratePreferences(config()).smartMixKeylock());
    crate::DlgPrefCrate again(nullptr, m_pServers.get());
    EXPECT_FALSE(again.smartMixSection()->keylock()->isChecked());

    page.slotResetToDefaults();
    EXPECT_TRUE(pPreferences->smartMixKeylock());
    EXPECT_TRUE(pKeylock->isChecked());
}

// STEM-G2 (Diego, 2026-12-03): the local refinement adds no stem actions
// unless asked for, even on decks that play their stems
TEST_F(CrateAddServerFlowTest, SmartMixStemActionsAreOffByDefault) {
    crate::CratePreferences preferences(config());
    EXPECT_FALSE(preferences.smartMixStemActions());
    EXPECT_FALSE(preferences.deckTakesStemActions(4));

    preferences.setSmartMixStemActions(true);
    EXPECT_TRUE(crate::CratePreferences(config()).smartMixStemActions());
    EXPECT_TRUE(preferences.deckTakesStemActions(4));
    // Only a deck that plays its stems
    EXPECT_FALSE(preferences.deckTakesStemActions(0));
}

// F9.PR4: the daily check for a new release of Decks, on by default
TEST_F(CrateAddServerFlowTest, UpdateCheckSwitchSetsThePreference) {
    crate::DlgPrefCrate page(nullptr, m_pServers.get());
    crate::CratePreferences* pPreferences = m_pServers->preferences();
    QCheckBox* pUpdates = page.systemSection()->checkForUpdates();
    EXPECT_FALSE(pUpdates->parentWidget()->isHidden());
    EXPECT_TRUE(pPreferences->checkForUpdates());
    EXPECT_TRUE(pUpdates->isChecked());

    QSignalSpy changed(pPreferences, &crate::CratePreferences::checkForUpdatesChanged);
    pUpdates->click();
    ASSERT_EQ(1, changed.size());
    EXPECT_FALSE(pPreferences->checkForUpdates());
    EXPECT_FALSE(crate::CratePreferences(config()).checkForUpdates());
    crate::DlgPrefCrate again(nullptr, m_pServers.get());
    EXPECT_FALSE(again.systemSection()->checkForUpdates()->isChecked());

    page.slotResetToDefaults();
    EXPECT_TRUE(pPreferences->checkForUpdates());
    EXPECT_TRUE(pUpdates->isChecked());
}

// How long a Crate track plays before Decks reports it to the server's
// history (plan F7.C-PR1): 30 s unless the settings file says otherwise.
TEST_F(CrateAddServerFlowTest, HistoryThresholdDefaultsToThirtySeconds) {
    using crate::CratePreferences;
    EXPECT_EQ(30, CratePreferences(nullptr).historyMinimumSeconds());
    EXPECT_EQ(30, CratePreferences(config()).historyMinimumSeconds());
    config()->setValue(ConfigKey("[Crate]", "HistoryMinimumSeconds"), QStringLiteral("45"));
    EXPECT_EQ(45, CratePreferences(config()).historyMinimumSeconds());
    config()->setValue(ConfigKey("[Crate]", "HistoryMinimumSeconds"), QStringLiteral("-3"));
    EXPECT_EQ(0, CratePreferences(config()).historyMinimumSeconds());
    config()->setValue(ConfigKey("[Crate]", "HistoryMinimumSeconds"), QStringLiteral("soon"));
    EXPECT_EQ(30, CratePreferences(config()).historyMinimumSeconds());
}

// The assistant's transition length is a Crate preference: 8 s by default,
// within what the plan request takes (1 s to 12 s) whatever is asked or
// written in the settings file.
TEST_F(CrateAddServerFlowTest, AssistTransitionStaysWithinTheServersLimits) {
    using crate::CratePreferences;
    EXPECT_EQ(8, CratePreferences(nullptr).smartMixAssistTransitionSeconds());
    CratePreferences preferences(config());
    EXPECT_EQ(8, preferences.smartMixAssistTransitionSeconds());
    QSignalSpy changed(&preferences, &CratePreferences::smartMixAssistTransitionChanged);

    preferences.setSmartMixAssistTransitionSeconds(30);
    EXPECT_EQ(12, preferences.smartMixAssistTransitionSeconds());
    preferences.setSmartMixAssistTransitionSeconds(0);
    EXPECT_EQ(1, preferences.smartMixAssistTransitionSeconds());
    preferences.setSmartMixAssistTransitionSeconds(-5);
    ASSERT_EQ(2, changed.size());
    EXPECT_EQ(12, changed.at(0).first().toInt());
    EXPECT_EQ(1, changed.at(1).first().toInt());
    preferences.setSmartMixAssistTransitionSeconds(10);
    EXPECT_EQ(QStringLiteral("10"),
            config()->getValueString(ConfigKey("[Crate]", "SmartMixAssistTransition")));
    EXPECT_EQ(10, CratePreferences(config()).smartMixAssistTransitionSeconds());

    // Edited by hand
    config()->setValue(ConfigKey("[Crate]", "SmartMixAssistTransition"), QStringLiteral("40"));
    EXPECT_EQ(12, preferences.smartMixAssistTransitionSeconds());
    config()->setValue(ConfigKey("[Crate]", "SmartMixAssistTransition"), QStringLiteral("long"));
    EXPECT_EQ(8, preferences.smartMixAssistTransitionSeconds());

    CratePreferences withoutSettings(nullptr);
    withoutSettings.setSmartMixAssistTransitionSeconds(99);
    EXPECT_EQ(12, withoutSettings.smartMixAssistTransitionSeconds());
}

// Preferences · Crate shows the assistant's transition under the (hidden)
// Auto DJ transition, in the same chips: picking one sets the preference,
// and Restore Defaults puts back 8 s.
TEST_F(CrateAddServerFlowTest, AssistTransitionChipsSetThePreference) {
    crate::DlgPrefCrate page(nullptr, m_pServers.get());
    crate::CratePreferences* pPreferences = m_pServers->preferences();
    crate::SmartMixSection* pSmartMix = page.smartMixSection();
    QButtonGroup* pChips = pSmartMix->assistTransition();
    ASSERT_EQ(5, pChips->buttons().size());
    QStringList texts;
    const QList<QAbstractButton*> chips = pChips->buttons();
    for (QAbstractButton* pChip : chips) {
        EXPECT_FALSE(pChip->isHidden());
        EXPECT_FALSE(pChip->parentWidget()->parentWidget()->isHidden());
        EXPECT_EQ(QStringLiteral("CrateChip"), pChip->objectName());
        texts.append(pChip->text());
    }
    EXPECT_EQ(QStringList({QStringLiteral("4 s"),
                      QStringLiteral("6 s"),
                      QStringLiteral("8 s"),
                      QStringLiteral("10 s"),
                      QStringLiteral("12 s")}),
            texts);
    // Labelled as the Auto DJ transition it sits under
    QStringList labels;
    const QList<QLabel*> monoLabels = pSmartMix->findChildren<QLabel*>();
    for (const QLabel* pLabel : monoLabels) {
        if (pLabel->objectName() == QLatin1String("MonoPrefsLabel")) {
            labels.append(pLabel->text());
        }
    }
    EXPECT_TRUE(labels.contains(QStringLiteral("Assistant transition")))
            << labels.join(u',').toStdString();
    EXPECT_EQ(8, pChips->checkedId());

    QSignalSpy changed(pPreferences, &crate::CratePreferences::smartMixAssistTransitionChanged);
    pChips->button(12)->click();
    ASSERT_EQ(1, changed.size());
    EXPECT_EQ(12, changed.first().first().toInt());
    EXPECT_EQ(12, pPreferences->smartMixAssistTransitionSeconds());
    EXPECT_EQ(12, crate::CratePreferences(config()).smartMixAssistTransitionSeconds());
    crate::DlgPrefCrate again(nullptr, m_pServers.get());
    EXPECT_EQ(12, again.smartMixSection()->assistTransition()->checkedId());

    // A length no chip offers checks none
    pPreferences->setSmartMixAssistTransitionSeconds(5);
    crate::DlgPrefCrate edited(nullptr, m_pServers.get());
    EXPECT_EQ(-1, edited.smartMixSection()->assistTransition()->checkedId());

    page.slotResetToDefaults();
    EXPECT_EQ(8, pPreferences->smartMixAssistTransitionSeconds());
    EXPECT_EQ(8, pChips->checkedId());
}

TEST_F(CrateAddServerFlowTest, CacheSectionShowsTheCacheUse) {
    crate::DlgPrefCrate page(nullptr, m_pServers.get());
    auto* pUsage = page.cacheSection()->findChild<QLabel*>(QStringLiteral("CrateCacheCaption"));
    ASSERT_NE(nullptr, pUsage);
    EXPECT_EQ(QStringLiteral("0 tracks · 0 downloading"), pUsage->text());

    // The cache comes once there is a server; the page follows it
    m_pFlow->setAddress(QStringLiteral("https://crate.test"));
    lastSent().pReply->respond(200, kDecksCapabilities);
    m_pFlow->loginWithPassword(QStringLiteral("dj@crate.test"), QStringLiteral("right"));
    lastSent().pReply->respond(200, kLoginAnswer);
    ASSERT_EQ(1, m_pServers->sessions().size());
    const QString serverId = m_pServers->sessions().constFirst()->profile().id;
    crate::cache::AudioCache* pAudioCache = m_pServers->audioCache();
    ASSERT_TRUE(QTest::qWaitFor([&] { return pAudioCache->isLoaded(); }, 5000));
    pAudioCache->ensure(serverId,
            QStringLiteral("0f6b3d9e-5a1c-4e2b-8d7f-1a2b3c4d5e61"),
            crate::cache::Priority::Deck);
    EXPECT_TRUE(QTest::qWaitFor(
            [&] { return pUsage->text() == QStringLiteral("0 tracks · 1 downloading"); },
            5000));
}

/// A hybrid laptop held back by its firmware, as the plan's XPS: Intel and
/// NVIDIA, PL1 at 20 W on AC, the Arc throttled on PL1.
void fakeHybridLaptop(const crate::test::FakeSystemTree& tree) {
    tree.addGpu(QStringLiteral("card0"),
            QStringLiteral("0000:00:02.0"),
            QStringLiteral("0x8086"),
            QStringLiteral("i915"),
            true);
    tree.addGpu(QStringLiteral("card1"),
            QStringLiteral("0000:01:00.0"),
            QStringLiteral("0x10de"),
            QStringLiteral("nvidia"),
            false);
    tree.setI915Clock(QStringLiteral("card0"), 450, 2350, 0);
    tree.setI915Throttle(QStringLiteral("card0"), "pl1", true);
    tree.setRaplPl1("intel-rapl-mmio:0", 20);
    tree.setOnAc(true);
}

QWidget* checkRow(QWidget* pParent, const char* id) {
    const QList<QFrame*> rows = pParent->findChildren<QFrame*>(QStringLiteral("CrateCheckRow"));
    for (QFrame* pRow : rows) {
        if (pRow->property("crateCheck").toString() == QLatin1String(id)) {
            return pRow;
        }
    }
    return nullptr;
}

// The first start checks this computer after the sound page (hybrid laptop
// plan §3, Diego, 2026-11-15) and offers what helps
TEST_F(CrateAddServerFlowTest, FirstRunChecksThisComputer) {
    crate::test::FakeSystemTree tree;
    fakeHybridLaptop(tree);
    FakeFirstRunServices fake;
    fake.outputs = {{QStringLiteral("0"), QStringLiteral("Built-in Audio")}};
    fake.mainOutput = QStringLiteral("0");
    crate::FirstRunServices services = fake.services();
    services.systemProbes = [&tree](const crate::CratePreferences* pPreferences,
                                    const crate::system::PowerHelper*) {
        crate::system::Probes probes;
        probes.root = tree.root();
        probes.durationMs = 300;
        probes.render = [] {
            return crate::system::RenderInfo{
                    true, QStringLiteral("Mesa Intel(R) Arc(TM) Graphics (MTL)"), true};
        };
        probes.display = [] {
            return crate::system::DisplayInfo{true, 3840, 2400, 90};
        };
        probes.discreteGpuPreferred = [pPreferences] {
            return pPreferences->discreteGpu();
        };
        return probes;
    };
    std::unique_ptr<QDialog> pDialog(
            crate::createFirstRunDialog(m_pServers.get(), services, nullptr));
    firstRunButton(pDialog.get(), "crateCancel")->click();
    firstRunButton(pDialog.get(), "crateFirstRunContinue")->click();
    QWidget* pPage = currentFirstRunPage(pDialog.get());
    ASSERT_NE(nullptr, pPage);
    EXPECT_QSTRING_EQ(QStringLiteral("CrateFirstRunSystem"), pPage->objectName());
    EXPECT_QSTRING_EQ(QStringLiteral("System"),
            pPage->findChild<QLabel*>(QStringLiteral("MonoFirstRunStep"))->text());

    // It measures as soon as the page shows
    auto* pCheck = pPage->findChild<crate::system::SystemCheck*>();
    ASSERT_NE(nullptr, pCheck);
    EXPECT_TRUE(pCheck->isRunning());
    auto* pProgress = pPage->findChild<QLabel*>(QStringLiteral("crateSystemCheckProgress"));
    ASSERT_NE(nullptr, pProgress);
    EXPECT_FALSE(pProgress->isHidden());
    EXPECT_TRUE(pProgress->text().startsWith(QLatin1String("Measuring")));
    QSignalSpy finished(pCheck, &crate::system::SystemCheck::finished);
    ASSERT_TRUE(finished.wait(5000));
    EXPECT_TRUE(pProgress->isHidden());
    EXPECT_EQ(6, pPage->findChildren<QFrame*>(QStringLiteral("CrateCheckRow")).size());

    // The integrated GPU falls short: draw with the discrete one
    QWidget* pGraphics = checkRow(pPage, "graphics");
    ASSERT_NE(nullptr, pGraphics);
    auto* pDot = pGraphics->findChild<QLabel*>(QStringLiteral("CrateCheckDot"));
    EXPECT_EQ(QStringLiteral("warning"), pDot->property("crateState").toString());
    auto* pAction = pGraphics->findChild<QPushButton*>(QStringLiteral("crateCheckAction"));
    ASSERT_NE(nullptr, pAction);
    EXPECT_QSTRING_EQ(QStringLiteral("Draw with the discrete GPU"), pAction->text());
    EXPECT_FALSE(m_pServers->preferences()->discreteGpu());
    pAction->click();
    EXPECT_TRUE(m_pServers->preferences()->discreteGpu());
    EXPECT_FALSE(pAction->isEnabled());
    EXPECT_QSTRING_EQ(QStringLiteral("On at the next start"), pAction->text());

    // The power limit offers the helper, but the test has none to install
    QWidget* pPower = checkRow(pPage, "powerLimit");
    ASSERT_NE(nullptr, pPower);
    EXPECT_EQ(nullptr, pPower->findChild<QPushButton*>(QStringLiteral("crateCheckAction")))
            << "No helper offered when it cannot be installed";

    firstRunButton(pDialog.get(), "crateFirstRunSystemContinue")->click();
    EXPECT_QSTRING_EQ(QStringLiteral("CrateFirstRunMusic"),
            currentFirstRunPage(pDialog.get())->objectName());
}

// Preferences · Crate: the discrete GPU switch where there is one, and the
// system check run again, with the helper installed only after confirming
TEST_F(CrateAddServerFlowTest, PreferencesRunTheSystemCheckAgain) {
    crate::test::FakeSystemTree tree;
    crate::test::FakeSystemTree single;
    {
        // One GPU: nothing to switch to
        crate::DlgPrefCrate page(nullptr, m_pServers.get(), single.root());
        ASSERT_NE(nullptr, page.systemSection());
        EXPECT_TRUE(page.systemSection()->discreteGpu()->parentWidget()->isHidden());
    }
    fakeHybridLaptop(tree);
    crate::DlgPrefCrate page(nullptr, m_pServers.get(), tree.root());
    crate::SystemSection* pSection = page.systemSection();
    EXPECT_FALSE(pSection->isHidden());
    QCheckBox* pDiscrete = pSection->discreteGpu();
    EXPECT_FALSE(pDiscrete->parentWidget()->isHidden());
    EXPECT_FALSE(pDiscrete->isChecked());
    pDiscrete->click();
    EXPECT_TRUE(m_pServers->preferences()->discreteGpu());
    page.slotResetToDefaults();
    EXPECT_FALSE(m_pServers->preferences()->discreteGpu()) << "Off by default";
    EXPECT_FALSE(pDiscrete->isChecked());

    // An installer that installs into the fake tree
    QTemporaryDir helperDir;
    ASSERT_TRUE(helperDir.isValid());
    {
        QFile script(helperDir.filePath(QStringLiteral("install.sh")));
        ASSERT_TRUE(script.open(QIODevice::WriteOnly));
        script.write(QStringLiteral(
                "#!/bin/sh\nmkdir -p '%1/etc/systemd/system'\n"
                "touch '%1/etc/systemd/system/crate-power-limit.service'\n")
                        .arg(tree.root())
                        .toUtf8());
        script.close();
        script.setPermissions(script.permissions() | QFile::ExeOwner);
    }
    page.powerHelper()->setDirectory(helperDir.path());
    page.powerHelper()->setProgram(QStringLiteral("/bin/sh"));

    crate::system::SystemCheck* pCheck = page.systemCheck();
    pCheck->setDuration(0);
    QSignalSpy finished(pCheck, &crate::system::SystemCheck::finished);
    pSection->runCheck()->click();
    ASSERT_EQ(1, finished.size());
    QWidget* pPower = checkRow(pSection, "powerLimit");
    ASSERT_NE(nullptr, pPower);
    auto* pInstall = pPower->findChild<QPushButton*>(QStringLiteral("crateCheckAction"));
    ASSERT_NE(nullptr, pInstall);
    EXPECT_TRUE(pInstall->isEnabled());

    // Never silently: it asks first, and Cancel installs nothing
    pInstall->click();
    auto* pConfirm = pPower->findChild<QWidget*>(QStringLiteral("crateHelperConfirm"));
    ASSERT_NE(nullptr, pConfirm);
    pConfirm->findChild<QPushButton*>(QStringLiteral("crateHelperCancel"))->click();
    EXPECT_FALSE(QFileInfo::exists(
            tree.root() + QStringLiteral("/etc/systemd/system/crate-power-limit.service")));

    pPower = checkRow(pSection, "powerLimit");
    ASSERT_NE(nullptr, pPower);
    pPower->findChild<QPushButton*>(QStringLiteral("crateCheckAction"))->click();
    pConfirm = pPower->findChild<QWidget*>(QStringLiteral("crateHelperConfirm"));
    ASSERT_NE(nullptr, pConfirm);
    pConfirm->findChild<QPushButton*>(QStringLiteral("crateHelperInstall"))->click();
    // Installed, the check runs again and no longer offers it
    ASSERT_TRUE(QTest::qWaitFor([&] { return finished.size() == 2; }, 5000));
    EXPECT_TRUE(QFileInfo::exists(
            tree.root() + QStringLiteral("/etc/systemd/system/crate-power-limit.service")));
    pPower = checkRow(pSection, "powerLimit");
    ASSERT_NE(nullptr, pPower);
    EXPECT_EQ(nullptr, pPower->findChild<QPushButton*>(QStringLiteral("crateCheckAction")));
}

/// The GU1 mockup's two servers (preferences-crate): one online with every
/// feature, one offline on the local network without two of them.
QList<crate::ServerRow> mockupServerRows() {
    const QStringList features = {QStringLiteral("library"),
            QStringLiteral("analysis"),
            QStringLiteral("beatmatch"),
            QStringLiteral("bass handoff"),
            QStringLiteral("long beatmatch"),
            QStringLiteral("cues")};
    crate::ServerRow dev;
    dev.id = QStringLiteral("dev");
    dev.name = QStringLiteral("dev.crate.local");
    dev.meta = {QStringLiteral("https://dev.crate.local"),
            QStringLiteral("signed in as diego@crate.local"),
            QStringLiteral("136 512 tracks")};
    dev.state = crate::ServerRow::State::SignedIn;
    crate::ServerRow home;
    home.id = QStringLiteral("home");
    home.name = QStringLiteral("home.crate.lan");
    home.meta = {QStringLiteral("http://192.168.1.20:8585"),
            QStringLiteral("local network, no HTTPS"),
            QStringLiteral("last seen 2 h ago")};
    home.state = crate::ServerRow::State::SignedIn;
    dev.reachability = crate::Reachability::Online;
    home.reachability = crate::Reachability::Offline;
    for (const QString& feature : features) {
        dev.features.append({feature, true});
        home.features.append({feature,
                feature != QLatin1String("long beatmatch") &&
                        feature != QLatin1String("cues")});
    }
    return {dev, home};
}

/// The Crate page in a dialog with Decks' dialog style and the page padding
/// of Preferences (preferenceschrome.cpp), `width` wide.
class StyledCratePage {
  public:
    StyledCratePage(CrateServers* pServers, int width)
            : m_styled(crate::applyApplicationStyle(nullptr, crate::resourcePath())) {
        const crate::DialogMetrics& metrics = crate::DialogMetrics::installed();
        auto* pLayout = new QVBoxLayout(&m_dialog);
        pLayout->setContentsMargins(0, 0, 0, 0);
        pPage = new crate::DlgPrefCrate(&m_dialog, pServers);
        pPage->layout()->setContentsMargins(metrics.px("prefsPagePaddingX"),
                0,
                metrics.px("prefsPagePaddingX"),
                metrics.px("prefsPagePaddingY"));
        pLayout->addWidget(pPage);
        pPage->showServerRows(mockupServerRows());
        m_dialog.resize(width, metrics.px("prefsHeight"));
        m_dialog.show();
        QCoreApplication::processEvents();
        m_dialog.layout()->activate();
    }
    ~StyledCratePage() {
        crate::applyStyles(nullptr, QString(), QString());
    }
    bool styled() const {
        return m_styled;
    }

    crate::DlgPrefCrate* pPage = nullptr;

  private:
    const bool m_styled;
    QDialog m_dialog;
};

/// The width Preferences gives a page at the GU1 mockup's size: the dialog
/// less its navigation and the page's scroll bar.
int mockupPageWidth() {
    const crate::DialogMetrics& metrics = crate::DialogMetrics::installed();
    return metrics.px("prefsWidth") - metrics.px("prefsNavWidth") -
            metrics.px("scrollbarWidth");
}

// V3.PR3: at the mockup's width (1180 px, the same at 1920 x 1080 and at
// 1366 x 768) the Crate page never scrolls sideways and cuts nothing: the
// hints wrap instead of widening it
TEST_F(CrateAddServerFlowTest, CratePageFitsTheMockupWidth) {
    const int width = mockupPageWidth();
    ASSERT_GT(width, 0);
    StyledCratePage styled(m_pServers.get(), width);
    ASSERT_TRUE(styled.styled());
    crate::DlgPrefCrate* pPage = styled.pPage;
    EXPECT_LE(pPage->minimumSizeHint().width(), width);
    EXPECT_EQ(width, pPage->width());
    const QRect pageRect = pPage->rect();
    const QList<QWidget*> widgets = pPage->findChildren<QWidget*>();
    int checked = 0;
    for (QWidget* pWidget : widgets) {
        if (!pWidget->isVisibleTo(pPage) ||
                !(qobject_cast<QPushButton*>(pWidget) || qobject_cast<QCheckBox*>(pWidget) ||
                        qobject_cast<QLabel*>(pWidget))) {
            continue;
        }
        const QRect rect(pWidget->mapTo(pPage, QPoint(0, 0)), pWidget->size());
        EXPECT_TRUE(pageRect.contains(rect))
                << pWidget->objectName().toStdString() << " is cut at x "
                << rect.right() << " of " << pageRect.right();
        if (qobject_cast<QPushButton*>(pWidget)) {
            EXPECT_GE(pWidget->width(), pWidget->sizeHint().width())
                    << pWidget->objectName().toStdString();
        }
        ++checked;
    }
    EXPECT_GT(checked, 40);
}

// V3.PR3: the page has the grammar of the mockups: sections headed by an
// accent MonoLabel over a 1 px rule, no group boxes or framed boxes inside
// them, mono never bold, and red only where something is destroyed
TEST_F(CrateAddServerFlowTest, CratePageHasTheMockupsGrammar) {
    StyledCratePage styled(m_pServers.get(), mockupPageWidth());
    ASSERT_TRUE(styled.styled());
    crate::DlgPrefCrate* pPage = styled.pPage;
    EXPECT_TRUE(pPage->findChildren<QGroupBox*>().isEmpty());

    const QList<crate::PrefsSection*> sections = pPage->findChildren<crate::PrefsSection*>();
    // Servers, Cache, Auto DJ and Smart Mix, Crate analysis, Stems, This
    // computer
    EXPECT_EQ(6, sections.size());
    for (const crate::PrefsSection* pSection : sections) {
        EXPECT_QSTRING_EQ(QStringLiteral("CratePrefsSection"), pSection->objectName());
        EXPECT_EQ(QFrame::NoFrame, pSection->frameShape());
        auto* pHead = qobject_cast<QLabel*>(pSection->layout()->itemAt(0)->widget());
        ASSERT_NE(nullptr, pHead);
        EXPECT_QSTRING_EQ(QStringLiteral("MonoPrefsSection"), pHead->objectName());
        EXPECT_QSTRING_EQ(QStringLiteral("accent"), pHead->property("crateTone").toString());
        // The 1 px rule over the section is its top border
        EXPECT_EQ(crate::DialogMetrics::installed().px("prefsSectionPaddingTop"),
                pSection->layout()->contentsMargins().top());
    }
    const QList<QFrame*> frames = pPage->findChildren<QFrame*>();
    for (const QFrame* pFrame : frames) {
        if (qobject_cast<const QLabel*>(pFrame) ||
                qobject_cast<const QAbstractScrollArea*>(pFrame)) {
            continue;
        }
        EXPECT_EQ(QFrame::NoFrame, pFrame->frameShape()) << pFrame->objectName().toStdString();
    }

    // Mono is never bold
    const QString mono = crate::DialogMetrics::installed().variables().value(
            QStringLiteral("CrateFontMono"));
    ASSERT_FALSE(mono.isEmpty());
    int monoWidgets = 0;
    const QList<QWidget*> widgets = pPage->findChildren<QWidget*>();
    for (QWidget* pWidget : widgets) {
        if (pWidget->font().family() == mono) {
            ++monoWidgets;
            EXPECT_LE(pWidget->font().weight(), QFont::Normal)
                    << pWidget->objectName().toStdString();
        }
    }
    EXPECT_GT(monoWidgets, 20);

    // Buttons: outlined cyan by default, red only to destroy
    const auto variantOf = [pPage](const char* name) {
        auto* pButton = pPage->findChild<QPushButton*>(QLatin1String(name));
        return pButton ? pButton->property("crateButton").toString() : QStringLiteral("none");
    };
    EXPECT_QSTRING_EQ(QStringLiteral("primary"), variantOf("crateAddServer"));
    EXPECT_QSTRING_EQ(QStringLiteral("danger"), variantOf("crateRemoveServer"));
    EXPECT_QSTRING_EQ(QStringLiteral("danger"), variantOf("crateClearCache"));
    EXPECT_QSTRING_EQ(QStringLiteral("ghost"), variantOf("crateChooseCache"));
    const QList<QPushButton*> buttons = pPage->findChildren<QPushButton*>();
    for (const QPushButton* pButton : buttons) {
        if (pButton->property("crateButton").toString() == QLatin1String("danger")) {
            EXPECT_TRUE(pButton->objectName() == QLatin1String("crateRemoveServer") ||
                    pButton->objectName() == QLatin1String("crateClearCache"))
                    << pButton->objectName().toStdString();
        }
    }

    // The servers' chips: cyan when online, amber when offline
    QStringList states;
    const QList<QLabel*> badges = pPage->findChildren<QLabel*>(QStringLiteral("CrateStateBadge"));
    for (const QLabel* pBadge : badges) {
        states.append(pBadge->property("crateState").toString());
    }
    EXPECT_EQ(QStringList({QStringLiteral("online"), QStringLiteral("offline")}), states);
    const QString qss = crate::dialogStyleSheet(crate::resourcePath());
    const crate::DialogMetrics& metrics = crate::DialogMetrics::installed();
    for (const auto& [state, colour] : {std::pair{"online", "CrateAccentHi"},
                 std::pair{"offline", "CrateWarningText"},
                 std::pair{"signedOut", "CrateTextMuted"}}) {
        const QString selector =
                QStringLiteral("#CrateStateBadge[crateState=\"%1\"]").arg(QLatin1String(state));
        const qsizetype at = qss.indexOf(selector);
        ASSERT_GE(at, 0) << state;
        const QString body = qss.mid(at, qss.indexOf(u'}', at) - at);
        EXPECT_TRUE(body.contains(metrics.colour(colour).name(), Qt::CaseInsensitive))
                << state << " " << body.toStdString();
    }
}

// V3.PR3: "Clear cache" asks first in a Crate dialog, with the action named
// and red; Cancel deletes nothing. TEST_GAP: what Clear deletes is
// AudioCache::clear(), tested in audiocache_test.cpp.
TEST_F(CrateAddServerFlowTest, ClearCacheAsksInRedFirst) {
    const crate::Confirmation confirmation = crate::DlgPrefCrate::clearCacheConfirmation();
    EXPECT_TRUE(confirmation.destructive);
    EXPECT_QSTRING_EQ(QStringLiteral("Clear cache"), confirmation.action);

    crate::DlgPrefCrate page(nullptr, m_pServers.get());
    crate::cache::AudioCache* pAudioCache = m_pServers->audioCache();
    ASSERT_NE(nullptr, pAudioCache);
    ASSERT_TRUE(QTest::qWaitFor([&] { return pAudioCache->isLoaded(); }, 5000));
    QString title;
    QString variant;
    bool wasDefault = true;
    bool cancelIsDefault = false;
    QTimer::singleShot(0, &page, [&] {
        auto* pDialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        ASSERT_NE(nullptr, pDialog);
        title = pDialog->findChild<QLabel*>(QStringLiteral("CrateDialogHeading"))->text();
        auto* pConfirm = pDialog->findChild<QPushButton*>(QStringLiteral("crateConfirm"));
        ASSERT_NE(nullptr, pConfirm);
        variant = pConfirm->property("crateButton").toString();
        wasDefault = pConfirm->isDefault();
        auto* pCancel = pDialog->findChild<QPushButton*>(QStringLiteral("crateCancel"));
        cancelIsDefault = pCancel->isDefault();
        pCancel->click();
    });
    page.cacheSection()->clear()->click();
    EXPECT_QSTRING_EQ(QStringLiteral("Clear the cache?"), title);
    EXPECT_QSTRING_EQ(QStringLiteral("danger"), variant);
    EXPECT_FALSE(wasDefault);
    EXPECT_TRUE(cancelIsDefault);
    EXPECT_EQ(nullptr, QApplication::activeModalWidget());
}

// "Sign out and remove" asks first (Diego, 2026-11-19): red, Cancel the
// default, and it says that the server's cached tracks and offline sets stay
// (CrateServers::removeServer() leaves the audio cache alone)
TEST_F(CrateAddServerFlowTest, RemovingAServerAsksInRedFirst) {
    const crate::Confirmation confirmation =
            crate::DlgPrefCrate::removeServerConfirmation(QStringLiteral("crate.test"));
    EXPECT_TRUE(confirmation.destructive);
    EXPECT_QSTRING_EQ(QStringLiteral("Remove crate.test?"), confirmation.title);
    EXPECT_QSTRING_EQ(QStringLiteral("Sign out and remove"), confirmation.action);
    EXPECT_TRUE(confirmation.text.contains(QStringLiteral("crate.test")));
    EXPECT_TRUE(confirmation.text.contains(QStringLiteral("cached tracks and offline sets stay")));

    m_pFlow->setAddress(QStringLiteral("https://crate.test"));
    lastSent().pReply->respond(200, kDecksCapabilities);
    m_pFlow->loginWithPassword(QStringLiteral("dj@crate.test"), QStringLiteral("right"));
    lastSent().pReply->respond(200, kLoginAnswer);
    ASSERT_EQ(1, crate::serverRows(*m_pServers).size());
    crate::DlgPrefCrate page(nullptr, m_pServers.get());

    // Answers the confirmation with `button` once it shows, and keeps what
    // it showed
    struct Shown {
        QString title;
        QString action;
        bool cancelIsDefault = false;
    };
    const auto answer = [&page](const char* button, Shown* pShown) {
        QTimer::singleShot(0, &page, [button, pShown] {
            auto* pDialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!pDialog) {
                ADD_FAILURE() << "No confirmation";
                return;
            }
            pShown->title =
                    pDialog->findChild<QLabel*>(QStringLiteral("CrateDialogHeading"))->text();
            auto* pConfirm = pDialog->findChild<QPushButton*>(QStringLiteral("crateConfirm"));
            pShown->action = pConfirm->property("crateButton").toString();
            pShown->cancelIsDefault =
                    pDialog->findChild<QPushButton*>(QStringLiteral("crateCancel"))->isDefault();
            pDialog->findChild<QPushButton*>(QLatin1String(button))->click();
        });
    };
    const auto removeButton = [&page] {
        return page.findChild<QPushButton*>(QStringLiteral("crateRemoveServer"));
    };
    ASSERT_NE(nullptr, removeButton());

    Shown shown;
    answer("crateCancel", &shown);
    removeButton()->click();
    EXPECT_QSTRING_EQ(QStringLiteral("Remove crate.test?"), shown.title);
    EXPECT_QSTRING_EQ(QStringLiteral("danger"), shown.action);
    EXPECT_TRUE(shown.cancelIsDefault);
    EXPECT_EQ(1, crate::serverRows(*m_pServers).size()) << "Cancel removes nothing";

    answer("crateConfirm", &shown);
    removeButton()->click();
    EXPECT_TRUE(crate::serverRows(*m_pServers).isEmpty());
    EXPECT_TRUE(crate::db::loadServerProfiles(dbConnection()).isEmpty());
}

} // namespace
