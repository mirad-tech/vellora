// Claims the per-user single-instance endpoint (main.cpp). Kept apart from
// main() so the stale-endpoint recovery can be tested without a second process.
#pragma once

#include <functional>

#include <QLocalServer>
#include <QLocalSocket>
#include <QString>

namespace single_instance {

enum class Claim { Listening, Forwarded, Failed };

// True when a running instance accepts a connection on `name`.
inline bool endpointAlive(const QString& name, int timeoutMs = 250) {
  QLocalSocket probe;
  probe.connectToServer(name);
  if (!probe.waitForConnected(timeoutMs)) return false;
  probe.abort();
  return true;
}

// Listens on `name`, or hands the launch to the instance already there through
// `forward`. On Unix a crashed or killed instance leaves its socket file behind:
// listen() then fails with AddressInUseError although nobody answers. Only once
// a connection attempt confirms that no instance is listening is the stale
// endpoint removed and listening tried again; a live endpoint is never removed.
inline Claim claim(QLocalServer& server, const QString& name, const std::function<bool()>& forward) {
  if (server.listen(name)) return Claim::Listening;
  // A concurrent launch may have won the race.
  if (forward && forward()) return Claim::Forwarded;
  if (server.serverError() != QAbstractSocket::AddressInUseError) return Claim::Failed;
  if (endpointAlive(name)) {
    // Alive but not taking this request (busy, or just starting): try once more.
    return forward && forward() ? Claim::Forwarded : Claim::Failed;
  }
  QLocalServer::removeServer(name);
  if (server.listen(name)) return Claim::Listening;
  // Another launch recovered the endpoint first.
  return forward && forward() ? Claim::Forwarded : Claim::Failed;
}

}  // namespace single_instance
