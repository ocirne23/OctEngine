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

// THE FAR TREES' SHADOW BILLBOARDS (ShadowMapGraphicsPipeline's far pipeline): a far ring tree's record (TreeVoxelFarPipeline
// FAR_SHADOW, tree_voxel_far.cs.glsl) instance-rate. A FLAT card (shadow_depth.fs.glsl: the alpha test only): a crown's depth
// is far below what a far cascade resolves. The trunk's wind bend as every tree caster's.
layout (location = 5) in vec4 inst_posScale;
layout (location = 6) in uvec4 inst_data; // the yaw (float bits), the alpha-mask texture | the cascade mask << 16, the trunk-bend scale (float bits), bucket | index

void main()
{
    out_uv = vec2(0.0);
    out_alphaTexIdx = inst_data.y & 0xFFFFu;
    if (!shadowCasterInView((inst_data.y >> 16) & CASTER_CASCADES))
        return;

    const float halfYaw = 0.5 * uintBitsToFloat(inst_data.x);
    const vec4 quat = vec4(0.0, sin(halfYaw), 0.0, cos(halfYaw)); // about up
    const vec3 localPos = shadowMeshVertex(uint(gl_VertexIndex));
    const vec3 worldPos = quat_transform(localPos * inst_posScale.w, quat) + inst_posScale.xyz
                        + treeWindTrunkOffset(localPos, inst_posScale.xyz, inst_posScale.w, uintBitsToFloat(inst_data.z));
    gl_Position = shadowCascadeMatrix() * vec4(worldPos, 1.0);
}
