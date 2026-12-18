#include <QApplication>
#include <QCoreApplication>
#include <QNetworkProxy>

#include "core/app_version.h"
#include "service/dummy_stream_server.h"
#include "ui/command_center_main_window.h"

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("NeuralLab"));
    QCoreApplication::setApplicationName(QStringLiteral("NL_CommandCenter_v6_qt"));
    QCoreApplication::setApplicationVersion(ccv2::appVersionDisplay());
    QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::NoProxy));

    if (QCoreApplication::arguments().contains(QStringLiteral("--dummy-server"))) {
        return ccv2::runDummyServerMode(app, QCoreApplication::arguments());
    }

    ccv2::CommandCenterMainWindow window;
    window.show();
    return app.exec();
}
