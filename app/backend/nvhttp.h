#pragma once

#include "nvapp.h"
#include "nvaddress.h"
#include "outputtopology.h"
#include "macpreviewlaunch.h"

#include <Limelight.h>

#include <QUrl>
#include <functional>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QJsonObject>

class NvComputer;

class NvDisplayMode
{
public:
    bool operator==(const NvDisplayMode& other) const
    {
        return width == other.width &&
                height == other.height &&
                refreshRate == other.refreshRate;
    }

    int width;
    int height;
    int refreshRate;
};
Q_DECLARE_TYPEINFO(NvDisplayMode, Q_PRIMITIVE_TYPE);

class GfeHttpResponseException : public std::exception
{
public:
    GfeHttpResponseException(int statusCode, QString message) :
        m_StatusCode(statusCode),
        m_StatusMessage(message.toUtf8())
    {

    }

    const char* what() const throw()
    {
        return m_StatusMessage.constData();
    }

    const char* getStatusMessage() const
    {
        return m_StatusMessage.constData();
    }

    int getStatusCode() const
    {
        return m_StatusCode;
    }

    QString toQString() const
    {
        return QString::fromUtf8(m_StatusMessage) + " (Error " + QString::number(m_StatusCode) + ")";
    }

private:
    int m_StatusCode;
    QByteArray m_StatusMessage;
};

// The host's PAM conversation ended in "denied": the credentials (or the
// second factor) were refused. Distinct from every other 401 so the UI only
// offers a password retry for this case. hostMessage() is empty for a plain
// wrong-password denial.
class PlankCredentialsRejectedException : public GfeHttpResponseException
{
public:
    explicit PlankCredentialsRejectedException(QString hostMessage) :
        GfeHttpResponseException(401, hostMessage.isEmpty() ?
                                     QString("Operating-system authentication failed") : hostMessage),
        m_HostMessage(std::move(hostMessage))
    {
    }

    const QString& hostMessage() const { return m_HostMessage; }

private:
    QString m_HostMessage;
};

class QtNetworkReplyException : public std::exception
{
public:
    QtNetworkReplyException(QNetworkReply::NetworkError error, QString errorText) :
        m_Error(error),
        m_ErrorText(errorText.toUtf8())
    {

    }

    const char* what() const throw()
    {
        return m_ErrorText.constData();
    }

    const char* getErrorText() const
    {
        return m_ErrorText.constData();
    }

    QNetworkReply::NetworkError getError() const
    {
        return m_Error;
    }

    QString toQString() const
    {
        return QString::fromUtf8(m_ErrorText) + " (Error " + QString::number(m_Error) + ")";
    }

private:
    QNetworkReply::NetworkError m_Error;
    QByteArray m_ErrorText;
};

class NvHTTP : public QObject
{
    Q_OBJECT

public:
    enum NvLogLevel {
        NVLL_NONE,
        NVLL_ERROR,
        NVLL_VERBOSE
    };

    explicit NvHTTP(NvAddress address, QNetworkAccessManager* nam = nullptr);

    explicit NvHTTP(NvComputer* computer, QNetworkAccessManager* nam = nullptr);

    static
    int
    getCurrentGame(QString serverInfo);

    QString
    getServerInfo(NvLogLevel logLevel, bool fastFail = false);

    static
    void
    verifyResponseStatus(QString xml);

    static
    QString
    getXmlString(QString xml,
                 QString tagName);

    static
    QByteArray
    getXmlStringFromHex(QString xml,
                        QString tagName);

    QString
    openConnectionToString(QUrl baseUrl,
                           QString command,
                           QString arguments,
                           int timeoutMs,
                           NvLogLevel logLevel = NvLogLevel::NVLL_VERBOSE);

    void setAddress(NvAddress address);

    void setPlankSessionToken(QString sessionToken);

    // Remote access (broker lease): require the TLS leaf certificate of this
    // host to hash (SHA-256 over the DER) to this lower-case hex value, in
    // every request, before any credential or token is sent. An empty value
    // clears the pin. A mismatch fails the request.
    void setPinnedCertificateSha256(const QString& sha256Hex);

    // Endpoints that were leased by the broker. Any NvHTTP created for
    // address:port picks the pin up in setAddress(), including the
    // address-only instances used for polling and sign-in. Thread safe.
    bool isCertificatePinned() const { return !m_PinnedCertificateSha256.isEmpty(); }

    // A request to a broker lease bookmark: pin it from the bookmark's own
    // broker-vouched certificate, never only from the endpoint table above
    // (a retire and re-lease of the same relay port can change that table
    // between the caller's checks and the request). Always leaves this
    // instance pinned; an empty or malformed pin becomes a digest nothing
    // matches. Returns false when the caller must not send anything: the
    // pin is unusable, or (retired) the lease has ended.
    bool pinToBrokerLease(const QString& sha256Hex, bool retired);

    static void registerPinnedEndpoint(const NvAddress& address, const QString& sha256Hex);
    static void unregisterPinnedEndpoint(const NvAddress& address);

    // onMessage receives host informational messages, such as a DUO push
    // notice, while authentication is in progress.
    // resumeTicket, when given, is sent if non-empty and replaced with the
    // host's new ticket after success. A valid ticket lets an automatic
    // reconnect skip a repeat second factor. Keep it in memory only.
    QString authenticate(QString username, QString password, bool* greeterConfirmed = nullptr,
                         const std::function<void(const QString&)>& onMessage = {},
                         QString* resumeTicket = nullptr);
    bool probeWorkerReplacement(const QString& instance, const QString& certificateSha256);
    QString workerInstance() const { return m_WorkerInstance; }

    // The host's optional NDI screen output. state is "on" or "off" to switch
    // it, or empty to only ask. Returns the host's answer: {"state": "...",
    // "source": "..."}. Needs the signed-in session token. Throws like the
    // other requests; a refusal (403 not the desktop owner, 409 not available)
    // surfaces as a QtNetworkReplyException.
    QJsonObject plankNdi(const QString& state);

    // The HTTP status a failed request most likely had, for messages; 0 when unknown.
    static int httpStatusForNetworkError(QNetworkReply::NetworkError error);
    NvOutputTopology getOutputTopology(QString* certificateSha256 = nullptr);
    NvOutputTopology prepareMacDisplay(const QString& mode, const QString& encodingMode);
    void setPlankHostVersion(const QString& version) { m_PlankHostVersion = version; }
    MacMediaFeatures::Agreement negotiateMacMedia(const QString& encodingMode,
                                                 const QString& certificateSha256);
    MacPreviewLaunch::Reply startMacPreview(const NvOutputTopology& topology,
                                           const QString& certificateSha256,
                                           int bitrateKbps, int udpPayloadSize,
                                           bool clipboard = false);

    NvAddress address();

    uint16_t controlPort();

    static
    QVector<int>
    parseQuad(QString quad);

    void
    startApp(QString verb,
             int appId,
             PSTREAM_CONFIGURATION streamConfig,
             bool localAudio,
             int gamepadMask,
             bool persistGameControllersOnDisconnect,
             QString captureDisplayMode,
             QString topologyGeneration,
             int plankProtocolVersion,
             int plankFeatureFlags,
             bool takeOverActiveSession,
             bool joinAsViewer,
             QString hostLayout,
             QString virtualMode1,
             QString virtualMode2,
             QString captureSource,
             QString encoderBackend,
             QString encodingMode,
             quint16 quicUdpPayloadMtu,
             quint16& plankTransportPort,
             QString& plankTransportCertificateSha256,
             QString& plankTransportToken,
             QString& acceptedCaptureSource,
             QString& acceptedEncoderBackend,
             QString& acceptedEncodingMode);

    QVector<NvApp>
    getAppList();

    QImage
    getBoxArt(int appId);

    static
    QVector<NvDisplayMode>
    getDisplayModeList(QString serverInfo);

    QUrl m_BaseUrlHttps;
private:
    void
    handleSslErrors(QNetworkReply* reply, const QList<QSslError>& errors);

    bool pinAccepts(const QSslConfiguration& configuration) const;

    // TLS settings for a request. A pinned host gets no trust anchors, so
    // every handshake reports errors and handleSslErrors() (the pin check)
    // always runs before anything is sent.
    QSslConfiguration requestSslConfiguration() const;

    QNetworkReply*
    openConnection(QUrl baseUrl,
                   QString command,
                   QString arguments,
                   int timeoutMs,
                   NvLogLevel logLevel);

    QJsonObject postPlankJson(QString command, const QJsonObject& body);
    QJsonObject postPinnedMacJson(const QString& path, const QJsonObject& body,
                                 const QString& certificateSha256);

    NvAddress m_Address;
    QNetworkAccessManager* m_Nam;
    QString m_SessionToken;
    QByteArray m_PinnedCertificateSha256; // raw digest; empty = not pinned
    // From /serverinfo; picks the Mac host's launch and display schemas.
    QString m_PlankHostVersion;
    // Launch schema 7 only; cleared whenever the session token changes.
    MacMediaFeatures::Agreement m_MacMediaAgreement;
    QString m_MacMediaCertificate;
    QString m_WorkerInstance;
};
