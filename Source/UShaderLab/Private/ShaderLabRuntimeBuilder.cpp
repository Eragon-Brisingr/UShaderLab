// Copyright UShaderLab. All Rights Reserved.

#include "ShaderLabRuntimeBuilder.h"

#include "Engine/EngineTypes.h"
#include "MaterialDomain.h"
#include "MaterialCachedData.h"
#include "MaterialTypes.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "RenderUtils.h" // Substrate::IsSubstrateEnabled()
#include "ShaderLabModel.h"
#include "ShaderLabSettingsApplier.h"

DEFINE_LOG_CATEGORY_STATIC(LogShaderLabRuntime, Log, All);

#if !WITH_EDITOR
namespace ShaderLabRuntime_Private
{
	// --- Cooked-runtime shell "connected property" mask (general mechanism; see AIDoc §2.8) ---
	//
	// The base material is a never-rendered, memory-only shell rebuilt at runtime from the .usl WITHOUT an
	// expression graph (ApplySettings only). So its FMaterialCachedExpressionData is null and
	// GetCachedExpressionData() falls back to the shared FMaterialCachedExpressionData::EmptyData -> every
	// runtime query of "is material property X connected" on the shell answers false. That is normally harmless
	// (instances render from their own baked shader map), but the engine's DEFERRED DECAL path is different: it
	// asks the SHELL `IsPropertyConnected(MP_*)` at draw time (DecalRenderingCommon::ComputeDecalBlendDesc) to
	// decide which GBuffer channels the decal writes — an empty mask yields a None descriptor and the decal is
	// silently not drawn (works in-editor, where the shell has the full graph; fails cooked/-game). More domains
	// could hit the same class of runtime connectivity query in future.
	//
	// Fix: give the shell its OWN cached data whose PropertyConnectedMask reflects what the .usl body actually
	// writes, derived from the model (no graph needed). CachedExpressionData is a protected UMaterialInterface
	// member (a TUniquePtr, not a UPROPERTY, so unreachable via FProperty reflection); we reach it with a tiny
	// `using`-re-exposing access lens. This touches only that one data member (identical layout, no added
	// members/vtable), needs zero engine changes, and leaves the shell an ordinary UMaterial.
	struct FCachedExprLens : public UMaterial
	{
		using UMaterialInterface::CachedExpressionData;
	};

	// Output-struct member access in a body ("S.<Field>") -> the EMaterialProperty it feeds. Extensible: add a
	// row when a new output field needs to be reflected into the shell's runtime connectivity.
	struct FFieldToProperty { const TCHAR* Field; EMaterialProperty Property; };
	static const FFieldToProperty GFieldToProperty[] = {
		{ TEXT(".DiffuseAlbedo"),    MP_DiffuseColor },   // Substrate Slab albedo/F0 parameterization
		{ TEXT(".F0"),               MP_SpecularColor },
		{ TEXT(".BaseColor"),        MP_BaseColor },      // legacy (non-Substrate) DefaultLit parameterization
		{ TEXT(".Normal"),           MP_Normal },
		{ TEXT(".Roughness"),        MP_Roughness },
		{ TEXT(".Metallic"),         MP_Metallic },
		{ TEXT(".Specular"),         MP_Specular },
		{ TEXT(".EmissiveColor"),    MP_EmissiveColor },
		{ TEXT(".Color"),            MP_EmissiveColor },  // PostProcess / UI emissive output
		{ TEXT(".Opacity"),          MP_Opacity },
		{ TEXT(".OpacityMask"),      MP_OpacityMask },
		{ TEXT(".AmbientOcclusion"), MP_AmbientOcclusion },
	};

	static void PopulateShellConnectivity(UMaterial& Shell, const FShaderLabModel& Model)
	{
		// A property is "connected" if any pixel body (single Surface or the named Slabs) writes its field.
		auto BodyWrites = [&Model](const TCHAR* Field) -> bool
		{
			if (Model.SurfaceBody.Contains(Field)) { return true; }
			for (const FShaderLabSlab& Slab : Model.Slabs) { if (Slab.Body.Contains(Field)) { return true; } }
			return false;
		};

		FCachedExprLens& Lens = static_cast<FCachedExprLens&>(Shell);
		Lens.CachedExpressionData = MakeUnique<FMaterialCachedExpressionData>(FMaterialCachedExpressionData::EmptyData);
		FMaterialCachedExpressionData& Data = *Lens.CachedExpressionData;

		bool bAny = false;
		for (const FFieldToProperty& Map : GFieldToProperty)
		{
			if (BodyWrites(Map.Field)) { Data.SetPropertyConnected(Map.Property); bAny = true; }
		}
		// Deferred decals hard-fail on an empty descriptor (whole decal dropped); guarantee a minimal non-empty
		// mask for the Decal domain even if field detection missed everything (e.g. body writes via a helper).
		if (!bAny && Model.Settings.Domain == EShaderLabDomain::Decal)
		{
			// Base-color channel differs by scheme: Substrate uses MP_DiffuseColor, legacy MP_BaseColor.
			Data.SetPropertyConnected(Substrate::IsSubstrateEnabled() ? MP_DiffuseColor : MP_BaseColor);
			Data.SetPropertyConnected(MP_Normal);
		}
	}
}
#endif // !WITH_EDITOR

void FShaderLabRuntimeBuilder::ApplySettings(UMaterial& Material, const FShaderLabModel& Model)
{
	switch (Model.Settings.Domain)
	{
	case EShaderLabDomain::PostProcess: Material.MaterialDomain = MD_PostProcess; break;
	case EShaderLabDomain::UI: Material.MaterialDomain = MD_UI; break;
	case EShaderLabDomain::Decal: Material.MaterialDomain = MD_DeferredDecal; break;
	case EShaderLabDomain::Volume: Material.MaterialDomain = MD_Volume; break;
	case EShaderLabDomain::LightFunction: Material.MaterialDomain = MD_LightFunction; break;
	case EShaderLabDomain::Surface:
	default: Material.MaterialDomain = MD_Surface; break;
	}

	switch (Model.Settings.BlendMode)
	{
	case EShaderLabBlendMode::Masked: Material.BlendMode = BLEND_Masked; break;
	case EShaderLabBlendMode::Translucent: Material.BlendMode = BLEND_Translucent; break;
	case EShaderLabBlendMode::Additive: Material.BlendMode = BLEND_Additive; break;
	case EShaderLabBlendMode::Modulate: Material.BlendMode = BLEND_Modulate; break;
	case EShaderLabBlendMode::AlphaComposite: Material.BlendMode = BLEND_AlphaComposite; break;
	case EShaderLabBlendMode::AlphaHoldout: Material.BlendMode = BLEND_AlphaHoldout; break;
	case EShaderLabBlendMode::Opaque:
	default: Material.BlendMode = BLEND_Opaque; break;
	}

	Material.TwoSided = Model.Settings.bTwoSided ? 1 : 0;

	// Legacy (non-Substrate): set the shell's shading model explicitly. A MIC with no ShadingModel override
	// derives its ShadingModels from Parent->GetShadingModels() (UMaterialInstance::UpdateOverridableBaseProperties,
	// MaterialInstance.cpp), so a shell left at the default MSM_DefaultLit would make an SL_UNLIT material's
	// instance render lit and mismatch its baked Unlit shader map. Mirror the editor graph builder's choice
	// (ShaderLabSurfaceEmitter_Legacy.inl). Under Substrate the shading model is driven by the FrontMaterial
	// graph (MSM_FromMaterialExpression), so leave it untouched — matching the Substrate shell's existing behavior.
	if (!Substrate::IsSubstrateEnabled() && Model.Settings.Domain == EShaderLabDomain::Surface)
	{
		const bool bUnlit = !Model.bHasSurface && Model.Slabs.Num() == 1
			&& Model.Slabs[0].BsdfType == EShaderLabBsdfType::Unlit;
		Material.SetShadingModel(bUnlit ? MSM_Unlit : MSM_DefaultLit);
	}

	// Reflected long-tail settings. A failure here means a malformed .usl shipped in the build, so
	// log it loudly. (No usage flags: the base shell is a never-rendered template; usage lives on
	// the instances.)
	TArray<FString> Errors;
	FShaderLabSettingsApplier::ApplyReflectedSettings(Material, Model.RawSettings, Errors);
	for (const FString& Error : Errors)
	{
		UE_LOG(LogShaderLabRuntime, Error, TEXT("ShaderLab runtime settings '%s': %s"), *Model.ShaderName, *Error);
	}

#if !WITH_EDITOR
	// Reflect the body's written properties into the shell's connectivity mask so runtime queries on the shell
	// (notably deferred-decal GBuffer-channel selection) are correct even though the shell has no graph. See the
	// mechanism comment above / AIDoc §2.8. Editor keeps the engine's graph-derived cached data untouched.
	ShaderLabRuntime_Private::PopulateShellConnectivity(Material, Model);
#endif
}
