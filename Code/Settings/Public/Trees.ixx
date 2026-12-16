export module Settings.Trees;

import Core;

// "Trees": Procedural's TreeSystem (species, world set). "Trees/World": TreeWorld. Rules: Docs/Context/Procedural/Trees.md.

export struct TreeSettings
{
	bool enabled = true;
	bool reload = false;             // button: re-read the .tree files and regenerate
	bool respawn = false;            // button: build the world set again
	bool regenerateTextures = false; // button: regenerate the species textures
	bool compressTextures = true;    // BC compression (reloads)
	float sizeVariation = 0.6f;      // x 2^(+-this)
	float bushesPerTree = 4.0f;
	float bushShadowDistance = 100.0f; // m from the cascades' centre; 0 = no limit
	int nearRadius = 3;              // chunks (Chebyshev)
	int worldCapacity = 600000;      // piece slots (trees + bushes)
	int expandPerFrame = 2;          // chunks added to the set per frame
	// Static colliders on the "Vegetation" layer for the expanded trees and rocks within colliderRadius.
	bool colliders = true;
	float colliderRadius = 80.0f;    // m (horizontal)
	int collidersPerFrame = 64;
	float farDistanceScale = 1.0f;   // x every species' Billboard Distance; 0 = meshes at every distance
	float fadeWidthScale = 2.0f;     // x every species' Billboard FadeWidth (respawns)
	float voxelStart = 0.0f;         // m, trees only; 0 = each species' Billboard Distance x farDistanceScale - FadeWidth / 2
	// The voxel tier: past a species' band the main pass draws the voxel grid (LitTreeVoxel). Reloads.
	bool voxelImpostors = true;
	int voxelResolution = 3;         // trees: 0..3 = 32^3..256^3 at level 0; bushes: a quarter
	bool forceFar = false;           // debug: every plant as its voxels
};

export struct TreeWorldSettings
{
	bool enabled = true;
	int seed = 1;
	float cellSize = 5.0f;
	float densityScale = 1.5f;
	float climateSharpness = 4.0f;  // 0 = every fitting species alike
	float climateFadeStart = 0.10f; // fractions of the species' peak fit
	float climateFadeEnd = 0.25f;
	float grasslandShare = 0.5f;
	float grasslandSize = 800.0f;   // m
	float grasslandTrees = 0.5f;    // 0..1: trees left inside the grasslands
	float forestTypeSize = 600.0f;  // m
	float forestMinority = 0.05f;

	int maxGenJobs = 0;             // 0 = one per job worker
	int poolMB = 48;                // GPU record pool; a change drains the GPU and regenerates
	int uploadKB = 1024;            // record bytes uploaded per frame
	int keepRadius = 4;             // chunks (Chebyshev) whose records the CPU keeps
	bool reloadSpecies = false;     // button: re-read the Placement blocks, regenerate (TreeWorld clears it)
	bool logStats = false;          // button (TreeWorld clears it)
};

export namespace Settings
{
	void registerTrees(TreeSettings& s);
	void registerTreeWorld(TreeWorldSettings& s);
}
