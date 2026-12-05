#include "plankbrokerclient.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QHash>
#include <QLocale>
#include <QMutex>
#include <QMutexLocker>
#include <QTimeZone>
#include <QEventLoop>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QScopedPointer>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslError>
#include <QSslSocket>
#include <QTimer>
#include <QUrl>

namespace {
constexpr int RequestTimeoutMs = 10000;
// Password verification goes through Kerberos on the broker; allow the KDC
// round trips some slack.
constexpr int AuthenticationTimeoutMs = 20000;

bool leafMatchesPins(const QSslConfiguration& configuration, const QStringList& pins)
{
    const QSslCertificate leaf = configuration.peerCertificate();
    return !leaf.isNull() && PlankBroker::spkiPinMatches(leaf.toDer(), pins);
}
}

QString PlankBrokerError::userMessage() const
{
    switch (m_Kind) {
    case NotConfigured:
        return QCoreApplication::translate("PlankBroker",
            "Remote access is not configured. Enter the broker address and its key (SPKI SHA-256 pin).");
    case Network:
        return QCoreApplication::translate("PlankBroker",
            "The remote access server could not be reached.");
    case Tls:
        return QCoreApplication::translate("PlankBroker",
            "The remote access server's identity could not be verified. Check the broker key (pin).");
    case Denied:
        return QCoreApplication::translate("PlankBroker", "Sign-in or access was refused.");
    case RateLimited:
        return QCoreApplication::translate("PlankBroker",
            "Too many attempts. Try again in %1 seconds.").arg(qMax(1, m_RetryAfter));
    case SessionExpired:
        return QCoreApplication::translate("PlankBroker",
            "Your remote session has ended. Please sign in again.");
    case Unavailable:
        return QCoreApplication::translate("PlankBroker",
            "The workstation is temporarily unavailable.");
    case ExtraStep:
        return QCoreApplication::translate("PlankBroker",
            "The remote access server asked for an extra sign-in step (a code or passkey). "
            "This client signs in with the password only; ask your administrator to check the broker setup.");
    case ClockWrong:
        return QCoreApplication::translate("PlankBroker",
            "This computer's clock is wrong; fix the time and sign in again.");
    case DeviceKeyUnavailable:
        return QCoreApplication::translate("PlankBroker",
            "This computer's sign-in key is unavailable. Unlock this computer and try again.");
    case AdmissionToken:
        return QCoreApplication::translate("PlankBroker",
            "The remote access server issued a host admission token, which this client does not support. "
            "Ask your administrator to set the workstation's admission to none.");
    case ServerBusy:
        return QCoreApplication::translate("PlankBroker",
            "The remote access server is busy or unavailable. Try again in a moment.");
    case BadRequest:
        return QCoreApplication::translate("PlankBroker",
            "The remote access server did not accept the request. This client and the server may be different versions.");
    case Protocol:
    default:
        return QCoreApplication::translate("PlankBroker",
            "The remote access server returned an unexpected response.");
    }
}

PlankBrokerClient::PlankBrokerClient(Config config)
    : m_Config(std::move(config))
{
    m_Config.host = m_Config.host.trimmed();
    m_Config.pins = PlankBroker::normalizePins(m_Config.pins);
}

void PlankBrokerClient::checkConfigured() const
{
    if (m_Config.pins.isEmpty() || m_Config.port == 0 ||
            !PlankBroker::isEndpointName(m_Config.host)) {
        throw PlankBrokerError(PlankBrokerError::NotConfigured);
    }
}

namespace {
// Beyond this the clock is reported to the user as wrong (the broker's
// device_proof_skew_secs is configurable up to 300; the default is smaller).
constexpr qint64 DeviceProofSkewSeconds = 30;

// Seconds to add to this computer's clock to get the broker's, learnt from
// the HTTP Date header of broker replies, per broker address.
QMutex clockMutex;
QHash<QString, qint64>& clockOffsets()
{
    static QHash<QString, qint64> offsets;
    return offsets;
}
qint64 clockOffset(const QString& authority)
{
    QMutexLocker lock(&clockMutex);
    return clockOffsets().value(authority, 0);
}
void setClockOffset(const QString& authority, qint64 offset)
{
    QMutexLocker lock(&clockMutex);
    clockOffsets().insert(authority, offset);
}
// RFC 9110 IMF-fixdate, e.g. "Sun, 06 Nov 1994 08:49:37 GMT"; 0 when unparsable.
qint64 parseHttpDate(const QByteArray& value)
{
    const QDateTime parsed = QLocale::c().toDateTime(QString::fromLatin1(value).trimmed(),
                                                     QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"));
    if (!parsed.isValid()) return 0;
    return QDateTime(parsed.date(), parsed.time(), QTimeZone::UTC).toSecsSinceEpoch();
}
}

PlankBrokerClient::Response PlankBrokerClient::request(const QByteArray& method, const QString& path,
                                                       const QJsonObject* body,
                                                       const QString& sessionToken,
                                                       const QString& query) const
{
    Response response = requestOnce(method, path, body, sessionToken, query);
    // A bound session answers 401 when the proof time is outside its skew. If
    // the broker's Date shows our clock is off, retry once with the corrected
    // time before this is treated as an ended session.
    if (response.status == 401 && !sessionToken.isEmpty() && m_Config.deviceSigner && response.serverUnix > 0) {
        const qint64 offset = response.serverUnix - response.localUnix;
        if (qAbs(offset - response.offsetUsed) > 1) {
            response = requestOnce(method, path, body, sessionToken, query);
            if (response.status == 401 && qAbs(offset) > DeviceProofSkewSeconds)
                throw PlankBrokerError(PlankBrokerError::ClockWrong);
        }
    }
    return response;
}

PlankBrokerClient::Response PlankBrokerClient::requestOnce(const QByteArray& method, const QString& path,
                                                           const QJsonObject* body,
                                                       const QString& sessionToken,
                                                       const QString& query) const
{
    checkConfigured();
    const QString authority = QStringLiteral("%1:%2").arg(m_Config.host.trimmed().toLower()).arg(m_Config.port);
    const qint64 offsetUsed = clockOffset(authority);
    if (!sessionToken.isEmpty() &&
            !PlankBroker::isPrintableAscii(sessionToken, PlankBroker::MaximumTokenLength)) {
        throw PlankBrokerError(PlankBrokerError::SessionExpired);
    }

    QUrl url;
    url.setScheme(QStringLiteral("https"));
    url.setHost(m_Config.host);
    url.setPort(m_Config.port);
    url.setPath(path, QUrl::StrictMode);
    if (!query.isEmpty()) url.setQuery(query, QUrl::StrictMode);

    QNetworkRequest request(url);
    QSslConfiguration ssl = QSslConfiguration::defaultConfiguration();
    ssl.setProtocol(QSsl::TlsV1_3OrLater);
    // No WebPKI: with no trust anchors every handshake reports errors, and
    // the only way through is the SPKI pin check below.
    ssl.setCaCertificates({});
    ssl.setPeerVerifyMode(QSslSocket::VerifyPeer);
    request.setSslConfiguration(ssl);
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    request.setRawHeader("Accept", "application/json");
    request.setRawHeader("Cache-Control", "no-store");
    QByteArray payload;
    if (body != nullptr) {
        request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        payload = QJsonDocument(*body).toJson(QJsonDocument::Compact);
    }
    if (!sessionToken.isEmpty()) {
        request.setRawHeader("Authorization", "Bearer " + sessionToken.toLatin1());
        if (m_Config.deviceSigner) {
            // Section 14.2: prove possession of the device key the session is
            // bound to. No key on this device: send as before (a bound
            // session will answer 401). Signing impossible right now: do not
            // send an unsigned request that would end a bound session.
            const qint64 now = QDateTime::currentSecsSinceEpoch() + offsetUsed;
            const QByteArray message = PlankBroker::deviceProofMessage(
                        method, url.path(QUrl::FullyEncoded).toUtf8(), now, sessionToken, payload);
            const DeviceSignature signature = m_Config.deviceSigner(message);
            if (signature.status == DeviceSignature::Signed && PlankBroker::isDeviceSignature(signature.signature)) {
                request.setRawHeader(PlankBroker::deviceTimeHeader(), QByteArray::number(now));
                request.setRawHeader(PlankBroker::deviceProofHeader(), signature.signature.toLatin1());
            } else if (signature.status != DeviceSignature::NoKey) {
                qWarning() << "Remote access: the device key could not sign this request; not sending it";
                throw PlankBrokerError(PlankBrokerError::DeviceKeyUnavailable);
            }
        }
    }

    // A fresh manager per request guarantees the encrypted() signal (the pin
    // is re-checked there before any request bytes are written).
    QNetworkAccessManager manager;
    manager.setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    bool verified = false;
    bool rejected = false;
    const QStringList pins = m_Config.pins;
    QObject::connect(&manager, &QNetworkAccessManager::sslErrors, &manager,
                     [&](QNetworkReply* reply, const QList<QSslError>& errors) {
        if (leafMatchesPins(reply->sslConfiguration(), pins)) {
            reply->ignoreSslErrors(errors);
        } else {
            rejected = true;
        }
    });
    QObject::connect(&manager, &QNetworkAccessManager::encrypted, &manager, [&](QNetworkReply* reply) {
        const QSslConfiguration negotiated = reply->sslConfiguration();
        if (leafMatchesPins(negotiated, pins) && negotiated.sessionProtocol() == QSsl::TlsV1_3) {
            verified = true;
        } else {
            rejected = true;
            reply->abort();
        }
    });

    QNetworkReply* rawReply = body != nullptr ?
                manager.sendCustomRequest(request, method, payload) :
                manager.sendCustomRequest(request, method);
    QScopedPointer<QNetworkReply> reply(rawReply);
    reply->setReadBufferSize(PlankBroker::MaximumReplyBytes + 1);
    QByteArray response;
    bool oversized = false;
    auto drain = [&]() {
        response += reply->read(PlankBroker::MaximumReplyBytes + 1 - response.size());
        if (response.size() > PlankBroker::MaximumReplyBytes) {
            oversized = true;
            reply->abort();
        }
    };
    QEventLoop loop;
    QObject::connect(reply.data(), &QNetworkReply::readyRead, &loop, drain);
    QObject::connect(reply.data(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    if (QCoreApplication::instance() != nullptr) {
        QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit,
                         &loop, &QEventLoop::quit);
    }
    const bool authentication = path.startsWith(QLatin1String("/v1/auth/"));
    QTimer::singleShot(m_Config.requestTimeoutMs > 0 ? m_Config.requestTimeoutMs :
                       authentication ? AuthenticationTimeoutMs : RequestTimeoutMs,
                       &loop, &QEventLoop::quit);
    if (!reply->isFinished()) loop.exec(QEventLoop::ExcludeUserInputEvents);
    if (!reply->isFinished()) reply->abort();
    if (!oversized) drain();

    // Nothing from an unverified peer is interpreted, not even a status.
    if (rejected) {
        response.fill('\0');
        throw PlankBrokerError(PlankBrokerError::Tls);
    }
    if (!verified) {
        response.fill('\0');
        throw PlankBrokerError(reply->error() == QNetworkReply::SslHandshakeFailedError ?
                                   PlankBrokerError::Tls : PlankBrokerError::Network);
    }
    if (oversized) {
        response.fill('\0');
        throw PlankBrokerError(PlankBrokerError::Protocol);
    }
    Response result;
    result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (result.status == 0) {
        throw PlankBrokerError(PlankBrokerError::Network);
    }
    result.body = response;
    result.localUnix = QDateTime::currentSecsSinceEpoch();
    result.offsetUsed = offsetUsed;
    result.serverUnix = parseHttpDate(reply->rawHeader("Date"));
    if (result.serverUnix > 0) setClockOffset(authority, result.serverUnix - result.localUnix);
    return result;
}

PlankBroker::AuthReply PlankBrokerClient::sendAuth(const QString& path, const QJsonObject& body) const
{
    Response response = request("POST", path, &body, QString());
    const int status = response.status;
    const PlankBroker::AuthReply reply = PlankBroker::parseAuthReply(response.status, response.body);
    response.body.fill('\0');
    if (reply.kind == PlankBroker::ReplyKind::Malformed) {
        if (status >= 500) throw PlankBrokerError(PlankBrokerError::ServerBusy);
        if (status == 400) throw PlankBrokerError(PlankBrokerError::BadRequest);
    }
    switch (reply.kind) {
    case PlankBroker::ReplyKind::Challenge:
    case PlankBroker::ReplyKind::Authenticated:
        return reply;
    case PlankBroker::ReplyKind::Denied:
        throw PlankBrokerError(PlankBrokerError::Denied);
    case PlankBroker::ReplyKind::RateLimited:
        throw PlankBrokerError(PlankBrokerError::RateLimited, reply.retryAfter);
    default:
        throw PlankBrokerError(PlankBrokerError::Protocol);
    }
}

PlankBroker::AuthReply PlankBrokerClient::signIn(const QString& username, QString password) const
{
    checkConfigured();
    if (!PlankBroker::isValidUsername(username) || password.isEmpty()) {
        password.fill(QChar('\0'));
        throw PlankBrokerError(PlankBrokerError::Denied);
    }

    // Step 1: the user name, plus this device's key when one is at hand
    // (section 14.2); no method (password). Never fail because of the key:
    // without one, or if the broker refuses it, sign in unbound.
    QJsonObject startBody {{QStringLiteral("username"), username}};
    bool sentDeviceKey = false;
    bool deviceKeyTrouble = false;
    if (m_Config.devicePublicKey) {
        QString deviceKey;
        try {
            deviceKey = m_Config.devicePublicKey();
        } catch (const DeviceKeyTrouble&) {
            deviceKeyTrouble = true;
        } catch (...) {
        }
        if (PlankBroker::isDevicePublicKey(deviceKey)) {
            startBody.insert(QStringLiteral("device_key"), deviceKey);
            sentDeviceKey = true;
        }
    }
    PlankBroker::AuthReply challenge;
    try {
        try {
            challenge = sendAuth(QStringLiteral("/v1/auth/start"), startBody);
        } catch (const PlankBrokerError& error) {
            // A broker that does not understand device_key answers 400.
            if (!sentDeviceKey || error.kind() != PlankBrokerError::BadRequest) throw;
            startBody.remove(QStringLiteral("device_key"));
            sentDeviceKey = false;
            qWarning() << "Remote access: broker refused the device key; signing in unbound";
            challenge = sendAuth(QStringLiteral("/v1/auth/start"), startBody);
        }
    } catch (...) {
        password.fill(QChar('\0'));
        throw;
    }
    if (challenge.kind != PlankBroker::ReplyKind::Challenge) {
        password.fill(QChar('\0'));
        throw PlankBrokerError(PlankBrokerError::Protocol);
    }

    // Step 2: answer the prompts with the password only. An extra prompt (a
    // code, a passkey) is refused here, before anything is sent.
    QJsonArray responses;
    const PlankBroker::BuildResult built =
            PlankBroker::buildPasswordResponses(challenge.prompts, password, responses);
    password.fill(QChar('\0'));
    if (built != PlankBroker::BuildResult::Ok) {
        throw PlankBrokerError(built == PlankBroker::BuildResult::UnsupportedPrompt ?
                                   PlankBrokerError::ExtraStep : PlankBrokerError::Denied);
    }
    const QJsonObject respondBody {
        {QStringLiteral("conversation_id"), challenge.conversationId},
        {QStringLiteral("responses"), responses},
    };
    responses = QJsonArray();
    PlankBroker::AuthReply reply = sendAuth(QStringLiteral("/v1/auth/respond"), respondBody);
    if (reply.kind == PlankBroker::ReplyKind::Challenge) {
        // A second challenge step: not supported.
        throw PlankBrokerError(PlankBrokerError::ExtraStep);
    }
    if (reply.kind != PlankBroker::ReplyKind::Authenticated) {
        throw PlankBrokerError(PlankBrokerError::Protocol);
    }
    // Only a sign-in that sent this device's key can be bound to it.
    reply.deviceBound = reply.deviceBound && sentDeviceKey;
    reply.deviceKeyTrouble = deviceKeyTrouble && !sentDeviceKey;
    return reply;
}

void PlankBrokerClient::throwForBearerStatus(int status, const QByteArray& body)
{
    switch (PlankBroker::classifyBearerStatus(status)) {
    case PlankBroker::BearerStatus::Ok:
        return;
    case PlankBroker::BearerStatus::SessionExpired:
        throw PlankBrokerError(PlankBrokerError::SessionExpired);
    case PlankBroker::BearerStatus::RateLimited: {
        QJsonObject object;
        const int retryAfter = PlankBroker::parseObject(body, object) ?
                    PlankBroker::retryAfterFrom(object) : PlankBroker::DefaultRetryAfterSeconds;
        throw PlankBrokerError(PlankBrokerError::RateLimited, retryAfter);
    }
    case PlankBroker::BearerStatus::Unavailable:
        // 409: the host is known and assigned but not usable right now.
        throw PlankBrokerError(PlankBroker::isTransientOfflineResponse(status, body) ?
                                   PlankBrokerError::Unavailable : PlankBrokerError::Denied);
    case PlankBroker::BearerStatus::Denied:
        throw PlankBrokerError(PlankBrokerError::Denied);
    default:
        if (status >= 500) throw PlankBrokerError(PlankBrokerError::ServerBusy);
        if (status == 400) throw PlankBrokerError(PlankBrokerError::BadRequest);
        throw PlankBrokerError(PlankBrokerError::Protocol);
    }
}

QVector<PlankBroker::Host> PlankBrokerClient::hosts(const QString& sessionToken, bool background) const
{
    if (sessionToken.isEmpty()) throw PlankBrokerError(PlankBrokerError::SessionExpired);
    const Response response = request("GET", QStringLiteral("/v1/hosts"), nullptr, sessionToken,
                                      background ? QStringLiteral("background=1") : QString());
    throwForBearerStatus(response.status, response.body);
    QVector<PlankBroker::Host> hosts;
    if (!PlankBroker::parseHosts(response.body, hosts)) {
        throw PlankBrokerError(PlankBrokerError::Protocol);
    }
    return hosts;
}

QByteArray PlankBrokerClient::hostImage(const QString& sessionToken, const QString& hostId,
                                        const QString& expectedSha256) const
{
    if (sessionToken.isEmpty()) throw PlankBrokerError(PlankBrokerError::SessionExpired);
    if (!PlankBroker::isHostId(hostId)) throw PlankBrokerError(PlankBrokerError::Denied);
    const Response response = request("GET", PlankBroker::hostActionPath(hostId, QStringLiteral("image")),
                                      nullptr, sessionToken);
    throwForBearerStatus(response.status, response.body);
    QByteArray png;
    if (!PlankBroker::parseHostImage(response.body, expectedSha256, png)) return QByteArray();
    return png;
}

PlankBroker::Lease PlankBrokerClient::connect(const QString& sessionToken, const QString& hostId) const
{
    if (sessionToken.isEmpty()) throw PlankBrokerError(PlankBrokerError::SessionExpired);
    if (!PlankBroker::isHostId(hostId)) throw PlankBrokerError(PlankBrokerError::Denied);
    const QJsonObject empty;
    Response response = request("POST", PlankBroker::hostActionPath(hostId, QStringLiteral("connect")),
                                &empty, sessionToken);
    throwForBearerStatus(response.status, response.body);
    PlankBroker::Lease lease;
    const bool parsed = PlankBroker::parseLease(response.body, lease);
    response.body.fill('\0');
    if (!parsed) throw PlankBrokerError(PlankBrokerError::Protocol);
    // TODO: host admission tokens (gssapi_token / broker_token) are not
    // supported; our hosts use admission "none" and the usual PLANK sign-in.
    if (lease.admissionRequired) throw PlankBrokerError(PlankBrokerError::AdmissionToken);
    return lease;
}

int PlankBrokerClient::keepalive(const QString& sessionToken, const QString& hostId) const
{
    if (sessionToken.isEmpty()) throw PlankBrokerError(PlankBrokerError::SessionExpired);
    if (!PlankBroker::isHostId(hostId)) throw PlankBrokerError(PlankBrokerError::Denied);
    const QJsonObject empty;
    const Response response = request("POST", PlankBroker::hostActionPath(hostId, QStringLiteral("keepalive")),
                                      &empty, sessionToken);
    throwForBearerStatus(response.status, response.body);
    int expiresIn = 0;
    if (!PlankBroker::parseKeepalive(response.body, expiresIn)) {
        throw PlankBrokerError(PlankBrokerError::Protocol);
    }
    return expiresIn;
}

void PlankBrokerClient::logout(const QString& sessionToken) const
{
    if (sessionToken.isEmpty()) return;
    const QJsonObject empty;
    const Response response = request("POST", QStringLiteral("/v1/logout"), &empty, sessionToken);
    // An already-ended session is a successful logout.
    if (response.status == 401) return;
    throwForBearerStatus(response.status, response.body);
}
