export module Settings.Clutter;

import Core;

// The types are attached to the global module (see Settings.fwd).
extern "C++"
{

// "Clutter": ground clutter (Docs/Context/Procedural/Clutter.md).
export struct ClutterSettings
{
	bool enabled = true;
	bool reload = false;            // button: re-read the .clutter files and regenerate the meshes
	float densityScale = 1.0f;      // x every type's density
	float rangeScale = 2.0f;        // x every type's Range, capped by Renderer::groundRange
	float patchSize = 4.0f;         // m
	float growBand = 0.3f;          // fraction of the keep range over which an object sinks into the ground
	float rangeFade = 0.25f;        // fraction of a type's range over which its density fades to none
	float jitter = 1.0f;            // in R2 point spacings; 0 = the even R2 points
	// LOD switch: projected size (radius / distance) at which a mesh drops to level 1 / 2.
	float lod1Size = 0.015f;
	float lod2Size = 0.005f;
	// Flower LOD distances (m).
	float flowerLod1Distance = 3.0f;
	float flowerLod2Distance = 15.0f;
	float flowerTransmission = 0.8f;
	float flowerRoughness = 0.55f;
	float contactDarkening = 0.6f;   // ambient darkening at the foot of pebbles, branches, mushrooms
	float contactHeight = 0.08f;     // m
	// Forest floor map (ClutterSystem): re-baked when the camera leaves this far from its centre.
	float floorRebakeDistance = 40.0f;
	int meshResolution = 20;         // pebble SDF cells along the longest axis; regenerates the meshes
};

} // extern "C++"

export namespace Settings
{
	void registerClutter(ClutterSettings& s);
}
