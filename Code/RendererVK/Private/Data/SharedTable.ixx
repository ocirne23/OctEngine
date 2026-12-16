export module RendererVK:SharedTable;

import Core;
import :Buffer;
import :MeshLodRegistry; // IndexRangeFreeList
import :StagingManager;

// Append-only device-local table with slot recycling (mesh infos, materials, instance offsets). Holes are not compacted.
// Growth doubles the capacity and re-uploads the mirror, so onGrown must re-record.
// NOT internally locked: every mutator runs under the Renderer's spawn mutex.
export template<typename T>
class SharedTable final
{
public:
    // onGpuIdle runs BEFORE the buffer is re-created; onGrown after it.
    void initialize(const char* debugName, uint32 capacity, uint32 limit, vk::BufferUsageFlags2 usage,
        oc::function<void()> onGpuIdle, oc::function<void(uint32)> onGrown)
    {
        m_capacity = capacity;
        m_limit = limit;
        m_onGpuIdle = oc::move(onGpuIdle);
        m_onGrown = oc::move(onGrown);
        m_buffer.initialize((vk::DeviceSize)capacity * sizeof(T), usage,
            vk::MemoryPropertyFlagBits::eDeviceLocal, true, debugName);
    }

    // Claims items.size() slots (recycled or appended), writes the mirror, runs onAssigned(base, reused), then uploads.
    template<typename Fn>
    uint32 add(oc::span<const T> items, Fn&& onAssigned)
    {
        const uint32 count = (uint32)items.size();
        if (const uint32 reusedBase = m_freeSlots.allocate(count); reusedBase != UINT32_MAX)
        {
            memcpy(m_buffer.template getBackingStoreAs<T>().data() + reusedBase, items.data(), count * sizeof(T));
            onAssigned(reusedBase, true);
            upload(reusedBase, count);
            return reusedBase;
        }
        const uint32 base = m_counter;
        m_counter += count;
        assert(m_counter < m_limit);
        m_buffer.template appendToBackingStore<T>(items);
        onAssigned(base, false);
        if (m_counter > m_capacity)
            grow(m_counter);
        else
            upload(base, count);
        return base;
    }
    uint32 add(oc::span<const T> items) { return add(items, [](uint32, bool) {}); }

    void release(uint32 base, uint32 count) { m_freeSlots.release(base, count); }
    // One slot's mirror entry, for callers that edit in place (mesh streaming, neutralizing a range).
    oc::span<T> items() { return m_buffer.template getBackingStoreAs<T>(); }
    void upload(uint32 base, uint32 count)
    {
        if (count == 0)
            return;
        // Device-local, so always staged (uploadShared).
        Globals::stagingManager.uploadShared(m_buffer.getBuffer(), (vk::DeviceSize)count * sizeof(T),
            m_buffer.template getBackingStoreAs<T>().data() + base, (vk::DeviceSize)base * sizeof(T));
    }

    Buffer& getBuffer() { return m_buffer; }
    uint32 count() const { return m_counter; }
    uint32 capacity() const { return m_capacity; }

private:
    void grow(uint32 needed)
    {
        uint64 capacity = m_capacity;
        while (capacity < needed)
            capacity *= 2;
        m_capacity = (uint32)oc::min<uint64>(capacity, m_limit);
        m_onGpuIdle();
        m_buffer.resize((vk::DeviceSize)m_capacity * sizeof(T)); // preserves + re-uploads the whole mirror
        m_onGrown(m_capacity);
    }

    Buffer m_buffer;
    IndexRangeFreeList m_freeSlots;
    oc::function<void()> m_onGpuIdle;
    oc::function<void(uint32)> m_onGrown;
    uint32 m_counter = 0;
    uint32 m_capacity = 0;
    uint32 m_limit = UINT32_MAX;
};
