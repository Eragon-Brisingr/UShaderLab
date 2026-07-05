// Copyright UShaderLab. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleInterface.h"

class FShaderLabModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

#if !WITH_EDITOR
private:
	// Handle for the cooked-runtime OnBuildMaterial->ApplySettings binding, unbound in ShutdownModule
	// (symmetric with the builder/editor modules). Only exists in cooked builds where that binding is made.
	FDelegateHandle BuildHandle;
#endif
};
