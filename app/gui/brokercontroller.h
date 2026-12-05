#pragma once

#include "backend/plankbroker.h"
#include "backend/plankbrokerclient.h"
#include "backend/brokersessionstore.h"
#include "brokerlayout.h"

#include <QHash>
#include <QObject>
#include <QPair>
#include <QQuickImageProvider>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>
#include <QVariantList>
#include <QVector>

// QML-facing state machine for PLANK "Remote access" (broker) mode:
// broker settings, password sign-in, the host list, connect through a leased
// relay endpoint, lease keepalive and sign-out.
//
// Optional: nothing happens until a broker address and at least one SPKI pin
// are configured, and the direct LAN bookmarks never go through this class.
//
// A device-bound session (Windows: per-user non-exportable CNG key, every
// request signed) is stored with DPAPI so it survives closing PLANK and is
// resumed at start; it is deleted on sign-out or when the broker refuses it.
// An unbound session (no key, or a broker that did not bind) stays in memory
// only and is logged out on quit. No password is ever stored; it is used for
// the one sign-in request only.
// (Qt strings are copied internally, so nothing here promises to erase
// secrets from memory.)
//
// All network calls run on the global thread pool (PlankBrokerClient blocks);
// results come back on the UI thread. A generation counter drops results that
// arrive after a sign-out.
// Serves image://plankhost/<sha256> from the on-disk picture cache. Every read
// is re-verified (file size, sha256 of the bytes equals the name, decodable
// PNG of an allowed size), so a tampered cache file is never shown.
class BrokerImageProvider : public QQuickImageProvider
{
public:
    BrokerImageProvider() : QQuickImageProvider(QQuickImageProvider::Image) {}
    QImage requestImage(const QString& id, QSize* size, const QSize& requestedSize) override;
};

class BrokerController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool configured READ configured NOTIFY settingsChanged)
    Q_PROPERTY(bool managed READ managed NOTIFY settingsChanged)
    // Whether the Remote access button is offered: a broker is configured,
    // or the user turned the button on in Settings.
    Q_PROPERTY(bool offered READ offered NOTIFY settingsChanged)
    Q_PROPERTY(bool remoteAccessShown READ remoteAccessShown WRITE setRemoteAccessShown NOTIFY settingsChanged)
    Q_PROPERTY(QString brokerAddress READ brokerAddress NOTIFY settingsChanged)
    Q_PROPERTY(QString brokerPins READ brokerPins NOTIFY settingsChanged)
    Q_PROPERTY(bool signedIn READ signedIn NOTIFY signedInChanged)
    Q_PROPERTY(QString username READ username NOTIFY signedInChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QVariantList hosts READ hosts NOTIFY hostsChanged)
    Q_PROPERTY(QString leaseHostId READ leaseHostId NOTIFY leaseChanged)
    // The tiles in saved order: top-level entries, each {kind: "host", id,
    // name, host: <host entry>} or {kind: "folder", id, name, members:
    // [<host entry>...], memberCount, inUseCount}.
    Q_PROPERTY(QVariantList layoutItems READ layoutItems NOTIFY layoutChanged)

public:
    explicit BrokerController(QObject* parent = nullptr);

    bool configured() const;
    bool offered() const;
    bool remoteAccessShown() const;
    void setRemoteAccessShown(bool shown);
    // True when the address/pins come from the admin policy file and are
    // therefore read-only here.
    bool managed() const { return m_Managed; }
    QString brokerAddress() const;
    QString brokerPins() const { return m_Pins.join(QLatin1Char('\n')); }
    bool signedIn() const { return !m_Token.isEmpty(); }
    QString username() const { return m_Username; }
    bool busy() const { return m_Busy; }
    QVariantList hosts() const { return m_Hosts; }
    QString leaseHostId() const { return m_LeaseHostId; }
    QVariantList layoutItems() const { return m_LayoutItems; }

    // Validates and stores the broker address (host or host:port, default
    // 29000) and the SPKI SHA-256 pin list. Returns an error text, or an
    // empty string on success. Refused while the policy file manages them.
    Q_INVOKABLE QString saveSettings(QString address, QString pins);

    // Last broker sign-in user name and last top-level page ("pc" or
    // "broker"), kept in QSettings. The password is never stored.
    Q_INVOKABLE QString lastUsername() const;
    Q_INVOKABLE QString lastPage() const;
    Q_INVOKABLE void setLastPage(QString page);

    // Tile size (target cell width in px, 120..420, default 200) and tile
    // arrangement, kept in QSettings per broker address and user name.
    Q_INVOKABLE int tileSize() const;
    Q_INVOKABLE void setTileSize(int size);
    // containerId is "" for the top level or a folder id. toIndex is a
    // position in that container's current list.
    Q_INVOKABLE void moveItem(QString containerId, QString itemId, bool isFolder, int toIndex);
    // Returns the new folder's id, or "" when nothing was created.
    Q_INVOKABLE QString createFolder(QString draggedHostId, QString targetHostId);
    Q_INVOKABLE void addToFolder(QString hostId, QString folderId);
    Q_INVOKABLE void moveOutOfFolder(QString hostId);
    Q_INVOKABLE void removeFolder(QString folderId);
    Q_INVOKABLE void renameFolder(QString folderId, QString name);

    // Lower-cases the user name and signs in with the password only.
    Q_INVOKABLE void signIn(QString username, QString password);
    Q_INVOKABLE void signOut();
    Q_INVOKABLE void refreshHosts();
    Q_INVOKABLE void refreshHostsQuietly();
    // Asks the broker for a lease; on success leaseGranted() carries the
    // endpoint to bookmark and sign in to with the normal PLANK flow.
    Q_INVOKABLE void connectHost(QString hostId);
    // Stops renewing the lease (it lapses on its own); stays signed in.
    Q_INVOKABLE void releaseLease();

    // <CacheLocation>/broker-thumbs, where verified host pictures are kept.
    static QString thumbDirectory();
    // Reads and re-verifies a cached picture; empty when absent or invalid
    // (an invalid file is removed).
    static QByteArray readCachedImage(const QString& sha256);

signals:
    void layoutChanged();
    void settingsChanged();
    void signedInChanged();
    void busyChanged();
    void hostsChanged();
    void leaseChanged();

    // The sign-in failed or the session ended; text is user-facing.
    void signInFailed(QString message);
    // Any other failure (host list, connect, keepalive); text is user-facing.
    void errorOccurred(QString message);
    // Non-fatal notice (lease lapsed, signed out elsewhere).
    void noticeRaised(QString message);
    // Short, non-blocking note shown on the Remote access page (not a dialog):
    // e.g. this sign-in will not be remembered on this computer.
    void statusNote(QString message);
    // A lease is held for hostName at endpoint:port (UI thread). hostId and
    // hostCertSha256 (hex, vouched for by the broker) go to
    // ComputerManager::addBrokerHost; every request to that endpoint must
    // present exactly that host certificate.
    void leaseGranted(QString hostId, QString endpoint, int port, QString hostName,
                      QString hostCertSha256);
    // The lease stopped being renewed (deadline missed or access withdrawn):
    // its transient bookmark should go. An established stream is not touched.
    void leaseEnded();
    // The session ended (sign-out, expiry); transient bookmarks should go.
    void sessionEnded();

private:
    PlankBrokerClient::Config clientConfig() const;
    void loadSettings();
    void setBusy(bool busy);
    void clearSession();
    void resumeSession();
    void startResume(const BrokerSessionStore::Saved& saved);
    void signOutLocally(const QString& message);
    QString layoutKeyPrefix() const;
    void rebuildLayout();
    void commitLayout(const BrokerLayout::Layout& layout);
    void applyHosts(const QVector<PlankBroker::Host>& hosts);
    void startKeepalive(const QString& hostId, int expiresIn);
    void stopKeepalive();
    void scheduleKeepalive();
    void sendKeepalive();
    void fetchNextImage();
    void pruneImageCache();
    void handleBearerFailure(const PlankBrokerError::Kind kind, int retryAfter);

    QString m_Host;
    quint16 m_Port = PlankBroker::DefaultPort;
    QStringList m_Pins;
    bool m_Managed = false;

    QString m_Token;
    QString m_Username;
    bool m_DeviceBound = false;   // section 14.2: requests carry a device proof
    bool m_SessionStored = false; // a copy is in the platform secret store; kept on quit
    bool m_ResumeLoading = false; // reading the stored session on the store thread
    QThreadPool m_StorePool;      // one thread: all secret store calls, in order
    bool m_Busy = false;
    QVariantList m_Hosts;
    // Saved arrangement as stored (m_LayoutPrefix says whose), the merge with
    // the live host list, and what QML shows.
    QString m_LayoutPrefix;
    BrokerLayout::Layout m_SavedLayout;
    // Full arrangement (saved + new live hosts, including hosts not live right
    // now): user edits are applied to this one. m_Layout is what is shown.
    BrokerLayout::Layout m_FullLayout;
    BrokerLayout::Layout m_Layout;
    QStringList m_LiveIds;
    QVariantList m_LayoutItems;
    quint64 m_Generation = 0;

    // Host pictures: sha256 values known to be verified on disk, the queue of
    // (host id, sha256) still to fetch, and values that failed this session.
    QSet<QString> m_ImageReady;
    QVector<QPair<QString, QString>> m_ImageQueue;
    QSet<QString> m_ImageFailed;
    bool m_ImageFetching = false;
    bool m_QuietRefreshing = false;
    quint64 m_HostListSerial = 0;

    QString m_LeaseHostId;
    QString m_LeaseHostName;
    quint64 m_LeaseSerial = 0;
    bool m_KeepaliveInFlight = false;
    QTimer m_KeepaliveTimer;
    PlankBroker::KeepaliveSchedule m_Schedule;
};
