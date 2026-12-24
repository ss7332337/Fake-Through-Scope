#include "foundation/StringUtils.h"
#include "ui/Scope3DPreviewWidget.h"
#include "rendering/ScopeRenderer.h"
#include "rendering/ScopedRenderState.h"
#include "ui/LocalizationManager.h"

#include <d3dcompiler.h>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <numbers>

namespace FTS::UI
{
	namespace
	{
		const char* Loc(std::string_view key)
		{
			return LocalizationManager::Get().Tr(key);
		}

		constexpr const char* kPreviewVS = R"HLSL(
#pragma pack_matrix(row_major)
cbuffer PreviewCB : register(b0)
{
	float4x4 g_ViewProj;
	float4 g_EyePos;
	float4 g_KeyLightDir;
	float4 g_ShadingParams;
};

struct VSIn
{
	float3 pos    : POSITION;
	float3 normal : NORMAL;
	float4 color  : COLOR0;
};

struct VSOut
{
	float4 svPos    : SV_POSITION;
	float3 worldPos : TEXCOORD0;
	float3 normal   : TEXCOORD1;
	float4 color    : COLOR0;
};

VSOut main(VSIn input)
{
	VSOut o;
	o.svPos = mul(float4(input.pos, 1.0f), g_ViewProj);
	o.worldPos = input.pos;
	o.normal = input.normal;
	o.color = input.color;
	return o;
}
)HLSL";

		constexpr const char* kPreviewPS = R"HLSL(
#pragma pack_matrix(row_major)
cbuffer PreviewCB : register(b0)
{
	float4x4 g_ViewProj;
	float4 g_EyePos;
	float4 g_KeyLightDir;
	float4 g_ShadingParams;
};

struct VSOut
{
	float4 svPos    : SV_POSITION;
	float3 worldPos : TEXCOORD0;
	float3 normal   : TEXCOORD1;
	float4 color    : COLOR0;
};

float4 main(VSOut input) : SV_TARGET
{
	if (g_ShadingParams.x > 0.5f)
	{
		return input.color;
	}

	float3 N = normalize(length(input.normal) > 1e-5f ? input.normal : float3(0.0f, -1.0f, 0.0f));
	float3 V = normalize(g_EyePos.xyz - input.worldPos);
	if (dot(N, V) < 0.0f)
	{
		N = -N;
	}

	float3 L = normalize(g_KeyLightDir.xyz);
	float ndotv = saturate(dot(N, V));
	float ndotl = saturate(dot(N, L));
	float rim = pow(1.0f - ndotv, 2.2f) * 0.20f;
	float3 H = normalize(V + L);
	float spec = pow(saturate(dot(N, H)), 26.0f) * 0.16f;

	float3 lit = input.color.rgb * (0.26f + 0.38f * ndotv + 0.48f * ndotl) + rim + spec;
	return float4(saturate(lit), input.color.a);
}
)HLSL";

		constexpr std::array<std::array<float, 3>, 12> kIslandPalette = { {
			{ 0.62f, 0.68f, 0.76f }, // Steel Slate
			{ 0.74f, 0.63f, 0.48f }, // Coyote Bronze
			{ 0.54f, 0.72f, 0.62f }, // Tactical Sage
			{ 0.70f, 0.58f, 0.74f }, // Muted Amethyst
			{ 0.52f, 0.72f, 0.78f }, // Anodized Teal
			{ 0.77f, 0.68f, 0.54f }, // Desert Sand
			{ 0.60f, 0.64f, 0.80f }, // Cobalt Grey
			{ 0.76f, 0.57f, 0.55f }, // Oxide Terracotta
			{ 0.64f, 0.75f, 0.55f }, // Olive Moss
			{ 0.68f, 0.66f, 0.70f }, // Titanium Silver
			{ 0.56f, 0.69f, 0.80f }, // Cerulean Steel
			{ 0.75f, 0.63f, 0.65f }  // Warm Pewter
		} };
	}

	void Scope3DPreviewWidget::ResetResources() noexcept
	{
		m_colorSRV.Reset();
		m_colorRTV.Reset();
		m_colorTex.Reset();
		m_depthDSV.Reset();
		m_depthTex.Reset();
		m_rtWidth = 0;
		m_rtHeight = 0;

		m_vs.Reset();
		m_ps.Reset();
		m_inputLayout.Reset();
		m_constantBuffer.Reset();
		m_dynamicVB.Reset();
		m_vbCapacityBytes = 0;

		m_dsSolid.Reset();
		m_dsGhost.Reset();
		m_blendOpaque.Reset();
		m_blendAlpha.Reset();
		m_rsTwoSided.Reset();

		m_meshes.clear();
		m_loadedWeaponKey.clear();
		m_loadedMeshGen = 0;
	}

	bool Scope3DPreviewWidget::EnsurePipelineResources(ID3D11Device* device)
	{
		if (!device) {
			return false;
		}
		if (m_vs && m_ps && m_inputLayout && m_constantBuffer &&
			m_dsSolid && m_dsGhost && m_blendOpaque && m_blendAlpha && m_rsTwoSided) {
			return true;
		}

		Microsoft::WRL::ComPtr<ID3DBlob> vsBlob;
		Microsoft::WRL::ComPtr<ID3DBlob> psBlob;
		Microsoft::WRL::ComPtr<ID3DBlob> errBlob;

		if (FAILED(::D3DCompile(
				kPreviewVS,
				std::strlen(kPreviewVS),
				"FTSPreview3D_VS",
				nullptr,
				nullptr,
				"main",
				"vs_5_0",
				D3DCOMPILE_OPTIMIZATION_LEVEL3,
				0,
				vsBlob.ReleaseAndGetAddressOf(),
				errBlob.ReleaseAndGetAddressOf()))) {
			return false;
		}

		if (FAILED(::D3DCompile(
				kPreviewPS,
				std::strlen(kPreviewPS),
				"FTSPreview3D_PS",
				nullptr,
				nullptr,
				"main",
				"ps_5_0",
				D3DCOMPILE_OPTIMIZATION_LEVEL3,
				0,
				psBlob.ReleaseAndGetAddressOf(),
				errBlob.ReleaseAndGetAddressOf()))) {
			return false;
		}

		if (FAILED(device->CreateVertexShader(
				vsBlob->GetBufferPointer(),
				vsBlob->GetBufferSize(),
				nullptr,
				m_vs.ReleaseAndGetAddressOf()))) {
			return false;
		}
		if (FAILED(device->CreatePixelShader(
				psBlob->GetBufferPointer(),
				psBlob->GetBufferSize(),
				nullptr,
				m_ps.ReleaseAndGetAddressOf()))) {
			return false;
		}

		const D3D11_INPUT_ELEMENT_DESC layoutDesc[] = {
			{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 }
		};
		if (FAILED(device->CreateInputLayout(
				layoutDesc,
				static_cast<UINT>(std::size(layoutDesc)),
				vsBlob->GetBufferPointer(),
				vsBlob->GetBufferSize(),
				m_inputLayout.ReleaseAndGetAddressOf()))) {
			return false;
		}

		D3D11_BUFFER_DESC cbDesc{};
		cbDesc.ByteWidth = sizeof(PreviewCB);
		cbDesc.Usage = D3D11_USAGE_DYNAMIC;
		cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		if (FAILED(device->CreateBuffer(&cbDesc, nullptr, m_constantBuffer.ReleaseAndGetAddressOf()))) {
			return false;
		}

		D3D11_DEPTH_STENCIL_DESC dsDesc{};
		dsDesc.DepthEnable = TRUE;
		dsDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
		dsDesc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
		dsDesc.StencilEnable = FALSE;
		if (FAILED(device->CreateDepthStencilState(&dsDesc, m_dsSolid.ReleaseAndGetAddressOf()))) {
			return false;
		}

		dsDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		dsDesc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
		if (FAILED(device->CreateDepthStencilState(&dsDesc, m_dsGhost.ReleaseAndGetAddressOf()))) {
			return false;
		}

		D3D11_BLEND_DESC blendDesc{};
		auto& rt0 = blendDesc.RenderTarget[0];
		rt0.BlendEnable = FALSE;
		rt0.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		if (FAILED(device->CreateBlendState(&blendDesc, m_blendOpaque.ReleaseAndGetAddressOf()))) {
			return false;
		}

		rt0.BlendEnable = TRUE;
		rt0.SrcBlend = D3D11_BLEND_SRC_ALPHA;
		rt0.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
		rt0.BlendOp = D3D11_BLEND_OP_ADD;
		rt0.SrcBlendAlpha = D3D11_BLEND_ONE;
		rt0.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
		rt0.BlendOpAlpha = D3D11_BLEND_OP_ADD;
		if (FAILED(device->CreateBlendState(&blendDesc, m_blendAlpha.ReleaseAndGetAddressOf()))) {
			return false;
		}

		D3D11_RASTERIZER_DESC rsDesc{};
		rsDesc.FillMode = D3D11_FILL_SOLID;
		rsDesc.CullMode = D3D11_CULL_NONE;
		rsDesc.DepthClipEnable = TRUE;
		rsDesc.ScissorEnable = FALSE;
		rsDesc.AntialiasedLineEnable = TRUE;
		if (FAILED(device->CreateRasterizerState(&rsDesc, m_rsTwoSided.ReleaseAndGetAddressOf()))) {
			return false;
		}

		return true;
	}

	bool Scope3DPreviewWidget::EnsureRenderTargetSize(ID3D11Device* device, UINT width, UINT height)
	{
		if (!device) {
			return false;
		}
		// Quantize dimensions to multiples of 32 so resizing ImGui window smoothly never churns textures per-frame.
		const UINT qw = std::clamp((width + 31u) & ~31u, 256u, 1920u);
		const UINT qh = std::clamp((height + 31u) & ~31u, 192u, 1280u);
		if (m_colorTex && m_colorRTV && m_colorSRV && m_depthTex && m_depthDSV &&
			m_rtWidth == qw && m_rtHeight == qh) {
			return true;
		}

		m_colorSRV.Reset();
		m_colorRTV.Reset();
		m_colorTex.Reset();
		m_depthDSV.Reset();
		m_depthTex.Reset();

		D3D11_TEXTURE2D_DESC cDesc{};
		cDesc.Width = qw;
		cDesc.Height = qh;
		cDesc.MipLevels = 1;
		cDesc.ArraySize = 1;
		cDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		cDesc.SampleDesc.Count = 1;
		cDesc.Usage = D3D11_USAGE_DEFAULT;
		cDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
		if (FAILED(device->CreateTexture2D(&cDesc, nullptr, m_colorTex.ReleaseAndGetAddressOf()))) {
			return false;
		}
		if (FAILED(device->CreateRenderTargetView(m_colorTex.Get(), nullptr, m_colorRTV.ReleaseAndGetAddressOf()))) {
			return false;
		}
		if (FAILED(device->CreateShaderResourceView(m_colorTex.Get(), nullptr, m_colorSRV.ReleaseAndGetAddressOf()))) {
			return false;
		}

		D3D11_TEXTURE2D_DESC dDesc{};
		dDesc.Width = qw;
		dDesc.Height = qh;
		dDesc.MipLevels = 1;
		dDesc.ArraySize = 1;
		dDesc.Format = DXGI_FORMAT_D32_FLOAT;
		dDesc.SampleDesc.Count = 1;
		dDesc.Usage = D3D11_USAGE_DEFAULT;
		dDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
		if (FAILED(device->CreateTexture2D(&dDesc, nullptr, m_depthTex.ReleaseAndGetAddressOf()))) {
			return false;
		}
		if (FAILED(device->CreateDepthStencilView(m_depthTex.Get(), nullptr, m_depthDSV.ReleaseAndGetAddressOf()))) {
			return false;
		}

		m_rtWidth = qw;
		m_rtHeight = qh;
		return true;
	}

	bool Scope3DPreviewWidget::EnsureDynamicVertexBuffer(ID3D11Device* device, UINT requiredBytes)
	{
		if (!device || requiredBytes == 0) {
			return false;
		}
		if (m_dynamicVB && m_vbCapacityBytes >= requiredBytes) {
			return true;
		}

		const UINT allocBytes = std::max(65536u, requiredBytes + requiredBytes / 2u);
		m_dynamicVB.Reset();
		m_vbCapacityBytes = 0;

		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = allocBytes;
		desc.Usage = D3D11_USAGE_DYNAMIC;
		desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		if (FAILED(device->CreateBuffer(&desc, nullptr, m_dynamicVB.ReleaseAndGetAddressOf()))) {
			return false;
		}
		m_vbCapacityBytes = allocBytes;
		return true;
	}

	void Scope3DPreviewWidget::SyncDecodedSceneMeshes(
		ID3D11Device* device,
		ID3D11DeviceContext* context,
		const std::string& weaponKey,
		std::uint64_t meshCacheGeneration,
		const std::vector<Gameplay::CandidateMeshEntry>& candidateMeshes)
	{
		const bool weaponChanged = (weaponKey != m_loadedWeaponKey);
		if (!weaponChanged &&
			meshCacheGeneration == m_loadedMeshGen &&
			m_onlyOpticSubtree == m_loadedOpticOnlyFilter &&
			!m_meshes.empty()) {
			return;
		}

		if (weaponChanged) {
			m_undoStack.clear();
		}
		m_loadedWeaponKey = weaponKey;
		m_loadedMeshGen = meshCacheGeneration;
		m_loadedOpticOnlyFilter = m_onlyOpticSubtree;
		m_meshes.clear();
		m_cachedFloodMeshIdx = -1;
		m_cachedFloodSeedTri = static_cast<std::uint32_t>(-1);
		m_cachedFloodTris.clear();
		m_cachedBoreMeshIdx = -1;
		m_cachedBoreSeedTri = static_cast<std::uint32_t>(-1);
		m_cachedSmartBore = {};
		m_brushStrokeActive = false;

		auto isPrimaryScopeBranch = [](std::string_view path) noexcept {
			return Foundation::ContainsIgnoreCase(path, "P-Scope") ||
			       Foundation::ContainsIgnoreCase(path, "P-Optic") ||
			       Foundation::ContainsIgnoreCase(path, "ScopeNormal") ||
			       Foundation::ContainsIgnoreCase(path, "ScopeAiming");
		};

		bool hasPrimaryScopeBranch = false;
		bool hasAnyOpticSubtree = false;
		for (const auto& entry : candidateMeshes) {
			if (!entry.hardwareBinding.Valid()) {
				continue;
			}
			if (isPrimaryScopeBranch(entry.relativePath)) {
				hasPrimaryScopeBranch = true;
			}
			if (entry.isOpticSubtree) {
				hasAnyOpticSubtree = true;
			}
		}

		for (const auto& entry : candidateMeshes) {
			if (!entry.hardwareBinding.Valid() || entry.numTriangles == 0 || entry.numVertices == 0) {
				continue;
			}
			if (m_onlyOpticSubtree) {
				if (hasPrimaryScopeBranch) {
					if (!isPrimaryScopeBranch(entry.relativePath)) {
						continue;
					}
				} else if (hasAnyOpticSubtree && !entry.isOpticSubtree) {
					continue;
				}
			}

			Rendering::DecodedPreviewMeshData decoded{};
			if (!Rendering::ScopeRenderer::Get().GetOrDecodePreviewMeshOnRenderThread(
					device,
					context,
					entry.hardwareBinding,
					{ 0.0f, 0.0f, 0.0f },
					{ 0.0f, 1.0f, 0.0f },
					decoded)) {
				continue;
			}

			AssembledPreviewMesh mesh{};
			mesh.relativePath = entry.relativePath;
			mesh.shortName = entry.shortName;
			mesh.isOpticSubtree = entry.isOpticSubtree;
			mesh.weaponSpaceTransform = entry.weaponSpaceTransform;
			mesh.localPositions = std::move(decoded.positions);
			mesh.indices = std::move(decoded.indices);
			mesh.triangleToIslandId = std::move(decoded.triangleToIslandId);
			mesh.baseIslands = std::move(decoded.baseIslands);

			mesh.weaponSpacePositions.resize(mesh.localPositions.size());
			Foundation::Vec3 minPt{ 1.0e9f, 1.0e9f, 1.0e9f };
			Foundation::Vec3 maxPt{ -1.0e9f, -1.0e9f, -1.0e9f };
			for (std::size_t i = 0; i < mesh.localPositions.size(); ++i) {
				const auto wp = Foundation::TransformLocalPointToWorldFO4(
					mesh.weaponSpaceTransform,
					mesh.localPositions[i]);
				mesh.weaponSpacePositions[i] = wp;
				minPt.x = std::min(minPt.x, wp.x);
				minPt.y = std::min(minPt.y, wp.y);
				minPt.z = std::min(minPt.z, wp.z);
				maxPt.x = std::max(maxPt.x, wp.x);
				maxPt.y = std::max(maxPt.y, wp.y);
				maxPt.z = std::max(maxPt.z, wp.z);
			}
			mesh.boundCenter = (minPt + maxPt) * 0.5f;
			mesh.boundRadius = std::max(0.1f, Foundation::Length(maxPt - minPt) * 0.5f);
			m_meshes.push_back(std::move(mesh));
		}

		if (weaponChanged || m_camera.distance <= 0.5f) {
			FitCameraToActiveMeshes();
		} else {
			// Keep user orbit angles on filter toggle, just re-fit if target drifted far
			Foundation::Vec3 minS{ 1.0e9f, 1.0e9f, 1.0e9f };
			Foundation::Vec3 maxS{ -1.0e9f, -1.0e9f, -1.0e9f };
			for (const auto& m : m_meshes) {
				for (const auto& p : m.weaponSpacePositions) {
					minS.x = std::min(minS.x, p.x); minS.y = std::min(minS.y, p.y); minS.z = std::min(minS.z, p.z);
					maxS.x = std::max(maxS.x, p.x); maxS.y = std::max(maxS.y, p.y); maxS.z = std::max(maxS.z, p.z);
				}
			}
			if (!m_meshes.empty()) {
				m_sceneCenter = (minS + maxS) * 0.5f;
				m_sceneRadius = std::max(1.5f, Foundation::Length(maxS - minS) * 0.5f);
				m_camera.target = m_sceneCenter;
				m_camera.distance = std::clamp(m_sceneRadius * 2.35f, 2.0f, 180.0f);
			}
		}
	}

	void Scope3DPreviewWidget::FitCameraToActiveMeshes() noexcept
	{
		if (m_meshes.empty()) {
			m_sceneCenter = { 0.0f, 0.0f, 0.0f };
			m_sceneRadius = 8.0f;
			m_camera.target = m_sceneCenter;
			m_camera.distance = 18.0f;
			m_camera.yawRad = 0.68f;
			m_camera.pitchRad = 0.28f;
			return;
		}

		Foundation::Vec3 minS{ 1.0e9f, 1.0e9f, 1.0e9f };
		Foundation::Vec3 maxS{ -1.0e9f, -1.0e9f, -1.0e9f };
		for (const auto& m : m_meshes) {
			for (const auto& p : m.weaponSpacePositions) {
				minS.x = std::min(minS.x, p.x);
				minS.y = std::min(minS.y, p.y);
				minS.z = std::min(minS.z, p.z);
				maxS.x = std::max(maxS.x, p.x);
				maxS.y = std::max(maxS.y, p.y);
				maxS.z = std::max(maxS.z, p.z);
			}
		}
		m_sceneCenter = (minS + maxS) * 0.5f;
		m_sceneRadius = std::max(1.5f, Foundation::Length(maxS - minS) * 0.5f);
		m_camera.target = m_sceneCenter;
		m_camera.distance = std::clamp(m_sceneRadius * 2.35f, 2.0f, 180.0f);
		m_camera.yawRad = 0.68f;
		m_camera.pitchRad = 0.28f;
	}

	void Scope3DPreviewWidget::EvaluateCullingAndBuildBatches(
		const Gameplay::WeaponPreviewSpaceSnapshot& previewSpace,
		Foundation::ConstOpticChannelView channel,
		std::int32_t hoveredMeshIdx,
		std::uint32_t hoveredIslandId,
		bool hasHoverHit,
		bool highlightWholeMesh,
		const std::vector<std::uint32_t>* hoveredTriangles,
		const Foundation::SmartBoreEstimate* smartBorePreview)
	{
		m_solidTriVerts.clear();
		m_ghostTriVerts.clear();
		m_gizmoLineVerts.clear();

		const auto& mr = channel.meshRules;
		const auto& be = mr.builtinEyepiece;

		// Resolve built-in 3D lens origin, axis, and ADS eye origin in weapon-root space
		Foundation::Fo4Transform attachTf{};
		if (!be.attachNodePath.empty()) {
			if (const auto it = previewSpace.nodeTransforms.find(be.attachNodePath);
				it != previewSpace.nodeTransforms.end()) {
				attachTf = it->second;
			}
		}
		const Foundation::Vec3 lensCenterWeap = Foundation::TransformLocalPointToWorldFO4(
			attachTf,
			{ be.localOffset[0], be.localOffset[1], be.localOffset[2] });
		const auto sightBasisWeap = Foundation::ResolveWeaponSightBasisFO4(
			attachTf.rotate,
			previewSpace.camRightInWeaponSpace,
			previewSpace.camFwdInWeaponSpace,
			previewSpace.camUpInWeaponSpace,
			be.localRotation);

		Foundation::Vec3 adsEyeWeap = previewSpace.baseCameraOriginInWeaponSpace +
			previewSpace.camRightInWeaponSpace * channel.zoomData.offsetX +
			previewSpace.camFwdInWeaponSpace * channel.zoomData.offsetY +
			previewSpace.camUpInWeaponSpace * channel.zoomData.offsetZ;
		if (!previewSpace.valid) {
			adsEyeWeap = lensCenterWeap - sightBasisWeap.forward * 10.0f;
		}
		const float attachScale = std::max(std::abs(attachTf.scale), 0.01f);
		const float lensRadiusWeap = std::max(0.15f, be.innerRadius * attachScale);
		const float eyeDistWeap = std::max(3.0f, Foundation::Dot(lensCenterWeap - adsEyeWeap, sightBasisWeap.forward));
		const float coneTan = std::round(std::clamp((lensRadiusWeap * 0.96f) / eyeDistWeap, 0.0f, 0.36f) * 50.0f) * 0.02f;

		const bool useTriHighlight = (hoveredTriangles != nullptr && !hoveredTriangles->empty());

		for (std::size_t mIdx = 0; mIdx < m_meshes.size(); ++mIdx) {
			auto& mesh = m_meshes[mIdx];
			mesh.entireMeshHidden = std::find(mr.hideNodePaths.begin(), mr.hideNodePaths.end(), mesh.relativePath) != mr.hideNodePaths.end();

			const std::size_t numTris = mesh.indices.size() / 3u;
			mesh.triangleCulledFlags.assign(numTris, mesh.entireMeshHidden ? 1u : 0u);

			const auto ruleIt = std::find_if(
				mr.submeshCullRules.begin(),
				mr.submeshCullRules.end(),
				[&](const Foundation::SubmeshCullRule& r) { return r.enabled && r.nodePath == mesh.relativePath; });

			if (!mesh.entireMeshHidden && ruleIt != mr.submeshCullRules.end()) {
				Foundation::BoreCylinderParams bore{};
				bore.enabled = ruleIt->enableBoreCylinder;
				bore.axialBack = ruleIt->axialBack;
				bore.axialForward = ruleIt->axialForward;
				bore.rimNormalThreshold = ruleIt->rimNormalThreshold;

				if (ruleIt->syncWithBuiltinEyepiece && be.enabled) {
					const Foundation::Vec3 localOrig = Foundation::TransformWorldPointToLocalFO4(mesh.weaponSpaceTransform, lensCenterWeap);
					const Foundation::Vec3 localAhead = Foundation::TransformWorldPointToLocalFO4(
						mesh.weaponSpaceTransform,
						lensCenterWeap + sightBasisWeap.forward * 10.0f);
					bore.origin = localOrig;
					bore.axis = Foundation::Normalize(localAhead - localOrig);
					const float shapeScale = std::max(std::abs(mesh.weaponSpaceTransform.scale), 0.01f);
					bore.boreRadius = std::max(0.05f, (lensRadiusWeap / shapeScale) * ruleIt->boreRadiusScale);
					bore.coneTanHalfAngle = coneTan;
				} else {
					bore.origin = { ruleIt->localCenter[0], ruleIt->localCenter[1], ruleIt->localCenter[2] };
					bore.axis = Foundation::Normalize({ ruleIt->localAxis[0], ruleIt->localAxis[1], ruleIt->localAxis[2] });
					bore.boreRadius = std::max(0.05f, ruleIt->boreRadius);
				}

				const auto filtered = Foundation::FilterSubmeshTriangles(
					mesh.localPositions,
					mesh.indices,
					mesh.triangleToIslandId,
					bore,
					ruleIt->hiddenIslands,
					-1,
					false,
					ruleIt->hiddenTriangles,
					ruleIt->protectedTriangles);

				for (std::size_t t = 0; t < numTris; ++t) {
					const bool survived = (t + 1 < filtered.survivingTriPrefix.size()) &&
						(filtered.survivingTriPrefix[t + 1] > filtered.survivingTriPrefix[t]);
					mesh.triangleCulledFlags[t] = survived ? 0u : 1u;
				}
			}

			const bool isHoveredMesh = hasHoverHit && (static_cast<std::int32_t>(mIdx) == hoveredMeshIdx);

			std::vector<std::uint8_t> hoverTriMask;
			if (isHoveredMesh && useTriHighlight && !highlightWholeMesh) {
				hoverTriMask.assign(numTris, 0u);
				for (const std::uint32_t ht : *hoveredTriangles) {
					if (ht < numTris) {
						hoverTriMask[ht] = 1u;
					}
				}
			}

			for (std::size_t t = 0; t < numTris; ++t) {
				const std::uint32_t i0 = mesh.indices[t * 3u + 0];
				const std::uint32_t i1 = mesh.indices[t * 3u + 1];
				const std::uint32_t i2 = mesh.indices[t * 3u + 2];
				if (i0 >= mesh.weaponSpacePositions.size() ||
					i1 >= mesh.weaponSpacePositions.size() ||
					i2 >= mesh.weaponSpacePositions.size()) {
					continue;
				}

				const auto& p0 = mesh.weaponSpacePositions[i0];
				const auto& p1 = mesh.weaponSpacePositions[i1];
				const auto& p2 = mesh.weaponSpacePositions[i2];
				const auto n = Foundation::Normalize(Foundation::Cross(p1 - p0, p2 - p0));

				const std::uint32_t islId = (t < mesh.triangleToIslandId.size()) ? mesh.triangleToIslandId[t] : 0u;
				const bool isCulled = (mesh.triangleCulledFlags[t] != 0u);
				if (isCulled && !m_showCulledGhosts) {
					continue;
				}

				const bool isHighlighted = isHoveredMesh && (
					highlightWholeMesh ||
					(!hoverTriMask.empty() ? (hoverTriMask[t] != 0u) : (islId == hoveredIslandId)));

				std::array<float, 4> col{};
				if (isHighlighted) {
					col = isCulled
						? std::array<float, 4>{ 1.0f, 0.72f, 0.22f, 0.82f }  // Warm amber highlight on culled ghost
						: std::array<float, 4>{ 0.28f, 0.92f, 1.0f, 1.0f };  // Crisp cyan highlight on visible part
					// Draw wireframe outline around highlighted triangles in triangle/flood modes for visual feedback
					if (!hoverTriMask.empty() && m_gizmoLineVerts.size() < 24000u) {
						const std::array<float, 4> wireCol = isCulled
							? std::array<float, 4>{ 1.0f, 0.90f, 0.40f, 0.95f }
							: std::array<float, 4>{ 0.85f, 1.0f, 1.0f, 0.95f };
						auto addEdge = [&](const Foundation::Vec3& a, const Foundation::Vec3& b) {
							m_gizmoLineVerts.push_back({ { a.x, a.y, a.z }, { 0.0f, 0.0f, 1.0f }, { wireCol[0], wireCol[1], wireCol[2], wireCol[3] } });
							m_gizmoLineVerts.push_back({ { b.x, b.y, b.z }, { 0.0f, 0.0f, 1.0f }, { wireCol[0], wireCol[1], wireCol[2], wireCol[3] } });
						};
						addEdge(p0, p1);
						addEdge(p1, p2);
						addEdge(p2, p0);
					}
				} else if (isCulled) {
					col = { 0.92f, 0.24f, 0.24f, 0.24f }; // Translucent crimson X-ray ghost
				} else if (m_colorByIsland) {
					const auto& pal = kIslandPalette[(mIdx * 5u + islId) % kIslandPalette.size()];
					col = { pal[0], pal[1], pal[2], 1.0f };
				} else {
					col = mesh.isOpticSubtree
						? std::array<float, 4>{ 0.72f, 0.65f, 0.54f, 1.0f }
						: std::array<float, 4>{ 0.50f, 0.53f, 0.57f, 1.0f };
				}

				auto& dst = (isCulled && !isHighlighted) ? m_ghostTriVerts : m_solidTriVerts;
				dst.push_back({ { p0.x, p0.y, p0.z }, { n.x, n.y, n.z }, { col[0], col[1], col[2], col[3] } });
				dst.push_back({ { p1.x, p1.y, p1.z }, { n.x, n.y, n.z }, { col[0], col[1], col[2], col[3] } });
				dst.push_back({ { p2.x, p2.y, p2.z }, { n.x, n.y, n.z }, { col[0], col[1], col[2], col[3] } });
			}
		}

		auto addLine = [&](const Foundation::Vec3& a, const Foundation::Vec3& b, const std::array<float, 4>& c) {
			m_gizmoLineVerts.push_back({ { a.x, a.y, a.z }, { 0.0f, 0.0f, 1.0f }, { c[0], c[1], c[2], c[3] } });
			m_gizmoLineVerts.push_back({ { b.x, b.y, b.z }, { 0.0f, 0.0f, 1.0f }, { c[0], c[1], c[2], c[3] } });
		};

		// Live Smart-Bore Punch preview cylinder wireframe (shown when hovering in kSmartBorePunch mode)
		if (smartBorePreview && smartBorePreview->valid) {
			const std::array<float, 4> previewRearCol{ 1.0f, 0.90f, 0.18f, 0.98f };
			const std::array<float, 4> previewFwdCol{ 1.0f, 0.62f, 0.15f, 0.78f };
			constexpr int kSegs = 36;
			const float r = smartBorePreview->boreRadius;
			const Foundation::Vec3 cRear = smartBorePreview->center;
			const Foundation::Vec3 cFwd = cRear + sightBasisWeap.forward * smartBorePreview->axialForward;
			for (int i = 0; i < kSegs; ++i) {
				const float a0 = (static_cast<float>(i) / static_cast<float>(kSegs)) * 2.0f * std::numbers::pi_v<float>;
				const float a1 = (static_cast<float>(i + 1) / static_cast<float>(kSegs)) * 2.0f * std::numbers::pi_v<float>;
				const Foundation::Vec3 p0 = cRear + (sightBasisWeap.right * std::cos(a0) + sightBasisWeap.up * std::sin(a0)) * r;
				const Foundation::Vec3 p1 = cRear + (sightBasisWeap.right * std::cos(a1) + sightBasisWeap.up * std::sin(a1)) * r;
				const Foundation::Vec3 f0 = cFwd + (sightBasisWeap.right * std::cos(a0) + sightBasisWeap.up * std::sin(a0)) * r;
				const Foundation::Vec3 f1 = cFwd + (sightBasisWeap.right * std::cos(a1) + sightBasisWeap.up * std::sin(a1)) * r;
				addLine(p0, p1, previewRearCol);
				addLine(f0, f1, previewFwdCol);
				if ((i % 6) == 0) {
					addLine(p0, f0, previewFwdCol);
				}
			}
			addLine(cRear - sightBasisWeap.right * (r * 0.5f), cRear + sightBasisWeap.right * (r * 0.5f), previewRearCol);
			addLine(cRear - sightBasisWeap.up * (r * 0.5f), cRear + sightBasisWeap.up * (r * 0.5f), previewRearCol);
		}

		// Optional 3D Optical Eyepiece Disc/Rect & Perspective Viewing-Cone Wireframe Gizmo
		if (m_showOpticConeGizmo && be.enabled) {
			const std::array<float, 4> lensCol{ 0.20f, 0.95f, 0.55f, 0.95f };
			const std::array<float, 4> coneCol{ 0.25f, 0.85f, 0.95f, 0.52f };
			const std::array<float, 4> axisCol{ 1.0f, 0.82f, 0.25f, 0.80f };

			const float coneLen = std::clamp(m_sceneRadius * 1.35f, 12.0f, 34.0f);
			const Foundation::Vec3 frontCenter = lensCenterWeap + sightBasisWeap.forward * coneLen;

			if (be.isRectangular) {
				const float hw = std::max(0.15f, be.EffectiveHalfWidth() * attachScale);
				const float hh = std::max(0.15f, be.EffectiveHalfHeight() * attachScale);
				const float expand = coneLen * coneTan;
				const float fhw = hw + expand;
				const float fhh = hh + expand;
				const std::array<Foundation::Vec3, 4> rearCorners{
					lensCenterWeap + sightBasisWeap.right * hw - sightBasisWeap.up * hh,
					lensCenterWeap + sightBasisWeap.right * hw + sightBasisWeap.up * hh,
					lensCenterWeap - sightBasisWeap.right * hw + sightBasisWeap.up * hh,
					lensCenterWeap - sightBasisWeap.right * hw - sightBasisWeap.up * hh
				};
				const std::array<Foundation::Vec3, 4> frontCorners{
					frontCenter + sightBasisWeap.right * fhw - sightBasisWeap.up * fhh,
					frontCenter + sightBasisWeap.right * fhw + sightBasisWeap.up * fhh,
					frontCenter - sightBasisWeap.right * fhw + sightBasisWeap.up * fhh,
					frontCenter - sightBasisWeap.right * fhw - sightBasisWeap.up * fhh
				};
				for (std::size_t i = 0; i < 4; ++i) {
					const std::size_t next = (i + 1) % 4;
					addLine(rearCorners[i], rearCorners[next], lensCol);
					addLine(frontCorners[i], frontCorners[next], coneCol);
					addLine(rearCorners[i], frontCorners[i], coneCol);
				}
				addLine(lensCenterWeap - sightBasisWeap.right * (hw * 0.45f),
					lensCenterWeap + sightBasisWeap.right * (hw * 0.45f), lensCol);
				addLine(lensCenterWeap - sightBasisWeap.up * (hh * 0.45f),
					lensCenterWeap + sightBasisWeap.up * (hh * 0.45f), lensCol);
			} else {
				constexpr int kRingSegs = 40;
				const float frontR = lensRadiusWeap + coneLen * coneTan;

				for (int i = 0; i < kRingSegs; ++i) {
					const float a0 = (static_cast<float>(i) / static_cast<float>(kRingSegs)) * 2.0f * std::numbers::pi_v<float>;
					const float a1 = (static_cast<float>(i + 1) / static_cast<float>(kRingSegs)) * 2.0f * std::numbers::pi_v<float>;
					const Foundation::Vec3 p0 = lensCenterWeap + (sightBasisWeap.right * std::cos(a0) + sightBasisWeap.up * std::sin(a0)) * lensRadiusWeap;
					const Foundation::Vec3 p1 = lensCenterWeap + (sightBasisWeap.right * std::cos(a1) + sightBasisWeap.up * std::sin(a1)) * lensRadiusWeap;
					addLine(p0, p1, lensCol);

					const Foundation::Vec3 f0 = frontCenter + (sightBasisWeap.right * std::cos(a0) + sightBasisWeap.up * std::sin(a0)) * frontR;
					const Foundation::Vec3 f1 = frontCenter + (sightBasisWeap.right * std::cos(a1) + sightBasisWeap.up * std::sin(a1)) * frontR;
					addLine(f0, f1, coneCol);

					if ((i % 5) == 0) {
						addLine(p0, f0, coneCol);
					}
				}

				addLine(lensCenterWeap - sightBasisWeap.right * (lensRadiusWeap * 0.45f),
					lensCenterWeap + sightBasisWeap.right * (lensRadiusWeap * 0.45f), lensCol);
				addLine(lensCenterWeap - sightBasisWeap.up * (lensRadiusWeap * 0.45f),
					lensCenterWeap + sightBasisWeap.up * (lensRadiusWeap * 0.45f), lensCol);
			}
			addLine(adsEyeWeap, frontCenter, axisCol);
		}
	}

	void Scope3DPreviewWidget::RenderOffscreen3DPass(
		ID3D11Device* device,
		ID3D11DeviceContext* context)
	{
		if (!device || !context || !m_colorRTV || !m_depthDSV) {
			return;
		}

		const std::size_t totalVerts = m_solidTriVerts.size() + m_ghostTriVerts.size() + m_gizmoLineVerts.size();
		const UINT requiredBytes = static_cast<UINT>(std::max<std::size_t>(totalVerts, 16u) * sizeof(PreviewVertex));
		if (!EnsureDynamicVertexBuffer(device, requiredBytes)) {
			return;
		}

		if (totalVerts > 0) {
			D3D11_MAPPED_SUBRESOURCE mappedVB{};
			if (SUCCEEDED(context->Map(m_dynamicVB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedVB)) && mappedVB.pData) {
				auto* dst = static_cast<PreviewVertex*>(mappedVB.pData);
				if (!m_solidTriVerts.empty()) {
					std::memcpy(dst, m_solidTriVerts.data(), m_solidTriVerts.size() * sizeof(PreviewVertex));
					dst += m_solidTriVerts.size();
				}
				if (!m_ghostTriVerts.empty()) {
					std::memcpy(dst, m_ghostTriVerts.data(), m_ghostTriVerts.size() * sizeof(PreviewVertex));
					dst += m_ghostTriVerts.size();
				}
				if (!m_gizmoLineVerts.empty()) {
					std::memcpy(dst, m_gizmoLineVerts.data(), m_gizmoLineVerts.size() * sizeof(PreviewVertex));
				}
				context->Unmap(m_dynamicVB.Get(), 0);
			}
		}

		Rendering::ScopedRenderState stateGuard(context);

		const float clearCol[4] = { 0.085f, 0.100f, 0.125f, 1.0f };
		context->ClearRenderTargetView(m_colorRTV.Get(), clearCol);
		context->ClearDepthStencilView(m_depthDSV.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);

		ID3D11RenderTargetView* rtv = m_colorRTV.Get();
		context->OMSetRenderTargets(1, &rtv, m_depthDSV.Get());

		D3D11_VIEWPORT vp{};
		vp.TopLeftX = 0.0f;
		vp.TopLeftY = 0.0f;
		vp.Width = static_cast<float>(m_rtWidth);
		vp.Height = static_cast<float>(m_rtHeight);
		vp.MinDepth = 0.0f;
		vp.MaxDepth = 1.0f;
		context->RSSetViewports(1, &vp);
		context->RSSetState(m_rsTwoSided.Get());

		context->IASetInputLayout(m_inputLayout.Get());
		const UINT stride = sizeof(PreviewVertex);
		const UINT offset = 0;
		ID3D11Buffer* vb = m_dynamicVB.Get();
		context->IASetVertexBuffers(0, 1, &vb, &stride, &offset);

		context->VSSetShader(m_vs.Get(), nullptr, 0);
		context->PSSetShader(m_ps.Get(), nullptr, 0);
		ID3D11Buffer* cb = m_constantBuffer.Get();
		context->VSSetConstantBuffers(0, 1, &cb);
		context->PSSetConstantBuffers(0, 1, &cb);

		const auto camBasis = Foundation::ComputeOrbitCameraBasis(m_camera);
		const auto vpMat = Foundation::BuildOrbitViewProjRowMajor(m_camera);
		const Foundation::Vec3 keyDir = Foundation::Normalize(camBasis.right * 0.55f + camBasis.up * 0.75f - camBasis.forward * 0.35f);

		auto updateCB = [&](float unlitFlag) {
			D3D11_MAPPED_SUBRESOURCE mappedCB{};
			if (SUCCEEDED(context->Map(m_constantBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedCB)) && mappedCB.pData) {
				PreviewCB data{};
				std::memcpy(data.viewProj, vpMat.data(), sizeof(data.viewProj));
				data.eyePos[0] = camBasis.eyePos.x;
				data.eyePos[1] = camBasis.eyePos.y;
				data.eyePos[2] = camBasis.eyePos.z;
				data.eyePos[3] = 1.0f;
				data.keyLightDir[0] = keyDir.x;
				data.keyLightDir[1] = keyDir.y;
				data.keyLightDir[2] = keyDir.z;
				data.keyLightDir[3] = 0.0f;
				data.shadingParams[0] = unlitFlag;
				std::memcpy(mappedCB.pData, &data, sizeof(data));
				context->Unmap(m_constantBuffer.Get(), 0);
			}
		};

		const float blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		UINT cursorVert = 0;

		// Pass 1: Solid & hover-highlighted 3D mesh triangles (depth write ON)
		if (!m_solidTriVerts.empty()) {
			updateCB(0.0f);
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			context->OMSetDepthStencilState(m_dsSolid.Get(), 0);
			context->OMSetBlendState(m_blendAlpha.Get(), blendFactor, 0xFFFFFFFFu);
			context->Draw(static_cast<UINT>(m_solidTriVerts.size()), cursorVert);
			cursorVert += static_cast<UINT>(m_solidTriVerts.size());
		}

		// Pass 2: Translucent crimson X-ray ghosts for culled islands / bore triangles (depth test ON, depth write OFF)
		if (!m_ghostTriVerts.empty()) {
			if (m_solidTriVerts.empty()) {
				updateCB(0.0f);
			}
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			context->OMSetDepthStencilState(m_dsGhost.Get(), 0);
			context->OMSetBlendState(m_blendAlpha.Get(), blendFactor, 0xFFFFFFFFu);
			context->Draw(static_cast<UINT>(m_ghostTriVerts.size()), cursorVert);
			cursorVert += static_cast<UINT>(m_ghostTriVerts.size());
		}

		// Pass 3: Unlit 3D lens disc & perspective viewing-cone wireframe gizmo
		if (!m_gizmoLineVerts.empty()) {
			updateCB(1.0f);
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
			context->OMSetDepthStencilState(m_dsGhost.Get(), 0);
			context->OMSetBlendState(m_blendAlpha.Get(), blendFactor, 0xFFFFFFFFu);
			context->Draw(static_cast<UINT>(m_gizmoLineVerts.size()), cursorVert);
		}
	}

	bool Scope3DPreviewWidget::HandleLeftClickHit(
		const Foundation::RayPickHit3D& hit,
		std::size_t channelIndex,
		const Gameplay::WeaponPreviewSpaceSnapshot& previewSpace,
		Foundation::OpticChannelView ioChannel,
		std::string& ioSelectedInspectSubmeshPath,
		const std::vector<std::uint32_t>& selectedTriangles,
		const Foundation::SmartBoreEstimate& smartBoreEst,
		bool pushUndoSnapshot,
		bool forceActionRestore,
		bool hasForcedAction)
	{
		if (!hit.hit || hit.meshIndex >= m_meshes.size()) {
			return false;
		}

		if (pushUndoSnapshot) {
			if (m_undoStack.size() >= 32) {
				m_undoStack.erase(m_undoStack.begin());
			}
			m_undoStack.push_back({ channelIndex, ioChannel.meshRules });
		}

		const auto& mesh = m_meshes[hit.meshIndex];
		auto& mr = ioChannel.meshRules;

		auto ensureRuleForMesh = [&](bool defaultBoreEnabled) -> Foundation::SubmeshCullRule& {
			std::erase(mr.hideNodePaths, mesh.relativePath);
			auto ruleIt = std::find_if(
				mr.submeshCullRules.begin(),
				mr.submeshCullRules.end(),
				[&](const Foundation::SubmeshCullRule& r) { return r.nodePath == mesh.relativePath; });
			if (ruleIt == mr.submeshCullRules.end()) {
				Foundation::SubmeshCullRule newRule{};
				newRule.nodePath = mesh.relativePath;
				newRule.enabled = true;
				newRule.enableBoreCylinder = defaultBoreEnabled;
				newRule.syncWithBuiltinEyepiece = mr.builtinEyepiece.enabled;
				mr.submeshCullRules.push_back(std::move(newRule));
				return mr.submeshCullRules.back();
			}
			ruleIt->enabled = true;
			return *ruleIt;
		};

		auto applyTriangleBatch = [&](const std::vector<std::uint32_t>& tris, bool restoreAction) -> bool {
			if (tris.empty()) {
				return false;
			}
			auto& rule = ensureRuleForMesh(false);
			bool anyChanged = false;
			if (restoreAction) {
				// Restore culled triangles: remove from hiddenTriangles; if still culled by bore/island, add to protectedTriangles.
				for (const std::uint32_t t : tris) {
					const auto hidIt = std::find(rule.hiddenTriangles.begin(), rule.hiddenTriangles.end(), t);
					if (hidIt != rule.hiddenTriangles.end()) {
						rule.hiddenTriangles.erase(hidIt);
						anyChanged = true;
					}
					const bool culledByIsland = (t < mesh.triangleToIslandId.size()) &&
						(std::find(rule.hiddenIslands.begin(), rule.hiddenIslands.end(), mesh.triangleToIslandId[t]) != rule.hiddenIslands.end());
					const bool mayBeCulledByBore = rule.enableBoreCylinder;
					if (culledByIsland || mayBeCulledByBore) {
						if (std::find(rule.protectedTriangles.begin(), rule.protectedTriangles.end(), t) == rule.protectedTriangles.end()) {
							rule.protectedTriangles.push_back(t);
							anyChanged = true;
						}
					}
				}
			} else {
				// Cull visible triangles: remove from protectedTriangles & add to hiddenTriangles
				for (const std::uint32_t t : tris) {
					const auto protIt = std::find(rule.protectedTriangles.begin(), rule.protectedTriangles.end(), t);
					if (protIt != rule.protectedTriangles.end()) {
						rule.protectedTriangles.erase(protIt);
						anyChanged = true;
					}
					if (std::find(rule.hiddenTriangles.begin(), rule.hiddenTriangles.end(), t) == rule.hiddenTriangles.end()) {
						rule.hiddenTriangles.push_back(t);
						anyChanged = true;
					}
				}
			}
			if (anyChanged) {
				std::sort(rule.hiddenTriangles.begin(), rule.hiddenTriangles.end());
				rule.hiddenTriangles.erase(std::unique(rule.hiddenTriangles.begin(), rule.hiddenTriangles.end()), rule.hiddenTriangles.end());
				std::sort(rule.protectedTriangles.begin(), rule.protectedTriangles.end());
				rule.protectedTriangles.erase(std::unique(rule.protectedTriangles.begin(), rule.protectedTriangles.end()), rule.protectedTriangles.end());
				m_lastActionSummary = std::format("{}: {} ({} {})",
					restoreAction ? Loc("preview3d.act_restored") : Loc("preview3d.act_hidden"),
					mesh.shortName,
					tris.size(),
					Loc("mesh.unit_tris"));
				ioSelectedInspectSubmeshPath = mesh.relativePath;
			}
			return anyChanged;
		};

		if (m_clickMode == PreviewClickActionMode::kSmartFaceFlood ||
			m_clickMode == PreviewClickActionMode::kToggleTriangleBrush) {
			const bool restoreAction = hasForcedAction ? forceActionRestore : hit.wasCulledPart;
			std::vector<std::uint32_t> batch = selectedTriangles;
			if (batch.empty()) {
				batch.push_back(hit.triangleIndex);
			}
			return applyTriangleBatch(batch, restoreAction);
		}

		if (m_clickMode == PreviewClickActionMode::kSmartBorePunch) {
			const Foundation::Vec3 centerWeap = smartBoreEst.valid ? smartBoreEst.center : hit.hitPoint;
			const float boreRadiusWeap = smartBoreEst.valid ? smartBoreEst.boreRadius : 1.45f;
			const float axialBack = smartBoreEst.valid ? smartBoreEst.axialBack : 3.0f;
			const float axialFwd = smartBoreEst.valid ? smartBoreEst.axialForward : 18.0f;

			auto& be = mr.builtinEyepiece;
			if (m_smartBoreSnapLens) {
				be.enabled = true;
				be.showHousingRing = false;
				ioChannel.optics.legacy2DMode = false;
				if (be.attachNodePath.empty()) {
					if (const auto sl = mesh.relativePath.rfind('/'); sl != std::string::npos) {
						be.attachNodePath = mesh.relativePath.substr(0, sl);
					}
				}
				Foundation::Fo4Transform attachTf{};
				if (!be.attachNodePath.empty()) {
					if (const auto it = previewSpace.nodeTransforms.find(be.attachNodePath);
						it != previewSpace.nodeTransforms.end()) {
						attachTf = it->second;
					}
				}
				const Foundation::Vec3 localLensPt = Foundation::TransformWorldPointToLocalFO4(attachTf, centerWeap);
				be.localOffset = { localLensPt.x, localLensPt.y, localLensPt.z };
				const float attachScale = std::max(std::abs(attachTf.scale), 0.01f);
				be.innerRadius = std::clamp((boreRadiusWeap / attachScale) * 1.02f, 0.25f, 4.50f);
				be.outerRadius = std::max(be.outerRadius, be.innerRadius + 0.14f);
			}

			auto& rule = ensureRuleForMesh(true);
			rule.enableBoreCylinder = true;
			rule.syncWithBuiltinEyepiece = (m_smartBoreSnapLens && be.enabled);
			const Foundation::Vec3 localBorePt = Foundation::TransformWorldPointToLocalFO4(mesh.weaponSpaceTransform, centerWeap);
			rule.localCenter = { localBorePt.x, localBorePt.y, localBorePt.z };
			const float shapeScale = std::max(std::abs(mesh.weaponSpaceTransform.scale), 0.01f);
			rule.boreRadius = std::clamp(boreRadiusWeap / shapeScale, 0.20f, 6.0f);
			rule.boreRadiusScale = 1.02f;
			rule.axialBack = axialBack;
			rule.axialForward = axialFwd;
			rule.rimNormalThreshold = 0.35f;

			// If a clean rear ocular cap was detected by crease flood, also explicitly hide those cap triangles for a rim.
			if (smartBoreEst.valid && smartBoreEst.detectedCleanCap && !smartBoreEst.rearCapTriangles.empty()) {
				for (const std::uint32_t t : smartBoreEst.rearCapTriangles) {
					std::erase(rule.protectedTriangles, t);
					rule.hiddenTriangles.push_back(t);
				}
				std::sort(rule.hiddenTriangles.begin(), rule.hiddenTriangles.end());
				rule.hiddenTriangles.erase(std::unique(rule.hiddenTriangles.begin(), rule.hiddenTriangles.end()), rule.hiddenTriangles.end());
			}

			m_lastActionSummary = std::format("{}: {} (r={:.2f}, d={:.1f})",
				Loc("preview3d.act_punched"), mesh.shortName, boreRadiusWeap, axialFwd);
			ioSelectedInspectSubmeshPath = mesh.relativePath;
			return true;
		}

		if (m_clickMode == PreviewClickActionMode::kToggleWholeMesh) {
			auto it = std::find(mr.hideNodePaths.begin(), mr.hideNodePaths.end(), mesh.relativePath);
			if (it != mr.hideNodePaths.end()) {
				mr.hideNodePaths.erase(it);
				m_lastActionSummary = std::format("{}: {}", Loc("preview3d.act_restored"), mesh.shortName);
			} else {
				mr.hideNodePaths.push_back(mesh.relativePath);
				m_lastActionSummary = std::format("{}: {}", Loc("preview3d.act_hidden"), mesh.shortName);
			}
			ioSelectedInspectSubmeshPath = mesh.relativePath;
			return true;
		}

		if (m_clickMode == PreviewClickActionMode::kSnapEyepieceLens) {
			auto& be = mr.builtinEyepiece;
			be.enabled = true;
			ioChannel.optics.legacy2DMode = false;

			// Choose enclosing parent node if attachNodePath is currently empty
			if (be.attachNodePath.empty()) {
				if (const auto sl = mesh.relativePath.rfind('/'); sl != std::string::npos) {
					be.attachNodePath = mesh.relativePath.substr(0, sl);
				}
			}
			Foundation::Fo4Transform attachTf{};
			if (!be.attachNodePath.empty()) {
				if (const auto it = previewSpace.nodeTransforms.find(be.attachNodePath);
					it != previewSpace.nodeTransforms.end()) {
					attachTf = it->second;
				}
			}

			Foundation::Vec3 targetCenterWeap = hit.hitPoint;
			float targetRadiusWeap = be.innerRadius;
			for (const auto& isl : mesh.baseIslands) {
				if (isl.islandId == hit.islandId) {
					targetCenterWeap = Foundation::TransformLocalPointToWorldFO4(mesh.weaponSpaceTransform, isl.centroid);
					targetRadiusWeap = isl.boundingRadius * std::max(std::abs(mesh.weaponSpaceTransform.scale), 0.01f);
					break;
				}
			}

			const Foundation::Vec3 localPt = Foundation::TransformWorldPointToLocalFO4(attachTf, targetCenterWeap);
			be.localOffset = { localPt.x, localPt.y, localPt.z };
			const float attachScale = std::max(std::abs(attachTf.scale), 0.01f);
			if (targetRadiusWeap >= 0.20f && targetRadiusWeap <= 3.50f) {
				be.innerRadius = std::clamp((targetRadiusWeap / attachScale) * 1.02f, 0.35f, 4.50f);
				be.outerRadius = std::max(be.outerRadius, be.innerRadius + 0.14f);
			}
			m_lastActionSummary = std::format("{}: {} (#{})", Loc("preview3d.act_snapped"), mesh.shortName, hit.islandId);
			ioSelectedInspectSubmeshPath = mesh.relativePath;
			return true;
		}

		// Default: kToggleIslandCull — toggle `hit.islandId` inside `SubmeshCullRule::hiddenIslands`.
		auto& rule = ensureRuleForMesh(false);
		auto hidIt = std::find(rule.hiddenIslands.begin(), rule.hiddenIslands.end(), hit.islandId);
		if (hidIt != rule.hiddenIslands.end()) {
			rule.hiddenIslands.erase(hidIt);
			m_lastActionSummary = std::format("{}: {} (#{})", Loc("preview3d.act_restored"), mesh.shortName, hit.islandId);
		} else {
			rule.hiddenIslands.push_back(hit.islandId);
			m_lastActionSummary = std::format("{}: {} (#{})", Loc("preview3d.act_hidden"), mesh.shortName, hit.islandId);
		}
		ioSelectedInspectSubmeshPath = mesh.relativePath;
		return true;
	}

	bool Scope3DPreviewWidget::DrawWidget(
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
		std::string& ioSelectedInspectSubmeshPath)
	{
		bool draftModified = false;
		if (!EnsurePipelineResources(device)) {
			return false;
		}

		SyncDecodedSceneMeshes(device, context, weaponKey, meshCacheGeneration, candidateMeshes);
		if (m_meshes.empty()) {
			ImGui::TextDisabled("%s", Loc("preview3d.empty"));
			return false;
		}

		// Row 1: Primary 3D click tools (Monolithic-friendly tools first) + channel-scoped Undo
		int modeInt = static_cast<int>(m_clickMode);
		if (ImGui::RadioButton(Loc("preview3d.mode_face_flood"), &modeInt, 3)) {
			m_clickMode = PreviewClickActionMode::kSmartFaceFlood;
		}
		ImGui::SameLine();
		if (ImGui::RadioButton(Loc("preview3d.mode_smart_bore"), &modeInt, 5)) {
			m_clickMode = PreviewClickActionMode::kSmartBorePunch;
		}
		ImGui::SameLine();
		if (ImGui::RadioButton(Loc("preview3d.mode_tri_brush"), &modeInt, 4)) {
			m_clickMode = PreviewClickActionMode::kToggleTriangleBrush;
		}

		const auto undoIt = std::find_if(m_undoStack.rbegin(), m_undoStack.rend(),
			[&](const UndoSnapshot& snap) { return snap.channelIndex == channelIndex; });
		if (undoIt != m_undoStack.rend()) {
			ImGui::SameLine();
			if (ImGui::SmallButton(Loc("preview3d.undo"))) {
				ioChannel.meshRules = undoIt->meshRules;
				m_undoStack.erase(std::next(undoIt).base());
				m_lastActionSummary = Loc("preview3d.act_undone");
				draftModified = true;
			}
		}

		// Row 1b: Classic part/mesh/snap tools
		if (ImGui::RadioButton(Loc("preview3d.mode_island"), &modeInt, 0)) {
			m_clickMode = PreviewClickActionMode::kToggleIslandCull;
		}
		ImGui::SameLine();
		if (ImGui::RadioButton(Loc("preview3d.mode_mesh"), &modeInt, 1)) {
			m_clickMode = PreviewClickActionMode::kToggleWholeMesh;
		}
		ImGui::SameLine();
		if (ImGui::RadioButton(Loc("preview3d.mode_snap"), &modeInt, 2)) {
			m_clickMode = PreviewClickActionMode::kSnapEyepieceLens;
		}

		// Contextual tool options bar
		if (m_clickMode == PreviewClickActionMode::kSmartFaceFlood) {
			ImGui::SetNextItemWidth(140.0f);
			ImGui::SliderFloat(Loc("preview3d.flood_crease"), &m_faceFloodCreaseDeg, 10.0f, 75.0f, "%.0f°");
		} else if (m_clickMode == PreviewClickActionMode::kToggleTriangleBrush) {
			ImGui::SetNextItemWidth(140.0f);
			ImGui::SliderFloat(Loc("preview3d.brush_radius"), &m_brushRadius, 0.0f, 2.0f, m_brushRadius < 0.01f ? Loc("preview3d.single_tri") : "%.2f");
			ImGui::SameLine();
			ImGui::Checkbox(Loc("preview3d.brush_front_only"), &m_brushFrontFacingOnly);
		} else if (m_clickMode == PreviewClickActionMode::kSmartBorePunch) {
			ImGui::Checkbox(Loc("preview3d.smart_bore_snap"), &m_smartBoreSnapLens);
		}

		// Row 2: Camera view presets
		if (ImGui::SmallButton(Loc("preview3d.view_iso"))) {
			m_camera.yawRad = 0.68f;
			m_camera.pitchRad = 0.28f;
			m_camera.target = m_sceneCenter;
		}
		ImGui::SameLine();
		if (ImGui::SmallButton(Loc("preview3d.view_rear"))) {
			m_camera.yawRad = 0.0f;
			m_camera.pitchRad = 0.0f;
			m_camera.target = m_sceneCenter;
		}
		ImGui::SameLine();
		if (ImGui::SmallButton(Loc("preview3d.view_side"))) {
			m_camera.yawRad = std::numbers::pi_v<float> * 0.5f;
			m_camera.pitchRad = 0.0f;
			m_camera.target = m_sceneCenter;
		}
		ImGui::SameLine();
		if (ImGui::SmallButton(Loc("preview3d.view_front"))) {
			m_camera.yawRad = std::numbers::pi_v<float>;
			m_camera.pitchRad = 0.0f;
			m_camera.target = m_sceneCenter;
		}
		ImGui::SameLine();
		if (ImGui::SmallButton(Loc("preview3d.view_fit"))) {
			FitCameraToActiveMeshes();
		}

		// Row 3: Compact display toggles
		ImGui::Checkbox(Loc("preview3d.only_optic"), &m_onlyOpticSubtree);
		ImGui::SameLine();
		ImGui::Checkbox(Loc("preview3d.color_islands"), &m_colorByIsland);
		ImGui::SameLine();
		ImGui::Checkbox(Loc("preview3d.show_culled"), &m_showCulledGhosts);
		ImGui::SameLine();
		ImGui::Checkbox(Loc("preview3d.show_cone"), &m_showOpticConeGizmo);

		if (m_onlyOpticSubtree != m_loadedOpticOnlyFilter) {
			SyncDecodedSceneMeshes(device, context, weaponKey, meshCacheGeneration, candidateMeshes);
		}

		// Fill available dockable window height minus a clean 2-line bottom info bar
		const float statusBarReserve = ImGui::GetTextLineHeightWithSpacing() * 2.1f + 8.0f;
		const ImVec2 avail = ImGui::GetContentRegionAvail();
		const float availW = std::max(240.0f, avail.x);
		const float canvasH = std::max(220.0f, avail.y - statusBarReserve);
		if (!EnsureRenderTargetSize(device, static_cast<UINT>(availW), static_cast<UINT>(canvasH))) {
			return draftModified;
		}

		m_camera.aspectRatio = availW / std::max(canvasH, 1.0f);
		m_camera.nearZ = std::max(0.08f, m_camera.distance * 0.015f);
		m_camera.farZ = std::max(200.0f, m_camera.distance + m_sceneRadius * 6.0f);

		const ImVec2 canvasPos = ImGui::GetCursorScreenPos();
		const ImVec2 canvasSize(availW, canvasH);
		ImGui::InvisibleButton("##Scope3DViewportCanvas", canvasSize,
			ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);

		const bool canvasHovered = ImGui::IsItemHovered();
		const bool canvasActive = ImGui::IsItemActive();
		auto& io = ImGui::GetIO();

		if (canvasHovered) {
			ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
			if (std::abs(io.MouseWheel) > 1e-4f) {
				const float zoomFactor = std::pow(0.86f, io.MouseWheel);
				m_camera.distance = std::clamp(m_camera.distance * zoomFactor, 0.8f, std::max(220.0f, m_sceneRadius * 8.0f));
			}
		}

		// Clean camera controls: Right-drag = Orbit, Middle-drag or Shift+Right-drag = Pan, Left-click = Pure Pick.
		if (canvasActive) {
			const bool panGesture = ImGui::IsMouseDown(ImGuiMouseButton_Middle) ||
				(io.KeyShift && ImGui::IsMouseDown(ImGuiMouseButton_Right));
			const bool orbitGesture = !panGesture && ImGui::IsMouseDown(ImGuiMouseButton_Right);

			if (orbitGesture) {
				m_camera.yawRad -= io.MouseDelta.x * 0.0085f;
				m_camera.pitchRad = std::clamp(m_camera.pitchRad + io.MouseDelta.y * 0.0085f, -1.48f, 1.48f);
			} else if (panGesture) {
				const auto basis = Foundation::ComputeOrbitCameraBasis(m_camera);
				const float panScale = (m_camera.distance * 2.0f * basis.tanHalfV) / std::max(canvasH, 1.0f);
				m_camera.target = m_camera.target -
					basis.right * (io.MouseDelta.x * panScale) +
					basis.up * (io.MouseDelta.y * panScale);
			}
		}

		const Foundation::ConstOpticChannelView constCh{
			ioChannel.meshRules, ioChannel.stanceRules, ioChannel.optics, ioChannel.zoomData
		};

		// Step 1: Evaluate current culling flags & perform CPU Möller-Trumbore raycast under mouse cursor
		EvaluateCullingAndBuildBatches(previewSpace, constCh, -1, 0u, false, false);

		Foundation::RayPickHit3D hoverHit{};
		if (canvasHovered && canvasSize.x > 4.0f && canvasSize.y > 4.0f) {
			const float normU = std::clamp((io.MousePos.x - canvasPos.x) / canvasSize.x, 0.0f, 1.0f);
			const float normV = std::clamp((io.MousePos.y - canvasPos.y) / canvasSize.y, 0.0f, 1.0f);
			const auto pickRay = Foundation::UnprojectViewportToRay(m_camera, normU, normV);

			std::vector<Foundation::PickableSubmeshView> views;
			views.reserve(m_meshes.size());
			for (const auto& m : m_meshes) {
				Foundation::PickableSubmeshView v{};
				v.worldPositions = m.weaponSpacePositions;
				v.indices = m.indices;
				v.triangleToIslandId = m.triangleToIslandId;
				v.triangleCulledFlags = m.triangleCulledFlags;
				v.boundCenter = m.boundCenter;
				v.boundRadius = m.boundRadius;
				v.entireMeshHidden = m.entireMeshHidden;
				views.push_back(v);
			}

			hoverHit = Foundation::PickClosestScopeTriangle(pickRay, views, m_showCulledGhosts);
		}

		// Compute hover selection preview for Face-Flood, Triangle/Brush, or Smart-Bore modes
		std::vector<std::uint32_t> hoveredTriangles;
		Foundation::SmartBoreEstimate smartBorePreview{};
		if (hoverHit.hit && hoverHit.meshIndex < m_meshes.size()) {
			const auto& hm = m_meshes[hoverHit.meshIndex];
			if (m_clickMode == PreviewClickActionMode::kSmartFaceFlood) {
				if (m_cachedFloodMeshIdx != static_cast<std::int32_t>(hoverHit.meshIndex) ||
					m_cachedFloodSeedTri != hoverHit.triangleIndex ||
					std::abs(m_cachedFloodCreaseDeg - m_faceFloodCreaseDeg) > 0.25f) {
					m_cachedFloodMeshIdx = static_cast<std::int32_t>(hoverHit.meshIndex);
					m_cachedFloodSeedTri = hoverHit.triangleIndex;
					m_cachedFloodCreaseDeg = m_faceFloodCreaseDeg;
					m_cachedFloodTris = Foundation::SelectCoplanarFaceRegion(
						hm.localPositions,
						hm.indices,
						hoverHit.triangleIndex,
						m_faceFloodCreaseDeg,
						std::min(85.0f, m_faceFloodCreaseDeg + 25.0f));
				}
				hoveredTriangles = m_cachedFloodTris;
			} else if (m_clickMode == PreviewClickActionMode::kToggleTriangleBrush) {
				if (m_brushRadius < 0.01f) {
					hoveredTriangles.push_back(hoverHit.triangleIndex);
				} else {
					Foundation::Vec3 hitNormal{ 0.0f, 1.0f, 0.0f };
					const std::size_t baseIdx = static_cast<std::size_t>(hoverHit.triangleIndex) * 3u;
					if (baseIdx + 2u < hm.indices.size()) {
						const std::uint32_t i0 = hm.indices[baseIdx + 0];
						const std::uint32_t i1 = hm.indices[baseIdx + 1];
						const std::uint32_t i2 = hm.indices[baseIdx + 2];
						if (i0 < hm.weaponSpacePositions.size() && i1 < hm.weaponSpacePositions.size() && i2 < hm.weaponSpacePositions.size()) {
							hitNormal = Foundation::Normalize(Foundation::Cross(
								hm.weaponSpacePositions[i1] - hm.weaponSpacePositions[i0],
								hm.weaponSpacePositions[i2] - hm.weaponSpacePositions[i0]));
						}
					}
					hoveredTriangles = Foundation::SelectTrianglesInBrushSphere(
						hm.weaponSpacePositions,
						hm.indices,
						hoverHit.hitPoint,
						hitNormal,
						m_brushRadius,
						m_brushFrontFacingOnly,
						hoverHit.triangleIndex);
				}
			} else if (m_clickMode == PreviewClickActionMode::kSmartBorePunch) {
				if (m_cachedBoreMeshIdx != static_cast<std::int32_t>(hoverHit.meshIndex) ||
					m_cachedBoreSeedTri != hoverHit.triangleIndex) {
					m_cachedBoreMeshIdx = static_cast<std::int32_t>(hoverHit.meshIndex);
					m_cachedBoreSeedTri = hoverHit.triangleIndex;
					const Foundation::Vec3 opticAxis = previewSpace.valid
						? previewSpace.camFwdInWeaponSpace
						: Foundation::Vec3{ 0.0f, 1.0f, 0.0f };
					m_cachedSmartBore = Foundation::EstimateSmartBoreFromClick(
						hm.weaponSpacePositions,
						hm.indices,
						hoverHit.triangleIndex,
						hoverHit.hitPoint,
						opticAxis);
				}
				smartBorePreview = m_cachedSmartBore;
				if (smartBorePreview.valid && smartBorePreview.detectedCleanCap) {
					hoveredTriangles = smartBorePreview.rearCapTriangles;
				}
			}
		}

		// Left-Click = instant clear pick (never fights orbit drag); Triangle Brush also supports Left-Drag painting.
		if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
			m_brushStrokeActive = false;
		}
		if (canvasHovered && hoverHit.hit) {
			if (m_clickMode == PreviewClickActionMode::kToggleTriangleBrush && m_brushRadius >= 0.01f) {
				if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
					m_brushStrokeActive = true;
					m_brushStrokeRestore = hoverHit.wasCulledPart;
					if (HandleLeftClickHit(hoverHit, channelIndex, previewSpace, ioChannel, ioSelectedInspectSubmeshPath,
							hoveredTriangles, smartBorePreview, true, m_brushStrokeRestore, true)) {
						draftModified = true;
					}
				} else if (m_brushStrokeActive && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
					if (HandleLeftClickHit(hoverHit, channelIndex, previewSpace, ioChannel, ioSelectedInspectSubmeshPath,
							hoveredTriangles, smartBorePreview, false, m_brushStrokeRestore, true)) {
						draftModified = true;
					}
				}
			} else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
				if (HandleLeftClickHit(hoverHit, channelIndex, previewSpace, ioChannel, ioSelectedInspectSubmeshPath,
						hoveredTriangles, smartBorePreview, true, false, false)) {
					draftModified = true;
				}
			}
		}

		// Bidirectional highlight: either 3D cursor hover or external Mesh Table row hover
		std::int32_t highlightMeshIdx = hoverHit.hit ? static_cast<std::int32_t>(hoverHit.meshIndex) : -1;
		std::uint32_t highlightIslandId = hoverHit.islandId;
		bool highlightWhole = (m_clickMode == PreviewClickActionMode::kToggleWholeMesh);
		if (highlightMeshIdx < 0 && !externalHoveredMeshPath.empty()) {
			for (std::size_t i = 0; i < m_meshes.size(); ++i) {
				if (m_meshes[i].relativePath == externalHoveredMeshPath) {
					highlightMeshIdx = static_cast<std::int32_t>(i);
					highlightWhole = true;
					break;
				}
			}
		}

		const bool hasSmartBoreViz = (m_clickMode == PreviewClickActionMode::kSmartBorePunch && smartBorePreview.valid);
		if (highlightMeshIdx >= 0 || draftModified || hasSmartBoreViz) {
			EvaluateCullingAndBuildBatches(
				previewSpace,
				constCh,
				highlightMeshIdx,
				highlightIslandId,
				highlightMeshIdx >= 0,
				highlightWhole,
				!hoveredTriangles.empty() ? &hoveredTriangles : nullptr,
				hasSmartBoreViz ? &smartBorePreview : nullptr);
		}

		// Sync live 1st-person weapon hover blink with the 3D viewport hover
		if (hoverHit.hit && hoverHit.meshIndex < m_meshes.size()) {
			const auto& hm = m_meshes[hoverHit.meshIndex];
			if (m_clickMode == PreviewClickActionMode::kToggleWholeMesh) {
				ioHoveredMeshPath = hm.relativePath;
			} else {
				ioHoveredIslandNodePath = hm.relativePath;
				ioHoveredIslandId = static_cast<std::int32_t>(hoverHit.islandId);
			}
		}

		// Render offscreen D3D11 3D RT & draw it onto the ImGui canvas
		RenderOffscreen3DPass(device, context);

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImVec2 canvasMax(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y);
		if (m_colorSRV) {
			const float uMax = std::min(1.0f, canvasSize.x / static_cast<float>(std::max(m_rtWidth, 1u)));
			const float vMax = std::min(1.0f, canvasSize.y / static_cast<float>(std::max(m_rtHeight, 1u)));
			drawList->AddImage(
				ImTextureRef(reinterpret_cast<ImTextureID>(m_colorSRV.Get())),
				canvasPos,
				canvasMax,
				ImVec2(0.0f, 0.0f),
				ImVec2(uMax, vMax));
		}
		drawList->AddRect(
			canvasPos,
			canvasMax,
			canvasHovered ? IM_COL32(90, 200, 255, 200) : IM_COL32(75, 85, 100, 180),
			4.0f);

		// Fixed non-obstructing bottom status bar (replaces cursor-blocking floating tooltip)
		ImGui::Spacing();
		if (hoverHit.hit && hoverHit.meshIndex < m_meshes.size()) {
			const auto& hm = m_meshes[hoverHit.meshIndex];
			std::uint32_t islTris = 0;
			for (const auto& isl : hm.baseIslands) {
				if (isl.islandId == hoverHit.islandId) {
					islTris = isl.triangleCount;
					break;
				}
			}
			ImGui::TextColored(
				hoverHit.wasCulledPart ? ImVec4(1.0f, 0.55f, 0.45f, 1.0f) : ImVec4(0.35f, 0.95f, 0.65f, 1.0f),
				"%s",
				hoverHit.wasCulledPart ? Loc("preview3d.tip_culled") : Loc("preview3d.tip_visible"));
			ImGui::SameLine();
			if (m_clickMode == PreviewClickActionMode::kSmartFaceFlood || m_clickMode == PreviewClickActionMode::kToggleTriangleBrush) {
				ImGui::Text("| %s | #%u (%zu %s)", hm.shortName.c_str(), hoverHit.triangleIndex, hoveredTriangles.size(), Loc("preview3d.unit_sel"));
			} else if (m_clickMode == PreviewClickActionMode::kSmartBorePunch && smartBorePreview.valid) {
				ImGui::Text("| %s | r=%.2f, d=%.1f%s%s",
					hm.shortName.c_str(),
					smartBorePreview.boreRadius,
					smartBorePreview.axialForward,
					smartBorePreview.detectedCleanCap ? " " : "",
					smartBorePreview.detectedCleanCap ? Loc("preview3d.cap_tag") : "");
			} else {
				ImGui::Text("| %s | #%u (%u %s)", hm.relativePath.c_str(), hoverHit.islandId, islTris, Loc("mesh.unit_tris"));
			}
		} else if (!m_lastActionSummary.empty()) {
			ImGui::TextColored(ImVec4(0.50f, 0.85f, 1.0f, 1.0f), "%s", m_lastActionSummary.c_str());
		} else {
			ImGui::TextDisabled("%s", Loc("preview3d.hint"));
		}

		return draftModified;
	}
}
