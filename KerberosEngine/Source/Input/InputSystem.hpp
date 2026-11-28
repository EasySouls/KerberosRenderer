#pragma once

#include "KeyCodes.hpp"
#include "MouseButtonCodes.hpp"
#include "InputState.hpp"

#include "glm/glm.hpp"

namespace Kerberos {

class Input
{
public:
    static void BeginFrame();
    
    static bool IsKeyDown(KeyCode keycode);
    static bool IsKeyPressed(KeyCode keycode);
    static bool IsKeyReleased(KeyCode keycode);

    static bool IsMouseButtonDown(MouseButtonCode button);
    static bool IsMouseButtonPressed(MouseButtonCode button);
    static bool IsMouseButtonReleased(MouseButtonCode button);

    static glm::vec2 GetMousePosition();
    static glm::vec2 GetMouseDelta();
    static glm::vec2 GetMouseScrollDelta();
    static float GetMouseX();
    static float GetMouseY();

    static void SetCursorLocked(bool locked);
    static bool IsCursorLocked();

    // Called by Application's GLFW callbacks.
    static void OnKey(int key, bool down);
    static void OnKeyRepeat(int key);
    static void OnMouseButton(int button, bool down);
    static void OnMouseMoved(double x, double y);
    static void OnMouseScrolled(float xOffset, float yOffset);
    static void OnFocusLost();

	Input() = delete;
    
private:
    static InputState s_State;
};

}