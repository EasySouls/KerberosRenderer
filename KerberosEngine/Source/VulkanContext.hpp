#pragma once

#include "Vulkan.hpp"
#include "Renderer/VMA/VMA.hpp"
#include "Utils/MemoryBudget.hpp"

#include "Renderer/Textures/Texture2D.hpp"
#include "Renderer/ImGuiDescriptorSetManager.hpp"
#include "Renderer/VulkanQueue.hpp"
#include "Renderer/VirtualBufferPool.hpp"

#include <atomic>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include <type_traits>
#include <functional>
#include <array>
#include <limits>
#include <stop_token>

struct GLFWwindow;

namespace Kerberos
{
    class PendingOwnershipTransfers;
    class DeferredReclaimer;
    class PresentPacing;
    struct RenderPacket;

	class VulkanContext final
	{
	public:
	    static constexpr uint32_t MaxFramesInFlight = 2;

	    explicit VulkanContext(GLFWwindow* window,
            std::optional<vk::PresentModeKHR> presentModeOverride = std::nullopt);
	    ~VulkanContext();

	    VulkanContext(const VulkanContext& other) = delete;
	    VulkanContext(VulkanContext&& other) noexcept = delete;
	    VulkanContext& operator=(const VulkanContext& other) = delete;
	    VulkanContext& operator=(VulkanContext&& other) noexcept = delete;

	    static void PrepareImGuiFrame();
	    static void RenderImGui();

	    /// Main thread: waits for the frame slot's previous composite, reclaims
	    /// deferred resources, and starts a new virtual-buffer frame slot.
	    void BeginSceneFrame() const;

	    /// Render thread: records the scene graph for a packet.
	    void RecordSceneCommandBuffer(const RenderPacket& packet);
	    /// Render thread: submits the recorded scene command buffer.
	    uint64_t SubmitScene(const RenderPacket& packet);

	    static constexpr uint32_t InvalidSwapchainImageIndex =
	        std::numeric_limits<uint32_t>::max();

	    /// Render thread: waits for the pacing tier, then acquires the next
	    /// swapchain image. Returns InvalidSwapchainImageIndex when out of date
	    /// or when stop was requested.
	    uint32_t AcquireBackbuffer(const std::stop_token& stopToken);
	    /// Render thread: records the swapchain/ImGui composite.
	    void RecordCompositeCommandBuffer(uint32_t imageIndex);
	    /// Render thread: submits the composite and records its timeline value.
	    bool SubmitComposite(uint32_t imageIndex);
	    /// Render thread: presents the image. Does not advance the frame slot.
	    void Present(uint32_t imageIndex);

	    struct WindowCaptureStatus
	    {
	        bool Pending = false;
	        std::string Path;
	        std::string Error;
	        uint32_t Width = 0;
	        uint32_t Height = 0;
	        uint64_t Serial = 0;
	    };

	    /// Main thread: queues a screenshot of the next composited window frame,
	    /// including the editor ImGui overlay. The PNG is written on the render
	    /// thread after the composite submission completes. Throws when a
	    /// capture is already pending.
	    void RequestWindowCapture(std::filesystem::path path);
	    [[nodiscard]] WindowCaptureStatus GetWindowCaptureStatus() const;

	    /// Render thread: after Present, waits for the composite submission and
	    /// writes the queued window capture.
	    void CompleteWindowCapture(uint64_t compositeTimelineValue);

	    /// Render thread: paces before acquiring the next image.
	    void PaceBeforeAcquire(const std::stop_token& stopToken) const;

	    /// Main thread: ImGui platform-window presentation. Runs while the
	    /// render thread is idle after WaitPresented().
	    void PresentPlatformWindows();

	    /// Main thread: handles an out-of-date/suboptimal swapchain between
	    /// frames. Render-thread paths only raise the request flag.
	    void HandleSwapchainRecreateOnMain();
	    void RequestSwapchainRecreate();
	    [[nodiscard]] bool IsSwapchainRecreateRequested() const;

	    /// Main thread: advances to the next frame slot after presentation.
	    void AdvanceFrame();

	    [[nodiscard]] uint64_t GetSceneValue(uint32_t slot) const { return m_SceneValues[slot]; }
	    [[nodiscard]] uint64_t GetFramePendingValue(uint32_t slot) const { return m_FramePendingValues[slot]; }

	    /// Releases a slot whose composite was skipped (out-of-date swapchain).
	    /// The next reuse waits on the scene submission instead.
	    void MarkSceneSubmittedWithoutComposite(uint32_t slot);

	    vk::raii::CommandBuffer BeginSingleTimeCommands() const;
	    void EndSingleTimeCommands(const vk::raii::CommandBuffer& commandBuffer,
            const vk::raii::Semaphore* signalTimelineSemaphore = nullptr,
            uint64_t signalTimelineValue = 0) const;

	    enum class OperationType : std::uint8_t
	    {
	        Graphics,
            Compute,
            Transfer
        };

	    void Submit(OperationType type, const std::function<void(const vk::raii::CommandBuffer&)>& cmd) const;
	    
	    static QueueRole ToQueueRole(OperationType type);
	    vk::CommandPool GetCommandPool(QueueRole role) const;

	    vk::raii::CommandBuffer BeginSingleTimeCommands(OperationType type) const;
	    void EndSingleTimeCommands(const vk::raii::CommandBuffer& commandBuffer, OperationType type) const;

	    void CopyBuffer(
            const vk::Buffer& srcBuffer,
            const vk::Buffer& dstBuffer,
            vk::DeviceSize size,
            vk::DeviceSize srcOffset = 0,
            vk::DeviceSize dstOffset = 0,
            const vk::raii::Semaphore* waitSemaphore = nullptr,
            const vk::raii::Semaphore* signalSemaphore = nullptr
        ) const;

	    void TransitionImageLayout(const vk::raii::Image& image, 
                                   vk::ImageLayout oldLayout,
                                   vk::ImageLayout newLayout, 
                                   uint32_t mipLevels) const;

        static void TransitionImageLayout(const vk::raii::CommandBuffer& copyCmd,
                                          const vk::raii::Image& image,
                                          vk::ImageLayout oldLayout,
                                          vk::ImageLayout newLayout,
                                          const vk::ImageSubresourceRange& subresourceRange, 
                                          vk::PipelineStageFlags2 srcStageMask = vk::PipelineStageFlagBits2::eAllCommands, 
                                          vk::PipelineStageFlags2 dstStageMask = vk::PipelineStageFlagBits2::eAllCommands);

	    vk::Format FindSupportedFormat(const std::vector<vk::Format>& candidates,
                                       vk::ImageTiling tiling,
                                       vk::FormatFeatureFlags features) const;
	    
	    void UploadBufferSync(const GPUBuffer& destination, std::span<const std::byte> data) const;

        static uint32_t GetMaxFramesInFlight();
	    uint32_t GetCurrentFrameIndex() const { return m_FrameIndex; }
	    uint32_t GetFrameCount() const { return m_FrameCount; }
	    vk::PresentModeKHR GetPresentMode() const { return m_PresentMode; }
	    vk::Extent2D GetSwapchainExtent() const { return m_SwapChainExtent; }
	    const std::string& GetPhysicalDeviceName() const { return m_PhysicalDeviceName; }

	    const VMA::Allocator& GetAllocator() const { return m_Allocator; }
	    DeferredReclaimer& GetReclaimer() const { return *m_DeferredReclaimer; }
	    VirtualBufferPool& GetVirtualBufferPool() const { return *m_VirtualBufferPool; }
	    
	    PendingOwnershipTransfers& GetPendingTransfers() const { return *m_PendingAcquires; }

	    void WaitIdle() const;

	    void SetObjectDebugName(uint64_t objectHandle, vk::ObjectType objectType, const std::string& name) const;
	    void SetObjectDebugName(VmaAllocation allocation, const std::string& name) const;

	    template <typename Handle>
        static uint64_t RawHandleToUint64(Handle handle)
	    {
	        if constexpr (std::is_pointer_v<Handle>)
	        {
	            return reinterpret_cast<uint64_t>(handle);
	        }
	        else
	        {
	            return static_cast<uint64_t>(handle);
	        }
	    }

	    template <typename T>
        void SetObjectDebugName(const T& object, const std::string& name) const
            requires requires { T::objectType; }
        {
            uint64_t rawHandle;
        
            if constexpr (requires { typename T::CppType; })
            {
                rawHandle = RawHandleToUint64(static_cast<typename T::CType>(*object));
            }
            else if constexpr (requires { typename T::CType; })
            {
                rawHandle = RawHandleToUint64(static_cast<typename T::CType>(object));
            }
            else
            {
                rawHandle = RawHandleToUint64(object);
            }
        
            SetObjectDebugName(rawHandle, T::objectType, name);
        }
	    
	    struct QueueSelection
	    {
	        struct QueueSlot
	        {
	            uint32_t FamilyIndex = InvalidQueueFamilyIndex;
	            uint32_t QueueIndex = 0;
	            
	            [[nodiscard]] bool IsValid() const { return FamilyIndex != InvalidQueueFamilyIndex; }
	            [[nodiscard]] bool SameQueue(const QueueSlot& other) const
	            {
	                return FamilyIndex == other.FamilyIndex && QueueIndex == other.QueueIndex;
	            }
	        };
	        
	        QueueSlot Graphics{};
	        QueueSlot Present{};
	        QueueSlot Compute{};
	        QueueSlot Transfer{};
	        
	        bool AsyncCompute = false;
	        bool SeparateCompute = false;
	        bool SeparateTransfer = false;
	        bool DedicatedTransfer = false;
	        
	        [[nodiscard]] const QueueSlot& Get(const QueueRole role) const
	        {
	            switch (role)
	            {
	            case QueueRole::Graphics: return Graphics;
	            case QueueRole::Present: return Present;
	            case QueueRole::Compute: return Compute;
	            case QueueRole::Transfer: return Transfer;
	            case QueueRole::Count:
	            default: 
	                throw std::runtime_error("Invalid queue role");
	            }
	        }
	    };

	    MemoryBudgetInfo GetMemoryBudgetInfo() const;

	    vk::raii::Device& GetDevice();
	    vk::raii::PhysicalDevice& GetPhysicalDevice();
	    vk::PhysicalDeviceProperties2 GetProperties() const;
	    vk::PhysicalDeviceMemoryProperties2 GetMemoryProperties() const;
	    vk::FormatProperties2 GetFormatProperties(vk::Format format) const;
	    vk::SampleCountFlagBits GetMaxMSAASamples() const;
	    float GetMaxAnisotropy() const;
		
	    [[nodiscard]] const QueueSelection& GetQueueSelection() const;
	    [[nodiscard]] bool HasAsyncComputeQueue() const;
	    [[nodiscard]] bool HasDedicatedTransferQueue() const;
	    
	    [[nodiscard]] VulkanQueue& GetQueue(QueueRole role) const;
	    
	    bool IsExtensionActive(const char* extensionName) const;
	    bool UseDescriptorBuffers() const;

	    // Optional-feature gates. Renderer subsystems that require an optional extension must ask these before
	    // creating layouts, pipelines or resources, because creating them without the extension is invalid Vulkan.
	    bool SupportsMeshShaders() const;
	    bool SupportsShaderObjects() const;
	    bool SupportsRayTracing() const;
	    bool SupportsCubeArrays() const;

	    static vk::DescriptorSet GenerateImGuiDescriptorSet(const vk::raii::Sampler& sampler,
                                                            const vk::raii::ImageView& imageView, 
                                                            vk::ImageLayout imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal);
	    static void DestroyImGuiDescriptorSet(const vk::DescriptorSet& descriptorSet);
	    uint64_t GetImGuiRendererID(const Ref<Texture2D>& texture);

	    void FramebufferResized(uint32_t width, uint32_t height);

	    static VulkanContext& Get() { return *s_Instance; }

	private:
	    void CreateInstance();
	    void SetupDebugMessenger();
	    void CreateSurface();
	    void PickPhysicalDevice();
	    void CreateLogicalDevice();
	    void CreateAllocator();
	    void CreateSwapChain();
	    void CreateSwapChainImageViews();
	    void CreateCommandPools();
	    void CreateCommandBuffers();
	    void CreateSyncObjects();
	    void CreateColorResources();
	    void CreateDepthResources();
	    void CreateImGuiDescriptorPool();
	    void SetupImGui();
	    void SetupTracyGPUProfiling() const;

	    void CleanupSwapChain();
	    void RecreateSwapchain();
	    void RecordWindowCapture(const vk::raii::CommandBuffer& cmd, uint32_t imageIndex);

	    void TransitionImageLayout(
            vk::Image image,
            vk::ImageLayout oldLayout,
            vk::ImageLayout newLayout,
            vk::AccessFlags2 srcAccessMask,
            vk::AccessFlags2 dstAccessMask,
            vk::PipelineStageFlags2 srcStageMask,
            vk::PipelineStageFlags2 dstStageMask,
            vk::ImageAspectFlagBits aspectFlags
        ) const;

	    void Cleanup() const;

	    vk::Format FindDepthFormat() const;
	    vk::Extent2D ChooseSwapExtent(const vk::SurfaceCapabilitiesKHR& capabilities) const;
	    static bool HasStencilComponent(vk::Format format);
	    static vk::SampleCountFlagBits GetMaxUsableSampleCount(const vk::raii::PhysicalDevice& physicalDevice);
	    std::vector<char const*> GetRequiredExtensions();

        static QueueSelection SelectQueues(const vk::raii::PhysicalDevice& physicalDevice, const vk::raii::SurfaceKHR& surface);

	private:
	    GLFWwindow* m_Window = nullptr;
	    vk::raii::Context m_Context;
	    vk::raii::Instance m_Instance = nullptr;
	    vk::raii::DebugUtilsMessengerEXT m_DebugMessenger = nullptr;

	    std::vector<const char*> m_ActiveDeviceExtensions;
	    bool m_SurfaceMaintenance1Enabled = false;

	    vk::raii::PhysicalDevice m_PhysicalDevice = nullptr;
	    std::string m_PhysicalDeviceName;
	    
	    vk::StructureChain<vk::PhysicalDeviceFeatures2, 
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
            vk::PhysicalDeviceSwapchainMaintenance1FeaturesKHR> m_SupportedFeatures;
	    
	    vk::raii::Device m_Device = nullptr;
	    Owner<PresentPacing> m_PresentPacing;

	    mutable VulkanQueue m_GraphicsQueue{};
		mutable VulkanQueue m_PresentQueue{};
		mutable VulkanQueue m_ComputeQueue{};
		mutable VulkanQueue m_TransferQueue{};
	    
	    QueueSelection m_QueueSelection{};
	    
	    std::array<uint64_t, MaxFramesInFlight> m_FramePendingValues{};
	    std::array<uint64_t, MaxFramesInFlight> m_SceneValues{};
	    
	    Owner<PendingOwnershipTransfers> m_PendingAcquires{};
        uint64_t m_PendingTransferWaitValue = 0;

		VMA::Allocator m_Allocator{};
	    Owner<VirtualBufferPool> m_VirtualBufferPool{};
	    Owner<DeferredReclaimer> m_DeferredReclaimer{};

		vk::SampleCountFlagBits m_MaxMSAASamples = vk::SampleCountFlagBits::e1;

		vk::raii::SurfaceKHR m_Surface = nullptr;

		vk::raii::SwapchainKHR m_SwapChain = nullptr;
		vk::Format m_SwapChainImageFormat = vk::Format::eUndefined;
		vk::Extent2D m_SwapChainExtent;
		vk::PresentModeKHR m_PresentMode = vk::PresentModeKHR::eFifo;
		std::optional<vk::PresentModeKHR> m_PresentModeOverride;

		std::vector<vk::Image> m_SwapChainImages;
		std::vector<vk::raii::ImageView> m_SwapChainImageViews;

		vk::raii::Image m_ColorImage = nullptr;
		vk::raii::DeviceMemory m_ColorImageMemory = nullptr;
		vk::raii::ImageView m_ColorImageView = nullptr;

		vk::raii::Image m_DepthImage = nullptr;
		vk::raii::DeviceMemory m_DepthImageMemory = nullptr;
		vk::raii::ImageView m_DepthImageView = nullptr;
		vk::Format m_DepthFormat = vk::Format::eUndefined;

		vk::raii::DescriptorPool m_DescriptorPool = nullptr;
		std::vector<vk::raii::DescriptorSet> m_DescriptorSets;
		vk::raii::DescriptorPool m_ImGuiDescriptorPool = nullptr;

		vk::raii::DescriptorSetLayout m_DescriptorSetLayout = nullptr;
		vk::raii::PipelineLayout m_PipelineLayout = nullptr;
		vk::raii::Pipeline m_GraphicsPipeline = nullptr;

		vk::raii::CommandPool m_GraphicsCommandPool = nullptr;
		vk::raii::CommandPool m_ComputeCommandPool = nullptr;
		vk::raii::CommandPool m_TransferCommandPool = nullptr;
		std::vector<vk::raii::CommandBuffer> m_SceneCommandBuffers;
		std::vector<vk::raii::CommandBuffer> m_CompositeCommandBuffers;

		std::vector<vk::raii::Semaphore> m_PresentCompleteSemaphores;
		std::vector<vk::raii::Semaphore> m_RenderFinishedSemaphores;

		std::atomic<bool> m_SwapchainRecreateRequested{ false };

		mutable std::mutex m_WindowCaptureMutex;
		std::filesystem::path m_WindowCapturePath;
		std::string m_WindowCaptureError;
		bool m_WindowCaptureRequested = false;
		bool m_WindowCaptureInFlight = false;
		uint32_t m_WindowCaptureWidth = 0;
		uint32_t m_WindowCaptureHeight = 0;
		vk::Format m_WindowCaptureFormat = vk::Format::eUndefined;
		uint64_t m_WindowCaptureSerial = 0;
		vk::raii::Buffer m_WindowCaptureBuffer = nullptr;
		vk::raii::DeviceMemory m_WindowCaptureMemory = nullptr;

		uint32_t m_FrameIndex = 0;
		uint32_t m_CurrentImageIndex = 0;
		uint32_t m_FrameCount = 0; // Total number of frames rendered since the application started
		uint32_t m_ImageCount = 0; // Number of images in the swapchain

		MemoryBudget m_MemoryBudget;
		ImGuiDescriptorSetManager m_ImGuiDescriptorSetManager;

		// Singleton instance
		static VulkanContext* s_Instance;
	};

	void BeginRenderPassDebugLabel(const vk::raii::CommandBuffer& cmd, std::string_view labelName);
	void EndRenderPassDebugLabel(const vk::raii::CommandBuffer& cmd);
    void InsertDebugLabel(const vk::raii::CommandBuffer& cmd, std::string_view labelName);

    } 