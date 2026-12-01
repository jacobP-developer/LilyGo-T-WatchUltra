#pragma once

// ESP-IDF compatibility: stub IdentityStore for now
// The real implementation uses filesystem which we don't need on the watch

#include "Identity.h"

namespace mesh {
class IdentityStore {
public:
    void begin() {}
    bool load(const char *name, LocalIdentity& id) { return false; }
    bool load(const char *name, LocalIdentity& id, char display_name[], int max_name_sz) { return false; }
    bool save(const char *name, const LocalIdentity& id) { return false; }
    bool save(const char *name, const LocalIdentity& id, const char display_name[]) { return false; }
};
}
