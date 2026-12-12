#pragma once

#include <QJsonObject>
#include <memory>

// Owned by one stream segment. Reads run serially on a worker, never on a preview callback.
class SystemProbe {
public:
    static constexpr int slowGatewayMs = 100;
    static constexpr int gatewayTimeoutMs = 800;
    SystemProbe();
    ~SystemProbe();
    QJsonObject read(bool probeGateway);
private:
    struct State;
    std::unique_ptr<State> state_;
};
