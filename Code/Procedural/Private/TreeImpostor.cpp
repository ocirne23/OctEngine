module Procedural;

import Core;
import Core.glm;

import :TreeGenerator;
import :TreeImpostor;

namespace
{
	using namespace Procedural;

	constexpr uint32 SUPERSAMPLE = 2; // per axis
	// Bump when a bake or the tree generator's geometry changes.
	constexpr uint32 BAKE_VERSION = 27;

	glm::vec3 sampleWrap(const TreeBakeImage& image, glm::vec2 uv, float& outAlpha)
	{
		const float u = uv.x - std::floor(uv.x), v = uv.y - std::floor(uv.y);
		const uint32 x = glm::min((uint32)(u * (float)image.size), image.size - 1);
		const uint32 y = glm::min((uint32)(v * (float)image.size), image.size - 1);
		const uint8* p = &image.rgba[((size_t)y * image.size + x) * 4];
		outAlpha = (float)p[3] * (1.0f / 255.0f);
		return glm::vec3(p[0], p[1], p[2]) * (1.0f / 255.0f);
	}

	struct FrameTarget
	{
		uint32 width = 0;
		uint32 height = 0;
		oc::vector<float> depth; // -FLT_MAX = nothing
		oc::vector<uint8> leaf;

		void clear(uint32 w, uint32 h)
		{
			width = w;
			height = h;
			depth.assign((size_t)w * h, -FLT_MAX);
			leaf.assign((size_t)w * h, 0);
		}
	};

	struct ViewBasis
	{
		glm::vec3 centre;
		glm::vec3 right;
		glm::vec3 up;
		glm::vec3 dir;       // toward the viewer
		glm::vec2 halfExtent; // along right / up
	};

	float edge(glm::vec2 a, glm::vec2 b, glm::vec2 p) { return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x); }

	// Rasterizes one mesh into the view; back faces culled. `leaves`: the atlas alpha is tested against `image`.
	void rasterMesh(FrameTarget& target, const TreeMesh& mesh, const ViewBasis& view, const TreeBakeImage& image, bool leaves)
	{
		if (leaves && image.size == 0)
			return;
		const glm::vec3& centre = view.centre;
		const glm::vec3& right = view.right;
		const glm::vec3& up = view.up;
		const glm::vec3& dir = view.dir;
		const glm::vec2 scale = glm::vec2((float)target.width, (float)target.height) / glm::max(view.halfExtent, glm::vec2(1e-4f));
		for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
		{
			const uint32 i0 = mesh.indices[t], i1 = mesh.indices[t + 1], i2 = mesh.indices[t + 2];
			const glm::vec3& p0 = mesh.positions[i0];
			const glm::vec3& p1 = mesh.positions[i1];
			const glm::vec3& p2 = mesh.positions[i2];
			if (glm::dot(glm::cross(p1 - p0, p2 - p0), dir) <= 0.0f)
				continue;
			glm::vec2 sp[3];
			float z[3];
			const glm::vec3* pts[3] = { &p0, &p1, &p2 };
			for (int k = 0; k < 3; ++k)
			{
				const glm::vec3 d = *pts[k] - centre;
				sp[k] = glm::vec2((glm::dot(d, right) * 0.5f) * scale.x + (float)target.width * 0.5f,
					(float)target.height * 0.5f - (glm::dot(d, up) * 0.5f) * scale.y);
				z[k] = glm::dot(d, dir);
			}
			const float area = edge(sp[0], sp[1], sp[2]);
			if (glm::abs(area) < 1e-8f)
				continue;
			const float invArea = 1.0f / area;
			const int x0 = glm::max((int)std::floor(glm::min(sp[0].x, glm::min(sp[1].x, sp[2].x))), 0);
			const int y0 = glm::max((int)std::floor(glm::min(sp[0].y, glm::min(sp[1].y, sp[2].y))), 0);
			const int x1 = glm::min((int)std::ceil(glm::max(sp[0].x, glm::max(sp[1].x, sp[2].x))), (int)target.width - 1);
			const int y1 = glm::min((int)std::ceil(glm::max(sp[0].y, glm::max(sp[1].y, sp[2].y))), (int)target.height - 1);
			for (int y = y0; y <= y1; ++y)
			{
				for (int x = x0; x <= x1; ++x)
				{
					const glm::vec2 p((float)x + 0.5f, (float)y + 0.5f);
					const float w0 = edge(sp[1], sp[2], p) * invArea;
					const float w1 = edge(sp[2], sp[0], p) * invArea;
					const float w2 = 1.0f - w0 - w1;
					if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f)
						continue;
					const size_t idx = (size_t)y * target.width + (size_t)x;
					const float depth = w0 * z[0] + w1 * z[1] + w2 * z[2];
					if (depth <= target.depth[idx])
						continue;
					if (leaves)
					{
						const glm::vec2 uv = glm::vec2(mesh.texCoords[i0]) * w0 + glm::vec2(mesh.texCoords[i1]) * w1 + glm::vec2(mesh.texCoords[i2]) * w2;
						float alpha = 1.0f;
						sampleWrap(image, uv, alpha);
						if (alpha < 0.5f)
							continue;
					}
					target.depth[idx] = depth;
					target.leaf[idx] = leaves ? 1 : 0;
				}
			}
		}
	}

	uint8 toByte(float v) { return (uint8)(glm::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

	// Resolves a supersampled view into rows of the mask's level 0: per texel the cover, the leaf share and the mean depth
	// (0..1 of `depthRange`). A vertical card passes `back`: its depth is half the thickness between the two surfaces.
	void resolveView(const FrameTarget& target, const FrameTarget* back, float depthRange, oc::vector<float>& outCover, oc::vector<float>& outLeaf,
		oc::vector<float>& outDepth, uint32 outWidth, uint32 offsetY)
	{
		const uint32 w = target.width / SUPERSAMPLE, h = target.height / SUPERSAMPLE;
		const float invRange = 1.0f / glm::max(depthRange, 1e-3f);
		for (uint32 y = 0; y < h; ++y)
			for (uint32 x = 0; x < w; ++x)
			{
				uint32 covered = 0, leaves = 0;
				float depth = 0.0f;
				for (uint32 sy = 0; sy < SUPERSAMPLE; ++sy)
					for (uint32 sx = 0; sx < SUPERSAMPLE; ++sx)
					{
						const size_t k = (size_t)(y * SUPERSAMPLE + sy) * target.width + (x * SUPERSAMPLE + sx);
						if (target.depth[k] <= -FLT_MAX)
							continue;
						++covered;
						leaves += target.leaf[k];
						if (!back)
							depth += glm::max(target.depth[k], 0.0f);
						else if (back->depth[k] > -FLT_MAX)
							depth += glm::max(0.5f * (target.depth[k] + back->depth[k]), 0.0f);
					}
				const size_t out = ((size_t)offsetY + y) * outWidth + x;
				outCover[out] = (float)covered / (float)(SUPERSAMPLE * SUPERSAMPLE);
				outLeaf[out] = covered > 0 ? (float)leaves / (float)covered : 0.0f;
				outDepth[out] = covered > 0 ? glm::min(depth / (float)covered * invRange, 1.0f) : 0.0f;
			}
	}

	void dilateMaskDepth(oc::vector<float>& depth, const oc::vector<float>& cover, uint32 size, uint32 stripHeight)
	{
		constexpr int PASSES = 8;
		oc::vector<uint8> known(depth.size());
		for (size_t i = 0; i < depth.size(); ++i)
			known[i] = cover[i] > 0.0f ? 1 : 0;
		oc::vector<float> next;
		oc::vector<uint8> nextKnown;
		for (int pass = 0; pass < PASSES; ++pass)
		{
			next = depth;
			nextKnown = known;
			for (uint32 y = 0; y < size; ++y)
			{
				const uint32 strip = y / stripHeight;
				for (uint32 x = 0; x < size; ++x)
				{
					const size_t idx = (size_t)y * size + x;
					if (known[idx])
						continue;
					float sum = 0.0f;
					uint32 count = 0;
					for (int dy = -1; dy <= 1; ++dy)
						for (int dx = -1; dx <= 1; ++dx)
						{
							const int nx = (int)x + dx, ny = (int)y + dy;
							if (nx < 0 || ny < 0 || nx >= (int)size || ny >= (int)size || (uint32)ny / stripHeight != strip)
								continue;
							const size_t n = (size_t)ny * size + (size_t)nx;
							if (!known[n])
								continue;
							sum += depth[n];
							++count;
						}
					if (count > 0)
					{
						next[idx] = sum / (float)count;
						nextKnown[idx] = 1;
					}
				}
			}
			depth.swap(next);
			known.swap(nextKnown);
		}
	}

	float maskCoverage(const oc::vector<float>& cover, float scale)
	{
		size_t solid = 0;
		for (const float c : cover)
			solid += c * scale >= 0.5f ? 1 : 0;
		return cover.empty() ? 0.0f : (float)solid / (float)cover.size();
	}

	// Two bytes a texel. The first is the cover, kept continuous across the alpha test: a step AT the test made the filtered
	// test speckle and flicker. The second is the depth (resolveView), spread into the empty texels around the crown.
	void encodeMaskLevel(const oc::vector<float>& cover, const oc::vector<float>& leaf, oc::vector<float> depth, float scale, float barkValue,
		uint32 size, uint32 stripHeight, oc::vector<uint8>& out)
	{
		dilateMaskDepth(depth, cover, size, stripHeight);
		out.resize(cover.size() * 2);
		for (size_t i = 0; i < cover.size(); ++i)
		{
			const float a = cover[i] * scale;
			out[i * 2] = toByte(a < barkValue ? a : glm::mix(1.0f, barkValue, leaf[i]));
			out[i * 2 + 1] = toByte(depth[i]);
		}
	}

	// The interior: 0 on the crown's surface, 1 at its core (optical depth to the nearest side of the box, over the visible core).
	void interiorField(const oc::vector<float>& tau, uint32 res, const glm::vec3& voxel, float crossing, oc::vector<float>& out)
	{
		const size_t count = (size_t)res * res * res;
		const auto index = [res](uint32 x, uint32 y, uint32 z) { return (size_t)x + res * ((size_t)y + res * (size_t)z); };
		oc::vector<float> best(count, FLT_MAX);
		for (uint32 axis = 0; axis < 3; ++axis)
		{
			const float scale = voxel[(int)axis] / crossing;
			for (uint32 b = 0; b < res; ++b)
				for (uint32 a = 0; a < res; ++a)
				{
					const auto at = [&](uint32 s)
					{
						return axis == 0 ? index(s, a, b) : axis == 1 ? index(a, s, b) : index(a, b, s);
					};
					float sum = 0.0f;
					for (uint32 s = 0; s < res; ++s)
					{
						const size_t idx = at(s);
						const float own = tau[idx] * scale;
						best[idx] = glm::min(best[idx], sum + 0.5f * own);
						sum += own;
					}
					sum = 0.0f;
					for (uint32 s = res; s-- > 0; )
					{
						const size_t idx = at(s);
						const float own = tau[idx] * scale;
						best[idx] = glm::min(best[idx], sum + 0.5f * own);
						sum += own;
					}
				}
		}
		constexpr float VISIBLE_TAU = 0.0202027f; // an opacity of 2 %: -ln(0.98)
		float core = 0.0f;
		for (size_t i = 0; i < count; ++i)
			if (tau[i] > VISIBLE_TAU)
				core = glm::max(core, best[i]);
		const float invCore = core > 0.0f ? 1.0f / core : 0.0f;
		out.resize(count);
		for (size_t i = 0; i < count; ++i)
			out[i] = glm::clamp(best[i] * invCore, 0.0f, 1.0f);
	}
}

namespace Procedural
{
	uint32 treeBakeHash(uint32 source, uint32 a, uint32 b)
	{
		return treeHash(BAKE_VERSION, treeHash(source, treeHash(a, b)));
	}

	void bakeTreeDensity(const TreePiece& piece, uint32 res, float leafCoverage, oc::vector<float>& out, TreeBillboardBox& outBox)
	{
		outBox = billboardBox(piece);
		out.assign((size_t)res * res * res, 0.0f);
		const glm::vec3 size = glm::max(outBox.max - outBox.min, glm::vec3(1e-3f));
		const glm::vec3 voxel = size / (float)res;
		const float invVoxelVolume = 1.0f / (voxel.x * voxel.y * voxel.z);
		const float minVoxel = glm::min(glm::min(voxel.x, voxel.y), voxel.z);
		auto splat = [&](const TreeMesh& mesh, float blockPerArea)
		{
			for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
			{
				const glm::vec3 a = mesh.positions[mesh.indices[t]];
				const glm::vec3 b = mesh.positions[mesh.indices[t + 1]];
				const glm::vec3 c = mesh.positions[mesh.indices[t + 2]];
				const float area = 0.5f * glm::length(glm::cross(b - a, c - a));
				if (area <= 0.0f)
					continue;
				const float longest = glm::max(glm::max(glm::length(b - a), glm::length(c - b)), glm::length(a - c));
				const uint32 n = glm::clamp((uint32)std::ceil(longest / (0.5f * minVoxel)), 1u, 32u);
				const float share = area * blockPerArea * invVoxelVolume / (float)(n * (n + 1) / 2);
				for (uint32 i = 0; i < n; ++i)
					for (uint32 j = 0; i + j < n; ++j)
					{
						const float u = ((float)i + 1.0f / 3.0f) / (float)n, v = ((float)j + 1.0f / 3.0f) / (float)n;
						const glm::vec3 p = a + (b - a) * u + (c - a) * v;
						const glm::ivec3 cell = glm::clamp(glm::ivec3(glm::floor((p - outBox.min) / voxel)), glm::ivec3(0), glm::ivec3((int)res - 1));
						out[(size_t)cell.x + res * ((size_t)cell.y + res * (size_t)cell.z)] += share;
					}
			}
		};
		// Leaves only (bark would line a trunk into a dense column of voxels). A piece without leaves splats its bark instead.
		if (!piece.leaves[0].indices.empty())
			splat(piece.leaves[0], 0.5f * leafCoverage);
		else
			splat(piece.bark[0], 0.25f * leafCoverage);
	}

	uint32 treeVoxelLevels(uint32 res)
	{
		uint32 levels = 1;
		while ((res >> levels) >= TREE_VOXEL_MIN_RES)
			++levels;
		return levels;
	}

	uint32 treeVoxelBricks(uint32 n)
	{
		return glm::max((n - 1 + TREE_VOXEL_BRICK - 1) / TREE_VOXEL_BRICK, 1u);
	}

	TreeBillboardBox treeVoxelBox(const TreePiece& piece, uint32 res)
	{
		TreeBillboardBox box = billboardBox(piece);
		const glm::vec3 pad = (box.max - box.min) / (float)glm::max(res, 3u) * 1.5f;
		box.min -= pad;
		box.max += pad;
		return box;
	}

	void bakeTreeVoxels(const TreePiece& piece, const TreeBakeImage& bark, const TreeBakeImage& leaves, uint32 res, float albedoScale,
		TreeVoxelBake& out)
	{
		const auto toLinear = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
		const auto toSrgb = [](float c) { c = glm::clamp(c, 0.0f, 1.0f); return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; };

		const TreeBillboardBox box = treeVoxelBox(piece, res);
		const glm::vec3 voxel = (box.max - box.min) / (float)res;
		const float crossing = std::cbrt(voxel.x * voxel.y * voxel.z); // the length the stored opacity is for
		const float minVoxel = glm::min(glm::min(voxel.x, voxel.y), voxel.z);
		const size_t count = (size_t)res * res * res;
		const auto index = [res](uint32 x, uint32 y, uint32 z) { return (size_t)x + res * ((size_t)y + res * (size_t)z); };

		// ---- Level 0: the surfaces splatted by projected area ----
		struct Surface
		{
			oc::vector<float> area;
			oc::vector<glm::vec3> colour;
			oc::vector<glm::vec3> normal;
		};
		Surface leafSurface{ oc::vector<float>(count, 0.0f), oc::vector<glm::vec3>(count, glm::vec3(0.0f)), oc::vector<glm::vec3>(count, glm::vec3(0.0f)) };
		Surface barkSurface{ oc::vector<float>(count, 0.0f), oc::vector<glm::vec3>(count, glm::vec3(0.0f)), oc::vector<glm::vec3>(count, glm::vec3(0.0f)) };
		glm::vec3 leafMin(FLT_MAX), leafMax(-FLT_MAX);
		for (const glm::vec3& p : piece.leaves[0].positions)
		{
			leafMin = glm::min(leafMin, p);
			leafMax = glm::max(leafMax, p);
		}
		const glm::vec3 crownCentre = leafMin.x <= leafMax.x ? (leafMin + leafMax) * 0.5f : (box.min + box.max) * 0.5f;
		const auto splat = [&](const TreeMesh& mesh, const TreeBakeImage& image, float projected, bool outward, Surface& into)
		{
			if (image.size == 0 || mesh.texCoords.size() != mesh.positions.size() || mesh.normals.size() != mesh.positions.size())
				return;
			for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
			{
				const uint32 i0 = mesh.indices[t], i1 = mesh.indices[t + 1], i2 = mesh.indices[t + 2];
				const glm::vec3 a = mesh.positions[i0], b = mesh.positions[i1], c = mesh.positions[i2];
				const float triArea = 0.5f * glm::length(glm::cross(b - a, c - a));
				if (triArea <= 0.0f)
					continue;
				const float longest = glm::max(glm::max(glm::length(b - a), glm::length(c - b)), glm::length(a - c));
				const uint32 n = glm::clamp((uint32)std::ceil(longest / (0.5f * minVoxel)), 1u, 1024u);
				const float share = triArea * projected / (float)(n * (n + 1) / 2);
				const glm::vec2 ta = glm::vec2(mesh.texCoords[i0]), tb = glm::vec2(mesh.texCoords[i1]), tc = glm::vec2(mesh.texCoords[i2]);
				const glm::vec3 na = mesh.normals[i0], nb = mesh.normals[i1], nc = mesh.normals[i2];
				for (uint32 i = 0; i < n; ++i)
					for (uint32 j = 0; i + j < n; ++j)
					{
						const float u = ((float)i + 1.0f / 3.0f) / (float)n, v = ((float)j + 1.0f / 3.0f) / (float)n;
						float alpha = 1.0f;
						const glm::vec3 rgb = sampleWrap(image, ta + (tb - ta) * u + (tc - ta) * v, alpha);
						if (alpha <= 0.0f)
							continue;
						const glm::vec3 p = a + (b - a) * u + (c - a) * v;
						glm::vec3 nrm = na + (nb - na) * u + (nc - na) * v;
						const float nLen = glm::length(nrm);
						nrm = nLen > 1e-6f ? nrm / nLen : glm::vec3(0.0f, 1.0f, 0.0f);
						if (outward && glm::dot(nrm, p - crownCentre) < 0.0f)
							nrm = -nrm;
						const glm::ivec3 cell = glm::clamp(glm::ivec3(glm::floor((p - box.min) / voxel)), glm::ivec3(0), glm::ivec3((int)res - 1));
						const size_t idx = index((uint32)cell.x, (uint32)cell.y, (uint32)cell.z);
						const float w = share * alpha;
						into.area[idx] += w;
						into.colour[idx] += glm::vec3(toLinear(rgb.x), toLinear(rgb.y), toLinear(rgb.z)) * w;
						into.normal[idx] += nrm * w;
					}
			}
		};
		splat(piece.leaves[0], leaves, 0.5f, true, leafSurface);
		splat(piece.bark[0], bark, 0.5f, false, barkSurface);

		oc::vector<glm::vec3> colour(count, glm::vec3(0.0f)), normal(count, glm::vec3(0.0f));
		oc::vector<float> opacity(count, 0.0f), tau(count, 0.0f), interior(count, 0.0f);
		oc::vector<float> leafShare(count, 1.0f);
		glm::vec3 meanColour(0.0f);
		float meanWeight = 0.0f;
		oc::vector<uint8> filled(count, 0);
		const float invCross2 = 1.0f / (crossing * crossing);
		for (size_t i = 0; i < count; ++i)
		{
			const float leafArea = leafSurface.area[i], barkArea = barkSurface.area[i];
			if (leafArea + barkArea <= 0.0f)
				continue;
			tau[i] = (leafArea + barkArea) * invCross2;
			opacity[i] = 1.0f - std::exp(-tau[i]);
			const float barkSeen = std::exp(-leafArea * invCross2);
			const float weight = leafArea + barkArea * barkSeen;
			const glm::vec3 c = leafSurface.colour[i] + barkSurface.colour[i] * barkSeen;
			meanColour += c;
			meanWeight += weight;
			colour[i] = c / weight * albedoScale;
			normal[i] = (leafSurface.normal[i] + barkSurface.normal[i] * barkSeen) / weight;
			leafShare[i] = leafArea / weight;
			filled[i] = 1;
		}
		meanColour = meanWeight > 0.0f ? meanColour / meanWeight * albedoScale : glm::vec3(0.05f, 0.1f, 0.03f);

		// Bark bodies are solid: a bark wall whose normals agree makes the voxel one step behind it opaque.
		{
			constexpr float WALL_AGREE = 0.93f; // mean normal length that counts as a wall
			const glm::vec3 invVoxel = 1.0f / voxel;
			for (uint32 z = 0; z < res; ++z)
				for (uint32 y = 0; y < res; ++y)
					for (uint32 x = 0; x < res; ++x)
					{
						const size_t wall = index(x, y, z);
						const float barkArea = barkSurface.area[wall];
						if (barkArea <= 0.0f)
							continue;
						const glm::vec3 mean = barkSurface.normal[wall] / barkArea;
						if (glm::dot(mean, mean) < WALL_AGREE * WALL_AGREE)
							continue;
						const glm::vec3 inVoxels = mean * invVoxel;
						const float largest = glm::max(glm::max(glm::abs(inVoxels.x), glm::abs(inVoxels.y)), glm::abs(inVoxels.z));
						const glm::ivec3 behind = glm::ivec3((int)x, (int)y, (int)z) - glm::ivec3(glm::round(inVoxels / largest));
						if (behind.x < 0 || behind.y < 0 || behind.z < 0 || behind.x >= (int)res || behind.y >= (int)res || behind.z >= (int)res)
							continue;
						const size_t core = index((uint32)behind.x, (uint32)behind.y, (uint32)behind.z);
						opacity[core] = 1.0f;
						tau[core] = glm::max(tau[core], 1.0f);
						if (!filled[core])
						{
							colour[core] = colour[wall];
							normal[core] = normal[wall];
							leafShare[core] = leafShare[wall];
							filled[core] = 1;
						}
					}
		}
		leafSurface = {};
		barkSurface = {};

		// Colour and normal are dilated two rings into the empty voxels; the rest takes the mean colour.
		for (uint32 pass = 0; pass < 2; ++pass)
		{
			oc::vector<uint8> next = filled;
			for (uint32 z = 0; z < res; ++z)
				for (uint32 y = 0; y < res; ++y)
					for (uint32 x = 0; x < res; ++x)
					{
						const size_t idx = index(x, y, z);
						if (filled[idx])
							continue;
						glm::vec3 c(0.0f), nrm(0.0f);
						float leaf = 0.0f;
						uint32 k = 0;
						const int dx[6] = { 1, -1, 0, 0, 0, 0 }, dy[6] = { 0, 0, 1, -1, 0, 0 }, dz[6] = { 0, 0, 0, 0, 1, -1 };
						for (int d = 0; d < 6; ++d)
						{
							const int nx = (int)x + dx[d], ny = (int)y + dy[d], nz = (int)z + dz[d];
							if (nx < 0 || ny < 0 || nz < 0 || nx >= (int)res || ny >= (int)res || nz >= (int)res)
								continue;
							const size_t nIdx = index((uint32)nx, (uint32)ny, (uint32)nz);
							if (!filled[nIdx])
								continue;
							c += colour[nIdx];
							nrm += normal[nIdx];
							leaf += leafShare[nIdx];
							++k;
						}
						if (k == 0)
							continue;
						colour[idx] = c / (float)k;
						normal[idx] = nrm / (float)k;
						leafShare[idx] = leaf / (float)k;
						next[idx] = 1;
					}
			filled = oc::move(next);
		}
		for (size_t i = 0; i < count; ++i)
			if (!filled[i])
				colour[i] = meanColour;

		interiorField(tau, res, voxel, crossing, interior);

		// ---- The levels, cut into bricks ----
		constexpr uint32 B = TREE_VOXEL_BRICK, S = TREE_VOXEL_BRICK_TEXELS, C = TREE_VOXEL_SURFACE_TEXELS;
		static_assert(2 * C == S && 4 * C * C == S * S, "the surface atlas is half the opacity atlas each way");
		constexpr size_t OPACITY_BYTES = (size_t)S * S * S;         // a brick's opacity: [z][y][x]
		constexpr size_t SURFACE_BYTES = (size_t)C * C * C * 4 * 2; // its surface: the colour set, then the normal set, RGBA [z][y][x]
		const uint32 levels = treeVoxelLevels(res);
		struct LevelIndex
		{
			uint32 bricks = 0;       // per axis
			oc::vector<uint32> slots; // per brick: its atlas slot, 0 = empty
		};
		oc::vector<LevelIndex> levelIndex(levels);
		oc::vector<uint8> opacityBricks(OPACITY_BYTES, 0), surfaceBricks(SURFACE_BYTES, 0); // slot 0: the header
		uint32 numSlots = 1;
		out = {};
		uint32 n = res;
		for (uint32 level = 0; level < levels; ++level)
		{
			if (level > 0)
			{
				const uint32 m = n / 2;
				const auto childIdx = [n](uint32 x, uint32 y, uint32 z) { return (size_t)x + n * ((size_t)y + n * (size_t)z); };
				const size_t coarse = (size_t)m * m * m;
				oc::vector<float> cOpacity(coarse), cInterior(coarse), cLeafShare(coarse);
				oc::vector<glm::vec3> cColour(coarse), cNormal(coarse);
				for (uint32 z = 0; z < m; ++z)
					for (uint32 y = 0; y < m; ++y)
						for (uint32 x = 0; x < m; ++x)
						{
							float t[2][2][2];
							float weight = 0.0f, inter = 0.0f, leaf = 0.0f;
							glm::vec3 c(0.0f), nrm(0.0f);
							for (uint32 k = 0; k < 8; ++k)
							{
								const uint32 ox = k & 1u, oy = (k >> 1) & 1u, oz = k >> 2;
								const size_t idx = childIdx(2 * x + ox, 2 * y + oy, 2 * z + oz);
								t[ox][oy][oz] = 1.0f - opacity[idx];
								const float w = opacity[idx] + 1e-3f;
								weight += w;
								c += colour[idx] * w;
								nrm += normal[idx] * w;
								inter += interior[idx] * w;
								leaf += leafShare[idx] * w;
							}
							float transmit = 0.0f;
							for (uint32 i = 0; i < 2; ++i)
								for (uint32 j = 0; j < 2; ++j)
									transmit += t[0][i][j] * t[1][i][j] + t[i][0][j] * t[i][1][j] + t[i][j][0] * t[i][j][1];
							const size_t cIdx = (size_t)x + m * ((size_t)y + m * (size_t)z);
							cOpacity[cIdx] = 1.0f - transmit / 12.0f;
							cColour[cIdx] = c / weight;
							cNormal[cIdx] = nrm / weight;
							cInterior[cIdx] = inter / weight;
							cLeafShare[cIdx] = leaf / weight;
						}
				opacity = oc::move(cOpacity);
				colour = oc::move(cColour);
				normal = oc::move(cNormal);
				interior = oc::move(cInterior);
				leafShare = oc::move(cLeafShare);
				n = m;
			}
			const uint32 D = treeVoxelBricks(n);
			LevelIndex& levelBricks = levelIndex[level];
			levelBricks.bricks = D;
			levelBricks.slots.assign((size_t)D * D * D, 0u);
			out.bricksTotal += D * D * D;
			const auto voxelIdx = [n](uint32 x, uint32 y, uint32 z) { return (size_t)x + n * ((size_t)y + n * (size_t)z); };
			const float spacing = (float)B / (float)(C - 1);
			for (uint32 kz = 0; kz < D; ++kz)
				for (uint32 ky = 0; ky < D; ++ky)
					for (uint32 kx = 0; kx < D; ++kx)
					{
						const glm::uvec3 first(kx * B, ky * B, kz * B);
						uint8 block[OPACITY_BYTES];
						bool any = false;
						for (uint32 z = 0; z < S; ++z)
							for (uint32 y = 0; y < S; ++y)
								for (uint32 x = 0; x < S; ++x)
								{
									const glm::uvec3 v = first + glm::uvec3(x, y, z);
									const uint8 a = v.x < n && v.y < n && v.z < n ? toByte(opacity[voxelIdx(v.x, v.y, v.z)]) : (uint8)0;
									block[x + S * (y + S * z)] = a;
									any |= a != 0;
								}
						if (!any)
							continue;
						levelBricks.slots[kx + D * ((size_t)ky + D * (size_t)kz)] = numSlots++;
						opacityBricks.insert(opacityBricks.end(), block, block + OPACITY_BYTES);

						uint8 surface[SURFACE_BYTES];
						for (uint32 jz = 0; jz < C; ++jz)
							for (uint32 jy = 0; jy < C; ++jy)
								for (uint32 jx = 0; jx < C; ++jx)
								{
									const glm::vec3 centre = glm::min(glm::vec3(first) + glm::vec3((float)jx, (float)jy, (float)jz) * spacing, glm::vec3((float)(n - 1)));
									const glm::ivec3 lo = glm::max(glm::ivec3(glm::ceil(centre - spacing + 1e-4f)), glm::ivec3(0));
									const glm::ivec3 hi = glm::min(glm::ivec3(glm::floor(centre + spacing - 1e-4f)), glm::ivec3((int)n - 1));
									glm::vec3 c(0.0f), nrm(0.0f);
									float inter = 0.0f, leaf = 0.0f, weight = 0.0f;
									for (int z = lo.z; z <= hi.z; ++z)
									{
										const float wz = 1.0f - glm::abs((float)z - centre.z) / spacing;
										for (int y = lo.y; y <= hi.y; ++y)
										{
											const float wzy = wz * (1.0f - glm::abs((float)y - centre.y) / spacing);
											for (int x = lo.x; x <= hi.x; ++x)
											{
												const size_t idx = voxelIdx((uint32)x, (uint32)y, (uint32)z);
												const float w = wzy * (1.0f - glm::abs((float)x - centre.x) / spacing) * (opacity[idx] + 1e-4f);
												c += colour[idx] * w;
												nrm += normal[idx] * w;
												inter += interior[idx] * w;
												leaf += leafShare[idx] * w;
												weight += w;
											}
										}
									}
									const float inv = weight > 0.0f ? 1.0f / weight : 0.0f;
									const size_t texel = ((size_t)jx + C * ((size_t)jy + C * (size_t)jz)) * 4;
									uint8* colourTexel = surface + texel;
									uint8* normalTexel = surface + (size_t)C * C * C * 4 + texel;
									colourTexel[0] = toByte(toSrgb(c.x * inv));
									colourTexel[1] = toByte(toSrgb(c.y * inv));
									colourTexel[2] = toByte(toSrgb(c.z * inv));
									colourTexel[3] = toByte(inter * inv);
									const glm::vec3 meanNormal = glm::clamp(nrm * inv, glm::vec3(-1.0f), glm::vec3(1.0f));
									normalTexel[0] = toByte(meanNormal.x * 0.5f + 0.5f);
									normalTexel[1] = toByte(meanNormal.y * 0.5f + 0.5f);
									normalTexel[2] = toByte(meanNormal.z * 0.5f + 0.5f);
									normalTexel[3] = toByte(leaf * inv);
								}
						surfaceBricks.insert(surfaceBricks.end(), surface, surface + SURFACE_BYTES);
					}
		}
		out.bricks = numSlots - 1;

		// ---- The atlases ----
		uint32 cols = 2, colsLog2 = 1;
		while (cols < TREE_VOXEL_MAX_COLS && (size_t)cols * cols * S < numSlots)
		{
			cols *= 2;
			++colsLog2;
		}
		const uint32 rows = (numSlots + cols - 1) / cols;
		out.width = cols * S * S;
		out.height = rows * S;
		const uint32 surfaceWidth = out.width / 2, surfaceHeight = out.height / 2;
		out.opacity.assign((size_t)out.width * out.height, 0);
		out.surface.assign((size_t)surfaceWidth * surfaceHeight * 4, 0);
		for (uint32 slot = 0; slot < numSlots; ++slot)
		{
			const uint32 col = slot % cols, row = slot / cols;
			const uint8* opacitySrc = &opacityBricks[(size_t)slot * OPACITY_BYTES];
			for (uint32 z = 0; z < S; ++z)
				for (uint32 y = 0; y < S; ++y)
					memcpy(&out.opacity[(size_t)(row * S + y) * out.width + (size_t)col * S * S + z * S], opacitySrc + S * (y + S * z), S);
			const uint8* surfaceSrc = &surfaceBricks[(size_t)slot * SURFACE_BYTES];
			for (uint32 set = 0; set < 2; ++set)
				for (uint32 z = 0; z < C; ++z)
					for (uint32 y = 0; y < C; ++y)
						memcpy(&out.surface[((size_t)(row * C + y) * surfaceWidth + (size_t)col * 2 * C * C + set * C * C + z * C) * 4],
							surfaceSrc + ((size_t)set * C * C * C + C * (y + C * z)) * 4, (size_t)C * 4);
		}

		// ---- The index ----
		uint32 resLog2 = 0;
		while ((1u << resLog2) < res)
			++resLog2;
		out.indexWidth = levelIndex[0].bricks * levelIndex[0].bricks;
		out.indexHeight = 1;
		for (const LevelIndex& entry : levelIndex)
			out.indexHeight += entry.bricks;
		out.index.assign((size_t)out.indexWidth * out.indexHeight * 4, 0);
		out.index[0] = (uint8)resLog2;
		out.index[1] = (uint8)levels;
		out.index[2] = (uint8)colsLog2;
		out.index[3] = 255;
		uint32 baseY = 1;
		oc::vector<uint8> reach;
		for (const LevelIndex& entry : levelIndex)
		{
			const uint32 D = entry.bricks;
			// An empty brick's reach (the index's alpha): its Chebyshev distance to the nearest stored brick; a stored brick is 0.
			reach.assign((size_t)D * D * D, 0);
			for (size_t i = 0; i < reach.size(); ++i)
				reach[i] = entry.slots[i] != 0u ? (uint8)0 : (uint8)255;
			const auto relax = [&](int x, int y, int z, int sign)
			{
				uint8& value = reach[(size_t)x + D * ((size_t)y + D * (size_t)z)];
				// The 13 neighbours already visited in this pass.
				for (int dz = -1; dz <= 0; ++dz)
					for (int dy = -1; dy <= (dz < 0 ? 1 : 0); ++dy)
						for (int dx = -1; dx <= ((dz < 0 || dy < 0) ? 1 : -1); ++dx)
						{
							const int nx = x + dx * sign, ny = y + dy * sign, nz = z + dz * sign;
							if (nx < 0 || ny < 0 || nz < 0 || nx >= (int)D || ny >= (int)D || nz >= (int)D)
								continue;
							const uint8 neighbour = reach[(size_t)nx + D * ((size_t)ny + D * (size_t)nz)];
							if (neighbour < 255 && neighbour + 1 < value)
								value = (uint8)(neighbour + 1);
						}
			};
			for (int z = 0; z < (int)D; ++z)
				for (int y = 0; y < (int)D; ++y)
					for (int x = 0; x < (int)D; ++x)
						relax(x, y, z, 1);
			for (int z = (int)D - 1; z >= 0; --z)
				for (int y = (int)D - 1; y >= 0; --y)
					for (int x = (int)D - 1; x >= 0; --x)
						relax(x, y, z, -1);
			for (uint32 z = 0; z < D; ++z)
				for (uint32 y = 0; y < D; ++y)
					for (uint32 x = 0; x < D; ++x)
					{
						const size_t brick = x + D * ((size_t)y + D * (size_t)z);
						const uint32 slot = entry.slots[brick];
						uint8* texel = &out.index[((size_t)(baseY + y) * out.indexWidth + x + z * D) * 4];
						texel[0] = (uint8)(slot & 255u);
						texel[1] = (uint8)((slot >> 8) & 255u);
						texel[2] = (uint8)((slot >> 16) & 255u);
						texel[3] = reach[brick];
					}
			baseY += D;
		}
	}

	void treeVoxelBoxMesh(const TreeBillboardBox& box, TreeMesh& out)
	{
		out = {};
		constexpr uint32 SLICES = 1;
		const glm::vec3 size = box.max - box.min;
		for (uint32 r = 0; r <= SLICES; ++r)
			for (uint32 c = 0; c < 4; ++c)
			{
				const glm::vec3 grid((float)(c & 1u), (float)r / (float)SLICES, (float)(c >> 1));
				out.positions.push_back(box.min + grid * size);
				out.normals.push_back(grid);
				out.tangents.push_back(size);
				out.bitangents.push_back(glm::vec3(0.0f, 0.0f, 1.0f));
				out.texCoords.push_back(glm::vec3(0.0f, 0.0f, TREE_VOXEL_BOX_WIND_CODE));
				out.bones.push_back(0);
			}
		// Vertex = ring * 4 + (x | z << 1); vertex 0 is the box's minimum corner (TreeSystem::uploadSpecies reads the box from it).
		// The FIRST quad (-Y) is all any pass draws: keep it first and keep its winding (the shadow pipeline culls front faces).
		const auto vertex = [](uint32 x, uint32 ring, uint32 z) { return ring * 4u + (x | (z << 1)); };
		const auto quad = [&out](uint32 a, uint32 b, uint32 c, uint32 d) { out.indices.insert(out.indices.end(), { a, b, c, a, c, d }); };
		quad(vertex(0, 0, 0), vertex(1, 0, 0), vertex(1, 0, 1), vertex(0, 0, 1));                               // -Y
		quad(vertex(0, SLICES, 0), vertex(0, SLICES, 1), vertex(1, SLICES, 1), vertex(1, SLICES, 0));           // +Y
		for (uint32 r = 0; r < SLICES; ++r)
		{
			quad(vertex(0, r, 0), vertex(0, r, 1), vertex(0, r + 1, 1), vertex(0, r + 1, 0)); // -X
			quad(vertex(1, r, 0), vertex(1, r + 1, 0), vertex(1, r + 1, 1), vertex(1, r, 1)); // +X
			quad(vertex(0, r, 0), vertex(0, r + 1, 0), vertex(1, r + 1, 0), vertex(1, r, 0)); // -Z
			quad(vertex(0, r, 1), vertex(1, r, 1), vertex(1, r + 1, 1), vertex(0, r + 1, 1)); // +Z
		}
	}

	TreeBillboardBox billboardBox(const TreePiece& piece)
	{
		glm::vec3 mn(FLT_MAX), mx(-FLT_MAX);
		for (const TreeMesh* mesh : { &piece.bark[0], &piece.leaves[0] })
			for (const glm::vec3& p : mesh->positions)
			{
				mn = glm::min(mn, p);
				mx = glm::max(mx, p);
			}
		if (mn.x > mx.x)
			return {};
		return { mn, glm::max(mx, mn + 1e-3f) };
	}

	TreeBillboardLayout billboardLayout(uint32 size)
	{
		constexpr uint32 NUM_STRIPS = 3;
		TreeBillboardLayout layout;
		// Strip boundaries stay on texel boundaries at every mip, so no mip or BC block mixes two cards.
		const uint32 raw = size / NUM_STRIPS;
		uint32 p = 1;
		while (raw / (p * 2) >= 4)
			p *= 2;
		layout.stripHeight = glm::max(raw / p, 1u) * p;
		layout.numMips = 1;
		for (uint32 s = p; s > 1; s /= 2)
			++layout.numMips;
		return layout;
	}

	struct CardView
	{
		glm::vec3 centre;
		glm::vec3 right;
		glm::vec3 up;
		glm::vec3 normal;
		glm::vec2 halfExtent;
	};

	// The vertical cards' planes pass through the trunk axis, not the box centre (the crown's spread pushes the centre off it).
	static void billboardCards(const TreeBillboardBox& box, float topCardHeight, CardView (&views)[3])
	{
		const glm::vec3 centre = (box.min + box.max) * 0.5f;
		const glm::vec3 half = (box.max - box.min) * 0.5f;
		views[0] = { glm::vec3(0.0f, centre.y, centre.z), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f),
			glm::vec3(1.0f, 0.0f, 0.0f), glm::vec2(half.y, half.z) };
		views[1] = { glm::vec3(centre.x, centre.y, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(-1.0f, 0.0f, 0.0f),
			glm::vec3(0.0f, 0.0f, 1.0f), glm::vec2(half.y, half.x) };
		const float maxX = glm::max(-box.min.x, box.max.x), maxZ = glm::max(-box.min.z, box.max.z);
		views[2] = { glm::vec3(0.0f, glm::mix(box.min.y, box.max.y, topCardHeight), 0.0f), glm::vec3(0.0f, 0.0f, 1.0f),
			glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec2(maxZ, maxX) };
	}

	// A card's depth range (m): what the mask's depth at 1 stands for, off the card's plane.
	static glm::vec3 billboardDepthRanges(const TreeBillboardBox& box, float topCardHeight)
	{
		return glm::max(glm::vec3(glm::max(-box.min.x, box.max.x), glm::max(-box.min.z, box.max.z),
			(box.max.y - box.min.y) * (1.0f - topCardHeight)), glm::vec3(1e-3f));
	}

	void billboardMesh(const TreeBillboardBox& box, uint32 size, float topCardHeight, TreeMesh& out)
	{
		CardView views[3];
		billboardCards(box, topCardHeight, views);
		const glm::vec3 depthRanges = billboardDepthRanges(box, topCardHeight);
		const float stripV = (float)billboardLayout(size).stripHeight / (float)size;
		// The crown shape's radii go in every vertex's tangent: a ray hit takes its normal from them (tree_card.inc.glsl).
		const glm::vec3 crownRadii(glm::max(-box.min.x, box.max.x), (box.max.y - box.min.y) * 0.5f, glm::max(-box.min.z, box.max.z));
		for (uint32 v = 0; v < 3; ++v)
		{
			const CardView& view = views[v];
			const glm::vec3 r = view.right * view.halfExtent.x;
			const glm::vec3 u = view.up * view.halfExtent.y;
			const glm::vec3 corners[4] = { view.centre - r - u, view.centre + r - u, view.centre + r + u, view.centre - r + u };
			const glm::vec2 uvs[4] = { { 0.0f, 1.0f }, { 1.0f, 1.0f }, { 1.0f, 0.0f }, { 0.0f, 0.0f } };
			const glm::vec3 normal = view.normal * depthRanges[(int)v];
			for (int face = 0; face < 2; ++face)
			{
				const uint32 base = out.numVertices();
				for (int k = 0; k < 4; ++k)
				{
					out.positions.push_back(corners[k]);
					out.normals.push_back(face == 0 ? normal : -normal);
					out.tangents.push_back(crownRadii);
					out.bitangents.push_back(view.up);
					out.texCoords.push_back(glm::vec3(uvs[k].x, (uvs[k].y + (float)v) * stripV, 0.0f)); // z 0: no wind payload
					out.bones.push_back(0);
				}
				if (face == 0)
					out.indices.insert(out.indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
				else
					out.indices.insert(out.indices.end(), { base, base + 2, base + 1, base, base + 3, base + 2 });
			}
		}
	}

	void bakeBillboardMask(const TreePiece& piece, const TreeBakeImage& leaves, uint32 size, float barkValue, float topCardHeight,
		oc::vector<oc::vector<uint8>>& outMips)
	{
		const TreeBillboardLayout layout = billboardLayout(size);
		oc::vector<float> cover((size_t)size * size, 0.0f), leaf((size_t)size * size, 0.0f), depth((size_t)size * size, 0.0f);
		const TreeBillboardBox box = billboardBox(piece);
		CardView views[3];
		billboardCards(box, topCardHeight, views);
		const glm::vec3 depthRanges = billboardDepthRanges(box, topCardHeight);
		FrameTarget target, back;
		for (uint32 v = 0; v < 3; ++v)
		{
			const ViewBasis view{ views[v].centre, views[v].right, views[v].up, views[v].normal, views[v].halfExtent };
			target.clear(size * SUPERSAMPLE, layout.stripHeight * SUPERSAMPLE);
			rasterMesh(target, piece.bark[0], view, leaves, false);
			rasterMesh(target, piece.leaves[0], view, leaves, true);
			const bool vertical = v < 2;
			if (vertical)
			{
				const ViewBasis behind{ view.centre, view.right, view.up, -view.dir, view.halfExtent };
				back.clear(size * SUPERSAMPLE, layout.stripHeight * SUPERSAMPLE);
				rasterMesh(back, piece.bark[0], behind, leaves, false);
				rasterMesh(back, piece.leaves[0], behind, leaves, true);
			}
			resolveView(target, vertical ? &back : nullptr, depthRanges[(int)v], cover, leaf, depth, size, v * layout.stripHeight);
		}

		// Mip levels: the cover is averaged unscaled; the test scale is a binary search that keeps level 0's solid share.
		outMips.clear();
		outMips.resize(layout.numMips);
		const float targetCoverage = maskCoverage(cover, 1.0f);
		encodeMaskLevel(cover, leaf, depth, 1.0f, barkValue, size, layout.stripHeight, outMips[0]);
		uint32 levelSize = size;
		for (uint32 k = 1; k < layout.numMips; ++k)
		{
			const uint32 half = levelSize / 2;
			oc::vector<float> coverNext((size_t)half * half), leafNext((size_t)half * half), depthNext((size_t)half * half);
			for (uint32 y = 0; y < half; ++y)
				for (uint32 x = 0; x < half; ++x)
				{
					float c = 0.0f, l = 0.0f, d = 0.0f;
					for (uint32 s = 0; s < 4; ++s)
					{
						const size_t src = (size_t)(y * 2 + (s >> 1)) * levelSize + (x * 2 + (s & 1));
						c += cover[src];
						l += cover[src] * leaf[src];
						d += cover[src] * depth[src];
					}
					coverNext[(size_t)y * half + x] = c * 0.25f;
					leafNext[(size_t)y * half + x] = c > 0.0f ? l / c : 0.0f;
					depthNext[(size_t)y * half + x] = c > 0.0f ? d / c : 0.0f;
				}
			cover = oc::move(coverNext);
			leaf = oc::move(leafNext);
			depth = oc::move(depthNext);
			levelSize = half;
			float lo = 0.0f, hi = 8.0f;
			for (int i = 0; i < 16; ++i)
			{
				const float mid = (lo + hi) * 0.5f;
				(maskCoverage(cover, mid) < targetCoverage ? lo : hi) = mid;
			}
			encodeMaskLevel(cover, leaf, depth, hi, barkValue, levelSize, layout.stripHeight >> k, outMips[k]);
		}
	}
}
