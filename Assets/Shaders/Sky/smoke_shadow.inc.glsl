// The smoke's sun shadow: THE SUN OPTICAL-DEPTH VOLUME lookup (SmokePipeline, written by smoke_shadow.cs.glsl every frame
// the smoke shadows are active). Requires ubo.inc.glsl. The includer defines SMOKE_SHADOW_BINDING (a sampler3D, R16F).
//
// Two cascades around the camera, each a box in SUN SPACE (x, y across the light, z = away from the sun), stacked along
// the image's z: cascade c is the slices [c x SMOKE_SHADOW_SLICES, (c + 1) x SMOKE_SHADOW_SLICES). A texel holds the
// optical depth of all smoke volumes between the box's sun-side face and the texel's centre, so the transmittance of
// the sun at a point is exp(-texel): one fetch for a surface, for a point in the smoke and for a point in clear air.
// THE LOOKUP IS THREE PLANES per cascade over a point p relative to the CENTRE view's camera (RendererState::
// buildUboSmoke): u_smoke_shadowU / V / W, uvw = dot(p, xyz) + w, each 0..1 over the box.
// The near cascade fades to the far one over the outer SMOKE_SHADOW_FADE of its box; outside the far one: no shadow.
// A point reads ONE cascade's box only, so smoke that lies sunward of the near box (in the far box alone) does not
// shadow a point inside the near box's core.

#ifndef SMOKE_SHADOW_INC_GLSL
#define SMOKE_SHADOW_INC_GLSL

layout (binding = SMOKE_SHADOW_BINDING) uniform sampler3D u_smokeShadow;

const float SMOKE_SHADOW_SLICES = 64.0; // SmokePipeline::SHADOW_SLICES
const float SMOKE_SHADOW_FADE = 0.1;

// The optical depth in cascade c at camera-relative p, and how far inside the box p lies: 0 at a face (or outside), 1
// at SMOKE_SHADOW_FADE inside every face.
float smokeShadowCascade(int c, vec3 rel, out float weight)
{
    const vec3 uvw = vec3(dot(rel, u_smoke_shadowU[c].xyz) + u_smoke_shadowU[c].w,
                          dot(rel, u_smoke_shadowV[c].xyz) + u_smoke_shadowV[c].w,
                          dot(rel, u_smoke_shadowW[c].xyz) + u_smoke_shadowW[c].w);
    const vec3 edge = min(uvw, 1.0 - uvw);
    weight = clamp(min(min(edge.x, edge.y), edge.z) * (1.0 / SMOKE_SHADOW_FADE), 0.0, 1.0);
    if (weight <= 0.0)
        return 0.0;
    // The cascade's own slices: half a texel inside, so the filter never reads the other cascade.
    const float w = (float(c) + clamp(uvw.z, 0.5 / SMOKE_SHADOW_SLICES, 1.0 - 0.5 / SMOKE_SHADOW_SLICES)) * 0.5;
    return textureLod(u_smokeShadow, vec3(uvw.xy, w), 0.0).r;
}

// The smoke's optical depth between worldPos and the sun (0 while the smoke shadows are off).
float smokeSunOpticalDepth(vec3 worldPos)
{
    if (u_smoke_shadowActive < 0.5)
        return 0.0;
    const vec3 rel = worldPos - u_views_viewPos[VIEW_CENTER].xyz;
    float nearWeight;
    const float nearOd = smokeShadowCascade(0, rel, nearWeight);
    if (nearWeight >= 1.0)
        return nearOd;
    float farWeight;
    const float farOd = smokeShadowCascade(1, rel, farWeight);
    return mix(farOd * farWeight, nearOd, nearWeight);
}

float smokeSunTransmittance(vec3 worldPos)
{
    return exp(-smokeSunOpticalDepth(worldPos));
}

#endif
