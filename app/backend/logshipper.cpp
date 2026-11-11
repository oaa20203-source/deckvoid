#include "logshipper.h"
#include "nvcomputer.h"
#include "path.h"

#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QProcess>
#include <QStandardPaths>

namespace {

bool isTailscaleAddress(const QString& host)
{
    QHostAddress address;
    if (!address.setAddress(host)) {
        return false;
    }
    if (address.protocol() == QAbstractSocket::IPv4Protocol) {
        return address.isInSubnet(QHostAddress("100.64.0.0"), 10);
    }
    return address.isInSubnet(QHostAddress("fd7a:115c:a1e0::"), 48);
}

QString tailscaleProgram()
{
#ifdef Q_OS_DARWIN
    const QString app = "/Applications/Tailscale.app/Contents/MacOS/Tailscale";
    if (QFile::exists(app)) {
        return app;
    }
#endif
    const QString inPath = QStandardPaths::findExecutable("tailscale");
    return inPath.isEmpty() ? QString("tailscale") : inPath;
}

}

QString LogShipper::targetFor(const NvComputer* computer)
{
    for (const NvAddress& address : { computer->activeAddress, computer->remoteAddress, computer->localAddress }) {
        if (!address.isNull() && isTailscaleAddress(address.address())) {
            return address.address();
        }
    }
    return computer->name.toLower();
}

void LogShipper::send(const NvComputer* computer, int maxLogs)
{
    QDir logDir(Path::getLogDir());
    const QStringList names = logDir.entryList(QStringList("Moonlight-*.log"), QDir::Files, QDir::Time);
    if (names.isEmpty()) {
        emit finished(false, tr("No logs found in %1").arg(logDir.absolutePath()));
        return;
    }

    QStringList args { "file", "cp" };
    for (int i = 0; i < names.size() && i < maxLogs; i++) {
        args << logDir.absoluteFilePath(names[i]);
    }
    const QString target = targetFor(computer);
    args << target + ":";

    QString program;
    if (QFile::exists("/.flatpak-info")) {
        program = "flatpak-spawn";
        args.prepend("tailscale");
        args.prepend("--host");
    }
    else {
        program = tailscaleProgram();
    }

    auto* process = new QProcess(this);
    const int count = qMin(names.size(), maxLogs);
    connect(process, &QProcess::finished, this, [this, process, target, count](int exitCode, QProcess::ExitStatus status) {
        const QString output = QString::fromUtf8(process->readAllStandardError()).trimmed();
        process->deleteLater();
        if (status == QProcess::NormalExit && exitCode == 0) {
            emit finished(true, tr("Sent %n log(s) to %1. They are in its Taildrop inbox.", "", count).arg(target));
        }
        else {
            emit finished(false, tr("Could not send logs to %1: %2").arg(target, output.isEmpty() ? tr("tailscale failed") : output));
        }
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            process->deleteLater();
            emit finished(false, tr("Tailscale is not installed or not running on this device"));
        }
    });
    process->start(program, args);
}
