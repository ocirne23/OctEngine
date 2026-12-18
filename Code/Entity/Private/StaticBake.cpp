module Entity;

import Core;
import Core.glm;
import Core.Log;
import Core.Transform;
import File;
import RendererVK;
import :Entity;
import :Component;
import :WorldState;

// THE STATIC BAKE (Docs/Context/Entity/StaticBake.md): a `Static true` entity draws its own Render and every foldable descendant
// as ONE mesh with ONE palette material. The folded children stay in the template (the editor and the writers see them) and are
// marked baked: the spawn skips them.

namespace
{
    constexpr uint16 c_foldableBits = uint16((1 << EComponentID_Scene) | (1 << EComponentID_Render));

    glm::mat4 toMatrix(const Transform& t)
    {
        return glm::translate(glm::mat4(1.0f), t.pos) * glm::mat4_cast(t.quat) * glm::scale(glm::mat4(1.0f), glm::vec3(t.scale));
    }

    uint32 paletteKey(const glm::vec3& color) // RGB8, as the solid-colour tint quantizes it
    {
        const glm::vec3 c = glm::clamp(color, 0.0f, 1.0f);
        return uint32(c.x * 255.0f + 0.5f) | (uint32(c.y * 255.0f + 0.5f) << 8) | (uint32(c.z * 255.0f + 0.5f) << 16);
    }

    struct Piece
    {
        const RenderComponent::SpawnInfo* render;
        Transform toStatic; // the piece's Render placement in the static entity's space
    };
}

oc::shared_ptr<StaticBake> WorldState::buildStaticBake(const oc::string& ownerName, const RenderComponent::SpawnInfo* own,
    SceneComponent::SpawnInfo* scene, oc::span<const AssetNode* const> childSources)
{
    // A plain, lit, solid-colour static mesh whose geometry the CPU copy has.
    const auto renderFolds = [&](const RenderComponent::SpawnInfo& r)
    {
        return r.container && !r.skinned && !r.bake && r.color.x >= 0.0f && r.emissive <= 0.0f
            && r.container->drawsOnlyOn(r.nodeIdx, RendererVKLayout::EPipelineIndex::LitOpaque) && ensureCollisionSource(r.containerName);
    };
    // A child folds when its whole subtree is Scene / Render pieces that fold, none of them disabled, Static, Mover or Global.
    const auto childFolds = [&](const auto& self, const SceneComponent::SpawnInfo::ChildSpawnInfo& child) -> bool
    {
        if (!child.tmpl || !child.enabled)
            return false;
        const EntitySpawnTemplate& t = *child.tmpl;
        if (!t.enabled || t.isStatic || t.mover || t.global || (t.archetype.typeBits & ~c_foldableBits) != 0)
            return false;
        if (const RenderComponent::SpawnInfo* r = getTemplateSpawnInfo<RenderComponent>(t); r && !renderFolds(*r))
            return false;
        if (const SceneComponent::SpawnInfo* s = getTemplateSpawnInfo<SceneComponent>(t))
            for (const SceneComponent::SpawnInfo::ChildSpawnInfo& grandChild : s->children)
                if (!self(self, grandChild))
                    return false;
        return true;
    };
    const auto gather = [&](const auto& self, const EntitySpawnTemplate& t, const Transform& toStatic, oc::vector<Piece>& out) -> void
    {
        if (const RenderComponent::SpawnInfo* r = getTemplateSpawnInfo<RenderComponent>(t))
            out.push_back({ r, composeTransform(toStatic, r->localTransform) });
        if (const SceneComponent::SpawnInfo* s = getTemplateSpawnInfo<SceneComponent>(t))
            for (const SceneComponent::SpawnInfo::ChildSpawnInfo& child : s->children)
                self(self, *child.tmpl, composeTransform(toStatic, child.localTransform), out);
    };

    oc::vector<Piece> pieces;
    if (own)
    {
        if (!renderFolds(*own))
        {
            Log::warning("Static: '" + ownerName + "' has a Render that cannot be baked (it needs a lit, solid-colour, static mesh): not baked");
            return nullptr;
        }
        pieces.push_back({ own, own->localTransform });
    }
    oc::vector<size_t> folded;
    if (scene)
        for (size_t i = 0; i < scene->children.size(); ++i)
            if (childFolds(childFolds, scene->children[i]))
            {
                folded.push_back(i);
                gather(gather, *scene->children[i].tmpl, scene->children[i].localTransform, pieces);
            }
    if (pieces.size() < 2 && folded.empty())
        return nullptr; // nothing to merge: the plain spawn is as cheap

    // The palette: one texel per colour. Each piece's vertices take its texel's centre as their UV (one mip, so every reader -
    // the forward draw, the GI trace, the water reflections - gets the exact colour).
    oc::vector<uint32> palette;
    CollisionCache::RenderGeometry geometry;
    oc::vector<uint32> pieceColor; // palette index per vertex
    for (const Piece& piece : pieces)
    {
        const uint32 key = paletteKey(piece.render->color);
        uint32 index = (uint32)(oc::find(palette.begin(), palette.end(), key) - palette.begin());
        if (index == palette.size())
            palette.push_back(key);
        if (!m_collision.appendRenderGeometry(piece.render->containerName, piece.render->nodePath, toMatrix(piece.toStatic), geometry))
            Log::warning("Static: '" + ownerName + "': no geometry for " + piece.render->containerName + "/" + piece.render->nodePath);
        pieceColor.resize(geometry.positions.size(), index);
    }
    if (geometry.indices.empty())
        return nullptr;

    uint32 width = 1;
    while (width < palette.size())
        width *= 2;
    oc::vector<uint8> texels(size_t(width) * 4, 0xFF);
    for (size_t i = 0; i < palette.size(); ++i)
    {
        texels[i * 4 + 0] = uint8(palette[i] & 0xFF);
        texels[i * 4 + 1] = uint8((palette[i] >> 8) & 0xFF);
        texels[i * 4 + 2] = uint8((palette[i] >> 16) & 0xFF);
    }
    oc::vector<glm::vec3> texCoords(geometry.positions.size());
    for (size_t v = 0; v < texCoords.size(); ++v)
        texCoords[v] = glm::vec3(((float)pieceColor[v] + 0.5f) / (float)width, 0.5f, 0.0f);

    MeshGeometryDesc desc;
    desc.positions = geometry.positions.data();
    desc.normals = geometry.normals.data();
    desc.texCoords = texCoords.data();
    desc.numVertices = (uint32)geometry.positions.size();
    desc.indices = geometry.indices.data();
    desc.numIndices = (uint32)geometry.indices.size();
    desc.name = "StaticBake";
    RenderMeshData data;
    data.build(desc);

    auto bake = oc::make_shared<StaticBake>();
    bake->mesh = Globals::rendererVK.createMesh(data, "Static bake/" + ownerName);
    const oc::vector<oc::span<uint8>> mips{ oc::span<uint8>(texels.data(), texels.size()) };
    const oc::string debugName = "StaticBake/" + ownerName;
    RenderMaterial::TextureDesc textureDesc;
    textureDesc.width = width;
    textureDesc.height = 1;
    textureDesc.albedoMips = &mips;
    textureDesc.debugName = debugName.c_str();
    bake->material = RenderMaterial::createTextured(textureDesc);
    bake->pieces = (uint32)pieces.size();
    for (const size_t i : folded)
    {
        scene->children[i].baked = true;
        if (i < childSources.size() && childSources[i])
            bake->foldedSources.push_back(*childSources[i]);
    }
    return bake;
}
