export module Entity:EntityNames;

import Core;

export class Entity;

// Display names keyed by entity pointer: the entity has no name field. Each entry owns its string.
// Pointer-hashed shards, one mutex each; no lock-free get, since a shard map may rehash.
export class EntityNameRegistry final
{
public:

    void set(const Entity* entity, oc::string_view name); // empty = unnamed (entry removed)
    const char* get(const Entity* entity) const;         // nullptr when unnamed; owned by this registry
    void erase(const Entity* entity);                    // Entity::destroy

private:

    static constexpr uint32 NUM_SHARDS = 64;

    struct Shard
    {
        mutable std::mutex mutex;
        oc::unordered_map<const Entity*, oc::unique_ptr<char[]>> names;
    };

    Shard& shardFor(const Entity* entity) const
    {
        return m_shards[(uintptr_t(entity) >> 4) * 0x9E3779B97F4A7C15ull >> 58];
    }

    mutable oc::array<Shard, NUM_SHARDS> m_shards;
};

export namespace Globals
{
    // Plain XCU: destructs after Globals::world, whose dying roots still erase their names.
    EntityNameRegistry entityNames;
}
