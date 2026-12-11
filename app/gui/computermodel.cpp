#include "backend/logshipper.h"
#include "computermodel.h"
#include "onlinecomputerentries.h"
#include "backend/apollo/apollopermissions.h"
#include "backend/apollo/apollootp.h"
#include "settings/streamingpreferences.h"

#include <QRunnable>
#include <QThreadPool>

ComputerModel::ComputerModel(QObject* object)
    : QAbstractListModel(object) {}

void ComputerModel::initialize(ComputerManager* computerManager)
{
    m_ComputerManager = computerManager;
    connect(m_ComputerManager, &ComputerManager::computerStateChanged,
            this, &ComputerModel::handleComputerStateChanged);
    connect(m_ComputerManager, &ComputerManager::pairingCompleted,
            this, &ComputerModel::handlePairingCompleted);

    beginResetModel();
    m_Computers = m_ComputerManager->getComputers();
    endResetModel();
    emit calibrationHostsChanged();
}

QVariantList ComputerModel::calibrationHosts() const
{
    return calibrationHostEntries(m_Computers);
}

QStringList ComputerModel::hostsMissingCalibrationProtocol() const
{
    QStringList names;
    for (const auto* computer : m_Computers) {
        QReadLocker lock(&computer->lock);
        if (computer->state == NvComputer::CS_ONLINE && computer->pairState == NvComputer::PS_PAIRED &&
            (computer->serverCodecModeSupport & SCM_PYROWAVE) && !computer->pyrowaveCalibrationSupported) {
            names.append(computer->name);
        }
    }
    return names;
}

QVariant ComputerModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid()) {
        return QVariant();
    }

    Q_ASSERT(index.row() >= 0 && index.row() < m_Computers.count());

    NvComputer* computer = m_Computers[index.row()];
    QReadLocker lock(&computer->lock);

    switch (role) {
    case NameRole:
        return computer->name;
    case OnlineRole:
        return computer->state == NvComputer::CS_ONLINE;
    case PairedRole:
        return computer->pairState == NvComputer::PS_PAIRED;
    case BusyRole:
        return computer->currentGameId != 0;
    case WakeableRole:
        return !computer->wakeMacAddresses().isEmpty();
    case WakeSecondsRole: {
        const auto it = m_WakeStartedMs.constFind(computer);
        return it == m_WakeStartedMs.constEnd() ? -1 : int((QDateTime::currentMSecsSinceEpoch() - it.value()) / 1000);
    }
    case StatusUnknownRole:
        return computer->state == NvComputer::CS_UNKNOWN;
    case ServerSupportedRole:
        return computer->isSupportedServerVersion;
    case HostKindRole:
        if (computer->isApollo()) return QStringLiteral("Apollo");
        return computer->isNvidiaServerSoftware ? QStringLiteral("GeForce Experience") : QStringLiteral("Sunshine");
    case RunningAppRole:
        if (computer->currentGameId != 0) {
            for (const NvApp& app : computer->appList) {
                if (app.id == computer->currentGameId) return app.name;
            }
        }
        return QString();
    case AddressRole:
        return computer->activeAddress.address();
    case VirtualDisplayRole: {
        if (!computer->isApollo() || !computer->apollo.virtualDisplayCapable) return QString();
        const auto* prefs = StreamingPreferences::get();
        const QString mode = QStringLiteral("%1×%2 at %3 Hz").arg(prefs->width).arg(prefs->height).arg(prefs->fps);
        return computer->apollo.virtualDisplayDriverReady ? tr("Ready · %1").arg(mode) : tr("Driver not ready");
    }
    case PermissionsSummaryRole: {
        if (!computer->isApollo() || !computer->apollo.permissionsKnown) return QString();
        const uint32_t p = computer->apollo.permissions;
        QStringList parts;
        if (ApolloPermissions::has(p, ApolloPermissions::Launch)) parts << tr("Launch");
        else if (ApolloPermissions::has(p, ApolloPermissions::View)) parts << tr("View");
        if (p & (ApolloPermissions::ClipboardRead | ApolloPermissions::ClipboardSet)) parts << tr("Clipboard");
        if (ApolloPermissions::has(p, ApolloPermissions::ServerCommand)) parts << tr("Commands");
        return parts.isEmpty() ? tr("List only") : parts.join(QStringLiteral(" · "));
    }
    case DetailsRole: {
        QString state, pairState;

        switch (computer->state) {
        case NvComputer::CS_ONLINE:
            state = tr("Online");
            break;
        case NvComputer::CS_OFFLINE:
            state = tr("Offline");
            break;
        default:
            state = tr("Unknown");
            break;
        }

        switch (computer->pairState) {
        case NvComputer::PS_PAIRED:
            pairState = tr("Paired");
            break;
        case NvComputer::PS_NOT_PAIRED:
            pairState = tr("Unpaired");
            break;
        default:
            pairState = tr("Unknown");
            break;
        }

        return tr("Name: %1").arg(computer->name) + '\n' +
               tr("Status: %1").arg(state) + '\n' +
               tr("Active Address: %1").arg(computer->activeAddress.toString()) + '\n' +
               tr("UUID: %1").arg(computer->uuid) + '\n' +
               tr("Local Address: %1").arg(computer->localAddress.toString()) + '\n' +
               tr("Remote Address: %1").arg(computer->remoteAddress.toString()) + '\n' +
               tr("IPv6 Address: %1").arg(computer->ipv6Address.toString()) + '\n' +
               tr("Manual Address: %1").arg(computer->manualAddress.toString()) + '\n' +
               tr("MAC Address: %1").arg(computer->macAddress.isEmpty() ? tr("Unknown") : QString(computer->macAddress.toHex(':'))) + '\n' +
               tr("Pair State: %1").arg(pairState) + '\n' +
               tr("Running Game ID: %1").arg(computer->state == NvComputer::CS_ONLINE ? QString::number(computer->currentGameId) : tr("Unknown")) + '\n' +
               tr("HTTPS Port: %1").arg(computer->state == NvComputer::CS_ONLINE ? QString::number(computer->activeHttpsPort) : tr("Unknown")) +
               apolloDetails(computer);
    }
    default:
        return QVariant();
    }
}

// Extra "View Details" lines for Apollo-family hosts; empty for other hosts.
QString ComputerModel::apolloDetails(const NvComputer* computer) const
{
    if (computer->state != NvComputer::CS_ONLINE || !computer->isApollo()) {
        return QString();
    }

    const auto& apollo = computer->apollo;
    QString virtualDisplay;
    if (!apollo.virtualDisplayCapable) {
        virtualDisplay = tr("Not supported");
    }
    else if (!apollo.virtualDisplayDriverReady) {
        virtualDisplay = tr("Supported, driver not ready");
    }
    else {
        virtualDisplay = apollo.virtualDisplayHdrCapable ? tr("Ready (HDR)") : tr("Ready");
    }

    QString permissions;
    if (!apollo.permissionsKnown) {
        permissions = tr("Unknown until paired");
    }
    else {
        const auto names = ApolloPermissions::names(apollo.permissions);
        permissions = names.isEmpty() ? tr("None") : names.join(QStringLiteral(", "));
    }

    QString text = QStringLiteral("\n\n") + tr("Apollo host") + '\n' +
                   tr("Virtual Display: %1").arg(virtualDisplay) + '\n' +
                   tr("Permissions: %1").arg(permissions);
    if (!apollo.serverCommands.isEmpty()) {
        text += '\n' + tr("Server Commands: %1").arg(apollo.serverCommands.size());
    }
    return text;
}

int ComputerModel::rowCount(const QModelIndex& parent) const
{
    // We should not return a count for valid index values,
    // only the parent (which will not have a "valid" index).
    if (parent.isValid()) {
        return 0;
    }

    return m_Computers.count();
}

QString ComputerModel::uuidAt(int computerIndex) const
{
    if (computerIndex < 0 || computerIndex >= m_Computers.count()) return {};
    QReadLocker lock(&m_Computers[computerIndex]->lock);
    return m_Computers[computerIndex]->uuid;
}

QHash<int, QByteArray> ComputerModel::roleNames() const
{
    QHash<int, QByteArray> names;

    names[NameRole] = "name";
    names[OnlineRole] = "online";
    names[PairedRole] = "paired";
    names[BusyRole] = "busy";
    names[WakeableRole] = "wakeable";
    names[StatusUnknownRole] = "statusUnknown";
    names[ServerSupportedRole] = "serverSupported";
    names[DetailsRole] = "details";
    names[HostKindRole] = "hostKind";
    names[RunningAppRole] = "runningApp";
    names[AddressRole] = "address";
    names[VirtualDisplayRole] = "virtualDisplay";
    names[PermissionsSummaryRole] = "permissionsSummary";
    names[WakeSecondsRole] = "wakeSeconds";

    return names;
}

Session* ComputerModel::createSessionForCurrentGame(int computerIndex)
{
    Q_ASSERT(computerIndex >= 0 && computerIndex < m_Computers.count());

    NvComputer* computer = m_Computers[computerIndex];

    // We must currently be streaming a game to use this function
    Q_ASSERT(computer->currentGameId != 0);

    for (NvApp& app : computer->appList) {
        if (app.id == computer->currentGameId) {
            return new Session(computer, app);
        }
    }

    // We have a current running app but it's not in our app list
    Q_ASSERT(false);
    return nullptr;
}

void ComputerModel::deleteComputer(int computerIndex)
{
    Q_ASSERT(computerIndex >= 0 && computerIndex < m_Computers.count());

    beginRemoveRows(QModelIndex(), computerIndex, computerIndex);

    // m_Computer[computerIndex] will be deleted by this call
    m_ComputerManager->deleteHost(m_Computers[computerIndex]);

    // Remove the now invalid item
    m_Computers.removeAt(computerIndex);

    endRemoveRows();
    emit calibrationHostsChanged();
}

class DeferredWakeHostTask : public QRunnable
{
public:
    DeferredWakeHostTask(NvComputer* computer)
        : m_Computer(computer) {}

    void run()
    {
        m_Computer->wake();
    }

private:
    NvComputer* m_Computer;
};

void ComputerModel::sendWake(NvComputer* computer)
{
    QThreadPool::globalInstance()->start(new DeferredWakeHostTask(computer));
}

// The Wake buttons all come here: send the magic packets, then wait for the PC
// to answer, sending them again now and then (Omar, 2026-12-08)
void ComputerModel::wakeComputer(int computerIndex)
{
    Q_ASSERT(computerIndex >= 0 && computerIndex < m_Computers.count());
    NvComputer* computer = m_Computers[computerIndex];

    sendWake(computer);
    m_WakeStartedMs.insert(computer, QDateTime::currentMSecsSinceEpoch());
    if (m_WakeTimer == nullptr) {
        m_WakeTimer = new QTimer(this);
        m_WakeTimer->setInterval(1000);
        connect(m_WakeTimer, &QTimer::timeout, this, &ComputerModel::wakeTick);
    }
    m_WakeTimer->start();
    emit dataChanged(createIndex(computerIndex, 0), createIndex(computerIndex, 0), { WakeSecondsRole });
}

void ComputerModel::wakeTick()
{
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    for (auto it = m_WakeStartedMs.begin(); it != m_WakeStartedMs.end();) {
        NvComputer* computer = it.key();
        const int row = m_Computers.indexOf(computer);
        const int seconds = int((nowMs - it.value()) / 1000);
        bool done = row < 0 || computer->state == NvComputer::CS_ONLINE;
        if (!done && seconds >= kWakeTimeoutSec) {
            qInfo() << computer->name << "did not answer within" << kWakeTimeoutSec << "s of a wake";
            emit wakeTimedOut(computer->name);
            done = true;
        }
        else if (!done && seconds > 0 && seconds % kWakeResendSec == 0) {
            sendWake(computer);
        }
        else if (done && row >= 0) {
            qInfo() << computer->name << "answered" << seconds << "s after a wake";
        }
        it = done ? m_WakeStartedMs.erase(it) : std::next(it);
        if (row >= 0) {
            emit dataChanged(createIndex(row, 0), createIndex(row, 0), { WakeSecondsRole });
        }
    }
    if (m_WakeStartedMs.isEmpty()) {
        m_WakeTimer->stop();
    }
}

void ComputerModel::sendLogsToHost(int computerIndex)
{
    Q_ASSERT(computerIndex < m_Computers.count());

    auto* shipper = new LogShipper(this);
    connect(shipper, &LogShipper::finished, this, [this, shipper](bool ok, QString message) {
        shipper->deleteLater();
        emit logsSent(ok, message);
    });
    shipper->send(m_Computers[computerIndex]);
}

void ComputerModel::renameComputer(int computerIndex, QString name)
{
    Q_ASSERT(computerIndex >= 0 && computerIndex < m_Computers.count());

    m_ComputerManager->renameHost(m_Computers[computerIndex], name);
}

QString ComputerModel::generatePinString()
{
    return m_ComputerManager->generatePinString();
}

class DeferredTestConnectionTask : public QObject, public QRunnable
{
    Q_OBJECT
public:
    void run()
    {
        unsigned int portTestResult = LiTestClientConnectivity("qt.conntest.moonlight-stream.org", 443, ML_PORT_FLAG_ALL);
        if (portTestResult == ML_TEST_RESULT_INCONCLUSIVE) {
            emit connectionTestCompleted(-1, QString());
        }
        else {
            char blockedPorts[512];
            LiStringifyPortFlags(portTestResult, "\n", blockedPorts, sizeof(blockedPorts));
            emit connectionTestCompleted(portTestResult, QString(blockedPorts));
        }
    }

signals:
    void connectionTestCompleted(int result, QString blockedPorts);
};

void ComputerModel::testConnectionForComputer(int)
{
    DeferredTestConnectionTask* testConnectionTask = new DeferredTestConnectionTask();
    QObject::connect(testConnectionTask, &DeferredTestConnectionTask::connectionTestCompleted,
                     this, &ComputerModel::connectionTestCompleted);
    QThreadPool::globalInstance()->start(testConnectionTask);
}

void ComputerModel::pairComputerWithOtp(int computerIndex, QString pin, QString passphrase)
{
    Q_ASSERT(computerIndex < m_Computers.count());
    m_ComputerManager->pairHost(m_Computers[computerIndex], pin, passphrase);
}

bool ComputerModel::isApolloHost(int computerIndex)
{
    return computerIndex >= 0 && computerIndex < m_Computers.count() && m_Computers[computerIndex]->isApollo();
}

bool ComputerModel::isValidOtp(QString pin, QString passphrase)
{
    return ApolloOtp::isValidPin(pin) && ApolloOtp::isValidPassphrase(passphrase);
}

void ComputerModel::pairComputer(int computerIndex, QString pin)
{
    Q_ASSERT(computerIndex >= 0 && computerIndex < m_Computers.count());

    m_ComputerManager->pairHost(m_Computers[computerIndex], pin);
}

void ComputerModel::handlePairingCompleted(NvComputer*, QString error)
{
    emit pairingCompleted(error.isEmpty() ? QVariant() : error);
}

void ComputerModel::handleComputerStateChanged(NvComputer* computer)
{
    QVector<NvComputer*> newComputerList = m_ComputerManager->getComputers();

    // Reset the model if the structural layout of the list has changed
    if (m_Computers != newComputerList) {
        beginResetModel();
        m_Computers = newComputerList;
        endResetModel();
    }
    else {
        // Let the view know that this specific computer changed
        int index = m_Computers.indexOf(computer);
        emit dataChanged(createIndex(index, 0), createIndex(index, 0));
    }
    emit calibrationHostsChanged();
}

#include "computermodel.moc"

QVariantMap ComputerModel::get(int computerIndex) const
{
    QVariantMap result;
    if (computerIndex < 0 || computerIndex >= m_Computers.size()) return result;
    const auto roles = roleNames();
    for (auto it = roles.cbegin(); it != roles.cend(); ++it)
        result.insert(QString::fromUtf8(it.value()), data(index(computerIndex), it.key()));
    result.insert("uuid", uuidAt(computerIndex));
    return result;
}

int ComputerModel::indexOfUuid(const QString& uuid) const
{
    if (uuid.isEmpty()) return -1;
    for (int i = 0; i < m_Computers.size(); ++i)
        if (uuidAt(i) == uuid) return i;
    return -1;
}
