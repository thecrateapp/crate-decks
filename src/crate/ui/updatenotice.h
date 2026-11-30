#pragma once

#include <QString>
#include <QUrl>
#include <functional>

#include "crate/update/updatecheck.h"
#include "preferences/usersettings.h"

class QNetworkAccessManager;
class QWidget;

namespace crate {

class CrateDialog;

using UrlOpener = std::function<void(const QUrl&)>;

/// The notice of a newer release (plan F9.PR4; there is no mockup, so it is
/// the compact CrateDialog with the plan's words): which version is out and
/// which one this is, "Open the release page" (crateUpdateOpen), which only
/// opens `release.page` with `openUrl`, and "Later" (crateUpdateLater). Not
/// modal: the decks keep playing under it. Deleted when it closes.
CrateDialog* createUpdateNotice(const update::Release& release,
        const QString& buildVersion,
        const UrlOpener& openUrl,
        QWidget* pParent);

/// Starts the day's update check of the build `buildVersion` over
/// `pMainWindow`, which owns the checker, and shows the notice there if a
/// newer release is out. Without `pNetwork` it makes its own network
/// access; without `openUrl` the notice opens the system's browser. Returns
/// the checker, or nullptr when no check is due (or the first start is
/// pending, so as not to cover it).
update::UpdateChecker* startUpdateCheck(const UserSettingsPointer& pConfig,
        QWidget* pMainWindow,
        QNetworkAccessManager* pNetwork,
        const QString& buildVersion,
        const UrlOpener& openUrl = {});

/// startUpdateCheck() of this build, with its own network access, for
/// main.cpp.
void startUpdateCheck(const UserSettingsPointer& pConfig, QWidget* pMainWindow);

} // namespace crate
