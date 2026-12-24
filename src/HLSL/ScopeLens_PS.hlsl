#include "ScopeCommon.hlsli"

// Unified Pixel Shader compatible with BOTH:
// 1. Captured game 3D weapon lens BSTriShape VS (outputs SV_POSITION, float4 TEXCOORD0, float4 COLOR1)
// 2. Built-in 3D Hollow Eyepiece Ring + 3D Lens Disc VS (ScopeLens_VS.hlsl)
float4 main(
	float4 svPos  : SV_POSITION,
	float4 uvPart : TEXCOORD0) : SV_Target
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

	// Part 1: Built-in 3D hollow eyepiece metal ring/tube (only in kBuiltinHollowEyepiece mode == 2u;
	// captured game BSGeometry / BSEffectShader VS may pack non-zero data in TEXCOORD0.zw)
	if (g_Mode == 2u && uvPart.z > 0.5f)
	{
		float shade = uvPart.w > 0.0f ? uvPart.w : 1.0f;
		float3 rimRgb = g_RimColor.rgb;
		if ((g_Flags & FTS_FLAG_HDR_LINEAR_OUTPUT) != 0u)
		{
			rimRgb = pow(max(rimRgb, 0.0f), 2.2f);
		}
		return float4(rimRgb * shade, g_RimColor.a * fadeAlpha);
	}

	// Optional local UV mask clipping (for flat quad carrier meshes that rely on circular/rect UV cutout)
	if ((g_Flags & FTS_FLAG_USE_LOCAL_UV_MASK) != 0u)
	{
		if ((g_Flags & FTS_FLAG_IS_CIRCLE) != 0u)
		{
			float2 d = float2(
				uvPart.x - 0.5f - g_ScopeOffsetUV.x,
				uvPart.y - 0.5f + g_ScopeOffsetUV.y);
			float r = max(g_ScopeRectUV.x * 0.5f, 0.001f);
			if (dot(d, d) > r * r)
			{
				discard;
			}
		}
		else
		{
			float4 rect = g_ScopeRectUV + g_ScopeOffsetUV.xyxy;
			if (uvPart.x < rect.x || uvPart.y < rect.y ||
				uvPart.x > rect.z || uvPart.y > rect.w)
			{
				discard;
			}
		}
	}

	// Exact screen-space centripetal pixel magnification
	return Evaluate3DLensGlassPixel(svPos.xy, fadeAlpha);
}
