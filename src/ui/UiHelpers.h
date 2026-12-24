#pragma once

#include "foundation/StringUtils.h"
#include "ui/LocalizationManager.h"

#include <Windows.h>
#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace FTS::UI::Detail
{
	inline const char* VirtualKeyLabel(int vk) noexcept
	{
		switch (vk) {
		case -1:
		case 0:          return LOC("settings.key_none");
		case 160:        return "LShift";
		case 161:        return "RShift";
		case 162:        return "LCtrl";
		case 163:        return "RCtrl";
		case 164:        return "LAlt";
		case 165:        return "RAlt";
		case VK_F1:      return "F1";
		case VK_F2:      return "F2";
		case VK_F3:      return "F3";
		case VK_F4:      return "F4";
		case VK_F5:      return "F5";
		case VK_F6:      return "F6";
		case VK_F7:      return "F7";
		case VK_F8:      return "F8";
		case VK_F9:      return "F9";
		case VK_F10:     return "F10";
		case VK_F11:     return "F11";
		case VK_F12:     return "F12";
		case VK_INSERT:  return "Insert";
		case VK_HOME:    return "Home";
		case VK_END:     return "End";
		case VK_PRIOR:   return "PageUp";
		case VK_NEXT:    return "PageDown";
		default:
			if (vk >= 'A' && vk <= 'Z') {
				static thread_local char buf[2]{};
				buf[0] = static_cast<char>(vk);
				buf[1] = '\0';
				return buf;
			}
			return "Key";
		}
	}

	inline void HelpMarker(std::string_view tipKey)
	{
		ImGui::SameLine();
		ImGui::TextDisabled("(?)");
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
			ImGui::BeginTooltip();
			ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
			ImGui::TextUnformatted(LOC(tipKey));
			ImGui::PopTextWrapPos();
			ImGui::EndTooltip();
		}
	}

	inline bool CaseInsensitiveContains(std::string_view haystack, std::string_view needle) noexcept
	{
		return needle.empty() || Foundation::ContainsIgnoreCase(haystack, needle);
	}

	inline std::string MakeFixedLabel(std::string_view locKey, std::string_view fixedId)
	{
		return std::string(LOC(locKey)) + "###" + std::string(fixedId);
	}
}
