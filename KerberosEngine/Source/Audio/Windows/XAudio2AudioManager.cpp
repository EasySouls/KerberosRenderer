#include "XAudio2AudioManager.hpp"

#include "Audio/Sound.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <ranges>

import Kerberos;

namespace Kerberos {

XAudio2AudioManager::XAudio2Voice::~XAudio2Voice()
{
    if (SourceVoice)
    {
        SourceVoice->Stop();
        SourceVoice->DestroyVoice();
        SourceVoice = nullptr;
    }
}

XAudio2AudioManager::~XAudio2AudioManager()
{
    Shutdown();
}

void XAudio2AudioManager::Init()
{
    if (m_XAudio2Initialized)
        return;

    HRESULT res = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (res == RPC_E_CHANGED_MODE)
    {
        /// The calling thread (e.g. the UI thread) is already initialized in
        /// another apartment. XAudio2 works from an STA, so reuse it instead
        /// of failing and leaving the thread's COM apartment inconsistent.
        m_ComInitialized = false;
    }
    else if (FAILED(res))
    {
        Log::CoreError("Failed to initialize COM library for XAudio2! HRESULT: {0}", res);
        throw std::runtime_error("Failed to initialize COM library for XAudio2!");
    }
    else
    {
        /// S_OK and S_FALSE both increase the per-thread COM ref count.
        m_ComInitialized = true;
    }

    res = XAudio2Create(&m_XAudio2, 0, XAUDIO2_USE_DEFAULT_PROCESSOR);
    if (FAILED(res) || !m_XAudio2)
    {
        Log::CoreError("Failed to create XAudio2 instance! HRESULT: {0}", res);
        Shutdown();
        throw std::runtime_error("Failed to create XAudio2 instance!");
    }
    m_XAudio2Initialized = true;

    res = m_XAudio2->CreateMasteringVoice(&m_MasteringVoice);
    if (FAILED(res))
    {
        Log::CoreError("Failed to create XAudio2 mastering voice! HRESULT: {0}", res);
        Shutdown();
        throw std::runtime_error("Failed to create XAudio2 mastering voice!");
    }

#ifdef KBR_DEBUG
    XAUDIO2_DEBUG_CONFIGURATION debugConfig{};
    debugConfig.TraceMask = XAUDIO2_LOG_ERRORS;
    debugConfig.BreakMask = XAUDIO2_LOG_ERRORS;
    debugConfig.LogThreadID = TRUE;
    debugConfig.LogFileline = TRUE;
    debugConfig.LogFunctionName = TRUE;
    debugConfig.LogTiming = TRUE;
    m_XAudio2->SetDebugConfiguration(&debugConfig);
#endif

    Log::CoreInfo("XAudio2AudioManager initialized successfully.");
}

void XAudio2AudioManager::Update()
{
    for (auto it = m_ActiveVoices.begin(); it != m_ActiveVoices.end();)
    {
        XAudio2Voice& voice = *it->second;
        XAUDIO2_VOICE_STATE state{};
        if (voice.SourceVoice)
            voice.SourceVoice->GetState(&state);

        if (!voice.SourceVoice || state.BuffersQueued == 0)
            it = m_ActiveVoices.erase(it);
        else
            ++it;
    }
}

void XAudio2AudioManager::Shutdown()
{
    m_ActiveVoices.clear();

    if (m_MasteringVoice)
    {
        m_MasteringVoice->DestroyVoice();
        m_MasteringVoice = nullptr;
    }
    if (m_XAudio2)
    {
        m_XAudio2->Release();
        m_XAudio2 = nullptr;
    }
    m_XAudio2Initialized = false;

    if (m_ComInitialized)
    {
        CoUninitialize();
        m_ComInitialized = false;
    }
}

Ref<Sound> XAudio2AudioManager::Load(const std::filesystem::path& filepath)
{
    const std::string extension = filepath.extension().string();
    if (extension != ".wav" && extension != ".WAV")
    {
        Log::CoreError("XAudio2 backend only supports WAV audio: {0}", filepath.string());
        return nullptr;
    }

    AudioData data;
    if (!LoadWavFile(filepath, data))
        return nullptr;

    m_LoadedWAVs[filepath] = std::move(data);
    return CreateRef<Sound>(filepath.stem().string(), filepath);
}

AudioVoiceID XAudio2AudioManager::Play(const Ref<Sound>& sound, const AudioPlaySettings& settings)
{
    if (!m_XAudio2 || !m_MasteringVoice || !sound)
        return InvalidAudioVoiceID;

    const auto dataIt = m_LoadedWAVs.find(sound->GetFilepath());
    if (dataIt == m_LoadedWAVs.end())
    {
        Log::CoreError("WAV file not loaded: {0}", sound->GetFilepath().string());
        return InvalidAudioVoiceID;
    }

    const AudioData& data = dataIt->second;
    if (data.buffer.empty() || !data.wfx.nChannels || !data.wfx.nSamplesPerSec)
    {
        Log::CoreError("WAV file has no audio data: {0}", sound->GetFilepath().string());
        return InvalidAudioVoiceID;
    }

    auto voice = std::make_unique<XAudio2Voice>();

    HRESULT res = m_XAudio2->CreateSourceVoice(&voice->SourceVoice, &data.wfx);
    if (FAILED(res) || !voice->SourceVoice)
    {
        Log::CoreError("Failed to create XAudio2 source voice for: {0}", sound->GetFilepath().string());
        return InvalidAudioVoiceID;
    }

    XAUDIO2_BUFFER buffer{};
    buffer.AudioBytes = static_cast<UINT32>(data.buffer.size());
    buffer.pAudioData = data.buffer.data();
    buffer.Flags = XAUDIO2_END_OF_STREAM;
    buffer.LoopCount = settings.Loop ? XAUDIO2_LOOP_INFINITE : 0;

    res = voice->SourceVoice->SubmitSourceBuffer(&buffer);
    if (FAILED(res))
    {
        Log::CoreError("Failed to submit XAudio2 source buffer for: {0}", sound->GetFilepath().string());
        return InvalidAudioVoiceID;
    }

    voice->SourceVoice->SetVolume(std::max(0.0f, settings.Volume));
    voice->SourceVoice->SetFrequencyRatio(std::max(0.01f, settings.Pitch));

    res = voice->SourceVoice->Start();
    if (FAILED(res))
    {
        Log::CoreError("Failed to start XAudio2 source voice for: {0}", sound->GetFilepath().string());
        return InvalidAudioVoiceID;
    }

    voice->AssetID = sound->GetHandle();
    voice->Loop = settings.Loop;

    const AudioVoiceID id = m_NextVoiceID++;
    m_ActiveVoices.emplace(id, std::move(voice));
    return id;
}

void XAudio2AudioManager::Stop(const AudioVoiceID voiceID)
{
    const auto it = m_ActiveVoices.find(voiceID);
    if (it != m_ActiveVoices.end())
        m_ActiveVoices.erase(it);
}

void XAudio2AudioManager::StopAll()
{
    m_ActiveVoices.clear();
}

void XAudio2AudioManager::SetListener(const AudioListenerState& listenerState)
{
    m_ListenerState = listenerState;
    if (m_MasteringVoice)
        m_MasteringVoice->SetVolume(std::max(0.0f, listenerState.Volume));
}

bool XAudio2AudioManager::IsVoiceValid(const AudioVoiceID voiceID) const
{
    return m_ActiveVoices.contains(voiceID);
}

bool XAudio2AudioManager::IsVoicePlaying(const AudioVoiceID voiceID) const
{
    const XAudio2Voice* voice = FindVoice(voiceID);
    if (!voice || !voice->SourceVoice)
        return false;

    XAUDIO2_VOICE_STATE state{};
    voice->SourceVoice->GetState(&state);
    return state.BuffersQueued > 0;
}

// The fallback backend is intentionally non-spatial. These calls are accepted
// so AudioSystem can drive either backend with the same interface.
void XAudio2AudioManager::SetVoicePosition(AudioVoiceID, const glm::vec3&)
{}

void XAudio2AudioManager::SetVoiceVelocity(AudioVoiceID, const glm::vec3&)
{}

void XAudio2AudioManager::SetVoiceDirection(AudioVoiceID, const glm::vec3&)
{}

void XAudio2AudioManager::SetVoiceVolume(const AudioVoiceID voiceID, const float volume)
{
    const XAudio2Voice* voice = FindVoice(voiceID);
    if (!voice || !voice->SourceVoice)
        return;

    voice->SourceVoice->SetVolume(std::max(0.0f, volume));
}

void XAudio2AudioManager::IncreaseVoiceVolume(const AudioVoiceID voiceID, const float delta)
{
    const XAudio2Voice* voice = FindVoice(voiceID);
    if (!voice || !voice->SourceVoice)
        return;

    float currentVolume = 0.0f;
    voice->SourceVoice->GetVolume(&currentVolume);
    voice->SourceVoice->SetVolume(std::max(0.0f, currentVolume + delta));
}

void XAudio2AudioManager::DecreaseVoiceVolume(const AudioVoiceID voiceID, const float delta)
{
    const XAudio2Voice* voice = FindVoice(voiceID);
    if (!voice || !voice->SourceVoice)
        return;

    float currentVolume = 0.0f;
    voice->SourceVoice->GetVolume(&currentVolume);
    voice->SourceVoice->SetVolume(std::max(0.0f, currentVolume - delta));
}

void XAudio2AudioManager::SetVoicePitch(const AudioVoiceID voiceID, const float pitch)
{
    const XAudio2Voice* voice = FindVoice(voiceID);
    if (!voice || !voice->SourceVoice)
        return;

    voice->SourceVoice->SetFrequencyRatio(std::max(0.01f, pitch));
}

void XAudio2AudioManager::SetVoiceLooping(const AudioVoiceID voiceID, const bool looping)
{
    XAudio2Voice* voice = FindVoice(voiceID);
    if (!voice)
        return;

    // Runtime loop changes require resubmitting the source buffer; this is a
    // non-spatial fallback, so only record the requested state.
    voice->Loop = looping;
}

XAudio2AudioManager::XAudio2Voice* XAudio2AudioManager::FindVoice(const AudioVoiceID voiceID) const
{
    const auto it = m_ActiveVoices.find(voiceID);
    return it != m_ActiveVoices.end() ? it->second.get() : nullptr;
}

bool XAudio2AudioManager::LoadWavFile(const std::filesystem::path& filepath, AudioData& outData)
{
    std::ifstream file(filepath, std::ios::binary);
    if (!file)
    {
        Log::CoreError("Failed to open WAV file: {0}", filepath.string());
        return false;
    }

    char chunkId[4]{};
    file.read(chunkId, 4);
    if (std::strncmp(chunkId, "RIFF", 4) != 0)
    {
        Log::CoreError("Invalid WAV file (missing RIFF): {0}", filepath.string());
        return false;
    }

    DWORD chunkSize = 0;
    file.read(reinterpret_cast<char*>(&chunkSize), 4);

    file.read(chunkId, 4);
    if (std::strncmp(chunkId, "WAVE", 4) != 0)
    {
        Log::CoreError("Invalid WAV file (missing WAVE): {0}", filepath.string());
        return false;
    }

    AudioData data;
    bool foundFmt = false;
    bool foundData = false;

    while (file.read(chunkId, 4))
    {
        file.read(reinterpret_cast<char*>(&chunkSize), 4);

        if (std::strncmp(chunkId, "fmt ", 4) == 0)
        {
            file.read(reinterpret_cast<char*>(&data.wfx.wFormatTag), 2);
            file.read(reinterpret_cast<char*>(&data.wfx.nChannels), 2);
            file.read(reinterpret_cast<char*>(&data.wfx.nSamplesPerSec), 4);
            file.read(reinterpret_cast<char*>(&data.wfx.nAvgBytesPerSec), 4);
            file.read(reinterpret_cast<char*>(&data.wfx.nBlockAlign), 2);
            file.read(reinterpret_cast<char*>(&data.wfx.wBitsPerSample), 2);
            data.wfx.cbSize = 0;

            if (chunkSize > 16)
                file.seekg(static_cast<std::streamoff>(chunkSize - 16), std::ios::cur);

            foundFmt = true;
        }
        else if (std::strncmp(chunkId, "data", 4) == 0)
        {
            data.buffer.resize(chunkSize);
            file.read(reinterpret_cast<char*>(data.buffer.data()), static_cast<std::streamsize>(chunkSize));
            foundData = true;
            break;
        }
        else
        {
            file.seekg(static_cast<std::streamoff>(chunkSize), std::ios::cur);
        }
    }

    if (!foundFmt)
    {
        Log::CoreError("WAV file missing 'fmt ' chunk: {0}", filepath.string());
        return false;
    }
    if (!foundData)
    {
        Log::CoreError("WAV file missing 'data' chunk: {0}", filepath.string());
        return false;
    }
    if (data.buffer.empty())
    {
        Log::CoreError("WAV file has empty audio data: {0}", filepath.string());
        return false;
    }

    outData = std::move(data);
    return true;
}
}