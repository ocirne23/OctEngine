export module Procedural:ClutterTexture;

import Core;

import :ClutterType;

// Flower clutter card textures: RGBA8 sRGB, square, v along the part, u across it. R = shading, G = mask toward Color2,
// alpha = cover (clutter_flower.fs.glsl discards below alpha 0.5).
export namespace Procedural
{
	// Level 0 of the type's texture, its size in `outSize`. False: the type has none. Pure; any thread.
	bool generateClutterTexture(const ClutterTypeDesc& type, uint32& outSize, oc::vector<uint8>& outRgba);
}
