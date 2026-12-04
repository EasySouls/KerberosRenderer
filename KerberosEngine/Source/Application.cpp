#include "Application.hpp"

#include "Core/EnginePaths.hpp"
#include "Events/KeyPressedEvent.hpp"
#include "Events/KeyReleasedEvent.hpp"
#include "Events/KeyTypedEvent.hpp"
#include "Events/MouseButtonPressedEvent.hpp"
#include "Events/MouseButtonReleasedEvent.hpp"
#include "Events/MouseMovedEvent.hpp"
#include "Events/MouseScrolledEvent.hpp"
#include "Events/WindowDropEvent.hpp"
#include "Events/WindowClosedEvent.hpp"
#include "Events/WindowResizedEvent.hpp"
#include "Input/InputSystem.hpp"
#include "Renderer/Renderer.hpp"
#include "Renderer/RenderThread/RenderPacketRing.hpp"
#include "Renderer/RenderThread/RenderThread.hpp"
#include "Renderer/Threading/UploadService.hpp"
#include "Scripting/ScriptEngine.hpp"
#include "Profiling/Profilers.hpp"
#include "Profiling/FrameMetrics.hpp"
#include "Automation/AutomationCommands.hpp"
#include "Automation/RemoteControlServer.hpp"

#include <GLFW/glfw3.h>

#include <stdexcept>
#include <iostream>
#include <filesystem>

#include "imgui.h"

import Kerberos;


#ifdef KBR_PLATFORM_WINDOWS
#include <ole2.h>
extern "C"
{
	__declspec(dllexport) DWORD NvOptimusEnablement = 0x00000001;
	__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

namespace Kerberos
{
	Application* Application::s_Instance = nullptr;
	static bool s_ShuttingDown = false;

	static void GLFWErrorCallback(const int error, const char* description)
	{
		// GLFW 65537 ("not initialised") is emitted by the ImGui platform-window
		// teardown after glfwTerminate, it is expected during shutdown.
		if (s_ShuttingDown && error == 65537)
			return;

		Log::CoreError("GLFW Error ({0}): {1}", error, description);
	}

    const char* ApplicationCommandLineArgs::operator[](const int index) const
    {
        KBRAssert(index < Count, "Wrong index into ApplicationCommandLineArgs");
        return Args[index];
    }

	Application::Application(const ApplicationSpecification& spec)
	{
		KBR_TRACY_FUNCTION();

		KBRAssert(!s_Instance, "Application already exists!");
		s_Instance = this;
		m_RenderThreadId = std::this_thread::get_id();

		m_Specification = spec;

#ifdef KBR_PLATFORM_WINDOWS
		/// The UI thread must be a single-threaded apartment for shell dialogs and
		/// OLE. Initialize it before audio/other libraries, which otherwise
		/// initialize this thread as MTA and make IFileOpenDialog::Show hang.
		const HRESULT oleResult = OleInitialize(nullptr);
		m_OleInitialized = SUCCEEDED(oleResult);
		if (!m_OleInitialized)
		{
			Log::CoreError("Failed to initialize OLE on the UI thread. HRESULT: 0x{:08x}",
				static_cast<uint32_t>(oleResult));
		}
#endif

		/// Set the working directory
		if (!spec.WorkingDirectory.empty())
		{
			KBRAssert(std::filesystem::exists(std::filesystem::current_path()), "Working directory does not exist");

			std::filesystem::current_path(spec.WorkingDirectory);
			Log::CoreInfo("Working directory set to: {0}", std::filesystem::current_path().string());
		}
		else
		{
			m_Specification.WorkingDirectory = std::filesystem::current_path();
			Log::CoreWarn("No working directory specified, using current path: {0}", std::filesystem::current_path().string());
		}

		/// The engine content root defaults to the working directory but can be
		/// overridden (e.g. by a packaged editor) via ApplicationSpecification.
		EnginePaths::Initialize(spec.EngineRoot.empty() ? m_Specification.WorkingDirectory : spec.EngineRoot);

		m_AudioManager.reset(AudioManager::Create());
		m_AudioManager->Init();

		// Initialize GLFW
		if (!glfwInit())
		{
			throw std::runtime_error("Failed to initialize GLFW");
		}

		glfwSetErrorCallback(GLFWErrorCallback);

		// Create a GLFW window
		glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
		glfwWindowHint(GLFW_MAXIMIZED, GLFW_TRUE);
		glfwWindowHint(GLFW_VISIBLE, spec.Headless ? GLFW_FALSE : GLFW_TRUE);
		m_Window = glfwCreateWindow(1200, 800, "Kerberos Renderer", nullptr, nullptr);
		if (!m_Window)
		{
			glfwTerminate();
			throw std::runtime_error("Failed to create GLFW window");
		}

		glfwSetWindowUserPointer(m_Window, this);

		glfwSetFramebufferSizeCallback(m_Window, [](GLFWwindow* window, const int width, const int height)
		{
			const auto& app = *static_cast<Application*>(glfwGetWindowUserPointer(window));

			Log::CoreInfo("Framebuffer resized: ({}, {})", width, height);
			app.m_VulkanContext->FramebufferResized(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
		});

		// Setup GLFW event handlers
		glfwSetWindowSizeCallback(m_Window, [](GLFWwindow* window, const int width, const int height)
		{
			auto& app = *static_cast<Application*>(glfwGetWindowUserPointer(window));

			auto event = WindowResizedEvent(width, height);
			app.OnEvent(event);
		});

		glfwSetWindowCloseCallback(m_Window, [](GLFWwindow* window)
		{
			auto& app = *static_cast<Application*>(glfwGetWindowUserPointer(window));

			auto event = WindowClosedEvent();
			app.OnEvent(event);
		});

		glfwSetKeyCallback(m_Window, [](GLFWwindow* window, const int key, const int /*scancode*/, const int action, const int /*mods*/)
		{
			auto& app = *static_cast<Application*>(glfwGetWindowUserPointer(window));

			switch (action)
			{
				case GLFW_PRESS:
				{
				    Input::OnKey(key, true);

					auto event = KeyPressedEvent(key, 0);
					app.OnEvent(event);
					break;
				}

				case GLFW_RELEASE:
				{
				    Input::OnKey(key, false);

					auto event = KeyReleasedEvent(key);
					app.OnEvent(event);
					break;
				}

				case GLFW_REPEAT:
				{
				    Input::OnKeyRepeat(key);

					auto event = KeyPressedEvent(key, 1);
					app.OnEvent(event);
					break;
				}

				default:
					break;
			}
		});

		glfwSetCharCallback(m_Window, [](GLFWwindow* window, const unsigned int keycode)
		{
			auto& app = *static_cast<Application*>(glfwGetWindowUserPointer(window));

			auto event = KeyTypedEvent(keycode);
			app.OnEvent(event);
		});

		glfwSetMouseButtonCallback(m_Window, [](GLFWwindow* window, const int button, const int action, const int /*mods*/)
		{
			auto& app = *static_cast<Application*>(glfwGetWindowUserPointer(window));
			switch (action)
			{
				case GLFW_PRESS:
				{
					Input::OnMouseButton(button, true);

					auto event = MouseButtonPressedEvent(button);
					app.OnEvent(event);
					break;
				}
				case GLFW_RELEASE:
				{
					Input::OnMouseButton(button, false);

					auto event = MouseButtonReleasedEvent(button);
					app.OnEvent(event);
					break;
				}
				default:
					break;
			}
		});

		glfwSetScrollCallback(m_Window, [](GLFWwindow* window, const double xOffset, const double yOffset)
		{
			auto& app = *static_cast<Application*>(glfwGetWindowUserPointer(window));

		    Input::OnMouseScrolled(static_cast<float>(xOffset), static_cast<float>(yOffset));

			auto event = MouseScrolledEvent(static_cast<float>(xOffset), static_cast<float>(yOffset));
			app.OnEvent(event);
		});

		glfwSetCursorPosCallback(m_Window, [](GLFWwindow* window, const double xPos, const double yPos)
		{
			auto& app = *static_cast<Application*>(glfwGetWindowUserPointer(window));

		    Input::OnMouseMoved(xPos, yPos);

			auto event = MouseMovedEvent(static_cast<float>(xPos), static_cast<float>(yPos));
			app.OnEvent(event);
		});

		glfwSetDropCallback(m_Window, [](GLFWwindow* window, const int pathCount, const char* paths[])
		{
			auto& app = *static_cast<Application*>(glfwGetWindowUserPointer(window));

			std::vector<std::filesystem::path> filepaths(pathCount);
			for (int i = 0; i < pathCount; ++i)
			{
				filepaths[i] = paths[i];
			}

			auto event = WindowDropEvent(filepaths);
			app.OnEvent(event);
		});

	    glfwSetWindowFocusCallback(m_Window, [](GLFWwindow*, const int focused)
        {
            if (focused == GLFW_FALSE)
                Input::OnFocusLost();
        });

		m_VulkanContext = CreateOwner<VulkanContext>(m_Window, m_Specification.PresentModeOverride);

		Renderer::Init();
		ScriptEngine::Init();

	    if (!UploadService::Get().Start())
	    {
	        Log::CoreWarn("Async GPU uploads are disabled for this device, meshes upload synchronously.");
	    }

	    m_Packets = CreateOwner<RenderPacketRing>(VulkanContext::MaxFramesInFlight);
	    m_RenderThread = CreateOwner<RenderThread>(*m_VulkanContext, *m_Packets);
	    m_RenderThread->Start();

		if (m_Specification.AutomationPort != 0)
		{
			m_AutomationServer = CreateOwner<Automation::RemoteControlServer>(
				m_Specification.AutomationPort,
				m_Specification.AutomationPortFile,
				[this](const std::function<void()>& function)
				{
					SubmitToMainThreadQueue(function);
				});
			Automation::RegisterAutomationCommands(*m_AutomationServer);
		}
	}

	Application::~Application()
	{
		KBR_TRACY_FUNCTION();

		if (m_AutomationServer)
		{
			m_AutomationServer->Stop();
			m_AutomationServer.reset();
		}

		for (const auto& layer : m_Layers)
		{
			layer->OnDetach();
		}

		// Stop the render thread before any renderer resource is destroyed.
		m_RenderThread.reset();
		m_Packets.reset();

		UploadService::Get().Stop();

		Renderer::Shutdown();
		ScriptEngine::Shutdown();

		/// Release COM-owning subsystems before OLE/COM is uninitialized.
		m_AudioManager.reset();

		Project::ReleaseActiveProjectResources();

		ImGui::DestroyPlatformWindows();

		s_ShuttingDown = true;
		glfwDestroyWindow(m_Window);
		glfwTerminate();

#ifdef KBR_PLATFORM_WINDOWS
		if (m_OleInitialized)
		{
			OleUninitialize();
			m_OleInitialized = false;
		}
#endif
	}

	void Application::SetWindowSize(const int width, const int height)
	{
		if (m_Window == nullptr)
			return;

		glfwSetWindowSize(m_Window, width, height);
	}

	void Application::SetCaptureWindowSize(const int width, const int height)
	{
		if (m_Window == nullptr)
			return;

		glfwSetWindowAttrib(m_Window, GLFW_DECORATED, GLFW_FALSE);
		glfwSetWindowPos(m_Window, 0, 0);
		glfwSetWindowSize(m_Window, width, height);
	}

	void Application::Run()
	{
		KBR_TRACY_FUNCTION();

		if (m_IsRunning && m_AutomationServer && !m_AutomationServer->Start())
		{
			Log::CoreError("Automation control server could not start, closing the application.");
			m_IsRunning = false;
		}

		while (!glfwWindowShouldClose(m_Window) && m_IsRunning)
		{
			KBR_TRACY_SCOPE("Application::Run frame");
			Profiling::FrameMetrics::BeginFrame();

			{
				KBR_FRAME_SCOPE(Profiling::FrameScope::Update);

			    Input::BeginFrame();
				glfwPollEvents();

				const float time = static_cast<float>(glfwGetTime());
				const float realDeltaTime = time - m_LastFrameTime;
				m_LastFrameTime = time;
				const float deltaTime = m_FixedDeltaTime.value_or(realDeltaTime);

				ExecuteMainThreadQueue();

				for (const auto& layer : m_Layers)
				{
					layer->OnUpdate(deltaTime);
				}
			}

		    // A resize or out-of-date result from the previous frame is handled
		    // here, while the render thread is idle between packets.
		    m_VulkanContext->HandleSwapchainRecreateOnMain();

		    const uint32_t slot = m_VulkanContext->GetCurrentFrameIndex();

		    // Slot wait and per-frame resource updates on the main thread.
		    m_VulkanContext->BeginSceneFrame();

		    // Build the immutable scene frame, then hand it to the render thread.
		    RenderPacket& packet = m_Packets->BeginWrite(slot, m_Packets->CompositeValue(slot));
		    Renderer::BuildRenderPacket(packet);
		    m_Packets->Publish(slot);
		    m_RenderThread->NotifyPacketPublished();

			{
				KBR_FRAME_SCOPE(Profiling::FrameScope::UiBuild);
				m_VulkanContext->PrepareImGuiFrame();

				for (const auto& layer : m_Layers)
				{
					layer->OnImGuiRender();
				}
			}

			{
				KBR_FRAME_SCOPE(Profiling::FrameScope::UiRender);
				m_VulkanContext->RenderImGui();
			}

		    // The scene recording overlaps the UI build above. Once both are
		    // done, the render thread owns acquire/composite/present.
		    m_Packets->WaitRecorded(slot, m_RenderThread->GetStopToken());
		    m_RenderThread->RethrowIfFailed();

		    m_Packets->MarkUIReady(slot);
		    m_Packets->WaitPresented(slot, m_RenderThread->GetStopToken());
		    m_RenderThread->RethrowIfFailed();

		    if (m_Packets->IsAborted() || m_RenderThread->GetStopToken().stop_requested())
		        break;

		    m_VulkanContext->PresentPlatformWindows();
		    m_VulkanContext->HandleSwapchainRecreateOnMain();

		    m_Packets->MarkCompositeSubmitted(slot, m_Packets->CompositeValue(slot));
		    m_VulkanContext->AdvanceFrame();

			Profiling::FrameMetrics::EndFrame();
			KBR_TRACY_FRAME_MARK();
		}

		if (m_AutomationServer)
			m_AutomationServer->Stop();
	}

	void Application::Close()
	{
		m_IsRunning = false;
	}

	void Application::OnEvent(Event& event)
	{
		KBR_TRACY_FUNCTION();

		EventDispatcher dispatcher(event);
		dispatcher.Dispatch<WindowClosedEvent>(KBR_BIND_FN(Application::OnWindowClose));
		// dispatcher.Dispatch<WindowResizeEvent>(KBR_BIND_FN(Application::OnWindowResize));

		if (m_BlockEvents)
		{
			const ImGuiIO& io = ImGui::GetIO();
			event.Handled |= event.IsInCategory(EventCategoryMouse) & io.WantCaptureMouse;
			event.Handled |= event.IsInCategory(EventCategoryKeyboard) & io.WantCaptureKeyboard;
		}

		for (const auto& layer : m_Layers)
		{
			layer->OnEvent(event);
			if (event.Handled)
				break;
		}
	}

	void Application::SubmitToMainThreadQueue(const std::function<void()>& fn)
	{
		KBR_TRACY_FUNCTION();

		std::scoped_lock lock(m_QueueMutex);

		m_MainThreadQueue.push(fn);
	}

	void Application::BlockEvents(const bool shouldBlock)
	{
		m_BlockEvents = shouldBlock;
	}

	void Application::ExecuteMainThreadQueue()
	{
		KBR_TRACY_FUNCTION();

		std::queue<std::function<void()>> functions;
		{
			std::scoped_lock lock(m_QueueMutex);
			functions.swap(m_MainThreadQueue);
		}

		while (!functions.empty())
		{
			const auto fn = functions.front();
			functions.pop();
			fn();
		}
	}

	bool Application::OnWindowClose(const WindowClosedEvent&)
	{
		m_IsRunning = false;
		return true;
	}
}
