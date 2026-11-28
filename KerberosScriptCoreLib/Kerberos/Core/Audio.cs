namespace Kerberos.Core;

/// <summary>
/// One-shot audio playback for gameplay scripts.
/// </summary>
public static class Audio
{
    /// <summary>
    /// Plays a sound asset. An empty or invalid <see cref="SoundRef"/> is ignored.
    /// </summary>
    public static void Play(SoundRef sound, float volume = 1.0f)
    {
        InternalCalls.Audio_PlaySound(sound.Handle, volume);
    }
}
