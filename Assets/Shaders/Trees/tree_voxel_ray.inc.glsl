// THE VOXEL TREES' RAY, shared by their TWO fragment shaders (Docs/Context/RendererVK/Scene.md "THE VOXEL TIER"):
// - THE MARCH (tree_voxel_march.fs.glsl; the voxel march pass, after every other opaque draw): the pixel's ray against the
//   tree's box, the march through its grid, and on a hit the depth + the HIT WORD and the hit's distance into the voxel
//   hit target. No lighting: it runs at the march's register count, and a ray that hits nothing pays for nothing else.
// - THE LIGHTING (instanced_indirect_tree_voxel.fs.glsl; one full-screen draw): per pixel that holds a hit, the same ray
//   again from the hit word, the hit's place on it from the stored distance, then the surface and the lit core - once
//   per FINAL pixel, however many trees overlap there.
// BOTH BUILD THE RAY FROM THE SAME INPUTS WITH THE SAME CODE (this file): the pixel (gl_FragCoord), and the tree - the
// near tier's instance record at its draw slot (the main cull's OutMeshInstance), a far voxel tree's record in its sorted
// list (TreeVoxelFarPipeline). No interpolated value is involved. Every value on the way is `precise` (no contraction
// that one shader's compile could take and the other's not), so the lighting finds the hit in the same voxel of the same
// brick the march stopped in; where it still does not (the hit's brick reads EMPTY), it takes a neutral surface.
// Requires shared.inc.glsl; declares bindings 1, 3 and 26 of the static mesh set.
#ifndef TREE_VOXEL_RAY_INC_GLSL
#define TREE_VOXEL_RAY_INC_GLSL

#include "tree_voxel_box.inc.glsl"
#ifndef TREE_TYPES_BINDING
#define TREE_TYPES_BINDING 3
#endif
#include "tree_type.inc.glsl"
#include "wind.inc.glsl"

// The near tier's tree: the main cull's OutMeshInstance of a tree record (64 B; `wind` / `rest` = tree_wind.inc.glsl
// treeWindPack: wind.xy = the trunk vector, rest.x = the set TYPE | the material << 16, rest.y = the trunk's delta).
struct VoxelNearTree
{
	vec4 posScale;
	vec4 quat;
	vec4 wind;
	uvec4 rest;
};
layout (binding = 1, std430) readonly buffer InVoxelNearTrees { VoxelNearTree in_voxelNearTrees[]; };
// A far voxel tree: TreeVoxelFarPipeline::InstanceGpu (32 B), in the view's sorted list.
struct VoxelFarTree
{
	vec4 posScale;
	float yaw;         // the tree turns about up
	uint typeMaterial; // the set TYPE | the material << 16
	uint wind;         // 0: a far voxel tree stands still
	uint bucketLocal;
};
layout (binding = 26, std430) readonly buffer InVoxelFarTrees { VoxelFarTree in_voxelFarTrees[]; };

// WHAT IS ONE VALUE PER TREE, read where it is used (`tree` = the hit word's low 24 bits: the index + VOXEL_HIT_FAR).
// Every pixel of a tree shares the loads; nothing is held from one use to the next.
bool voxelTreeIsFar(uint tree) { return (tree & VOXEL_HIT_FAR) != 0u; }
vec4 voxelTreePosScale(uint tree)
{
	const uint i = tree & VOXEL_HIT_INDEX_MASK;
	if (voxelTreeIsFar(tree))
		return in_voxelFarTrees[i].posScale;
	return in_voxelNearTrees[i].posScale;
}
vec4 voxelTreeQuat(uint tree) // grid (tree) axes -> world
{
	const uint i = tree & VOXEL_HIT_INDEX_MASK;
	if (voxelTreeIsFar(tree))
	{
		const float halfYaw = 0.5 * in_voxelFarTrees[i].yaw;
		return vec4(0.0, sin(halfYaw), 0.0, cos(halfYaw));
	}
	return in_voxelNearTrees[i].quat;
}
uint voxelTreeTypeMaterial(uint tree)
{
	const uint i = tree & VOXEL_HIT_INDEX_MASK;
	if (voxelTreeIsFar(tree))
		return in_voxelFarTrees[i].typeMaterial;
	return in_voxelNearTrees[i].rest.x;
}
vec2 voxelTreeTrunk(uint tree) // the trunk vector (world XZ; tree_wind.inc.glsl TreeWind::trunk)
{
	if (voxelTreeIsFar(tree))
		return vec2(0.0);
	return in_voxelNearTrees[tree & VOXEL_HIT_INDEX_MASK].wind.xy;
}

// mathutils.inc.glsl quat_transform, every product in its stated order.
vec3 voxelRotate(vec3 v, vec4 q)
{
	precise vec3 a = vec3(q.y * v.z - q.z * v.y, q.z * v.x - q.x * v.z, q.x * v.y - q.y * v.x) + q.w * v;
	precise vec3 b = vec3(q.y * a.z - q.z * a.y, q.z * a.x - q.x * a.z, q.x * a.y - q.y * a.x);
	precise vec3 r = v + 2.0 * b;
	return r;
}

// THE MARCH'S PIXEL (framebuffer coordinates): the CENTRE of the block of pixels one march covers ("Trees/Voxel march
// shading rate": u_foliage_voxelMarchBlock = 1 x 1, 2 x 1 or 2 x 2; the fragment areas are aligned to their size). Formed
// here, not taken from a coarse fragment's gl_FragCoord (whose place in its area the shader is not told): the march and the
// lighting build the SAME ray from it - every pixel of a block lights the voxel the march hit. (Each pixel's own ray at the
// shared distance stood a voxel beside it - in the air or out of the box - and the sun march and the cascades from there
// lit it at full sun: white pixels flickering around the far trees.) 1 x 1: the pixel's own centre.
vec2 voxelMarchPixel()
{
	return (floor(gl_FragCoord.xy / u_foliage_voxelMarchBlock) + 0.5) * u_foliage_voxelMarchBlock;
}

// THE VIEW DIRECTION (world, unit) through the framebuffer point `pixel` (voxelMarchPixel): camera-relative and linear in
// the NDC position (shared.inc.glsl viewRelFromDepth's numerator: the eye cancels, so it keeps its precision far from the
// world origin). The image at a pixel is the surface at the pixel less the TAA jitter.
vec3 voxelPixelDir(vec2 pixel)
{
	const vec2 uv = pixel * u_screenSize.zw - taaJitterUv(u_taaJitter.xy);
	const vec2 vpUv = (uv - u_viewportRect.xy) * u_viewportInvSize;
	const mat4 invM = u_invMvp;
	precise vec3 ray = invM[0].xyz * (vpUv.x * 2.0 - 1.0) + invM[1].xyz * (1.0 - vpUv.y * 2.0) + (invM[3].xyz - u_viewPos * invM[3].w);
	precise vec3 dir = ray * inversesqrt(dot(ray, ray));
	return dir;
}

// THE CROWN'S SWAY ("Trees/Wind/Voxel sway"; the voxel tier has no branches to bend): ONE OFFSET PER RAY, of the whole tree
// along it, from a field over the crown at the ray's PIVOT (the point where it passes nearest the tree's axis): neighbouring
// pixels' pivots lie close together, so the crown moves in pieces and its silhouette with them.
// THE PIECES ARE BRANCHES, not waves: cells of VOXEL_SWAY_CELL metres in the plane of the pivots (across the view x up),
// each its own oscillator - a random phase, rate (0.8 .. 1.2 x "Branch frequency") and sideways share - pushed downwind and
// bobbing. Blended between the four nearest cells with a SHARPENED weight: a cell moves nearly as one piece and hands over
// to the next only near its edge (a hard edge would tear the crown open there). Two plane waves over the crown read as one
// wave rolling through it. In the tree's axes (metres); windL = the wind there x voxelSwayScale; seed = the tree's.
const float VOXEL_SWAY_CELL = 1.6;
vec3 voxelSwayOffset(vec3 pivotPoint, vec3 dirL, vec2 windL, uint seed, float time)
{
	precise float angle = time * (6.2831853 * u_foliage_windBranchHz);
	precise vec2 across = vec2(-dirL.z, dirL.x) * inversesqrt(max(dirL.x * dirL.x + dirL.z * dirL.z, 1e-6));
	precise vec2 cell = vec2(dot(pivotPoint.xz, across), pivotPoint.y) * (1.0 / VOXEL_SWAY_CELL);
	precise vec2 base = floor(cell);
	precise vec2 w = smoothstep(0.25, 0.75, cell - base);
	const ivec2 b = ivec2(base);
	const vec2 side = vec2(-windL.y, windL.x);
	const float bob = 0.3 * length(windL);
	precise vec3 offset = vec3(0.0);
	for (int k = 0; k < 4; ++k)
	{
		const ivec2 o = ivec2(k & 1, k >> 1);
		const uint h = hashU(seed ^ (uint(b.x + o.x) * 0x9E3779B1u) ^ (uint(b.y + o.y) * 0x85EBCA77u));
		const float phase = float(h & 0xFFFFu) * (6.2831853 / 65536.0);
		const float rate = 0.8 + float(h >> 24) * (0.4 / 255.0);
		const float sideShare = float((h >> 16) & 0xFFu) * (1.0 / 255.0) - 0.5;
		precise float s = sin(angle * rate + phase);
		precise float weight = (o.x != 0 ? w.x : 1.0 - w.x) * (o.y != 0 ? w.y : 1.0 - w.y);
		precise vec2 push = windL * (0.5 + 0.5 * s) + side * (sideShare * s);
		offset += vec3(push.x, bob * s, push.y) * weight;
	}
	return offset;
}
// The sway's metres per m/s of wind at a pivot: "Voxel sway" x (1 + "Voxel sway gain per 100 m" x the distance / 100 m) -
// more on the far trees - x the pivot's height share (the base stands still), faded out where the sway's reach is under
// about a voxel (a rendered pixel at the distance, u_foliage_voxelLodLog2): there it would only flip voxels on and off.
float voxelSwayScale(float toAxis, float pivot, float topHeight, float windSpeed)
{
	const float voxel = max(toAxis, 1.0) * exp2(u_foliage_voxelLodLog2);
	const float perSpeed = u_foliage_windVoxelSway * (1.0 + u_foliage_windVoxelSwayFar * toAxis);
	return perSpeed * (pivot / max(topHeight, 1e-3)) * smoothstep(0.5, 2.0, perSpeed * windSpeed / voxel);
}
// THE RAY'S PIVOT: the distance along it to where it passes nearest the tree's axis (ahead of the camera only), and the
// height there over the tree's base, inside the tree. A ray straight down the axis takes the camera's height.
void voxelRayPivot(vec3 camL, vec3 dirL, float topHeight, out float toAxis, out float pivot)
{
	precise float along = max(-(camL.x * dirL.x + camL.z * dirL.z) / max(dirL.x * dirL.x + dirL.z * dirL.z, 1e-6), 0.0);
	precise float height = clamp(camL.y + dirL.y * along, 0.0, topHeight);
	toAxis = along;
	pivot = height;
}
// The sway's offset in the tree's axes for the ray dirL (camL = the camera there) at `time`.
// windW = the wind at the tree, + "Voxel idle sway" along the mean wind's direction: between the gusts the crown still
// moves (the wind alone left the sway under a voxel there, faded out).
vec3 voxelRaySway(vec3 camL, vec3 dirL, float toAxis, float pivot, float topHeight, vec4 toLocal, vec2 gustW, uint seed, float time)
{
	const vec2 windW = gustW + u_weather_windDirection * u_foliage_windVoxelIdle;
	precise vec2 windL = voxelRotate(vec3(windW.x, 0.0, windW.y), toLocal).xz
		* voxelSwayScale(toAxis, pivot, topHeight, length(windW));
	precise vec3 pivotPoint = vec3(camL.x + dirL.x * toAxis, pivot, camL.z + dirL.z * toAxis);
	return voxelSwayOffset(pivotPoint, dirL, windL, seed, time);
}

// THE PIXEL'S RAY THROUGH THE TREE'S GRID: camG = the camera in grid space, dirG = the ray's direction in grid units per
// metre (no zero component: the empty bricks' jump divides by it), tNear / tFar = the distances from the camera (metres)
// at which it enters and leaves the box (tNear 0: the camera stands inside). False = the ray misses the box: a pixel of
// the rectangle beside it. dirW = voxelPixelDir(voxelMarchPixel()). The march runs from the CAMERA along it (its t starts at tNear).
// THE TRUNK'S BEND (the near tier) is a shear of the ray (tree_voxel_box.inc.glsl treeVoxelBoxShear) about THE HEIGHT AT
// WHICH THE RAY PASSES THE TREE'S AXIS - where the crown it will hit stands - found from the ray alone (two dot
// products), so there is ONE slab test, of the sheared ray against the box. The bend is exact at that height and off by
// trunk x (the height from it / ref)² elsewhere along the ray. A far voxel tree's trunk vector is 0: the same code, no
// shear. Its distances are the sheared ray's: the camera and the hit shear by different amounts, so the hit's world
// position lies up to that difference along the view ray from the true one (centimetres; decimetres in a storm).
// THE CROWN'S SWAY (voxelRaySway, both tiers) moves the camera against it at the same pivot: one offset, no second test.
// Tried, dropped: the pivot at the ray's ENTRY height, which needs the entry first - three slab tests (the plain ray
// against the box widened by its top's bend, then twice the sheared ray). Every test after the first held the ray's
// inputs across the one before: 48 registers where one test takes 40, in the shader whose warps the registers limit.
// Tried, dropped: the tree's type handed over by the vertex shader as a second flat word, so the type's loads go out with
// the record's and do not wait for it - no gain (the pass is not bound by that chain).
bool voxelTreeRay(uint tree, vec3 dirW, out vec3 camG, out vec3 dirG, out float tNear, out float tFar)
{
	const uint typeIdx = voxelTreeTypeMaterial(tree) & 0xFFFFu;
	const vec4 posScale = voxelTreePosScale(tree);
	// INTO THE TREE'S AXES ONCE (metres): the camera, the pixel's direction and the trunk vector. A tree turns about up
	// only, so the shear (sideways by the height) is the same shear there - no rotation per test.
	const vec4 quat = voxelTreeQuat(tree);
	const vec4 toLocal = vec4(-quat.xyz, quat.w);
	const vec2 trunkW = voxelTreeTrunk(tree);
	precise vec3 camL = voxelRotate(u_viewPos - posScale.xyz, toLocal);
	precise vec3 dirL = voxelRotate(dirW, toLocal);
	precise vec2 trunkL = voxelRotate(vec3(trunkW.x, 0.0, trunkW.y), toLocal).xz;
	precise vec3 perMetre = in_treeTypes[typeIdx].gridInvSize / posScale.w;                         // grid units per metre
	// THE PIVOT (voxelRayPivot): the bend's and the sway's place on the ray.
	const float topHeight = max(in_treeTypes[typeIdx].gridMin.y + in_treeTypes[typeIdx].gridSize.y, 0.0) * posScale.w;
	float toAxis, pivot;
	voxelRayPivot(camL, dirL, topHeight, toAxis, pivot);
	precise vec2 shear = treeVoxelBoxShear(pivot, camL.y);
	// The crown's sway at the pivot: the tree moved by it = the camera moved against it (voxelRaySway).
	precise vec3 sway = voxelRaySway(camL, dirL, toAxis, pivot, topHeight, toLocal, vegetationWindVector(posScale.xz, u_timeSeconds),
		floatBitsToUint(posScale.x) * 0x27D4EB2Du ^ floatBitsToUint(posScale.z), u_timeSeconds);
	// The ray sheared about it, then in grid units.
	precise float lean = shear.y * dirL.y;
	precise vec3 sheared = vec3(dirL.x - trunkL.x * lean, dirL.y, dirL.z - trunkL.y * lean);
	precise vec3 raw = sheared * inversesqrt(dot(sheared, sheared)) * perMetre;
	precise vec3 cam = vec3(camL.x - trunkL.x * shear.x - sway.x, camL.y - sway.y, camL.z - trunkL.y * shear.x - sway.z) * perMetre
		- in_treeTypes[typeIdx].gridMin * in_treeTypes[typeIdx].gridInvSize; // the tree's origin in grid space
	precise vec3 dir = mix(vec3(1e-6), raw, greaterThan(abs(raw), vec3(1e-6)));
	precise vec3 t0 = -cam / dir;
	precise vec3 t1 = (1.0 - cam) / dir;
	const vec3 tLow = min(t0, t1);
	const vec3 tHigh = max(t0, t1);
	camG = cam;
	dirG = dir;
	tNear = max(max(max(tLow.x, tLow.y), tLow.z), 0.0);
	tFar = min(min(tHigh.x, tHigh.y), tHigh.z);
	return tNear < tFar;
}

// A SAMPLE OF THE RAY in a level's voxel CENTRE coordinates (c - 0.5; tree_voxel.inc.glsl): the camera's + the direction
// x the distance. n = the level's voxels per axis. The march steps with it and the lighting finds the hit with it - the
// same three operations, in this order.
vec3 voxelRayCentre(vec3 camG, vec3 dirG, float n, float t)
{
	precise vec3 start = camG * n - 0.5;
	precise vec3 perMetre = dirG * n;
	precise vec3 centre = start + perMetre * t;
	return centre;
}

#endif
