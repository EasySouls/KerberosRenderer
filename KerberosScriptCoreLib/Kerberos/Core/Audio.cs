namespace Kerberos.Core;

/// <summary>
/// Fire-and-forget audio playback for gameplay scripts. Each call creates an
/// independent voice. The same sound asset can be played any number of times.
/// </summary>
public static class Audio
{
    /// <summary>
    /// Plays a sound asset non-positionally (2D). Returns a voice handle that can
    /// be passed to <see cref="Stop"/>, or 0 when the sound could not be played.
    /// An empty or invalid <see cref="SoundRef"/> is ignored.
    /// </summary>
    public static ulong Play(SoundRef sound, float volume = 1.0f, float pitch = 1.0f)
        => InternalCalls.Audio_PlaySound(sound.Handle, volume, pitch);

    /// <summary>
    /// Plays a sound asset non-positionally (2D). Alias for <see cref="Play"/>.
    /// </summary>
    public static ulong Play2D(SoundRef sound, float volume = 1.0f, float pitch = 1.0f)
        => InternalCalls.Audio_PlaySound(sound.Handle, volume, pitch);

    /// <summary>
    /// Plays a positional (3D) one-shot at a world-space position. The listener
    /// and camera/listener components handle panning and distance attenuation.
    /// Returns a voice handle that can be passed to <see cref="Stop"/>, or 0.
    /// </summary>
    public static ulong Play3D(SoundRef sound, Vector3 position, float volume = 1.0f, float pitch = 1.0f)
        => InternalCalls.Audio_PlaySound3D(sound.Handle, position.X, position.Y, position.Z, volume, pitch);

    /// <summary>
    /// Stops a voice created by <see cref="Play"/>, <see cref="Play2D"/> or
    /// <see cref="Play3D"/>. Unknown or already finished handles are ignored.
    /// </summary>
    public static void Stop(ulong voiceHandle)
        => InternalCalls.Audio_StopSound(voiceHandle);
}
