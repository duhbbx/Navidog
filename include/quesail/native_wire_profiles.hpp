#pragma once
#include "quesail/database_types.hpp"

namespace quesail {
struct NativeWireProfile {
    DatabaseKind kind, protocol;
    const char *key;
    const char *name;
    int port;
    const char *user;
    const char *database;
};
const QVector<NativeWireProfile> &nativeWireProfiles();
const NativeWireProfile *nativeWireProfile(DatabaseKind kind);
}
