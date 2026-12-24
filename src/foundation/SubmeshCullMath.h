#pragma once

#include "foundation/ScopePoseMath.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <queue>
#include <span>
#include <unordered_map>
#include <vector>

namespace FTS::Foundation
{
	// IEEE-754 binary16 (half-float) to binary32 decoder for Creation Engine BSGraphics vertex positions (!VF_FULLPREC).
	[[nodiscard]] inline float DecodeHalfFloat16(std::uint16_t h) noexcept
	{
		const std::uint32_t sign = static_cast<std::uint32_t>(h & 0x8000u) << 16;
		const std::uint32_t exp = (h >> 10) & 0x1Fu;
		const std::uint32_t mant = h & 0x03FFu;

		std::uint32_t bits = 0;
		if (exp == 0) {
			if (mant == 0) {
				bits = sign;
			} else {
				// Subnormal binary16 -> normalized binary32
				std::uint32_t m = mant;
				std::uint32_t e = 127u - 14u;
				while ((m & 0x0400u) == 0u) {
					m <<= 1;
					--e;
				}
				m &= 0x03FFu;
				bits = sign | (e << 23) | (m << 13);
			}
		} else if (exp == 31u) {
			// Clamp Inf/NaN to 0.0f defensively so corrupt NIF vertex data can never poison bounding math
			return 0.0f;
		} else {
			bits = sign | ((exp + (127u - 15u)) << 23) | (mant << 13);
		}

		float out = 0.0f;
		std::memcpy(&out, &bits, sizeof(float));
		return out;
	}

	// Unpack local-space 3D vertex positions from a raw Creation Engine vertex buffer slice.
	// VA_POSITION always starts at byte offset 0 of each vertex:
	// - fullPrecision == true  (VF_FULLPREC): float32 x, y, z (12+ bytes)
	// - fullPrecision == false (default):  float16 x, y, z, w (8+ bytes)
	[[nodiscard]] inline std::vector<Vec3> DecodeVertexPositionsFO4(
		std::span<const std::uint8_t> rawVertexBytes,
		std::uint32_t numVertices,
		std::uint32_t vertexStride,
		bool fullPrecision)
	{
		std::vector<Vec3> positions;
		const std::uint32_t minBytesPerPos = fullPrecision ? 12u : 6u;
		if (numVertices == 0 || vertexStride < minBytesPerPos) {
			return positions;
		}
		const std::size_t requiredBytes = static_cast<std::size_t>(numVertices - 1u) * vertexStride + minBytesPerPos;
		if (rawVertexBytes.size() < requiredBytes) {
			return positions;
		}

		positions.resize(numVertices);
		for (std::uint32_t i = 0; i < numVertices; ++i) {
			const std::uint8_t* ptr = rawVertexBytes.data() + static_cast<std::size_t>(i) * vertexStride;
			if (fullPrecision) {
				float xyz[3]{};
				std::memcpy(xyz, ptr, sizeof(xyz));
				positions[i] = {
					std::isfinite(xyz[0]) ? xyz[0] : 0.0f,
					std::isfinite(xyz[1]) ? xyz[1] : 0.0f,
					std::isfinite(xyz[2]) ? xyz[2] : 0.0f
				};
			} else {
				std::uint16_t hxyz[3]{};
				std::memcpy(hxyz, ptr, sizeof(hxyz));
				positions[i] = {
					DecodeHalfFloat16(hxyz[0]),
					DecodeHalfFloat16(hxyz[1]),
					DecodeHalfFloat16(hxyz[2])
				};
			}
		}
		return positions;
	}

	struct SubmeshIslandInfo
	{
		std::uint32_t islandId{ 0 };
		std::uint32_t triangleCount{ 0 };
		Vec3 centroid{};
		float boundingRadius{ 0.0f };
		float radialDistToAxis{ 0.0f };
		float axialCoord{ 0.0f };
		float avgAbsAxialNormalDot{ 0.0f };
	};

	struct ConnectedIslandsAnalysis
	{
		std::vector<std::uint32_t> triangleToIslandId; // size == numTriangles
		std::vector<SubmeshIslandInfo> islands;        // sorted by optical-axis relevance (closest bore blockers first)
	};

	// Clusters triangles inside a single merged BSTriShape into 3D position-welded connected components.
	// Welding by quantized 3D coordinates (0.001 game unit ≈ 0.014 mm) merges UV/hard-normal seams of the
	// same physical scope housing into a single component while keeping physically separate lenses, reticle
	namespace Detail
	{
		struct QuantizedPosKey
		{
			std::int64_t x;
			std::int64_t y;
			std::int64_t z;
			bool operator==(const QuantizedPosKey&) const noexcept = default;
		};

		struct QuantizedPosHash
		{
			std::size_t operator()(const QuantizedPosKey& k) const noexcept
			{
				std::uint64_t h = static_cast<std::uint64_t>(k.x) * 0x9E3779B185EBCA87ULL;
				h ^= static_cast<std::uint64_t>(k.y) * 0xC2B2AE3D27D4EB4FULL + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
				h ^= static_cast<std::uint64_t>(k.z) * 0x165667B19E3779F9ULL + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
				return static_cast<std::size_t>(h);
			}
		};

		[[nodiscard]] inline std::vector<std::uint32_t> WeldQuantizedPositions(std::span<const Vec3> positions)
		{
			std::vector<std::uint32_t> weldedVert(positions.size());
			std::unordered_map<QuantizedPosKey, std::uint32_t, QuantizedPosHash> posMap;
			posMap.reserve(positions.size());
			for (std::uint32_t v = 0; v < static_cast<std::uint32_t>(positions.size()); ++v) {
				const auto& p = positions[v];
				const QuantizedPosKey key{
					static_cast<std::int64_t>(std::llround(static_cast<double>(p.x) * 1000.0)),
					static_cast<std::int64_t>(std::llround(static_cast<double>(p.y) * 1000.0)),
					static_cast<std::int64_t>(std::llround(static_cast<double>(p.z) * 1000.0))
				};
				auto [it, inserted] = posMap.emplace(key, v);
				weldedVert[v] = inserted ? v : it->second;
			}
			return weldedVert;
		}
	}

	// planes, and dust caps as distinct selectable islands.
	[[nodiscard]] inline ConnectedIslandsAnalysis AnalyzeConnectedTriangleIslands(
		std::span<const Vec3> positions,
		std::span<const std::uint32_t> indices,
		const Vec3& opticalOrigin,
		const Vec3& opticalAxis)
	{
		ConnectedIslandsAnalysis out{};
		const std::size_t numTris = indices.size() / 3u;
		if (numTris == 0 || positions.empty()) {
			return out;
		}

		const std::vector<std::uint32_t> weldedVert = Detail::WeldQuantizedPositions(positions);

		// Disjoint-set (Union-Find) over triangles via welded vertices
		std::vector<std::uint32_t> parent(numTris);
		for (std::size_t t = 0; t < numTris; ++t) {
			parent[t] = static_cast<std::uint32_t>(t);
		}
		auto findRoot = [&](std::uint32_t x) noexcept {
			while (parent[x] != x) {
				parent[x] = parent[parent[x]];
				x = parent[x];
			}
			return x;
		};
		auto unite = [&](std::uint32_t a, std::uint32_t b) noexcept {
			const std::uint32_t ra = findRoot(a);
			const std::uint32_t rb = findRoot(b);
			if (ra != rb) {
				if (ra < rb) parent[rb] = ra;
				else parent[ra] = rb;
			}
		};

		std::vector<std::int32_t> firstTriForWeldedVert(positions.size(), -1);
		for (std::size_t t = 0; t < numTris; ++t) {
			for (std::size_t k = 0; k < 3; ++k) {
				const std::uint32_t rawIdx = indices[t * 3u + k];
				if (rawIdx >= positions.size()) {
					continue;
				}
				const std::uint32_t wv = weldedVert[rawIdx];
				if (firstTriForWeldedVert[wv] >= 0) {
					unite(static_cast<std::uint32_t>(firstTriForWeldedVert[wv]), static_cast<std::uint32_t>(t));
				} else {
					firstTriForWeldedVert[wv] = static_cast<std::int32_t>(t);
				}
			}
		}

		// Assign deterministic dense island IDs [0 . K-1] in order of first triangle appearance
		// (deterministic ordering ensures saved `hiddenIslands` indices remain stable across sessions).
		const Vec3 unitAxis = Normalize(opticalAxis);
		std::unordered_map<std::uint32_t, std::uint32_t> rootToDenseId;
		out.triangleToIslandId.resize(numTris, 0u);

		struct IslandAccum
		{
			Vec3 centroidSum{};
			float normalDotSum{ 0.0f };
			std::uint32_t triCount{ 0 };
		};
		std::vector<IslandAccum> accums;

		for (std::size_t t = 0; t < numTris; ++t) {
			const std::uint32_t r = findRoot(static_cast<std::uint32_t>(t));
			auto [it, inserted] = rootToDenseId.emplace(r, static_cast<std::uint32_t>(accums.size()));
			const std::uint32_t id = it->second;
			if (inserted) {
				accums.emplace_back();
			}
			out.triangleToIslandId[t] = id;

			const std::uint32_t i0 = indices[t * 3u + 0];
			const std::uint32_t i1 = indices[t * 3u + 1];
			const std::uint32_t i2 = indices[t * 3u + 2];
			if (i0 < positions.size() && i1 < positions.size() && i2 < positions.size()) {
				const Vec3& p0 = positions[i0];
				const Vec3& p1 = positions[i1];
				const Vec3& p2 = positions[i2];
				const Vec3 c = (p0 + p1 + p2) * (1.0f / 3.0f);
				const Vec3 n = Cross(p1 - p0, p2 - p0);
				const float nLen = Length(n);
				const float absAxial = (nLen > 1e-7f) ? std::abs(Dot(n * (1.0f / nLen), unitAxis)) : 0.0f;

				accums[id].centroidSum = accums[id].centroidSum + c;
				accums[id].normalDotSum += absAxial;
				accums[id].triCount += 1u;
			}
		}

		out.islands.resize(accums.size());
		for (std::size_t id = 0; id < accums.size(); ++id) {
			auto& info = out.islands[id];
			info.islandId = static_cast<std::uint32_t>(id);
			info.triangleCount = accums[id].triCount;
			if (accums[id].triCount > 0) {
				const float inv = 1.0f / static_cast<float>(accums[id].triCount);
				info.centroid = accums[id].centroidSum * inv;
				info.avgAbsAxialNormalDot = accums[id].normalDotSum * inv;
			}
			const Vec3 rel = info.centroid - opticalOrigin;
			info.axialCoord = Dot(rel, unitAxis);
			info.radialDistToAxis = Length(rel - unitAxis * info.axialCoord);
		}

		// Compute bounding radius per island
		for (std::size_t t = 0; t < numTris; ++t) {
			const std::uint32_t id = out.triangleToIslandId[t];
			const Vec3& c = out.islands[id].centroid;
			float& maxR = out.islands[id].boundingRadius;
			for (std::size_t k = 0; k < 3; ++k) {
				const std::uint32_t idx = indices[t * 3u + k];
				if (idx < positions.size()) {
					maxR = std::max(maxR, Length(positions[idx] - c));
				}
			}
		}

		// Sort display list so small coaxial lens/reticle/cap islands appear at the top of the UI table
		std::sort(out.islands.begin(), out.islands.end(), [](const SubmeshIslandInfo& a, const SubmeshIslandInfo& b) {
			const bool aBoreCandidate = (a.radialDistToAxis <= 2.5f && a.boundingRadius <= 4.5f);
			const bool bBoreCandidate = (b.radialDistToAxis <= 2.5f && b.boundingRadius <= 4.5f);
			if (aBoreCandidate != bBoreCandidate) {
				return aBoreCandidate > bBoreCandidate;
			}
			return a.radialDistToAxis < b.radialDistToAxis;
		});

		return out;
	}

	struct BoreCylinderParams
	{
		bool enabled{ false };
		Vec3 origin{ 0.0f, 0.0f, 0.0f };
		Vec3 axis{ 0.0f, 1.0f, 0.0f };
		float boreRadius{ 1.70f };
		// Perspective ADS viewing-cone expansion slope (dR / dAxial for axial > 0, derived from eye-to-eyepiece distance).
		// Automatically clears forward inner tubes / sunshades / objective bells inside the player's enlarged close-eye frustum.
		float coneTanHalfAngle{ 0.0f };
		float axialBack{ 8.0f };
		float axialForward{ 36.0f };
		float rimNormalThreshold{ 0.35f };
	};

	struct FilteredSubmeshResult
	{
		std::vector<std::uint32_t> survivingIndices;
		// Prefix sum of surviving triangles: survivingTriPrefix[t] == count of surviving triangles in [0, t).
		// Allows O(1) exact index remapping for both whole-mesh DrawIndexed and segmented BSSubIndexTriShape draws.
		std::vector<std::uint32_t> survivingTriPrefix;
		std::uint32_t totalTriangles{ 0 };
		std::uint32_t culledTriangles{ 0 };
	};

	[[nodiscard]] inline FilteredSubmeshResult FilterSubmeshTriangles(
		std::span<const Vec3> positions,
		std::span<const std::uint32_t> indices,
		std::span<const std::uint32_t> triangleToIslandId,
		const BoreCylinderParams& bore,
		std::span<const std::uint32_t> hiddenIslands,
		std::int32_t hoverBlinkIslandId = -1,
		bool hoverBlinkInvertPhase = false,
		std::span<const std::uint32_t> hiddenTriangles = {},
		std::span<const std::uint32_t> protectedTriangles = {},
		std::span<const std::uint32_t> hoverBlinkTriangles = {})
	{
		FilteredSubmeshResult res{};
		const std::size_t numTris = indices.size() / 3u;
		res.totalTriangles = static_cast<std::uint32_t>(numTris);
		res.survivingTriPrefix.resize(numTris + 1u, 0u);
		res.survivingIndices.reserve(indices.size());

		const Vec3 unitAxis = Normalize(bore.axis);
		const float safeBoreR = std::max(bore.boreRadius, 0.02f);
		const float safeConeTan = std::clamp(bore.coneTanHalfAngle, 0.0f, 0.45f);
		const float minAxial = -std::max(bore.axialBack, 0.0f);
		const float maxAxial = std::max(bore.axialForward, 0.0f);
		const float normalThresh = std::clamp(bore.rimNormalThreshold, 0.02f, 0.98f);

		std::vector<std::uint8_t> triMask;
		constexpr std::uint8_t kTriHidden = 1u << 0;
		constexpr std::uint8_t kTriProtected = 1u << 1;
		constexpr std::uint8_t kTriHoverBlink = 1u << 2;
		if (!hiddenTriangles.empty() || !protectedTriangles.empty() || (hoverBlinkInvertPhase && !hoverBlinkTriangles.empty())) {
			triMask.assign(numTris, 0u);
			for (const std::uint32_t t : hiddenTriangles) {
				if (t < numTris) triMask[t] |= kTriHidden;
			}
			for (const std::uint32_t t : protectedTriangles) {
				if (t < numTris) triMask[t] |= kTriProtected;
			}
			if (hoverBlinkInvertPhase) {
				for (const std::uint32_t t : hoverBlinkTriangles) {
					if (t < numTris) triMask[t] |= kTriHoverBlink;
				}
			}
		}

		auto isIslandHidden = [&](std::uint32_t islandId) noexcept -> bool {
			bool hidden = std::find(hiddenIslands.begin(), hiddenIslands.end(), islandId) != hiddenIslands.end();
			if (hoverBlinkIslandId >= 0 && static_cast<std::uint32_t>(hoverBlinkIslandId) == islandId && hoverBlinkInvertPhase) {
				hidden = !hidden;
			}
			return hidden;
		};

		std::uint32_t survivingCount = 0;
		for (std::size_t t = 0; t < numTris; ++t) {
			res.survivingTriPrefix[t] = survivingCount;

			const std::uint8_t mask = !triMask.empty() ? triMask[t] : 0u;
			const bool isProtected = (mask & kTriProtected) != 0u;
			const bool isExplicitHidden = (mask & kTriHidden) != 0u;

			bool cull = false;
			const std::uint32_t i0 = indices[t * 3u + 0];
			const std::uint32_t i1 = indices[t * 3u + 1];
			const std::uint32_t i2 = indices[t * 3u + 2];

			if (isProtected) {
				cull = false;
			} else if (isExplicitHidden) {
				cull = true;
			} else {
				if (t < triangleToIslandId.size() && isIslandHidden(triangleToIslandId[t])) {
					cull = true;
				}

				if (!cull && bore.enabled &&
					i0 < positions.size() && i1 < positions.size() && i2 < positions.size()) {
					const Vec3& p0 = positions[i0];
					const Vec3& p1 = positions[i1];
					const Vec3& p2 = positions[i2];
					const Vec3 c = (p0 + p1 + p2) * (1.0f / 3.0f);

					const Vec3 relC = c - bore.origin;
					const float axialC = Dot(relC, unitAxis);
					if (axialC >= minAxial && axialC <= maxAxial) {
						const float localBoreR = safeBoreR + ((axialC > 0.0f) ? (axialC * safeConeTan) : 0.0f);
						const float innerStrictR = localBoreR * 0.93f;
						const float rimCapMaxR = localBoreR * 1.12f;
						const float rC = Length(relC - unitAxis * axialC);
						auto radialDist = [&](const Vec3& p) noexcept {
							const Vec3 d = p - bore.origin;
							const float a = Dot(d, unitAxis);
							return Length(d - unitAxis * a);
						};
						const float r0 = radialDist(p0);
						const float r1 = radialDist(p1);
						const float r2 = radialDist(p2);
						const float minVertR = std::min({ r0, r1, r2 });
						const float maxVertR = std::max({ r0, r1, r2 });

						if (maxVertR <= innerStrictR) {
							// Strictly inside optical viewing cone (curved internal lens, 3D reticle cross, internal baffle / front cone)
							cull = true;
						} else if ((rC <= localBoreR && maxVertR <= localBoreR * 1.65f) ||
						           (minVertR <= localBoreR * 0.92f && maxVertR <= localBoreR * 2.15f)) {
							// Touching inner tube wall or spanning a flared front objective bell:
							// cull axial end-caps / lenses while preserving radial barrel & taper walls.
							const Vec3 n = Cross(p1 - p0, p2 - p0);
							const float nLen = Length(n);
							if (nLen > 1e-7f) {
								const float absAxialDot = std::abs(Dot(n * (1.0f / nLen), unitAxis));
								const float reqDot = (maxVertR > rimCapMaxR) ? std::max(normalThresh, 0.52f) : normalThresh;
								if (absAxialDot >= reqDot) {
									cull = true;
								}
							}
						}
					}
				}
			}

			if ((mask & kTriHoverBlink) != 0u) {
				cull = !cull;
			}

			if (cull) {
				++res.culledTriangles;
			} else {
				res.survivingIndices.push_back(i0);
				res.survivingIndices.push_back(i1);
				res.survivingIndices.push_back(i2);
				++survivingCount;
			}
		}
		res.survivingTriPrefix[numTris] = survivingCount;
		return res;
	}

	// Selects a coplanar / smooth face region starting from `seedTriangle` by BFS across position-welded shared edges,
	// stopping at sharp geometric creases (e.g. lens cap -> scope tube wall). Ideal for monolithic welded scopes.
	[[nodiscard]] inline std::vector<std::uint32_t> SelectCoplanarFaceRegion(
		std::span<const Vec3> positions,
		std::span<const std::uint32_t> indices,
		std::uint32_t seedTriangle,
		float maxCreaseAngleDeg = 35.0f,
		float maxTotalAngleDeg = 60.0f,
		std::uint32_t maxSelectedTriangles = 8192u)
	{
		std::vector<std::uint32_t> result;
		const std::size_t numTris = indices.size() / 3u;
		if (numTris == 0 || positions.empty() || seedTriangle >= numTris) {
			return result;
		}

		const std::vector<std::uint32_t> weldedVert = Detail::WeldQuantizedPositions(positions);

		// Compute unit normals per triangle
		std::vector<Vec3> normals(numTris);
		std::vector<std::uint8_t> validNormal(numTris, 0u);
		for (std::size_t t = 0; t < numTris; ++t) {
			const std::uint32_t i0 = indices[t * 3u + 0];
			const std::uint32_t i1 = indices[t * 3u + 1];
			const std::uint32_t i2 = indices[t * 3u + 2];
			if (i0 < positions.size() && i1 < positions.size() && i2 < positions.size()) {
				const Vec3 n = Cross(positions[i1] - positions[i0], positions[i2] - positions[i0]);
				const float len = Length(n);
				if (len > 1e-7f) {
					normals[t] = n * (1.0f / len);
					validNormal[t] = 1u;
				}
			}
		}

		if (!validNormal[seedTriangle]) {
			result.push_back(seedTriangle);
			return result;
		}

		// Build undirected welded-edge -> incident triangle list
		auto makeEdgeKey = [](std::uint32_t a, std::uint32_t b) noexcept -> std::uint64_t {
			const std::uint32_t lo = std::min(a, b);
			const std::uint32_t hi = std::max(a, b);
			return (static_cast<std::uint64_t>(lo) << 32) | static_cast<std::uint64_t>(hi);
		};

		std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> edgeToTris;
		edgeToTris.reserve(numTris * 2u);
		for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(numTris); ++t) {
			const std::uint32_t i0 = indices[t * 3u + 0];
			const std::uint32_t i1 = indices[t * 3u + 1];
			const std::uint32_t i2 = indices[t * 3u + 2];
			if (i0 >= positions.size() || i1 >= positions.size() || i2 >= positions.size()) {
				continue;
			}
			const std::uint32_t w0 = weldedVert[i0];
			const std::uint32_t w1 = weldedVert[i1];
			const std::uint32_t w2 = weldedVert[i2];
			if (w0 != w1) edgeToTris[makeEdgeKey(w0, w1)].push_back(t);
			if (w1 != w2) edgeToTris[makeEdgeKey(w1, w2)].push_back(t);
			if (w2 != w0) edgeToTris[makeEdgeKey(w2, w0)].push_back(t);
		}

		const float cosCrease = std::cos(std::clamp(maxCreaseAngleDeg, 2.0f, 89.0f) * (std::numbers::pi_v<float> / 180.0f));
		const float cosTotal = std::cos(std::clamp(maxTotalAngleDeg, 5.0f, 89.0f) * (std::numbers::pi_v<float> / 180.0f));
		const Vec3 seedNormal = normals[seedTriangle];

		std::vector<std::uint8_t> visited(numTris, 0u);
		std::queue<std::uint32_t> q;
		visited[seedTriangle] = 1u;
		q.push(seedTriangle);
		result.push_back(seedTriangle);

		while (!q.empty() && result.size() < maxSelectedTriangles) {
			const std::uint32_t cur = q.front();
			q.pop();

			const std::uint32_t i0 = indices[cur * 3u + 0];
			const std::uint32_t i1 = indices[cur * 3u + 1];
			const std::uint32_t i2 = indices[cur * 3u + 2];
			if (i0 >= positions.size() || i1 >= positions.size() || i2 >= positions.size()) {
				continue;
			}
			const std::uint32_t w0 = weldedVert[i0];
			const std::uint32_t w1 = weldedVert[i1];
			const std::uint32_t w2 = weldedVert[i2];
			const std::uint64_t edges[3] = {
				makeEdgeKey(w0, w1),
				makeEdgeKey(w1, w2),
				makeEdgeKey(w2, w0)
			};

			const Vec3 curN = normals[cur];
			for (const std::uint64_t ek : edges) {
				const auto it = edgeToTris.find(ek);
				if (it == edgeToTris.end()) {
					continue;
				}
				for (const std::uint32_t nb : it->second) {
					if (visited[nb] || !validNormal[nb]) {
						continue;
					}
					const Vec3 nbN = normals[nb];
					// Use signed dot (same orientation) so back-face opposing walls aren't flooded
					if (Dot(curN, nbN) >= cosCrease && Dot(seedNormal, nbN) >= cosTotal) {
						visited[nb] = 1u;
						q.push(nb);
						result.push_back(nb);
						if (result.size() >= maxSelectedTriangles) {
							break;
						}
					}
				}
				if (result.size() >= maxSelectedTriangles) {
					break;
				}
			}
		}

		std::sort(result.begin(), result.end());
		return result;
	}

	// Selects all triangles inside a 3D spherical brush around `brushCenter`.
	// When `frontFacingOnly` is true, rejects triangles whose normal faces sharply away from `referenceNormal`
	// so painting the rear ocular cap never accidentally paints through the far outer tube wall.
	[[nodiscard]] inline std::vector<std::uint32_t> SelectTrianglesInBrushSphere(
		std::span<const Vec3> positions,
		std::span<const std::uint32_t> indices,
		const Vec3& brushCenter,
		const Vec3& referenceNormal,
		float brushRadius,
		bool frontFacingOnly = true,
		std::uint32_t seedTriangle = static_cast<std::uint32_t>(-1))
	{
		std::vector<std::uint32_t> out;
		const std::size_t numTris = indices.size() / 3u;
		if (numTris == 0 || positions.empty()) {
			return out;
		}
		if (brushRadius <= 1e-4f) {
			if (seedTriangle < numTris) {
				out.push_back(seedTriangle);
			}
			return out;
		}

		const float rSq = brushRadius * brushRadius;
		const bool hasRefNormal = frontFacingOnly && (Length(referenceNormal) > 1e-4f);
		const Vec3 refN = hasRefNormal ? Normalize(referenceNormal) : Vec3{ 0.0f, 0.0f, 0.0f };

		for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(numTris); ++t) {
			const std::uint32_t i0 = indices[t * 3u + 0];
			const std::uint32_t i1 = indices[t * 3u + 1];
			const std::uint32_t i2 = indices[t * 3u + 2];
			if (i0 >= positions.size() || i1 >= positions.size() || i2 >= positions.size()) {
				continue;
			}
			const Vec3& p0 = positions[i0];
			const Vec3& p1 = positions[i1];
			const Vec3& p2 = positions[i2];
			const Vec3 c = (p0 + p1 + p2) * (1.0f / 3.0f);
			const Vec3 dc = c - brushCenter;
			const Vec3 d0 = p0 - brushCenter;
			const Vec3 d1 = p1 - brushCenter;
			const Vec3 d2 = p2 - brushCenter;
			const bool inside = (Dot(dc, dc) <= rSq) ||
			                    (Dot(d0, d0) <= rSq * 0.85f) ||
			                    (Dot(d1, d1) <= rSq * 0.85f) ||
			                    (Dot(d2, d2) <= rSq * 0.85f);
			if (!inside && t != seedTriangle) {
				continue;
			}

			if (hasRefNormal && t != seedTriangle) {
				const Vec3 n = Cross(p1 - p0, p2 - p0);
				const float nLen = Length(n);
				if (nLen > 1e-7f) {
					// Allow two-sided winding of coplanar caps while rejecting steep perpendicular walls
					if (std::abs(Dot(n * (1.0f / nLen), refN)) < 0.25f) {
						continue;
					}
				}
			}
			out.push_back(t);
		}
		return out;
	}

	struct SmartBoreEstimate
	{
		bool valid{ false };
		Vec3 center{};
		float boreRadius{ 1.45f };
		float axialBack{ 4.0f };
		float axialForward{ 18.0f };
		bool detectedCleanCap{ false };
		std::vector<std::uint32_t> rearCapTriangles;
	};

	// Geometry-driven Smart Bore estimator for monolithic scopes:
	// Uses the clicked triangle & optical sight axis to measure the TRUE ocular center, inner bore radius,
	// and front objective cap cutoff depth directly from decoded triangle geometry (no blind 1.42f guesses).
	[[nodiscard]] inline SmartBoreEstimate EstimateSmartBoreFromClick(
		std::span<const Vec3> worldPositions,
		std::span<const std::uint32_t> indices,
		std::uint32_t clickedTriangle,
		const Vec3& clickPoint,
		const Vec3& opticAxis,
		float maxScopeLength = 32.0f)
	{
		SmartBoreEstimate est{};
		const std::size_t numTris = indices.size() / 3u;
		if (numTris == 0 || worldPositions.empty() || clickedTriangle >= numTris) {
			return est;
		}

		const Vec3 axis = Normalize(opticAxis);
		est.valid = true;
		est.center = clickPoint;

		// 1. Try coplanar face flood on the clicked ocular cap to obtain exact cap centroid & inner radius
		auto capTris = SelectCoplanarFaceRegion(worldPositions, indices, clickedTriangle, 32.0f, 52.0f, 4096u);
		if (!capTris.empty()) {
			Vec3 minPt{ 1.0e9f, 1.0e9f, 1.0e9f };
			Vec3 maxPt{ -1.0e9f, -1.0e9f, -1.0e9f };
			float axialDotSum = 0.0f;
			std::uint32_t validCount = 0;

			for (const std::uint32_t t : capTris) {
				const std::uint32_t i0 = indices[t * 3u + 0];
				const std::uint32_t i1 = indices[t * 3u + 1];
				const std::uint32_t i2 = indices[t * 3u + 2];
				if (i0 >= worldPositions.size() || i1 >= worldPositions.size() || i2 >= worldPositions.size()) {
					continue;
				}
				const Vec3& p0 = worldPositions[i0];
				const Vec3& p1 = worldPositions[i1];
				const Vec3& p2 = worldPositions[i2];
				for (const Vec3* p : { &p0, &p1, &p2 }) {
					minPt.x = std::min(minPt.x, p->x); minPt.y = std::min(minPt.y, p->y); minPt.z = std::min(minPt.z, p->z);
					maxPt.x = std::max(maxPt.x, p->x); maxPt.y = std::max(maxPt.y, p->y); maxPt.z = std::max(maxPt.z, p->z);
				}
				const Vec3 n = Cross(p1 - p0, p2 - p0);
				const float nLen = Length(n);
				if (nLen > 1e-7f) {
					axialDotSum += std::abs(Dot(n * (1.0f / nLen), axis));
					++validCount;
				}
			}

			if (validCount > 0) {
				const float avgAxialDot = axialDotSum / static_cast<float>(validCount);
				const Vec3 bboxCenter = (minPt + maxPt) * 0.5f;
				float maxRadial = 0.0f;
				float minAxialSpan = 1.0e9f;
				float maxAxialSpan = -1.0e9f;
				for (const std::uint32_t t : capTris) {
					for (std::size_t k = 0; k < 3; ++k) {
						const std::uint32_t idx = indices[t * 3u + k];
						if (idx < worldPositions.size()) {
							const Vec3 rel = worldPositions[idx] - bboxCenter;
							const float ax = Dot(rel, axis);
							minAxialSpan = std::min(minAxialSpan, ax);
							maxAxialSpan = std::max(maxAxialSpan, ax);
							maxRadial = std::max(maxRadial, Length(rel - axis * ax));
						}
					}
				}
				const float axialThickness = maxAxialSpan - minAxialSpan;
				// A genuine ocular lens/cap disc is roughly perpendicular to the sight axis, compact radially (0.25.3.5), and thin axially (< 2.5)
				if (avgAxialDot >= 0.62f && maxRadial >= 0.25f && maxRadial <= 3.50f && axialThickness <= 2.50f) {
					est.detectedCleanCap = true;
					est.center = bboxCenter;
					est.boreRadius = std::clamp(maxRadial * 0.98f, 0.25f, 3.50f);
					est.rearCapTriangles = std::move(capTris);
				}
			}
		}

		// 2. Fallback inner-bore radius measurement via radial wall scan near the clicked axial slice
		if (!est.detectedCleanCap) {
			std::vector<float> wallRadii;
			for (std::size_t t = 0; t < numTris; ++t) {
				const std::uint32_t i0 = indices[t * 3u + 0];
				const std::uint32_t i1 = indices[t * 3u + 1];
				const std::uint32_t i2 = indices[t * 3u + 2];
				if (i0 >= worldPositions.size() || i1 >= worldPositions.size() || i2 >= worldPositions.size()) {
					continue;
				}
				const Vec3& p0 = worldPositions[i0];
				const Vec3& p1 = worldPositions[i1];
				const Vec3& p2 = worldPositions[i2];
				const Vec3 c = (p0 + p1 + p2) * (1.0f / 3.0f);
				const Vec3 rel = c - est.center;
				const float ax = Dot(rel, axis);
				if (ax < -1.5f || ax > 3.0f) {
					continue;
				}
				const float rad = Length(rel - axis * ax);
				if (rad < 0.30f || rad > 3.60f) {
					continue;
				}
				const Vec3 n = Cross(p1 - p0, p2 - p0);
				const float nLen = Length(n);
				if (nLen > 1e-7f && std::abs(Dot(n * (1.0f / nLen), axis)) < 0.38f) {
					wallRadii.push_back(rad);
				}
			}
			if (!wallRadii.empty()) {
				std::sort(wallRadii.begin(), wallRadii.end());
				// 25th percentile picks the inner bore wall rather than outer scope housing or turret knobs
				const float innerWallR = wallRadii[wallRadii.size() / 4u];
				est.boreRadius = std::clamp(innerWallR * 0.94f, 0.30f, 3.50f);
			}
		}

		// 3. Measure exact forward cutoff to clear front objective lens/cap WITHOUT punching distant barrels or front sights
		float farthestCapAxial = 0.0f;
		const float searchR = std::max(est.boreRadius * 1.45f, 1.20f);
		for (std::size_t t = 0; t < numTris; ++t) {
			const std::uint32_t i0 = indices[t * 3u + 0];
			const std::uint32_t i1 = indices[t * 3u + 1];
			const std::uint32_t i2 = indices[t * 3u + 2];
			if (i0 >= worldPositions.size() || i1 >= worldPositions.size() || i2 >= worldPositions.size()) {
				continue;
			}
			const Vec3& p0 = worldPositions[i0];
			const Vec3& p1 = worldPositions[i1];
			const Vec3& p2 = worldPositions[i2];
			const Vec3 c = (p0 + p1 + p2) * (1.0f / 3.0f);
			const Vec3 rel = c - est.center;
			const float ax = Dot(rel, axis);
			if (ax <= 0.5f || ax > maxScopeLength) {
				continue;
			}
			const float rad = Length(rel - axis * ax);
			if (rad > searchR) {
				continue;
			}
			const Vec3 n = Cross(p1 - p0, p2 - p0);
			const float nLen = Length(n);
			if (nLen > 1e-7f && std::abs(Dot(n * (1.0f / nLen), axis)) >= 0.55f) {
				farthestCapAxial = std::max(farthestCapAxial, ax);
			}
		}

		est.axialBack = 2.5f;
		est.axialForward = (farthestCapAxial > 1.0f)
			? std::clamp(farthestCapAxial + 1.5f, 4.0f, maxScopeLength)
			: 18.0f;

		return est;
	}
}
