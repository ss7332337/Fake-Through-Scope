#pragma once

#include "foundation/RayPickMath.h"
#include "foundation/ScopeConfig.h"
#include "foundation/SubmeshCullMath.h"
#include "gameplay/WeaponStateTracker.h"

#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace FTS::UI
{
	enum class PreviewClickActionMode : std::uint8_t
	{
		kToggleIslandCull = 0,    // Left-click toggles connected sub-mesh island in SubmeshCullRule::hiddenIslands
		kToggleWholeMesh = 1,     // Left-click toggles entire BSTriShape in MeshRuleSettings::hideNodePaths
		kSnapEyepieceLens = 2,    // Left-click snaps BuiltinEyepieceSettings localOffset & innerRadius to clicked part
		kSmartFaceFlood = 3,      // Left-click floods coplanar/crease-bounded face region (ideal for monolithic welded caps)
		kToggleTriangleBrush = 4, // Left-click or drag-paint toggles individual triangles or 3D spherical brush
		kSmartBorePunch = 5       // Left-click measures exact ocular center/radius/depth via 3D geometry & punches bore
	};

	class Scope3DPreviewWidget
	{
	public:
		Scope3DPreviewWidget() = default;

		void ResetResources() noexcept;

		// Renders the interactive 3D scope/weapon viewport inside its own dockable ImGui window.
		// Must be called on the D3D11 Present/ImGui render thread.
		// Returns true if `ioChannel` was modified by a 3D click or undo action.
		bool DrawWidget(
			ID3D11Device* device,
			ID3D11DeviceContext* context,
			const std::string& weaponKey,
			std::size_t channelIndex,
			std::uint64_t meshCacheGeneration,
			const std::vector<Gameplay::CandidateMeshEntry>& candidateMeshes,
			const Gameplay::WeaponPreviewSpaceSnapshot& previewSpace,
			Foundation::OpticChannelView ioChannel,
			std::string_view externalHoveredMeshPath,
			std::string& ioHoveredMeshPath,
			std::string& ioHoveredIslandNodePath,
			std::int32_t& ioHoveredIslandId,
			std::string& ioSelectedInspectSubmeshPath);

		void SetClickMode(PreviewClickActionMode mode) noexcept { m_clickMode = mode; }
		[[nodiscard]] PreviewClickActionMode GetClickMode() const noexcept { return m_clickMode; }

	private:
		struct PreviewVertex
		{
			float pos[3]{};
			float normal[3]{};
			float color[4]{};
		};

		struct alignas(16) PreviewCB
		{
			float viewProj[16]{};
			float eyePos[4]{};
			float keyLightDir[4]{};
			float shadingParams[4]{}; // x = unlit flag (1.0 for gizmo lines, 0.0 for lit triangles)
		};
		static_assert(sizeof(PreviewCB) == 112, "PreviewCB must be 112 bytes");
		static_assert(sizeof(PreviewCB) % 16 == 0, "PreviewCB must be 16-byte aligned");

		struct AssembledPreviewMesh
		{
			std::string relativePath;
			std::string shortName;
			bool isOpticSubtree{ false };
			Foundation::Fo4Transform weaponSpaceTransform{};
			std::vector<Foundation::Vec3> localPositions;
			std::vector<Foundation::Vec3> weaponSpacePositions;
			std::vector<std::uint32_t> indices;
			std::vector<std::uint32_t> triangleToIslandId;
			std::vector<Foundation::SubmeshIslandInfo> baseIslands;
			std::vector<std::uint8_t> triangleCulledFlags;
			Foundation::Vec3 boundCenter{};
			float boundRadius{ 0.0f };
			bool entireMeshHidden{ false };
		};

		struct UndoSnapshot
		{
			std::size_t channelIndex{ 0 };
			Foundation::MeshRuleSettings meshRules{};
		};

		bool EnsurePipelineResources(ID3D11Device* device);
		bool EnsureRenderTargetSize(ID3D11Device* device, UINT width, UINT height);
		bool EnsureDynamicVertexBuffer(ID3D11Device* device, UINT requiredBytes);

		void SyncDecodedSceneMeshes(
			ID3D11Device* device,
			ID3D11DeviceContext* context,
			const std::string& weaponKey,
			std::uint64_t meshCacheGeneration,
			const std::vector<Gameplay::CandidateMeshEntry>& candidateMeshes);

		void FitCameraToActiveMeshes() noexcept;

		void EvaluateCullingAndBuildBatches(
			const Gameplay::WeaponPreviewSpaceSnapshot& previewSpace,
			Foundation::ConstOpticChannelView channel,
			std::int32_t hoveredMeshIdx,
			std::uint32_t hoveredIslandId,
			bool hasHoverHit,
			bool highlightWholeMesh,
			const std::vector<std::uint32_t>* hoveredTriangles = nullptr,
			const Foundation::SmartBoreEstimate* smartBorePreview = nullptr);

		void RenderOffscreen3DPass(
			ID3D11Device* device,
			ID3D11DeviceContext* context);

		bool HandleLeftClickHit(
			const Foundation::RayPickHit3D& hit,
			std::size_t channelIndex,
			const Gameplay::WeaponPreviewSpaceSnapshot& previewSpace,
			Foundation::OpticChannelView ioChannel,
			std::string& ioSelectedInspectSubmeshPath,
			const std::vector<std::uint32_t>& selectedTriangles,
			const Foundation::SmartBoreEstimate& smartBoreEst,
			bool pushUndoSnapshot,
			bool forceActionRestore,
			bool hasForcedAction);

		// D3D11 cached resources (allocated once or on quantized resize; never per-frame)
		Microsoft::WRL::ComPtr<ID3D11Texture2D> m_colorTex;
		Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_colorRTV;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_colorSRV;
		Microsoft::WRL::ComPtr<ID3D11Texture2D> m_depthTex;
		Microsoft::WRL::ComPtr<ID3D11DepthStencilView> m_depthDSV;
		UINT m_rtWidth{ 0 };
		UINT m_rtHeight{ 0 };

		Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
		Microsoft::WRL::ComPtr<ID3D11PixelShader> m_ps;
		Microsoft::WRL::ComPtr<ID3D11InputLayout> m_inputLayout;
		Microsoft::WRL::ComPtr<ID3D11Buffer> m_constantBuffer;
		Microsoft::WRL::ComPtr<ID3D11Buffer> m_dynamicVB;
		UINT m_vbCapacityBytes{ 0 };

		Microsoft::WRL::ComPtr<ID3D11DepthStencilState> m_dsSolid;
		Microsoft::WRL::ComPtr<ID3D11DepthStencilState> m_dsGhost;
		Microsoft::WRL::ComPtr<ID3D11BlendState> m_blendOpaque;
		Microsoft::WRL::ComPtr<ID3D11BlendState> m_blendAlpha;
		Microsoft::WRL::ComPtr<ID3D11RasterizerState> m_rsTwoSided;

		// Decoded scene cache (rebuilt only when weapon or scope filter changes)
		std::string m_loadedWeaponKey;
		std::uint64_t m_loadedMeshGen{ 0 };
		bool m_loadedOpticOnlyFilter{ true };
		std::vector<AssembledPreviewMesh> m_meshes;
		Foundation::Vec3 m_sceneCenter{};
		float m_sceneRadius{ 8.0f };

		// Vertex batches for current frame / state
		std::vector<PreviewVertex> m_solidTriVerts;
		std::vector<PreviewVertex> m_ghostTriVerts;
		std::vector<PreviewVertex> m_gizmoLineVerts;

		// UI & camera state
		Foundation::OrbitCameraParams m_camera{};
		PreviewClickActionMode m_clickMode{ PreviewClickActionMode::kSmartFaceFlood };
		bool m_onlyOpticSubtree{ true };
		bool m_colorByIsland{ true };
		bool m_showCulledGhosts{ true };
		bool m_showOpticConeGizmo{ true };

		// Triangle / Face-Flood / Smart-Bore tool parameters & hover cache
		float m_faceFloodCreaseDeg{ 35.0f };
		float m_brushRadius{ 0.0f }; // 0.0 = single triangle pick; > 0.0 = 3D sphere brush
		bool m_brushFrontFacingOnly{ true };
		bool m_smartBoreSnapLens{ true };
		bool m_brushStrokeActive{ false };
		bool m_brushStrokeRestore{ false };

		std::int32_t m_cachedFloodMeshIdx{ -1 };
		std::uint32_t m_cachedFloodSeedTri{ static_cast<std::uint32_t>(-1) };
		float m_cachedFloodCreaseDeg{ -1.0f };
		std::vector<std::uint32_t> m_cachedFloodTris;

		std::int32_t m_cachedBoreMeshIdx{ -1 };
		std::uint32_t m_cachedBoreSeedTri{ static_cast<std::uint32_t>(-1) };
		Foundation::SmartBoreEstimate m_cachedSmartBore{};

		std::string m_lastActionSummary;
		std::vector<UndoSnapshot> m_undoStack;
	};
}
