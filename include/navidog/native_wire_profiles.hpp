#pragma once
#include "navidog/database_types.hpp"

namespace navidog {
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
