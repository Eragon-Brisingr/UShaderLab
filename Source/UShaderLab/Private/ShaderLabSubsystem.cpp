// Copyright FlecsProj. All Rights Reserved.

#include "ShaderLabSubsystem.h"

#include "Misc/CoreDelegates.h"
#include "Misc/FileHelper.h"
#include "ShaderLabDiscovery.h"
#include "ShaderLabMaterialRegistry.h"
#include "ShaderLabModel.h"
#include "ShaderLabParser.h"

DEFINE_LOG_CATEGORY_STATIC(LogShaderLabSubsystem, Log, All);

void UShaderLabSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	// Defer the scan until the engine (and material/shader systems) are fully up.
	PostEngineInitHandle = FCoreDelegates::GetOnPostEngineInit().AddWeakLambda(this, [this]()
	{
		DiscoverAndRegisterAll();
	});
}

void UShaderLabSubsystem::Deinitialize()
{
	if (PostEngineInitHandle.IsValid())
	{
		FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
		PostEngineInitHandle.Reset();
	}
	Super::Deinitialize();
}

void UShaderLabSubsystem::DiscoverAndRegisterAll()
{
	if (bScanned)
	{
		return;
	}
	bScanned = true;

	// Both editor and cooked runtime rebuild from the SAME .usl sources — there is no serialized
	// side data. The .usl files are staged into packaged builds (a wildcard RuntimeDependency in
	// ShaderLab.Build.cs) and the parser/discovery are runtime-safe, so a cooked build re-parses
	// them exactly as the editor does. In the editor the bound builder compiles a graph; in a cooked
	// build it only applies settings to a never-rendered base shell (the instances carry the shaders).
	const TArray<FString> Files = FShaderLabDiscovery::FindShaderLabFiles();
	int32 NumOk = 0;
	for (const FString& File : Files)
	{
		if (RebuildFromFile(File))
		{
			++NumOk;
		}
	}
	UE_LOG(LogShaderLabSubsystem, Log, TEXT("ShaderLab: registered %d/%d shader file(s)."), NumOk, Files.Num());
}

UMaterial* UShaderLabSubsystem::RebuildFromFile(const FString& FilePath)
{
	FString Source;
	if (!FFileHelper::LoadFileToString(Source, *FilePath))
	{
		UE_LOG(LogShaderLabSubsystem, Warning, TEXT("ShaderLab: failed to read '%s'"), *FilePath);
		return nullptr;
	}

	FShaderLabModel Model;
	TArray<FShaderLabParseError> Errors;
	if (!FShaderLabParser::Parse(Source, FilePath, Model, Errors))
	{
		for (const FShaderLabParseError& E : Errors)
		{
			UE_LOG(LogShaderLabSubsystem, Error, TEXT("ShaderLab parse error in %s %s"), *FilePath, *E.ToString());
		}
		return nullptr;
	}

	return FShaderLabMaterialRegistry::Get().RegisterFromModel(Model);
}
