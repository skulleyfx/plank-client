#include "backend/computermanager.h"
#include "streaming/session.h"

#include <QAbstractListModel>

class ComputerModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(bool relayWakeEnabled READ relayWakeEnabled CONSTANT)

    enum Roles
    {
        NameRole = Qt::UserRole,
        OnlineRole,
        AuthorizedRole,
        StatusUnknownRole,
        PlankHostVersionRole,
        ManualBookmarkRole,
        AddressRole,
        InUseRole,
        SignedInUserRole,
        ClientUpdateRole,
        NdiStateRole
    };

public:
    explicit ComputerModel(QObject* object = nullptr);

    // Must be called before any QAbstractListModel functions
    Q_INVOKABLE void initialize(ComputerManager* computerManager);

    QVariant data(const QModelIndex &index, int role) const override;

    int rowCount(const QModelIndex &parent) const override;

    virtual QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE void deleteComputer(int computerIndex);

    Q_INVOKABLE void authenticateComputer(int computerIndex, QString username, QString password);

    Q_INVOKABLE QString lastUsername(int computerIndex);

    // A stable identity for a row, valid across list resets (the model's row
    // numbers are not): the identity of the computer object. Empty for an invalid row.
    Q_INVOKABLE QString computerKey(int computerIndex) const;

    // The current row of the computer with this key, or -1 when it is gone.
    Q_INVOKABLE int indexOfComputerKey(const QString& key) const;

    // Remote access: the connect target of the last granted lease, as an
    // index usable with the other calls (-1 when there is none). It may be
    // the hidden transient bookmark, which is not a row of this model.
    Q_INVOKABLE int brokerTargetIndex();

    // 0 not known yet, 1 offline, 2 online and signed out, 3 online and
    // signed in, -1 no such computer.
    Q_INVOKABLE int connectState(int computerIndex);

    Q_INVOKABLE void renameComputer(int computerIndex, QString name);

    Q_INVOKABLE void requestRelayWake(int computerIndex);

    bool relayWakeEnabled() const;

    // Host tile menu: turn the host's NDI output on or off. Needs a signed-in
    // session with that host; the answer arrives as ndiSwitchCompleted.
    Q_INVOKABLE void switchNdi(int computerIndex, bool on);

    // Host tile menu opened: read the host's NDI state when none is cached yet.
    Q_INVOKABLE void refreshNdi(int computerIndex);

    // UI thread: the host answered a switchNdi request (not for QML).
    void finishNdiSwitch(NvComputer* computer, const QString& state,
                         const QString& source, const QString& error,
                         bool quiet = false);

    Q_INVOKABLE Session* createSessionForPlankDesktop(int computerIndex);

    Q_INVOKABLE int plankScalingChoice(int computerIndex) const;

    Q_INVOKABLE int plankVideoProfile(int computerIndex) const;

    Q_INVOKABLE int plankCaptureSource(int computerIndex) const;

    Q_INVOKABLE QStringList plankEncodingModes(int computerIndex) const;

    Q_INVOKABLE QStringList plankCaptureSources(int computerIndex) const;

    Q_INVOKABLE QVariantList plankProfileBitratesKbps(
            int computerIndex) const;

    Q_INVOKABLE int plankHostLayoutChoice(int computerIndex) const;

    // -1 is unknown/offline, 0 is physical, and 1 is virtual.
    Q_INVOKABLE int plankHostDisplayPolicy(int computerIndex) const;

    Q_INVOKABLE int plankVirtualMode1Choice(int computerIndex) const;

    Q_INVOKABLE int plankVirtualMode2Choice(int computerIndex) const;

    // Bits of NvComputer::PlankAutoFlag: 1 capture source, 2 encoding profile,
    // 4 resolution, 8 bitrate. Settings on Auto follow the host and this PC.
    // Bookmark uuid (key of the stored Auto result); empty for a broker lease.
    Q_INVOKABLE QString computerUuid(int computerIndex) const;

    Q_INVOKABLE int plankAutoMask(int computerIndex) const;

    Q_INVOKABLE void setPlankAutoMask(int computerIndex, int mask);

    // What Auto picks now (or picked at the last connect), as text.
    Q_INVOKABLE QString plankAutoSummary(int computerIndex) const;

    Q_INVOKABLE bool editComputerBookmark(int computerIndex, QString address,
                                          QString nickname, int scalingChoice,
                                          int hostLayoutChoice,
                                          int virtualMode1Choice,
                                          int virtualMode2Choice,
                                          int videoProfile, int captureSource,
                                          const QVariantList& profileBitratesKbps);

signals:
    // rejection: 0 = not a credential refusal, 1 = wrong password, 2 = refused with a host message
    void authenticationCompleted(QVariant error, int rejection);

    void authenticationProgress(QString message);

    void relayWakeCompleted(QVariant error);

    // error is undefined on success, otherwise a short message.
    void ndiSwitchCompleted(QVariant error);

private:
    // The row after the last grid row addresses the hidden broker bookmark.
    NvComputer* computerAt(int computerIndex) const;
    int computerCount() const;
    // Returns true when the model was reset.
    bool reloadComputers(bool forceReset = false);

    void startNdiRequest(int computerIndex, const QString& stateArgument, bool quiet);

private slots:
    void handleComputerStateChanged(NvComputer* computer);

    void handleAuthenticationCompleted(NvComputer* computer, QString error, int rejection);

private:
    QVector<NvComputer*> m_Computers;
    NvComputer* m_BrokerComputer = nullptr; // transient remote access bookmark, not shown
    ComputerManager* m_ComputerManager;
};
