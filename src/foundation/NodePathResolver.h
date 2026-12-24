#pragma once

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace FTS::Foundation
{
	struct NodePathSegment
	{
		std::string name;
		std::size_t duplicateIndex{ 0 }; // Disambiguates duplicate sibling node names (e.g. "Glass:0#1")
	};

	// Parse "P-Scope/ScopeRoot/Glass:0#1" into segments.
	[[nodiscard]] inline std::vector<NodePathSegment> ParseNodePath(std::string_view relativePath)
	{
		std::vector<NodePathSegment> segments;
		std::size_t pos = 0;
		while (pos < relativePath.size()) {
			const auto slash = relativePath.find('/', pos);
			const auto token = relativePath.substr(pos, slash == std::string_view::npos ? std::string_view::npos : slash - pos);
			if (!token.empty()) {
				NodePathSegment seg{};
				const auto hashPos = token.rfind('#');
				if (hashPos != std::string_view::npos && hashPos + 1 < token.size()) {
					std::size_t parsedIdx = 0;
					const auto numPart = token.substr(hashPos + 1);
					const auto res = std::from_chars(numPart.data(), numPart.data() + numPart.size(), parsedIdx);
					if (res.ec == std::errc{} && res.ptr == numPart.data() + numPart.size()) {
						seg.name = std::string(token.substr(0, hashPos));
						seg.duplicateIndex = parsedIdx;
					} else {
						seg.name = std::string(token);
					}
				} else {
					seg.name = std::string(token);
				}
				segments.push_back(std::move(seg));
			}
			if (slash == std::string_view::npos) {
				break;
			}
			pos = slash + 1;
		}
		return segments;
	}

	[[nodiscard]] inline std::string FormatNodePath(const std::vector<NodePathSegment>& segments)
	{
		std::string out;
		for (std::size_t i = 0; i < segments.size(); ++i) {
			if (i > 0) {
				out.push_back('/');
			}
			out += segments[i].name;
			if (segments[i].duplicateIndex > 0) {
				out += std::format("#{}", segments[i].duplicateIndex);
			}
		}
		return out;
	}

	// Generic tree trait adapter: works on both RE::NiAVObject in production and MockNode in unit tests.
	template <class NodeT, class GetNameFn, class GetChildCountFn, class GetChildAtFn>
	[[nodiscard]] NodeT* ResolveRelativeNodePath(
		NodeT* root,
		std::string_view relativePath,
		GetNameFn&& getName,
		GetChildCountFn&& getChildCount,
		GetChildAtFn&& getChildAt)
	{
		if (!root) {
			return nullptr;
		}
		if (relativePath.empty() || relativePath == ".") {
			return root;
		}

		const auto segments = ParseNodePath(relativePath);
		if (segments.empty()) {
			return nullptr;
		}

		NodeT* current = root;
		for (const auto& seg : segments) {
			NodeT* matchedChild = nullptr;
			std::size_t sameNameSeen = 0;
			const std::size_t count = getChildCount(current);
			for (std::size_t i = 0; i < count; ++i) {
				NodeT* child = getChildAt(current, i);
				if (!child) {
					continue;
				}
				if (getName(child) == seg.name) {
					if (sameNameSeen == seg.duplicateIndex) {
						matchedChild = child;
						break;
					}
					++sameNameSeen;
				}
			}
			if (!matchedChild) {
				return nullptr;
			}
			current = matchedChild;
		}
		return current;
	}

	template <class NodeT, class GetParentFn, class GetNameFn, class GetChildCountFn, class GetChildAtFn>
	[[nodiscard]] std::string BuildRelativeNodePath(
		const NodeT* root,
		const NodeT* target,
		GetParentFn&& getParent,
		GetNameFn&& getName,
		GetChildCountFn&& getChildCount,
		GetChildAtFn&& getChildAt)
	{
		if (!root || !target) {
			return {};
		}
		if (root == target) {
			return ".";
		}

		std::vector<NodePathSegment> reversed;
		const NodeT* cur = target;
		while (cur && cur != root) {
			const NodeT* parent = getParent(cur);
			if (!parent) {
				return {}; // Target is not a descendant of root
			}
			const std::string_view curName = getName(cur);
			std::size_t dupIndex = 0;
			const std::size_t siblingCount = getChildCount(parent);
			for (std::size_t i = 0; i < siblingCount; ++i) {
				const NodeT* sib = getChildAt(parent, i);
				if (!sib) {
					continue;
				}
				if (sib == cur) {
					break;
				}
				if (getName(sib) == curName) {
					++dupIndex;
				}
			}
			reversed.push_back({ std::string(curName), dupIndex });
			cur = parent;
		}

		if (cur != root) {
			return {};
		}
		std::reverse(reversed.begin(), reversed.end());
		return FormatNodePath(reversed);
	}

	// Checks whether a path segment name represents an optic/scope attachment root that can be relocated
	// across different weapon receivers or risers (e.g. P-Receiver/Riser/P-Scope/Glass:0).
	[[nodiscard]] inline bool IsOpticSubtreeAnchorName(std::string_view name) noexcept
	{
		auto equalsCI = [](std::string_view a, std::string_view b) noexcept {
			if (a.size() != b.size()) {
				return false;
			}
			for (std::size_t i = 0; i < a.size(); ++i) {
				const char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
				const char cb = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
				if (ca != cb) {
					return false;
				}
			}
			return true;
		};

		return equalsCI(name, "P-Scope") ||
		       equalsCI(name, "P-Optic") ||
		       equalsCI(name, "P-Sight") ||
		       equalsCI(name, "P-Rail") ||
		       equalsCI(name, "ScopeAiming") ||
		       equalsCI(name, "ScopeNormal");
	}

	// Resolves `relativePath` directly from `root`, falling back to optic-subtree-relative matching
	// when a reusable OMOD patch authored on one receiver/weapon is mounted under a different receiver or riser.
	template <class NodeT, class GetNameFn, class GetChildCountFn, class GetChildAtFn>
	[[nodiscard]] NodeT* ResolveRelativeNodePathWithOpticFallback(
		NodeT* root,
		std::string_view relativePath,
		GetNameFn&& getName,
		GetChildCountFn&& getChildCount,
		GetChildAtFn&& getChildAt)
	{
		if (auto* direct = ResolveRelativeNodePath<NodeT>(root, relativePath, getName, getChildCount, getChildAt)) {
			return direct;
		}
		if (!root || relativePath.empty() || relativePath == ".") {
			return nullptr;
		}

		const auto segments = ParseNodePath(relativePath);
		if (segments.size() < 2) {
			return nullptr;
		}

		std::size_t anchorIdx = segments.size();
		for (std::size_t i = 0; i < segments.size(); ++i) {
			if (IsOpticSubtreeAnchorName(segments[i].name)) {
				anchorIdx = i;
				break;
			}
		}
		if (anchorIdx >= segments.size()) {
			return nullptr;
		}

		const std::string& anchorName = segments[anchorIdx].name;
		std::string suffixPath;
		if (anchorIdx + 1 < segments.size()) {
			std::vector<NodePathSegment> tail(segments.begin() + static_cast<std::ptrdiff_t>(anchorIdx + 1), segments.end());
			suffixPath = FormatNodePath(tail);
		}

		auto equalsCI = [](std::string_view a, std::string_view b) noexcept {
			if (a.size() != b.size()) {
				return false;
			}
			for (std::size_t i = 0; i < a.size(); ++i) {
				const char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
				const char cb = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
				if (ca != cb) {
					return false;
				}
			}
			return true;
		};

		NodeT* found = nullptr;
		auto dfs = [&](auto& self, NodeT* node, std::size_t depth) -> void {
			if (!node || found || depth > 12) {
				return;
			}
			if (depth > 0 && equalsCI(getName(node), anchorName)) {
				if (suffixPath.empty()) {
					found = node;
					return;
				}
				if (auto* candidate = ResolveRelativeNodePath<NodeT>(node, suffixPath, getName, getChildCount, getChildAt)) {
					found = candidate;
					return;
				}
			}
			const std::size_t count = getChildCount(node);
			for (std::size_t i = 0; i < count; ++i) {
				if (NodeT* child = getChildAt(node, i)) {
					self(self, child, depth + 1);
					if (found) {
						return;
					}
				}
			}
		};

		dfs(dfs, root, 0);
		return found;
	}
}
