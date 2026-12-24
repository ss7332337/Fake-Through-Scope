#include "rendering/ScopeRenderer.h"
#include "compat/RELIDManager.h"
#include "foundation/FovProjectionMath.h"
#include "foundation/ThermalSignatureMath.h"
#include "gameplay/ThermalActorTracker.h"
#include "rendering/HookManager.h"
#include "rendering/ScopedRenderState.h"

#include <DirectXMath.h>
#include <d3d11_1.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace FTS::Rendering
{
	namespace
	{
		constexpr UINT kLegacyTargetStride = 20;
		constexpr UINT kLegacyTargetIndexCount = 24;
		constexpr UINT kLegacyTargetTexSize = 2048;
		constexpr DXGI_FORMAT kLegacyTargetTexFormat = DXGI_FORMAT_BC2_UNORM_SRGB;

		bool IsHdrSwapChainActive() noexcept
		{
			auto* swapChain = HookManager::Get().GetSwapChain();
			if (!swapChain) {
				return false;
			}
			DXGI_SWAP_CHAIN_DESC sd{};
			if (FAILED(swapChain->GetDesc(&sd))) {
				return false;
			}
			return sd.BufferDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
			       sd.BufferDesc.Format == DXGI_FORMAT_R10G10B10A2_UNORM;
		}

		bool MatchesLegacyLensSRV(ID3D11DeviceContext* context) noexcept
		{
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
			context->PSGetShaderResources(0, 1, srv.ReleaseAndGetAddressOf());
			if (!srv) {
				return false;
			}

			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
			srv->GetDesc(&srvDesc);
			if (srvDesc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D ||
				srvDesc.Format != kLegacyTargetTexFormat ||
				srvDesc.Texture2D.MipLevels != 1) {
				return false;
			}

			Microsoft::WRL::ComPtr<ID3D11Resource> res;
			srv->GetResource(res.ReleaseAndGetAddressOf());
			if (!res) {
				return false;
			}

			Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
			if (FAILED(res.As(&tex)) || !tex) {
				return false;
			}

			D3D11_TEXTURE2D_DESC texDesc{};
			tex->GetDesc(&texDesc);
			// Match 0.9.4 binary semantics: accept both concrete BC2_UNORM_SRGB and BC2_TYPELESS backing textures
			// when bound via a BC2_UNORM_SRGB SRV, and check Width == 2048 & ArraySize == 1.
			const bool formatOk =
				(texDesc.Format == kLegacyTargetTexFormat) ||
				(texDesc.Format == DXGI_FORMAT_BC2_TYPELESS);
			return texDesc.Width == kLegacyTargetTexSize &&
			       texDesc.ArraySize == 1 &&
			       formatOk;
		}

		void Fnv1aMixBytes(std::uint64_t& h, const void* data, std::size_t len) noexcept
		{
			const auto* bytes = static_cast<const std::uint8_t*>(data);
			for (std::size_t i = 0; i < len; ++i) {
				h ^= bytes[i];
				h *= 1099511628211ULL;
			}
		}

		template <typename T>
		void Fnv1aMixPod(std::uint64_t& h, const T& val) noexcept
		{
			Fnv1aMixBytes(h, &val, sizeof(T));
		}

		void Fnv1aMixQuantizedFloat(std::uint64_t& h, float v) noexcept
		{
			const std::int64_t q = std::isfinite(v)
				? static_cast<std::int64_t>(std::llround(static_cast<double>(v) * 2000.0))
				: 0;
			Fnv1aMixPod(h, q);
		}

		std::uint64_t HashSingleSubmeshSpec(const SubmeshFilterRequest& req) noexcept
		{
			std::uint64_t h = 14695981039346656037ULL;
			Fnv1aMixPod(h, req.binding.vertexBuffer);
			Fnv1aMixPod(h, req.binding.indexBuffer);
			Fnv1aMixPod(h, req.binding.vertexOffset);
			Fnv1aMixPod(h, req.binding.vertexStride);
			Fnv1aMixPod(h, req.binding.numVertices);
			Fnv1aMixPod(h, req.binding.indexOffset);
			Fnv1aMixPod(h, req.binding.indexCount);
			Fnv1aMixPod(h, req.bore.enabled);
			if (req.bore.enabled) {
				Fnv1aMixQuantizedFloat(h, req.bore.origin.x);
				Fnv1aMixQuantizedFloat(h, req.bore.origin.y);
				Fnv1aMixQuantizedFloat(h, req.bore.origin.z);
				Fnv1aMixQuantizedFloat(h, req.bore.axis.x);
				Fnv1aMixQuantizedFloat(h, req.bore.axis.y);
				Fnv1aMixQuantizedFloat(h, req.bore.axis.z);
				Fnv1aMixQuantizedFloat(h, req.bore.boreRadius);
				Fnv1aMixQuantizedFloat(h, req.bore.coneTanHalfAngle);
				Fnv1aMixQuantizedFloat(h, req.bore.axialBack);
				Fnv1aMixQuantizedFloat(h, req.bore.axialForward);
				Fnv1aMixQuantizedFloat(h, req.bore.rimNormalThreshold);
			}
			const std::uint32_t hiddenCount = static_cast<std::uint32_t>(req.hiddenIslands.size());
			Fnv1aMixPod(h, hiddenCount);
			for (const std::uint32_t id : req.hiddenIslands) {
				Fnv1aMixPod(h, id);
			}
			const std::uint32_t hiddenTriCount = static_cast<std::uint32_t>(req.hiddenTriangles.size());
			Fnv1aMixPod(h, hiddenTriCount);
			for (const std::uint32_t t : req.hiddenTriangles) {
				Fnv1aMixPod(h, t);
			}
			const std::uint32_t protectedTriCount = static_cast<std::uint32_t>(req.protectedTriangles.size());
			Fnv1aMixPod(h, protectedTriCount);
			for (const std::uint32_t t : req.protectedTriangles) {
				Fnv1aMixPod(h, t);
			}
			Fnv1aMixPod(h, req.hoverBlinkIslandId);
			if (req.hoverBlinkIslandId >= 0) {
				Fnv1aMixPod(h, req.hoverBlinkInvertPhase);
			}
			const std::uint32_t hoverTriCount = req.hoverBlinkInvertPhase
				? static_cast<std::uint32_t>(req.hoverBlinkTriangles.size())
				: 0u;
			Fnv1aMixPod(h, hoverTriCount);
			if (hoverTriCount > 0u) {
				for (const std::uint32_t t : req.hoverBlinkTriangles) {
					Fnv1aMixPod(h, t);
				}
			}
			return h;
		}
	}

	ScopeRenderer& ScopeRenderer::Get() noexcept
	{
		static ScopeRenderer instance;
		return instance;
	}

	void ScopeRenderer::PublishFramePacket(const ScopeFramePacket& packet)
	{
		{
			std::lock_guard lock(m_packetMutex);
			m_latestPacket = packet;
		}
		m_activeAtomic.store(packet.active, std::memory_order_release);
		m_lastRenderMode.store(
			packet.active ? static_cast<std::uint8_t>(packet.renderMode) : 0u,
			std::memory_order_relaxed);
		m_targetIndexCountAtomic.store(
			(packet.active && packet.captureMode == DrawCaptureMode::kDirectHardwareBinding && packet.carrierBinding.Valid())
				? packet.carrierBinding.indexCount
				: 0u,
			std::memory_order_relaxed);
		m_captureModeAtomic.store(
			packet.active ? static_cast<std::uint8_t>(packet.captureMode) : 0u,
			std::memory_order_release);
	}

	void ScopeRenderer::ClearFramePacket() noexcept
	{
		m_activeAtomic.store(false, std::memory_order_release);
		m_lastRenderMode.store(0u, std::memory_order_relaxed);
		m_targetIndexCountAtomic.store(0u, std::memory_order_relaxed);
		m_captureModeAtomic.store(0u, std::memory_order_release);
		std::lock_guard lock(m_packetMutex);
		m_latestPacket.active = false;
		m_latestPacket.liveBuiltinAttachNode.reset();
		m_latestPacket.liveAnchorNode.reset();
	}

	void ScopeRenderer::PublishThermalSnapshot(
		std::shared_ptr<const Gameplay::ThermalDrawSnapshot> snapshot,
		bool nucShutterFrozen) noexcept
	{
		{
			std::lock_guard lock(m_thermalSnapMutex);
			m_publishedThermalSnapshot = std::move(snapshot);
		}
		m_thermalNucFrozenAtomic.store(nucShutterFrozen, std::memory_order_relaxed);
		m_thermalCaptureActiveAtomic.store(true, std::memory_order_release);
	}

	void ScopeRenderer::ClearThermalSnapshot() noexcept
	{
		m_thermalCaptureActiveAtomic.store(false, std::memory_order_release);
		m_thermalNucFrozenAtomic.store(false, std::memory_order_relaxed);
		m_thermalLastFrameDraws.store(0u, std::memory_order_relaxed);
		std::lock_guard lock(m_thermalSnapMutex);
		m_publishedThermalSnapshot.reset();
	}


	void ScopeRenderer::NotifyFramePresented() noexcept
	{
		m_totalFramesPresented.fetch_add(1, std::memory_order_relaxed);
		const bool rendered = m_renderedThisFrame.exchange(false, std::memory_order_relaxed);
		if (!rendered) {
			m_lastDrawLinearHDR.store(false, std::memory_order_relaxed);
		}
		m_hasCapturedCarrierThisFrame.store(false, std::memory_order_relaxed);
		m_carrierPoseLatched.store(false, std::memory_order_relaxed);
		m_capturedFromColorPass = false;

		m_thermalLastFrameDraws.store(m_thermalActorDrawsThisFrame, std::memory_order_relaxed);
		m_worldDepthObservedThisFrame = false;
		m_thermalDepthSealedThisFrame = false;
		m_thermalActorDrawsThisFrame = 0u;
		if (m_thermalCaptureActiveAtomic.load(std::memory_order_acquire)) {
			std::lock_guard lock(m_thermalSnapMutex);
			m_renderThermalSnapshot = m_publishedThermalSnapshot;
		} else {
			m_renderThermalSnapshot.reset();
			m_hasValidLatchedThermalWorld = false;
			m_hasValidLatchedThermalActors = false;
			m_hasValidLatchedSceneCopy = false;
		}

		std::lock_guard lock(m_packetMutex);
		m_latchedPose.valid = false;
	}

	void ScopeRenderer::ClearGeometryCaches() noexcept
	{
		ClearSubmeshFilters();
		std::lock_guard lock(m_submeshMutex);
		m_decodedGeometryCache.clear();
		m_compiledIbCache.clear();
		m_submeshInspectSnapshots.clear();
		m_lastPublishedSubmeshBatchHash = 0;
	}

	void ScopeRenderer::ResetResources() noexcept
	{
		ClearFramePacket();
		ClearSubmeshFilters();
		ClearThermalSnapshot();
		m_renderThermalSnapshot.reset();
		m_worldDepthObservedThisFrame = false;
		m_thermalDepthSealedThisFrame = false;
		m_hasValidLatchedThermalWorld = false;
		m_hasValidLatchedThermalActors = false;
		m_hasValidLatchedSceneCopy = false;
		m_thermalActorDrawsThisFrame = 0u;
		{
			std::lock_guard lock(m_submeshMutex);
			m_decodedGeometryCache.clear();
			m_compiledIbCache.clear();
			m_submeshInspectSnapshots.clear();
			m_stagingReadbackBuf.Reset();
			m_stagingReadbackSize = 0;
			m_lastPublishedSubmeshBatchHash = 0;
		}
		m_capturedVS.Reset();
		for (auto& cls : m_capturedVSClasses) cls.Reset();
		m_capturedVSClassCount = 0;
		m_capturedInputLayout.Reset();
		for (auto& vb : m_capturedVBs) vb.Reset();
		m_capturedVBStrides.fill(0);
		m_capturedVBOffsets.fill(0);
		m_capturedIB.Reset();
		m_capturedVSCBValid.fill(false);
		m_history = {};
		m_reconstruction = {};
		m_resources.Reset();
	}

	void ScopeRenderer::ClearSubmeshFilters() noexcept
	{
		std::lock_guard lock(m_submeshMutex);
		if (m_pendingSubmeshRequests.empty()) return;
		m_submeshFilterCountAtomic.store(0u, std::memory_order_release);
		m_maxSubmeshIndexCountAtomic.store(0u, std::memory_order_relaxed);
		{
			std::unique_lock activeLock(m_activeSubmeshMutex);
			m_activeSubmeshFilters.clear();
		}
		m_pendingSubmeshRequests.clear();
		m_lastPublishedSubmeshBatchHash = 0;
		const auto gen = m_pendingSubmeshGen.load(std::memory_order_relaxed);
		m_appliedSubmeshGen.store(gen, std::memory_order_release);
	}

	std::vector<SubmeshInspectSnapshot> ScopeRenderer::GetSubmeshInspectSnapshots() const
	{
		std::lock_guard lock(m_submeshMutex);
		return m_submeshInspectSnapshots;
	}

	bool ScopeRenderer::GetOrDecodePreviewMeshOnRenderThread(
		ID3D11Device* device,
		ID3D11DeviceContext* context,
		const Compat::TriShapeHardwareBinding& binding,
		const Foundation::Vec3& localOpticOrigin,
		const Foundation::Vec3& localOpticAxis,
		DecodedPreviewMeshData& outData)
	{
		if (!device || !context || !binding.Valid() || binding.numVertices == 0) {
			return false;
		}
		SubmeshFilterRequest dummyReq{};
		dummyReq.binding = binding;
		dummyReq.bore.origin = localOpticOrigin;
		dummyReq.bore.axis = localOpticAxis;

		std::lock_guard lock(m_submeshMutex);
		const auto* geom = ReadbackAndDecodeGeometryOnRenderThread(device, context, dummyReq);
		if (!geom || geom->positions.empty() || geom->indices.empty()) {
			return false;
		}
		outData.positions = geom->positions;
		outData.indices = geom->indices;
		outData.triangleToIslandId = geom->triangleToIslandId;
		outData.baseIslands = geom->baseIslands;
		return true;
	}

	ID3D11Buffer* ScopeRenderer::EnsureStagingReadbackBuffer(ID3D11Device* device, UINT byteWidth)
	{
		if (!device || byteWidth == 0) {
			return nullptr;
		}
		const UINT aligned = std::max(4096u, (byteWidth + 4095u) & ~4095u);
		if (m_stagingReadbackBuf && m_stagingReadbackSize >= aligned) {
			return m_stagingReadbackBuf.Get();
		}
		m_stagingReadbackBuf.Reset();
		m_stagingReadbackSize = 0;

		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = aligned;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		if (FAILED(device->CreateBuffer(&desc, nullptr, m_stagingReadbackBuf.ReleaseAndGetAddressOf()))) {
			return nullptr;
		}
		m_stagingReadbackSize = aligned;
		return m_stagingReadbackBuf.Get();
	}

	const ScopeRenderer::DecodedSubmeshGeometry* ScopeRenderer::FindDecodedGeometryLocked(const GeometryCacheKey& key) const noexcept
	{
		for (const auto& entry : m_decodedGeometryCache) {
			if (entry.key == key) {
				return &entry;
			}
		}
		return nullptr;
	}

	const ScopeRenderer::DecodedSubmeshGeometry* ScopeRenderer::ReadbackAndDecodeGeometryOnRenderThread(
		ID3D11Device* device,
		ID3D11DeviceContext* context,
		const SubmeshFilterRequest& req)
	{
		if (!device || !context || !req.binding.Valid() || req.binding.numVertices == 0) {
			return nullptr;
		}

		const GeometryCacheKey key = GeometryCacheKey::FromBinding(req.binding);
		if (const auto* existing = FindDecodedGeometryLocked(key)) {
			return existing;
		}

		D3D11_BUFFER_DESC vbDesc{};
		D3D11_BUFFER_DESC ibDesc{};
		req.binding.vertexBuffer->GetDesc(&vbDesc);
		req.binding.indexBuffer->GetDesc(&ibDesc);

		const std::uint64_t vbBytes64 = static_cast<std::uint64_t>(req.binding.numVertices) * req.binding.vertexStride;
		if (vbBytes64 == 0 || vbBytes64 > 32ULL * 1024ULL * 1024ULL ||
			static_cast<std::uint64_t>(req.binding.vertexOffset) + vbBytes64 > vbDesc.ByteWidth) {
			return nullptr;
		}

		constexpr UINT idxByteSize = sizeof(std::uint16_t);
		const std::uint64_t ibBytes64 = static_cast<std::uint64_t>(req.binding.indexCount) * idxByteSize;
		if (ibBytes64 == 0 || ibBytes64 > 32ULL * 1024ULL * 1024ULL ||
			static_cast<std::uint64_t>(req.binding.indexOffset) + ibBytes64 > ibDesc.ByteWidth) {
			return nullptr;
		}

		const UINT vbBytes = static_cast<UINT>(vbBytes64);
		const UINT ibBytes = static_cast<UINT>(ibBytes64);
		auto* staging = EnsureStagingReadbackBuffer(device, std::max(vbBytes, ibBytes));
		if (!staging) {
			return nullptr;
		}

		const D3D11_BOX vbBox{ req.binding.vertexOffset, 0u, 0u, req.binding.vertexOffset + vbBytes, 1u, 1u };
		context->CopySubresourceRegion(staging, 0, 0, 0, 0, req.binding.vertexBuffer, 0, &vbBox);

		D3D11_MAPPED_SUBRESOURCE mappedVB{};
		if (FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mappedVB)) || !mappedVB.pData) {
			return nullptr;
		}
		auto positions = Foundation::DecodeVertexPositionsFO4(
			std::span<const std::uint8_t>(static_cast<const std::uint8_t*>(mappedVB.pData), vbBytes),
			req.binding.numVertices,
			req.binding.vertexStride,
			req.binding.fullPrecisionPos);
		context->Unmap(staging, 0);
		if (positions.empty()) {
			return nullptr;
		}

		const D3D11_BOX ibBox{ req.binding.indexOffset, 0u, 0u, req.binding.indexOffset + ibBytes, 1u, 1u };
		context->CopySubresourceRegion(staging, 0, 0, 0, 0, req.binding.indexBuffer, 0, &ibBox);

		D3D11_MAPPED_SUBRESOURCE mappedIB{};
		if (FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mappedIB)) || !mappedIB.pData) {
			return nullptr;
		}
		std::vector<std::uint32_t> indices(req.binding.indexCount);
		const auto* src16 = static_cast<const std::uint16_t*>(mappedIB.pData);
		for (std::uint32_t i = 0; i < req.binding.indexCount; ++i) {
			indices[i] = src16[i];
		}
		context->Unmap(staging, 0);

		auto islandAnalysis = Foundation::AnalyzeConnectedTriangleIslands(
			positions, indices, req.bore.origin, req.bore.axis);

		if (m_decodedGeometryCache.size() >= 48) {
			m_decodedGeometryCache.erase(m_decodedGeometryCache.begin());
		}
		DecodedSubmeshGeometry decoded{};
		decoded.key = key;
		decoded.vbKeepAlive = req.vbKeepAlive ? req.vbKeepAlive : Microsoft::WRL::ComPtr<ID3D11Buffer>(req.binding.vertexBuffer);
		decoded.ibKeepAlive = req.ibKeepAlive ? req.ibKeepAlive : Microsoft::WRL::ComPtr<ID3D11Buffer>(req.binding.indexBuffer);
		decoded.positions = std::move(positions);
		decoded.indices = std::move(indices);
		decoded.triangleToIslandId = std::move(islandAnalysis.triangleToIslandId);
		decoded.baseIslands = std::move(islandAnalysis.islands);
		m_decodedGeometryCache.push_back(std::move(decoded));
		return &m_decodedGeometryCache.back();
	}

	std::shared_ptr<const ScopeRenderer::CompiledSubmeshFilter> ScopeRenderer::FindOrCompileFilterLocked(
		ID3D11Device* device,
		const DecodedSubmeshGeometry& geom,
		const SubmeshFilterRequest& req)
	{
		const std::uint64_t specHash = HashSingleSubmeshSpec(req);
		for (const auto& cached : m_compiledIbCache) {
			if (cached && cached->specHash == specHash && cached->key == geom.key) {
				return cached;
			}
		}

		const auto filtered = Foundation::FilterSubmeshTriangles(
			geom.positions,
			geom.indices,
			geom.triangleToIslandId,
			req.bore,
			req.hiddenIslands,
			req.hoverBlinkIslandId,
			req.hoverBlinkInvertPhase,
			req.hiddenTriangles,
			req.protectedTriangles,
			req.hoverBlinkTriangles);

		auto compiled = std::make_shared<CompiledSubmeshFilter>();
		compiled->specHash = specHash;
		compiled->key = geom.key;
		compiled->vbKeepAlive = geom.vbKeepAlive;
		compiled->ibKeepAlive = geom.ibKeepAlive;
		compiled->ibFormat = DXGI_FORMAT_R16_UINT;
		compiled->survivingTriPrefix = filtered.survivingTriPrefix;
		compiled->totalTriangles = filtered.totalTriangles;
		compiled->culledTriangles = filtered.culledTriangles;

		if (device && !filtered.survivingIndices.empty() && filtered.culledTriangles > 0) {
			D3D11_BUFFER_DESC ibDesc{};
			ibDesc.Usage = D3D11_USAGE_IMMUTABLE;
			ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;

			std::vector<std::uint16_t> idx16(filtered.survivingIndices.size());
			for (std::size_t i = 0; i < filtered.survivingIndices.size(); ++i) {
				idx16[i] = static_cast<std::uint16_t>(filtered.survivingIndices[i]);
			}
			ibDesc.ByteWidth = static_cast<UINT>(idx16.size() * sizeof(std::uint16_t));
			D3D11_SUBRESOURCE_DATA initData{ idx16.data(), 0, 0 };
			if (FAILED(device->CreateBuffer(&ibDesc, &initData, compiled->filteredIB.ReleaseAndGetAddressOf()))) {
				return nullptr;
			}
		}

		if (m_compiledIbCache.size() >= 48) {
			m_compiledIbCache.erase(m_compiledIbCache.begin());
		}
		m_compiledIbCache.push_back(compiled);
		return compiled;
	}

	void ScopeRenderer::RefreshInspectSnapshotsLocked(const std::vector<SubmeshFilterRequest>& requests)
	{
		m_submeshInspectSnapshots.clear();
		const auto unitAxisFn = [](const Foundation::Vec3& v) noexcept { return Foundation::Normalize(v); };

		for (const auto& req : requests) {
			const GeometryCacheKey key = GeometryCacheKey::FromBinding(req.binding);
			const auto* geom = FindDecodedGeometryLocked(key);
			if (!geom) {
				continue;
			}

			Foundation::BoreCylinderParams inspectBore = req.bore;
			const auto previewRes = Foundation::FilterSubmeshTriangles(
				geom->positions,
				geom->indices,
				geom->triangleToIslandId,
				inspectBore,
				req.hiddenIslands,
				-1,
				false,
				req.hiddenTriangles,
				req.protectedTriangles);

			SubmeshInspectSnapshot snap{};
			snap.nodePath = req.nodePath;
			snap.totalTriangles = previewRes.totalTriangles;
			snap.culledTriangles = previewRes.culledTriangles;
			snap.islands = geom->baseIslands;

			const Foundation::Vec3 axis = unitAxisFn(req.bore.axis);
			for (auto& isl : snap.islands) {
				const Foundation::Vec3 rel = isl.centroid - req.bore.origin;
				isl.axialCoord = Foundation::Dot(rel, axis);
				isl.radialDistToAxis = Foundation::Length(rel - axis * isl.axialCoord);
			}
			std::sort(snap.islands.begin(), snap.islands.end(),
				[](const Foundation::SubmeshIslandInfo& a, const Foundation::SubmeshIslandInfo& b) {
					const bool aCand = (a.radialDistToAxis <= 2.8f && a.boundingRadius <= 5.0f);
					const bool bCand = (b.radialDistToAxis <= 2.8f && b.boundingRadius <= 5.0f);
					if (aCand != bCand) return aCand > bCand;
					return a.radialDistToAxis < b.radialDistToAxis;
				});

			m_submeshInspectSnapshots.push_back(std::move(snap));
		}
	}

	void ScopeRenderer::PublishSubmeshFilterRequests(ID3D11Device* device, const std::vector<SubmeshFilterRequest>& requests)
	{
		if (requests.empty()) {
			ClearSubmeshFilters();
			return;
		}

		std::uint64_t batchHash = 14695981039346656037ULL;
		for (const auto& req : requests) {
			const std::uint64_t sh = HashSingleSubmeshSpec(req);
			Fnv1aMixPod(batchHash, sh);
			Fnv1aMixPod(batchHash, req.applyInDrawPass);
			Fnv1aMixBytes(batchHash, req.nodePath.data(), req.nodePath.size());
		}

		std::vector<std::shared_ptr<const CompiledSubmeshFilter>> readyFilters;
		UINT maxIndexCount = 0;
		bool needsRenderThreadStaging = false;

		std::lock_guard lock(m_submeshMutex);
		if (batchHash == m_lastPublishedSubmeshBatchHash &&
			m_pendingSubmeshGen.load(std::memory_order_relaxed) == m_appliedSubmeshGen.load(std::memory_order_relaxed)) {
			return;
		}
		m_lastPublishedSubmeshBatchHash = batchHash;
		m_pendingSubmeshRequests = requests;

		for (const auto& req : m_pendingSubmeshRequests) {
			if (!req.binding.Valid() || req.binding.numVertices == 0) {
				continue;
			}
			const GeometryCacheKey key = GeometryCacheKey::FromBinding(req.binding);
			const auto* geom = FindDecodedGeometryLocked(key);
			if (!geom) {
				needsRenderThreadStaging = true;
				continue;
			}

			auto compiled = FindOrCompileFilterLocked(device, *geom, req);
			if (req.applyInDrawPass && compiled && compiled->culledTriangles > 0) {
				maxIndexCount = std::max(maxIndexCount, compiled->key.indexCount);
				readyFilters.push_back(std::move(compiled));
			}
		}

		if (!needsRenderThreadStaging) {
			RefreshInspectSnapshotsLocked(m_pendingSubmeshRequests);
		} else {
			m_pendingSubmeshGen.fetch_add(1, std::memory_order_release);
		}
		{
			std::unique_lock activeLock(m_activeSubmeshMutex);
			m_activeSubmeshFilters = std::move(readyFilters);
			m_maxSubmeshIndexCountAtomic.store(maxIndexCount, std::memory_order_relaxed);
			m_submeshFilterCountAtomic.store(
				static_cast<std::uint32_t>(m_activeSubmeshFilters.size()),
				std::memory_order_release);
		}
	}

	void ScopeRenderer::SyncSubmeshFiltersOnRenderThread(ID3D11Device* device, ID3D11DeviceContext* context)
	{
		if (m_pendingSubmeshGen.load(std::memory_order_acquire) == m_appliedSubmeshGen.load(std::memory_order_relaxed)) {
			return;
		}
		if (!device || !context) {
			return;
		}

		std::vector<std::shared_ptr<const CompiledSubmeshFilter>> nextActive;
		UINT maxIndexCount = 0;

		std::lock_guard lock(m_submeshMutex);
		const auto pendingGen = m_pendingSubmeshGen.load(std::memory_order_relaxed);
		if (pendingGen == m_appliedSubmeshGen.load(std::memory_order_relaxed)) return;
		for (const auto& req : m_pendingSubmeshRequests) {
			const auto* geom = ReadbackAndDecodeGeometryOnRenderThread(device, context, req);
			if (!geom) {
				continue;
			}
			auto compiled = FindOrCompileFilterLocked(device, *geom, req);
			if (req.applyInDrawPass && compiled && compiled->culledTriangles > 0) {
				maxIndexCount = std::max(maxIndexCount, compiled->key.indexCount);
				nextActive.push_back(std::move(compiled));
			}
		}
		RefreshInspectSnapshotsLocked(m_pendingSubmeshRequests);
		m_appliedSubmeshGen.store(pendingGen, std::memory_order_release);
		{
			std::unique_lock activeLock(m_activeSubmeshMutex);
			m_activeSubmeshFilters = std::move(nextActive);
			m_maxSubmeshIndexCountAtomic.store(maxIndexCount, std::memory_order_relaxed);
			m_submeshFilterCountAtomic.store(
				static_cast<std::uint32_t>(m_activeSubmeshFilters.size()),
				std::memory_order_release);
		}
	}

	void ScopeRenderer::SampleFirstPersonPoseLocked() noexcept
	{
		m_latchedPose.valid = false;
		const RE::NiCamera* fpCam = Compat::GetFirstPersonRenderCamera();
		if (!fpCam) {
			return;
		}

		const auto& fr = fpCam->viewFrustum;
		if (fr.ortho ||
			!std::isfinite(fr.left) || !std::isfinite(fr.right) ||
			!std::isfinite(fr.bottom) || !std::isfinite(fr.top) ||
			(fr.right - fr.left) <= 0.02f || (fr.top - fr.bottom) <= 0.02f) {
			return;
		}

		const Foundation::Vec3 camPos{
			fpCam->world.translate.x,
			fpCam->world.translate.y,
			fpCam->world.translate.z
		};
		const auto& r = fpCam->world.rotate;
		const Foundation::Vec3 camFwd = Foundation::Normalize({ r.entry[0][0], r.entry[0][1], r.entry[0][2] });
		const Foundation::Vec3 camUp = Foundation::Normalize({ r.entry[1][0], r.entry[1][1], r.entry[1][2] });
		const Foundation::Vec3 camRight = Foundation::Normalize({ r.entry[2][0], r.entry[2][1], r.entry[2][2] });

		const float tanHalfFppH = 0.5f * (fr.right - fr.left);
		const float tanHalfFppV = 0.5f * (fr.top - fr.bottom);
		const float aspect = tanHalfFppH / std::max(tanHalfFppV, 1e-4f);

		auto resolvePostOriginWorld = [](const RE::NiAVObject* node) noexcept -> RE::NiTransform {
			if (!node) {
				return {};
			}
			if (!node->GetAppCulled()) {
				return node->world;
			}
			std::array<const RE::NiAVObject*, 16> chain{};
			std::size_t depth = 0;
			const RE::NiAVObject* cur = node;
			while (cur && cur->GetAppCulled() && cur->parent && depth < chain.size()) {
				chain[depth++] = cur;
				cur = cur->parent;
			}
			RE::NiTransform tf = cur ? cur->world : node->world;
			while (depth > 0) {
				--depth;
				tf = Compat::ComposeNiTransformsFO4(tf, chain[depth]->local);
			}
			return tf;
		};

		using namespace DirectX;
		constexpr float kNearZ = 0.2f;
		constexpr float kFarZ = 500.0f;
		const auto vm = Foundation::BuildFo4RowMajorViewMatrix(camPos, camRight, camFwd, camUp);
		const XMMATRIX viewMat(
			vm[0],  vm[1],  vm[2],  vm[3],
			vm[4],  vm[5],  vm[6],  vm[7],
			vm[8],  vm[9],  vm[10], vm[11],
			vm[12], vm[13], vm[14], vm[15]);
		const XMMATRIX projMat = XMMatrixPerspectiveOffCenterLH(
			kNearZ * fr.left,
			kNearZ * fr.right,
			kNearZ * fr.bottom,
			kNearZ * fr.top,
			kNearZ,
			kFarZ);
		const XMMATRIX viewProj = viewMat * projMat;

		if (m_latestPacket.renderMode == ScopeRenderMode::kBuiltinHollowEyepiece && m_latestPacket.liveBuiltinAttachNode) {
			const RE::NiTransform attachWorld = resolvePostOriginWorld(m_latestPacket.liveBuiltinAttachNode.get());
			const auto& off = m_latestPacket.builtinLocalOffset;
			const RE::NiPoint3 center = Compat::TransformLocalToWorld(
				attachWorld,
				RE::NiPoint3{ off[0], off[1], off[2] });
			const Foundation::Vec3 centerVec{ center.x, center.y, center.z };
			const Foundation::Vec3 rel = centerVec - camPos;
			if (Foundation::Dot(rel, rel) > (160.0f * 160.0f)) {
				return;
			}

			const float worldScale = std::max(attachWorld.scale, 0.01f);
			const auto sightBasis = Foundation::ResolveWeaponSightBasisFO4(
				Compat::ToFo4Mat3(attachWorld.rotate),
				camRight,
				camFwd,
				camUp,
				m_latestPacket.builtinLocalRotation);

			const XMMATRIX worldMat(
				sightBasis.right.x * worldScale,   sightBasis.right.y * worldScale,   sightBasis.right.z * worldScale,   0.0f,
				sightBasis.forward.x * worldScale, sightBasis.forward.y * worldScale, sightBasis.forward.z * worldScale, 0.0f,
				sightBasis.up.x * worldScale,      sightBasis.up.y * worldScale,      sightBasis.up.z * worldScale,      0.0f,
				center.x,                          center.y,                          center.z,                          1.0f);

			const XMVECTOR clipPt = XMVector4Transform(XMVectorSet(center.x, center.y, center.z, 1.0f), viewProj);
			const float clipW = XMVectorGetW(clipPt);
			if (clipW <= 0.05f) {
				return;
			}
			const float ndcX = XMVectorGetX(clipPt) / clipW;
			const float ndcY = XMVectorGetY(clipPt) / clipW;

			m_latchedPose.valid = true;
			m_latchedPose.mode = m_latestPacket.renderMode;
			XMStoreFloat4x4(&m_latchedPose.builtinWorldViewProj, worldMat * viewProj);
			m_latchedPose.scopeCenterUV = {
				std::clamp(0.5f + 0.5f * ndcX, 0.05f, 0.95f),
				std::clamp(0.5f - 0.5f * ndcY, 0.05f, 0.95f)
			};
			const float localHalfW = std::max(m_latestPacket.builtinInnerRadius, 0.1f);
			const float localHalfH = m_latestPacket.builtinIsRectangular
				? std::max(m_latestPacket.builtinInnerHeight > 0.0f ? m_latestPacket.builtinInnerHeight : m_latestPacket.builtinInnerRadius, 0.1f)
				: localHalfW;
			const float localBoundR = m_latestPacket.builtinIsRectangular
				? std::hypot(localHalfW, localHalfH)
				: localHalfW;
			const float worldR = localBoundR * worldScale;
			m_latchedPose.lensRadiusUV = std::clamp(worldR / (2.0f * std::max(clipW, 0.5f) * tanHalfFppV), 0.04f, 0.75f);
			m_latchedPose.zoom = Foundation::ComputeFovCompensatedShaderZoom(
				m_latestPacket.targetMagnification,
				m_latestPacket.tanHalfWorldH,
				tanHalfFppH,
				aspect,
				false);
		} else if (m_latestPacket.renderMode == ScopeRenderMode::kWeaponCarrierMesh && m_latestPacket.liveAnchorNode) {
			auto* anchorObj = m_latestPacket.liveAnchorNode.get();
			const RE::NiTransform anchorWorld = resolvePostOriginWorld(anchorObj);
			RE::NiPoint3 center = anchorWorld.translate;
			float worldRadius = 0.0f;
			if (const auto* tri = anchorObj->IsTriShape()) {
				if (tri->modelBound.fRadius > 0.01f) {
					center = Compat::TransformLocalToWorld(anchorWorld, tri->modelBound.center);
					worldRadius = tri->modelBound.fRadius * std::max(anchorWorld.scale, 0.01f);
				}
			}
			const Foundation::Vec3 rel{ center.x - camPos.x, center.y - camPos.y, center.z - camPos.z };
			if (Foundation::Dot(rel, rel) > (160.0f * 160.0f)) {
				return;
			}
			const XMVECTOR clipPt = XMVector4Transform(XMVectorSet(center.x, center.y, center.z, 1.0f), viewProj);
			const float clipW = XMVectorGetW(clipPt);
			if (clipW <= 0.05f) {
				return;
			}
			const float ndcX = XMVectorGetX(clipPt) / clipW;
			const float ndcY = XMVectorGetY(clipPt) / clipW;

			m_latchedPose.valid = true;
			m_latchedPose.mode = m_latestPacket.renderMode;
			m_latchedPose.scopeCenterUV = {
				std::clamp(0.5f + 0.5f * ndcX, 0.05f, 0.95f),
				std::clamp(0.5f - 0.5f * ndcY, 0.05f, 0.95f)
			};
			if (worldRadius > 0.05f && clipW >= 0.5f) {
				m_latchedPose.lensRadiusUV = std::clamp(
					(worldRadius / (2.0f * clipW * tanHalfFppV)) * m_latestPacket.userLensRadiusScale,
					0.04f,
					0.75f);
			} else {
				m_latchedPose.lensRadiusUV = m_latestPacket.shaderConstants.lensRadiusUV;
			}
			m_latchedPose.zoom = Foundation::ComputeFovCompensatedShaderZoom(
				m_latestPacket.targetMagnification,
				m_latestPacket.tanHalfWorldH,
				tanHalfFppH,
				aspect,
				false);
			m_carrierPoseLatched.store(true, std::memory_order_release);
		}
	}

	bool ScopeRenderer::OnDrawIndexed(
		ID3D11DeviceContext* context,
		UINT indexCount,
		UINT startIndexLocation,
		INT baseVertexLocation)
	{
		const auto modeRaw = m_captureModeAtomic.load(std::memory_order_relaxed);
		const auto submeshCount = m_submeshFilterCountAtomic.load(std::memory_order_relaxed);
		const bool needPoseLatch = NeedsCarrierPose();
		if ((modeRaw == 0 && submeshCount == 0u && !needPoseLatch) || s_isSelfDraw || !context) {
			return false;
		}

		const auto mode = static_cast<DrawCaptureMode>(modeRaw);

		// Reject 3rd-person world camera draws (keeps O(1) carrier & submesh interception scoped to 1st-person).
		// Note: Do not require boundRefCamera == sp1stPersonCamera here because Creation Engine / Community Shaders
		// transparent/effect batch flushes (glass:0, FTSNode) do not bind sp1stPersonCamera into cameraState.referenceCamera.
		if (const auto* gfxState = RE::BSGraphics::State::GetSingleton()) {
			const RE::NiCamera* boundRefCamera = gfxState->cameraState.referenceCamera;
			if (const auto* worldCam = RE::Main::WorldRootCamera(); worldCam && boundRefCamera == worldCam) {
				return false;
			}
		}

		if (needPoseLatch) {
			std::lock_guard lock(m_packetMutex);
			if (m_latestPacket.active && m_latestPacket.renderMode == ScopeRenderMode::kWeaponCarrierMesh) {
				SampleFirstPersonPoseLocked();
			}
			if (modeRaw == 0 && submeshCount == 0u) {
				return false;
			}
		}

		// 1. Triangle-level filtered IndexBuffer substitution for monolithic merged scopes
		if (submeshCount > 0u && indexCount > 0u &&
			indexCount <= m_maxSubmeshIndexCountAtomic.load(std::memory_order_relaxed)) {
			Microsoft::WRL::ComPtr<ID3D11Buffer> vb;
			UINT stride = 0;
			UINT vbOffset = 0;
			context->IAGetVertexBuffers(0, 1, vb.ReleaseAndGetAddressOf(), &stride, &vbOffset);

			Microsoft::WRL::ComPtr<ID3D11Buffer> ib;
			DXGI_FORMAT ibFmt = DXGI_FORMAT_UNKNOWN;
			UINT ibOffset = 0;
			context->IAGetIndexBuffer(ib.ReleaseAndGetAddressOf(), &ibFmt, &ibOffset);

			if (vb && ib) {
				const UINT effectiveVbOffset = vbOffset + (baseVertexLocation > 0 ? static_cast<UINT>(baseVertexLocation) * stride : 0u);
				const UINT idxByteSize = (ibFmt == DXGI_FORMAT_R32_UINT) ? 4u : 2u;
				const UINT drawByteStart = ibOffset + startIndexLocation * idxByteSize;
				const UINT drawByteEnd = drawByteStart + indexCount * idxByteSize;

				Microsoft::WRL::ComPtr<ID3D11Buffer> matchedFilteredIB;
				DXGI_FORMAT matchedFormat = DXGI_FORMAT_R16_UINT;
				UINT newStartIndex = 0;
				UINT newIndexCount = 0;
				bool matchedSubmesh = false;

				{
					std::shared_lock subLock(m_activeSubmeshMutex);
					for (const auto& flt : m_activeSubmeshFilters) {
						if (!flt || vb.Get() != flt->key.vb || ib.Get() != flt->key.ib) {
							continue;
						}
						if (vbOffset != flt->key.vbOffset && effectiveVbOffset != flt->key.vbOffset) {
							continue;
						}
						const UINT shapeByteStart = flt->key.ibOffset;
						const UINT shapeByteEnd = shapeByteStart + flt->key.indexCount * idxByteSize;
						if (drawByteStart < shapeByteStart || drawByteEnd > shapeByteEnd) {
							continue;
						}
						const UINT relByteOffset = drawByteStart - shapeByteStart;
						const UINT triByteStride = 3u * idxByteSize;
						if ((relByteOffset % triByteStride) != 0u || (indexCount % 3u) != 0u) {
							continue;
						}
						const std::size_t startTri = relByteOffset / triByteStride;
						const std::size_t endTri = startTri + (indexCount / 3u);
						if (endTri >= flt->survivingTriPrefix.size()) {
							continue;
						}

						const UINT outStartTri = flt->survivingTriPrefix[startTri];
						const UINT outEndTri = flt->survivingTriPrefix[endTri];
						newStartIndex = outStartTri * 3u;
						newIndexCount = (outEndTri > outStartTri) ? ((outEndTri - outStartTri) * 3u) : 0u;
						matchedFilteredIB = flt->filteredIB;
						matchedFormat = flt->ibFormat;
						matchedSubmesh = true;
						break;
					}
				}

				if (matchedSubmesh) {
					if (newIndexCount > 0u && matchedFilteredIB) {
						s_isSelfDraw = true;
						context->IASetIndexBuffer(matchedFilteredIB.Get(), matchedFormat, 0u);
						context->DrawIndexed(newIndexCount, newStartIndex, baseVertexLocation);
						context->IASetIndexBuffer(ib.Get(), ibFmt, ibOffset);
						s_isSelfDraw = false;
					}
					return true;
				}
			}
		}

		if (mode == DrawCaptureMode::kDirectHardwareBinding) {
			// Lock-free integer short-circuit before acquiring m_packetMutex (skips >99.8% of draws with zero locks & zero D3D11 calls)
			const UINT expectedIdx = m_targetIndexCountAtomic.load(std::memory_order_relaxed);
			if (expectedIdx == 0u || indexCount != expectedIdx) {
				return false;
			}

			Compat::TriShapeHardwareBinding target{};
			{
				std::lock_guard lock(m_packetMutex);
				target = m_latestPacket.carrierBinding;
			}
			if (!target.Valid() || indexCount != target.indexCount) {
				return false;
			}

			// Single-slot stack query (zero std::vector heap allocations)
			Microsoft::WRL::ComPtr<ID3D11Buffer> vb;
			UINT stride = 0;
			UINT vbOffset = 0;
			context->IAGetVertexBuffers(0, 1, vb.ReleaseAndGetAddressOf(), &stride, &vbOffset);
			const UINT effectiveVbOffset = vbOffset + (baseVertexLocation > 0 ? static_cast<UINT>(baseVertexLocation) * stride : 0u);
			if (vb.Get() != target.vertexBuffer || (vbOffset != target.vertexOffset && effectiveVbOffset != target.vertexOffset)) {
				return false;
			}

			Microsoft::WRL::ComPtr<ID3D11Buffer> ib;
			DXGI_FORMAT ibFmt = DXGI_FORMAT_UNKNOWN;
			UINT ibOffset = 0;
			context->IAGetIndexBuffer(ib.ReleaseAndGetAddressOf(), &ibFmt, &ibOffset);
			if (ib.Get() != target.indexBuffer) {
				return false;
			}
			// Engine binds either with byte offset == target.indexOffset or startIndexLocation == target.indexOffset / indexSize
			const UINT idxByteSize = (ibFmt == DXGI_FORMAT_R32_UINT) ? 4u : 2u;
			const UINT effectiveByteOffset = ibOffset + startIndexLocation * idxByteSize;
			if (effectiveByteOffset != target.indexOffset) {
				return false;
			}

			return CaptureCarrierPipelineState(context, indexCount, startIndexLocation, baseVertexLocation);
		}

		if (mode == DrawCaptureMode::kLegacyTextureSignature) {
			// Optimized 0.10.3 signature check: IndexCount -> Slot 0 Stride -> Slot 0 SRV (zero heap allocs)
			if (indexCount != kLegacyTargetIndexCount) {
				return false;
			}

			Microsoft::WRL::ComPtr<ID3D11Buffer> vb;
			UINT stride = 0;
			UINT vbOffset = 0;
			context->IAGetVertexBuffers(0, 1, vb.ReleaseAndGetAddressOf(), &stride, &vbOffset);
			if (!vb || stride != kLegacyTargetStride) {
				return false;
			}

			if (!MatchesLegacyLensSRV(context)) {
				return false;
			}

			return CaptureCarrierPipelineState(context, indexCount, startIndexLocation, baseVertexLocation);
		}

		return false;
	}

	bool ScopeRenderer::CaptureCarrierPipelineState(
		ID3D11DeviceContext* context,
		UINT indexCount,
		UINT startIndexLocation,
		INT baseVertexLocation)
	{
		// Distinguish Color Pass vs Depth-only Shadow/Z-Prepass (no RTV), Motion-Vector Pass (R16G16_FLOAT), or Refraction-Normal Pass (RT[14])
		Microsoft::WRL::ComPtr<ID3D11RenderTargetView> boundRTV0;
		context->OMGetRenderTargets(1, boundRTV0.ReleaseAndGetAddressOf(), nullptr);
		if (!boundRTV0) {
			// Depth-only pass (directional / spotlight shadow-map cascade or Z-prepass):
			// never hijack shadow matrices or suppress shadow casters.
			return false;
		}
		bool isColorPass = false;
		if (boundRTV0) {
			ID3D11RenderTargetView* refractionNormalsRTV = nullptr;
			if (auto* rendererData = RE::BSGraphics::GetRendererData()) {
				refractionNormalsRTV = reinterpret_cast<ID3D11RenderTargetView*>(rendererData->renderTargets[14].rtView);
			}
			if (boundRTV0.Get() != refractionNormalsRTV) {
				D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
				boundRTV0->GetDesc(&rtvDesc);
				isColorPass = (rtvDesc.Format != DXGI_FORMAT_R16G16_FLOAT &&
				               rtvDesc.Format != DXGI_FORMAT_R32G32_FLOAT &&
				               rtvDesc.Format != DXGI_FORMAT_R32_FLOAT &&
				               rtvDesc.Format != DXGI_FORMAT_R16_FLOAT);
			}
		}

		// Once we have captured the primary 1st-person Color-Pass draw this frame, suppress any subsequent
		// duplicate/refraction/velocity draws of the carrier mesh without clobbering the captured VS & CBs.
		if (m_hasCapturedCarrierThisFrame.load(std::memory_order_relaxed) && m_capturedFromColorPass) {
			return true;
		}

		Microsoft::WRL::ComPtr<ID3D11Device> device;
		context->GetDevice(device.ReleaseAndGetAddressOf());
		if (!device) {
			return false;
		}

		for (auto& cls : m_capturedVSClasses) {
			cls.Reset();
		}
		m_capturedVSClassCount = static_cast<UINT>(m_capturedVSClasses.size());
		ID3D11ClassInstance* rawClasses[8]{};
		context->VSGetShader(m_capturedVS.ReleaseAndGetAddressOf(), rawClasses, &m_capturedVSClassCount);
		for (UINT i = 0; i < m_capturedVSClassCount && i < m_capturedVSClasses.size(); ++i) {
			m_capturedVSClasses[i].Attach(rawClasses[i]); // Adopt ownership without leaking
		}

		context->IAGetInputLayout(m_capturedInputLayout.ReleaseAndGetAddressOf());
		for (auto& vb : m_capturedVBs) vb.Reset();
		ID3D11Buffer* rawVBs[2]{};
		context->IAGetVertexBuffers(0, 2, rawVBs, m_capturedVBStrides.data(), m_capturedVBOffsets.data());
		for (std::size_t i = 0; i < 2; ++i) {
			m_capturedVBs[i].Attach(rawVBs[i]);
		}
		context->IAGetIndexBuffer(m_capturedIB.ReleaseAndGetAddressOf(), &m_capturedIBFormat, &m_capturedIBOffset);

		m_capturedVSCBValid.fill(false);
		ID3D11Buffer* rawCBs[ScopeResources::kCapturedVSCBCount]{};
		UINT firstConsts[ScopeResources::kCapturedVSCBCount]{};
		UINT numConsts[ScopeResources::kCapturedVSCBCount]{};
		Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
		if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(context1.ReleaseAndGetAddressOf()))) && context1) {
			context1->VSGetConstantBuffers1(
				0,
				static_cast<UINT>(ScopeResources::kCapturedVSCBCount),
				rawCBs,
				firstConsts,
				numConsts);
		} else {
			context->VSGetConstantBuffers(0, static_cast<UINT>(ScopeResources::kCapturedVSCBCount), rawCBs);
		}

		for (std::size_t i = 0; i < ScopeResources::kCapturedVSCBCount; ++i) {
			Microsoft::WRL::ComPtr<ID3D11Buffer> srcCB;
			srcCB.Attach(rawCBs[i]);
			if (!srcCB) {
				continue;
			}
			D3D11_BUFFER_DESC srcDesc{};
			srcCB->GetDesc(&srcDesc);
			const UINT byteOffset = firstConsts[i] * 16u;
			if (byteOffset >= srcDesc.ByteWidth) {
				continue;
			}
			const UINT maxRemaining = srcDesc.ByteWidth - byteOffset;
			const UINT requestedBytes = (numConsts[i] > 0 && numConsts[i] < 4096u) ? (numConsts[i] * 16u) : maxRemaining;
			const UINT copyBytes = std::min(maxRemaining, std::max(16u, (requestedBytes + 15u) & ~15u));
			if (auto* dstCB = m_resources.EnsureCapturedVSConstantBuffer(device.Get(), i, copyBytes)) {
				const UINT dstSize = m_resources.GetCapturedVSConstantBufferSize(i);
				if (byteOffset == 0 && copyBytes == srcDesc.ByteWidth && dstSize == srcDesc.ByteWidth) {
					context->CopyResource(dstCB, srcCB.Get());
				} else {
					const D3D11_BOX srcBox{ byteOffset, 0u, 0u, byteOffset + copyBytes, 1u, 1u };
					context->CopySubresourceRegion(dstCB, 0, 0, 0, 0, srcCB.Get(), 0, &srcBox);
				}
				m_capturedVSCBValid[i] = true;
			}
		}

		m_capturedIndexCount = indexCount;
		m_capturedStartIndex = startIndexLocation;
		m_capturedBaseVertex = baseVertexLocation;
		if (isColorPass) {
			m_capturedFromColorPass = true;
		}
		m_hasCapturedCarrierThisFrame.store(true, std::memory_order_release);
		m_totalCarrierCaptures.fetch_add(1, std::memory_order_relaxed);

		// Skip rendering the lens mesh in the main pass so the background world behind the hollow tube stays unobstructed.
		return true;
	}

	void ScopeRenderer::OnPostWorldDrawIndexed(
		ID3D11DeviceContext* context,
		UINT indexCount,
		UINT startIndexLocation,
		INT baseVertexLocation,
		void (*origFn)(ID3D11DeviceContext*, UINT, UINT, INT))
	{
		if (!context || !origFn || s_isSelfDraw) {
			return;
		}
		TryReplayThermalActorDraw(
			context,
			indexCount,
			startIndexLocation,
			baseVertexLocation,
			1u,
			[&]() { origFn(context, indexCount, startIndexLocation, baseVertexLocation); });
	}

	void ScopeRenderer::OnPostWorldDrawIndexedInstanced(
		ID3D11DeviceContext* context,
		UINT indexCountPerInstance,
		UINT instanceCount,
		UINT startIndexLocation,
		INT baseVertexLocation,
		UINT startInstanceLocation,
		void (*origFn)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT))
	{
		if (!context || !origFn || s_isSelfDraw || instanceCount == 0u) {
			return;
		}
		TryReplayThermalActorDraw(
			context,
			indexCountPerInstance,
			startIndexLocation,
			baseVertexLocation,
			instanceCount,
			[&]() { origFn(context, indexCountPerInstance, instanceCount, startIndexLocation, baseVertexLocation, startInstanceLocation); });
	}

	void ScopeRenderer::OnBeforeClearDepthStencilView(
		ID3D11DeviceContext* context,
		ID3D11DepthStencilView* dsv)
	{
		if (!context || !dsv || s_isSelfDraw) {
			return;
		}
		if (context != HookManager::Get().GetContext()) {
			return;
		}
		SealThermalDepth(context, dsv);
	}

	bool ScopeRenderer::TryReplayThermalActorDraw(
		ID3D11DeviceContext* context,
		UINT indexCount,
		UINT startIndexLocation,
		INT baseVertexLocation,
		UINT instanceCount,
		const std::function<void()>& replayFn)
	{
		if (!m_thermalCaptureActiveAtomic.load(std::memory_order_acquire) ||
			m_thermalDepthSealedThisFrame ||
			context != HookManager::Get().GetContext()) {
			return false;
		}
		if (m_thermalNucFrozenAtomic.load(std::memory_order_relaxed) && m_hasValidLatchedThermalWorld) {
			return false;
		}

		auto* rendererData = RE::BSGraphics::GetRendererData();
		auto* ds2TexRaw = rendererData ? reinterpret_cast<ID3D11Resource*>(rendererData->depthStencilTargets[2].texture) : nullptr;
		if (!ds2TexRaw) {
			return false;
		}

		ID3D11RenderTargetView* rawRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
		Microsoft::WRL::ComPtr<ID3D11DepthStencilView> nativeDsv;
		context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rawRtvs, nativeDsv.ReleaseAndGetAddressOf());
		std::array<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvOwners;
		UINT targetCount = 0;
		for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
			rtvOwners[i].Attach(rawRtvs[i]);
			if (rawRtvs[i]) {
				targetCount = i + 1u;
			}
		}
		if (!nativeDsv) {
			return false;
		}
		Microsoft::WRL::ComPtr<ID3D11Resource> boundDsRes;
		nativeDsv->GetResource(boundDsRes.ReleaseAndGetAddressOf());
		if (boundDsRes.Get() != ds2TexRaw) {
			return false;
		}

		D3D11_VIEWPORT vp{};
		UINT vpCount = 1;
		context->RSGetViewports(&vpCount, &vp);
		if (vpCount != 1u || vp.Width < 32.0f || vp.Height < 32.0f || vp.MaxDepth <= vp.MinDepth) {
			return false;
		}
		// Reject 1st-person weapon near-depth range (MinDepth=0, MaxDepth < 0.5)
		if (vp.MinDepth <= 0.001f && vp.MaxDepth < 0.5f) {
			return false;
		}

		if (!m_worldDepthObservedThisFrame) {
			Microsoft::WRL::ComPtr<ID3D11Texture2D> dsTex2D;
			if (SUCCEEDED(boundDsRes.As(&dsTex2D)) && dsTex2D) {
				D3D11_TEXTURE2D_DESC dsDesc{};
				dsTex2D->GetDesc(&dsDesc);
				D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
				nativeDsv->GetDesc(&dsvDesc);
				if (dsDesc.SampleDesc.Count == 1u && dsDesc.Width > 0u && dsDesc.Height > 0u) {
					m_latchedWorldViewport = vp;
					m_latchedWorldDsWidth = dsDesc.Width;
					m_latchedWorldDsHeight = dsDesc.Height;
					m_latchedWorldDsvFormat = dsvDesc.Format;
					m_worldDepthObservedThisFrame = true;
				}
			}
		} else if (vp.TopLeftX != m_latchedWorldViewport.TopLeftX ||
		           vp.TopLeftY != m_latchedWorldViewport.TopLeftY ||
		           vp.Width != m_latchedWorldViewport.Width ||
		           vp.Height != m_latchedWorldViewport.Height) {
			return false;
		}

		if (!m_renderThermalSnapshot) {
			std::lock_guard lock(m_thermalSnapMutex);
			m_renderThermalSnapshot = m_publishedThermalSnapshot;
		}
		const auto* snap = m_renderThermalSnapshot.get();
		if (!snap) {
			return false;
		}

		std::uint8_t stencil = 0u;
		if (instanceCount == 1u && s_currentRenderPass && s_currentRenderPass->geometry) {
			stencil = snap->LookupGeometry(s_currentRenderPass->geometry);
		}
		if (stencil == 0u && instanceCount == 1u && s_currentCommandStrideAddr != 0u) {
			stencil = snap->LookupCommandStride(s_currentCommandStrideAddr);
		}
		if (stencil == 0u && s_currentRendererShape) {
			stencil = snap->LookupRenderer(s_currentRendererShape);
		}
		if (stencil == 0u && instanceCount == 1u && s_currentCommandRecords) {
			stencil = snap->LookupCommandRecords(s_currentCommandRecords, context, indexCount, startIndexLocation);
		}
		if (stencil == 0u) {
			Microsoft::WRL::ComPtr<ID3D11Buffer> vb0;
			UINT vb0Stride = 0;
			UINT vb0Offset = 0;
			context->IAGetVertexBuffers(0, 1, vb0.ReleaseAndGetAddressOf(), &vb0Stride, &vb0Offset);
			if (vb0) {
				stencil = snap->LookupVertexRange(vb0.Get(), vb0Offset);
			}
		}
		if (stencil == 0u) {
			stencil = snap->LookupIndexed(context, indexCount, startIndexLocation, baseVertexLocation);
		}
		if (stencil < Foundation::Thermal::kStencilActorWeaponMin ||
			stencil == Foundation::Thermal::kStencilAmbiguousShared) {
			return false;
		}

		Microsoft::WRL::ComPtr<ID3D11PixelShader> ps;
		if (targetCount > 0u) {
			context->PSGetShader(ps.ReleaseAndGetAddressOf(), nullptr, nullptr);
		}
		const bool replayDepthOnly = (targetCount == 0u || !ps);
		if (replayDepthOnly) {
			D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
			nativeDsv->GetDesc(&dsvDesc);
			if ((dsvDesc.Flags & D3D11_DSV_READ_ONLY_DEPTH) != 0u) {
				return false;
			}
		}

		Microsoft::WRL::ComPtr<ID3D11DepthStencilState> oldDss;
		UINT oldStencilRef = 0u;
		context->OMGetDepthStencilState(oldDss.ReleaseAndGetAddressOf(), &oldStencilRef);
		bool dssWritesDepth = true;
		D3D11_COMPARISON_FUNC dssDepthFunc = D3D11_COMPARISON_LESS_EQUAL;
		if (oldDss) {
			D3D11_DEPTH_STENCIL_DESC dsStateDesc{};
			oldDss->GetDesc(&dsStateDesc);
			if (!dsStateDesc.DepthEnable ||
				(dsStateDesc.DepthFunc != D3D11_COMPARISON_EQUAL &&
				 dsStateDesc.DepthFunc != D3D11_COMPARISON_LESS &&
				 dsStateDesc.DepthFunc != D3D11_COMPARISON_LESS_EQUAL)) {
				return false;
			}
			if (replayDepthOnly &&
				(dsStateDesc.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ALL ||
				 dsStateDesc.DepthFunc == D3D11_COMPARISON_EQUAL)) {
				return false;
			}
			dssWritesDepth = (dsStateDesc.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO);
			dssDepthFunc = dsStateDesc.DepthFunc;
		}

		Microsoft::WRL::ComPtr<ID3D11BlendState> oldBlend;
		FLOAT blendFactor[4]{};
		UINT sampleMask = 0xFFFFFFFFu;
		context->OMGetBlendState(oldBlend.ReleaseAndGetAddressOf(), blendFactor, &sampleMask);
		if (!replayDepthOnly && oldBlend) {
			D3D11_BLEND_DESC bDesc{};
			oldBlend->GetDesc(&bDesc);
			// Only reject translucent alpha-blended passes that neither write depth nor match Z-prepass;
			// NiAlphaProperty FaceGen heads/scalps that write depth or test EQUAL must still stamp thermal depth.
			if (bDesc.RenderTarget[0].BlendEnable &&
				!dssWritesDepth &&
				dssDepthFunc != D3D11_COMPARISON_EQUAL) {
				return false;
			}
		}

		bool hasSideEffects = false;
		ID3D11Buffer* soBufs[D3D11_SO_BUFFER_SLOT_COUNT]{};
		context->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT, soBufs);
		for (auto* b : soBufs) {
			if (b) {
				hasSideEffects = true;
				b->Release();
			}
		}
		if (hasSideEffects) {
			return false;
		}

		auto* device = HookManager::Get().GetDevice();
		if (!device || !m_resources.Initialize(device)) {
			return false;
		}
		const UINT uavMaxSlots = (device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1)
			? D3D11_1_UAV_SLOT_COUNT
			: D3D11_PS_CS_UAV_REGISTER_COUNT;
		if (uavMaxSlots > targetCount) {
			ID3D11UnorderedAccessView* uavs[D3D11_1_UAV_SLOT_COUNT]{};
			context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, targetCount, uavMaxSlots - targetCount, uavs);
			for (UINT i = 0; i < (uavMaxSlots - targetCount); ++i) {
				if (uavs[i]) {
					hasSideEffects = true;
					uavs[i]->Release();
				}
			}
		}
		if (hasSideEffects) {
			return false;
		}

		if (!m_resources.EnsureThermalTargets(device, m_latchedWorldDsWidth, m_latchedWorldDsHeight, m_latchedWorldDsvFormat)) {
			return false;
		}
		auto* actorDsv = m_resources.GetThermalActorDSV();
		if (!actorDsv) {
			return false;
		}

		if (m_thermalActorDrawsThisFrame == 0u) {
			context->ClearDepthStencilView(actorDsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0u);
		}

		context->OMSetRenderTargets(replayDepthOnly ? 0u : targetCount, replayDepthOnly ? nullptr : rawRtvs, actorDsv);
		context->OMSetDepthStencilState(m_resources.GetThermalWriteDepthState(), stencil);
		if (!replayDepthOnly) {
			context->OMSetBlendState(m_resources.GetNoColorWriteBlendState(), blendFactor, sampleMask);
		}

		s_isSelfDraw = true;
		replayFn();
		s_isSelfDraw = false;

		context->OMSetRenderTargets(targetCount, targetCount == 0u ? nullptr : rawRtvs, nativeDsv.Get());
		context->OMSetDepthStencilState(oldDss.Get(), oldStencilRef);
		if (!replayDepthOnly) {
			context->OMSetBlendState(oldBlend.Get(), blendFactor, sampleMask);
		}

		++m_thermalActorDrawsThisFrame;
		return true;
	}

	void ScopeRenderer::SealThermalDepth(
		ID3D11DeviceContext* context,
		ID3D11DepthStencilView* aboutToClear)
	{
		if (!context || m_thermalDepthSealedThisFrame || !m_worldDepthObservedThisFrame) {
			return;
		}
		if (m_thermalNucFrozenAtomic.load(std::memory_order_relaxed) && m_hasValidLatchedThermalWorld) {
			m_thermalDepthSealedThisFrame = true;
			return;
		}

		auto* rendererData = RE::BSGraphics::GetRendererData();
		auto* ds2TexRaw = rendererData ? reinterpret_cast<ID3D11Resource*>(rendererData->depthStencilTargets[2].texture) : nullptr;
		if (!ds2TexRaw) {
			return;
		}
		if (aboutToClear) {
			Microsoft::WRL::ComPtr<ID3D11Resource> clearRes;
			aboutToClear->GetResource(clearRes.ReleaseAndGetAddressOf());
			if (clearRes.Get() != ds2TexRaw) {
				return;
			}
		}

		auto* device = HookManager::Get().GetDevice();
		if (!device || !m_resources.Initialize(device)) {
			return;
		}
		if (!m_resources.EnsureThermalTargets(device, m_latchedWorldDsWidth, m_latchedWorldDsHeight, m_latchedWorldDsvFormat)) {
			return;
		}
		auto* worldTex = m_resources.GetThermalWorldTexture();
		if (!worldTex) {
			return;
		}

		// D3D11 requires full-resource CopyResource (not boxed CopySubresourceRegion) for D3D11_BIND_DEPTH_STENCIL
		context->CopyResource(worldTex, ds2TexRaw);
		m_thermalDepthSealedThisFrame = true;
		m_hasValidLatchedThermalWorld = true;
		m_hasValidLatchedThermalActors = (m_thermalActorDrawsThisFrame > 0u);
	}


	void ScopeRenderer::CaptureReconstructionInputs(ID3D11Device* device, ID3D11DeviceContext* context)
	{
		// Only this OG pre-resolve layout and jitter cycle were identified in P0.
		auto& state = m_reconstruction;
		const auto frame = GetTotalFramesPresented();
		if (!m_activeAtomic.load(std::memory_order_acquire) || !state.eligible ||
			!m_history.size || m_history.frame + 1 != frame || m_history.format != DXGI_FORMAT_R8G8B8A8_UNORM ||
			Compat::RELIDManager::Get().GetProfile() != Foundation::RuntimeProfile::kOG) return;

		constexpr UINT extent = ScopeResources::kCaptureSize;
		const auto width = static_cast<UINT>(m_history.screenSize.x);
		const auto height = static_cast<UINT>(m_history.screenSize.y);
		auto* renderer = RE::BSGraphics::GetRendererData();
		auto* graphics = RE::BSGraphics::State::GetSingleton();
		if (!renderer || !graphics || width < extent || height < extent) return;
		const float dx = graphics->offsetX * m_history.screenSize.x * 0.5f;
		const float dy = -graphics->offsetY * m_history.screenSize.y * 0.5f;
		constexpr DirectX::XMFLOAT2 phases[]{
			{ 0, 3.f / 18 }, { -0.25f, -3.f / 18 }, { 0.25f, 7.f / 18 }, { -0.375f, 1.f / 18 },
			{ 0.125f, -5.f / 18 }, { -0.125f, 5.f / 18 }, { 0.375f, -1.f / 18 }, { -0.4375f, -7.f / 18 }
		};
		UINT phase = 0;
		for (; phase < 8; ++phase) {
			if (std::abs(dx - phases[phase].x) < 0.001f && std::abs(dy - phases[phase].y) < 0.001f) break;
		}
		if (phase == 8) return;

		constexpr UINT ids[]{ 3, 39, 29 };
		ID3D11Texture2D* textures[3]{};
		for (UINT i = 0; i < 3; ++i) {
			textures[i] = reinterpret_cast<ID3D11Texture2D*>(renderer->renderTargets[ids[i]].texture);
			if (!textures[i]) return;
			D3D11_TEXTURE2D_DESC desc{};
			textures[i]->GetDesc(&desc);
			if (desc.Width != width || desc.Height != height || desc.Format != ScopeResources::kCaptureFormats[i] ||
				desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || (desc.BindFlags & D3D11_BIND_DEPTH_STENCIL)) return;
		}
		if (!m_resources.InitializeReconstruction(device)) return;

		// Keep all phase slices on one source grid. Recenter only when the padded footprint leaves it.
		if (state.frame + 1 != frame || phase != ((state.phase + 1) & 7) || state.pending ||
			m_history.left < state.left + 2 || m_history.top < state.top + 2 ||
			m_history.left + m_history.size + 2 > state.left + extent ||
			m_history.top + m_history.size + 2 > state.top + extent) {
			auto origin = [](UINT center, UINT limit) {
				return std::min(std::max(center, extent / 2) - extent / 2, limit - extent);
			};
			state.left = origin(m_history.left + m_history.size / 2, width);
			state.top = origin(m_history.top + m_history.size / 2, height);
			state.count = 0;
		}
		const D3D11_BOX box{ state.left, state.top, 0, state.left + extent, state.top + extent, 1 };
		const auto& inputs = m_resources.GetReconstruction().input;
		for (UINT i = 0; i < 3; ++i) {
			context->CopySubresourceRegion(inputs[i].Get(), phase, 0, 0, 0, textures[i], 0, &box);
		}
		state.frame = frame;
		state.phase = phase;
		state.pending = true;
	}

	void ScopeRenderer::PrepareReconstruction(ScopeFrameCB& cb)
	{
		auto& state = m_reconstruction;
		const bool captured = state.pending && state.frame == m_history.frame;
		state.pending = false;
		constexpr UINT extent = ScopeResources::kCaptureSize;
		state.eligible = cb.temporalRegion.z > 0 && m_history.size + 4 <= extent && cb.zoom >= 8.0f &&
			!(cb.flags & (kFlagEnableNV | kFlagEnableThermal | kFlagHdrLinearOutput));
		if (!captured || !state.eligible || cb.temporalHistory.z <= 0 ||
			m_history.left < state.left + 2 || m_history.top < state.top + 2 ||
			m_history.left + m_history.size + 2 > state.left + extent ||
			m_history.top + m_history.size + 2 > state.top + extent) {
			state.count = 0;
			return;
		}
		state.count = std::min(state.count + 1, 8u);
		cb.reconstruction = { static_cast<int>(m_history.left - state.left), static_cast<int>(m_history.top - state.top),
			static_cast<int>(state.phase), static_cast<int>(state.count) };
	}

	void ScopeRenderer::DrawReconstruction(ID3D11DeviceContext* context, const ScopeFrameCB& cb)
	{
		// Inherit the fullscreen pipeline inside ScopedRenderState, with the 1x fallback at t9.
		const auto& resources = m_resources.GetReconstruction();
		const auto index = m_history.index;
		auto* target = resources.outputRTV[index].Get();
		context->OMSetRenderTargets(1, &target, nullptr);
		const float side = cb.temporalRegion.z * 2.0f;
		const D3D11_VIEWPORT viewport{ 0, 0, side, side, 0, 1 };
		context->RSSetViewports(1, &viewport);
		ID3D11ShaderResourceView* inputs[]{ resources.inputSRV[0].Get(), resources.inputSRV[1].Get(),
			resources.inputSRV[2].Get(), cb.reconstruction.w > 1 ? resources.outputSRV[index ^ 1u].Get() : nullptr };
		context->PSSetShaderResources(10, 4, inputs);
		context->PSSetShader(resources.shader.Get(), nullptr, 0);
		context->Draw(3, 0);
		context->OMSetRenderTargets(0, nullptr, nullptr);
		ID3D11ShaderResourceView* resolved[]{ resources.outputSRV[index].Get(), nullptr, nullptr, nullptr, nullptr };
		context->PSSetShaderResources(9, 5, resolved);
	}

	// Custom with ENB composites into the jittered LDR scene before DLSS. RT39
	// and RT29 still describe that same grid here, even when the UI is native 4K.
	static bool BindPreUpscaleGeometry(ID3D11DeviceContext* context, ScopeFrameCB& cb, UINT side)
	{
		auto* renderer = RE::BSGraphics::GetRendererData();
		auto* graphics = RE::BSGraphics::State::GetSingleton();
		if (!renderer || !graphics) return false;
		const float dx = graphics->offsetX * cb.screenSize.x * 0.5f;
		const float dy = -graphics->offsetY * cb.screenSize.y * 0.5f;
		if (!(std::abs(dx) <= 0.5f && std::abs(dy) <= 0.5f) || (dx == 0 && dy == 0)) return false;

		ID3D11ShaderResourceView* inputs[2]{};
		constexpr UINT ids[]{ 39, 29 };
		for (UINT i = 0; i < 2; ++i) {
			const auto& target = renderer->renderTargets[ids[i]];
			auto* texture = reinterpret_cast<ID3D11Texture2D*>(target.texture);
			inputs[i] = reinterpret_cast<ID3D11ShaderResourceView*>(target.srView);
			if (!texture || !inputs[i]) return false;
			D3D11_TEXTURE2D_DESC desc{};
			D3D11_SHADER_RESOURCE_VIEW_DESC view{};
			texture->GetDesc(&desc);
			inputs[i]->GetDesc(&view);
			if (desc.Width != cb.screenSize.x || desc.Height != cb.screenSize.y || desc.SampleDesc.Count != 1 ||
				view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || view.Texture2D.MostDetailedMip != 0 ||
				view.Format != ScopeResources::kCaptureFormats[i + 1]) return false;
		}
		context->PSSetShaderResources(10, 2, inputs);
		cb.reconstruction = { static_cast<int>(std::lround(dx * 65536)), static_cast<int>(std::lround(dy * 65536)),
			side <= ScopeResources::kHistorySize / 2 ? 2 : 1, 0 };
		return true;
	}

	void ScopeRenderer::PrepareTemporalRegion(ID3D11DeviceContext* context, ScopeFrameCB& cb, std::uint64_t opticGeneration, DXGI_FORMAT format, UINT srcLeft, UINT srcTop, float radiusUV)
	{
		// Only resolve normal/night vision scene color. Thermal has its own sensor and NUC history.
		// FOV compensation can put a mid-power optic below 2x digital zoom.
		const float magnification = std::max(cb.authoredZoom, cb.zoom);
		if (cb.zoom <= 1.0f || cb.transitionAlpha < 0.999f || (cb.flags & kFlagEnableThermal) || !m_resources.GetTemporalPS()) {
			m_history.size = 0;
			return;
		}
		const auto& mods = HookManager::Get().CachedRenderMods();
		const bool custom = mods.upscalingCustom && mods.enbLoaded && !mods.communityShaders &&
			format == DXGI_FORMAT_R8G8B8A8_UNORM && !(cb.flags & (kFlagEnableNV | kFlagHdrLinearOutput)) &&
			Compat::RELIDManager::Get().GetProfile() == Foundation::RuntimeProfile::kOG;
		const auto* camera = RE::Main::WorldRootCamera();
		if (!camera || (!custom && magnification <= 2.0f)) {
			m_history.size = 0;
			return;
		}

		// Preserve the exact source texel grid. Include the filter footprint and a feather at the edge.
		const UINT copyW = m_resources.GetSceneCopyWidth();
		const UINT copyH = m_resources.GetSceneCopyHeight();
		const float diameter = 2.0f * radiusUV * cb.screenSize.y / cb.zoom;
		const UINT side = std::min({ ScopeResources::kHistorySize, copyW, copyH, static_cast<UINT>(std::ceil(diameter * 1.20f)) + 12u });
		const bool preUpscale = custom && BindPreUpscaleGeometry(context, cb, side);
		if (!preUpscale && magnification <= 2.0f) {
			m_history.size = 0;
			return;
		}
		const auto offset = [side](float center, UINT origin, UINT extent) {
			const float local = std::round(center) - static_cast<float>(origin + side / 2);
			return static_cast<UINT>(std::clamp(local, 0.0f, static_cast<float>(extent - side)));
		};
		const UINT x = offset(cb.scopeCenterUV.x * cb.screenSize.x, srcLeft, copyW);
		const UINT y = offset(cb.scopeCenterUV.y * cb.screenSize.y, srcTop, copyH);
		const auto now = std::chrono::steady_clock::now();
		const auto frame = GetTotalFramesPresented();
		const float elapsed = std::chrono::duration<float>(now - m_history.time).count();
		const auto& pose = camera->world;
		const auto& prev = m_history.camera;
		const auto delta = pose.translate - prev.translate;
		float rotationDelta = 0.0f;
		for (int i = 0; i < 3; ++i) {
			for (int j = 0; j < 3; ++j) {
				const float d = pose.rotate.entry[i][j] - prev.rotate.entry[i][j];
				rotationDelta += d * d;
			}
		}
		// The 1x history stays on the original pixel grid. Never reproject it during camera motion.
		const bool stationary = rotationDelta <= 1e-10f && delta.x * delta.x + delta.y * delta.y + delta.z * delta.z <= 1e-4f;
		const bool consecutive = m_history.frame + 1 == frame && elapsed > 0.0f && elapsed < 0.10f;
		const bool compatible = consecutive && m_history.size != 0 && preUpscale == m_history.preUpscale &&
			(!preUpscale || (side <= ScopeResources::kHistorySize / 2) == (m_history.size <= ScopeResources::kHistorySize / 2)) &&
			m_history.screenSize.x == cb.screenSize.x && m_history.screenSize.y == cb.screenSize.y && m_history.format == format &&
			m_history.opticGeneration == opticGeneration && std::abs(m_history.zoom - cb.zoom) < 0.001f;
		// A slow turn can seed a new capture even if the preceding frame was a cut.
		// Never feed a moving 1x history to the fallback shader.
		const bool tracking = !stationary && rotationDelta < 0.0002f && (preUpscale || (cb.zoom >= 8.0f &&
			side + 4 <= ScopeResources::kCaptureSize && format == DXGI_FORMAT_R8G8B8A8_UNORM &&
			!(cb.flags & (kFlagEnableNV | kFlagHdrLinearOutput)) && mods.communityShaders &&
			!mods.fallout4Upscaler && !mods.enbLoaded && Compat::RELIDManager::Get().GetProfile() == Foundation::RuntimeProfile::kOG));
		if (compatible && (stationary || tracking)) {
			cb.temporalHistory = {
				static_cast<int>(srcLeft + x) - static_cast<int>(m_history.left),
				static_cast<int>(srcTop + y) - static_cast<int>(m_history.top),
				static_cast<int>(m_history.size), mods.fallout4Upscaler ? 1 : 0
			};
		}
		// Crop motion may change the side by a pixel while retaining the same grid.
		// Do not let the first jitter phase dominate after a cut or a scale change.
		const UINT age = preUpscale && compatible && (stationary || tracking) ? std::min(m_history.age + 1, 16u) : 0u;
		m_history = { now, frame, opticGeneration, cb.screenSize, format, srcLeft + x, srcTop + y, side, m_history.index ^ 1u, cb.zoom, pose, preUpscale, age };
		if (preUpscale) cb.temporalHistory.w = 2;
		if (consecutive && !stationary && !tracking && !preUpscale) {
			// Skip even the seed draw during turns. Seed on the first stable frame after motion.
			m_history.size = 0;
			return;
		}
		// Keep at least 90 ms of smoothing above 2x, reaching the 150 ms cap at 6x.
		const float timeConstant = std::min(0.15f, 0.09f + 0.015f * (magnification - 2.0f));
		float weight = compatible && (stationary || (preUpscale && tracking)) ? std::exp(-elapsed / timeConstant) : 0.0f;
		if (preUpscale && age < 16) weight = std::min(weight, static_cast<float>(age) / (age + 1));
		cb.temporalRegion = { static_cast<float>(x), static_cast<float>(y), static_cast<float>(side), weight };
	}

	void ScopeRenderer::DrawTemporalRegion(ID3D11DeviceContext* context, const ScopeFrameCB& cb)
	{
		// Called inside RenderScopePreUI's ScopedRenderState. Unbind the private RTV before reading it.
		const float size = cb.temporalRegion.z * (cb.temporalHistory.w == 2 ? cb.reconstruction.z : 1);
		const D3D11_VIEWPORT viewport{ 0.0f, 0.0f, size, size, 0.0f, 1.0f };
		context->RSSetViewports(1, &viewport);
		context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu); // Write RGBA, including the luma history.
		auto* target = m_resources.GetHistoryRTV(m_history.index);
		context->OMSetRenderTargets(1, &target, nullptr);
		auto* history = cb.temporalRegion.w > 0.0f ? m_resources.GetHistorySRV(m_history.index ^ 1u) : nullptr;
		context->PSSetShaderResources(9, 1, &history);
		context->IASetInputLayout(nullptr);
		context->VSSetShader(m_resources.GetFullscreenVS(), nullptr, 0);
		context->PSSetShader(m_resources.GetTemporalPS(), nullptr, 0);
		context->Draw(3, 0);
		context->OMSetRenderTargets(0, nullptr, nullptr);
		auto* resolved = m_resources.GetHistorySRV(m_history.index);
		context->PSSetShaderResources(9, 1, &resolved);
	}

	void ScopeRenderer::RenderScopePreUI(
		ID3D11Device* device,
		ID3D11DeviceContext* context,
		bool preferPrimaryRTV,
		bool allowInternalColorRT)
	{
		if (!device || !context) {
			return;
		}
		if (!m_activeAtomic.load(std::memory_order_acquire)) {
			return;
		}
		// Prevent double rendering if multiple Pre-UI boundaries fire in the same frame
		// (only mark rendered after a valid RTV & draw actually succeed so fallback hooks remain live)
		if (m_renderedThisFrame.load(std::memory_order_acquire)) {
			return;
		}

		ScopeFramePacket packet;
		{
			std::lock_guard lock(m_packetMutex);
			if (!m_latestPacket.active || m_latestPacket.renderMode == ScopeRenderMode::kDisabled) {
				return;
			}
			// CS can issue non-world draws before the first-person camera updates.
			// Project the builtin disc and its optical parameters together at composite time.
			if (m_latestPacket.renderMode == ScopeRenderMode::kBuiltinHollowEyepiece) {
				SampleFirstPersonPoseLocked();
				if (!m_latchedPose.valid) {
					return;
				}
			} else if (m_latestPacket.renderMode == ScopeRenderMode::kWeaponCarrierMesh &&
			           (!m_latchedPose.valid || m_latchedPose.mode != m_latestPacket.renderMode)) {
				SampleFirstPersonPoseLocked();
			}
			packet = m_latestPacket;
			if (m_latchedPose.valid && m_latchedPose.mode == packet.renderMode) {
				if (packet.renderMode == ScopeRenderMode::kBuiltinHollowEyepiece) {
					packet.shaderConstants.builtinWorldViewProj = m_latchedPose.builtinWorldViewProj;
				}
				packet.shaderConstants.scopeCenterUV = m_latchedPose.scopeCenterUV;
				packet.shaderConstants.lensRadiusUV = m_latchedPose.lensRadiusUV;
				packet.shaderConstants.zoom = m_latchedPose.zoom;
			}
		}

		if (!m_resources.Initialize(device)) {
			return;
		}
		SyncSubmeshFiltersOnRenderThread(device, context);

		ScopedRenderState stateGuard(context);

		// Resolve the primary Pre-UI LDR framebuffer RTV (renderTargets[0] / swapChainRenderTarget)
		auto* rendererData = RE::BSGraphics::GetRendererData();
		ID3D11RenderTargetView* rt0RTV = nullptr;
		if (rendererData) {
			rt0RTV = reinterpret_cast<ID3D11RenderTargetView*>(rendererData->renderTargets[0].rtView);
			if (!rt0RTV) {
				rt0RTV = reinterpret_cast<ID3D11RenderTargetView*>(rendererData->renderWindow[0].swapChainRenderTarget.rtView);
			}
		}

		UINT expectedW = 0;
		UINT expectedH = 0;
		if (rt0RTV) {
			Microsoft::WRL::ComPtr<ID3D11Resource> rt0Res;
			rt0RTV->GetResource(rt0Res.ReleaseAndGetAddressOf());
			Microsoft::WRL::ComPtr<ID3D11Texture2D> rt0Tex;
			if (rt0Res && SUCCEEDED(rt0Res.As(&rt0Tex)) && rt0Tex) {
				D3D11_TEXTURE2D_DESC d{};
				rt0Tex->GetDesc(&d);
				expectedW = d.Width;
				expectedH = d.Height;
			}
		}

		// Candidate currently bound on OM:
		// - In standard post-DrawWorld::Render_UI path (!allowInternalColorRT), reject internal engine intermediate
		//  targets (renderTargets[1.100], such as kRefractionNormals=14 or consumed HDR RT4) while allowing external wrappers.
		// - In pre-resolve EndOfFrame RenderEffectRange path (allowInternalColorRT, e.g. Community Shaders HDRDisplay/FG),
		//  accept any full-screen 4-channel/packed color RTV bound on OM[0] (including CS format-10 RT5/6/7) before CS resolves & clears RT0.
		ID3D11RenderTargetView* candidateOmRTV = preferPrimaryRTV
			? (stateGuard.GetPrimaryRTV() ? stateGuard.GetPrimaryRTV() : stateGuard.GetSecondaryRTV())
			: (stateGuard.GetSecondaryRTV() ? stateGuard.GetSecondaryRTV() : stateGuard.GetPrimaryRTV());

		// CS with native TAA binds a history target at OM[0] and the scene output at OM[1].
		// Both can be full-size FP16. Prefer the bound scene output before CS resolves it,
		// unless OM[0] is HDR float and rt0RTV is an 8-bit LDR target under CS + HDR swapchain.
		if (allowInternalColorRT && rt0RTV && stateGuard.GetSecondaryRTV() == rt0RTV) {
			const bool preventHdrDowngrade =
				HookManager::Get().CachedRenderMods().communityShaders &&
				IsHdrSwapChainActive() &&
				ScopeResources::IsHdrFloatRtv(stateGuard.GetPrimaryRTV()) &&
				!ScopeResources::IsHdrFloatRtv(rt0RTV);
			if (!preventHdrDowngrade) {
				candidateOmRTV = rt0RTV;
			}
		}

		ID3D11RenderTargetView* targetRTV = nullptr;
		if (candidateOmRTV) {
			bool isInternalIntermediateRT = false;
			if (!allowInternalColorRT && rendererData && candidateOmRTV != rt0RTV) {
				for (std::size_t i = 1; i < std::size(rendererData->renderTargets); ++i) {
					if (candidateOmRTV == reinterpret_cast<ID3D11RenderTargetView*>(rendererData->renderTargets[i].rtView)) {
						isInternalIntermediateRT = true;
						break;
					}
				}
			}
			if (!isInternalIntermediateRT) {
				Microsoft::WRL::ComPtr<ID3D11Resource> omRes;
				candidateOmRTV->GetResource(omRes.ReleaseAndGetAddressOf());
				Microsoft::WRL::ComPtr<ID3D11Texture2D> omTex;
				if (omRes && SUCCEEDED(omRes.As(&omTex)) && omTex) {
					D3D11_TEXTURE2D_DESC omDesc{};
					omTex->GetDesc(&omDesc);
					const bool isColorFormat =
						(omDesc.Format != DXGI_FORMAT_R16G16_FLOAT &&
						 omDesc.Format != DXGI_FORMAT_R32G32_FLOAT &&
						 omDesc.Format != DXGI_FORMAT_R32_FLOAT &&
						 omDesc.Format != DXGI_FORMAT_R16_FLOAT &&
						 omDesc.Format != DXGI_FORMAT_R8_UNORM);
					if (isColorFormat &&
						omDesc.SampleDesc.Count == 1 &&
						omDesc.Width > 0 && omDesc.Height > 0 &&
						(expectedW == 0 || (omDesc.Width == expectedW && omDesc.Height == expectedH))) {
						targetRTV = candidateOmRTV;
					}
				}
			}
		}

		if (!targetRTV) {
			targetRTV = rt0RTV;
		}
		if (!targetRTV) {
			return;
		}

		D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
		targetRTV->GetDesc(&rtvDesc);

		Microsoft::WRL::ComPtr<ID3D11Resource> rtResource;
		targetRTV->GetResource(rtResource.ReleaseAndGetAddressOf());
		Microsoft::WRL::ComPtr<ID3D11Texture2D> rtTex;
		if (!rtResource || FAILED(rtResource.As(&rtTex)) || !rtTex) {
			return;
		}

		D3D11_TEXTURE2D_DESC rtTexDesc{};
		rtTex->GetDesc(&rtTexDesc);
		if (rtTexDesc.Width == 0 || rtTexDesc.Height == 0 || rtTexDesc.SampleDesc.Count > 1) {
			return;
		}

		UINT activeW = rtTexDesc.Width;
		UINT activeH = rtTexDesc.Height;
		{
			const auto extMods = HookManager::Get().CachedRenderMods();
			if (extMods.fallout4Upscaler && !extMods.enbLoaded && !extMods.communityShaders) {
				float rx = 1.0f;
				float ry = 1.0f;
				HookManager::GetLatchedWorldDynamicScale(rx, ry);
				if (rx >= 0.995f && ry >= 0.995f) {
					if (const auto* rtm = RE::BSGraphics::RenderTargetManager::GetSingleton()) {
						rx = rtm->GetDynamicWidthRatio();
						ry = rtm->GetDynamicHeightRatio();
					}
				}
				if (rx >= 0.25f && rx < 0.995f && ry >= 0.25f && ry < 0.995f) {
					activeW = std::clamp(
						static_cast<UINT>(std::lround(static_cast<float>(rtTexDesc.Width) * rx)),
						64u,
						rtTexDesc.Width);
					activeH = std::clamp(
						static_cast<UINT>(std::lround(static_cast<float>(rtTexDesc.Height) * ry)),
						64u,
						rtTexDesc.Height);
				}
			}
		}

		m_lastScreenWidth.store(activeW, std::memory_order_relaxed);
		m_lastScreenHeight.store(activeH, std::memory_order_relaxed);

		// Compute cropped bounding region around scopeCenterUV to minimize GPU memory copy bandwidth.
		// Expand source box for Legacy 2D offsets/rects, effective shader zoom < 1.0, positive distortion, or shrunk userLensRadiusScale.
		const float aspect = static_cast<float>(activeW) / static_cast<float>(activeH);
		float radiusUV = std::clamp(packet.shaderConstants.lensRadiusUV, 0.05f, 0.75f);
		float cx = std::clamp(packet.shaderConstants.scopeCenterUV.x, 0.0f, 1.0f);
		float cy = std::clamp(packet.shaderConstants.scopeCenterUV.y, 0.0f, 1.0f);
		if (packet.renderMode == ScopeRenderMode::kLegacy2DFullscreen) {
			cx = std::clamp(cx + packet.shaderConstants.scopeOffsetUV.x / std::max(aspect, 0.5f), 0.0f, 1.0f);
			cy = std::clamp(cy + packet.shaderConstants.scopeOffsetUV.y, 0.0f, 1.0f);
			radiusUV = std::max(radiusUV, std::max(packet.shaderConstants.scopeRectUV.z, packet.shaderConstants.scopeRectUV.w) * 0.5f);
		} else if (packet.renderMode == ScopeRenderMode::kWeaponCarrierMesh && packet.userLensRadiusScale < 1.0f) {
			radiusUV = std::clamp(radiusUV / std::max(packet.userLensRadiusScale, 0.25f), 0.05f, 0.90f);
		}
		m_lastRenderedCenterX.store(cx, std::memory_order_relaxed);
		m_lastRenderedCenterY.store(cy, std::memory_order_relaxed);
		m_lastRenderedRadiusUV.store(radiusUV, std::memory_order_relaxed);
		const float sampleExtentMult = (1.0f / std::min(std::max(packet.shaderConstants.zoom, 0.25f), 1.0f)) *
		                               (1.0f + std::max(0.0f, packet.shaderConstants.distortionStrength) * 0.75f);
		const float requiredRadiusY = radiusUV * sampleExtentMult;
		const float halfSpanY = std::min(0.95f, requiredRadiusY * 1.35f + 0.06f);
		const float halfSpanX = std::min(0.95f, (requiredRadiusY / std::max(aspect, 0.5f)) * 1.35f + 0.06f);

		const UINT minX = static_cast<UINT>(std::floor(std::clamp(cx - halfSpanX, 0.0f, 0.98f) * static_cast<float>(activeW))) & ~3u;
		const UINT minY = static_cast<UINT>(std::floor(std::clamp(cy - halfSpanY, 0.0f, 0.98f) * static_cast<float>(activeH))) & ~3u;
		const UINT maxX = std::min(activeW, (static_cast<UINT>(std::ceil(std::clamp(cx + halfSpanX, 0.02f, 1.0f) * static_cast<float>(activeW))) + 3u) & ~3u);
		const UINT maxY = std::min(activeH, (static_cast<UINT>(std::ceil(std::clamp(cy + halfSpanY, 0.02f, 1.0f) * static_cast<float>(activeH))) + 3u) & ~3u);

		// Use fixed-bucket dimensions (aligned to 64 px) so slight weapon sway never triggers texture reallocation.
		const UINT neededW = std::max(64u, ((maxX > minX ? maxX - minX : 64u) + 63u) & ~63u);
		const UINT neededH = std::max(64u, ((maxY > minY ? maxY - minY : 64u) + 63u) & ~63u);
		const UINT copyW = std::min(std::max(neededW, m_resources.GetSceneCopyWidth()), activeW);
		const UINT copyH = std::min(std::max(neededH, m_resources.GetSceneCopyHeight()), activeH);
		const UINT srcLeft = (minX + copyW <= activeW) ? minX : (activeW - copyW);
		const UINT srcTop = (minY + copyH <= activeH) ? minY : (activeH - copyH);

		const bool thermalRequested = (packet.shaderConstants.flags & kFlagEnableThermal) != 0u;
		const bool thermalNucFrozen = thermalRequested &&
		                              ((packet.shaderConstants.flags & kFlagThermalNucFrozen) != 0u) &&
		                              m_hasValidLatchedSceneCopy &&
		                              m_resources.GetSceneCopySRV() != nullptr;

		UINT finalSrcLeft = srcLeft;
		UINT finalSrcTop = srcTop;
		UINT finalCopyW = copyW;
		UINT finalCopyH = copyH;

		// Unbind RTV/DSV prior to resource copies to avoid D3D11 read/write hazard warnings
		context->OMSetRenderTargets(0, nullptr, nullptr);

		if (thermalRequested && !m_thermalDepthSealedThisFrame && !thermalNucFrozen) {
			SealThermalDepth(context, nullptr);
		}

		if (thermalNucFrozen) {
			finalSrcLeft = m_latchedSceneCopySrcLeft;
			finalSrcTop = m_latchedSceneCopySrcTop;
			finalCopyW = m_latchedSceneCopyW;
			finalCopyH = m_latchedSceneCopyH;
		} else {
			if (!m_resources.EnsureSceneCopyTarget(device, copyW, copyH, rtTexDesc.Format, rtvDesc.Format)) {
				return;
			}
			D3D11_BOX srcBox{};
			srcBox.left = srcLeft;
			srcBox.top = srcTop;
			srcBox.front = 0;
			srcBox.right = srcLeft + copyW;
			srcBox.bottom = srcTop + copyH;
			srcBox.back = 1;

			context->CopySubresourceRegion(
				m_resources.GetSceneCopyTexture(),
				0,
				0,
				0,
				0,
				rtTex.Get(),
				0,
				&srcBox);

			m_latchedSceneCopySrcLeft = srcLeft;
			m_latchedSceneCopySrcTop = srcTop;
			m_latchedSceneCopyW = copyW;
			m_latchedSceneCopyH = copyH;
			m_hasValidLatchedSceneCopy = true;
		}

		// Finalize resolution, reticle sRGB metadata, & cropped-region UV mapping in constant buffer
		ID3D11ShaderResourceView* reticleSRV = m_resources.GetOrLoadReticleSRV(device, context, packet.reticlePath);
		bool reticleIsSrgb = false;
		if (reticleSRV) {
			D3D11_SHADER_RESOURCE_VIEW_DESC retSrvDesc{};
			reticleSRV->GetDesc(&retSrvDesc);
			switch (retSrvDesc.Format) {
			case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
			case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
			case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
			case DXGI_FORMAT_BC1_UNORM_SRGB:
			case DXGI_FORMAT_BC2_UNORM_SRGB:
			case DXGI_FORMAT_BC3_UNORM_SRGB:
			case DXGI_FORMAT_BC7_UNORM_SRGB:
				reticleIsSrgb = true;
				break;
			default:
				break;
			}
		}

		ScopeFrameCB cb = packet.shaderConstants;
		const DXGI_FORMAT effectiveRtvFmt = (rtvDesc.Format != DXGI_FORMAT_UNKNOWN) ? rtvDesc.Format : rtTexDesc.Format;
		const bool isTrueHdrFloatRT =
			(effectiveRtvFmt == DXGI_FORMAT_R16G16B16A16_FLOAT ||
			 effectiveRtvFmt == DXGI_FORMAT_R32G32B32A32_FLOAT ||
			 effectiveRtvFmt == DXGI_FORMAT_R11G11B10_FLOAT);
		const bool isSrgbRTV =
			(effectiveRtvFmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
			 effectiveRtvFmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
		const bool isLinearOutputRT = isTrueHdrFloatRT || isSrgbRTV;
		if (isLinearOutputRT) {
			cb.flags |= kFlagHdrLinearOutput;
		} else {
			cb.flags &= ~kFlagHdrLinearOutput;
		}
		if (reticleIsSrgb) {
			cb.flags |= kFlagReticleTextureIsSrgb;
		} else {
			cb.flags &= ~kFlagReticleTextureIsSrgb;
		}
		m_lastDrawLinearHDR.store(isTrueHdrFloatRT, std::memory_order_relaxed);
		cb.screenSize = { static_cast<float>(activeW), static_cast<float>(activeH) };
		cb.invScreenSize = { 1.0f / cb.screenSize.x, 1.0f / cb.screenSize.y };
		cb.aspectRatio = aspect;
		cb.regionOriginUV = {
			static_cast<float>(finalSrcLeft) * cb.invScreenSize.x,
			static_cast<float>(finalSrcTop) * cb.invScreenSize.y
		};
		cb.regionInvExtentUV = {
			static_cast<float>(activeW) / static_cast<float>(std::max(finalCopyW, 1u)),
			static_cast<float>(activeH) / static_cast<float>(std::max(finalCopyH, 1u))
		};

		ID3D11ShaderResourceView* thermalActorDepthSrv = nullptr;
		ID3D11ShaderResourceView* thermalActorStencilSrv = nullptr;
		ID3D11ShaderResourceView* thermalWorldDepthSrv = nullptr;
		if (thermalRequested && m_hasValidLatchedThermalWorld && m_resources.GetThermalWorldDepthSRV()) {
			cb.flags |= kFlagThermalHasWorldDepth;
			thermalWorldDepthSrv = m_resources.GetThermalWorldDepthSRV();
			if (m_hasValidLatchedThermalActors &&
				m_resources.GetThermalActorDepthSRV() &&
				m_resources.GetThermalActorStencilSRV()) {
				cb.flags |= kFlagThermalHasActors;
				thermalActorDepthSrv = m_resources.GetThermalActorDepthSRV();
				thermalActorStencilSrv = m_resources.GetThermalActorStencilSRV();
			}
			if (m_resources.ThermalSupportsGather()) {
				cb.flags |= kFlagThermalCanGather;
			}
			cb.thermalViewport = {
				m_latchedWorldViewport.TopLeftX,
				m_latchedWorldViewport.TopLeftY,
				m_latchedWorldViewport.Width,
				m_latchedWorldViewport.Height
			};
			float jitterU = 0.0f;
			float jitterV = 0.0f;
			float projA = 1.0005f;
			float projB = -14.0f;
			Compat::QueryWorldDepthAndJitterUV(
				m_latchedWorldViewport.Width,
				m_latchedWorldViewport.Height,
				jitterU,
				jitterV,
				projA,
				projB);
			const float vpSpan = std::max(m_latchedWorldViewport.MaxDepth - m_latchedWorldViewport.MinDepth, 1e-4f);
			cb.thermalDepthParams = { projA, projB, m_latchedWorldViewport.MinDepth, 1.0f / vpSpan };
			cb.thermalJitterUV = { jitterU, jitterV };
		}

		if (m_resetHistory.exchange(false, std::memory_order_relaxed)) m_history.size = 0;
		PrepareTemporalRegion(context, cb, packet.opticGeneration, effectiveRtvFmt, finalSrcLeft, finalSrcTop, radiusUV);
		PrepareReconstruction(cb);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(context->Map(m_resources.GetFrameConstantBuffer(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
			m_history.size = 0;
			return;
		}
		std::memcpy(mapped.pData, &cb, sizeof(ScopeFrameCB));
		context->Unmap(m_resources.GetFrameConstantBuffer(), 0);

		// Common output & PS bindings

		D3D11_VIEWPORT fullVp{};
		fullVp.TopLeftX = 0.0f;
		fullVp.TopLeftY = 0.0f;
		fullVp.Width = cb.screenSize.x;
		fullVp.Height = cb.screenSize.y;
		fullVp.MinDepth = 0.0f;
		fullVp.MaxDepth = 1.0f;
		context->RSSetState(m_resources.GetNoCullRasterState());

		context->OMSetDepthStencilState(m_resources.GetDisabledDepthState(), 0);

		ID3D11Buffer* frameCB = m_resources.GetFrameConstantBuffer();
		context->PSSetConstantBuffers(5, 1, &frameCB);

		ID3D11SamplerState* samplers[2] = {
			m_resources.GetSceneSampler(),
			m_resources.GetReticleSampler()
		};
		context->PSSetSamplers(0, 2, samplers);

		ID3D11ShaderResourceView* srvs[5] = {
			m_resources.GetSceneCopySRV(),
			reticleSRV,
			thermalActorDepthSrv,
			thermalActorStencilSrv,
			thermalWorldDepthSrv
		};
		context->PSSetShaderResources(4, 5, srvs);

		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

		s_isSelfDraw = true;
		if (cb.temporalRegion.z > 0.0f) {
			DrawTemporalRegion(context, cb);
			if (cb.reconstruction.w > 0) DrawReconstruction(context, cb);
		}
		context->OMSetRenderTargets(1, &targetRTV, nullptr);
		context->RSSetViewports(1, &fullVp);
		context->OMSetBlendState(m_resources.GetAlphaBlendState(), nullptr, 0xFFFFFFFFu);

		bool didDraw = false;
		if (packet.renderMode == ScopeRenderMode::kWeaponCarrierMesh) {
			if (m_hasCapturedCarrierThisFrame.load(std::memory_order_acquire) &&
				m_capturedFromColorPass &&
				m_capturedVS && m_capturedInputLayout && m_capturedVBs[0] && m_capturedIB) {
				ID3D11ClassInstance* rawClasses[8]{};
				for (UINT i = 0; i < m_capturedVSClassCount && i < 8; ++i) {
					rawClasses[i] = m_capturedVSClasses[i].Get();
				}
				context->VSSetShader(m_capturedVS.Get(), rawClasses, m_capturedVSClassCount);
				ID3D11PixelShader* carrierPS = ((cb.flags & kFlagUseLocalUvMask) != 0u)
					? m_resources.GetCarrierUvMaskPS()
					: m_resources.GetCarrierPS();
				context->PSSetShader(carrierPS, nullptr, 0);

				ID3D11Buffer* replayCBs[ScopeResources::kCapturedVSCBCount]{};
				for (std::size_t i = 0; i < ScopeResources::kCapturedVSCBCount; ++i) {
					if (m_capturedVSCBValid[i]) {
						replayCBs[i] = m_resources.GetCapturedVSConstantBuffer(i);
					}
				}
				context->VSSetConstantBuffers(0, static_cast<UINT>(ScopeResources::kCapturedVSCBCount), replayCBs);

				context->IASetInputLayout(m_capturedInputLayout.Get());
				ID3D11Buffer* vbs[2] = { m_capturedVBs[0].Get(), m_capturedVBs[1].Get() };
				context->IASetVertexBuffers(0, 2, vbs, m_capturedVBStrides.data(), m_capturedVBOffsets.data());
				context->IASetIndexBuffer(m_capturedIB.Get(), m_capturedIBFormat, m_capturedIBOffset);
				context->DrawIndexed(m_capturedIndexCount, m_capturedStartIndex, m_capturedBaseVertex);
				didDraw = true;
			}
		} else if (packet.renderMode == ScopeRenderMode::kBuiltinHollowEyepiece) {
			if (m_resources.EnsureBuiltinEyepieceMesh(
					device,
					packet.builtinInnerRadius,
					packet.builtinOuterRadius,
					packet.builtinTubeDepth,
					packet.builtinIsRectangular,
					packet.builtinInnerHeight)) {
				context->VSSetShader(m_resources.GetBuiltinLensVS(), nullptr, 0);
				context->VSSetConstantBuffers(5, 1, &frameCB);
				context->PSSetShader(m_resources.GetUnifiedLensPS(), nullptr, 0);
				context->IASetInputLayout(m_resources.GetBuiltinLensLayout());

				ID3D11Buffer* vb = m_resources.GetBuiltinEyepieceVB();
				const UINT stride = sizeof(BuiltinLensVertex);
				const UINT offset = 0;
				context->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
				context->IASetIndexBuffer(m_resources.GetBuiltinEyepieceIB(), DXGI_FORMAT_R16_UINT, 0);

				// Housing Ring indices live at [0 . ringCount) and Y=0 Circular Lens Disc at [ringCount . ringCount+lensCount),
				// so a single DrawIndexed draws the ring first and the Y=0 lens disc on top of the Y>0 inner bore.
				if (packet.builtinShowHousingRing) {
					const UINT totalIndices = m_resources.GetBuiltinRingIndexCount() + m_resources.GetBuiltinLensIndexCount();
					context->DrawIndexed(totalIndices, 0, 0);
				} else {
					context->DrawIndexed(m_resources.GetBuiltinLensIndexCount(), m_resources.GetBuiltinLensIndexOffset(), 0);
				}
				didDraw = true;
			}
		} else if (packet.renderMode == ScopeRenderMode::kLegacy2DFullscreen) {
			context->VSSetShader(m_resources.GetFullscreenVS(), nullptr, 0);
			context->PSSetShader(m_resources.GetLegacy2DPS(), nullptr, 0);
			context->IASetInputLayout(nullptr);
			context->Draw(3, 0);
			didDraw = true;
		}
		s_isSelfDraw = false;

		ID3D11ShaderResourceView* nullSrvs[6]{};
		context->PSSetShaderResources(4, 6, nullSrvs);
		if (!didDraw) m_history.size = 0;

		if (didDraw) {
			m_renderedThisFrame.store(true, std::memory_order_release);
			m_totalScopeRenders.fetch_add(1, std::memory_order_relaxed);
			static bool s_loggedFirstDraw = false;
			static std::uint32_t s_transitionLogs = 0;
			static DXGI_FORMAT s_lastLoggedTexFmt = DXGI_FORMAT_UNKNOWN;
			static DXGI_FORMAT s_lastLoggedRtvFmt = DXGI_FORMAT_UNKNOWN;
			static bool s_lastLoggedLinearHdr = false;
			static bool s_lastLoggedPreResolve = false;
			if (!s_loggedFirstDraw) {
				s_loggedFirstDraw = true;
				s_lastLoggedTexFmt = rtTexDesc.Format;
				s_lastLoggedRtvFmt = rtvDesc.Format;
				s_lastLoggedLinearHdr = isTrueHdrFloatRT;
				s_lastLoggedPreResolve = allowInternalColorRT;
				logger::info("ScopeRenderer first Pre-UI draw: {}x{} texFmt={} rtvFmt={} linearHDR={} preResolve={}",
					rtTexDesc.Width, rtTexDesc.Height,
					static_cast<int>(rtTexDesc.Format), static_cast<int>(rtvDesc.Format),
					isTrueHdrFloatRT, allowInternalColorRT);
			} else if (s_transitionLogs < 4u &&
				(rtTexDesc.Format != s_lastLoggedTexFmt ||
				 rtvDesc.Format != s_lastLoggedRtvFmt ||
				 isTrueHdrFloatRT != s_lastLoggedLinearHdr ||
				 allowInternalColorRT != s_lastLoggedPreResolve)) {
				++s_transitionLogs;
				s_lastLoggedTexFmt = rtTexDesc.Format;
				s_lastLoggedRtvFmt = rtvDesc.Format;
				s_lastLoggedLinearHdr = isTrueHdrFloatRT;
				s_lastLoggedPreResolve = allowInternalColorRT;
				logger::info("ScopeRenderer Pre-UI target transition #{}: {}x{} texFmt={} rtvFmt={} linearHDR={} preResolve={}",
					s_transitionLogs,
					rtTexDesc.Width, rtTexDesc.Height,
					static_cast<int>(rtTexDesc.Format), static_cast<int>(rtvDesc.Format),
					isTrueHdrFloatRT, allowInternalColorRT);
			}
		}
	}
}
