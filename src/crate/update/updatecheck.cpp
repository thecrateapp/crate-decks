#include "crate/update/updatecheck.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QStringList>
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

/// "decks-v0.2.0" or "decks-v1.0.0-beta", and nothing else
const QRegularExpression kTagPattern(QStringLiteral(
        "^decks-v(\\d+)\\.(\\d+)\\.(\\d+)(?:-([0-9A-Za-z]+(?:\\.[0-9A-Za-z]+)*))?$"));
/// crate::buildVersion(): the version, its prerelease name if any (never
/// "dev" nor "unknown", which mark a build without a tag), and what follows
const QRegularExpression kBuildPattern(
        QStringLiteral("^(\\d+)\\.(\\d+)\\.(\\d+)(?:-(?!dev\\+|unknown)([A-Za-"
                       "z][0-9A-Za-z]*(?:\\.[0-9A-Za-z]+)*))?(.*)$"));
/// What follows the version of a build from no tag: "-dev+g<hash>",
/// "-unknown", maybe with "-modified"
const QRegularExpression kBeforeReleasePattern(QStringLiteral("^-(dev\\+g|unknown)"));

/// A version as SemVer orders it: X.Y.Z and the prerelease identifiers
struct Version {
    QVersionNumber number;
    QStringList prerelease;

    bool isNull() const {
        return number.isNull();
    }
};

Version tagVersion(const QString& tag) {
    const QRegularExpressionMatch match = kTagPattern.match(tag);
    if (!match.hasMatch()) {
        return {};
    }
    return {QVersionNumber({match.captured(1).toInt(),
                    match.captured(2).toInt(),
                    match.captured(3).toInt()}),
            match.captured(4).isEmpty() ? QStringList()
                                        : match.captured(4).split(QLatin1Char('.'))};
}

/// SemVer's order of two prerelease identifiers: numbers by value and
/// before names, names in ASCII order
int compareIdentifier(const QString& first, const QString& second) {
    bool firstIsNumeric = false;
    bool secondIsNumeric = false;
    const qulonglong firstValue = first.toULongLong(&firstIsNumeric);
    const qulonglong secondValue = second.toULongLong(&secondIsNumeric);
    if (firstIsNumeric && secondIsNumeric) {
        return firstValue < secondValue ? -1 : (firstValue > secondValue ? 1 : 0);
    }
    if (firstIsNumeric != secondIsNumeric) {
        return firstIsNumeric ? -1 : 1;
    }
    const int order = first.compare(second, Qt::CaseSensitive);
    return order < 0 ? -1 : (order > 0 ? 1 : 0);
}

/// SemVer's order: a prerelease comes before its version
int compareVersions(const Version& a, const Version& b) {
    const int order = QVersionNumber::compare(a.number, b.number);
    if (order != 0) {
        return order < 0 ? -1 : 1;
    }
    if (a.prerelease.isEmpty() || b.prerelease.isEmpty()) {
        return a.prerelease.isEmpty() == b.prerelease.isEmpty() ? 0
                                                                : (a.prerelease.isEmpty() ? 1 : -1);
    }
    for (qsizetype i = 0; i < a.prerelease.size() && i < b.prerelease.size(); ++i) {
        const int identifierOrder = compareIdentifier(a.prerelease.at(i), b.prerelease.at(i));
        if (identifierOrder != 0) {
            return identifierOrder;
        }
    }
    const qsizetype sizes = a.prerelease.size() - b.prerelease.size();
    return sizes < 0 ? -1 : (sizes > 0 ? 1 : 0);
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
    return tagVersion(tag).isNull() ? QString() : tag.mid(QStringLiteral("decks-v").size());
}

bool isNewer(const QString& tag, const QString& buildVersion) {
    const Version release = tagVersion(tag);
    if (release.isNull()) {
        return false;
    }
    const QRegularExpressionMatch match = kBuildPattern.match(buildVersion);
    if (!match.hasMatch()) {
        // A build that names no version: any release is newer
        return true;
    }
    const Version build{QVersionNumber({match.captured(1).toInt(),
                                match.captured(2).toInt(),
                                match.captured(3).toInt()}),
            match.captured(4).isEmpty() ? QStringList()
                                        : match.captured(4).split(QLatin1Char('.'))};
    const int order = compareVersions(release, build);
    if (order != 0) {
        return order > 0;
    }
    // The same version: newer only for a build made before its tag
    return kBeforeReleasePattern.match(match.captured(5)).hasMatch();
}

bool isPrereleaseBuild(const QString& buildVersion) {
    const QRegularExpressionMatch match = kBuildPattern.match(buildVersion);
    return match.hasMatch() && !match.captured(4).isEmpty();
}

Release parseNewestRelease(const QByteArray& json, bool includePrereleases) {
    const QJsonDocument document = QJsonDocument::fromJson(json);
    if (!document.isArray()) {
        return {};
    }
    Release newest;
    Version newestVersion;
    const QJsonArray releases = document.array();
    for (const QJsonValue& value : releases) {
        const QJsonObject object = value.toObject();
        if (object.value(QStringLiteral("draft")).toBool()) {
            continue;
        }
        const QString tag = object.value(QStringLiteral("tag_name")).toString();
        const Version version = tagVersion(tag);
        if (version.isNull()) {
            continue;
        }
        const bool prerelease = object.value(QStringLiteral("prerelease")).toBool() ||
                !version.prerelease.isEmpty();
        if (prerelease && !includePrereleases) {
            continue;
        }
        if (!newestVersion.isNull() && compareVersions(version, newestVersion) <= 0) {
            continue;
        }
        const QUrl page(object.value(QStringLiteral("html_url")).toString());
        newest = {tag, isReleasePage(page) ? page : QUrl(QString::fromUtf8(kReleasesPageUrl))};
        newestVersion = version;
    }
    return newest;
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

    QNetworkRequest request(QUrl(QString::fromUtf8(kReleasesUrl)));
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
        const Release release =
                parseNewestRelease(pReply->readAll(), isPrereleaseBuild(m_buildVersion));
        if (!release.isValid()) {
            kLogger.debug() << "No published Decks release for this build yet";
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
