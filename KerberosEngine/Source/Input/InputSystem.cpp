#include "kbrpch.hpp"
#include "InputSystem.hpp"

#include "../Application.hpp"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

namespace Kerberos {

InputState Input::s_State{};

void Input::BeginFrame() { s_State.BeginFrame(); }

bool Input::IsKeyDown(const KeyCode keycode)
{
    return s_State.IsKeyDown(keycode);
}

bool Input::IsKeyPressed(const KeyCode keycode)
{
    return s_State.IsKeyPressed(keycode);
}

bool Input::IsKeyReleased(const KeyCode keycode)
{
    return s_State.IsKeyReleased(keycode);
}

bool Input::IsMouseButtonDown(const MouseButtonCode button)
{
    return s_State.IsMouseButtonDown(button);
}

bool Input::IsMouseButtonPressed(const MouseButtonCode button) 
{ 
    return s_State.IsMouseButtonPressed(button); 
}

bool Input::IsMouseButtonReleased(const MouseButtonCode button) 
{ 
    return s_State.IsMouseButtonReleased(button); 
}

glm::vec2 Input::GetMousePosition()
{
    return s_State.GetMousePosition();
}

glm::vec2 Input::GetMouseDelta()
{
    return s_State.GetMouseDelta();
}

glm::vec2 Input::GetMouseScrollDelta()
{
    return s_State.GetMouseScrollDelta();
}

float Input::GetMouseX()
{
    const auto pos = GetMousePosition();
    return pos.x;
}

float Input::GetMouseY()
{
    const auto pos = GetMousePosition();
    return pos.y;
}

void Input::SetCursorLocked(const bool locked)
{
    if (GLFWwindow* window = Application::Get().GetWindow())
    {
        glfwSetInputMode(window, GLFW_CURSOR,
                         locked ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
    }

    s_State.SetCursorLocked(locked);
}

bool Input::IsCursorLocked()
{
    return s_State.IsCursorLocked();
}

void Input::OnKey(const int key, const bool down)
{
    s_State.OnKey(key, down);
}

void Input::OnKeyRepeat(const int key)
{
    s_State.OnKeyRepeat(key);
}

void Input::OnMouseButton(const int button, const bool down)
{
    s_State.OnMouseButton(button, down);
}

void Input::OnMouseMoved(const double x, const double y)
{
    s_State.OnMouseMoved(x, y);
}

void Input::OnMouseScrolled(const float xOffset, const float yOffset)
{
    s_State.OnMouseScrolled(xOffset, yOffset);
}

void Input::OnFocusLost()
{
    s_State.OnFocusLost();
}

}
