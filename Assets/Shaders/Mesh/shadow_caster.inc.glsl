// THE SUN SHADOW CASTERS' VERTEX STAGE, shared by the three shadow pipelines (ShadowMapGraphicsPipeline), ONE multiview pass:
// gl_ViewIndex selects the cascade.
//   shadow_depth.vs.glsl       every caster but the two below: depth only (shadow_depth.fs.glsl tests the alpha mask)
//   tree_shadow_depth.vs.glsl  the casters that WRITE their depth: the near trees' SHADOW BILLBOARDS and their VOXEL casters
//   tree_shadow_far.vs.glsl    the far trees' shadow billboards, from their instance-rate record: flat cards
// A caster not in this view's cascade collapses to a degenerate point, discarded before rasterization.
// Requires shared.inc.glsl and mesh_vertex.inc.glsl.
#ifndef SHADOW_CASTER_INC_GLSL
#define SHADOW_CASTER_INC_GLSL

// A caster as the shadow cull writes it at its draw slot (RendererVKLayout::OutShadowMeshInstance).
struct ShadowCaster
{
    vec4 posScale;
    vec4 quat;
    uint packed; // the caster word (OutShadowMeshInstance::alphaTexIdxCascadeMask): the CASTER_* bits below
};

// THE CASTER WORD (packed by instanced_indirect_shadow.cs.glsl - keep in step): the alpha-mask texture << 16 (0xFFFF =
// opaque), then the bits below. Bits 8..14 hold a tree's trunk-bend scale x 32; on a caster that does not sway, bit 8 is
// the terrain bit.
const uint CASTER_CASCADES  = 0x0000007Fu; // the cascades it overlaps
const uint CASTER_BILLBOARD = 0x00000080u; // a tree's shadow billboard (with CASTER_TREE)
const uint CASTER_TERRAIN   = 0x00000100u; // a terrain node (TerrainVertex; without CASTER_TREE)
const uint CASTER_TREE      = 0x00008000u; // a tree: the trunk's wind bend

layout (binding = 2, std430) readonly buffer InVertices { MeshVertex in_vertices[]; };

layout (location = 0) out vec2 out_uv;
layout (location = 1) out flat uint out_alphaTexIdx; // 0xFFFF = opaque (the FS skips the mask test)

// This view's cascade among `cascades`; false = the caster is not in it, and the vertex is placed degenerate.
bool shadowCasterInView(uint cascades)
{
    if ((cascades & (1u << gl_ViewIndex)) != 0u)
        return true;
    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
    return false;
}

// The cascade's view-projection. Its bottom row's slots carry packed per-cascade scalars: restored to [0, 0, 0, 1].
mat4 shadowCascadeMatrix()
{
    mat4 m = u_cascadeViewProj[gl_ViewIndex];
    m[0][3] = 0.0; m[1][3] = 0.0; m[2][3] = 0.0; m[3][3] = 1.0;
    return m;
}

// A MeshVertex's position (mesh-local); its UV for the alpha test when the caster has a mask.
vec3 shadowMeshVertex(uint vertexIdx)
{
    const vec4 posU = in_vertices[vertexIdx].positionU;
    if (out_alphaTexIdx != 0xFFFFu)
        out_uv = vec2(posU.w, in_vertices[vertexIdx].normalV.w);
    return posU.xyz;
}

// A tree's trunk bend scale from the caster word (bits 8..14, x 32).
float shadowCasterWindTrunk(uint packed)
{
    return float((packed >> 8) & 127u) * (1.0 / 32.0);
}

#endif
