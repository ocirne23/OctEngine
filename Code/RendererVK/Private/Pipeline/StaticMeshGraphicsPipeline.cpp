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

    // Writes the scene depth (no prepass). Motion target = colour location 1; see PostProcess.md ("Motion vectors").
    graphicsPipelineLayout.motionTarget = true;
    graphicsPipelineLayout.writeMotion = true; // variant 0: LitOpaque

    // Variant 1 (LitTransparent): NO_MOTION_OUTPUT, the transparent family's interface (location 0 only).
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
	// Variant 4 (Sky): not in a DGC set; record() draws one fullscreen triangle at the far plane. No depth write:
	// a sky pixel keeps the far depth, which is how every depth reader tells "sky".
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
    const oc::string& gizmoVariantPath = unlitVariantPath;
	const oc::string& gizmoVariantText = unlitVariantText;
	// Variant 5 (WireframeTransparent): debug colour, drawn as lines.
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
	// Variant 6 (GizmoUI): FORCE_NEAR_DEPTH sets gl_Position.z = 0 in the vertex shader, so the gizmo draws on top.
	// Not gl_FragDepth: that would break early-Z.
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
	// Variant 7 (GizmoWorld): depth tested, alpha-blended, no depth write.
	graphicsPipelineLayout.additionalVariants.push_back(PipelineVariant{
		.fragmentShader = ShaderSource{
			.text = gizmoVariantText,
			.debugFilePath = gizmoVariantPath,
            .defines = { },
		},
		.cullMode = vk::CullModeFlagBits::eNone, // gizmo: double-sided so it reads from any angle
	});
	// Variant 8 (TerrainLit): the lit core with the terrain's own fragment shader (Terrain.md).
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
	// Variant 9 (Ocean): dual-source composite, so the cull routes it into the transparent sequence after the ground.
	// Back-face culled; the clipmap carries both windings, so the underside draws from below (Procedural/Ocean.md).
	const oc::string oceanVertexPath = "Shaders/Ocean/instanced_indirect_ocean.vs.glsl";
	const oc::string oceanVariantPath = "Shaders/Ocean/ocean.fs.glsl";
	const oc::string oceanVariantText = FileSystem::readFileStr(oceanVariantPath);
	// OCEAN_HIT_LIGHTS: the grid lights at ray hits ("Ocean/Shading/Hit lighting").
	oc::vector<ShaderDefine> oceanFragDefines;
	if (m_oceanHitLights)
		oceanFragDefines.push_back({ "OCEAN_HIT_LIGHTS", "1" });
	// OCEAN_RT_REFLECTIONS: the ray-traced scene mirror ("Ocean/RT/Reflections").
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
	// Variant 10 (LitMasked): the alpha-mask discard.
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
	// Variant 11 (TerrainOverlay): the surface-water film over the terrain, never tessellated. Depth test GREATER_OR_EQUAL;
	// the FS composites dual-source, so it never reads the scene colour. Terrain.md / TerrainWetness.md.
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
	// Variant 12 (LitRock): the lit core with the climate surface (TerrainMaterial.md; Procedural/Rocks.md).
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
	// Variant 13 (River): ribbons and lakes. The ocean's shading without the waves; dual-source, so transparent sequence. No back-face cull.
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
	// Variant 14 (LitTree): LitMasked plus the tree terms, in its own fragment shader (TreeShading.md).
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
	// Variant 15 (LitTreeVoxel): lights the voxel tier's hits. One fullscreen triangle over the hit target, no depth test;
	// not in a DGC set (record() draws it at the start of the late phase).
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

    // VR: one push constant selects the per-eye view, gated behind STEREO in every shader source.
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

    // Debug overlays are baked defines, never uniforms. Only the shaders that include the lit core get them.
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
    // The terrain film reflects the sky only: its ray query raised the register count of every terrain pixel.
    constexpr bool TERRAIN_FILM_RT_MIRROR = false;
    if (TERRAIN_FILM_RT_MIRROR && m_oceanRtReflections)
        for (PipelineVariant& variant : graphicsPipelineLayout.additionalVariants)
            if (variant.fragmentShader.debugFilePath == terrainFilmPath)
                variant.fragmentShader.defines.push_back({ "TERRAIN_FILM_RT_MIRROR", "1" });
    defineLitDebug("SHADOW_DEBUG", m_shadowDebugMode);
    defineLitDebug("LIGHT_GRID_DEBUG", m_lightGridDebugMode);
    // RT shadow toggles, always defined (0/1): a disabled path compiles no ray query.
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
    // TERRAIN_POM (0/1): the parallax march, compiled in or out of the terrain fragments.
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
    // The texCoord rides positionU.w / normalV.w (see MeshVertex).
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

    // The tessellated terrain copies these bindings: its control and evaluation stages read the UBO and the texture array.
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

    // Per-binding flags (parallel to descriptorSetBindings). Bindings refreshed after the cached draw CB is recorded are
    // UPDATE_AFTER_BIND; the GI volume (21) is partially bound; the texture array is variable-count and UPDATE_AFTER_BIND.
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

    // Ground only. The film is never tessellated (variant 11).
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
    // The ground covers (roads, buildings): no blade there.
    grass.vertexLayoutInfo.attributeDescriptions.push_back(vk::VertexInputAttributeDescription{
        .location = 3, .binding = 0, .format = vk::Format::eR32G32Uint, .offset = offsetof(RendererVKLayout::GrassPatchGpu, cover) });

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

    // Rigid meshes: binding 0 = vertices, binding 1 = the record. Flowers: binding 0 = the record only.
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
    // Built against SceneColor's voxel march pass: the hit target (RG32UI, no blend) and the scene depth, tested and written.
    march.cullMode = vk::CullModeFlagBits::eNone; // a screen rectangle, built from the box's bottom quad: no winding to rely on
    // "Trees/Voxel march shading rate": set per draw (setVoxelMarchShadingRate), so a change only re-records.
    march.dynamicShadingRate = true;

    // Binding 0 = MeshVertex, as the main layout; the far trees' binding 1 = TreeVoxelFarPipeline::InstanceGpu.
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
    // The cloud Beer shadow map (22): GENERAL for life.
    vk::DescriptorImageInfo imageInfo{ .sampler = shadowSampler, .imageView = shadowView, .imageLayout = vk::ImageLayout::eGeneral };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 22, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateSmokeShadowDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView shadowView, vk::Sampler shadowSampler)
{
    // The smoke's sun optical-depth volume (27): GENERAL for life.
    vk::DescriptorImageInfo imageInfo{ .sampler = shadowSampler, .imageView = shadowView, .imageLayout = vk::ImageLayout::eGeneral };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 27, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateSkyMapDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView skyView, vk::Sampler skySampler)
{
    // The GI sky bake (20) is rewritten every frame and lives in GENERAL.
    vk::DescriptorImageInfo imageInfo{ .sampler = skySampler, .imageView = skyView, .imageLayout = vk::ImageLayout::eGeneral };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 20, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateTerrainHeightDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView terrainView, vk::Sampler terrainSampler)
{
    // Terrain-data cascades (19): refreshed every frame (UPDATE_AFTER_BIND), so a CPU re-bake needs no re-record.
    vk::DescriptorImageInfo imageInfo{ .sampler = terrainSampler, .imageView = terrainView, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 19, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateFactionMapDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView factionView, vk::Sampler factionSampler)
{
    // The game's faction layer (24): a ping-pong pair like the terrain-data cascades.
    vk::DescriptorImageInfo imageInfo{ .sampler = factionSampler, .imageView = factionView, .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 24, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateTerrainWetnessDescriptor(vk::DescriptorSet descriptorSet, vk::ImageView wetView, vk::Sampler wetSampler)
{
    // The wetness clipmap (18): GENERAL for its whole life.
    vk::DescriptorImageInfo imageInfo{ .sampler = wetSampler, .imageView = wetView, .imageLayout = vk::ImageLayout::eGeneral };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 18, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateAODescriptor(vk::DescriptorSet descriptorSet, vk::ImageView aoView, vk::Sampler aoSampler)
{
    // Points at the PREVIOUS slot's AO image (the forward pass reads last frame's AO). The AO stays GENERAL.
    vk::DescriptorImageInfo imageInfo{ .sampler = aoSampler, .imageView = aoView, .imageLayout = vk::ImageLayout::eGeneral };
    vk::WriteDescriptorSet write{ .dstSet = descriptorSet, .dstBinding = 13, .descriptorCount = 1,
        .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo };
    Globals::device.getDevice().updateDescriptorSets(1, &write, 0, nullptr);
}

void StaticMeshGraphicsPipeline::updateTlasDescriptor(vk::DescriptorSet descriptorSet, vk::AccelerationStructureKHR tlas)
{
    // The TLAS handle can change on resize: refreshed per frame via UPDATE_AFTER_BIND.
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
    // Drawn directly by record(), never by a sequence: the sky and the voxel tier (it writes FragDepth).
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
    // Worst case: one sequence per unique mesh. The requirement depends on the sets' pipelines too, so reloadShaders asks again.
    // Grow-only; the GPU is idle here and the caller re-records. The opaque scratch also holds the shadow pass's requirement.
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
    // Render passes are recreated on window resize: refresh the cached handles.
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
    // Bound again after every generated-commands execute, which leaves the graphics state undefined.
    const auto bindForDraws = [&](vk::Pipeline pipeline, vk::PipelineLayout layout)
    {
        vkCommandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
        vkCommandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, layout, 0, 1, &descriptorSet, 0, nullptr);
        if (m_stereo) // select the eye matrix/view pos for the draws (every stage that reads a view)
            vkCommandBuffer.pushConstants(layout, VIEW_PUSH_STAGES, 0, sizeof(uint32), &params.viewIndex);
        vkCommandBuffer.bindVertexBuffers(0, { params.vertexBuffer.getBuffer() }, { 0 });
        vkCommandBuffer.bindIndexBuffer(params.indexBuffer.getBuffer(), 0, vk::IndexType::eUint32);
    };
    // Nsight sub-ranges ("Renderer/Label static mesh draws"). Labels only: no GpuProfiler scope in a cached command buffer.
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
    // Voxel tier, after every other opaque draw so early depth rejects hidden trees: the near tier, then the far voxel trees.
    if (phase == RecordPhase::VoxelMarch)
    {
        // Shading rate is dynamic state, set after each bind. A hit word covers its whole fragment; the lighting re-finds the hit per pixel.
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
        // Voxel trees' lighting: one fullscreen triangle over the hit target, before everything that blends over the scene.
        drawGroup("Tree voxel lighting");
        bindForDraws(m_graphicsPipeline.getPipelineVariant((uint32)RendererVKLayout::EPipelineIndex::LitTreeVoxel), m_graphicsPipeline.getPipelineLayout());
        vkCommandBuffer.draw(3, 1, 0, 0);
        // Terrain film before the transparent execute, so the ocean always blends over it.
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
    // Snow caps first: the object tops under them then fail early depth.
    if (params.snowCaps && m_snowCapBuilt)
    {
        drawGroup("Snow caps");
        vkCommandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, m_snowCapPipeline.getPipeline());
        vkCommandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, m_snowCapPipeline.getPipelineLayout(), 0, 1, &descriptorSet, 0, nullptr);
        vkCommandBuffer.bindIndexBuffer(params.snowCaps->indices->getBuffer(), 0, vk::IndexType::eUint16);
        vkCommandBuffer.drawIndexedIndirect(params.snowCaps->commands->getBuffer(), 0, RendererVKLayout::SNOW_CAP_LODS, 5 * sizeof(uint32));
    }
    // Each execute needs its set's initial pipeline bound.
    // The opaque set in one execute.
    drawGroup("Opaque set");
    bindForDraws(m_graphicsPipeline.getPipelineVariant(m_indirectExecutionSet.getInitialVariant()), m_graphicsPipeline.getPipelineLayout());
    recordExecuteGeneratedCommands(vkCommandBuffer, m_indirectExecutionSet, params.indirectCommandBuffer, m_preprocessBuffers[frameIdx], params.drawCountBuffer, 0);

    // The TESSELLATED terrain ground: with tessellation off the cull routes no ground there, so that count is 0.
    if (m_terrainTess && m_terrainTessBuilt)
    {
        drawGroup("Tessellated ground");
        drawSequences(m_terrainTessPipeline.getPipelineVariant(0), m_terrainTessPipeline.getPipelineLayout(), params.terrainTessCommandBuffer, 2);
    }
    // Grass after the ground, before the film. Near rings use the full fragment shader, far rings the simple one.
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
    // Ground clutter, with the grass, before the film. Textured flowers are alpha-tested through their own pipeline.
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
    // Count = the cull's compacted count, clamped to the scratch's capacity, so registering meshes never re-records.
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
