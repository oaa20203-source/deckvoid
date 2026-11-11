#pragma once

#include <QObject>
#include <QString>

class NvComputer;

// "Send logs to PC" (host item 15): copies the newest client logs to the host
// with Taildrop (`tailscale file cp`), so the host session can read them. On
// the Deck's Flatpak, tailscale runs on the host through flatpak-spawn (the
// manifest already allows org.freedesktop.Flatpak for the updater).
class LogShipper : public QObject
{
    Q_OBJECT

public:
    explicit LogShipper(QObject* parent = nullptr) : QObject(parent) {}

    // Starts the copy and returns at once; finished() reports the result
    void send(const NvComputer* computer, int maxLogs = 3);

    // The Taildrop target for a host: its Tailscale address if it has one, else
    // its name in lower case (a Tailscale machine name)
    static QString targetFor(const NvComputer* computer);

signals:
    void finished(bool ok, QString message);
};
