# Phase 2 — Transfer queue, upload pipeline and buffer pools

This is the implementation guide for Phase 2. It assumes Phase 1 is in place:
queues are selected per role, every submission goes through `VulkanQueue` and
signals a timeline, and the frame is gated by `m_FramePendingValues`.

Phase 2 turns the transfer queue and the allocator into real infrastructure.
It is split into four independently shippable steps because each one has a
different failure mode:

- **2a** allocator: big slabs, `VmaVirtualBlock`, device addresses.
- **2b** transfer primitives: staging ring, deferred retirement, ownership.
- **2c** upload path: `TransferStream`, and migrating the existing uploads.
- **2d** async pipeline: a worker pool and a dedicated upload thread.

## Prerequisite

Phase 1's required-feature check was deliberately skipped. Step 2a depends on
`bufferDeviceAddress` and on a device-address-capable allocator flag
(`VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT`, already set in
`Renderer/VMA/VMA.cpp`). Add the `QueryRequiredCoreFeatures` check from
`docs/Phase1-MultiQueueTimeline.md` before 2a lands, or a device without BDA
will fail inside `vmaCreateBuffer` instead of at device selection.

## Goals

- One VMA allocation per buffer *class*, suballocated by `VmaVirtualBlock`, with
  every slice addressable through `GpuAddressRange` (BDA-first).
- A staging ring whose slices are retired by the transfer timeline.
- Timeline-driven deferred destruction, usable from any producer thread.
- Uploads on the transfer queue that never call `vkQueueWaitIdle`.
- Queue-family ownership handled correctly for the resources that need it.
- An upload thread that owns the transfer queue and the staging ring, fed by
  worker threads that never touch Vulkan.
- The existing `Buffer.cpp`, `Texture2D`, `TextureCube` and `SkyboxUtils` upload
  paths migrated onto the new stream without changing their public APIs.

## Non-goals

- No render thread. Uploads are enqueued from any thread and drained by the
  upload thread; the frame still records on the main thread. Phase 3.
- No bindless texture-heap rework. The pool produces `GpuAddressRange`s that a
  future descriptor-heap path can consume; `TextureManager` keeps its binding
  table.
- No render-graph changes.
- No asset-format changes. Worker parsing reuses `RuntimeAssetLoader` /
  `GLTFSceneImporter` unchanged.

## Files

New:

- `KerberosEngine/Source/Renderer/GpuBuffer.hpp` — `GpuAddressRange`,
  `GpuBuffer`, `BufferClass`, `BufferLifetime`.
- `KerberosEngine/Source/Renderer/VirtualBufferSlab.hpp/.cpp`
- `KerberosEngine/Source/Renderer/VirtualBufferPool.hpp/.cpp`
- `KerberosEngine/Source/Renderer/StagingRing.hpp/.cpp`
- `KerberosEngine/Source/Renderer/DeferredReclaimer.hpp/.cpp`
- `KerberosEngine/Source/Renderer/TransferStream.hpp/.cpp`
- `KerberosEngine/Source/Renderer/PendingOwnershipTransfers.hpp/.cpp`
- `KerberosEngine/Source/Assets/UploadService.hpp/.cpp`
- `KerberosEngine/Source/Core/TaskPool.hpp/.cpp`

Modified:

- `VulkanContext.hpp/.cpp` (pool/reclaimer/stream ownership, frame integration)
- `Buffer.hpp/.cpp`, `Renderer/Mesh.hpp/.cpp`
- `Renderer/Textures/Texture2D.cpp`, `TextureCube.cpp`, `MipmapGenerator.*`
- `Renderer/SkyboxUtils.cpp`
- `Renderer/Animation/SkinningSystem.cpp`, `Renderer/ParticleSystem.cpp`,
  `Renderer/UI/UIRenderer.cpp` (buffer creation switches to the pool)
- `Application.hpp/.cpp` (upload service lifecycle)
- `Renderer/AGENTS.md`, `Assets/AGENTS.md`

## Invariants

1. **A slab is one `vk::Buffer` and one `VmaAllocation`.** Never create a
   second allocation for a slice; slices are `VmaVirtualBlock` suballocations.
2. **Device addresses are absolute and stable.** Slab growth adds new buffers;
   it never moves existing ones.
3. **Pooled buffers are `VK_SHARING_MODE_CONCURRENT` when a separate transfer
   family exists.** See "Why not QFOT for pool slabs" below.
4. **Ownership transfer is for standalone resources**, primarily freshly
   created images, not for slices of a shared slab.
5. **Nothing is freed while a submission can still read it.** Release goes
   through `DeferredReclaimer` with the timeline that last used the resource.
6. **Host-visible staging is written only by the thread that owns the ring**,
   and only into a slice whose previous submission completed.
7. **`vkQueueWaitIdle`, `vkDeviceWaitIdle` and `vkWaitForFences` are banned on
   the runtime upload path.** Init-time code may still be synchronous.

## Ownership

| Object | Owner | Threads |
|---|---|---|
| `VirtualBufferPool` | `VulkanContext`, declared **after** `m_Allocator` and `m_Device` | any (internal mutex) |
| `DeferredReclaimer` | `VulkanContext` | enqueue any, collect recording thread |
| `PendingOwnershipTransfers` | `VulkanContext` | push upload thread, drain recording thread |
| `StagingRing` | `UploadService` | upload thread only |
| `TransferStream` | `UploadService` | upload thread only |
| `TaskPool` | `UploadService` or `AssetImporter` | workers |

Declaration order matters: members are destroyed in reverse order, so the pool
must be declared after `m_Allocator` and `m_Device` or it will destroy VMA
allocations with a dead allocator/device during shutdown.

## Commit plan

| # | Commit | Depends on | Risk |
|---|---|---|---|
| 1 | `GpuAddressRange` + `VirtualBufferSlab` + `VirtualBufferPool` + VMA stats dump | Phase 1 | medium |
| 2 | Migrate `VertexBuffer`/`IndexBuffer`/`Mesh` onto the pool | 1 | medium |
| 3 | `DeferredReclaimer` + `StagingRing` | 1 | low |
| 4 | `PendingOwnershipTransfers` + `TransferStream` + frame wait integration | 3 | high |
| 5 | Migrate `CopyBuffer`, `Texture2D`, `TextureCube`, `SkyboxUtils` | 4 | medium |
| 6 | `TaskPool` + `UploadService` + `Application` lifecycle | 5 | high |
| 7 | Migrate `SkinningSystem`, `ParticleSystem`, `UIRenderer` buffers | 1 | low |
| 8 | `AGENTS.md` updates + VMA leak validation | all | low |

Steps 1–2 are pure allocator work and land first. Step 4 is the only one that
can produce synchronization-validation errors in existing passes, so keep it
isolated and validate it with a single textured quad before enabling more.

---

# Step 1 — Device-address buffer pools (2a)

## 1.1 Why a virtual block and not `VmaAllocation` per slice

`Buffer.cpp` currently creates one VMA allocation per vertex/index buffer. A
scene with 4000 meshes produces 8000 allocations, 8000 bindings in the best
case, and no way to address them without a descriptor. The target model is:

- one large `vk::Buffer` per class (`VertexIndex`, `Storage`, `Uniform`),
- one `VmaVirtualBlock` over it,
- one suballocation per mesh slice,
- every slice identifiable by `(address, size)` so shaders can take
  `StructuredBuffer<T>` pointers and the future descriptor-heap path needs no
  per-mesh descriptor.

## 1.2 `GpuBuffer.hpp`

```cpp
#pragma once

#include "Vulkan.hpp"

#include <vma/vk_mem_alloc.h>

#include <cstdint>
#include <limits>

namespace Kerberos
{
	class VirtualBufferSlab;

	/// Absolute device address plus the owning buffer offset. Shaders receive the
	/// address; CPU code that still binds descriptors receives Buffer + Offset.
	struct GpuAddressRange
	{
		vk::DeviceAddress Address = 0;
		vk::DeviceSize Offset = 0;
		vk::DeviceSize Size = 0;

		[[nodiscard]] bool IsValid() const { return Address != 0 && Size != 0; }
	};

	enum class BufferClass : std::uint8_t
	{
		VertexIndex = 0,   // VERTEX | INDEX | TRANSFER_DST [+ AS input]
		Storage,           // STORAGE | TRANSFER_DST | TRANSFER_SRC [+ AS input]
		Uniform,           // UNIFORM, host visible
		Staging,           // TRANSFER_SRC, host visible
		Count
	};

	enum class BufferLifetime : std::uint8_t
	{
		Persistent = 0,    // released explicitly, retired through the reclaimer
		Transient          // bump-allocated per frame slot, reset when the slot completes
	};

	/// Non-owning handle to a suballocation. Copyable and cheap; the pool owns the
	/// slab, and Release() must be called exactly once.
	struct GpuBuffer
	{
		vk::Buffer Buffer = nullptr;
		vk::DeviceSize Offset = 0;
		vk::DeviceSize Size = 0;
		GpuAddressRange Range{};
		VirtualBufferSlab* Owner = nullptr;
		VmaVirtualAllocation VirtualAllocation = nullptr;

		[[nodiscard]] bool IsValid() const { return Buffer != nullptr && Size != 0; }
		[[nodiscard]] vk::DeviceAddress Address() const { return Range.Address; }
	};
}
```

`vk::Buffer` in a plain struct is fine: the slab owns the `VkBuffer`, and all
copies of the handle are non-owning. Never wrap it in `vk::raii::Buffer`.

## 1.3 `VirtualBufferSlab`

One VAO-equivalent: buffer + allocation + virtual block.

```cpp
#pragma once

#include "GpuBuffer.hpp"

#include <optional>

namespace Kerberos
{
	class VirtualBufferSlab final
	{
	public:
		struct Slice
		{
			VmaVirtualAllocation Handle = nullptr;
			vk::DeviceSize Offset = 0;
			vk::DeviceSize Size = 0;
		};

		VirtualBufferSlab() = default;
		~VirtualBufferSlab();

		VirtualBufferSlab(const VirtualBufferSlab&) = delete;
		VirtualBufferSlab& operator=(const VirtualBufferSlab&) = delete;
		VirtualBufferSlab(VirtualBufferSlab&&) = delete;
		VirtualBufferSlab& operator=(VirtualBufferSlab&&) = delete;

		[[nodiscard]] bool Create(VmaAllocator allocator,
		                          vk::Device device,
		                          vk::DeviceSize capacity,
		                          vk::BufferUsageFlags usage,
		                          vk::SharingMode sharingMode,
		                          std::span<const std::uint32_t> queueFamilies,
		                          BufferLifetime lifetime,
		                          bool hostVisible);

		[[nodiscard]] std::optional<Slice> Allocate(vk::DeviceSize size,
		                                            vk::DeviceSize alignment,
		                                            bool upperAddress = false);
		void Free(const Slice& slice);
		void Reset();

		[[nodiscard]] vk::Buffer Handle() const { return m_Buffer; }
		[[nodiscard]] vk::DeviceAddress BaseAddress() const { return m_BaseAddress; }
		[[nodiscard]] void* MappedData() const { return m_MappedData; }
		[[nodiscard]] vk::DeviceSize Capacity() const { return m_Capacity; }
		[[nodiscard]] bool IsHostVisible() const { return m_MappedData != nullptr; }
		[[nodiscard]] VmaVirtualBlock Block() const { return m_Block; }

	private:
		VmaAllocator m_Allocator = nullptr;
		VmaAllocation m_Allocation = nullptr;
		VmaVirtualBlock m_Block = nullptr;
		vk::Buffer m_Buffer = nullptr;
		vk::DeviceAddress m_BaseAddress = 0;
		vk::DeviceSize m_Capacity = 0;
		void* m_MappedData = nullptr;
	};
}
```

Implementation notes that matter:

```cpp
bool VirtualBufferSlab::Create(...)
{
	KBRAssert(m_Buffer == nullptr);

	vk::BufferCreateInfo bufferInfo{
		.size = capacity,
		.usage = usage,
		.sharingMode = sharingMode
	};
	// pQueueFamilyIndices must point at the two families when sharingMode is
	// eConcurrent; keep the span alive for the vmaCreateBuffer call.
	bufferInfo.pQueueFamilyIndices = queueFamilies.empty() ? nullptr : queueFamilies.data();
	bufferInfo.queueFamilyIndexCount = static_cast<std::uint32_t>(queueFamilies.size());

	VmaAllocationCreateInfo allocationInfo{};
	allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
	// One dedicated allocation per slab. VMA pooling is for small buffers, and a
	// slab is deliberately large.
	allocationInfo.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
	if (hostVisible)
	{
		allocationInfo.flags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
		                        VMA_ALLOCATION_CREATE_MAPPED_BIT;
	}
	else
	{
		allocationInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	}

	// pNext: VMA adds VkMemoryAllocateFlagsInfo with DEVICE_ADDRESS automatically
	// because the allocator was created with
	// VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT and the usage contains
	// SHADER_DEVICE_ADDRESS.
	const VkBufferCreateInfo rawInfo = bufferInfo;
	VmaAllocationInfo allocationResult{};
	VkBuffer rawBuffer = VK_NULL_HANDLE;
	if (vmaCreateBuffer(m_Allocator, &rawInfo, &allocationInfo,
	                    &rawBuffer, &m_Allocation, &allocationResult) != VK_SUCCESS)
	{
		return false;
	}
	m_Buffer = rawBuffer;
	m_Capacity = capacity;
	m_MappedData = allocationResult.pMappedData;

	const vk::BufferDeviceAddressInfo addressInfo{ .buffer = m_Buffer };
	m_BaseAddress = device.getBufferAddress(addressInfo);

	VmaVirtualBlockCreateInfo blockInfo{};
	blockInfo.size = capacity;
	blockInfo.flags = lifetime == BufferLifetime::Transient
		? VMA_VIRTUAL_BLOCK_CREATE_LINEAR_ALGORITHM_BIT
		: VmaVirtualBlockCreateFlags{};
	if (vmaCreateVirtualBlock(&blockInfo, &m_Block) != VK_SUCCESS)
	{
		vmaDestroyBuffer(m_Allocator, m_Buffer, m_Allocation);
		m_Buffer = nullptr;
		m_Allocation = nullptr;
		return false;
	}

	return true;
}

std::optional<VirtualBufferSlab::Slice> VirtualBufferSlab::Allocate(
	const vk::DeviceSize size, const vk::DeviceSize alignment, const bool upperAddress)
{
	VmaVirtualAllocationCreateInfo createInfo{};
	createInfo.size = size;
	createInfo.alignment = alignment;
	createInfo.flags = upperAddress ? VMA_VIRTUAL_ALLOCATION_CREATE_UPPER_ADDRESS_BIT
	                                : VmaVirtualAllocationCreateFlags{};

	VmaVirtualAllocation handle = nullptr;
	vk::DeviceSize offset = 0;
	if (vmaVirtualAllocate(m_Block, &createInfo, &handle, &offset) != VK_SUCCESS)
	{
		return std::nullopt;
	}

	return Slice{ .Handle = handle, .Offset = offset, .Size = size };
}

void VirtualBufferSlab::Free(const Slice& slice)
{
	if (slice.Handle != nullptr && m_Block != nullptr)
	{
		vmaVirtualFree(m_Block, slice.Handle);
	}
}

void VirtualBufferSlab::Reset()
{
	// Transient slabs only. The caller must have waited for the frame slot's
	// timeline value; clearing while the GPU reads the slab is a use-after-free
	// that the validation layers cannot detect.
	if (m_Block != nullptr)
	{
		vmaClearVirtualBlock(m_Block);
	}
}

VirtualBufferSlab::~VirtualBufferSlab()
{
	if (m_Block != nullptr) { vmaDestroyVirtualBlock(m_Block); }
	if (m_Allocation != nullptr) { vmaDestroyBuffer(m_Allocator, m_Buffer, m_Allocation); }
}
```

`VmaVirtualBlock` is **not** internally synchronized. The pool wraps every call
in a mutex.

## 1.4 `VirtualBufferPool`

The pool owns slabs per class and per lifetime. Growth appends a new slab; it
never relocates.

```cpp
class VirtualBufferPool final
{
public:
	VirtualBufferPool() = default;
	~VirtualBufferPool();

	void Initialize(VulkanContext& context, DeferredReclaimer& reclaimer, std::uint32_t frameSlotCount);
	void Shutdown();

	[[nodiscard]] std::optional<GpuBuffer> Allocate(BufferClass bufferClass,
	                                                BufferLifetime lifetime,
	                                                vk::DeviceSize size,
	                                                std::uint32_t frameSlot = 0);

	/// Persistent buffers only. Transient buffers are released by BeginFrameSlot().
	void Release(const GpuBuffer& buffer, std::uint64_t retireValue);

	/// Resets every transient slab belonging to the slot. Call it only after the
	/// frame has waited on m_FramePendingValues[frameSlot].
	void BeginFrameSlot(std::uint32_t frameSlot);

	[[nodiscard]] vk::DeviceSize AlignmentFor(BufferClass bufferClass) const;

	/// Debug only: VMA statistics per class for the memory panel and leak checks.
	[[nodiscard]] std::string BuildStatsString() const;

private:
	struct ClassState
	{
		std::vector<std::unique_ptr<VirtualBufferSlab>> PersistentSlabs;
		std::vector<std::vector<std::unique_ptr<VirtualBufferSlab>>> TransientSlabs;
		vk::DeviceSize DefaultCapacity = 0;
		vk::BufferUsageFlags Usage{};
		bool HostVisible = false;
	};

	[[nodiscard]] VirtualBufferSlab& AcquireSlab(ClassState& state,
	                                             BufferClass bufferClass,
	                                             BufferLifetime lifetime,
	                                             std::uint32_t frameSlot,
	                                             vk::DeviceSize requiredSize);

	std::array<ClassState, static_cast<std::size_t>(BufferClass::Count)> m_Classes{};
	VmaAllocator m_Allocator = nullptr;
	vk::Device m_Device = nullptr;
	vk::SharingMode m_SharingMode = vk::SharingMode::eExclusive;
	std::vector<std::uint32_t> m_SharingFamilies;
	DeferredReclaimer* m_Reclaimer = nullptr;
	mutable std::mutex m_Mutex;
};
```

Class policy:

| Class | Usage | Memory | Default slab | Growth | Alignment |
|---|---|---|---|---|---|
| `VertexIndex` | `VERTEX_BUFFER \| INDEX_BUFFER \| TRANSFER_DST \| SHADER_DEVICE_ADDRESS` (+ `ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_KHR` when RT is active) | device local | 256 MiB | 128 MiB | 16 |
| `Storage` | `STORAGE_BUFFER \| TRANSFER_DST \| TRANSFER_SRC \| SHADER_DEVICE_ADDRESS` (+ AS input) | device local | 256 MiB | 128 MiB | `max(16, minStorageBufferOffsetAlignment)` |
| `Uniform` | `UNIFORM_BUFFER \| SHADER_DEVICE_ADDRESS` | host visible | 16 MiB | 16 MiB | `minUniformBufferOffsetAlignment` |
| `Staging` | `TRANSFER_SRC` | host visible | 64 MiB | 64 MiB | 16 |

The optional AS-input flag is decided at slab creation from
`Renderer::IsUsingAccelerationStructures()`; a slab created without it can never
be used for a BLAS, and slabs are never recreated.

Allocation:

```cpp
std::optional<GpuBuffer> VirtualBufferPool::Allocate(const BufferClass bufferClass,
                                                     const BufferLifetime lifetime,
                                                     const vk::DeviceSize size,
                                                     const std::uint32_t frameSlot)
{
	std::scoped_lock lock(m_Mutex);

	ClassState& state = m_Classes[static_cast<std::size_t>(bufferClass)];
	const vk::DeviceSize alignment = AlignmentFor(bufferClass);

	if (lifetime == BufferLifetime::Transient &&
	    frameSlot >= VulkanContext::MaxFramesInFlight)
	{
		return std::nullopt;
	}

	VirtualBufferSlab& slab = AcquireSlab(state, bufferClass, lifetime, frameSlot, size + alignment);
	const auto slice = slab.Allocate(size, alignment);
	if (!slice)
	{
		return std::nullopt;
	}

	return GpuBuffer{
		.Buffer = slab.Handle(),
		.Offset = slice->Offset,
		.Size = slice->Size,
		.Range = GpuAddressRange{
			.Address = slab.BaseAddress() + slice->Offset,
			.Offset = slice->Offset,
			.Size = slice->Size
		},
		.Owner = &slab
	};
}
```

`Release` must not touch the virtual block immediately:

```cpp
void VirtualBufferPool::Release(const GpuBuffer& buffer, const std::uint64_t retireValue)
{
	if (!buffer.IsValid() || buffer.Owner == nullptr)
	{
		return;
	}

	VirtualBufferSlab* slab = buffer.Owner;
	const VirtualBufferSlab::Slice slice{
		.Handle = buffer.VirtualAllocation,
		.Offset = buffer.Offset,
		.Size = buffer.Size
	};

	m_Reclaimer->Enqueue(QueueRole::Graphics, retireValue,
		[this, slab, slice]
		{
			// The slab is owned by this pool and outlives every slice, so the
			// pointer stays valid until Shutdown().
			std::scoped_lock lock(m_Mutex);
			slab->Free(slice);
		});
}
```

`Release` uses the **graphics** timeline because the last reader is a render
pass. If the buffer is only touched by compute in Phase 4, the queue role
becomes a parameter.

## 1.5 Transient slots

`Uniform` and per-frame `Storage` buffers are transient. A slot is reset only
after the GPU is done with it. Because the frame already waits on
`m_FramePendingValues[frameSlot]` at the top of `Draw`, the reset is safe there
and needs no extra query:

```cpp
void VirtualBufferPool::BeginFrameSlot(const std::uint32_t frameSlot)
{
	std::scoped_lock lock(m_Mutex);

	for (ClassState& state : m_Classes)
	{
		for (const auto& slab : state.TransientSlabs[frameSlot])
		{
			slab->Reset();
		}
	}
}
```

Call it from `VulkanContext::Draw` **after**
`m_GraphicsQueue.WaitFor(m_FramePendingValues[m_FrameIndex])` and before
recording. Resetting before that wait is a use-after-free on the GPU that no
validation layer will catch, because the memory is still valid — it is the
contents that are wrong.

## 1.6 Migrating `VertexBuffer` / `IndexBuffer` / `Mesh`

`VertexBuffer`/`IndexBuffer` keep their public accessors but gain an offset and
lose their `DeviceMemory`:

```cpp
class VertexBuffer
{
public:
	explicit VertexBuffer(const std::vector<Vertex>& vertices, VmaAllocation* /*unused*/);
	const GpuBuffer& GetSlice() const { return m_Slice; }
	vk::Buffer GetBuffer() const { return m_Slice.Buffer; }
	vk::DeviceSize GetOffset() const { return m_Slice.Offset; }
	vk::DeviceAddress GetDeviceAddress() const { return m_Slice.Address(); }
private:
	GpuBuffer m_Slice{};
};
```

`Mesh::Draw` binds with the slice offset:

```cpp
void Mesh::Draw(const vk::CommandBuffer commandBuffer) const
{
	commandBuffer.bindVertexBuffers(0, m_VertexBuffer.GetBuffer(), { m_VertexBuffer.GetOffset() });
	commandBuffer.bindIndexBuffer(m_IndexBuffer.GetBuffer(), m_IndexBuffer.GetOffset(),
	                              vk::IndexType::eUint32);
	commandBuffer.drawIndexed(static_cast<std::uint32_t>(m_Indices.size()), 1, 0, 0, 0);
}
```

Offsets must stay aligned: vertex data 16 bytes, index data 4 bytes (256-byte
pool alignment covers both).

`SkinnedDraw` already carries `VertexOffset`/`IndexOffset`
(`Renderer.hpp`), and `Renderer::RenderMesh` already binds them, so the skinned
path needs no signature change — only `SkinnedDraw::VertexBuffer` should come
from `GpuBuffer::Buffer` plus `GpuBuffer::Address()` for the shader.

## 1.7 Why not QFOT for pool slabs

This is the most important allocator decision in the phase.

Queue-family ownership is **per resource**, not per byte range. If a 256 MiB
vertex slab is `eExclusive` and owned by graphics, you cannot transfer its
ownership to the transfer queue to upload one mesh while any submitted frame may
still read another mesh from the same buffer. You would have to wait for all
in-flight frames, which defeats the whole design.

So:

- **Pooled slabs use `VK_SHARING_MODE_CONCURRENT`** with
  `{ graphicsFamily, transferFamily }` when a separate transfer family exists,
  and `eExclusive` with a single family otherwise. No ownership barriers at all.
- The transfer→graphics handoff for a slab upload is a **timeline semaphore
  wait plus an acquire-side memory barrier** with
  `VK_QUEUE_FAMILY_IGNORED`, which is valid because the resource is concurrent.
- **QFOT remains for standalone resources**, primarily images created by an
  upload job, and for buffers that are genuinely created once and then handed
  over (for example an imported mesh uploaded before it is ever used).

The `eConcurrent` cost (potential compression/tiling penalty on some
architectures) is negligible for buffers and is the only correct option for a
shared slab.

---

# Step 2 — Retirement and staging (2b)

## 2.1 `DeferredReclaimer`

```cpp
#pragma once

#include "Renderer/VulkanQueue.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

namespace Kerberos
{
	class VulkanContext;

	class DeferredReclaimer final
	{
	public:
		using ReleaseFunction = std::move_only_function<void()>;

		void Enqueue(QueueRole retireOnQueue, std::uint64_t value, ReleaseFunction&& release);
		void Collect(VulkanContext& context);
		void Flush();
		[[nodiscard]] std::size_t PendingCount() const;

	private:
		struct Entry
		{
			QueueRole Queue = QueueRole::Graphics;
			std::uint64_t Value = 0;
			ReleaseFunction Release;
		};

		mutable std::mutex m_Mutex;
		std::vector<Entry> m_Entries;
	};
}
```

```cpp
void DeferredReclaimer::Collect(VulkanContext& context)
{
	std::array<std::uint64_t, QueueRoleCount> completed{};
	for (const QueueRole role : { QueueRole::Graphics, QueueRole::Compute, QueueRole::Transfer })
	{
		const VulkanQueue& queue = context.GetQueue(role);
		if (queue.IsValid())
		{
			completed[static_cast<std::size_t>(role)] = queue.CompletedValue();
		}
	}

	std::vector<Entry> ready;
	{
		std::scoped_lock lock(m_Mutex);
		std::erase_if(m_Entries, [&](Entry& entry)
		{
			if (completed[static_cast<std::size_t>(entry.Queue)] < entry.Value)
			{
				return false;
			}
			ready.push_back(std::move(entry));
			return true;
		});
	}

	for (Entry& entry : ready)
	{
		entry.Release();
	}
}
```

`Collect` runs once per frame on the recording thread. `Flush` runs every
remaining entry and is only for shutdown, after `WaitIdle`.

## 2.2 `StagingRing`

One host-visible buffer split into N slices. Only the upload thread touches it,
so no mutex.

```cpp
class StagingRing final
{
public:
	struct Reservation
	{
		std::byte* Data = nullptr;
		vk::DeviceSize Offset = 0;
		vk::DeviceSize Size = 0;
		std::uint32_t Slice = 0;
	};

	bool Initialize(VulkanContext& context, vk::DeviceSize capacity, std::uint32_t sliceCount);
	void Shutdown();

	/// Opens a new batch. Waits (host-side) for the slice that is about to be
	/// reused. Call once before a group of reservations, then Submit() once.
	void BeginBatch();
	[[nodiscard]] Reservation Acquire(vk::DeviceSize size, vk::DeviceSize alignment);

	/// Records the timeline value that retires the current batch's slice.
	void EndBatch(std::uint64_t timelineValue);

private:
	[[nodiscard]] std::uint32_t AdvanceSlice();

	VulkanQueue* m_TransferQueue = nullptr;
	vk::Buffer m_Buffer = nullptr;
	VmaAllocation m_Allocation = nullptr;
	std::byte* m_Mapped = nullptr;
	vk::DeviceSize m_Capacity = 0;
	vk::DeviceSize m_SliceSize = 0;

	struct Slice { vk::DeviceSize Cursor = 0; std::uint64_t InFlightValue = 0; };
	std::vector<Slice> m_Slices;
	std::uint32_t m_CurrentSlice = 0;
};
```

```cpp
void StagingRing::BeginBatch()
{
	const std::uint32_t next = (m_CurrentSlice + 1) % static_cast<std::uint32_t>(m_Slices.size());

	// Host wait: the previous batch that used this slice must have completed.
	if (m_Slices[next].InFlightValue != 0)
	{
		m_TransferQueue->WaitFor(m_Slices[next].InFlightValue);
	}

	m_Slices[next].Cursor = 0;
	m_Slices[next].InFlightValue = 0;
	m_CurrentSlice = next;
}

StagingRing::Reservation StagingRing::Acquire(const vk::DeviceSize size,
                                              const vk::DeviceSize alignment)
{
	Slice& slice = m_Slices[m_CurrentSlice];

	const vk::DeviceSize aligned = (slice.Cursor + alignment - 1) & ~(alignment - 1);
	KBRAssert(aligned + size <= m_SliceSize,
	          "Staging reservation does not fit in a slice: {} + {} > {}",
	          aligned, size, m_SliceSize);

	Reservation reservation{
		.Data = m_Mapped + m_CurrentSlice * m_SliceSize + aligned,
		.Offset = m_CurrentSlice * m_SliceSize + aligned,
		.Size = size,
		.Slice = m_CurrentSlice
	};
	slice.Cursor = aligned + size;
	return reservation;
}

void StagingRing::EndBatch(const std::uint64_t timelineValue)
{
	m_Slices[m_CurrentSlice].InFlightValue = timelineValue;
}
```

The `BeginBatch` wait is the only blocking point in the upload path, and it
blocks the upload thread, never the render thread. Size the ring so that it
normally does not block: 4 slices × 16 MiB is a reasonable start.

## 2.3 `PendingOwnershipTransfers`

QFOT is only used for standalone resources and images. The upload thread pushes
records after submitting; the recording thread drains them at the start of the
next frame command buffer.

```cpp
struct PendingBufferAcquire
{
	vk::Buffer Buffer = nullptr;
	vk::DeviceSize Offset = 0;
	vk::DeviceSize Size = 0;
	vk::PipelineStageFlags2 DstStage{};
	vk::AccessFlags2 DstAccess{};
	std::uint64_t WaitValue = 0;
	/// true  = QFOT acquire (exclusive resource, real queue family indices)
	/// false = concurrent resource, same-family barrier with IGNORED indices
	bool TransferOwnership = true;
};

struct PendingImageAcquire
{
	vk::Image Image = nullptr;
	vk::ImageSubresourceRange Range{};
	vk::ImageLayout OldLayout = vk::ImageLayout::eUndefined;
	vk::ImageLayout NewLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
	vk::PipelineStageFlags2 DstStage{};
	vk::AccessFlags2 DstAccess{};
	std::uint64_t WaitValue = 0;
};

class PendingOwnershipTransfers final
{
public:
	void Push(PendingBufferAcquire acquire);
	void Push(PendingImageAcquire acquire);

	/// Records acquire barriers into the frame command buffer and returns the
	/// highest transfer timeline value the submit must wait on (0 = none).
	[[nodiscard]] std::uint64_t Drain(const vk::raii::CommandBuffer& graphicsCmd);

private:
	std::mutex m_Mutex;
	std::vector<PendingBufferAcquire> m_Buffers;
	std::vector<PendingImageAcquire> m_Images;
};
```

```cpp
std::uint64_t PendingOwnershipTransfers::Drain(const vk::raii::CommandBuffer& graphicsCmd)
{
	std::vector<PendingBufferAcquire> buffers;
	std::vector<PendingImageAcquire> images;
	{
		std::scoped_lock lock(m_Mutex);
		buffers.swap(m_Buffers);
		images.swap(m_Images);
	}

	std::uint64_t maxWaitValue = 0;

	std::vector<vk::BufferMemoryBarrier2> bufferBarriers;
	bufferBarriers.reserve(buffers.size());
	for (const PendingBufferAcquire& acquire : buffers)
	{
		maxWaitValue = (std::max)(maxWaitValue, acquire.WaitValue);

		// Concurrent resources are not owned by a family, so ownership stays
		// IGNORED and the barrier only establishes write -> read visibility.
		// Exclusive resources use the real family indices.
		const std::uint32_t srcFamily = acquire.TransferOwnership ? m_TransferFamily
		                                                         : VK_QUEUE_FAMILY_IGNORED;
		const std::uint32_t dstFamily = acquire.TransferOwnership ? m_GraphicsFamily
		                                                         : VK_QUEUE_FAMILY_IGNORED;
		const vk::PipelineStageFlags2 srcStage = acquire.TransferOwnership
			? vk::PipelineStageFlagBits2::eNone
			: vk::PipelineStageFlagBits2::eCopy;
		const vk::AccessFlags2 srcAccess = acquire.TransferOwnership
			? vk::AccessFlagBits2::eNone
			: vk::AccessFlagBits2::eTransferWrite;

		bufferBarriers.push_back(vk::BufferMemoryBarrier2{
			.srcStageMask = srcStage,
			.srcAccessMask = srcAccess,
			.dstStageMask = acquire.DstStage,
			.dstAccessMask = acquire.DstAccess,
			.srcQueueFamilyIndex = srcFamily,
			.dstQueueFamilyIndex = dstFamily,
			.buffer = acquire.Buffer,
			.offset = acquire.Offset,
			.size = acquire.Size
		});
	}

	std::vector<vk::ImageMemoryBarrier2> imageBarriers;
	imageBarriers.reserve(images.size());
	for (const PendingImageAcquire& acquire : images)
	{
		maxWaitValue = (std::max)(maxWaitValue, acquire.WaitValue);
		imageBarriers.push_back(vk::ImageMemoryBarrier2{
			.srcStageMask = vk::PipelineStageFlagBits2::eNone,
			.srcAccessMask = vk::AccessFlagBits2::eNone,
			.dstStageMask = acquire.DstStage,
			.dstAccessMask = acquire.DstAccess,
			.oldLayout = acquire.OldLayout,
			.newLayout = acquire.NewLayout,
			.srcQueueFamilyIndex = m_TransferFamily,
			.dstQueueFamilyIndex = m_GraphicsFamily,
			.image = acquire.Image,
			.subresourceRange = acquire.Range
		});
	}

	if (!bufferBarriers.empty() || !imageBarriers.empty())
	{
		const vk::DependencyInfo dependencyInfo{
			.bufferMemoryBarrierCount = static_cast<std::uint32_t>(bufferBarriers.size()),
			.pBufferMemoryBarriers = bufferBarriers.data(),
			.imageMemoryBarrierCount = static_cast<std::uint32_t>(imageBarriers.size()),
			.pImageMemoryBarriers = imageBarriers.data()
		};
		graphicsCmd.pipelineBarrier2(dependencyInfo);
	}

	return maxWaitValue;
}
```

The matching release, recorded by the upload thread on the transfer queue:

```cpp
// Buffers: release only; the acquire performs the visibility barrier.
const vk::BufferMemoryBarrier2 release{
	.srcStageMask = vk::PipelineStageFlagBits2::eCopy,
	.srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
	.dstStageMask = vk::PipelineStageFlagBits2::eNone,
	.dstAccessMask = vk::AccessFlagBits2::eNone,
	.srcQueueFamilyIndex = transferFamily,
	.dstQueueFamilyIndex = graphicsFamily,
	.buffer = buffer,
	.offset = offset,
	.size = size
};

// Images: the release keeps the current layout; the acquire transitions.
const vk::ImageMemoryBarrier2 releaseImage{
	.srcStageMask = vk::PipelineStageFlagBits2::eCopy,
	.srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
	.dstStageMask = vk::PipelineStageFlagBits2::eNone,
	.dstAccessMask = vk::AccessFlagBits2::eNone,
	.oldLayout = vk::ImageLayout::eTransferDstOptimal,
	.newLayout = vk::ImageLayout::eTransferDstOptimal,
	.srcQueueFamilyIndex = transferFamily,
	.dstQueueFamilyIndex = graphicsFamily,
	.image = image,
	.subresourceRange = range
};
```

Rules that the validation layers enforce:

- both family indices must be real families, never `VK_QUEUE_FAMILY_IGNORED`;
- the release must be recorded on the releasing queue and submitted before the
  acquire;
- the acquire's `oldLayout` must equal the release's `newLayout`;
- when `transferFamily == graphicsFamily`, **no QFOT is recorded at all** — the
  snapshot becomes a regular barrier with `VK_QUEUE_FAMILY_IGNORED`.

## 2.4 Frame integration

In `VulkanContext::RecordCommandBuffer`, before any renderer recording:

```cpp
m_CommandBuffers[m_FrameIndex].begin({});

m_PendingTransferWaitValue = m_PendingAcquires->Drain(m_CommandBuffers[m_FrameIndex]);

Renderer::RecordQueuedSceneRender(m_CommandBuffers[m_FrameIndex]);
```

and in `Draw`, add the transfer wait to the submit:

```cpp
std::array<vk::SemaphoreSubmitInfo, 2> waits{};
uint32_t waitCount = 0;
waits[waitCount++] = vk::SemaphoreSubmitInfo{
	.semaphore = *m_PresentCompleteSemaphores[m_FrameIndex],
	.value = 0,
	.stageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput
};

if (m_PendingTransferWaitValue != 0)
{
	waits[waitCount++] = vk::SemaphoreSubmitInfo{
		.semaphore = m_TransferQueue.GetTimelineSemaphore(),
		.value = m_PendingTransferWaitValue,
		.stageMask = vk::PipelineStageFlagBits2::eAllCommands
	};
}

m_FramePendingValues[m_FrameIndex] = m_GraphicsQueue.Submit(
	commands, std::span{ waits }.first(waitCount), signals);
```

`eAllCommands` is deliberately conservative for the first iteration. Tighten to
the consumer stages once the uploads are stable.

Two small implementation details:

- `m_PendingTransferWaitValue` is a new `std::uint64_t` member of
  `VulkanContext`. `RecordCommandBuffer` is currently `const`, so mark the
  member `mutable` or drop the `const` from the function; the latter is cleaner
  and has no call-site cost.
- `PendingOwnershipTransfers::Drain` needs the two family indices. Inject them
  in `Initialize(context)` from `GetQueueSelection()` and record
  `TransferOwnership = false` for pool slabs.

The wait is required whenever the transfer **queue** differs from graphics, even
if the family is the same, because the copy still executes on another queue.
The QFOT records are only required when the **family** differs. Keep those two
conditions separate.

---

# Step 3 — `TransferStream` and migration (2c)

## 3.1 The stream

```cpp
class TransferStream final
{
public:
	TransferStream(VulkanContext& context, StagingRing& staging);
	~TransferStream();

	/// Resets the transfer-family command pool and begins a recording batch.
	void Begin();

	void Upload(const GpuBuffer& destination, vk::DeviceSize destinationOffset,
	            std::span<const std::byte> data);

	void UploadImage(const vk::Image& image, const vk::ImageSubresourceRange& range,
	                 const vk::ImageLayout finalLayout,
	                 const vk::PipelineStageFlags2 dstStage,
	                 const vk::AccessFlags2 dstAccess,
	                 std::span<const ImageCopy> copies);

	/// Records QFOT release(s) and the final layout for an image that is created
	/// by this batch and handed to graphics.
	void ReleaseToGraphics(const vk::Image& image, const vk::ImageSubresourceRange& range,
	                       vk::ImageLayout currentLayout);

	[[nodiscard]] std::uint64_t Submit();

private:
	VulkanContext& m_Context;
	StagingRing& m_Staging;
	vk::raii::CommandPool m_Pool = nullptr;
	vk::raii::CommandBuffer m_CommandBuffer = nullptr;
};
```

```cpp
void TransferStream::Begin()
{
	m_CommandBuffer.reset();
	m_CommandBuffer.begin({ .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit });
	m_Staging.BeginBatch();
}

void TransferStream::Upload(const GpuBuffer& destination,
                            const vk::DeviceSize destinationOffset,
                            const std::span<const std::byte> data)
{
	const StagingRing::Reservation staging = m_Staging.Acquire(data.size(), 16);
	std::memcpy(staging.Data, data.data(), data.size());

	m_CommandBuffer.copyBuffer(
		m_Staging.Buffer(),
		destination.Buffer,
		vk::BufferCopy{
			.srcOffset = staging.Offset,
			.dstOffset = destination.Offset + destinationOffset,
			.size = data.size()
		});

	// Pooled buffers use concurrent sharing, so there is no ownership release
	// to record here. The semaphore signal makes the copy available; the
	// graphics-side acquire barrier in Drain() makes it visible. Standalone
	// exclusive buffers push a ReleaseBufferOwnership record instead.
}

std::uint64_t TransferStream::Submit()
{
	m_CommandBuffer.end();

	const std::array<vk::CommandBufferSubmitInfo, 1> commands{
		vk::CommandBufferSubmitInfo{ .commandBuffer = *m_CommandBuffer }
	};
	const std::uint64_t value = m_Context.GetQueue(QueueRole::Transfer).Submit(commands);
	m_Staging.EndBatch(value);
	return value;
}
```

`Upload` is called once per copy with the full payload in memory. For large
assets, add an overload that writes directly into a reservation to avoid the
extra copy:

```cpp
void TransferStream::Upload(const GpuBuffer& destination,
                            const vk::DeviceSize destinationOffset,
                            const vk::DeviceSize size,
                            const StagingRing::Reservation& reservation);
```

## 3.2 Migrating `CopyBuffer`

`VulkanContext::CopyBuffer` becomes a synchronous convenience wrapper for
init-time code: it submits through a `TransferStream` and waits on the transfer
timeline. The runtime path does not use it. Keep the signature so existing
callers compile; delete it once `Buffer.cpp` is migrated.

## 3.3 Migrating `Texture2D` / `TextureCube`

The image is created with `sharingMode = eExclusive` and
`initialLayout = eUndefined`. The upload job records:

1. `UNDEFINED → TRANSFER_DST_OPTIMAL` (transfer family, `eTransferWrite`);
2. `vkCmdCopyBufferToImage` for every mip/layer;
3. mip generation (`vkCmdBlitImage`) when the source has one level;
4. release barrier with `oldLayout = newLayout = TRANSFER_DST_OPTIMAL`;
5. submit, push `PendingImageAcquire{ ..., NewLayout = eShaderReadOnlyOptimal,
   DstStage = eFragmentShader, DstAccess = eShaderRead }`.

The graphics-side acquire performs the final transition, which is why the
release must not change the layout.

`MipmapGenerator` currently issues its own barriers; move them into the stream
batch so the whole upload is one submit.

## 3.4 `SkyboxUtils`

`SkyboxUtils` submits ~6 one-shot graphics command buffers per environment
upload (`Renderer/SkyboxUtils.cpp:321,551,781,902,1111,1340,1463`). Leave the
compute dispatches on graphics (they dispatch into images and are not transfers),
but route their staging copies through the transfer stream. The environment
regeneration still waits synchronously today; that becomes an upload job in 2d
once the reclaimer owns the old cubemaps.

---

# Step 4 — Async asset pipeline (2d)

## 4.1 Three stages, one Vulkan thread

```
worker threads        upload thread                  recording thread
parse .kbrmesh        TransferStream + ring          Drain() acquire barriers
parse .ktx2      ->   create VkImage / pool slice ->  sampler + bindless slot
decode mips           Submit() -> timeline value      Collect() reclaimer
```

Workers must not call Vulkan. Object creation, VMA and queue submission all
happen on the upload thread. This is a deliberate simplification of "thread-local
command pools on the transfer family": it removes allocator contention and
submit-order hazards while keeping parsing parallel, which is the expensive part.

## 4.2 `TaskPool`

```cpp
class TaskPool final
{
public:
	explicit TaskPool(std::uint32_t workerCount = 0);
	~TaskPool();

	void Submit(std::move_only_function<void()> task);
	void WaitIdle();
	void Stop();

private:
	void Run(const std::stop_token& stopToken);

	std::vector<std::jthread> m_Workers;
	std::mutex m_Mutex;
	std::condition_variable_any m_Wake;
	std::deque<std::move_only_function<void()>> m_Tasks;
};
```

Replace `std::async(std::launch::async, ...)` in
`Assets/Importers/AssetImporter.cpp:70` and
`Assets/Pipeline/AssetBuildCoordinator.cpp:215` with `TaskPool::Submit`. Do not
make the pool unbounded; parsing memory is the limiting factor.

## 4.3 `UploadService`

```cpp
namespace Kerberos
{
	class UploadService final
	{
	public:
		using Job = std::move_only_function<void(TransferStream&)>;

		static UploadService& Get();

		void Start();
		void Stop();
		void Enqueue(Job job);
		[[nodiscard]] bool IsRunning() const;

	private:
		void Run(const std::stop_token& stopToken);

		std::jthread m_Thread;
		std::mutex m_Mutex;
		std::condition_variable_any m_Wake;
		std::deque<Job> m_Jobs;
		std::unique_ptr<TransferStream> m_Stream;
	};
}
```

```cpp
void UploadService::Run(const std::stop_token& stopToken)
{
	for (;;)
	{
		Job job;
		{
			std::unique_lock lock(m_Mutex);
			m_Wake.wait(lock, stopToken, [this] { return !m_Jobs.empty(); });
			if (m_Jobs.empty())
			{
				if (stopToken.stop_requested()) return;
				continue;
			}
			job = std::move(m_Jobs.front());
			m_Jobs.pop_front();
		}

		m_Stream->Begin();
		job(*m_Stream);
		const std::uint64_t value = m_Stream->Submit();

		// Records must be visible before the completion posts, so the recording
		// thread always drains the acquire for a resource it is told about.
		PublishPendingAcquires(value);
	}
}
```

Ordering guarantee that makes this safe:

1. upload thread submits and pushes the acquire record,
2. *then* posts the completion with `Application::SubmitToMainThreadQueue`,
3. the main thread runs completions at the start of frame N, before
   `Renderer::RenderScene`,
4. `VulkanContext::Draw` records the acquire barriers at the start of frame N's
   command buffer and the graphics submit waits on the transfer timeline.

A resource that appears in the scene during frame N is therefore only read after
its acquire was recorded and waited on.

## 4.4 Lifecycle

- `Application::Application` starts `UploadService` after `Renderer::Init`.
- `Application::~Application` stops it **before** `Renderer::Shutdown`, and must
  drain queued jobs or cancel them deterministically.
- `Application::ExecuteGPUUploadQueue` becomes a thin wrapper over
  `UploadService::Enqueue`, so existing call sites keep working.
- `Renderer::Shutdown` flushes the reclaimer after `WaitIdle`.

---

# Step 5 — Documentation

Update:

- `Renderer/AGENTS.md`: buffer pool classes and capacities, the concurrent
  sharing rule and why QFOT is not used for slabs, the upload service
  ownership, the frame-order requirements (drain before renderer recording,
  wait on transfer timeline), and the pool stats/leak command.
- `Assets/AGENTS.md`: parsing on workers, Vulkan only on the upload thread,
  completion ordering, and which asset types are covered.

---

# Validation plan

## Automated

```powershell
cmake --preset vs2026
cmake --build --preset vs2026-debug
```

## Manual matrix

| Case | Expected |
|---|---|
| Split model, textured scene | Uploads appear; no QFOT errors; transfer timeline advances |
| `KBR_FORCE_QUEUE_MODEL=single` | No QFOT code path; uploads on graphics; identical output |
| Load/unload 200 meshes | Slab count stable after warm-up; no VMA allocation growth |
| Texture upload with mip generation | Blit chain on transfer queue; final layout shader-read |
| Rapid scene switching | Reclaimer drains; no validation "destroyed while in use" |
| Shutdown with queued uploads | `UploadService::Stop` drains; no device-lost |
| Pool stats dump | No `lostAllocations`; free bytes plateau |

## Leak check

Add a debug-only dump on shutdown:

```cpp
char* stats = nullptr;
vmaBuildStatsString(allocator, &stats, VK_TRUE);
Log::CoreInfo("VMA stats:\n{}", stats);
vmaFreeStatsString(allocator, stats);
```

`VmaTotalStatistics::total.statistics.blockCount` returning to the startup value
after unloading a scene is the pass condition.

---

# Pitfalls

1. **`VmaVirtualBlock` is single-threaded.** Every pool entry point takes the
   mutex, including `Reset()`.
2. **Never free a slice before the frame that reads it completes.** Use the
   graphics timeline value from `m_FramePendingValues`, not "frame index + N".
3. **Ownership is per buffer, not per range.** This is why pooled slabs are
   concurrent. Do not add QFOT for a slice of a shared slab.
4. **The transfer wait and the QFOT record have different conditions.** Wait
   when the transfer *queue* differs; record ownership barriers only when the
   transfer *family* differs.
5. **`vkCmdBindVertexBuffers` offsets must be aligned** to the vertex attribute
   component size; 16 is always safe. Index offsets must be a multiple of 4.
6. **`minUniformBufferOffsetAlignment` can be 256.** Do not reuse the vertex
   alignment for the uniform class.
7. **The staging ring must wait on the slice it is about to reuse**, not on the
   last submitted value. `EndBatch` records the value per slice.
8. **Do not submit from the upload thread while holding a pool lock.**
   `VulkanQueue::Submit` takes its own mutex; holding both invites lock-order
   inversion with the reclaimer.
9. **`vmaCreateBuffer` with `SHADER_DEVICE_ADDRESS` requires the allocator
   flag**, already set in `VMA.cpp`. If it is ever cleared, device addresses come
   back as zero and every BDA read is invalid.
10. **`vk::raii::Buffer` must not wrap a VMA-owned buffer.** VMA destroys the
    handle; an raii wrapper would double-destroy. Use raw `vk::Buffer` in slabs.
11. **`UploadService` must be stopped before `Renderer::Shutdown`**, or the pool
    and reclaimer outlive their device.
12. **Completion posting must happen after the acquire record push**, otherwise
    the renderer can use a resource whose acquire was never drained.

---

# Exit criteria

- No per-mesh VMA allocation: a 2000-mesh scene uses a handful of slabs.
- No `vkQueueWaitIdle` / `vkDeviceWaitIdle` / `vkWaitForFences` on the runtime
  upload path.
- Textures and meshes upload on the transfer queue and are consumed on the next
  frame, with zero synchronization-validation errors on both queue models.
- VMA statistics return to baseline after scene unload.
- `Renderer/AGENTS.md` and `Assets/AGENTS.md` describe the new ownership and
  ordering rules.
- `UploadService` survives a shutdown with pending jobs.

# Deliberately deferred

- Render packet and render thread: Phase 3.
- Compute-queue ownership retirement and `QueueRole::Compute` use in the
  reclaimer: Phase 4.
- Bindless texture heap / descriptor buffers consuming `GpuAddressRange`:
  after Phase 3, when descriptor lifetime is owned by the render thread.
- Async mip generation on the compute queue: Phase 4, once the transfer path is
  stable.
