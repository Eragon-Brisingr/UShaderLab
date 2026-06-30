// Copyright FlecsProj. All Rights Reserved.

#include "ShaderLabModel.h"

const FShaderLabProperty* FShaderLabModel::FindProperty(FName InName) const
{
	return Properties.FindByPredicate([InName](const FShaderLabProperty& P) { return P.Name == InName; });
}

bool FShaderLabModel::HasStaticSwitches() const
{
	return Properties.ContainsByPredicate(
		[](const FShaderLabProperty& P) { return P.Type == EShaderLabPropertyType::StaticBool; });
}
