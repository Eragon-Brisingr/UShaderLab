// Copyright UShaderLab. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

struct FShaderLabModel;

/** A single parse diagnostic with 1-based source location. */
struct USHADERLAB_API FShaderLabParseError
{
	int32 Line = 0;
	int32 Column = 0;
	FString Message;

	FString ToString() const
	{
		return FString::Printf(TEXT("(%d:%d) %s"), Line, Column, *Message);
	}
};

/**
 * Recursive-descent parser for the `.usl` DSL.
 *
 * Input is untrusted text, so the parser collects diagnostics and returns false on failure
 * rather than asserting (contract-style `check` is reserved for framework invariants, not
 * external input validation).
 */
class USHADERLAB_API FShaderLabParser
{
public:
	/**
	 * Parse `Source` into `OutModel`. `SourceName` is recorded into the model and used in
	 * diagnostics. Returns true on success; on failure `OutErrors` is non-empty.
	 */
	static bool Parse(
		const FString& Source,
		const FString& SourceName,
		FShaderLabModel& OutModel,
		TArray<FShaderLabParseError>& OutErrors);
};
