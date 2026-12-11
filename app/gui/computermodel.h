#pragma once

#include "backend/computermanager.h"
#include "streaming/session.h"

#include <QAbstractListModel>
#include <QDateTime>
#include <QHash>
#include <QTimer>
#include <QVector>

class ComputerModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(QVariantList calibrationHosts READ calibrationHosts NOTIFY calibrationHostsChanged)

    Q_PROPERTY(QStringList hostsMissingCalibrationProtocol READ hostsMissingCalibrationProtocol NOTIFY calibrationHostsChanged)

    enum Roles
    {
        NameRole = Qt::UserRole,
        OnlineRole,
        PairedRole,
        BusyRole,
        WakeableRole,
        StatusUnknownRole,
        ServerSupportedRole,
        DetailsRole,
        // DeckVoid redesign (docs/design/DESIGN.md)
        HostKindRole,          // "Apollo", "Sunshine", "GeForce Experience"
        RunningAppRole,        // name of the app this device is running on the host, or ""
        AddressRole,           // active address without the port
        VirtualDisplayRole,    // short summary, "" when the host has no virtual display
        PermissionsSummaryRole, // e.g. "Launch · Clipboard · Commands", "" when unknown
        WakeSecondsRole        // seconds since a wake was sent while waiting for the PC; -1 when not waking
    };

public:
    explicit ComputerModel(QObject* object = nullptr);

    // Must be called before any QAbstractListModel functions
    Q_INVOKABLE void initialize(ComputerManager* computerManager);

    QVariant data(const QModelIndex &index, int role) const override;

    int rowCount(const QModelIndex &parent) const override;

    virtual QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE void deleteComputer(int computerIndex);

    Q_INVOKABLE QString generatePinString();

    Q_INVOKABLE void pairComputer(int computerIndex, QString pin);

    // Apollo hosts: pair with a one-time PIN and passphrase created on the host
    Q_INVOKABLE void pairComputerWithOtp(int computerIndex, QString pin, QString passphrase);
    Q_INVOKABLE bool isApolloHost(int computerIndex);
    Q_INVOKABLE bool isValidOtp(QString pin, QString passphrase);

    Q_INVOKABLE void testConnectionForComputer(int computerIndex);

    Q_INVOKABLE void wakeComputer(int computerIndex);

    // Copies the newest client logs to the PC over Taildrop (host item 15);
    // logsSent() reports the result
    Q_INVOKABLE void sendLogsToHost(int computerIndex);

    Q_INVOKABLE void renameComputer(int computerIndex, QString name);

    Q_INVOKABLE QVariantMap get(int computerIndex) const;
    Q_INVOKABLE int indexOfUuid(const QString& uuid) const;
    Q_INVOKABLE QString uuidAt(int computerIndex) const;

    QVariantList calibrationHosts() const;
    QStringList hostsMissingCalibrationProtocol() const;

    Q_INVOKABLE Session* createSessionForCurrentGame(int computerIndex);

signals:
    void calibrationHostsChanged();
    void pairingCompleted(QVariant error);
    void connectionTestCompleted(int result, QString blockedPorts);
    void logsSent(bool ok, QString message);
    // The PC did not answer within kWakeTimeoutSec of a wake
    void wakeTimedOut(QString name);

private slots:
    void handleComputerStateChanged(NvComputer* computer);

    void handlePairingCompleted(NvComputer* computer, QString error);

private:
    QString apolloDetails(const NvComputer* computer) const;
    void sendWake(NvComputer* computer);
    void wakeTick();

    // A wake keeps going until the PC answers /serverinfo (ComputerManager polls
    // every host every few seconds) or this many seconds pass; the magic packets
    // are sent again every kWakeResendSec in case the first ones were missed
    static constexpr int kWakeTimeoutSec = 90;
    static constexpr int kWakeResendSec = 10;
    QHash<NvComputer*, qint64> m_WakeStartedMs;
    QTimer* m_WakeTimer = nullptr;

    QVector<NvComputer*> m_Computers;
    ComputerManager* m_ComputerManager;
};
