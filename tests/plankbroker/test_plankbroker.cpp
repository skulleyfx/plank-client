#include <QtTest>
#include <QBuffer>
#include <QColor>
#include <QImage>

#include "plankbroker.h"
#include "plankautopick.h"
#include "brokersessionstore.h"
#include "brokertpmkeyfile.h"
#include "brokermachineid_linux.h"
#include "brokerlayout.h"

using namespace PlankBroker;

namespace {
// Throwaway self-signed P-256 certificate (CN=broker.test), generated only
// for this test. Its SPKI SHA-256 was computed with openssl.
const char* const TestCertHex =
    "3082018330820129a003020102021443e3363d15c0e555515e6aae6c97690221015d4e300a06082a8648ce3d040302301631"
    "14301206035504030c0b62726f6b65722e746573743020170d3236313131373233303132305a180f32313236313032343233"
    "303132305a30163114301206035504030c0b62726f6b65722e746573743059301306072a8648ce3d020106082a8648ce3d03"
    "010703420004712b75e47433ef3568064c39b726b9c31c480b7700e7249fe9ffe598e78bb3e78d02978e6f07e8bf77d91ec5"
    "564c6abff807f8b24e29ec2ea3657141c7b3e478a3533051301d0603551d0e04160414c52e8db2b1f86e6b9688e5b36a57bb"
    "550a9b5467301f0603551d23041830168014c52e8db2b1f86e6b9688e5b36a57bb550a9b5467300f0603551d130101ff0405"
    "30030101ff300a06082a8648ce3d0403020348003045022100cffb67cd74b5f538c106bd701de72edc3bbffeac23759c2886"
    "0dd0a84fe1323302206a9095029349ddb4e5da590fb87e1db94ba0ad08e135654a4abe07058ca908c3";const char* const TestCertSpki = "e508200837af06a0157018a92f583a850e3a77249b8f9530972e169536f6c5bd";

QByteArray testCert()
{
    return QByteArray::fromHex(QByteArray(TestCertHex));
}

QByteArray pngBytes(int w, int h)
{
    QImage image(w, h, QImage::Format_ARGB32);
    image.fill(QColor(40, 90, 160));
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

QByteArray imageReply(const QByteArray& data, const QString& sha, const QString& type = QStringLiteral("image/png"))
{
    QJsonObject object;
    object.insert(QStringLiteral("type"), type);
    object.insert(QStringLiteral("sha256"), sha);
    object.insert(QStringLiteral("data"), QString::fromLatin1(data.toBase64()));
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QString shaOf(const QByteArray& data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString pin(char c)
{
    return QString(64, QLatin1Char(c));
}
}

namespace {
// Reversible stand-in for DPAPI: proves the entropy binds the sealed bytes.
class FakeProtector : public BrokerSessionStore::Protector
{
public:
    bool protect(const QByteArray& plain, const QByteArray& entropy, QByteArray& sealed) override
    {
        sealed = QByteArray("SEALED:") + QCryptographicHash::hash(entropy, QCryptographicHash::Sha256).toHex() +
                ':' + plain.toBase64();
        return true;
    }
    bool unprotect(const QByteArray& sealed, const QByteArray& entropy, QByteArray& plain) override
    {
        const QByteArray prefix = QByteArray("SEALED:") +
                QCryptographicHash::hash(entropy, QCryptographicHash::Sha256).toHex() + ':';
        if (!sealed.startsWith(prefix)) return false;
        plain = QByteArray::fromBase64(sealed.mid(prefix.size()));
        return true;
    }
};
}

class TestPlankBroker : public QObject
{
    Q_OBJECT

private slots:
    void autoPickPlatformBeforeServerInfoSettles();
    void autoPickServerCodecModes();
    void autoPickFallbackIsBounded();
    void deviceProofMessageIsCanonical();
    void deviceKeyAndSignatureEncodings();
    void tpmKeyFileFraming();
    void tpmEccParameterPadding();
    void machineIdTag();
    void authenticatedReplyDeviceBound();
    void sessionStoreRoundTrip();
    void sessionStoreRejectsOtherBrokerOrPins();
    void sessionStoreFileHoldsNoPlaintext();
    void sessionStoreClearOthers();
    void layoutMergeWithLiveHosts();
    void layoutFolderCreateAddRemoveDissolve();
    void layoutRemoveFolderAndRename();
    void layoutMoves();
    void layoutKeepsOfflineHostsOnEdit();
    void layoutJsonRoundTrip();
    void layoutCorruptJson();
    void hostImageSha();
    void hostImageVerification();
    void spkiHashMatchesOpenssl();
    void spkiPinMatchAndMismatch();
    void garbageCertificateNeverMatches();
    void pinNormalization();
    void pinListParsing();
    void brokerAddressParsing_data();
    void brokerAddressParsing();
    void usernameRules();
    void authDenied();
    void authRateLimited();
    void authChallengePasswordOnly();
    void authAuthenticated();
    void authMalformed();
    void passwordResponses();
    void extraPromptIsUnsupported();
    void hostsParsing();
    void hostsSpecs();
    void hostsRejectsBadEntry();
    void leaseAdmissionNone();
    void leaseWithTokenFlagged();
    void leaseHostLoginAccepted();
    void leaseHostLoginWithTokenRefused();
    void leaseOtherAdmissionFieldsRefused();
    void leaseDirectRoute();
    void leaseRejectsBadFields();
    void keepaliveParsing();
    void bearerStatus();
    void hostPath();
    void keepaliveSchedule();
};

void TestPlankBroker::spkiHashMatchesOpenssl()
{
    QCOMPARE(spkiSha256Hex(testCert()), QString::fromLatin1(TestCertSpki));
}

void TestPlankBroker::spkiPinMatchAndMismatch()
{
    QVERIFY(spkiPinMatches(testCert(), { QString::fromLatin1(TestCertSpki) }));
    // Spare pin second, upper case with colons.
    QVERIFY(spkiPinMatches(testCert(), { pin('a'),
        QString::fromLatin1(TestCertSpki).toUpper() }));
    QVERIFY(!spkiPinMatches(testCert(), { pin('a') }));
    QVERIFY(!spkiPinMatches(testCert(), {}));
    QVERIFY(!spkiPinMatches(testCert(), { QStringLiteral("not-a-pin") }));
}

void TestPlankBroker::garbageCertificateNeverMatches()
{
    QVERIFY(spkiSha256Hex(QByteArray()).isEmpty());
    QVERIFY(spkiSha256Hex(QByteArray("garbage")).isEmpty());
    QByteArray truncated = testCert();
    truncated.chop(5);
    QVERIFY(!spkiPinMatches(truncated, { QString::fromLatin1(TestCertSpki) }));
}

void TestPlankBroker::pinNormalization()
{
    QCOMPARE(normalizePin(pin('A')), pin('a'));
    QString colons;
    for (int i = 0; i < 32; ++i) colons += (i ? QStringLiteral(":ab") : QStringLiteral("AB"));
    QCOMPARE(normalizePin(colons), QStringLiteral("ab").repeated(32));
    QVERIFY(normalizePin(QStringLiteral("abc")).isEmpty());
    QVERIFY(normalizePin(pin('g')).isEmpty());
}

void TestPlankBroker::pinListParsing()
{
    QStringList rejected;
    const QStringList pins = parsePinList(pin('a') + QStringLiteral("\n") + pin('B') + QStringLiteral(", bogus;") +
                                          pin('a'), &rejected);
    QCOMPARE(pins, (QStringList { pin('a'), pin('b') }));
    QCOMPARE(rejected, QStringList { QStringLiteral("bogus") });
}

void TestPlankBroker::brokerAddressParsing_data()
{
    QTest::addColumn<QString>("text");
    QTest::addColumn<bool>("valid");
    QTest::addColumn<QString>("host");
    QTest::addColumn<int>("port");

    QTest::newRow("host only") << "broker.example.org" << true << "broker.example.org" << 29000;
    QTest::newRow("host port") << " broker.example.org:29443 " << true << "broker.example.org" << 29443;
    QTest::newRow("ipv4") << "203.0.113.7:29000" << true << "203.0.113.7" << 29000;
    QTest::newRow("empty") << "" << false << "" << 0;
    QTest::newRow("url") << "https://broker.example.org" << false << "" << 0;
    QTest::newRow("path") << "broker.example.org/x" << false << "" << 0;
    QTest::newRow("port zero") << "broker.example.org:0" << false << "" << 0;
    QTest::newRow("port big") << "broker.example.org:70000" << false << "" << 0;
    QTest::newRow("port text") << "broker.example.org:abc" << false << "" << 0;
    QTest::newRow("port signed") << "broker.example.org:+80" << false << "" << 0;
    QTest::newRow("ipv6") << "[::1]:29000" << false << "" << 0;
    QTest::newRow("two colons") << "a:1:2" << false << "" << 0;
}

void TestPlankBroker::brokerAddressParsing()
{
    QFETCH(QString, text);
    QFETCH(bool, valid);
    QFETCH(QString, host);
    QFETCH(int, port);
    QString parsedHost;
    quint16 parsedPort = 0;
    QCOMPARE(parseBrokerAddress(text, parsedHost, parsedPort), valid);
    if (valid) {
        QCOMPARE(parsedHost, host);
        QCOMPARE(int(parsedPort), port);
        QCOMPARE(formatBrokerAddress(parsedHost, parsedPort),
                 host + QLatin1Char(':') + QString::number(port));
    }
    else {
        QVERIFY(parsedHost.isEmpty());
    }
}

void TestPlankBroker::usernameRules()
{
    QCOMPARE(normalizeUsername(QStringLiteral("  Alice.Smith ")), QStringLiteral("alice.smith"));
    QVERIFY(isValidUsername(QStringLiteral("alice.smith")));
    QVERIFY(isValidUsername(QStringLiteral("_svc-1")));
    QVERIFY(!isValidUsername(QString()));
    QVERIFY(!isValidUsername(QStringLiteral("Alice")));
    QVERIFY(!isValidUsername(QStringLiteral("1abc")));
    QVERIFY(!isValidUsername(QStringLiteral("a b")));
    QVERIFY(!isValidUsername(QStringLiteral("DOM\\user")));
    QVERIFY(!isValidUsername(QString(33, QLatin1Char('a'))));
}

void TestPlankBroker::authDenied()
{
    QCOMPARE(parseAuthReply(200, "{\"state\":\"denied\"}").kind, ReplyKind::Denied);
}

void TestPlankBroker::authRateLimited()
{
    const AuthReply reply = parseAuthReply(429, "{\"state\":\"denied\",\"retry_after\":17}");
    QCOMPARE(reply.kind, ReplyKind::RateLimited);
    QCOMPARE(reply.retryAfter, 17);
    QCOMPARE(parseAuthReply(429, "oops").retryAfter, DefaultRetryAfterSeconds);
    QCOMPARE(parseAuthReply(429, "{\"retry_after\":999999}").retryAfter, MaximumRetryAfterSeconds);
}

void TestPlankBroker::authChallengePasswordOnly()
{
    const AuthReply reply = parseAuthReply(200,
        "{\"state\":\"challenge\",\"conversation_id\":\"abc123\",\"prompts\":[{\"id\":\"password\",\"style\":\"secret\",\"text\":\"Password\"}]}");
    QCOMPARE(reply.kind, ReplyKind::Challenge);
    QCOMPARE(reply.conversationId, QStringLiteral("abc123"));
    QCOMPARE(reply.prompts.size(), 1);
    QCOMPARE(reply.prompts.at(0).style, QStringLiteral("secret"));
}

void TestPlankBroker::authAuthenticated()
{
    const AuthReply reply = parseAuthReply(200,
        "{\"state\":\"authenticated\",\"session_token\":\"tok123\",\"expires_in\":900,\"username\":\"alice\",\"device_bound\":true}");
    QCOMPARE(reply.kind, ReplyKind::Authenticated);
    QCOMPARE(reply.sessionToken, QStringLiteral("tok123"));
    QCOMPARE(reply.expiresIn, 900);
    QCOMPARE(reply.username, QStringLiteral("alice"));
}

void TestPlankBroker::authMalformed()
{
    QCOMPARE(parseAuthReply(500, "{}").kind, ReplyKind::Malformed);
    QCOMPARE(parseAuthReply(200, "not json").kind, ReplyKind::Malformed);
    QCOMPARE(parseAuthReply(200, "{\"state\":\"weird\"}").kind, ReplyKind::Malformed);
    QCOMPARE(parseAuthReply(200, "{\"state\":\"authenticated\",\"session_token\":\"has space\",\"username\":\"a\"}").kind,
             ReplyKind::Malformed);
    QCOMPARE(parseAuthReply(200, "{\"state\":\"challenge\",\"conversation_id\":\"x\",\"prompts\":[]}").kind,
             ReplyKind::Malformed);
}

void TestPlankBroker::passwordResponses()
{
    QVector<Prompt> prompts { { QStringLiteral("password"), QStringLiteral("secret"), QStringLiteral("Password") } };
    QJsonArray responses;
    QCOMPARE(buildPasswordResponses(prompts, QStringLiteral("hunter2"), responses), BuildResult::Ok);
    QCOMPARE(responses.size(), 1);
    QCOMPARE(responses.at(0).toString(), QStringLiteral("hunter2"));
    QCOMPARE(buildPasswordResponses(prompts, QString(), responses), BuildResult::MissingPassword);
    QVERIFY(responses.isEmpty());

    prompts.append({ QStringLiteral("note"), QStringLiteral("info"), QStringLiteral("hello") });
    QCOMPARE(buildPasswordResponses(prompts, QStringLiteral("pw"), responses), BuildResult::Ok);
    QCOMPARE(responses.size(), 2);
    QCOMPARE(responses.at(1).toString(), QString());
}

void TestPlankBroker::extraPromptIsUnsupported()
{
    QJsonArray responses;
    QVector<Prompt> withOtp {
        { QStringLiteral("password"), QStringLiteral("secret"), QStringLiteral("Password") },
        { QStringLiteral("otp"), QStringLiteral("otp"), QStringLiteral("Authenticator code") } };
    QCOMPARE(buildPasswordResponses(withOtp, QStringLiteral("pw"), responses), BuildResult::UnsupportedPrompt);
    QVERIFY(responses.isEmpty());

    QVector<Prompt> passkey { { QStringLiteral("passkey"), QStringLiteral("passkey"), QStringLiteral("Passkey") } };
    QCOMPARE(buildPasswordResponses(passkey, QStringLiteral("pw"), responses), BuildResult::UnsupportedPrompt);

    // A challenge with an unknown style still parses (so it can be reported clearly).
    const AuthReply reply = parseAuthReply(200,
        "{\"state\":\"challenge\",\"conversation_id\":\"c\",\"prompts\":[{\"id\":\"x\",\"style\":\"hardware_key\",\"text\":\"Touch\"}]}");
    QCOMPARE(reply.kind, ReplyKind::Challenge);
    QCOMPARE(buildPasswordResponses(reply.prompts, QStringLiteral("pw"), responses), BuildResult::UnsupportedPrompt);
}

void TestPlankBroker::hostsParsing()
{
    QVector<Host> hosts;
    const QByteArray body = "{\"hosts\":["
        "{\"id\":\"ws1.example.org\",\"name\":\"Flame 1\",\"online\":true,\"busy\":false,\"in_use_by\":null,"
         "\"connected_users\":[],\"connectable\":true,\"reason\":null},"
        "{\"id\":\"ws2.example.org\",\"name\":null,\"online\":false,\"busy\":null,\"in_use_by\":\"bob\","
         "\"connected_users\":[\"bob\"],\"connectable\":false,\"reason\":\"offline\"}]}";
    QVERIFY(parseHosts(body, hosts));
    QCOMPARE(hosts.size(), 2);
    QCOMPARE(hosts.at(0).name, QStringLiteral("Flame 1"));
    QVERIFY(hosts.at(0).online);
    QVERIFY(hosts.at(0).connectable);
    QCOMPARE(hosts.at(1).name, QStringLiteral("ws2.example.org"));
    QVERIFY(!hosts.at(1).online);
    QCOMPARE(hosts.at(1).inUseBy, QStringLiteral("bob"));
    QCOMPARE(hosts.at(1).reason, QStringLiteral("offline"));
    QVERIFY(parseHosts("{\"hosts\":[]}", hosts));
    QVERIFY(hosts.isEmpty());
}

void TestPlankBroker::hostsSpecs()
{
    QVector<Host> hosts;
    const QByteArray body = "{\"hosts\":["
        "{\"id\":\"ws1.example.org\",\"online\":true,\"connectable\":true,\"specs\":\"  Ryzen 9 7950X | 128 GB  \"},"
        "{\"id\":\"ws2.example.org\",\"online\":true,\"connectable\":true,\"specs\":null},"
        "{\"id\":\"ws3.example.org\",\"online\":true,\"connectable\":true}]}";
    QVERIFY(parseHosts(body, hosts));
    QCOMPARE(hosts.size(), 3);
    QCOMPARE(hosts.at(0).specs, QStringLiteral("Ryzen 9 7950X | 128 GB"));
    QVERIFY(hosts.at(1).specs.isEmpty());
    QVERIFY(hosts.at(2).specs.isEmpty());
    // Wrong types, control characters and over-long labels are ignored: the
    // list is still accepted, with empty specs.
    QVERIFY(parseHosts("{\"hosts\":[{\"id\":\"ws1\",\"online\":true,\"connectable\":true,\"specs\":5}]}", hosts));
    QCOMPARE(hosts.size(), 1);
    QVERIFY(hosts.at(0).specs.isEmpty());
    QVERIFY(parseHosts("{\"hosts\":[{\"id\":\"ws1\",\"online\":true,\"connectable\":true,\"specs\":[\"x\"]}]}", hosts));
    QVERIFY(hosts.at(0).specs.isEmpty());
    QVERIFY(parseHosts("{\"hosts\":[{\"id\":\"ws1\",\"online\":true,\"connectable\":true,\"specs\":\"a\\u0007b\"}]}", hosts));
    QVERIFY(hosts.at(0).specs.isEmpty());
    const QByteArray longBody = QByteArray("{\"hosts\":[{\"id\":\"ws1\",\"online\":true,\"connectable\":true,\"specs\":\"") +
                                QByteArray(201, 'x') + "\"}]}";
    QVERIFY(parseHosts(longBody, hosts));
    QCOMPARE(hosts.size(), 1);
    QVERIFY(hosts.at(0).specs.isEmpty());
}

void TestPlankBroker::hostsRejectsBadEntry()
{
    QVector<Host> hosts;
    QVERIFY(!parseHosts("{\"hosts\":[{\"id\":\"../x\",\"online\":true,\"connectable\":true}]}", hosts));
    QVERIFY(!parseHosts("{\"hosts\":[{\"id\":\"ws1\",\"online\":\"yes\",\"connectable\":true}]}", hosts));
    QVERIFY(!parseHosts("{\"hosts\":\"nope\"}", hosts));
    QVERIFY(!parseHosts("[]", hosts));
    QVERIFY(hosts.isEmpty());
}

void TestPlankBroker::leaseAdmissionNone()
{
    Lease lease;
    const QByteArray body = QByteArray("{\"route\":\"relay\",\"endpoint\":\"relay.example.org\",\"port\":29017,"
        "\"host_cert_sha256\":\"") + QByteArray(64, 'a') + "\",\"username\":\"alice\",\"gssapi_token\":\"\",\"expires_in\":30}";
    QVERIFY(parseLease(body, lease));
    QCOMPARE(lease.route, Route::Relay);
    QCOMPARE(lease.endpoint, QStringLiteral("relay.example.org"));
    QCOMPARE(int(lease.port), 29017);
    QCOMPARE(lease.expiresIn, 30);
    QVERIFY(!lease.admissionRequired);
}

void TestPlankBroker::leaseWithTokenFlagged()
{
    Lease lease;
    const QByteArray cert(64, 'b');
    QVERIFY(parseLease(QByteArray("{\"endpoint\":\"203.0.113.9\",\"port\":29001,\"host_cert_sha256\":\"") + cert +
                       "\",\"username\":\"alice\",\"gssapi_token\":\"YWJj\",\"expires_in\":30}", lease));
    QVERIFY(lease.admissionRequired);
    QVERIFY(parseLease(QByteArray("{\"endpoint\":\"203.0.113.9\",\"port\":29001,\"host_cert_sha256\":\"") + cert +
                       "\",\"username\":\"alice\",\"gssapi_token\":\"\",\"auth_method\":\"broker_capability\","
                          "\"broker_token\":\"v1.a.b\",\"local_username\":\"x\",\"expires_in\":30}", lease));
    QVERIFY(lease.admissionRequired);
}

void TestPlankBroker::leaseHostLoginAccepted()
{
    // What the broker sends for admission none.
    Lease lease;
    QVERIFY(parseLease(QByteArray("{\"route\":\"relay\",\"endpoint\":\"relay.example.org\",\"port\":29017,\"host_cert_sha256\":\"") +
                       QByteArray(64, 'a') +
                       "\",\"username\":\"alice\",\"gssapi_token\":\"\",\"auth_method\":\"host_login\",\"expires_in\":30}", lease));
    QVERIFY(!lease.admissionRequired);
    QCOMPARE(int(lease.port), 29017);
    QCOMPARE(lease.hostCertSha256, QString(64, QLatin1Char('a')));
}

void TestPlankBroker::leaseHostLoginWithTokenRefused()
{
    Lease lease;
    QVERIFY(parseLease(QByteArray("{\"endpoint\":\"relay.example.org\",\"port\":29017,\"host_cert_sha256\":\"") +
                       QByteArray(64, 'a') +
                       "\",\"username\":\"alice\",\"gssapi_token\":\"YWJj\",\"auth_method\":\"host_login\",\"expires_in\":30}", lease));
    QVERIFY(lease.admissionRequired);
}

void TestPlankBroker::leaseOtherAdmissionFieldsRefused()
{
    Lease lease;
    const QByteArray head = QByteArray("{\"endpoint\":\"relay.example.org\",\"port\":29017,\"host_cert_sha256\":\"") +
            QByteArray(64, 'a') + "\",\"username\":\"alice\",\"gssapi_token\":\"\"";
    QVERIFY(parseLease(head + ",\"auth_method\":\"gssapi\"}", lease));
    QVERIFY(lease.admissionRequired);
    QVERIFY(parseLease(head + ",\"auth_method\":\"broker_capability\"}", lease));
    QVERIFY(lease.admissionRequired);
    QVERIFY(parseLease(head + ",\"auth_method\":\"something_new\"}", lease));
    QVERIFY(lease.admissionRequired);
    QVERIFY(parseLease(head + ",\"auth_method\":\"host_login\",\"local_username\":\"x\"}", lease));
    QVERIFY(lease.admissionRequired);
    QVERIFY(parseLease(head + ",\"auth_method\":\"host_login\",\"broker_token\":\"v1.a.b\"}", lease));
    QVERIFY(lease.admissionRequired);
    // Null members count as absent.
    QVERIFY(parseLease(head + ",\"auth_method\":null,\"broker_token\":null,\"local_username\":null}", lease));
    QVERIFY(!lease.admissionRequired);
    // Wrong types are malformed.
    QVERIFY(!parseLease(head + ",\"auth_method\":5}", lease));
}

void TestPlankBroker::leaseDirectRoute()
{
    Lease lease;
    QVERIFY(parseLease(QByteArray("{\"route\":\"direct\",\"endpoint\":\"10.0.0.5\",\"port\":28989,\"host_cert_sha256\":\"") +
                       QByteArray(64, 'c') + "\",\"username\":\"alice\",\"gssapi_token\":\"\"}", lease));
    QCOMPARE(lease.route, Route::Direct);
    QCOMPARE(lease.expiresIn, DefaultLeaseSeconds);
}

void TestPlankBroker::leaseRejectsBadFields()
{
    Lease lease;
    const QByteArray cert(64, 'a');
    const QByteArray tail = ",\"username\":\"alice\",\"gssapi_token\":\"\"}";
    QVERIFY(!parseLease(QByteArray("{\"endpoint\":\"bad host\",\"port\":1,\"host_cert_sha256\":\"") + cert + "\"" + tail, lease));
    QVERIFY(!parseLease(QByteArray("{\"endpoint\":\"a.b\",\"port\":0,\"host_cert_sha256\":\"") + cert + "\"" + tail, lease));
    QVERIFY(!parseLease(QByteArray("{\"endpoint\":\"a.b\",\"port\":70000,\"host_cert_sha256\":\"") + cert + "\"" + tail, lease));
    QVERIFY(!parseLease(QByteArray("{\"endpoint\":\"a.b\",\"port\":1.5,\"host_cert_sha256\":\"") + cert + "\"" + tail, lease));
    QVERIFY(!parseLease(QByteArray("{\"endpoint\":\"a.b\",\"port\":1,\"host_cert_sha256\":\"short\"") + tail, lease));
    QVERIFY(!parseLease(QByteArray("{\"route\":\"teleport\",\"endpoint\":\"a.b\",\"port\":1,\"host_cert_sha256\":\"") + cert + "\"" + tail, lease));
    QVERIFY(!parseLease("[]", lease));
    QCOMPARE(int(lease.port), 0);
}

void TestPlankBroker::keepaliveParsing()
{
    int expires = -1;
    QVERIFY(parseKeepalive("{\"state\":\"ok\",\"expires_in\":45}", expires));
    QCOMPARE(expires, 45);
    QVERIFY(!parseKeepalive("{\"state\":\"no_lease\"}", expires));
    QVERIFY(!parseKeepalive("{\"state\":\"ok\",\"expires_in\":0}", expires));
    QCOMPARE(expires, 0);
}

void TestPlankBroker::bearerStatus()
{
    QCOMPARE(classifyBearerStatus(200), BearerStatus::Ok);
    QCOMPARE(classifyBearerStatus(401), BearerStatus::SessionExpired);
    QCOMPARE(classifyBearerStatus(429), BearerStatus::RateLimited);
    QCOMPARE(classifyBearerStatus(409), BearerStatus::Unavailable);
    QCOMPARE(classifyBearerStatus(403), BearerStatus::Denied);
    QCOMPARE(classifyBearerStatus(404), BearerStatus::Denied);
    QCOMPARE(classifyBearerStatus(503), BearerStatus::Malformed);
    QVERIFY(isTransientOfflineResponse(409, "{\"state\":\"unavailable\",\"reason\":\"offline\"}"));
    QVERIFY(!isTransientOfflineResponse(409, "{\"state\":\"unavailable\",\"reason\":\"certificate changed\"}"));
    QVERIFY(!isTransientOfflineResponse(403, "{\"state\":\"unavailable\",\"reason\":\"offline\"}"));
}

void TestPlankBroker::hostPath()
{
    QCOMPARE(hostActionPath(QStringLiteral("ws1.example.org"), QStringLiteral("connect")),
             QStringLiteral("/v1/hosts/ws1.example.org/connect"));
    QVERIFY(!hostActionPath(QStringLiteral("a/b"), QStringLiteral("connect")).contains(QStringLiteral("a/b")));
}

void TestPlankBroker::keepaliveSchedule()
{
    KeepaliveSchedule schedule;
    QCOMPARE(schedule.nextDelayMs(0), qint64(-1)); // inactive
    schedule.start(0, 30);
    // interval = min(30 s, window / 3) = 10 s
    QCOMPARE(schedule.nextDelayMs(0), qint64(10000));
    QCOMPARE(schedule.nextDelayMs(10000), qint64(0));
    // deadline = 30 s - min(5 s, 5 s) = 25 s
    schedule.recordFailure(10000);
    QCOMPARE(schedule.failures(), 1);
    QCOMPARE(schedule.nextDelayMs(10000), qint64(10000)); // retry in 10 s
    QCOMPARE(schedule.nextDelayMs(25000), qint64(-1));    // lease assumed lost
    schedule.recordSuccess(12000, 30);
    QCOMPARE(schedule.failures(), 0);
    QCOMPARE(schedule.nextDelayMs(12000), qint64(10000));
    schedule.stop();
    QVERIFY(!schedule.active());
    QCOMPARE(schedule.nextDelayMs(0), qint64(-1));
}

void TestPlankBroker::hostImageSha()
{
    const QByteArray head = "{\"hosts\":[{\"id\":\"ws1\",\"online\":true,\"connectable\":true,\"image_sha256\":\"";
    QVector<Host> hosts;
    QVERIFY(parseHosts(head + QByteArray(64, 'a') + "\"}]}", hosts));
    QCOMPARE(hosts.first().imageSha256, QString(64, QLatin1Char('a')));
    // Invalid values are ignored, not fatal.
    QVERIFY(parseHosts(head + QByteArray(63, 'a') + "\"}]}", hosts));
    QVERIFY(hosts.first().imageSha256.isEmpty());
    QVERIFY(parseHosts(head + QByteArray(64, 'A') + "\"}]}", hosts));
    QVERIFY(hosts.first().imageSha256.isEmpty());
    QVERIFY(parseHosts("{\"hosts\":[{\"id\":\"ws1\",\"online\":true,\"connectable\":true,\"image_sha256\":5}]}", hosts));
    QVERIFY(hosts.first().imageSha256.isEmpty());
    // Older brokers: no field.
    QVERIFY(parseHosts("{\"hosts\":[{\"id\":\"ws1\",\"online\":true,\"connectable\":true}]}", hosts));
    QVERIFY(hosts.first().imageSha256.isEmpty());
}

void TestPlankBroker::hostImageVerification()
{
    QByteArray out;
    const QByteArray png = pngBytes(64, 64);
    const QString sha = shaOf(png);
    QVERIFY(parseHostImage(imageReply(png, sha), sha, out));
    QCOMPARE(out, png);

    // Hash in the reply or in the list does not match the bytes.
    QVERIFY(!parseHostImage(imageReply(png, QString(64, QLatin1Char('0'))), QString(64, QLatin1Char('0')), out));
    QVERIFY(out.isEmpty());
    QVERIFY(!parseHostImage(imageReply(png, sha), QString(64, QLatin1Char('1')), out));
    QVERIFY(!parseHostImage(imageReply(png, QString(64, QLatin1Char('1'))), sha, out));

    // Not a PNG type, or not PNG data.
    QVERIFY(!parseHostImage(imageReply(png, sha, QStringLiteral("image/jpeg")), sha, out));
    const QByteArray text("not an image");
    QVERIFY(!parseHostImage(imageReply(text, shaOf(text)), shaOf(text), out));

    // Dimensions out of range.
    const QByteArray big = pngBytes(300, 300);
    QVERIFY(!parseHostImage(imageReply(big, shaOf(big)), shaOf(big), out));
    const QByteArray tiny = pngBytes(8, 8);
    QVERIFY(!parseHostImage(imageReply(tiny, shaOf(tiny)), shaOf(tiny), out));
    const QByteArray edge = pngBytes(256, 16);
    QVERIFY(parseHostImage(imageReply(edge, shaOf(edge)), shaOf(edge), out));

    // Too many bytes (decoded size above 128 KiB).
    QByteArray huge = png;
    huge.append(QByteArray(MaximumHostImageBytes, '\0'));
    QVERIFY(!parseHostImage(imageReply(huge, shaOf(huge)), shaOf(huge), out));

    // Malformed base64 / missing members.
    QVERIFY(!parseHostImage(QByteArray("{\"type\":\"image/png\",\"sha256\":\"") + sha.toLatin1() +
                            "\",\"data\":\"***\"}", sha, out));
    QVERIFY(!parseHostImage("{\"type\":\"image/png\"}", sha, out));
    QVERIFY(!parseHostImage("[]", sha, out));
}

// Same vector as apps/broker/src/device.rs proof_message_is_canonical.
void TestPlankBroker::deviceProofMessageIsCanonical()
{
    const QByteArray message = deviceProofMessage("post", "/v1/hosts/ws1.example.org/connect", 1800000000,
                                                  QStringLiteral("tok"), "{}");
    const QByteArray expected = QByteArray("plank-device-proof-v1\nPOST\n/v1/hosts/ws1.example.org/connect\n1800000000\n") +
            QCryptographicHash::hash("tok", QCryptographicHash::Sha256).toHex() + '\n' +
            QCryptographicHash::hash("{}", QCryptographicHash::Sha256).toHex();
    QCOMPARE(message, expected);
    // The query is not part of the signed path; GET signs the empty body.
    QCOMPARE(deviceProofMessage("GET", "/v1/hosts?x=1", 1, QStringLiteral("t"), QByteArray()),
             deviceProofMessage("get", "/v1/hosts", 1, QStringLiteral("t"), QByteArray()));
    QVERIFY(deviceProofMessage("GET", "/v1/hosts", 1, QStringLiteral("t"), QByteArray()) !=
            deviceProofMessage("GET", "/v1/hosts", 2, QStringLiteral("t"), QByteArray()));
}

void TestPlankBroker::deviceKeyAndSignatureEncodings()
{
    // SPKI wrapper for an uncompressed P-256 point is 91 bytes and starts with 0x30.
    QByteArray point(1, '\x04');
    point += QByteArray(64, '\x11');
    const QByteArray spki = p256Spki(point);
    QCOMPARE(spki.size(), 91);
    QVERIFY(isDevicePublicKey(QString::fromLatin1(spki.toBase64())));
    QVERIFY(p256Spki(QByteArray(65, '\0')).isEmpty());
    QVERIFY(p256Spki(point.left(64)).isEmpty());
    QVERIFY(!isDevicePublicKey(QStringLiteral("not base64!")));
    QVERIFY(!isDevicePublicKey(QString()));

    // r || s to DER: strips leading zeros, adds one when the high bit is set.
    QByteArray raw(64, '\x01');
    raw[0] = '\x80';
    raw[32] = '\0';
    raw[33] = '\x7f';
    const QByteArray der = ecdsaDer(raw);
    QCOMPARE(der.at(0), '\x30');
    QCOMPARE(int(der.at(1)), der.size() - 2);
    QCOMPARE(der.at(2), '\x02');
    QCOMPARE(int(der.at(3)), 33);   // 0x00 + 32 bytes
    QCOMPARE(der.at(4), '\0');
    QCOMPARE(der.at(5), '\x80');
    QCOMPARE(der.at(2 + 2 + 33), '\x02');
    QCOMPARE(int(der.at(2 + 2 + 33 + 1)), 31); // s lost its leading zero
    QVERIFY(isDeviceSignature(QString::fromLatin1(der.toBase64())));
    QVERIFY(ecdsaDer(QByteArray(64, '\0')).isEmpty());
    QVERIFY(ecdsaDer(QByteArray(63, '\x01')).isEmpty());
    QVERIFY(!isDeviceSignature(QString::fromLatin1(QByteArray(4, '\x30').toBase64())));
}

void TestPlankBroker::tpmKeyFileFraming()
{
    const QByteArray pub("public-area"), priv("wrapped-private");
    const QByteArray file = BrokerTpmKeyFile::pack(pub, priv);
    QVERIFY(file.startsWith("PLANKTPM\x01"));
    QByteArray outPub, outPriv;
    QVERIFY(BrokerTpmKeyFile::unpack(file, outPub, outPriv));
    QCOMPARE(outPub, pub);
    QCOMPARE(outPriv, priv);

    // Empty or oversized parts are never packed.
    QVERIFY(BrokerTpmKeyFile::pack(QByteArray(), priv).isEmpty());
    QVERIFY(BrokerTpmKeyFile::pack(pub, QByteArray(BrokerTpmKeyFile::MaxPartSize + 1, 'x')).isEmpty());

    // Wrong magic or version, truncation, trailing bytes and bad lengths fail.
    QByteArray bad = file;
    bad[0] = 'X';
    QVERIFY(!BrokerTpmKeyFile::unpack(bad, outPub, outPriv));
    QVERIFY(outPub.isEmpty() && outPriv.isEmpty());
    bad = file;
    bad[8] = '\x02';
    QVERIFY(!BrokerTpmKeyFile::unpack(bad, outPub, outPriv));
    QVERIFY(!BrokerTpmKeyFile::unpack(file.left(file.size() - 1), outPub, outPriv));
    QVERIFY(!BrokerTpmKeyFile::unpack(file + 'x', outPub, outPriv));
    bad = file;
    bad[9] = '\x7f';
    QVERIFY(!BrokerTpmKeyFile::unpack(bad, outPub, outPriv));
    QVERIFY(!BrokerTpmKeyFile::unpack(QByteArray(), outPub, outPriv));
    QVERIFY(!BrokerTpmKeyFile::unpack(QByteArray(BrokerTpmKeyFile::MaxFileSize + 1, 'P'), outPub, outPriv));
}

void TestPlankBroker::tpmEccParameterPadding()
{
    // TPM ECC parameters may drop leading zeros; they are padded back to 32.
    QCOMPARE(BrokerTpmKeyFile::fixed32(QByteArray(31, '\x11')), QByteArray(1, '\0') + QByteArray(31, '\x11'));
    QCOMPARE(BrokerTpmKeyFile::fixed32(QByteArray(1, '\0') + QByteArray(32, '\x22')), QByteArray(32, '\x22'));
    QVERIFY(BrokerTpmKeyFile::fixed32(QByteArray(33, '\x22')).isEmpty());
    QVERIFY(BrokerTpmKeyFile::fixed32(QByteArray()).isEmpty());

    const QByteArray spki = BrokerTpmKeyFile::spkiFromPoint(QByteArray(31, '\x11'), QByteArray(32, '\x22'));
    QCOMPARE(spki.size(), 91);
    QCOMPARE(spki, p256Spki(QByteArray(1, '\x04') + QByteArray(1, '\0') + QByteArray(31, '\x11') + QByteArray(32, '\x22')));
    QVERIFY(isDevicePublicKey(QString::fromLatin1(spki.toBase64())));
    QVERIFY(BrokerTpmKeyFile::spkiFromPoint(QByteArray(), QByteArray(32, '\x22')).isEmpty());

    const QByteArray der = BrokerTpmKeyFile::derFromRs(QByteArray(30, '\x01'), QByteArray(32, '\x7f'));
    QCOMPARE(der, ecdsaDer(QByteArray(2, '\0') + QByteArray(30, '\x01') + QByteArray(32, '\x7f')));
    QVERIFY(isDeviceSignature(QString::fromLatin1(der.toBase64())));
    QVERIFY(BrokerTpmKeyFile::derFromRs(QByteArray(33, '\x01'), QByteArray(32, '\x01')).isEmpty());
}

void TestPlankBroker::machineIdTag()
{
    const QByteArray id("0123456789abcdef0123456789ABCDEF\n");
    const QString tag = BrokerMachineId::tagFor(id);
    QCOMPARE(tag.size(), 16);
    QVERIFY(!tag.contains(QStringLiteral("0123456789")));    // a hash, not the id
    QCOMPARE(BrokerMachineId::tagFor(id.trimmed().toLower()), tag); // case and whitespace do not matter
    QVERIFY(BrokerMachineId::tagFor("0123456789abcdef0123456789abcdee") != tag);
    QVERIFY(BrokerMachineId::tagFor(QByteArray()).isEmpty());
    QVERIFY(BrokerMachineId::tagFor(QByteArray(32, '0')).isEmpty());
    QVERIFY(BrokerMachineId::tagFor("0123456789abcdef0123456789abcdeg").isEmpty());
    QVERIFY(BrokerMachineId::tagFor("0123456789abcdef").isEmpty());
}

void TestPlankBroker::authenticatedReplyDeviceBound()
{
    const AuthReply bound = parseAuthReply(200,
        "{\"state\":\"authenticated\",\"session_token\":\"abc\",\"expires_in\":432000,\"username\":\"artist1\",\"device_bound\":true}");
    QCOMPARE(bound.kind, ReplyKind::Authenticated);
    QVERIFY(bound.deviceBound);
    const AuthReply unbound = parseAuthReply(200,
        "{\"state\":\"authenticated\",\"session_token\":\"abc\",\"expires_in\":3600,\"username\":\"artist1\"}");
    QCOMPARE(unbound.kind, ReplyKind::Authenticated);
    QVERIFY(!unbound.deviceBound);
}

void TestPlankBroker::sessionStoreRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    FakeProtector protector;
    const QStringList pins {QString(64, QLatin1Char('a')), QString(64, QLatin1Char('b'))};
    BrokerSessionStore::Saved saved;
    saved.username = QStringLiteral("artist1");
    saved.token = QStringLiteral("tok_ABC-123");
    saved.deviceBound = true;
    QVERIFY(BrokerSessionStore::saveTo(dir.path(), protector, QStringLiteral("Broker.Test:29000"), pins, saved));

    // Pin order and address case do not matter.
    BrokerSessionStore::Saved loaded;
    const QStringList reordered {pins.at(1), pins.at(0)};
    QVERIFY(BrokerSessionStore::loadFrom(dir.path(), protector, QStringLiteral("broker.test:29000"), reordered, loaded));
    QCOMPARE(loaded.username, saved.username);
    QCOMPARE(loaded.token, saved.token);
    QVERIFY(loaded.deviceBound);

    BrokerSessionStore::clearIn(dir.path(), QStringLiteral("broker.test:29000"));
    QVERIFY(!BrokerSessionStore::loadFrom(dir.path(), protector, QStringLiteral("broker.test:29000"), pins, loaded));
    QVERIFY(loaded.token.isEmpty());

    // Garbage and over-long tokens never decode.
    BrokerSessionStore::Saved bad;
    bad.username = QStringLiteral("u");
    bad.token = QString(600, QLatin1Char('x'));
    bad.deviceBound = true;
    QVERIFY(!BrokerSessionStore::decode(BrokerSessionStore::encode(QStringLiteral("b:1"), QStringLiteral("p"), bad),
                                        QStringLiteral("b:1"), QStringLiteral("p"), loaded));
    QVERIFY(!BrokerSessionStore::decode("{not json", QStringLiteral("b:1"), QStringLiteral("p"), loaded));
}

void TestPlankBroker::sessionStoreRejectsOtherBrokerOrPins()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    FakeProtector protector;
    const QStringList pins {QString(64, QLatin1Char('a'))};
    BrokerSessionStore::Saved saved;
    saved.username = QStringLiteral("artist1");
    saved.token = QStringLiteral("tok");
    saved.deviceBound = true;
    BrokerSessionStore::Saved loaded;

    // Changed pin: the record is refused and deleted.
    QVERIFY(BrokerSessionStore::saveTo(dir.path(), protector, QStringLiteral("b.test:29000"), pins, saved));
    QVERIFY(!BrokerSessionStore::loadFrom(dir.path(), protector, QStringLiteral("b.test:29000"),
                                          {QString(64, QLatin1Char('c'))}, loaded));
    QVERIFY(!QFileInfo::exists(BrokerSessionStore::pathFor(dir.path(), QStringLiteral("b.test:29000"))));

    // Another broker has its own file, never this one's token.
    QVERIFY(BrokerSessionStore::saveTo(dir.path(), protector, QStringLiteral("b.test:29000"), pins, saved));
    QVERIFY(!BrokerSessionStore::loadFrom(dir.path(), protector, QStringLiteral("other.test:29000"), pins, loaded));
    QVERIFY(BrokerSessionStore::loadFrom(dir.path(), protector, QStringLiteral("b.test:29000"), pins, loaded));

    // A file copied under another broker's name does not unseal (entropy).
    QVERIFY(QFile::copy(BrokerSessionStore::pathFor(dir.path(), QStringLiteral("b.test:29000")),
                        BrokerSessionStore::pathFor(dir.path(), QStringLiteral("x.test:29000"))));
    QVERIFY(!BrokerSessionStore::loadFrom(dir.path(), protector, QStringLiteral("x.test:29000"), pins, loaded));
}

void TestPlankBroker::sessionStoreFileHoldsNoPlaintext()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // A protector that refuses leaves nothing behind.
    class Refuse : public BrokerSessionStore::Protector {
    public:
        bool protect(const QByteArray&, const QByteArray&, QByteArray&) override { return false; }
        bool unprotect(const QByteArray&, const QByteArray&, QByteArray&) override { return false; }
    } refuse;
    BrokerSessionStore::Saved saved;
    saved.username = QStringLiteral("artist1");
    saved.token = QStringLiteral("secrettoken");
    saved.deviceBound = true;
    QVERIFY(!BrokerSessionStore::saveTo(dir.path(), refuse, QStringLiteral("b.test:29000"),
                                        {QString(64, QLatin1Char('a'))}, saved));
    QVERIFY(!QFileInfo::exists(BrokerSessionStore::pathFor(dir.path(), QStringLiteral("b.test:29000"))));
    QVERIFY(QDir(dir.path()).entryList(QDir::Files).isEmpty());
}

void TestPlankBroker::sessionStoreClearOthers()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    FakeProtector protector;
    const QStringList pins {QString(64, QLatin1Char('a'))};
    BrokerSessionStore::Saved saved;
    saved.username = QStringLiteral("artist1");
    saved.token = QStringLiteral("tok");
    saved.deviceBound = true;
    QVERIFY(BrokerSessionStore::saveTo(dir.path(), protector, QStringLiteral("a.test:29000"), pins, saved));
    QVERIFY(BrokerSessionStore::saveTo(dir.path(), protector, QStringLiteral("b.test:29000"), pins, saved));
    BrokerSessionStore::clearOthersIn(dir.path(), QStringLiteral("a.test:29000"));
    QVERIFY(QFileInfo::exists(BrokerSessionStore::pathFor(dir.path(), QStringLiteral("a.test:29000"))));
    QVERIFY(!QFileInfo::exists(BrokerSessionStore::pathFor(dir.path(), QStringLiteral("b.test:29000"))));
    BrokerSessionStore::clearOthersIn(dir.path(), QString());
    QVERIFY(QDir(dir.path()).entryList(QDir::Files).isEmpty());
}

namespace {
BrokerLayout::Item hostItem(const QString& id)
{
    BrokerLayout::Item item;
    item.id = id;
    return item;
}

BrokerLayout::Item folderItem(const QString& id, const QString& name, const QStringList& hosts)
{
    BrokerLayout::Item item;
    item.isFolder = true;
    item.id = id;
    item.name = name;
    item.hosts = hosts;
    return item;
}

// Compact description: "a F1[b,c] d"
QString describe(const BrokerLayout::Layout& layout)
{
    QStringList parts;
    for (const BrokerLayout::Item& item : layout.items) {
        parts.append(item.isFolder ? item.id + QLatin1Char('[') + item.hosts.join(QLatin1Char(',')) + QLatin1Char(']')
                                   : item.id);
    }
    return parts.join(QLatin1Char(' '));
}
}

void TestPlankBroker::layoutMergeWithLiveHosts()
{
    BrokerLayout::Layout saved;
    saved.items = {hostItem("c"), folderItem("F1", "Edit", {"a", "gone", "b"}), hostItem("old"), hostItem("c")};
    // The full layout keeps hosts that are not live; d and e are new (live
    // order), duplicate c is dropped
    BrokerLayout::Layout merged = BrokerLayout::merge(saved, {"a", "b", "c", "d", "e"});
    QCOMPARE(describe(merged), QStringLiteral("c F1[a,gone,b] old d e"));
    // what is shown: offline hosts are left out
    QCOMPARE(describe(BrokerLayout::visible(merged, {"a", "b", "c", "d", "e"})), QStringLiteral("c F1[a,b] d e"));
    // a folder with one live member still shows (it still has two members)
    QCOMPARE(describe(BrokerLayout::visible(merged, {"a", "c"})), QStringLiteral("c F1[a]"));
    // a folder with no live member is not shown; its place is kept in the full layout
    QCOMPARE(describe(BrokerLayout::visible(merged, {"c"})), QStringLiteral("c"));
    QCOMPARE(describe(BrokerLayout::merge(BrokerLayout::Layout(), {"x", "y", "x"})), QStringLiteral("x y"));
    QVERIFY(BrokerLayout::visible(merged, {}).items.isEmpty());
}

void TestPlankBroker::layoutFolderCreateAddRemoveDissolve()
{
    BrokerLayout::Layout layout;
    layout.items = {hostItem("a"), hostItem("b"), hostItem("c"), hostItem("d")};
    // drag d onto b: folder at b's position holding b, d
    QVERIFY(BrokerLayout::createFolder(layout, "d", "b", "F1", "  "));
    QCOMPARE(describe(layout), QStringLiteral("a F1[b,d] c"));
    QCOMPARE(layout.items[1].name, QStringLiteral("Folder"));
    QVERIFY(!BrokerLayout::createFolder(layout, "a", "a", "F2"));
    QVERIFY(!BrokerLayout::createFolder(layout, "a", "b", "F2")); // b is inside a folder
    QVERIFY(!BrokerLayout::createFolder(layout, "a", "c", "F1")); // id in use
    QCOMPARE(describe(layout), QStringLiteral("a F1[b,d] c"));
    // add
    QVERIFY(BrokerLayout::addToFolder(layout, "a", "F1"));
    QCOMPARE(describe(layout), QStringLiteral("F1[b,d,a] c"));
    QVERIFY(!BrokerLayout::addToFolder(layout, "a", "F1"));
    QVERIFY(!BrokerLayout::addToFolder(layout, "zzz", "F1"));
    // take out: lands after the folder
    QVERIFY(BrokerLayout::removeFromFolder(layout, "d"));
    QCOMPARE(describe(layout), QStringLiteral("F1[b,a] d c"));
    QVERIFY(!BrokerLayout::removeFromFolder(layout, "c"));
    // one member left: the folder dissolves, remaining member takes its place
    QVERIFY(BrokerLayout::removeFromFolder(layout, "b"));
    QCOMPARE(describe(layout), QStringLiteral("a b d c"));
    // moving between folders dissolves the emptied one
    QVERIFY(BrokerLayout::createFolder(layout, "b", "a", "F1"));
    QVERIFY(BrokerLayout::createFolder(layout, "c", "d", "F2"));
    QCOMPARE(describe(layout), QStringLiteral("F1[a,b] F2[d,c]"));
    QVERIFY(BrokerLayout::addToFolder(layout, "a", "F2"));
    QCOMPARE(describe(layout), QStringLiteral("b F2[d,c,a]"));
}

void TestPlankBroker::layoutRemoveFolderAndRename()
{
    BrokerLayout::Layout layout;
    layout.items = {hostItem("a"), folderItem("F1", "X", {"b", "c", "d"}), hostItem("e")};
    QVERIFY(BrokerLayout::renameFolder(layout, "F1", "  Hero   shots  "));
    QCOMPARE(layout.items[1].name, QStringLiteral("Hero shots"));
    QVERIFY(BrokerLayout::renameFolder(layout, "F1", QString(200, QLatin1Char('x'))));
    QCOMPARE(layout.items[1].name.size(), BrokerLayout::MaximumFolderNameLength);
    QVERIFY(!BrokerLayout::renameFolder(layout, "nope", "Y"));
    QVERIFY(BrokerLayout::removeFolder(layout, "F1"));
    QCOMPARE(describe(layout), QStringLiteral("a b c d e"));
    QVERIFY(!BrokerLayout::removeFolder(layout, "F1"));
}

void TestPlankBroker::layoutMoves()
{
    BrokerLayout::Layout layout;
    layout.items = {hostItem("a"), hostItem("b"), folderItem("F1", "X", {"c", "d", "e"}), hostItem("f")};
    // forward: insert BEFORE the item at index 2 (F1), so a lands between b and F1
    QVERIFY(BrokerLayout::moveTopLevel(layout, "a", false, 2));
    QCOMPARE(describe(layout), QStringLiteral("b a F1[c,d,e] f"));
    // backward: f before the item at index 0
    QVERIFY(BrokerLayout::moveTopLevel(layout, "f", false, 0));
    QCOMPARE(describe(layout), QStringLiteral("f b a F1[c,d,e]"));
    // dropping right after itself, or before itself, changes nothing
    QVERIFY(!BrokerLayout::moveTopLevel(layout, "b", false, 1));
    QVERIFY(!BrokerLayout::moveTopLevel(layout, "b", false, 2));
    // end of the list (empty space): index past the last item
    QVERIFY(!BrokerLayout::moveTopLevel(layout, "F1", true, 4)); // already last
    QVERIFY(BrokerLayout::moveTopLevel(layout, "f", false, 99)); // clamped
    QCOMPARE(describe(layout), QStringLiteral("b a F1[c,d,e] f"));
    QVERIFY(!BrokerLayout::moveTopLevel(layout, "F1", false, 0)); // kind must match
    // inside a folder: forward and backward
    QVERIFY(BrokerLayout::moveInFolder(layout, "F1", "c", 2));
    QCOMPARE(describe(layout), QStringLiteral("b a F1[d,c,e] f"));
    QVERIFY(BrokerLayout::moveInFolder(layout, "F1", "e", 0));
    QCOMPARE(describe(layout), QStringLiteral("b a F1[e,d,c] f"));
    QVERIFY(BrokerLayout::moveInFolder(layout, "F1", "e", 3));
    QCOMPARE(describe(layout), QStringLiteral("b a F1[d,c,e] f"));
    QVERIFY(!BrokerLayout::moveInFolder(layout, "F1", "a", 0));
}

void TestPlankBroker::layoutKeepsOfflineHostsOnEdit()
{
    // "b" is missing from this poll; it keeps its place and its folder
    BrokerLayout::Layout saved;
    saved.items = {hostItem("a"), hostItem("b"), hostItem("c"), folderItem("F1", "X", {"d", "e"})};
    const QStringList live = {"a", "c", "d", "e"};
    BrokerLayout::Layout full = BrokerLayout::merge(saved, live);
    QCOMPARE(describe(BrokerLayout::visible(full, live)), QStringLiteral("a c F1[d,e]"));
    // visible index 1 is c: move a before the folder (visible index 2)
    QVERIFY(BrokerLayout::moveTopLevelVisible(full, live, "a", false, 2));
    QCOMPARE(describe(full), QStringLiteral("b c a F1[d,e]"));
    // move F1 before c (visible index 0 is now c): b stays where it was
    QVERIFY(BrokerLayout::moveTopLevelVisible(full, live, "F1", true, 0));
    QCOMPARE(describe(full), QStringLiteral("b F1[d,e] c a"));
    // reappears: still in place
    QCOMPARE(describe(BrokerLayout::visible(BrokerLayout::merge(full, {"a", "b", "c", "d", "e"}),
                                            {"a", "b", "c", "d", "e"})),
             QStringLiteral("b F1[d,e] c a"));

    // a folder member that is missing keeps its folder through an unrelated edit
    BrokerLayout::Layout saved2;
    saved2.items = {hostItem("a"), folderItem("F1", "X", {"b", "c"}), hostItem("d")};
    const QStringList live2 = {"a", "b", "d"}; // c missing
    BrokerLayout::Layout full2 = BrokerLayout::merge(saved2, live2);
    QCOMPARE(describe(BrokerLayout::visible(full2, live2)), QStringLiteral("a F1[b] d"));
    QVERIFY(BrokerLayout::moveTopLevelVisible(full2, live2, "d", false, 0));
    QCOMPARE(describe(full2), QStringLiteral("d a F1[b,c]"));
    // adding another host to the folder keeps the offline member too
    QVERIFY(BrokerLayout::addToFolder(full2, "a", "F1"));
    QCOMPARE(describe(full2), QStringLiteral("d F1[b,c,a]"));
    // moving a member within the folder counts only live members
    QVERIFY(BrokerLayout::moveInFolderVisible(full2, {"a", "b", "d"}, "F1", "a", 0));
    QCOMPARE(describe(full2), QStringLiteral("d F1[a,b,c]"));
}

void TestPlankBroker::layoutJsonRoundTrip()
{
    BrokerLayout::Layout layout;
    layout.items = {hostItem("a"), folderItem("11111111-2222", "Plates \u00e9", {"b", "c"}), hostItem("d")};
    const QByteArray json = BrokerLayout::toJson(layout);
    QVERIFY(BrokerLayout::parse(json) == layout);
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    QCOMPARE(root.value("version").toInt(), 1);
    QCOMPARE(root.value("items").toArray().size(), 3);
    QCOMPARE(root.value("items").toArray()[1].toObject().value("folder").toString(), QString::fromUtf8("Plates \u00e9"));
}

void TestPlankBroker::layoutCorruptJson()
{
    QVERIFY(BrokerLayout::parse(QByteArray()).items.isEmpty());
    QVERIFY(BrokerLayout::parse("not json{").items.isEmpty());
    QVERIFY(BrokerLayout::parse("[1,2]").items.isEmpty());
    QVERIFY(BrokerLayout::parse("{\"version\":2,\"items\":[\"a\"]}").items.isEmpty());
    QVERIFY(BrokerLayout::parse("{\"version\":1,\"items\":\"a\"}").items.isEmpty());
    // bad entries are skipped; one-member and duplicate folders and duplicate hosts are repaired
    const BrokerLayout::Layout layout = BrokerLayout::parse(
        "{\"version\":1,\"items\":[\"a\",5,null,\"\",{\"folder\":1,\"id\":\"F1\",\"hosts\":[\"b\",7,\"c\"]},"
        "{\"folder\":\"y\",\"id\":\"F2\",\"hosts\":[\"d\"]},{\"id\":\"F3\",\"hosts\":\"zz\"},\"a\",\"b\"]}");
    QCOMPARE(describe(layout), QStringLiteral("a F1[b,c] d"));
    QCOMPARE(layout.items[1].name, QStringLiteral("Folder"));
}

void TestPlankBroker::autoPickPlatformBeforeServerInfoSettles()
{
    using namespace PlankAutoPick;
    // No serverinfo yet: unknown, and nothing to rank by except the cache.
    QVERIFY(!platformSettled(PlatformUnknown, QString()));
    QCOMPARE(effectivePlatform(PlatformUnknown, QString(), PlatformUnknown), PlatformUnknown);
    QCOMPARE(effectivePlatform(PlatformUnknown, QString(), PlatformWindows), PlatformWindows);
    // A Windows host whose capture probe has not answered looks like Linux
    // with no capture sources: the cached Windows answer wins.
    QVERIFY(!platformSettled(PlatformLinux, QString()));
    QVERIFY(!platformSettled(PlatformLinux, QStringLiteral(" ")));
    QCOMPARE(effectivePlatform(PlatformLinux, QString(), PlatformWindows), PlatformWindows);
    QCOMPARE(effectivePlatform(PlatformLinux, QString(), PlatformUnknown), PlatformLinux);
    // Settled live answers always win over the cache.
    QVERIFY(platformSettled(PlatformLinux, QStringLiteral("nvfbc,x11-native10")));
    QCOMPARE(effectivePlatform(PlatformLinux, QStringLiteral("nvfbc"), PlatformWindows), PlatformLinux);
    QVERIFY(platformSettled(PlatformWindows, QStringLiteral("nvfbc,ddup,wgc")));
    QCOMPARE(effectivePlatform(PlatformWindows, QStringLiteral("nvfbc,ddup"), PlatformLinux), PlatformWindows);
    QVERIFY(platformSettled(PlatformMac, QString()));
    QCOMPARE(effectivePlatform(PlatformMac, QString(), PlatformWindows), PlatformMac);
    // A garbage cached value is ignored.
    QCOMPARE(effectivePlatform(PlatformUnknown, QString(), 7), PlatformUnknown);
}

void TestPlankBroker::autoPickServerCodecModes()
{
    using namespace PlankAutoPick;
    const int h264High10_444 = 0x0008;  // VIDEO_FORMAT_H264_HIGH10_444
    const int h264High8_444 = 0x0004;   // VIDEO_FORMAT_H264_HIGH8_444
    const int hevcRext8_444 = 0x0400;   // VIDEO_FORMAT_H265_REXT8_444
    // Not known yet: nothing is filtered.
    QVERIFY(serverAdvertisesVideoFormat(0, h264High10_444));
    // A Windows-style host: H.264 + H.264 8-bit 4:4:4 + HEVC + HEVC 8-bit 4:4:4
    // (SCM_H264 | SCM_H264_HIGH8_444 | SCM_HEVC | SCM_HEVC_REXT8_444).
    const int windows = 0x00000001 | 0x00040000 | 0x00000100 | 0x00080000;
    QVERIFY(!serverAdvertisesVideoFormat(windows, h264High10_444));
    QVERIFY(serverAdvertisesVideoFormat(windows, h264High8_444));
    QVERIFY(serverAdvertisesVideoFormat(windows, hevcRext8_444));
    // Feature-only bits (SCM_IDENTITY_GBR_444) advertise no format.
    QVERIFY(!serverAdvertisesVideoFormat(0x00800000, h264High10_444));
    // SCM_H264_HIGH10_444 advertises H.264 10-bit 4:4:4.
    QVERIFY(serverAdvertisesVideoFormat(0x01000000 | 0x00800000, h264High10_444));
}

void TestPlankBroker::autoPickFallbackIsBounded()
{
    using namespace PlankAutoPick;
    QVERIFY(mayAdvance(0));
    int attempt = 0;
    int fallbacks = 0;
    while (mayAdvance(attempt) && fallbacks < 100) {
        ++attempt;
        ++fallbacks;
    }
    QCOMPARE(fallbacks, MaximumFallbacks);
    QVERIFY(!mayAdvance(-1));
}

QTEST_APPLESS_MAIN(TestPlankBroker)
#include "test_plankbroker.moc"
