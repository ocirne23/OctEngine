#version 450

#extension GL_EXT_nonuniform_qualifier : enable

#include "shared.inc.glsl"

// THE SUN SHADOW CASTERS' fragment shader for the depth-only pipelines (shadow_depth.vs.glsl, tree_shadow_far.vs.glsl):
// it discards the holes of alpha-masked materials (foliage, cutouts, the far trees' billboards). The cull resolved the
// mask: in_alphaTexIdx 0xFFFF = opaque (no test). No gl_FragDepth write: a per-leaf baked depth cost ~15 % of the shadow
// draw. The casters that write their depth are tree_shadow_depth.fs.glsl's.
#define SHADOW_ALPHA_CUTOFF 0.5

layout (binding = 7) uniform sampler2D u_textures[];

layout (location = 0) in vec2 in_uv;
layout (location = 1) in flat uint in_alphaTexIdx;

void main()
{
	if (in_alphaTexIdx != 0xFFFFu && texture(u_textures[nonuniformEXT(in_alphaTexIdx)], in_uv).a < SHADOW_ALPHA_CUTOFF)
		discard;
}
