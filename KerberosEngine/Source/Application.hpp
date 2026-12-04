#pragma once

#include "VulkanContext.hpp"
#include "Events/Event.hpp"
#include "Events/WindowClosedEvent.hpp"
#include "Audio/AudioManager.hpp"
#include "Core/Core.hpp"
#include "Layer.hpp"

#include <memory>
#include <mutex>
#include <vector>
#include <queue>
#include <functional>
#include <filesystem>
#include <future>
#include <thread>
#include <cstdint>
#include <optional>


struct GLFWwindow;

namespace Kerberos
{
	namespace Automation
	{
		class RemoteControlServer;
	}

	class RenderPacketRing;
	class RenderThread;

	struct ApplicationCommandLineArgs
	{
		int Count = 0;
		char** Args = nullptr;

		const char* operator[](int index) const;
    };

	struct ApplicationSpecification
	{
		std::string Name = "Kerberos Application";
		std::filesystem::path WorkingDirectory;
		std::filesystem::path EngineRoot;
		std::filesystem::path StartupProjectPath;
		ApplicationCommandLineArgs CommandLineArgs;
		bool Headless = false;

		/// Enables the runtime automation control server when non-zero. The
		/// server always binds to IPv4 loopback.
		std::uint16_t AutomationPort = 0;
		std::filesystem::path AutomationPortFile;

		/// Optional swapchain override for measurements. When unset, the
		/// context prefers mailbox and falls back to FIFO.
		std::optional<vk::PresentModeKHR> PresentModeOverride;
	};

	class Application
	{
	public:
		explicit Application(const ApplicationSpecification& spec);
		virtual ~Application();

		Application(const Application& other) = delete;
		Application(Application&& other) noexcept = delete;
		Application& operator=(const Application& other) = delete;
		Application& operator=(Application&& other) noexcept = delete;

		void Run();

		void Close();

		template<typename T, typename... Args>
			requires std::is_base_of_v<Layer, T>
		void PushLayer(Args&&... args);

		void OnEvent(Event& event);

		void SubmitToMainThreadQueue(const std::function<void()>& fn);

		void BlockEvents(bool shouldBlock);

		/// True on the thread that owns the window, UI and (currently) the Vulkan
		/// recording boundary.
		[[nodiscard]] bool IsMainThread() const { return std::this_thread::get_id() == m_RenderThreadId; }

		/// Null when no Application exists (tests, tooling).
		[[nodiscard]] static Application* TryGet() { return s_Instance; }

		static Application& Get() { return *s_Instance; }

		GLFWwindow* GetWindow() const { return m_Window; }
		/// Requests a client-area size change on the main thread. The swapchain
		/// follows through the normal framebuffer resize path.
		void SetWindowSize(int width, int height);
		/// Switches the main window to a borderless capture window at the top-left
		/// corner. Used by screenshot automation so the client area can match the
		/// display resolution exactly (a decorated window loses title-bar height).
		void SetCaptureWindowSize(int width, int height);
		AudioManager* GetAudioManager() const { return m_AudioManager.get(); }
		const ApplicationSpecification& GetSpecification() const { return m_Specification; }

		Automation::RemoteControlServer* GetAutomationServer() const { return m_AutomationServer.get(); }

		void SetFixedDeltaTime(std::optional<float> fixedDeltaTime) { m_FixedDeltaTime = fixedDeltaTime; }
		std::optional<float> GetFixedDeltaTime() const { return m_FixedDeltaTime; }

	private:
		void ExecuteMainThreadQueue();

		bool OnWindowClose(const WindowClosedEvent& event);

	private:
		ApplicationSpecification m_Specification;

		GLFWwindow* m_Window;
		Owner<VulkanContext> m_VulkanContext;
		Owner<RenderPacketRing> m_Packets;
		Owner<RenderThread> m_RenderThread;
		Owner<AudioManager> m_AudioManager;
		Owner<Automation::RemoteControlServer> m_AutomationServer;
		std::optional<float> m_FixedDeltaTime;

		std::vector<Owner<Layer>> m_Layers;
		float m_LastFrameTime = 0.0f;

		bool m_IsRunning = true;
		bool m_OleInitialized = false;

		std::queue<std::function<void()>> m_MainThreadQueue;
		std::mutex m_QueueMutex;
	    
		std::thread::id m_RenderThreadId;

		bool m_BlockEvents = false;

		static Application* s_Instance;
	};

	template <typename T, typename... Args>
		requires std::is_base_of_v<Layer, T>
	void Application::PushLayer(Args&&... args)
	{
        auto layer = CreateOwner<T>(std::forward<Args>(args)...);
		layer->OnAttach();

		m_Layers.emplace_back(std::move(layer));
	}
}
