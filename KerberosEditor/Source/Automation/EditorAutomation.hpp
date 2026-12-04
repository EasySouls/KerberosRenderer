#pragma once

#include "Automation/Json.hpp"

#include <string>

namespace Kerberos {

class Entity;
class EditorLayer;
class Scene;

namespace Automation {

class BenchmarkController;
class RemoteControlServer;

/// Registers editor-facing automation commands (scenes, camera,
/// viewport and benchmark control).
class EditorAutomation
{
public:
    EditorAutomation(EditorLayer& owner, BenchmarkController& benchmark);
    ~EditorAutomation() = default;

    EditorAutomation(const EditorAutomation&) = delete;
    EditorAutomation& operator=(const EditorAutomation&) = delete;

    void RegisterCommands(RemoteControlServer& server) const;

private:
    [[nodiscard]] std::string ModeName() const;
    [[nodiscard]] Json BuildSceneInfo() const;
    [[nodiscard]] Json CameraToJson() const;
    [[nodiscard]] Scene& RequireActiveScene() const;
    [[nodiscard]] Entity FindEntity(const Json& args) const;
    void RequireEditCamera() const;
    void ApplySceneMode(const std::string& mode) const;

    EditorLayer& m_Owner;
    BenchmarkController& m_Benchmark;
};

}

}
