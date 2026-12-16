export module RendererVK:EntityPreviewTypes;

import Core;
import Core.glm;
import Core.Transform;

// Editor preview data (Renderer::submitEntityPreview). Nothing here is in the live scene. Each panel draws into a target of its own.
export enum class EPreviewTarget : uint8 { EntityEditor, AnimationEditor };
export constexpr uint32 PREVIEW_TARGET_COUNT = 2;

export struct EntityPreviewMesh
{
    Transform world;
    glm::vec3 tint{ -1.0f };       // x >= 0: a flat colour instead of the material's
    bool highlighted = false;      // the selected node: a rim light
    uint16 materialIdx = 0;
    // Static: the MeshInfo, read at record time. Skinned: UINT16_MAX, the bind pose from the source ranges.
    uint16 meshIdx = UINT16_MAX;
    uint32 indexCount = 0;
    uint32 firstIndex = 0;
    int32 vertexOffset = 0;
    // Skinned: its influences (SkinningVertex units). paletteOffset (bones, into the frame's palette); UINT32_MAX = the bind pose.
    uint32 skinVertexOffset = UINT32_MAX;
    uint32 paletteOffset = UINT32_MAX;
};

export struct EntityPreviewFrame
{
    EPreviewTarget target = EPreviewTarget::EntityEditor;
    glm::mat4 viewProj{ 1.0f };    // REVERSED-Z, y flipped: the pass uses a plain positive-height viewport
    glm::vec3 cameraPos{ 0.0f };
    glm::uvec2 size{ 0u };         // pixels drawn in the target, from its top-left corner
    float gridY = 0.0f;
    bool grid = true;
    bool wireframe = false;
    oc::vector<EntityPreviewMesh> meshes;
    oc::vector<glm::mat4> palette; // skinning matrices (global * inverseBind) the skinned meshes index
};
