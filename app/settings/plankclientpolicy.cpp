#include "plankclientpolicy.h"

#include <QMetaType>
#include <QSettings>
#include <QVariant>
#include <QtDebug>

PlankClientPolicy::PlankClientPolicy(const QString& configPath)
    : m_ConfigPath(configPath),
      m_BrokerConfigPath(configPath == defaultConfigPath() ? defaultBrokerConfigPath() : configPath)
{
}

QString PlankClientPolicy::defaultBrokerConfigPath()
{
#ifdef Q_OS_WIN
    const QString programData = qEnvironmentVariable("ProgramData");
    if (programData.isEmpty()) {
        return QString();
    }
    return programData + QStringLiteral("/PLANK/client.conf");
#else
    return defaultConfigPath();
#endif
}

QString PlankClientPolicy::defaultConfigPath()
{
    return QStringLiteral("/etc/plank/client.conf");
}

bool PlankClientPolicy::managedBoolean(const QString& key, bool* value) const
{
    Q_ASSERT(value != nullptr);

    QSettings policy(m_ConfigPath, QSettings::IniFormat);
    if (!policy.contains(key)) {
        return false;
    }

    const QString configuredValue = policy.value(key).toString().trimmed().toLower();
    if (configuredValue == QStringLiteral("true")) {
        *value = true;
    }
    else if (configuredValue == QStringLiteral("false")) {
        *value = false;
    }
    else {
        qWarning() << "Invalid managed boolean" << configuredValue
                   << "for" << key << "in" << m_ConfigPath
                   << "- forcing false";
        *value = false;
    }

    return true;
}

quint16 PlankClientPolicy::networkPort() const
{
    return configuredPort(QStringLiteral("network/port"), BuiltInNetworkPort,
                          QStringLiteral("PLANK network"));
}

bool PlankClientPolicy::relayWakeEnabled() const
{
    bool enabled = false;
    return managedBoolean(QStringLiteral("network/relay_wake_enabled"), &enabled) && enabled;
}

quint16 PlankClientPolicy::relayWakePort() const
{
    return configuredPort(QStringLiteral("network/relay_wake_port"),
                          BuiltInRelayWakePort,
                          QStringLiteral("PLANK Relay wake"));
}

QString PlankClientPolicy::brokerAddress() const
{
    if (m_BrokerConfigPath.isEmpty()) {
        return QString();
    }
    QSettings policy(m_BrokerConfigPath, QSettings::IniFormat);
    return policy.value(QStringLiteral("broker/address")).toString().trimmed();
}

QString PlankClientPolicy::brandingValue(const QString& key) const
{
    if (m_BrokerConfigPath.isEmpty()) {
        return QString();
    }
    QSettings policy(m_BrokerConfigPath, QSettings::IniFormat);
    const QVariant value = policy.value(QStringLiteral("branding/") + key);
    // A title with a comma comes back from an INI file as a list, split at the comma and
    // trimmed, so put the comma back with the space a person would have typed after it.
    // File paths (the logos) keep a bare comma so the path stays what it was written as.
    const bool isPath = key.startsWith(QLatin1String("logo"));
    return (value.metaType().id() == QMetaType::QStringList
                ? value.toStringList().join(isPath ? QStringLiteral(",") : QStringLiteral(", "))
                : value.toString()).trimmed();
}

QStringList PlankClientPolicy::brokerPins() const
{
    if (m_BrokerConfigPath.isEmpty()) {
        return QStringList();
    }
    QSettings policy(m_BrokerConfigPath, QSettings::IniFormat);
    // An INI list with commas comes back as a QStringList; a plain value as one string.
    const QVariant value = policy.value(QStringLiteral("broker/pins"));
    QStringList pins;
    if (value.metaType().id() == QMetaType::QStringList) {
        pins = value.toStringList();
    }
    else if (!value.isNull()) {
        pins.append(value.toString());
    }
    return pins;
}

quint16 PlankClientPolicy::configuredPort(const QString& key, quint16 fallback,
                                          const QString& description) const
{
    QSettings policy(m_ConfigPath, QSettings::IniFormat);
    bool valid = false;
    const int configuredPort = policy.value(key, fallback).toInt(&valid);
    if (!valid || configuredPort < 1024 || configuredPort > 65535) {
        qWarning() << "Invalid" << description << "port" << configuredPort
                   << "in" << m_ConfigPath << "- using"
                   << fallback;
        return fallback;
    }

    return static_cast<quint16>(configuredPort);
}
