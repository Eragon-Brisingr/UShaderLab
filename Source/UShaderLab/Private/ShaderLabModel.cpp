// Copyright UShaderLab. All Rights Reserved.

#include "ShaderLabModel.h"

const FShaderLabProperty* FShaderLabModel::FindProperty(FName InName) const
{
	return Properties.FindByPredicate([InName](const FShaderLabProperty& P) { return P.Name == InName; });
}

const FShaderLabInterpolator* FShaderLabModel::FindInterpolator(FName InName) const
{
	return Interpolators.FindByPredicate([InName](const FShaderLabInterpolator& I) { return I.Name == InName; });
}

const FShaderLabFunction* FShaderLabModel::FindFunction(FName InName) const
{
	return Functions.FindByPredicate([InName](const FShaderLabFunction& F) { return F.Name == InName; });
}

bool FShaderLabModel::HasStaticSwitches() const
{
	return Properties.ContainsByPredicate(
		[](const FShaderLabProperty& P) { return P.Type == EShaderLabPropertyType::StaticBool; });
}
