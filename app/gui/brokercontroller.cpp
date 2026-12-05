#include "brokercontroller.h"

#include "backend/brokerdevicekey.h"
#include "backend/brokersessionstore.h"
#include "settings/plankclientpolicy.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QUuid>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QSaveFile>
#include <QStandardPaths>
#include <QPointer>
#include <QSettings>
#include <QThreadPool>
#include <QVariantMap>
#include <QtDebug>

#define SER_BROKER_ADDRESS "broker/address"
#define SER_BROKER_PINS "broker/pins"
#define SER_BROKER_LAST_USERNAME "broker/last-username"
#define SER_UI_LAST_PAGE "ui/last-page"
#define SER_BROKER_SHOW "broker/show"

// Optional built-in default broker, injected at packaging time (never committed):
// a header defining PLANK_STUDIO_BROKER_ADDRESS ("host:port") and
// PLANK_STUDIO_BROKER_PINS (comma/newline separated SPKI SHA-256 pins).
// Precedence: the admin policy file, then this built-in default, then the
// user's own settings. Both the policy file and the built-in default lock the
// settings in the UI ("managed by your administrator").
#if defined(__has_include)
#  if __has_include("studio_broker_defaults.h")
#    include "studio_broker_defaults.h"
#  endif
#endif

namespace {
// Monotonic milliseconds: lease timing must not follow wall clock changes.
qint64 nowMs()
{
    static const QElapsedTimer monotonic = []() {
        QElapsedTimer timer;
        timer.start();
        return timer;
    }();
    return monotonic.elapsed();
}

constexpr int MaximumCachedImages = 64;
}

QString BrokerController::thumbDirectory()
{
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) +
            QStringLiteral("/broker-thumbs");
}

QByteArray BrokerController::readCachedImage(const QString& sha256)
{
    if (!PlankBroker::isCanonicalSha256Hex(sha256)) {
        return QByteArray();
    }
    const QString path = thumbDirectory() + QLatin1Char('/') + sha256 + QStringLiteral(".png");
    QFile file(path);
    if (!file.exists()) {
        return QByteArray();
    }
    QByteArray png;
    if (file.open(QIODevice::ReadOnly) && file.size() <= PlankBroker::MaximumHostImageBytes) {
        png = file.readAll();
    }
    file.close();

    // Re-verify through the same checks as a fresh download.
    const QByteArray wrapper = QByteArray("{\"type\":\"image/png\",\"sha256\":\"") + sha256.toLatin1() +
            "\",\"data\":\"" + png.toBase64() + "\"}";
    QByteArray verified;
    if (png.isEmpty() || wrapper.size() > PlankBroker::MaximumReplyBytes ||
            !PlankBroker::parseHostImage(wrapper, sha256, verified)) {
        QFile::remove(path);
        return QByteArray();
    }
    return verified;
}

QImage BrokerImageProvider::requestImage(const QString& id, QSize* size, const QSize& requestedSize)
{
    QImage image;
    const QByteArray png = BrokerController::readCachedImage(id);
    if (!png.isEmpty() && image.loadFromData(png, "PNG")) {
        if (requestedSize.isValid() && requestedSize.width() > 0 && requestedSize.height() > 0) {
            image = image.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
    }
    if (size != nullptr) {
        *size = image.size();
    }
    return image;
}

BrokerController::BrokerController(QObject* parent)
    : QObject(parent)
{
    // The platform secret store (Secret Service on Linux, keychain on macOS,
    // DPAPI files on Windows) can block for seconds, so every call to it runs
    // on this one worker thread: off the UI thread, and strictly in order
    // (a clear queued after a save really runs after it).
    m_StorePool.setMaxThreadCount(1);
    loadSettings();

    m_KeepaliveTimer.setSingleShot(true);
    connect(&m_KeepaliveTimer, &QTimer::timeout, this, &BrokerController::sendKeepalive);

    // A stored device-bound session is resumed silently once the UI exists.
    QTimer::singleShot(0, this, &BrokerController::resumeSession);

    // Best effort: end the broker session (and its leases) when the client
    // quits, unless the session was stored for the next start (device-bound
    // sessions are meant to outlive the app). Short timeout so quitting is
    // never held up by the network.
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, [this]() {
        if (m_Token.isEmpty()) {
            return;
        }
        if (m_SessionStored) {
            // The stored session carries on at the next start, but a relay
            // lease does not: stop renewing it and drop its bookmark.
            if (!m_LeaseHostId.isEmpty()) {
                stopKeepalive();
                emit leaseEnded();
            }
            return;
        }
        PlankBrokerClient::Config config = clientConfig();
        config.requestTimeoutMs = 3000;
        try {
            PlankBrokerClient(config).logout(m_Token);
        } catch (const PlankBrokerError&) {
            // The session also expires on the broker by itself.
        }
        // Quitting: no signals to the UI, just drop the state.
        stopKeepalive();
        ++m_Generation;
        m_Token.clear();
    });
}

PlankBrokerClient::Config BrokerController::clientConfig() const
{
    PlankBrokerClient::Config config;
    config.host = m_Host;
    config.port = m_Port;
    config.pins = m_Pins;
    // Device binding (section 14.2): the key hook for sign-in, the request
    // signer only for a session that is bound.
    BrokerDeviceKey::applyDeviceHooks(config, m_DeviceBound);
    return config;
}

void BrokerController::loadSettings()
{
    QString host;
    quint16 port = PlankBroker::DefaultPort;
    QStringList pins;

    // The admin policy file wins over anything entered here.
    const PlankClientPolicy policy;
    QString address = policy.brokerAddress();
    QStringList policyPins = policy.brokerPins();
    m_Managed = !address.isEmpty() || !policyPins.isEmpty();

#if defined(PLANK_STUDIO_BROKER_ADDRESS) && defined(PLANK_STUDIO_BROKER_PINS)
    if (!m_Managed) {
        address = QStringLiteral(PLANK_STUDIO_BROKER_ADDRESS);
        policyPins = PlankBroker::parsePinList(QStringLiteral(PLANK_STUDIO_BROKER_PINS));
        m_Managed = true;
    }
#endif

    if (m_Managed) {
        pins = PlankBroker::normalizePins(policyPins);
    }
    else {
        QSettings settings;
        address = settings.value(SER_BROKER_ADDRESS).toString();
        pins = PlankBroker::parsePinList(settings.value(SER_BROKER_PINS).toString());
    }

    if (!PlankBroker::parseBrokerAddress(address, host, port)) {
        host.clear();
        port = PlankBroker::DefaultPort;
    }

    m_Host = host;
    m_Port = port;
    m_Pins = pins;
}

bool BrokerController::remoteAccessShown() const
{
    return QSettings().value(SER_BROKER_SHOW, false).toBool();
}

void BrokerController::setRemoteAccessShown(bool shown)
{
    if (shown == remoteAccessShown()) {
        return;
    }
    QSettings().setValue(SER_BROKER_SHOW, shown);
    emit settingsChanged();
}

bool BrokerController::offered() const
{
    // Remote access is offered once a broker is configured (admin policy,
    // built-in default or the user's own settings), or when the user asked
    // for the button in Settings so they can enter the broker settings.
    return configured() || remoteAccessShown();
}

bool BrokerController::configured() const
{
    return !m_Host.isEmpty() && m_Port != 0 && !m_Pins.isEmpty();
}

QString BrokerController::brokerAddress() const
{
    return m_Host.isEmpty() ? QString() : PlankBroker::formatBrokerAddress(m_Host, m_Port);
}

QString BrokerController::saveSettings(QString address, QString pins)
{
    if (m_Managed) {
        return tr("The broker settings are managed by your administrator and cannot be changed here.");
    }
    if (signedIn()) {
        return tr("Sign out before changing the broker settings.");
    }

    QString host;
    quint16 port = PlankBroker::DefaultPort;
    const bool noAddress = address.trimmed().isEmpty();
    if (!noAddress && !PlankBroker::parseBrokerAddress(address, host, port)) {
        return tr("The broker address must be a host name or IPv4 address, optionally with :port (for example broker.example.org:29000).");
    }

    QStringList rejected;
    const QStringList parsedPins = PlankBroker::parsePinList(pins, &rejected);
    if (!rejected.isEmpty()) {
        return tr("A broker key is not a SHA-256 value (64 hex digits, colons allowed): %1").arg(rejected.first());
    }

    QSettings settings;
    if (noAddress && parsedPins.isEmpty()) {
        settings.remove(SER_BROKER_ADDRESS);
        settings.remove(SER_BROKER_PINS);
    }
    else {
        settings.setValue(SER_BROKER_ADDRESS, noAddress ? QString() : PlankBroker::formatBrokerAddress(host, port));
        settings.setValue(SER_BROKER_PINS, parsedPins.join(QLatin1Char('\n')));
    }

    loadSettings();
    emit settingsChanged();
    resumeSession();
    return QString();
}

void BrokerController::setBusy(bool busy)
{
    if (m_Busy != busy) {
        m_Busy = busy;
        emit busyChanged();
    }
}

// Forget the session without telling the broker.
void BrokerController::clearSession()
{
    stopKeepalive();
    ++m_Generation;
    m_Token.fill(QChar('\0'));
    m_Token.clear();
    m_Username.clear();
    m_DeviceBound = false;
    m_SessionStored = false;
    m_StorePool.start([]() { BrokerSessionStore::clearAllExcept(QString()); });
    m_Hosts.clear();
    m_LayoutPrefix.clear();
    m_SavedLayout = BrokerLayout::Layout();
    rebuildLayout();
    m_ImageQueue.clear();
    m_ImageFailed.clear();
    m_ImageFetching = false;
    m_Busy = false;
    emit signedInChanged();
    emit hostsChanged();
    emit busyChanged();
    emit sessionEnded();
}

void BrokerController::signOutLocally(const QString& message)
{
    const bool wasSignedIn = signedIn();
    clearSession();
    if (wasSignedIn && !message.isEmpty()) {
        emit noticeRaised(message);
    }
}

void BrokerController::handleBearerFailure(const PlankBrokerError::Kind kind, int retryAfter)
{
    const PlankBrokerError error(kind, retryAfter);
    if (kind == PlankBrokerError::SessionExpired) {
        signOutLocally(error.userMessage());
    }
    else {
        emit errorOccurred(error.userMessage());
    }
}

QString BrokerController::lastUsername() const
{
    QSettings settings;
    return settings.value(SER_BROKER_LAST_USERNAME).toString();
}

QString BrokerController::lastPage() const
{
    QSettings settings;
    return settings.value(SER_UI_LAST_PAGE).toString();
}

void BrokerController::setLastPage(QString page)
{
    if (page != QLatin1String("pc") && page != QLatin1String("broker")) {
        return;
    }
    QSettings settings;
    settings.setValue(SER_UI_LAST_PAGE, page);
}

// Settings key prefix for this broker and user: a hash, so no address or user
// name characters end up in key names.
QString BrokerController::layoutKeyPrefix() const
{
    if (m_Username.isEmpty()) {
        return QString();
    }
    const QByteArray id = (brokerAddress() + QLatin1Char('\n') + m_Username).toUtf8();
    return QStringLiteral("broker/layout/") +
           QString::fromLatin1(QCryptographicHash::hash(id, QCryptographicHash::Sha256).toHex().left(24));
}

int BrokerController::tileSize() const
{
    const QString prefix = layoutKeyPrefix();
    if (prefix.isEmpty()) {
        return 200;
    }
    QSettings settings;
    return qBound(120, settings.value(prefix + QStringLiteral("/tileSize"), 200).toInt(), 420);
}

void BrokerController::setTileSize(int size)
{
    const QString prefix = layoutKeyPrefix();
    if (prefix.isEmpty()) {
        return;
    }
    QSettings settings;
    settings.setValue(prefix + QStringLiteral("/tileSize"), qBound(120, size, 420));
}

// Merges the saved arrangement (loaded when the user changes) with the live
// host list and rebuilds what QML shows. Nothing is written here: a short or
// empty list from the broker must not wipe the saved order, so only the user's
// own changes (commitLayout) save.
void BrokerController::rebuildLayout()
{
    const QString prefix = layoutKeyPrefix();
    if (prefix != m_LayoutPrefix) {
        m_LayoutPrefix = prefix;
        m_SavedLayout = BrokerLayout::Layout();
        if (!prefix.isEmpty()) {
            QSettings settings;
            m_SavedLayout = BrokerLayout::parse(settings.value(prefix + QStringLiteral("/items")).toString().toUtf8());
        }
    }
    QStringList ids;
    QHash<QString, QVariantMap> byId;
    for (const QVariant& value : m_Hosts) {
        const QVariantMap host = value.toMap();
        ids.append(host.value(QStringLiteral("id")).toString());
        byId.insert(ids.last(), host);
    }
    m_LiveIds = ids;
    m_FullLayout = BrokerLayout::merge(m_SavedLayout, ids);
    m_Layout = BrokerLayout::visible(m_FullLayout, ids);

    auto inUse = [](const QVariantMap& host) {
        return host.value(QStringLiteral("busy")).toBool() ||
               !host.value(QStringLiteral("connectedUsers")).toStringList().isEmpty();
    };
    QVariantList items;
    for (const BrokerLayout::Item& item : m_Layout.items) {
        QVariantMap entry;
        entry.insert(QStringLiteral("id"), item.id);
        if (item.isFolder) {
            QVariantList members;
            int busyCount = 0;
            for (const QString& id : item.hosts) {
                members.append(byId.value(id));
                busyCount += inUse(byId.value(id)) ? 1 : 0;
            }
            entry.insert(QStringLiteral("kind"), QStringLiteral("folder"));
            entry.insert(QStringLiteral("name"), item.name);
            entry.insert(QStringLiteral("members"), members);
            entry.insert(QStringLiteral("memberCount"), members.size());
            entry.insert(QStringLiteral("inUseCount"), busyCount);
        }
        else {
            entry.insert(QStringLiteral("kind"), QStringLiteral("host"));
            entry.insert(QStringLiteral("name"), byId.value(item.id).value(QStringLiteral("name")));
            entry.insert(QStringLiteral("host"), byId.value(item.id));
        }
        items.append(entry);
    }
    m_LayoutItems = items;
    emit layoutChanged();
}

// A change the user made (applied to the full arrangement, so workstations
// missing from the current list keep their place): it becomes the saved one.
void BrokerController::commitLayout(const BrokerLayout::Layout& layout)
{
    m_SavedLayout = layout;
    if (!m_LayoutPrefix.isEmpty()) {
        QSettings settings;
        settings.setValue(m_LayoutPrefix + QStringLiteral("/items"), QString::fromUtf8(BrokerLayout::toJson(layout)));
    }
    rebuildLayout();
}

void BrokerController::moveItem(QString containerId, QString itemId, bool isFolder, int toIndex)
{
    BrokerLayout::Layout layout = m_FullLayout;
    // toIndex is the index of the tile the item is dropped before, as the
    // user sees it (workstations that are not live are not in that list).
    const bool moved = containerId.isEmpty()
        ? BrokerLayout::moveTopLevelVisible(layout, m_LiveIds, itemId, isFolder, toIndex)
        : BrokerLayout::moveInFolderVisible(layout, m_LiveIds, containerId, itemId, toIndex);
    if (moved) {
        commitLayout(layout);
    }
}

QString BrokerController::createFolder(QString draggedHostId, QString targetHostId)
{
    BrokerLayout::Layout layout = m_FullLayout;
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!BrokerLayout::createFolder(layout, draggedHostId, targetHostId, id, tr("Folder"))) {
        return QString();
    }
    commitLayout(layout);
    return id;
}

void BrokerController::addToFolder(QString hostId, QString folderId)
{
    BrokerLayout::Layout layout = m_FullLayout;
    if (BrokerLayout::addToFolder(layout, hostId, folderId)) {
        commitLayout(layout);
    }
}

void BrokerController::moveOutOfFolder(QString hostId)
{
    BrokerLayout::Layout layout = m_FullLayout;
    if (BrokerLayout::removeFromFolder(layout, hostId)) {
        commitLayout(layout);
    }
}

void BrokerController::removeFolder(QString folderId)
{
    BrokerLayout::Layout layout = m_FullLayout;
    if (BrokerLayout::removeFolder(layout, folderId)) {
        commitLayout(layout);
    }
}

void BrokerController::renameFolder(QString folderId, QString name)
{
    BrokerLayout::Layout layout = m_FullLayout;
    if (BrokerLayout::renameFolder(layout, folderId, name)) {
        commitLayout(layout);
    }
}

void BrokerController::signIn(QString username, QString password)
{
    if (m_Busy || signedIn()) {
        password.fill(QChar('\0'));
        return;
    }

    username = PlankBroker::normalizeUsername(username);
    if (!configured()) {
        password.fill(QChar('\0'));
        emit signInFailed(PlankBrokerError(PlankBrokerError::NotConfigured).userMessage());
        return;
    }
    if (!PlankBroker::isValidUsername(username) || password.isEmpty()) {
        password.fill(QChar('\0'));
        emit signInFailed(tr("Enter your username and password."));
        return;
    }

    setBusy(true);
    const PlankBrokerClient::Config config = clientConfig();
    const quint64 generation = m_Generation;
    QPointer<BrokerController> self(this);
    QThreadPool::globalInstance()->start([self, config, generation, username, password]() mutable {
        int failureKind = -1;
        int retryAfter = 0;
        PlankBroker::AuthReply reply;
        try {
            reply = PlankBrokerClient(config).signIn(username, password);
        } catch (const PlankBrokerError& error) {
            failureKind = error.kind();
            retryAfter = error.retryAfter();
        }
        password.fill(QChar('\0'));
        QMetaObject::invokeMethod(qApp, [self, generation, username, failureKind, retryAfter, reply]() {
            if (!self || self->m_Generation != generation) {
                return;
            }
            self->setBusy(false);
            if (failureKind >= 0) {
                emit self->signInFailed(PlankBrokerError(static_cast<PlankBrokerError::Kind>(failureKind),
                                                         retryAfter).userMessage());
                return;
            }
            self->m_Token = reply.sessionToken;
            self->m_Username = reply.username.isEmpty() ? username : reply.username;
            // The broker confirms binding in its reply; if it did not bind
            // (no key here, or an older broker) this is today's in-memory
            // session. A bound one is stored in the platform secret store to
            // survive restarts.
            self->m_DeviceBound = reply.deviceBound;
            self->m_SessionStored = false;
            {
                // Off the UI thread, in order after any earlier store work.
                // Only the record just written (if any) may remain.
                const bool bound = reply.deviceBound;
                const QString storeAddress = self->brokerAddress();
                const QStringList storePins = self->m_Pins;
                BrokerSessionStore::Saved saved;
                saved.username = self->m_Username;
                saved.token = self->m_Token;
                saved.deviceBound = true;
                self->m_StorePool.start([self, generation, bound, storeAddress, storePins, saved]() {
                    const bool stored = bound && BrokerSessionStore::save(storeAddress, storePins, saved);
                    BrokerSessionStore::clearAllExcept(stored ? storeAddress : QString());
                    if (!bound) {
                        return;
                    }
                    QMetaObject::invokeMethod(qApp, [self, generation, stored]() {
                        if (!self || self->m_Generation != generation) {
                            return;
                        }
                        self->m_SessionStored = stored;
                        if (!stored) {
                            qWarning() << "Remote access: could not store the session; it stays in memory";
                        }
                    }, Qt::QueuedConnection);
                });
            }
            {
                // Remember the user name only (never the password).
                QSettings settings;
                settings.setValue(SER_BROKER_LAST_USERNAME, self->m_Username);
            }
            emit self->signedInChanged();
            if (reply.deviceKeyTrouble && !reply.deviceBound) {
                emit self->statusNote(BrokerController::tr("The security chip had a problem, so this sign-in will not be remembered on this computer. Sign out and in again to retry."));
            }
            self->refreshHosts();
        }, Qt::QueuedConnection);
    });
}

// Resumes the stored device-bound session for the configured broker: /v1/hosts
// with the stored token and a device proof. A refused session (expired,
// revoked, key gone) is deleted and the sign-in page simply stays; trouble
// reaching the broker keeps it so the next start or refresh can retry.
void BrokerController::resumeSession()
{
    if (m_Busy || m_ResumeLoading || signedIn() || !configured()) {
        return;
    }
    // Reading the secret store can block, so it runs on the store thread; the
    // resume itself starts only after the load finished (m_ResumeLoading keeps
    // a second resume from starting meanwhile).
    m_ResumeLoading = true;
    const quint64 generation = m_Generation;
    const QString address = brokerAddress();
    const QStringList pins = m_Pins;
    QPointer<BrokerController> self(this);
    m_StorePool.start([self, generation, address, pins]() {
        BrokerSessionStore::Saved saved;
        bool loaded = false;
        if (BrokerSessionStore::isAvailable()) {
            loaded = BrokerSessionStore::load(address, pins, saved);
            if (!loaded || !saved.deviceBound) {
                // Unbound sessions are never stored; a stray record is not trusted.
                if (!saved.token.isEmpty()) BrokerSessionStore::clear(address);
                loaded = false;
            }
        }
        QMetaObject::invokeMethod(qApp, [self, generation, loaded, saved]() {
            if (!self) {
                return;
            }
            self->m_ResumeLoading = false;
            if (!loaded || self->m_Generation != generation || self->m_Busy || self->signedIn()) {
                return;
            }
            self->startResume(saved);
        }, Qt::QueuedConnection);
    });
}

void BrokerController::startResume(const BrokerSessionStore::Saved& saved)
{
    setBusy(true);
    PlankBrokerClient::Config config = clientConfig();
    BrokerDeviceKey::applyDeviceHooks(config, true);
    const quint64 generation = m_Generation;
    const QString address = brokerAddress();
    QPointer<BrokerController> self(this);
    QThreadPool::globalInstance()->start([self, config, generation, address, saved]() {
        int failureKind = -1;
        int retryAfter = 0;
        QVector<PlankBroker::Host> hosts;
        try {
            hosts = PlankBrokerClient(config).hosts(saved.token);
        } catch (const PlankBrokerError& error) {
            failureKind = error.kind();
            retryAfter = error.retryAfter();
        }
        QMetaObject::invokeMethod(qApp, [self, generation, address, saved, failureKind, retryAfter, hosts]() {
            if (!self || self->m_Generation != generation) {
                return;
            }
            self->setBusy(false);
            if (failureKind == PlankBrokerError::SessionExpired || failureKind == PlankBrokerError::Denied) {
                self->m_StorePool.start([address]() { BrokerSessionStore::clear(address); });
                return;
            }
            if (failureKind == PlankBrokerError::ClockWrong) {
                // Not the session's fault: keep it, ask for the clock to be fixed.
                emit self->signInFailed(PlankBrokerError(PlankBrokerError::ClockWrong).userMessage());
                return;
            }
            self->m_Token = saved.token;
            self->m_Username = saved.username;
            self->m_DeviceBound = true;
            self->m_SessionStored = true;
            emit self->signedInChanged();
            if (failureKind >= 0) {
                self->handleBearerFailure(static_cast<PlankBrokerError::Kind>(failureKind), retryAfter);
            }
            else {
                self->applyHosts(hosts);
            }
        }, Qt::QueuedConnection);
    });
}

void BrokerController::signOut()
{
    const QString token = m_Token;
    const PlankBrokerClient::Config config = clientConfig();
    clearSession();
    if (token.isEmpty()) {
        return;
    }
    // Tell the broker so it drops the session and its relay leases. Failure
    // is harmless: the session expires there by itself.
    QThreadPool::globalInstance()->start([config, token]() {
        try {
            PlankBrokerClient(config).logout(token);
        } catch (const PlankBrokerError&) {
        }
    });
}

void BrokerController::applyHosts(const QVector<PlankBroker::Host>& hosts)
{
    ++m_HostListSerial;
    QVariantList list;
    for (const PlankBroker::Host& host : hosts) {
        QString state = host.online ? tr("Online") : tr("Offline");
        if (host.online && !host.inUseBy.isEmpty()) {
            state = tr("Online, in use by %1").arg(host.inUseBy);
        }
        else if (host.online && host.busy) {
            state = tr("Online, in use");
        }
        QVariantMap entry;
        entry.insert(QStringLiteral("id"), host.id);
        entry.insert(QStringLiteral("name"), host.name);
        entry.insert(QStringLiteral("online"), host.online);
        entry.insert(QStringLiteral("busy"), host.busy);
        entry.insert(QStringLiteral("inUseBy"), host.inUseBy);
        entry.insert(QStringLiteral("connectedUsers"), host.connectedUsers);
        entry.insert(QStringLiteral("connectable"), host.connectable);
        entry.insert(QStringLiteral("reason"), host.reason);
        entry.insert(QStringLiteral("state"), state);
        entry.insert(QStringLiteral("specs"), host.specs);
        entry.insert(QStringLiteral("plankVersion"), host.plankVersion);
        entry.insert(QStringLiteral("imageSha"), host.imageSha256);
        if (!host.imageSha256.isEmpty()) {
            // A ready picture whose file was pruned or removed is not ready.
            if (m_ImageReady.contains(host.imageSha256) &&
                    !QFile::exists(thumbDirectory() + QLatin1Char('/') + host.imageSha256 + QStringLiteral(".png"))) {
                m_ImageReady.remove(host.imageSha256);
            }
            if (!m_ImageReady.contains(host.imageSha256) && !readCachedImage(host.imageSha256).isEmpty()) {
                m_ImageReady.insert(host.imageSha256);
            }
            if (m_ImageReady.contains(host.imageSha256)) {
                entry.insert(QStringLiteral("image"),
                             QStringLiteral("image://plankhost/") + host.imageSha256);
            }
            else if (!m_ImageFailed.contains(host.imageSha256)) {
                const QPair<QString, QString> wanted(host.id, host.imageSha256);
                if (!m_ImageQueue.contains(wanted)) {
                    m_ImageQueue.append(wanted);
                }
            }
        }
        list.append(entry);
    }
    m_Hosts = list;
    rebuildLayout();
    emit hostsChanged();
    fetchNextImage();
}

// Fetches one missing picture at a time, off the UI thread. A failure (older
// broker, 404, bad hash, bad image) is remembered for the session and skipped;
// only an expired session stops the queue.
void BrokerController::fetchNextImage()
{
    if (m_ImageFetching || !signedIn()) {
        return;
    }
    while (!m_ImageQueue.isEmpty() && m_ImageReady.contains(m_ImageQueue.first().second)) {
        m_ImageQueue.removeFirst();
    }
    if (m_ImageQueue.isEmpty()) {
        return;
    }
    const QPair<QString, QString> next = m_ImageQueue.takeFirst();
    m_ImageFetching = true;
    const PlankBrokerClient::Config config = clientConfig();
    const QString token = m_Token;
    const quint64 generation = m_Generation;
    QPointer<BrokerController> self(this);
    QThreadPool::globalInstance()->start([self, config, token, generation, next]() {
        int failureKind = -1;
        int retryAfter = 0;
        bool stored = false;
        try {
            const QByteArray png = PlankBrokerClient(config).hostImage(token, next.first, next.second);
            if (!png.isEmpty()) {
                QDir().mkpath(BrokerController::thumbDirectory());
                QSaveFile file(BrokerController::thumbDirectory() + QLatin1Char('/') + next.second +
                               QStringLiteral(".png"));
                if (file.open(QIODevice::WriteOnly) && file.write(png) == png.size()) {
                    stored = file.commit();
                }
            }
        } catch (const PlankBrokerError& error) {
            failureKind = error.kind();
            retryAfter = error.retryAfter();
        }
        QMetaObject::invokeMethod(qApp, [self, generation, next, failureKind, retryAfter, stored]() {
            if (!self || self->m_Generation != generation) {
                return;
            }
            self->m_ImageFetching = false;
            if (failureKind == PlankBrokerError::SessionExpired) {
                self->m_ImageQueue.clear();
                self->handleBearerFailure(PlankBrokerError::SessionExpired, retryAfter);
                return;
            }
            if (!stored) {
                // Only a definitive answer (refused, malformed, failed
                // verification) is remembered; transport trouble, rate
                // limits and busy brokers are retried on the next refresh.
                const bool transient = failureKind == PlankBrokerError::Network ||
                        failureKind == PlankBrokerError::Tls ||
                        failureKind == PlankBrokerError::RateLimited ||
                        failureKind == PlankBrokerError::ServerBusy ||
                        failureKind == PlankBrokerError::Unavailable;
                if (!transient) {
                    self->m_ImageFailed.insert(next.second);
                }
            }
            else {
                self->m_ImageReady.insert(next.second);
                self->pruneImageCache();
                const QString url = QStringLiteral("image://plankhost/") + next.second;
                for (QVariant& value : self->m_Hosts) {
                    QVariantMap entry = value.toMap();
                    if (entry.value(QStringLiteral("imageSha")).toString() == next.second) {
                        entry.insert(QStringLiteral("image"), url);
                        value = entry;
                    }
                }
                // The grid is built from the layout, not straight from the
                // host list: rebuild it, or the tiles keep the default
                // picture until the next list refresh.
                self->rebuildLayout();
                emit self->hostsChanged();
            }
            self->fetchNextImage();
        }, Qt::QueuedConnection);
    });
}

// Keeps at most 64 cached pictures, dropping the oldest that no listed host
// currently uses.
void BrokerController::pruneImageCache()
{
    QSet<QString> wanted;
    for (const QVariant& value : std::as_const(m_Hosts)) {
        wanted.insert(value.toMap().value(QStringLiteral("imageSha")).toString());
    }
    QDir dir(thumbDirectory());
    QFileInfoList files = dir.entryInfoList(QStringList() << QStringLiteral("*.png"), QDir::Files, QDir::Time);
    // QDir::Time sorts newest first.
    for (int i = files.size() - 1; i >= 0 && files.size() > MaximumCachedImages; --i) {
        if (!wanted.contains(files.at(i).completeBaseName())) {
            m_ImageReady.remove(files.at(i).completeBaseName());
            QFile::remove(files.at(i).absoluteFilePath());
            files.removeAt(i);
        }
    }
}

void BrokerController::refreshHosts()
{
    if (m_Busy || !signedIn()) {
        return;
    }

    setBusy(true);
    const PlankBrokerClient::Config config = clientConfig();
    const QString token = m_Token;
    const quint64 generation = m_Generation;
    QPointer<BrokerController> self(this);
    QThreadPool::globalInstance()->start([self, config, token, generation]() {
        int failureKind = -1;
        int retryAfter = 0;
        QVector<PlankBroker::Host> hosts;
        try {
            hosts = PlankBrokerClient(config).hosts(token);
        } catch (const PlankBrokerError& error) {
            failureKind = error.kind();
            retryAfter = error.retryAfter();
        }
        QMetaObject::invokeMethod(qApp, [self, generation, failureKind, retryAfter, hosts]() {
            if (!self || self->m_Generation != generation) {
                return;
            }
            self->setBusy(false);
            if (failureKind >= 0) {
                self->handleBearerFailure(static_cast<PlankBrokerError::Kind>(failureKind), retryAfter);
                return;
            }
            self->applyHosts(hosts);
        }, Qt::QueuedConnection);
    });
}

// The same host list fetch without the busy state: the Remote access screen
// calls this on a timer so status, pictures and versions stay current. A
// failure is ignored here; the next action the user takes reports it.
void BrokerController::refreshHostsQuietly()
{
    if (m_Busy || m_QuietRefreshing || !signedIn()) {
        return;
    }

    m_QuietRefreshing = true;
    const PlankBrokerClient::Config config = clientConfig();
    const QString token = m_Token;
    const quint64 generation = m_Generation;
    // A list applied by anything else while this one is in flight is newer.
    const quint64 listSerial = m_HostListSerial;
    QPointer<BrokerController> self(this);
    QThreadPool::globalInstance()->start([self, config, token, generation, listSerial]() {
        int failureKind = -1;
        int retryAfter = 0;
        QVector<PlankBroker::Host> hosts;
        try {
            hosts = PlankBrokerClient(config).hosts(token, true);
        } catch (const PlankBrokerError& error) {
            failureKind = error.kind();
            retryAfter = error.retryAfter();
        }
        QMetaObject::invokeMethod(qApp, [self, generation, listSerial, failureKind, retryAfter, hosts]() {
            if (!self) {
                return;
            }
            self->m_QuietRefreshing = false;
            if (self->m_Generation != generation || self->m_Busy) {
                return;
            }
            if (failureKind >= 0) {
                // An ended sign-in is handled like everywhere else (back to
                // the sign-in form); network trouble waits for the next try.
                if (failureKind == PlankBrokerError::SessionExpired) {
                    self->handleBearerFailure(PlankBrokerError::SessionExpired, retryAfter);
                }
                return;
            }
            if (self->m_HostListSerial != listSerial) {
                return;
            }
            self->applyHosts(hosts);
        }, Qt::QueuedConnection);
    });
}

void BrokerController::connectHost(QString hostId)
{
    if (m_Busy || !signedIn()) {
        return;
    }

    QString hostName = hostId;
    for (const QVariant& value : std::as_const(m_Hosts)) {
        const QVariantMap entry = value.toMap();
        if (entry.value(QStringLiteral("id")).toString() == hostId) {
            hostName = entry.value(QStringLiteral("name")).toString();
            break;
        }
    }

    setBusy(true);
    const PlankBrokerClient::Config config = clientConfig();
    const QString token = m_Token;
    const quint64 generation = m_Generation;
    QPointer<BrokerController> self(this);
    QThreadPool::globalInstance()->start([self, config, token, generation, hostId, hostName]() {
        int failureKind = -1;
        int retryAfter = 0;
        PlankBroker::Lease lease;
        try {
            lease = PlankBrokerClient(config).connect(token, hostId);
        } catch (const PlankBrokerError& error) {
            failureKind = error.kind();
            retryAfter = error.retryAfter();
        }
        QMetaObject::invokeMethod(qApp, [self, generation, hostId, hostName, failureKind, retryAfter, lease]() {
            if (!self || self->m_Generation != generation) {
                return;
            }
            self->setBusy(false);
            if (failureKind >= 0) {
                self->handleBearerFailure(static_cast<PlankBrokerError::Kind>(failureKind), retryAfter);
                return;
            }
            // One lease at a time: connecting elsewhere lets the old one lapse.
            self->startKeepalive(hostId, lease.expiresIn);
            self->m_LeaseHostName = hostName;
            // The leased endpoint:port serves PLANK TCP and UDP on the same
            // port; the host then asks for the usual PLANK sign-in (Windows
            // password + Duo), exactly as for a LAN bookmark.
            emit self->leaseGranted(hostId, lease.endpoint, lease.port, hostName, lease.hostCertSha256);
        }, Qt::QueuedConnection);
    });
}

void BrokerController::releaseLease()
{
    stopKeepalive();
}

void BrokerController::startKeepalive(const QString& hostId, int expiresIn)
{
    m_KeepaliveTimer.stop();
    ++m_LeaseSerial;
    m_KeepaliveInFlight = false;
    m_LeaseHostId = hostId;
    m_Schedule.start(nowMs(), expiresIn);
    emit leaseChanged();
    scheduleKeepalive();
}

void BrokerController::stopKeepalive()
{
    m_KeepaliveTimer.stop();
    ++m_LeaseSerial;
    m_KeepaliveInFlight = false;
    m_Schedule.stop();
    if (!m_LeaseHostId.isEmpty()) {
        m_LeaseHostId.clear();
        m_LeaseHostName.clear();
        emit leaseChanged();
    }
}

void BrokerController::scheduleKeepalive()
{
    const qint64 delay = m_Schedule.nextDelayMs(nowMs());
    if (delay < 0) {
        if (m_Schedule.active()) {
            qWarning() << "Remote access: lease keepalive missed the granted deadline";
            emit noticeRaised(tr("Remote access to this workstation could not be renewed. "
                                 "An existing connection may continue; check the network and connect again before reconnecting."));
            emit leaseEnded();
        }
        stopKeepalive();
        return;
    }
    m_KeepaliveTimer.start(static_cast<int>(delay));
}

void BrokerController::sendKeepalive()
{
    if (m_KeepaliveInFlight || !m_Schedule.active() || m_LeaseHostId.isEmpty() || m_Token.isEmpty()) {
        return;
    }
    if (m_Schedule.nextDelayMs(nowMs()) != 0) {
        scheduleKeepalive();
        return;
    }

    m_KeepaliveInFlight = true;
    const qint64 startedMs = nowMs();
    const PlankBrokerClient::Config config = clientConfig();
    const QString token = m_Token;
    const QString hostId = m_LeaseHostId;
    const quint64 generation = m_Generation;
    const quint64 serial = m_LeaseSerial;
    QPointer<BrokerController> self(this);
    QThreadPool::globalInstance()->start([self, config, token, hostId, generation, serial, startedMs]() {
        int failureKind = -1;
        int retryAfter = 0;
        int expiresIn = 0;
        try {
            expiresIn = PlankBrokerClient(config).keepalive(token, hostId);
        } catch (const PlankBrokerError& error) {
            failureKind = error.kind();
            retryAfter = error.retryAfter();
        }
        QMetaObject::invokeMethod(qApp, [self, generation, serial, startedMs, failureKind, retryAfter, expiresIn]() {
            if (!self || self->m_Generation != generation || self->m_LeaseSerial != serial) {
                return;
            }
            self->m_KeepaliveInFlight = false;
            if (failureKind < 0) {
                self->m_Schedule.recordSuccess(startedMs, expiresIn);
                self->scheduleKeepalive();
                return;
            }
            const auto kind = static_cast<PlankBrokerError::Kind>(failureKind);
            if (kind == PlankBrokerError::SessionExpired) {
                self->signOutLocally(PlankBrokerError(kind).userMessage());
            }
            else if (kind == PlankBrokerError::Denied || kind == PlankBrokerError::NotConfigured ||
                     kind == PlankBrokerError::Tls) {
                // Terminal: the lease is gone or access was withdrawn. An
                // already established stream is not interrupted by this.
                qWarning() << "Remote access: lease keepalive rejected; kind" << failureKind;
                self->emit noticeRaised(kind == PlankBrokerError::Denied ?
                    tr("Remote access to this workstation ended or is no longer authorized. "
                       "An existing connection may continue; connect again before reconnecting.") :
                    PlankBrokerError(kind).userMessage());
                self->stopKeepalive();
                emit self->leaseEnded();
            }
            else {
                // Network trouble or a short outage: retry within the lease window.
                self->m_Schedule.recordFailure(nowMs());
                self->scheduleKeepalive();
            }
        }, Qt::QueuedConnection);
    });
}
