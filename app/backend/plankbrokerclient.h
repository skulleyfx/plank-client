#pragma once

#include "plankbroker.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <exception>
#include <functional>

// Blocking HTTPS client for the PLANK broker public API. Each request uses a
// fresh QNetworkAccessManager and a local event loop, so calls are safe from
// any worker thread and a TLS session is never reused across a trust decision.
//
// Trust: TLS 1.3 only; the broker leaf is accepted if and only if its SPKI
// SHA-256 matches one configured pin. WebPKI, host name and expiry are not
// consulted and verification is never disabled. An empty pin list refuses to
// connect.
//
// Ported from the Fernweh client (Finn Jaeger, GPLv3), with device-bound
// sessions (section 14.2) but without passkeys, enrolment, diagnostics or
// downloads.
class PlankBrokerError : public std::exception
{
public:
    enum Kind {
        NotConfigured,   // no valid pin / host
        Network,         // unreachable, timeout
        Tls,             // pin mismatch, not TLS 1.3
        Denied,          // generic auth failure / host not admitted
        RateLimited,     // HTTP 429, see retryAfter()
        SessionExpired,  // bearer rejected; sign in again
        Unavailable,     // host temporarily offline
        Protocol,        // malformed reply
        ExtraStep,       // broker wants a code / passkey this client cannot give
        AdmissionToken,  // broker issued a host admission token (not supported)
        ServerBusy,      // HTTP 5xx (broker or relay unavailable, no free port)
        BadRequest,      // HTTP 400 (client and broker disagree)
        DeviceKeyUnavailable, // local device key could not sign right now; retry
        ClockWrong,      // this computer's clock is outside the broker's device-proof skew
    };

    PlankBrokerError(Kind kind, int retryAfter = 0) : m_Kind(kind), m_RetryAfter(retryAfter) {}

    Kind kind() const { return m_Kind; }
    int retryAfter() const { return m_RetryAfter; }
    const char* what() const noexcept override { return "PLANK broker request failed"; }

    // Deliberately generic, user-facing text; no broker-supplied strings.
    QString userMessage() const;

private:
    Kind m_Kind;
    int m_RetryAfter;
};

class PlankBrokerClient
{
public:
    // Device-bound sessions (section 14.2); both optional, called on the
    // requesting thread.
    // devicePublicKey: base64 SPKI of this device's key for the broker
    //   (created on first use), or empty to sign in unbound.
    // deviceSigner: signature over a proof message for a bearer request.
    //   NoKey sends the request without proof headers; Failed sends nothing
    //   and throws DeviceKeyUnavailable, so a bound session is never signed
    //   out just because signing was briefly impossible.
    struct DeviceSignature {
        enum Status { Signed, NoKey, Failed };
        Status status = Failed;
        QString signature;
    };
    // Thrown by a DevicePublicKeyProvider when the device key failed for a
    // passing reason (not "no TPM"): sign-in then goes on unbound and flags it.
    struct DeviceKeyTrouble {};
    using DevicePublicKeyProvider = std::function<QString()>;
    using DeviceSigner = std::function<DeviceSignature(const QByteArray& message)>;

    struct Config {
        QString host;
        quint16 port = PlankBroker::DefaultPort;
        QStringList pins;
        DevicePublicKeyProvider devicePublicKey;
        DeviceSigner deviceSigner;
        int requestTimeoutMs = 0; // 0 = built-in per request kind
    };

    explicit PlankBrokerClient(Config config);

    const Config& config() const { return m_Config; }

    // Throws PlankBrokerError::NotConfigured unless host and >=1 valid pin.
    void checkConfigured() const;

    // Password-only sign-in: auth/start {"username"}, then auth/respond with
    // the password for the "secret" prompt. Returns the authenticated reply.
    // Throws Denied (wrong credentials, unknown user), RateLimited,
    // ExtraStep (the broker asked for a code or passkey, or a second
    // challenge), Tls, Network or Protocol. The password is never stored or logged;
    // it is used only for the one respond request. (Qt strings are copied
    // internally, so no guarantee is made about erasing it from memory.)
    PlankBroker::AuthReply signIn(const QString& username, QString password) const;

    // Bearer calls.
    // background: a timed refresh; the broker then renews neither the
    // sign-in's idle clock nor any lease (needs a broker that knows it;
    // older brokers ignore the query).
    QVector<PlankBroker::Host> hosts(const QString& sessionToken, bool background = false) const;
    // Leased endpoint for a host. Throws AdmissionToken when the broker
    // issued a host admission token (hosts may use admission "none").
    PlankBroker::Lease connect(const QString& sessionToken, const QString& hostId) const;
    // Returns the seconds the lease now lasts.
    int keepalive(const QString& sessionToken, const QString& hostId) const;
    // Verified PNG bytes for a host picture (empty on any verification
    // failure, e.g. wrong hash). Uses the same pinned JSON path as hosts().
    // Throws like hosts() on transport and session errors.
    QByteArray hostImage(const QString& sessionToken, const QString& hostId,
                         const QString& expectedSha256) const;
    void logout(const QString& sessionToken) const;

    struct Response {
        int status = 0;
        QByteArray body;
        // From the broker's HTTP Date header (0 when absent), with the local
        // clock at the same moment and the offset the request was signed with.
        qint64 serverUnix = 0;
        qint64 localUnix = 0;
        qint64 offsetUsed = 0;
    };

private:
    // One attempt; request() adds the clock-skew correction for bound sessions.
    // query: optional URL query (not covered by the device proof, which signs the path).
    Response requestOnce(const QByteArray& method, const QString& path,
                         const QJsonObject* body, const QString& sessionToken,
                         const QString& query = QString()) const;
    Response request(const QByteArray& method, const QString& path,
                     const QJsonObject* body, const QString& sessionToken,
                     const QString& query = QString()) const;
    static void throwForBearerStatus(int status, const QByteArray& body);
    PlankBroker::AuthReply sendAuth(const QString& path, const QJsonObject& body) const;

    Config m_Config;
};
