#pragma once

#include "navidog/pulsar_commands.hpp"
#include "http_json.hpp"

namespace navidog::native {

QueryResult pulsarExchange(HttpJsonTransport&, const HttpHeaders&, const PulsarCommand&, QueryLimits,
                           int connectionTimeout, const Cancellation&, const std::function<void(const QueryResult&)>&);

}
