#include "MiniaudioAudioManager.hpp"

#include "Profiling/Profilers.hpp"

#include <algorithm>
#include <cmath>
#include <ranges>

import Kerberos;

namespace Kerberos {

namespace {

ma_attenuation_model ToMiniaudioAttenuation(const AudioAttenuation attenuation)
{
    switch (attenuation)
    {
    case AudioAttenuation::None:
        return ma_attenuation_model_none;
    case AudioAttenuation::Inverse:
        return ma_attenuation_model_inverse;
    case AudioAttenuation::Linear:
        return ma_attenuation_model_linear;
    case AudioAttenuation::Exponential:
        return ma_attenuation_model_exponential;
    }
    return ma_attenuation_model_inverse;
}

glm::vec3 NormalizeOr(const glm::vec3& value, const glm::vec3& fallback)
{
    const float lengthSquared = glm::dot(value, value);
    if (lengthSquared <= 1.0e-8f)
        return fallback;
    return value / std::sqrt(lengthSquared);
}

void ConfigureSpatialVoice(ma_sound& sound, const AudioPlaySettings& settings)
{
    const float maxDistance = std::max(0.0f, settings.MaxDistance);
    const float minDistance = std::clamp(settings.MinDistance, 0.0f, maxDistance);
    const float rolloff = std::max(0.0f, settings.Rolloff);
    const float outerCone = std::clamp(settings.ConeOuterRadians, 0.0f, glm::two_pi<float>());
    const float innerCone = std::clamp(settings.ConeInnerRadians, 0.0f, outerCone);
    const float outerGain = std::clamp(settings.ConeOuterGain, 0.0f, 1.0f);
    const glm::vec3 direction = NormalizeOr(settings.Direction, glm::vec3{ 0.0f, 0.0f, -1.0f });

    ma_sound_set_attenuation_model(&sound, ToMiniaudioAttenuation(settings.Attenuation));
    ma_sound_set_positioning(&sound, ma_positioning_absolute);
    ma_sound_set_rolloff(&sound, rolloff);
    ma_sound_set_min_distance(&sound, minDistance);
    ma_sound_set_max_distance(&sound, maxDistance);
    ma_sound_set_cone(&sound, innerCone, outerCone, outerGain);
    ma_sound_set_doppler_factor(&sound, std::max(0.0f, settings.DopplerFactor));

    ma_sound_set_position(&sound, settings.Position.x, settings.Position.y, settings.Position.z);
    ma_sound_set_velocity(&sound, 0.0f, 0.0f, 0.0f);
    ma_sound_set_direction(&sound, direction.x, direction.y, direction.z);
}

}

MiniaudioAudioManager::MiniaudioVoice::~MiniaudioVoice()
{
    if (Initialized)
    {
        ma_sound_stop(&Sound);
        ma_sound_uninit(&Sound);
        Initialized = false;
    }
}

MiniaudioAudioManager::~MiniaudioAudioManager()
{
    Shutdown();
}

void MiniaudioAudioManager::Init()
{
    KBR_TRACY_FUNCTION();

    if (m_EngineInitialized)
        return;

    if (ma_engine_init(nullptr, &m_Engine) != MA_SUCCESS)
    {
        Log::CoreError("Failed to initialize miniaudio engine");
        throw std::runtime_error("Failed to initialize miniaudio engine");
    }
    m_EngineInitialized = true;

    const auto initGroup = [this](ma_sound_group& group, const char* name, bool& flag)
    {
        if (const ma_result result = ma_sound_group_init(&m_Engine, 0, nullptr, &group);
            result != MA_SUCCESS)
        {
            Log::CoreError("Failed to initialize miniaudio group '{}': {}", name, static_cast<int>(result));
            throw std::runtime_error("Failed to initialize miniaudio sound group");
        }
        flag = true;
    };

    try
    {
        initGroup(m_SfxGroup, "Sfx", m_SfxGroupInitialized);
        initGroup(m_MusicGroup, "Music", m_MusicGroupInitialized);
        initGroup(m_UiGroup, "Ui", m_UiGroupInitialized);
    }
    catch (...)
    {
        Shutdown();
        throw;
    }

    Log::CoreInfo("MiniaudioAudioManager initialized successfully.");
}

void MiniaudioAudioManager::Update()
{
    KBR_TRACY_FUNCTION();

    for (auto it = m_ActiveVoices.begin(); it != m_ActiveVoices.end();)
    {
        const MiniaudioVoice& voice = *it->second;
        if (voice.Initialized && ma_sound_at_end(&voice.Sound))
            it = m_ActiveVoices.erase(it);
        else
            ++it;
    }
}

void MiniaudioAudioManager::Shutdown()
{
    KBR_TRACY_FUNCTION();

    m_ActiveVoices.clear();

    if (m_UiGroupInitialized)
    {
        ma_sound_group_uninit(&m_UiGroup);
        m_UiGroupInitialized = false;
    }
    if (m_MusicGroupInitialized)
    {
        ma_sound_group_uninit(&m_MusicGroup);
        m_MusicGroupInitialized = false;
    }
    if (m_SfxGroupInitialized)
    {
        ma_sound_group_uninit(&m_SfxGroup);
        m_SfxGroupInitialized = false;
    }

    if (m_EngineInitialized)
    {
        ma_engine_uninit(&m_Engine);
        m_EngineInitialized = false;
    }
}

Ref<Sound> MiniaudioAudioManager::Load(const std::filesystem::path& filepath)
{
    KBR_TRACY_FUNCTION();

    const std::string soundName = filepath.stem().string();
    return CreateRef<Sound>(soundName, filepath);
}

AudioVoiceID MiniaudioAudioManager::Play(const Ref<Sound>& sound, const AudioPlaySettings& settings)
{
    KBR_TRACY_FUNCTION();

    if (!m_EngineInitialized || !sound)
        return InvalidAudioVoiceID;

    auto voice = std::make_unique<MiniaudioVoice>();

    ma_uint32 flags = settings.Stream ? MA_SOUND_FLAG_STREAM : MA_SOUND_FLAG_DECODE;
    if (!settings.Spatialized)
        flags |= MA_SOUND_FLAG_NO_SPATIALIZATION;

    const std::string filepath = sound->GetFilepath().string();
    const ma_result initResult = ma_sound_init_from_file(&m_Engine,
                                                         filepath.c_str(),
                                                         flags,
                                                         GetGroup(settings.Bus),
                                                         nullptr,
                                                         &voice->Sound);
    if (initResult != MA_SUCCESS)
    {
        Log::CoreError("Failed to initialize miniaudio sound '{}': {}", filepath, static_cast<int>(initResult));
        return InvalidAudioVoiceID;
    }

    voice->Initialized = true;
    voice->AssetID = sound->GetHandle();
    voice->Spatialized = settings.Spatialized;
    voice->Looping = settings.Loop;

    ma_sound_set_spatialization_enabled(&voice->Sound, settings.Spatialized ? MA_TRUE : MA_FALSE);
    if (settings.Spatialized)
        ConfigureSpatialVoice(voice->Sound, settings);

    ma_sound_set_volume(&voice->Sound, std::max(0.0f, settings.Volume));
    ma_sound_set_pitch(&voice->Sound, std::max(0.01f, settings.Pitch));
    ma_sound_set_looping(&voice->Sound, settings.Loop ? MA_TRUE : MA_FALSE);

    if (const ma_result startResult = ma_sound_start(&voice->Sound);
        startResult != MA_SUCCESS)
    {
        Log::CoreError("Failed to start miniaudio sound '{}': {}", filepath, static_cast<int>(startResult));
        return InvalidAudioVoiceID;
    }

    const AudioVoiceID id = m_NextVoiceID++;
    m_ActiveVoices.emplace(id, std::move(voice));
    return id;
}

void MiniaudioAudioManager::Stop(const AudioVoiceID voiceID)
{
    KBR_TRACY_FUNCTION();

    const auto it = m_ActiveVoices.find(voiceID);
    if (it == m_ActiveVoices.end())
        return;

    ma_sound_stop(&it->second->Sound);
    m_ActiveVoices.erase(it);
}

void MiniaudioAudioManager::StopAll()
{
    KBR_TRACY_FUNCTION();

    for (const auto& voice : m_ActiveVoices | std::views::values)
        ma_sound_stop(&voice->Sound);
    m_ActiveVoices.clear();
}

void MiniaudioAudioManager::SetListener(const AudioListenerState& listenerState)
{
    KBR_TRACY_FUNCTION();

    if (!m_EngineInitialized)
        return;

    const glm::vec3 forward = NormalizeOr(listenerState.Forward, glm::vec3{ 0.0f, 0.0f, -1.0f });
    const glm::vec3 up = NormalizeOr(listenerState.Up, glm::vec3{ 0.0f, 1.0f, 0.0f });

    ma_engine_listener_set_position(&m_Engine,
                                    0,
                                    listenerState.Position.x,
                                    listenerState.Position.y,
                                    listenerState.Position.z);
    ma_engine_listener_set_velocity(&m_Engine,
                                    0,
                                    listenerState.Velocity.x,
                                    listenerState.Velocity.y,
                                    listenerState.Velocity.z);
    ma_engine_listener_set_direction(&m_Engine, 0, forward.x, forward.y, forward.z);
    ma_engine_listener_set_world_up(&m_Engine, 0, up.x, up.y, up.z);
    ma_engine_listener_set_enabled(&m_Engine, 0, MA_TRUE);

    ma_engine_set_volume(&m_Engine, std::max(0.0f, listenerState.Volume));
}

bool MiniaudioAudioManager::IsVoiceValid(const AudioVoiceID voiceID) const
{
    return m_ActiveVoices.contains(voiceID);
}

bool MiniaudioAudioManager::IsVoicePlaying(const AudioVoiceID voiceID) const
{
    const MiniaudioVoice* voice = FindVoice(voiceID);
    if (!voice || !voice->Initialized)
        return false;

    return ma_sound_is_playing(&voice->Sound) != MA_FALSE && ma_sound_at_end(&voice->Sound) == MA_FALSE;
}

void MiniaudioAudioManager::SetVoicePosition(const AudioVoiceID voiceID, const glm::vec3& position)
{
    MiniaudioVoice* voice = FindVoice(voiceID);
    if (!voice || !voice->Spatialized)
        return;

    ma_sound_set_position(&voice->Sound, position.x, position.y, position.z);
}

void MiniaudioAudioManager::SetVoiceVelocity(const AudioVoiceID voiceID, const glm::vec3& velocity)
{
    MiniaudioVoice* voice = FindVoice(voiceID);
    if (!voice || !voice->Spatialized)
        return;

    ma_sound_set_velocity(&voice->Sound, velocity.x, velocity.y, velocity.z);
}

void MiniaudioAudioManager::SetVoiceDirection(const AudioVoiceID voiceID, const glm::vec3& direction)
{
    MiniaudioVoice* voice = FindVoice(voiceID);
    if (!voice || !voice->Spatialized)
        return;

    const glm::vec3 normalized = NormalizeOr(direction, glm::vec3{ 0.0f, 0.0f, -1.0f });
    ma_sound_set_direction(&voice->Sound, normalized.x, normalized.y, normalized.z);
}

void MiniaudioAudioManager::SetVoiceVolume(const AudioVoiceID voiceID, const float volume)
{
    MiniaudioVoice* voice = FindVoice(voiceID);
    if (!voice)
        return;

    ma_sound_set_volume(&voice->Sound, std::max(0.0f, volume));
}

void MiniaudioAudioManager::IncreaseVoiceVolume(const AudioVoiceID voiceID, const float delta)
{
    MiniaudioVoice* voice = FindVoice(voiceID);
    if (!voice)
        return;

    ma_sound_set_volume(&voice->Sound, std::max(0.0f, ma_sound_get_volume(&voice->Sound) + delta));
}

void MiniaudioAudioManager::DecreaseVoiceVolume(const AudioVoiceID voiceID, const float delta)
{
    MiniaudioVoice* voice = FindVoice(voiceID);
    if (!voice)
        return;

    ma_sound_set_volume(&voice->Sound, std::max(0.0f, ma_sound_get_volume(&voice->Sound) - delta));
}

void MiniaudioAudioManager::SetVoicePitch(const AudioVoiceID voiceID, const float pitch)
{
    MiniaudioVoice* voice = FindVoice(voiceID);
    if (!voice)
        return;

    ma_sound_set_pitch(&voice->Sound, std::max(0.01f, pitch));
}

void MiniaudioAudioManager::SetVoiceLooping(const AudioVoiceID voiceID, const bool looping)
{
    MiniaudioVoice* voice = FindVoice(voiceID);
    if (!voice)
        return;

    voice->Looping = looping;
    ma_sound_set_looping(&voice->Sound, looping ? MA_TRUE : MA_FALSE);
}

MiniaudioAudioManager::MiniaudioVoice* MiniaudioAudioManager::FindVoice(const AudioVoiceID voiceID) const
{
    const auto it = m_ActiveVoices.find(voiceID);
    return it != m_ActiveVoices.end() ? it->second.get() : nullptr;
}

ma_sound_group* MiniaudioAudioManager::GetGroup(const AudioBus bus) const
{
    switch (bus)
    {
    case AudioBus::Sfx:
        return m_SfxGroupInitialized ? const_cast<ma_sound_group*>(&m_SfxGroup) : nullptr;
    case AudioBus::Music:
        return m_MusicGroupInitialized ? const_cast<ma_sound_group*>(&m_MusicGroup) : nullptr;
    case AudioBus::Ui:
        return m_UiGroupInitialized ? const_cast<ma_sound_group*>(&m_UiGroup) : nullptr;
    }
    return nullptr;
}
}