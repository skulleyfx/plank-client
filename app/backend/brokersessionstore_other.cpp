#include "brokersessionstore.h"

// Platforms without a protected store (Linux built without libsecret, other unix):
// nothing is persisted, so a sign-in lasts for the running app only, exactly
// like an unbound session. See brokersessionstore.h.

namespace BrokerSessionStore {

bool isAvailable() { return false; }
bool save(const QString&, const QStringList&, const Saved&) { return false; }
bool load(const QString&, const QStringList&, Saved& saved) { saved = Saved(); return false; }
void clear(const QString&) {}
void clearAllExcept(const QString&) {}

}
