#include "nvcomputer.h"
#include "desktopstage.h"
#include "hostrecovery.h"
#include "plankbroker.h"
#include <QCryptographicHash>
#include <QScopedPointer>
#include <Limelight.h>

#include <utility>

#include <QDebug>
#include <QDateTime>
#include <QtNetwork/QNetworkReply>
#include <QEventLoop>
#include <QTimer>
#include <QXmlStreamReader>
#include <QSslKey>
#include <QSslCipher>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>

#include "plankcertificate.h"

#define FAST_FAIL_TIMEOUT_MS 2000
#define REQUEST_TIMEOUT_MS 5000
#define LAUNCH_TIMEOUT_MS 120000
#define RESUME_TIMEOUT_MS 30000

namespace {
class SecureStringGuard
{
public:
    explicit SecureStringGuard(QString& value) : m_Value(value) {}
    ~SecureStringGuard()
    {
        m_Value.fill(QChar('\0'));
        m_Value.clear();
    }

private:
    QString& m_Value;
};

bool isPlankCertificate(const QSslConfiguration& configuration)
{
    QList<QSslCertificate> chain = configuration.peerCertificateChain();
    // Some TLS backends report only the leaf; treat that as a one-certificate chain.
    if (chain.isEmpty()) chain.append(configuration.peerCertificate());
    return chain.first() == configuration.peerCertificate() && PlankCertificate::acceptedChain(chain);
}

// Broker-leased endpoints and the host certificate hash the broker vouched for.
QMutex g_PinnedEndpointLock;
QHash<QString, QByteArray>& pinnedEndpoints()
{
    static QHash<QString, QByteArray> endpoints;
    return endpoints;
}

QString pinnedEndpointKey(const NvAddress& address)
{
    return address.address().toLower() + QLatin1Char(':') + QString::number(address.port());
}

QSslConfiguration plankSslConfiguration()
{
    QSslConfiguration configuration = QSslConfiguration::defaultConfiguration();
    configuration.setProtocol(QSsl::TlsV1_3OrLater);
    return configuration;
}

// Qt can clear the live socket's negotiated TLS details when a close-delimited
// HTTP response finishes. Preserve the completed handshake on that reply, not
// globally on the manager (which may connect to another certificate later).
QMetaObject::Connection rememberPlankTls(QNetworkAccessManager* manager, QObject* context)
{
    return QObject::connect(manager, &QNetworkAccessManager::encrypted, context,
                            [](QNetworkReply* reply) {
        reply->setProperty("plankNegotiatedTls", QVariant::fromValue(reply->sslConfiguration()));
    });
}

QSslConfiguration negotiatedPlankTls(QNetworkReply* reply)
{
    const QVariant saved = reply->property("plankNegotiatedTls");
    return saved.isValid() ? saved.value<QSslConfiguration>() : reply->sslConfiguration();
}
}

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
#define XML_NAME_EQUALS(x, y) ((x) == (y))
#else
#define XML_NAME_EQUALS(x, y) ((x) == (u##y))
#endif

NvHTTP::NvHTTP(NvAddress address, QNetworkAccessManager* nam) :
    m_Nam(nam ? nam : new QNetworkAccessManager(this))
{
    m_BaseUrlHttps.setScheme("https");

    setAddress(address);

    // Never use a proxy server
    QNetworkProxy noProxy(QNetworkProxy::NoProxy);
    m_Nam->setProxy(noProxy);
}

NvHTTP::NvHTTP(NvComputer* computer, QNetworkAccessManager* nam) :
    NvHTTP(computer->activeAddress, nam)
{
    setPlankSessionToken(computer->sessionToken);
    m_PlankHostVersion = computer->plankHostVersion;
    if (computer->brokerLease) {
        // Always pinned from the bookmark itself (an unusable pin fails every
        // request). A retired bookmark keeps its pin, so a Session still
        // running against it only ever reaches the vouched host.
        pinToBrokerLease(computer->brokerHostCertSha256, false);
    }
    else if (!computer->brokerHostCertSha256.isEmpty()) {
        setPinnedCertificateSha256(computer->brokerHostCertSha256);
    }
}

bool NvHTTP::pinToBrokerLease(const QString& sha256Hex, bool retired)
{
    const QString pin = sha256Hex.trimmed().toLower();
    const bool usable = PlankBroker::leasePinUsable(pin, false);
    m_PinnedCertificateSha256 = usable ? QByteArray::fromHex(pin.toLatin1()) : QByteArray(32, '\0');
    return usable && !retired;
}

void NvHTTP::setPinnedCertificateSha256(const QString& sha256Hex)
{
    m_PinnedCertificateSha256 = QByteArray::fromHex(sha256Hex.trimmed().toLatin1());
    if (m_PinnedCertificateSha256.size() != 32) {
        // A malformed pin must never mean "no pin": use a digest nothing matches.
        m_PinnedCertificateSha256 = sha256Hex.trimmed().isEmpty() ? QByteArray() : QByteArray(32, '\0');
    }
}

void NvHTTP::registerPinnedEndpoint(const NvAddress& address, const QString& sha256Hex)
{
    QByteArray digest = QByteArray::fromHex(sha256Hex.trimmed().toLatin1());
    if (digest.size() != 32) {
        digest = QByteArray(32, '\0');
    }
    QMutexLocker locker(&g_PinnedEndpointLock);
    pinnedEndpoints().insert(pinnedEndpointKey(address), digest);
}

void NvHTTP::unregisterPinnedEndpoint(const NvAddress& address)
{
    QMutexLocker locker(&g_PinnedEndpointLock);
    pinnedEndpoints().remove(pinnedEndpointKey(address));
}

bool NvHTTP::pinAccepts(const QSslConfiguration& configuration) const
{
    if (m_PinnedCertificateSha256.isEmpty()) {
        return true;
    }
    const QSslCertificate leaf = configuration.peerCertificate();
    return !leaf.isNull() &&
            leaf.digest(QCryptographicHash::Sha256) == m_PinnedCertificateSha256;
}

QSslConfiguration NvHTTP::requestSslConfiguration() const
{
    QSslConfiguration configuration = plankSslConfiguration();
    if (!m_PinnedCertificateSha256.isEmpty()) {
        configuration.setCaCertificates({});
    }
    return configuration;
}

void NvHTTP::setAddress(NvAddress address)
{
    Q_ASSERT(!address.isNull());

    m_Address = address;

    {
        QMutexLocker locker(&g_PinnedEndpointLock);
        m_PinnedCertificateSha256 = pinnedEndpoints().value(pinnedEndpointKey(address));
    }

    m_BaseUrlHttps.setHost(address.address());
    m_BaseUrlHttps.setPort(address.port());
}

void NvHTTP::setPlankSessionToken(QString sessionToken)
{
    m_SessionToken = std::move(sessionToken);
    m_MacMediaAgreement = {};
}

NvAddress NvHTTP::address()
{
    return m_Address;
}

uint16_t NvHTTP::controlPort()
{
    return m_BaseUrlHttps.port();
}

QVector<int>
NvHTTP::parseQuad(QString quad)
{
    QVector<int> ret;

    // Return an empty vector for old GFE versions
    // that were missing GfeVersion.
    if (quad.isEmpty()) {
        return ret;
    }

    QStringList parts = quad.split(".");
    ret.reserve(parts.length());
    for (int i = 0; i < parts.length(); i++)
    {
        ret.append(parts.at(i).toInt());
    }

    return ret;
}

int
NvHTTP::getCurrentGame(QString serverInfo)
{
    // GFE 2.8 started keeping currentgame set to the last game played. As a result, it no longer
    // has the semantics that its name would indicate. To contain the effects of this change as much
    // as possible, we'll force the current game to zero if the server isn't in a streaming session.
    QString serverState = getXmlString(serverInfo, "state");
    if (serverState.endsWith("_SERVER_BUSY"))
    {
        return getXmlString(serverInfo, "currentgame").toInt();
    }
    else
    {
        return 0;
    }
}

QString
NvHTTP::getServerInfo(NvLogLevel logLevel, bool fastFail)
{
    const QString serverInfo = openConnectionToString(
                m_BaseUrlHttps,
                "serverinfo",
                nullptr,
                fastFail ? FAST_FAIL_TIMEOUT_MS : REQUEST_TIMEOUT_MS,
                logLevel);
    verifyResponseStatus(serverInfo);
    return serverInfo;
}

void
NvHTTP::startApp(QString verb,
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
                 QString& acceptedEncodingMode)
{
    QString plankOutputArguments;
    if (!captureDisplayMode.isEmpty()) {
        plankOutputArguments =
                "&plankProtocolVersion=" + QString::number(plankProtocolVersion) +
                "&plankFeatureFlags=" + QString::number(plankFeatureFlags) +
                "&plankDisplayMode=" + QString::fromLatin1(QUrl::toPercentEncoding(captureDisplayMode));
        if (takeOverActiveSession &&
                (plankFeatureFlags & NvOutputTopology::SessionTakeoverFeature) != 0) {
            plankOutputArguments += "&plankTakeover=1";
        }
        if (joinAsViewer) {
            // Watch the live session instead of taking it over. The host
            // admits this only with the shared-screen feature bit.
            plankOutputArguments += "&plankSessionRole=viewer";
        }
        plankOutputArguments +=
                "&plankCaptureSource=" +
                QString::fromLatin1(QUrl::toPercentEncoding(captureSource));
        plankOutputArguments +=
                "&plankEncoderBackend=" +
                QString::fromLatin1(QUrl::toPercentEncoding(encoderBackend));
        plankOutputArguments +=
                "&plankEncodingMode=" +
                QString::fromLatin1(QUrl::toPercentEncoding(encodingMode));
        if ((plankFeatureFlags &
             NvOutputTopology::FixedTransportMtuFeature) != 0) {
            plankOutputArguments +=
                    "&plankQuicUdpPayloadMtu=" +
                    QString::number(quicUdpPayloadMtu);
        }
        if ((plankFeatureFlags & NvOutputTopology::HostLayoutBindingFeature) != 0 &&
                !hostLayout.isEmpty()) {
            plankOutputArguments +=
                    "&plankHostLayout=" +
                    QString::fromLatin1(QUrl::toPercentEncoding(hostLayout));
            if ((plankFeatureFlags &
                    NvOutputTopology::IndependentVirtualModesFeature) != 0) {
                if (!virtualMode1.isEmpty()) {
                    plankOutputArguments +=
                            "&plankVirtualMode1=" +
                            QString::fromLatin1(QUrl::toPercentEncoding(virtualMode1));
                }
                if (!virtualMode2.isEmpty()) {
                    plankOutputArguments +=
                            "&plankVirtualMode2=" +
                            QString::fromLatin1(QUrl::toPercentEncoding(virtualMode2));
                }
            }
        }
        if ((plankFeatureFlags & NvOutputTopology::TopologyGenerationFeature) != 0 &&
                !topologyGeneration.isEmpty()) {
            plankOutputArguments +=
                    "&plankTopologyGeneration=" +
                    QString::fromLatin1(QUrl::toPercentEncoding(topologyGeneration));
        }
    }

    QString response =
            openConnectionToString(m_BaseUrlHttps,
                                   verb,
                                   "appid="+QString::number(appId)+
                                   "&mode="+QString::number(streamConfig->width)+"x"+
                                   QString::number(streamConfig->height)+"x"+
                                   QString::number(streamConfig->fps)+
                                   "&additionalStates=1"+
                                   ((streamConfig->supportedVideoFormats & VIDEO_FORMAT_MASK_10BIT) ?
                                       "&hdrMode=1&clientHdrCapVersion=0&clientHdrCapSupportedFlagsInUint32=0&clientHdrCapMetaDataId=NV_STATIC_METADATA_TYPE_1&clientHdrCapDisplayData=0x0x0x0x0x0x0x0x0x0x0" :
                                        "")+
                                   "&localAudioPlayMode="+QString::number(localAudio ? 1 : 0)+
                                   "&surroundAudioInfo="+QString::number(SURROUNDAUDIOINFO_FROM_AUDIO_CONFIGURATION(streamConfig->audioConfiguration))+
                                   "&remoteControllersBitmap="+QString::number(gamepadMask)+
                                   "&gcmap="+QString::number(gamepadMask)+
                                   "&gcpersist="+QString::number(persistGameControllersOnDisconnect ? 1 : 0)+
                                   plankOutputArguments,
                                   LAUNCH_TIMEOUT_MS);

    qInfo() << "PLANK launch response received";

    // Throws if the request failed
    verifyResponseStatus(response);

    m_WorkerInstance = PlankHostRecovery::canonicalInstance(getXmlString(response, "PlankWorkerInstance"));
    if ((plankFeatureFlags & NvOutputTopology::WorkerInstanceFeature) && m_WorkerInstance.isEmpty()) {
        throw GfeHttpResponseException(400, "Host returned an invalid media-worker identity");
    }

    plankTransportPort = getXmlString(response, "PlankTransportPort").toUShort();
    plankTransportCertificateSha256 =
            getXmlString(response, "PlankTransportCertificateSha256");
    plankTransportToken = getXmlString(response, "PlankTransportToken");
    const quint16 acceptedQuicUdpPayloadMtu =
            getXmlString(response, "PlankQuicUdpPayloadMtu").toUShort();
    acceptedCaptureSource = getXmlString(response, "PlankCaptureSource");
    acceptedEncoderBackend = getXmlString(response, "PlankEncoderBackend");
    acceptedEncodingMode = getXmlString(response, "PlankEncodingMode");
    const auto isCanonicalSha256Hex = [](const QString& value) {
        const QByteArray encoded = value.toLatin1();
        const QByteArray decoded = QByteArray::fromHex(encoded);
        return encoded.size() == 64 && decoded.size() == 32 &&
                decoded.toHex() == encoded.toLower();
    };
    if (plankTransportPort == 0 ||
            !isCanonicalSha256Hex(plankTransportCertificateSha256) ||
            !isCanonicalSha256Hex(plankTransportToken)) {
        throw GfeHttpResponseException(
                    400, "Host returned invalid plank_transport launch credentials");
    }
    if (acceptedQuicUdpPayloadMtu != quicUdpPayloadMtu) {
        throw GfeHttpResponseException(
                    400, "Host did not accept the fixed QUIC UDP payload ceiling");
    }
    if (acceptedCaptureSource.isEmpty() || acceptedCaptureSource != captureSource) {
        throw GfeHttpResponseException(
                    400, "Host did not accept the requested capture source");
    }
    if (acceptedEncoderBackend.isEmpty() || acceptedEncoderBackend != encoderBackend) {
        throw GfeHttpResponseException(
                    400, "Host did not accept the requested encoder backend");
    }
    if (acceptedEncodingMode.isEmpty() || acceptedEncodingMode != encodingMode) {
        throw GfeHttpResponseException(
                    400, "Host did not accept the requested encoding mode");
    }
    // A viewer must never silently become the controller of the desktop, and
    // a controller must never be handed a view-only stream.
    const QString acceptedSessionRole = getXmlString(response, "PlankSessionRole");
    if (joinAsViewer && acceptedSessionRole != QStringLiteral("viewer")) {
        throw GfeHttpResponseException(
                    400, "Host did not accept the view-only session role");
    }
    if (!joinAsViewer && acceptedSessionRole == QStringLiteral("viewer")) {
        throw GfeHttpResponseException(
                    400, "Host started a view-only session that was not requested");
    }
}

QVector<NvDisplayMode>
NvHTTP::getDisplayModeList(QString serverInfo)
{
    QXmlStreamReader xmlReader(serverInfo);
    QVector<NvDisplayMode> modes;

    while (!xmlReader.atEnd()) {
        while (xmlReader.readNextStartElement()) {
            auto name = xmlReader.name();
            if (XML_NAME_EQUALS(name, "DisplayMode")) {
                modes.append(NvDisplayMode());
            }
            else if (!modes.isEmpty()) {
                if (XML_NAME_EQUALS(name, "Width")) {
                    modes.last().width = xmlReader.readElementText().toInt();
                }
                else if (XML_NAME_EQUALS(name, "Height")) {
                    modes.last().height = xmlReader.readElementText().toInt();
                }
                else if (XML_NAME_EQUALS(name, "RefreshRate")) {
                    modes.last().refreshRate = xmlReader.readElementText().toInt();
                }
            }
        }
    }

    return modes;
}

QVector<NvApp>
NvHTTP::getAppList()
{
    QString appxml = openConnectionToString(m_BaseUrlHttps,
                                            "applist",
                                            nullptr,
                                            REQUEST_TIMEOUT_MS,
                                            NvLogLevel::NVLL_ERROR);
    verifyResponseStatus(appxml);

    QXmlStreamReader xmlReader(appxml);
    QVector<NvApp> apps;
    while (!xmlReader.atEnd()) {
        while (xmlReader.readNextStartElement()) {
            auto name = xmlReader.name();
            if (XML_NAME_EQUALS(name, "App")) {
                // We must have a valid app before advancing to the next one
                if (!apps.isEmpty() && !apps.last().isInitialized()) {
                    qWarning() << "Invalid applist XML";
                    throw std::runtime_error("Invalid applist XML");
                }
                apps.append(NvApp());
            }
            else if (!apps.isEmpty()) {
                if (XML_NAME_EQUALS(name, "AppTitle")) {
                    // If an app has no name, Sunshine may send us <AppTitle/>,
                    // which readElementText() returns as a null QString.
                    // We want to treat this as an empty QString instead, so we
                    // will explicitly convert it. An empty string will satisfy
                    // NvApp's isInitialized() check.
                    QString name = xmlReader.readElementText();
                    if (name.isNull()) {
                        name = "";
                    }
                    apps.last().name = name;
                }
                else if (XML_NAME_EQUALS(name, "ID")) {
                    apps.last().id = xmlReader.readElementText().toInt();
                }
                else if (XML_NAME_EQUALS(name, "IsHdrSupported")) {
                    apps.last().hdrSupported = xmlReader.readElementText() == "1";
                }
                else if (XML_NAME_EQUALS(name, "IsAppCollectorGame")) {
                    apps.last().isAppCollectorGame = xmlReader.readElementText() == "1";
                }
            }
        }
    }

    return apps;
}

void
NvHTTP::verifyResponseStatus(QString xml)
{
    QXmlStreamReader xmlReader(xml);

    while (xmlReader.readNextStartElement())
    {
        if (XML_NAME_EQUALS(xmlReader.name(), "root"))
        {
            // Status code can be 0xFFFFFFFF in some rare cases on GFE 3.20.3, and
            // QString::toInt() will fail in that case, so use QString::toUInt()
            // and cast the result to an int instead.
            int statusCode = (int)xmlReader.attributes().value("status_code").toUInt();
            if (statusCode == 200)
            {
                // Successful
                return;
            }
            else
            {
                QString statusMessage = xmlReader.attributes().value("status_message").toString();
                if (statusCode != 401) {
                    // 401 is expected before PAM authorization establishes a bearer session.
                    qWarning() << "Request failed:" << statusCode << statusMessage;
                }
                if (statusCode == -1 && statusMessage == "Invalid") {
                    // Special case handling an audio capture error which GFE doesn't
                    // provide any useful status message for.
                    statusCode = 418;
                    statusMessage = tr("Missing audio capture device. Reinstalling GeForce Experience should resolve this error.");
                }
                throw GfeHttpResponseException(statusCode, statusMessage);
            }
        }
    }

    throw GfeHttpResponseException(-1, "Malformed XML (missing root element)");
}

QImage
NvHTTP::getBoxArt(int appId)
{
    QNetworkReply* reply = openConnection(m_BaseUrlHttps,
                                          "appasset",
                                          "appid="+QString::number(appId)+
                                          "&AssetType=2&AssetIdx=0",
                                          REQUEST_TIMEOUT_MS,
                                          NvLogLevel::NVLL_VERBOSE);
    QImage image = QImageReader(reply).read();
    delete reply;

    return image;
}

QByteArray
NvHTTP::getXmlStringFromHex(QString xml,
                            QString tagName)
{
    return QByteArray::fromHex(getXmlString(xml, tagName).toUtf8());
}

QString
NvHTTP::getXmlString(QString xml,
                     QString tagName)
{
    QXmlStreamReader xmlReader(xml);

    while (!xmlReader.atEnd())
    {
        if (xmlReader.readNext() != QXmlStreamReader::StartElement)
        {
            continue;
        }

        if (xmlReader.name() == tagName)
        {
            return xmlReader.readElementText();
        }
    }

    return QString();
}

void NvHTTP::handleSslErrors(QNetworkReply* reply, const QList<QSslError>& errors)
{
    const QSslCertificate certificate = reply->sslConfiguration().peerCertificate();
    if (!pinAccepts(reply->sslConfiguration())) {
        qWarning() << "Rejecting a TLS certificate that is not the one the broker vouched for";
        return;
    }
    if (!isPlankCertificate(reply->sslConfiguration())) {
        const auto alternativeNames = certificate.subjectAlternativeNames();
        qWarning() << "Rejecting a TLS certificate outside the PLANK profile"
                   << "null" << certificate.isNull()
                   << "selfSigned" << certificate.isSelfSigned()
                   << "chain" << reply->sslConfiguration().peerCertificateChain().size()
                   << "keyAlgorithm" << certificate.publicKey().algorithm()
                   << "keyBits" << certificate.publicKey().length()
                   << "dnsSans" << alternativeNames.values(QSsl::DnsEntry).size()
                   << "ipSans" << alternativeNames.values(QSsl::IpAddressEntry).size()
                   << "effective" << certificate.effectiveDate()
                   << "expiry" << certificate.expiryDate();
        return;
    }
    for (const QSslError& error : errors) {
        switch (error.error()) {
        case QSslError::SelfSignedCertificate:
        case QSslError::SelfSignedCertificateInChain:
        case QSslError::CertificateUntrusted:
        case QSslError::UnableToGetLocalIssuerCertificate:
        case QSslError::UnableToVerifyFirstCertificate:
        case QSslError::HostNameMismatch:
            break;
        default:
            return;
        }
    }
    reply->ignoreSslErrors(errors);
}

QString
NvHTTP::openConnectionToString(QUrl baseUrl,
                               QString command,
                               QString arguments,
                               int timeoutMs,
                               NvLogLevel logLevel)
{
    QNetworkReply* reply = openConnection(baseUrl, command, arguments, timeoutMs, logLevel);
    QString ret;

    QTextStream stream(reply);

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    stream.setEncoding(QStringConverter::Utf8);
#else
    stream.setCodec("UTF-8");
#endif

    ret = stream.readAll();
    delete reply;

    return ret;
}

QJsonObject NvHTTP::postPlankJson(QString command, const QJsonObject& body)
{
    if (!m_SessionToken.isEmpty()) {
        throw GfeHttpResponseException(400, "Invalid PLANK authentication state");
    }

    QUrl url(m_BaseUrlHttps);
    url.setPath("/plank/auth/" + command);
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setSslConfiguration(requestSslConfiguration());
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
#endif

    const auto sslErrorsConnection = connect(
        m_Nam, &QNetworkAccessManager::sslErrors,
        this, &NvHTTP::handleSslErrors);
    const auto encryptedConnection = rememberPlankTls(m_Nam, this);
    QNetworkReply* reply = m_Nam->post(
        request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    QEventLoop loop;
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit,
            &loop, &QEventLoop::quit);
    QTimer::singleShot(REQUEST_TIMEOUT_MS, &loop, &QEventLoop::quit);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    if (!reply->isFinished()) {
        reply->abort();
    }
    m_Nam->clearAccessCache();
    disconnect(sslErrorsConnection);
    disconnect(encryptedConnection);
    if (reply->error() != QNetworkReply::NoError) {
        const QString message = reply->errorString();
        delete reply;
        throw QtNetworkReplyException(QNetworkReply::UnknownNetworkError, message);
    }
    const QSslConfiguration negotiatedSsl = negotiatedPlankTls(reply);
    if (!isPlankCertificate(negotiatedSsl) || !pinAccepts(negotiatedSsl) ||
            negotiatedSsl.sessionProtocol() != QSsl::TlsV1_3) {
        delete reply;
        throw GfeHttpResponseException(401,
                                       "PLANK TLS validation failed");
    }
    const QJsonDocument document = QJsonDocument::fromJson(reply->readAll());
    delete reply;
    if (!document.isObject()) {
        throw GfeHttpResponseException(400, "Malformed PLANK authentication response");
    }
    return document.object();
}

bool NvHTTP::probeWorkerReplacement(const QString& instance, const QString& certificateSha256)
{
    // Use an address-only NvHTTP, never a bearer token or PAM credentials.
    if (!m_SessionToken.isEmpty()) return false;
    QScopedPointer<QNetworkReply> reply(openConnection(m_BaseUrlHttps, "serverinfo", nullptr,
                                                      1000, NvLogLevel::NVLL_NONE));
    const QByteArray certificate = reply->sslConfiguration().peerCertificate().digest(QCryptographicHash::Sha256);
    const QString response = QString::fromUtf8(reply->readAll());
    verifyResponseStatus(response);
    return PlankHostRecovery::replacementConfirmed(instance,
                getXmlString(response, "PlankWorkerInstance"),
                QByteArray::fromHex(certificateSha256.toLatin1()), certificate);
}

QString NvHTTP::authenticate(QString username, QString password, bool* greeterConfirmed,
                             const std::function<void(const QString&)>& onMessage,
                             QString* resumeTicket)
{
    if (greeterConfirmed != nullptr) *greeterConfirmed = false;
    SecureStringGuard passwordGuard(password);
    if (!m_SessionToken.isEmpty() || username.isEmpty()) {
        throw GfeHttpResponseException(400, "Invalid PLANK authentication state");
    }

    QJsonObject start {{"username", username}};
    if (resumeTicket != nullptr && !resumeTicket->isEmpty()) {
        start.insert("resume_ticket", *resumeTicket);
    }
    QJsonObject result = postPlankJson("start", start);
    // Rounds that only relay host messages (for example while a DUO push
    // awaits approval) are bounded separately so a second factor has time.
    QString lastMessage;
    int infoOnlyRounds = 0;
    for (int round = 0; round < 16 + infoOnlyRounds; ++round) {
        const QString state = result.value("state").toString();
        if (state == "authenticated") {
            m_SessionToken = result.value("session_token").toString();
            m_MacMediaAgreement = {};
            if (m_SessionToken.isEmpty()) {
                throw GfeHttpResponseException(401, "Authentication returned no session token");
            }
            if (greeterConfirmed != nullptr) {
                *greeterConfirmed = plankAuthenticatedGreeter(result);
            }
            if (resumeTicket != nullptr) {
                resumeTicket->fill(QChar('\0'));
                *resumeTicket = result.value("resume_ticket").toString();
            }
            return m_SessionToken;
        }
        if (state == "denied") {
            throw PlankCredentialsRejectedException(lastMessage);
        }
        if (state == "busy") {
            throw GfeHttpResponseException(503, "Host authentication is busy. Please try again shortly.");
        }
        if (state != "challenge" || !result.value("messages").isArray()) {
            throw GfeHttpResponseException(400, "Invalid PAM conversation response");
        }

        QJsonArray responses;
        const QJsonArray messages = result.value("messages").toArray();
        bool infoOnly = !messages.isEmpty();
        for (const QJsonValue& value : messages) {
            const int style = value.toObject().value("style").toInt();
            if (style == 3 || style == 4) {
                const QString text = value.toObject().value("text").toString();
                if (!text.isEmpty()) {
                    lastMessage = text;
                    if (onMessage) {
                        onMessage(text);
                    }
                }
            } else {
                infoOnly = false;
            }
        }
        if (infoOnly && infoOnlyRounds < 64) {
            ++infoOnlyRounds;
        }
        for (const QJsonValue& value : messages) {
            const QJsonObject message = value.toObject();
            switch (message.value("style").toInt()) {
            case 1: // PAM_PROMPT_ECHO_OFF
                responses.append(password);
                break;
            case 2: // PAM_PROMPT_ECHO_ON
                responses.append(username);
                break;
            case 3: // PAM_ERROR_MSG
            case 4: // PAM_TEXT_INFO
                responses.append(QString());
                break;
            default:
                throw GfeHttpResponseException(400, "Unsupported PAM prompt style");
            }
        }
        result = postPlankJson("respond", {
            {"conversation_id", result.value("conversation_id").toString()},
            {"responses", responses},
        });
    }

    throw GfeHttpResponseException(400, "PAM conversation exceeded the round limit");
}

QJsonObject NvHTTP::plankNdi(const QString& state)
{
    if (m_SessionToken.isEmpty()) {
        throw GfeHttpResponseException(401, "Not signed in");
    }
    if (!state.isEmpty() && state != QLatin1String("on") && state != QLatin1String("off")) {
        throw GfeHttpResponseException(400, "Invalid NDI state");
    }
    QScopedPointer<QNetworkReply> reply(openConnection(
                m_BaseUrlHttps, "plank/ndi",
                state.isEmpty() ? QString() : QStringLiteral("state=") + state,
                REQUEST_TIMEOUT_MS, NvLogLevel::NVLL_VERBOSE));
    const QByteArray body = reply->readAll();
    const QJsonDocument document = QJsonDocument::fromJson(body);
    if (!document.isObject()) {
        // An authorization failure arrives as the GameStream XML envelope.
        if (body.trimmed().startsWith('<')) {
            verifyResponseStatus(QString::fromUtf8(body));
        }
        throw GfeHttpResponseException(400, "Malformed PLANK NDI response");
    }
    return document.object();
}

int NvHTTP::httpStatusForNetworkError(QNetworkReply::NetworkError error)
{
    switch (error) {
    case QNetworkReply::AuthenticationRequiredError:
        return 401;
    case QNetworkReply::ContentAccessDenied:
        return 403;
    case QNetworkReply::ContentNotFoundError:
        return 404;
    case QNetworkReply::ContentConflictError:
        return 409;
    default:
        return 0;
    }
}

NvOutputTopology NvHTTP::getOutputTopology(QString* certificateSha256)
{
    if (certificateSha256 != nullptr) certificateSha256->clear();
    if (m_SessionToken.isEmpty()) {
        throw GfeHttpResponseException(400, "Invalid PLANK topology state");
    }
    QScopedPointer<QNetworkReply> reply(openConnection(
                m_BaseUrlHttps, "plank/topology", nullptr,
                REQUEST_TIMEOUT_MS, NvLogLevel::NVLL_VERBOSE));
    const QString response = QString::fromUtf8(reply->readAll());
    const QJsonDocument document = QJsonDocument::fromJson(response.toUtf8());
    if (!document.isObject() && response.trimmed().startsWith(QLatin1Char('<'))) {
        // GameStream authorization failures use an XML status envelope even
        // for this PLANK JSON endpoint. This is expected after a
        // display transition replaces the media worker and its in-memory
        // bearer sessions. Preserve the 401 so the bounded transition loop
        // can authenticate once to the replacement worker.
        verifyResponseStatus(response);
    }
    NvOutputTopology topology;
    QString error;
    if (!document.isObject() ||
            !NvOutputTopology::fromJson(document.object(), topology, &error)) {
        throw GfeHttpResponseException(400,
                                       error.isEmpty() ?
                                           "Malformed PLANK topology response" : error);
    }
    if (certificateSha256 != nullptr) {
        *certificateSha256 = QString::fromLatin1(negotiatedPlankTls(reply.data())
                .peerCertificate().digest(QCryptographicHash::Sha256).toHex());
    }
    return topology;
}

// Mac host 1.2 and later (launch schema 7). Asked once per token and pin: a
// refusal revokes the token, so there is no retry with an older schema.
MacMediaFeatures::Agreement NvHTTP::negotiateMacMedia(const QString& encodingMode,
                                                     const QString& certificateSha256)
{
    if (m_MacMediaAgreement.launchSchema && m_MacMediaAgreement.encodingMode == encodingMode &&
            m_MacMediaCertificate == certificateSha256) return m_MacMediaAgreement;
    m_MacMediaAgreement = {};
    m_MacMediaCertificate.clear();
    const auto offered = MacMediaFeatures::offer(encodingMode);
    if (offered.isEmpty()) throw GfeHttpResponseException(426, "This Client does not support the selected Mac video profile.");
    QJsonObject response;
    try {
        response = postPinnedMacJson(QStringLiteral("/plank/negotiate"), offered, certificateSha256);
    } catch (const GfeHttpResponseException& error) {
        if (error.getStatusCode() != 404) throw;
        throw GfeHttpResponseException(426,
            "This Mac Host has no supported media negotiation protocol. Update the Mac Host or the Client.");
    }
    MacMediaFeatures::Agreement selected;
    if (!MacMediaFeatures::select(response, encodingMode, selected)) {
        throw GfeHttpResponseException(426,
            "Host and Client do not share the required desktop media features. Update the Mac Host or the Client.");
    }
    m_MacMediaAgreement = selected;
    m_MacMediaCertificate = certificateSha256;
    qInfo() << "Mac media agreement: launch=" << selected.launchSchema
            << "clipboard=" << selected.enabled("clipboard");
    return selected;
}

MacPreviewLaunch::Reply NvHTTP::startMacPreview(const NvOutputTopology& topology,
                                              const QString& certificateSha256,
                                              int bitrateKbps, int udpPayloadSize,
                                              bool clipboard)
{
    const int schema = MacPreviewLaunch::launchSchemaFor(m_PlankHostVersion);
    const auto body = schema == 7 ? QJsonObject {} :
            MacPreviewLaunch::request(topology, bitrateKbps, udpPayloadSize, schema, clipboard);
    // One-shot launch: even an ambiguous timeout must require fresh auth.
    SecureStringGuard tokenGuard(m_SessionToken);
    MacPreviewLaunch::Reply parsed;
    if (schema == 7) {
        const auto agreement = negotiateMacMedia(topology.appleEncodingMode, certificateSha256);
        const auto v7 = MacPreviewLaunch::requestV7(topology, bitrateKbps, udpPayloadSize, agreement, clipboard);
        const auto reply = postPinnedMacJson(QStringLiteral("/plank/launch"), v7, certificateSha256);
        if (!MacPreviewLaunch::parseReplyV7(reply, topology, controlPort(), udpPayloadSize, parsed,
                                            agreement, bitrateKbps, clipboard)) {
            throw GfeHttpResponseException(400, "Invalid Mac preview launch response");
        }
        return parsed;
    }
    const auto object = postPinnedMacJson(QStringLiteral("/plank/launch"), body, certificateSha256);
    if (!MacPreviewLaunch::parseReply(object, topology, controlPort(), udpPayloadSize, parsed, schema, clipboard)) {
        throw GfeHttpResponseException(400, "Invalid Mac preview launch response");
    }
    return parsed;
}

NvOutputTopology NvHTTP::prepareMacDisplay(const QString& mode, const QString& encodingMode)
{
    const QSize size = NvOutputTopology::virtualModeSize(mode);
    if (!NvOutputTopology::qualifiedVirtualModes().contains(mode) || !size.isValid() ||
            (encodingMode != QLatin1String("hevc-10-420-videotoolbox") && encodingMode != QLatin1String("hevc-10-444-videotoolbox"))) {
        throw GfeHttpResponseException(400, "Unsupported Mac desktop resolution");
    }
    QString pin;
    const auto current = getOutputTopology(&pin);
    if (!NvOutputTopology::isFixedCaptureHost(current.featureFlags)) {
        throw GfeHttpResponseException(400, "Host does not support Mac desktop preparation");
    }
    // Mac host 1.2 and later: fail on an incompatible host before resizing its display.
    if (MacPreviewLaunch::launchSchemaFor(m_PlankHostVersion) == 7) negotiateMacMedia(encodingMode, pin);
    // Schema 3 (Mac host 1.0.120 and later) adds the backing scale; Windows
    // always asks for 1:1 pixels. Older hosts take schema 2, without it.
    QJsonObject displayRequest {{"schema_version", 2}, {"width", size.width()},
                                {"height", size.height()}, {"encoding_mode", encodingMode}};
    if (MacPreviewLaunch::displaySchemaFor(m_PlankHostVersion) >= 3) {
        displayRequest.insert("schema_version", 3);
        displayRequest.insert("scale", 1);
    }
    const auto object = postPinnedMacJson(QStringLiteral("/plank/display"), displayRequest, pin);
    NvOutputTopology result;
    if (!NvOutputTopology::fromJson(object, result) ||
            !NvOutputTopology::isFixedCaptureHost(result.featureFlags) ||
            result.desktopWidth != size.width() || result.desktopHeight != size.height() || result.appleEncodingMode != encodingMode) {
        throw GfeHttpResponseException(400, "Mac desktop did not reach the requested resolution");
    }
    return result;
}

QJsonObject NvHTTP::postPinnedMacJson(const QString& path, const QJsonObject& body,
                                    const QString& certificateSha256)
{
    const QByteArray pin = QByteArray::fromHex(certificateSha256.toLatin1());
    if ((path != QLatin1String("/plank/launch") && path != QLatin1String("/plank/display") &&
         path != QLatin1String("/plank/negotiate")) ||
            body.isEmpty() || pin.size() != 32 ||
            QString::fromLatin1(pin.toHex()) != certificateSha256 ||
            m_SessionToken.isEmpty() || m_SessionToken.size() > 512 ||
            m_BaseUrlHttps.scheme() != QLatin1String("https") ||
            !m_BaseUrlHttps.userInfo().isEmpty() || m_BaseUrlHttps.port(0) == 0) {
        throw GfeHttpResponseException(400, "Invalid Mac preview launch state");
    }
    for (const QChar character : m_SessionToken) {
        if (character.unicode() < 33 || character.unicode() > 126) {
            throw GfeHttpResponseException(400, "Invalid Mac preview authorization");
        }
    }

    QUrl url(m_BaseUrlHttps);
    url.setPath(path);
    url.setQuery(QString());
    url.setFragment(QString());
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setRawHeader("Authorization", "Bearer " + m_SessionToken.toLatin1());
    request.setSslConfiguration(requestSslConfiguration());
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);

    // A fresh manager guarantees the TLS encrypted signal before sending data;
    // reused connections are not guaranteed to emit it. Never send the bearer
    // token to a replacement certificate merely because it has PLANK's shape.
    QNetworkAccessManager manager;
    manager.setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    rememberPlankTls(&manager, &manager);
    bool certificateChecked = false;
    auto matchesPin = [this, &pin](QNetworkReply* reply) {
        const auto ssl = negotiatedPlankTls(reply);
        return isPlankCertificate(ssl) && pinAccepts(ssl) &&
                ssl.sessionProtocol() == QSsl::TlsV1_3 &&
                ssl.peerCertificate().digest(QCryptographicHash::Sha256) == pin;
    };
    connect(&manager, &QNetworkAccessManager::sslErrors, &manager,
            [this, &pin](QNetworkReply* reply, const QList<QSslError>& errors) {
        if (reply->sslConfiguration().peerCertificate().digest(QCryptographicHash::Sha256) == pin) {
            handleSslErrors(reply, errors);
        }
    });
    connect(&manager, &QNetworkAccessManager::encrypted, &manager, [&](QNetworkReply* reply) {
        certificateChecked = matchesPin(reply);
        if (!certificateChecked) reply->abort();
    });
    QScopedPointer<QNetworkReply> reply(manager.post(request, QJsonDocument(body).toJson(QJsonDocument::Compact)));
    constexpr qint64 MaximumReplyBytes = 32768;
    reply->setReadBufferSize(MaximumReplyBytes + 1);
    QByteArray response;
    bool oversized = false;
    auto drain = [&]() {
        response += reply->read(MaximumReplyBytes + 1 - response.size());
        if (response.size() > MaximumReplyBytes) {
            oversized = true;
            reply->abort();
        }
    };
    QEventLoop loop;
    connect(reply.data(), &QNetworkReply::readyRead, &loop, drain);
    connect(reply.data(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, &loop, &QEventLoop::quit);
    QTimer::singleShot(path == QLatin1String("/plank/display") ? 10000 : REQUEST_TIMEOUT_MS,
                      &loop, &QEventLoop::quit);
    if (!reply->isFinished()) loop.exec(QEventLoop::ExcludeUserInputEvents);
    if (!reply->isFinished()) reply->abort();
    if (!oversized) drain();
    if (!certificateChecked || !matchesPin(reply.data())) {
        throw GfeHttpResponseException(401, "Mac preview TLS certificate changed or was rejected");
    }
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (oversized) throw GfeHttpResponseException(400, "Mac preview response exceeded its size limit");
    if (status != 200 && status != 0) {
        // Do not expose arbitrary server text, redirect URLs, or response tokens.
        const auto failure = QJsonDocument::fromJson(response).object();
        response.fill('\0');
        if (status == 403 && failure.value(QStringLiteral("state")) == QLatin1String("denied") &&
                failure.value(QStringLiteral("error")) == QLatin1String("host_permissions_required")) {
            throw GfeHttpResponseException(status,
                "PLANK Host requires macOS permissions. On the Mac, open PLANK Host in Applications "
                "and approve Screen Recording and Accessibility in System Settings > Privacy & Security. "
                "If already enabled, the permissions may belong to an earlier signed build.");
        }
        if (path == QLatin1String("/plank/negotiate") && status == 426) {
            throw GfeHttpResponseException(status,
                "Host and Client do not share the required desktop media features. Update the Mac Host or the Client.");
        }
        throw GfeHttpResponseException(status, path == QLatin1String("/plank/display") ?
            "Mac desktop resolution change was not accepted" : "Mac stream launch was not accepted");
    }
    if (reply->error() != QNetworkReply::NoError) {
        throw QtNetworkReplyException(reply->error(), "Mac preview launch failed or timed out");
    }
    QJsonParseError parseError {};
    const auto document = QJsonDocument::fromJson(response, &parseError);
    response.fill('\0');
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        throw GfeHttpResponseException(400, "Invalid Mac control response");
    }
    return document.object();
}

QNetworkReply*
NvHTTP::openConnection(QUrl baseUrl,
                       QString command,
                       QString arguments,
                       int timeoutMs,
                       NvLogLevel logLevel)
{
    // Port must be set
    Q_ASSERT(baseUrl.port(0) != 0);

    // Build a URL for the request
    QUrl url(baseUrl);
    url.setPath("/" + command);

    // Only operation parameters belong in the query. PLANK authorization is
    // carried separately; discovery and topology need no client ID/cache nonce.
    url.setQuery(arguments);

    QNetworkRequest request(url);

    if (baseUrl.scheme() == "https") {
        request.setSslConfiguration(requestSslConfiguration());
        if (!m_SessionToken.isEmpty()) {
            request.setRawHeader("Authorization", "Bearer " + m_SessionToken.toUtf8());
        }
    }

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    // Disable HTTP/2 (GFE 3.22 doesn't like it) and Qt 6 enables it by default
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
#endif

#if QT_VERSION >= QT_VERSION_CHECK(6, 3, 0)
    // Use fine-grained idle timeouts to avoid calling QNetworkAccessManager::clearAccessCache(),
    // which tears down the NAM's global thread each time. We must not keep persistent connections
    // or GFE will puke.
    request.setAttribute(QNetworkRequest::ConnectionCacheExpiryTimeoutSecondsAttribute, 0);
#endif

    auto sslErrorsConnection = connect(m_Nam, &QNetworkAccessManager::sslErrors, this, &NvHTTP::handleSslErrors);
    const auto encryptedConnection = rememberPlankTls(m_Nam, this);
    QNetworkReply* reply = m_Nam->get(request);

    // Run the request with a timeout if requested
    QEventLoop loop;
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, &loop, &QEventLoop::quit);
    if (timeoutMs) {
        QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    }
    if (logLevel >= NvLogLevel::NVLL_VERBOSE) {
        qInfo() << "Executing request:" << url.toString();
    }
    loop.exec(QEventLoop::ExcludeUserInputEvents);

    // Abort the request if it timed out
    if (!reply->isFinished())
    {
        if (logLevel >= NvLogLevel::NVLL_ERROR) {
            qWarning() << "Aborting timed out request for" << url.toString();
        }
        reply->abort();
    }

#if QT_VERSION < QT_VERSION_CHECK(6, 3, 0)
    // If we couldn't use fine-grained connection idle timeouts, kill them all now
    m_Nam->clearAccessCache();
#endif
    disconnect(sslErrorsConnection);

    disconnect(encryptedConnection);

    // Handle error
    if (reply->error() != QNetworkReply::NoError)
    {
        if (logLevel >= NvLogLevel::NVLL_ERROR) {
            qWarning() << command << "request failed with error:" << reply->error()
                       << reply->errorString();
        }

        if (reply->error() == QNetworkReply::SslHandshakeFailedError) {
            GfeHttpResponseException exception(401, "PLANK TLS validation failed");
            delete reply;
            throw exception;
        }
        else if (reply->error() == QNetworkReply::OperationCanceledError) {
            QtNetworkReplyException exception(QNetworkReply::TimeoutError, "Request timed out");
            delete reply;
            throw exception;
        }
        else {
            QtNetworkReplyException exception(reply->error(), reply->errorString());
            delete reply;
            throw exception;
        }
    }

    const bool plankTls = baseUrl.scheme() == "https";
    const bool approvedCertificate = !plankTls ||
            (isPlankCertificate(negotiatedPlankTls(reply)) &&
             pinAccepts(negotiatedPlankTls(reply)));
    const bool approvedProtocol = !plankTls ||
            negotiatedPlankTls(reply).sessionProtocol() == QSsl::TlsV1_3;
    if (!approvedCertificate || !approvedProtocol) {
        qWarning() << "Rejecting PLANK TLS session"
                   << "certificate" << approvedCertificate
                   << "tls13" << approvedProtocol
                   << "protocol" << reply->sslConfiguration().sessionProtocol()
                   << "cipherProtocol" << reply->sslConfiguration().sessionCipher().protocol();
        GfeHttpResponseException exception(401, "Invalid PLANK TLS session");
        delete reply;
        throw exception;
    }

    return reply;
}
