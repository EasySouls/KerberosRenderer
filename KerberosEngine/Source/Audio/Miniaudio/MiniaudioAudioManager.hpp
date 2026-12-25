#pragma once

#include "Audio/AudioManager.hpp"

#include <miniaudio/miniaudio.h>

#include <filesystem>
#include <memory>
#include <unordered_map>

namespace Kerberos {

class MiniaudioAudioManager final : public AudioManager
{
public:
    MiniaudioAudioManager() = default;
    ~MiniaudioAudioManager() override;

    MiniaudioAudioManager(const MiniaudioAudioManager& other) = delete;
    MiniaudioAudioManager(MiniaudioAudioManager&& other) noexcept = delete;
    MiniaudioAudioManager& operator=(const MiniaudioAudioManager& other) = delete;
    MiniaudioAudioManager& operator=(MiniaudioAudioManager&& other) noexcept = delete;

    void Init() override;

    void Update() override;

    void Shutdown() override;

    Ref<Sound> Load(const std::filesystem::path& filepath) override;

    AudioVoiceID Play(const Ref<Sound>& sound, const AudioPlaySettings& settings) override;

    void Stop(AudioVoiceID voiceID) override;

    void StopAll() override;

    void SetListener(const AudioListenerState& listenerState) override;

    bool IsVoiceValid(AudioVoiceID voiceID) const override;

    bool IsVoicePlaying(AudioVoiceID voiceID) const override;

    void SetVoicePosition(AudioVoiceID voiceID, const glm::vec3& position) override;

    void SetVoiceVelocity(AudioVoiceID voiceID, const glm::vec3& velocity) override;

    void SetVoiceDirection(AudioVoiceID voiceID, const glm::vec3& direction) override;

    void SetVoiceVolume(AudioVoiceID voiceID, float volume) override;

    void IncreaseVoiceVolume(AudioVoiceID voiceID, float delta) override;

    void DecreaseVoiceVolume(AudioVoiceID voiceID, float delta) override;

    void SetVoicePitch(AudioVoiceID voiceID, float pitch) override;

    void SetVoiceLooping(AudioVoiceID voiceID, bool looping) override;

private:
    struct MiniaudioVoice
    {
        ma_sound Sound{};
        UUID AssetID = UUID::Invalid();
        bool Initialized = false;
        bool Spatialized = false;
        bool Looping = false;

        MiniaudioVoice() = default;

        MiniaudioVoice(const MiniaudioVoice&) = delete;

        MiniaudioVoice& operator=(const MiniaudioVoice&) = delete;

        MiniaudioVoice(MiniaudioVoice&&) = delete;

        MiniaudioVoice& operator=(MiniaudioVoice&&) = delete;

        ~MiniaudioVoice();
    };

    MiniaudioVoice* FindVoice(AudioVoiceID voiceID) const;

    ma_sound_group* GetGroup(AudioBus bus) const;

private:
    ma_engine m_Engine{};
    bool m_EngineInitialized = false;

    ma_sound_group m_SfxGroup{};
    ma_sound_group m_MusicGroup{};
    ma_sound_group m_UiGroup{};
    bool m_SfxGroupInitialized = false;
    bool m_MusicGroupInitialized = false;
    bool m_UiGroupInitialized = false;

    AudioVoiceID m_NextVoiceID = 1;
    std::unordered_map<AudioVoiceID, std::unique_ptr<MiniaudioVoice>> m_ActiveVoices;
};

}