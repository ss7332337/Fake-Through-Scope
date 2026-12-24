#pragma once

#include "compat/EngineCompat.h"
#include "foundation/SubmeshCullMath.h"
#include "rendering/ScopeResources.h"
#include "rendering/ScopeShaderTypes.h"

#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace FTS::Gameplay
{
	struct ThermalDrawSnapshot;
}

namespace FTS::Rendering
{
	enum class DrawCaptureMode : std::uint8_t
	{
		kNone = 0,
		kDirectHardwareBinding = 1, // Exact O(1) VB/IB pointer + sub-allocation offset match
		kLegacyTextureSignature = 2 // Optimized 0.10.3 backward-compat (IndexCount==24, Stride==20, 2048x2048 BC2)
	};

	struct ScopeFramePacket
	{
		bool active{ false };
		ScopeRenderMode renderMode{ ScopeRenderMode::kDisabled };
		DrawCaptureMode captureMode{ DrawCaptureMode::kNone };
		Compat::TriShapeHardwareBinding carrierBinding{};

		ScopeFrameCB shaderConstants{};
		std::uint64_t opticGeneration{};
		std::string reticlePath;

		// Procedural 3D flat lens disc/rect + optional 3D hollow eyepiece housing ring/frame dimensions (local weapon units)
		bool builtinShowHousingRing{ true };
		bool builtinIsRectangular{ false };
		float builtinInnerRadius{ 1.70f };
		float builtinInnerHeight{ 0.0f };
		float builtinOuterRadius{ 2.15f };
		float builtinTubeDepth{ 2.20f };

		// Live node references & optical inputs for exact Render-Thread latching against DrawWorld::sp1stPersonCamera
		// right inside the 1st-person weapon pass (post-Move1stPersonToOrigin, eliminating any camera/skeleton phase lag).
		RE::NiPointer<RE::NiAVObject> liveBuiltinAttachNode;
		RE::NiPointer<RE::NiAVObject> liveAnchorNode;
		std::array<float, 3> builtinLocalOffset{ 0.0f, 0.0f, 0.0f };
		std::array<float, 3> builtinLocalRotation{ 0.0f, 0.0f, 0.0f };
		float targetMagnification{ 1.0f };
		float tanHalfWorldH{ 0.7002f };
		float userLensRadiusScale{ 1.0f };
	};

	struct SubmeshFilterRequest
	{
		std::string nodePath;
		Compat::TriShapeHardwareBinding binding{};
		Microsoft::WRL::ComPtr<ID3D11Buffer> vbKeepAlive;
		Microsoft::WRL::ComPtr<ID3D11Buffer> ibKeepAlive;
		Foundation::BoreCylinderParams bore{};
		std::vector<std::uint32_t> hiddenIslands;
		std::vector<std::uint32_t> hiddenTriangles;
		std::vector<std::uint32_t> protectedTriangles;
		std::vector<std::uint32_t> hoverBlinkTriangles;
		std::int32_t hoverBlinkIslandId{ -1 };
		bool hoverBlinkInvertPhase{ false };
		bool applyInDrawPass{ false };
	};

	struct SubmeshInspectSnapshot
	{
		std::string nodePath;
		std::uint32_t totalTriangles{ 0 };
		std::uint32_t culledTriangles{ 0 };
		std::vector<Foundation::SubmeshIslandInfo> islands;
	};

	struct DecodedPreviewMeshData
	{
		std::vector<Foundation::Vec3> positions;
		std::vector<std::uint32_t> indices;
		std::vector<std::uint32_t> triangleToIslandId;
		std::vector<Foundation::SubmeshIslandInfo> baseIslands;
	};

	class ScopeRenderer
	{
	public:
		static ScopeRenderer& Get() noexcept;

		void PublishFramePacket(const ScopeFramePacket& packet);
		void ClearFramePacket() noexcept;

		void PublishThermalSnapshot(
			std::shared_ptr<const Gameplay::ThermalDrawSnapshot> snapshot,
			bool nucShutterFrozen) noexcept;
		void ClearThermalSnapshot() noexcept;

		// Publish triangle-level sub-mesh culling rules (pre-warms staging readback in hipfire; activates O(1) filtered IB swap in ADS).
		void PublishSubmeshFilterRequests(ID3D11Device* device, const std::vector<SubmeshFilterRequest>& requests);
		void ClearSubmeshFilters() noexcept;
		void SyncSubmeshFiltersOnRenderThread(ID3D11Device* device, ID3D11DeviceContext* context);
		[[nodiscard]] std::vector<SubmeshInspectSnapshot> GetSubmeshInspectSnapshots() const;

		// Synchronously reads back (on first encounter via GPU staging) or retrieves cached CPU mesh geometry & connected islands on the Render Thread.
		bool GetOrDecodePreviewMeshOnRenderThread(
			ID3D11Device* device,
			ID3D11DeviceContext* context,
			const Compat::TriShapeHardwareBinding& binding,
			const Foundation::Vec3& localOpticOrigin,
			const Foundation::Vec3& localOpticAxis,
			DecodedPreviewMeshData& outData);

		// Ultra-low-overhead inline check before entering OnDrawIndexed.
		[[nodiscard]] bool ShouldInterceptDrawIndexed() const noexcept
		{
			return (m_captureModeAtomic.load(std::memory_order_relaxed) != static_cast<std::uint8_t>(DrawCaptureMode::kNone) ||
			        m_submeshFilterCountAtomic.load(std::memory_order_relaxed) != 0u ||
			        NeedsCarrierPose()) &&
			       !s_isSelfDraw;
		}

		[[nodiscard]] bool ShouldInterceptThermalDraws() const noexcept
		{
			return m_thermalCaptureActiveAtomic.load(std::memory_order_relaxed) && !s_isSelfDraw;
		}

		[[nodiscard]] bool IsThermalDepthCaptureActive() const noexcept
		{
			return m_thermalCaptureActiveAtomic.load(std::memory_order_relaxed);
		}

		static const RE::BSRenderPass* SwapCurrentRenderPass(const RE::BSRenderPass* pass) noexcept
		{
			const auto* prev = s_currentRenderPass;
			s_currentRenderPass = pass;
			return prev;
		}

		static const void* SwapCurrentRendererShape(const void* shape) noexcept
		{
			const void* prev = s_currentRendererShape;
			s_currentRendererShape = shape;
			return prev;
		}

		[[nodiscard]] static bool HasActiveCommandRecords() noexcept
		{
			return s_currentCommandRecords != nullptr;
		}

		static char* const* SwapCurrentCommandRecords(char* const* records) noexcept
		{
			char* const* prev = s_currentCommandRecords;
			s_currentCommandRecords = records;
			return prev;
		}

		static std::uintptr_t SwapCurrentCommandStrideAddr(std::uintptr_t addr) noexcept
		{
			const std::uintptr_t prev = s_currentCommandStrideAddr;
			s_currentCommandStrideAddr = addr;
			return prev;
		}

		static void SetCurrentCommandStrideAddr(std::uintptr_t addr) noexcept
		{
			s_currentCommandStrideAddr = addr;
		}

		void OnPostWorldDrawIndexed(
			ID3D11DeviceContext* context,
			UINT indexCount,
			UINT startIndexLocation,
			INT baseVertexLocation,
			void (*origFn)(ID3D11DeviceContext*, UINT, UINT, INT));

		void OnPostWorldDrawIndexedInstanced(
			ID3D11DeviceContext* context,
			UINT indexCountPerInstance,
			UINT instanceCount,
			UINT startIndexLocation,
			INT baseVertexLocation,
			UINT startInstanceLocation,
			void (*origFn)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT));

		void OnBeforeClearDepthStencilView(
			ID3D11DeviceContext* context,
			ID3D11DepthStencilView* dsv);

		[[nodiscard]] std::uint32_t GetThermalLastFrameDraws() const noexcept
		{
			return m_thermalLastFrameDraws.load(std::memory_order_relaxed);
		}

		// Returns true if the draw call was the target lens carrier and should be skipped in the main pass.
		bool OnDrawIndexed(
			ID3D11DeviceContext* context,
			UINT indexCount,
			UINT startIndexLocation,
			INT baseVertexLocation);

		void CaptureReconstructionInputs(ID3D11Device* device, ID3D11DeviceContext* context);
		// Invoked once per frame in Pre-UI stage (immediately after EndOfFrame RenderEffectRange, DrawWorld::Render_UI, or UI_ScreenSpace_RenderMenus fallback).
		void RenderScopePreUI(
			ID3D11Device* device,
			ID3D11DeviceContext* context,
			bool preferPrimaryRTV,
			bool allowInternalColorRT = false);

		void NotifyFramePresented() noexcept;
		void InvalidateTemporalHistory() noexcept { m_resetHistory.store(true, std::memory_order_relaxed); }
		void InvalidateReticleCache() { m_resources.InvalidateReticleCache(); }
		void ClearGeometryCaches() noexcept;
		void ResetResources() noexcept;

		[[nodiscard]] UINT GetLastRenderWidth() const noexcept { return m_lastScreenWidth.load(std::memory_order_relaxed); }
		[[nodiscard]] UINT GetLastRenderHeight() const noexcept { return m_lastScreenHeight.load(std::memory_order_relaxed); }
		[[nodiscard]] float GetLastRenderedCenterX() const noexcept { return m_lastRenderedCenterX.load(std::memory_order_relaxed); }
		[[nodiscard]] float GetLastRenderedCenterY() const noexcept { return m_lastRenderedCenterY.load(std::memory_order_relaxed); }
		[[nodiscard]] float GetLastRenderedRadiusUV() const noexcept { return m_lastRenderedRadiusUV.load(std::memory_order_relaxed); }
		[[nodiscard]] bool WasCarrierCapturedThisFrame() const noexcept { return m_hasCapturedCarrierThisFrame.load(std::memory_order_relaxed); }
		[[nodiscard]] bool WasLastDrawLinearHDR() const noexcept { return m_lastDrawLinearHDR.load(std::memory_order_relaxed); }

		[[nodiscard]] std::uint64_t GetTotalFramesPresented() const noexcept { return m_totalFramesPresented.load(std::memory_order_relaxed); }
		[[nodiscard]] std::uint64_t GetTotalScopeRenders() const noexcept { return m_totalScopeRenders.load(std::memory_order_relaxed); }
		[[nodiscard]] std::uint64_t GetTotalCarrierCaptures() const noexcept { return m_totalCarrierCaptures.load(std::memory_order_relaxed); }
		[[nodiscard]] ScopeRenderMode GetActiveRenderMode() const noexcept { return static_cast<ScopeRenderMode>(m_lastRenderMode.load(std::memory_order_relaxed)); }
		[[nodiscard]] DrawCaptureMode GetActiveCaptureMode() const noexcept { return static_cast<DrawCaptureMode>(m_captureModeAtomic.load(std::memory_order_relaxed)); }

	private:
		ScopeRenderer() = default;

		bool CaptureCarrierPipelineState(
			ID3D11DeviceContext* context,
			UINT indexCount,
			UINT startIndexLocation,
			INT baseVertexLocation);

		struct GeometryCacheKey
		{
			ID3D11Buffer* vb{ nullptr };
			ID3D11Buffer* ib{ nullptr };
			std::uint32_t vbOffset{ 0 };
			std::uint32_t vbStride{ 0 };
			std::uint32_t numVertices{ 0 };
			std::uint32_t ibOffset{ 0 };
			std::uint32_t indexCount{ 0 };
			bool operator==(const GeometryCacheKey&) const noexcept = default;

			static GeometryCacheKey FromBinding(const Compat::TriShapeHardwareBinding& b) noexcept
			{
				return {
					b.vertexBuffer,
					b.indexBuffer,
					b.vertexOffset,
					b.vertexStride,
					b.numVertices,
					b.indexOffset,
					b.indexCount
				};
			}
		};

		struct DecodedSubmeshGeometry
		{
			GeometryCacheKey key{};
			Microsoft::WRL::ComPtr<ID3D11Buffer> vbKeepAlive;
			Microsoft::WRL::ComPtr<ID3D11Buffer> ibKeepAlive;
			std::vector<Foundation::Vec3> positions;
			std::vector<std::uint32_t> indices;
			std::vector<std::uint32_t> triangleToIslandId;
			std::vector<Foundation::SubmeshIslandInfo> baseIslands;
		};

		struct CompiledSubmeshFilter
		{
			std::uint64_t specHash{ 0 };
			GeometryCacheKey key{};
			Microsoft::WRL::ComPtr<ID3D11Buffer> vbKeepAlive;
			Microsoft::WRL::ComPtr<ID3D11Buffer> ibKeepAlive;
			DXGI_FORMAT ibFormat{ DXGI_FORMAT_R16_UINT };
			Microsoft::WRL::ComPtr<ID3D11Buffer> filteredIB;
			std::vector<std::uint32_t> survivingTriPrefix;
			std::uint32_t totalTriangles{ 0 };
			std::uint32_t culledTriangles{ 0 };
		};

		ID3D11Buffer* EnsureStagingReadbackBuffer(ID3D11Device* device, UINT byteWidth);
		const DecodedSubmeshGeometry* FindDecodedGeometryLocked(const GeometryCacheKey& key) const noexcept;
		const DecodedSubmeshGeometry* ReadbackAndDecodeGeometryOnRenderThread(
			ID3D11Device* device,
			ID3D11DeviceContext* context,
			const SubmeshFilterRequest& req);
		std::shared_ptr<const CompiledSubmeshFilter> FindOrCompileFilterLocked(
			ID3D11Device* device,
			const DecodedSubmeshGeometry& geom,
			const SubmeshFilterRequest& req);
		void RefreshInspectSnapshotsLocked(const std::vector<SubmeshFilterRequest>& requests);
		[[nodiscard]] bool NeedsCarrierPose() const noexcept
		{
			return GetActiveRenderMode() == ScopeRenderMode::kWeaponCarrierMesh &&
			       !m_carrierPoseLatched.load(std::memory_order_relaxed);
		}

		void SampleFirstPersonPoseLocked() noexcept;

		bool TryReplayThermalActorDraw(
			ID3D11DeviceContext* context,
			UINT indexCount,
			UINT startIndexLocation,
			INT baseVertexLocation,
			UINT instanceCount,
			const std::function<void()>& replayFn);
		void SealThermalDepth(
			ID3D11DeviceContext* context,
			ID3D11DepthStencilView* aboutToClear = nullptr);

		struct LatchedFirstPersonPose
		{
			bool valid{ false };
			ScopeRenderMode mode{ ScopeRenderMode::kDisabled };
			DirectX::XMFLOAT4X4 builtinWorldViewProj{};
			DirectX::XMFLOAT2 scopeCenterUV{ 0.5f, 0.5f };
			float lensRadiusUV{ 0.19f };
			float zoom{ 1.0f };
		};

		static inline thread_local bool s_isSelfDraw{ false };
		static inline thread_local const RE::BSRenderPass* s_currentRenderPass{ nullptr };
		static inline thread_local const void* s_currentRendererShape{ nullptr };
		static inline thread_local char* const* s_currentCommandRecords{ nullptr };
		static inline thread_local std::uintptr_t s_currentCommandStrideAddr{ 0 };

		std::atomic<bool> m_thermalCaptureActiveAtomic{ false };
		std::atomic<bool> m_thermalNucFrozenAtomic{ false };
		std::atomic<std::uint32_t> m_thermalLastFrameDraws{ 0 };
		mutable std::mutex m_thermalSnapMutex;
		std::shared_ptr<const Gameplay::ThermalDrawSnapshot> m_publishedThermalSnapshot;
		std::shared_ptr<const Gameplay::ThermalDrawSnapshot> m_renderThermalSnapshot;
		bool m_worldDepthObservedThisFrame{ false };
		bool m_thermalDepthSealedThisFrame{ false };
		bool m_hasValidLatchedThermalWorld{ false };
		bool m_hasValidLatchedThermalActors{ false };
		bool m_hasValidLatchedSceneCopy{ false };
		std::uint32_t m_thermalActorDrawsThisFrame{ 0 };
		D3D11_VIEWPORT m_latchedWorldViewport{ 0.0f, 0.0f, 1920.0f, 1080.0f, 0.0f, 1.0f };
		DXGI_FORMAT m_latchedWorldDsvFormat{ DXGI_FORMAT_UNKNOWN };
		UINT m_latchedWorldDsWidth{ 0 };
		UINT m_latchedWorldDsHeight{ 0 };
		UINT m_latchedSceneCopySrcLeft{ 0 };
		UINT m_latchedSceneCopySrcTop{ 0 };
		UINT m_latchedSceneCopyW{ 0 };
		UINT m_latchedSceneCopyH{ 0 };

		std::atomic<std::uint8_t> m_captureModeAtomic{ 0 };
		std::atomic<std::uint32_t> m_submeshFilterCountAtomic{ 0 };
		std::atomic<UINT> m_maxSubmeshIndexCountAtomic{ 0 };
		std::atomic<std::uint8_t> m_lastRenderMode{ 0 };
		std::atomic<UINT> m_targetIndexCountAtomic{ 0 };
		std::atomic<bool> m_activeAtomic{ false };
		std::atomic<bool> m_carrierPoseLatched{ false };
		LatchedFirstPersonPose m_latchedPose{};
		std::atomic<bool> m_renderedThisFrame{ false };
		std::atomic<bool> m_hasCapturedCarrierThisFrame{ false };
		std::atomic<bool> m_lastDrawLinearHDR{ false };
		bool m_capturedFromColorPass{ false };
		std::atomic<UINT> m_lastScreenWidth{ 1920 };
		std::atomic<UINT> m_lastScreenHeight{ 1080 };
		std::atomic<float> m_lastRenderedCenterX{ 0.5f };
		std::atomic<float> m_lastRenderedCenterY{ 0.5f };
		std::atomic<float> m_lastRenderedRadiusUV{ 0.19f };
		std::atomic<std::uint64_t> m_totalFramesPresented{ 0 };
		std::atomic<std::uint64_t> m_totalScopeRenders{ 0 };
		std::atomic<std::uint64_t> m_totalCarrierCaptures{ 0 };

		std::mutex m_packetMutex;
		ScopeFramePacket m_latestPacket{};

		struct TemporalHistory
		{
			std::chrono::steady_clock::time_point time{};
			std::uint64_t frame{};
			std::uint64_t opticGeneration{};
			DirectX::XMFLOAT2 screenSize{};
			DXGI_FORMAT format{};
			UINT left{}, top{}, size{};
			UINT index{};
			float zoom{};
			RE::NiTransform camera{};
			bool preUpscale{};
			UINT age{};
		};
		std::atomic<bool> m_resetHistory{ false };
		TemporalHistory m_history{};
		struct ReconstructionState
		{
			std::uint64_t frame{};
			UINT left{}, top{}, phase{}, count{};
			bool pending{};
			bool eligible{};
		};
		ReconstructionState m_reconstruction{};
		void PrepareReconstruction(ScopeFrameCB& cb);
		void DrawReconstruction(ID3D11DeviceContext* context, const ScopeFrameCB& cb);
		void PrepareTemporalRegion(ID3D11DeviceContext* context, ScopeFrameCB& cb, std::uint64_t opticGeneration, DXGI_FORMAT format, UINT srcLeft, UINT srcTop, float radiusUV);
		void DrawTemporalRegion(ID3D11DeviceContext* context, const ScopeFrameCB& cb);
		ScopeResources m_resources;

		// Sub-mesh triangle culling cache & render-thread staging state
		mutable std::mutex m_submeshMutex;
		std::uint64_t m_lastPublishedSubmeshBatchHash{ 0 };
		std::vector<SubmeshFilterRequest> m_pendingSubmeshRequests;
		std::atomic<std::uint64_t> m_pendingSubmeshGen{ 0 };
		std::atomic<std::uint64_t> m_appliedSubmeshGen{ 0 };
		std::vector<DecodedSubmeshGeometry> m_decodedGeometryCache;
		std::vector<std::shared_ptr<const CompiledSubmeshFilter>> m_compiledIbCache;
		std::vector<SubmeshInspectSnapshot> m_submeshInspectSnapshots;
		Microsoft::WRL::ComPtr<ID3D11Buffer> m_stagingReadbackBuf;
		UINT m_stagingReadbackSize{ 0 };

		mutable std::shared_mutex m_activeSubmeshMutex;
		std::vector<std::shared_ptr<const CompiledSubmeshFilter>> m_activeSubmeshFilters;

		// Captured carrier draw state (render thread owned)
		Microsoft::WRL::ComPtr<ID3D11VertexShader> m_capturedVS;
		std::array<Microsoft::WRL::ComPtr<ID3D11ClassInstance>, 8> m_capturedVSClasses{};
		UINT m_capturedVSClassCount{ 0 };
		Microsoft::WRL::ComPtr<ID3D11InputLayout> m_capturedInputLayout;
		std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, 2> m_capturedVBs{};
		std::array<UINT, 2> m_capturedVBStrides{};
		std::array<UINT, 2> m_capturedVBOffsets{};
		Microsoft::WRL::ComPtr<ID3D11Buffer> m_capturedIB;
		DXGI_FORMAT m_capturedIBFormat{ DXGI_FORMAT_R16_UINT };
		UINT m_capturedIBOffset{ 0 };
		std::array<bool, ScopeResources::kCapturedVSCBCount> m_capturedVSCBValid{};
		UINT m_capturedIndexCount{ 0 };
		UINT m_capturedStartIndex{ 0 };
		INT m_capturedBaseVertex{ 0 };
	};
}
