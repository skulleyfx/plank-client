// libsecret (GLib/GIO) before any Qt header: Qt's "signals" macro breaks
// GIO's headers.
#include <libsecret/secret.h>

#include "brokermachineid_linux.h"
#include "brokersessionstore.h"

#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

// Linux implementation: one item per broker and machine in the user's
// default Secret Service collection (freedesktop Secret Service over D-Bus,
// e.g. GNOME Keyring; the login keyring on a GNOME desktop). Schema
// "la.instinctual.PLANK.BrokerSession", attributes "broker" = the normalized
// broker address (host:port) and "machine" = a hash of this machine's id (a
// home shared between machines keeps one session each), secret = the same
// JSON record as the Windows and macOS stores (address and pin-set id inside,
// so a changed address or pin list is detected). A corrupt or mismatching
// record is deleted.
//
// Never prompts and never blocks for long: nothing is unlocked (a locked
// keyring or item is treated as absent, and nothing is written into a locked
// collection), every call is cancelled after CallTimeoutMs, and without a
// session bus nothing is attempted (GLib would otherwise try to launch one).
// Built only on Linux when libsecret-1 is found; see brokersessionstore.h.

namespace BrokerSessionStore {

namespace {

const char* const BrokerAttribute = "broker";
const char* const MachineAttribute = "machine";
constexpr int CallTimeoutMs = 2000;

const SecretSchema* schema()
{
    static const SecretSchema s = {
        "la.instinctual.PLANK.BrokerSession", SECRET_SCHEMA_NONE,
        {
            {BrokerAttribute, SECRET_SCHEMA_ATTRIBUTE_STRING},
            {MachineAttribute, SECRET_SCHEMA_ATTRIBUTE_STRING},
            {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING},
        },
        0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr
    };
    return &s;
}

const QString& machine()
{
    static const QString tag = BrokerMachineId::tag();
    return tag;
}

// Cancels everything done with cancellable() once CallTimeoutMs have passed.
class Deadline
{
public:
    Deadline() : m_Cancellable(g_cancellable_new()), m_Timer([this]() {
        std::unique_lock<std::mutex> lock(m_Mutex);
        if (!m_Done.wait_for(lock, std::chrono::milliseconds(CallTimeoutMs), [this]() { return m_Finished; })) {
            g_cancellable_cancel(m_Cancellable);
        }
    }) {}
    ~Deadline()
    {
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Finished = true;
        }
        m_Done.notify_all();
        m_Timer.join();
        g_object_unref(m_Cancellable);
    }
    Deadline(const Deadline&) = delete;
    Deadline& operator=(const Deadline&) = delete;
    GCancellable* cancellable() const { return m_Cancellable; }

private:
    std::mutex m_Mutex;
    std::condition_variable m_Done;
    bool m_Finished = false;
    GCancellable* m_Cancellable;
    std::thread m_Timer; // last: starts after the members it uses
};

// Logs a libsecret error (never contains the secret) and frees it.
void warnError(const char* what, GError*& error)
{
    if (error == nullptr) return;
    qWarning().noquote() << "Remote access:" << what << "(Secret Service:" << QString::fromUtf8(error->message) << ")";
    g_clear_error(&error);
}

// A session bus without starting one (no dbus-launch autolaunch).
bool haveSessionBus()
{
    if (!qEnvironmentVariableIsEmpty("DBUS_SESSION_BUS_ADDRESS")) return true;
    const QByteArray runtime = qgetenv("XDG_RUNTIME_DIR");
    return !runtime.isEmpty() && QFileInfo::exists(QDir(QString::fromLocal8Bit(runtime)).filePath(QStringLiteral("bus")));
}

bool nameCall(GDBusConnection* bus, const char* method, GVariant* parameters, GVariant** reply)
{
    GError* error = nullptr;
    *reply = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                         "org.freedesktop.DBus", method, parameters, nullptr,
                                         G_DBUS_CALL_FLAGS_NO_AUTO_START, CallTimeoutMs, nullptr, &error);
    if (error != nullptr) g_clear_error(&error);
    return *reply != nullptr;
}

// The Secret Service connection, or null (no bus, no machine id, no service, timeout).
SecretService* connect(const Deadline& deadline)
{
    if (!haveSessionBus() || machine().isEmpty()) return nullptr;
    GError* error = nullptr;
    SecretService* service = secret_service_get_sync(SECRET_SERVICE_OPEN_SESSION, deadline.cancellable(), &error);
    warnError("Secret Service not reachable", error);
    return service;
}

GHashTable* attributesFor(const QString& account)
{
    GHashTable* attributes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    g_hash_table_insert(attributes, g_strdup(MachineAttribute), g_strdup(machine().toUtf8().constData()));
    if (!account.isEmpty()) {
        g_hash_table_insert(attributes, g_strdup(BrokerAttribute), g_strdup(account.toUtf8().constData()));
    }
    return attributes;
}

// This machine's items for account (empty: every broker). Nothing is
// unlocked; with loadSecrets, secrets of unlocked items are loaded.
GList* find(SecretService* service, const Deadline& deadline, const QString& account, bool loadSecrets)
{
    GHashTable* attributes = attributesFor(account);
    GError* error = nullptr;
    const int flags = SECRET_SEARCH_ALL | (loadSecrets ? SECRET_SEARCH_LOAD_SECRETS : 0);
    GList* items = secret_service_search_sync(service, schema(), attributes, SecretSearchFlags(flags),
                                              deadline.cancellable(), &error);
    g_hash_table_unref(attributes);
    if (error != nullptr) {
        warnError("could not search stored sessions", error);
        g_list_free_full(items, g_object_unref);
        return nullptr;
    }
    return items;
}

QString attribute(SecretItem* item, const char* name)
{
    GHashTable* attributes = secret_item_get_attributes(item);
    if (attributes == nullptr) return {};
    const auto* value = static_cast<const gchar*>(g_hash_table_lookup(attributes, name));
    const QString text = value == nullptr ? QString() : QString::fromUtf8(value);
    g_hash_table_unref(attributes);
    return text;
}

// Deletes the unlocked items among items whose broker is not keep (empty:
// all). Locked ones are left alone (deleting could prompt).
void removeItems(GList* items, const Deadline& deadline, const QString& keep, const char* why)
{
    int locked = 0;
    for (GList* entry = items; entry != nullptr; entry = entry->next) {
        auto* item = static_cast<SecretItem*>(entry->data);
        if (!keep.isEmpty() && attribute(item, BrokerAttribute) == keep) continue;
        if (secret_item_get_locked(item)) {
            ++locked;
            continue;
        }
        GError* error = nullptr;
        if (!secret_item_delete_sync(item, deadline.cancellable(), &error)) {
            qWarning() << "Remote access: could not delete a stored session (" << why << ")";
            warnError("delete failed", error);
        }
    }
    if (locked > 0) {
        qInfo() << "Remote access: left" << locked << "stored session(s) in a locked keyring (" << why << ")";
    }
}

void removeFor(const QString& account, const char* why)
{
    const Deadline deadline;
    SecretService* service = connect(deadline);
    if (service == nullptr) return;
    GList* items = find(service, deadline, account, false);
    removeItems(items, deadline, QString(), why);
    g_list_free_full(items, g_object_unref);
    g_object_unref(service);
}

}

// The Secret Service is running, or D-Bus can start it on demand. Without
// one (or without a session bus or machine id), nothing is stored and
// nothing prompts.
bool isAvailable()
{
    if (!haveSessionBus() || machine().isEmpty()) return false;
    GError* error = nullptr;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (bus == nullptr) {
        g_clear_error(&error);
        return false;
    }
    bool available = false;
    GVariant* reply = nullptr;
    if (nameCall(bus, "NameHasOwner", g_variant_new("(s)", "org.freedesktop.secrets"), &reply)) {
        gboolean owned = FALSE;
        g_variant_get(reply, "(b)", &owned);
        available = owned;
        g_variant_unref(reply);
    }
    if (!available && nameCall(bus, "ListActivatableNames", nullptr, &reply)) {
        GVariantIter* names = nullptr;
        const gchar* name = nullptr;
        g_variant_get(reply, "(as)", &names);
        while (!available && g_variant_iter_next(names, "&s", &name)) {
            available = std::strcmp(name, "org.freedesktop.secrets") == 0;
        }
        g_variant_iter_free(names);
        g_variant_unref(reply);
    }
    g_object_unref(bus);
    return available;
}

bool save(const QString& address, const QStringList& pins, const Saved& saved)
{
    const QString account = normalizedAddress(address);
    // Only device-bound sessions are remembered (the header's contract): an
    // unbound token is a plain bearer secret and lives in memory only.
    if (account.isEmpty() || saved.username.isEmpty() || saved.token.isEmpty() || !saved.deviceBound) return false;
    QByteArray plain = encode(address, pinsId(pins), saved);
    if (plain.size() > MaxPlainSize) {
        plain.fill('\0');
        return false;
    }

    const Deadline deadline;
    SecretService* service = connect(deadline);
    if (service == nullptr) {
        plain.fill('\0');
        return false;
    }
    GError* error = nullptr;
    SecretCollection* collection = secret_collection_for_alias_sync(service, SECRET_COLLECTION_DEFAULT,
                                                                    SECRET_COLLECTION_NONE,
                                                                    deadline.cancellable(), &error);
    bool stored = false;
    if (collection == nullptr) {
        // No default keyring (creating one would prompt), or an error.
        if (error != nullptr) warnError("could not open the default keyring", error);
        else qInfo() << "Remote access: no default keyring; the session stays in memory";
    } else if (secret_collection_get_locked(collection)) {
        qInfo() << "Remote access: the default keyring is locked; the session stays in memory";
    } else {
        // Replace any previous session for this broker on this machine.
        GList* old = find(service, deadline, account, false);
        removeItems(old, deadline, QString(), "replaced");
        g_list_free_full(old, g_object_unref);

        GHashTable* attributes = attributesFor(account);
        SecretValue* value = secret_value_new(plain.constData(), plain.size(), "text/plain");
        const QByteArray label = QStringLiteral("PLANK broker session (%1)").arg(account).toUtf8();
        SecretItem* item = secret_item_create_sync(collection, schema(), attributes, label.constData(), value,
                                                   SECRET_ITEM_CREATE_REPLACE, deadline.cancellable(), &error);
        secret_value_unref(value);
        g_hash_table_unref(attributes);
        stored = item != nullptr;
        if (item != nullptr) g_object_unref(item);
        else warnError("could not store the session", error);
    }
    plain.fill('\0');
    if (collection != nullptr) g_object_unref(collection);
    g_object_unref(service);
    if (stored) qInfo() << "Remote access: session stored in the Secret Service";
    return stored;
}

bool load(const QString& address, const QStringList& pins, Saved& saved)
{
    saved = Saved();
    const QString account = normalizedAddress(address);
    if (account.isEmpty()) return false;
    const Deadline deadline;
    SecretService* service = connect(deadline);
    if (service == nullptr) return false;
    GList* items = find(service, deadline, account, true);

    bool ok = false;
    bool sawLocked = false;
    SecretItem* bad = nullptr;
    for (GList* entry = items; entry != nullptr && !ok && bad == nullptr; entry = entry->next) {
        auto* item = static_cast<SecretItem*>(entry->data);
        if (secret_item_get_locked(item)) {
            sawLocked = true;
            continue;
        }
        SecretValue* value = secret_item_get_secret(item);
        if (value == nullptr) continue; // not readable now: not ours to delete
        gsize size = 0;
        const gchar* data = secret_value_get(value, &size);
        if (data != nullptr && size > 0 && size <= gsize(MaxStoredSize)) {
            QByteArray plain(data, int(size));
            ok = decode(plain, address, pinsId(pins), saved);
            plain.fill('\0');
        }
        secret_value_unref(value);
        if (!ok) bad = item;
    }
    if (!ok) {
        saved = Saved();
        if (bad != nullptr) {
            GError* error = nullptr;
            if (!secret_item_delete_sync(bad, deadline.cancellable(), &error)) {
                warnError("could not delete a corrupt stored session", error);
            }
        } else if (sawLocked) {
            qInfo() << "Remote access: the stored session is in a locked keyring; not resuming it";
        }
    }
    g_list_free_full(items, g_object_unref);
    g_object_unref(service);
    return ok;
}

void clear(const QString& address)
{
    const QString account = normalizedAddress(address);
    if (account.isEmpty() || !haveSessionBus()) return;
    removeFor(account, "cleared");
}

void clearAllExcept(const QString& keepAddress)
{
    if (!haveSessionBus()) return;
    const QString keep = normalizedAddress(keepAddress);
    const Deadline deadline;
    SecretService* service = connect(deadline);
    if (service == nullptr) return;
    // Every broker's item on this machine; attributes only, nothing unlocked.
    GList* items = find(service, deadline, QString(), false);
    removeItems(items, deadline, keep, keep.isEmpty() ? "cleared" : "other broker");
    g_list_free_full(items, g_object_unref);
    g_object_unref(service);
}

}
