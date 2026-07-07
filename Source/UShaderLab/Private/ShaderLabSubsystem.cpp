// Copyright UShaderLab. All Rights Reserved.

#include "ShaderLabSubsystem.h"

#include "Misc/CoreDelegates.h"
#include "Misc/EngineVersionComparison.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "ShaderLabDiscovery.h"
#include "ShaderLabMaterialRegistry.h"
#include "ShaderLabModel.h"
#include "ShaderLabParser.h"

DEFINE_LOG_CATEGORY_STATIC(LogShaderLabSubsystem, Log, All);

// FCoreDelegates::OnPostEngineInit became the accessor GetOnPostEngineInit() in UE 5.8; 5.7 exposes the
// delegate as a direct static member. Both resolve to the same FSimpleMulticastDelegate lvalue.
#if UE_VERSION_OLDER_THAN(5, 8, 0)
	#define SHADERLAB_ON_POST_ENGINE_INIT FCoreDelegates::OnPostEngineInit
#else
	#define SHADERLAB_ON_POST_ENGINE_INIT FCoreDelegates::GetOnPostEngineInit()
#endif

void UShaderLabSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	// Defer the scan until the engine (and material/shader systems) are fully up.
	PostEngineInitHandle = SHADERLAB_ON_POST_ENGINE_INIT.AddWeakLambda(this, [this]()
	{
		DiscoverAndRegisterAll();
	});
}

void UShaderLabSubsystem::Deinitialize()
{
	if (PostEngineInitHandle.IsValid())
	{
		SHADERLAB_ON_POST_ENGINE_INIT.Remove(PostEngineInitHandle);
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
	// side data. The .usl files are staged into packaged builds by UShaderLab.Build.cs, which ENUMERATES
	// each file into RuntimeDependencies and registers the source dirs as ExternalDependencies so new/removed
	// files invalidate the makefile (NOT a wildcard RuntimeDependency — that was the classic trap that
	// silently dropped newly added .usl; see Build.cs + AIDoc §5). The parser/discovery are runtime-safe, so
	// a cooked build re-parses them exactly as the editor does. In the editor (and `-game`) the bound builder
	// compiles a graph; in a cooked build it only applies settings to a never-rendered base shell (the
	// instances carry the shaders).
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

#if WITH_EDITOR
		// Contract: a broken .usl must not silently keep the last-good material. Register an "error model"
		// carrying the parse diagnostics — the editor graph builder turns it into a poison material whose
		// shader fails to compile with these errors mapped back to the source, so they surface through the
		// standard shader-compile path (MIC editor red text, cook) exactly like an HLSL error. The cooked
		// runtime has no graph builder, so there it stays a hard skip (a broken .usl is a cook-time bug).
		FString SrcPath = FPaths::ConvertRelativePathToFull(FilePath);
		SrcPath.ReplaceInline(TEXT("\\"), TEXT("/"));

		FShaderLabModel ErrorModel;
		ErrorModel.ShaderName = FPaths::GetBaseFilename(FilePath);
		ErrorModel.SourceFilePath = FilePath;
		for (const FShaderLabParseError& E : Errors)
		{
			ErrorModel.LoadErrors.Add(FString::Printf(
				TEXT("%s(%d,%d): error: %s"), *SrcPath, E.Line, E.Column, *E.Message));
		}
		return FShaderLabMaterialRegistry::Get().RegisterFromModel(ErrorModel);
#else
		return nullptr;
#endif
	}

	return FShaderLabMaterialRegistry::Get().RegisterFromModel(Model);
}
