namespace Kerberos.Core;

/// <summary>
/// Frame-local keyboard and mouse state.
/// </summary>
public static class Input
{
    /// <summary>True while the key is held.</summary>
    public static bool IsKeyDown(KeyCode keycode)
    {
        return InternalCalls.Input_IsKeyDown(keycode);
    }
    
    /// <summary>True only during the frame the key was pressed.</summary>
    public static bool IsKeyPressed(KeyCode keycode)
    {
        return InternalCalls.Input_IsKeyPressed(keycode);
    }
    
    /// <summary>True only during the frame the key was released.</summary>
    public static bool IsKeyReleased(KeyCode keycode)
    {
        return InternalCalls.Input_IsKeyReleased(keycode);
    }
    
    /// <summary>True while the mouse button is held.</summary>
    public static bool IsMouseButtonDown(MouseButton button)
    {
        return InternalCalls.Input_IsMouseButtonDown(button);
    }
    
    /// <summary>True only during the frame the mouse button was pressed.</summary>
    public static bool IsMouseButtonPressed(MouseButton button)
    {
        return InternalCalls.Input_IsMouseButtonPressed(button);
    }
    
    /// <summary>True only during the frame the mouse button was released.</summary>
    public static bool IsMouseButtonReleased(MouseButton button)
    {
        return InternalCalls.Input_IsMouseButtonReleased(button);
    }

    /// <summary>Latest cursor position in window pixels.</summary>
    public static Vector2 MousePosition
    {
        get => InternalCalls.Input_GetMousePosition();
    }
    
    /// <summary>Cursor movement in window pixels since the previous frame.</summary>
    public static Vector2 MouseDelta
    {
        get => InternalCalls.Input_GetMouseDelta();
    }
    
    /// <summary>Mouse wheel movement accumulated this frame.</summary>
    public static Vector2 MouseScrollDelta
    {
        get => InternalCalls.Input_GetMouseScrollDelta();
    }
    
    /// <summary>Locks and hides the cursor for mouse look.</summary>
    public static bool CursorLocked
    {
        get => InternalCalls.Input_IsCursorLocked();
        set => InternalCalls.Input_SetCursorLocked(value);
    }
}