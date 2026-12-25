#pragma once

#include "Core/Core.hpp"
#include "Audio/AudioManager.hpp"
#include "Audio/Sound.hpp"

namespace Kerberos
{
	struct AudioSource2DComponent
	{
		Ref<Sound> SoundAsset = nullptr;
		bool Loop = false;
		bool PlayOnStart = false;

		// Volume ranges from 0.0 (mute) to 1.0 (full volume).
		float Volume = 1.0f;
		float Pitch = 1.0f;
		AudioBus Bus = AudioBus::Sfx;

		/// Runtime-only playback state; not serialized.
		bool IsPlaying = false;

		AudioSource2DComponent() = default;
		explicit AudioSource2DComponent(const Ref<Sound>& soundAsset, const bool loop = false, const float volume = 1.0f)
			: SoundAsset(soundAsset), Loop(loop), Volume(volume)
		{
		}
	};

	struct AudioSource3DComponent
	{
		Ref<Sound> SoundAsset = nullptr;
		bool Loop = false;
		bool PlayOnStart = false;

		// Volume ranges from 0.0 (mute) to 1.0 (full volume).
		float Volume = 1.0f;
		float Pitch = 1.0f;
		AudioBus Bus = AudioBus::Sfx;

		// Distance attenuation. Distances are in world units (metres).
		float MinDistance = 1.0f;
		float MaxDistance = 50.0f;
		float Rolloff = 1.0f;
		float DopplerFactor = 1.0f;
		AudioAttenuation AttenuationModel = AudioAttenuation::Inverse;

		// Source direction cone, authored in degrees. 360 degrees is omnidirectional.
		float InnerConeAngle = 360.0f;
		float OuterConeAngle = 360.0f;
		float OuterConeGain = 1.0f;

		/// Runtime-only playback state, not serialized.
		bool IsPlaying = false;

		AudioSource3DComponent() = default;
		explicit AudioSource3DComponent(const Ref<Sound>& soundAsset, const bool loop = false, const float volume = 1.0f)
			: SoundAsset(soundAsset), Loop(loop), Volume(volume)
		{
		}
	};

	struct AudioListenerComponent
	{
		// Master listener volume. Ranges from 0.0 (mute) to 1.0 (full volume).
		float Volume = 1.0f;

		AudioListenerComponent() = default;
	};
}
