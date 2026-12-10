#version 450

#extension GL_EXT_shader_explicit_arithmetic_types : enable
#extension GL_EXT_shader_16bit_storage : enable
#extension GL_ARB_separate_shader_objects : enable
#extension GL_ARB_shading_language_420pack : enable
#extension GL_EXT_multiview : require

#include "shared.inc.glsl"
#include "mesh_vertex.inc.glsl"
#include "tree_wind.inc.glsl"
#include "shadow_caster.inc.glsl"

// THE PLAIN SHADOW CASTERS (shadow_caster.inc.glsl): every caster but the trees' billboards and voxel casters - the
// meshes, the terrain nodes, and the meshes of a tree with no shadow billboard (`Billboard Distance 0`). Depth only.
layout (binding = 1, std430) readonly buffer InMeshInstances { ShadowCaster in_instances[]; };
// This pipeline draws both vertex formats, so the vertices are not attributes: a second block on the mega-buffer.
layout (binding = 2, std430) readonly buffer InTerrainVertices { TerrainVertex in_terrainVertices[]; };

void main()
{
    const ShadowCaster inst = in_instances[gl_InstanceIndex]; // the shadow cull writes it at its draw slot
    out_uv = vec2(0.0);
    out_alphaTexIdx = inst.packed >> 16;
    if (!shadowCasterInView(inst.packed & CASTER_CASCADES))
        return;

    const uint vertexIdx = uint(gl_VertexIndex);
    vec3 localPos;
    if ((inst.packed & (CASTER_TREE | CASTER_TERRAIN)) == CASTER_TERRAIN)
    {
        const vec2 localXZ = terrainVertexXZ(in_terrainVertices[vertexIdx].data, terrainVertexLod(in_terrainVertices[vertexIdx].normalLod), u_terrain_stitchBands.w);
        localPos = vec3(localXZ.x, in_terrainVertices[vertexIdx].y, localXZ.y);
    }
    else
        localPos = shadowMeshVertex(vertexIdx);

    vec3 worldPos = quat_transform(localPos * inst.posScale.w, inst.quat) + inst.posScale.xyz;
    // A tree: the wind's TRUNK bend only (no payload attribute in this pass) - the same bend the main pass gives every
    // representation.
    if ((inst.packed & CASTER_TREE) != 0u)
        worldPos += treeWindTrunkOffset(localPos, inst.posScale.xyz, inst.posScale.w, shadowCasterWindTrunk(inst.packed));
    gl_Position = shadowCascadeMatrix() * vec4(worldPos, 1.0);
}
