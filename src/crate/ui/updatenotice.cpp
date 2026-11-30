#include "crate/ui/updatenotice.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QNetworkAccessManager>
#include <QPushButton>

#include "crate/appidentity.h"
#include "crate/ui/cratefirstrun.h"
#include "crate/ui/dialogs/cratedialog.h"
#include "util/versionstore.h"

namespace crate {

namespace {

QString translate(const char* text) {
    return QCoreApplication::translate("crate::UpdateNotice", text);
}

} // namespace

CrateDialog* createUpdateNotice(const update::Release& release,
        const QString& buildVersion,
        const UrlOpener& openUrl,
        QWidget* pParent) {
    auto* pNotice = new CrateDialog(translate("Update"),
            translate("Decks %1 is available").arg(release.version()),
            translate("This is Decks %1. The new version is on its release page; "
                      "Decks downloads and installs nothing by itself.")
                    .arg(buildVersion),
            pParent,
            CrateDialog::Size::Compact);
    pNotice->setObjectName(QStringLiteral("crateUpdateNotice"));
    pNotice->setModal(false);
    pNotice->setAttribute(Qt::WA_DeleteOnClose);
    QPushButton* pOpen = pNotice->addAction(translate("Open the release page"),
            QStringLiteral("crateUpdateOpen"),
            CrateDialog::Action::Primary);
    pNotice->addAction(translate("Later"),
            QStringLiteral("crateUpdateLater"),
            CrateDialog::Action::Cancel);
    pNotice->setLater(translate("Turn off: Preferences · Crate"));
    const QUrl page = release.page;
    QObject::connect(pOpen, &QPushButton::clicked, pNotice, [openUrl, page] {
        if (openUrl) {
            openUrl(page);
        }
    });
    return pNotice;
}

update::UpdateChecker* startUpdateCheck(const UserSettingsPointer& pConfig,
        QWidget* pMainWindow,
        QNetworkAccessManager* pNetwork,
        const QString& buildVersion,
        const UrlOpener& openUrl) {
    // The first start has the main window's attention: check the next time
    if (!pConfig || !pMainWindow || firstRunPending(pConfig)) {
        return nullptr;
    }
    QNetworkAccessManager* pOwnNetwork = pNetwork ? nullptr : new QNetworkAccessManager();
    auto* pChecker = new update::UpdateChecker(pConfig,
            pNetwork ? pNetwork : pOwnNetwork,
            buildVersion,
            {},
            pMainWindow);
    if (pOwnNetwork) {
        pOwnNetwork->setParent(pChecker);
    }
    const UrlOpener opener = openUrl ? openUrl : [](const QUrl& url) {
        QDesktopServices::openUrl(url);
    };
    QObject::connect(pChecker,
            &update::UpdateChecker::updateAvailable,
            pMainWindow,
            [pMainWindow, buildVersion, opener](const update::Release& release) {
                CrateDialog* pNotice =
                        createUpdateNotice(release, buildVersion, opener, pMainWindow);
                pNotice->show();
            });
    QObject::connect(pChecker,
            &update::UpdateChecker::finished,
            pChecker,
            &QObject::deleteLater);
    if (!pChecker->checkIfDue()) {
        delete pChecker;
        return nullptr;
    }
    return pChecker;
}

void startUpdateCheck(const UserSettingsPointer& pConfig, QWidget* pMainWindow) {
    startUpdateCheck(pConfig,
            pMainWindow,
            nullptr,
            buildVersion(VersionStore::gitDescribe()));
}

} // namespace crate
