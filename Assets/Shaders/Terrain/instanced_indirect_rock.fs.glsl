#version 460

#extension GL_EXT_shader_explicit_arithmetic_types : enable
#extension GL_EXT_shader_16bit_storage : enable
#extension GL_ARB_separate_shader_objects : enable
#extension GL_ARB_shading_language_420pack : enable
#extension GL_EXT_nonuniform_qualifier : enable
#extension GL_EXT_ray_query : enable
#extension GL_EXT_control_flow_attributes : enable // terrain_splat.inc.glsl's [[dont_unroll]]

// The procedural rocks (EPipelineIndex::LitRock; RockSystem, Docs/Context/Procedural/Rocks.md): the lit core with a surface
// from the CLIMATE, never from the rock type or a material. Bottom-up, the terrain splat's own materials and rules:
//   1. BEDROCK - the splat's rock entries, picked by the climate as a cliff face there picks them, world-space
//                biplanar (a rock is static: no swimming, and every instance gets its own piece of the texture).
//   2. GROUND  - the climate's ground material: a patchy COVER on the up-facing faces, and the CONTACT BAND at the
//                foot (it hides the line where the rock enters the ground).
//   3. SNOW    - the terrain's snow rule with this face's own slope.
// Then the terrain's wetness (darker, glossier).
// DEAD WOOD (`Surface Wood`: in_wood.w = 1 + the bark cover) replaces 1 with WOOD, a tree species' bark texture (tint
// baked in). On the outer skin, BARK, mapped as on a tree branch: u once around the part, v along it in base
// circumferences. On the cut and broken faces (bark cover 0), END GRAIN: the bark's colour paled and greyed, with
// growth rings around the part's axis. 2 and 3 lie on top of it as on a rock.
// A CACTUS (`Surface Cactus`: in_wood.w = 3 + the rib count / 100, the coordinates as dead wood's) replaces 1 with its
// SKIN - its material's two colours, the areoles on the rib crests (cactus.inc.glsl) - and takes no ground cover (only the
// contact band at its foot and snow).

#include "shared.inc.glsl"

layout (location = 0) in vec3 in_pos;
layout (location = 1) in vec3 in_normal; // geometric (interpolated vertex) normal
layout (location = 2) in vec4 in_rockFields; // VS-evaluated: x = ground height under the vertex (world Y), y = temperature C, z = humidity, w = water level
layout (location = 3) in float in_cavity;    // the vertex's baked cavity: 1 = open, 0 = deep in a crevice
layout (location = 4) in vec4 in_wood;       // dead wood: x = along (base circumferences), yz = across (m), w = 1 + the bark cover; a cactus: w = 3 + ribs / 100; 0 = a rock
layout (location = 5) flat in uint in_material;

#ifdef STEREO
layout (push_constant) uniform ViewPC { uint u_viewIndex; };
#endif

layout (location = 0) out vec4 out_color;
// The motion target: write-masked (a rock is static), but the opaque family's DGC set needs one fragment output
// interface (RendererVKLayout::PIPELINE_TRANSPARENT_MASK).
layout (location = 1) out vec4 out_motion;
// The sun shadow at the top of main, from the geometric normal (see instanced_indirect_lit.inc.glsl).
#define SUN_SHADOW_FIRST
#define LIT_SNOW // instanced_indirect_lit.inc.glsl: the snow's sun BRDF on the snow layer (snowLitSetup)

#include "instanced_indirect_lit.inc.glsl"
#define TERRAIN_WET_BINDING 18
#include "terrain_wetness.inc.glsl"
// No TERRAIN_SPLAT_RELIEF: linear layer blends, no parallax.
#define SNOW_DEFORM_READ // snow.inc.glsl (through the splat): the tracks' slope in the snow shell's normal
#include "terrain_splat.inc.glsl"
#include "cactus.inc.glsl"
#define FACTION_MAP_BINDING 24
#include "terrain_faction.inc.glsl" // the game's faction layer: the rocks and the dead wood take the weaker tint

// The DEAD WOOD surface at this pixel (in_wood: x along the part in base circumferences, yz across it in metres, the
// bark cover).
TerrainSample woodSurface(vec3 geoN)
{
	const MaterialInfo material = in_materialInfos[in_material];
	const uint albedoIdx = material.diffuseNormalTexIdx & 0xFFFFu;
	const uint normalIdx = material.diffuseNormalTexIdx >> 16;
	const vec3 w = in_wood.xyz;
	const float r = length(w.yz);
	const float bark = in_wood.w - 1.0; // the generator writes 1 + bark, bark in [0, 1]

	// u: the angle around the part (0..1). Where it wraps, its derivatives come from a copy that wraps on the far side
	// (whichever is smaller), so the seam's pixels keep their mip level.
	const vec2 across = r > 1e-6 ? w.yz : vec2(1.0, 0.0);
	const vec2 uv = vec2(atan(across.y, across.x) * (1.0 / 6.28318531) + 0.5, w.x);
	vec2 dx = dFdx(uv), dy = dFdy(uv);
	const float wrapped = fract(uv.x + 0.5);
	const float wrappedDx = dFdx(wrapped), wrappedDy = dFdy(wrapped);
	dx.x = abs(wrappedDx) < abs(dx.x) ? wrappedDx : dx.x;
	dy.x = abs(wrappedDy) < abs(dy.x) ? wrappedDy : dy.x;
	const vec3 albedo = textureGrad(u_textures[nonuniformEXT(albedoIdx)], uv, dx, dy).rgb;
	const vec3 normalTap = textureGrad(u_textures[nonuniformEXT(normalIdx)], uv, dx, dy).xyz;

	// Bark normals are always BC5.
	const vec2 xy = normalTap.xy * 2.0 - 1.0;
	const vec3 tangentNormal = vec3(xy, sqrt(max(1.0 - dot(xy, xy), 0.0)));
	// The bark's tangent frame from the screen derivatives (the cotangent frame): the part's axis is not known here.
	const vec3 dpx = dFdx(in_pos), dpy = dFdy(in_pos);
	const vec3 perpY = cross(dpy, geoN), perpX = cross(geoN, dpx);
	const vec3 T = perpY * dx.x + perpX * dy.x;
	const vec3 B = perpY * dx.y + perpX * dy.y;
	const float invMax = inversesqrt(max(max(dot(T, T), dot(B, B)), 1e-30));
	const vec3 barkN = normalize((T * tangentNormal.x + B * tangentNormal.y) * invMax + geoN * tangentNormal.z);

	// END GRAIN: the bark's colour paled and greyed (bare, weathered wood), growth rings ~5 mm apart around the axis
	// (faded out before they alias), the heartwood a little darker.
	const float luma = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
	const float rings = (0.5 + 0.5 * sin(r * 1200.0)) * (1.0 - smoothstep(0.001, 0.0026, fwidth(r)));
	const vec3 grain = min(mix(vec3(luma), albedo, 0.35) * 2.6, vec3(0.55)) * (0.94 - 0.12 * rings) * mix(0.75, 1.0, smoothstep(0.0, 0.1, r));

	TerrainSample s;
	s.albedo = f16vec3(mix(grain, albedo, bark));
	s.normal = f16vec3(normalize(mix(geoN, barkN, bark)));
	s.rough = float16_t(mix(0.8, 0.9, bark));
	s.metal = float16_t(0.0);
	s.ao = float16_t(1.0);
	s.height = float16_t(0.5);
	return s;
}

// A CACTUS's skin at this pixel: its material is a 1 x 2 texture - the skin (row 0), the spines (row 1); sRGB, linear on
// fetch. The ribs are the mesh's; the angle around the part finds their crests (in_wood.yz, as dead wood's u).
TerrainSample cactusSurface(vec3 geoN)
{
	const uint texIdx = in_materialInfos[in_material].diffuseNormalTexIdx & 0xFFFFu;
	const vec3 skin = texelFetch(u_textures[nonuniformEXT(texIdx)], ivec2(0, 0), 0).rgb;
	const vec3 spines = texelFetch(u_textures[nonuniformEXT(texIdx)], ivec2(0, 1), 0).rgb;
	const float ribs = round((in_wood.w - 3.0) * 100.0);
	float pixel;
	// Around and along (base circumferences) x the rib count = rib widths.
	const vec2 cell = vec2(cactusAround(in_wood.yz, pixel), in_wood.x) * ribs;
	float cover = 0.0;
	TerrainSample s;
	s.albedo = f16vec3(ribs > 0.5 ? cactusSkin(cell, ribs, max(pixel * ribs, fwidth(cell.y)), skin, spines, cover) : skin);
	s.normal = f16vec3(geoN);
	s.rough = float16_t(mix(0.55, 0.75, cover)); // a waxy skin, the felt and the spines duller
	s.metal = float16_t(0.0);
	s.ao = float16_t(1.0);
	s.height = float16_t(0.5);
	return s;
}

void main()
{
#ifdef STEREO
	g_viewIndex = int(u_viewIndex);
#endif
	out_motion = vec4(0.0); // write-masked: static
	const vec3 geoN = normalize(in_normal);
	// THE SHADOW FIRST - the register peak - while only the position and the normal are live.
	g_sunShadowFirst = dot(geoN, u_sunDirection.xyz) > 0.0 ? sunShadowVisibility(in_pos, geoN) : 0.0;
	g_waterLevelOverride = in_rockFields.w; // the lit core's underwater test: no second terrain-data fetch

	const float16_t one = float16_t(1.0);
	const f16vec3 geoNh = f16vec3(geoN);
	const float cavity = in_cavity; // in [0, 1]: the generator clamps it
	// Before a splat texture set is registered: plain grey stone. Dead wood and a cactus need no splat.
	const bool own = in_wood.w > 0.5; // its own material, not the climate's bedrock
	const bool cactus = in_wood.w > 2.5;
	TerrainSample surf = cactus ? cactusSurface(geoN) : own ? woodSurface(geoN)
		: TerrainSample(f16vec3(0.42, 0.40, 0.38), geoNh, float16_t(0.85), float16_t(0.0), one, float16_t(0.5));
	float16_t contact = float16_t(0.0);
	float16_t snowShare = float16_t(0.0); // the snow layer's share (a linear blend here: no relief) and its glint density
	float snowRho = 0.0;
	float snowDepth = 0.0; // m: the pack on this face (the shell's lift, before the tracks)
	if (u_terrain_splatBase >= 0.0 && u_terrain_numRock >= 1.0)
	{
		const int baseMat = int(u_terrain_splatBase);
		const int numGround = int(u_terrain_numGround);
		const int numRock = int(u_terrain_numRock);
		const float16_t opaque = float16_t(TERRAIN_LAYER_OPAQUE);
		const float16_t blendEps = float16_t(TERRAIN_BLEND_EPS);
		// The splat's climate space (terrainLayers): the temperature already carries the lapse to this height.
		const vec2 climate = vec2(clamp((in_rockFields.y + 25.0) / 75.0, 0.0, 1.0), in_rockFields.z);
		const float invS2 = 1.0 / (2.0 * u_terrainTex_climateSigma * u_terrainTex_climateSigma);
		// The terrain's macro variation at this point (uniform flow), so a boulder keeps the tone of the ground around it.
		const f16vec2 macro = terrainMacroAt(in_pos.xz);

		// The coverages first (cheap), so a buried layer never samples.
		// SNOW: the terrain's rule (max(cold x humid, the snowpack on dry ground) x holds) with this face's own slope - an
		// underside holds none.
		float16_t snowW = float16_t(0.0);
		if (u_terrain_hasSnow > 0.5)
		{
			const float cold = 1.0 - smoothstep(u_terrainTex_snowTempFull, u_terrainTex_snowTempNone, in_rockFields.y);
			const float holds = 1.0 - smoothstep(u_terrainTex_snowSlopeStart, u_terrainTex_snowSlopeFull, 1.0 - clamp(geoN.y, 0.0, 1.0));
			const float humid = smoothstep(0.0, u_terrainTex_snowAridity, in_rockFields.z);
			// The catch is the shell's (snowRockCatch: the looser shelter test), so a swollen top is white where it swells.
			// The slope rule thins the pack's DEPTH, as on the ground and in the shell (the shell swells by depth x holds).
			const float dry = snowGroundDry(in_pos, in_rockFields.w, 0.0); // as the shell (the VS): the water and the shore
			const float openDepth = snowPackLive() ? snowPackDepth(in_rockFields.y, snowRockCatch(in_pos)) * dry : 0.0;
			snowDepth = openDepth * holds;
			// THE WHITE by the slope (the terrain's rule, terrain_splat.inc.glsl): thinning with the steepness to none on a
			// vertical face, an overhang or an underside.
			snowW = float16_t(max(snowCoverFromDepth(snowDepth), snowCliffHolds(geoN.y) * max(cold * humid, snowCoverFromDepth(openDepth))));
		}

		// THE CONTACT BAND: 1 at the ground, 0 "Contact height" above it. The ground height is the terrain-data map's
		// (metres-wide texels near the camera, far coarser beyond), so the band fades out by "Contact fade distance".
		const float bandFade = 1.0 - smoothstep(0.5 * u_rock_contactFadeDistance, u_rock_contactFadeDistance, distance(in_pos, u_viewPos));
		contact = float16_t((1.0 - smoothstep(0.0, u_rock_contactHeight, in_pos.y - in_rockFields.x)) * bandFade);

		// THE GROUND COVER: of the up-facing faces, broken into patches by a world noise ("Cover patch size"), and of the
		// CREVICES ("Cavity cover" x the baked cavity: moss and dust gather where the rock is occluded), on any face
		// that does not look down. Never on a cactus (no sand on its crown, none in its rib valleys).
		float cover = 0.0;
		if (!cactus)
		{
			cover = smoothstep(u_rock_coverStart, u_rock_coverFull, geoN.y);
			if (cover > 0.0)
				cover *= smoothstep(-0.25, 0.25, terrainFbm(in_pos.xz * u_rock_invCoverPatchSize));
			cover = u_rock_coverAmount * max(cover, u_rock_cavityCover * (1.0 - cavity) * smoothstep(-0.2, 0.3, geoN.y));
		}
		const float16_t groundW = numGround > 0 ? max(float16_t(cover), contact * float16_t(u_rock_contactBlend)) : float16_t(0.0);

		// 1. The bedrock - buried under a full ground band or full snow: the placeholder stays, replaced below.
		if (!own && snowW < opaque && groundW < opaque)
		{
			const ClimatePick r = pickClimate(climate, numGround, numRock, invS2);
			const float uvScale = u_terrainTex_uvScaleRock * u_rock_uvScale;
			surf = sampleTerrainTriplanar(uint(baseMat) + climatePickIdx(r, 0), in_pos, geoNh, uvScale);
			if (r.n1 > blendEps)
				terrainMixInto(surf, sampleTerrainTriplanar(uint(baseMat) + climatePickIdx(r, 1), in_pos, geoNh, uvScale), r.n1 / (one - r.n2));
			if (r.n2 > blendEps)
				terrainMixInto(surf, sampleTerrainTriplanar(uint(baseMat) + climatePickIdx(r, 2), in_pos, geoNh, uvScale), r.n2);
		}

		// 2. The ground material (the cover and the contact band share it): the climate's top two ground entries, biplanar
		// too - the band runs up steep faces, where a world-XZ projection smears.
		if (groundW > blendEps && snowW < opaque)
		{
			const ClimatePick g = pickClimate(climate, 0, numGround, invS2);
			TerrainSample ground = sampleTerrainTriplanar(uint(baseMat) + climatePickIdx(g, 0), in_pos, geoNh, u_terrainTex_uvScaleGround);
			if (g.n1 > blendEps)
				terrainMixInto(ground, sampleTerrainTriplanar(uint(baseMat) + climatePickIdx(g, 1), in_pos, geoNh, u_terrainTex_uvScaleGround), g.n1 / (one - g.n2));
			if (groundW >= opaque)
				surf = ground;
			else
				terrainMixInto(surf, ground, groundW);
		}

		// The macro variation, under the snow as on the terrain (not on dead wood or a cactus: no splat material).
		if (!own)
			terrainApplyMacro(surf, macro);

		// 3. Snow (it lies on up-facing faces only: the world-XZ projection is enough): the relief, and the pack's state (the
		// open snow's: snowStateAt).
		if (snowW > blendEps)
		{
			const uint snowMat = uint(baseMat + numGround + numRock) + (u_terrain_hasBeach > 0.5 ? 1u : 0u);
			const SnowState st = snowStateAt(in_rockFields.y, 1.0);
			TerrainSample snow = snowSurfaceSample(snowMat, in_pos.xz, geoNh);
			snow.albedo = f16vec3(snowAlbedo(st));
			snow.rough = float16_t(snowAlpha(st));
			if (snowW >= opaque)
				surf = snow;
			else
				terrainMixInto(surf, snow, snowW);
			snowShare = snowW;
			snowRho = snowGlintDensity(st);
		}
		surf.normal = normalize(surf.normal);
		// THE TRACKS in the shell (the VS dents it, snowDeformAt): their slope tilts the snow's normal, as on the ground - the
		// fine texel's analytic slope, near the camera only (the VS's fade).
		if (snowShare > blendEps && snowDepth > 0.0 && u_snow_deformPresent > 0.5)
		{
			const float fade = snowDeformFade(in_pos.xz);
			if (fade > 0.0)
			{
				float drawn;
				const vec2 track = snowDeformGradient(in_pos.xz, SNOW_DEFORM_FINE_TEXEL, snowDepth, drawn) * (fade * float(snowShare));
				surf.normal = f16vec3(normalize(vec3(surf.normal) - float(surf.normal.y) * vec3(track.x, 0.0, track.y)));
			}
		}
	}

	// The foot of the rock sits in the corner it makes with the ground ("Contact darkening"); the shape's own crevices:
	// the baked cavity x "Cavity AO". Ambient only.
	surf.ao *= (one - contact * float16_t(u_rock_contactDarkening)) * float16_t(mix(1.0, cavity, u_rock_cavityAo));

	// THE WET LOOK, from the terrain's wetness field: the ground's darkening and gloss with its thresholds and slope
	// drain, without the ground's drying pattern, glints and sky reflection.
	if (terrainWetPresent())
	{
		const float16_t slope = one - float16_t(clamp(geoN.y, 0.0, 1.0));
		// The wetness lies under the snow.
		const float16_t wet = pow(float16_t(terrainWetnessAt(in_pos.xz)), one + slope * float16_t(u_terrainWater_slopeDrain)) * (one - snowShare);
		surf.albedo *= mix(one, float16_t(u_terrainWater_darkening), smoothstep(float16_t(0.0), float16_t(u_terrainWater_darkeningThreshold), wet));
		surf.rough = mix(surf.rough, float16_t(u_terrainWater_wetRoughness), smoothstep(float16_t(0.0), float16_t(u_terrainWater_roughnessThreshold), wet));
	}

	// V HERE, not at the top: its registers are then not live across the shadow and the splat.
	const vec3 V = normalize(u_viewPos - in_pos);
	// The faction look, not on the snow (mixed in above): the weight goes down by its share, as on the ground.
	surf.albedo = terrainFactionAlbedo(surf.albedo, in_pos.xz, u_terrain_factionSolidScale * float(one - snowShare));
	// THE SNOW BRDF's setup (snow.inc.glsl), at the top level of main: the derivatives in uniform flow.
	snowLitSetup(in_pos.xz, surf.normal, geoNh, V, snowShare, surf.rough, snowRho, snowFootprint(dFdx(in_pos.xz), dFdy(in_pos.xz)), surf.albedo);
	out_color = vec4(computeLitColor(in_pos, V, surf.normal, surf.albedo, surf.rough, surf.metal, surf.ao), 1.0);
}
