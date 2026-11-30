#include "crate/update/updatecheck.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QVersionNumber>

#include "crate/cratepreferences.h"
#include "moc_updatecheck.cpp"
#include "util/logger.h"

namespace crate::update {

namespace {

const mixxx::Logger kLogger("CrateUpdateCheck");

const QString kGroup = QStringLiteral("[Crate]");
const QString kLastCheckItem = QStringLiteral("UpdateCheckLast");
constexpr qint64 kCheckIntervalSecs = 24 * 3600;
// In milliseconds: Qt 6.4 (Ubuntu 24.04) has no std::chrono overload
constexpr int kTransferTimeoutMs = 15000;

/// "decks-v0.2.0", and nothing else
const QRegularExpression kTagPattern(QStringLiteral("^decks-v(\\d+)\\.(\\d+)\\.(\\d+)$"));
/// The version at the start of crate::buildVersion(), and what follows it
const QRegularExpression kBuildPattern(QStringLiteral("^(\\d+)\\.(\\d+)\\.(\\d+)(.*)$"));
/// What follows the version of a build from no tag: "-dev+g<hash>",
/// "-unknown", maybe with "-modified"
const QRegularExpression kBeforeReleasePattern(QStringLiteral("^-(dev\\+g|unknown)"));

QVersionNumber tagVersion(const QString& tag) {
    const QRegularExpressionMatch match = kTagPattern.match(tag);
    if (!match.hasMatch()) {
        return {};
    }
    return QVersionNumber(
            {match.captured(1).toInt(), match.captured(2).toInt(), match.captured(3).toInt()});
}

/// Only https pages under the repository's releases
bool isReleasePage(const QUrl& url) {
    return url.isValid() && url.scheme() == QLatin1String("https") &&
            url.host() == QLatin1String("github.com") && url.port(-1) == -1 &&
            url.userInfo().isEmpty() &&
            url.path().startsWith(QStringLiteral("/thecrateapp/crate-decks/releases/"));
}

ConfigKey lastCheckKey() {
    return ConfigKey(kGroup, kLastCheckItem);
}

} // namespace

QString Release::version() const {
    return tagVersion(tag).toString();
}

bool isNewer(const QString& tag, const QString& buildVersion) {
    const QVersionNumber release = tagVersion(tag);
    if (release.isNull()) {
        return false;
    }
    const QRegularExpressionMatch match = kBuildPattern.match(buildVersion);
    if (!match.hasMatch()) {
        // A build that names no version: any release is newer
        return true;
    }
    const QVersionNumber build(
            {match.captured(1).toInt(), match.captured(2).toInt(), match.captured(3).toInt()});
    const int order = QVersionNumber::compare(release, build);
    if (order != 0) {
        return order > 0;
    }
    // The same version: newer only for a build made before its tag
    return kBeforeReleasePattern.match(match.captured(4)).hasMatch();
}

Release parseLatestRelease(const QByteArray& json) {
    const QJsonDocument document = QJsonDocument::fromJson(json);
    if (!document.isObject()) {
        return {};
    }
    const QJsonObject object = document.object();
    if (object.value(QStringLiteral("draft")).toBool() ||
            object.value(QStringLiteral("prerelease")).toBool()) {
        return {};
    }
    const QString tag = object.value(QStringLiteral("tag_name")).toString();
    if (tagVersion(tag).isNull()) {
        return {};
    }
    const QUrl page(object.value(QStringLiteral("html_url")).toString());
    return {tag, isReleasePage(page) ? page : QUrl(QString::fromUtf8(kReleasesPageUrl))};
}

bool isDue(const QDateTime& lastCheck, const QDateTime& now) {
    if (!lastCheck.isValid()) {
        return true;
    }
    const qint64 elapsed = lastCheck.secsTo(now);
    return elapsed < 0 || elapsed >= kCheckIntervalSecs;
}

UpdateChecker::UpdateChecker(UserSettingsPointer pConfig,
        QNetworkAccessManager* pNetwork,
        QString buildVersion,
        Clock clock,
        QObject* pParent)
        : QObject(pParent),
          m_pConfig(std::move(pConfig)),
          m_pNetwork(pNetwork),
          m_buildVersion(std::move(buildVersion)),
          m_clock(clock ? std::move(clock) : [] { return QDateTime::currentDateTimeUtc(); }) {
}

UpdateChecker::~UpdateChecker() {
    if (m_pReply) {
        m_pReply->disconnect(this);
        m_pReply->abort();
        m_pReply->deleteLater();
    }
}

bool UpdateChecker::checkIfDue() {
    if (!m_pConfig || !m_pNetwork || m_pReply ||
            !CratePreferences(m_pConfig).checkForUpdates()) {
        return false;
    }
    const QDateTime now = m_clock();
    const QDateTime lastCheck = QDateTime::fromString(
            m_pConfig->getValueString(lastCheckKey()), Qt::ISODate);
    if (!isDue(lastCheck, now)) {
        return false;
    }
    // Kept when the request is sent, so that a failed check does not
    // repeat at every start of the day either
    m_pConfig->setValue(lastCheckKey(), now.toUTC().toString(Qt::ISODate));

    QNetworkRequest request(QUrl(QString::fromUtf8(kLatestReleaseUrl)));
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
    // GitHub asks for a User-Agent: the application's name and version only
    request.setRawHeader("User-Agent", QByteArrayLiteral("Decks/") + m_buildVersion.toUtf8());
    request.setTransferTimeout(kTransferTimeoutMs);
    m_pReply = m_pNetwork->get(request);
    connect(m_pReply, &QNetworkReply::finished, this, &UpdateChecker::onFinished);
    return true;
}

void UpdateChecker::onFinished() {
    QNetworkReply* pReply = m_pReply;
    m_pReply = nullptr;
    if (!pReply) {
        return;
    }
    pReply->deleteLater();
    const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 200 && pReply->error() == QNetworkReply::NoError) {
        const Release release = parseLatestRelease(pReply->readAll());
        if (!release.isValid()) {
            kLogger.info() << "The latest release is not a published Decks release";
        } else if (isNewer(release.tag, m_buildVersion)) {
            kLogger.info() << "Decks" << release.version() << "is available; this is"
                           << m_buildVersion;
            emit updateAvailable(release);
        } else {
            kLogger.debug() << "Decks" << m_buildVersion << "is up to date with"
                            << release.tag;
        }
    } else if (status == 404) {
        kLogger.debug() << "Decks has no published release yet";
    } else {
        kLogger.info() << "Could not check for a new release:" << status
                       << pReply->errorString();
    }
    emit finished();
}

} // namespace crate::update
