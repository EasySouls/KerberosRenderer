#pragma once

#include "RenderPacket.hpp"

#include <condition_variable>
#include <mutex>
#include <stop_token>
#include <vector>

namespace Kerberos {

/**
 * Hands immutable RenderPackets from the main thread to the render thread.
 *
 * One slot per frame in flight. Main writes a slot only while it is Free,
 * publishes it, and recycles it after the composite submission that consumed
 * it has been recorded. The render thread acquires Published slots, records
 * them, and marks them Recorded.
 */
class RenderPacketRing final
{
public:
    enum class State : uint8_t
    {
        Free,
        Published,
        Recording,
        Recorded,
    };

    explicit RenderPacketRing(uint32_t slotCount);

    /**
     * Main thread: blocks until the slot is Free, then returns its packet for
     * writing. The caller must call Publish(slot) when done.
     */
    RenderPacket& BeginWrite(uint32_t slot, uint64_t completedSlotValue);

    /// Main thread: makes a written slot available to the render thread.
    void Publish(uint32_t slot);

    /// Main thread: wakes the render thread after Publish().
    void NotifyPublished();

    /// Render thread: blocks until a slot is Published. Returns nullptr on stop
    /// or when woken for a render-thread command (see Wake()).
    RenderPacket* Acquire(const std::stop_token& stopToken, bool* wokeForCommand = nullptr);

    /// Wakes Acquire() so the render thread can drain its command queue.
    void Wake();

    /// Render thread: marks the slot as recorded and wakes WaitRecorded().
    void MarkRecorded(uint32_t slot);

    /// Main thread: waits until the render thread has submitted the slot.
    void WaitRecorded(uint32_t slot, const std::stop_token& stopToken = {});

    /// Main thread: releases the slot after the composite submission.
    void MarkCompositeSubmitted(uint32_t slot, uint64_t compositeValue);

    [[nodiscard]] uint64_t CompositeValue(uint32_t slot) const;

    /// Wakes every waiter. Used when the render thread stops or fails.
    void Abort();
    [[nodiscard]] bool IsAborted() const;

private:
    struct Slot
    {
        RenderPacket Packet;
        State CurrentState = State::Free;
        uint64_t CompositeValue = 0;
    };

    Slot& GetSlot(uint32_t slot);
    const Slot& GetSlot(uint32_t slot) const;
    
private:
    std::vector<Slot> m_Slots;
    uint32_t m_NextToRecord = 0;
    bool m_Aborted = false;
    bool m_Woken = false;

    mutable std::mutex m_Mutex;
    std::condition_variable_any m_Published;
    std::condition_variable_any m_Recorded;
    std::condition_variable_any m_Free;
};

}
