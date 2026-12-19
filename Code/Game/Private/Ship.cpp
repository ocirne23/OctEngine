module Game;

import Core;
import Core.glm;
import Core.Transform;
import Entity;
import File;       // MeshGeometryDesc: the generated hull
import Physics;
import RendererVK; // the hull's mesh, and the hull as a disturber of the water (disturbWater)
import Settings;
import :Ship;

namespace
{
    constexpr float c_tile = 2.0f;

    // ---- The ship types (Ship.md, The ship types): tiles per row from the bow, the hull tiers, the keel, the gaps, the helm ----
    using Tier = ShipLayout::Tier;
    using Entrance = ShipLayout::Entrance;

    constexpr uint8 c_skiffRows[] = { 1, 3, 3, 3, 5, 5, 3 };
    constexpr Tier c_skiffTiers[] = { { 1, 1, 0, 1.5f } };
    constexpr Entrance c_skiffEntrances[] = { { { 1, -1 }, 1, { 1, 0 } }, { { -1, -1 }, 1, { -1, 0 } } };

    constexpr uint8 c_sloopRows[] = { 2, 4, 4, 4, 4, 6, 6, 6, 4 };
    constexpr Tier c_sloopTiers[] = { { 1, 1, 0 } };
    constexpr Entrance c_sloopEntrances[] = { { { 2, 2 }, 1, { 1, 0 } }, { { -3, 2 }, 1, { -1, 0 } } };

    constexpr uint8 c_brigRows[] = { 1, 3, 3, 5, 5, 5, 5, 5, 7, 7, 7, 5, 3 };
    constexpr Tier c_brigTiers[] = { { 1, 1, 0 }, { 2, 3, 1 } };
    constexpr Entrance c_brigEntrances[] = { { { 3, 3 }, 1, { 1, 0 } }, { { -3, 3 }, 1, { -1, 0 } } };

    // A bow that narrows a tile every two rows, the widest beam over the middle, a wide rear and a short flat stern.
    constexpr uint8 c_galleonRows[] = { 3, 5, 5, 7, 7, 9, 9, 9, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 9, 9, 9, 9, 9, 9, 7, 7 };
    constexpr Tier c_galleonTiers[] = { { 1, 2, 1 }, { 2, 5, 2 } };
    constexpr Entrance c_galleonEntrances[] = { { { 5, 2 }, 2, { 1, 0 } }, { { -5, 2 }, 2, { -1, 0 } },
        { { 4, -8 }, 1, { 1, 0 } }, { { -4, -8 }, 1, { -1, 0 } }, { { 0, 13 }, 1, { 0, 1 } } };

    const ShipLayout c_layouts[] = {
        { "Skiff", "Entities/Game/shipSkiff.pre", c_skiffRows, c_skiffTiers, 0, 0, c_skiffEntrances, { 0, 3 } },
        { "Sloop", "Entities/Game/shipSloop.pre", c_sloopRows, c_sloopTiers, 2, 8, c_sloopEntrances, { 0, 4 } },
        { "Brig", "Entities/Game/shipBrig.pre", c_brigRows, c_brigTiers, 0, 0, c_brigEntrances, { 0, 6 } },
        { "Galleon", "Entities/Game/airship.pre", c_galleonRows, c_galleonTiers, 6, 24, c_galleonEntrances, { 1, 13 } } };
    static_assert(sizeof(c_layouts) / sizeof(c_layouts[0]) == (size_t)EShipType::Count, "one layout per ship type");

    float moveTowards(float value, float target, float step)
    {
        return value < target ? glm::min(value + step, target) : glm::max(value - step, target);
    }

    // Tier 0 is the deck tier (2 m under the deck top); tier k > 0 is the layout's tiers[k - 1] under it. A tier's y span; its width in tiles on a row.
    int tierCount(const ShipLayout& l) { return 1 + (int)l.tiers.size(); }
    float tierTop(const ShipLayout& l, int tier)
    {
        float y = tier == 0 ? 0.0f : -2.0f;
        for (int k = 1; k < tier; ++k)
            y -= l.tiers[k - 1].height;
        return y;
    }
    float tierBottom(const ShipLayout& l, int tier) { return tier == 0 ? -2.0f : tierTop(l, tier) - l.tiers[tier - 1].height; }
    int tierWidth(const ShipLayout& l, int tier, int row)
    {
        if (tier == 0)
            return l.rowWidth(row);
        const Tier& t = l.tiers[tier - 1];
        return row < t.trimBow || row >= l.rows() - t.trimStern ? 0 : glm::max(l.rowWidth(row) - 2 * t.shrink, 0);
    }
    // Every run of rows of equal width w > 0 in every tier: fn(tier, first row, last row, w). The run's half-width is w metres.
    template <typename Fn>
    void forEachHullRun(const ShipLayout& l, Fn&& fn)
    {
        for (int tier = 0; tier < tierCount(l); ++tier)
            for (int i = 0; i < l.rows();)
            {
                const int w = tierWidth(l, tier, i);
                int j = i;
                while (j + 1 < l.rows() && tierWidth(l, tier, j + 1) == w)
                    ++j;
                if (w > 0)
                    fn(tier, i, j, w);
                i = j + 1;
            }
    }

    // ---- The hull's look: axis-aligned boxes in four colours, one mesh with a palette material (the static bake's way) ----
    enum EHullColour : uint32 { HullWood, DeckPlank, DeckPlankB, Trim, HullColourCount };
    constexpr glm::vec3 c_hullColours[HullColourCount] = { { 0.34f, 0.22f, 0.12f }, { 0.62f, 0.48f, 0.3f }, { 0.53f, 0.4f, 0.24f },
        { 0.2f, 0.13f, 0.08f } };

    struct HullGeometry
    {
        oc::vector<glm::vec3> positions, normals, texCoords;
        oc::vector<uint32> indices;

        void box(const glm::vec3& lo, const glm::vec3& hi, EHullColour colour) { orientedBox(0.5f * (lo + hi), 0.5f * (hi - lo), glm::mat3(1.0f), colour); }

        // A box of half-size `half` about `centre`, turned by the rotation `basis`.
        void orientedBox(const glm::vec3& centre, const glm::vec3& half, const glm::mat3& basis, EHullColour colour)
        {
            // Corner i: bit 0 = x, bit 1 = y, bit 2 = z at +half. Each face counter-clockwise seen from outside.
            static constexpr int c_faces[6][4] = { { 1, 3, 7, 5 }, { 0, 4, 6, 2 }, { 2, 6, 7, 3 }, { 0, 1, 5, 4 }, { 4, 5, 7, 6 }, { 0, 2, 3, 1 } };
            static constexpr glm::vec3 c_normals[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
            const glm::vec3 uv(((float)colour + 0.5f) / (float)HullColourCount, 0.5f, 0.0f);
            for (int f = 0; f < 6; ++f)
            {
                const uint32 first = (uint32)positions.size();
                for (const int c : c_faces[f])
                {
                    const glm::vec3 corner((c & 1) ? half.x : -half.x, (c & 2) ? half.y : -half.y, (c & 4) ? half.z : -half.z);
                    positions.push_back(centre + basis * corner);
                    normals.push_back(basis * c_normals[f]);
                    texCoords.push_back(uv);
                }
                for (const uint32 k : { 0u, 1u, 2u, 0u, 2u, 3u })
                    indices.push_back(first + k);
            }
        }
    };

    // The tiers and the keel, the deck planks (one per tile column, two tones), the wale along the sides, the bowsprit, the rudder and the wheel.
    oc::shared_ptr<StaticBake> buildHull(const ShipLayout& l)
    {
        HullGeometry g;
        const float cx = l.centreX(), z0 = l.bowZ(), depth = l.keelDepth();
        forEachHullRun(l, [&](int tier, int i, int j, int w)
        {
            const float za = z0 + (float)i * c_tile, zb = z0 + (float)(j + 1) * c_tile, half = (float)w;
            const float top = tier == 0 ? -0.2f : tierTop(l, tier);
            g.box(glm::vec3(cx - half, tierBottom(l, tier), za), glm::vec3(cx + half, top, zb), HullWood);
            if (tier == 0) // the wale
            {
                g.box(glm::vec3(cx - half - 0.1f, -1.3f, za), glm::vec3(cx - half, -0.8f, zb), Trim);
                g.box(glm::vec3(cx + half, -1.3f, za), glm::vec3(cx + half + 0.1f, -0.8f, zb), Trim);
            }
        });
        if (l.hasKeel())
            g.box(glm::vec3(cx - 1.0f, -depth, z0 + (float)l.keelBow * c_tile), glm::vec3(cx + 1.0f, -depth + 1.0f, z0 + (float)l.keelStern * c_tile), HullWood);
        // The planks: one per run of rows that hold the tile column.
        const glm::ivec2 lo = l.cellMin(), hi = l.cellMax();
        for (int x = lo.x; x <= hi.x; ++x)
            for (int z = lo.y; z <= hi.y;)
            {
                if (!l.deckCell(x, z))
                {
                    ++z;
                    continue;
                }
                int end = z;
                while (end + 1 <= hi.y && l.deckCell(x, end + 1))
                    ++end;
                g.box(glm::vec3((float)x * c_tile, -0.2f, (float)z * c_tile), glm::vec3((float)(x + 1) * c_tile, 0.0f, (float)(end + 1) * c_tile),
                    (x & 1) == 0 ? DeckPlank : DeckPlankB);
                z = end + 1;
            }
        // The bowsprit out of the bow's hull, under the deck; the rudder: a post against the stern and its blade out behind it, low.
        const float sprit = glm::min(6.0f, 0.5f * (float)l.rows()), stern = l.sternZ();
        g.box(glm::vec3(cx - 0.3f, -0.8f, z0 - sprit), glm::vec3(cx + 0.3f, -0.2f, z0 + 0.5f), Trim);
        const float rudderBottom = -glm::min(glm::max(depth - 2.0f, 3.5f), depth);
        // Both stand clear of the stern face (the post a little into it), so no face lies in the hull's plane.
        g.box(glm::vec3(cx - 0.25f, rudderBottom, stern - 0.05f), glm::vec3(cx + 0.25f, -0.4f, stern + 0.4f), Trim);
        g.box(glm::vec3(cx - 0.2f, rudderBottom, stern + 0.4f), glm::vec3(cx + 0.2f, -2.3f, stern + 1.9f), Trim);
        // The wheel at the helm, in front of the pilot (toward the bow): a pedestal, an eight-sided rim, four spokes out past the rim as handles.
        const glm::vec3 helm = l.helmLocal();
        const glm::vec3 hub(helm.x, 1.15f, helm.z - 0.75f);
        constexpr float c_wheelRadius = 0.45f;
        g.box(glm::vec3(hub.x - 0.1f, -0.1f, hub.z - 0.25f), glm::vec3(hub.x + 0.1f, hub.y, hub.z - 0.04f), HullWood);
        g.box(hub - glm::vec3(0.07f, 0.07f, 0.05f), hub + glm::vec3(0.07f, 0.07f, 0.05f), Trim);
        for (int k = 0; k < 8; ++k)
        {
            const glm::mat3 rim = glm::mat3_cast(glm::angleAxis(((float)k + 0.5f) * glm::quarter_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f)));
            g.orientedBox(hub + rim * glm::vec3(c_wheelRadius, 0.0f, 0.0f), glm::vec3(0.03f, c_wheelRadius * 0.4142f, 0.03f), rim, Trim);
            if (k < 4)
            {
                const glm::mat3 spoke = glm::mat3_cast(glm::angleAxis((float)k * glm::quarter_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f)));
                g.orientedBox(hub, glm::vec3(c_wheelRadius + 0.12f, 0.025f, 0.025f), spoke, Trim);
            }
        }

        MeshGeometryDesc desc;
        desc.positions = g.positions.data();
        desc.normals = g.normals.data();
        desc.texCoords = g.texCoords.data();
        desc.numVertices = (uint32)g.positions.size();
        desc.indices = g.indices.data();
        desc.numIndices = (uint32)g.indices.size();
        desc.name = "ShipHull";
        RenderMeshData data;
        data.build(desc);
        auto bake = oc::make_shared<StaticBake>();
        bake->mesh = Globals::rendererVK.createMesh(data, oc::string("Ship hull/") + l.name);
        // One texel per colour, one mip: every reader gets the exact colour (the static bake's palette).
        uint8 texels[HullColourCount * 4];
        for (uint32 c = 0; c < HullColourCount; ++c)
        {
            for (int k = 0; k < 3; ++k)
                texels[c * 4 + k] = uint8(glm::clamp(c_hullColours[c][k], 0.0f, 1.0f) * 255.0f + 0.5f);
            texels[c * 4 + 3] = 0xFF;
        }
        const oc::vector<oc::span<uint8>> mips{ oc::span<uint8>(texels, sizeof(texels)) };
        const oc::string debugName = oc::string("ShipHull/") + l.name;
        RenderMaterial::TextureDesc textureDesc;
        textureDesc.width = HullColourCount;
        textureDesc.height = 1;
        textureDesc.albedoMips = &mips;
        textureDesc.debugName = debugName.c_str();
        bake->material = RenderMaterial::createTextured(textureDesc);
        bake->pieces = 1;
        return bake;
    }

    // The type's prefab (its crystals) with the generated hull as its root's Render.
    oc::shared_ptr<EntitySpawnTemplate> buildShipTemplate(const ShipLayout& l)
    {
        const oc::shared_ptr<const EntitySpawnTemplate> prefab = Globals::world.resolveAssetTemplate(l.prefab);
        if (!prefab)
            return nullptr;
        auto tmpl = oc::make_shared<EntitySpawnTemplate>(*prefab);
        tmpl->treeCullBoundsState = 0; // the caches are the prefab's: this tree has a Render more
        tmpl->treeAllocSize = 0;
        tmpl->treeNetworkCount = UINT32_MAX;
        auto render = oc::make_shared<RenderComponent::SpawnInfo>();
        render->bake = buildHull(l);
        const uint16 renderBit = uint16(1u << EComponentID_Render);
        const size_t index = (size_t)oc::popcnt(uint16(tmpl->archetype.typeBits & (renderBit - 1))); // spawnInfos are in component-bit order
        if (tmpl->archetype.typeBits & renderBit)
            tmpl->spawnInfos[index] = oc::move(render);
        else
            tmpl->spawnInfos.insert(tmpl->spawnInfos.begin() + (ptrdiff_t)index, oc::move(render));
        tmpl->archetype = makeEntityArchetype(uint16(tmpl->archetype.typeBits | renderBit));
        return tmpl;
    }
}

// ---- ShipLayout ----

float ShipLayout::halfWidth() const
{
    int widest = 0;
    for (const uint8 w : widths)
        widest = glm::max(widest, (int)w);
    return (float)widest;
}

glm::ivec2 ShipLayout::cellMin() const
{
    int lo = 0;
    for (int row = 0; row < rows(); ++row)
        lo = glm::min(lo, rowFirstCell(row));
    return glm::ivec2(lo, firstCellZ());
}

glm::ivec2 ShipLayout::cellMax() const
{
    int hi = 0;
    for (int row = 0; row < rows(); ++row)
        hi = glm::max(hi, rowFirstCell(row) + rowWidth(row) - 1);
    return glm::ivec2(hi, firstCellZ() + rows() - 1);
}

bool ShipLayout::deckCell(int cx, int cz) const
{
    const int row = cz - firstCellZ();
    const int w = rowWidth(row);
    return w > 0 && cx >= rowFirstCell(row) && cx < rowFirstCell(row) + w;
}

bool ShipLayout::entranceCell(int cx, int cz) const
{
    for (const Entrance& e : entrances)
    {
        const glm::ivec2 along = e.out.x != 0 ? glm::ivec2(0, 1) : glm::ivec2(1, 0);
        for (int i = 0; i < e.count; ++i)
            if (e.first + along * i == glm::ivec2(cx, cz))
                return true;
    }
    return false;
}

uint8 ShipLayout::railSides(int cx, int cz) const
{
    if (!deckCell(cx, cz) || entranceCell(cx, cz))
        return 0;
    return (uint8)((deckCell(cx + 1, cz) ? 0 : 1) | (deckCell(cx - 1, cz) ? 0 : 2) | (deckCell(cx, cz + 1) ? 0 : 4)
        | (deckCell(cx, cz - 1) ? 0 : 8));
}

// ---- GameShip ----

const ShipLayout& GameShip::layoutOf(EShipType type)
{
    return c_layouts[glm::clamp((int)type, 0, (int)EShipType::Count - 1)];
}

int GameShip::quarterTurnsOf(float yaw)
{
    const int turns = (int)std::lround(yaw / glm::half_pi<float>());
    return ((turns % 4) + 4) % 4;
}

glm::vec3 GameShip::snapCentre(const glm::vec3& pos)
{
    return glm::vec3(std::round(pos.x * 0.5f) * 2.0f, pos.y, std::round(pos.z * 0.5f) * 2.0f);
}

void GameShip::setStructureBoxes(oc::span<const Box> boxes)
{
    m_structureBoxes.assign(boxes.begin(), boxes.end());
    if (m_body.isValid())
    {
        m_body = PhysicsBody();
        makeBody();
    }
}

void GameShip::land(const glm::vec3& centre, int quarterTurns)
{
    m_landPos = centre;
    m_landTurns = quarterTurns & 3;
    m_land = ELand::Settling;
    m_throttle = 0.0f;
    m_travelY = glm::max(m_pos.y, centre.y + 12.0f);
}

void GameShip::landAt(const glm::vec3& centre, int quarterTurns)
{
    m_landPos = centre;
    m_landTurns = quarterTurns & 3;
    m_land = ELand::Landed;
    m_pos = centre;
    m_yaw = yawOfQuarterTurns(m_landTurns);
    m_rot = glm::angleAxis(m_yaw, glm::vec3(0.0f, 1.0f, 0.0f));
    m_vel = glm::vec2(0.0f);
    m_vy = m_yawRate = m_throttle = m_forwardSpeed = m_pitch = m_bank = 0.0f;
    m_linear = m_spin = glm::vec3(0.0f);
    if (m_body.isValid())
    {
        Globals::physics.teleportBody(m_body, m_pos, m_rot);
        m_body.setLinearVelocity(glm::vec3(0.0f));
        m_body.setAngularVelocity(glm::vec3(0.0f));
    }
    if (m_entity)
    {
        m_entity->pos = m_pos;
        m_entity->rot = m_rot;
    }
}

void GameShip::takeOff()
{
    if (m_land == ELand::Flying)
        return;
    m_land = ELand::Flying;
    m_vel = glm::vec2(0.0f);
    m_vy = m_yawRate = m_throttle = 0.0f;
    // A little over the landed pose; the ground minimum and the floor push lift the hull out of the ground.
    m_altitude = m_pos.y + Globals::settings.game.ship.minHeight + 2.0f;
}

void GameShip::makeBody()
{
    // One box per run of equal half-width in each tier, plus the keel. The wall is not the hull: the structures on the deck
    // (ShipRail and the rest) add their boxes through m_structureBoxes while the ship flies.
    const auto box = [](const glm::vec3& half, const glm::vec3& offset)
    {
        PhysicsShape s;
        s.type = EPhysicsShapeType::Box;
        s.halfExtents = half;
        s.offset = offset;
        s.friction = 0.9f;
        return s;
    };
    const ShipLayout& l = *m_layout;
    const float z0 = l.bowZ();
    oc::vector<PhysicsShape> shapes;
    forEachHullRun(l, [&](int tier, int i, int j, int w)
    {
        const float za = z0 + (float)i * c_tile, zb = z0 + (float)(j + 1) * c_tile;
        const float top = tierTop(l, tier), bottom = tierBottom(l, tier);
        shapes.push_back(box(glm::vec3((float)w, 0.5f * (top - bottom), 0.5f * (zb - za)), glm::vec3(l.centreX(), 0.5f * (top + bottom), 0.5f * (za + zb))));
    });
    const float keelA = z0 + (float)l.keelBow * c_tile, keelB = z0 + (float)l.keelStern * c_tile;
    if (l.hasKeel())
        shapes.push_back(box(glm::vec3(1.0f, 0.5f, 0.5f * (keelB - keelA)), glm::vec3(l.centreX(), 0.5f - l.keelDepth(), 0.5f * (keelA + keelB))));
    for (const Box& b : m_structureBoxes) // the structures on the deck (while it flies)
        shapes.push_back(box(b.half, b.center));
    PhysicsBodyDesc desc;
    desc.type = EPhysicsBodyType::Kinematic;
    desc.transform = Transform(m_pos, 1.0f, m_rot);
    desc.userData = m_entity.get();
    m_body = Globals::physics.createBody(desc, oc::span<const PhysicsShape>(shapes.data(), shapes.size()));
}

void GameShip::spawn(EShipType type, const glm::vec3& deckPos, float yaw)
{
    despawn();
    m_type = (EShipType)glm::clamp((int)type, 0, (int)EShipType::Count - 1);
    m_layout = &layoutOf(m_type);
    m_pos = deckPos;
    m_yaw = yaw;
    m_rot = glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f));
    m_vel = glm::vec2(0.0f);
    m_vy = m_yawRate = m_throttle = m_forwardSpeed = m_pitch = m_bank = 0.0f;
    m_altitude = deckPos.y; // it hovers where it spawned until the pilot moves it
    m_land = ELand::Flying;
    m_structureBoxes.clear();
    m_template = buildShipTemplate(*m_layout);
    if (!m_template)
        return;
    m_entity = Globals::world.spawnTemplate(*m_template, Transform(m_pos, 1.0f, m_rot), true);
    if (!m_entity)
        return;
    m_entity->setName("Ship");
    Globals::world.addRootEntity(m_entity);
    makeBody();
}

void GameShip::despawn()
{
    m_body = PhysicsBody();
    if (m_entity)
        Globals::world.removeRootEntity(m_entity.get());
    m_entity = EntityPtr();
    m_template.reset(); // after the entity: its Render node draws the template's hull mesh
}

void GameShip::teleport(const glm::vec3& deckPos, float yaw)
{
    if (!exists())
        return;
    m_pos = deckPos;
    m_yaw = yaw;
    m_rot = glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f));
    m_vel = glm::vec2(0.0f);
    m_vy = m_yawRate = m_throttle = m_forwardSpeed = 0.0f;
    m_altitude = deckPos.y;
    m_land = ELand::Flying;
    if (m_body.isValid())
    {
        Globals::physics.teleportBody(m_body, m_pos, m_rot);
        m_body.setLinearVelocity(glm::vec3(0.0f));
        m_body.setAngularVelocity(glm::vec3(0.0f));
    }
    m_entity->pos = m_pos;
    m_entity->rot = m_rot;
}

glm::vec3 GameShip::pointVelocity(const glm::vec3& world) const
{
    return m_linear + glm::cross(m_spin, world - m_pos);
}

bool GameShip::onDeck(const glm::vec3& world, float above) const
{
    const glm::vec3 l = toLocal(world);
    return glm::abs(l.x - m_layout->centreX()) <= m_layout->halfWidth() && l.z >= m_layout->bowZ() && l.z <= m_layout->sternZ()
        && l.y >= -0.5f && l.y <= above;
}

// Flight: the throttle lever pushes along the bow against quadratic drag; the keel kills sideways slip; a spring-damper
// holds the wanted altitude, lifted over the highest ground under and ahead of the hull. Over deep sea the ship settles on the water and sails, slower.
void GameShip::tick(float deltaSec, const Input& input, const GroundFn& ground)
{
    if (!exists() || deltaSec <= 0.0f)
        return;
    const GameShipSettings& s = Globals::settings.game.ship;
    const float dt = glm::min(deltaSec, 0.1f);
    m_time += dt;
    if (m_land != ELand::Flying)
    {
        tickGrounded(dt, ground);
        return;
    }
    const float keelDepth = m_layout->keelDepth();
    const float bowTip = -m_layout->bowZ() - 1.0f, sternTip = m_layout->sternZ() - 1.0f, beam = m_layout->halfWidth() - 1.0f;

    const glm::vec3 fwd(-std::sin(m_yaw), 0.0f, -std::cos(m_yaw));
    const glm::vec3 right(std::cos(m_yaw), 0.0f, -std::sin(m_yaw));
    const bool waterActive = Globals::physics.isWaterActive();
    const float seaLevel = Globals::settings.terrain.seaLevel;
    struct Sample { float ground, water, surface; bool deep, dry; };
    const auto sample = [&](const glm::vec3& at)
    {
        Sample r;
        r.ground = ground(at.x, at.z, m_pos.y - keelDepth - s.minHeight);
        r.water = waterActive ? Globals::physics.sampleWaterHeight(at.x, at.z) : -FLT_MAX;
        // The sea is judged by its bed (waves move the surface, never the ground); rivers and lakes lie over the sea level.
        r.deep = r.water > r.ground + 1.0f && r.ground < seaLevel - s.deepWater;
        r.dry = r.water < r.ground + 0.5f;
        r.surface = glm::max(r.ground, r.water);
        return r;
    };
    // under: highest surface under the hull; land: highest dry ground under it; ahead: under and two samples along the velocity.
    float under = -FLT_MAX, land = -FLT_MAX, ahead = -FLT_MAX;
    const Sample centre = sample(m_pos);
    {
        under = centre.surface;
        if (centre.dry)
            land = centre.ground;
        // Bow and stern tips, the beam's front corners and the rear corners.
        const glm::vec3 corners[] = { fwd * bowTip, -fwd * sternTip, right * beam + fwd * (0.43f * bowTip), -right * beam + fwd * (0.43f * bowTip),
            right * (0.7f * beam) - fwd * (0.8f * sternTip), -right * (0.7f * beam) - fwd * (0.8f * sternTip) };
        for (const glm::vec3& c : corners)
        {
            const Sample h = sample(m_pos + c);
            if (!h.deep)
                under = glm::max(under, h.surface);
            if (h.dry)
                land = glm::max(land, h.ground);
        }
        const glm::vec3 lead(m_vel.x * s.lookAhead, 0.0f, m_vel.y * s.lookAhead);
        const Sample a = sample(m_pos + lead), b = sample(m_pos + fwd * bowTip + lead);
        ahead = glm::max(under, glm::max(a.deep ? -FLT_MAX : a.surface, b.deep ? -FLT_MAX : b.surface));
    }
    // In at once; out only after a second off deep water.
    m_seaLeave = centre.deep ? 0.0f : m_seaLeave + dt;
    m_sailing = centre.deep || (m_sailing && m_seaLeave < 1.0f);
    // Sailing: the hull floats on the water at bow, stern and sides.
    float waterMean = centre.water, wavePitch = 0.0f, waveRoll = 0.0f;
    if (m_sailing)
    {
        const auto waterAt = [&](const glm::vec3& at)
        {
            const float w = Globals::physics.sampleWaterHeight(at.x, at.z);
            return w > -1e30f ? w : centre.water;
        };
        const float halfLength = 0.5f * (m_layout->sternZ() - m_layout->bowZ());
        const float waveZ = glm::max(halfLength - 4.0f, 0.6f * halfLength), waveX = m_layout->halfWidth();
        const float wBow = waterAt(m_pos + fwd * waveZ), wStern = waterAt(m_pos - fwd * waveZ);
        const float wLeft = waterAt(m_pos - right * waveX), wRight = waterAt(m_pos + right * waveX);
        waterMean = (wBow + wStern + wLeft + wRight + centre.water) * 0.2f;
        wavePitch = glm::degrees(std::atan2(wBow - wStern, 2.0f * waveZ)) * s.waveFollow;   // the bow on a crest: nose up
        waveRoll = glm::degrees(std::atan2(wRight - wLeft, 2.0f * waveX)) * s.waveFollow;
    }

    // X: the lever goes to stop 4x as fast; the hull brakes at "Brake (m/s2)" until it stands.
    const bool braking = input.piloted && input.brake;
    const float leverTarget = !input.piloted || braking ? 0.0f
        : input.throttle > 0.0f ? 1.0f : input.throttle < 0.0f ? -0.35f : m_throttle;
    m_throttle = moveTowards(m_throttle, leverTarget, s.throttleRate * dt * (braking ? 4.0f : input.piloted ? 1.0f : 2.0f));
    const float cap = glm::max(s.maxSpeed * (m_sailing ? s.seaSpeedMult : 1.0f), 0.5f);
    const float thrust = s.thrust * (m_throttle >= 0.0f ? m_throttle : m_throttle * (1.0f / 3.0f) / 0.35f);
    float vf = glm::dot(glm::vec3(m_vel.x, 0.0f, m_vel.y), fwd);
    float vs = glm::dot(glm::vec3(m_vel.x, 0.0f, m_vel.y), right);
    // Drag is stepped implicitly: an explicit step overshoots past zero and goes unstable above the cap.
    const float drag = s.thrust / (cap * cap);
    float dragRate = drag * glm::abs(vf) + 0.05f;
    // Brake when the ground ahead is too high to climb in time.
    const float keel = m_pos.y - keelDepth;
    const float wall = ahead + s.minHeight * 0.5f - keel;
    if (wall > 6.0f && vf > 0.0f)
        dragRate += glm::min(wall - 6.0f, 6.0f) * 0.6f;
    const float vfBefore = vf;
    vf = (vf + thrust * dt) / (1.0f + dragRate * dt);
    const float accForward = (vf - vfBefore) / dt; // feeds the pitch
    if (braking) // never past zero: it stops, it does not back up
        vf = vf > 0.0f ? glm::max(vf - s.brake * dt, 0.0f) : glm::min(vf + s.brake * dt, 0.0f);
    vs *= std::exp(-s.sideDrag * dt);
    const float speedFactor = 0.35f + 0.65f * glm::clamp(glm::abs(vf) / cap, 0.0f, 1.0f);
    const float turnTarget = input.piloted ? glm::clamp(input.turn, -1.0f, 1.0f) * s.turnRate * speedFactor : 0.0f;
    m_yawRate = moveTowards(m_yawRate, turnTarget, s.turnAccel * dt);
    if (turnTarget == 0.0f)
        m_yawRate *= std::exp(-s.turnDrag * dt);
    const float yawStep = glm::radians(m_yawRate) * dt;
    m_yaw += yawStep;
    // The velocity turns with the hull (the keel holds it along the bow).
    const glm::vec3 fwd2(-std::sin(m_yaw), 0.0f, -std::cos(m_yaw));
    const glm::vec3 right2(std::cos(m_yaw), 0.0f, -std::sin(m_yaw));
    const glm::vec3 v3 = fwd2 * vf + right2 * vs;
    m_vel = glm::vec2(v3.x, v3.z);
    m_forwardSpeed = vf;

    // ---- the height: a fixed altitude; the ground under and ahead only sets the lowest it may be ----
    const float lowest = ahead + s.minHeight + keelDepth;
    const float climb = input.piloted ? glm::clamp(input.climb, -1.0f, 1.0f) : 0.0f;
    if (m_sailing)
        m_altitude = m_pos.y; // the magic does not hold over the sea: the lever for height does nothing
    else if (climb > 0.0f) // up from the lowest when the ground holds the ship over its altitude; it stops "Max height (m)" over the ground
        m_altitude = glm::min(glm::max(m_altitude, lowest) + climb * s.climbRate * dt,
            glm::max(m_altitude, under + keelDepth + glm::max(s.maxHeight, s.minHeight)));
    else if (climb < 0.0f) // never down past the lowest (an altitude under it would need a climb back before it shows)
        m_altitude = glm::max(m_altitude + climb * s.climbRate * dt, glm::min(m_altitude, lowest));
    m_clearance = m_pos.y - keelDepth - under;
    // Hover bob; at sea the waves move it.
    const float bob = m_sailing ? 0.0f : std::sin(m_time * glm::two_pi<float>() / glm::max(s.bobPeriod, 0.5f)) * s.bobHeight;
    float targetY = m_sailing ? waterMean + s.freeboard : glm::max(m_altitude, lowest) + bob;
    if (m_sailing && land > -1e30f) // its bow over a shore: it lifts out of the water over the DRY land
        targetY = glm::max(targetY, land + s.minHeight + keelDepth);
    // Afloat, it follows the water more firmly than it hovers.
    const float stiffness = m_sailing ? s.seaStiffness : s.verticalStiffness;
    const float damping = m_sailing ? s.seaDamping : s.verticalDamping;
    const float maxAccY = glm::max(s.maxVerticalAccel * (m_sailing ? 2.0f : 1.0f), 0.1f);
    const float accY = glm::clamp(stiffness * (targetY - m_pos.y) - damping * m_vy, -maxAccY, maxAccY);
    m_vy += accY * dt;
    glm::vec3 next = m_pos + glm::vec3(m_vel.x, m_vy, m_vel.y) * dt;
    // Under the floor the hull is pushed up, never moved (a snap is a teleport). The push is capped at what the hover can brake.
    const float floor = (m_sailing ? waterMean + s.freeboard - 1.5f : under + 0.5f + keelDepth);
    if (next.y < floor)
    {
        const float brakeable = std::sqrt(2.0f * 0.8f * maxAccY * glm::max(targetY - next.y, 0.0f));
        m_vy = glm::max(m_vy, glm::min(glm::min((floor - next.y) * 3.0f, 12.0f), glm::max(brakeable, 1.0f)));
    }

    // ---- the look: bank into the turn, pitch with the acceleration (the deck tilts with it) ----
    const float speedShare = glm::clamp(glm::abs(vf) / cap, 0.0f, 1.0f);
    const float bankTarget = glm::clamp(m_yawRate * s.bankPerTurn * speedShare, -s.maxBank, s.maxBank)
        + (m_sailing ? waveRoll : std::sin(m_time * 0.37f) * 0.3f);
    // Flying forward, the bow points along the path: up in a climb, down in a descent (faded in over the first 10 m/s).
    const float pathPitch = m_sailing || vf <= 0.0f ? 0.0f
        : glm::clamp(glm::degrees(std::atan2(m_vy, vf)) * s.climbPitch * glm::min(vf * 0.1f, 1.0f), -s.maxClimbPitch, s.maxClimbPitch);
    const float pitchTarget = glm::clamp((accForward + (m_sailing ? 0.0f : accY * 0.5f)) * s.pitchPerAccel, -s.maxPitch, s.maxPitch)
        + wavePitch + pathPitch;
    const float smooth = 1.0f - std::exp(-(m_sailing ? 3.0f : 2.0f) * dt);
    m_bank += (bankTarget - m_bank) * smooth;
    m_pitch += (pitchTarget - m_pitch) * smooth;
    const glm::quat nextRot = glm::angleAxis(m_yaw, glm::vec3(0.0f, 1.0f, 0.0f))
        * glm::angleAxis(glm::radians(m_pitch), glm::vec3(1.0f, 0.0f, 0.0f))
        * glm::angleAxis(glm::radians(m_bank), glm::vec3(0.0f, 0.0f, 1.0f));

    driveBody(next, nextRot, glm::vec3(m_vel.x, m_vy, m_vel.y), glm::radians(m_yawRate));
    disturbWater(next, m_sailing ? waterMean : centre.water);
}

// The hull in the water: each run of tiers and the keel under the water is a disturber box (Renderer::addDisturber).
// A narrower run overlaps its neighbour by 4 m so the wake has no notch where two runs meet.
void GameShip::disturbWater(const glm::vec3& deckPos, float water) const
{
    const ShipLayout& l = *m_layout;
    const float deepest = deckPos.y - l.keelDepth();
    if (!(water > deepest) || water < -1e30f)
        return;
    const glm::quat yawRot = glm::angleAxis(m_yaw, glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::vec3 velocity(m_vel.x, m_vy, m_vel.y);
    const auto add = [&](float halfX, float za, float zb, float bottom)
    {
        if (deckPos.y + bottom >= water)
            return;
        Globals::rendererVK.addDisturber(RendererVKLayout::Disturber{
            .centre = deckPos + yawRot * glm::vec3(l.centreX(), 0.5f * bottom, 0.5f * (za + zb)), .yaw = m_yaw,
            .halfExtents = glm::vec3(halfX, -0.5f * bottom, 0.5f * (zb - za)), .cornerRadius = 0.5f, .velocity = velocity,
            .waterSurface = water, .air = 0.0f, .press = 1.0f });
    };
    constexpr float c_overlap = 4.0f;
    const float z0 = l.bowZ();
    forEachHullRun(l, [&](int tier, int i, int j, int w)
    {
        const float za = z0 + (float)i * c_tile - (tierWidth(l, tier, i - 1) > w ? c_overlap : 0.0f);
        const float zb = z0 + (float)(j + 1) * c_tile + (tierWidth(l, tier, j + 1) > w ? c_overlap : 0.0f);
        add((float)w, za, zb, tierBottom(l, tier));
    });
    if (l.hasKeel())
        add(1.0f, z0 + (float)l.keelBow * c_tile, z0 + (float)l.keelStern * c_tile, -l.keelDepth());
}

// Landing: a far site is reached at the cruise height first, then the set-down. The deck levels and the yaw turns on the way.
void GameShip::tickGrounded(float dt, const GroundFn& ground)
{
    const float targetYaw = m_yaw + std::remainder(yawOfQuarterTurns(m_landTurns) - m_yaw, glm::two_pi<float>());
    glm::vec3 next = m_landPos;
    float nextYaw = targetYaw;
    constexpr float c_maxTurn = 0.5f; // rad/s
    const glm::vec2 gap(m_landPos.x - m_pos.x, m_landPos.z - m_pos.z);
    const float distance = glm::length(gap);
    if (m_land == ELand::Settling && distance > 2.0f)
    {
        constexpr float c_travelSpeed = 20.0f; // m/s; slower over the last stretch
        const glm::vec2 dir = gap / distance;
        const float speed = glm::min(c_travelSpeed, 1.0f + distance * 0.6f);
        const glm::vec2 stepXZ = dir * glm::min(speed * dt, distance);
        const float clearance = m_layout->keelDepth() + glm::max(Globals::settings.game.ship.minHeight, 2.0f) + 2.0f;
        const float under = ground(m_pos.x, m_pos.z, m_landPos.y);
        const float ahead = ground(m_pos.x + dir.x * 25.0f, m_pos.z + dir.y * 25.0f, m_landPos.y);
        m_travelY = glm::max(m_travelY, glm::max(under, ahead) + clearance);
        const float dy = glm::clamp(m_travelY - m_pos.y, -4.0f * dt, 6.0f * dt);
        next = m_pos + glm::vec3(stepXZ.x, dy, stepXZ.y);
        const float k = 1.0f - std::exp(-2.0f * dt);
        nextYaw = m_yaw + glm::clamp((targetYaw - m_yaw) * k, -c_maxTurn * dt, c_maxTurn * dt);
        m_pitch *= 1.0f - k;
        m_bank *= 1.0f - k;
    }
    else if (m_land == ELand::Settling)
    {
        constexpr float c_rate = 1.5f;      // 1/s
        constexpr float c_maxSpeed = 10.0f; // m/s
        constexpr float c_minSpeed = 1.5f;  // m/s; no slow tail
        constexpr float c_minTurn = 0.15f;
        const float k = 1.0f - std::exp(-c_rate * dt);
        const glm::vec3 gap3 = m_landPos - m_pos;
        const float gapLen = glm::length(gap3);
        const float stepLen = glm::min(glm::clamp(gapLen * k, c_minSpeed * dt, c_maxSpeed * dt), gapLen);
        next = gapLen > 1e-6f ? m_pos + gap3 * (stepLen / gapLen) : m_landPos;
        const float yawGap = targetYaw - m_yaw;
        const float yawStep = glm::min(glm::clamp(glm::abs(yawGap) * k, c_minTurn * dt, c_maxTurn * dt), glm::abs(yawGap));
        nextYaw = m_yaw + (yawGap < 0.0f ? -yawStep : yawStep);
        m_pitch *= 1.0f - k;
        m_bank *= 1.0f - k;
        if (glm::length(m_landPos - next) < 0.03f && glm::abs(targetYaw - nextYaw) < 0.002f)
        {
            next = m_landPos;
            nextYaw = targetYaw;
            m_land = ELand::Landed;
        }
    }
    if (m_land == ELand::Landed)
        m_pitch = m_bank = 0.0f;
    const float yawRate = (nextYaw - m_yaw) / dt;
    const glm::vec3 velocity = (next - m_pos) / dt;
    m_yaw = m_land == ELand::Landed ? yawOfQuarterTurns(m_landTurns) : nextYaw;
    m_vel = glm::vec2(0.0f);
    m_vy = m_yawRate = m_forwardSpeed = 0.0f;
    const glm::quat nextRot = glm::angleAxis(m_yaw, glm::vec3(0.0f, 1.0f, 0.0f))
        * glm::angleAxis(glm::radians(m_pitch), glm::vec3(1.0f, 0.0f, 0.0f))
        * glm::angleAxis(glm::radians(m_bank), glm::vec3(0.0f, 0.0f, 1.0f));
    driveBody(next, nextRot, m_land == ELand::Landed ? glm::vec3(0.0f) : velocity, m_land == ELand::Landed ? 0.0f : yawRate);
}

void GameShip::driveBody(const glm::vec3& next, const glm::quat& nextRot, const glm::vec3& velocity, float yawRate)
{
    // Body velocity is the ship's own state, plus a capped pull onto the pose. Not the gap over one frame: physics steps
    // can span several frames, so that velocity overshoots and the collider swings ever faster.
    if (m_body.isValid())
    {
        constexpr float c_poseGain = 4.0f;     // 1/s
        constexpr float c_maxPull = 4.0f;      // m/s
        constexpr float c_snap = 8.0f;         // m: a body this far off is put there (a hitch, a load) - never in plain flight
        const glm::vec3 bodyPos = m_body.getPosition();
        const glm::quat bodyRot = m_body.getRotation();
        const glm::vec3 error = next - bodyPos;
        if (glm::length(error) > c_snap)
            Globals::physics.teleportBody(m_body, next, nextRot);
        glm::vec3 pull = error * c_poseGain;
        if (const float len = glm::length(pull); len > c_maxPull)
            pull *= c_maxPull / len;
        m_linear = velocity + pull;
        glm::quat delta = nextRot * glm::conjugate(bodyRot);
        if (delta.w < 0.0f)
            delta = -delta;
        const float angle = 2.0f * std::acos(glm::clamp(delta.w, -1.0f, 1.0f));
        const float sinHalf = std::sqrt(glm::max(1.0f - delta.w * delta.w, 0.0f));
        const glm::vec3 turnPull = sinHalf > 1e-5f ? glm::vec3(delta.x, delta.y, delta.z) / sinHalf * (glm::min(angle, 0.5f) * c_poseGain)
            : glm::vec3(0.0f);
        m_spin = glm::vec3(0.0f, yawRate, 0.0f) + turnPull;
        m_body.setLinearVelocity(m_linear);
        m_body.setAngularVelocity(m_spin);
    }
    m_pos = next;
    m_rot = nextRot;
    m_entity->pos = m_pos;
    m_entity->rot = m_rot;
}
