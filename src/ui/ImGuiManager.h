#pragma once

#include "foundation/LanguageCatalog.h"
#include "foundation/ScopeConfig.h"
#include "gameplay/WeaponStateTracker.h"
#include "ui/Scope3DPreviewWidget.h"

#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace FTS::UI
{
	class ImGuiManager
	{
	public:
		static ImGuiManager& Get() noexcept;

		bool Initialize(HWND hwnd, ID3D11Device* device, ID3D11DeviceContext* context);
		void RenderFrame(IDXGISwapChain* swapChain);
		void OnBeforeResize() noexcept;
		bool HandleWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

		void ToggleMenu();
		bool ToggleMenuFromHotkey();
		void CloseMenu();
		[[nodiscard]] bool IsMenuOpen() const noexcept { return m_menuOpen.load(std::memory_order_relaxed); }
		void SetAlignmentGuideEnabled(bool enabled, bool fullScreen = true) noexcept
		{
			m_alignmentGuide.enabled = enabled;
			m_alignmentGuide.fullScreen = fullScreen;
		}
		[[nodiscard]] bool IsAlignmentGuideEnabled() const noexcept { return m_alignmentGuide.enabled; }

	private:
		ImGuiManager() = default;

		enum class BannerLevel
		{
			kInfo,
			kSuccess,
			kWarning,
			kError
		};

		void ApplyModernTheme();
		void RebuildFontsForLanguage(Foundation::ScriptGroup script, std::string_view effectiveLang);
		void SetStatusBanner(std::string text, BannerLevel level);
		void SyncDraftWithEquipment(const Gameplay::EquippedWeaponContext& ctx);
		void PublishLiveDraft();
		void SetGameInputBlocked(bool blocked, bool forceAim);
		void SyncCursorOnWndProcThread() noexcept;
		ID3D11RenderTargetView* ResolveBackBufferRTV(IDXGISwapChain* swapChain, UINT& outW, UINT& outH) noexcept;

		void DrawTopHeaderAndToolbar(const Gameplay::EquippedWeaponContext& ctx);
		void DrawChannelSwitcherBar(const Gameplay::EquippedWeaponContext& ctx);
		void DrawPatchCreationControls(const Gameplay::EquippedWeaponContext& ctx, bool compactPopup);
		void DrawAlignmentStylePopup();
		void RenderAlignmentGuideOverlay();
		void Draw3DPreviewWindow(const Gameplay::EquippedWeaponContext& ctx);
		void DrawLensAndAlignTab(const Gameplay::EquippedWeaponContext& ctx);
		void DrawBoreAndPartsTab(const Gameplay::EquippedWeaponContext& ctx);
		void DrawOpticsAndVisionTab(const Gameplay::EquippedWeaponContext& ctx);
		void DrawStanceAndMatchTab(const Gameplay::EquippedWeaponContext& ctx);
		void DrawGlobalSettingsTab();
		void DrawBottomActionFooter(const Gameplay::EquippedWeaponContext& ctx);
		[[nodiscard]] Foundation::OpticChannelView GetEditingChannel() noexcept
		{
			const std::size_t count = m_draft.GetChannelCount();
			if (m_editingChannelIndex >= count) {
				m_editingChannelIndex = 0;
			}
			return m_draft.GetChannel(m_editingChannelIndex);
		}

		mutable std::recursive_mutex m_stateMutex;
		std::atomic<bool> m_initialized{ false };
		std::atomic<bool> m_menuOpen{ false };
		std::atomic<std::uint64_t> m_lastHotkeyToggleMs{ 0 };
		HWND m_hwnd{ nullptr };
		bool m_forceAimWhileOpen{ false };
		bool m_adsForcedByWorkbench{ false };
		bool m_preview3DWindowOpen{ false };
		bool m_focusPreview3DWindow{ false };
		bool m_inputBlockedBySelf{ false };
		bool m_cursorShownOnWndProcThread{ false };
		int m_cursorShowDelta{ 0 };
		bool m_pendingFontRebuild{ false };
		bool m_pendingGlyphAudit{ false };
		bool m_fontMissingGlyphs{ false };
		std::string m_loadedFontLang;

		ID3D11Device* m_device{ nullptr };
		ID3D11DeviceContext* m_context{ nullptr };
		struct BackBufferRtvSlot
		{
			ID3D11Texture2D* backBufferPtr{ nullptr }; // Non-owning identity key (lifetime owned by SwapChain; cleared on ResizeBuffers)
			Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
			UINT width{ 0 };
			UINT height{ 0 };
		};
		std::array<BackBufferRtvSlot, 4> m_backBufferRtvCache{};
		std::size_t m_nextRtvEvictSlot{ 0 };

		// Session-local center alignment crosshair guide (active only while menu is open)
		struct AlignmentGuideSettings
		{
			bool enabled{ false };
			bool fullScreen{ true };
			float thickness{ 2.0f };
			std::array<float, 4> color{ 0.20f, 1.00f, 1.00f, 0.85f };
		} m_alignmentGuide{};

		// Live authoring state
		bool m_hasActiveDraft{ false };
		bool m_draftDirty{ false };
		bool m_confirmDeletePending{ false };
		bool m_confirmDiscardPending{ false };
		std::size_t m_editingChannelIndex{ 0 };
		bool m_lockPreviewToEditingChannel{ true };
		Foundation::ScopeConfig m_draft{};
		std::uint64_t m_boundGeneration{};
		std::string m_boundWeaponKey;
		std::string m_boundConfigKey;

		// UI helpers
		int m_selectedOmodIndex{ 0 };
		std::string m_meshSearchFilter;
		std::string m_reticleSearchFilter;
		bool m_filterCenterMeshesOnly{ false };
		std::string m_hoveredMeshPath;
		std::string m_externalHoveredMeshPath;
		std::string m_hoveredIslandNodePath;
		std::int32_t m_hoveredIslandId{ -1 };
		std::string m_selectedInspectSubmeshPath;
		std::uint64_t m_cachedMeshGen{ 0 };
		std::vector<Gameplay::CandidateMeshEntry> m_cachedMeshes;
		Gameplay::WeaponPreviewSpaceSnapshot m_cachedPreviewSpace{};
		Scope3DPreviewWidget m_preview3DWidget{};
		std::vector<std::string> m_cachedReticleFiles;
		std::string m_newForbidKeywordInput;
		std::string m_newTransformPathInput;
		std::string m_statusBanner;
		BannerLevel m_statusBannerLevel{ BannerLevel::kInfo };
		double m_statusBannerExpireTime{ 0.0 };
	};
}
