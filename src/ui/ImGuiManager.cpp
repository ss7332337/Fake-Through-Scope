#include "ui/ImGuiManager.h"
#include "compat/EngineCompat.h"
#include "foundation/ScopeCoexistenceAbi.h"
#include "gameplay/ScopedMeshModifier.h"
#include "gameplay/ScopeRepository.h"
#include "gameplay/ScopeStanceMachine.h"
#include "gameplay/ZoomDataController.h"
#include "rendering/HookManager.h"
#include "rendering/ScopedRenderState.h"
#include "rendering/ScopeRenderer.h"
#include "ui/LocalizationManager.h"
#include "ui/UiHelpers.h"

#include <Windows.h>
#include <imm.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <format>
#include <unordered_set>

#define FTS_WIDGET(id, expr) (expr)

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace FTS::UI
{
	using Detail::CaseInsensitiveContains;
	using Detail::HelpMarker;
	using Detail::MakeFixedLabel;
	using Detail::VirtualKeyLabel;

	namespace
	{
		constexpr std::string_view kCustomFontsDir = "Data/F4SE/Plugins/FTS/Fonts";
		constexpr float kUiFontSizePx = 18.0f;

		bool IsInputMessageToSwallow(UINT msg) noexcept
		{
			if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) {
				return true;
			}
			if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) {
				return true;
			}
			switch (msg) {
			case WM_INPUT:
			case WM_SETCURSOR:
			case WM_NCMOUSEMOVE:
			case WM_NCLBUTTONDOWN:
			case WM_NCLBUTTONUP:
			case WM_NCRBUTTONDOWN:
			case WM_NCRBUTTONUP:
				return true;
			default:
				return false;
			}
		}

		std::string PathToUtf8(const std::filesystem::path& p)
		{
			const auto u8 = p.u8string();
			return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
		}

		std::vector<std::filesystem::path> GetFontSearchDirs()
		{
			std::vector<std::filesystem::path> dirs;
			std::error_code ec;

			// 1. User-local Windows fonts (%LOCALAPPDATA%\Microsoft\Windows\Fonts)
			wchar_t localAppData[MAX_PATH]{};
			if (::GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH) > 0) {
				auto userFonts = std::filesystem::path(localAppData) / L"Microsoft" / L"Windows" / L"Fonts";
				if (std::filesystem::exists(userFonts, ec)) {
					dirs.push_back(std::move(userFonts));
				}
			}

			// 2. System Windows fonts (%WINDIR%\Fonts)
			wchar_t winDir[MAX_PATH]{};
			if (::GetWindowsDirectoryW(winDir, MAX_PATH) > 0) {
				auto sysFonts = std::filesystem::path(winDir) / L"Fonts";
				if (std::filesystem::exists(sysFonts, ec)) {
					dirs.push_back(std::move(sysFonts));
				}
			} else {
				auto fallbackFonts = std::filesystem::path(L"C:\\Windows\\Fonts");
				if (std::filesystem::exists(fallbackFonts, ec)) {
					dirs.push_back(std::move(fallbackFonts));
				}
			}

			return dirs;
		}

		std::filesystem::path FindFontInDirs(const std::vector<std::filesystem::path>& dirs, const char* fileName)
		{
			std::error_code ec;
			for (const auto& dir : dirs) {
				const auto candidate = dir / fileName;
				if (std::filesystem::exists(candidate, ec)) {
					return candidate;
				}
			}
			return {};
		}

		std::vector<std::uint32_t> DecodeUtf8Codepoints(std::string_view utf8)
		{
			std::vector<std::uint32_t> out;
			std::size_t i = 0;
			while (i < utf8.size()) {
				const unsigned char c = static_cast<unsigned char>(utf8[i]);
				std::uint32_t cp = 0;
				std::size_t len = 1;
				if (c < 0x80) {
					cp = c;
				} else if ((c & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
					cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(utf8[i + 1]) & 0x3F);
					len = 2;
				} else if ((c & 0xF0) == 0xE0 && i + 2 < utf8.size()) {
					cp = ((c & 0x0F) << 12) |
						((static_cast<unsigned char>(utf8[i + 1]) & 0x3F) << 6) |
						(static_cast<unsigned char>(utf8[i + 2]) & 0x3F);
					len = 3;
				} else if ((c & 0xF8) == 0xF0 && i + 3 < utf8.size()) {
					cp = ((c & 0x07) << 18) |
						((static_cast<unsigned char>(utf8[i + 1]) & 0x3F) << 12) |
						((static_cast<unsigned char>(utf8[i + 2]) & 0x3F) << 6) |
						(static_cast<unsigned char>(utf8[i + 3]) & 0x3F);
					len = 4;
				}
				if (cp > 0x20) {
					out.push_back(cp);
				}
				i += len;
			}
			return out;
		}

		void DrawStatusDot(ImVec4 color, bool filled)
		{
			const float radius = 4.5f;
			const float lineH = ImGui::GetTextLineHeight();
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const ImVec2 center(pos.x + radius + 1.0f, pos.y + lineH * 0.5f);
			auto* drawList = ImGui::GetWindowDrawList();
			const ImU32 col = ImGui::ColorConvertFloat4ToU32(color);
			if (filled) {
				drawList->AddCircleFilled(center, radius, col, 12);
			} else {
				drawList->AddCircle(center, radius, col, 12, 1.5f);
			}
			ImGui::Dummy(ImVec2(radius * 2.0f + 4.0f, lineH));
			ImGui::SameLine(0.0f, 2.0f);
		}
	}

	ImGuiManager& ImGuiManager::Get() noexcept
	{
		static ImGuiManager instance;
		return instance;
	}

	bool ImGuiManager::Initialize(HWND hwnd, ID3D11Device* device, ID3D11DeviceContext* context)
	{
		if (m_initialized.load(std::memory_order_acquire)) {
			return true;
		}
		if (!hwnd || !device || !context) {
			return false;
		}

		const auto globalCfg = Gameplay::ScopeRepository::Get().GetGlobalConfig();
		LocalizationManager::Get().LoadLanguage(globalCfg.language);
		m_preview3DWindowOpen = globalCfg.open3DPreviewByDefault;

		IMGUI_CHECKVERSION();
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
		io.IniFilename = "Data/F4SE/Plugins/FTS_ImGui.ini";
		io.LogFilename = nullptr;

		RebuildFontsForLanguage(
			LocalizationManager::Get().GetEffectiveScriptGroup(),
			LocalizationManager::Get().GetEffectiveLanguage());

		ApplyModernTheme();

		m_hwnd = hwnd;
		m_device = device;
		m_context = context;

		if (!ImGui_ImplWin32_Init(hwnd)) {
			ImGui::DestroyContext();
			return false;
		}
		if (!ImGui_ImplDX11_Init(device, context)) {
			ImGui_ImplWin32_Shutdown();
			ImGui::DestroyContext();
			return false;
		}

		m_initialized.store(true, std::memory_order_release);
		logger::info(
			"ImGuiManager initialized (Dear ImGui {}, lang='{}', system='{}')",
			IMGUI_VERSION,
			LocalizationManager::Get().GetEffectiveLanguage(),
			LocalizationManager::Get().GetDetectedSystemLanguage());
		return true;
	}

	void ImGuiManager::RebuildFontsForLanguage(Foundation::ScriptGroup script, std::string_view effectiveLang)
	{
		ImGuiIO& io = ImGui::GetIO();
		io.Fonts->Clear();

		const auto searchDirs = GetFontSearchDirs();
		std::vector<std::filesystem::path> orderedFontPaths;
		std::unordered_set<std::string> seenLowerPaths;

		auto appendUniquePath = [&](const std::filesystem::path& p) {
			if (p.empty()) {
				return;
			}
			std::string key = PathToUtf8(p);
			std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) {
				return static_cast<char>(std::tolower(c));
			});
			if (seenLowerPaths.insert(std::move(key)).second) {
				orderedFontPaths.push_back(p);
			}
		};

		auto appendByNameList = [&](std::initializer_list<const char*> names) {
			for (const char* name : names) {
				const auto found = FindFontInDirs(searchDirs, name);
				if (!found.empty()) {
					appendUniquePath(found);
					break;
				}
			}
		};

		// 1. User-supplied custom fonts in Data/F4SE/Plugins/FTS/Fonts/ take highest priority if present.
		std::error_code ec;
		if (std::filesystem::exists(kCustomFontsDir, ec) && std::filesystem::is_directory(kCustomFontsDir, ec)) {
			std::vector<std::filesystem::path> customFonts;
			for (const auto& entry : std::filesystem::directory_iterator(kCustomFontsDir, ec)) {
				if (!entry.is_regular_file()) {
					continue;
				}
				std::string ext = entry.path().extension().string();
				std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
					return static_cast<char>(std::tolower(c));
				});
				if (ext == ".ttf" || ext == ".ttc" || ext == ".otf") {
					customFonts.push_back(entry.path());
				}
			}
			std::sort(customFonts.begin(), customFonts.end());
			for (const auto& p : customFonts) {
				appendUniquePath(p);
			}
		}

		// 2. Primary script-matched Windows font (ensures correct regional glyph variants for SC / TC / JP / KR / Latin)
		switch (script) {
		case Foundation::ScriptGroup::kSimplifiedChinese:
			appendByNameList({ "msyh.ttc", "msyh.ttf", "simhei.ttf", "simsun.ttc" });
			break;
		case Foundation::ScriptGroup::kTraditionalChinese:
			appendByNameList({ "msjh.ttc", "msjh.ttf", "mingliub.ttc", "msyh.ttc" });
			break;
		case Foundation::ScriptGroup::kJapanese:
			appendByNameList({ "YuGothM.ttc", "YuGothR.ttc", "meiryo.ttc", "msgothic.ttc" });
			break;
		case Foundation::ScriptGroup::kKorean:
			appendByNameList({ "malgun.ttf", "gulim.ttc" });
			break;
		case Foundation::ScriptGroup::kCyrillic:
		case Foundation::ScriptGroup::kLatin:
		default:
			appendByNameList({ "segoeui.ttf", "arial.ttf", "tahoma.ttf" });
			break;
		}

		// 3. Multi-script fallback chain merged via MergeMode so native language names & mixed weapon names never show tofu.
		// Dear ImGui 1.93 rasterizes glyphs dynamically on demand, so merging fallback fonts adds near-zero atlas bloat.
		appendByNameList({ "segoeui.ttf", "arial.ttf", "tahoma.ttf" });
		appendByNameList({ "seguisym.ttf" });
		appendByNameList({ "msyh.ttc", "msyh.ttf", "simhei.ttf", "simsun.ttc" });
		appendByNameList({ "msjh.ttc", "msjh.ttf", "mingliub.ttc" });
		appendByNameList({ "YuGothM.ttc", "YuGothR.ttc", "meiryo.ttc", "msgothic.ttc" });
		appendByNameList({ "malgun.ttf", "gulim.ttc" });

		ImFont* primaryFont = nullptr;
		for (const auto& fontPath : orderedFontPaths) {
			ImFontConfig cfg{};
			cfg.MergeMode = (primaryFont != nullptr);
			const std::string utf8Path = PathToUtf8(fontPath);
			if (ImFont* loaded = io.Fonts->AddFontFromFileTTF(utf8Path.c_str(), kUiFontSizePx, &cfg)) {
				if (!primaryFont) {
					primaryFont = loaded;
				}
			}
		}

		if (!primaryFont) {
			primaryFont = io.Fonts->AddFontDefault();
		}
		io.FontDefault = primaryFont;

		// Defer glyph coverage audit until after ImGui::NewFrame() so Dear ImGui 1.93 FontLoaderData is initialized.
		m_loadedFontLang = std::string(effectiveLang);
		m_fontMissingGlyphs = false;
		m_pendingGlyphAudit = true;
		logger::info("Queued {} font source(s) for language '{}'.", orderedFontPaths.size(), effectiveLang);
	}

	void ImGuiManager::SetStatusBanner(std::string text, BannerLevel level)
	{
		m_statusBanner = std::move(text);
		m_statusBannerLevel = level;
		if (ImGui::GetCurrentContext()) {
			m_statusBannerExpireTime = ImGui::GetTime() + 5.0;
		} else {
			m_statusBannerExpireTime = 0.0;
		}
	}

	void ImGuiManager::ApplyModernTheme()
	{
		ImGui::StyleColorsDark();
		ImGuiStyle& s = ImGui::GetStyle();
		s.WindowRounding = 8.0f;
		s.ChildRounding = 6.0f;
		s.FrameRounding = 5.0f;
		s.PopupRounding = 6.0f;
		s.ScrollbarRounding = 6.0f;
		s.GrabRounding = 4.0f;
		s.TabRounding = 6.0f;
		s.WindowPadding = ImVec2(14.0f, 12.0f);
		s.FramePadding = ImVec2(8.0f, 5.0f);
		s.ItemSpacing = ImVec2(8.0f, 6.0f);

		ImVec4* colors = s.Colors;
		colors[ImGuiCol_WindowBg]       = ImVec4(0.09f, 0.10f, 0.12f, 0.95f);
		colors[ImGuiCol_Header]         = ImVec4(0.18f, 0.34f, 0.52f, 0.65f);
		colors[ImGuiCol_HeaderHovered]  = ImVec4(0.24f, 0.44f, 0.66f, 0.85f);
		colors[ImGuiCol_HeaderActive]   = ImVec4(0.28f, 0.50f, 0.76f, 1.00f);
		colors[ImGuiCol_Button]         = ImVec4(0.17f, 0.32f, 0.48f, 0.85f);
		colors[ImGuiCol_ButtonHovered]  = ImVec4(0.24f, 0.44f, 0.66f, 0.95f);
		colors[ImGuiCol_ButtonActive]   = ImVec4(0.15f, 0.28f, 0.44f, 1.00f);
		colors[ImGuiCol_FrameBg]        = ImVec4(0.14f, 0.16f, 0.19f, 0.90f);
		colors[ImGuiCol_FrameBgHovered] = ImVec4(0.19f, 0.23f, 0.28f, 0.95f);
		colors[ImGuiCol_Tab]            = ImVec4(0.14f, 0.18f, 0.24f, 0.90f);
		colors[ImGuiCol_TabSelected]    = ImVec4(0.22f, 0.42f, 0.64f, 1.00f);
	}

	void ImGuiManager::OnBeforeResize() noexcept
	{
		for (auto& slot : m_backBufferRtvCache) {
			slot.rtv.Reset();
			slot.backBufferPtr = nullptr;
			slot.width = 0;
			slot.height = 0;
		}
		m_nextRtvEvictSlot = 0;
		m_preview3DWidget.ResetResources();
	}

	ID3D11RenderTargetView* ImGuiManager::ResolveBackBufferRTV(
		IDXGISwapChain* swapChain,
		UINT& outW,
		UINT& outH) noexcept
	{
		outW = 0;
		outH = 0;
		if (!swapChain || !m_device) {
			return nullptr;
		}

		Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
		if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.ReleaseAndGetAddressOf()))) || !backBuffer) {
			return nullptr;
		}

		for (const auto& slot : m_backBufferRtvCache) {
			if (slot.backBufferPtr == backBuffer.Get() && slot.rtv) {
				outW = slot.width;
				outH = slot.height;
				return slot.rtv.Get();
			}
		}

		D3D11_TEXTURE2D_DESC desc{};
		backBuffer->GetDesc(&desc);
		if (desc.Width == 0 || desc.Height == 0) {
			return nullptr;
		}

		Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
		D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
		const D3D11_RENDER_TARGET_VIEW_DESC* pRtvDesc = nullptr;
		switch (desc.Format) {
		case DXGI_FORMAT_R8G8B8A8_TYPELESS:
			rtvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
			pRtvDesc = &rtvDesc;
			break;
		case DXGI_FORMAT_B8G8R8A8_TYPELESS:
			rtvDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
			pRtvDesc = &rtvDesc;
			break;
		case DXGI_FORMAT_R10G10B10A2_TYPELESS:
			rtvDesc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
			rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
			pRtvDesc = &rtvDesc;
			break;
		case DXGI_FORMAT_R16G16B16A16_TYPELESS:
			rtvDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
			rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
			pRtvDesc = &rtvDesc;
			break;
		default:
			break;
		}
		if (FAILED(m_device->CreateRenderTargetView(backBuffer.Get(), pRtvDesc, rtv.ReleaseAndGetAddressOf())) || !rtv) {
			return nullptr;
		}

		std::size_t targetSlot = m_nextRtvEvictSlot;
		for (std::size_t i = 0; i < m_backBufferRtvCache.size(); ++i) {
			if (!m_backBufferRtvCache[i].rtv) {
				targetSlot = i;
				break;
			}
		}
		m_backBufferRtvCache[targetSlot].backBufferPtr = backBuffer.Get();
		m_backBufferRtvCache[targetSlot].rtv = rtv;
		m_backBufferRtvCache[targetSlot].width = desc.Width;
		m_backBufferRtvCache[targetSlot].height = desc.Height;
		m_nextRtvEvictSlot = (targetSlot + 1) % m_backBufferRtvCache.size();

		outW = desc.Width;
		outH = desc.Height;
		return rtv.Get();
	}

	void ImGuiManager::SyncCursorOnWndProcThread() noexcept
	{
		// Win32 ::ShowCursor is per-thread. Always manage cursor display count & bounds lease on the WndProc thread.
		const bool wantCursor = m_menuOpen.load(std::memory_order_acquire);
		if (wantCursor) {
			Rendering::HookManager::Get().RefreshMenuCursorBounds(m_hwnd);
		}
		if (wantCursor && !m_cursorShownOnWndProcThread) {
			int count = ::ShowCursor(TRUE);
			m_cursorShowDelta = 1;
			while (count < 0 && m_cursorShowDelta < 16) {
				count = ::ShowCursor(TRUE);
				++m_cursorShowDelta;
			}
			::SetCursor(::LoadCursorW(nullptr, IDC_ARROW));
			m_cursorShownOnWndProcThread = true;
		} else if (!wantCursor && m_cursorShownOnWndProcThread) {
			Rendering::HookManager::Get().ReleaseMenuCursorBounds(m_hwnd && ::GetForegroundWindow() == m_hwnd);
			while (m_cursorShowDelta > 0) {
				::ShowCursor(FALSE);
				--m_cursorShowDelta;
			}
			m_cursorShownOnWndProcThread = false;
		}
	}

	void ImGuiManager::SetGameInputBlocked(bool blocked, bool forceAim)
	{
		if (blocked && !m_inputBlockedBySelf) {
			if (auto* ctrl = RE::ControlMap::GetSingleton()) {
				ctrl->ignoreKeyboardMouse = true;
			}
			m_inputBlockedBySelf = true;
		} else if (!blocked && m_inputBlockedBySelf) {
			if (auto* ctrl = RE::ControlMap::GetSingleton()) {
				auto* ui = RE::UI::GetSingleton();
				const bool keepBlocked = ui && (ui->menuMode || ui->GameIsPaused());
				ctrl->ignoreKeyboardMouse = keepBlocked;
			}
			m_inputBlockedBySelf = false;
		}
		Gameplay::ScopeStanceMachine::Get().SetForceAimInEditor(blocked && forceAim);
		if (m_hwnd) {
			::PostMessageW(m_hwnd, WM_NULL, 0, 0);
		}
	}

	void ImGuiManager::ToggleMenu()
	{
		std::lock_guard lock(m_stateMutex);
		const bool next = !m_menuOpen.load(std::memory_order_relaxed);
		m_menuOpen.store(next, std::memory_order_release);
		if (next) {
			Rendering::HookManager::Get().RefreshMenuCursorBounds(m_hwnd);
		} else {
			Rendering::HookManager::Get().ReleaseMenuCursorBounds(m_hwnd && ::GetForegroundWindow() == m_hwnd);
		}

		if (next) {
			const auto globalCfg = Gameplay::ScopeRepository::Get().GetGlobalConfig();
			const auto diag = Gameplay::ScopeStanceMachine::Get().GetDiagnostics();
			const auto weap = Gameplay::WeaponStateTracker::Get().GetSnapshot();
			const bool yieldedToTts = !diag.hasConfig && weap.ttsAlsoMatched;
			if (yieldedToTts) {
				m_forceAimWhileOpen = false;
				m_adsForcedByWorkbench = false;
				if (auto* task = F4SE::GetTaskInterface()) {
					task->AddTask([]() {
						if (auto* player = RE::PlayerCharacter::GetSingleton()) {
							const bool inSights = player->gunState == RE::GUN_STATE::kSighted ||
							                      player->gunState == RE::GUN_STATE::kFireSighted;
							if (inSights) {
								player->SetInIronSightsImpl(false);
								if (auto* controls = RE::PlayerControls::GetSingleton()) {
									controls->DoAction(
										RE::DEFAULT_OBJECT::kActionSightedRelease,
										RE::ActionInput::ACTIONPRIORITY::kImperative);
								}
							}
						}
					});
				}
			} else if (globalCfg.autoForceAdsInWorkbench && diag.isFirstPerson) {
				m_forceAimWhileOpen = true;
				m_adsForcedByWorkbench = true;
				if (auto* task = F4SE::GetTaskInterface()) {
					task->AddTask([]() {
						if (auto* player = RE::PlayerCharacter::GetSingleton()) {
							if (!player->IsInThirdPerson()) {
								player->SetInIronSightsImpl(true);
							}
						}
					});
				}
			} else if (diag.isInADS) {
				// Preserve player's existing ADS instead of yanking the weapon down on menu open
				m_forceAimWhileOpen = true;
				m_adsForcedByWorkbench = false;
			} else {
				m_forceAimWhileOpen = false;
				m_adsForcedByWorkbench = false;
			}
			SetGameInputBlocked(true, m_forceAimWhileOpen);

			Gameplay::WeaponStateTracker::Get().RequestCandidateMeshRefresh();
			m_cachedReticleFiles = Gameplay::ScopeRepository::Get().ScanAvailableReticleTextures();
			m_confirmDeletePending = false;
			m_confirmDiscardPending = false;
			m_statusBanner.clear();
		} else {
			m_hoveredMeshPath.clear();
			m_externalHoveredMeshPath.clear();
			m_hoveredIslandNodePath.clear();
			m_hoveredIslandId = -1;
			Gameplay::ScopeStanceMachine::Get().SetPendingEditorHoverPath({});
			Gameplay::ScopeStanceMachine::Get().SetPendingEditorHoverIsland({}, -1);

			const bool shouldExitAds = m_forceAimWhileOpen && m_adsForcedByWorkbench;
			m_forceAimWhileOpen = false;
			m_adsForcedByWorkbench = false;
			SetGameInputBlocked(false, false);

			if (shouldExitAds) {
				if (auto* task = F4SE::GetTaskInterface()) {
					task->AddTask([]() {
						if (auto* player = RE::PlayerCharacter::GetSingleton()) {
							player->SetInIronSightsImpl(false);
							if (auto* controls = RE::PlayerControls::GetSingleton()) {
								controls->DoAction(
									RE::DEFAULT_OBJECT::kActionSightedRelease,
									RE::ActionInput::ACTIONPRIORITY::kImperative);
							}
						}
					});
				}
			}
			Gameplay::ScopeStanceMachine::Get().SetEditorPreviewChannelOverride(-1);
			if (!m_draftDirty) {
				Gameplay::ScopeStanceMachine::Get().SetAuthoringDraft(std::nullopt);
				m_hasActiveDraft = false;
				m_boundWeaponKey.clear();
				m_boundConfigKey.clear();
				m_boundGeneration = 0;
			}
		}
	}

	void ImGuiManager::CloseMenu()
	{
		std::lock_guard lock(m_stateMutex);
		m_menuOpen.store(false, std::memory_order_release);
		Rendering::HookManager::Get().ReleaseMenuCursorBounds(m_hwnd && ::GetForegroundWindow() == m_hwnd);
		m_boundWeaponKey.clear();
		m_boundConfigKey.clear();
		m_boundGeneration = 0;
		m_forceAimWhileOpen = false;
		m_adsForcedByWorkbench = false;
		m_draft = {};
		{
			m_hoveredMeshPath.clear();
			m_externalHoveredMeshPath.clear();
			m_hoveredIslandNodePath.clear();
			m_hoveredIslandId = -1;
			Gameplay::ScopeStanceMachine::Get().SetPendingEditorHoverPath({});
			Gameplay::ScopeStanceMachine::Get().SetPendingEditorHoverIsland({}, -1);
			SetGameInputBlocked(false, false);
			Gameplay::ScopeStanceMachine::Get().SetEditorPreviewChannelOverride(-1);
			Gameplay::ScopeStanceMachine::Get().SetAuthoringDraft(std::nullopt);
			m_hasActiveDraft = false;
			m_draftDirty = false;
			m_confirmDeletePending = false;
			m_confirmDiscardPending = false;
		}
	}

	bool ImGuiManager::ToggleMenuFromHotkey()
	{
		if (!m_initialized.load(std::memory_order_acquire)) {
			return false;
		}
		if (!IsMenuOpen() && ScopeCoexistence::IsPeerTtsMenuOpen()) {
			return false;
		}
		const std::uint64_t nowMs = ::GetTickCount64();
		std::uint64_t prevMs = m_lastHotkeyToggleMs.load(std::memory_order_relaxed);
		while (true) {
			if (prevMs != 0 && nowMs >= prevMs && (nowMs - prevMs) < 150u) {
				return false;
			}
			if (m_lastHotkeyToggleMs.compare_exchange_weak(prevMs, nowMs, std::memory_order_acq_rel)) {
				break;
			}
		}
		ToggleMenu();
		return true;
	}

	bool ImGuiManager::HandleWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		if (!m_initialized.load(std::memory_order_acquire)) {
			return false;
		}

		SyncCursorOnWndProcThread();

		if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
			const bool isRepeat = (lParam & 0x40000000) != 0;
			int vk = static_cast<int>(wParam);
			if (vk == VK_PROCESSKEY) {
				const UINT realVk = ::ImmGetVirtualKey(hwnd);
				if (realVk != VK_PROCESSKEY && realVk != 0) {
					vk = static_cast<int>(realVk);
				}
			}
			const int guiKey = Gameplay::ScopeRepository::Get().GetGuiKey();
			if (!isRepeat && guiKey > 0 && vk == guiKey) {
				if (ToggleMenuFromHotkey()) {
					SyncCursorOnWndProcThread();
					return true;
				}
				return false;
			}
			if (!isRepeat && vk == VK_ESCAPE && IsMenuOpen()) {
				bool deferEscToImGui = false;
				{
					std::lock_guard lock(m_stateMutex);
					if (ImGui::GetCurrentContext()) {
						const auto& io = ImGui::GetIO();
						deferEscToImGui = io.WantTextInput || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
					}
				}
				if (!deferEscToImGui) {
					ToggleMenu();
					SyncCursorOnWndProcThread();
					return true;
				}
			}
		}

		if (!IsMenuOpen() && msg == WM_MOUSEWHEEL) {
			if (Gameplay::ScopeStanceMachine::Get().OwnsZoomWheelInput()) {
				const float steps = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / static_cast<float>(WHEEL_DELTA);
				Gameplay::ScopeStanceMachine::Get().AdjustZoomByWheel(steps);
				return true;
			}
		}

		if (IsMenuOpen()) {
			if ((msg == WM_ACTIVATEAPP && !wParam) ||
				(msg == WM_SIZE && wParam == SIZE_MINIMIZED) ||
				msg == WM_KILLFOCUS) {
				Rendering::HookManager::Get().ReleaseMenuCursorBounds(false);
				return false;
			}
			if ((msg == WM_ACTIVATEAPP && wParam) || msg == WM_SETFOCUS) {
				Rendering::HookManager::Get().RefreshMenuCursorBounds(hwnd);
			}
			if (msg == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT && ::GetForegroundWindow() == hwnd) {
				std::lock_guard lock(m_stateMutex);
				if (IsMenuOpen()) {
					if (!ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) {
						::SetCursor(::LoadCursorW(nullptr, IDC_ARROW));
					}
					return true;
				}
			}
			std::lock_guard lock(m_stateMutex);
			if (IsMenuOpen()) {
				ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam);
			}
			// Only swallow keyboard/mouse input messages; let system/window messages (WM_SIZE, WM_ACTIVATE,
			// WM_KILLFOCUS, WM_DPICHANGED, etc) propagate to the game and external overlays (e.g. Community Shaders).
			return IsInputMessageToSwallow(msg);
		}
		return false;
	}

	void ImGuiManager::SyncDraftWithEquipment(const Gameplay::EquippedWeaponContext& ctx)
	{
		std::string weapAndModsKey = ctx.hasGun ? ctx.weaponIdentity.Key() : "";
		if (ctx.hasGun) {
			for (const auto& modId : ctx.attachedModIds) {
				weapAndModsKey.push_back('+');
				weapAndModsKey.append(modId.Key());
			}
		}
		const auto& effectiveSavedCfg = ctx.matchedConfig ? ctx.matchedConfig : ctx.shadowedByTtsConfig;
		const std::string cfgKey = effectiveSavedCfg ? effectiveSavedCfg->ConfigKey() : "";

		if (ctx.generation != m_boundGeneration || weapAndModsKey != m_boundWeaponKey || (!m_draftDirty && cfgKey != m_boundConfigKey) || (!m_hasActiveDraft && effectiveSavedCfg)) {
			m_boundGeneration = ctx.generation;
			m_boundWeaponKey = weapAndModsKey;
			m_boundConfigKey = cfgKey;
			m_selectedOmodIndex = 0;
			m_editingChannelIndex = 0;
			m_confirmDeletePending = false;
			m_confirmDiscardPending = false;
			Gameplay::WeaponStateTracker::Get().RequestCandidateMeshRefresh();
			m_cachedMeshes = Gameplay::WeaponStateTracker::Get().GetCachedCandidateMeshes(&m_cachedMeshGen);
			m_cachedPreviewSpace = Gameplay::WeaponStateTracker::Get().GetCachedPreviewSpaceSnapshot();

			if (effectiveSavedCfg) {
				m_draft = *effectiveSavedCfg;
				m_hasActiveDraft = true;
				m_draftDirty = false;
			} else {
				m_draft = {};
				m_hasActiveDraft = false;
				m_draftDirty = false;
			}
			Gameplay::ScopeStanceMachine::Get().SetAuthoringDraft(std::nullopt);
		}
	}

	void ImGuiManager::PublishLiveDraft()
	{
		m_draftDirty = true;
		m_hasActiveDraft = true;
		m_confirmDeletePending = false;
		m_confirmDiscardPending = false;
		Gameplay::ScopeStanceMachine::Get().SetAuthoringDraft(m_draft, m_boundGeneration);
	}

	void ImGuiManager::RenderFrame(IDXGISwapChain* swapChain)
	{
		if (!m_initialized.load(std::memory_order_acquire) || !IsMenuOpen()) {
			return;
		}

		std::unique_lock stateLock(m_stateMutex);
		if (!IsMenuOpen()) {
			return;
		}

		const std::string currentEffectiveLang = LocalizationManager::Get().GetEffectiveLanguage();
		if (m_pendingFontRebuild || m_loadedFontLang != currentEffectiveLang) {
			m_pendingFontRebuild = false;
			RebuildFontsForLanguage(
				LocalizationManager::Get().GetEffectiveScriptGroup(),
				currentEffectiveLang);
		}

		const auto ctx = Gameplay::WeaponStateTracker::Get().GetSnapshot();
		SyncDraftWithEquipment(ctx);
		if (auto completedDraft = Gameplay::ScopeStanceMachine::Get().ConsumeCompletedEditorDraftUpdate(m_boundGeneration)) {
			m_draft = std::move(*completedDraft);
			m_hasActiveDraft = true;
			m_draftDirty = true;
			m_confirmDeletePending = false;
			m_confirmDiscardPending = false;
			SetStatusBanner(LOC("msg.mesh_action_applied"), BannerLevel::kSuccess);
		}
		if (Gameplay::WeaponStateTracker::Get().GetCachedCandidateMeshGeneration() != m_cachedMeshGen) {
			m_cachedMeshes = Gameplay::WeaponStateTracker::Get().GetCachedCandidateMeshes(&m_cachedMeshGen);
			m_cachedPreviewSpace = Gameplay::WeaponStateTracker::Get().GetCachedPreviewSpaceSnapshot();
		}

		Rendering::HookManager::Get().RefreshMenuCursorBounds(m_hwnd);

		UINT preBbW = 0;
		UINT preBbH = 0;
		(void)ResolveBackBufferRTV(swapChain, preBbW, preBbH);

		ImGui_ImplDX11_NewFrame();
		ImGui_ImplWin32_NewFrame();
		{
			ImGuiIO& frameIo = ImGui::GetIO();
			if (preBbW > 0 && preBbH > 0 && frameIo.DisplaySize.x > 0.0f && frameIo.DisplaySize.y > 0.0f) {
				frameIo.DisplayFramebufferScale = ImVec2(
					static_cast<float>(preBbW) / frameIo.DisplaySize.x,
					static_cast<float>(preBbH) / frameIo.DisplaySize.y);
			}
			const bool hasFocus = (m_hwnd && ::GetForegroundWindow() == m_hwnd);
			bool hwCursorVisible = false;
			if (hasFocus) {
				CURSORINFO ci{ sizeof(CURSORINFO) };
				hwCursorVisible = (::GetCursorInfo(&ci) != FALSE) && ((ci.flags & CURSOR_SHOWING) != 0) && (ci.hCursor != nullptr);
				POINT mousePt{};
				if (::GetCursorPos(&mousePt) && ::ScreenToClient(m_hwnd, &mousePt)) {
					frameIo.AddMousePosEvent(static_cast<float>(mousePt.x), static_cast<float>(mousePt.y));
				}
			}
			frameIo.MouseDrawCursor = hasFocus && !hwCursorVisible;
		}
		ImGui::NewFrame();

		if (m_pendingGlyphAudit) {
			m_pendingGlyphAudit = false;
			m_fontMissingGlyphs = false;
			const std::string effectiveLang = LocalizationManager::Get().GetEffectiveLanguage();
			if (ImFont* activeFont = ImGui::GetFont()) {
				if (const auto* desc = Foundation::FindLanguageDescriptor(effectiveLang)) {
					for (std::uint32_t cp : DecodeUtf8Codepoints(desc->sampleText)) {
						if (!activeFont->IsGlyphInFont(static_cast<ImWchar>(cp))) {
							m_fontMissingGlyphs = true;
							break;
						}
					}
				}
			}
			if (m_fontMissingGlyphs) {
				logger::warn("Some glyphs for language '{}' are missing from loaded system fonts.", effectiveLang);
			}
		}

		if (!m_statusBanner.empty() && m_statusBannerExpireTime > 0.0 && ImGui::GetTime() >= m_statusBannerExpireTime) {
			m_statusBanner.clear();
			m_statusBannerExpireTime = 0.0;
		}

		std::string prevHover = m_hoveredMeshPath;
		m_hoveredMeshPath.clear();
		m_externalHoveredMeshPath.clear();
		std::string prevHoverIslNode = m_hoveredIslandNodePath;
		std::int32_t prevHoverIslId = m_hoveredIslandId;
		m_hoveredIslandNodePath.clear();
		m_hoveredIslandId = -1;

		const auto& io = ImGui::GetIO();
		constexpr float kDefaultWinW = 620.0f;
		constexpr float kDefaultWinH = 780.0f;
		const float defaultX = (io.DisplaySize.x > kDefaultWinW + 32.0f) ? (io.DisplaySize.x - kDefaultWinW - 24.0f) : 24.0f;
		const float defaultY = (io.DisplaySize.y > kDefaultWinH + 32.0f) ? ((io.DisplaySize.y - kDefaultWinH) * 0.5f) : 24.0f;
		ImGui::SetNextWindowSize(ImVec2(kDefaultWinW, kDefaultWinH), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowPos(ImVec2(defaultX, defaultY), ImGuiCond_FirstUseEver);

		const std::string windowTitle = m_draftDirty
			? std::format("{} * [{}]###FTSWorkbenchWindow", LOC("window.title"), LOC("window.unsaved_tag"))
			: std::format("{}###FTSWorkbenchWindow", LOC("window.title"));

		bool openFlag = true;
		if (ImGui::Begin(windowTitle.c_str(), &openFlag)) {
			// Soft clamp: allow pushing the workbench partially toward screen edges to clear the center reticle,
			// while keeping at least 120px of the title bar reachable on screen.
			const ImVec2 curPos = ImGui::GetWindowPos();
			const ImVec2 curSize = ImGui::GetWindowSize();
			if (!ImGui::IsMouseDragging(ImGuiMouseButton_Left) && io.DisplaySize.x > 320.0f && io.DisplaySize.y > 240.0f) {
				const float minX = -(std::max(0.0f, curSize.x - 120.0f));
				const float maxX = std::max(8.0f, io.DisplaySize.x - 120.0f);
				const float minY = 4.0f;
				const float maxY = std::max(8.0f, io.DisplaySize.y - 48.0f);
				const float clampedX = std::clamp(curPos.x, minX, maxX);
				const float clampedY = std::clamp(curPos.y, minY, maxY);
				if (std::abs(clampedX - curPos.x) > 1.0f || std::abs(clampedY - curPos.y) > 1.0f) {
					ImGui::SetWindowPos(ImVec2(clampedX, clampedY));
				}
			}
			DrawTopHeaderAndToolbar(ctx);
			DrawChannelSwitcherBar(ctx);
			ImGui::Separator();

			// Sync Force-ADS preview override with selected editing channel when multi-channel patch is open
			const std::int32_t previewOv = (m_hasActiveDraft && m_forceAimWhileOpen &&
				m_lockPreviewToEditingChannel && m_draft.GetChannelCount() > 1)
				? static_cast<std::int32_t>(std::min(m_editingChannelIndex, m_draft.GetChannelCount() - 1u))
				: -1;
			Gameplay::ScopeStanceMachine::Get().SetEditorPreviewChannelOverride(previewOv);

			// Reserve height for footer dynamically based on current line height so buttons never clip
			const float footerReserve = (m_statusBanner.empty() ? 0.0f : (ImGui::GetTextLineHeightWithSpacing() + 4.0f)) + 42.0f;
			if (ImGui::BeginChild("FTSMainContent", ImVec2(0.0f, -footerReserve), ImGuiChildFlags_None)) {
				if (ImGui::BeginTabBar("FTSWorkbenchTabs")) {
					if (ImGui::BeginTabItem(MakeFixedLabel("tab.lens_align", "tab_lens_align").c_str())) {
						DrawLensAndAlignTab(ctx);
						ImGui::EndTabItem();
					}
					if (ImGui::BeginTabItem(MakeFixedLabel("tab.bore_parts", "tab_bore_parts").c_str())) {
						DrawBoreAndPartsTab(ctx);
						ImGui::EndTabItem();
					}
					if (ImGui::BeginTabItem(MakeFixedLabel("tab.optics_vision", "tab_optics_vision").c_str())) {
						DrawOpticsAndVisionTab(ctx);
						ImGui::EndTabItem();
					}
					if (ImGui::BeginTabItem(MakeFixedLabel("tab.stance_match", "tab_stance_match").c_str())) {
						DrawStanceAndMatchTab(ctx);
						ImGui::EndTabItem();
					}
					if (ImGui::BeginTabItem(MakeFixedLabel("tab.settings", "tab_settings").c_str())) {
						DrawGlobalSettingsTab();
						ImGui::EndTabItem();
					}
					ImGui::EndTabBar();
				}
			}
			ImGui::EndChild();

			ImGui::Separator();
			DrawBottomActionFooter(ctx);
		}
		ImGui::End();

		if (openFlag && m_preview3DWindowOpen) {
			Draw3DPreviewWindow(ctx);
		}

		if (!openFlag) {
			ToggleMenu();
		} else {
			if (!m_hoveredMeshPath.empty() || !prevHover.empty()) {
				Gameplay::ScopeStanceMachine::Get().SetPendingEditorHoverPath(m_hoveredMeshPath);
			}
			if (m_hoveredIslandId != prevHoverIslId || m_hoveredIslandNodePath != prevHoverIslNode) {
				Gameplay::ScopeStanceMachine::Get().SetPendingEditorHoverIsland(m_hoveredIslandNodePath, m_hoveredIslandId);
			}
			RenderAlignmentGuideOverlay();
		}

		ImGui::Render();
		auto* drawData = ImGui::GetDrawData();
		stateLock.unlock();
		if (drawData && m_context) {
			Rendering::ScopedRenderState stateGuard(m_context);
			UINT bbW = 0;
			UINT bbH = 0;
			if (ID3D11RenderTargetView* backBufferRTV = ResolveBackBufferRTV(swapChain, bbW, bbH)) {
				m_context->OMSetRenderTargets(1, &backBufferRTV, nullptr);
				D3D11_VIEWPORT vp{};
				vp.TopLeftX = 0.0f;
				vp.TopLeftY = 0.0f;
				vp.Width = static_cast<float>(bbW);
				vp.Height = static_cast<float>(bbH);
				vp.MinDepth = 0.0f;
				vp.MaxDepth = 1.0f;
				m_context->RSSetViewports(1, &vp);
				ImGui_ImplDX11_RenderDrawData(drawData);
			}
		}
	}

	void ImGuiManager::DrawPatchCreationControls(const Gameplay::EquippedWeaponContext& ctx, bool compactPopup)
	{
		auto initZoomDataForPip = [&](Foundation::ScopeConfig& fresh) {
			fresh.zoomData.suppressVanillaScopeMenu = true;
			if (Gameplay::ZoomDataController::Get().ReadCurrentLiveZoom(ctx.instanceData, fresh.zoomData) &&
				fresh.zoomData.fovMult > 1.65f) {
				// Transfer high-power vanilla fullscreen FOV zoom (e.g. 5.5x) into PiP lens magnification while
				// keeping peripheral ADS world FOV wide and natural (1.25x), preserving exact cameraOffset.
				const float vanillaMag = std::clamp(fresh.zoomData.fovMult, 2.0f, 16.0f);
				fresh.optics.minZoom = std::min(2.0f, vanillaMag);
				fresh.optics.maxZoom = std::max(8.0f, std::ceil(vanillaMag * 1.5f));
				fresh.optics.initialZoom = vanillaMag;
				fresh.zoomData.enableOverwrite = true;
				fresh.zoomData.fovMult = 1.25f;
			}
		};

		if (!ctx.attachedMods.empty()) {
			m_selectedOmodIndex = std::clamp(m_selectedOmodIndex, 0, static_cast<int>(ctx.attachedMods.size()) - 1);
			const auto& selMod = ctx.attachedMods[static_cast<std::size_t>(m_selectedOmodIndex)];
			const std::string previewLabel = std::format("{}{} [{}]",
				selMod.isLikelyOptic ? (std::string(LOC("status.optic_badge")) + " ") : "",
				selMod.fullName,
				selMod.identity.Key());

			ImGui::SetNextItemWidth(compactPopup ? 320.0f : 340.0f);
			if (ImGui::BeginCombo(MakeFixedLabel("status.optic_omod", "optic_omod_combo").c_str(), previewLabel.c_str())) {
				for (int i = 0; i < static_cast<int>(ctx.attachedMods.size()); ++i) {
					const auto& m = ctx.attachedMods[static_cast<std::size_t>(i)];
					const std::string row = std::format("{}{} [{}]",
						m.isLikelyOptic ? (std::string(LOC("status.optic_badge")) + " ") : "  ",
						m.fullName,
						m.identity.Key());
					if (ImGui::Selectable(row.c_str(), i == m_selectedOmodIndex)) {
						m_selectedOmodIndex = i;
					}
				}
				ImGui::EndCombo();
			}

			if (ImGui::Button(LOC("btn.create_omod_patch"))) {
				Foundation::ScopeConfig fresh{};
				fresh.schemaVersion = 2;
				fresh.targetForm = selMod.identity;
				fresh.displayName = selMod.fullName;
				initZoomDataForPip(fresh);
				// Reusable optic OMOD patches default to RelativeDelta so risers and different receivers keep native eye height.
				fresh.zoomData.offsetMode = Foundation::ZoomOffsetMode::kRelativeDelta;
				fresh.zoomData.offsetX = 0.0f;
				fresh.zoomData.offsetY = 0.0f;
				fresh.zoomData.offsetZ = 0.0f;
				m_cachedMeshes = Gameplay::WeaponStateTracker::Get().GetCachedCandidateMeshes(&m_cachedMeshGen);
				if (!m_cachedMeshes.empty() && m_cachedMeshes[0].isLikelyCenterLens) {
					fresh.meshRules.carrierNodePath = m_cachedMeshes[0].relativePath;
				}
				m_editingChannelIndex = 0;
				m_draft = std::move(fresh);
				PublishLiveDraft();
				if (compactPopup) {
					ImGui::CloseCurrentPopup();
				}
			}
			HelpMarker("btn.create_omod_patch.tip");
			ImGui::SameLine();
		}

		if (FTS_WIDGET(1, ImGui::Button(LOC("btn.create_weap_patch")))) {
			Foundation::ScopeConfig fresh{};
			fresh.schemaVersion = 2;
			fresh.targetForm = ctx.weaponIdentity;
			fresh.displayName = ctx.weaponName;
			initZoomDataForPip(fresh);
			m_draft = std::move(fresh);
			PublishLiveDraft();
			if (compactPopup) {
				ImGui::CloseCurrentPopup();
			}
		}
		HelpMarker("btn.create_weap_patch.tip");
	}

	void ImGuiManager::DrawAlignmentStylePopup()
	{
		if (ImGui::BeginPopup("FTSAlignStylePopup")) {
			ImGui::TextUnformatted(LOC("align.popup_title"));
			ImGui::Separator();

			if (ImGui::RadioButton(LOC("align.fullscreen"), m_alignmentGuide.fullScreen)) {
				m_alignmentGuide.fullScreen = true;
			}
			ImGui::SameLine();
			if (ImGui::RadioButton(LOC("align.short_cross"), !m_alignmentGuide.fullScreen)) {
				m_alignmentGuide.fullScreen = false;
			}

			ImGui::SetNextItemWidth(160.0f);
			ImGui::SliderFloat(LOC("align.thickness"), &m_alignmentGuide.thickness, 1.0f, 4.0f, "%.1f px", ImGuiSliderFlags_AlwaysClamp);

			ImGui::ColorEdit4(LOC("align.color"), m_alignmentGuide.color.data(),
				ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoOptions | ImGuiColorEditFlags_AlphaBar);
			ImGui::SameLine();
			if (ImGui::SmallButton(LOC("align.reset"))) {
				m_alignmentGuide = {};
				m_alignmentGuide.enabled = true;
			}
			ImGui::EndPopup();
		}
	}

	void ImGuiManager::DrawTopHeaderAndToolbar(const Gameplay::EquippedWeaponContext& ctx)
	{
		const auto diag = Gameplay::ScopeStanceMachine::Get().GetDiagnostics();

		// Row 1: Weapon info (left) + responsive right-aligned scope status badge
		if (!ctx.hasGun) {
			ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.28f, 1.0f), "%s", LOC("status.no_gun"));
		} else {
			const std::string statusText = diag.scopeActive
				? std::format("{} ({:.2f}x)", LOC("status.scope_active"), diag.currentZoom)
				: std::string(LOC("status.scope_standby"));
			const float badgeWidth = ImGui::CalcTextSize(statusText.c_str()).x + 22.0f;
			const float rightX = ImGui::GetContentRegionMax().x - badgeWidth;

			ImGui::Text("%s: %s  [%s]", LOC("status.weapon"), ctx.weaponName.c_str(), ctx.weaponIdentity.Key().c_str());
			if (rightX > ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + 12.0f) {
				ImGui::SameLine(rightX);
			}
			if (diag.scopeActive) {
				const ImVec4 activeCol(0.30f, 0.95f, 0.45f, 1.0f);
				DrawStatusDot(activeCol, true);
				ImGui::TextColored(activeCol, "%s", statusText.c_str());
			} else {
				const ImVec4 standbyCol(0.70f, 0.75f, 0.80f, 1.0f);
				DrawStatusDot(standbyCol, false);
				ImGui::TextColored(standbyCol, "%s", statusText.c_str());
			}

			// Row 2: Active patch status + safe patch creation/replacement controls
			if (m_hasActiveDraft) {
				if (m_draft.IsModernEspFree()) {
					ImGui::TextColored(ImVec4(0.38f, 0.82f, 1.0f, 1.0f), "%s  (%s)",
						LOC("status.config_esp_free"), m_draft.targetForm.Key().c_str());
				} else {
					const char* legacyModeTag = m_draft.optics.legacy2DMode
						? "Legacy 2D"
						: (Gameplay::ScopedMeshModifier::Get().HasAutoBoundLegacyCarrier() ? "FTSNode 3D" : "Heuristic 3D");
					ImGui::TextColored(ImVec4(0.95f, 0.82f, 0.35f, 1.0f), "%s  (%s | %s)",
						LOC("status.config_legacy"), m_draft.legacyKeywordEditorID.c_str(), legacyModeTag);
					ImGui::SameLine();
					if (FTS_WIDGET(2, ImGui::SmallButton(LOC("btn.upgrade_legacy")))) {
						bool boundOptic = false;
						for (const auto& modInfo : ctx.attachedMods) {
							if (modInfo.isLikelyOptic) {
								m_draft.targetForm = modInfo.identity;
								boundOptic = true;
								break;
							}
						}
						if (!boundOptic) {
							m_draft.targetForm = !ctx.attachedMods.empty()
								? ctx.attachedMods[0].identity
								: ctx.weaponIdentity;
						}
						Foundation::NormalizeLegacyV1OpticsForV2Upgrade(m_draft);
						if (m_draft.meshRules.carrierNodePath.empty() &&
							Gameplay::ScopedMeshModifier::Get().HasAutoBoundLegacyCarrier()) {
							m_draft.meshRules.carrierNodePath =
								Gameplay::ScopedMeshModifier::Get().GetAutoBoundLegacyCarrierPath();
						}
						PublishLiveDraft();
					}
					HelpMarker("btn.upgrade_legacy.tip");
				}

				if (m_draftDirty) {
					ImGui::SameLine();
					ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.28f, 1.0f), "[%s]", LOC("window.unsaved_tag"));
				}

				ImGui::SameLine();
				if (FTS_WIDGET(8, ImGui::SmallButton(LOC("btn.new_patch_menu")))) {
					ImGui::OpenPopup("FTSNewPatchPopup");
				}
				if (ImGui::BeginPopup("FTSNewPatchPopup")) {
					if (m_draftDirty) {
						ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.28f, 1.0f), "%s", LOC("btn.confirm_overwrite"));
						ImGui::Separator();
					}
					DrawPatchCreationControls(ctx, true);
					ImGui::EndPopup();
				}
			} else {
				ImGui::TextColored(ImVec4(0.95f, 0.50f, 0.40f, 1.0f), "%s", LOC("status.config_none"));
				DrawPatchCreationControls(ctx, false);
			}

			if (ctx.ttsAlsoMatched) {
				if (ctx.yieldedToTts) {
					ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.30f, 1.0f), "%s", LOC("coexist.yielded_to_tts"));
				} else {
					ImGui::TextColored(ImVec4(0.38f, 0.88f, 0.65f, 1.0f), "%s", LOC("coexist.overriding_tts"));
				}
				if (m_hasActiveDraft) {
					ImGui::SameLine();
					if (FTS_WIDGET(9, ImGui::Checkbox(LOC("coexist.override_tts"), &m_draft.overrideTts))) {
						PublishLiveDraft();
						Gameplay::WeaponStateTracker::Get().MarkDirty();
					}
					HelpMarker("coexist.override_tts.tip");
				}
			}
		}

		// Row 3: High-frequency preview, alignment & independent dockable 3D Preview Window toolbar
		if (ctx.hasGun) {
			if (ImGui::Checkbox(LOC("chk.force_ads"), &m_forceAimWhileOpen)) {
				m_adsForcedByWorkbench = m_forceAimWhileOpen;
				const bool wantAds = IsMenuOpen() && m_forceAimWhileOpen;
				Gameplay::ScopeStanceMachine::Get().SetForceAimInEditor(wantAds);
				if (auto* task = F4SE::GetTaskInterface()) {
					task->AddTask([wantAds]() {
						if (auto* player = RE::PlayerCharacter::GetSingleton()) {
							player->SetInIronSightsImpl(wantAds);
						}
					});
				}
			}
			HelpMarker("chk.force_ads.tip");
			ImGui::SameLine();

			auto globalCfg = Gameplay::ScopeRepository::Get().GetGlobalConfig();
			bool autoAds = globalCfg.autoForceAdsInWorkbench;
			if (ImGui::Checkbox(LOC("chk.auto_ads"), &autoAds)) {
				globalCfg.autoForceAdsInWorkbench = autoAds;
				if (!Gameplay::ScopeRepository::Get().SaveGlobalConfig(globalCfg)) {
					SetStatusBanner(LOC("msg.save_failed"), BannerLevel::kError);
				} else {
					SetStatusBanner(LOC("msg.global_saved"), BannerLevel::kInfo);
				}
			}
			HelpMarker("chk.auto_ads.tip");
			ImGui::SameLine();
		}

		ImGui::Checkbox(LOC("chk.align_cross"), &m_alignmentGuide.enabled);
		HelpMarker("chk.align_cross.tip");
		ImGui::SameLine();
		if (ImGui::SmallButton(LOC("align.style_btn"))) {
			ImGui::OpenPopup("FTSAlignStylePopup");
		}
		DrawAlignmentStylePopup();

		if (ctx.hasGun && m_hasActiveDraft) {
			ImGui::SameLine();
			if (m_preview3DWindowOpen) {
				ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.52f, 0.72f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.60f, 0.82f, 1.0f));
			}
			if (ImGui::SmallButton(LOC("btn.toggle_3d_preview"))) {
				m_preview3DWindowOpen = !m_preview3DWindowOpen;
				if (m_preview3DWindowOpen) {
					m_focusPreview3DWindow = true;
				}
			}
			if (m_preview3DWindowOpen) {
				ImGui::PopStyleColor(2);
			}
			HelpMarker("btn.toggle_3d_preview.tip");
		}

		if (ctx.hasGun && m_hasActiveDraft && m_draft.IsModernEspFree() &&
			m_draft.GetChannelCount() < Foundation::ScopeConfig::kMaxChannels) {
			ImGui::SameLine();
			if (ImGui::SmallButton(LOC("btn.add_channel"))) {
				ImGui::OpenPopup("FTSAddChannelPopup");
			}
			HelpMarker("btn.add_channel.tip");

			if (ImGui::BeginPopup("FTSAddChannelPopup")) {
				const auto liveDiag = Gameplay::ScopeStanceMachine::Get().GetDiagnostics();
				if (ImGui::Selectable(LOC("channel.preset_canted"))) {
					Foundation::OpticChannelConfig ch{};
					ch.label = LOC("channel.name_canted");
					ch.optics.minZoom = 1.25f;
					ch.optics.maxZoom = 2.50f;
					ch.optics.initialZoom = 1.50f;
					ch.zoomData.offsetMode = Foundation::ZoomOffsetMode::kRelativeDelta;
					ch.stanceRules.useEyeboxCylinderGate = true;
					ch.stanceRules.baselineRollDegrees = (std::abs(liveDiag.currentSignedRollDegrees) >= 15.0f)
						? std::clamp(std::round(liveDiag.currentSignedRollDegrees * 10.0f) * 0.1f, -75.0f, 75.0f)
						: 45.0f;
					m_draft.extraChannels.push_back(std::move(ch));
					m_editingChannelIndex = m_draft.GetChannelCount() - 1u;
					PublishLiveDraft();
					ImGui::CloseCurrentPopup();
				}
				if (ImGui::Selectable(LOC("channel.preset_piggyback"))) {
					Foundation::OpticChannelConfig ch{};
					ch.label = LOC("channel.name_piggyback");
					ch.optics.minZoom = 1.00f;
					ch.optics.maxZoom = 2.00f;
					ch.optics.initialZoom = 1.25f;
					ch.zoomData.offsetMode = Foundation::ZoomOffsetMode::kRelativeDelta;
					ch.stanceRules.useEyeboxCylinderGate = true;
					ch.stanceRules.baselineRollDegrees = 0.0f;
					m_draft.extraChannels.push_back(std::move(ch));
					m_editingChannelIndex = m_draft.GetChannelCount() - 1u;
					PublishLiveDraft();
					ImGui::CloseCurrentPopup();
				}
				if (ImGui::Selectable(LOC("channel.preset_coaxial"))) {
					Foundation::OpticChannelConfig ch{};
					ch.label = LOC("channel.name_coaxial");
					ch.meshRules = m_draft.meshRules;
					ch.zoomData = m_draft.zoomData;
					ch.optics = m_draft.optics;
					ch.optics.minZoom = 1.00f;
					ch.optics.maxZoom = 2.00f;
					ch.optics.initialZoom = 1.25f;
					ch.stanceRules.useEyeboxCylinderGate = m_draft.stanceRules.useEyeboxCylinderGate;
					ch.stanceRules.baselineRollDegrees = m_draft.stanceRules.baselineRollDegrees;
					m_draft.extraChannels.push_back(std::move(ch));
					m_editingChannelIndex = m_draft.GetChannelCount() - 1u;
					PublishLiveDraft();
					ImGui::CloseCurrentPopup();
				}
				ImGui::EndPopup();
			}
		}
	}

	void ImGuiManager::DrawChannelSwitcherBar(const Gameplay::EquippedWeaponContext& ctx)
	{
		if (!ctx.hasGun || !m_hasActiveDraft || m_draft.GetChannelCount() <= 1u) {
			m_editingChannelIndex = 0;
			return;
		}

		const std::size_t count = m_draft.GetChannelCount();
		if (m_editingChannelIndex >= count) {
			m_editingChannelIndex = 0;
		}
		const auto diag = Gameplay::ScopeStanceMachine::Get().GetDiagnostics();

		ImGui::Spacing();
		ImGui::TextDisabled("%s", LOC("channel.bar_label"));
		for (std::size_t i = 0; i < count; ++i) {
			ImGui::SameLine();
			const std::string& rawLbl = m_draft.GetChannelLabel(i);
			const std::string displayLbl = rawLbl.empty()
				? (i == 0 ? std::string(LOC("channel.primary_default")) : std::format("#{}", i + 1))
				: rawLbl;
			const bool isRuntimeActive = (diag.activeChannelIndex == static_cast<std::uint32_t>(i));
			const bool isSelected = (m_editingChannelIndex == i);
			const std::string btnText = std::format("{}. {}{}###ch_btn_{}", i + 1, displayLbl, isRuntimeActive ? " *" : "", i);

			if (isSelected) {
				ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.50f, 0.78f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.30f, 0.58f, 0.86f, 1.0f));
			}
			if (ImGui::SmallButton(btnText.c_str())) {
				m_editingChannelIndex = i;
			}
			if (isSelected) {
				ImGui::PopStyleColor(2);
			}
		}

		// Inline compact slot label + Force-ADS preview lock + remove button for secondary slots
		ImGui::SameLine();
		ImGui::SetNextItemWidth(115.0f);
		if (ImGui::InputTextWithHint("##chlabel", LOC("channel.label_hint"), &m_draft.GetChannelLabel(m_editingChannelIndex))) {
			PublishLiveDraft();
		}
		if (m_forceAimWhileOpen) {
			ImGui::SameLine();
			ImGui::Checkbox(LOC("channel.lock_preview"), &m_lockPreviewToEditingChannel);
		}
		if (m_editingChannelIndex > 0) {
			ImGui::SameLine();
			if (ImGui::SmallButton(LOC("channel.remove"))) {
				m_draft.extraChannels.erase(
					m_draft.extraChannels.begin() + static_cast<std::ptrdiff_t>(m_editingChannelIndex - 1u));
				m_editingChannelIndex = std::min(m_editingChannelIndex, m_draft.GetChannelCount() - 1u);
				PublishLiveDraft();
			}
		}
	}

	void ImGuiManager::RenderAlignmentGuideOverlay()
	{
		if (!IsMenuOpen() || !m_alignmentGuide.enabled) {
			return;
		}

		const auto* viewport = ImGui::GetMainViewport();
		if (!viewport || viewport->Size.x <= 0.0f || viewport->Size.y <= 0.0f) {
			return;
		}

		const ImVec2 center = viewport->GetCenter();
		const float halfWidth = m_alignmentGuide.fullScreen
			? (viewport->Size.x * 0.5f)
			: std::min(40.0f, viewport->Size.x * 0.5f);
		const float halfHeight = m_alignmentGuide.fullScreen
			? (viewport->Size.y * 0.5f)
			: std::min(40.0f, viewport->Size.y * 0.5f);

		const ImVec2 left(center.x - halfWidth, center.y);
		const ImVec2 right(center.x + halfWidth, center.y);
		const ImVec2 top(center.x, center.y - halfHeight);
		const ImVec2 bottom(center.x, center.y + halfHeight);

		auto* drawList = ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
		if (!drawList) {
			return;
		}
		const auto stroke = [drawList](ImVec2 start, ImVec2 end, ImU32 col, float thickness) {
			drawList->PathLineTo(start);
			drawList->PathLineTo(end);
			drawList->PathStroke(col, ImDrawFlags_None, thickness);
		};

		const ImVec4 fgVec(
			m_alignmentGuide.color[0],
			m_alignmentGuide.color[1],
			m_alignmentGuide.color[2],
			m_alignmentGuide.color[3]);
		const ImU32 outlineCol = ImGui::ColorConvertFloat4ToU32(ImVec4(0.0f, 0.0f, 0.0f, fgVec.w));
		const ImU32 lineCol = ImGui::ColorConvertFloat4ToU32(fgVec);

		stroke(left, right, outlineCol, m_alignmentGuide.thickness + 2.0f);
		stroke(top, bottom, outlineCol, m_alignmentGuide.thickness + 2.0f);
		stroke(left, right, lineCol, m_alignmentGuide.thickness);
		stroke(top, bottom, lineCol, m_alignmentGuide.thickness);
	}

	void ImGuiManager::Draw3DPreviewWindow(const Gameplay::EquippedWeaponContext& ctx)
	{
		const auto& io = ImGui::GetIO();
		constexpr float kDefaultPreviewW = 540.0f;
		constexpr float kDefaultPreviewH = 560.0f;
		const float defaultX = 24.0f;
		const float defaultY = (io.DisplaySize.y > kDefaultPreviewH + 48.0f) ? ((io.DisplaySize.y - kDefaultPreviewH) * 0.5f) : 24.0f;
		ImGui::SetNextWindowSize(ImVec2(kDefaultPreviewW, kDefaultPreviewH), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowPos(ImVec2(defaultX, defaultY), ImGuiCond_FirstUseEver);
		if (m_focusPreview3DWindow) {
			ImGui::SetNextWindowFocus();
			m_focusPreview3DWindow = false;
		}

		const std::string title = std::format("{}###FTS3DPreviewWindow", LOC("preview3d.header"));
		if (ImGui::Begin(title.c_str(), &m_preview3DWindowOpen)) {
			if (!ctx.hasGun || !m_hasActiveDraft) {
				ImGui::TextDisabled("%s", LOC("empty.need_patch"));
			} else {
				auto ch = GetEditingChannel();
				if (m_preview3DWidget.DrawWidget(
						m_device,
						m_context,
						m_boundWeaponKey,
						m_editingChannelIndex,
						m_cachedMeshGen,
						m_cachedMeshes,
						m_cachedPreviewSpace,
						ch,
						m_externalHoveredMeshPath,
						m_hoveredMeshPath,
						m_hoveredIslandNodePath,
						m_hoveredIslandId,
						m_selectedInspectSubmeshPath)) {
					PublishLiveDraft();
				}
			}
		}
		ImGui::End();
	}

	void ImGuiManager::DrawBottomActionFooter(const Gameplay::EquippedWeaponContext& ctx)
	{
		if (!m_statusBanner.empty()) {
			ImVec4 bannerCol(0.75f, 0.80f, 0.85f, 1.0f);
			switch (m_statusBannerLevel) {
			case BannerLevel::kSuccess: bannerCol = ImVec4(0.35f, 0.92f, 0.50f, 1.0f); break;
			case BannerLevel::kWarning: bannerCol = ImVec4(1.00f, 0.74f, 0.28f, 1.0f); break;
			case BannerLevel::kError:   bannerCol = ImVec4(0.98f, 0.36f, 0.36f, 1.0f); break;
			case BannerLevel::kInfo:
			default:                    break;
			}
			ImGui::TextColored(bannerCol, "%s", m_statusBanner.c_str());
		}

		if (!ctx.hasGun || !m_hasActiveDraft) {
			return;
		}

		const auto& style = ImGui::GetStyle();
		const char* deleteLbl = m_confirmDeletePending ? LOC("btn.delete_confirm") : LOC("btn.delete");
		const char* revertLbl = m_confirmDiscardPending ? LOC("btn.revert_confirm") : LOC("btn.revert");
		const char* saveLbl = LOC("btn.save");

		const float padX = style.FramePadding.x * 2.0f + 16.0f;
		const float revertW = std::max(90.0f, ImGui::CalcTextSize(revertLbl).x + padX);
		const float saveW = std::max(100.0f, ImGui::CalcTextSize(saveLbl).x + padX);
		const float btnH = 30.0f;

		// Left side: destructive delete action (with 2-step confirmation + cancel)
		if (!m_boundConfigKey.empty() && !m_draft.sourceFilePath.empty()) {
			if (!m_confirmDeletePending) {
				if (FTS_WIDGET(5, ImGui::Button(deleteLbl, ImVec2(0.0f, btnH)))) {
					m_confirmDeletePending = true;
					m_confirmDiscardPending = false;
				}
			} else {
				ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.72f, 0.18f, 0.18f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.84f, 0.24f, 0.24f, 1.0f));
				if (FTS_WIDGET(6, ImGui::Button(deleteLbl, ImVec2(0.0f, btnH)))) {
					const auto saved = Gameplay::ScopeRepository::Get().GetConfigByKey(m_boundConfigKey);
					if (!saved || saved->sourceFilePath != m_draft.sourceFilePath ||
						!Gameplay::ScopeRepository::Get().DeleteScopeConfig(m_boundConfigKey)) {
						m_confirmDeletePending = false;
						SetStatusBanner(LOC("msg.operation_failed"), BannerLevel::kError);
						ImGui::PopStyleColor(2);
						return;
					}
					m_confirmDeletePending = false;
					m_confirmDiscardPending = false;
					m_draftDirty = false;
					m_hasActiveDraft = false;
					m_boundConfigKey.clear();
					Gameplay::ScopeStanceMachine::Get().SetAuthoringDraft(std::nullopt);
					Gameplay::WeaponStateTracker::Get().MarkDirty();
					SetStatusBanner(LOC("msg.deleted"), BannerLevel::kWarning);
					ImGui::PopStyleColor(2);
					return;
				}
				ImGui::PopStyleColor(2);
				if (ImGui::IsItemHovered()) {
					ImGui::SetTooltip("%s", m_draft.sourceFilePath.c_str());
				}
				ImGui::SameLine();
				if (FTS_WIDGET(7, ImGui::Button(LOC("btn.cancel"), ImVec2(0.0f, btnH)))) {
					m_confirmDeletePending = false;
				}
			}
			ImGui::SameLine();
		}

		// Right side: responsive right-aligned Discard (2-step when dirty) & Save buttons
		const float cancelDiscardW = m_confirmDiscardPending ? (ImGui::CalcTextSize(LOC("btn.cancel")).x + padX + style.ItemSpacing.x) : 0.0f;
		const float rightBlockW = cancelDiscardW + revertW + style.ItemSpacing.x + saveW;
		const float targetRightX = ImGui::GetContentRegionMax().x - rightBlockW;
		if (targetRightX > ImGui::GetCursorPosX()) {
			ImGui::SetCursorPosX(targetRightX);
		}

		if (m_confirmDiscardPending) {
			if (ImGui::Button(LOC("btn.cancel"), ImVec2(0.0f, btnH))) {
				m_confirmDiscardPending = false;
			}
			ImGui::SameLine();
			ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.68f, 0.42f, 0.14f, 1.0f));
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.80f, 0.50f, 0.18f, 1.0f));
		}
		if (FTS_WIDGET(3, ImGui::Button(revertLbl, ImVec2(revertW, btnH)))) {
			if (m_draftDirty && !m_confirmDiscardPending) {
				m_confirmDiscardPending = true;
				m_confirmDeletePending = false;
			} else {
				if (!m_draft.sourceFilePath.empty() && !m_boundConfigKey.empty() &&
					!Gameplay::ScopeRepository::Get().ReloadSingleConfig(m_boundConfigKey)) {
					SetStatusBanner(LOC("msg.operation_failed"), BannerLevel::kError);
					if (m_confirmDiscardPending) {
						ImGui::PopStyleColor(2);
					}
					return;
				}
				m_draft = {};
				m_hasActiveDraft = false;
				m_boundWeaponKey.clear();
				m_draftDirty = false;
				m_confirmDeletePending = false;
				m_confirmDiscardPending = false;
				m_boundConfigKey.clear();
				Gameplay::ScopeStanceMachine::Get().SetAuthoringDraft(std::nullopt);
				Gameplay::WeaponStateTracker::Get().MarkDirty();
				SetStatusBanner(LOC("msg.reverted"), BannerLevel::kInfo);
			}
		}
		if (m_confirmDiscardPending) {
			ImGui::PopStyleColor(2);
		}

		ImGui::SameLine();
		const bool highlightSave = m_draftDirty;
		if (highlightSave) {
			ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.56f, 0.34f, 0.95f));
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.68f, 0.42f, 1.00f));
		}
		if (FTS_WIDGET(4, ImGui::Button(saveLbl, ImVec2(saveW, btnH)))) {
			if (Gameplay::ScopeRepository::Get().SaveScopeConfig(m_draft)) {
				m_draftDirty = false;
				m_confirmDeletePending = false;
				m_confirmDiscardPending = false;
				m_boundConfigKey = m_draft.ConfigKey();
				// Keep the saved draft pinned for the current generation while WeaponStateTracker refreshes
				// matchedConfig on the main thread, preventing any 1-frame ZoomData revert flash.
				Gameplay::ScopeStanceMachine::Get().SetAuthoringDraft(m_draft, m_boundGeneration);
				Gameplay::WeaponStateTracker::Get().MarkDirty();
				SetStatusBanner(
					LocalizationManager::Get().TrFormat("msg.saved", m_draft.sourceFilePath),
					BannerLevel::kSuccess);
			} else {
				SetStatusBanner(LOC("msg.save_failed"), BannerLevel::kError);
			}
		}
		if (highlightSave) {
			ImGui::PopStyleColor(2);
		}
	}
}
