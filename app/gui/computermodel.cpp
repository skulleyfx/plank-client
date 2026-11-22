#include "computermodel.h"
#include "backend/relaywakeclient.h"
#include "settings/plankclientpolicy.h"

#include <utility>

namespace {
QString hostLayoutFromChoice(int choice)
{
    switch (choice) {
    case 0: return QString::fromLatin1(NvOutputTopology::MatchClientHostLayout);
    case 1: return QString::fromLatin1(NvOutputTopology::PhysicalHostLayout);
    case 2: return QString::fromLatin1(NvOutputTopology::SingleHostLayout);
    case 3: return QString::fromLatin1(NvOutputTopology::DualHorizontalHostLayout);
    default: return QString();
    }
}

QString virtualModeFromChoice(int choice)
{
    return NvOutputTopology::qualifiedVirtualModes().value(choice);
}
}

ComputerModel::ComputerModel(QObject* object)
    : QAbstractListModel(object) {}

ComputerModel::~ComputerModel()
{
    if (m_AuthenticationTakeover) m_AuthenticationTakeover->respond(false);
    if (m_HostTrustDecision) m_HostTrustDecision->respond(false);
}

void ComputerModel::initialize(ComputerManager* computerManager)
{
    m_ComputerManager = computerManager;
    connect(m_ComputerManager, &ComputerManager::computerStateChanged,
            this, &ComputerModel::handleComputerStateChanged);
    connect(m_ComputerManager, &ComputerManager::computerListChanged,
            this, [this]() {
        reloadComputers(true);
    });
    connect(m_ComputerManager, &ComputerManager::authenticationCompleted,
            this, &ComputerModel::handleAuthenticationCompleted);
    connect(m_ComputerManager, &ComputerManager::authenticationTakeoverRequested,
            this, [this](NvComputer* computer, AuthenticationTakeover decision) {
        if (computer != m_AuthenticatingComputer) return;
        if (m_AuthenticationTakeover) m_AuthenticationTakeover->respond(false);
        m_AuthenticationTakeover = decision;
        emit authenticationTakeoverRequested();
    });
    connect(m_ComputerManager, &ComputerManager::authenticationCancelled,
            this, [this](NvComputer* computer) {
        if (computer != m_AuthenticatingComputer) return;
        m_AuthenticatingComputer = nullptr;
        m_AuthenticationTakeover.clear();
        m_HostTrustDecision.clear();
        emit authenticationCancelled();
    });

    connect(m_ComputerManager, &ComputerManager::authenticationTrustRequested, this,
            [this](NvComputer* computer, QString endpoint, QString previous, QString replacement,
                   AuthenticationTakeover decision) {
        if (computer != m_AuthenticatingComputer) return;
        if (m_HostTrustDecision) m_HostTrustDecision->respond(false);
        m_HostTrustDecision = decision;
        emit authenticationTrustRequested(endpoint, previous, replacement);
    });

    reloadComputers();
}

QVariant ComputerModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid()) {
        return QVariant();
    }

    Q_ASSERT(index.row() < m_Computers.count());

    NvComputer* computer = m_Computers[index.row()];
    QReadLocker lock(&computer->lock);

    switch (role) {
    case NameRole:
        return computer->name;
    case OnlineRole:
        return computer->state == NvComputer::CS_ONLINE;
    case AuthorizedRole:
        return computer->authorizationState == NvComputer::AS_AUTHORIZED;
    case StatusUnknownRole:
        return computer->state == NvComputer::CS_UNKNOWN;
    case InSessionRole:
        return computer->state == NvComputer::CS_ONLINE && computer->plankOccupied;
    case SessionUserRole:
        return computer->state == NvComputer::CS_ONLINE && computer->plankOccupied ?
                    computer->plankSessionUser : QString();
    case PlankHostVersionRole:
        return computer->plankHostMetadataVersion >= 1 ?
                    computer->plankHostVersion : QString();
    case ManualBookmarkRole:
        return computer->manualBookmark;
    case AddressRole:
        // New PLANK bookmarks have a durable manual address, but
        // workstation records created before bookmarks do not. Never expose
        // NvAddress's diagnostic <NULL> sentinel in the main workstation row.
        if (!computer->manualAddress.isNull()) {
            return computer->manualAddress.toString();
        }
        if (!computer->activeAddress.isNull()) {
            return computer->activeAddress.toString();
        }
        if (!computer->localAddress.isNull()) {
            return computer->localAddress.toString();
        }
        if (!computer->remoteAddress.isNull()) {
            return computer->remoteAddress.toString();
        }
        if (!computer->ipv6Address.isNull()) {
            return computer->ipv6Address.toString();
        }
        return QString();
    default:
        return QVariant();
    }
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

QHash<int, QByteArray> ComputerModel::roleNames() const
{
    QHash<int, QByteArray> names;

    names[NameRole] = "name";
    names[OnlineRole] = "online";
    names[AuthorizedRole] = "authorized";
    names[StatusUnknownRole] = "statusUnknown";
    names[InSessionRole] = "inSession";
    names[SessionUserRole] = "sessionUser";
    names[PlankHostVersionRole] = "plankHostVersion";
    names[ManualBookmarkRole] = "manualBookmark";
    names[AddressRole] = "address";

    return names;
}

Session* ComputerModel::createSessionForPlankDesktop(int computerIndex)
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        return nullptr;
    }
    // Resolve everything that is on Auto (remote access) before the Session
    // reads the bookmark.
    m_ComputerManager->prepareStreamSettings(computer);
    QReadLocker lock(&computer->lock);
    for (NvApp& app : computer->appList) {
        if (app.name == QStringLiteral("Desktop")) {
            return new Session(computer, app, nullptr, m_ComputerManager);
        }
    }

    return nullptr;
}

int ComputerModel::plankScalingChoice(int computerIndex) const
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        return 0;
    }
    QReadLocker lock(&computer->lock);
    return computer->plankScalingMode == NvOutputTopology::NativeScalingMode ? 0 : 1;
}

QString ComputerModel::plankClientDisplays(int computerIndex) const
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) return QStringLiteral("current");
    QReadLocker lock(&computer->lock);
    return computer->plankClientDisplays;
}

int ComputerModel::plankVideoProfile(int computerIndex) const
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        return 0;
    }
    QReadLocker lock(&computer->lock);
    return computer->plankVideoProfile;
}

int ComputerModel::plankCaptureSource(int computerIndex) const
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        return 0;
    }
    QReadLocker lock(&computer->lock);
    return computer->plankCaptureSource;
}

QVariantList ComputerModel::plankProfileBitratesKbps(
        int computerIndex) const
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        return QVariantList();
    }
    QReadLocker lock(&computer->lock);
    return StreamingPreferences::plankProfileBitratesToVariantList(
                computer->plankProfileBitratesKbps);
}

int ComputerModel::plankHostLayoutChoice(int computerIndex) const
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        return 0;
    }
    QReadLocker lock(&computer->lock);
    if (computer->plankHostLayout == NvOutputTopology::PhysicalHostLayout) {
        return 1;
    }
    if (computer->plankHostLayout == QStringLiteral("fixed")) {
        return 1; // Mac model: Match Client, then fixed virtual display.
    }
    if (computer->plankHostLayout == NvOutputTopology::SingleHostLayout) {
        return 2;
    }
    if (computer->plankHostLayout == NvOutputTopology::DualHorizontalHostLayout) {
        return 3;
    }
    return 0;
}

int ComputerModel::plankHostDisplayPolicy(int computerIndex) const
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        return -1;
    }
    QReadLocker lock(&computer->lock);
    // The last authenticated topology is also useful while editing offline.
    // This is a UI hint; launch always validates the fresh authenticated policy.
    if (!computer->outputTopology.displayPolicyKnown()) {
        return -1;
    }
    return computer->outputTopology.allowedLayoutKinds.contains(
                NvOutputTopology::PhysicalHostLayout) ? 1 : 0;
}

int ComputerModel::plankVirtualMode1Choice(int computerIndex) const
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        return -1;
    }
    QReadLocker lock(&computer->lock);
    return NvOutputTopology::qualifiedVirtualModes().indexOf(
                computer->plankVirtualMode1);
}

int ComputerModel::plankVirtualMode2Choice(int computerIndex) const
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        return -1;
    }
    QReadLocker lock(&computer->lock);
    return NvOutputTopology::qualifiedVirtualModes().indexOf(
                computer->plankVirtualMode2);
}

bool ComputerModel::editComputerBookmark(int computerIndex, QString address,
                                         QString nickname, int scalingChoice,
                                         int hostLayoutChoice,
                                         int virtualMode1Choice,
                                         int virtualMode2Choice,
                                         int videoProfile, int captureSource,
                                         const QVariantList& profileBitratesKbps,
                                         const QString& clientDisplays)
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        return false;
    }
    const QString hostLayout = hostLayoutFromChoice(hostLayoutChoice);
    const QString virtualMode1 = virtualModeFromChoice(virtualMode1Choice);
    const QString virtualMode2 = virtualModeFromChoice(virtualMode2Choice);
    if (hostLayout.isEmpty() || virtualMode1.isEmpty() || virtualMode2.isEmpty()) {
        return false;
    }
    if (scalingChoice < 0 || scalingChoice > 1) {
        return false;
    }
    const QString scalingMode = scalingChoice == 0 ?
                QString::fromLatin1(NvOutputTopology::NativeScalingMode) :
                QString::fromLatin1(NvOutputTopology::ScaledSpanMode);

    return m_ComputerManager->editManualBookmark(computer, std::move(address),
                                                  std::move(nickname), scalingMode,
                                                  hostLayout,
                                                  virtualMode1, virtualMode2,
                                                  videoProfile, captureSource,
                                                  profileBitratesKbps, clientDisplays);
}

void ComputerModel::deleteComputer(int computerIndex)
{
    NvComputer* target = computerAt(computerIndex);
    if (target == nullptr) {
        return;
    }
    {
        QReadLocker lock(&target->lock);
        if (target->brokerLease) {
            // Retired by the manager, which resets this model itself.
            lock.unlock();
            m_ComputerManager->deleteHost(target);
            return;
        }
    }

    beginRemoveRows(QModelIndex(), computerIndex, computerIndex);

    // m_Computer[computerIndex] will be deleted by this call
    m_ComputerManager->deleteHost(m_Computers[computerIndex]);

    // Remove the now invalid item
    m_Computers.removeAt(computerIndex);

    endRemoveRows();
}

void ComputerModel::renameComputer(int computerIndex, QString name)
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        return;
    }

    m_ComputerManager->renameHost(computer, name);
}

bool ComputerModel::relayWakeEnabled() const
{
    return PlankClientPolicy().relayWakeEnabled();
}

void ComputerModel::requestRelayWake(int computerIndex)
{
    // Recheck policy at dispatch, even if an already-open menu is still visible.
    if (!relayWakeEnabled()) {
        emit relayWakeCompleted(tr("Wake PC is disabled by administrator policy."));
        return;
    }

    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        emit relayWakeCompleted(tr("The selected workstation bookmark is unavailable."));
        return;
    }
    QString address;
    {
        QReadLocker lock(&computer->lock);
        if (!computer->manualBookmark || computer->manualAddress.isNull()) {
            emit relayWakeCompleted(tr("Wake PC requires a manually configured bookmark."));
            return;
        }
        if (computer->state != NvComputer::CS_OFFLINE) {
            emit relayWakeCompleted(tr("Wake PC requires an offline workstation."));
            return;
        }
        address = computer->manualAddress.address();
    }

    auto* request = new RelayWakeClient(
                address, PlankClientPolicy().relayWakePort(), this);
    connect(request, &RelayWakeClient::completed,
            this, &ComputerModel::relayWakeCompleted);
    request->start();
}

QString ComputerModel::rememberedUsername(int computerIndex) const
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) return QString();
    return m_ComputerManager->rememberedUsername(computer);
}

void ComputerModel::authenticateComputer(int computerIndex, QString username,
                                         QString password)
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        password.fill(QChar('\0'));
        emit authenticationCompleted(tr("The workstation is no longer available."), -1, 0);
        return;
    }
    if (m_AuthenticatingComputer) return;
    m_AuthenticatingComputer = computer;
    m_ComputerManager->authenticateHost(computer,
                                        std::move(username), std::move(password), true);
}

void ComputerModel::handleAuthenticationCompleted(NvComputer* computer, QString error, int rejection)
{
    if (computer != m_AuthenticatingComputer) return;
    m_AuthenticatingComputer = nullptr;
    m_AuthenticationTakeover.clear();
    m_HostTrustDecision.clear();
    const int index = indexOfComputer(computer);
    if (index < 0 && error.isEmpty()) error = tr("The bookmark was removed during sign-in.");
    emit authenticationCompleted(error.isEmpty() ? QVariant() : error, index, rejection);
}

// The key is the identity of the NvComputer object, not its uuid: a fresh
// remote access lease to the same address is a different computer (a
// retired object is never freed or reused while the client runs).
QString ComputerModel::computerKey(int computerIndex) const
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        return QString();
    }
    return QString::number(reinterpret_cast<quintptr>(computer), 16);
}

int ComputerModel::indexOfComputerKey(const QString& key) const
{
    if (key.isEmpty()) {
        return -1;
    }
    for (int i = 0; i < computerCount(); i++) {
        if (QString::number(reinterpret_cast<quintptr>(computerAt(i)), 16) == key) {
            return i;
        }
    }
    return -1;
}

int ComputerModel::indexOfComputer(NvComputer* computer) const
{
    for (int i = 0; i < computerCount(); i++) {
        if (computerAt(i) == computer) {
            return i;
        }
    }
    return -1;
}

NvComputer* ComputerModel::computerAt(int computerIndex) const
{
    if (computerIndex >= 0 && computerIndex < m_Computers.count()) {
        return m_Computers[computerIndex];
    }
    // The row after the last one is the hidden remote access bookmark.
    if (computerIndex == m_Computers.count() && m_BrokerComputer != nullptr) {
        return m_BrokerComputer;
    }
    return nullptr;
}

int ComputerModel::computerCount() const
{
    return m_Computers.count() + (m_BrokerComputer != nullptr ? 1 : 0);
}

bool ComputerModel::reloadComputers(bool forceReset)
{
    // The transient remote access bookmark is not a row in the PC list: it
    // is kept apart and reachable only through the brokerTarget* calls.
    QVector<NvComputer*> computers;
    NvComputer* brokerComputer = nullptr;
    const QVector<NvComputer*> all = m_ComputerManager->getComputers();
    for (NvComputer* computer : all) {
        bool brokerLease;
        {
            QReadLocker lock(&computer->lock);
            brokerLease = computer->brokerLease;
        }
        if (brokerLease) {
            brokerComputer = computer;
        }
        else {
            computers.append(computer);
        }
    }

    // Reset the model if the structural layout of the list has changed
    const bool reset = forceReset || m_Computers != computers;
    if (reset) {
        beginResetModel();
    }
    m_Computers = computers;
    m_BrokerComputer = brokerComputer;
    if (reset) {
        endResetModel();
    }
    return reset;
}

int ComputerModel::brokerTargetIndex()
{
    const QString uuid = m_ComputerManager->brokerTargetUuid();
    if (uuid.isEmpty()) {
        return -1;
    }
    for (int i = 0; i < computerCount(); i++) {
        NvComputer* computer = computerAt(i);
        QReadLocker lock(&computer->lock);
        if (computer->uuid == uuid) {
            return i;
        }
    }
    return -1;
}

int ComputerModel::connectState(int computerIndex)
{
    NvComputer* computer = computerAt(computerIndex);
    if (computer == nullptr) {
        return -1;
    }
    QReadLocker lock(&computer->lock);
    if (computer->state == NvComputer::CS_ONLINE) {
        return computer->authorizationState == NvComputer::AS_AUTHORIZED ? 3 : 2;
    }
    return computer->state == NvComputer::CS_OFFLINE ? 1 : 0;
}

bool ComputerModel::hostPlatformKnown(int computerIndex)
{
    return m_ComputerManager->hostPlatformKnown(computerAt(computerIndex));
}

void ComputerModel::respondToAuthenticationTakeover(bool accepted)
{
    if (m_AuthenticationTakeover) m_AuthenticationTakeover->respond(accepted);
}

void ComputerModel::respondToHostTrust(bool accepted)
{
    if (m_HostTrustDecision) m_HostTrustDecision->respond(accepted);
}

void ComputerModel::handleComputerStateChanged(NvComputer* computer)
{
    if (!reloadComputers()) {
        // Let the view know that this specific computer changed
        int index = m_Computers.indexOf(computer);
        if (index >= 0) {
            emit dataChanged(createIndex(index, 0), createIndex(index, 0));
        }
    }
}
