#include "AudioSystem.hpp"

#include "Application.hpp"
#include "Scene/Scene.hpp"
#include "Scene/Components.hpp"
#include "Scene/Components/AudioComponents.hpp"

#include "Profiling/Profilers.hpp"

#include <algorithm>
#include <cmath>

namespace Kerberos {

namespace {

constexpr float kMinDt = 1.0e-4f;
constexpr float kMaxVelocity = 100.0f;
constexpr float kTeleportDistance = 5.0f;

glm::vec3 NormalizeOr(const glm::vec3& value, const glm::vec3& fallback)
{
    const float lengthSquared = glm::dot(value, value);
    if (lengthSquared <= 1.0e-8f)
        return fallback;
    return value / std::sqrt(lengthSquared);
}

glm::vec3 LimitVelocity(const glm::vec3& velocity)
{
    const float speedSquared = glm::dot(velocity, velocity);
    if (speedSquared <= kMaxVelocity * kMaxVelocity)
        return velocity;
    return velocity * (kMaxVelocity / std::sqrt(speedSquared));
}

glm::vec3 GetWorldPosition(const TransformComponent& transform)
{
    return glm::vec3(transform.WorldTransform[3]);
}

/// Cameras and listeners look down local -Z.
glm::vec3 GetListenerForward(const TransformComponent& transform)
{
    return NormalizeOr(-glm::vec3(transform.WorldTransform[2]), glm::vec3{ 0.0f, 0.0f, -1.0f });
}

glm::vec3 GetListenerUp(const TransformComponent& transform)
{
    return NormalizeOr(glm::vec3(transform.WorldTransform[1]), glm::vec3{ 0.0f, 1.0f, 0.0f });
}

/// Gameplay entities (characters, emitters) use local +Z as their forward axis.
glm::vec3 GetSourceForward(const TransformComponent& transform)
{
    return NormalizeOr(glm::vec3(transform.WorldTransform[2]), glm::vec3{ 0.0f, 0.0f, 1.0f });
}

AudioPlaySettings Build2DSettings(const AudioSource2DComponent& component)
{
    AudioPlaySettings settings;
    settings.Spatialized = false;
    settings.Loop = component.Loop;
    settings.Volume = std::max(0.0f, component.Volume);
    settings.Pitch = std::max(0.01f, component.Pitch);
    settings.Bus = component.Bus;
    return settings;
}

AudioPlaySettings Build3DSettings(const AudioSource3DComponent& component, const TransformComponent& transform)
{
    AudioPlaySettings settings;
    settings.Spatialized = true;
    settings.Loop = component.Loop;
    settings.Volume = std::max(0.0f, component.Volume);
    settings.Pitch = std::max(0.01f, component.Pitch);
    settings.Bus = component.Bus;

    settings.MinDistance = std::max(0.0f, component.MinDistance);
    settings.MaxDistance = std::max(settings.MinDistance, component.MaxDistance);
    settings.Rolloff = std::max(0.0f, component.Rolloff);
    settings.DopplerFactor = std::max(0.0f, component.DopplerFactor);
    settings.Attenuation = component.AttenuationModel;

    const float outerDegrees = std::clamp(component.OuterConeAngle, 0.0f, 360.0f);
    const float innerDegrees = std::clamp(component.InnerConeAngle, 0.0f, outerDegrees);
    settings.ConeInnerRadians = glm::radians(innerDegrees);
    settings.ConeOuterRadians = glm::radians(outerDegrees);
    settings.ConeOuterGain = std::clamp(component.OuterConeGain, 0.0f, 1.0f);

    settings.Position = GetWorldPosition(transform);
    settings.Direction = GetSourceForward(transform);
    return settings;
}
}

AudioSystem::AudioSystem(Scene& scene)
    : m_Scene(&scene)
{}

AudioSystem::~AudioSystem()
{
    StopAll();
}

AudioManager* AudioSystem::GetAudioManager()
{
    if (Application* app = Application::TryGet())
        return app->GetAudioManager();
    return nullptr;
}

void AudioSystem::Update(const Camera* fallbackCamera, const float ts, const bool isRunning)
{
    KBR_TRACY_FUNCTION();

    AudioManager* manager = GetAudioManager();
    if (!manager || !m_Scene)
        return;

    UpdateListener(fallbackCamera, ts, isRunning);

    std::erase_if(m_OneShotVoices,
                  [manager](const AudioVoiceID id)
                  {
                      return !manager->IsVoiceValid(id);
                  });

    for (const entt::entity entity : m_Scene->m_Registry.view<AudioSource2DComponent>())
    {
        auto [it, inserted] = m_Source2DStates.try_emplace(entity);
        UpdateSource2D(entity, it->second, isRunning);
    }

    for (const entt::entity entity : m_Scene->m_Registry.view<AudioSource3DComponent>())
    {
        auto [it, inserted] = m_Source3DStates.try_emplace(entity);
        UpdateSource3D(entity, it->second, isRunning, ts);
    }

    for (auto it = m_Source2DStates.begin(); it != m_Source2DStates.end();)
    {
        const bool stillPresent = m_Scene->m_Registry.valid(it->first)
                                  && m_Scene->m_Registry.all_of<AudioSource2DComponent>(it->first);
        if (!stillPresent)
        {
            StopStateVoice(it->second);
            it = m_Source2DStates.erase(it);
        }
        else
        {
            ++it;
        }
    }

    for (auto it = m_Source3DStates.begin(); it != m_Source3DStates.end();)
    {
        const bool stillPresent = m_Scene->m_Registry.valid(it->first)
                                  && m_Scene->m_Registry.all_of<AudioSource3DComponent>(it->first);
        if (!stillPresent)
        {
            StopStateVoice(it->second);
            it = m_Source3DStates.erase(it);
        }
        else
        {
            ++it;
        }
    }

    manager->Update();
}

void AudioSystem::StopAll()
{
    AudioManager* manager = GetAudioManager();

    for (auto& [entity, state] : m_Source2DStates)
    {
        StopStateVoice(state);
        if (m_Scene && m_Scene->m_Registry.valid(entity))
        {
            if (auto* component = m_Scene->m_Registry.try_get<AudioSource2DComponent>(entity))
                component->IsPlaying = false;
        }
    }

    for (auto& [entity, state] : m_Source3DStates)
    {
        StopStateVoice(state);
        if (m_Scene && m_Scene->m_Registry.valid(entity))
        {
            if (auto* component = m_Scene->m_Registry.try_get<AudioSource3DComponent>(entity))
                component->IsPlaying = false;
        }
    }

    if (manager)
    {
        for (const AudioVoiceID voice : m_OneShotVoices)
        {
            if (manager->IsVoiceValid(voice))
                manager->Stop(voice);
        }
    }
    m_OneShotVoices.clear();
    m_HasLastListenerPosition = false;
}

AudioVoiceID AudioSystem::Play2D(const entt::entity entity)
{
    const AudioManager* manager = GetAudioManager();
    if (!manager || !m_Scene || !m_Scene->m_Registry.valid(entity))
        return InvalidAudioVoiceID;

    if (const auto* component = m_Scene->m_Registry.try_get<AudioSource2DComponent>(entity);
        !component || !component->SoundAsset)
        return InvalidAudioVoiceID;

    SourceState& state = m_Source2DStates[entity];
    state.AutoStartConsumed = true;
    return StartVoice2D(entity, state);
}

AudioVoiceID AudioSystem::Play3D(const entt::entity entity)
{
    const AudioManager* manager = GetAudioManager();
    if (!manager || !m_Scene || !m_Scene->m_Registry.valid(entity))
        return InvalidAudioVoiceID;

    if (const auto* component = m_Scene->m_Registry.try_get<AudioSource3DComponent>(entity);
        !component || !component->SoundAsset)
        return InvalidAudioVoiceID;

    SourceState& state = m_Source3DStates[entity];
    state.AutoStartConsumed = true;
    return StartVoice3D(entity, state);
}

void AudioSystem::Stop2D(const entt::entity entity)
{
    if (!m_Scene)
        return;

    if (const auto it = m_Source2DStates.find(entity); it != m_Source2DStates.end())
        StopStateVoice(it->second);

    if (auto* component = m_Scene->m_Registry.try_get<AudioSource2DComponent>(entity))
        component->IsPlaying = false;
}

void AudioSystem::Stop3D(const entt::entity entity)
{
    if (!m_Scene)
        return;

    if (const auto it = m_Source3DStates.find(entity); it != m_Source3DStates.end())
        StopStateVoice(it->second);

    if (auto* component = m_Scene->m_Registry.try_get<AudioSource3DComponent>(entity))
        component->IsPlaying = false;
}

bool AudioSystem::IsPlaying2D(const entt::entity entity) const
{
    if (!m_Scene)
        return false;
    const auto* component = m_Scene->m_Registry.try_get<AudioSource2DComponent>(entity);
    return component && component->IsPlaying;
}

bool AudioSystem::IsPlaying3D(const entt::entity entity) const
{
    if (!m_Scene)
        return false;
    const auto* component = m_Scene->m_Registry.try_get<AudioSource3DComponent>(entity);
    return component && component->IsPlaying;
}

AudioVoiceID AudioSystem::PlayOneShot2D(const Ref<Sound>& sound, const float volume, const float pitch)
{
    AudioManager* manager = GetAudioManager();
    if (!manager || !sound)
        return InvalidAudioVoiceID;

    AudioPlaySettings settings;
    settings.Spatialized = false;
    settings.Bus = AudioBus::Sfx;
    settings.Volume = std::max(0.0f, volume);
    settings.Pitch = std::max(0.01f, pitch);

    const AudioVoiceID voice = manager->Play(sound, settings);
    if (voice != InvalidAudioVoiceID)
        m_OneShotVoices.push_back(voice);
    return voice;
}

AudioVoiceID AudioSystem::PlayOneShot3D(const Ref<Sound>& sound,
                                        const glm::vec3& position,
                                        const float volume,
                                        const float pitch)
{
    AudioManager* manager = GetAudioManager();
    if (!manager || !sound)
        return InvalidAudioVoiceID;

    AudioPlaySettings settings;
    settings.Spatialized = true;
    settings.Bus = AudioBus::Sfx;
    settings.Volume = std::max(0.0f, volume);
    settings.Pitch = std::max(0.01f, pitch);
    settings.Position = position;

    const AudioVoiceID voice = manager->Play(sound, settings);
    if (voice != InvalidAudioVoiceID)
        m_OneShotVoices.push_back(voice);
    return voice;
}

void AudioSystem::StopVoice(const AudioVoiceID voice)
{
    AudioManager* manager = GetAudioManager();
    if (manager && manager->IsVoiceValid(voice))
        manager->Stop(voice);
    std::erase(m_OneShotVoices, voice);
}

void AudioSystem::OnEntityDestroyed(const entt::entity entity)
{
    if (const auto it = m_Source2DStates.find(entity); it != m_Source2DStates.end())
    {
        StopStateVoice(it->second);
        m_Source2DStates.erase(it);
    }

    if (const auto it = m_Source3DStates.find(entity); it != m_Source3DStates.end())
    {
        StopStateVoice(it->second);
        m_Source3DStates.erase(it);
    }
}

void AudioSystem::StopStateVoice(SourceState& state)
{
    AudioManager* manager = GetAudioManager();
    if (manager && state.Voice != InvalidAudioVoiceID && manager->IsVoiceValid(state.Voice))
        manager->Stop(state.Voice);
    state.Voice = InvalidAudioVoiceID;
    state.HasLastPosition = false;
}

AudioVoiceID AudioSystem::StartVoice2D(const entt::entity entity, SourceState& state) const
{
    AudioManager* manager = GetAudioManager();
    if (!manager || !m_Scene)
        return InvalidAudioVoiceID;

    auto* component = m_Scene->m_Registry.try_get<AudioSource2DComponent>(entity);
    if (!component || !component->SoundAsset)
    {
        StopStateVoice(state);
        if (component)
            component->IsPlaying = false;
        return InvalidAudioVoiceID;
    }

    StopStateVoice(state);

    const AudioPlaySettings settings = Build2DSettings(*component);
    const AudioVoiceID voice = manager->Play(component->SoundAsset, settings);

    state.Voice = voice;
    state.BoundAsset = component->SoundAsset->GetHandle();
    state.LastVolume = settings.Volume;
    state.LastPitch = settings.Pitch;
    state.LastLoop = settings.Loop;
    component->IsPlaying = voice != InvalidAudioVoiceID;
    return voice;
}

AudioVoiceID AudioSystem::StartVoice3D(const entt::entity entity, SourceState& state) const
{
    AudioManager* manager = GetAudioManager();
    if (!manager || !m_Scene)
        return InvalidAudioVoiceID;

    auto* component = m_Scene->m_Registry.try_get<AudioSource3DComponent>(entity);
    if (!component || !component->SoundAsset)
    {
        StopStateVoice(state);
        if (component)
            component->IsPlaying = false;
        return InvalidAudioVoiceID;
    }

    const auto* transform = m_Scene->m_Registry.try_get<TransformComponent>(entity);
    if (!transform)
    {
        StopStateVoice(state);
        component->IsPlaying = false;
        return InvalidAudioVoiceID;
    }

    StopStateVoice(state);

    const AudioPlaySettings settings = Build3DSettings(*component, *transform);
    const AudioVoiceID voice = manager->Play(component->SoundAsset, settings);

    state.Voice = voice;
    state.BoundAsset = component->SoundAsset->GetHandle();
    state.LastPosition = settings.Position;
    state.HasLastPosition = true;
    state.LastVolume = settings.Volume;
    state.LastPitch = settings.Pitch;
    state.LastLoop = settings.Loop;
    component->IsPlaying = voice != InvalidAudioVoiceID;
    return voice;
}

void AudioSystem::UpdateSource2D(const entt::entity entity, SourceState& state, const bool isRunning) const
{
    AudioManager* manager = GetAudioManager();
    if (!manager || !m_Scene)
        return;

    auto* component = m_Scene->m_Registry.try_get<AudioSource2DComponent>(entity);
    if (!component)
        return;

    const UUID asset = component->SoundAsset ? component->SoundAsset->GetHandle() : UUID::Invalid();
    if (state.BoundAsset != asset)
    {
        StopStateVoice(state);
        state.BoundAsset = asset;
        component->IsPlaying = false;
    }

    if (!state.AutoStartConsumed)
    {
        if (!(isRunning && component->PlayOnStart))
        {
            state.AutoStartConsumed = true;
        }
        else if (component->SoundAsset)
        {
            state.AutoStartConsumed = true;
            StartVoice2D(entity, state);
        }
    }

    if (!component->SoundAsset)
    {
        StopStateVoice(state);
        component->IsPlaying = false;
        return;
    }

    if (!manager->IsVoiceValid(state.Voice))
    {
        state.Voice = InvalidAudioVoiceID;
        component->IsPlaying = false;
        return;
    }

    if (component->Volume != state.LastVolume)
    {
        state.LastVolume = std::max(0.0f, component->Volume);
        manager->SetVoiceVolume(state.Voice, state.LastVolume);
    }
    if (component->Pitch != state.LastPitch)
    {
        state.LastPitch = std::max(0.01f, component->Pitch);
        manager->SetVoicePitch(state.Voice, state.LastPitch);
    }
    if (component->Loop != state.LastLoop)
    {
        state.LastLoop = component->Loop;
        manager->SetVoiceLooping(state.Voice, state.LastLoop);
    }

    component->IsPlaying = manager->IsVoicePlaying(state.Voice);
}

void AudioSystem::UpdateSource3D(const entt::entity entity, SourceState& state, const bool isRunning, const float ts) const
{
    AudioManager* manager = GetAudioManager();
    if (!manager || !m_Scene)
        return;

    auto* component = m_Scene->m_Registry.try_get<AudioSource3DComponent>(entity);
    if (!component)
        return;

    const UUID asset = component->SoundAsset ? component->SoundAsset->GetHandle() : UUID::Invalid();
    if (state.BoundAsset != asset)
    {
        StopStateVoice(state);
        state.BoundAsset = asset;
        component->IsPlaying = false;
    }

    if (!state.AutoStartConsumed)
    {
        if (!(isRunning && component->PlayOnStart))
        {
            state.AutoStartConsumed = true;
        }
        else if (component->SoundAsset)
        {
            state.AutoStartConsumed = true;
            StartVoice3D(entity, state);
        }
    }

    if (!component->SoundAsset)
    {
        StopStateVoice(state);
        component->IsPlaying = false;
        return;
    }

    if (!manager->IsVoiceValid(state.Voice))
    {
        state.Voice = InvalidAudioVoiceID;
        state.HasLastPosition = false;
        component->IsPlaying = false;
        return;
    }

    if (const auto* transform = m_Scene->m_Registry.try_get<TransformComponent>(entity))
    {
        const glm::vec3 position = GetWorldPosition(*transform);
        glm::vec3 velocity{ 0.0f };

        if (state.HasLastPosition && ts > kMinDt)
        {
            const glm::vec3 delta = position - state.LastPosition;
            if (glm::dot(delta, delta) <= kTeleportDistance * kTeleportDistance)
                velocity = LimitVelocity(delta / std::max(ts, kMinDt));
        }

        state.LastPosition = position;
        state.HasLastPosition = true;

        manager->SetVoicePosition(state.Voice, position);
        manager->SetVoiceVelocity(state.Voice, velocity);
        manager->SetVoiceDirection(state.Voice, GetSourceForward(*transform));
    }

    if (component->Volume != state.LastVolume)
    {
        state.LastVolume = std::max(0.0f, component->Volume);
        manager->SetVoiceVolume(state.Voice, state.LastVolume);
    }
    if (component->Pitch != state.LastPitch)
    {
        state.LastPitch = std::max(0.01f, component->Pitch);
        manager->SetVoicePitch(state.Voice, state.LastPitch);
    }
    if (component->Loop != state.LastLoop)
    {
        state.LastLoop = component->Loop;
        manager->SetVoiceLooping(state.Voice, state.LastLoop);
    }

    component->IsPlaying = manager->IsVoicePlaying(state.Voice);
}

void AudioSystem::UpdateListener(const Camera* fallbackCamera, const float ts, const bool isRunning)
{
    AudioManager* manager = GetAudioManager();
    if (!manager || !m_Scene)
        return;

    AudioListenerState listener{};
    bool hasListener = false;

    // 1. Explicit listener component (takes precedence everywhere).
    const auto listenerView = m_Scene->m_Registry.view<AudioListenerComponent, TransformComponent>();
    for (const entt::entity entity : listenerView)
    {
        const auto& transform = listenerView.get<TransformComponent>(entity);
        const auto& component = listenerView.get<AudioListenerComponent>(entity);
        listener.Position = GetWorldPosition(transform);
        listener.Forward = GetListenerForward(transform);
        listener.Up = GetListenerUp(transform);
        listener.Volume = std::max(0.0f, component.Volume);
        hasListener = true;
        break;
    }

    // 2. In editor/simulation, the editor camera is the natural observer.
    if (!hasListener && !isRunning && fallbackCamera)
    {
        listener.Position = fallbackCamera->GetPosition();
        listener.Forward = NormalizeOr(fallbackCamera->GetForward(), glm::vec3{ 0.0f, 0.0f, -1.0f });
        listener.Up = NormalizeOr(fallbackCamera->GetUp(), glm::vec3{ 0.0f, 1.0f, 0.0f });
        listener.Volume = 1.0f;
        hasListener = true;
    }

    // 3. Primary scene camera (normally the runtime listener).
    if (!hasListener)
    {
        const auto cameraView = m_Scene->m_Registry.view<CameraComponent, TransformComponent>();
        for (const entt::entity entity : cameraView)
        {
            const auto& camera = cameraView.get<CameraComponent>(entity);
            if (!camera.IsPrimary)
                continue;

            const auto& transform = cameraView.get<TransformComponent>(entity);
            listener.Position = GetWorldPosition(transform);
            listener.Forward = GetListenerForward(transform);
            listener.Up = GetListenerUp(transform);
            listener.Volume = 1.0f;
            hasListener = true;
            break;
        }
    }

    // 4. Fallback camera if the scene has no primary camera yet.
    if (!hasListener && fallbackCamera)
    {
        listener.Position = fallbackCamera->GetPosition();
        listener.Forward = NormalizeOr(fallbackCamera->GetForward(), glm::vec3{ 0.0f, 0.0f, -1.0f });
        listener.Up = NormalizeOr(fallbackCamera->GetUp(), glm::vec3{ 0.0f, 1.0f, 0.0f });
        listener.Volume = 1.0f;
        hasListener = true;
    }

    if (hasListener && m_HasLastListenerPosition && ts > kMinDt)
    {
        const glm::vec3 delta = listener.Position - m_LastListenerPosition;
        if (glm::dot(delta, delta) <= kTeleportDistance * kTeleportDistance)
            listener.Velocity = LimitVelocity(delta / std::max(ts, kMinDt));
    }

    m_LastListenerPosition = listener.Position;
    m_HasLastListenerPosition = true;

    manager->SetListener(listener);
}

}