#pragma once

namespace Kerberos::Automation {

class RemoteControlServer;

/// Registers the engine-level commands (application information, settings,
/// and the latest profiler snapshot).
void RegisterAutomationCommands(RemoteControlServer& server);

}
