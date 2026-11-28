#pragma once

#include "KeyCodes.hpp"
#include "MouseButtonCodes.hpp"

#include <array>
#include <cstddef>

#include <glm/glm.hpp>

namespace Kerberos {

/**
 * Frame-local input snapshot.
 * Main-thread only: the frame loop and GLFW callbacks own this state.
 */
class InputState
{
public:
    static constexpr std::size_t KeyCapacity = 512;
    static constexpr std::size_t MouseButtonCapacity = 16;
    
    void BeginFrame();
    
    void OnKey(int key, bool down);
    void OnKeyRepeat(int key);
    void OnMouseButton(int button, bool down);
    void OnMouseMoved(double x, double y);
    void OnMouseScrolled(float xOffset, float yOffset);
    void OnFocusLost();
    
    bool IsKeyDown(int key) const;
    bool IsKeyPressed(int key) const;
    bool IsKeyReleased(int key) const;
    
    bool IsMouseButtonDown(int button) const;
    bool IsMouseButtonPressed(int button) const;
    bool IsMouseButtonReleased(int button) const;
    
    const glm::vec2& GetMousePosition() const { return m_MousePosition; }
    const glm::vec2& GetMouseDelta() const { return m_MouseDelta; }
    const glm::vec2& GetMouseScrollDelta() const { return m_MouseScrollDelta; }
    
    void SetCursorLocked(bool locked);
    bool IsCursorLocked() const { return m_CursorLocked; }
    
private:
    std::array<bool, KeyCapacity> m_Keys{};
    std::array<bool, KeyCapacity> m_KeysPressed{};
    std::array<bool, KeyCapacity> m_KeysReleased{};

    std::array<bool, MouseButtonCapacity> m_MouseButtons{};
    std::array<bool, MouseButtonCapacity> m_MouseButtonsPressed{};
    std::array<bool, MouseButtonCapacity> m_MouseButtonsReleased{};
    
    glm::vec2 m_MousePosition{ 0.0f };
    glm::vec2 m_MouseDelta{ 0.0f };
    glm::vec2 m_MouseScrollDelta{ 0.0f };
    
    bool m_CursorLocked = false;
    bool m_HasMousePosition = false;
};

}