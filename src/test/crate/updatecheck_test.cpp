#include "crate/update/updatecheck.h"

#include <gtest/gtest.h>

#include <QDateTime>
#include <QDialog>
#include <QLabel>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>
#include <QWidget>
#include <memory>

#include "crate/cratepreferences.h"
#include "crate/ui/cratefirstrun.h"
#include "crate/ui/dialogs/cratedialog.h"
#include "crate/ui/updatenotice.h"
#include "preferences/usersettings.h"
#include "test/crate/fakecratenetwork.h"

namespace {

using crate::update::Release;
using crate::update::UpdateChecker;

const QByteArray kRelease020 = QByteArrayLiteral(R"({
    "tag_name": "decks-v0.2.0",
    "name": "Decks 0.2.0",
    "html_url": "https://github.com/thecrateapp/crate-decks/releases/tag/decks-v0.2.0",
    "draft": false,
    "prerelease": false
})");

const QDateTime kNow =
        QDateTime::fromString(QStringLiteral("2026-12-01T10:00:00Z"), Qt::ISODate);

TEST(CrateUpdateVersionTest, ComparesTheReleaseTagWithTheBuild) {
    struct Case {
        const char* tag;
        const char* build;
        bool newer;
    };
    const Case cases[] = {
            {"decks-v0.2.0", "0.1.0", true},
            {"decks-v0.1.0", "0.1.0", false},
            {"decks-v0.1.0", "0.2.0", false},
            {"decks-v0.10.0", "0.9.0", true},
            // A build without a tag comes before the version it will be
            {"decks-v0.1.0", "0.1.0-dev+g8163abc", true},
            {"decks-v0.1.0", "0.1.0-dev+g8163abc-modified", true},
            {"decks-v0.1.0", "0.1.0-unknown", true},
            {"decks-v0.1.0", "0.2.0-dev+g8163abc", false},
            // Commits after a tag come after it
            {"decks-v0.1.0", "0.1.0-5-g8163abc", false},
            {"decks-v0.1.1", "0.1.0-5-g8163abc", true},
            // Only Decks' own tags, with three numbers
            {"v0.2.0", "0.1.0", false},
            {"2.6.0", "0.1.0", false},
            {"decks-v0.2", "0.1.0", false},
            {"decks-v0.2.0-rc1", "0.1.0", false},
            {"", "0.1.0", false},
    };
    for (const Case& c : cases) {
        SCOPED_TRACE(std::string(c.tag) + " vs " + c.build);
        EXPECT_EQ(c.newer,
                crate::update::isNewer(QString::fromUtf8(c.tag), QString::fromUtf8(c.build)));
    }
}

TEST(CrateUpdateVersionTest, ReadsTheLatestRelease) {
    const Release release = crate::update::parseLatestRelease(kRelease020);
    ASSERT_TRUE(release.isValid());
    EXPECT_EQ(QStringLiteral("decks-v0.2.0"), release.tag);
    EXPECT_EQ(QStringLiteral("0.2.0"), release.version());
    EXPECT_EQ(QUrl(QStringLiteral(
                      "https://github.com/thecrateapp/crate-decks/releases/tag/decks-v0.2.0")),
            release.page);
}

TEST(CrateUpdateVersionTest, IgnoresWhatIsNotAPublishedDecksRelease) {
    EXPECT_FALSE(crate::update::parseLatestRelease(QByteArrayLiteral("not json")).isValid());
    EXPECT_FALSE(crate::update::parseLatestRelease(QByteArrayLiteral("[]")).isValid());
    QByteArray draft = kRelease020;
    draft.replace("\"draft\": false", "\"draft\": true");
    EXPECT_FALSE(crate::update::parseLatestRelease(draft).isValid());
    QByteArray prerelease = kRelease020;
    prerelease.replace("\"prerelease\": false", "\"prerelease\": true");
    EXPECT_FALSE(crate::update::parseLatestRelease(prerelease).isValid());
    QByteArray otherTag = kRelease020;
    otherTag.replace("decks-v0.2.0\",\n    \"name", "2.6.0\",\n    \"name");
    EXPECT_FALSE(crate::update::parseLatestRelease(otherTag).isValid());
}

TEST(CrateUpdateVersionTest, OnlyOpensPagesOfDecksReleases) {
    // The page comes from the network: anything but a release page of the
    // repository becomes the repository's releases page
    QByteArray elsewhere = kRelease020;
    elsewhere.replace("https://github.com/thecrateapp/crate-decks/releases/tag/decks-v0.2.0",
            "https://example.com/decks");
    EXPECT_EQ(QUrl(QStringLiteral("https://github.com/thecrateapp/crate-decks/releases")),
            crate::update::parseLatestRelease(elsewhere).page);
    QByteArray plainHttp = kRelease020;
    plainHttp.replace("https://github.com", "http://github.com");
    EXPECT_EQ(QUrl(QStringLiteral("https://github.com/thecrateapp/crate-decks/releases")),
            crate::update::parseLatestRelease(plainHttp).page);
}

TEST(CrateUpdateVersionTest, ChecksAtMostOnceADay) {
    using crate::update::isDue;
    EXPECT_TRUE(isDue(QDateTime(), kNow));
    EXPECT_FALSE(isDue(kNow.addSecs(-60), kNow));
    EXPECT_FALSE(isDue(kNow.addSecs(-23 * 3600), kNow));
    EXPECT_TRUE(isDue(kNow.addSecs(-24 * 3600), kNow));
    // A clock set back does not stop the checks for good
    EXPECT_TRUE(isDue(kNow.addDays(3), kNow));
}

class CrateUpdateCheckerTest : public testing::Test {
  protected:
    void SetUp() override {
        ASSERT_TRUE(m_settingsDir.isValid());
        m_pConfig = UserSettingsPointer(
                new UserSettings(m_settingsDir.filePath(QStringLiteral("crate-decks.cfg"))));
    }

    std::unique_ptr<UpdateChecker> makeChecker(const QString& buildVersion = QStringLiteral(
                                                       "0.1.0")) {
        return std::make_unique<UpdateChecker>(m_pConfig,
                &m_network,
                buildVersion,
                [this] { return m_now; });
    }

    QTemporaryDir m_settingsDir;
    UserSettingsPointer m_pConfig;
    crate::test::FakeNetworkAccessManager m_network;
    QDateTime m_now = kNow;
};

TEST_F(CrateUpdateCheckerTest, AsksGitHubForTheLatestRelease) {
    auto pChecker = makeChecker();

    EXPECT_TRUE(pChecker->checkIfDue());

    ASSERT_EQ(1, m_network.sent.size());
    const QNetworkRequest& request = m_network.last().request;
    EXPECT_EQ(QNetworkAccessManager::GetOperation, m_network.last().operation);
    EXPECT_EQ(QUrl(QStringLiteral(
                      "https://api.github.com/repos/thecrateapp/crate-decks/releases/latest")),
            request.url());
    EXPECT_EQ(QByteArrayLiteral("application/vnd.github+json"), request.rawHeader("Accept"));
    // A generic client name: nothing about the user
    EXPECT_EQ(QByteArrayLiteral("Decks/0.1.0"), request.rawHeader("User-Agent"));
    EXPECT_FALSE(request.hasRawHeader("Authorization"));
    EXPECT_GT(request.transferTimeout(), 0);
}

TEST_F(CrateUpdateCheckerTest, ChecksAgainOnlyAfterADay) {
    makeChecker()->checkIfDue();
    ASSERT_EQ(1, m_network.sent.size());
    m_network.last().pReply->respond(404);

    // Another start the same day
    m_now = kNow.addSecs(3 * 3600);
    EXPECT_FALSE(makeChecker()->checkIfDue());
    EXPECT_EQ(1, m_network.sent.size());

    m_now = kNow.addSecs(25 * 3600);
    EXPECT_TRUE(makeChecker()->checkIfDue());
    EXPECT_EQ(2, m_network.sent.size());
}

TEST_F(CrateUpdateCheckerTest, CanBeTurnedOff) {
    crate::CratePreferences preferences(m_pConfig);
    EXPECT_TRUE(preferences.checkForUpdates());
    preferences.setCheckForUpdates(false);

    EXPECT_FALSE(makeChecker()->checkIfDue());
    EXPECT_TRUE(m_network.sent.isEmpty());
}

TEST_F(CrateUpdateCheckerTest, TellsOfANewerRelease) {
    auto pChecker = makeChecker();
    QSignalSpy available(pChecker.get(), &UpdateChecker::updateAvailable);
    QSignalSpy finished(pChecker.get(), &UpdateChecker::finished);
    pChecker->checkIfDue();

    m_network.last().pReply->respond(200, kRelease020);

    ASSERT_EQ(1, available.size());
    const auto release = available.first().first().value<Release>();
    EXPECT_EQ(QStringLiteral("0.2.0"), release.version());
    EXPECT_EQ(1, finished.size());
}

TEST_F(CrateUpdateCheckerTest, SaysNothingWhenTheBuildIsUpToDate) {
    auto pChecker = makeChecker(QStringLiteral("0.2.0"));
    QSignalSpy available(pChecker.get(), &UpdateChecker::updateAvailable);
    QSignalSpy finished(pChecker.get(), &UpdateChecker::finished);
    pChecker->checkIfDue();

    m_network.last().pReply->respond(200, kRelease020);

    EXPECT_TRUE(available.isEmpty());
    EXPECT_EQ(1, finished.size());
}

TEST_F(CrateUpdateCheckerTest, StaysQuietWithoutARelease) {
    // 404: the repository has no release yet; 403: rate limited; and the
    // network may be down. None of them is the user's business.
    for (int status : {404, 403, 500, 0}) {
        SCOPED_TRACE(status);
        m_now = m_now.addDays(2);
        auto pChecker = makeChecker();
        QSignalSpy available(pChecker.get(), &UpdateChecker::updateAvailable);
        QSignalSpy finished(pChecker.get(), &UpdateChecker::finished);
        ASSERT_TRUE(pChecker->checkIfDue());

        if (status == 0) {
            m_network.last().pReply->failNetwork();
        } else {
            m_network.last().pReply->respond(status, QByteArrayLiteral("{\"message\":\"x\"}"));
        }

        EXPECT_TRUE(available.isEmpty());
        EXPECT_EQ(1, finished.size());
    }
}

TEST_F(CrateUpdateCheckerTest, NoticeOpensTheReleasePage) {
    QWidget mainWindow;
    QUrl opened;
    const Release release = crate::update::parseLatestRelease(kRelease020);
    crate::CrateDialog* pNotice = crate::createUpdateNotice(
            release,
            QStringLiteral("0.1.0-dev+g8163abc"),
            [&opened](const QUrl& url) { opened = url; },
            &mainWindow);
    ASSERT_NE(nullptr, pNotice);
    // A notice, not a question that blocks the decks
    EXPECT_FALSE(pNotice->isModal());
    EXPECT_EQ(crate::CrateDialog::Size::Compact, pNotice->size());

    bool namesVersions = false;
    const QList<QLabel*> labels = pNotice->findChildren<QLabel*>();
    for (const QLabel* pLabel : labels) {
        namesVersions = namesVersions || pLabel->text().contains(QStringLiteral("0.2.0"));
    }
    EXPECT_TRUE(namesVersions);

    auto* pOpen = pNotice->findChild<QPushButton*>(QStringLiteral("crateUpdateOpen"));
    auto* pLater = pNotice->findChild<QPushButton*>(QStringLiteral("crateUpdateLater"));
    ASSERT_NE(nullptr, pOpen);
    ASSERT_NE(nullptr, pLater);
    pOpen->click();
    EXPECT_EQ(release.page, opened);
    EXPECT_EQ(QDialog::Accepted, pNotice->result());
}

TEST_F(CrateUpdateCheckerTest, StartLeavesTheFirstStartAlone) {
    QWidget mainWindow;
    ASSERT_TRUE(crate::firstRunPending(m_pConfig));

    EXPECT_EQ(nullptr,
            crate::startUpdateCheck(
                    m_pConfig, &mainWindow, &m_network, QStringLiteral("0.1.0"), {}));
    EXPECT_TRUE(m_network.sent.isEmpty());
}

TEST_F(CrateUpdateCheckerTest, StartShowsTheNoticeOverTheMainWindow) {
    QWidget mainWindow;
    crate::markFirstRunOffered(m_pConfig);
    UpdateChecker* pChecker = crate::startUpdateCheck(m_pConfig,
            &mainWindow,
            &m_network,
            QStringLiteral("0.1.0"),
            [](const QUrl&) {});
    ASSERT_NE(nullptr, pChecker);
    ASSERT_EQ(1, m_network.sent.size());

    m_network.last().pReply->respond(200, kRelease020);

    auto* pNotice = mainWindow.findChild<crate::CrateDialog*>(QStringLiteral("crateUpdateNotice"));
    ASSERT_NE(nullptr, pNotice);
    EXPECT_TRUE(pNotice->isVisible());
}

} // namespace
