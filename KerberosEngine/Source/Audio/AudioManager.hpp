#pragma once

#include "Core/Core.hpp"
#include "Sound.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <cstdint>
#include <filesystem>

namespace Kerberos
{
	using AudioVoiceID = uint64_t;
	inline constexpr AudioVoiceID InvalidAudioVoiceID = 0;

	enum class AudioAttenuation : uint8_t
	{
		None = 0,
		Inverse,
		Linear,
		Exponential
	};

	enum class AudioBus : uint8_t
	{
		Sfx = 0,
		Music,
		Ui
	};

	struct AudioListenerState
	{
		glm::vec3 Position{ 0.0f };
		glm::vec3 Forward{ 0.0f, 0.0f, -1.0f };
		glm::vec3 Up{ 0.0f, 1.0f, 0.0f };
		glm::vec3 Velocity{ 0.0f };
		float Volume = 1.0f;
	};

	struct AudioPlaySettings
	{
		bool Spatialized = false;
		bool Loop = false;
		bool Stream = false;
		float Volume = 1.0f;
		float Pitch = 1.0f;
		float MinDistance = 1.0f;
		float MaxDistance = 50.0f;
		float Rolloff = 1.0f;
		float DopplerFactor = 1.0f;
		AudioAttenuation Attenuation = AudioAttenuation::Inverse;
		AudioBus Bus = AudioBus::Sfx;

		// Full 2*pi means omnidirectional.
		float ConeInnerRadians = glm::two_pi<float>();
		float ConeOuterRadians = glm::two_pi<float>();
		float ConeOuterGain = 1.0f;

		// Initial world-space transform for spatialized voices.
		glm::vec3 Position{ 0.0f };
		glm::vec3 Direction{ 0.0f, 0.0f, -1.0f };
	};

	class AudioManager
	{
	public:
		AudioManager() = default;
		virtual ~AudioManager() = default;

		AudioManager(const AudioManager& other) = default;
		AudioManager(AudioManager&& other) noexcept = default;
		AudioManager& operator=(const AudioManager& other) = default;
		AudioManager& operator=(AudioManager&& other) noexcept = default;

		virtual void Init() = 0;
		virtual void Update() = 0;
		virtual void Shutdown() = 0;

		virtual Ref<Sound> Load(const std::filesystem::path& filepath) = 0;

		virtual AudioVoiceID Play(const Ref<Sound>& sound, const AudioPlaySettings& settings) = 0;
		virtual void Stop(AudioVoiceID voiceID) = 0;
		virtual void StopAll() = 0;

		virtual void SetListener(const AudioListenerState& listenerState) = 0;

		virtual bool IsVoiceValid(AudioVoiceID voiceID) const = 0;
		virtual bool IsVoicePlaying(AudioVoiceID voiceID) const = 0;

		virtual void SetVoicePosition(AudioVoiceID voiceID, const glm::vec3& position) = 0;
		virtual void SetVoiceVelocity(AudioVoiceID voiceID, const glm::vec3& velocity) = 0;
		virtual void SetVoiceDirection(AudioVoiceID voiceID, const glm::vec3& direction) = 0;
		virtual void SetVoiceVolume(AudioVoiceID voiceID, float volume) = 0;
		virtual void IncreaseVoiceVolume(AudioVoiceID voiceID, float delta) = 0;
		virtual void DecreaseVoiceVolume(AudioVoiceID voiceID, float delta) = 0;
		virtual void SetVoicePitch(AudioVoiceID voiceID, float pitch) = 0;
		virtual void SetVoiceLooping(AudioVoiceID voiceID, bool looping) = 0;

		static AudioManager* Create();
	};
}
