#include "ScopeCommon.hlsli"

// Optimized Legacy 2D Fullscreen Scope Shader (maintains visual compatibility with 0.10.3 LegacyMode=true FTS_* patches)
float4 main(
	float4 svPos : SV_POSITION,
	float2 uv    : TEXCOORD0) : SV_Target
{
	if ((g_Flags & FTS_FLAG_ENABLE_MERGE) == 0u)
	{
		discard;
	}

	float2 screenUV = svPos.xy * g_InvScreenSize;
	float zScale = max(g_ZMoveFactor, 0.25f);
	float radiusUV = max(g_LensRadiusUV / zScale, 1e-4f);
	// Evaluate both circular and rectangular 2D masks in aspect-corrected isotropic space (1080p vertical reference)
	// so square/rectangular 2D scopes never stretch horizontally on 21:9 or 32:9 ultrawide displays.
	float2 isoDelta = AspectCorrectDelta(screenUV - g_ScopeCenterUV) - g_ScopeOffsetUV;

	bool inside = false;
	if ((g_Flags & FTS_FLAG_IS_CIRCLE) != 0u)
	{
		inside = dot(isoDelta, isoDelta) <= (radiusUV * radiusUV);
	}
	else
	{
		float2 halfExt = (g_ScopeRectUV.zw * 0.5f) / zScale;
		float2 d = abs(isoDelta);
		inside = (d.x <= halfExt.x) && (d.y <= halfExt.y);
	}

	if (!inside)
	{
		discard;
	}

	const float fadeAlpha = saturate(g_TransitionAlpha);
	if (fadeAlpha <= 1e-4f)
	{
		discard;
	}

	float3 color;
	if ((g_Flags & FTS_FLAG_ENABLE_THERMAL) != 0u)
	{
		color = ApplyThermalVisionFTS(screenUV);
	}
	else
	{
		color = SampleMagnifiedScene(screenUV);
		if ((g_Flags & FTS_FLAG_ENABLE_NV) != 0u)
		{
			color = ApplyNightVision(color, screenUV).rgb;
		}
	}

	float eyebox = ComputeEyeboxShadow(screenUV);
	color *= eyebox;
	float4 finalColor = CompositeReticle(color, screenUV);
	return float4(finalColor.rgb, fadeAlpha);
}
