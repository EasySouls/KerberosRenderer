#pragma once

#include "Audio/AudioManager.hpp"
#include "Core/Core.hpp"

#include <entt/single_include/entt/entt.hpp>
#include <glm/glm.hpp>

#include <unordered_map>
#include <vector>

namespace Kerberos {

class Scene;
class Camera;

/// Scene-side audio bridge.
/// AudioManager is owned by Application and outlives scenes.
/// AudioSystem binds playing voices to entities and feeds the backend
/// listener/source transforms and one-shot playback requests.
class AudioSystem
{
public:
    explicit AudioSystem(Scene& scene);

    ~AudioSystem();

    AudioSystem(const AudioSystem&) = delete;
    AudioSystem(AudioSystem&&) = delete;
    AudioSystem& operator=(const AudioSystem&) = delete;
    AudioSystem& operator=(AudioSystem&&) = delete;

    /// Updates the listener and all active source voices, auto-starts sources
    /// marked PlayOnStart when isRunning is true, and reaps finished voices.
    void Update(const Camera* fallbackCamera, float ts, bool isRunning);

    /// Stops every voice owned by this scene. States are kept so PlayOnStart is
    /// not re-triggered if Update runs again on the same scene.
    void StopAll();

    AudioVoiceID Play2D(entt::entity entity);

    AudioVoiceID Play3D(entt::entity entity);

    void Stop2D(entt::entity entity);

    void Stop3D(entt::entity entity);

    bool IsPlaying2D(entt::entity entity) const;

    bool IsPlaying3D(entt::entity entity) const;

    /// Fire-and-forget voices created by scripts (Audio.Play / Audio.Play3D).
    AudioVoiceID PlayOneShot2D(const Ref<Sound>& sound, float volume, float pitch);

    AudioVoiceID PlayOneShot3D(const Ref<Sound>& sound, const glm::vec3& position, float volume, float pitch);

    void StopVoice(AudioVoiceID voice);

    void OnEntityDestroyed(entt::entity entity);

private:
    struct SourceState
    {
        AudioVoiceID Voice = InvalidAudioVoiceID;
        bool AutoStartConsumed = false;
        UUID BoundAsset = UUID::Invalid();
        bool HasLastPosition = false;
        glm::vec3 LastPosition{ 0.0f };
        float LastVolume = -1.0f;
        float LastPitch = -1.0f;
        bool LastLoop = false;
    };

    static AudioManager* GetAudioManager();

    AudioVoiceID StartVoice2D(entt::entity entity, SourceState& state) const;

    AudioVoiceID StartVoice3D(entt::entity entity, SourceState& state) const;

    void UpdateSource2D(entt::entity entity, SourceState& state, bool isRunning) const;

    void UpdateSource3D(entt::entity entity, SourceState& state, bool isRunning, float ts) const;

    void UpdateListener(const Camera* fallbackCamera, float ts, bool isRunning);

    static void StopStateVoice(SourceState& state);

private:
    Scene* m_Scene = nullptr;

    std::unordered_map<entt::entity, SourceState> m_Source2DStates;
    std::unordered_map<entt::entity, SourceState> m_Source3DStates;
    std::vector<AudioVoiceID> m_OneShotVoices;

    bool m_HasLastListenerPosition = false;
    glm::vec3 m_LastListenerPosition{ 0.0f };
};

}