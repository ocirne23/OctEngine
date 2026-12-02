#version 450

// Smoke apply: a fullscreen pass in the scene-colour render pass, AFTER the cloud / fog apply. Upsamples the half-res
// accumulated smoke (cloud_upsample.inc.glsl) and blends (srcColor = ONE, dstColor = SRC_ALPHA): out = inScatter + scene *
// transmittance. Alpha is not written (the scene colour's alpha is TAA's ocean flag).
// The scene below already holds the fog and the clouds, so the smoke takes the fog IN FRONT OF IT itself, as a particle
// does (vol_fog.inc.glsl volFogTo, at the smoke's weighted distance): the target is fog over (smoke over background).
// The cost: a cloud or a far-tree layer in front of the smoke is drawn under it.

#include "shared.inc.glsl"
#include "cloud_upsample.inc.glsl"
#include "vol_fog.inc.glsl"

layout (location = 0) in vec2 v_uv;
layout (binding = 1) uniform sampler2D u_depth;
layout (binding = 2) uniform sampler2D u_smokeColor;
layout (binding = 3) uniform sampler2D u_smokeDepth;
layout (binding = 4) uniform sampler3D u_fogIntegrated;
layout (binding = 5) uniform sampler3D u_fogAerial;

layout (location = 0) out vec4 out_color;

layout (push_constant) uniform ViewPC { uint u_viewIndex; };

void main()
{
    g_viewIndex = int(u_viewIndex);
    const float depth = texelFetch(u_depth, ivec2(gl_FragCoord.xy), 0).r;
    const vec2 uvJ = v_uv - taaJitterUv(u_taaJitter.xy);
    const float logScene = depth > 0.0 ? log2(max(length(viewRelFromDepth(uvJ, depth)), 1.0)) : 1e30;

    float logSmokeDist;
    const vec4 smoke = cloudUpsample(u_smokeColor, u_smokeDepth, gl_FragCoord.xy, logScene, logSmokeDist);
    if (smoke.a > 0.9995)
        discard;

    const vec3 dir = normalize(viewRelFromDepth(uvJ, 1.0));
    const vec4 fog = volFogTo(u_fogIntegrated, u_fogAerial, u_viewPos + dir * exp2(logSmokeDist));
    out_color = vec4(smoke.rgb * fog.a + fog.rgb * (1.0 - smoke.a), smoke.a);
}
