#include "RenderPacketRing.hpp"

import Kerberos;

namespace Kerberos {

RenderPacketRing::RenderPacketRing(const uint32_t slotCount)
{
    KBRAssert(slotCount > 0, "RenderPacketRing needs at least one slot");
    m_Slots.resize(slotCount);
}

RenderPacketRing::Slot& RenderPacketRing::GetSlot(const uint32_t slot)
{
    KBRAssert(slot < m_Slots.size(), "RenderPacketRing slot {} out of range", slot);
    return m_Slots[slot];
}

const RenderPacketRing::Slot& RenderPacketRing::GetSlot(const uint32_t slot) const
{
    KBRAssert(slot < m_Slots.size(), "RenderPacketRing slot {} out of range", slot);
    return m_Slots[slot];
}

RenderPacket& RenderPacketRing::BeginWrite(const uint32_t slot, const uint64_t /*completedSlotValue*/)
{
    std::unique_lock lock{ m_Mutex };
    m_Free.wait(lock, [&] { return m_Aborted || GetSlot(slot).CurrentState == State::Free; });

    Slot& target = GetSlot(slot);
    KBRAssert(!m_Aborted, "RenderPacketRing is aborted");
    KBRAssert(target.CurrentState == State::Free, "RenderPacketRing slot {} is not free", slot);

    target.CurrentState = State::Recording;
    return target.Packet;
}

void RenderPacketRing::Publish(const uint32_t slot)
{
    {
        std::scoped_lock lock{ m_Mutex };
        Slot& target = GetSlot(slot);
        KBRAssert(target.CurrentState == State::Recording, "RenderPacketRing slot {} is not being written", slot);
        target.CurrentState = State::Published;
    }

    m_Published.notify_all();
}

void RenderPacketRing::NotifyPublished()
{
    m_Published.notify_all();
}

RenderPacket* RenderPacketRing::Acquire(const std::stop_token& stopToken, bool* wokeForCommand)
{
    if (wokeForCommand)
        *wokeForCommand = false;

    std::unique_lock lock{ m_Mutex };

    const auto hasWork = [&]
    {
        if (m_Aborted || m_Woken)
            return true;
        for (const Slot& slot : m_Slots)
        {
            if (slot.CurrentState == State::Published)
                return true;
        }
        return false;
    };

    m_Published.wait(lock, stopToken, hasWork);

    if (m_Aborted || stopToken.stop_requested())
        return nullptr;

    for (uint32_t offset = 0; offset < m_Slots.size(); ++offset)
    {
        const uint32_t index = (m_NextToRecord + offset) % static_cast<uint32_t>(m_Slots.size());
        Slot& slot = m_Slots[index];
        if (slot.CurrentState != State::Published)
            continue;

        m_Woken = false;
        slot.CurrentState = State::Recording;
        m_NextToRecord = (index + 1) % static_cast<uint32_t>(m_Slots.size());
        return &slot.Packet;
    }

    if (m_Woken)
    {
        m_Woken = false;
        if (wokeForCommand)
            *wokeForCommand = true;
    }

    return nullptr;
}

void RenderPacketRing::Wake()
{
    {
        std::scoped_lock lock{ m_Mutex };
        m_Woken = true;
    }

    // The render thread may be waiting in Acquire(), WaitUIReady(), or
    // WaitPresented() when a command is posted.
    m_Published.notify_all();
    m_UiReady.notify_all();
    m_Presented.notify_all();
}

void RenderPacketRing::MarkRecorded(const uint32_t slot)
{
    {
        std::scoped_lock lock{ m_Mutex };
        Slot& target = GetSlot(slot);
        KBRAssert(target.CurrentState == State::Recording, "RenderPacketRing slot {} is not recording", slot);
        target.CurrentState = State::Recorded;
    }

    m_Recorded.notify_all();
}

void RenderPacketRing::WaitRecorded(const uint32_t slot, const std::stop_token& stopToken)
{
    std::unique_lock lock{ m_Mutex };
    m_Recorded.wait(lock, stopToken, [&]
    {
        return m_Aborted || GetSlot(slot).CurrentState == State::Recorded;
    });
}

void RenderPacketRing::MarkCompositeSubmitted(const uint32_t slot, const uint64_t compositeValue)
{
    {
        std::scoped_lock lock{ m_Mutex };
        Slot& target = GetSlot(slot);
        KBRAssert(target.CurrentState == State::Presented, "RenderPacketRing slot {} has not been presented", slot);
        target.CompositeValue = compositeValue;
        target.CurrentState = State::Free;
    }

    m_Free.notify_all();
}

uint64_t RenderPacketRing::CompositeValue(const uint32_t slot) const
{
    std::scoped_lock lock{ m_Mutex };
    return GetSlot(slot).CompositeValue;
}

void RenderPacketRing::MarkUIReady(const uint32_t slot)
{
    {
        std::scoped_lock lock{ m_Mutex };
        Slot& target = GetSlot(slot);
        KBRAssert(target.CurrentState == State::Recorded,
                  "RenderPacketRing slot {} is not waiting for UI draw data", slot);
        target.CurrentState = State::UIReady;
    }

    m_UiReady.notify_all();
}

void RenderPacketRing::WaitUIReady(const uint32_t slot, const std::stop_token& stopToken)
{
    std::unique_lock lock{ m_Mutex };
    m_UiReady.wait(lock, stopToken, [&]
    {
        return m_Aborted || GetSlot(slot).CurrentState == State::UIReady;
    });
}

void RenderPacketRing::MarkPresented(const uint32_t slot, const uint64_t compositeValue)
{
    {
        std::scoped_lock lock{ m_Mutex };
        Slot& target = GetSlot(slot);
        KBRAssert(target.CurrentState == State::UIReady,
                  "RenderPacketRing slot {} is not ready for presentation", slot);
        target.CompositeValue = compositeValue;
        target.CurrentState = State::Presented;
    }

    m_Presented.notify_all();
}

void RenderPacketRing::WaitPresented(const uint32_t slot, const std::stop_token& stopToken)
{
    std::unique_lock lock{ m_Mutex };
    m_Presented.wait(lock, stopToken, [&]
    {
        return m_Aborted || GetSlot(slot).CurrentState == State::Presented;
    });
}

void RenderPacketRing::Abort()
{
    {
        std::scoped_lock lock{ m_Mutex };
        m_Aborted = true;
    }

    m_Published.notify_all();
    m_Recorded.notify_all();
    m_UiReady.notify_all();
    m_Presented.notify_all();
    m_Free.notify_all();
}

bool RenderPacketRing::IsAborted() const
{
    std::scoped_lock lock{ m_Mutex };
    return m_Aborted;
}

}
