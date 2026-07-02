// Copyright UShaderLab. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/EngineSubsystem.h"
#include "ShaderLabSubsystem.generated.h"

class UMaterial;

/**
 * Discovers `.usl` files at startup and registers an in-memory base material for each.
 * Runs the scan on post-engine-init so the material system is ready. Also drives hot-reload
 * rebuilds of a single file in the editor.
 */
UCLASS()
class USHADERLAB_API UShaderLabSubsystem : public UEngineSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	/** Scan every search root and (re)register all discovered shaders. */
	void DiscoverAndRegisterAll();

	/**
	 * Parse a single `.usl` file and (re)register its material. In the editor a parse error still
	 * registers a poison base (carrying the diagnostics) so the error surfaces through the shader
	 * compile path; only a file-read failure (or the cooked runtime, which has no graph builder)
	 * returns null.
	 */
	UMaterial* RebuildFromFile(const FString& FilePath);

private:
	bool bScanned = false;
	FDelegateHandle PostEngineInitHandle;
};
