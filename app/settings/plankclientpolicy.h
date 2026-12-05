#pragma once

#include <QString>
#include <QStringList>
#include <QtGlobal>

class PlankClientPolicy
{
public:
    explicit PlankClientPolicy(
            const QString& configPath = defaultConfigPath());

    static QString defaultConfigPath();

    // Where the [broker] section is read from. Linux and macOS: the same
    // file as everything else (/etc/plank/client.conf). Windows: the
    // machine-wide %ProgramData%\PLANK\client.conf, not C:\etc\plank,
    // which any user could create. Empty when %ProgramData% is unknown.
    static QString defaultBrokerConfigPath();

    bool managedBoolean(const QString& key, bool* value) const;
    quint16 networkPort() const;
    bool relayWakeEnabled() const;
    quint16 relayWakePort() const;

    // Admin-set broker ("Remote access") settings, [broker] in client.conf:
    //   address = broker.example.org:29000
    //   pins    = <sha256 SPKI hex>[, <sha256 SPKI hex>...]
    // Raw strings; empty when not set. The caller validates them.
    QString brokerAddress() const;
    QStringList brokerPins() const;

    // Optional look of the Remote access screens, [branding] in client.conf:
    //   title, logo, logo_small, accent, accent_pressed, accent_disabled,
    //   background, text, text_muted, offline, in_use, error.
    // Raw string; empty when not set. The caller validates it.
    QString brandingValue(const QString& key) const;

    static constexpr quint16 BuiltInNetworkPort = 28989;
    static constexpr quint16 BuiltInRelayWakePort = 28988;

private:
    quint16 configuredPort(const QString& key, quint16 fallback,
                           const QString& description) const;

    QString m_ConfigPath;
    QString m_BrokerConfigPath;
};
