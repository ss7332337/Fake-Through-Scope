#include "compat/RELIDManager.h"

namespace FTS::Compat
{
	RELIDManager& RELIDManager::Get() noexcept
	{
		static RELIDManager instance;
		return instance;
	}

	bool RELIDManager::Initialize()
	{
		if (m_initialized) {
			return m_profile != Foundation::RuntimeProfile::kUnsupported;
		}

		const auto ver = REX::FModule::GetExecutingModule().GetFileVersion();
		const Foundation::RuntimeVersion tuple{
			static_cast<std::uint16_t>(ver.major()),
			static_cast<std::uint16_t>(ver.minor()),
			static_cast<std::uint16_t>(ver.patch()),
			static_cast<std::uint16_t>(ver.build())
		};

		m_profile = Foundation::ClassifyRuntime(tuple, false);
		m_idTable.clear();

		switch (m_profile) {
		case Foundation::RuntimeProfile::kOG:
			BuildTableOG();
			break;
		case Foundation::RuntimeProfile::kNG:
			BuildTableNG();
			break;
		case Foundation::RuntimeProfile::kAE:
			BuildTableAE();
			break;
		default:
			logger::critical("RELIDManager: unsupported runtime {}.{}.{}.{}",
				tuple[0], tuple[1], tuple[2], tuple[3]);
			return false;
		}

		m_initialized = true;
		logger::info("RELIDManager initialized for {} ({} registered IDs)",
			GetProfileName(), m_idTable.size());
		return true;
	}

	void RELIDManager::BuildTableOG()
	{
		// Fallout 4 OG 1.10.163.0 verified IDs
		m_idTable[RELID::kPCUpdateMainThread] = 1134912;
		m_idTable[RELID::kDrawWorld_Render_UI] = 1130087;
		m_idTable[RELID::kImageSpaceManager_RenderEffectRange] = 459505;
		m_idTable[RELID::kUI_ScreenSpace_RenderMenus] = 230711;
		m_idTable[RELID::kAdjustedWorldFOV] = 703584;
		m_idTable[RELID::kAdjustedFirstPersonFOV] = 21180;
		m_idTable[RELID::kDrawWorld1stPersonCamera] = 380177;
		m_idTable[RELID::kBSBatchRenderer_Draw] = 1152191;
		m_idTable[RELID::kPtr_DrawWorldShadowNode] = 1327069;
		m_idTable[RELID::kRenderer_DrawTriShape] = 763320;
		m_idTable[RELID::kRenderer_DrawTriShapeIndexed] = 1533773;
		m_idTable[RELID::kRenderer_DrawTriShapeLargeIndices] = 815221;
		m_idTable[RELID::kRenderer_DrawInstancedTriShape] = 1240292;
		m_idTable[RELID::kRenderer_DrawDynamicTriShape] = 891634;
		m_idTable[RELID::kRenderer_ProcessCommandBuffer] = 673619;
	}

	void RELIDManager::BuildTableNG()
	{
		// Fallout 4 NG 1.10.984.0 verified IDs
		m_idTable[RELID::kPCUpdateMainThread] = 2233008;
		m_idTable[RELID::kDrawWorld_Render_UI] = 2318322;
		m_idTable[RELID::kImageSpaceManager_RenderEffectRange] = 2316593;
		m_idTable[RELID::kUI_ScreenSpace_RenderMenus] = 2284762;
		m_idTable[RELID::kAdjustedWorldFOV] = 2677956;
		m_idTable[RELID::kAdjustedFirstPersonFOV] = 2677957;
		m_idTable[RELID::kDrawWorld1stPersonCamera] = 2712915;
		m_idTable[RELID::kBSBatchRenderer_Draw] = 2318696;
		m_idTable[RELID::kPtr_DrawWorldShadowNode] = 2712479;
		m_idTable[RELID::kRenderer_DrawTriShape] = 2276846;
		m_idTable[RELID::kRenderer_DrawTriShapeIndexed] = 2276847;
		m_idTable[RELID::kRenderer_DrawTriShapeLargeIndices] = 2276848;
		m_idTable[RELID::kRenderer_DrawInstancedTriShape] = 2276849;
		m_idTable[RELID::kRenderer_DrawDynamicTriShape] = 2276857;
		m_idTable[RELID::kRenderer_ProcessCommandBuffer] = 2276979;
	}

	void RELIDManager::BuildTableAE()
	{
		// Fallout 4 AE 1.11.240.0 verified IDs
		m_idTable[RELID::kPCUpdateMainThread] = 2233008;
		m_idTable[RELID::kDrawWorld_Render_UI] = 2318322;
		m_idTable[RELID::kImageSpaceManager_RenderEffectRange] = 2316593;
		m_idTable[RELID::kUI_ScreenSpace_RenderMenus] = 2284762;
		m_idTable[RELID::kAdjustedWorldFOV] = 4784624;
		m_idTable[RELID::kAdjustedFirstPersonFOV] = 4784625;
		m_idTable[RELID::kDrawWorld1stPersonCamera] = 2712915;
		m_idTable[RELID::kBSBatchRenderer_Draw] = 2318696;
		m_idTable[RELID::kPtr_DrawWorldShadowNode] = 2712479;
		m_idTable[RELID::kRenderer_DrawTriShape] = 2276846;
		m_idTable[RELID::kRenderer_DrawTriShapeIndexed] = 2276847;
		m_idTable[RELID::kRenderer_DrawTriShapeLargeIndices] = 2276848;
		m_idTable[RELID::kRenderer_DrawInstancedTriShape] = 2276849;
		m_idTable[RELID::kRenderer_DrawDynamicTriShape] = 2276857;
		m_idTable[RELID::kRenderer_ProcessCommandBuffer] = 2276979;
	}

	std::uint64_t RELIDManager::GetID(RELID id) const noexcept
	{
		const auto it = m_idTable.find(id);
		return it != m_idTable.end() ? it->second : 0;
	}

	bool RELIDManager::HasID(RELID id) const noexcept
	{
		return GetID(id) != 0;
	}

	std::uintptr_t RELIDManager::GetAddress(RELID id) const noexcept
	{
		const auto rawId = GetID(id);
		if (rawId == 0) {
			return 0;
		}
		REL::Relocation<std::uintptr_t> reloc{ REL::ID(rawId) };
		return reloc.address();
	}
}
