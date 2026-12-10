#version 450

#extension GL_EXT_shader_explicit_arithmetic_types : enable
#extension GL_EXT_shader_16bit_storage : enable
#extension GL_ARB_separate_shader_objects : enable
#extension GL_ARB_shading_language_420pack : enable
#extension GL_EXT_multiview : require

#include "shared.inc.glsl"
#include "mesh_vertex.inc.glsl"
#include "tree_wind.inc.glsl"
#include "tree_voxel_box.inc.glsl" // the trunk's bend as a shear
#include "shadow_caster.inc.glsl"

// THE TREE SHADOW CASTERS THAT WRITE THEIR DEPTH (ShadowMapGraphicsPipeline's depth-caster pipeline; the shadow cull's
// second list), two kinds - every caster here is a tree (it sways):
//   the near trees' SHADOW BILLBOARDS (always)                    billboardCaster
//   their VOXEL casters ("Trees/Voxel shadows", in place of them)  voxelCaster
// tree_shadow_depth.fs.glsl writes the depth of each.
layout (binding = 1, std430) readonly buffer InMeshInstances { ShadowCaster in_instances[]; };

// Shared by the two kinds, read as each kind's; a billboard sets out_voxelStepLod.x < 0.
layout (location = 2) out vec3 out_voxelGrid;         // voxel: the point of this pixel's light ray on the rectangle, in grid space
                                                      // billboard: per axis the way along the sun out of the tree's box (m)
layout (location = 3) out flat vec3 out_voxelDirG;    // voxel: grid units per metre along the light's travel, no zero component
layout (location = 4) out flat vec2 out_voxelStepLod; // voxel: x = the cube root of the box's volume (world metres), y = log2(the
                                                      // cascade's texel / x) + "Voxel shadow LOD bias". billboard: (-1, 0)
layout (location = 5) out flat vec2 out_voxelDepth;   // voxel: x = depth per metre along the light, y = the coverage that casts
                                                      // billboard: x = the depth of its whole range along the light, y = depth per metre

// The cascade's depth per metre along the light's travel (from the sun into the scene).
float lightDepthPerMetre(mat4 m)
{
    return (m * vec4(-u_sunDirection.xyz, 0.0)).z;
}

// THE SHADOW BILLBOARD: a flat card whose mask holds, in its green, how far the tree's surface stands off the card
// (Procedural bakeBillboardMask: 0..1 of the card's DEPTH RANGE, the length of its vertex normal). The card is drawn its
// whole range toward the sun (main: cardRange), and the FS pushes each fragment back by what its texel lacks - so the
// caster's depth is the tree's sun side, exact with the sun along the card's normal. The range is weighted by |N.L|: a card
// the sun grazes covers little, and its depth along its own normal says nothing along the light (unweighted, the grazed
// card's lift passed a round crown's surface by 40 % of its radius - and the nearest of the three cards wins).
float billboardRange(uint vertexIdx, ShadowCaster inst)
{
    return abs(dot(quat_transform(in_vertices[vertexIdx].normalV.xyz, inst.quat), u_sunDirection.xyz)) * inst.posScale.w;
}

void billboardCaster(uint vertexIdx, ShadowCaster inst, vec3 localPos, float cardRange, mat4 m)
{
    // THE TREE'S BOX about its trunk axis, from the card itself (Procedural billboardMesh): its tangent = the half extents;
    // its top = a vertical card's upper edge (u 1), and the horizontal card's height + its depth range.
    const vec3 cardN = in_vertices[vertexIdx].normalV.xyz;
    const vec3 radii = in_vertices[vertexIdx].tangent.xyz;
    const float range = length(cardN);
    const float boxTop = abs(cardN.y) > 0.5 * range ? localPos.y + range
                                                     : localPos.y + (1.0 - in_vertices[vertexIdx].positionU.w) * 2.0 * radii.y;
    const vec3 fromCentre = localPos - vec3(0.0, boxTop - radii.y, 0.0);
    // Per axis the way along the sun to the box face it leaves through (m): linear over the card, so the FS takes their
    // minimum - the lift never passes the box, where the tree's own leaves look the cascades up
    // (instanced_indirect_tree.fs.glsl).
    const vec3 sunO = quat_transform(u_sunDirection.xyz, vec4(-inst.quat.xyz, inst.quat.w));
    out_voxelGrid = (radii - fromCentre * sign(sunO)) / max(abs(sunO), vec3(1e-6)) * inst.posScale.w;
    out_voxelDirG = vec3(1.0);
    out_voxelStepLod = vec2(-1.0, 0.0);
    const float depthPerMetre = lightDepthPerMetre(m);
    out_voxelDepth = vec2(depthPerMetre * cardRange, depthPerMetre);
}

// THE VOXEL CASTER: NO BOX IS DRAWN. The shadow cull hands this shader the box mesh's first quad (its four bottom corners:
// its normal = the corner's grid coordinate, its tangent = the box size), and it places them on the RECTANGLE around the
// whole box in the cascade's clip space, at the box's depth nearest to the light: 2 triangles a tree. A cascade is
// orthographic - every pixel's light ray has the tree's ONE direction, and the ray's point on the rectangle is linear over
// it - so the FS gets that point in grid space, intersects the ray with the box and marches along the light. The alpha
// index is the grid's opacity atlas (its header names the brick index: tree_voxel.inc.glsl).
// THE TRUNK'S BEND is ONE SHEAR PER TREE, about a fixed height (tree_voxel_box.inc.glsl treeVoxelBoxShear): a shear is
// affine, so the sheared box is drawn exactly and the ray is sheared back here, at no cost per pixel. Off the mesh's own
// bend by trunk x (the height from the pivot / ref)^2: a quarter of the top's bend at the base and at the top.
// The box's sides are > 0 (Procedural billboardBox), and so is a tree's scale: no clamp.
void voxelCaster(uint vertexIdx, ShadowCaster inst, vec3 localPos, vec2 trunk, mat4 m)
{
    const vec3 grid = in_vertices[vertexIdx].normalV.xyz;
    const vec3 boxSize = in_vertices[vertexIdx].tangent.xyz;
    const vec3 boxMin = localPos - grid * boxSize;
    const float scale = inst.posScale.w;
    const vec3 worldSize = boxSize * scale;
    const vec3 trunkWorld = vec3(trunk.x, 0.0, trunk.y);
    // x = at the tree's base, y = per metre of height: a point at the height h stands trunk x (x + y h) to the side.
    const vec2 shear = treeVoxelBoxShear(0.5 * max(boxMin.y + boxSize.y, 0.0) * scale, 0.0);
    // THE SHEARED BOX IN THE CASCADE'S CLIP SPACE: its minimum corner and its three edges (all of it is affine: no loop over
    // the corners, and the clip-space edges ARE the map from the grid to clip space).
    vec3 base = quat_transform(boxMin * scale, inst.quat); // from the tree's origin (world)
    base += trunkWorld * (shear.x + shear.y * base.y);
    mat3 edges = mat3(quat_transform(vec3(worldSize.x, 0.0, 0.0), inst.quat), quat_transform(vec3(0.0, worldSize.y, 0.0), inst.quat),
        quat_transform(vec3(0.0, 0.0, worldSize.z), inst.quat));
    edges[0] += trunkWorld * (shear.y * edges[0].y);
    edges[1] += trunkWorld * (shear.y * edges[1].y);
    edges[2] += trunkWorld * (shear.y * edges[2].y);
    const mat3 clipEdges = mat3(m) * edges;
    const vec3 clipBase = (m * vec4(base + inst.posScale.xyz, 1.0)).xyz;
    const vec3 clipMin = clipBase + min(clipEdges[0], vec3(0.0)) + min(clipEdges[1], vec3(0.0)) + min(clipEdges[2], vec3(0.0));
    const vec2 clipMax = clipBase.xy + max(clipEdges[0].xy, vec2(0.0)) + max(clipEdges[1].xy, vec2(0.0)) + max(clipEdges[2].xy, vec2(0.0));
    // The corner's grid x / z = its corner of the rectangle. Standard Z: the nearest depth is the smallest, and never in
    // front of the cascade's near plane (the whole rectangle would be clipped; the ray then starts inside the box).
    const vec3 clipRect = vec3(mix(clipMin.xy, clipMax, grid.xz), max(clipMin.z, 0.0));
    gl_Position = vec4(clipRect, 1.0);
    // THE RECTANGLE'S POINT IN THE GRID: its clip offset from the box's corner, in the clip-space edges. The light travels
    // along clip z alone (an orthographic cascade): its direction in the grid is the z column, per metre.
    const mat3 clipToGrid = inverse(clipEdges);
    out_voxelGrid = clipToGrid * (clipRect - clipBase);
    const float depthPerMetre = lightDepthPerMetre(m);
    const vec3 dirG = clipToGrid[2] * depthPerMetre;
    out_voxelDirG = mix(vec3(1e-6), dirG, greaterThan(abs(dirG), vec3(1e-6))); // the slab test and the empty bricks' jump divide by it
    // The cascade's texel in metres: its ortho x row maps world to clip -1..1 over the map's resolution.
    const float texel = 2.0 * u_shadow_invResolution / length(vec3(m[0][0], m[1][0], m[2][0]));
    const float cubeRoot = pow(worldSize.x * worldSize.y * worldSize.z, 1.0 / 3.0);
    out_voxelStepLod = vec2(cubeRoot, log2(texel / cubeRoot) + u_foliage_voxelShadowLodBias);
    out_voxelDepth = vec2(depthPerMetre, u_foliage_voxelShadowCoverage);
}

void main()
{
    const ShadowCaster inst = in_instances[gl_InstanceIndex]; // the shadow cull writes it at its draw slot
    out_uv = vec2(0.0);
    out_alphaTexIdx = inst.packed >> 16;
    if (!shadowCasterInView(inst.packed & CASTER_CASCADES))
        return;

    const uint vertexIdx = uint(gl_VertexIndex);
    const vec3 localPos = shadowMeshVertex(vertexIdx);
    // The wind's TRUNK bend, the same the main pass gives every representation. The trunk vector (world XZ) is taken once:
    // the voxel caster's shear needs it too.
    const vec2 trunk = treeWindTrunkOfTree(inst.posScale.xyz, shadowCasterWindTrunk(inst.packed));
    vec3 worldPos = quat_transform(localPos * inst.posScale.w, inst.quat) + inst.posScale.xyz
                  + treeWindTrunkBend(trunk, localPos.y, inst.posScale.w);
    // "Trees/Voxel shadows" OFF (a constant while its tweak row is locked): every caster of this list is a billboard, and
    // the voxel caster's rectangle compiles out.
    const bool billboard = u_foliage_voxelShadows < 0.5 || (inst.packed & CASTER_BILLBOARD) != 0u;
    float cardRange = 0.0;
    if (billboard)
    {
        cardRange = billboardRange(vertexIdx, inst);
        worldPos += u_sunDirection.xyz * cardRange; // out to its depth range (m along the light), where its mask's depth is 1
    }

    const mat4 m = shadowCascadeMatrix();
    gl_Position = m * vec4(worldPos, 1.0);
    if (billboard)
        billboardCaster(vertexIdx, inst, localPos, cardRange, m);
    else
        voxelCaster(vertexIdx, inst, localPos, trunk, m); // overwrites gl_Position: the rectangle
}
