#include "InputState.hpp"

namespace Kerberos {

void InputState::BeginFrame()
{
    m_KeysPressed.fill(false);
    m_KeysReleased.fill(false);
    m_MouseButtonsPressed.fill(false);
    m_MouseButtonsReleased.fill(false);
    m_MouseDelta = glm::vec2(0.0f);
    m_MouseScrollDelta = glm::vec2(0.0f);
}

void InputState::OnKey(const int key, const bool down)
{
    if (key < 0 || key >= static_cast<int>(KeyCapacity))
        return;

    const auto index = static_cast<std::size_t>(key);
    if (down && !m_Keys[index])
        m_KeysPressed[index] = true;
    else if (!down && m_Keys[index])
        m_KeysReleased[index] = true;

    m_Keys[index] = down;
}

void InputState::OnKeyRepeat(const int key)
{
    if (key < 0 || key >= static_cast<int>(KeyCapacity))
        return;

    m_Keys[static_cast<std::size_t>(key)] = true;
}

void InputState::OnMouseButton(const int button, const bool down)
{
    if (button < 0 || button >= static_cast<int>(MouseButtonCapacity))
        return;
    
    const auto index = static_cast<std::size_t>(button);
    if (down && !m_MouseButtons[index])
        m_MouseButtonsPressed[index] = true;
    else if (!down && m_MouseButtons[index])
        m_MouseButtonsReleased[index] = true;
    
    m_MouseButtons[index] = down;
}

void InputState::OnMouseMoved(const double x, const double y)
{
    const glm::vec2 position{ x, y };

    if (!m_HasMousePosition)
    {
        m_HasMousePosition = true;
    }
    else
    {
        m_MouseDelta += position - m_MousePosition;
    }

    m_MousePosition = position;
}

void InputState::OnMouseScrolled(const float xOffset, const float yOffset)
{
    m_MouseScrollDelta += glm::vec2{ xOffset, yOffset };
}

void InputState::OnFocusLost()
{
    m_Keys.fill(false);
    m_KeysPressed.fill(false);
    m_KeysReleased.fill(false);
    m_MouseButtons.fill(false);
    m_MouseButtonsPressed.fill(false);
    m_MouseButtonsReleased.fill(false);
    m_MouseDelta = glm::vec2(0.0f);
    m_MouseScrollDelta = glm::vec2(0.0f);
    m_HasMousePosition = false;
}

bool InputState::IsKeyDown(const int key) const
{
    if (key < 0 || key >= static_cast<int>(KeyCapacity))
        return false;

    return m_Keys[static_cast<std::size_t>(key)];
}

bool InputState::IsKeyPressed(const int key) const
{
    if (key < 0 || key >= static_cast<int>(KeyCapacity))
        return false;

    return m_KeysPressed[static_cast<std::size_t>(key)];
}

bool InputState::IsKeyReleased(const int key) const
{
    if (key < 0 || key >= static_cast<int>(KeyCapacity))
        return false;

    return m_KeysReleased[static_cast<std::size_t>(key)];
}

bool InputState::IsMouseButtonDown(const int button) const
{
    if (button < 0 || button >= static_cast<int>(MouseButtonCapacity))
        return false;

    return m_MouseButtons[static_cast<std::size_t>(button)];
}

bool InputState::IsMouseButtonPressed(int button) const
{
    if (button < 0 || button >= static_cast<int>(MouseButtonCapacity))
        return false;

    return m_MouseButtonsPressed[static_cast<std::size_t>(button)];
}

bool InputState::IsMouseButtonReleased(const int button) const
{
    if (button < 0 || button >= static_cast<int>(MouseButtonCapacity))
        return false;

    return m_MouseButtonsReleased[static_cast<std::size_t>(button)];
}

void InputState::SetCursorLocked(const bool locked)
{
    if (m_CursorLocked == locked)
        return;

    m_CursorLocked = locked;
    m_MouseDelta = glm::vec2(0.0f);
    m_HasMousePosition = false; // Discard the first delta after the mode change
}

}