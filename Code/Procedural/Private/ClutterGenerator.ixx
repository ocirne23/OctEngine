export module Procedural:ClutterGenerator;

import Core;
import RendererVK;

import :ClutterType;

// Ground clutter meshes, one per variant: nominal size 1, y up, lowest point at y = 0. Flowers have no mesh. Pure; any thread.
export namespace Procedural
{
	void generateClutterMeshes(const ClutterTypeDesc& type, uint32 gridResolution, oc::vector<Renderer::ClutterMesh>& out);
}
