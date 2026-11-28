namespace Kerberos.Core;

/// <summary>
/// Runtime scene/game flow control.
/// </summary>
public static class Game
{
    /// <summary>
    /// Pauses or resumes the active runtime scene as a gameplay pause. While
    /// paused, normal <c>OnUpdate</c>, AI, physics, and animation playback
    /// stop, but <c>OnPauseUpdate</c> keeps running so pause menus stay
    /// responsive. This is separate from the editor's debug pause (the
    /// viewport toolbar), which gameplay code cannot read or change.
    /// </summary>
    public static bool Paused
    {
        get => InternalCalls.Game_IsPaused();
        set => InternalCalls.Game_SetPaused(value);
    }
}

