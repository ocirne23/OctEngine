module Settings.Rocks;

import Core;
import Core.glm;
import Settings.Tweaks;

void Settings::registerRocks(RockSettings& s)
{
	auto respawn = [&s]() { s.respawn = true; };
	Tweak::boolean("Rocks", "Enabled", &s.enabled);
	Tweak::boolean("Rocks", "Reload types", &s.reload);
	Tweak::boolean("Rocks", "Respawn preview", &s.respawn);
	Tweak::boolean("Rocks", "Show preview", &s.showPreview, respawn);
	// World rocks also need "Trees/World/Enabled". A change regenerates every record chunk.
	Tweak::boolean("Rocks/World", "Enabled", &s.worldEnabled);
	Tweak::floatVar("Rocks/World", "Density scale", &s.worldRules.densityScale, 0.0f, 8.0f, 0.01f);
	Tweak::floatVar("Rocks/World", "Rugged slope start", &s.worldRules.ruggedSlope.x, 0.0f, 2.0f, 0.01f);
	Tweak::floatVar("Rocks/World", "Rugged slope full", &s.worldRules.ruggedSlope.y, 0.0f, 2.0f, 0.01f);
	Tweak::floatVar("Rocks/World", "Valley relief start (m)", &s.worldRules.valleyRelief.x, 0.0f, 500.0f, 0.5f);
	Tweak::floatVar("Rocks/World", "Valley relief full (m)", &s.worldRules.valleyRelief.y, 0.0f, 500.0f, 0.5f);
	// Preview material: LitRock (climate bedrock), or flat grey (LitOpaque).
	static constexpr oc::string_view PREVIEW_SHADINGS[] = { "Rock material (climate)", "Flat grey" };
	Tweak::enumVar("Rocks", "Preview shading", &s.previewShading, PREVIEW_SHADINGS, respawn);
	// Meshes only: the types (and so TreeWorld's placement) stay as read.
	Tweak::intVar("Rocks", "Grid resolution", &s.gridResolution, 16, 256, 1.0f);
	Tweak::intVar("Rocks", "Seed", &s.seed, 0, 1000000, 1.0f, respawn);
	Tweak::floatVar("Rocks", "Spacing", &s.spacing, 1.0f, 4.0f, 0.01f, respawn);
}
