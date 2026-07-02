// Copyright UShaderLab. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/**
 * Pure-data model parsed from a `.usl` DSL file.
 *
 * This layer has NO Engine/GPU/UObject dependency on purpose: it is the single source of truth
 * shared by both the editor graph builder (which turns it into a UMaterialExpression graph) and the
 * cooked-runtime shell builder (which applies the settings to a never-rendered base shell). The same
 * .usl is re-parsed at runtime from the packaged build. Keeping it pure also makes it trivially
 * unit-testable without an editor or shader compiler.
 */

enum class EShaderLabPropertyType : uint8
{
	Scalar,
	Color,
	Vector,
	Texture2D,
	TextureCube,
	StaticBool,
};

enum class EShaderLabDomain : uint8
{
	Surface,
	PostProcess,
	UI,
	Decal,
};

/** Which single pixel-entry a shader declared (when bHasSurface). Selects the output struct + wiring. */
enum class EShaderLabEntry : uint8
{
	Surface,      // FShaderLabSurface -> Substrate slab
	PostProcess,  // FShaderLabPostProcess -> EmissiveColor/Opacity
	UI,           // FShaderLabUI -> EmissiveColor/Opacity
};

enum class EShaderLabBlendMode : uint8
{
	Opaque,
	Masked,
	Translucent,
	Additive,
	Modulate,
};

/** A single declared shader property -> becomes a standard UE material parameter. */
struct USHADERLAB_API FShaderLabProperty
{
	FName Name;
	EShaderLabPropertyType Type = EShaderLabPropertyType::Scalar;

	FString DisplayName;
	FString Group;
	int32 SortPriority = 0;

	/** Range(min,max) meta — only meaningful for Scalar. */
	bool bHasRange = false;
	float RangeMin = 0.0f;
	float RangeMax = 1.0f;

	// Defaults (only the field matching Type is meaningful).
	float ScalarDefault = 0.0f;
	FLinearColor VectorDefault = FLinearColor::Black;
	/** Built-in texture token ("white"/"black"/"normal"/"grey") or an asset path. */
	FString TextureDefault;
	bool bStaticBoolDefault = false;
};

/** A parameter in a `Surface(...)`/`Vertex(...)` entry-point signature. */
struct USHADERLAB_API FShaderLabEntryParam
{
	FString Type;
	FString Name;
	bool bInout = false;
};

/** A named `Slab <Name>(inout FShaderLabSurface S){...}` block in a multi-slab shader. */
struct USHADERLAB_API FShaderLabSlab
{
	FName Name;
	/** Name of the inout output-struct parameter (e.g. "S"). */
	FString OutParamName;
	FString Body;
	int32 BodyLine = 0;
};

/** A named `Value <Name>(){ return <float HLSL>; }` block, used as a topology mix factor. */
struct USHADERLAB_API FShaderLabValue
{
	FName Name;
	FString Body;
	int32 BodyLine = 0;
};

/**
 * A `SL_INTERPOLATOR() floatN <Name>(){ return <vertex-frequency HLSL>; }` block: a value computed at
 * vertex frequency and interpolated to the pixel shader (backed by UMaterialExpressionVertexInterpolator).
 * Read in a pixel body via `UE_Interpolator(Name)`, or used as a topology mix factor when scalar.
 */
struct USHADERLAB_API FShaderLabInterpolator
{
	FName Name;
	/** HLSL return type: one of float/float2/float3/float4 (validated by the parser). */
	FString ReturnType;
	FString Body;
	int32 BodyLine = 0;
};

/**
 * A verbatim chunk of free top-level HLSL (function / struct / global / `#define`) written directly in
 * the `.usl`. Emitted into a generated `.gen.ush` at file scope (in source order) and #included by every
 * generated Custom node, so it is defined-before-use for all pixel/vertex bodies regardless of the
 * translator's per-node compile order. Line is the 1-based source line of the chunk's first character.
 */
struct USHADERLAB_API FShaderLabLocalCode
{
	FString Text;
	int32 Line = 0;
};

/**
 * A `SL_FUNCTION() <ret> <Name>(<params>){...}` block in a `.uslfunc` function library. A library
 * function is reusable HLSL that may use `UE_` intrinsics, reference the library's own properties, and
 * call other library functions. The graph builder emits it (rewritten to take the referenced
 * properties/intrinsics as trailing parameters) and injects the matching context at each call site.
 */
struct USHADERLAB_API FShaderLabFunction
{
	FName Name;
	/** HLSL return type verbatim ("float3", "void", ...). */
	FString ReturnType;
	/** Author-declared parameters verbatim (the text inside the signature `(...)`). */
	FString SignatureInner;
	FString Body;
	int32 BodyLine = 0;
};

/**
 * A `#include "<path>.uslfunc"` import of a function library, optionally annotated by a preceding
 * `SL_IMPORT(Namespace = "...")` marker. Importing a library promotes its properties onto the consuming
 * material and makes its functions callable. Namespacing decouples the promoted material-parameter name
 * (identity/merge key) from the in-HLSL identifier, so same-named properties across libraries stay
 * distinct. Present in both shaders and libraries (libraries may import other libraries).
 */
struct USHADERLAB_API FShaderLabImport
{
	/** Virtual path as written, e.g. "/Project/Lib/DetailLib.uslfunc". */
	FString Path;
	/** From `SL_IMPORT(Namespace = "...")`; empty means merge promoted properties by bare name. */
	FString Namespace;
	int32 Line = 0;
};

/** Substrate topology operators (short DSL aliases mapping to engine Substrate expression nodes). */
enum class EShaderLabOp : uint8
{
	SlabRef,        // leaf: references a named Slab
	VerticalLayer,  // VerticalLayer(Top, Base, Thickness)
	HorizontalMix,  // HorizontalMix(Background, Foreground, Mix)
	Add,            // Add(A, B)
	Weight,         // Weight(A, Weight)
	Select,         // Select(A, B, Threshold)
};

/**
 * A scalar argument to a topology operator. Either a float literal or a named reference; the named
 * case is resolved by the graph builder to a Value block (preferred) or a Scalar property, error if
 * neither exists (the parser cannot classify it because Value blocks may be declared later).
 */
struct USHADERLAB_API FShaderLabFactor
{
	enum class EKind : uint8 { Literal, Named };
	EKind Kind = EKind::Literal;
	float Literal = 0.0f;
	FName Name; // value-block or scalar-property name (when Kind == Named)
};

/** One node of the FrontMaterial topology tree. Children index into FShaderLabModel::Topology. */
struct USHADERLAB_API FShaderLabTopoNode
{
	EShaderLabOp Op = EShaderLabOp::SlabRef;
	FName SlabRef;                 // for SlabRef
	int32 ChildA = INDEX_NONE;     // first material input
	int32 ChildB = INDEX_NONE;     // second material input (binary ops)
	bool bHasFactor = false;
	FShaderLabFactor Factor;       // for VerticalLayer/HorizontalMix/Weight/Select
};

struct USHADERLAB_API FShaderLabSettings
{
	EShaderLabDomain Domain = EShaderLabDomain::Surface;
	EShaderLabBlendMode BlendMode = EShaderLabBlendMode::Opaque;
	bool bTwoSided = false;
};

struct USHADERLAB_API FShaderLabModel
{
	/** Display/identity name = source file base name (e.g. "Basic" from "Basic.usl"). Drives the object name. */
	FString ShaderName;

	/** Source file this model was parsed from (for diagnostics / hashing context). */
	FString SourceFilePath;

	/**
	 * Diagnostics captured when a valid model could NOT be built (e.g. parse errors). When non-empty this
	 * is an "error model": only ShaderName/SourceFilePath are meaningful, and the editor graph builder
	 * emits a poison material whose shader deliberately fails to compile with these messages (mapped back
	 * to the .usl). That routes parse errors through the standard shader-compile path — MIC editor red
	 * text, GetCompileErrors, cook — exactly like an HLSL error, instead of being silently swallowed.
	 */
	TArray<FString> LoadErrors;

	FShaderLabSettings Settings;

	/**
	 * Long-tail material settings applied via reflection onto UMaterial by name (the typed
	 * Domain/BlendMode/TwoSided above stay first-class because the graph builder branches on them).
	 * Stored as raw key/value strings to keep this model Core-only; the allowlist check and value
	 * coercion happen in FShaderLabSettingsApplier at build/runtime, where errors are surfaced.
	 */
	TArray<TPair<FString, FString>> RawSettings;

	TArray<FShaderLabProperty> Properties;
	TArray<FString> Includes;

	/**
	 * `.uslfunc` function-library imports (`#include "...uslfunc"`, optionally annotated by SL_IMPORT).
	 * Present in both shaders and libraries. Resolved (transitively) by the editor graph builder, which
	 * promotes each library's properties and emits its functions; the cooked runtime ignores them (the
	 * MIC's baked shader map already carries the promoted parameters).
	 */
	TArray<FShaderLabImport> Imports;

	/**
	 * True when this model was parsed from a `.uslfunc`: it is a reusable function library, NOT a renderable
	 * shader. It has no pixel/vertex entry and no base material is created for it; only its Properties,
	 * Functions, Includes, Imports and LocalCode are meaningful.
	 */
	bool bIsFunctionLibrary = false;

	/** Reusable functions (only in a `.uslfunc` library). */
	TArray<FShaderLabFunction> Functions;

	// Pixel stage. Either a single `Surface(...)` (sugar: one anonymous slab straight to FrontMaterial),
	// OR one-or-more named `Slab` blocks + a `FrontMaterial = <topology>` expression. The two are
	// mutually exclusive (enforced by the parser).
	TArray<FShaderLabEntryParam> SurfaceParams;
	FString SurfaceBody;
	/** 1-based source line of the first character of SurfaceBody (for #line mapping of compile errors). */
	int32 SurfaceBodyLine = 0;
	/** True when a single pixel-entry (`Surface`/`PostProcess`/`UI`) was used (vs named Slabs + FrontMaterial). */
	bool bHasSurface = false;
	/** Which single pixel-entry was declared (valid when bHasSurface). */
	EShaderLabEntry SurfaceEntry = EShaderLabEntry::Surface;

	// Multi-slab topology (used when !bHasSurface).
	TArray<FShaderLabSlab> Slabs;
	TArray<FShaderLabValue> Values;
	TArray<FShaderLabTopoNode> Topology;
	int32 TopologyRoot = INDEX_NONE;
	/** Optional material-level outputs (multi-slab): names of Value blocks feeding Opacity/OpacityMask. */
	FName OpacityValueName;
	FName OpacityMaskValueName;

	// Vertex stage (optional).
	bool bHasVertex = false;
	TArray<FShaderLabEntryParam> VertexParams;
	FString VertexBody;
	int32 VertexBodyLine = 0;

	// Vertex interpolators (optional): VS-frequency values interpolated to the pixel shader.
	TArray<FShaderLabInterpolator> Interpolators;

	// Free top-level HLSL captured verbatim (helpers/structs/globals/#defines), in source order.
	TArray<FShaderLabLocalCode> LocalCode;

	/** Find a property by name (nullptr if absent). */
	const FShaderLabProperty* FindProperty(FName InName) const;

	/** Find an interpolator by name (nullptr if absent). */
	const FShaderLabInterpolator* FindInterpolator(FName InName) const;

	/** Find a library function by name (nullptr if absent). */
	const FShaderLabFunction* FindFunction(FName InName) const;

	/** True if any property is a StaticBool (drives shader-map permutation count). */
	bool HasStaticSwitches() const;
};
