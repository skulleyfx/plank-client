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
        InSessionRole,
        SessionUserRole,
        PlankHostVersionRole,
        ManualBookmarkRole,
        AddressRole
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
    Q_INVOKABLE QString rememberedUsername(int computerIndex) const;

    // A stable identity for a row, valid across list resets (the model's row
    // numbers are not): the identity of the computer object. Empty for an
    // invalid row.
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
    // Remote access: false while Auto cannot tell the host platform yet.
    Q_INVOKABLE bool hostPlatformKnown(int computerIndex);
    Q_INVOKABLE void respondToAuthenticationTakeover(bool accepted);
    Q_INVOKABLE void respondToHostTrust(bool accepted);
    ~ComputerModel() override;

    Q_INVOKABLE void renameComputer(int computerIndex, QString name);

    Q_INVOKABLE void requestRelayWake(int computerIndex);

    bool relayWakeEnabled() const;

    Q_INVOKABLE Session* createSessionForPlankDesktop(int computerIndex);

    Q_INVOKABLE int plankScalingChoice(int computerIndex) const;
    Q_INVOKABLE QString plankClientDisplays(int computerIndex) const;

    Q_INVOKABLE int plankVideoProfile(int computerIndex) const;

    Q_INVOKABLE int plankCaptureSource(int computerIndex) const;

    Q_INVOKABLE QVariantList plankProfileBitratesKbps(
            int computerIndex) const;

    Q_INVOKABLE int plankHostLayoutChoice(int computerIndex) const;

    // -1 is unknown/offline, 0 is physical, and 1 is virtual.
    Q_INVOKABLE int plankHostDisplayPolicy(int computerIndex) const;

    Q_INVOKABLE int plankVirtualMode1Choice(int computerIndex) const;

    Q_INVOKABLE int plankVirtualMode2Choice(int computerIndex) const;

    Q_INVOKABLE bool editComputerBookmark(int computerIndex, QString address,
                                          QString nickname, int scalingChoice,
                                          int hostLayoutChoice,
                                          int virtualMode1Choice,
                                          int virtualMode2Choice,
                                          int videoProfile, int captureSource,
                                          const QVariantList& profileBitratesKbps,
                                          const QString& clientDisplays = QStringLiteral("current"));

signals:
    // rejection: 0 = not a credential refusal, 1 = wrong username or password
    void authenticationCompleted(QVariant error, int computerIndex, int rejection);
    void authenticationTakeoverRequested();
    void authenticationTrustRequested(QString endpoint, QString previousKey, QString replacementKey);
    void authenticationCancelled();

    void relayWakeCompleted(QVariant error);

private slots:
    void handleComputerStateChanged(NvComputer* computer);

    void handleAuthenticationCompleted(NvComputer* computer, QString error, int rejection);

private:
    // The index after the last row addresses the hidden broker bookmark.
    NvComputer* computerAt(int computerIndex) const;
    int computerCount() const;
    int indexOfComputer(NvComputer* computer) const;
    // Returns true when the model was reset.
    bool reloadComputers(bool forceReset = false);

    QVector<NvComputer*> m_Computers;
    NvComputer* m_BrokerComputer = nullptr; // transient remote access bookmark, not shown
    ComputerManager* m_ComputerManager;
    NvComputer* m_AuthenticatingComputer = nullptr;
    AuthenticationTakeover m_AuthenticationTakeover;
    AuthenticationTakeover m_HostTrustDecision;
};
