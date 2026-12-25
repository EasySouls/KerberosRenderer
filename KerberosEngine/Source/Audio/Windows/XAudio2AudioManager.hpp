#pragma once

#include "Audio/AudioManager.hpp"

#include <xaudio2.h>
#include <xaudio2fx.h>

#include <filesystem>
#include <memory>
#include <unordered_map>
#include <vector>

namespace Kerberos
{
	/// Windows fallback backend. Voice creation, 2D playback, volume, pitch and
	/// lifetime work, but 3D spatialization is intentionally not implemented here.
	class XAudio2AudioManager final : public AudioManager
	{
	public:
		XAudio2AudioManager() = default;
		~XAudio2AudioManager() override;

		XAudio2AudioManager(const XAudio2AudioManager& other) = delete;
		XAudio2AudioManager(XAudio2AudioManager&& other) noexcept = delete;
		XAudio2AudioManager& operator=(const XAudio2AudioManager& other) = delete;
		XAudio2AudioManager& operator=(XAudio2AudioManager&& other) noexcept = delete;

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
		struct AudioData
		{
			WAVEFORMATEX wfx{};
			std::vector<uint8_t> buffer;
		};

		struct XAudio2Voice
		{
			IXAudio2SourceVoice* SourceVoice = nullptr;
			UUID AssetID = UUID::Invalid();
			bool Loop = false;

			XAudio2Voice() = default;
			XAudio2Voice(const XAudio2Voice&) = delete;
			XAudio2Voice& operator=(const XAudio2Voice&) = delete;
			~XAudio2Voice();
		};

		static bool LoadWavFile(const std::filesystem::path& filepath, AudioData& outData);
		XAudio2Voice* FindVoice(AudioVoiceID voiceID) const;

	private:
		bool m_ComInitialized = false;
		bool m_XAudio2Initialized = false;
		IXAudio2* m_XAudio2 = nullptr;
		IXAudio2MasteringVoice* m_MasteringVoice = nullptr;

		AudioVoiceID m_NextVoiceID = 1;
		std::unordered_map<std::filesystem::path, AudioData> m_LoadedWAVs;
		std::unordered_map<AudioVoiceID, std::unique_ptr<XAudio2Voice>> m_ActiveVoices;
		AudioListenerState m_ListenerState;
	};
}
