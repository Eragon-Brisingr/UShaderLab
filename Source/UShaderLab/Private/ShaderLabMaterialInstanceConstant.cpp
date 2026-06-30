// Copyright FlecsProj. All Rights Reserved.

#include "ShaderLabMaterialInstanceConstant.h"

#include "Materials/Material.h"
#include "ShaderLabMaterialRegistry.h"
#include "UObject/Package.h"

bool UShaderLabMaterialInstanceConstant::HasOverridenBaseProperties() const
{
	// Force a self-contained permutation only at the ROOT — where our immediate parent is a ShaderLab
	// in-memory /Script base material (which has no serialized shader map). For child instances (parent
	// is another instance) fall through to stock behavior so they DEFER to and SHARE the root's shader
	// map — this is what bounds the shader-map count (no combinatorial explosion across variants).
	//
	// The condition compares the parent's package against the ShaderLab /Script package POINTER (not a
	// string name): a non-instance parent in that exact package is one of our bases.
	if (const UMaterial* BaseMaterial = Cast<UMaterial>(Parent))
	{
		if (BaseMaterial->GetOutermost() == FShaderLabMaterialRegistry::Get().GetPackage())
		{
			return true;
		}
	}

	return Super::HasOverridenBaseProperties();
}
