#include <QtTest>
#include <QSettings>
#include <QTemporaryDir>

#include "gui/brokerbranding.h"

class TestBrokerBranding : public QObject
{
    Q_OBJECT

private slots:
    void neutralByDefault();
    void brandingIsReadFromThePolicyFile();
    void colorsMustBeSixDigitHex();
    void logoMustBeAnAbsoluteLocalPngOrSvg();
    void logoRefusesNetworkPaths();
};

void TestBrokerBranding::neutralByDefault()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const BrokerBranding branding(dir.filePath(QStringLiteral("client.conf")));
    QCOMPARE(branding.title(), BrokerBranding::defaultTitle());
    QVERIFY(branding.logo().isEmpty());
    QVERIFY(branding.accent().isEmpty());
    QVERIFY(branding.background().isEmpty());
}

void TestBrokerBranding::brandingIsReadFromThePolicyFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString logo = dir.filePath(QStringLiteral("logo.png"));
    QFile file(logo);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("x");
    file.close();
    const QString path = dir.filePath(QStringLiteral("client.conf"));
    {
        QSettings settings(path, QSettings::IniFormat);
        settings.setValue(QStringLiteral("branding/title"), QStringLiteral("Example Remote, Inc"));
        settings.setValue(QStringLiteral("branding/accent"), QStringLiteral("#336699"));
        settings.setValue(QStringLiteral("branding/logo"), logo);
    }
    const BrokerBranding branding(path);
    QCOMPARE(branding.title(), QStringLiteral("Example Remote, Inc"));
    QCOMPARE(branding.accent(), QStringLiteral("#336699"));
    QCOMPARE(branding.logo(), QUrl::fromLocalFile(logo));
    // No separate small logo: the large one is used.
    QCOMPARE(branding.logoSmall(), QUrl::fromLocalFile(logo));
}

void TestBrokerBranding::colorsMustBeSixDigitHex()
{
    QCOMPARE(BrokerBranding::normalizeColor(QStringLiteral(" #AABBCC ")), QStringLiteral("#aabbcc"));
    QVERIFY(BrokerBranding::normalizeColor(QStringLiteral("red")).isEmpty());
    QVERIFY(BrokerBranding::normalizeColor(QStringLiteral("#abc")).isEmpty());
    QVERIFY(BrokerBranding::normalizeColor(QStringLiteral("#aabbccdd")).isEmpty());
    QVERIFY(BrokerBranding::normalizeColor(QString()).isEmpty());
}

void TestBrokerBranding::logoMustBeAnAbsoluteLocalPngOrSvg()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (const QString& name : { QStringLiteral("a.png"), QStringLiteral("b.SVG"), QStringLiteral("c.jpg"), QStringLiteral("d.txt") }) {
        QFile file(dir.filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
    }
    QVERIFY(!BrokerBranding::logoUrl(dir.filePath(QStringLiteral("a.png"))).isEmpty());
    QVERIFY(!BrokerBranding::logoUrl(dir.filePath(QStringLiteral("b.SVG"))).isEmpty());
    QVERIFY(BrokerBranding::logoUrl(dir.filePath(QStringLiteral("c.jpg"))).isEmpty());
    QVERIFY(BrokerBranding::logoUrl(dir.filePath(QStringLiteral("d.txt"))).isEmpty());
    QVERIFY(BrokerBranding::logoUrl(dir.filePath(QStringLiteral("missing.png"))).isEmpty());
    QVERIFY(BrokerBranding::logoUrl(QString()).isEmpty());

    // A relative path is refused even when the file exists next to the cwd.
    QVERIFY(QDir::setCurrent(dir.path()));
    QVERIFY(BrokerBranding::logoUrl(QStringLiteral("a.png")).isEmpty());
    QVERIFY(BrokerBranding::logoUrl(QStringLiteral("./a.png")).isEmpty());
}

void TestBrokerBranding::logoRefusesNetworkPaths()
{
    QVERIFY(BrokerBranding::logoUrl(QStringLiteral("\\\\server\\share\\logo.png")).isEmpty());
    QVERIFY(BrokerBranding::logoUrl(QStringLiteral("//server/share/logo.png")).isEmpty());
    QVERIFY(BrokerBranding::logoUrl(QStringLiteral("\\/server/share/logo.png")).isEmpty());
    QVERIFY(BrokerBranding::logoUrl(QStringLiteral("/\\server/share/logo.png")).isEmpty());
    QVERIFY(BrokerBranding::logoUrl(QStringLiteral("https://example.org/logo.png")).isEmpty());
    QVERIFY(BrokerBranding::logoUrl(QStringLiteral("file://server/share/logo.png")).isEmpty());
    QVERIFY(BrokerBranding::logoUrl(QStringLiteral("smb://server/share/logo.svg")).isEmpty());
}

QTEST_APPLESS_MAIN(TestBrokerBranding)
#include "test_brokerbranding.moc"
