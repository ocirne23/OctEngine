export module Settings.Rocks;

import Core;
import Core.glm;

// "Rocks": Procedural's RockSystem (Docs/Context/Procedural/Rocks.md).
export namespace Procedural
{
	// The WORLD's rules over every rock type ("Rocks/World" tweaks -> TreeWorld's placement): what the types' ground
	// keys (RockPlacementDesc) mean.
	struct RockWorldDesc
	{
		float densityScale = 1.2f;
		// Steepest ground within ~20 m (rise / run): plains at .x, fully rugged at .y.
		glm::vec2 ruggedSlope{ 0.08f, 0.4f };
		// Height range within ~160 m (m): no valley at .x, a full valley at .y.
		glm::vec2 valleyRelief{ 15.0f, 60.0f };
		bool operator==(const RockWorldDesc&) const = default;
	};
}

export struct RockSettings
{
	bool enabled = true;
	bool reload = false;       // button: re-read the .rock files, regenerate, respawn (RockSystem clears it)
	bool respawn = false;      // button: respawn the preview in front of the camera (RockSystem clears it)
	bool showPreview = false;  // the rows in front of the camera (off: the world's rocks only)
	bool worldEnabled = true;  // rock records in the world (TreeWorld)
	Procedural::RockWorldDesc worldRules;
	int previewShading = 0;    // 0 = rock material, 1 = flat grey
	int gridResolution = 32;   // surface-nets cells along the longest axis (remeshes)
	int seed = 1;
	float spacing = 1.4f;      // x the row's largest rock size
};

export namespace Settings
{
	void registerRocks(RockSettings& s);
}
