#pragma once

#include "nvhttp.h"
#include "nvaddress.h"
#include "outputtopology.h"
#include "settings/streamingpreferences.h"
#include "settings/plankclientpolicy.h"

#include <QThread>
#include <QReadWriteLock>
#include <QSettings>
#include <QRunnable>

class CopySafeReadWriteLock : public QReadWriteLock
{
public:
    CopySafeReadWriteLock() = default;

    // Don't actually copy the QReadWriteLock
    CopySafeReadWriteLock(const CopySafeReadWriteLock&) : QReadWriteLock() {}
    CopySafeReadWriteLock& operator=(const CopySafeReadWriteLock &) { return *this; }
};

class NvComputer
{
    friend class PcMonitorThread;
    friend class ComputerManager;
    friend class PendingAuthenticationTask;
    friend class Session;

private:
    void sortAppList();

    bool updateAppList(QVector<NvApp> newAppList);

public:
    NvComputer() = default;

    // Caller is responsible for synchronizing read access to the other host
    NvComputer(const NvComputer&) = default;

    // Caller is responsible for synchronizing read access to the other host
    NvComputer& operator=(const NvComputer &) = default;

    explicit NvComputer(NvHTTP& http, QString serverInfo);

    explicit NvComputer(QSettings& settings,
                        const PlankClientPolicy& policy = PlankClientPolicy());

    NvComputer(NvAddress manualAddress, QString nickname, int videoProfile,
               int captureSource,
               const QVector<int>& profileBitratesKbps);

    bool
    updateManualBookmark(NvAddress manualAddress, QString nickname,
                         QString scalingMode,
                         QString hostLayout, QString virtualMode1,
                         QString virtualMode2,
                         int videoProfile, int captureSource,
                         const QVector<int>& profileBitratesKbps,
                         const QString& clientDisplays = QStringLiteral("current"));

    bool
    update(const NvComputer& that, NvAddress expectedAddress = NvAddress());

    bool
    acceptsServerUuid(const QString& candidateUuid) const;

    enum ReachabilityType
    {
        RI_UNKNOWN,
        RI_LAN,
        RI_VPN,
        RI_ZEROTIER,
    };

    static bool isVpnReachability(ReachabilityType reachability)
    {
        return reachability == RI_VPN || reachability == RI_ZEROTIER;
    }

    ReachabilityType
    getActiveAddressReachability(quint32* interfaceMtu = nullptr,
                                 bool* isIpv6 = nullptr) const;

    QVector<NvAddress>
    uniqueAddresses() const;

    void
    serialize(QSettings& settings, bool serializeApps,
              const PlankClientPolicy& policy = PlankClientPolicy()) const;

    // Local opt-in prefill only. Never populated by Host discovery metadata.
    QString rememberedUsername(const PlankClientPolicy& policy = PlankClientPolicy()) const;
    void rememberAuthenticatedUsername(const QString& username, const NvAddress& expectedAddress,
                                       const PlankClientPolicy& policy = PlankClientPolicy());

    // Purge every entry in a bookmark array, including orphaned backup entries.
    static void forgetSavedUsernames(QSettings& settings, const QString& array);

    // Caller is responsible for synchronizing read access to both hosts
    bool
    isEqualSerialized(const NvComputer& that) const;

    enum AuthorizationState
    {
        AS_UNKNOWN,
        AS_AUTHORIZED,
        AS_UNAUTHORIZED
    };

    enum ComputerState
    {
        CS_UNKNOWN,
        CS_ONLINE,
        CS_OFFLINE
    };

    // Ephemeral traits
    // True for a bookmark created from a broker lease (remote access). It
    // names a leased relay port that changes with every connect, so it is
    // never written to the saved host list.
    bool brokerLease = false;
    // Hex SHA-256 of the host's TLS leaf certificate as vouched for by the
    // broker (host_cert_sha256); empty for ordinary bookmarks. Never saved.
    QString brokerHostCertSha256;
    // The broker host id this lease bookmark belongs to; never saved.
    QString brokerHostId;
    // Set (under the computer lock) when the bookmark is retired: nothing may
    // be stored on it any more (tokens, credentials).
    bool brokerRetired = false;
    // Where the stream settings of a broker bookmark came from: 0 not yet
    // resolved, 1 Auto, 2 inherited from a saved bookmark, 3 the user's
    // per-workstation settings. Never saved.
    int brokerSettingsSource = 0;
    // Host platform last seen for this broker workstation (0 none), used by
    // Auto until the live serverinfo settles. Never saved with the bookmark.
    int brokerCachedPlatform = 0;
    // Settings that follow "Auto (recommended)" instead of the stored value
    // (bits of PlankAutoFlag). Only broker bookmarks use Auto in this Client
    // line; saved bookmarks keep 0 (every setting manual) and it is not
    // serialized.
    enum PlankAutoFlag
    {
        AUTO_CAPTURE = 1,
        AUTO_PROFILE = 2,
        AUTO_RESOLUTION = 4,
        AUTO_BITRATE = 8,
        AUTO_ALL = 15
    };
    int plankAutoMask = 0;
    // What Auto chose at the last connect, for display. plankAutoAttempt
    // counts 400-refusal fallbacks this connect; plankAutoRetryPending keeps a
    // fallback chosen by the failed session for the replacement session.
    QString plankAutoSummary;
    int plankAutoAttempt = 0;
    bool plankAutoRetryPending = false;
    // The combination that last worked for this workstation (tried first by
    // Auto); -1 when there is none.
    int plankAutoPreferredProfile = -1;
    int plankAutoPreferredCapture = -1;
    ComputerState state;
    AuthorizationState authorizationState;
    NvAddress activeAddress;
    int currentGameId;
    bool plankOccupied = false;
    QString plankSessionUser;
    QString appVersion;
    QVector<NvDisplayMode> displayModes;
    int serverCodecModeSupport;
    bool plankAuthentication = false;
    int plankHostMetadataVersion = 0;
    QString plankHostVersion;
    // serverinfo PlankCaptureSources ("nvfbc,ddup,wgc" on Windows hosts).
    QString plankCaptureSources;
    QString sessionToken;
    // In-memory only; bind the bearer token to the authenticated Host identity.
    QByteArray sessionIdentityKey;
    int plankTopologyVersion = 0;
    int plankFeatureFlags = 0;
    int plankTangentVersion = 0;
    NvOutputTopology outputTopology;
    // GUI-thread snapshot taken before authentication/display preparation.
    // Kept separate from discovery and from session-only presentation overrides.
    QStringList plankSessionClientDisplays;
    QString plankSessionTargetDisplay;
    QString plankSessionDisplayNotice;

    // Persisted traits
    NvAddress localAddress;
    NvAddress remoteAddress;
    NvAddress ipv6Address;
    NvAddress manualAddress;
    QString name;
    bool hasCustomName;
    QString uuid;
    QVector<NvApp> appList;
    QString plankScalingMode;
    QString plankClientDisplays = QStringLiteral("current");
    QString plankHostLayout;
    QString plankVirtualMode1;
    QString plankVirtualMode2;
    int plankVideoProfile = 0;
    int plankCaptureSource = 0;
    QVector<int> plankProfileBitratesKbps =
            StreamingPreferences::plankDefaultProfileBitrates();
    bool manualBookmark = false;
    QString serverUuid;
    // Remember to update isEqualSerialized() when adding fields here!

    // Synchronization
    mutable CopySafeReadWriteLock lock;

private:
    static void forgetSavedUsername(QSettings& settings);
    uint16_t externalPort;
    // Optional persisted local state; intentionally absent from update(serverinfo).
    QString m_RememberedUsername;
};
