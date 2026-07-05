// Copyright UShaderLab. All Rights Reserved.

#include "ShaderLabModule.h"

#include "Modules/ModuleManager.h"

#if !WITH_EDITOR
#include "Materials/Material.h"
#include "ShaderLabMaterialRegistry.h"
#include "ShaderLabModel.h"
#include "ShaderLabRuntimeBuilder.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogShaderLab, Log, All);

void FShaderLabModule::StartupModule()
{
#if !WITH_EDITOR
	// In cooked builds there is no graph builder; apply material settings when the registry builds a base
	// shell. The shell carries no shader map — instances carry their own.
	BuildHandle = FShaderLabMaterialRegistry::Get().OnBuildMaterial().AddLambda(
		[](UMaterial& Material, const FShaderLabModel& Model)
		{
			FShaderLabRuntimeBuilder::ApplySettings(Material, Model);
		});
#endif
	UE_LOG(LogShaderLab, Log, TEXT("ShaderLab runtime module started."));
}

void FShaderLabModule::ShutdownModule()
{
#if !WITH_EDITOR
	if (BuildHandle.IsValid())
	{
		FShaderLabMaterialRegistry::Get().OnBuildMaterial().Remove(BuildHandle);
		BuildHandle.Reset();
	}
#endif
}

IMPLEMENT_MODULE(FShaderLabModule, UShaderLab)
