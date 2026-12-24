#include "ScopeCommon.hlsli"

// Dedicated Pixel Shader for captured game 3D weapon carrier meshes with local UV mask clipping enabled.
// Declares float2 TEXCOORD0 so it links with both float2 and float4 TEXCOORD0 game VS outputs.
float4 main(
	float4 svPos : SV_POSITION,
	float2 uv    : TEXCOORD0) : SV_Target
{
	if ((g_Flags & FTS_FLAG_ENABLE_MERGE) == 0u)
	{
		discard;
	}

	const float fadeAlpha = saturate(g_TransitionAlpha);
	if (fadeAlpha <= 1e-4f)
	{
		discard;
	}

	if ((g_Flags & FTS_FLAG_IS_CIRCLE) != 0u)
	{
		float2 d = float2(
			uv.x - 0.5f - g_ScopeOffsetUV.x,
			uv.y - 0.5f + g_ScopeOffsetUV.y);
		float r = max(g_ScopeRectUV.x * 0.5f, 0.001f);
		if (dot(d, d) > r * r)
		{
			discard;
		}
	}
	else
	{
		float4 rect = g_ScopeRectUV + g_ScopeOffsetUV.xyxy;
		if (uv.x < rect.x || uv.y < rect.y ||
			uv.x > rect.z || uv.y > rect.w)
		{
			discard;
		}
	}

	return Evaluate3DLensGlassPixel(svPos.xy, fadeAlpha);
}
