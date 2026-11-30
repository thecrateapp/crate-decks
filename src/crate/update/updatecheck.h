#pragma once

#include <QDateTime>
#include <QMetaType>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <functional>

#include "preferences/usersettings.h"

class QNetworkAccessManager;
class QNetworkReply;

namespace crate::update {

// The check for a new release of Decks (plan F9.PR4). At start, at most
// once a day and only while the preference is on, Decks asks GitHub for the
// latest release of its repository and, if it is newer than the build, says
// so. It never downloads nor installs anything.

/// The releases of Decks' repository, newest first. Not /releases/latest,
/// which skips prereleases such as decks-v1.0.0-beta.
inline constexpr char kReleasesUrl[] =
        "https://api.github.com/repos/thecrateapp/crate-decks/releases?per_page=10";
/// Where a release page that does not look like one of Decks' leads instead.
inline constexpr char kReleasesPageUrl[] = "https://github.com/thecrateapp/crate-decks/releases";

/// A published release of Decks.
struct Release {
    /// "decks-v0.2.0", "decks-v1.0.0-beta"
    QString tag;
    /// Its GitHub page.
    QUrl page;

    bool isValid() const {
        return !tag.isEmpty();
    }
    /// "0.2.0", "1.0.0-beta"
    QString version() const;
};

/// Whether the release `tag` ("decks-vX.Y.Z" or "decks-vX.Y.Z-<pre>") is
/// newer than the build `buildVersion` (crate::buildVersion(): "1.0.0-beta",
/// "1.0.0-beta-5-g<hash>", "1.0.0-beta-dev+g<hash>", "1.0.0"). Versions are
/// ordered like SemVer: a prerelease comes before its version. A build
/// without a tag comes before the version it names; commits after a tag come
/// after it. Anything but a Decks tag is never newer.
bool isNewer(const QString& tag, const QString& buildVersion);

/// Whether `buildVersion` is a prerelease ("1.0.0-beta", also before its tag
/// or after it): only then are prereleases offered.
bool isPrereleaseBuild(const QString& buildVersion);

/// The newest published Decks release in GitHub's list of releases (a JSON
/// array), or an invalid one if there is none. Drafts never count;
/// prereleases (marked by GitHub or by their tag) only with
/// `includePrereleases`. Its page is the repository's releases page unless
/// the answer's is an https release page of the repository.
Release parseNewestRelease(const QByteArray& json, bool includePrereleases);

/// Whether a check is due at `now` after the last one at `lastCheck`
/// (invalid if there was none): a day later, or if the clock went back.
bool isDue(const QDateTime& lastCheck, const QDateTime& now);

/// Asks GitHub once and tells whether there is a newer release. The time of
/// each request is kept in the settings ([Crate],UpdateCheckLast), so that
/// starts on the same day do not ask again. A missing release (404), a
/// rate limit, a server error or no network end quietly.
class UpdateChecker : public QObject {
    Q_OBJECT
  public:
    using Clock = std::function<QDateTime()>;

    UpdateChecker(UserSettingsPointer pConfig,
            QNetworkAccessManager* pNetwork,
            QString buildVersion,
            Clock clock = {},
            QObject* pParent = nullptr);
    ~UpdateChecker() override;

    /// Sends the request if the check is on and due; returns whether it did.
    bool checkIfDue();

  signals:
    void updateAvailable(const crate::update::Release& release);
    /// The request ended, whatever its answer.
    void finished();

  private:
    void onFinished();

    const UserSettingsPointer m_pConfig;
    QNetworkAccessManager* const m_pNetwork;
    const QString m_buildVersion;
    const Clock m_clock;
    QPointer<QNetworkReply> m_pReply;
};

} // namespace crate::update

Q_DECLARE_METATYPE(crate::update::Release)
