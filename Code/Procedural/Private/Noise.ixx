export module Procedural:Noise;

import Core;
import Core.glm;

// Seed-driven coherent noise. Pure and thread-safe (state is just the seed). Coordinates are in the caller's units.
export namespace Procedural
{
	class NoiseField
	{
	public:
		NoiseField() = default;
		explicit NoiseField(uint32 seed) : m_seed(seed) {}
		void setSeed(uint32 seed) { m_seed = seed; }
		uint32 getSeed() const { return m_seed; }

		// Single-octave gradient noise, output ~[-1, 1].
		float noise2D(float x, float y) const;

		// Same noise with its analytic derivative: (value, d/dx, d/dy).
		glm::vec3 noise2Dd(float x, float y) const;

		// Slope-damped fBm (eroded look): octaves are divided by the accumulated gradient. Output ~[-1, 1].
		float fbmEroded(float x, float y, uint32 octaves, float lacunarity = 2.0f, float persistence = 0.5f) const;

		// Fractal Brownian motion, output ~[-1, 1].
		float fbm(float x, float y, uint32 octaves, float lacunarity = 2.0f, float persistence = 0.5f) const;

		// Ridged multifractal, output ~[0, 1].
		float ridged(float x, float y, uint32 octaves, float lacunarity = 2.0f, float persistence = 0.5f) const;

		// Billow noise, output ~[0, 1].
		float billow(float x, float y, uint32 octaves, float lacunarity = 2.0f, float persistence = 0.5f) const;

	private:
		glm::vec2 gradient(int32 ix, int32 iy) const;

		uint32 m_seed = 0;
	};
}
