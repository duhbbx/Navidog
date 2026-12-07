#pragma once
#include "database.hpp"
namespace quesail {
std::unique_ptr<Database> connectHttpTunnel(const ConnectionProfile&);
QByteArray httpTunnelScript();
}
