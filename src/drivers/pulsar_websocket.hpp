#pragma once

#include "quesail/pulsar_commands.hpp"
#include "http_json.hpp"

namespace quesail::native {

QueryResult pulsarExchange(HttpJsonTransport&, const HttpHeaders&, const PulsarCommand&, QueryLimits,
                           int connectionTimeout, const Cancellation&, const std::function<void(const QueryResult&)>&);

}
