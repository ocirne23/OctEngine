module RendererVK;

import Core;
import Settings;

import File;

import :Buffer;
import :CommandBuffer;
import :Device;
import :Layout;
import :StagingManager;
import :IndirectCullComputePipeline;
import :TextureManager;
import :GIProbePipeline;

StaticMeshGraphicsPipeline::StaticMeshGraphicsPipeline() {}
StaticMeshGraphicsPipeline::~StaticMeshGraphicsPipeline() {}

void StaticMeshGraphicsPipeline::recreateSampler()
{
    const int anisotropyLevel = Globals::settings.renderer.anisotropyLevel;
    m_sampler.initialize(vk::SamplerAddressMode::eRepeat, anisotropyLevel <= 0 ? 1.0f : float(1 << oc::min(anisotropyLevel, 4)), m_mipLodBias);
}

void StaticMeshGraphicsPipeline::buildPipelineLayout(GraphicsPipelineLayout& graphicsPipelineLayout, uint32 maxTextures)
{
    graphicsPipelineLayout.vertexShader.debugFilePath = "Shaders/Mesh/instanced_indirect.vs.glsl";
    graphicsPipelineLayout.fragmentShader.debugFilePath = "Shaders/Mesh/instanced_indirect.fs.glsl";

    graphicsPipelineLayout.vertexShader.text = FileSystem::readFileStr(graphicsPipelineLayout.vertexShader.debugFilePath);
    graphicsPipelineLayout.fragmentShader.text = FileSystem::readFileStr(graphicsPipelineLayout.fragmentShader.debugFilePath);

    // This pass WRITES the scene depth (there is no prepass): the layout's reversed-Z eGreater default.
    // It is of the opaque family: the MOTION TARGET is colour location 1. Only the variants that draw meshes
    // which can MOVE write it (lit opaque / masked, unlit opaque - instanced_indirect.vs.glsl passes the
    // motion); the others mask it, which is exact for static surfaces (0 = camera-only reprojection) and
    // keeps the opaque surface's motion under a blended one. The ocean cannot write it: dual-source blending
    // allows ONE fragment output location (maxFragmentDualSrcAttachments).
    graphicsPipelineLayout.motionTarget = true;
    graphicsPipelineLayout.writeMotion = true; // variant 0: LitOpaque

    // Variant 1 (MeshShaderVariant::LitTransparent): same lit shader, alpha-blended, no depth write.
    // NO_MOTION_OUTPUT: the transparent family's fragment output interface (location 0 only) - see
    // RendererVKLayout::PIPELINE_TRANSPARENT_MASK; every opaque-family fragment shader writes location 1 too.
    graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
        .fragmentShader = ShaderSource{
            .text = graphicsPipelineLayout.fragmentShader.text,
            .debugFilePath = graphicsPipelineLayout.fragmentShader.debugFilePath,
            .defines = { { "NO_MOTION_OUTPUT", "1" } },
        },
        .blendEnable = true,
        .depthWrite = false,
    });
    // Variant 2 (MeshShaderVariant::UnlitOpaque): unlit opaque.
    const oc::string unlitVariantPath = "Shaders/Mesh/instanced_indirect_unlit.fs.glsl";
	const oc::string unlitVariantText = FileSystem::readFileStr(unlitVariantPath);
    graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
        .fragmentShader = ShaderSource{
            .text = unlitVariantText,
            .debugFilePath = unlitVariantPath,
        },
        .writeMotion = true,
    });
	// Variant 3 (MeshShaderVariant::UnlitTransparent): same unlit shader, alpha-blended, no depth write.
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.fragmentShader = ShaderSource{
			.text = unlitVariantText,
			.debugFilePath = unlitVariantPath,
			.defines = { { "NO_MOTION_OUTPUT", "1" } }, // the transparent family
		},
		.blendEnable = true,
		.depthWrite = false,
	});
	// Variant 4 (EPipelineIndex::Sky): analytic sky + sun disc. Not in a DGC set: record() draws it directly, one
	// fullscreen triangle on the far plane (reversed-Z 0, the depth clear value), after every depth writer. Depth test
	// GREATER_OR_EQUAL: only the pixels nothing covered pass, and early depth rejects the rest. NO DEPTH WRITE: a sky
	// pixel's depth stays at the far plane, which is how every depth reader tells "sky".
	const oc::string skyVertexPath = "Shaders/Sky/sky.vs.glsl";
	const oc::string skyVariantPath = "Shaders/Sky/sky.fs.glsl";
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.vertexShader = ShaderSource{
			.text = FileSystem::readFileStr(skyVertexPath),
			.debugFilePath = skyVertexPath,
		},
		.fragmentShader = ShaderSource{
			.text = FileSystem::readFileStr(skyVariantPath),
			.debugFilePath = skyVariantPath,
		},
		.depthWrite = false,
		.depthGreaterOrEqual = true,
		.cullMode = vk::CullModeFlagBits::eNone,
	});
	// Variants 5-7 (Wireframe + gizmos) all shade by vertex position (debug color).
    const oc::string& gizmoVariantPath = unlitVariantPath;
	const oc::string& gizmoVariantText = unlitVariantText;
	// Variant 5 (EPipelineIndex::WireframeTransparent): tangent-debug color, drawn as lines.
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.fragmentShader = ShaderSource{
			.text = gizmoVariantText,
			.debugFilePath = gizmoVariantPath,
            .defines = { },
		},
		.blendEnable = false,
		.depthWrite = true,
		.polygonMode = vk::PolygonMode::eLine,
		.cullMode = vk::CullModeFlagBits::eNone, // wireframe: show every edge, both facings
	});
	// Variant 6 (EPipelineIndex::GizmoUI): tangent-debug color that stamps the nearest depth. A vertex
	// shader override (FORCE_NEAR_DEPTH) forces gl_Position.z = 0 (NDC near) without touching x/y/w, so
	// the shape is unchanged; with depth test+write on it passes eLess against any scene depth (drawn on
	// top of everything) and writes 0.0 so nothing drawn afterwards beats it. Forcing depth in the vertex
	// shader (not gl_FragDepth) keeps early-Z intact and leaves the IES fragment interface uniform.
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.vertexShader = ShaderSource{
			.text = graphicsPipelineLayout.vertexShader.text,
			.debugFilePath = graphicsPipelineLayout.vertexShader.debugFilePath,
			.defines = { { "FORCE_NEAR_DEPTH", "1" } },
		},
		.fragmentShader = ShaderSource{
			.text = gizmoVariantText,
			.debugFilePath = gizmoVariantPath,
		},
		.blendEnable = false,
		.depthWrite = true,
		.depthTest = true,
		.cullMode = vk::CullModeFlagBits::eNone, // gizmo: double-sided so it reads from any angle
	});
	// Variant 7 (EPipelineIndex::GizmoWorld): tangent-debug color, depth tested (occluded by geometry),
	// alpha-blended, no depth write (world-space gizmo).
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.fragmentShader = ShaderSource{
			.text = gizmoVariantText,
			.debugFilePath = gizmoVariantPath,
            .defines = { },
		},
		.cullMode = vk::CullModeFlagBits::eNone, // gizmo: double-sided so it reads from any angle
	});
	// Variant 8 (EPipelineIndex::TerrainLit): same lighting core as variant 0 (instanced_indirect_lit.inc),
	// but a dedicated fragment shader splats climate-picked procedural textures instead of sampling the
	// material's own (procedural terrain chunks carry no textures). Opaque, back-face culled, depth write
	// on (all layout defaults).
	// A dedicated vertex shader passes only world position + normal (the terrain FS builds its own tangent
	// bases and needs no UV), trimming the interpolated attributes from a full TBN+UV to two vec3s.
	const oc::string terrainVertexPath = "Shaders/Terrain/instanced_indirect_terrain.vs.glsl";
	const oc::string terrainVariantPath = "Shaders/Terrain/instanced_indirect_terrain.fs.glsl";
	const oc::string terrainFilmPath = "Shaders/Terrain/terrain_film.fs.glsl"; // variant 11 (TerrainOverlay)
	const auto isTerrainFragment = [&](const PipelineVariant& variant) {
		return variant.fragmentShader.debugFilePath == terrainVariantPath || variant.fragmentShader.debugFilePath == terrainFilmPath;
	};
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.vertexShader = ShaderSource{
			.text = FileSystem::readFileStr(terrainVertexPath),
			.debugFilePath = terrainVertexPath,
		},
		.fragmentShader = ShaderSource{
			.text = FileSystem::readFileStr(terrainVariantPath),
			.debugFilePath = terrainVariantPath,
		},
	});
	// Variant 9 (EPipelineIndex::Ocean): FFT/Tessendorf water. A dedicated vertex shader (same pipeline
	// layout/interface as the shared one) displaces the clipmap grid by the OceanSimulationPipeline's
	// displacement maps (binding 7); a dedicated fragment shader shades the surface (Fresnel, GGX sun
	// glint, RAY-TRACED refraction with Beer-Lambert absorption, Jacobian foam). Depth write on, and a
	// DUAL-SOURCE composite (out = ocean * a + scene * (1 - a), the alpha too - it owns TAA's ocean flag):
	// the ocean fades out over its last "Ocean edge fade (m)" of water column onto the ground and the film
	// under it. That needs the ground drawn first, so the cull routes the ocean into the TRANSPARENT sequence
	// (after the opaque execute and the tessellated ground + film). Elsewhere it writes a = 1: opaque.
	// Back-face culled: the clipmap carries
	// every triangle in both windings (OceanGenerator::rebuildGrid), so the underside draws from below.
	const oc::string oceanVertexPath = "Shaders/Ocean/instanced_indirect_ocean.vs.glsl";
	const oc::string oceanVariantPath = "Shaders/Ocean/ocean.fs.glsl";
	const oc::string oceanVariantText = FileSystem::readFileStr(oceanVariantPath);
	// OCEAN_HIT_LIGHTS: also evaluate the scene's grid lights at refraction/reflection ray hits
	// ("Ocean/Shading/Hit lighting" tweak; toggling reloads this pipeline via setOceanParams).
	oc::vector<ShaderDefine> oceanFragDefines;
	if (m_oceanHitLights)
		oceanFragDefines.push_back({ "OCEAN_HIT_LIGHTS", "1" });
	// OCEAN_RT_REFLECTIONS: the ray-traced scene mirror ("Ocean/RT/Reflections" tweak, same reload path).
	if (m_oceanRtReflections)
		oceanFragDefines.push_back({ "OCEAN_RT_REFLECTIONS", "1" });
	if (m_oceanDebugMode != 0) // "Ocean/Debug mode"
		oceanFragDefines.push_back({ "OCEAN_DEBUG_MODE", oc::to_string(m_oceanDebugMode) });
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.vertexShader = ShaderSource{
			.text = FileSystem::readFileStr(oceanVertexPath),
			.debugFilePath = oceanVertexPath,
		},
		.fragmentShader = ShaderSource{
			.text = oceanVariantText,
			.debugFilePath = oceanVariantPath,
			.defines = oceanFragDefines,
		},
		.blendEnable = true,
		.dualSourceBlend = true,
		.dualSourceAlpha = true,
		.cullMode = vk::CullModeFlagBits::eBack,
	});
	// Variant 10 (EPipelineIndex::LitMasked): the lit shader WITH the alpha-mask discard. Only this variant (and the
	// tree variants) carries a discard, so the LitOpaque variant keeps early depth writes.
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.vertexShader = ShaderSource{
			.text = graphicsPipelineLayout.vertexShader.text,
			.debugFilePath = graphicsPipelineLayout.vertexShader.debugFilePath,
			.defines = { { "ALPHA_MASK", "1" } },
		},
		.fragmentShader = ShaderSource{
			.text = graphicsPipelineLayout.fragmentShader.text,
			.debugFilePath = graphicsPipelineLayout.fragmentShader.debugFilePath,
			.defines = { { "ALPHA_MASK", "1" } },
		},
		.writeMotion = true,
	});
	// Variant 11 (EPipelineIndex::TerrainOverlay): the terrain chunks inside the wetness clipmap drawn AGAIN
	// over the ground - the surface-water film today, the place for later terrain surface layers (snow ...).
	// The terrain VS compiled with TERRAIN_OVERLAY_PASS and the film's own FS (terrain_film.fs.glsl; the part it
	// shares with the ground FS is terrain_common.inc.glsl). NEVER tessellated, also over the tessellated
	// ground: inside the tessellation range the VS lifts it to its WATER LEVEL in the relief band (as the
	// ground's evaluation stage displaces the ground), elsewhere it lies on the mesh. Depth test
	// GREATER_OR_EQUAL: where it has no lift it is bit-identical to the flat ground (`invariant gl_Position`);
	// the displaced ground hides it where it stands higher (rock out of a puddle), and anything in front - an
	// ocean wave running up the sand - hides it as it hides the ground. The FS composites DUAL-SOURCE, out = K +
	// ground * factor, so it never reads the scene colour. No depth write. Kept out of the ground's shader so
	// the film's work no longer sets the register allocation of every terrain pixel. The main cull emits it
	// (never a material): see instanced_indirect.cs.glsl.
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.vertexShader = ShaderSource{
			.text = FileSystem::readFileStr(terrainVertexPath),
			.debugFilePath = terrainVertexPath,
			.defines = { { "TERRAIN_OVERLAY_PASS", "1" } },
		},
		.fragmentShader = ShaderSource{
			.text = FileSystem::readFileStr(terrainFilmPath),
			.debugFilePath = terrainFilmPath,
		},
		.blendEnable = true,
		.dualSourceBlend = true,
		.depthWrite = false,
		.depthGreaterOrEqual = true,
	});
	// Variant 12 (EPipelineIndex::LitRock): the procedural rocks. The lit core again, with the surface from the
	// CLIMATE: the terrain splat's bedrock entries in world-space biplanar projection, the terrain's snow, a ground
	// cover and a contact band (instanced_indirect_rock.fs.glsl; RockParams). Its own VS passes position + normal
	// and evaluates the ground height and the climate per vertex, as the terrain's. Opaque, back-face culled,
	// depth write on; static (the motion target stays masked).
	const oc::string rockVertexPath = "Shaders/Terrain/instanced_indirect_rock.vs.glsl";
	const oc::string rockVariantPath = "Shaders/Terrain/instanced_indirect_rock.fs.glsl";
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.vertexShader = ShaderSource{
			.text = FileSystem::readFileStr(rockVertexPath),
			.debugFilePath = rockVertexPath,
		},
		.fragmentShader = ShaderSource{
			.text = FileSystem::readFileStr(rockVariantPath),
			.debugFilePath = rockVariantPath,
		},
	});
	// Variant 13 (EPipelineIndex::River): river ribbons and lake surfaces (Procedural RiverSystem). Its own shaders,
	// the ocean's shading without the waves (Fresnel, the RT mirror + RT refraction under the ocean's "RT" toggles - the
	// same defines, minus its debug views - Beer-Lambert to the bed, flow-mapped ripples). Composited DUAL-SOURCE like
	// the ocean (it fades out at its edges over the ground), so the cull routes it into the transparent sequence after
	// the ground; depth write on. No back-face cull: a ribbon is one-sided.
	const oc::string riverVertexPath = "Shaders/River/river.vs.glsl";
	const oc::string riverVariantPath = "Shaders/River/river.fs.glsl";
	oc::vector<ShaderDefine> riverFragDefines;
	for (const ShaderDefine& define : oceanFragDefines)
		if (define.name != "OCEAN_DEBUG_MODE")
			riverFragDefines.push_back(define);
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.vertexShader = ShaderSource{
			.text = FileSystem::readFileStr(riverVertexPath),
			.debugFilePath = riverVertexPath,
		},
		.fragmentShader = ShaderSource{
			.text = FileSystem::readFileStr(riverVariantPath),
			.debugFilePath = riverVariantPath,
			.defines = oc::move(riverFragDefines),
		},
		.blendEnable = true,
		.dualSourceBlend = true,
		.dualSourceAlpha = true,
		.cullMode = vk::CullModeFlagBits::eNone,
	});
	// Variant 14 (EPipelineIndex::LitTree): the procedural tree MESHES (Procedural TreeSystem: the leaf clusters and the
	// bark / leaf crossfade copies) - LitMasked plus the tree terms (the distance fade, the leaf shadow / N.V bend /
	// transmission), in its own fragment shader so they never set LitMasked's register count. The VS is LitMasked's plus
	// TREE_ORIGIN (the instance origin: the distance fade is per tree).
	const oc::string treeVariantPath = "Shaders/Mesh/instanced_indirect_tree.fs.glsl";
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.vertexShader = ShaderSource{
			.text = graphicsPipelineLayout.vertexShader.text,
			.debugFilePath = graphicsPipelineLayout.vertexShader.debugFilePath,
			.defines = { { "ALPHA_MASK", "1" }, { "TREE_ORIGIN", "1" } },
		},
		.fragmentShader = ShaderSource{
			.text = FileSystem::readFileStr(treeVariantPath),
			.debugFilePath = treeVariantPath,
		},
		.writeMotion = true,
	});
	// Variant 15 (EPipelineIndex::LitTreeVoxel): THE LIGHTING of the procedural trees' VOXEL tier (Procedural TreeSystem).
	// The tier's instances carry this pipeline index, and the culls route them by it; what draws them is the VOXEL MARCH
	// PASS (buildTreeVoxelMarchLayout: the scene depth + the voxel hit target, after every other opaque draw - the march
	// alone, at its own register count). This variant is ONE FULL-SCREEN TRIANGLE (the sky's VS) over the hit target: per
	// pixel that holds a hit it finds the hit again and lights it with the foliage terms - once per final pixel. No depth
	// test and no depth write (the march wrote the hits' depth); it writes the motion target. Not in a DGC set: record()
	// draws it directly, at the start of the late phase.
	const oc::string voxelVariantPath = "Shaders/Mesh/instanced_indirect_tree_voxel.fs.glsl";
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.vertexShader = ShaderSource{
			.text = FileSystem::readFileStr(skyVertexPath),
			.debugFilePath = skyVertexPath,
		},
		.fragmentShader = ShaderSource{
			.text = FileSystem::readFileStr(voxelVariantPath),
			.debugFilePath = voxelVariantPath,
		},
		.depthWrite = false,
		.depthTest = false,
		.writeMotion = true,
		.cullMode = vk::CullModeFlagBits::eNone,
	});
	assert(graphicsPipelineLayout.additionalVariants.size() == (size_t)RendererVKLayout::EPipelineIndex::LitTreeVoxel);
	// Every fragment shader that includes the lit core beside the base one (the lit core's defines below).
	const auto isLitCoreFragment = [&](const PipelineVariant& variant) {
		return isTerrainFragment(variant) || variant.fragmentShader.debugFilePath == rockVariantPath
			|| variant.fragmentShader.debugFilePath == treeVariantPath || variant.fragmentShader.debugFilePath == voxelVariantPath;
	};

	// Global wireframe ("Renderer/Wireframe" tweak): rasterize every scene variant as lines. The sky and
	// gizmo overlays stay solid so the view keeps a background and the editor gizmos stay usable.
	if (Globals::settings.renderer.wireframe)
	{
		graphicsPipelineLayout.polygonMode = vk::PolygonMode::eLine; // variant 0 (LitOpaque)
		for (size_t i = 0; i < graphicsPipelineLayout.additionalVariants.size(); ++i)
		{
			const auto pipelineIdx = RendererVKLayout::EPipelineIndex(i + 1);
			if (pipelineIdx == RendererVKLayout::EPipelineIndex::Sky
				|| pipelineIdx == RendererVKLayout::EPipelineIndex::LitTreeVoxel // a full-screen triangle too
				|| pipelineIdx == RendererVKLayout::EPipelineIndex::GizmoUI
				|| pipelineIdx == RendererVKLayout::EPipelineIndex::GizmoWorld)
				continue;
			graphicsPipelineLayout.additionalVariants[i].polygonMode = vk::PolygonMode::eLine;
		}
	}

    // VR: every shader in this pipeline selects the per-eye view (u_views[u_viewIndex]) from one push
    // constant, gated behind STEREO. Define it once across all shader sources (and add the range once)
    // rather than per-variant; shaders that don't reference STEREO just ignore the define.
    if (m_stereo)
    {
        // The tess stages too: the tessellated terrain (buildTerrainTessLayout) shares this layout's ranges.
        graphicsPipelineLayout.pushConstantRanges.push_back(vk::PushConstantRange{
            .stageFlags = VIEW_PUSH_STAGES, .offset = 0, .size = sizeof(uint32) });

        auto defineStereo = [](ShaderSource& shader) {
            if (!shader.text.empty()) // empty = falls back to the default shader, which already gets it
                shader.defines.push_back({ "STEREO", "1" });
        };
        defineStereo(graphicsPipelineLayout.vertexShader);
        defineStereo(graphicsPipelineLayout.fragmentShader);
        for (PipelineVariant& variant : graphicsPipelineLayout.additionalVariants)
        {
            defineStereo(variant.vertexShader);
            defineStereo(variant.fragmentShader);
        }
    }

    // Debug overlays are BAKED defines, never uniforms: SHADOW_DEBUG ("Shadows/Debug mode") and
    // LIGHT_GRID_DEBUG ("Graphics/LOD/Light grid/Debug mode") live in the lit core
    // (instanced_indirect_lit.inc.glsl / shadows.inc.glsl), and each switch reloads this pipeline
    // through the Renderer's tweak callback. Only the shaders that include the lit core get them: the
    // lit opaque/transparent fragment, the terrain fragments and the rock fragment.
    const auto defineLitDebug = [&](const char* name, int mode)
    {
        if (mode == 0)
            return;
        const oc::string modeText = oc::to_string(mode);
        graphicsPipelineLayout.fragmentShader.defines.push_back({ name, modeText });
        for (PipelineVariant& variant : graphicsPipelineLayout.additionalVariants)
            if (variant.fragmentShader.debugFilePath == graphicsPipelineLayout.fragmentShader.debugFilePath
                || isLitCoreFragment(variant))
                variant.fragmentShader.defines.push_back({ name, modeText });
    };
    // The terrain's surface-water film could mirror the scene with the ocean's ray, under the ocean's toggle.
    // DISABLED: that ray query set the terrain's register allocation for every pixel (see terrainFilmMirror in
    // terrain_film.fs.glsl); the film reflects the sky only.
    constexpr bool TERRAIN_FILM_RT_MIRROR = false;
    if (TERRAIN_FILM_RT_MIRROR && m_oceanRtReflections)
        for (PipelineVariant& variant : graphicsPipelineLayout.additionalVariants)
            if (variant.fragmentShader.debugFilePath == terrainFilmPath)
                variant.fragmentShader.defines.push_back({ "TERRAIN_FILM_RT_MIRROR", "1" });
    defineLitDebug("SHADOW_DEBUG", m_shadowDebugMode);
    defineLitDebug("LIGHT_GRID_DEBUG", m_lightGridDebugMode);
    // The RT shadow toggles, always defined (0/1) on the lit-core fragments: only the active sun-shadow
    // path and (when off) no light ray query is compiled, so the register allocation covers less code.
    const auto defineLit = [&](const char* name, bool on)
    {
        const ShaderDefine define{ name, on ? "1" : "0" };
        graphicsPipelineLayout.fragmentShader.defines.push_back(define);
        for (PipelineVariant& variant : graphicsPipelineLayout.additionalVariants)
            if (variant.fragmentShader.debugFilePath == graphicsPipelineLayout.fragmentShader.debugFilePath
                || isLitCoreFragment(variant))
                variant.fragmentShader.defines.push_back(define);
    };
    defineLit("LIT_RT_SUN_SHADOW", m_rtSunShadow);
    defineLit("LIT_RT_LIGHT_SHADOWS", m_rtLightShadows);
    // TERRAIN_POM (0/1, "Terrain/Textures/Parallax"): the parallax march + its self-shadow, compiled in or out of
    // the terrain fragment shaders (the tessellated copies inherit it through buildTerrainTessLayout).
    for (PipelineVariant& variant : graphicsPipelineLayout.additionalVariants)
        if (isTerrainFragment(variant))
            variant.fragmentShader.defines.push_back({ "TERRAIN_POM", m_terrainPom ? "1" : "0" });

    auto& bindingDescriptions = graphicsPipelineLayout.vertexLayoutInfo.bindingDescriptions;
    bindingDescriptions.push_back(vk::VertexInputBindingDescription{
        .binding = 0,
        .stride = sizeof(RendererVKLayout::MeshVertex),
        .inputRate = vk::VertexInputRate::eVertex,
    });
    // No instance attribute: the cull writes each instance at its draw slot and the vertex shaders read it by gl_InstanceIndex.

    auto& attributeDescriptions = graphicsPipelineLayout.vertexLayoutInfo.attributeDescriptions;
    // The texCoord rides positionU.w / normalV.w (see MeshVertex): a vertex shader that needs no uv declares
    // vec3 inputs at locations 0 / 1 and the extra component is dropped.
    attributeDescriptions.push_back(vk::VertexInputAttributeDescription{ // position + u
        .location = 0,
        .binding = 0,
        .format = vk::Format::eR32G32B32A32Sfloat,
        .offset = offsetof(RendererVKLayout::MeshVertex, positionU),
    });
    attributeDescriptions.push_back(vk::VertexInputAttributeDescription{ // normal + v
        .location = 1,
        .binding = 0,
        .format = vk::Format::eR32G32B32A32Sfloat,
        .offset = offsetof(RendererVKLayout::MeshVertex, normalV),
    });
    attributeDescriptions.push_back(vk::VertexInputAttributeDescription{ // tangent + bitangent sign
        .location = 2,
        .binding = 0,
        .format = vk::Format::eR32G32B32A32Sfloat,
        .offset = offsetof(RendererVKLayout::MeshVertex, tangent),
    });

    // The tessellated terrain's pipeline copies these bindings, so its control / evaluation stages are named on
    // the ones they read: the UBO (factors, fade, frustum) and the texture array (the height maps).
    constexpr vk::ShaderStageFlags TESS_STAGES = vk::ShaderStageFlagBits::eTessellationControl | vk::ShaderStageFlagBits::eTessellationEvaluation;
    auto& descriptorSetBindings = graphicsPipelineLayout.descriptorSetLayoutBindings;
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // UBO
        .binding = 0,
        .descriptorType = vk::DescriptorType::eUniformBuffer,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment | TESS_STAGES
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // InMeshInstances
        .binding = 1,
        .descriptorType = vk::DescriptorType::eStorageBuffer,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eVertex
            | vk::ShaderStageFlagBits::eFragment // the LitTree FS: what is the same for a whole tree, at its draw slot (instanced_indirect_tree.fs.glsl)
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // InMaterialInfos
        .binding = 2,
        .descriptorType = vk::DescriptorType::eStorageBuffer,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // TreeLeafTypes: the bound tree set's type table (LitTree: the leaves' voxel grid, tree_leaf_sun.inc.glsl)
        .binding = 3,
        .descriptorType = vk::DescriptorType::eStorageBuffer,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // InLightInfos
        .binding = 4,
        .descriptorType = vk::DescriptorType::eStorageBuffer,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // InLightGrid
        .binding = 5,
        .descriptorType = vk::DescriptorType::eStorageBuffer,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // InGridTable
        .binding = 6,
        .descriptorType = vk::DescriptorType::eStorageBuffer,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_oceanMaps (FFT displacement/gradient array)
        .binding = 7,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        // The vertex stage: the ocean's displacement, and the film's lift follows the LIVE ocean at the waterline.
        .stageFlags = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_shadowMap (sun CSM, comparison)
        .binding = 8,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_shadowMapDepth (raw depth, PCSS blocker search)
        .binding = 9,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // probe_sh (GI clipmap volume)
        .binding = 10,
        .descriptorType = vk::DescriptorType::eStorageBuffer,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_tlas (ray-traced light shadows)
        .binding = 11,
        .descriptorType = vk::DescriptorType::eAccelerationStructureKHR,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_prevDepth (last frame's depth: AO bilateral upsample)
        .binding = 12,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_ao (denoised screen-space AO)
        .binding = 13,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });
    for (uint32 binding = 14; binding <= 17; ++binding) // shadow-ray alpha test: vertices/indices/meshInfos/instances
        descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{
            .binding = binding,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .descriptorCount = 1,
            // The vertices in the vertex stage too: a skinned vertex's position LAST frame (motion vectors).
            .stageFlags = binding == 14 ? vk::ShaderStageFlagBits::eFragment | vk::ShaderStageFlagBits::eVertex : vk::ShaderStageFlags(vk::ShaderStageFlagBits::eFragment)
        });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_terrainWet (terrain wetness clipmap, GENERAL layout)
        .binding = 18,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        // The film's vertex stage reads it too: its surface stands at the water level the local wetness fills
        // the relief to.
        .stageFlags = vk::ShaderStageFlagBits::eFragment | vk::ShaderStageFlagBits::eVertex
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_terrainHeight (terrain-data cascades: ocean depth/water level)
        .binding = 19,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment
    });

    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_skyMap (GI's per-frame sky bake: layer 0 skyRadiance, layer 1 mirror sky; GENERAL layout)
        .binding = 20,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });

    // u_giVolume: the baked GI irradiance volume + sky SH, GENERAL layout, sized for the cascade tweak's max.
    descriptorSetBindings.push_back(GiVolumeDescriptors::layoutBinding(21, vk::ShaderStageFlagBits::eFragment));

    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_cloudShadow (the cloud Beer shadow map, GENERAL layout)
        .binding = 22,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });

    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_grassNearShadow (the near grass cascade, comparison)
        .binding = 23,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });

    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_factionMap (the game's faction layer, R8, a ping-pong pair like 19)
        .binding = 24,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });

    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_voxelHits (the voxel hit target: the voxel lighting, RG32UI, nearest)
        .binding = 25,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // InVoxelFarTrees (the far voxel trees' sorted records: tree_voxel_ray.inc.glsl)
        .binding = 26,
        .descriptorType = vk::DescriptorType::eStorageBuffer,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });

    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_smokeShadow (the smoke's sun optical-depth volume, GENERAL layout)
        .binding = 27,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1,
        .stageFlags = vk::ShaderStageFlagBits::eFragment
    });

    // TEXTURES_BINDING = the set's highest binding number: required for eVariableDescriptorCount.
    descriptorSetBindings.push_back(vk::DescriptorSetLayoutBinding{ // u_textures
        .binding = TEXTURES_BINDING,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = maxTextures,
        .stageFlags = vk::ShaderStageFlagBits::eFragment | TESS_STAGES // the TCS: the snow deformation maps (the track detail)
            | vk::ShaderStageFlagBits::eVertex // the grass and flower VS: grass.inc.glsl's value noise (the terrain noise texture)
    });

    // Per-binding flags (parallel to descriptorSetBindings): the AO (13), TLAS (11), terrain wetness (18),
    // baked terrain height (19), sky map (20), cloud shadow map (22), faction map (24) and smoke shadow (27) bindings are refreshed after
    // the (cached) draw CB is recorded -> UPDATE_AFTER_BIND; the GI volume (21) is written at record only for the
    // live cascades (partially bound; the images change only with the grid, which re-records); the texture
    // array (TEXTURES_BINDING) is variable-count (allocated at the live texture capacity), only partially written, and
    // UPDATE_AFTER_BIND so the TextureStreamer can rewrite swapped slots without re-recording the cached draw CBs.
    graphicsPipelineLayout.descriptorBindingFlags.resize(descriptorSetBindings.size());
    for (size_t i = 0; i < descriptorSetBindings.size(); ++i)
    {
        if (descriptorSetBindings[i].binding == 11 || descriptorSetBindings[i].binding == 13
            || descriptorSetBindings[i].binding == 18 || descriptorSetBindings[i].binding == 19 || descriptorSetBindings[i].binding == 20
            || descriptorSetBindings[i].binding == 22 || descriptorSetBindings[i].binding == 24 || descriptorSetBindings[i].binding == 27)
            graphicsPipelineLayout.descriptorBindingFlags[i] = vk::DescriptorBindingFlagBits::eUpdateAfterBind;
        else if (descriptorSetBindings[i].binding == 21)
            graphicsPipelineLayout.descriptorBindingFlags[i] = vk::DescriptorBindingFlagBits::ePartiallyBound;
        else if (descriptorSetBindings[i].binding == TEXTURES_BINDING)
            graphicsPipelineLayout.descriptorBindingFlags[i] = vk::DescriptorBindingFlagBits::ePartiallyBound | vk::DescriptorBindingFlagBits::eVariableDescriptorCount | vk::DescriptorBindingFlagBits::eUpdateAfterBind;
    }
}

void StaticMeshGraphicsPipeline::buildTerrainTessLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& tess)
{
    const PipelineVariant& ground = main.additionalVariants[(size_t)RendererVKLayout::EPipelineIndex::TerrainLit - 1];

    tess.vertexLayoutInfo = main.vertexLayoutInfo;
    tess.descriptorSetLayoutBindings = main.descriptorSetLayoutBindings;
    tess.descriptorBindingFlags = main.descriptorBindingFlags;
    tess.pushConstantRanges = main.pushConstantRanges;
    tess.indirectBindable = false;
    tess.patchControlPoints = 3;
    tess.motionTarget = true; // the opaque family; the terrain is static, so neither variant writes it

    // The VS's TERRAIN_TESS path hands control points on instead of projecting.
    oc::vector<ShaderDefine> tessDefines = { { "TERRAIN_TESS", "1" } };
    if (m_stereo)
        tessDefines.push_back({ "STEREO", "1" });
    const auto source = [&](const char* path) {
        return ShaderSource{ .text = FileSystem::readFileStr(path), .debugFilePath = path, .defines = tessDefines };
    };
    tess.vertexShader = ShaderSource{ .text = ground.vertexShader.text, .debugFilePath = ground.vertexShader.debugFilePath, .defines = tessDefines };
    tess.tessControlShader = source("Shaders/Terrain/terrain_tess.tcs.glsl");
    tess.tessEvalShader = source("Shaders/Terrain/terrain_tess.tes.glsl");

    // The ground only (layout defaults: opaque, depth write, back-face culled). TERRAIN_TESS on the fragment
    // shader too: it lights from the evaluation stage's undisplaced position. The film is NEVER tessellated: it
    // draws untessellated over every chunk (variant 11), lifted to its water level in the terrain VS.
    tess.fragmentShader = ground.fragmentShader;
    tess.fragmentShader.defines.push_back({ "TERRAIN_TESS", "1" });
    tess.polygonMode = ground.polygonMode;
}

void StaticMeshGraphicsPipeline::buildGrassLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& grass)
{
    grass.descriptorSetLayoutBindings = main.descriptorSetLayoutBindings;
    grass.descriptorBindingFlags = main.descriptorBindingFlags;
    grass.pushConstantRanges = main.pushConstantRanges;
    grass.indirectBindable = false;
    grass.motionTarget = true; // the opaque family; the wind moves the blades
    grass.writeMotion = true;
    grass.cullMode = vk::CullModeFlagBits::eNone; // two-sided blades
    grass.polygonMode = main.polygonMode;

    // The patch record (RendererVKLayout::GrassPatchGpu), one per draw: firstInstance = its slot.
    grass.vertexLayoutInfo.bindingDescriptions.push_back(vk::VertexInputBindingDescription{
        .binding = 0, .stride = sizeof(RendererVKLayout::GrassPatchGpu), .inputRate = vk::VertexInputRate::eInstance });
    grass.vertexLayoutInfo.attributeDescriptions.push_back(vk::VertexInputAttributeDescription{
        .location = 0, .binding = 0, .format = vk::Format::eR32G32B32A32Sfloat, .offset = offsetof(RendererVKLayout::GrassPatchGpu, origin) });
    grass.vertexLayoutInfo.attributeDescriptions.push_back(vk::VertexInputAttributeDescription{
        .location = 1, .binding = 0, .format = vk::Format::eR32G32B32A32Uint, .offset = offsetof(RendererVKLayout::GrassPatchGpu, firstVertex) });
    // The corners' ground white (the blades' snow): the main pass only - the near casters' VS has no colour.
    grass.vertexLayoutInfo.attributeDescriptions.push_back(vk::VertexInputAttributeDescription{
        .location = 2, .binding = 0, .format = vk::Format::eR32Uint, .offset = offsetof(RendererVKLayout::GrassPatchGpu, snow) });

    const auto source = [](const char* path, const oc::vector<ShaderDefine>& defines) {
        return ShaderSource{ .text = FileSystem::readFileStr(path), .debugFilePath = path, .defines = defines };
    };
    grass.vertexShader = source("Shaders/Terrain/grass.vs.glsl", {});
    // The lit core's baked defines (LIT_RT_*, the debug overlays), as the lit fragment has them.
    grass.fragmentShader = source("Shaders/Terrain/grass.fs.glsl",main.fragmentShader.defines);
}

void StaticMeshGraphicsPipeline::buildClutterLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& clutter, bool flowers)
{
    using namespace RendererVKLayout;
    clutter.descriptorSetLayoutBindings = main.descriptorSetLayoutBindings;
    clutter.descriptorBindingFlags = main.descriptorBindingFlags;
    clutter.pushConstantRanges = main.pushConstantRanges;
    clutter.indirectBindable = false;
    clutter.motionTarget = true; // the opaque family; the wind moves the flowers
    clutter.writeMotion = true;  // the rigid meshes are static, but write the NO-AO flag (motionVectorNoAo)
    clutter.cullMode = vk::CullModeFlagBits::eNone; // two-sided petals; the branch ends are open
    clutter.polygonMode = main.polygonMode;

    // The rigid meshes: binding 0 = the mesh's vertices, binding 1 = the record (instance rate, firstInstance = the
    // bucket's range). The flowers: binding 0 = the record only.
    auto& bindings = clutter.vertexLayoutInfo.bindingDescriptions;
    auto& attributes = clutter.vertexLayoutInfo.attributeDescriptions;
    const uint32 instanceBinding = flowers ? 0 : 1;
    const uint32 firstInstanceLocation = flowers ? 0 : 2;
    if (!flowers)
    {
        bindings.push_back(vk::VertexInputBindingDescription{ .binding = 0, .stride = sizeof(ClutterVertexGpu), .inputRate = vk::VertexInputRate::eVertex });
        attributes.push_back(vk::VertexInputAttributeDescription{ .location = 0, .binding = 0, .format = vk::Format::eR32G32B32A32Sfloat, .offset = offsetof(ClutterVertexGpu, posAo) });
        attributes.push_back(vk::VertexInputAttributeDescription{ .location = 1, .binding = 0, .format = vk::Format::eR32G32B32A32Sfloat, .offset = offsetof(ClutterVertexGpu, normalPart) });
        attributes.push_back(vk::VertexInputAttributeDescription{ .location = 5, .binding = 0, .format = vk::Format::eR32G32B32A32Sfloat, .offset = offsetof(ClutterVertexGpu, uv) });
    }
    bindings.push_back(vk::VertexInputBindingDescription{ .binding = instanceBinding, .stride = sizeof(ClutterInstanceGpu), .inputRate = vk::VertexInputRate::eInstance });
    attributes.push_back(vk::VertexInputAttributeDescription{ .location = firstInstanceLocation, .binding = instanceBinding, .format = vk::Format::eR32G32B32A32Sfloat, .offset = offsetof(ClutterInstanceGpu, posScale) });
    attributes.push_back(vk::VertexInputAttributeDescription{ .location = firstInstanceLocation + 1, .binding = instanceBinding, .format = vk::Format::eR32G32B32A32Uint, .offset = offsetof(ClutterInstanceGpu, data) });
    attributes.push_back(vk::VertexInputAttributeDescription{ .location = firstInstanceLocation + 2, .binding = instanceBinding, .format = vk::Format::eR32G32B32A32Uint, .offset = offsetof(ClutterInstanceGpu, look) });

    const auto source = [](const char* path, const oc::vector<ShaderDefine>& defines) {
        return ShaderSource{ .text = FileSystem::readFileStr(path), .debugFilePath = path, .defines = defines };
    };
    clutter.vertexShader = source(flowers ? "Shaders/Clutter/clutter_flower.vs.glsl" : "Shaders/Clutter/clutter.vs.glsl", {});
    // The lit core's baked defines (LIT_RT_*, the debug overlays), as the lit fragment has them.
    clutter.fragmentShader = source(flowers ? "Shaders/Clutter/clutter_flower.fs.glsl" : "Shaders/Clutter/clutter.fs.glsl", main.fragmentShader.defines);
}

void StaticMeshGraphicsPipeline::buildSnowCapLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& caps)
{
    caps.descriptorSetLayoutBindings = main.descriptorSetLayoutBindings;
    caps.descriptorBindingFlags = main.descriptorBindingFlags;
    caps.pushConstantRanges = main.pushConstantRanges;
    caps.indirectBindable = false;
    caps.motionTarget = true;  // the opaque family
    caps.writeMotion = false;  // static: the camera reprojects
    caps.cullMode = vk::CullModeFlagBits::eNone; // the quads' winding is not relied on (their undersides lie inside the tops)
    caps.polygonMode = main.polygonMode;
    const auto source = [](const char* path, const oc::vector<ShaderDefine>& defines) {
        return ShaderSource{ .text = FileSystem::readFileStr(path), .debugFilePath = path, .defines = defines };
    };
    caps.vertexShader = source("Shaders/Terrain/snow_cap.vs.glsl", {});
    // The lit core's baked defines (LIT_RT_*, the debug overlays), as the lit fragment has them.
    caps.fragmentShader = source("Shaders/Terrain/snow_cap.fs.glsl", main.fragmentShader.defines);
}

void StaticMeshGraphicsPipeline::buildTreeVoxelMarchLayout(const GraphicsPipelineLayout& main, GraphicsPipelineLayout& march, bool far)
{
    march.descriptorSetLayoutBindings = main.descriptorSetLayoutBindings;
    march.descriptorBindingFlags = main.descriptorBindingFlags;
    march.pushConstantRanges = main.pushConstantRanges;
    march.indirectBindable = false;
    // Built against SceneColor's VOXEL MARCH pass: ONE colour attachment, the hit target (RG32UI: no blend), + the scene
    // depth, tested and written (the layout's reversed-Z defaults). Always filled: a tree's voxels are a volume, not a mesh.
    march.cullMode = vk::CullModeFlagBits::eNone; // a screen rectangle, built from the box's bottom quad: no winding to rely on
    // "Trees/Voxel march shading rate": set per draw (setVoxelMarchShadingRate), so a change only re-records.
    march.dynamicShadingRate = true;

    // Binding 0 = the mesh mega-buffer's MeshVertex (as the main layout); the far trees: binding 1 =
    // TreeVoxelFarPipeline::InstanceGpu (the near tier reads the main cull's instance at its draw slot).
    auto& bindings = march.vertexLayoutInfo.bindingDescriptions;
    auto& attributes = march.vertexLayoutInfo.attributeDescriptions;
    bindings.push_back(vk::VertexInputBindingDescription{ .binding = 0, .stride = sizeof(RendererVKLayout::MeshVertex), .inputRate = vk::VertexInputRate::eVertex });
    attributes.push_back(vk::VertexInputAttributeDescription{ .location = 0, .binding = 0, .format = vk::Format::eR32G32B32A32Sfloat, .offset = offsetof(RendererVKLayout::MeshVertex, positionU) });
    attributes.push_back(vk::VertexInputAttributeDescription{ .location = 1, .binding = 0, .format = vk::Format::eR32G32B32A32Sfloat, .offset = offsetof(RendererVKLayout::MeshVertex, normalV) });
    attributes.push_back(vk::VertexInputAttributeDescription{ .location = 2, .binding = 0, .format = vk::Format::eR32G32B32A32Sfloat, .offset = offsetof(RendererVKLayout::MeshVertex, tangent) });
    if (far)
    {
        using Instance = TreeVoxelFarPipeline::InstanceGpu;
        bindings.push_back(vk::VertexInputBindingDescription{ .binding = 1, .stride = sizeof(Instance), .inputRate = vk::VertexInputRate::eInstance });
        attributes.push_back(vk::VertexInputAttributeDescription{ .location = 4, .binding = 1, .format = vk::Format::eR32G32B32A32Sfloat, .offset = offsetof(Instance, posScale) });
        attributes.push_back(vk::VertexInputAttributeDescription{ .location = 5, .binding = 1, .format = vk::Format::eR32G32B32A32Uint, .offset = offsetof(Instance, yaw) });
    }

    const auto source = [](const char* path, const oc::vector<ShaderDefine>& defines) {
        return ShaderSource{ .text = FileSystem::readFileStr(path), .debugFilePath = path, .defines = defines };
    };
    oc::vector<ShaderDefine> defines;
    if (m_stereo)
        defines.push_back({ "STEREO", "1" });
    march.fragmentShader = source("Shaders/Trees/tree_voxel_march.fs.glsl", defines);
    if (far)
        march.vertexShader = source("Shaders/Trees/tree_voxel_far.vs.glsl", defines);
    else
    {
        defines.push_back({ "TREE_VOXEL", "1" });
        march.vertexShader = source("Shaders/Mesh/instanced_indirect.vs.glsl", defines);
    }
}

// The voxel march pass's pipelines: the near tier's always, the far voxel trees' on the desktop.
void StaticMeshGraphicsPipeline::buildTreeVoxelMarch(const GraphicsPipelineLayout& main, bool reload)
{
    if (!m_voxelMarchPass)
        return;
    const auto build = [&](GraphicsPipeline& pipeline, bool& built, bool far, const char* name) {
        GraphicsPipelineLayout layout;
        buildTreeVoxelMarchLayout(main, layout, far);
        if (!reload || !built)
            built = pipeline.initialize(m_voxelMarchPass, layout);
        else if (!pipeline.reloadShaders(m_voxelMarchPass, layout))
            printf("StaticMeshGraphicsPipeline: %s shader reload failed, keeping previous pipeline\n", name);
    };
    build(m_treeVoxelMarchPipeline, m_treeVoxelMarchBuilt, false, "tree voxel march");
    if (!m_stereo)
        build(m_treeVoxelFarPipeline, m_treeVoxelFarBuilt, true, "far voxel trees");
}

// The desktop-only pipelines built from the main layout: the grass blades, the rigid clutter, the flowers.
void StaticMeshGraphicsPipeline::buildDesktopExtras(const GraphicsPipelineLayout& main, bool reload)
{
    const auto build = [&](GraphicsPipeline& pipeline, bool& built, GraphicsPipelineLayout& layout, const char* name) {
        if (!reload || !built)
            built = pipeline.initialize(m_renderPass, layout);
        else if (!pipeline.reloadShaders(m_renderPass, layout))
            printf("StaticMeshGraphicsPipeline: %s shader reload failed, keeping previous pipeline\n", name);
    };
    GraphicsPipelineLayout grassLayout, grassSimpleLayout, clutterLayout, flowerLayout, texturedFlowerLayout, snowCapLayout;
    buildSnowCapLayout(main, snowCapLayout);
    build(m_snowCapPipeline, m_snowCapBuilt, snowCapLayout, "snow caps");
    buildGrassLayout(main, grassLayout);
    // The far rings' pipeline: the same layout and vertex shader, the fragment shader's simple shading.
    buildGrassLayout(main, grassSimpleLayout);
    grassSimpleLayout.fragmentShader.defines.push_back(ShaderDefine{ "GRASS_SIMPLE", "1" });
    buildClutterLayout(main, clutterLayout, false);
    buildClutterLayout(main, flowerLayout, true);
    buildClutterLayout(main, texturedFlowerLayout, true);
    texturedFlowerLayout.fragmentShader.defines.push_back(ShaderDefine{ "CLUTTER_TEXTURED", "1" });
    build(m_grassPipeline, m_grassBuilt, grassLayout, "grass");
    build(m_grassSimplePipeline, m_grassSimpleBuilt, grassSimpleLayout, "grass (simple)");
    build(m_clutterPipeline, m_clutterBuilt, clutterLayout, "clutter");
    build(m_flowerPipeline, m_flowerBuilt, flowerLayout, "flower");
    build(m_texturedFlowerPipeline, m_texturedFlowerBuilt, texturedFlowerLayout, "textured flower");
}

void StaticMeshGraphicsPipeline::updateTextureDescriptor(vk::DescriptorSet descriptorSet, uint32 slotIdx, vk::ImageView view)
{
    // Streamed texture slot rewrite (same recorded-once CB situation as the AO/TLAS bindings above).
    vk::DescriptorImageInfo imageInfo{ .sampler = m_sampler.getSampler(), .imageView = view, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = TEXTURES_BINDING, .dstArrayElement = slotIdx, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateCloudShadowDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView shadowView, vk::Sampler shadowSampler)
{
    // The cloud Beer shadow map (22): one image for life, GENERAL, rewritten in place by CloudPipeline::recordShadow.
    vk::DescriptorImageInfo imageInfo{ .sampler = shadowSampler, .imageView = shadowView, .imageLayout = vk::ImageLayout::eGeneral };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 22, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateSmokeShadowDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView shadowView, vk::Sampler shadowSampler)
{
    // The smoke's sun optical-depth volume (27): one image for life, GENERAL, rewritten in place by SmokePipeline::recordShadow.
    vk::DescriptorImageInfo imageInfo{ .sampler = shadowSampler, .imageView = shadowView, .imageLayout = vk::ImageLayout::eGeneral };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 27, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateSkyMapDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView skyView, vk::Sampler skySampler)
{
    // The GI sky bake (20) is rewritten every frame by GIProbePipeline::recordSkyMap and lives in GENERAL;
    // the ocean / terrain-film mirror rays and the constant skyRadiance(up) ambient sample it.
    vk::DescriptorImageInfo imageInfo{ .sampler = skySampler, .imageView = skyView, .imageLayout = vk::ImageLayout::eGeneral };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 20, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateTerrainHeightDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView terrainView, vk::Sampler terrainSampler)
{
    // Refreshed every frame (UPDATE_AFTER_BIND): the terrain-data cascades (19) are a ping-pong pair
    // whose active image swaps when the CPU re-bakes it, without touching the cached draw CBs. The
    // ocean VS/FS read them for water depth/level.
    vk::DescriptorImageInfo imageInfo{ .sampler = terrainSampler, .imageView = terrainView, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 19, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateFactionMapDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView factionView, vk::Sampler factionSampler)
{
    // The game's faction layer (24): a ping-pong pair like the terrain-data cascades, swapped when the game sends a new copy.
    vk::DescriptorImageInfo imageInfo{ .sampler = factionSampler, .imageView = factionView, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 24, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateTerrainWetnessDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView wetView, vk::Sampler wetSampler)
{
    // The wetness clipmap (18) is written in place by the wetness compute pass and lives in GENERAL for
    // its whole life; the terrain fragment shader texelFetches it (terrain_wetness.inc.glsl).
    vk::DescriptorImageInfo imageInfo{ .sampler = wetSampler, .imageView = wetView, .imageLayout = vk::ImageLayout::eGeneral };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 18, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateAODescriptor(vk::DescriptorSet descriptorSet, vk::ImageView aoView, vk::Sampler aoSampler)
{
    // The cached draw command buffer binds this set by handle, so the AO image binding is rewritten when
    // the slot re-records: it points at the PREVIOUS slot's denoised AO image (the forward pass reads
    // last frame's AO, reprojected). The AO images stay in GENERAL layout (written by the compute
    // denoise, sampled here).
    vk::DescriptorImageInfo imageInfo{ .sampler = aoSampler, .imageView = aoView, .imageLayout = vk::ImageLayout::eGeneral };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 13, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateTlasDescriptor(vk::DescriptorSet descriptorSet, vk::AccelerationStructureKHR tlas)
{
    // Same recorded-once CB situation as the AO image: the TLAS is double-buffered and rebuilt every frame
    // (its handle can change on resize), so the binding is refreshed per frame via UPDATE_AFTER_BIND.
    vk::WriteDescriptorSetAccelerationStructureKHR asInfo{ .accelerationStructureCount = 1, .pAccelerationStructures = &tlas };
    vk::WriteDescriptorSet write{ .pNext = &asInfo, .dstSet = descriptorSet, .dstBinding = 11, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eAccelerationStructureKHR };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::initialize(vk::RenderPass renderPass, vk::RenderPass voxelMarchPass, uint32 maxUniqueMeshes, uint32 maxTextures, bool stereo)
{
    m_renderPass = renderPass;
    m_voxelMarchPass = voxelMarchPass;
    m_stereo = stereo;
    recreateSampler();

    GraphicsPipelineLayout graphicsPipelineLayout;
    buildPipelineLayout(graphicsPipelineLayout, maxTextures);
    m_graphicsPipeline.initialize(renderPass, graphicsPipelineLayout);
    if (m_terrainTess)
    {
        GraphicsPipelineLayout terrainTessLayout;
        buildTerrainTessLayout(graphicsPipelineLayout, terrainTessLayout);
        m_terrainTessBuilt = m_terrainTessPipeline.initialize(renderPass, terrainTessLayout);
    }
    if (!m_stereo)
        buildDesktopExtras(graphicsPipelineLayout, false);
    buildTreeVoxelMarch(graphicsPipelineLayout, false);

    createExecutionSets();
    m_indirectCommandsLayout.initialize("StaticMesh.dgcLayout", m_graphicsPipeline.getPipelineLayout(),
        vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment);

    createPreprocessBuffers(maxUniqueMeshes);
}

void StaticMeshGraphicsPipeline::createExecutionSets()
{
    m_indirectExecutionSet.destroy();
    m_transparentExecutionSet.destroy();
    // The sky is drawn directly (record), never by a sequence; so are the trees' voxel tier (it writes FragDepth, which
    // the set's other pipelines do not) and the terrain film (in the transparent mask, its own list).
    constexpr uint32 skyBit = 1u << (uint32)RendererVKLayout::EPipelineIndex::Sky;
    constexpr uint32 voxelBit = 1u << (uint32)RendererVKLayout::EPipelineIndex::LitTreeVoxel;
    m_indirectExecutionSet.initialize(m_graphicsPipeline, "StaticMesh.executionSet", ~(RendererVKLayout::PIPELINE_TRANSPARENT_MASK | skyBit | voxelBit));
    m_transparentExecutionSet.initialize(m_graphicsPipeline, "StaticMesh.executionSetTransparent", RendererVKLayout::PIPELINE_TRANSPARENT_MASK);
}

void StaticMeshGraphicsPipeline::resizeMeshCapacity(uint32 maxUniqueMeshes)
{
    createPreprocessBuffers(maxUniqueMeshes);
}

void StaticMeshGraphicsPipeline::createPreprocessBuffers(uint32 maxUniqueMeshes)
{
    // Size the preprocess scratch buffer for the worst case (one sequence per unique mesh), the larger of the
    // two execution sets' needs. The requirement also depends on the sets' PIPELINES (the wireframe variants need
    // 1 MB more than the fill ones at 85 MB), so reloadShaders asks again after it rebuilds the sets - it used
    // to keep the old size, and the execute then failed VUID-VkGeneratedCommandsInfoEXT-preprocessSize-11071.
    // GROW-ONLY: a requirement the buffers already cover keeps them (a reload does not reallocate 4 x 85 MB).
    // The GPU is idle here (initialize, a mesh-capacity growth, a shader reload), and the caller re-records.
    // The opaque scratch also holds the shadow pass's requirement (reserveOpaquePreprocess).
    m_maxUniqueMeshes = maxUniqueMeshes;
    vk::DeviceSize required = 0;
    for (const IndirectExecutionSet* executionSet : { &m_indirectExecutionSet, &m_transparentExecutionSet })
    {
        vk::GeneratedCommandsMemoryRequirementsInfoEXT memReqInfo{
            .indirectExecutionSet = executionSet->getHandle(),
            .indirectCommandsLayout = m_indirectCommandsLayout.getHandle(),
            .maxSequenceCount = maxUniqueMeshes,
            .maxDrawCount = maxUniqueMeshes,
        };
        vk::MemoryRequirements2 memReq;
        Globals::device.getDevice().getGeneratedCommandsMemoryRequirementsEXT(&memReqInfo, &memReq);
        required = oc::max(required, memReq.memoryRequirements.size);
    }
    // Separate scratch per pass so the opaque and transparent executes (one render pass) don't alias preprocess memory.
    constexpr vk::BufferUsageFlags2 usage = vk::BufferUsageFlagBits2::ePreprocessBufferEXT | vk::BufferUsageFlagBits2::eShaderDeviceAddress;
    if (required > m_preprocessSize)
    {
        m_preprocessSize = required;
        for (Buffer& buffer : m_transparentPreprocessBuffers)
            buffer.initialize(m_preprocessSize, usage, vk::MemoryPropertyFlagBits::eDeviceLocal, false, "StaticMesh.dgcPreprocessTransparent");
    }
    const vk::DeviceSize opaqueRequired = oc::max(m_preprocessSize, m_sharedPreprocessSize);
    if (opaqueRequired > m_opaquePreprocessSize)
    {
        m_opaquePreprocessSize = opaqueRequired;
        for (Buffer& buffer : m_preprocessBuffers)
            buffer.initialize(m_opaquePreprocessSize, usage, vk::MemoryPropertyFlagBits::eDeviceLocal, false, "StaticMesh.dgcPreprocess");
    }
}

void StaticMeshGraphicsPipeline::reserveOpaquePreprocess(vk::DeviceSize size)
{
    m_sharedPreprocessSize = oc::max(m_sharedPreprocessSize, size);
    createPreprocessBuffers(m_maxUniqueMeshes);
}

void StaticMeshGraphicsPipeline::reloadShaders(vk::RenderPass renderPass, vk::RenderPass voxelMarchPass, uint32 maxTextures)
{
    // sceneColor's render passes are recreated on window resize, so refresh the cached handles rather than
    // reloading against the (possibly dangling) ones captured at initialize().
    m_renderPass = renderPass;
    m_voxelMarchPass = voxelMarchPass;
    if (!m_renderPass)
        return;

    GraphicsPipelineLayout graphicsPipelineLayout;
    buildPipelineLayout(graphicsPipelineLayout, maxTextures);
    if (!m_graphicsPipeline.reloadShaders(m_renderPass, graphicsPipelineLayout))
    {
        printf("StaticMeshGraphicsPipeline: shader reload failed, keeping previous pipeline\n");
        return;
    }
    // The tess pipeline only while tessellation is on (off: kept as last built, never recorded).
    if (m_terrainTess)
    {
        GraphicsPipelineLayout terrainTessLayout;
        buildTerrainTessLayout(graphicsPipelineLayout, terrainTessLayout);
        if (!m_terrainTessBuilt)
            m_terrainTessBuilt = m_terrainTessPipeline.initialize(m_renderPass, terrainTessLayout);
        else if (!m_terrainTessPipeline.reloadShaders(m_renderPass, terrainTessLayout))
            printf("StaticMeshGraphicsPipeline: terrain tess shader reload failed, keeping previous pipeline\n");
    }
    if (!m_stereo)
        buildDesktopExtras(graphicsPipelineLayout, true);
    buildTreeVoxelMarch(graphicsPipelineLayout, true);

    createExecutionSets();
    createPreprocessBuffers(m_maxUniqueMeshes); // the new sets' pipelines can need more scratch
}

void StaticMeshGraphicsPipeline::record(CommandBuffer& commandBuffer, uint32 frameIdx, RecordParams& params, RecordPhase phase)
{
    // The set's contents: written by the OPAQUE phase (the first of a frame slot's three), bound by all of them.
    oc::array<DescriptorSetUpdateInfo, 22> graphicsDescriptorSetUpdateInfos
    {
        DescriptorSetUpdateInfo{
            .binding = 0,
            .type = vk::DescriptorType::eUniformBuffer,
            .bufferInfos = {
                vk::DescriptorBufferInfo {
                    .buffer = params.ubo.getBuffer(),
                    .range = RendererVKLayout::UBO_RANGE,
                }
            }
        },
        DescriptorSetUpdateInfo{
            .binding = 1,
            .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = {
                vk::DescriptorBufferInfo {
                    .buffer = params.meshInstanceBuffer.getBuffer(),
                    .range = params.meshInstanceBuffer.getSize(),
                }
            }
        },
        DescriptorSetUpdateInfo{
            .binding = 2,
            .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = {
                vk::DescriptorBufferInfo {
                    .buffer = params.materialInfoBuffer.getBuffer(),
                    .range = params.materialInfoBuffer.getSize(),
                }
            }
        },
        DescriptorSetUpdateInfo{
            .binding = 4,
            .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = {
                vk::DescriptorBufferInfo {
                    .buffer = params.lightInfosBuffer.getBuffer(),
                    .range = params.lightInfosBuffer.getSize(),
                }
            }
        },
        DescriptorSetUpdateInfo{
            .binding = 5,
            .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = {
                vk::DescriptorBufferInfo {
                    .buffer = params.lightGridsBuffer.getBuffer(),
                    .range = params.lightGridsBuffer.getSize(),
                }
            }
        },
        DescriptorSetUpdateInfo{
            .binding = 6,
            .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = {
                vk::DescriptorBufferInfo {
                    .buffer = params.lightTableBuffer.getBuffer(),
                    .range = params.lightTableBuffer.getSize(),
                }
            }
        },
        DescriptorSetUpdateInfo{ // FFT ocean displacement/gradient maps (VS displacement + FS shading)
            .binding = 7,
            .type = vk::DescriptorType::eCombinedImageSampler,
            .imageInfos = {
                vk::DescriptorImageInfo {
                    .sampler = params.oceanMapsSampler,
                    .imageView = params.oceanMapsView,
                    .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                }
            }
        },
        DescriptorSetUpdateInfo{
            .binding = 8,
            .type = vk::DescriptorType::eCombinedImageSampler,
            .imageInfos = {
                vk::DescriptorImageInfo {
                    .sampler = params.shadowMapSampler,
                    .imageView = params.shadowMapView,
                    .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                }
            }
        },
        DescriptorSetUpdateInfo{
            .binding = 9,
            .type = vk::DescriptorType::eCombinedImageSampler,
            .imageInfos = {
                vk::DescriptorImageInfo {
                    .sampler = params.shadowMapDepthSampler,
                    .imageView = params.shadowMapView,
                    .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                }
            }
        },
        DescriptorSetUpdateInfo{
            .binding = 10,
            .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = { vk::DescriptorBufferInfo { .buffer = params.giGridDataBuffer.getBuffer(), .range = params.giGridDataBuffer.getSize() } }
        },
        DescriptorSetUpdateInfo{
            .binding = 12,
            .type = vk::DescriptorType::eCombinedImageSampler,
            .imageInfos = {
                vk::DescriptorImageInfo {
                    // LAST frame's scene depth: the other slot's image, parked in its sampled layout.
                    .sampler = params.prevDepthSampler,
                    .imageView = params.prevDepthView,
                    .imageLayout = SCENE_DEPTH_SAMPLED_LAYOUT,
                }
            }
        },
        DescriptorSetUpdateInfo{
            .binding = 14,
            .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = { vk::DescriptorBufferInfo { .buffer = params.vertexBuffer.getBuffer(), .range = params.vertexBuffer.getSize() } }
        },
        DescriptorSetUpdateInfo{
            .binding = 15,
            .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = { vk::DescriptorBufferInfo { .buffer = params.indexBuffer.getBuffer(), .range = params.indexBuffer.getSize() } }
        },
        DescriptorSetUpdateInfo{
            .binding = 16,
            .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = { vk::DescriptorBufferInfo { .buffer = params.meshInfoBuffer.getBuffer(), .range = params.meshInfoBuffer.getSize() } }
        },
        DescriptorSetUpdateInfo{
            .binding = 17,
            .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = { vk::DescriptorBufferInfo { .buffer = params.rtMeshInstancesBuffer.getBuffer(), .range = params.rtMeshInstancesBuffer.getSize() } }
        },
        DescriptorSetUpdateInfo{ // [15] the near grass cascade
            .binding = 23,
            .type = vk::DescriptorType::eCombinedImageSampler,
            .imageInfos = { vk::DescriptorImageInfo{ .sampler = params.grassNearShadowSampler, .imageView = params.grassNearShadowView,
                .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal } }
        },
        DescriptorSetUpdateInfo{ // [16] the bound tree set's type table (a change of the set re-records)
            .binding = 3,
            .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = { vk::DescriptorBufferInfo { .buffer = params.treeTypesBuffer.getBuffer(), .range = params.treeTypesBuffer.getSize() } }
        },
        DescriptorSetUpdateInfo{ // [17] the texture array
            .binding = TEXTURES_BINDING,
            .type = vk::DescriptorType::eCombinedImageSampler,
        },
        DescriptorSetUpdateInfo{ // [18] the voxel hit target (the voxel lighting's fetch)
            .binding = 25,
            .type = vk::DescriptorType::eCombinedImageSampler,
            .imageInfos = { vk::DescriptorImageInfo{ .sampler = params.voxelHitSampler, .imageView = params.voxelHitView,
                .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal } }
        },
        DescriptorSetUpdateInfo{ // [19] the far voxel trees' sorted records (VR: none - a bound buffer nothing indexes)
            .binding = 26,
            .type = vk::DescriptorType::eStorageBuffer,
            .bufferInfos = { vk::DescriptorBufferInfo { .buffer = (params.treeVoxelFar ? *params.treeVoxelFar->instances : params.treeTypesBuffer).getBuffer(),
                .range = vk::WholeSize } }
        },
        DescriptorSetUpdateInfo{}, // [20] + [21] the GI volume cascades + sky: written only while it exists
        DescriptorSetUpdateInfo{},
    };
    if (!params.giVolume.empty())
        params.giVolume.fillUpdates(21, graphicsDescriptorSetUpdateInfos[20], graphicsDescriptorSetUpdateInfos[21]);
    const size_t numUpdates = params.giVolume.empty() ? 20 : 22;

    const size_t numTextures = Globals::textureManager.getNumTextures();
    for (uint16 texIdx = 0; texIdx < (uint16)numTextures; ++texIdx)
    {
        graphicsDescriptorSetUpdateInfos[17].imageInfos.push_back(
            vk::DescriptorImageInfo{
                .sampler = m_sampler.getSampler(),
                .imageView = Globals::textureManager.getViewForDescriptor(texIdx), // freed slots -> fallback
                .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            }
        );
    }

    vk::CommandBuffer vkCommandBuffer = commandBuffer.getCommandBuffer();
    vk::DescriptorSet descriptorSet = params.descriptorSet.getDescriptorSet();
    if (phase == RecordPhase::Opaque)
        commandBuffer.cmdUpdateDescriptorSets(m_graphicsPipeline.getPipelineLayout(), vk::PipelineBindPoint::eGraphics, descriptorSet,
            oc::span<DescriptorSetUpdateInfo>(graphicsDescriptorSetUpdateInfos.data(), numUpdates));
    // Pipeline, set, view index and vertex/index buffers: bound again after every generated-commands execute,
    // which leaves the graphics state it bound undefined.
    const auto bindForDraws = [&](vk::Pipeline pipeline, vk::PipelineLayout layout)
    {
        vkCommandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
        vkCommandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, layout, 0, 1, &descriptorSet, 0, nullptr);
        if (m_stereo) // select the eye matrix/view pos for the draws (every stage that reads a view)
            vkCommandBuffer.pushConstants(layout, VIEW_PUSH_STAGES, 0, sizeof(uint32), &params.viewIndex);
        vkCommandBuffer.bindVertexBuffers(0, { params.vertexBuffer.getBuffer() }, { 0 });
        vkCommandBuffer.bindIndexBuffer(params.indexBuffer.getBuffer(), 0, vk::IndexType::eUint32);
    };
    // THE STAGE'S DRAW GROUPS AS NSIGHT SUB-RANGES ("Renderer/Label static mesh draws"; a change re-records): each group
    // below opens its debug label, which closes the group before it. Labels only, no GpuProfiler scope: its timestamp
    // queries are per frame, and this command buffer is cached. Every group records at least a bind and a draw, so no
    // range is empty of commands; a group that draws nothing this frame (a count of 0) is a range with no workload.
    const bool labelDraws = Globals::settings.renderer.labelStaticMeshDraws;
    bool labelOpen = false;
    const auto closeDrawGroup = [&]()
    {
        if (labelOpen)
            Globals::device.endDebugLabel(vkCommandBuffer);
        labelOpen = false;
    };
    const auto drawGroup = [&](const char* name)
    {
        if (!labelDraws)
            return;
        closeDrawGroup();
        Globals::device.beginDebugLabel(vkCommandBuffer, name);
        labelOpen = true;
    };

    // Plain indexed indirect draws over one of the cull's compacted sequence lists (offset 4 skips the pipelineIndex word).
    constexpr vk::DeviceSize sequenceStride = sizeof(RendererVKLayout::IndirectDrawSequence);
    const auto drawSequences = [&](vk::Pipeline pipeline, vk::PipelineLayout layout, Buffer& sequences, uint32 countIdx)
    {
        bindForDraws(pipeline, layout);
        vkCommandBuffer.drawIndexedIndirectCount(sequences.getBuffer(), offsetof(RendererVKLayout::IndirectDrawSequence, indexCount),
            params.drawCountBuffer.getBuffer(), countIdx * sizeof(uint32), (uint32)(sequences.getSize() / sequenceStride), (uint32)sequenceStride);
    };

    // ---- THE VOXEL MARCH PASS (SceneColor's: the scene depth + the voxel hit target) ----
    // The trees' VOXEL tier, after every other opaque draw of the scene: a tree the scene hides is rejected by early depth
    // before it marches. The near tier (the main cull's voxel list), then the FAR voxel trees (TreeVoxelFarPipeline: one
    // indexed indirect draw per voxel mesh over its sorted records, the record instance-rate at binding 1; the unused
    // buckets draw 0 instances). Both draw the box mesh's first quad, as a screen rectangle.
    if (phase == RecordPhase::VoxelMarch)
    {
        // THE MARCH'S SHADING RATE ("Trees/Voxel march shading rate"; dynamic state of both march pipelines, set after each
        // bind): one march per 2 x 1 or 2 x 2 pixels. Its hit word, its distance and its depth go to every pixel of the
        // fragment; the lighting finds the hit on each pixel's own ray (a hit voxel that reads empty there: a neutral leaf).
        const auto setMarchRate = [&]()
        {
            if (!Globals::device.supportsFragmentShadingRate())
                return;
            const int rate = Globals::settings.foliage.voxelMarchRate;
            const vk::Extent2D size{ rate >= 1 ? 2u : 1u, rate >= 2 ? 2u : 1u };
            const vk::FragmentShadingRateCombinerOpKHR keep[2] = { vk::FragmentShadingRateCombinerOpKHR::eKeep, vk::FragmentShadingRateCombinerOpKHR::eKeep };
            vkCommandBuffer.setFragmentShadingRateKHR(&size, keep);
        };
        if (m_treeVoxelMarchBuilt)
        {
            drawGroup("Tree voxels");
            bindForDraws(m_treeVoxelMarchPipeline.getPipeline(), m_treeVoxelMarchPipeline.getPipelineLayout());
            setMarchRate();
            vkCommandBuffer.drawIndexedIndirectCount(params.treeVoxelCommandBuffer.getBuffer(), offsetof(RendererVKLayout::IndirectDrawSequence, indexCount),
                params.drawCountBuffer.getBuffer(), 4 * sizeof(uint32), (uint32)(params.treeVoxelCommandBuffer.getSize() / sequenceStride), (uint32)sequenceStride);
        }
        if (params.treeVoxelFar && m_treeVoxelFarBuilt)
        {
            drawGroup("Far voxel trees");
            const TreeVoxelFarPipeline::Draw& far = *params.treeVoxelFar;
            vkCommandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, m_treeVoxelFarPipeline.getPipeline());
            setMarchRate();
            vkCommandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, m_treeVoxelFarPipeline.getPipelineLayout(), 0, 1, &descriptorSet, 0, nullptr);
            if (m_stereo)
                vkCommandBuffer.pushConstants(m_treeVoxelFarPipeline.getPipelineLayout(), VIEW_PUSH_STAGES, 0, sizeof(uint32), &params.viewIndex);
            vkCommandBuffer.bindVertexBuffers(0, { params.vertexBuffer.getBuffer(), far.instances->getBuffer() }, { 0, 0 });
            vkCommandBuffer.bindIndexBuffer(params.indexBuffer.getBuffer(), 0, vk::IndexType::eUint32);
            vkCommandBuffer.drawIndexedIndirect(far.commands->getBuffer(), 0, TreeVoxelFarPipeline::MAX_BUCKETS, 5 * sizeof(uint32));
        }
        closeDrawGroup();
        return;
    }

    // ---- THE LATE PHASE (an opaque stage instance of its own, after the voxel march pass) ----
    if (phase == RecordPhase::Late)
    {
        // THE VOXEL TREES' LIGHTING: one full-screen triangle over the hit target the march pass filled (always: the pass
        // runs every frame, and clears the target), before everything that blends over the scene.
        drawGroup("Tree voxel lighting");
        bindForDraws(m_graphicsPipeline.getPipelineVariant((uint32)RendererVKLayout::EPipelineIndex::LitTreeVoxel), m_graphicsPipeline.getPipelineLayout());
        vkCommandBuffer.draw(3, 1, 0, 0);
        // The terrain FILM over all of the ground, before the transparent execute: the ocean then always blends over the
        // film (in the transparent sequence their order was undefined - a seam where the film drew after the ocean). The
        // film variant is indirect-bindable, and binds normally too. After the voxel march: the trees' depth hides it.
        drawGroup("Terrain film");
        drawSequences(m_graphicsPipeline.getPipelineVariant((uint32)RendererVKLayout::EPipelineIndex::TerrainOverlay), m_graphicsPipeline.getPipelineLayout(),
            params.terrainFilmCommandBuffer, 3);
        // The SKY after every depth writer of the scene: early depth rejects each pixel the scene covers.
        if (params.drawSky)
        {
            drawGroup("Sky");
            bindForDraws(m_graphicsPipeline.getPipelineVariant((uint32)RendererVKLayout::EPipelineIndex::Sky), m_graphicsPipeline.getPipelineLayout());
            vkCommandBuffer.draw(3, 1, 0, 0);
        }
        // The transparent set's initial pipeline is its own (the transparent family's lowest variant).
        drawGroup("Transparent set");
        bindForDraws(m_graphicsPipeline.getPipelineVariant(m_transparentExecutionSet.getInitialVariant()), m_graphicsPipeline.getPipelineLayout());
        recordExecuteGeneratedCommands(vkCommandBuffer, m_transparentExecutionSet, params.transparentIndirectCommandBuffer, m_transparentPreprocessBuffers[frameIdx], params.drawCountBuffer, 1);
        closeDrawGroup();
        return;
    }

    // ---- THE OPAQUE PHASE ----
    // THE SNOW CAPS FIRST (the first draws after the clear): the object tops under them then fail early depth (the lit
    // variants have no discard). One indexed draw per LOD over SnowCapPipeline's lists; the execute rebinds after.
    if (params.snowCaps && m_snowCapBuilt)
    {
        drawGroup("Snow caps");
        vkCommandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, m_snowCapPipeline.getPipeline());
        vkCommandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, m_snowCapPipeline.getPipelineLayout(), 0, 1, &descriptorSet, 0, nullptr);
        vkCommandBuffer.bindIndexBuffer(params.snowCaps->indices->getBuffer(), 0, vk::IndexType::eUint16);
        vkCommandBuffer.drawIndexedIndirect(params.snowCaps->commands->getBuffer(), 0, RendererVKLayout::SNOW_CAP_LODS, 5 * sizeof(uint32));
    }
    // Each execute needs its set's INITIAL pipeline bound (the opaque set's: variant 0).
    // The opaque set in ONE execute: lit, masked, unlit, the tree meshes (LitTree), the rocks and the untessellated ground.
    drawGroup("Opaque set");
    bindForDraws(m_graphicsPipeline.getPipelineVariant(m_indirectExecutionSet.getInitialVariant()), m_graphicsPipeline.getPipelineLayout());
    recordExecuteGeneratedCommands(vkCommandBuffer, m_indirectExecutionSet, params.indirectCommandBuffer, m_preprocessBuffers[frameIdx], params.drawCountBuffer, 0);

    // The TESSELLATED terrain ground: with tessellation off the cull routes no ground there, so that count is 0.
    if (m_terrainTess && m_terrainTessBuilt)
    {
        drawGroup("Tessellated ground");
        drawSequences(m_terrainTessPipeline.getPipelineVariant(0), m_terrainTessPipeline.getPipelineLayout(), params.terrainTessCommandBuffer, 2);
    }
    // The GRASS after the ground (its depth rejects the buried blade parts early), before the film (which then stays
    // under the blades): one indexed draw per ring cell slot, the slots near to far, the cell record an instance-rate
    // attribute, the blade index buffer of vertex ids (grass.vs.glsl). No vertex buffer of geometry.
    // TWO PIPELINES over the slots: the near rings with the full fragment shader, the far rings (from grass.simpleFirst)
    // with the simple one (GRASS_SIMPLE). The count is every slot, or 0 on a frame without the cull: each draw's maximum
    // cuts its share out of it.
    if (params.grass && m_grassBuilt)
    {
        drawGroup("Grass");
        const GrassPipeline::Draw& grass = *params.grass;
        const uint32 stride = 5 * sizeof(uint32); // VkDrawIndexedIndirectCommand
        const uint32 simpleFirst = m_grassSimpleBuilt ? oc::min(grass.simpleFirst, grass.maxDraws) : grass.maxDraws;
        vkCommandBuffer.bindVertexBuffers(0, { grass.patches->getBuffer() }, { 0 });
        vkCommandBuffer.bindIndexBuffer(grass.indices->getBuffer(), 0, vk::IndexType::eUint32);
        if (simpleFirst > 0)
        {
            vkCommandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, m_grassPipeline.getPipeline());
            vkCommandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, m_grassPipeline.getPipelineLayout(), 0, 1, &descriptorSet, 0, nullptr);
            vkCommandBuffer.drawIndexedIndirectCount(grass.commands->getBuffer(), 0, grass.count->getBuffer(), 0, simpleFirst, stride);
        }
        if (simpleFirst < grass.maxDraws)
        {
            vkCommandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, m_grassSimplePipeline.getPipeline());
            vkCommandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, m_grassSimplePipeline.getPipelineLayout(), 0, 1, &descriptorSet, 0, nullptr);
            vkCommandBuffer.drawIndexedIndirectCount(grass.commands->getBuffer(), (vk::DeviceSize)simpleFirst * stride, grass.count->getBuffer(), 0,
                grass.maxDraws - simpleFirst, stride);
        }
    }
    // THE GROUND CLUTTER, with the grass (before the film: a pebble in a puddle stays under its water): one indexed
    // draw per bucket of ClutterPipeline's sorted records - the rigid meshes' (mesh, LOD) buckets, their count written
    // by the prefix pass, then the flowers' fixed (textured, topology, LOD) buckets: the untextured half opaque, the
    // textured half alpha-tested through its own pipeline, so the discard does not cost the others their early depth.
    if (params.clutter)
    {
        using namespace RendererVKLayout;
        constexpr uint32 commandSize = 5 * sizeof(uint32); // VkDrawIndexedIndirectCommand
        const ClutterPipeline::Draw& clutter = *params.clutter;
        if (m_clutterBuilt && clutter.rigid)
        {
            drawGroup("Clutter");
            vkCommandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, m_clutterPipeline.getPipeline());
            vkCommandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, m_clutterPipeline.getPipelineLayout(), 0, 1, &descriptorSet, 0, nullptr);
            vkCommandBuffer.bindVertexBuffers(0, { clutter.vertices->getBuffer(), clutter.instances->getBuffer() }, { 0, 0 });
            vkCommandBuffer.bindIndexBuffer(clutter.indices->getBuffer(), 0, vk::IndexType::eUint32);
            vkCommandBuffer.drawIndexedIndirectCount(clutter.commands->getBuffer(), CLUTTER_FLOWER_BUCKETS * commandSize,
                clutter.counts->getBuffer(), sizeof(uint32), CLUTTER_MAX_BUCKETS - CLUTTER_FLOWER_BUCKETS, commandSize);
        }
        constexpr uint32 halfBuckets = CLUTTER_FLOWER_BUCKETS / 2; // the untextured buckets, then the textured ones
        const auto drawFlowers = [&](GraphicsPipeline& pipeline, uint32 textured) {
            vkCommandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline.getPipeline());
            vkCommandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, pipeline.getPipelineLayout(), 0, 1, &descriptorSet, 0, nullptr);
            vkCommandBuffer.bindVertexBuffers(0, { clutter.instances->getBuffer() }, { 0 });
            vkCommandBuffer.bindIndexBuffer(clutter.flowerIndices->getBuffer(), 0, vk::IndexType::eUint32);
            vkCommandBuffer.drawIndexedIndirect(clutter.commands->getBuffer(), textured * halfBuckets * commandSize, halfBuckets, commandSize);
        };
        if (m_flowerBuilt || m_texturedFlowerBuilt)
            drawGroup("Flowers");
        if (m_flowerBuilt)
            drawFlowers(m_flowerPipeline, 0);
        if (m_texturedFlowerBuilt)
            drawFlowers(m_texturedFlowerPipeline, 1);
    }
    closeDrawGroup();
}

void StaticMeshGraphicsPipeline::recordExecuteGeneratedCommands(vk::CommandBuffer vkCommandBuffer, const IndirectExecutionSet& executionSet, Buffer& indirectCommandBuffer, Buffer& preprocessBuffer, Buffer& drawCountBuffer, uint32 countIdx)
{
    // The sequence count is the cull's compacted count (DrawCompactPipeline), clamped by maxSequenceCount = the
    // buffer capacity the preprocess scratch was sized for, so registering meshes never re-records.
    const uint32 maxSequences = (uint32)(indirectCommandBuffer.getSize() / sizeof(RendererVKLayout::IndirectDrawSequence));
    vk::GeneratedCommandsInfoEXT generatedCommandsInfo{
        .shaderStages = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment,
        .indirectExecutionSet = executionSet.getHandle(),
        .indirectCommandsLayout = m_indirectCommandsLayout.getHandle(),
        .indirectAddress = indirectCommandBuffer.getDeviceAddress(),
        .indirectAddressSize = indirectCommandBuffer.getSize(),
        .preprocessAddress = preprocessBuffer.getSize() > 0 ? preprocessBuffer.getDeviceAddress() : 0,
        .preprocessSize = preprocessBuffer.getSize(),
        .maxSequenceCount = maxSequences,
        .sequenceCountAddress = drawCountBuffer.getDeviceAddress() + countIdx * sizeof(uint32),
        .maxDrawCount = maxSequences,
    };
    vkCommandBuffer.executeGeneratedCommandsEXT(vk::False, generatedCommandsInfo);
}

void StaticMeshGraphicsPipeline::update(uint32 frameIdx, oc::vector<ObjectContainer*>& objectContainers)
{
}
