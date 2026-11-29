# Phase 1 — Multi-queue and timeline semaphore foundation

This document is the implementation guide for the first phase of the
multi-threaded renderer refactor. It is written against the code that exists in
this tree, not against a target architecture: the buffer pools, staging ring,
deferred reclaimer and asset task types referenced by earlier planning do not
exist yet and are built in Phase 2.

Phase 1 has one job: **replace the queue-selection and frame-synchronization
machinery without changing a single pixel of output.** Nothing is moved to
another thread in this phase. Keeping the observable behaviour identical is what
makes the phase testable under Khronos synchronization validation.

## Goals

- Select distinct graphics, present, async-compute and dedicated-transfer
  queues with explicit, logged fallbacks.
- Every queue owns a timeline semaphore; every submission goes through
  `vkQueueSubmit2` and signals that timeline.
- Replace the per-frame `vk::Fence` with a graphics-timeline wait.
- Remove the per-submit fence from the one-shot helpers.
- Fix the latent null-command-pool crash on single-family devices.
- Give Tracy one calibrated context per physical queue, gated on
  `timestampValidBits`.
- Make the required Vulkan 1.3 features explicit and check them during device
  selection.
- Add a queue-model override so the single-queue fallback can be tested on a
  split-family machine.

## Non-goals

- No render thread, no packet ring, no `RenderPacket`. Phase 3.
- No transfer-queue uploads, no QFOT, no staging ring. Phase 2.
- No async compute passes. Phase 4.
- No buffer or allocator changes. Phase 2a.
- No ImGui changes. The swapchain pass and platform windows stay on the main
  thread.

## Files

New:

- `KerberosEngine/Source/Renderer/VulkanQueue.hpp`
- `KerberosEngine/Source/Renderer/VulkanQueue.cpp`

Modified:

- `KerberosEngine/Source/VulkanContext.hpp`
- `KerberosEngine/Source/VulkanContext.cpp`
- `KerberosEngine/Source/Profiling/TracyGpuInstrumentation.hpp`
- `KerberosEngine/Source/Renderer/Renderer.cpp` (one `GetQueueFamilyInfo` call site)
- `KerberosEngine/Source/Renderer/AGENTS.md`

The engine CMake target globs `Source/**/*.cpp|hpp`, so the new files only need
a CMake re-configure, not a `CMakeLists.txt` edit.

## Invariants

1. **Binary semaphores remain for the swapchain.** `vkAcquireNextImageKHR` and
   `vkQueuePresentKHR` only accept binary semaphores. Timeline semaphores
   replace the *in-flight fence*, they do not replace
   `PresentComplete`/`RenderFinished`.
2. **`VulkanQueue::Submit` is the only submission path.** No call site may use
   a raw `vk::Queue::submit`/`submit2`. The wrapper is what keeps signal values
   monotonic.
3. **Value reservation and `vkQueueSubmit2` share one critical section.** A
   timeline signal value must be strictly increasing per submission on a queue.
   Reserving outside the lock is the classic async-compute deadlock.
4. **Never wait on a value that a later submission on the same queue will
   signal.** That is a host-side deadlock, not a validation error.
5. **`VK_QUEUE_FAMILY_IGNORED` stays everywhere in this phase.** All queues are
   still treated as if they could alias; QFOT arrives in Phase 2.
6. **No thread-safety claims beyond per-queue submission.** Command pools are
   still assumed to be used by one thread at a time.

## Commit plan

| # | Commit | Touches | Reverts cleanly? |
|---|---|---|---|
| 1 | Capability probe + required features | `VulkanContext.cpp` | yes |
| 2 | `VulkanQueue` + `QueueRole` | new files | yes |
| 3 | Queue selection + logical device | `VulkanContext.hpp/.cpp` | yes |
| 4 | Timeline frame sync | `VulkanContext.hpp/.cpp` | yes |
| 5 | Role-resolved pools + one-shot helpers | `VulkanContext.cpp` | yes |
| 6 | Per-queue Tracy + `AGENTS.md` | `VulkanContext.*`, `TracyGpuInstrumentation.hpp`, docs | yes |

Commits 1–3 keep the old frame loop working (queues are selected but the fence
still gates frames). Commit 4 is the behavioural switch. Doing 1–3 first means
the queue table can be validated by the log before it is load-bearing.

---

# Step 1 — Capability probe and required features

## 1.1 Why

`CreateLogicalDevice` copies every `getFeatures2` result into the enabled chain
and only unlinks unsupported *extension* chains. Nothing asserts that
`synchronization2`, `timelineSemaphore`, `dynamicRendering` or
`bufferDeviceAddress` are on, even though `pipelineBarrier2` is already used and
the buffer code allocates device addresses. Today this works by accident on
every desktop GPU. Phase 1 makes it explicit, and rejects devices during
selection instead of failing later inside a barrier.

These four are hard requirements of the current engine, not optional features.
Everything optional (`VK_EXT_descriptor_buffer`, mesh shaders, shader objects,
ray query, calibrated timestamps, and later `VK_KHR_present_wait`) keeps its
existing capability gate.

## 1.2 Add a helper near `PickPhysicalDevice`

```cpp
// VulkanContext.cpp, above PickPhysicalDevice

namespace
{
	struct RequiredCoreFeatures
	{
		bool TimelineSemaphore = false;
		bool BufferDeviceAddress = false;
		bool Synchronization2 = false;
		bool DynamicRendering = false;

		[[nodiscard]] bool Satisfied() const
		{
			return TimelineSemaphore && BufferDeviceAddress &&
			       Synchronization2 && DynamicRendering;
		}
	};

	RequiredCoreFeatures QueryRequiredCoreFeatures(const vk::raii::PhysicalDevice& device)
	{
		const auto features = device.getFeatures2<
			vk::PhysicalDeviceFeatures2,
			vk::PhysicalDeviceVulkan11Features,
			vk::PhysicalDeviceVulkan12Features,
			vk::PhysicalDeviceVulkan13Features>();

		const auto& vk12 = features.get<vk::PhysicalDeviceVulkan12Features>();
		const auto& vk13 = features.get<vk::PhysicalDeviceVulkan13Features>();

		return RequiredCoreFeatures{
			.TimelineSemaphore = vk12.timelineSemaphore == vk::True,
			.BufferDeviceAddress = vk12.bufferDeviceAddress == vk::True,
			.Synchronization2 = vk13.synchronization2 == vk::True,
			.DynamicRendering = vk13.dynamicRendering == vk::True,
		};
	}
}
```

`vk::Bool32` compares against `vk::True` directly; do not use `!= 0`.

## 1.3 Reject in `PickPhysicalDevice`

Insert after the existing `geometryShader` check:

```cpp
const RequiredCoreFeatures required = QueryRequiredCoreFeatures(device);
if (!required.Satisfied())
{
    Log::CoreWarn(
        "  -> Rejected: missing required Vulkan 1.3 features "
        "(timelineSemaphore={}, bufferDeviceAddress={}, synchronization2={}, dynamicRendering={})",
        required.TimelineSemaphore, required.BufferDeviceAddress,
        required.Synchronization2, required.DynamicRendering);
    continue;
}
```

## 1.4 Force-enable in `CreateLogicalDevice`

Right after `auto featureChain = m_SupportedFeatures;`:

```cpp
// Phase 1 relies on these being enabled, not merely supported. They are
// required by the existing renderer (synchronization2 barriers, dynamic
// rendering, device addresses) and by the frame timeline.
featureChain.get<vk::PhysicalDeviceVulkan12Features>().timelineSemaphore = vk::True;
featureChain.get<vk::PhysicalDeviceVulkan12Features>().bufferDeviceAddress = vk::True;
featureChain.get<vk::PhysicalDeviceVulkan13Features>().synchronization2 = vk::True;
featureChain.get<vk::PhysicalDeviceVulkan13Features>().dynamicRendering = vk::True;
```

---

# Step 2 — `VulkanQueue` and `QueueRole`

## 2.1 New file: `KerberosEngine/Source/Renderer/VulkanQueue.hpp`

```cpp
#pragma once

#include "Vulkan.hpp"

#include <cstdint>
#include <limits>
#include <mutex>
#include <span>
#include <string_view>

namespace Kerberos
{
	/// Logical consumers of the device queues. Graphics is also the fallback for
	/// every other role on devices with a single usable queue family.
	enum class QueueRole : std::uint8_t
	{
		Graphics = 0,
		Present,
		Compute,
		Transfer,
		Count
	};

	inline constexpr std::size_t QueueRoleCount = static_cast<std::size_t>(QueueRole::Count);
	inline constexpr std::uint32_t InvalidQueueFamily = (std::numeric_limits<std::uint32_t>::max)();

	[[nodiscard]] std::string_view ToString(QueueRole role) noexcept;

	/// One physical VkQueue plus the timeline semaphore every submission through
	/// this wrapper signals.
	///
	/// Invariants:
	///  - value reservation and vkQueueSubmit2 happen under one mutex, so signal
	///    values are monotonic in submission order;
	///  - Submit appends this queue's timeline signal itself; callers only
	///    describe waits and additional (binary) signals;
	///  - Submit may be called from any thread; Handle() must not be used for
	///    submission outside the wrapper.
	class VulkanQueue
	{
	public:
		VulkanQueue() = default;

		VulkanQueue(const VulkanQueue&) = delete;
		VulkanQueue& operator=(const VulkanQueue&) = delete;
		VulkanQueue(VulkanQueue&&) = delete;
		VulkanQueue& operator=(VulkanQueue&&) = delete;

		/// Initialises in place so VulkanContext can keep the queue as a value
		/// member. Assert-fails if called twice.
		void Initialize(vk::raii::Device& device, std::uint32_t family, std::uint32_t index,
		                QueueRole role);

		[[nodiscard]] bool IsValid() const noexcept { return static_cast<bool>(m_Handle); }
		[[nodiscard]] vk::Queue Handle() const noexcept { return m_Handle; }
		[[nodiscard]] std::uint32_t Family() const noexcept { return m_Family; }
		[[nodiscard]] std::uint32_t Index() const noexcept { return m_Index; }
		[[nodiscard]] QueueRole Role() const noexcept { return m_Role; }
		[[nodiscard]] vk::Semaphore Timeline() const noexcept { return *m_Timeline; }

		/// Submits command buffers and signals this queue's timeline.
		/// @return the timeline value the submission will signal.
		std::uint64_t Submit(std::span<const vk::CommandBufferSubmitInfo> commandBuffers,
		                     std::span<const vk::SemaphoreSubmitInfo> waitSemaphores = {},
		                     std::span<const vk::SemaphoreSubmitInfo> additionalSignals = {});

		/// Host wait on this queue's timeline. Returns immediately for value 0,
		/// which is the initial state of an untouched queue.
		void WaitFor(std::uint64_t value,
		             std::uint64_t timeout = (std::numeric_limits<std::uint64_t>::max)()) const;

		/// Highest value handed out by Submit. Waiting on it is the timeline
		/// equivalent of vkQueueWaitIdle.
		[[nodiscard]] std::uint64_t LastSubmittedValue() const;

		[[nodiscard]] std::uint64_t CompletedValue() const;

	private:
		vk::Device          m_Device{};
		vk::Queue           m_Handle{};
		QueueRole           m_Role = QueueRole::Graphics;
		std::uint32_t       m_Family = InvalidQueueFamily;
		std::uint32_t       m_Index = 0;
		vk::raii::Semaphore m_Timeline = nullptr;
		std::uint64_t       m_NextSignalValue = 1;
		mutable std::mutex  m_SubmitMutex;
	};
}
```

## 2.2 New file: `KerberosEngine/Source/Renderer/VulkanQueue.cpp`

```cpp
#include "VulkanQueue.hpp"

#include "Profiling/Profilers.hpp"

import Kerberos;

namespace Kerberos
{
	std::string_view ToString(const QueueRole role) noexcept
	{
		switch (role)
		{
		case QueueRole::Graphics: return "Graphics";
		case QueueRole::Present:  return "Present";
		case QueueRole::Compute:  return "Compute";
		case QueueRole::Transfer: return "Transfer";
		default:                  return "Unknown";
		}
	}

	void VulkanQueue::Initialize(vk::raii::Device& device, const std::uint32_t family,
	                             const std::uint32_t index, const QueueRole role)
	{
		KBR_TRACY_FUNCTION();

		KBRAssert(!IsValid(), "VulkanQueue is already initialized");
		KBRAssert(family != InvalidQueueFamily, "VulkanQueue requires a valid queue family");

		m_Device = *device;
		m_Handle = *device.getQueue(family, index);
		m_Family = family;
		m_Index = index;
		m_Role = role;

		constexpr vk::SemaphoreTypeCreateInfo timelineTypeInfo{
			.semaphoreType = vk::SemaphoreType::eTimeline,
			.initialValue = 0
		};
		const vk::SemaphoreCreateInfo timelineCreateInfo{ .pNext = &timelineTypeInfo };
		m_Timeline = vk::raii::Semaphore(device, timelineCreateInfo);
	}

	std::uint64_t VulkanQueue::Submit(
		const std::span<const vk::CommandBufferSubmitInfo> commandBuffers,
		const std::span<const vk::SemaphoreSubmitInfo> waitSemaphores,
		const std::span<const vk::SemaphoreSubmitInfo> additionalSignals)
	{
		KBR_TRACY_FUNCTION();

		KBRAssert(IsValid(), "Cannot submit to an uninitialized VulkanQueue");
		KBRAssert(!commandBuffers.empty(), "Cannot submit an empty command buffer batch");

		std::scoped_lock lock(m_SubmitMutex);

		// Reserved but not committed: if submit2 throws, the value was never
		// signalled and must be reused by the next attempt.
		const std::uint64_t signalValue = m_NextSignalValue;

		std::vector<vk::SemaphoreSubmitInfo> signals;
		signals.reserve(additionalSignals.size() + 1);
		signals.assign(additionalSignals.begin(), additionalSignals.end());
		signals.push_back(vk::SemaphoreSubmitInfo{
			.semaphore = *m_Timeline,
			.value = signalValue,
			.stageMask = vk::PipelineStageFlagBits2::eAllCommands
		});

		const vk::SubmitInfo2 submitInfo{
			.waitSemaphoreInfoCount = static_cast<std::uint32_t>(waitSemaphores.size()),
			.pWaitSemaphoreInfos = waitSemaphores.data(),
			.commandBufferInfoCount = static_cast<std::uint32_t>(commandBuffers.size()),
			.pCommandBufferInfos = commandBuffers.data(),
			.signalSemaphoreInfoCount = static_cast<std::uint32_t>(signals.size()),
			.pSignalSemaphoreInfos = signals.data()
		};

		try
		{
			m_Handle.submit2(submitInfo, nullptr);
		}
		catch (...)
		{
			Log::CoreError("vkQueueSubmit2 failed on the {} queue (family {}, index {})",
			               ToString(m_Role), m_Family, m_Index);
			throw;
		}

		m_NextSignalValue = signalValue + 1;
		return signalValue;
	}

	void VulkanQueue::WaitFor(const std::uint64_t value, const std::uint64_t timeout) const
	{
		if (value == 0)
		{
			return;
		}

		const vk::Semaphore semaphore = *m_Timeline;
		const vk::SemaphoreWaitInfo waitInfo{
			.semaphoreCount = 1,
			.pSemaphores = &semaphore,
			.pValues = &value
		};

		const vk::Result result = m_Device.waitSemaphores(waitInfo, timeout);
		if (result != vk::Result::eSuccess)
		{
			Log::CoreError("Timeline wait for value {} failed on the {} queue: {}",
			               value, ToString(m_Role), vk::to_string(result));
		}
		KBRAssert(result == vk::Result::eSuccess, "Timeline wait failed");
	}

	std::uint64_t VulkanQueue::LastSubmittedValue() const
	{
		std::scoped_lock lock(m_SubmitMutex);
		return m_NextSignalValue - 1;
	}

	std::uint64_t VulkanQueue::CompletedValue() const
	{
		return m_Device.getSemaphoreCounterValue(*m_Timeline);
	}
}
```

Notes:

- `stageMask` on a *signal* `SemaphoreSubmitInfo` is ignored by the spec; it is
  set to `eAllCommands` to match Khronos samples and keep the structs readable.
- `m_Timeline` is destroyed by `VulkanQueue`'s implicit destructor, which runs
  when `VulkanContext` is destroyed. Queues are declared after `m_Device`, so
  they are destroyed before it.
- `LastSubmittedValue` and `CompletedValue` are different things: one is a host
  bookkeeping value, the other queries the device.

---

# Step 3 — Queue selection and logical device

## 3.1 Replace `QueueFamilyInfo`

In `VulkanContext.hpp`, add `#include "Renderer/VulkanQueue.hpp"` and
`#include <array>` next to the existing includes, remove `struct
QueueFamilyInfo`, and add:

```cpp
		struct QueueSelection
		{
			struct QueueSlot
			{
				std::uint32_t Family = InvalidQueueFamily;
				std::uint32_t Index = 0;

				[[nodiscard]] bool IsValid() const { return Family != InvalidQueueFamily; }
				[[nodiscard]] bool SameQueue(const QueueSlot& other) const
				{
					return Family == other.Family && Index == other.Index;
				}
			};

			QueueSlot Graphics{};
			QueueSlot Present{};
			QueueSlot Compute{};
			QueueSlot Transfer{};

			/// Compute family does not support graphics: real async compute.
			bool AsyncCompute = false;
			/// Compute resolves to a different queue than graphics, async or not.
			bool SeparateCompute = false;
			/// Transfer resolves to a different queue than graphics.
			bool SeparateTransfer = false;
			/// Transfer family supports neither graphics nor compute.
			bool DedicatedTransfer = false;

			[[nodiscard]] const QueueSlot& Get(QueueRole role) const
			{
				switch (role)
				{
				case QueueRole::Graphics: return Graphics;
				case QueueRole::Present:  return Present;
				case QueueRole::Compute:  return Compute;
				case QueueRole::Transfer: return Transfer;
				default:                  return Graphics;
				}
			}
		};
```

Public accessors:

```cpp
		[[nodiscard]] const QueueSelection& GetQueueSelection() const { return m_QueueSelection; }
		[[nodiscard]] bool HasAsyncComputeQueue() const { return m_QueueSelection.AsyncCompute; }
		[[nodiscard]] bool HasDedicatedTransferQueue() const { return m_QueueSelection.DedicatedTransfer; }

		/// Returns the queue wrapper for a role. The reference stays valid for the
		/// lifetime of the context; roles always resolve to a real queue.
		[[nodiscard]] VulkanQueue& GetQueue(QueueRole role) const;
```

`GetQueue` is `const` and returns a non-const reference to a `mutable` member.
That is deliberate: `VulkanContext` is a process-level singleton and the
one-shot helpers are `const` for legacy call-site reasons.

Replace the members:

```cpp
		mutable VulkanQueue m_GraphicsQueue{};
		mutable VulkanQueue m_PresentQueue{};
		mutable VulkanQueue m_ComputeQueue{};
		mutable VulkanQueue m_TransferQueue{};
		QueueSelection m_QueueSelection{};

		std::array<std::uint64_t, MaxFramesInFlight> m_FramePendingValue{};
```

Delete `m_InFlightFences`. Keep `m_PresentCompleteSemaphores` and
`m_RenderFinishedSemaphores`.

Replace the `FindQueueFamilies` declaration with `SelectQueues`.

## 3.2 `SelectQueues`

```cpp
	VulkanContext::QueueSelection VulkanContext::SelectQueues(
		const vk::raii::PhysicalDevice& physicalDevice,
		const vk::raii::SurfaceKHR& surface)
	{
		std::vector<vk::QueueFamilyProperties> families;
		for (const auto& properties : physicalDevice.getQueueFamilyProperties2())
		{
			families.push_back(properties.queueFamilyProperties);
		}

		const auto supports = [&families](const std::uint32_t index, const vk::QueueFlagBits bit)
		{
			return index < families.size() &&
			       (families[index].queueFlags & bit) != static_cast<vk::QueueFlags>(0);
		};

		QueueSelection selection{};

		// --- Graphics -------------------------------------------------------
		for (std::uint32_t i = 0; i < families.size(); ++i)
		{
			if (supports(i, vk::QueueFlagBits::eGraphics))
			{
				selection.Graphics.Family = i;
				break;
			}
		}
		if (!selection.Graphics.IsValid())
		{
			throw std::runtime_error("Could not find a graphics queue family");
		}

		// --- Present --------------------------------------------------------
		// Prefer the graphics family so present does not add a cross-family hop.
		if (physicalDevice.getSurfaceSupportKHR(selection.Graphics.Family, *surface))
		{
			selection.Present.Family = selection.Graphics.Family;
		}
		else
		{
			for (std::uint32_t i = 0; i < families.size(); ++i)
			{
				if (physicalDevice.getSurfaceSupportKHR(i, *surface))
				{
					selection.Present.Family = i;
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
			    i == selection.Graphics.Family)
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

		selection.Compute.Family = asyncComputeFamily
			? *asyncComputeFamily
			: separateComputeFamily ? *separateComputeFamily : selection.Graphics.Family;

		// --- Transfer -------------------------------------------------------
		// Tier 1: transfer-only family.
		// Tier 2: a transfer family that is not the graphics family.
		// Tier 3: graphics family (transfer is implicitly supported there).
		std::optional<std::uint32_t> dedicatedTransferFamily;
		std::optional<std::uint32_t> separateTransferFamily;
		for (std::uint32_t i = 0; i < families.size(); ++i)
		{
			if (!supports(i, vk::QueueFlagBits::eTransfer) ||
			    i == selection.Graphics.Family)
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

		selection.Transfer.Family = dedicatedTransferFamily
			? *dedicatedTransferFamily
			: separateTransferFamily ? *separateTransferFamily : selection.Graphics.Family;

		// --- Queue indices --------------------------------------------------
		// Roles sharing a family get distinct queues when the family has more
		// than one. Graphics and present deliberately share index 0.
		std::array<std::uint32_t, 32> nextIndex{};
		const auto takeQueue = [&families, &nextIndex](QueueSelection::QueueSlot& slot,
		                                               const std::uint32_t family)
		{
			slot.Family = family;
			const std::uint32_t available = families[family].queueCount;
			const std::uint32_t candidate = nextIndex[family];
			slot.Index = candidate < available ? candidate : 0;
			nextIndex[family] = (std::max)(nextIndex[family], slot.Index + 1);
		};

		selection.Graphics.Index = 0;
		nextIndex[selection.Graphics.Family] = 1;

		if (selection.Present.Family == selection.Graphics.Family)
		{
			selection.Present.Index = 0;
		}
		else
		{
			takeQueue(selection.Present, selection.Present.Family);
		}

		takeQueue(selection.Compute, selection.Compute.Family);
		takeQueue(selection.Transfer, selection.Transfer.Family);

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
```

`SelectQueues` needs `<cstdlib>` for `std::getenv`; `VulkanContext.cpp` already
includes `<algorithm>`, `<optional>` and the views header transitively through
`VulkanContext.hpp`.

Why the explicit queue indices matter: a compute+transfer-only family can hand
out two independent queues. Without counting, `Transfer.Index` would alias
`Compute.Index` and Phase 2's uploader would contend with compute submissions.

## 3.3 Device creation

```cpp
	void VulkanContext::CreateLogicalDevice()
	{
		m_QueueSelection = SelectQueues(m_PhysicalDevice, m_Surface);

		struct FamilyRequest
		{
			std::uint32_t Family = InvalidQueueFamily;
			std::uint32_t Count = 0;
			float Priority = 1.0f;
		};

		std::vector<FamilyRequest> requests;
		const auto requestFamily = [&requests](const std::uint32_t family, const float priority)
		{
			auto it = std::ranges::find_if(requests, [family](const FamilyRequest& request)
			{
				return request.Family == family;
			});
			if (it == requests.end())
			{
				requests.push_back(FamilyRequest{ .Family = family, .Priority = priority });
				return;
			}
			it->Priority = (std::max)(it->Priority, priority);
		};

		// Priority only matters on time-sliced hardware; transfer is deliberately
		// lower so it cannot starve the frame.
		const auto rolePriority = [this](const QueueRole role)
		{
			return role == QueueRole::Transfer &&
			       m_QueueSelection.Transfer.Family != m_QueueSelection.Graphics.Family
				? 0.5f : 1.0f;
		};

		for (const QueueRole role : { QueueRole::Graphics, QueueRole::Present,
		                              QueueRole::Compute, QueueRole::Transfer })
		{
			const auto& slot = m_QueueSelection.Get(role);
			requestFamily(slot.Family, rolePriority(role));
		}

		// queueCount must cover the highest index used for each family.
		for (const QueueRole role : { QueueRole::Graphics, QueueRole::Present,
		                              QueueRole::Compute, QueueRole::Transfer })
		{
			const auto& slot = m_QueueSelection.Get(role);
			auto it = std::ranges::find_if(requests, [&slot](const FamilyRequest& request)
			{
				return request.Family == slot.Family;
			});
			it->Count = (std::max)(it->Count, slot.Index + 1);
		}

		std::vector<vk::DeviceQueueCreateInfo> queueCreateInfos;
		std::vector<std::vector<float>> priorityStorage;
		queueCreateInfos.reserve(requests.size());
		priorityStorage.reserve(requests.size());

		for (const FamilyRequest& request : requests)
		{
			priorityStorage.emplace_back(request.Count, request.Priority);
			queueCreateInfos.push_back(vk::DeviceQueueCreateInfo{
				.queueFamilyIndex = request.Family,
				.queueCount = request.Count,
				.pQueuePriorities = priorityStorage.back().data()
			});
		}
		// ... existing feature-chain code, then:
		//   .queueCreateInfoCount = static_cast<uint32_t>(queueCreateInfos.size())
		//   .pQueueCreateInfos = queueCreateInfos.data()

		m_GraphicsQueue.Initialize(m_Device, m_QueueSelection.Graphics.Family,
		                           m_QueueSelection.Graphics.Index, QueueRole::Graphics);
		m_PresentQueue.Initialize(m_Device, m_QueueSelection.Present.Family,
		                          m_QueueSelection.Present.Index, QueueRole::Present);
		m_ComputeQueue.Initialize(m_Device, m_QueueSelection.Compute.Family,
		                          m_QueueSelection.Compute.Index, QueueRole::Compute);
		m_TransferQueue.Initialize(m_Device, m_QueueSelection.Transfer.Family,
		                           m_QueueSelection.Transfer.Index, QueueRole::Transfer);

		// Template overload (uses T::objectType); a raw vk::Queue does not
		// implicitly convert to the uint64_t overload's first parameter.
		SetObjectDebugName(m_GraphicsQueue.Handle(), "Graphics Queue");
		SetObjectDebugName(m_GraphicsQueue.Timeline(), "Graphics Timeline");
		if (m_QueueSelection.SeparateCompute)
		{
			SetObjectDebugName(m_ComputeQueue.Handle(), "Compute Queue");
			SetObjectDebugName(m_ComputeQueue.Timeline(), "Compute Timeline");
		}
		if (m_QueueSelection.SeparateTransfer)
		{
			SetObjectDebugName(m_TransferQueue.Handle(), "Transfer Queue");
			SetObjectDebugName(m_TransferQueue.Timeline(), "Transfer Timeline");
		}
		if (!m_QueueSelection.Present.SameQueue(m_QueueSelection.Graphics))
		{
			Log::CoreWarn("Present queue is a distinct queue (family {})", m_QueueSelection.Present.Family);
		}

		Log::CoreInfo(
			"Queue model\n"
			"\tgraphics {}:{}\n"
			"\tpresent  {}:{}\n"
			"\tcompute  {}:{}  async={} separate={}\n"
			"\ttransfer {}:{}  separate={} dedicated={}",
			m_QueueSelection.Graphics.Family, m_QueueSelection.Graphics.Index,
			m_QueueSelection.Present.Family, m_QueueSelection.Present.Index,
			m_QueueSelection.Compute.Family, m_QueueSelection.Compute.Index,
			m_QueueSelection.AsyncCompute, m_QueueSelection.SeparateCompute,
			m_QueueSelection.Transfer.Family, m_QueueSelection.Transfer.Index,
			m_QueueSelection.SeparateTransfer, m_QueueSelection.DedicatedTransfer);
	}
```

`priorityStorage.reserve` before `emplace_back` is load-bearing: the
`pQueuePriorities` pointers must stay valid until `vkCreateDevice` returns.

## 3.4 `GetQueue`

```cpp
	VulkanQueue& VulkanContext::GetQueue(const QueueRole role) const
	{
		switch (role)
		{
		case QueueRole::Graphics: return m_GraphicsQueue;
		case QueueRole::Present:  return m_PresentQueue;
		case QueueRole::Compute:  return m_ComputeQueue;
		case QueueRole::Transfer: return m_TransferQueue;
		default:
			KBRAssert(false, "Unsupported queue role");
			return m_GraphicsQueue;
		}
	}
```

The one external call site of the old struct is in `Renderer::CreateResources`
(`Renderer.cpp:2099`):

```cpp
// before
const auto& queueFamilyInfo = context.GetQueueFamilyInfo();
const auto queueFamilyProperties = context.GetPhysicalDevice().getQueueFamilyProperties();
s_Data->SupportsGPUTimestamps = false;
if (queueFamilyInfo.graphics < queueFamilyProperties.size()) {
    s_Data->SupportsGPUTimestamps = queueFamilyProperties[queueFamilyInfo.graphics].timestampValidBits > 0;
}

// after
const auto& queueSelection = context.GetQueueSelection();
const auto queueFamilyProperties = context.GetPhysicalDevice().getQueueFamilyProperties();
s_Data->SupportsGPUTimestamps = false;
if (queueSelection.Graphics.Family < queueFamilyProperties.size()) {
    s_Data->SupportsGPUTimestamps =
        queueFamilyProperties[queueSelection.Graphics.Family].timestampValidBits > 0;
}
```

---

# Step 4 — Timeline frame sync

## 4.1 Sync object creation

```cpp
	void VulkanContext::CreateSyncObjects()
	{
		KBRAssert(m_PresentCompleteSemaphores.empty() &&
		          m_RenderFinishedSemaphores.empty(),
		          "Sync objects are not empty");

		// Presentation consumes these, so they stay binary.
		m_RenderFinishedSemaphores.reserve(m_SwapChainImages.size());
		for (size_t i = 0; i < m_SwapChainImages.size(); ++i)
		{
			m_RenderFinishedSemaphores.emplace_back(m_Device, vk::SemaphoreCreateInfo());
		}

		m_PresentCompleteSemaphores.reserve(MaxFramesInFlight);
		for (size_t i = 0; i < MaxFramesInFlight; ++i)
		{
			m_PresentCompleteSemaphores.emplace_back(m_Device, vk::SemaphoreCreateInfo());
		}

		m_FramePendingValue.fill(0);
	}
```

## 4.2 `Draw`

```cpp
	void VulkanContext::Draw()
	{
		KBR_TRACY_FUNCTION();

		{
			KBR_FRAME_SCOPE(Profiling::FrameScope::VkWaitFences);
			// Replaces waitForFences: waiting on the value the previous submission
			// on this slot signalled. The acquire semaphore for this slot is
			// guaranteed unsignalled after this point.
			m_GraphicsQueue.WaitFor(m_FramePendingValue[m_FrameIndex]);
		}

		uint32_t imageIndex = 0;
		{
			KBR_FRAME_SCOPE(Profiling::FrameScope::VkAcquire);
			auto [result, acquiredImageIndex] = m_SwapChain.acquireNextImage(
				(std::numeric_limits<uint64_t>::max)(),
				*m_PresentCompleteSemaphores[m_FrameIndex], nullptr);
			if (result == vk::Result::eErrorOutOfDateKHR)
			{
				RecreateSwapchain();
				return;
			}
			if (result != vk::Result::eSuccess && result != vk::Result::eSuboptimalKHR)
			{
				throw std::runtime_error("failed to acquire swap chain image");
			}
			imageIndex = acquiredImageIndex;
		}
		m_CurrentImageIndex = imageIndex;

		{
			KBR_FRAME_SCOPE(Profiling::FrameScope::VkRecord);
			m_CommandBuffers[m_FrameIndex].reset();
			SetObjectDebugName(m_CommandBuffers[m_FrameIndex],
			                   "Render CommandBuffer " + std::to_string(m_FrameIndex));
			RecordCommandBuffer(m_CurrentImageIndex);
		}

		std::array<vk::SemaphoreSubmitInfo, 2> additionalSignals{};
		uint32_t additionalSignalCount = 0;

		additionalSignals[additionalSignalCount++] = vk::SemaphoreSubmitInfo{
			.semaphore = *m_RenderFinishedSemaphores[imageIndex],
			.value = 0,
			.stageMask = vk::PipelineStageFlagBits2::eAllCommands
		};

		vk::Semaphore mousePickingSemaphore = VK_NULL_HANDLE;
		uint64_t mousePickingValue = 0;
		if (Renderer::ConsumePendingMousePickingTimelineSignal(mousePickingSemaphore,
		                                                       mousePickingValue))
		{
			additionalSignals[additionalSignalCount++] = vk::SemaphoreSubmitInfo{
				.semaphore = mousePickingSemaphore,
				.value = mousePickingValue,
				.stageMask = vk::PipelineStageFlagBits2::eAllCommands
			};
		}

		const std::array<vk::SemaphoreSubmitInfo, 1> waits{
			vk::SemaphoreSubmitInfo{
				.semaphore = *m_PresentCompleteSemaphores[m_FrameIndex],
				.value = 0,
				.stageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput
			}
		};
		const std::array<vk::CommandBufferSubmitInfo, 1> commands{
			vk::CommandBufferSubmitInfo{ .commandBuffer = *m_CommandBuffers[m_FrameIndex] }
		};

		{
			KBR_FRAME_SCOPE(Profiling::FrameScope::VkSubmit);
			m_FramePendingValue[m_FrameIndex] = m_GraphicsQueue.Submit(
				commands,
				waits,
				std::span{ additionalSignals }.first(additionalSignalCount));
		}

		// Refresh the memory budget info. Eventually this should only run when
		// resources are created/destroyed or the window is open.
		m_MemoryBudget.UpdateMemoryBudgetInfo();

		m_FrameCount++;
	}
```

## 4.3 `Present`

Unchanged apart from using the wrapper's handle:

```cpp
	const vk::PresentInfoKHR presentInfoKHR{
		.waitSemaphoreCount = 1,
		.pWaitSemaphores = &*m_RenderFinishedSemaphores[m_CurrentImageIndex],
		.swapchainCount = 1,
		.pSwapchains = &*m_SwapChain,
		.pImageIndices = &m_CurrentImageIndex
	};

	try
	{
		const auto result = m_PresentQueue.Handle().presentKHR(presentInfoKHR);
		...
	}
```

`m_PresentQueue` must never be used for submission. If you prefer to enforce
that, add `KBRAssert(role != QueueRole::Present)` inside `VulkanQueue::Submit`;
the present wrapper still needs its `vk::Queue` handle.

## 4.4 `WaitIdle`

```cpp
	void VulkanContext::WaitIdle() const
	{
		m_GraphicsQueue.WaitFor(m_GraphicsQueue.LastSubmittedValue());
		m_ComputeQueue.WaitFor(m_ComputeQueue.LastSubmittedValue());
		m_TransferQueue.WaitFor(m_TransferQueue.LastSubmittedValue());
	}
```

Keep `m_Device.waitIdle()` in `Cleanup` and `RecreateSwapchain`. They are
allowed to be blunt, and Phase 3 will make them thread-aware.

---

# Step 5 — Role-resolved command pools and one-shot helpers

## 5.1 Command pools

```cpp
	void VulkanContext::CreateCommandPools()
	{
		// A pool per role, always. On single-family devices this creates three
		// pools on the graphics family, which is legal and removes the old null
		// pool crash in Submit()/BeginSingleTimeCommands().
		const auto createPool = [this](const QueueRole role)
		{
			const auto& slot = m_QueueSelection.Get(role);
			return vk::raii::CommandPool(m_Device, vk::CommandPoolCreateInfo{
				.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
				.queueFamilyIndex = slot.Family
			});
		};

		m_GraphicsCommandPool = createPool(QueueRole::Graphics);
		m_ComputeCommandPool = createPool(QueueRole::Compute);
		m_TransferCommandPool = createPool(QueueRole::Transfer);
	}
```

## 5.2 Role mapping

```cpp
	static QueueRole ToQueueRole(const VulkanContext::OperationType type)
	{
		switch (type)
		{
		case VulkanContext::OperationType::Graphics: return QueueRole::Graphics;
		case VulkanContext::OperationType::Compute:  return QueueRole::Compute;
		case VulkanContext::OperationType::Transfer: return QueueRole::Transfer;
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
```

## 5.3 `Submit`

```cpp
	void VulkanContext::Submit(const OperationType type,
	                           const std::function<void(const vk::raii::CommandBuffer&)>& cmd) const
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
```

The command buffer is freed when `commandBuffer` leaves scope, after the host
wait completed.

## 5.4 `BeginSingleTimeCommands` / `EndSingleTimeCommands`

```cpp
	vk::raii::CommandBuffer VulkanContext::BeginSingleTimeCommands(const OperationType type) const
	{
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

	void VulkanContext::EndSingleTimeCommands(const vk::raii::CommandBuffer& commandBuffer,
	                                          const OperationType type) const
	{
		commandBuffer.end();

		std::array<vk::CommandBufferSubmitInfo, 1> commands{
			vk::CommandBufferSubmitInfo{ .commandBuffer = *commandBuffer }
		};

		VulkanQueue& queue = GetQueue(ToQueueRole(type));
		queue.WaitFor(queue.Submit(commands));
	}
```

The graphics-only overload (`EndSingleTimeCommands(cmd, signalTimelineSemaphore,
value)`) becomes:

```cpp
	void VulkanContext::EndSingleTimeCommands(const vk::raii::CommandBuffer& commandBuffer,
	                                          const vk::raii::Semaphore* signalTimelineSemaphore,
	                                          const uint64_t signalTimelineValue) const
	{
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
```

## 5.5 `CopyBuffer`

```cpp
	void VulkanContext::CopyBuffer(const vk::raii::Buffer& srcBuffer,
	                               const vk::raii::Buffer& dstBuffer,
	                               const vk::DeviceSize size,
	                               const vk::raii::Semaphore* waitSemaphore,
	                               const vk::raii::Semaphore* signalSemaphore) const
	{
		KBR_TRACY_FUNCTION();

		const QueueRole role = m_QueueSelection.SeparateTransfer
			? QueueRole::Transfer
			: QueueRole::Graphics;
		VulkanQueue& queue = GetQueue(role);

		const vk::CommandBufferAllocateInfo allocInfo{
			.commandPool = GetCommandPool(role),
			.level = vk::CommandBufferLevel::ePrimary,
			.commandBufferCount = 1
		};
		const vk::raii::CommandBuffer copyCmd =
			std::move(m_Device.allocateCommandBuffers(allocInfo).front());

		copyCmd.begin({ .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit });
		copyCmd.copyBuffer(*srcBuffer, *dstBuffer, vk::BufferCopy{ .size = size });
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
```

The old version passed a wait semaphore without `pWaitDstStageMask`, which is
invalid Vulkan if anyone ever supplied one. The new path always sets a stage
mask.

---

# Step 6 — Per-queue Tracy contexts

## 6.1 Header

`TracyGpuInstrumentation.hpp`:

```cpp
#if defined(KBR_ENABLE_TRACY)
#include <vulkan/vulkan.h>
#include <tracy/TracyVulkan.hpp>

#include "Renderer/VulkanQueue.hpp"

namespace Kerberos {

/// Vulkan Tracy contexts owned by VulkanContext, one per physical queue.
/// A role returns nullptr when the queue cannot be profiled (no calibrated
/// timestamps, or timestampValidBits == 0 on that family).
TracyVkCtx GetTracyContext(QueueRole role = QueueRole::Graphics);

}
```

The default argument keeps the ~20 existing `GetTracyContext()` call sites
compiling unchanged; they all record into graphics command buffers.

## 6.2 Implementation

Replace the single global with:

```cpp
namespace {
#if defined(KBR_ENABLE_TRACY)
	std::array<TracyVkCtx, QueueRoleCount> g_TracyContexts{};
	std::array<vk::raii::CommandBuffer, QueueRoleCount> g_TracyCalibrationBuffers{};
#endif
}

namespace Kerberos
{
#if defined(KBR_ENABLE_TRACY)
	TracyVkCtx GetTracyContext(const QueueRole role)
	{
		return g_TracyContexts[static_cast<std::size_t>(role)];
	}
#endif
```

`SetupTracyGPUProfiling` becomes:

```cpp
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

			if (slot.Family >= families.size() || families[slot.Family].timestampValidBits == 0)
			{
				Log::CoreWarn("Tracy GPU profiling skipped for the {} queue: timestampValidBits == 0.",
				              ToString(role));
				continue;
			}

			const bool alreadyProfiled = std::ranges::any_of(profiledQueues,
				[&slot](const ProfiledQueue& candidate)
				{
					return candidate.Family == slot.Family && candidate.Index == slot.Index;
				});

			if (!alreadyProfiled)
			{
				profiledQueues.push_back(ProfiledQueue{ .Family = slot.Family, .Index = slot.Index });

				// Tracy keeps and submits this command buffer for calibration, so it
				// must live as long as the context and come from the same family.
				g_TracyCalibrationBuffers[index] = std::move(
					vk::raii::CommandBuffers(m_Device, vk::CommandBufferAllocateInfo{
						.commandPool = GetCommandPool(role),
						.level = vk::CommandBufferLevel::ePrimary,
						.commandBufferCount = 1
					}).front());

				g_TracyContexts[index] = TracyVkContextCalibrated(
					*m_PhysicalDevice, *m_Device, GetQueue(role).Handle(),
					*g_TracyCalibrationBuffers[index],
					getTimeDomains, getCalibratedTimestamps);

				TracyVkContextName(g_TracyContexts[index], ToString(role).data(), 8);
			}

			// Roles can alias one physical queue (single-family devices, or a
			// compute+transfer family). Share the context so their zones are not
			// silently dropped.
			for (const QueueRole other : { QueueRole::Graphics, QueueRole::Compute, QueueRole::Transfer })
			{
				const auto& otherSlot = m_QueueSelection.Get(other);
				if (otherSlot.Family == slot.Family && otherSlot.Index == slot.Index)
				{
					g_TracyContexts[static_cast<std::size_t>(other)] = g_TracyContexts[index];
				}
			}
		}
#endif
	}
```

Two things this fixes: the calibration buffer must come from the **role's**
command pool (not the graphics pool), and two roles aliasing one physical queue
must share one `TracyVkCtx` — creating two contexts for the same queue is
invalid and would also make `TracyVkCollect` ambiguous.

`RecordCommandBuffer` becomes:

```cpp
#if defined(KBR_ENABLE_TRACY)
	KBR_TRACY_GPU_COLLECT(GetTracyContext(QueueRole::Graphics), *m_CommandBuffers[m_FrameIndex]);
#endif
```

Do **not** collect the same command buffer into two contexts. Each context
collects exactly the command buffers submitted to its queue.

---

# Step 7 — Documentation

Update `KerberosEngine/Source/Renderer/AGENTS.md`:

- "Frame and thread model": the Vulkan boundary is still single-threaded, but
  every submission now goes through `VulkanQueue` and signals that queue's
  timeline; binary semaphores exist only for acquire/present.
- "Vulkan device and swapchain": replace the queue-family paragraph with the
  role/fallback table, the `KBR_FORCE_QUEUE_MODEL` override, the required
  Vulkan 1.3 feature list, and the per-role command pools.
- "Validation and diagnostics": add that Tracy contexts are per queue and
  skipped when `timestampValidBits == 0`.

---

# Validation plan

## Automated

```powershell
cmake --preset vs2026
cmake --build --preset vs2026-debug
```

Debug already enables `VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT`
(`VulkanContext.cpp`). A clean run of the editor is the primary gate.

## Manual matrix

| Case | Command / action | Expected |
|---|---|---|
| Split model | default | Log shows distinct compute/transfer families on a desktop GPU |
| Forced single | `$env:KBR_FORCE_QUEUE_MODEL="single"` | All roles on the graphics family, async=false, dedicated=false, identical output |
| Single-family device | iGPU / forced single | No null pool, no crash in `Submit(Compute/Transfer)` |
| Frame sync | run 60 s, resize window during run | No sync validation errors, no device lost |
| Swapchain recreate | rapid resize + alt-tab | Presentation intact, timeline waits complete |
| ImGui viewports | drag a docked panel into its own OS window | Platform windows still present; they stay on the main thread |
| Mouse picking | click the viewport | Entity is picked; mouse-picking timeline still signals |
| Tracy | build with `KBR_ENABLE_TRACY=ON` | One context per profiled queue; no context when timestamp bits are zero |
| Missing extension | temporarily rename `VK_EXT_calibrated_timestamps` gate | Renderer runs, Tracy disabled with a warning |

## What a sync-validation failure usually means here

- "Hazard against previously submitted command buffer": a wait semaphore is
  missing or the wait stage is too late. `PresentComplete` must be waited at
  `eColorAttachmentOutput` because the first use is the begin-render transition.
- Queue family ownership mismatch: should not happen in this phase; you left a
  QFOT barrier in by accident.
- Signal value not increasing: two `VulkanQueue` wrappers were created over the
  same physical queue, or a raw `submit` call bypassed the wrapper.

---

# Pitfalls

1. **A timeline signal value only has to be monotonic per semaphore, but two
   queues signalling the same semaphore interleaved can violate "strictly
   increasing" in submission order.** One semaphore per queue avoids the entire
   class of problem. Do not share a timeline between roles.
2. **`WaitFor(LastSubmittedValue())` is not the same as `device.waitIdle()`**
   for work submitted to another queue. `WaitIdle` waits all three, which is why
   the implementation above belongs on the context, not on a single queue.
3. **Present must not submit.** `m_PresentQueue` exists to hold the handle for
   `vkQueuePresentKHR`; if a future change submits to it, its timeline is
   unused and the submit bypasses the frame gate.
4. **`m_FramePendingValue` must be indexed by frame slot, not image index.** The
   acquire semaphore belongs to the slot; the render-finished semaphore belongs
   to the image. Mixing the two produces intermittent validation errors under
   resize.
5. **Do not add a QFOT barrier in this phase.** `VK_QUEUE_FAMILY_IGNORED` is
   still correct because every queue is treated as potentially aliased. Adding
   half of Phase 2 now makes the release/acquire pairing impossible to reason
   about.
6. **`SetObjectDebugName` on a timeline semaphore requires the debug-utils
   extension.** It is already created in debug builds; in release the call is a
   no-op path, which is what the existing code does for queues.
7. **`priorityStorage.reserve` matters.** Without it, the vector reallocation
   invalidates every `pQueuePriorities` pointer before `vkCreateDevice`.
8. **`m_QueueSelection` is read by `CreateCommandPools`, which runs after
   `CreateLogicalDevice`.** Do not move pool creation earlier.
9. **Tracy calibration buffers must outlive the context.** They are file-static
   in the implementation, matching the existing global pattern; do not make them
   locals.
10. **`KBR_FORCE_QUEUE_MODEL` must not change the present family.** If the
    surface only supports a non-graphics family, forcing "single" would make
    present invalid. The override above leaves `Present` alone by design.

---

# Exit criteria

- Same frame output on split and forced-single models.
- Clean synchronization validation on a 60-second run including resize.
- Exactly one `vkQueueSubmit` path in the codebase (`VulkanQueue::Submit`).
- No `vkCreateFence` / `vkWaitForFences` in the frame loop (one-shot helpers
  included).
- Queue model log line matches `vkGetPhysicalDeviceQueueFamilyProperties2`.
- Tracy contexts exist only for queues with timestamp support.
- `Renderer/AGENTS.md` updated.

# Deliberately deferred

- QFOT and `eConcurrent` buffer sharing — Phase 2b.
- Staging ring, deferred reclaimer, transfer upload stream — Phase 2b/2c.
- Allocator rework (single slabs, virtual blocks, BDA ranges) — Phase 2a.
- Render packet, render thread, per-packet settings snapshot — Phase 3.
- Async compute submissions and graph queue annotation — Phase 4.
