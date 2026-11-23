#pragma once

// Pure, dependency-light logic for the PLANK broker ("Remote access") mode:
// broker trust (SPKI pins), address parsing, reply parsing, sign-in answers,
// lease parsing and keepalive scheduling. Header-only and free of networking
// so it is unit-testable without a broker, host or window (tests/plankbroker).
//
// Contract: the PLANK broker public API (fernweh docs/fernweh/broker.md,
// apps/broker/src/api.rs): client to broker over HTTPS / TLS 1.3 with a
// pinned SPKI SHA-256; /v1/auth/start, /v1/auth/respond, /v1/hosts,
// /v1/hosts/{id}/connect, /v1/hosts/{id}/keepalive, /v1/logout.
//
// Ported from the Fernweh client's plankbroker.h (Finn Jaeger), cut down to
// the password-only sign-in and the "admission none" connect that PLANK
// uses: no OTP, passkey, enrolment, diagnostics or updates (device-bound
// sessions, section 14.2, are supported).

#include <QBuffer>
#include <QByteArray>
#include <QCryptographicHash>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <QtGlobal>
#include <limits>

namespace PlankBroker
{

constexpr quint16 DefaultPort = 29000;
constexpr int MaximumReplyBytes = 256 * 1024;
constexpr int MaximumTokenLength = 512;
constexpr int MaximumHosts = 256;
constexpr int MaximumHostImageBytes = 128 * 1024;
constexpr int MinimumHostImageSide = 16;
constexpr int MaximumHostImageSide = 256;
constexpr int MaximumPrompts = 8;
constexpr int DefaultRetryAfterSeconds = 30;
constexpr int MaximumRetryAfterSeconds = 3600;
constexpr int DefaultLeaseSeconds = 30;

// ---------------------------------------------------------------------------
// SHA-256 hex values (broker SPKI pins)
// ---------------------------------------------------------------------------

inline bool isCanonicalSha256Hex(const QString& value)
{
    if (value.size() != 64) return false;
    for (const QChar c : value) {
        const ushort u = c.unicode();
        if (!((u >= '0' && u <= '9') || (u >= 'a' && u <= 'f'))) return false;
    }
    return true;
}

// Accepts common spellings (upper case, colon- or space-separated octets) and
// returns the canonical lower-case 64-hex form, or an empty string.
inline QString normalizePin(const QString& input)
{
    QString compact;
    compact.reserve(64);
    for (const QChar c : input) {
        if (c == QLatin1Char(':') || c.isSpace()) continue;
        compact.append(c.toLower());
    }
    return isCanonicalSha256Hex(compact) ? compact : QString();
}

// Splits a user-entered pin list (newline, comma or semicolon separated).
// Invalid entries are dropped and reported through `rejected`.
inline QStringList parsePinList(const QString& text, QStringList* rejected = nullptr)
{
    QStringList pins;
    const QStringList parts = text.split(QRegularExpression(QStringLiteral("[,;\\n\\r]+")),
                                         Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        const QString trimmed = part.trimmed();
        if (trimmed.isEmpty()) continue;
        const QString pin = normalizePin(trimmed);
        if (pin.isEmpty()) {
            if (rejected != nullptr) rejected->append(trimmed);
            continue;
        }
        if (!pins.contains(pin)) pins.append(pin);
    }
    return pins;
}

inline QStringList normalizePins(const QStringList& input)
{
    return parsePinList(input.join(QLatin1Char('\n')));
}

// ---------------------------------------------------------------------------
// Minimal DER walk: Certificate -> TBSCertificate -> SubjectPublicKeyInfo.
// Backend independent (OpenSSL / Schannel differ in QSslKey::toDer()).
// ---------------------------------------------------------------------------

namespace detail
{
struct Tlv {
    quint8 tag = 0;
    int headerLength = 0;
    int contentLength = 0;
    int totalLength() const { return headerLength + contentLength; }
};

inline bool readTlv(const QByteArray& data, int offset, int end, Tlv& tlv)
{
    if (offset < 0 || offset + 2 > end || end > data.size()) return false;
    tlv.tag = static_cast<quint8>(data.at(offset));
    // Multi-byte tag numbers never occur in the X.509 fields we walk.
    if ((tlv.tag & 0x1f) == 0x1f) return false;
    const quint8 first = static_cast<quint8>(data.at(offset + 1));
    int length = 0;
    int header = 2;
    if (first < 0x80) {
        length = first;
    } else {
        const int octets = first & 0x7f;
        if (octets == 0 || octets > 3 || offset + 2 + octets > end) return false;
        for (int i = 0; i < octets; ++i) {
            length = (length << 8) | static_cast<quint8>(data.at(offset + 2 + i));
        }
        // DER requires the shortest length form.
        if (length < 0x80 || (octets > 1 && static_cast<quint8>(data.at(offset + 2)) == 0)) return false;
        header += octets;
    }
    if (length < 0 || offset + header + length > end) return false;
    tlv.headerLength = header;
    tlv.contentLength = length;
    return true;
}
}

// Returns the complete DER TLV of the certificate's SubjectPublicKeyInfo, or
// an empty array for anything that is not a well-formed X.509 certificate.
inline QByteArray subjectPublicKeyInfoDer(const QByteArray& certificateDer)
{
    using detail::Tlv;
    using detail::readTlv;
    Tlv certificate;
    if (!readTlv(certificateDer, 0, certificateDer.size(), certificate) ||
            certificate.tag != 0x30 || certificate.totalLength() != certificateDer.size()) {
        return {};
    }
    Tlv tbs;
    const int tbsOffset = certificate.headerLength;
    if (!readTlv(certificateDer, tbsOffset, certificateDer.size(), tbs) || tbs.tag != 0x30) return {};
    int offset = tbsOffset + tbs.headerLength;
    const int tbsEnd = tbsOffset + tbs.totalLength();

    Tlv field;
    if (!readTlv(certificateDer, offset, tbsEnd, field)) return {};
    if (field.tag == 0xa0) { // [0] EXPLICIT version
        offset += field.totalLength();
        if (!readTlv(certificateDer, offset, tbsEnd, field)) return {};
    }
    // serialNumber INTEGER, signature SEQ, issuer SEQ, validity SEQ, subject SEQ
    static const quint8 expected[] = { 0x02, 0x30, 0x30, 0x30, 0x30 };
    for (const quint8 tag : expected) {
        if (field.tag != tag) return {};
        offset += field.totalLength();
        if (!readTlv(certificateDer, offset, tbsEnd, field)) return {};
    }
    if (field.tag != 0x30) return {};
    return certificateDer.mid(offset, field.totalLength());
}

inline QString spkiSha256Hex(const QByteArray& certificateDer)
{
    const QByteArray spki = subjectPublicKeyInfoDer(certificateDer);
    if (spki.isEmpty()) return {};
    return QString::fromLatin1(QCryptographicHash::hash(spki, QCryptographicHash::Sha256).toHex());
}

// Broker trust decision: the leaf's SPKI SHA-256 must equal one configured
// pin (current or spare). No WebPKI, no host-name check. An empty or wholly
// invalid pin list never matches.
inline bool spkiPinMatches(const QByteArray& certificateDer, const QStringList& pins)
{
    const QString actual = spkiSha256Hex(certificateDer);
    if (actual.isEmpty()) return false;
    for (const QString& pin : pins) {
        if (normalizePin(pin) == actual) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Small validators
// ---------------------------------------------------------------------------

inline bool isPrintableAscii(const QString& value, int maximumLength)
{
    if (value.isEmpty() || value.size() > maximumLength) return false;
    for (const QChar c : value) {
        if (c.unicode() < 0x21 || c.unicode() > 0x7e) return false;
    }
    return true;
}

inline bool isDisplayText(const QString& value, int maximumLength)
{
    if (value.size() > maximumLength) return false;
    for (const QChar c : value) {
        if (c.category() == QChar::Other_Control) return false;
    }
    return true;
}

inline bool isHostId(const QString& value)
{
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9](?:[A-Za-z0-9.-]{0,251}[A-Za-z0-9])?$"));
    return pattern.match(value).hasMatch();
}

// DNS name or IPv4 literal; the client dials exactly what it used to reach
// the broker, so nothing more exotic is expected.
inline bool isEndpointName(const QString& value)
{
    return isHostId(value);
}

// The broker lower-case user name rule (apps/broker/src/util.rs valid_username).
inline QString normalizeUsername(const QString& input)
{
    return input.trimmed().toLower();
}

inline bool isValidUsername(const QString& value)
{
    static const QRegularExpression pattern(QStringLiteral("^[a-z_][a-z0-9_.-]{0,31}$"));
    return pattern.match(value).hasMatch();
}

// "host" or "host:port" (default port 29000). Used for the broker address
// setting. Returns false for anything else (URLs, paths, IPv6 literals, port 0).
inline bool parseBrokerAddress(const QString& text, QString& host, quint16& port)
{
    host.clear();
    port = DefaultPort;
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 260) return false;
    quint16 parsedPort = DefaultPort;
    QString name = trimmed;
    const int colon = trimmed.indexOf(QLatin1Char(':'));
    if (colon >= 0) {
        if (trimmed.indexOf(QLatin1Char(':'), colon + 1) >= 0) return false;
        name = trimmed.left(colon);
        const QString portText = trimmed.mid(colon + 1);
        if (portText.isEmpty() || portText.size() > 5) return false;
        for (const QChar c : portText) {
            if (c.unicode() < '0' || c.unicode() > '9') return false;
        }
        const int value = portText.toInt();
        if (value < 1 || value > 65535) return false;
        parsedPort = static_cast<quint16>(value);
    }
    if (!isEndpointName(name)) return false;
    host = name;
    port = parsedPort;
    return true;
}

inline QString formatBrokerAddress(const QString& host, quint16 port)
{
    return host + QLatin1Char(':') + QString::number(port);
}

inline int retryAfterFrom(const QJsonObject& object)
{
    const QJsonValue value = object.value(QStringLiteral("retry_after"));
    if (!value.isDouble()) return DefaultRetryAfterSeconds;
    const double seconds = value.toDouble();
    if (!(seconds >= 1)) return 1;
    return static_cast<int>(qMin<double>(seconds, MaximumRetryAfterSeconds));
}

inline bool parseObject(const QByteArray& body, QJsonObject& object)
{
    if (body.size() > MaximumReplyBytes) return false;
    QJsonParseError error {};
    const QJsonDocument document = QJsonDocument::fromJson(body, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) return false;
    object = document.object();
    return true;
}

// ---------------------------------------------------------------------------
// Sign-in replies (/v1/auth/start and /v1/auth/respond)
// ---------------------------------------------------------------------------

enum class ReplyKind {
    Challenge,
    Authenticated,
    Denied,
    RateLimited,
    Malformed,
};

struct Prompt {
    QString id;
    QString style; // "secret", "otp", "text", "info" or "passkey"
    QString text;
};

struct AuthReply {
    ReplyKind kind = ReplyKind::Malformed;
    QString conversationId;
    QVector<Prompt> prompts;
    QString sessionToken;
    int expiresIn = 0;
    QString username;
    int retryAfter = 0;
    bool deviceBound = false; // section 14.2; absent means an unbound session
};

// {"state":"challenge","conversation_id","prompts":[{id,style,text}]}
inline bool parseChallenge(const QJsonObject& object, AuthReply& reply)
{
    const QString conversationId = object.value(QStringLiteral("conversation_id")).toString();
    const QJsonValue promptsValue = object.value(QStringLiteral("prompts"));
    if (!isPrintableAscii(conversationId, MaximumTokenLength) || !promptsValue.isArray()) return false;
    const QJsonArray prompts = promptsValue.toArray();
    if (prompts.isEmpty() || prompts.size() > MaximumPrompts) return false;
    QVector<Prompt> parsed;
    for (const QJsonValue& value : prompts) {
        if (!value.isObject()) return false;
        const QJsonObject promptObject = value.toObject();
        Prompt prompt;
        prompt.id = promptObject.value(QStringLiteral("id")).toString();
        prompt.style = promptObject.value(QStringLiteral("style")).toString();
        prompt.text = promptObject.value(QStringLiteral("text")).toString();
        // The style is kept as sent (unknown styles are refused later by
        // buildPasswordResponses, with a clear message, instead of as
        // "malformed" here).
        if (!isPrintableAscii(prompt.id, 64) || !isPrintableAscii(prompt.style, 32) ||
                !isDisplayText(prompt.text, 200)) {
            return false;
        }
        parsed.append(prompt);
    }
    reply.prompts = parsed;
    reply.conversationId = conversationId;
    reply.kind = ReplyKind::Challenge;
    return true;
}

// {"state":"authenticated","session_token","expires_in","username",...}.
// device_bound is read (section 14.2); other extra fields are ignored.
inline bool parseAuthenticated(const QJsonObject& object, AuthReply& reply)
{
    const QString token = object.value(QStringLiteral("session_token")).toString();
    const QJsonValue expires = object.value(QStringLiteral("expires_in"));
    const QString username = object.value(QStringLiteral("username")).toString();
    if (!isPrintableAscii(token, MaximumTokenLength) ||
            (!expires.isUndefined() && (!expires.isDouble() || expires.toDouble() < 1)) ||
            !isDisplayText(username, 255)) {
        reply.prompts.clear();
        return false;
    }
    reply.sessionToken = token;
    reply.expiresIn = expires.isUndefined() ? 0 : expires.toInt();
    reply.username = username;
    reply.deviceBound = object.value(QStringLiteral("device_bound")).toBool(false);
    reply.kind = ReplyKind::Authenticated;
    return true;
}

// Maps HTTP status + body of /v1/auth/start and /v1/auth/respond. Every auth
// failure is HTTP 200 {"state":"denied"}; rate limiting is HTTP 429.
inline AuthReply parseAuthReply(int httpStatus, const QByteArray& body)
{
    AuthReply reply;
    QJsonObject object;
    const bool parsed = parseObject(body, object);
    if (httpStatus == 429) {
        reply.kind = ReplyKind::RateLimited;
        reply.retryAfter = parsed ? retryAfterFrom(object) : DefaultRetryAfterSeconds;
        return reply;
    }
    if (httpStatus != 200 || !parsed) return reply; // Malformed

    const QString state = object.value(QStringLiteral("state")).toString();
    if (state == QLatin1String("denied")) {
        reply.kind = ReplyKind::Denied;
        return reply;
    }
    if (state == QLatin1String("challenge")) {
        parseChallenge(object, reply);
        return reply;
    }
    if (state == QLatin1String("authenticated")) {
        parseAuthenticated(object, reply);
        return reply;
    }
    return reply;
}

// Answers the broker prompts with the password only. A "secret" prompt takes
// the password and an "info" prompt takes "". Anything else (a one-time code,
// a passkey, a text question) is a sign-in step this client does not support:
// the result says so and nothing is sent.
enum class BuildResult { Ok, MissingPassword, UnsupportedPrompt };

inline BuildResult buildPasswordResponses(const QVector<Prompt>& prompts, const QString& password,
                                          QJsonArray& responses)
{
    responses = QJsonArray();
    bool answeredPassword = false;
    for (const Prompt& prompt : prompts) {
        if (prompt.style == QLatin1String("secret")) {
            if (password.isEmpty()) {
                responses = QJsonArray();
                return BuildResult::MissingPassword;
            }
            responses.append(password);
            answeredPassword = true;
        } else if (prompt.style == QLatin1String("info")) {
            responses.append(QString());
        } else {
            responses = QJsonArray();
            return BuildResult::UnsupportedPrompt;
        }
    }
    if (!answeredPassword) {
        responses = QJsonArray();
        return BuildResult::UnsupportedPrompt;
    }
    return BuildResult::Ok;
}

// ---------------------------------------------------------------------------
// Hosts, connect (lease), keepalive
// ---------------------------------------------------------------------------

struct Host {
    QString id;
    QString name;
    bool online = false;
    bool busy = false;
    QString inUseBy;
    QStringList connectedUsers;
    bool connectable = false;
    QString reason;
    // Optional picture hash (64 lower-case hex); empty when the broker sends
    // none or sends something invalid.
    QString imageSha256;
    // Optional hardware label from the broker ("specs"); empty when none.
    QString specs;
    // Installed PLANK Host version from the broker ("plank_version"); empty
    // when the broker does not know it.
    QString plankVersion;
};

inline bool parseHosts(const QByteArray& body, QVector<Host>& hosts)
{
    hosts.clear();
    QJsonObject object;
    if (!parseObject(body, object)) return false;
    const QJsonValue list = object.value(QStringLiteral("hosts"));
    if (!list.isArray()) return false;
    const QJsonArray array = list.toArray();
    if (array.size() > MaximumHosts) return false;
    QVector<Host> parsed;
    for (const QJsonValue& value : array) {
        if (!value.isObject()) return false;
        const QJsonObject entry = value.toObject();
        Host host;
        host.id = entry.value(QStringLiteral("id")).toString();
        const QJsonValue name = entry.value(QStringLiteral("name"));
        const QJsonValue online = entry.value(QStringLiteral("online"));
        const QJsonValue busy = entry.value(QStringLiteral("busy"));
        const QJsonValue inUseBy = entry.value(QStringLiteral("in_use_by"));
        const QJsonValue connectedUsers = entry.value(QStringLiteral("connected_users"));
        const QJsonValue connectable = entry.value(QStringLiteral("connectable"));
        const QJsonValue reason = entry.value(QStringLiteral("reason"));
        const QJsonValue specs = entry.value(QStringLiteral("specs"));
        if (!isHostId(host.id) || !online.isBool() || !connectable.isBool() ||
                !(busy.isBool() || busy.isNull() || busy.isUndefined()) ||
                !(name.isString() || name.isUndefined() || name.isNull()) ||
                !(inUseBy.isString() || inUseBy.isNull() || inUseBy.isUndefined()) ||
                !(connectedUsers.isArray() || connectedUsers.isUndefined()) ||
                !(reason.isString() || reason.isNull() || reason.isUndefined())) {
            return false;
        }
        host.name = name.toString();
        if (host.name.isEmpty()) host.name = host.id;
        host.online = online.toBool();
        host.busy = busy.toBool();
        host.inUseBy = inUseBy.toString();
        if (connectedUsers.toArray().size() > 4096) return false;
        for (const auto& user : connectedUsers.toArray()) {
            if (!user.isString() || user.toString().isEmpty() || !isDisplayText(user.toString(), 255)) return false;
            if (!host.connectedUsers.contains(user.toString())) host.connectedUsers.append(user.toString());
        }
        host.connectable = connectable.toBool();
        host.reason = reason.toString();
        // The hardware label is cosmetic: anything that is not a clean short
        // string is ignored; it never fails the host list.
        if (specs.isString()) {
            const QString label = specs.toString().trimmed();
            if (isDisplayText(label, 200)) host.specs = label;
        }
        // The version is cosmetic too: anything but a short clean string is ignored.
        const QJsonValue plankVersion = entry.value(QStringLiteral("plank_version"));
        if (plankVersion.isString()) {
            const QString version = plankVersion.toString().trimmed();
            if (!version.isEmpty() && isDisplayText(version, 32)) host.plankVersion = version;
        }
        // An invalid image hash is ignored; it never fails the host list.
        const QJsonValue imageSha = entry.value(QStringLiteral("image_sha256"));
        if (imageSha.isString() && isCanonicalSha256Hex(imageSha.toString())) {
            host.imageSha256 = imageSha.toString();
        }
        if (!isDisplayText(host.name, 253) || !isDisplayText(host.inUseBy, 255) ||
                !isDisplayText(host.reason, 200)) {
            return false;
        }
        parsed.append(host);
    }
    hosts = parsed;
    return true;
}

// Parses and verifies a /v1/hosts/{id}/image reply: type image/png, standard
// base64 of at most 128 KiB, sha256(data) equal to expectedSha256, and a PNG
// that decodes to 16..256 pixels per side. On success returns the verified PNG
// bytes in pngOut; on any failure pngOut is cleared.
inline bool parseHostImage(const QByteArray& body, const QString& expectedSha256, QByteArray& pngOut)
{
    pngOut.clear();
    if (!isCanonicalSha256Hex(expectedSha256)) return false;
    QJsonObject object;
    if (!parseObject(body, object)) return false;
    if (object.value(QStringLiteral("type")).toString() != QLatin1String("image/png")) return false;
    const QJsonValue sha = object.value(QStringLiteral("sha256"));
    const QJsonValue data = object.value(QStringLiteral("data"));
    if (!sha.isString() || sha.toString() != expectedSha256 || !data.isString()) return false;
    const QByteArray encoded = data.toString().toLatin1();
    // 4 base64 characters per 3 bytes: refuse before decoding anything large.
    if (encoded.size() > (MaximumHostImageBytes / 3 + 1) * 4) return false;
    const QByteArray::FromBase64Result decoded = QByteArray::fromBase64Encoding(encoded, QByteArray::Base64Encoding);
    if (!decoded || decoded.decoded.isEmpty() || decoded.decoded.size() > MaximumHostImageBytes) return false;
    const QByteArray png = decoded.decoded;
    const QString actual = QString::fromLatin1(QCryptographicHash::hash(png, QCryptographicHash::Sha256).toHex());
    if (actual != expectedSha256) return false;

    QBuffer buffer;
    buffer.setData(png);
    if (!buffer.open(QIODevice::ReadOnly)) return false;
    QImageReader reader(&buffer, "png");
    reader.setAllocationLimit(8); // MiB; a 256x256 RGBA image is 0.25 MiB
    const QSize size = reader.size(); // header only
    if (size.width() < MinimumHostImageSide || size.height() < MinimumHostImageSide ||
            size.width() > MaximumHostImageSide || size.height() > MaximumHostImageSide) {
        return false;
    }
    const QImage image = reader.read();
    if (image.isNull() || image.width() != size.width() || image.height() != size.height()) return false;
    pngOut = png;
    return true;
}

inline bool parseLeaseSeconds(const QJsonValue& value, int& seconds)
{
    if (!value.isDouble() || value.toDouble() < 1 ||
            value.toDouble() > (std::numeric_limits<int>::max)() ||
            value.toDouble() != static_cast<double>(value.toInt())) return false;
    seconds = value.toInt();
    return true;
}

// {"state":"ok","expires_in":N}
inline bool parseKeepalive(const QByteArray& body, int& expiresIn)
{
    expiresIn = 0;
    QJsonObject object;
    return parseObject(body, object) && object.value(QStringLiteral("state")) == QJsonValue(QStringLiteral("ok")) &&
            parseLeaseSeconds(object.value(QStringLiteral("expires_in")), expiresIn);
}

// Route of a brokered connect: Relay = endpoint:port is a broker lease,
// Direct = endpoint:port is the workstation itself (client on the office LAN).
enum class Route { Relay, Direct };

struct Lease {
    Route route = Route::Relay;
    QString endpoint;
    quint16 port = 0;
    QString hostCertSha256;
    QString username;
    // True when the broker issued anything the client would have to present
    // to the host: a non-empty gssapi_token, a broker_token, a local_username
    // or an auth_method other than "host_login". PLANK hosts use
    // admission "none": the broker answers with auth_method "host_login" (or
    // none) and an empty gssapi_token, and the client uses the usual PLANK
    // sign-in. Anything else is refused rather than ignored.
    bool admissionRequired = false;
    int expiresIn = DefaultLeaseSeconds;
};

// {"route","endpoint","port","host_cert_sha256","username","gssapi_token",
//  "expires_in", optional "auth_method"/"broker_token"/"local_username"}.
inline bool parseLease(const QByteArray& body, Lease& lease)
{
    lease = Lease();
    QJsonObject object;
    if (!parseObject(body, object)) return false;
    Lease parsed;
    parsed.endpoint = object.value(QStringLiteral("endpoint")).toString();
    const QJsonValue port = object.value(QStringLiteral("port"));
    parsed.hostCertSha256 = object.value(QStringLiteral("host_cert_sha256")).toString();
    parsed.username = object.value(QStringLiteral("username")).toString();
    const QJsonValue gssapi = object.value(QStringLiteral("gssapi_token"));
    const QJsonValue method = object.value(QStringLiteral("auth_method"));
    const QJsonValue brokerToken = object.value(QStringLiteral("broker_token"));
    const QJsonValue localUsername = object.value(QStringLiteral("local_username"));
    if (!(gssapi.isString() || gssapi.isUndefined() || gssapi.isNull()) ||
            !(method.isString() || method.isUndefined() || method.isNull()) ||
            !(brokerToken.isString() || brokerToken.isUndefined() || brokerToken.isNull()) ||
            !(localUsername.isString() || localUsername.isUndefined() || localUsername.isNull())) {
        return false;
    }
    const bool methodOk = method.isUndefined() || method.isNull() ||
            method.toString() == QLatin1String("host_login");
    parsed.admissionRequired = !gssapi.toString().isEmpty() ||
            !(brokerToken.isUndefined() || brokerToken.isNull()) ||
            !(localUsername.isUndefined() || localUsername.isNull()) ||
            !methodOk;
    const QJsonValue expires = object.value(QStringLiteral("expires_in"));
    // Brokers before the direct route omit "route": everything was relayed.
    const QJsonValue route = object.value(QStringLiteral("route"));
    if (route == QJsonValue(QStringLiteral("direct"))) {
        parsed.route = Route::Direct;
    } else if (!route.isUndefined() && route != QJsonValue(QStringLiteral("relay"))) {
        return false;
    }
    if (!isEndpointName(parsed.endpoint) || !port.isDouble() ||
            port.toDouble() != static_cast<double>(port.toInt()) ||
            port.toInt() < 1 || port.toInt() > 65535 ||
            !isCanonicalSha256Hex(parsed.hostCertSha256) ||
            !isPrintableAscii(parsed.username, 255) ||
            (!expires.isUndefined() && !parseLeaseSeconds(expires, parsed.expiresIn))) {
        return false;
    }
    parsed.port = static_cast<quint16>(port.toInt());
    lease = parsed;
    return true;
}

// Bearer-authenticated calls (hosts, connect, keepalive, logout).
enum class BearerStatus { Ok, SessionExpired, RateLimited, Unavailable, Denied, Malformed };

inline BearerStatus classifyBearerStatus(int httpStatus)
{
    if (httpStatus >= 200 && httpStatus < 300) return BearerStatus::Ok;
    if (httpStatus == 401) return BearerStatus::SessionExpired;
    if (httpStatus == 429) return BearerStatus::RateLimited;
    if (httpStatus == 409) return BearerStatus::Unavailable;
    if (httpStatus == 403 || httpStatus == 404 || httpStatus == 410) return BearerStatus::Denied;
    return BearerStatus::Malformed;
}

// 409 {"state":"unavailable","reason":"offline"}: the host is briefly not
// listening (for example a desktop handoff); worth retrying.
inline bool isTransientOfflineResponse(int httpStatus, const QByteArray& body)
{
    if (httpStatus != 409) return false;
    QJsonObject object;
    return parseObject(body, object) &&
            object.value(QStringLiteral("state")) == QLatin1String("unavailable") &&
            object.value(QStringLiteral("reason")) == QLatin1String("offline");
}

// Path for /v1/hosts/{id}/<action>, with the id as one encoded path segment.
inline QString hostActionPath(const QString& hostId, const QString& action)
{
    return QStringLiteral("/v1/hosts/") + QString::fromLatin1(QUrl::toPercentEncoding(hostId)) +
            QLatin1Char('/') + action;
}

// ---------------------------------------------------------------------------
// Device-bound sessions (section 14.2). Ported from the Fernweh client
// (Finn Jaeger, GPLv3).
// ---------------------------------------------------------------------------

// Standard (padded) base64 only; no URL alphabet, no whitespace.
inline bool decodeStandardBase64(const QString& value, QByteArray& decoded)
{
    const QByteArray encoded = value.toLatin1();
    if (value.isEmpty() || encoded.size() % 4 != 0) return false;
    for (const char c : encoded) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '+' || c == '/' || c == '=')) return false;
    }
    const QByteArray::FromBase64Result result =
            QByteArray::fromBase64Encoding(encoded, QByteArray::Base64Encoding);
    if (!result) return false;
    decoded = result.decoded;
    return true;
}

// The broker accepts P-256 SPKI DER keys of at most 200 bytes (91 in practice).
constexpr int MaximumDevicePublicKeyBytes = 200;
// A DER ECDSA P-256 signature is at most 72 bytes.
constexpr int MaximumDeviceSignatureBytes = 72;
constexpr int MinimumDeviceSignatureBytes = 8;
inline QByteArray deviceTimeHeader() { return QByteArrayLiteral("X-Plank-Device-Time"); }
inline QByteArray deviceProofHeader() { return QByteArrayLiteral("X-Plank-Device-Proof"); }

// "device_key" for /v1/auth/start: standard base64 of a DER SubjectPublicKeyInfo.
inline bool isDevicePublicKey(const QString& value)
{
    QByteArray decoded;
    return decodeStandardBase64(value, decoded) && !decoded.isEmpty() &&
            decoded.size() <= MaximumDevicePublicKeyBytes && decoded.at(0) == '\x30';
}

// X-Plank-Device-Proof value: standard base64 of a DER ECDSA signature.
inline bool isDeviceSignature(const QString& value)
{
    QByteArray decoded;
    return decodeStandardBase64(value, decoded) && decoded.size() >= MinimumDeviceSignatureBytes &&
            decoded.size() <= MaximumDeviceSignatureBytes && decoded.at(0) == '\x30';
}

// The UTF-8 message a device proof signs (apps/broker/src/device.rs):
//   plank-device-proof-v1\n<METHOD>\n<path>\n<time>\n<hex sha256(token)>\n<hex sha256(body)>
// METHOD upper case, path exactly as sent without the query, time in unix
// seconds (the broker accepts device_proof_skew_secs either way and refuses a
// replayed signature), body the exact request bytes (empty for GET), hex
// lower case.
inline QByteArray deviceProofMessage(const QByteArray& method, const QByteArray& path, qint64 unixTime,
                                     const QString& sessionToken, const QByteArray& body)
{
    const int query = path.indexOf('?');
    QByteArray message("plank-device-proof-v1\n");
    message += method.toUpper();
    message += '\n';
    message += query < 0 ? path : path.left(query);
    message += '\n';
    message += QByteArray::number(unixTime);
    message += '\n';
    message += QCryptographicHash::hash(sessionToken.toUtf8(), QCryptographicHash::Sha256).toHex();
    message += '\n';
    message += QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex();
    return message;
}

// CNG exports an uncompressed P-256 point and signs as fixed-width r || s;
// the broker wants SPKI DER and ASN.1 DER ECDSA respectively.
inline QByteArray p256Spki(const QByteArray& point)
{
    if (point.size() != 65 || point.front() != '\x04' || point.mid(1) == QByteArray(64, '\0')) return {};
    return QByteArray::fromHex("3059301306072a8648ce3d020106082a8648ce3d030107034200") + point;
}

inline QByteArray ecdsaDer(const QByteArray& raw)
{
    if (raw.size() != 64) return {};
    const auto integer = [](QByteArray value) {
        while (value.size() > 1 && value.front() == '\0') value.remove(0, 1);
        if (value == QByteArray(1, '\0')) return QByteArray();
        if (static_cast<unsigned char>(value.front()) & 0x80) value.prepend('\0');
        return QByteArray(1, '\x02') + QByteArray(1, char(value.size())) + value;
    };
    const QByteArray r = integer(raw.left(32)), s = integer(raw.mid(32));
    if (r.isEmpty() || s.isEmpty()) return {};
    return QByteArray(1, '\x30') + QByteArray(1, char(r.size() + s.size())) + r + s;
}

// ---------------------------------------------------------------------------
// Keepalive scheduling: renew the granted lease before it lapses.
// ---------------------------------------------------------------------------

class KeepaliveSchedule
{
public:
    static constexpr qint64 IntervalMs = 30000;
    static constexpr qint64 RetryMs = 10000;
    static constexpr qint64 SafetyMarginMs = 5000;

    void start(qint64 grantedAtMs, int expiresIn) { m_Active = true; recordSuccess(grantedAtMs, expiresIn); }
    void stop() { m_Active = false; }
    bool active() const { return m_Active; }
    int failures() const { return m_Failures; }

    void recordSuccess(qint64 grantedAtMs, int expiresIn)
    {
        m_LastSuccessMs = grantedAtMs;
        m_LeaseWindowMs = qMax<qint64>(0, expiresIn) * 1000;
        m_Failures = 0;
    }
    void recordFailure(qint64 nowMs) { ++m_Failures; m_RetryAtMs = nowMs + RetryMs; }

    // Delay until the next keepalive, or -1 once the lease must be assumed
    // lost (no success within the lease window) or the schedule is stopped.
    qint64 nextDelayMs(qint64 nowMs) const
    {
        if (!m_Active) return -1;
        const qint64 margin = qMin(SafetyMarginMs, m_LeaseWindowMs / 6);
        const qint64 deadline = m_LastSuccessMs + m_LeaseWindowMs - margin;
        if (nowMs >= deadline) return -1;
        if (m_Failures == 0) {
            const qint64 interval = qMin(IntervalMs, m_LeaseWindowMs / 3);
            return qMax<qint64>(0, qMin(m_LastSuccessMs + interval, deadline) - nowMs);
        }
        return qMax<qint64>(0, qMin(m_RetryAtMs, deadline) - nowMs);
    }

private:
    qint64 m_LastSuccessMs = 0;
    qint64 m_LeaseWindowMs = 0;
    qint64 m_RetryAtMs = 0;
    int m_Failures = 0;
    bool m_Active = false;
};

// ---------------------------------------------------------------------------
// Lease bookmarks (the transient host entry for a leased endpoint)
// ---------------------------------------------------------------------------

// A lease bookmark's key in the host table. It is derived from the broker
// host id and the leased endpoint, never from the endpoint alone: a saved
// bookmark for the same address:port (for example the office LAN route of a
// "direct" lease) keeps its own entry and is never replaced, modified or
// connected through for the lease. The prefix can never be a saved
// bookmark's uuid ("plank-bookmark-...") or a host's uniqueid that the
// client accepts (hosts claiming one are rejected), and the value is never
// persisted.
inline QString leaseBookmarkUuidPrefix()
{
    return QStringLiteral("plank-broker-lease-");
}

inline bool isLeaseBookmarkUuid(const QString& uuid)
{
    return uuid.startsWith(leaseBookmarkUuidPrefix(), Qt::CaseInsensitive);
}

// endpoint is NvAddress::toString() of the leased address:port.
inline QString leaseBookmarkUuid(const QString& hostId, const QString& endpoint)
{
    const QByteArray key = hostId.toUtf8() + QByteArray(1, '\n') + endpoint.toLower().toUtf8();
    return leaseBookmarkUuidPrefix() +
            QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex().left(32));
}

// Whether a request to a lease bookmark may be sent at all: only while the
// bookmark is live and its broker-vouched certificate pin (lower-case hex
// SHA-256 of the host's TLS leaf) is well formed. Otherwise fail closed:
// never fall back to an unpinned request.
inline bool leasePinUsable(const QString& pin, bool retired)
{
    return !retired && isCanonicalSha256Hex(pin.trimmed().toLower());
}

} // namespace PlankBroker
