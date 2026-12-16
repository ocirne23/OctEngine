export module Procedural:Diffusion.Rng;

import Core;

// PCG64 with standard normals (Marsaglia polar). Bit-identical to the reference Python pipeline: the algorithm IS the world seed.
export namespace Procedural::Diffusion
{
	// Floor division / modulus (toward negative infinity). C++ '/' truncates, which is wrong for the negative world coordinates.
	int32 floorDiv(int32 a, int32 b);
	int32 floorMod(int32 a, int32 b);

	// Portable 64-bit tile seed from (baseSeed, ty, tx).
	uint64 tileSeed(uint64 baseSeed, int32 ty, int32 tx);

	// Fill [out, out+count) with standard normals.
	void fillStandardNormal(uint64 seed, float* out, size_t count);

	// Standard-normal patch, seeded per (tileH x tileW) tile so any window sees the same values. out[c*h*w + y*w + x];
	// (y0, x0) may be negative; out holds channels*h*w floats.
	void gaussianNoisePatch(uint64 baseSeed, int32 y0, int32 x0, int32 h, int32 w,
	                        int32 channels, int32 tileH, int32 tileW, float* out);
}
