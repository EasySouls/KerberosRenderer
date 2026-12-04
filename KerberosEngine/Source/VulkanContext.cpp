#include "VulkanContext.hpp"

#include "Profiling/FrameMetrics.hpp"
#include "Input/InputSystem.hpp"

#include "Renderer/Textures/Texture.hpp"
#include "Renderer/Renderer.hpp"
#include "Renderer/RenderThread/RenderPacket.hpp"
#include "Renderer/RenderThread/RenderThread.hpp"
#include "Renderer/PresentPacing.hpp"
#include "Renderer/DeferredReclaimer.hpp"
#include "Renderer/Threading/PendingOwnershipTransfers.hpp"
#include "Profiling/Profilers.hpp"
#include "Profiling/TracyGpuInstrumentation.hpp"
#include "Utils.hpp"
#include "Buffer.hpp"
#include "Utils/ScreenshotWriter.hpp"

#include "imgui.h"
#include "backends/imgui_impl_glfw.h"
#include "backends/imgui_impl_vulkan.h"

#define VK_USE_PLATFORM_WIN32_KHR
#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include "ImGuizmo.h"

#include <algorithm>
#include <atomic>
#include <stacktrace>
#include <sstream>
#include <string_view>
#include <limits>
#include <cstdlib>

import Kerberos;

#ifdef _MSC_VER
	// vk::EXTDescriptorBufferExtensionName is deprecated
	#pragma warning(disable : 4996)
#endif

static constexpr std::array validationLayers = {
	"VK_LAYER_KHRONOS_validation"
};

static constexpr std::array requiredDeviceExtensions = {
	vk::KHRSwapchainExtensionName,
	vk::KHRSpirv14ExtensionName,
	vk::KHRSynchronization2ExtensionName,
	vk::KHRCreateRenderpass2ExtensionName,
};

static constexpr std::array optionalDeviceExtensions = {
	vk::EXTDescriptorBufferExtensionName,
	vk::EXTMeshShaderExtensionName,
	vk::EXTShaderObjectExtensionName,
	// Required for Tracy Vulkan GPU profiling
	vk::EXTCalibratedTimestampsExtensionName,
	// Ray Tracing optional extensions
	vk::KHRAccelerationStructureExtensionName,
	vk::KHRBufferDeviceAddressExtensionName,
	vk::KHRDeferredHostOperationsExtensionName,
	vk::KHRRayQueryExtensionName,
	// Optional present pacing
	vk::KHRPresentIdExtensionName,
	vk::KHRPresentWaitExtensionName,
	vk::KHRSwapchainMaintenance1ExtensionName,
#ifdef KBR_DEBUG
	vk::KHRShaderNonSemanticInfoExtensionName,
	vk::GOOGLEHlslFunctionality1ExtensionName,
	vk::GOOGLEUserTypeExtensionName,
#endif
};

#ifdef KBR_DEBUG
constexpr bool enableValidationLayers = true;
#else
constexpr bool enableValidationLayers = false;
#endif

// GPU-assisted validation reports shared-memory data races that the instrumentation
// cannot prove are ordered. FidelityFX's SPD (single pass downsampler) inside the FSR3
// upscaler hits its shared-memory scratch buffers ("spdIntermediateA") on every upscale
// dispatch, although the accesses are ordered by workgroup barriers in the shader. Those
// reports are false positives, so they are dropped here instead of being logged.
//
// A rule only suppresses a message when both the message ID and the FidelityFX debug
// region match, so GPU-assisted validation, the upscaler, and every other validation
// message stay active. Set the switch to false to see the raw reports again.
constexpr bool suppressFfxGpuAvFalsePositives = true;

struct GpuAvSuppressionRule
{
	std::string_view MessageIdPrefix;   // Prefix of VkDebugUtilsMessengerCallbackDataEXT::pMessageIdName
	std::string_view DebugRegionPrefix; // Prefix of the command buffer label FidelityFX uses for its passes
};

constexpr std::array gpuAvSuppressionRules = {
	GpuAvSuppressionRule{
		.MessageIdPrefix = "SharedMemoryDataRace-",
		.DebugRegionPrefix = "Upscaling::FSR3"
	},
};

static bool StartsWith(const char* text, const std::string_view prefix)
{
	return text != nullptr && std::string_view{ text }.starts_with(prefix);
}

// The message text repeats the debug region as "[ Debug region: <name> ]" and the callback
// data carries the recorded command buffer labels, so either source identifies the
// FidelityFX dispatch that produced the report.
static bool MentionsDebugRegion(const vk::DebugUtilsMessengerCallbackDataEXT& callbackData,
                                const std::string_view prefix)
{
	for (uint32_t i = 0; i < callbackData.cmdBufLabelCount; ++i)
	{
		if (StartsWith(callbackData.pCmdBufLabels[i].pLabelName, prefix))
		{
			return true;
		}
	}

	return callbackData.pMessage != nullptr &&
	       std::string_view{ callbackData.pMessage }.find(prefix) != std::string_view::npos;
}

static bool IsSuppressedGpuAvMessage(const vk::DebugUtilsMessengerCallbackDataEXT& callbackData)
{
	if (!suppressFfxGpuAvFalsePositives)
	{
		return false;
	}

	for (const GpuAvSuppressionRule& rule : gpuAvSuppressionRules)
	{
		if (StartsWith(callbackData.pMessageIdName, rule.MessageIdPrefix) &&
		    MentionsDebugRegion(callbackData, rule.DebugRegionPrefix))
		{
			return true;
		}
	}

	return false;
}

static VKAPI_ATTR vk::Bool32 VKAPI_CALL DebugCallback(
	const vk::DebugUtilsMessageSeverityFlagBitsEXT severity,
	const vk::DebugUtilsMessageTypeFlagsEXT type,
	const vk::DebugUtilsMessengerCallbackDataEXT* pCallbackData,
	void*)

{
    const char* messageIdName = pCallbackData->pMessageIdName ? pCallbackData->pMessageIdName : "No message ID name";
	const char* baseMessage = pCallbackData->pMessage ? pCallbackData->pMessage : "No message";

	if (IsSuppressedGpuAvMessage(*pCallbackData))
	{
		static std::atomic<uint32_t> suppressedMessageCount = 0;
		if (suppressedMessageCount.fetch_add(1, std::memory_order_relaxed) == 0)
		{
			Kerberos::Log::CoreTrace(
				"Suppressing FidelityFX FSR3 false-positive validation reports ({}); "
				"see gpuAvSuppressionRules in VulkanContext.cpp",
				messageIdName);
		}

		return vk::False;
	}

	std::stringstream extras;

	// Involved objects
	if (pCallbackData->objectCount > 0) {
        extras << "\nObjects: " << pCallbackData->objectCount;
        for (uint32_t i = 0; i < pCallbackData->objectCount; i++) {
            const auto& obj = pCallbackData->pObjects[i];
            extras << "\n    [" << i << "] " << vk::to_string(obj.objectType) << " 0x" << std::hex << obj.objectHandle
                   << std::dec;
            if (obj.pObjectName) {
                extras << "[" << obj.pObjectName << "]";
            }
        }
    }

	// Command buffer labels
	if (pCallbackData->cmdBufLabelCount > 0) {
        extras << "\nCommand Buffer Labels: " << pCallbackData->cmdBufLabelCount;
        for (uint32_t i = 0; i < pCallbackData->cmdBufLabelCount; i++) {
            const auto& label = pCallbackData->pCmdBufLabels[i];
            extras << "\n    [" << i << "] " << (label.pLabelName ? label.pLabelName : "Unnamed");
        }
    }

	// Queue labels
	if (pCallbackData->queueLabelCount > 0) {
        extras << "\nQueue Labels: " << pCallbackData->queueLabelCount;
        for (uint32_t i = 0; i < pCallbackData->queueLabelCount; i++) {
            const auto& label = pCallbackData->pQueueLabels[i];
            extras << "\n    [" << i << "] " << (label.pLabelName ? label.pLabelName : "Unnamed");
        }
    }

	const std::string fullMessage = std::string(baseMessage) + extras.str();
    const char* message = fullMessage.c_str();

	if (type & vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral) {
		if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose) {
			Kerberos::Log::CoreTrace("General|Verbose: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
		}
		else if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo) {
			Kerberos::Log::CoreInfo("General|Info: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
		}
		else if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning) {
			Kerberos::Log::CoreWarn("General|Warning: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
		}
		else if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eError) {
			Kerberos::Log::CoreError("General|Error: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
            Kerberos::Log::CoreDebug("{}", std::stacktrace::current());
		}
	}
	else if (type & vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation) {
		if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose) {
			Kerberos::Log::CoreTrace("Validation|Verbose: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
		}
		else if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo) {
			Kerberos::Log::CoreInfo("Validation|Info: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
		}
		else if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning) {
			Kerberos::Log::CoreWarn("Validation|Warning: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
		}
		else if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eError) {
			Kerberos::Log::CoreError("Validation|Error: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
            Kerberos::Log::CoreDebug("{}", std::stacktrace::current());
		}
	}
	else if (type & vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance) {
		if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose) {
			Kerberos::Log::CoreTrace("Performance|Verbose: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
		}
		else if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo) {
			Kerberos::Log::CoreInfo("Performance|Info: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
		}
		else if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning) {
			Kerberos::Log::CoreWarn("Performance|Warning: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
		}
		else if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eError) {
			Kerberos::Log::CoreError("Performance|Error: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
            Kerberos::Log::CoreDebug("{}", std::stacktrace::current());
		}
	}
	else if (type & vk::DebugUtilsMessageTypeFlagBitsEXT::eDeviceAddressBinding) {
		if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose) {
			Kerberos::Log::CoreTrace("DeviceAddressBinding|Verbose: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
		}
		else if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo) {
			Kerberos::Log::CoreInfo("DeviceAddressBinding|Info: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
		}
		else if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning) {
			Kerberos::Log::CoreWarn("DeviceAddressBinding|Warning: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
		}
		else if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eError) {
			Kerberos::Log::CoreError("DeviceAddressBinding|Error: {}|{}: {}", pCallbackData->messageIdNumber, messageIdName, message);
            Kerberos::Log::CoreDebug("{}", std::stacktrace::current());
		}
	}
	//std::cerr << "validation layer: type " << to_string(type) << " msg: " << pCallbackData->pMessage << "\n\n";

	return vk::False;
}

namespace {

#ifdef KBR_ENABLE_TRACY

std::array<TracyVkCtx, Kerberos::QueueRoleCount> s_TracyContexts{};
std::array<std::optional<vk::raii::CommandBuffer>, Kerberos::QueueRoleCount> s_TracyCalibrationBuffers{};

#endif

}

namespace Kerberos
{
#if defined(KBR_ENABLE_TRACY)
	TracyVkCtx GetTracyContext(const QueueRole role)
	{
	    return s_TracyContexts[static_cast<std::size_t>(role)];
	}
#endif

	VulkanContext* VulkanContext::s_Instance = nullptr;

	VulkanContext::VulkanContext(GLFWwindow* window,
								 const std::optional<vk::PresentModeKHR> presentModeOverride)
		: m_Window(window)
		, m_PresentModeOverride(presentModeOverride)
	{
		KBR_TRACY_FUNCTION();

		if (s_Instance != nullptr)
		{
			throw std::runtime_error("VulkanContext instance already exists!");
		}
		s_Instance = this;

		CreateInstance();
		SetupDebugMessenger();
		CreateSurface();
		PickPhysicalDevice();
		CreateLogicalDevice();
		CreateAllocator();
		CreateSwapChain();
		CreateSwapChainImageViews();

		CreateColorResources();
		CreateDepthResources();

		CreateCommandPools();
		CreateCommandBuffers();
		CreateSyncObjects();

		CreateImGuiDescriptorPool();
		SetupImGui();
	    
	    SetupTracyGPUProfiling();
	    
	    m_PendingAcquires = CreateOwner<PendingOwnershipTransfers>(m_QueueSelection.Graphics.FamilyIndex, m_QueueSelection.Transfer.FamilyIndex);
	}

	VulkanContext::~VulkanContext()
	{
		m_ImGuiDescriptorSetManager.Clear();

		Cleanup();
	};

	void VulkanContext::PrepareImGuiFrame()
	{
		ImGui_ImplVulkan_NewFrame();
		ImGui_ImplGlfw_NewFrame();
	    
		ImGuiIO& io = ImGui::GetIO();
		if (Input::IsCursorLocked())
			io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
		else
			io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;

		ImGui::NewFrame();

		ImGuizmo::BeginFrame();
	}

	void VulkanContext::RenderImGui()
	{
		ImGui::Render();
	}

	void VulkanContext::BeginSceneFrame() const
    {
		KBR_TRACY_FUNCTION();

		const uint32_t slot = m_FrameIndex;
		m_GraphicsQueue.WaitFor(m_FramePendingValues[slot]);
		m_PresentPacing->WaitForSlot(slot);
		m_DeferredReclaimer->Collect(*this);
		m_VirtualBufferPool->BeginFrameSlot(slot);
	}

	void VulkanContext::RecordSceneCommandBuffer(const RenderPacket& packet)
	{
		KBR_TRACY_FUNCTION();
		KBRAssert(RenderThread::IsRenderThread(), "Scene recording must run on the render thread");

		const uint32_t slot = packet.FrameSlot;
		KBRAssert(slot < m_SceneCommandBuffers.size(), "Invalid scene command buffer slot");

		vk::raii::CommandBuffer& cmd = m_SceneCommandBuffers[slot];
		cmd.reset();
		SetObjectDebugName(cmd, "Scene CommandBuffer " + std::to_string(slot));
		cmd.begin({});

		m_PendingTransferWaitValue = m_PendingAcquires->Drain(cmd);

		Renderer::RecordRenderPacket(packet, cmd);

		cmd.end();
	}

	uint64_t VulkanContext::SubmitScene(const RenderPacket& packet)
	{
		KBR_TRACY_FUNCTION();
		KBRAssert(RenderThread::IsRenderThread(), "Scene submission must run on the render thread");

		const uint32_t slot = packet.FrameSlot;
		const std::array<vk::CommandBufferSubmitInfo, 1> commands{
			vk::CommandBufferSubmitInfo{ .commandBuffer = *m_SceneCommandBuffers[slot] }
		};

		std::array<vk::SemaphoreSubmitInfo, 2> extraSignals{};
		uint32_t extraSignalCount = 0;

		vk::Semaphore mousePickingSemaphore = nullptr;
		uint64_t mousePickingValue = 0;
		if (Renderer::ConsumePendingMousePickingTimelineSignal(mousePickingSemaphore, mousePickingValue))
		{
			extraSignals[extraSignalCount++] = vk::SemaphoreSubmitInfo{
				.semaphore = mousePickingSemaphore,
				.value = mousePickingValue,
				.stageMask = vk::PipelineStageFlagBits2::eAllCommands
			};
		}

		std::array<vk::SemaphoreSubmitInfo, 1> waits{};
		std::span<const vk::SemaphoreSubmitInfo> waitSpan{};
		if (m_QueueSelection.SeparateTransfer && m_PendingTransferWaitValue != 0)
		{
			waits[0] = vk::SemaphoreSubmitInfo{
				.semaphore = m_TransferQueue.GetTimelineSemaphore(),
				.value = m_PendingTransferWaitValue,
				.stageMask = vk::PipelineStageFlagBits2::eAllCommands
			};
			waitSpan = waits;
		}

		const uint64_t sceneValue = m_GraphicsQueue.Submit(
			commands,
			waitSpan,
			std::span{ extraSignals }.first(extraSignalCount));

		m_SceneValues[slot] = sceneValue;
		return sceneValue;
	}

	uint32_t VulkanContext::AcquireBackbuffer(const std::stop_token& stopToken)
	{
		KBR_TRACY_FUNCTION();
		KBRAssert(RenderThread::IsRenderThread(), "Acquire must run on the render thread");

        for (;;)
		{
            if (stopToken.stop_requested())
				return InvalidSwapchainImageIndex;
            
            constexpr uint64_t acquireTimeoutNanoseconds = 100'000'000ull; // 100 ms

			const auto [result, acquiredImageIndex] = m_SwapChain.acquireNextImage(
				acquireTimeoutNanoseconds,
				*m_PresentCompleteSemaphores[m_FrameIndex],
				nullptr);

			if (result == vk::Result::eSuccess || result == vk::Result::eSuboptimalKHR)
			{
				m_CurrentImageIndex = acquiredImageIndex;
				return acquiredImageIndex;
			}

			if (result == vk::Result::eTimeout)
				continue;

			if (result == vk::Result::eErrorOutOfDateKHR)
			{
				RequestSwapchainRecreate();
				return InvalidSwapchainImageIndex;
			}

			throw std::runtime_error("failed to acquire swap chain image!");
		}
	}

	void VulkanContext::RecordCompositeCommandBuffer(const uint32_t imageIndex)
	{
		KBR_TRACY_FUNCTION();
		KBRAssert(RenderThread::IsRenderThread(), "Composite recording must run on the render thread");

		vk::raii::CommandBuffer& cmd = m_CompositeCommandBuffers[m_FrameIndex];
		cmd.reset();
		SetObjectDebugName(cmd, "Composite CommandBuffer " + std::to_string(m_FrameIndex));
		cmd.begin({});

		// The scene wrote FinalImage in an earlier submission on the same queue.
		// Make those writes visible to the ImGui sampling pass.
		constexpr vk::MemoryBarrier2 finalImageBarrier{
			.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
			.srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
			.dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
			.dstAccessMask = vk::AccessFlagBits2::eShaderRead
		};
		cmd.pipelineBarrier2(vk::DependencyInfo{
			.memoryBarrierCount = 1,
			.pMemoryBarriers = &finalImageBarrier
		});

		// Transition the swapchain image to COLOR_ATTACHMENT_OPTIMAL
		TransitionImageLayout(
			m_SwapChainImages[imageIndex],
			vk::ImageLayout::eUndefined,
			vk::ImageLayout::eColorAttachmentOptimal,
			{},
			vk::AccessFlagBits2::eColorAttachmentWrite,
			vk::PipelineStageFlagBits2::eColorAttachmentOutput,
			vk::PipelineStageFlagBits2::eColorAttachmentOutput,
			vk::ImageAspectFlagBits::eColor);

		// Transition the multisampled color image to COLOR_ATTACHMENT_OPTIMAL
		TransitionImageLayout(
			m_ColorImage,
			vk::ImageLayout::eUndefined,
			vk::ImageLayout::eColorAttachmentOptimal,
			vk::AccessFlagBits2::eColorAttachmentWrite,
			vk::AccessFlagBits2::eColorAttachmentWrite,
			vk::PipelineStageFlagBits2::eColorAttachmentOutput,
			vk::PipelineStageFlagBits2::eColorAttachmentOutput,
			vk::ImageAspectFlagBits::eColor);

		// Transition the depth image to DEPTH_STENCIL_ATTACHMENT_OPTIMAL
		TransitionImageLayout(
			m_DepthImage,
			vk::ImageLayout::eUndefined,
			vk::ImageLayout::eDepthAttachmentOptimal,
			vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
			vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
			vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
			vk::PipelineStageFlagBits2::eEarlyFragmentTests | vk::PipelineStageFlagBits2::eLateFragmentTests,
			vk::ImageAspectFlagBits::eDepth);

		constexpr vk::ClearValue clearColor = vk::ClearColorValue(0.0f, 0.0f, 0.0f, 1.0f);
		constexpr vk::ClearValue clearDepth = vk::ClearDepthStencilValue{ .depth = 1.0f, .stencil = 0 };

		vk::RenderingAttachmentInfo attachmentInfo = {
			.imageView = m_ColorImageView,
			.imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
			.resolveMode = vk::ResolveModeFlagBits::eAverage,
			.resolveImageView = m_SwapChainImageViews[imageIndex],
			.resolveImageLayout = vk::ImageLayout::eColorAttachmentOptimal,
			.loadOp = vk::AttachmentLoadOp::eClear,
			.storeOp = vk::AttachmentStoreOp::eStore,
			.clearValue = clearColor
		};

		vk::RenderingAttachmentInfo depthAttachmentInfo = {
			.imageView = m_DepthImageView,
			.imageLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal,
			.loadOp = vk::AttachmentLoadOp::eClear,
			.storeOp = vk::AttachmentStoreOp::eDontCare,
			.clearValue = clearDepth
		};

		const vk::RenderingInfo renderingInfo = {
			.renderArea = { .offset = { .x = 0, .y = 0 }, .extent = m_SwapChainExtent },
			.layerCount = 1,
			.colorAttachmentCount = 1,
			.pColorAttachments = &attachmentInfo,
			.pDepthAttachment = &depthAttachmentInfo
		};

		cmd.beginRendering(renderingInfo);
		ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), *cmd);
		cmd.endRendering();

		RecordWindowCapture(cmd, imageIndex);

#if defined(KBR_ENABLE_TRACY)
		KBR_TRACY_GPU_COLLECT(GetTracyContext(QueueRole::Graphics), *cmd);
#endif

		cmd.end();
	}

	bool VulkanContext::SubmitComposite(const uint32_t imageIndex)
	{
		KBR_TRACY_FUNCTION();
		KBRAssert(RenderThread::IsRenderThread(), "Composite submission must run on the render thread");

		const std::array<vk::CommandBufferSubmitInfo, 1> commands{
			vk::CommandBufferSubmitInfo{ .commandBuffer = *m_CompositeCommandBuffers[m_FrameIndex] }
		};

		const std::array<vk::SemaphoreSubmitInfo, 1> waits{
			vk::SemaphoreSubmitInfo{
				.semaphore = *m_PresentCompleteSemaphores[m_FrameIndex],
				.value = 0,
				.stageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput
			}
		};

		const std::array<vk::SemaphoreSubmitInfo, 1> signals{
			vk::SemaphoreSubmitInfo{
				.semaphore = *m_RenderFinishedSemaphores[imageIndex],
				.value = 0,
				.stageMask = vk::PipelineStageFlagBits2::eAllCommands
			}
		};

		const uint64_t compositeValue = m_GraphicsQueue.Submit(commands, waits, signals);
		m_FramePendingValues[m_FrameIndex] = compositeValue;
		m_FrameCount++;

		m_MemoryBudget.UpdateMemoryBudgetInfo();
		return true;
	}

	void VulkanContext::MarkSceneSubmittedWithoutComposite(const uint32_t slot)
	{
		KBRAssert(slot < m_FramePendingValues.size(), "Invalid frame slot");
		m_FramePendingValues[slot] = m_SceneValues[slot];
	}

	void VulkanContext::PaceBeforeAcquire(const std::stop_token& stopToken) const
    {
		KBR_TRACY_FUNCTION();
		KBRAssert(RenderThread::IsRenderThread(), "Present pacing must run on the render thread");
		m_PresentPacing->PaceBeforeAcquire(stopToken);
	}

	void VulkanContext::Present(const uint32_t imageIndex)
	{
		KBR_TRACY_FUNCTION();
		KBRAssert(RenderThread::IsRenderThread(), "Present must run on the render thread");

		vk::PresentInfoKHR presentInfo{
			.waitSemaphoreCount = 1,
			.pWaitSemaphores = &*m_RenderFinishedSemaphores[imageIndex],
			.swapchainCount = 1,
			.pSwapchains = &*m_SwapChain,
			.pImageIndices = &imageIndex
		};

		m_PresentPacing->PreparePresent(presentInfo, m_FrameIndex);

		try
		{
			const vk::Result result = m_PresentQueue.Present(presentInfo);
			if (result == vk::Result::eErrorOutOfDateKHR || result == vk::Result::eSuboptimalKHR)
			{
				m_PresentPacing->OnPresentFailed(m_FrameIndex);
				RequestSwapchainRecreate();
			}
			else if (result != vk::Result::eSuccess)
			{
				m_PresentPacing->OnPresentFailed(m_FrameIndex);
				throw std::runtime_error("failed to present swap chain image!");
			}
		}
		catch (const vk::OutOfDateKHRError&)
		{
			m_PresentPacing->OnPresentFailed(m_FrameIndex);
			RequestSwapchainRecreate();
		}
	}

	void VulkanContext::RequestWindowCapture(std::filesystem::path path)
	{
		KBRAssert(!RenderThread::IsRenderThread(), "Window capture requests must come from the main thread");

		const vk::Extent2D extent = m_SwapChainExtent;
		if (extent.width == 0 || extent.height == 0)
			throw std::runtime_error("Cannot capture the window: the swapchain has a zero size");
		if (m_SwapChainImageFormat != vk::Format::eB8G8R8A8Unorm &&
			m_SwapChainImageFormat != vk::Format::eR8G8B8A8Unorm)
			throw std::runtime_error("Cannot capture the window: unsupported swapchain format");

		const vk::DeviceSize size = static_cast<vk::DeviceSize>(extent.width) * extent.height * 4;

		std::scoped_lock lock{ m_WindowCaptureMutex };
		if (m_WindowCaptureRequested || m_WindowCaptureInFlight)
			throw std::runtime_error("A window capture is already pending");

		m_WindowCaptureBuffer = nullptr;
		m_WindowCaptureMemory = nullptr;
		::CreateBuffer(m_Device,
		               size,
		               vk::BufferUsageFlagBits::eTransferDst,
		               vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent,
		               m_WindowCaptureBuffer,
		               m_WindowCaptureMemory);

		m_WindowCapturePath = std::move(path);
		m_WindowCaptureWidth = extent.width;
		m_WindowCaptureHeight = extent.height;
		m_WindowCaptureFormat = m_SwapChainImageFormat;
		m_WindowCaptureError.clear();
		m_WindowCaptureRequested = true;
	}

	VulkanContext::WindowCaptureStatus VulkanContext::GetWindowCaptureStatus() const
	{
		std::scoped_lock lock{ m_WindowCaptureMutex };
		return WindowCaptureStatus{
			.Pending = m_WindowCaptureRequested || m_WindowCaptureInFlight,
			.Path = m_WindowCapturePath.generic_string(),
			.Error = m_WindowCaptureError,
			.Width = m_WindowCaptureWidth,
			.Height = m_WindowCaptureHeight,
			.Serial = m_WindowCaptureSerial,
		};
	}

	void VulkanContext::RecordWindowCapture(const vk::raii::CommandBuffer& cmd, const uint32_t imageIndex)
	{
		bool capture = false;
		uint32_t width = 0;
		uint32_t height = 0;
		{
			std::scoped_lock lock{ m_WindowCaptureMutex };
			capture = m_WindowCaptureRequested;
			if (capture)
			{
				m_WindowCaptureRequested = false;
				m_WindowCaptureInFlight = true;
				width = m_WindowCaptureWidth;
				height = m_WindowCaptureHeight;
			}
		}

		if (!capture)
		{
			TransitionImageLayout(
				m_SwapChainImages[imageIndex],
				vk::ImageLayout::eColorAttachmentOptimal,
				vk::ImageLayout::ePresentSrcKHR,
				vk::AccessFlagBits2::eColorAttachmentWrite,
				{},
				vk::PipelineStageFlagBits2::eColorAttachmentOutput,
				vk::PipelineStageFlagBits2::eBottomOfPipe,
				vk::ImageAspectFlagBits::eColor);
			return;
		}

		if (width != m_SwapChainExtent.width || height != m_SwapChainExtent.height ||
			*m_WindowCaptureBuffer == nullptr)
		{
			std::scoped_lock lock{ m_WindowCaptureMutex };
			m_WindowCaptureError = "The window size changed before the capture was recorded";
			m_WindowCaptureInFlight = false;
			TransitionImageLayout(
				m_SwapChainImages[imageIndex],
				vk::ImageLayout::eColorAttachmentOptimal,
				vk::ImageLayout::ePresentSrcKHR,
				vk::AccessFlagBits2::eColorAttachmentWrite,
				{},
				vk::PipelineStageFlagBits2::eColorAttachmentOutput,
				vk::PipelineStageFlagBits2::eBottomOfPipe,
				vk::ImageAspectFlagBits::eColor);
			return;
		}

		TransitionImageLayout(
			m_SwapChainImages[imageIndex],
			vk::ImageLayout::eColorAttachmentOptimal,
			vk::ImageLayout::eTransferSrcOptimal,
			vk::AccessFlagBits2::eColorAttachmentWrite,
			vk::AccessFlagBits2::eTransferRead,
			vk::PipelineStageFlagBits2::eColorAttachmentOutput,
			vk::PipelineStageFlagBits2::eTransfer,
			vk::ImageAspectFlagBits::eColor);

		const vk::BufferImageCopy copyRegion{
			.bufferOffset = 0,
			.bufferRowLength = 0,
			.bufferImageHeight = 0,
			.imageSubresource = { .aspectMask = vk::ImageAspectFlagBits::eColor,
			                      .mipLevel = 0,
			                      .baseArrayLayer = 0,
			                      .layerCount = 1 },
			.imageOffset = { .x = 0, .y = 0, .z = 0 },
			.imageExtent = { .width = width, .height = height, .depth = 1 }
		};
		cmd.copyImageToBuffer(m_SwapChainImages[imageIndex],
		                      vk::ImageLayout::eTransferSrcOptimal,
		                      *m_WindowCaptureBuffer,
		                      copyRegion);

		TransitionImageLayout(
			m_SwapChainImages[imageIndex],
			vk::ImageLayout::eTransferSrcOptimal,
			vk::ImageLayout::ePresentSrcKHR,
			vk::AccessFlagBits2::eTransferRead,
			{},
			vk::PipelineStageFlagBits2::eTransfer,
			vk::PipelineStageFlagBits2::eBottomOfPipe,
			vk::ImageAspectFlagBits::eColor);
	}

	void VulkanContext::CompleteWindowCapture(const uint64_t compositeTimelineValue)
	{
		KBRAssert(RenderThread::IsRenderThread(), "Window captures must complete on the render thread");

		std::filesystem::path path;
		uint32_t width = 0;
		uint32_t height = 0;
		vk::Format format = vk::Format::eUndefined;
		{
			std::scoped_lock lock{ m_WindowCaptureMutex };
			if (!m_WindowCaptureInFlight)
				return;
			path = m_WindowCapturePath;
			width = m_WindowCaptureWidth;
			height = m_WindowCaptureHeight;
			format = m_WindowCaptureFormat;
		}

		m_GraphicsQueue.WaitFor(compositeTimelineValue);

		std::string error;
		std::vector<uint8_t> rgba;
		bool written = false;
		if (*m_WindowCaptureMemory == nullptr || width == 0 || height == 0)
		{
			error = "The window capture buffer is not available";
		}
		else
		{
			const vk::DeviceSize size = static_cast<vk::DeviceSize>(width) * height * 4;
			const void* mapped = m_WindowCaptureMemory.mapMemory(0, size);
			const auto* pixels = static_cast<const uint8_t*>(mapped);
			if (format == vk::Format::eB8G8R8A8Unorm)
				rgba = BgraToRgba(pixels, static_cast<size_t>(width) * height);
			else
				rgba.assign(pixels, pixels + size);
			m_WindowCaptureMemory.unmapMemory();
			written = WriteScreenshotPng(path, width, height, rgba, error);
		}

		std::scoped_lock lock{ m_WindowCaptureMutex };
		if (!written && error.empty())
			error = "Unknown screenshot failure";
		m_WindowCaptureError = written ? std::string{} : error;
		m_WindowCaptureBuffer = nullptr;
		m_WindowCaptureMemory = nullptr;
		m_WindowCaptureInFlight = false;
		++m_WindowCaptureSerial;
	}

	void VulkanContext::PresentPlatformWindows()
	{
		KBR_TRACY_FUNCTION();
		KBRAssert(!RenderThread::IsRenderThread(), "Platform windows must present on the main thread");

		const ImGuiIO& io = ImGui::GetIO();
		if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
		{
			ImGui::UpdatePlatformWindows();
			ImGui::RenderPlatformWindowsDefault();
		}
	}

	void VulkanContext::RequestSwapchainRecreate()
	{
		m_SwapchainRecreateRequested.store(true, std::memory_order_release);
	}

	bool VulkanContext::IsSwapchainRecreateRequested() const
	{
		return m_SwapchainRecreateRequested.load(std::memory_order_acquire);
	}

	void VulkanContext::HandleSwapchainRecreateOnMain()
	{
		KBR_TRACY_FUNCTION();
		KBRAssert(!RenderThread::IsRenderThread(), "Swapchain recreation must run on the main thread");

		if (m_SwapchainRecreateRequested.exchange(false, std::memory_order_acq_rel))
			RecreateSwapchain();
	}

	void VulkanContext::AdvanceFrame()
	{
		KBRAssert(!RenderThread::IsRenderThread(), "Frame advancement must run on the main thread");
		m_FrameIndex = (m_FrameIndex + 1) % VulkanContext::MaxFramesInFlight;
	}

    vk::raii::CommandBuffer VulkanContext::BeginSingleTimeCommands() const
	{
		KBR_TRACY_FUNCTION();

		const vk::CommandBufferAllocateInfo allocInfo{
			.commandPool = *m_GraphicsCommandPool,
			.level = vk::CommandBufferLevel::ePrimary,
			.commandBufferCount = 1
		};
		vk::raii::CommandBuffer commandBuffer = std::move(vk::raii::CommandBuffers(m_Device, allocInfo).front());

		constexpr vk::CommandBufferBeginInfo beginInfo{
			.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit
		};
		commandBuffer.begin(beginInfo);
		return commandBuffer;
	}

   void VulkanContext::EndSingleTimeCommands(const vk::raii::CommandBuffer& commandBuffer,
		const vk::raii::Semaphore* signalTimelineSemaphore,
		const uint64_t signalTimelineValue) const
	{
		KBR_TRACY_FUNCTION();

		commandBuffer.end();

	    std::array<vk::SemaphoreSubmitInfo, 1> additionalSignals{};
	    std::span<const vk::SemaphoreSubmitInfo> signalSpan{};
	    if (signalTimelineSemaphore != nullptr)
	    {
	        additionalSignals[0] = vk::SemaphoreSubmitInfo{
	            .semaphore = **signalTimelineSemaphore,
                .value = signalTimelineValue,
                .stageMask = vk::PipelineStageFlagBits2::eAllCommands
            };
	        signalSpan = additionalSignals;
	    }

	    const std::array<vk::CommandBufferSubmitInfo, 1> commands{
	        vk::CommandBufferSubmitInfo{ .commandBuffer = *commandBuffer }
	    };
	    m_GraphicsQueue.WaitFor(m_GraphicsQueue.Submit(commands, {}, signalSpan));
	}

	void VulkanContext::Submit(const OperationType type, const std::function<void(const vk::raii::CommandBuffer&)>& cmd) const 
	{
		KBR_TRACY_FUNCTION();
	    
	    const QueueRole role = ToQueueRole(type);
	    VulkanQueue& queue = GetQueue(role);

	    const vk::CommandBufferAllocateInfo allocInfo{
	        .commandPool = GetCommandPool(role),
            .level = vk::CommandBufferLevel::ePrimary,
            .commandBufferCount = 1
        };
	    const vk::raii::CommandBuffer commandBuffer =
            std::move(vk::raii::CommandBuffers(m_Device, allocInfo).front());

	    constexpr vk::CommandBufferBeginInfo beginInfo{
	        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit
        };
	    commandBuffer.begin(beginInfo);
	    cmd(commandBuffer);
	    commandBuffer.end();

	    const std::array<vk::CommandBufferSubmitInfo, 1> commands{
	        vk::CommandBufferSubmitInfo{ .commandBuffer = *commandBuffer }
	    };

	    queue.WaitFor(queue.Submit(commands));
	}

    QueueRole VulkanContext::ToQueueRole(const OperationType type)
    {
	    switch (type)
	    {
	    case OperationType::Graphics: return QueueRole::Graphics;
	    case OperationType::Compute:  return QueueRole::Compute;
	    case OperationType::Transfer: return QueueRole::Transfer;
	    }
	    KBRAssert(false, "Unsupported operation type");
	    return QueueRole::Graphics;
    }

    vk::CommandPool VulkanContext::GetCommandPool(const QueueRole role) const
	{
	    switch (role)
	    {
	    case QueueRole::Graphics:
	    case QueueRole::Present:  return *m_GraphicsCommandPool;
	    case QueueRole::Compute:  return *m_ComputeCommandPool;
	    case QueueRole::Transfer: return *m_TransferCommandPool;
	    default:                  return *m_GraphicsCommandPool;
	    }
	}

    vk::raii::CommandBuffer VulkanContext::BeginSingleTimeCommands(const OperationType type) const 
	{
		KBR_TRACY_FUNCTION();

	    const QueueRole role = ToQueueRole(type);

	    const vk::CommandBufferAllocateInfo allocInfo{
	        .commandPool = GetCommandPool(role),
            .level = vk::CommandBufferLevel::ePrimary,
            .commandBufferCount = 1
        };
	    vk::raii::CommandBuffer commandBuffer =
            std::move(vk::raii::CommandBuffers(m_Device, allocInfo).front());

	    constexpr vk::CommandBufferBeginInfo beginInfo{
	        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit
        };
	    commandBuffer.begin(beginInfo);
	    return commandBuffer;
	}

	void VulkanContext::EndSingleTimeCommands(const vk::raii::CommandBuffer& commandBuffer, const OperationType type) const 
	{
		KBR_TRACY_FUNCTION();

	    commandBuffer.end();

	    std::array<vk::CommandBufferSubmitInfo, 1> commands{
	        vk::CommandBufferSubmitInfo{ .commandBuffer = *commandBuffer }
	    };

	    VulkanQueue& queue = GetQueue(ToQueueRole(type));
	    queue.WaitFor(queue.Submit(commands));
	}

	void VulkanContext::CopyBuffer(
		const vk::Buffer& srcBuffer,
		const vk::Buffer& dstBuffer,
		const vk::DeviceSize size,
		const vk::DeviceSize srcOffset,
		const vk::DeviceSize dstOffset,
		const vk::raii::Semaphore* waitSemaphore,
		const vk::raii::Semaphore* signalSemaphore
	) const
	{
		KBR_TRACY_FUNCTION();

		// Synchronous copies stay on the graphics queue. A host wait after a
		// transfer-queue copy is not a device memory dependency, so the first
		// graphics use of the destination would still need an acquire barrier.
		// Runtime uploads go through TransferStream instead.
		const QueueRole role = QueueRole::Graphics;
		VulkanQueue& queue = GetQueue(role);

		const vk::CommandBufferAllocateInfo allocInfo{
			.commandPool = GetCommandPool(role),
			.level = vk::CommandBufferLevel::ePrimary,
			.commandBufferCount = 1
		};
		const vk::raii::CommandBuffer copyCmd =
			std::move(m_Device.allocateCommandBuffers(allocInfo).front());

		copyCmd.begin({ .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit });
		copyCmd.copyBuffer(srcBuffer, dstBuffer, vk::BufferCopy{
			.srcOffset = srcOffset,
			.dstOffset = dstOffset,
			.size = size
		});
		copyCmd.end();

	    std::array<vk::SemaphoreSubmitInfo, 1> waits{};
	    std::span<const vk::SemaphoreSubmitInfo> waitSpan{};
	    if (waitSemaphore != nullptr)
	    {
	        waits[0] = vk::SemaphoreSubmitInfo{
	            .semaphore = **waitSemaphore,
                .value = 0,
                .stageMask = vk::PipelineStageFlagBits2::eTransfer
            };
	        waitSpan = waits;
	    }

	    std::array<vk::SemaphoreSubmitInfo, 1> signals{};
	    std::span<const vk::SemaphoreSubmitInfo> signalSpan{};
	    if (signalSemaphore != nullptr)
	    {
	        signals[0] = vk::SemaphoreSubmitInfo{
	            .semaphore = **signalSemaphore,
                .value = 0,
                .stageMask = vk::PipelineStageFlagBits2::eAllCommands
            };
	        signalSpan = signals;
	    }

	    const std::array<vk::CommandBufferSubmitInfo, 1> commands{
	        vk::CommandBufferSubmitInfo{ .commandBuffer = *copyCmd }
	    };
	    queue.WaitFor(queue.Submit(commands, waitSpan, signalSpan));
	}

	void VulkanContext::TransitionImageLayout(const vk::raii::Image& image, const vk::ImageLayout oldLayout, const vk::ImageLayout newLayout, const uint32_t mipLevels) const
	{
		KBR_TRACY_FUNCTION();

		const auto commandBuffer = BeginSingleTimeCommands();

		vk::ImageMemoryBarrier2 barrier = {
			.oldLayout = oldLayout,
			.newLayout = newLayout,
			.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.image = image,
			.subresourceRange = {
				.aspectMask = vk::ImageAspectFlagBits::eColor,
				.baseMipLevel = 0,
				.levelCount = mipLevels,
				.baseArrayLayer = 0,
				.layerCount = 1
			}
		};

		if (oldLayout == vk::ImageLayout::eUndefined && newLayout == vk::ImageLayout::eTransferDstOptimal) {
			barrier.srcAccessMask = {};
			barrier.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;

			barrier.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe;
			barrier.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
		}
		else if (oldLayout == vk::ImageLayout::eTransferDstOptimal && newLayout == vk::ImageLayout::eShaderReadOnlyOptimal) {
			barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
			barrier.dstAccessMask = vk::AccessFlagBits2::eShaderRead;

			barrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
			barrier.dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader;
		}
		else {
			throw std::invalid_argument("unsupported layout transition!");
		}

		const vk::DependencyInfo dependencyInfo = {
			.dependencyFlags = {},
			.imageMemoryBarrierCount = 1,
			.pImageMemoryBarriers = &barrier
		};

		commandBuffer.pipelineBarrier2(dependencyInfo);

		EndSingleTimeCommands(commandBuffer);
	}

	void VulkanContext::TransitionImageLayout(const vk::raii::CommandBuffer& copyCmd,
	                                          const vk::raii::Image& image,
	                                          const vk::ImageLayout oldLayout, 
	                                          const vk::ImageLayout newLayout, 
	                                          const vk::ImageSubresourceRange& subresourceRange,
	                                          const vk::PipelineStageFlags2 srcStageMask, 
	                                          const vk::PipelineStageFlags2 dstStageMask)
    {
		KBR_TRACY_FUNCTION();

		vk::ImageMemoryBarrier2 barrier = {
			.oldLayout = oldLayout,
			.newLayout = newLayout,
			.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.image = image,
			.subresourceRange = subresourceRange
		};

		switch (oldLayout)
		{
		case vk::ImageLayout::eUndefined:
			// Image layout is undefined (or does not matter)
			// Only valid as initial layout
			// No flags required, listed only for completeness
			barrier.srcAccessMask = {};
			break;

		case vk::ImageLayout::ePreinitialized:
			// Image is preinitialized
			// Only valid as initial layout for linear images, preserves memory contents
			// Make sure host writes have been finished
			barrier.srcAccessMask = vk::AccessFlagBits2::eHostWrite;
			break;

		case vk::ImageLayout::eColorAttachmentOptimal:
			// Image is a color attachment
			// Make sure any writes to the color buffer have been finished
			barrier.srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite;
			break;

		case vk::ImageLayout::eDepthStencilAttachmentOptimal:
			// Image is a depth/stencil attachment
			// Make sure any writes to the depth/stencil buffer have been finished
			barrier.srcAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
			break;

		case vk::ImageLayout::eTransferSrcOptimal:
			// Image is a transfer source
			// Make sure any reads from the image have been finished
			barrier.srcAccessMask = vk::AccessFlagBits2::eTransferRead;
			break;

		case vk::ImageLayout::eTransferDstOptimal:
			// Image is a transfer destination
			// Make sure any writes to the image have been finished
			barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
			break;

		case vk::ImageLayout::eShaderReadOnlyOptimal:
			// Image is read by a shader
			// Make sure any shader reads from the image have been finished
			barrier.srcAccessMask = vk::AccessFlagBits2::eShaderRead;
			break;
		default:
			throw std::invalid_argument("unsupported layout transition!");
		}

		switch (newLayout)
		{
		case vk::ImageLayout::eTransferDstOptimal:
			// Image will be used as a transfer destination
			// Make sure any writes to the image have been finished
			barrier.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
			break;

		case vk::ImageLayout::eTransferSrcOptimal:
			// Image will be used as a transfer source
			// Make sure any reads from the image have been finished
			barrier.dstAccessMask = vk::AccessFlagBits2::eTransferRead;
			break;

		case vk::ImageLayout::eColorAttachmentOptimal:
			// Image will be used as a color attachment
			// Make sure any writes to the color buffer have been finished
			barrier.dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite;
			break;

		case vk::ImageLayout::eDepthStencilAttachmentOptimal:
			// Image layout will be used as a depth/stencil attachment
			// Make sure any writes to depth/stencil buffer have been finished
			barrier.dstAccessMask = barrier.dstAccessMask | vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
			break;

		case vk::ImageLayout::eShaderReadOnlyOptimal:
			// Image will be read in a shader (sampler, input attachment)
			// Make sure any writes to the image have been finished.
			barrier.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
			break;
		default:
			throw std::invalid_argument("unsupported layout transition!");
		}

		barrier.srcStageMask = srcStageMask;
		barrier.dstStageMask = dstStageMask;

		copyCmd.pipelineBarrier2(
			vk::DependencyInfo{
				.dependencyFlags = {},
				.imageMemoryBarrierCount = 1,
				.pImageMemoryBarriers = &barrier
			}
		);
	}

	vk::Format VulkanContext::FindSupportedFormat(
		const std::vector<vk::Format>& candidates,
		const vk::ImageTiling tiling,
		const vk::FormatFeatureFlags features) const
	{
		for (const vk::Format format : candidates)
		{
			const vk::FormatProperties2 props = GetFormatProperties(format);

			if (tiling == vk::ImageTiling::eLinear && (props.formatProperties.linearTilingFeatures & features) == features)
			{
				return format;
			}
			if (tiling == vk::ImageTiling::eOptimal && (props.formatProperties.optimalTilingFeatures & features) == features)
			{
				return format;
			}
		}

		throw std::runtime_error("Failed to find supported format!");
	}

    void VulkanContext::UploadBufferSync(const GPUBuffer& destination, const std::span<const std::byte> data) const
    {
	    if (data.empty())
	    {
	        return;
	    }

	    VirtualBufferPool& pool = *m_VirtualBufferPool;

        const auto staging = pool.Allocate(BufferClass::Staging, BufferLifetime::Transient,
                                           data.size(), m_FrameIndex);
	    KBRAssert(staging.has_value(), "Failed to allocate staging buffer for UploadBufferSync");
        
	    std::memcpy(pool.Map(*staging), data.data(), data.size());
	    pool.Flush(*staging, 0, data.size());
	    
	    CopyBuffer(staging->Buffer, destination.Buffer, data.size(),
	               staging->Offset, destination.Offset);
    }

    uint32_t VulkanContext::GetMaxFramesInFlight()
    {
		return MaxFramesInFlight;
	}

	void VulkanContext::WaitIdle() const
	{
		KBR_TRACY_FUNCTION();

	    m_GraphicsQueue.WaitFor(m_GraphicsQueue.LastSubmittedValue());
	    m_ComputeQueue.WaitFor(m_ComputeQueue.LastSubmittedValue());
	    m_TransferQueue.WaitFor(m_TransferQueue.LastSubmittedValue());
	}

	void VulkanContext::SetObjectDebugName(const uint64_t objectHandle, const vk::ObjectType objectType,
	                                       const std::string& name) const
	{
#ifdef KBR_DEBUG
		const vk::DebugUtilsObjectNameInfoEXT nameInfo{
			.objectType = objectType,
			.objectHandle = objectHandle,
			.pObjectName = name.c_str()
		};

		m_Device.setDebugUtilsObjectNameEXT(nameInfo);
#else
		(void)objectHandle;
		(void)objectType;
		(void)name;
#endif
	}

	void VulkanContext::SetObjectDebugName(const VmaAllocation allocation, const std::string& name) const
	{
#ifdef KBR_DEBUG
		vmaSetAllocationName(m_Allocator.get(), allocation, name.c_str());
#else
		(void)allocation;
		(void)name;
#endif
	}

	MemoryBudgetInfo VulkanContext::GetMemoryBudgetInfo() const
	{
		return m_MemoryBudget.GetMemoryBudgetInfo();
	}

	vk::raii::Device& VulkanContext::GetDevice()
	{
		return m_Device;
	}

	vk::raii::PhysicalDevice& VulkanContext::GetPhysicalDevice()
	{
		return m_PhysicalDevice;
	}

	vk::PhysicalDeviceProperties2 VulkanContext::GetProperties() const
	{
		return m_PhysicalDevice.getProperties2();
	}

	vk::PhysicalDeviceMemoryProperties2 VulkanContext::GetMemoryProperties() const
	{
		return m_PhysicalDevice.getMemoryProperties2();
	}

	vk::FormatProperties2 VulkanContext::GetFormatProperties(const vk::Format format) const
	{
		return m_PhysicalDevice.getFormatProperties2(format);
	}

	vk::SampleCountFlagBits VulkanContext::GetMaxMSAASamples() const
	{
		return m_MaxMSAASamples;
	}

	float VulkanContext::GetMaxAnisotropy() const 
	{
		return m_PhysicalDevice.getProperties2().properties.limits.maxSamplerAnisotropy;
	}

    const VulkanContext::QueueSelection& VulkanContext::GetQueueSelection() const
    {
        return m_QueueSelection;
    }

    bool VulkanContext::HasAsyncComputeQueue() const
    {
        return m_QueueSelection.AsyncCompute;
    }

    bool VulkanContext::HasDedicatedTransferQueue() const
    {
        return m_QueueSelection.DedicatedTransfer;
    }

    void VulkanContext::FramebufferResized(uint32_t /*width*/, uint32_t /*height*/)
	{
		RequestSwapchainRecreate();
	}

	void VulkanContext::CreateInstance()
	{
		constexpr vk::ApplicationInfo appInfo{
			.pApplicationName = "Hello Triangle",
			.applicationVersion = VK_MAKE_VERSION(1, 0, 0),
			.pEngineName = "No Engine",
			.engineVersion = VK_MAKE_VERSION(1, 0, 0),
			.apiVersion = vk::ApiVersion14
		};

		std::vector<char const*> requiredLayers;
		if (enableValidationLayers) {
			requiredLayers.assign(validationLayers.begin(), validationLayers.end());
		}

		// Check if the required layers are supported by the Vulkan implementation.
		auto layerProperties = m_Context.enumerateInstanceLayerProperties();
		if (std::ranges::any_of(requiredLayers, [&layerProperties](auto const& requiredLayer) {
			return std::ranges::none_of(layerProperties,
			                            [requiredLayer](auto const& layerProperty)
			                            { return strcmp(layerProperty.layerName, requiredLayer) == 0; });
		}))
		{
			throw std::runtime_error("One or more required layers are not supported!");
		}

		const auto requiredExtensions = GetRequiredExtensions();

		// Check if the required extensions are supported by the Vulkan implementation.
		auto extensionProperties = m_Context.enumerateInstanceExtensionProperties();
		for (auto const& requiredExtension : requiredExtensions)
		{
			if (std::ranges::none_of(extensionProperties,
			                         [requiredExtension](auto const& extensionProperty)
			                         { return strcmp(extensionProperty.extensionName, requiredExtension) == 0; }))
			{
				throw std::runtime_error("Required extension not supported: " + std::string(requiredExtension));
			}
		}

#ifdef KBR_DEBUG
		// In debug mode, we would always like to see shader printf's and synchronization validation errors,
		// the rest is enough to see when configured via the Vulkan Configurator
		constexpr std::array<vk::ValidationFeatureEnableEXT, 2> enabledValidationFeatures = {
			vk::ValidationFeatureEnableEXT::eDebugPrintf,
			vk::ValidationFeatureEnableEXT::eSynchronizationValidation
		};

		const vk::ValidationFeaturesEXT validationFeatures{
			.enabledValidationFeatureCount = static_cast<uint32_t>(enabledValidationFeatures.size()),
            .pEnabledValidationFeatures = enabledValidationFeatures.data()
		};
#else
        constexpr vk::ValidationFeaturesEXT validationFeatures{};
#endif

		constexpr uint32_t shaderDebugPrintfBufferSize = 1024 * 1024; // 1 MB

		const vk::LayerSettingEXT layerSetting{
			.pLayerName = "VK_LAYER_KHRONOS_validation",
			.pSettingName = "printf_buffer_size",
			.type = vk::LayerSettingTypeEXT::eUint32,
			.valueCount = 1,
			.pValues = &shaderDebugPrintfBufferSize,
		};

		const vk::LayerSettingsCreateInfoEXT layerSettingsCreateInfo{
			.pNext = &validationFeatures,
			.settingCount = 1,
			.pSettings = &layerSetting
		};

		const vk::InstanceCreateInfo createInfo{
			.pNext = &layerSettingsCreateInfo,
			.pApplicationInfo = &appInfo,
			.enabledLayerCount = static_cast<uint32_t>(requiredLayers.size()),
			.ppEnabledLayerNames = requiredLayers.data(),
			.enabledExtensionCount = static_cast<uint32_t>(requiredExtensions.size()),
			.ppEnabledExtensionNames = requiredExtensions.data()
		};

		m_Instance = vk::raii::Instance{ m_Context, createInfo };
	}

	void VulkanContext::SetupDebugMessenger() {
		if (!enableValidationLayers) 
			return;

		constexpr vk::DebugUtilsMessageSeverityFlagsEXT severityFlags(vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose | vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo | vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning | vk::DebugUtilsMessageSeverityFlagBitsEXT::eError);
		constexpr vk::DebugUtilsMessageTypeFlagsEXT    messageTypeFlags(vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral | vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance | vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation | vk::DebugUtilsMessageTypeFlagBitsEXT::eDeviceAddressBinding);
		constexpr vk::DebugUtilsMessengerCreateInfoEXT debugUtilsMessengerCreateInfoEXT{
			.messageSeverity = severityFlags,
			.messageType = messageTypeFlags,
			.pfnUserCallback = &DebugCallback
		};

		m_DebugMessenger = m_Instance.createDebugUtilsMessengerEXT(debugUtilsMessengerCreateInfoEXT);
	}

	void VulkanContext::CreateSurface()
	{
		VkSurfaceKHR surface;
		if (glfwCreateWindowSurface(static_cast<VkInstance>(*m_Instance), m_Window, nullptr, &surface) != VK_SUCCESS) {
			throw std::runtime_error("failed to create window surface!");
		}
		m_Surface = vk::raii::SurfaceKHR{ m_Instance, surface };
	}

	void VulkanContext::PickPhysicalDevice()
	{
		const auto devices = m_Instance.enumeratePhysicalDevices();
		if (devices.empty())
		{
			throw std::runtime_error("Failed to find GPUs with Vulkan support!");
		}

		for (const vk::raii::PhysicalDevice& device : devices)
		{
			const auto deviceProperties = device.getProperties2().properties;
			Log::CoreInfo("Evaluating GPU: {}", deviceProperties.deviceName.data());

			if (deviceProperties.apiVersion < VK_API_VERSION_1_3)
			{
				Log::CoreWarn("  -> Rejected: Vulkan 1.3 not supported.");
				continue;
			}

			auto queueFamilies = device.getQueueFamilyProperties2()
				| std::views::transform([](const vk::QueueFamilyProperties2& qfp2) { return qfp2.queueFamilyProperties; });

			bool hasGraphics = std::ranges::any_of(queueFamilies, [](vk::QueueFamilyProperties const& qfp)
				{
					return (qfp.queueFlags & vk::QueueFlagBits::eGraphics) != static_cast<vk::QueueFlags>(0);
				});

			if (!hasGraphics)
			{
				Log::CoreWarn("  -> Rejected: No graphics queue family found.");
				continue;
			}

			auto availableExtensions = device.enumerateDeviceExtensionProperties();
			bool missingRequired = false;
			for (const auto& requiredExt : requiredDeviceExtensions)
			{
				auto it = std::ranges::find_if(availableExtensions, [&requiredExt](const auto& ext)
					{
						return strcmp(ext.extensionName, requiredExt) == 0;
					});

				if (it == availableExtensions.end())
				{
					Log::CoreWarn("  -> Rejected: Missing required extension '{}'", requiredExt);
					missingRequired = true;
					break;
				}
			}
			if (missingRequired) continue;

			const vk::PhysicalDeviceFeatures2 features2 = device.getFeatures2();

			if (!features2.features.geometryShader)
			{
				Log::CoreWarn("  -> Rejected: Missing required feature 'geometryShader'");
				continue;
			}

			m_PhysicalDevice = device;
			m_MaxMSAASamples = GetMaxUsableSampleCount(m_PhysicalDevice);
			m_PhysicalDeviceName = deviceProperties.deviceName.data();
			Log::CoreInfo("Selected GPU: {}", m_PhysicalDeviceName);

			m_ActiveDeviceExtensions.assign(requiredDeviceExtensions.begin(), requiredDeviceExtensions.end());

			for (const auto& optExt : optionalDeviceExtensions)
			{
				if (optExt == vk::KHRSwapchainMaintenance1ExtensionName &&
				    !m_SurfaceMaintenance1Enabled)
				{
					continue;
				}

				auto it = std::ranges::find_if(availableExtensions, [&optExt](const auto& ext)
					{
						return strcmp(ext.extensionName, optExt) == 0;
					});

				if (it != availableExtensions.end())
				{
					m_ActiveDeviceExtensions.push_back(optExt);
					Log::CoreTrace("  -> Enabled optional extension: {}", optExt);
				}
			}

			// Query and store all supported features
			m_SupportedFeatures = m_PhysicalDevice.getFeatures2<
				vk::PhysicalDeviceFeatures2,
				vk::PhysicalDeviceVulkan11Features,
				vk::PhysicalDeviceVulkan12Features,
				vk::PhysicalDeviceVulkan13Features,
				vk::PhysicalDeviceExtendedDynamicStateFeaturesEXT,
				vk::PhysicalDeviceAccelerationStructureFeaturesKHR,
				vk::PhysicalDeviceRayQueryFeaturesKHR,
				vk::PhysicalDeviceDescriptorBufferFeaturesEXT,
				vk::PhysicalDeviceMeshShaderFeaturesEXT,
				vk::PhysicalDeviceShaderObjectFeaturesEXT,
				vk::PhysicalDevicePresentIdFeaturesKHR,
				vk::PhysicalDevicePresentWaitFeaturesKHR,
				vk::PhysicalDeviceSwapchainMaintenance1FeaturesKHR>();

			return;
		}

		throw std::runtime_error("Failed to find a suitable GPU!");
	}

	std::vector<const char*> VulkanContext::GetRequiredExtensions()
	{
		uint32_t glfwExtensionCount = 0;
		const auto glfwExtensions = glfwGetRequiredInstanceExtensions(&glfwExtensionCount);

		std::vector extensions(glfwExtensions, glfwExtensions + glfwExtensionCount);

		if (enableValidationLayers) {
			extensions.push_back(vk::EXTDebugUtilsExtensionName);
		}

		const auto availableInstanceExtensions = m_Context.enumerateInstanceExtensionProperties();
		const auto surfaceMaintenance1 = std::ranges::find_if(
			availableInstanceExtensions,
			[](const vk::ExtensionProperties& extension)
			{
				return std::strcmp(extension.extensionName,
				                   vk::KHRSurfaceMaintenance1ExtensionName) == 0;
			});

		if (surfaceMaintenance1 != availableInstanceExtensions.end())
		{
			extensions.push_back(vk::KHRSurfaceMaintenance1ExtensionName);
			m_SurfaceMaintenance1Enabled = true;
		}

		return extensions;
	}

    VulkanContext::QueueSelection VulkanContext::SelectQueues(
        const vk::raii::PhysicalDevice& physicalDevice,
        const vk::raii::SurfaceKHR& surface)
    {
        std::vector<vk::QueueFamilyProperties> families;
	    for (const auto& properties : physicalDevice.getQueueFamilyProperties2())
	    {
	        families.push_back(properties.queueFamilyProperties);
	    }
	    
	    const auto supports = [&families](const uint32_t index, const vk::QueueFlagBits bit) 
	    {
	        return index < families.size() &&
	            (families[index].queueFlags & bit) == bit;
	    };
	    
	    QueueSelection selection{};
	    
	    // --- Graphics -------------------------------------------------------
		for (std::uint32_t i = 0; i < families.size(); ++i)
		{
			if (supports(i, vk::QueueFlagBits::eGraphics))
			{
				selection.Graphics.FamilyIndex = i;
				break;
			}
		}
		if (!selection.Graphics.IsValid())
		{
			throw std::runtime_error("Could not find a graphics queue family");
		}

		// --- Present --------------------------------------------------------
		// Prefer the graphics family so present does not add a cross-family hop.
		if (physicalDevice.getSurfaceSupportKHR(selection.Graphics.FamilyIndex, *surface))
		{
			selection.Present.FamilyIndex = selection.Graphics.FamilyIndex;
		}
		else
		{
			for (std::uint32_t i = 0; i < families.size(); ++i)
			{
				if (physicalDevice.getSurfaceSupportKHR(i, *surface))
				{
					selection.Present.FamilyIndex = i;
					break;
				}
			}
		}
		if (!selection.Present.IsValid())
		{
			throw std::runtime_error("Could not find a present queue family");
		}

		// --- Compute --------------------------------------------------------
		// Tier 1: a family that cannot rasterise. That is the only configuration
		// where compute can run on the GPU at the same time as graphics.
		// Tier 2: a graphics-capable family that is not the graphics family.
		// Tier 3: the graphics family itself (no overlap, still correct).
		std::optional<std::uint32_t> asyncComputeFamily;
		std::optional<std::uint32_t> separateComputeFamily;
		for (std::uint32_t i = 0; i < families.size(); ++i)
		{
			if (!supports(i, vk::QueueFlagBits::eCompute) ||
			    i == selection.Graphics.FamilyIndex)
			{
				continue;
			}

			if (!supports(i, vk::QueueFlagBits::eGraphics))
			{
				if (!asyncComputeFamily) asyncComputeFamily = i;
			}
			else if (!separateComputeFamily)
			{
				separateComputeFamily = i;
			}
		}

		selection.Compute.FamilyIndex = asyncComputeFamily
			? *asyncComputeFamily
			: separateComputeFamily ? *separateComputeFamily : selection.Graphics.FamilyIndex;

		// --- Transfer -------------------------------------------------------
		// Tier 1: transfer-only family.
		// Tier 2: a transfer family that is not the graphics family.
		// Tier 3: graphics family (transfer is implicitly supported there).
		std::optional<std::uint32_t> dedicatedTransferFamily;
		std::optional<std::uint32_t> separateTransferFamily;
		for (std::uint32_t i = 0; i < families.size(); ++i)
		{
			if (!supports(i, vk::QueueFlagBits::eTransfer) ||
			    i == selection.Graphics.FamilyIndex)
			{
				continue;
			}

			const bool graphics = supports(i, vk::QueueFlagBits::eGraphics);
			const bool compute = supports(i, vk::QueueFlagBits::eCompute);

			if (!graphics && !compute && !dedicatedTransferFamily)
			{
				dedicatedTransferFamily = i;
			}
			if (!separateTransferFamily)
			{
				separateTransferFamily = i;
			}
		}

		selection.Transfer.FamilyIndex = dedicatedTransferFamily
			? *dedicatedTransferFamily
			: separateTransferFamily ? *separateTransferFamily : selection.Graphics.FamilyIndex;

		// --- Queue indices --------------------------------------------------
		// Roles sharing a family get distinct queues when the family has more
		// than one. Graphics and present deliberately share index 0.
		std::array<std::uint32_t, 32> nextIndex{};
		const auto takeQueue = [&families, &nextIndex](QueueSelection::QueueSlot& slot,
		                                               const std::uint32_t family)
		{
			slot.FamilyIndex = family;
			const std::uint32_t available = families[family].queueCount;
			const std::uint32_t candidate = nextIndex[family];
			slot.QueueIndex = candidate < available ? candidate : 0;
			nextIndex[family] = (std::max)(nextIndex[family], slot.QueueIndex + 1);
		};

		selection.Graphics.QueueIndex = 0;
		nextIndex[selection.Graphics.FamilyIndex] = 1;

		if (selection.Present.FamilyIndex == selection.Graphics.FamilyIndex)
		{
			selection.Present.QueueIndex = 0;
		}
		else
		{
			takeQueue(selection.Present, selection.Present.FamilyIndex);
		}

		takeQueue(selection.Compute, selection.Compute.FamilyIndex);
		takeQueue(selection.Transfer, selection.Transfer.FamilyIndex);

		selection.AsyncCompute = asyncComputeFamily.has_value();
		selection.SeparateCompute = !selection.Compute.SameQueue(selection.Graphics);
		selection.SeparateTransfer = !selection.Transfer.SameQueue(selection.Graphics);
		selection.DedicatedTransfer = dedicatedTransferFamily.has_value();

		// --- Debug override -------------------------------------------------
		// KBR_FORCE_QUEUE_MODEL=single  -> everything on the graphics queue.
		// KBR_FORCE_QUEUE_MODEL=split   -> select the best split model (default),
		//                                  used to verify the override wiring.
		if (const char* requested = std::getenv("KBR_FORCE_QUEUE_MODEL");
			requested != nullptr && std::string_view{ requested } == "single")
		{
			selection.Compute = selection.Graphics;
			selection.Transfer = selection.Graphics;
			selection.AsyncCompute = false;
			selection.SeparateCompute = false;
			selection.SeparateTransfer = false;
			selection.DedicatedTransfer = false;
		}

		return selection;
    }

    VulkanQueue& VulkanContext::GetQueue(const QueueRole role) const
    {
        
        switch (role)
        {
        case QueueRole::Graphics:
            return m_GraphicsQueue;
        case QueueRole::Present:
            return m_PresentQueue;
        case QueueRole::Compute:
            return m_ComputeQueue;
        case QueueRole::Transfer:
            return m_TransferQueue;
        default:
            KBRAssert("Invalid queue role");
            return m_GraphicsQueue;
        }
    }

    bool VulkanContext::IsExtensionActive(const char* extensionName) const
	{
		return std::ranges::find(m_ActiveDeviceExtensions, extensionName) != m_ActiveDeviceExtensions.end();
	}

	bool VulkanContext::UseDescriptorBuffers() const
	{

		return IsExtensionActive(vk::EXTDescriptorBufferExtensionName);
	}

	bool VulkanContext::SupportsMeshShaders() const
	{
		if (!IsExtensionActive(vk::EXTMeshShaderExtensionName))
			return false;

		const auto& features = m_SupportedFeatures.get<vk::PhysicalDeviceMeshShaderFeaturesEXT>();
		return features.meshShader && features.taskShader;
	}

	bool VulkanContext::SupportsShaderObjects() const
	{
		return IsExtensionActive(vk::EXTShaderObjectExtensionName) &&
			m_SupportedFeatures.get<vk::PhysicalDeviceShaderObjectFeaturesEXT>().shaderObject;
	}

	bool VulkanContext::SupportsRayTracing() const
	{
		return IsExtensionActive(vk::KHRAccelerationStructureExtensionName) &&
			IsExtensionActive(vk::KHRRayQueryExtensionName) &&
			m_SupportedFeatures.get<vk::PhysicalDeviceAccelerationStructureFeaturesKHR>().accelerationStructure &&
			m_SupportedFeatures.get<vk::PhysicalDeviceRayQueryFeaturesKHR>().rayQuery;
	}

    bool VulkanContext::SupportsCubeArrays() const
    {
        return m_SupportedFeatures.get<vk::PhysicalDeviceFeatures2>().features.imageCubeArray;
    }

	 void VulkanContext::CreateLogicalDevice()
	 {
	     m_QueueSelection = SelectQueues(m_PhysicalDevice, m_Surface);
	    
	     struct FamilyRequest
	     {
	         std::uint32_t Family = InvalidQueueFamilyIndex;
	         std::uint32_t Count = 0;
	         float Priority = 1.0f;
	     };
	     
	     std::vector<FamilyRequest> requests;
	     const auto requestFamily = [&requests](const uint32_t family, const float priority)
	     {
	         const auto it = std::ranges::find_if(requests, [family](const FamilyRequest& request)
             {
                 return request.Family == family;
             });
	         if (it == requests.end())
	         {
	             requests.push_back(FamilyRequest{ .Family = family, .Priority = priority });
	             return;
	         }
	         it->Priority = std::max(it->Priority, priority);
	     };
	     
	     // Transfer is deliberately given a lower priority so it cannot starve graphics and compute.
	     const auto rolePriority = [this](const QueueRole role)
	     {
	         return role == QueueRole::Transfer &&
                    m_QueueSelection.Transfer.FamilyIndex != m_QueueSelection.Graphics.FamilyIndex
                 ? 0.5f : 1.0f;
	     };
	    
	     for (const QueueRole role : { QueueRole::Graphics, QueueRole::Present,
                                      QueueRole::Compute, QueueRole::Transfer })
	     {
	         const auto& [FamilyIndex, QueueIndex] = m_QueueSelection.Get(role);
	         requestFamily(FamilyIndex, rolePriority(role));
	     }

	     // queueCount must cover the highest queue index used per family. Without
	     // this, every VkDeviceQueueCreateInfo would carry queueCount == 0, which
	     // is invalid.
	     for (const QueueRole role : { QueueRole::Graphics, QueueRole::Present,
                                      QueueRole::Compute, QueueRole::Transfer })
	     {
	         const auto& [FamilyIndex, QueueIndex] = m_QueueSelection.Get(role);
	         const auto it = std::ranges::find_if(requests, [FamilyIndex](const FamilyRequest& request)
	         {
	             return request.Family == FamilyIndex;
	         });
	         it->Count = std::max(it->Count, QueueIndex + 1);
	     }
	    
	     std::vector<vk::DeviceQueueCreateInfo> queueCreateInfos;
	     std::vector<std::vector<float>> priorityStorage;
	     queueCreateInfos.reserve(requests.size());
	     priorityStorage.reserve(requests.size());
         
	     for (const auto& [Family, Count, Priority] : requests)
	     {
	         priorityStorage.emplace_back(Count, Priority);
	         queueCreateInfos.push_back(vk::DeviceQueueCreateInfo{
                 .queueFamilyIndex = Family,
                 .queueCount = Count,
                 .pQueuePriorities = priorityStorage.back().data()
             });
	     }
	
		 // Start with the supported features from the physical device
		 auto featureChain = m_SupportedFeatures;

		 // Disable features that we don't need
		 auto& features = featureChain.get<vk::PhysicalDeviceFeatures2>();
		 features.features.independentBlend = true;
		 features.features.geometryShader = true;
		 features.features.depthClamp = true;
		 features.features.depthBiasClamp = true;
		 features.features.samplerAnisotropy = true;
		 features.features.pipelineStatisticsQuery = true;
		 features.features.imageCubeArray = m_SupportedFeatures.get<vk::PhysicalDeviceFeatures2>().features.imageCubeArray;
		 features.features.shaderInt64 = m_SupportedFeatures.get<vk::PhysicalDeviceFeatures2>().features.shaderInt64;
         features.features.shaderInt16 = m_SupportedFeatures.get<vk::PhysicalDeviceFeatures2>().features.shaderInt16;
		 features.features.robustBufferAccess = false;
		 features.features.fullDrawIndexUint32 = false;
		 features.features.tessellationShader = false;
		 features.features.sampleRateShading = false;
		 features.features.dualSrcBlend = false;
		 features.features.logicOp = false;
		 features.features.multiDrawIndirect = false;
		 features.features.drawIndirectFirstInstance = false;
		 features.features.fillModeNonSolid = false;
		 features.features.depthBounds = false;
		 features.features.wideLines = false;
		 features.features.largePoints = false;
		 features.features.alphaToOne = false;
		 features.features.multiViewport = false;
		 features.features.textureCompressionETC2 = false;
		 features.features.textureCompressionASTC_LDR = false;
		 features.features.textureCompressionBC = false;
		 features.features.occlusionQueryPrecise = false;
		 features.features.shaderResourceMinLod = false;
		 features.features.sparseBinding = false;
		 features.features.sparseResidencyBuffer = false;
		 features.features.sparseResidencyImage2D = false;
		 features.features.sparseResidencyImage3D = false;
		 features.features.sparseResidency2Samples = false;
		 features.features.sparseResidency4Samples = false;
		 features.features.sparseResidency8Samples = false;
		 features.features.sparseResidency16Samples = false;
		 features.features.sparseResidencyAliased = false;
		 features.features.variableMultisampleRate = false;
		 features.features.inheritedQueries = false;

		 auto& meshShaderFeatures = featureChain.get<vk::PhysicalDeviceMeshShaderFeaturesEXT>();
		 meshShaderFeatures.primitiveFragmentShadingRateMeshShader = false;

		 // Disable extensions which are not supported

		 if (!IsExtensionActive(vk::EXTDescriptorBufferExtensionName))
		 {
			 featureChain.unlink<vk::PhysicalDeviceDescriptorBufferFeaturesEXT>();
		 }
		 if (!IsExtensionActive(vk::EXTMeshShaderExtensionName))
		 {
			 featureChain.unlink<vk::PhysicalDeviceMeshShaderFeaturesEXT>();
		 }
		 if (!IsExtensionActive(vk::EXTShaderObjectExtensionName))
		 {
			 featureChain.unlink<vk::PhysicalDeviceShaderObjectFeaturesEXT>();
		 }
		 if (!IsExtensionActive(vk::KHRAccelerationStructureExtensionName))
		 {
			 featureChain.unlink<vk::PhysicalDeviceAccelerationStructureFeaturesKHR>();
		 }
		 if (!IsExtensionActive(vk::KHRRayQueryExtensionName))
		 {
			 featureChain.unlink<vk::PhysicalDeviceRayQueryFeaturesKHR>();
		 }
		 if (!IsExtensionActive(vk::KHRPresentIdExtensionName))
		 {
			 featureChain.unlink<vk::PhysicalDevicePresentIdFeaturesKHR>();
		 }
		 if (!IsExtensionActive(vk::KHRPresentWaitExtensionName))
		 {
			 featureChain.unlink<vk::PhysicalDevicePresentWaitFeaturesKHR>();
		 }
		 if (!IsExtensionActive(vk::KHRSwapchainMaintenance1ExtensionName))
		 {
			 featureChain.unlink<vk::PhysicalDeviceSwapchainMaintenance1FeaturesKHR>();
		 }
	
		 const vk::DeviceCreateInfo deviceCreateInfo{
			 .pNext = &featureChain.get<vk::PhysicalDeviceFeatures2>(),
			 .queueCreateInfoCount = static_cast<uint32_t>(queueCreateInfos.size()),
			 .pQueueCreateInfos = queueCreateInfos.data(),
			 .enabledExtensionCount = static_cast<uint32_t>(m_ActiveDeviceExtensions.size()),
			 .ppEnabledExtensionNames = m_ActiveDeviceExtensions.data()
		 };
	
		 m_Device = vk::raii::Device{ m_PhysicalDevice, deviceCreateInfo };
	
	     m_GraphicsQueue.Initialize(m_Device, m_QueueSelection.Graphics.FamilyIndex,
                                   m_QueueSelection.Graphics.QueueIndex, QueueRole::Graphics);
	     m_PresentQueue.Initialize(m_Device, m_QueueSelection.Present.FamilyIndex,
                                   m_QueueSelection.Present.QueueIndex, QueueRole::Present);
	     m_ComputeQueue.Initialize(m_Device, m_QueueSelection.Compute.FamilyIndex,
                                   m_QueueSelection.Compute.QueueIndex, QueueRole::Compute);
	     m_TransferQueue.Initialize(m_Device, m_QueueSelection.Transfer.FamilyIndex,
                                   m_QueueSelection.Transfer.QueueIndex, QueueRole::Transfer);
	    
	     SetObjectDebugName(m_GraphicsQueue.GetHandle(), "Graphics Queue");
	     SetObjectDebugName(m_GraphicsQueue.GetTimelineSemaphore(), "Graphics Timeline");
	     if (m_QueueSelection.SeparateCompute)
	     {
	         SetObjectDebugName(m_ComputeQueue.GetHandle(), "Compute Queue");
	         SetObjectDebugName(m_ComputeQueue.GetTimelineSemaphore(), "Compute Timeline");
	     }
	     if (m_QueueSelection.SeparateTransfer)
	     {
	         SetObjectDebugName(m_TransferQueue.GetHandle(), "Transfer Queue");
	         SetObjectDebugName(m_TransferQueue.GetTimelineSemaphore(), "Transfer Timeline");
	     }
	     if (!m_QueueSelection.Present.SameQueue(m_QueueSelection.Graphics))
	     {
	         Log::CoreWarn("Present queue is a distinct queue (family {})", m_QueueSelection.Present.FamilyIndex);
	     }

	     Log::CoreInfo(
             "Queue model\n"
             "\tgraphics {}:{}\n"
             "\tpresent  {}:{}\n"
             "\tcompute  {}:{}  async={} separate={}\n"
             "\ttransfer {}:{}  separate={} dedicated={}",
             m_QueueSelection.Graphics.FamilyIndex, m_QueueSelection.Graphics.QueueIndex,
             m_QueueSelection.Present.FamilyIndex, m_QueueSelection.Present.QueueIndex,
             m_QueueSelection.Compute.FamilyIndex, m_QueueSelection.Compute.QueueIndex,
             m_QueueSelection.AsyncCompute, m_QueueSelection.SeparateCompute,
             m_QueueSelection.Transfer.FamilyIndex, m_QueueSelection.Transfer.QueueIndex,
             m_QueueSelection.SeparateTransfer, m_QueueSelection.DedicatedTransfer);

	     const PresentPacing::Capabilities presentPacingCapabilities{
	         .PresentId = IsExtensionActive(vk::KHRPresentIdExtensionName) &&
	                      m_SupportedFeatures.get<vk::PhysicalDevicePresentIdFeaturesKHR>().presentId,
	         .PresentWait = IsExtensionActive(vk::KHRPresentWaitExtensionName) &&
	                        m_SupportedFeatures.get<vk::PhysicalDevicePresentWaitFeaturesKHR>().presentWait,
	         .SwapchainMaintenance1 =
	             IsExtensionActive(vk::KHRSwapchainMaintenance1ExtensionName) &&
	             m_SupportedFeatures.get<vk::PhysicalDeviceSwapchainMaintenance1FeaturesKHR>()
	                 .swapchainMaintenance1
	     };

	     m_PresentPacing = CreateOwner<PresentPacing>(
	         m_Device,
	         MaxFramesInFlight,
	         presentPacingCapabilities,
	         PresentPacing::ForcedModeFromEnvironment());
	 }

	void VulkanContext::CreateAllocator()
	{
		KBRAssert(m_Instance != nullptr, "VkInstance has to be initialized to create allocator!");
		KBRAssert(m_PhysicalDevice != nullptr, "VkPhysicalDevice has to be initialized to create allocator!");
		KBRAssert(m_Device != nullptr, "VkDevice has to be initialized to create allocator!");

		m_Allocator = VMA::CreateAllocator(m_Instance, m_PhysicalDevice, m_Device);
	    
	    m_DeferredReclaimer = CreateOwner<DeferredReclaimer>();
	    m_VirtualBufferPool = CreateOwner<VirtualBufferPool>();
	    m_VirtualBufferPool->Initialize(*this, *m_DeferredReclaimer, MaxFramesInFlight);
	}

	static vk::SurfaceFormatKHR ChooseSwapSurfaceFormat(const std::vector<vk::SurfaceFormatKHR>& availableFormats)
	{
		for (const auto& availableFormat : availableFormats) {
			// This way the GPU applies gamma correction to ImGui windows, which makes them look greyish.
			// Figure out a way to have correct colors in ImGui windows as well.
			/*if (availableFormat.format == vk::Format::eB8G8R8A8Srgb && availableFormat.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear) {
				return availableFormat;
			}*/
			if (availableFormat.format == vk::Format::eB8G8R8A8Unorm && availableFormat.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear) {
				return availableFormat;
			}
		}

		return availableFormats[0];
	}

	static vk::PresentModeKHR ChooseSwapPresentMode(
		const std::vector<vk::PresentModeKHR>& availablePresentModes,
		const std::optional<vk::PresentModeKHR> preferredPresentMode)
	{
		if (preferredPresentMode)
		{
			if (std::ranges::find(availablePresentModes, *preferredPresentMode) != availablePresentModes.end())
				return *preferredPresentMode;

			Log::CoreWarn("Requested present mode {} is not available; falling back.",
						  vk::to_string(*preferredPresentMode));
		}

		for (const auto& availablePresentMode : availablePresentModes) {
			if (availablePresentMode == vk::PresentModeKHR::eMailbox) {
				return availablePresentMode;
			}
		}

		// FIFO is guaranteed to be available
		return vk::PresentModeKHR::eFifo;
	}

	vk::Extent2D VulkanContext::ChooseSwapExtent(const vk::SurfaceCapabilitiesKHR& capabilities) const
	{
		if (capabilities.currentExtent.width != std::numeric_limits<uint32_t>::max()) {
			return capabilities.currentExtent;
		}

		int width, height;
		glfwGetFramebufferSize(m_Window, &width, &height);

		return {
			.width = std::clamp(static_cast<uint32_t>(width), capabilities.minImageExtent.width, capabilities.maxImageExtent.width),
			.height = std::clamp(static_cast<uint32_t>(height), capabilities.minImageExtent.height, capabilities.maxImageExtent.height)
		};
	}

	void VulkanContext::CreateSwapChain()
	{
		const auto surfaceCapabilities = m_PhysicalDevice.getSurfaceCapabilitiesKHR(m_Surface);
		const auto [format, colorSpace] = ChooseSwapSurfaceFormat(m_PhysicalDevice.getSurfaceFormatsKHR(m_Surface));
		const auto extent = ChooseSwapExtent(surfaceCapabilities);

		auto minImageCount = std::max(3u, surfaceCapabilities.minImageCount);
		minImageCount = (surfaceCapabilities.maxImageCount > 0 && minImageCount > surfaceCapabilities.maxImageCount)
			? surfaceCapabilities.maxImageCount
			: minImageCount;

		uint32_t imageCount = surfaceCapabilities.minImageCount + 1;
		if (surfaceCapabilities.maxImageCount > 0 && imageCount > surfaceCapabilities.maxImageCount) {
			imageCount = surfaceCapabilities.maxImageCount;
		}
		m_ImageCount = imageCount;

		const vk::PresentModeKHR presentMode = ChooseSwapPresentMode(m_PhysicalDevice.getSurfacePresentModesKHR(m_Surface), m_PresentModeOverride);
		m_PresentMode = presentMode;

		const vk::SwapchainCreateInfoKHR swapChainCreateInfo{
			.flags = vk::SwapchainCreateFlagsKHR(),
			.surface = m_Surface,
			.minImageCount = minImageCount,
			.imageFormat = format,
			.imageColorSpace = colorSpace,
			.imageExtent = extent,
			.imageArrayLayers = 1,
			.imageUsage = vk::ImageUsageFlagBits::eColorAttachment,
			.imageSharingMode = vk::SharingMode::eExclusive,
			.preTransform = surfaceCapabilities.currentTransform,
			.compositeAlpha = vk::CompositeAlphaFlagBitsKHR::eOpaque,
			.presentMode = presentMode,
			.clipped = true,
			.oldSwapchain = nullptr };

		m_SwapChain = vk::raii::SwapchainKHR(m_Device, swapChainCreateInfo);
		m_SwapChainImageFormat = format;
		m_SwapChainExtent = extent;

		m_SwapChainImages = m_SwapChain.getImages();

		if (m_PresentPacing)
			m_PresentPacing->SetSwapchain(*m_SwapChain);

		Log::CoreInfo("Swapchain created with {} images, format: {}, extent: {}x{}, present mode: {}",
                      m_SwapChainImages.size(),
                      vk::to_string(m_SwapChainImageFormat),
                      m_SwapChainExtent.width,
                      m_SwapChainExtent.height,
                      vk::to_string(presentMode));
	}

	void VulkanContext::CreateSwapChainImageViews()
	{
		m_SwapChainImageViews.clear();

		vk::ImageViewCreateInfo imageViewCreateInfo{
			.viewType = vk::ImageViewType::e2D,
			.format = m_SwapChainImageFormat,
			.subresourceRange = {
				.aspectMask = vk::ImageAspectFlagBits::eColor,
				.baseMipLevel = 0,
				.levelCount = 1,
				.baseArrayLayer = 0,
				.layerCount = 1
			}
		};

		for (const auto image : m_SwapChainImages) {
			imageViewCreateInfo.image = image;
			m_SwapChainImageViews.emplace_back(m_Device, imageViewCreateInfo);
		}
	}

	void VulkanContext::CreateCommandPools()
	{
	    const auto createPool = [this](const QueueRole role)
	    {
	        const auto& [FamilyIndex, QueueIndex] = m_QueueSelection.Get(role);
	        return vk::raii::CommandPool(m_Device, vk::CommandPoolCreateInfo{
                .flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
                .queueFamilyIndex = FamilyIndex
            });
	    };
		
	    m_GraphicsCommandPool = createPool(QueueRole::Graphics);
	    m_ComputeCommandPool = createPool(QueueRole::Compute);
	    m_TransferCommandPool = createPool(QueueRole::Transfer);
	}

	void VulkanContext::CreateCommandBuffers()
	{
		const vk::CommandBufferAllocateInfo allocInfo{
			.commandPool = m_GraphicsCommandPool,
			.level = vk::CommandBufferLevel::ePrimary,
			.commandBufferCount = VulkanContext::MaxFramesInFlight * 2
		};

		vk::raii::CommandBuffers commandBuffers(m_Device, allocInfo);
		m_SceneCommandBuffers.assign(
			std::make_move_iterator(commandBuffers.begin()),
			std::make_move_iterator(commandBuffers.begin() + VulkanContext::MaxFramesInFlight));
		m_CompositeCommandBuffers.assign(
			std::make_move_iterator(commandBuffers.begin() + VulkanContext::MaxFramesInFlight),
			std::make_move_iterator(commandBuffers.end()));
	}

	void VulkanContext::CreateSyncObjects()
	{
		KBRAssert(m_PresentCompleteSemaphores.empty() && m_RenderFinishedSemaphores.empty(), "Sync objects are not empty!");

		for (size_t i = 0; i < m_SwapChainImages.size(); i++)
		{
			m_RenderFinishedSemaphores.emplace_back(m_Device, vk::SemaphoreCreateInfo());
		}

		for (size_t i = 0; i < VulkanContext::MaxFramesInFlight; i++)
		{
			m_PresentCompleteSemaphores.emplace_back(m_Device, vk::SemaphoreCreateInfo());
		}
	    
	    m_FramePendingValues.fill(0);
	}

	vk::Format VulkanContext::FindDepthFormat() const
	{
		return FindSupportedFormat(
			{ vk::Format::eD32Sfloat, vk::Format::eD32SfloatS8Uint, vk::Format::eD24UnormS8Uint },
			vk::ImageTiling::eOptimal,
			vk::FormatFeatureFlagBits::eDepthStencilAttachment
		);
	}

	bool VulkanContext::HasStencilComponent(const vk::Format format)
	{
		return format == vk::Format::eD32SfloatS8Uint || format == vk::Format::eD24UnormS8Uint;
	}

	void VulkanContext::CreateColorResources()
	{
		const vk::Format colorFormat = m_SwapChainImageFormat;

		CreateImage(m_Device,
					m_SwapChainExtent.width,
					m_SwapChainExtent.height,
					1,
					m_MaxMSAASamples,
					colorFormat,
					vk::ImageTiling::eOptimal,
					vk::ImageUsageFlagBits::eTransientAttachment | vk::ImageUsageFlagBits::eColorAttachment,
					vk::MemoryPropertyFlagBits::eDeviceLocal,
					m_ColorImage,
					m_ColorImageMemory);

		m_ColorImageView = CreateImageView(m_Device, m_ColorImage, colorFormat, vk::ImageAspectFlagBits::eColor, 1);
	}

	void VulkanContext::CreateDepthResources()
	{
		m_DepthFormat = FindDepthFormat();

		CreateImage(m_Device,
					m_SwapChainExtent.width,
					m_SwapChainExtent.height,
					1,
					m_MaxMSAASamples,
					m_DepthFormat,
					vk::ImageTiling::eOptimal,
					vk::ImageUsageFlagBits::eDepthStencilAttachment,
					vk::MemoryPropertyFlagBits::eDeviceLocal,
					m_DepthImage,
					m_DepthImageMemory);

		m_DepthImageView = CreateImageView(m_Device, m_DepthImage, m_DepthFormat, vk::ImageAspectFlagBits::eDepth, 1);
	}

	void VulkanContext::CleanupSwapChain()
	{
		m_SwapChainImageViews.clear();
		m_SwapChain = nullptr;
	}

	void VulkanContext::RecreateSwapchain()
	{
		KBR_TRACY_FUNCTION();

		int width = 0, height = 0;
		glfwGetFramebufferSize(m_Window, &width, &height);
		while (width == 0 || height == 0) {
			glfwGetFramebufferSize(m_Window, &width, &height);
			glfwWaitEvents();
		}

		if (m_PresentPacing)
			m_PresentPacing->WaitForAllPresented();

		m_Device.waitIdle();

		CleanupSwapChain();

		CreateSwapChain();
		CreateSwapChainImageViews();

		m_SwapchainRecreateRequested.store(false, std::memory_order_release);
	    
		// A failed/suboptimal present may leave a binary semaphore in an
		// unknown state. Recreate them on every swapchain rebuild rather than
		// only when the image count changes.
		m_RenderFinishedSemaphores.clear();
		m_RenderFinishedSemaphores.reserve(m_SwapChainImages.size());
		for (size_t i = 0; i < m_SwapChainImages.size(); ++i)
		{
			m_RenderFinishedSemaphores.emplace_back(m_Device, vk::SemaphoreCreateInfo());
		}

		CreateColorResources();
		CreateDepthResources();
	}

	void VulkanContext::TransitionImageLayout(
		const vk::Image image,
		const vk::ImageLayout oldLayout,
		const vk::ImageLayout newLayout,
		const vk::AccessFlags2 srcAccessMask,
		const vk::AccessFlags2 dstAccessMask,
		const vk::PipelineStageFlags2 srcStageMask,
		const vk::PipelineStageFlags2 dstStageMask,
		const vk::ImageAspectFlagBits aspectFlags
	) const {
		KBR_TRACY_FUNCTION();

		vk::ImageMemoryBarrier2 barrier = {
			.srcStageMask = srcStageMask,
			.srcAccessMask = srcAccessMask,
			.dstStageMask = dstStageMask,
			.dstAccessMask = dstAccessMask,
			.oldLayout = oldLayout,
			.newLayout = newLayout,
			.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.image = image,
			.subresourceRange = {
				.aspectMask = aspectFlags,
				.baseMipLevel = 0,
				.levelCount = 1,
				.baseArrayLayer = 0,
				.layerCount = 1
			}
		};

		const vk::DependencyInfo dependencyInfo = {
			.dependencyFlags = {},
			.imageMemoryBarrierCount = 1,
			.pImageMemoryBarriers = &barrier
		};

		m_CompositeCommandBuffers[m_FrameIndex].pipelineBarrier2(dependencyInfo);
	}

	vk::DescriptorSet VulkanContext::GenerateImGuiDescriptorSet(const vk::raii::Sampler& sampler,
																const vk::raii::ImageView& imageView, vk::ImageLayout imageLayout)
	{
		KBR_TRACY_FUNCTION();

		return ImGui_ImplVulkan_AddTexture(
			static_cast<VkSampler>(*sampler),
			static_cast<VkImageView>(*imageView),
			static_cast<VkImageLayout>(imageLayout)
		);
	}

	void VulkanContext::DestroyImGuiDescriptorSet(const vk::DescriptorSet& descriptorSet) {
		ImGui_ImplVulkan_RemoveTexture(descriptorSet);
	}

	uint64_t VulkanContext::GetImGuiRendererID(const Ref<Texture2D>& texture)
	{
		const vk::DescriptorSet descriptorSet = m_ImGuiDescriptorSetManager.GetDescriptorSetForTexture(texture);
		const uint64_t rendererID = reinterpret_cast<ImTextureID>(static_cast<VkDescriptorSet>(descriptorSet));
		return rendererID;
	}

	void VulkanContext::Cleanup() const
	{
		m_Device.waitIdle();
	    
	    m_DeferredReclaimer->Flush();

#if defined(KBR_ENABLE_TRACY)
		// Queue roles may alias the same physical queue, so several slots can
		// hold the same context.
		for (TracyVkCtx& slot : s_TracyContexts)
		{
			const TracyVkCtx context = slot;
			if (context == nullptr)
				continue;

			for (TracyVkCtx& alias : s_TracyContexts)
			{
				if (alias == context)
					alias = nullptr;
			}

			TracyVkDestroy(context);
		}
		for (auto& buffer : s_TracyCalibrationBuffers)
			buffer.reset();
#endif

		ImGui_ImplVulkan_Shutdown();
		ImGui_ImplGlfw_Shutdown();
		ImGui::DestroyContext();
	}

	void VulkanContext::CreateImGuiDescriptorPool()
	{
		constexpr std::array poolSizes = {
			vk::DescriptorPoolSize{
				.type = vk::DescriptorType::eSampler,
				.descriptorCount = 1000
			},
			vk::DescriptorPoolSize{
				.type = vk::DescriptorType::eCombinedImageSampler,
				.descriptorCount = 1000
			    
			},
			vk::DescriptorPoolSize{
				.type = vk::DescriptorType::eSampledImage,
				.descriptorCount = 1000
			},
			vk::DescriptorPoolSize{
				.type = vk::DescriptorType::eStorageImage,
				.descriptorCount = 1000
			},
			vk::DescriptorPoolSize{
				.type = vk::DescriptorType::eUniformTexelBuffer,
				.descriptorCount = 1000
			},
			vk::DescriptorPoolSize{
				.type = vk::DescriptorType::eStorageTexelBuffer,
				.descriptorCount = 1000
			},
			vk::DescriptorPoolSize{
				.type = vk::DescriptorType::eUniformBuffer,
				.descriptorCount = 1000
			},
			vk::DescriptorPoolSize{
				.type = vk::DescriptorType::eStorageBuffer,
				.descriptorCount = 1000
			},
			vk::DescriptorPoolSize{
				.type = vk::DescriptorType::eUniformBufferDynamic,
				.descriptorCount = 1000
			},
			vk::DescriptorPoolSize{
				.type = vk::DescriptorType::eStorageBufferDynamic,
				.descriptorCount = 1000
			},
			vk::DescriptorPoolSize{
				.type = vk::DescriptorType::eInputAttachment,
				.descriptorCount = 1000
			}
		};
		const vk::DescriptorPoolCreateInfo poolInfo{
			.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet,
			.maxSets = 1000 * static_cast<uint32_t>(poolSizes.size()),
			.poolSizeCount = static_cast<uint32_t>(poolSizes.size()),
			.pPoolSizes = poolSizes.data()
		};
		m_ImGuiDescriptorPool = vk::raii::DescriptorPool{ m_Device, poolInfo };
	}

	static void CheckVkResult(const VkResult err)
	{
		if (err == VK_SUCCESS)
			return;
		std::ignore = fprintf(stderr, "[vulkan] Error: VkResult = %d\n", err);
		if (err < 0)
			abort();
	}

	void VulkanContext::SetupImGui()
	{
		IMGUI_CHECKVERSION();
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO(); (void)io;
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;     // Enable Keyboard Controls
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;      // Enable Gamepad Controls
		io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;         // Enable Docking
		io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;       // Enable Multi-Viewport / Platform Windows

		ImGui::StyleColorsDark();

		const float mainScale = ImGui_ImplGlfw_GetContentScaleForMonitor(glfwGetPrimaryMonitor());

		ImGuiStyle& style = ImGui::GetStyle();
		style.ScaleAllSizes(mainScale);        // Bake a fixed style scale. (until we have a solution for dynamic style scaling, changing this requires resetting Style + calling this again)
		style.FontScaleDpi = mainScale;        // Set initial font scale. (using io.ConfigDpiScaleFonts=true makes this unnecessary. We leave both here for documentation purpose)
		io.ConfigDpiScaleFonts = true;          // [Experimental] Automatically overwrite style.FontScaleDpi in Begin() when Monitor DPI changes. This will scale fonts but _NOT_ scale sizes/padding for now.
		io.ConfigDpiScaleViewports = true;      // [Experimental] Scale Dear ImGui and Platform Windows when Monitor DPI changes.

		if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
		{
			style.WindowRounding = 0.0f;
			style.Colors[ImGuiCol_WindowBg].w = 1.0f;
		}

		// Rounding
		style.WindowRounding = 5.0f; // Soften window corners
		style.FrameRounding = 4.0f; // Soften text boxes, buttons, etc.
		style.ScrollbarRounding = 12.0f;
		style.GrabRounding = 4.0f; // Sliders

		// Padding and Spacing
		style.WindowPadding = ImVec2(10.0f, 10.0f);
		style.FramePadding = ImVec2(8.0f, 6.0f); // Taller, wider buttons/inputs
		style.ItemSpacing = ImVec2(8.0f, 8.0f);
		style.ItemInnerSpacing = ImVec2(6.0f, 6.0f);

		// Borders
		style.WindowBorderSize = 0.0f; // Remove thick window borders
		style.FrameBorderSize = 0.0f;

		ImVec4* colors = style.Colors;
		colors[ImGuiCol_WindowBg] = ImVec4(0.06f, 0.06f, 0.06f, 1.00f);
		colors[ImGuiCol_Button] = ImVec4(0.10f, 0.125f, 0.15f, 1.00f);
		colors[ImGuiCol_ButtonHovered] = ImVec4(0.30f, 0.35f, 0.40f, 1.00f);
		colors[ImGuiCol_ButtonActive] = ImVec4(0.40f, 0.45f, 0.50f, 1.00f);
		colors[ImGuiCol_FrameBg] = ImVec4(0.15f, 0.18f, 0.20f, 1.00f);

		ImGui_ImplGlfw_InitForVulkan(m_Window, true);

		const VkFormat colorFormatVk = static_cast<VkFormat>(m_SwapChainImageFormat);
		const VkFormat depthFormatVk = static_cast<VkFormat>(m_DepthFormat);

		const VkPipelineRenderingCreateInfoKHR pipelineRenderingCreateInfo = {
			.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
			.pNext = nullptr,
			.viewMask = 0,
			.colorAttachmentCount = 1,
			.pColorAttachmentFormats = &colorFormatVk,
			.depthAttachmentFormat = depthFormatVk,
			.stencilAttachmentFormat = VK_FORMAT_UNDEFINED,
		};

		const VkSampleCountFlagBits msaaSamplesVk = static_cast<VkSampleCountFlagBits>(m_MaxMSAASamples);
		constexpr VkSampleCountFlagBits msaaSamplesViewportVk = VK_SAMPLE_COUNT_1_BIT;

		ImGui_ImplVulkan_InitInfo initInfo = {};
		ZeroMemory(&initInfo, sizeof(initInfo));
		initInfo.Instance = *m_Instance;
		initInfo.PhysicalDevice = *m_PhysicalDevice;
		initInfo.Device = *m_Device;
		initInfo.QueueFamily = m_QueueSelection.Graphics.FamilyIndex;
		initInfo.Queue = m_GraphicsQueue.GetHandle();
		initInfo.PipelineCache = nullptr;
		initInfo.DescriptorPool = *m_ImGuiDescriptorPool;
		initInfo.MinImageCount = static_cast<uint32_t>(m_SwapChainImages.size());
		initInfo.ImageCount = static_cast<uint32_t>(m_SwapChainImages.size());
		initInfo.Allocator = nullptr;
		initInfo.UseDynamicRendering = true;
		initInfo.PipelineInfoMain.PipelineRenderingCreateInfo = pipelineRenderingCreateInfo;
		initInfo.PipelineInfoMain.MSAASamples = msaaSamplesVk;
		initInfo.PipelineInfoForViewports.PipelineRenderingCreateInfo = pipelineRenderingCreateInfo;
		initInfo.PipelineInfoForViewports.MSAASamples = msaaSamplesViewportVk;
		initInfo.CheckVkResultFn = CheckVkResult;
		ImGui_ImplVulkan_Init(&initInfo);

		ImFontConfig fontConfig;
		fontConfig.OversampleH = 2;
		fontConfig.OversampleV = 2;

		static constexpr float baseFontSize = 14.0f;
		const float scaledFontSize = baseFontSize * mainScale;

		io.Fonts->AddFontFromFileTTF("Assets/Fonts/Inter/Inter_18pt-Italic.ttf", scaledFontSize, &fontConfig);
		io.Fonts->AddFontFromFileTTF("Assets/Fonts/Inter/Inter_18pt-Bold.ttf", scaledFontSize, &fontConfig);
		io.Fonts->AddFontFromFileTTF("Assets/Fonts/Inter/Inter_18pt-SemiBold.ttf", scaledFontSize, &fontConfig);
		io.Fonts->AddFontFromFileTTF("Assets/Fonts/Inter/Inter_18pt-Regular.ttf", scaledFontSize, &fontConfig);
		ImFont* interRegular = io.Fonts->AddFontFromFileTTF("Assets/Fonts/Inter/Inter_18pt-Regular.ttf", baseFontSize, &fontConfig);

		KBRAssert(interRegular != nullptr, "Failed to load font!");
		io.FontDefault = interRegular;
	}

    void VulkanContext::SetupTracyGPUProfiling() const
    {
#if defined(KBR_ENABLE_TRACY)
	    if (!IsExtensionActive(vk::EXTCalibratedTimestampsExtensionName))
		{
			Log::CoreWarn("Tracy GPU profiling disabled: VK_EXT_calibrated_timestamps is unavailable.");
			return;
		}

		const auto* dispatcher = m_Instance.getDispatcher();
		const auto getDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
			dispatcher->vkGetInstanceProcAddr(static_cast<VkInstance>(*m_Instance), "vkGetDeviceProcAddr"));
		const auto getTimeDomains = reinterpret_cast<PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsEXT>(
			dispatcher->vkGetInstanceProcAddr(static_cast<VkInstance>(*m_Instance),
			                                  "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT"));
		const auto getCalibratedTimestamps = getDeviceProcAddr != nullptr
			? reinterpret_cast<PFN_vkGetCalibratedTimestampsEXT>(
			      getDeviceProcAddr(static_cast<VkDevice>(*m_Device), "vkGetCalibratedTimestampsEXT"))
			: nullptr;

		if (getTimeDomains == nullptr || getCalibratedTimestamps == nullptr)
		{
			Log::CoreWarn("Tracy GPU profiling disabled: calibrated timestamp entry points could not be resolved.");
			return;
		}

		const auto families = m_PhysicalDevice.getQueueFamilyProperties();

		struct ProfiledQueue
		{
			std::uint32_t Family;
			std::uint32_t Index;
		};
		std::vector<ProfiledQueue> profiledQueues;

		for (const QueueRole role : { QueueRole::Graphics, QueueRole::Compute, QueueRole::Transfer })
		{
			const auto& slot = m_QueueSelection.Get(role);
			const auto index = static_cast<std::size_t>(role);

			if (slot.FamilyIndex >= families.size() || families[slot.FamilyIndex].timestampValidBits == 0)
			{
				Log::CoreWarn("Tracy GPU profiling skipped for the {} queue: timestampValidBits == 0.",
				              ToString(role));
				continue;
			}

			const bool alreadyProfiled = std::ranges::any_of(profiledQueues,
				[&slot](const ProfiledQueue& candidate)
				{
					return candidate.Family == slot.FamilyIndex && candidate.Index == slot.QueueIndex;
				});

			if (!alreadyProfiled)
			{
				profiledQueues.push_back(ProfiledQueue{ .Family = slot.FamilyIndex, .Index = slot.QueueIndex });

				// Tracy keeps and submits this command buffer for calibration, so it
				// must live as long as the context and come from the same family.
				s_TracyCalibrationBuffers[index] = std::move(
					vk::raii::CommandBuffers(m_Device, vk::CommandBufferAllocateInfo{
						.commandPool = GetCommandPool(role),
						.level = vk::CommandBufferLevel::ePrimary,
						.commandBufferCount = 1
					}).front());

				s_TracyContexts[index] = TracyVkContextCalibrated(
					*m_PhysicalDevice, *m_Device, GetQueue(role).GetHandle(),
					*s_TracyCalibrationBuffers[index].value(),
					getTimeDomains, getCalibratedTimestamps);

				TracyVkContextName(s_TracyContexts[index], ToString(role).data(), 8);
			}

			// Roles can alias one physical queue (single-family devices, or a
			// compute+transfer family). Share the context so their zones are not
			// silently dropped.
			for (const QueueRole other : { QueueRole::Graphics, QueueRole::Compute, QueueRole::Transfer })
			{
				const auto& otherSlot = m_QueueSelection.Get(other);
				if (otherSlot.FamilyIndex == slot.FamilyIndex && otherSlot.QueueIndex == slot.QueueIndex)
				{
					s_TracyContexts[static_cast<std::size_t>(other)] = s_TracyContexts[index];
				}
			}
		}
#endif
    }

    vk::SampleCountFlagBits VulkanContext::GetMaxUsableSampleCount(const vk::raii::PhysicalDevice& physicalDevice)
	{
		const vk::PhysicalDeviceProperties physicalDeviceProperties = physicalDevice.getProperties2().properties;

		const vk::SampleCountFlags counts = physicalDeviceProperties.limits.framebufferColorSampleCounts & physicalDeviceProperties.limits.framebufferDepthSampleCounts;
		if (counts & vk::SampleCountFlagBits::e64) { return vk::SampleCountFlagBits::e64; }
		if (counts & vk::SampleCountFlagBits::e32) { return vk::SampleCountFlagBits::e32; }
		if (counts & vk::SampleCountFlagBits::e16) { return vk::SampleCountFlagBits::e16; }
		if (counts & vk::SampleCountFlagBits::e8) { return vk::SampleCountFlagBits::e8; }
		if (counts & vk::SampleCountFlagBits::e4) { return vk::SampleCountFlagBits::e4; }
		if (counts & vk::SampleCountFlagBits::e2) { return vk::SampleCountFlagBits::e2; }

		return vk::SampleCountFlagBits::e1;
	}

	void BeginRenderPassDebugLabel(const vk::raii::CommandBuffer& cmd, const std::string_view labelName)
	{
#ifdef KBR_DEBUG
		const vk::DebugUtilsLabelEXT labelInfo{
			.pLabelName = labelName.data()
		};
		cmd.beginDebugUtilsLabelEXT(labelInfo);
#else
		(void)cmd;
		(void)labelName;
#endif
	}

	void EndRenderPassDebugLabel(const vk::raii::CommandBuffer& cmd)
	{
#ifdef KBR_DEBUG
		cmd.endDebugUtilsLabelEXT();
#else
		(void)cmd;
#endif
	}

    void InsertDebugLabel(const vk::raii::CommandBuffer& cmd, std::string_view labelName)
    {
#ifdef KBR_DEBUG
        const vk::DebugUtilsLabelEXT labelInfo{
            .pLabelName = labelName.data()
        };
        cmd.insertDebugUtilsLabelEXT(labelInfo);
#else
        (void)cmd;
        (void)labelName;
#endif
    }
}
