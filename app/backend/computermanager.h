#pragma once

#include "pollingthread.h"

#include "nvcomputer.h"
#include "authenticationtakeover.h"
#include "settings/streamingpreferences.h"

#include <qmdnsengine/server.h>
#include <qmdnsengine/cache.h>
#include <qmdnsengine/browser.h>
#include <qmdnsengine/service.h>
#include <qmdnsengine/resolver.h>

#include <QThread>
#include <QReadWriteLock>
#include <QMutex>
#include <QSettings>
#include <QRunnable>
#include <QSet>
#include <QTimer>
#include <QVariantMap>
#include <QWaitCondition>

class ComputerManager;

class DelayedFlushThread : public QThread
{
    Q_OBJECT

public:
    DelayedFlushThread(ComputerManager* cm)
        : m_ComputerManager(cm)
    {
        setObjectName("CM Delayed Flush Thread");
    }

    void run();

private:
    ComputerManager* m_ComputerManager;
};

class MdnsPendingComputer : public QObject
{
    Q_OBJECT

public:
    explicit MdnsPendingComputer(const QSharedPointer<QMdnsEngine::Server> server,
                                 const QMdnsEngine::Service& service)
        : m_Hostname(service.hostname()),
          m_Port(service.port()),
          m_ServerWeak(server),
          m_Resolver(nullptr)
    {
        // Start resolving
        resolve();
    }

    virtual ~MdnsPendingComputer()
    {
        delete m_Resolver;
    }

    QString hostname()
    {
        return m_Hostname;
    }

    uint16_t port()
    {
        return m_Port;
    }

private slots:
    void handleResolvedTimeout()
    {
        if (m_Addresses.isEmpty()) {
            if (m_Retries-- > 0) {
                // Try again
                qInfo() << "Resolving" << hostname() << "timed out. Retrying...";
                resolve();
            }
            else {
                qWarning() << "Giving up on resolving" << hostname() << "after repeated failures";
                cleanup();
            }
        }
        else {
            Q_ASSERT(!m_Addresses.isEmpty());
            emit resolvedHost(this, m_Addresses);
        }
    }

    void handleResolvedAddress(const QHostAddress& address)
    {
        m_Addresses.push_back(address);
    }

signals:
    void resolvedHost(MdnsPendingComputer*,QVector<QHostAddress>&);

private:
    void cleanup()
    {
        // Delete our resolver, so we're guaranteed that nothing is referencing m_Server.
        delete m_Resolver;
        m_Resolver = nullptr;

        // Now delete our strong reference that we held on behalf of m_Resolver.
        // The server may be destroyed after we make this call.
        m_Server.reset();
    }

    void resolve()
    {
        // Clean up any existing resolver object and server references
        cleanup();

        // Re-acquire a strong reference if the server still exists.
        m_Server = m_ServerWeak.toStrongRef();
        if (!m_Server) {
            return;
        }

        m_Resolver = new QMdnsEngine::Resolver(m_Server.data(), m_Hostname);
        connect(m_Resolver, &QMdnsEngine::Resolver::resolved,
                this, &MdnsPendingComputer::handleResolvedAddress);
        QTimer::singleShot(2000, this, &MdnsPendingComputer::handleResolvedTimeout);
    }

    QByteArray m_Hostname;
    uint16_t m_Port;
    QWeakPointer<QMdnsEngine::Server> m_ServerWeak;
    QSharedPointer<QMdnsEngine::Server> m_Server;
    QMdnsEngine::Resolver* m_Resolver;
    QVector<QHostAddress> m_Addresses;
    int m_Retries = 10;
};

class ComputerPollingEntry
{
public:
    ComputerPollingEntry()
        : m_ActiveThread(nullptr)
    {

    }

    virtual ~ComputerPollingEntry()
    {
        interrupt();

        // interrupt() should have taken care of this
        Q_ASSERT(m_ActiveThread == nullptr);

        for (PollingThread* thread : std::as_const(m_InactiveList)) {
            thread->wait();
            delete thread;
        }
    }

    bool isActive()
    {
        cleanInactiveList();

        return m_ActiveThread != nullptr;
    }

    void setActiveThread(PollingThread* thread)
    {
        cleanInactiveList();

        Q_ASSERT(!isActive());
        m_ActiveThread = thread;
    }

    void interrupt()
    {
        cleanInactiveList();

        if (m_ActiveThread != nullptr) {
            // Interrupt the active thread
            m_ActiveThread->stop();

            // Place it on the inactive list awaiting death
            m_InactiveList.append(m_ActiveThread);

            m_ActiveThread = nullptr;
        }
    }

private:
    void cleanInactiveList()
    {
        QMutableListIterator<PollingThread*> i(m_InactiveList);

        // Reap any threads that have finished
        while (i.hasNext()) {
            i.next();

            PollingThread* thread = i.value();
            if (thread->isFinished()) {
                delete thread;
                i.remove();
            }
        }
    }

    PollingThread* m_ActiveThread;
    QList<PollingThread*> m_InactiveList;
};

class ComputerManager : public QObject
{
    Q_OBJECT

    friend class DeferredHostDeletionTask;
    friend class PendingAddTask;
    friend class PendingAuthenticationTask;
    friend class DelayedFlushThread;

public:
    explicit ComputerManager(StreamingPreferences* prefs);

    virtual ~ComputerManager();

    Q_INVOKABLE void startPolling();

    Q_INVOKABLE void stopPollingAsync();

    Q_INVOKABLE QStringList plankVirtualModeChoices() const;
    Q_INVOKABLE int probeHostPlatform(QString address);

    Q_INVOKABLE void addNewHostManually(QString address, QString nickname = QString(),
                                        int hostLayout = 0, int virtualMode1 = 9,
                                        int virtualMode2 = 1,
                                        int scaling = 0,
                                        int videoProfile = StreamingPreferences::PLANK_PROFILE_NVENC_HEVC_10BIT_444,
                                        int captureSource = 0,
                                        QVariantList profileBitratesKbps = QVariantList(),
                                        QString clientDisplays = QStringLiteral("current"));

    // Remote access: a transient bookmark for a leased relay endpoint
    // (endpoint:port). Never persisted, never reused: earlier broker bookmarks
    // are retired first. UI thread only.
    // hostCertSha256 is the broker-vouched hex SHA-256 of the host's TLS leaf
    // certificate; every request to this endpoint must match it.
    // Returns an empty string on success, otherwise a user-facing reason.
    // On success brokerTargetUuid() names the entry to connect to: the new
    // bookmark, or a saved bookmark at the same address and port (direct
    // route), which is then left untouched.
    Q_INVOKABLE QString addBrokerHost(QString hostId, QString endpoint, int port,
                                      QString nickname, QString hostCertSha256);

    // Remote access, per workstation stream settings (per user, QSettings
    // keyed by the broker host id). Precedence at lease time: these explicit
    // settings, then the settings of a saved bookmark for the same
    // workstation, then Auto. The returned map has: source ("saved",
    // "inherited" or "auto"), autoMask, scalingChoice, hostLayoutChoice,
    // virtualMode1Choice, virtualMode2Choice, videoProfile, captureSource,
    // clientDisplays, profileBitratesKbps, hostPlatform (0 unknown, 1 Linux,
    // 2 macOS), autoSummary, lastResult.
    // hostName is the broker's display name (used to find a saved bookmark).
    Q_INVOKABLE QVariantMap brokerHostSettings(QString hostId, QString hostName);

    Q_INVOKABLE bool saveBrokerHostSettings(QString hostId, int scalingChoice,
                                            int hostLayoutChoice,
                                            int virtualMode1Choice,
                                            int virtualMode2Choice,
                                            int videoProfile, int captureSource,
                                            QVariantList profileBitratesKbps,
                                            int autoMask,
                                            QString clientDisplays = QStringLiteral("current"));

    // "Reset to Auto": forget the per-workstation settings.
    Q_INVOKABLE void resetBrokerHostSettings(QString hostId);

    // UI thread, before sign-in and before a Session is created for the
    // computer: finishes inheriting by host uuid and resolves every setting
    // that is on Auto (only broker bookmarks use Auto on this line).
    // beforeSession is false for the call at sign-in, which leaves a pending
    // Auto fallback for the Session that follows.
    void prepareStreamSettings(NvComputer* computer, bool beforeSession = true);

    // What Auto would choose now, as text; empty when nothing is on Auto.
    QString autoPreviewSummary(NvComputer* computer);

    // The host refused the stream settings (400), or the Session refused them
    // before launch (profile not advertised, not decodable here). When
    // capture/encoding are on Auto and a further combination exists, switch
    // to it, mark it for the replacement connect and return true (at most
    // PlankAutoPick::MaximumFallbacks times per connect).
    // Thread-safe (called from the session thread).
    bool advanceAutoSettings(NvComputer* computer);

    // False while a remote access bookmark on Auto cannot tell its host
    // platform yet (no settled serverinfo and nothing cached for that
    // workstation): the one-click connect waits a little for the next poll
    // before resolving Auto. True for everything else.
    bool hostPlatformKnown(NvComputer* computer);

    // A launch with this capture/encoding combination was accepted: remember
    // it per workstation (per user) so Auto tries it first next time.
    // Thread-safe (called from the session thread).
    void rememberWorkingCombination(NvComputer* computer);

    // Optimise for this PC: forget the remembered result so the next connect
    // evaluates Auto again and stores the new outcome. Broker workstations are
    // addressed by host id, saved bookmarks by their uuid.
    Q_INVOKABLE void resetAutoResult(QString kind, QString id);

    // Text of the stored result ("H.264 ... , 2560x1440, 35.0 Mbps"), or empty.
    Q_INVOKABLE QString autoResultSummary(QString kind, QString id);

    // Remote access: drop every transient broker bookmark (sign-out).
    Q_INVOKABLE void removeBrokerHosts();

    // Remote access: uuid of the entry the last granted lease connects to;
    // empty when there is none (cleared with the broker bookmarks).
    QString brokerTargetUuid();

    // Sign-in prefill: the bookmark's remembered name, or for a broker lease
    // the name remembered for that workstation (admin opt-in, as bookmarks)
    // and else the broker sign-in name.
    QString rememberedUsername(NvComputer* computer);

    bool editManualBookmark(NvComputer* computer, QString address, QString nickname,
                            QString scalingMode,
                            QString hostLayout, QString virtualMode1,
                            QString virtualMode2,
                            int videoProfile, int captureSource,
                            const QVariantList& profileBitratesKbps,
                            const QString& clientDisplays = QStringLiteral("current"));

    void addNewHost(NvAddress address, bool mdns, QString name = QString(), NvAddress mdnsIpv6Address = NvAddress());

    void authenticateHost(NvComputer* computer, QString username, QString password,
                          bool allowTakeoverPrompt = false);

    bool takePlankReconnectCredentials(NvComputer* computer,
                                                QString& username,
                                                QString& password);

    QVector<NvComputer*> getComputers();

    // computer is deleted inside this call
    void deleteHost(NvComputer* computer);

    void renameHost(NvComputer* computer, QString name);

    void clientSideAttributeUpdated(NvComputer* computer);

signals:
    // The set of computers changed without a particular computer to name.
    void computerListChanged();
    void hostPlatformDetected(int requestId, QString address, int platform, int displayPolicy);
    void computerStateChanged(NvComputer* computer);

    // rejection: 0 = not a credential refusal, 1 = PAM denied the credentials
    void authenticationCompleted(NvComputer* computer, QString error, int rejection);
    void authenticationTakeoverRequested(NvComputer* computer, AuthenticationTakeover decision);
    void authenticationTrustRequested(NvComputer* computer, QString endpoint, QString previousKey,
                                      QString replacementKey, AuthenticationTakeover decision);
    void authenticationCancelled(NvComputer* computer);

    void computerAddCompleted(QVariant success);

private slots:
    void handleAboutToQuit();

    void handleComputerStateChanged(NvComputer* computer);

    void handleMdnsServiceResolved(MdnsPendingComputer* computer, QVector<QHostAddress>& addresses);

private:
    void saveHosts();

    void retireBrokerHosts();

    void rememberBrokerUsername(NvComputer* computer, const QString& username);

    void saveHost(NvComputer* computer);

    QHostAddress getBestGlobalAddressV6(QVector<QHostAddress>& addresses);

    void startPollingComputer(NvComputer* computer);

    // False (and nothing stored) for a retired remote bookmark.
    bool rememberPlankReconnectCredentials(NvComputer* computer,
                                                     QString username,
                                                     QString password);

    StreamingPreferences* m_Prefs;
    bool m_HostPlatformProbePending = false;
    int m_HostPlatformProbeSequence = 0;
    int m_PollingRef;
    QReadWriteLock m_Lock;
    QMap<QString, NvComputer*> m_KnownHosts;
    QVector<NvComputer*> m_RetiredBrokerHosts; // protected by m_Lock; freed at exit
    QString m_BrokerTargetUuid; // protected by m_Lock
    QMutex m_ReconnectCredentialLock;
    QSet<NvComputer*> m_RetiredForCredentials; // guarded by m_ReconnectCredentialLock
    QMap<NvComputer*, QPair<QString, QString>> m_ReconnectCredentials;
    QMap<QString, ComputerPollingEntry*> m_PollEntries;
    QHash<QString, NvComputer> m_LastSerializedHosts; // Protected by m_DelayedFlushMutex
    QSharedPointer<QMdnsEngine::Server> m_MdnsServer;
    QMdnsEngine::Browser* m_MdnsBrowser;
    QVector<MdnsPendingComputer*> m_PendingResolution;
    DelayedFlushThread* m_DelayedFlushThread;
    QMutex m_DelayedFlushMutex; // Lock ordering: Must never be acquired while holding NvComputer lock
    QWaitCondition m_DelayedFlushCondition;
    bool m_NeedsDelayedFlush;
};
