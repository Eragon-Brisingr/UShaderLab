// Copyright UShaderLab. All Rights Reserved.

#include "ShaderLabParser.h"

#include "Misc/Paths.h"
#include "ShaderLabModel.h"

// A `.usl` is plain HLSL annotated with UFUNCTION/UPROPERTY-style `SL_*` macros (defined in
// /Plugin/ShaderLab/ShaderLabDSL.ush as empty expansions). This parser scans the top-level
// constructs — `#include`s, `SL_SETTINGS`, `SL_PROPERTY` + a following HLSL declaration, the
// `SL_SURFACE/POSTPROCESS/UI/VERTEX/SLAB/VALUE` markers + their functions, and the standalone
// `SL_FRONTMATERIAL/OPACITY/OPACITY_MASK` — into an FShaderLabModel.
// Only entry-function bodies reach the shader compiler (the graph builder consumes them and rewrites
// UE_ calls into expression-node inputs); the authoring-shim `#include`, the macros and the property
// globals exist purely for the editor and are dropped here.

namespace ShaderLabParser_Private
{
	/** Character scanner with line/column tracking and comment-aware trivia skipping. */
	struct FScanner
	{
		const TCHAR* Ptr = nullptr;
		const TCHAR* End = nullptr;
		int32 Line = 1;
		int32 Column = 1;
		TArray<FShaderLabParseError>& Errors;
		bool bFailed = false;

		FScanner(const FString& Source, TArray<FShaderLabParseError>& InErrors)
			: Ptr(*Source), End(*Source + Source.Len()), Errors(InErrors)
		{
		}

		bool IsEnd() const { return Ptr >= End; }
		TCHAR Peek(int32 Ahead = 0) const { return (Ptr + Ahead < End) ? Ptr[Ahead] : TEXT('\0'); }

		TCHAR Advance()
		{
			if (IsEnd())
			{
				return TEXT('\0');
			}
			const TCHAR C = *Ptr++;
			if (C == TEXT('\n'))
			{
				++Line;
				Column = 1;
			}
			else
			{
				++Column;
			}
			return C;
		}

		void Error(const FString& Message, int32 L = -1, int32 C = -1)
		{
			if (bFailed)
			{
				return; // Report only the first error to keep diagnostics focused.
			}
			bFailed = true;
			FShaderLabParseError E;
			E.Line = (L >= 0) ? L : Line;
			E.Column = (C >= 0) ? C : Column;
			E.Message = Message;
			Errors.Add(MoveTemp(E));
		}

		// Skip whitespace and line/block comments.
		void SkipTrivia()
		{
			while (!IsEnd())
			{
				const TCHAR C = Peek();
				if (FChar::IsWhitespace(C))
				{
					Advance();
				}
				else if (C == TEXT('/') && Peek(1) == TEXT('/'))
				{
					while (!IsEnd() && Peek() != TEXT('\n'))
					{
						Advance();
					}
				}
				else if (C == TEXT('/') && Peek(1) == TEXT('*'))
				{
					Advance();
					Advance();
					while (!IsEnd() && !(Peek() == TEXT('*') && Peek(1) == TEXT('/')))
					{
						Advance();
					}
					Advance(); // *
					Advance(); // /
				}
				else
				{
					break;
				}
			}
		}

		bool Match(TCHAR Expected)
		{
			SkipTrivia();
			if (Peek() == Expected)
			{
				Advance();
				return true;
			}
			return false;
		}

		bool Expect(TCHAR Expected, const TCHAR* Context)
		{
			if (!Match(Expected))
			{
				Error(FString::Printf(TEXT("Expected '%c' %s, found '%c'"), Expected, Context,
					IsEnd() ? TEXT('\0') : Peek()));
				return false;
			}
			return true;
		}

		static bool IsIdentStart(TCHAR C) { return FChar::IsAlpha(C) || C == TEXT('_'); }
		static bool IsIdentChar(TCHAR C) { return FChar::IsAlnum(C) || C == TEXT('_'); }

		bool ReadIdentifier(FString& Out)
		{
			SkipTrivia();
			if (!IsIdentStart(Peek()))
			{
				return false;
			}
			const TCHAR* Start = Ptr;
			while (!IsEnd() && IsIdentChar(Peek()))
			{
				Advance();
			}
			Out.Reset();
			Out.AppendChars(Start, static_cast<int32>(Ptr - Start));
			return true;
		}

		bool ReadString(FString& Out)
		{
			SkipTrivia();
			if (Peek() != TEXT('"'))
			{
				Error(TEXT("Expected a quoted string"));
				return false;
			}
			Advance(); // opening quote
			FString Result;
			while (!IsEnd() && Peek() != TEXT('"'))
			{
				const TCHAR C = Advance();
				if (C == TEXT('\\') && !IsEnd())
				{
					Result.AppendChar(Advance());
				}
				else
				{
					Result.AppendChar(C);
				}
			}
			if (!Match(TEXT('"')))
			{
				Error(TEXT("Unterminated string literal"));
				return false;
			}
			Out = MoveTemp(Result);
			return true;
		}

		/**
		 * Capture verbatim text between matching `Open`/`Close`, respecting nested
		 * delimiters, string/char literals and comments. The next non-trivia char must be
		 * `Open`. The returned text excludes the outermost delimiters.
		 */
		bool ReadBalanced(TCHAR Open, TCHAR Close, FString& OutInner, int32* OutStartLine = nullptr)
		{
			const int32 OpenLine = Line;
			const int32 OpenCol = Column;
			if (!Expect(Open, TEXT("to open block")))
			{
				return false;
			}
			if (OutStartLine)
			{
				// Line of the first character after the opening delimiter (used for #line mapping).
				*OutStartLine = Line;
			}

			FString Inner;
			int32 Depth = 1;
			while (!IsEnd())
			{
				const TCHAR C = Peek();

				if (C == TEXT('"') || C == TEXT('\''))
				{
					const TCHAR Quote = C;
					Inner.AppendChar(Advance());
					while (!IsEnd() && Peek() != Quote)
					{
						const TCHAR S = Advance();
						Inner.AppendChar(S);
						if (S == TEXT('\\') && !IsEnd())
						{
							Inner.AppendChar(Advance());
						}
					}
					if (!IsEnd())
					{
						Inner.AppendChar(Advance()); // closing quote
					}
					continue;
				}
				if (C == TEXT('/') && Peek(1) == TEXT('/'))
				{
					while (!IsEnd() && Peek() != TEXT('\n'))
					{
						Inner.AppendChar(Advance());
					}
					continue;
				}
				if (C == TEXT('/') && Peek(1) == TEXT('*'))
				{
					Inner.AppendChar(Advance());
					Inner.AppendChar(Advance());
					while (!IsEnd() && !(Peek() == TEXT('*') && Peek(1) == TEXT('/')))
					{
						Inner.AppendChar(Advance());
					}
					if (!IsEnd())
					{
						Inner.AppendChar(Advance()); // *
						Inner.AppendChar(Advance()); // /
					}
					continue;
				}

				if (C == Open)
				{
					++Depth;
				}
				else if (C == Close)
				{
					--Depth;
					if (Depth == 0)
					{
						Advance(); // consume closing delimiter
						OutInner = MoveTemp(Inner);
						return true;
					}
				}
				Inner.AppendChar(Advance());
			}

			Error(FString::Printf(TEXT("Unterminated block opened with '%c'"), Open), OpenLine, OpenCol);
			return false;
		}

		/** Consume the remainder of the current physical line (used to skip non-DSL preprocessor lines). */
		void SkipToEndOfLine()
		{
			while (!IsEnd() && Peek() != TEXT('\n'))
			{
				Advance();
			}
		}

		/**
		 * Read verbatim up to a top-level ';' (paren depth 0), skipping over string/char literals and
		 * comments so a ';' inside them does not terminate early. Does not consume the ';'.
		 */
		bool ReadUntilSemicolon(FString& Out)
		{
			FString T;
			int32 Paren = 0;
			while (!IsEnd())
			{
				const TCHAR C = Peek();
				if (C == TEXT('"') || C == TEXT('\''))
				{
					const TCHAR Quote = C;
					T.AppendChar(Advance());
					while (!IsEnd() && Peek() != Quote)
					{
						const TCHAR S = Advance();
						T.AppendChar(S);
						if (S == TEXT('\\') && !IsEnd()) { T.AppendChar(Advance()); }
					}
					if (!IsEnd()) { T.AppendChar(Advance()); }
					continue;
				}
				if (C == TEXT('/') && Peek(1) == TEXT('/'))
				{
					while (!IsEnd() && Peek() != TEXT('\n')) { T.AppendChar(Advance()); }
					continue;
				}
				if (C == TEXT('/') && Peek(1) == TEXT('*'))
				{
					T.AppendChar(Advance());
					T.AppendChar(Advance());
					while (!IsEnd() && !(Peek() == TEXT('*') && Peek(1) == TEXT('/'))) { T.AppendChar(Advance()); }
					if (!IsEnd()) { T.AppendChar(Advance()); T.AppendChar(Advance()); }
					continue;
				}
				if (C == TEXT(';') && Paren == 0)
				{
					break;
				}
				if (C == TEXT('(')) { ++Paren; }
				else if (C == TEXT(')')) { --Paren; }
				T.AppendChar(Advance());
			}
			Out = T.TrimStartAndEnd();
			return !IsEnd();
		}
	};

	/** Split `Inner` on top-level occurrences of `Delim`, respecting (), [] and quotes. */
	static TArray<FString> SplitTopLevel(const FString& Inner, TCHAR Delim)
	{
		TArray<FString> Parts;
		FString Current;
		int32 Paren = 0;
		int32 Bracket = 0;
		bool bInString = false;
		TCHAR Quote = TEXT('\0');

		for (int32 i = 0; i < Inner.Len(); ++i)
		{
			const TCHAR C = Inner[i];
			if (bInString)
			{
				Current.AppendChar(C);
				if (C == Quote)
				{
					bInString = false;
				}
				continue;
			}
			switch (C)
			{
			case TEXT('"'):
			case TEXT('\''):
				bInString = true;
				Quote = C;
				Current.AppendChar(C);
				break;
			case TEXT('('): ++Paren; Current.AppendChar(C); break;
			case TEXT(')'): --Paren; Current.AppendChar(C); break;
			case TEXT('['): ++Bracket; Current.AppendChar(C); break;
			case TEXT(']'): --Bracket; Current.AppendChar(C); break;
			default:
				if (C == Delim && Paren == 0 && Bracket == 0)
				{
					Parts.Add(Current.TrimStartAndEnd());
					Current.Reset();
				}
				else
				{
					Current.AppendChar(C);
				}
				break;
			}
		}
		Current = Current.TrimStartAndEnd();
		if (!Current.IsEmpty() || Parts.Num() > 0)
		{
			Parts.Add(Current);
		}
		return Parts;
	}

	static bool ParseDomain(const FString& Token, EShaderLabDomain& Out)
	{
		if (Token == TEXT("Surface")) { Out = EShaderLabDomain::Surface; return true; }
		if (Token == TEXT("PostProcess")) { Out = EShaderLabDomain::PostProcess; return true; }
		if (Token == TEXT("UI")) { Out = EShaderLabDomain::UI; return true; }
		if (Token == TEXT("Decal")) { Out = EShaderLabDomain::Decal; return true; }
		if (Token == TEXT("Volume")) { Out = EShaderLabDomain::Volume; return true; }
		if (Token == TEXT("LightFunction")) { Out = EShaderLabDomain::LightFunction; return true; }
		return false;
	}

	static bool ParseBlendMode(const FString& Token, EShaderLabBlendMode& Out)
	{
		if (Token == TEXT("Opaque")) { Out = EShaderLabBlendMode::Opaque; return true; }
		if (Token == TEXT("Masked")) { Out = EShaderLabBlendMode::Masked; return true; }
		if (Token == TEXT("Translucent")) { Out = EShaderLabBlendMode::Translucent; return true; }
		if (Token == TEXT("Additive")) { Out = EShaderLabBlendMode::Additive; return true; }
		if (Token == TEXT("Modulate")) { Out = EShaderLabBlendMode::Modulate; return true; }
		if (Token == TEXT("AlphaComposite")) { Out = EShaderLabBlendMode::AlphaComposite; return true; }
		if (Token == TEXT("AlphaHoldout")) { Out = EShaderLabBlendMode::AlphaHoldout; return true; }
		return false;
	}

	static bool ParseBool(const FString& Token, bool& Out)
	{
		if (Token == TEXT("true") || Token == TEXT("1")) { Out = true; return true; }
		if (Token == TEXT("false") || Token == TEXT("0")) { Out = false; return true; }
		return false;
	}

	/** True if Token is a non-empty run of ASCII digits (a non-negative integer literal). */
	static bool IsNonNegativeInteger(const FString& Token)
	{
		if (Token.IsEmpty())
		{
			return false;
		}
		for (const TCHAR C : Token)
		{
			if (!FChar::IsDigit(C))
			{
				return false;
			}
		}
		return true;
	}

	/** Map an HLSL declaration type token to a DSL property type. */
	static bool InferPropertyType(const FString& HlslType, EShaderLabPropertyType& Out)
	{
		if (HlslType == TEXT("float")) { Out = EShaderLabPropertyType::Scalar; return true; }
		if (HlslType == TEXT("float3")) { Out = EShaderLabPropertyType::Color; return true; }
		if (HlslType == TEXT("float4")) { Out = EShaderLabPropertyType::Vector; return true; }
		if (HlslType == TEXT("Texture2D")) { Out = EShaderLabPropertyType::Texture2D; return true; }
		if (HlslType == TEXT("TextureCube")) { Out = EShaderLabPropertyType::TextureCube; return true; }
		if (HlslType == TEXT("Texture2DArray")) { Out = EShaderLabPropertyType::Texture2DArray; return true; }
		if (HlslType == TEXT("Texture3D")) { Out = EShaderLabPropertyType::Texture3D; return true; }
		if (HlslType == TEXT("TextureCubeArray")) { Out = EShaderLabPropertyType::TextureCubeArray; return true; }
		return false;
	}

	/** Parse a `floatN(a, b, c[, d])` initializer (or a bare parenthesized list) into a color. */
	static bool ParseVectorInitializer(const FString& InRaw, FLinearColor& Out)
	{
		FString Raw = InRaw.TrimStartAndEnd();
		const int32 Open = Raw.Find(TEXT("("));
		const int32 Close = Raw.Find(TEXT(")"), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
		if (Open == INDEX_NONE || Close == INDEX_NONE || Close <= Open)
		{
			return false;
		}
		const FString ListInner = Raw.Mid(Open + 1, Close - Open - 1);
		const TArray<FString> Comps = SplitTopLevel(ListInner, TEXT(','));
		if (Comps.Num() < 1 || Comps.Num() > 4)
		{
			return false;
		}
		Out = FLinearColor(
			Comps.Num() > 0 ? FCString::Atof(*Comps[0]) : 0.0f,
			Comps.Num() > 1 ? FCString::Atof(*Comps[1]) : 0.0f,
			Comps.Num() > 2 ? FCString::Atof(*Comps[2]) : 0.0f,
			Comps.Num() > 3 ? FCString::Atof(*Comps[3]) : 1.0f);
		return true;
	}

	/** Parse the contents of an entry-point signature `(...)` into typed params. */
	static bool ParseEntryParams(const FString& Inner, TArray<FShaderLabEntryParam>& Out)
	{
		const TArray<FString> Args = SplitTopLevel(Inner, TEXT(','));
		for (const FString& Arg : Args)
		{
			if (Arg.IsEmpty())
			{
				continue;
			}
			TArray<FString> Tokens;
			Arg.ParseIntoArrayWS(Tokens);
			if (Tokens.Num() < 2)
			{
				return false;
			}
			FShaderLabEntryParam Param;
			int32 TypeIdx = 0;
			if (Tokens[0] == TEXT("inout") || Tokens[0] == TEXT("out") || Tokens[0] == TEXT("in"))
			{
				Param.bInout = (Tokens[0] == TEXT("inout") || Tokens[0] == TEXT("out"));
				TypeIdx = 1;
			}
			if (TypeIdx + 1 >= Tokens.Num())
			{
				return false;
			}
			Param.Type = Tokens[TypeIdx];
			Param.Name = Tokens[TypeIdx + 1];
			Out.Add(MoveTemp(Param));
		}
		return true;
	}

	/** True if `IncludePath` names a ShaderLab authoring-shim header (excluded from the compiled includes). */
	static bool IsAuthoringShimInclude(const FString& IncludePath)
	{
		const FString Leaf = FPaths::GetCleanFilename(IncludePath);
		return Leaf == TEXT("ShaderLab.ush")
			|| Leaf == TEXT("ShaderLabDSL.ush")
			|| Leaf == TEXT("ShaderLabCommon.ush")
			|| Leaf == TEXT("ShaderLabUENode.ush")
			|| Leaf == TEXT("ShaderLabUEFunctions.ush");
	}
}

using namespace ShaderLabParser_Private;

namespace
{
	/** Read `<retType> <name> ( <sig> ) { <body> }` after a marker macro. Returns false on error. */
	bool ParseAnnotatedFunction(FScanner& S, FString& OutName, FString& OutSigInner, FString& OutBody, int32& OutBodyLine, FString* OutRetType = nullptr)
	{
		FString RetType;
		if (!S.ReadIdentifier(RetType))
		{
			S.Error(TEXT("Expected a function declaration after the ShaderLab marker"));
			return false;
		}
		if (OutRetType) { *OutRetType = RetType; }
		if (!S.ReadIdentifier(OutName))
		{
			S.Error(TEXT("Expected a function name"));
			return false;
		}
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), OutSigInner))
		{
			return false;
		}
		if (!S.ReadBalanced(TEXT('{'), TEXT('}'), OutBody, &OutBodyLine))
		{
			return false;
		}
		return true;
	}

	/** True if `Body` references `Ident` as a whole identifier token (not as a substring of a longer word). */
	bool BodyReferencesIdentifier(const FString& Body, const TCHAR* Ident)
	{
		const FString Needle(Ident);
		const int32 NeedleLen = Needle.Len();
		auto IsIdentChar = [](TCHAR C) { return FChar::IsAlnum(C) || C == TEXT('_'); };
		int32 From = 0;
		for (;;)
		{
			const int32 At = Body.Find(Needle, ESearchCase::CaseSensitive, ESearchDir::FromStart, From);
			if (At == INDEX_NONE)
			{
				return false;
			}
			const bool bLeftOk = (At == 0) || !IsIdentChar(Body[At - 1]);
			const int32 EndIdx = At + NeedleLen;
			const bool bRightOk = (EndIdx >= Body.Len()) || !IsIdentChar(Body[EndIdx]);
			if (bLeftOk && bRightOk)
			{
				return true;
			}
			From = At + 1;
		}
	}

	/**
	 * Validate the optional material `Parameters` context parameter on a body-bearing construct, and check
	 * the body's use of it. Contract:
	 *   - When bRequireStruct, the output-struct parameter (its type starts with "FShaderLab") must be the
	 *     LAST parameter, so the graph builder's `Last()` selects it as the output struct.
	 *   - Any non-struct parameter must be a single `Parameters` of type `ParamsType` (the frequency-correct
	 *     FMaterial{Pixel,Vertex}Parameters), named literally `Parameters` — matching the ambient variable UE
	 *     injects into the generated Custom node (its declared signature is dropped at real compile).
	 *   - If the body references the `Parameters` identifier it MUST be declared, so the IDE (which sees the
	 *     declaration) and the real compile (which uses the ambient `Parameters`) agree.
	 * Reports the first violation at (ErrLine, ErrCol) and returns false.
	 */
	bool ValidateBodyParameters(FScanner& S, const TArray<FShaderLabEntryParam>& Params, const FString& Body,
		const TCHAR* ParamsType, bool bRequireStruct, const TCHAR* What, int32 ErrLine, int32 ErrCol)
	{
		bool bHasParameters = false;
		for (int32 i = 0; i < Params.Num(); ++i)
		{
			const FShaderLabEntryParam& P = Params[i];
			const bool bIsStruct = P.Type.StartsWith(TEXT("FShaderLab"));
			if (bIsStruct)
			{
				if (!bRequireStruct)
				{
					S.Error(FString::Printf(TEXT("%s takes no output-struct parameter"), What), ErrLine, ErrCol);
					return false;
				}
				if (i != Params.Num() - 1)
				{
					S.Error(FString::Printf(TEXT("%s: the output-struct parameter must be the last parameter (put `Parameters` before it)"), What), ErrLine, ErrCol);
					return false;
				}
				continue;
			}
			// A non-struct parameter is only allowed as the optional material context.
			if (P.Name != TEXT("Parameters"))
			{
				S.Error(FString::Printf(TEXT("%s: unexpected parameter '%s' (only an optional `Parameters` context parameter is allowed)"), What, *P.Name), ErrLine, ErrCol);
				return false;
			}
			if (P.Type != ParamsType)
			{
				S.Error(FString::Printf(TEXT("%s: `Parameters` must be of type %s here"), What, ParamsType), ErrLine, ErrCol);
				return false;
			}
			if (bHasParameters)
			{
				S.Error(FString::Printf(TEXT("%s: duplicate `Parameters` parameter"), What), ErrLine, ErrCol);
				return false;
			}
			bHasParameters = true;
		}
		if (bRequireStruct && (Params.Num() == 0 || !Params.Last().Type.StartsWith(TEXT("FShaderLab"))))
		{
			S.Error(FString::Printf(TEXT("%s must take an (inout FShaderLab...) output parameter as its last parameter"), What), ErrLine, ErrCol);
			return false;
		}
		if (!bHasParameters && BodyReferencesIdentifier(Body, TEXT("Parameters")))
		{
			S.Error(FString::Printf(TEXT("%s uses `Parameters` but does not declare it; add a `%s Parameters` parameter to the signature"), What, ParamsType), ErrLine, ErrCol);
			return false;
		}
		return true;
	}

	void ParseSettings(FScanner& S, FShaderLabModel& Model)
	{
		FShaderLabSettings& Out = Model.Settings;
		FString Inner;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), Inner))
		{
			return;
		}
		for (const FString& StmtRaw : SplitTopLevel(Inner, TEXT(',')))
		{
			const FString Stmt = StmtRaw.TrimStartAndEnd();
			if (Stmt.IsEmpty())
			{
				continue;
			}
			FString Key, Value;
			if (!Stmt.Split(TEXT("="), &Key, &Value))
			{
				S.Error(FString::Printf(TEXT("Malformed setting '%s' (expected Key = Value)"), *Stmt));
				return;
			}
			Key = Key.TrimStartAndEnd();
			Value = Value.TrimStartAndEnd();

			if (Key == TEXT("Domain"))
			{
				if (!ParseDomain(Value, Out.Domain))
				{
					S.Error(FString::Printf(TEXT("Unknown Domain '%s'"), *Value));
					return;
				}
			}
			else if (Key == TEXT("BlendMode"))
			{
				if (!ParseBlendMode(Value, Out.BlendMode))
				{
					S.Error(FString::Printf(TEXT("Unknown BlendMode '%s'"), *Value));
					return;
				}
			}
			else if (Key == TEXT("TwoSided"))
			{
				if (!ParseBool(Value, Out.bTwoSided))
				{
					S.Error(FString::Printf(TEXT("TwoSided expects true/false, found '%s'"), *Value));
					return;
				}
			}
			else
			{
				// Long-tail setting: stored verbatim (dotted struct keys like `Struct.Field` included).
				// Reflection resolution + type validation happens in FShaderLabSettingsApplier at build
				// time (the parser is Engine-reflection-free).
				Model.RawSettings.Emplace(Key, Value);
			}
		}
	}

	/** Apply one `Key = Value` SL_PROPERTY specifier. Diagnostics are reported at (ErrLine, ErrCol). */
	void ApplyPropertySpecifier(FScanner& S, const FString& ArgRaw, FShaderLabProperty& Prop, int32 ErrLine, int32 ErrCol)
	{
		const FString Arg = ArgRaw.TrimStartAndEnd();
		if (Arg.IsEmpty())
		{
			return;
		}
		FString Key, Value;
		if (!Arg.Split(TEXT("="), &Key, &Value))
		{
			S.Error(FString::Printf(TEXT("Property '%s' has malformed specifier '%s' (expected Key = Value)"),
				*Prop.Name.ToString(), *Arg), ErrLine, ErrCol);
			return;
		}
		Key = Key.TrimStartAndEnd();
		Value = Value.TrimStartAndEnd();

		if (Key == TEXT("Category"))
		{
			Prop.Group = Value.TrimQuotes();
		}
		else if (Key == TEXT("SortPriority"))
		{
			Prop.SortPriority = FCString::Atoi(*Value);
		}
		else if (Key == TEXT("DefaultTexture"))
		{
			Prop.TextureDefault = Value.TrimQuotes();
		}
		else if (Key == TEXT("ClampMin"))
		{
			// UE UPROPERTY-style slider lower bound (maps to ScalarParameter SliderMin).
			Prop.bHasClampMin = true;
			Prop.ClampMin = FCString::Atof(*Value);
		}
		else if (Key == TEXT("ClampMax"))
		{
			// UE UPROPERTY-style slider upper bound (maps to ScalarParameter SliderMax).
			Prop.bHasClampMax = true;
			Prop.ClampMax = FCString::Atof(*Value);
		}
		else if (Key == TEXT("CustomPrimitiveData"))
		{
			// Value is the mandatory, author-specified float slot index (no auto-assignment).
			if (!IsNonNegativeInteger(Value))
			{
				S.Error(FString::Printf(TEXT("Property '%s' CustomPrimitiveData expects a non-negative integer index"), *Prop.Name.ToString()), ErrLine, ErrCol);
				return;
			}
			Prop.bUseCustomPrimitiveData = true;
			Prop.PrimitiveDataIndex = FCString::Atoi(*Value);
		}
		else if (Key == TEXT("SamplerType"))
		{
			// Only valid on a texture property, and only a non-virtual token (Virtual* -> use SL_VTSAMPLE).
			const FString Token = Value.TrimQuotes();
			static const TCHAR* const Allowed[] = {
				TEXT("Color"), TEXT("LinearColor"), TEXT("Grayscale"), TEXT("LinearGrayscale"),
				TEXT("Alpha"), TEXT("Normal"), TEXT("Masks"), TEXT("DistanceFieldFont"), TEXT("Data"),
			};
			bool bOk = false;
			for (const TCHAR* A : Allowed) { if (Token == A) { bOk = true; break; } }
			if (!bOk)
			{
				S.Error(FString::Printf(TEXT("Property '%s' has invalid SamplerType '%s' (use Color/LinearColor/Normal/Grayscale/LinearGrayscale/Masks/Alpha/DistanceFieldFont/Data; Virtual* belongs to SL_VTSAMPLE)"),
					*Prop.Name.ToString(), *Token), ErrLine, ErrCol);
				return;
			}
			Prop.SamplerType = Token;
		}
		else
		{
			S.Error(FString::Printf(TEXT("Property '%s' has unknown specifier '%s'"), *Prop.Name.ToString(), *Key), ErrLine, ErrCol);
		}
	}

	void ParseProperty(FScanner& S, FShaderLabModel& Model)
	{
		// SL_PROPERTY( <specifiers> ) — record the '(' position so specifier errors point at the macro.
		S.SkipTrivia();
		const int32 SpecLine = S.Line;
		const int32 SpecCol = S.Column;
		FString SpecInner;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), SpecInner))
		{
			return;
		}

		FShaderLabProperty Prop;
		Prop.SortPriority = Model.Properties.Num();
		int32 NameLine = SpecLine;
		int32 NameCol = SpecCol;

		// The HLSL declaration following the macro determines name + type + default.
		S.SkipTrivia();
		if (S.Peek() == TEXT('#'))
		{
			// `#define NAME VALUE` => StaticBool.
			S.Advance(); // '#'
			FString Directive;
			if (!S.ReadIdentifier(Directive) || Directive != TEXT("define"))
			{
				S.Error(TEXT("SL_PROPERTY on a preprocessor line expects `#define Name 0|1`"));
				return;
			}
			FString Name;
			if (!S.ReadIdentifier(Name))
			{
				S.Error(TEXT("StaticBool `#define` is missing a name"));
				return;
			}
			NameLine = S.Line;
			NameCol = S.Column;
			// Remainder of the line is the value (1/0/true/false), minus any trailing comment.
			FString ValueLine;
			while (!S.IsEnd() && S.Peek() != TEXT('\n'))
			{
				ValueLine.AppendChar(S.Advance());
			}
			int32 Cut = ValueLine.Len();
			const int32 LineComment = ValueLine.Find(TEXT("//"));
			const int32 BlockComment = ValueLine.Find(TEXT("/*"));
			if (LineComment != INDEX_NONE) { Cut = FMath::Min(Cut, LineComment); }
			if (BlockComment != INDEX_NONE) { Cut = FMath::Min(Cut, BlockComment); }
			ValueLine = ValueLine.Left(Cut).TrimStartAndEnd();
			Prop.Name = FName(*Name);
			Prop.Type = EShaderLabPropertyType::StaticBool;
			if (!ParseBool(ValueLine, Prop.bStaticBoolDefault))
			{
				S.Error(FString::Printf(TEXT("StaticBool '%s' default must be 0/1 or true/false"), *Name));
				return;
			}
		}
		else
		{
			FString TypeTok;
			if (!S.ReadIdentifier(TypeTok))
			{
				S.Error(TEXT("SL_PROPERTY must be followed by an HLSL declaration"));
				return;
			}
			if (!InferPropertyType(TypeTok, Prop.Type))
			{
				S.Error(FString::Printf(TEXT("Unsupported property type '%s' (use float/float3/float4/Texture2D/TextureCube/Texture2DArray/Texture3D/TextureCubeArray or `#define` for StaticBool)"), *TypeTok));
				return;
			}
			FString Name;
			if (!S.ReadIdentifier(Name))
			{
				S.Error(FString::Printf(TEXT("Property of type '%s' is missing a name"), *TypeTok));
				return;
			}
			NameLine = S.Line;
			NameCol = S.Column;
			Prop.Name = FName(*Name);

			const bool bIsTexture = ShaderLabIsTextureType(Prop.Type);
			if (bIsTexture)
			{
				// `Texture2D Name;` (no initializer) optionally followed by `SamplerState NameSampler;`.
				if (!S.Expect(TEXT(';'), TEXT("after a texture property")))
				{
					return;
				}
				S.SkipTrivia();
				const TCHAR* Save = S.Ptr;
				const int32 SaveLine = S.Line, SaveCol = S.Column;
				FString Maybe;
				if (S.ReadIdentifier(Maybe) && Maybe == TEXT("SamplerState"))
				{
					FString SamplerName;
					S.ReadIdentifier(SamplerName);
					S.Expect(TEXT(';'), TEXT("after a SamplerState declaration"));
				}
				else
				{
					// Not a sampler — rewind so the main loop sees this construct.
					S.Ptr = Save; S.Line = SaveLine; S.Column = SaveCol;
				}
			}
			else
			{
				// Scalar/Color/Vector: read the `= <initializer>;` for the default value.
				if (S.Match(TEXT('=')))
				{
					FString Init;
					S.ReadUntilSemicolon(Init);
					switch (Prop.Type)
					{
					case EShaderLabPropertyType::Scalar:
						Prop.ScalarDefault = FCString::Atof(*Init);
						break;
					case EShaderLabPropertyType::Color:
					case EShaderLabPropertyType::Vector:
						if (!ParseVectorInitializer(Init, Prop.VectorDefault))
						{
							S.Error(FString::Printf(TEXT("Property '%s' default must be floatN(...)"), *Name));
							return;
						}
						break;
					default:
						break;
					}
				}
				if (!S.Expect(TEXT(';'), TEXT("after a property declaration")))
				{
					return;
				}
			}
		}

		// Specifiers (override SortPriority/DisplayName/etc.).
		for (const FString& Arg : SplitTopLevel(SpecInner, TEXT(',')))
		{
			ApplyPropertySpecifier(S, Arg, Prop, SpecLine, SpecCol);
			if (S.bFailed)
			{
				return;
			}
		}
		// CustomPrimitiveData contract: only Scalar/Vector support it in UE, and it is mutually exclusive
		// with the slider clamps (the MIC editor disables the slider under bUseCustomPrimitiveData).
		if (Prop.bUseCustomPrimitiveData)
		{
			if (Prop.Type != EShaderLabPropertyType::Scalar && Prop.Type != EShaderLabPropertyType::Vector)
			{
				S.Error(FString::Printf(TEXT("Property '%s': CustomPrimitiveData is only valid on Scalar (float) or Vector (float4) properties"), *Prop.Name.ToString()), NameLine, NameCol);
				return;
			}
			if (Prop.bHasClampMin || Prop.bHasClampMax)
			{
				S.Error(FString::Printf(TEXT("Property '%s': ClampMin/ClampMax cannot be combined with CustomPrimitiveData"), *Prop.Name.ToString()), NameLine, NameCol);
				return;
			}
		}
		// SamplerType is only meaningful on a texture property.
		if (!Prop.SamplerType.IsEmpty() && !ShaderLabIsTextureType(Prop.Type))
		{
			S.Error(FString::Printf(TEXT("Property '%s': SamplerType is only valid on a texture property"), *Prop.Name.ToString()), NameLine, NameCol);
			return;
		}
		if (Model.FindProperty(Prop.Name) != nullptr)
		{
			S.Error(FString::Printf(TEXT("Duplicate property name '%s'"), *Prop.Name.ToString()), NameLine, NameCol);
			return;
		}
		Model.Properties.Add(MoveTemp(Prop));
	}

	/**
	 * At a '#include' directive ('#'+'include' already consumed). A `.uslfunc` path (or any include
	 * annotated by a preceding SL_IMPORT) is recorded as a function-library import; other quoted paths are
	 * real `.ush` library dependencies. bIsImport carries an explicit SL_IMPORT annotation (with Namespace).
	 */
	void ParseInclude(FScanner& S, FShaderLabModel& Model, bool bIsImport, const FString& Namespace, int32 ImportLine)
	{
		FString Path;
		if (!S.ReadString(Path))
		{
			if (bIsImport)
			{
				S.Error(TEXT("SL_IMPORT must annotate a `#include \"...uslfunc\"` directive"));
				return;
			}
			// Tolerate angle-bracket includes by skipping the line; ShaderLab uses quoted virtual paths.
			S.SkipToEndOfLine();
			return;
		}

		const bool bUslFunc = Path.EndsWith(TEXT(".uslfunc"), ESearchCase::IgnoreCase);
		if (bIsImport || bUslFunc)
		{
			if (!bUslFunc)
			{
				S.Error(FString::Printf(TEXT("SL_IMPORT expects a `.uslfunc` library path, got '%s'"), *Path));
				return;
			}
			FShaderLabImport Import;
			Import.Path = Path;
			Import.Namespace = Namespace;
			Import.Line = ImportLine > 0 ? ImportLine : S.Line;
			Model.Imports.Add(MoveTemp(Import));
			return;
		}

		if (!IsAuthoringShimInclude(Path))
		{
			Model.Includes.Add(Path);
		}
	}

	/** Parse `SL_IMPORT( [Namespace = "..."] )` options; fills OutNamespace. Returns false on error. */
	bool ParseImport(FScanner& S, FString& OutNamespace)
	{
		const int32 SpecLine = S.Line, SpecCol = S.Column;
		FString Inner;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), Inner))
		{
			return false;
		}
		for (const FString& StmtRaw : SplitTopLevel(Inner, TEXT(',')))
		{
			const FString Stmt = StmtRaw.TrimStartAndEnd();
			if (Stmt.IsEmpty())
			{
				continue;
			}
			FString Key, Value;
			if (!Stmt.Split(TEXT("="), &Key, &Value))
			{
				S.Error(FString::Printf(TEXT("Malformed SL_IMPORT option '%s' (expected Key = Value)"), *Stmt), SpecLine, SpecCol);
				return false;
			}
			Key = Key.TrimStartAndEnd();
			Value = Value.TrimStartAndEnd().TrimQuotes();
			if (Key == TEXT("Namespace"))
			{
				OutNamespace = Value;
			}
			else
			{
				S.Error(FString::Printf(TEXT("Unknown SL_IMPORT option '%s'"), *Key), SpecLine, SpecCol);
				return false;
			}
		}
		return true;
	}

	/** SL_FUNCTION() <ret> <Name>(<params>) { <body> } — a reusable library function (`.uslfunc` only). */
	void ParseFunction(FScanner& S, FShaderLabModel& Model)
	{
		FString Ignored;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), Ignored)) // SL_FUNCTION()
		{
			return;
		}
		S.SkipTrivia();
		const int32 DeclLine = S.Line, DeclCol = S.Column;

		FString RetType;
		if (!S.ReadIdentifier(RetType))
		{
			S.Error(TEXT("Expected a function declaration after SL_FUNCTION"));
			return;
		}
		FString Name, SigInner, Body;
		int32 BodyLine = 0;
		if (!S.ReadIdentifier(Name))
		{
			S.Error(TEXT("Expected a function name"));
			return;
		}
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), SigInner))
		{
			return;
		}
		if (!S.ReadBalanced(TEXT('{'), TEXT('}'), Body, &BodyLine))
		{
			return;
		}
		const FName FnName(*Name);
		if (Model.Functions.ContainsByPredicate([&FnName](const FShaderLabFunction& E) { return E.Name == FnName; }))
		{
			S.Error(FString::Printf(TEXT("Duplicate function name '%s'"), *Name), DeclLine, DeclCol);
			return;
		}
		FShaderLabFunction Fn;
		Fn.Name = FnName;
		Fn.ReturnType = RetType;
		Fn.SignatureInner = MoveTemp(SigInner);
		Fn.Body = MoveTemp(Body);
		Fn.BodyLine = BodyLine;
		Model.Functions.Add(MoveTemp(Fn));
	}

	/**
	 * Parse BSDF node modifiers from an SL_SURFACE/SL_SLAB(...) specifier list. Empty list is fine. Each modifier
	 * is validated for applicability to BsdfType (contract-style: a modifier the target BSDF can't consume is a
	 * hard error, not a silent no-op): SubsurfaceProfile -> Slab/Eye; SpecularProfile/SubSurfaceType -> Slab;
	 * ToonProfile -> Toon.
	 */
	bool ParseBsdfModifiers(FScanner& S, const FString& Inner, EShaderLabBsdfType BsdfType, FShaderLabBsdfModifiers& Out, const TCHAR* What)
	{
		const bool bIsSlab = (BsdfType == EShaderLabBsdfType::Slab);
		const bool bIsEye = (BsdfType == EShaderLabBsdfType::Eye);
		const bool bIsToon = (BsdfType == EShaderLabBsdfType::Toon);
		for (const FString& StmtRaw : SplitTopLevel(Inner, TEXT(',')))
		{
			const FString Stmt = StmtRaw.TrimStartAndEnd();
			if (Stmt.IsEmpty()) { continue; }
			FString Key, Value;
			if (!Stmt.Split(TEXT("="), &Key, &Value))
			{
				S.Error(FString::Printf(TEXT("%s has malformed specifier '%s' (expected Key = Value)"), What, *Stmt));
				return false;
			}
			Key = Key.TrimStartAndEnd();
			Value = Value.TrimStartAndEnd().TrimQuotes();
			if (Key == TEXT("SubsurfaceProfile"))
			{
				if (!bIsSlab && !bIsEye) { S.Error(FString::Printf(TEXT("%s: SubsurfaceProfile only applies to SL_SURFACE/SL_SLAB or SL_EYE"), What)); return false; }
				Out.SubsurfaceProfilePath = Value;
			}
			else if (Key == TEXT("SpecularProfile"))
			{
				if (!bIsSlab) { S.Error(FString::Printf(TEXT("%s: SpecularProfile only applies to SL_SURFACE/SL_SLAB"), What)); return false; }
				Out.SpecularProfilePath = Value;
			}
			else if (Key == TEXT("SubSurfaceType"))
			{
				if (!bIsSlab) { S.Error(FString::Printf(TEXT("%s: SubSurfaceType only applies to SL_SURFACE/SL_SLAB"), What)); return false; }
				Out.SubSurfaceType = Value;
			}
			else if (Key == TEXT("ToonProfile"))
			{
				if (!bIsToon) { S.Error(FString::Printf(TEXT("%s: ToonProfile only applies to SL_TOON"), What)); return false; }
				Out.ToonProfilePath = Value;
			}
			else { S.Error(FString::Printf(TEXT("%s has unknown specifier '%s' (use SubsurfaceProfile/SpecularProfile/ToonProfile/SubSurfaceType)"), What, *Key)); return false; }
		}
		return true;
	}

	/** SL_COLLECTION(Path="...", [Parameter="..."]) floatN <Name>; — a Material Parameter Collection read. */
	void ParseCollection(FScanner& S, FShaderLabModel& Model)
	{
		FString Inner;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), Inner))
		{
			return;
		}
		FShaderLabCollectionParam C;
		for (const FString& StmtRaw : SplitTopLevel(Inner, TEXT(',')))
		{
			const FString Stmt = StmtRaw.TrimStartAndEnd();
			if (Stmt.IsEmpty()) { continue; }
			FString Key, Value;
			if (!Stmt.Split(TEXT("="), &Key, &Value))
			{
				S.Error(FString::Printf(TEXT("Malformed SL_COLLECTION specifier '%s' (expected Key = Value)"), *Stmt));
				return;
			}
			Key = Key.TrimStartAndEnd();
			Value = Value.TrimStartAndEnd().TrimQuotes();
			if (Key == TEXT("Path")) { C.CollectionPath = Value; }
			else if (Key == TEXT("Parameter")) { C.ParameterName = FName(*Value); }
			else { S.Error(FString::Printf(TEXT("SL_COLLECTION has unknown specifier '%s' (use Path / Parameter)"), *Key)); return; }
		}
		S.SkipTrivia();
		const int32 DeclLine = S.Line, DeclCol = S.Column;
		FString TypeTok;
		if (!S.ReadIdentifier(TypeTok))
		{
			S.Error(TEXT("SL_COLLECTION must be followed by a `float/float3/float4 <Name>;` declaration"), DeclLine, DeclCol);
			return;
		}
		if (!InferPropertyType(TypeTok, C.Type)
			|| !(C.Type == EShaderLabPropertyType::Scalar || C.Type == EShaderLabPropertyType::Color || C.Type == EShaderLabPropertyType::Vector))
		{
			S.Error(FString::Printf(TEXT("SL_COLLECTION type must be float/float3/float4, got '%s'"), *TypeTok), DeclLine, DeclCol);
			return;
		}
		FString Name;
		if (!S.ReadIdentifier(Name))
		{
			S.Error(TEXT("SL_COLLECTION declaration is missing a name"), DeclLine, DeclCol);
			return;
		}
		if (!S.Expect(TEXT(';'), TEXT("after an SL_COLLECTION declaration")))
		{
			return;
		}
		if (C.CollectionPath.IsEmpty())
		{
			S.Error(FString::Printf(TEXT("SL_COLLECTION '%s' requires Path = \"/Game/...\""), *Name), DeclLine, DeclCol);
			return;
		}
		C.Name = FName(*Name);
		C.Line = DeclLine;
		if (C.ParameterName.IsNone()) { C.ParameterName = C.Name; }
		if (Model.Collections.ContainsByPredicate([&C](const FShaderLabCollectionParam& E) { return E.Name == C.Name; }))
		{
			S.Error(FString::Printf(TEXT("Duplicate SL_COLLECTION name '%s'"), *Name), DeclLine, DeclCol);
			return;
		}
		Model.Collections.Add(MoveTemp(C));
	}

	/**
	 * Parse a pre-sample `UV = <spec>` value: `TexCoord<N>` (a texcoord set), `World` (RVT only — derive from
	 * world position), or a bare identifier naming an SL_VALUE float2 block (validated at build time, since the
	 * block may be declared later in the file). Returns false (and reports) on a malformed spec.
	 */
	bool ParseUVSpec(FScanner& S, const FString& RawValue, bool bAllowWorld, const TCHAR* What, FShaderLabUV& Out)
	{
		const FString V = RawValue.TrimStartAndEnd().TrimQuotes();
		if (V.StartsWith(TEXT("TexCoord")))
		{
			const FString IdxStr = V.Mid(8);
			if (!IsNonNegativeInteger(IdxStr))
			{
				S.Error(FString::Printf(TEXT("%s: UV 'TexCoord<N>' expects a non-negative integer, got '%s'"), What, *V));
				return false;
			}
			Out.Kind = FShaderLabUV::EKind::TexCoord;
			Out.TexCoordIndex = FCString::Atoi(*IdxStr);
			return true;
		}
		if (V == TEXT("World"))
		{
			if (!bAllowWorld)
			{
				S.Error(FString::Printf(TEXT("%s: UV = World is only valid for SL_RVTSAMPLE"), What));
				return false;
			}
			Out.Kind = FShaderLabUV::EKind::World;
			return true;
		}
		if (V.IsEmpty())
		{
			S.Error(FString::Printf(TEXT("%s: UV is empty (use TexCoord<N>, a float2 SL_VALUE block name%s)"), What, bAllowWorld ? TEXT(", or World") : TEXT("")));
			return false;
		}
		Out.Kind = FShaderLabUV::EKind::ValueBlock;
		Out.ValueBlockName = FName(*V);
		return true;
	}

	/** SL_VTSAMPLE(DefaultTexture="...", [SamplerType=Virtual*], [UV=...]) float4 <Name>; — a streaming VT read. */
	void ParseVTSample(FScanner& S, FShaderLabModel& Model)
	{
		FString Inner;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), Inner))
		{
			return;
		}
		FShaderLabVTSample VT;
		bool bHasUV = false;
		for (const FString& StmtRaw : SplitTopLevel(Inner, TEXT(',')))
		{
			const FString Stmt = StmtRaw.TrimStartAndEnd();
			if (Stmt.IsEmpty()) { continue; }
			FString Key, Value;
			if (!Stmt.Split(TEXT("="), &Key, &Value))
			{
				S.Error(FString::Printf(TEXT("Malformed SL_VTSAMPLE specifier '%s' (expected Key = Value)"), *Stmt));
				return;
			}
			Key = Key.TrimStartAndEnd();
			Value = Value.TrimStartAndEnd();
			if (Key == TEXT("DefaultTexture")) { VT.DefaultTexture = Value.TrimQuotes(); }
			else if (Key == TEXT("SamplerType"))
			{
				const FString Token = Value.TrimQuotes();
				static const TCHAR* const Virtuals[] = {
					TEXT("VirtualColor"), TEXT("VirtualGrayscale"), TEXT("VirtualAlpha"), TEXT("VirtualNormal"),
					TEXT("VirtualMasks"), TEXT("VirtualLinearColor"), TEXT("VirtualLinearGrayscale"),
				};
				bool bOk = false;
				for (const TCHAR* A : Virtuals) { if (Token == A) { bOk = true; break; } }
				if (!bOk)
				{
					S.Error(FString::Printf(TEXT("SL_VTSAMPLE SamplerType must be a Virtual* type (VirtualColor/VirtualNormal/...), got '%s'"), *Token));
					return;
				}
				VT.SamplerType = Token;
			}
			else if (Key == TEXT("UV")) { if (!ParseUVSpec(S, Value, /*bAllowWorld*/ false, TEXT("SL_VTSAMPLE"), VT.UV)) { return; } bHasUV = true; }
			else { S.Error(FString::Printf(TEXT("SL_VTSAMPLE has unknown specifier '%s' (use DefaultTexture / SamplerType / UV)"), *Key)); return; }
		}
		if (!bHasUV) { VT.UV.Kind = FShaderLabUV::EKind::TexCoord; VT.UV.TexCoordIndex = 0; }

		S.SkipTrivia();
		const int32 DeclLine = S.Line, DeclCol = S.Column;
		FString TypeTok;
		if (!S.ReadIdentifier(TypeTok) || TypeTok != TEXT("float4"))
		{
			S.Error(TEXT("SL_VTSAMPLE must be followed by a `float4 <Name>;` declaration"), DeclLine, DeclCol);
			return;
		}
		FString Name;
		if (!S.ReadIdentifier(Name))
		{
			S.Error(TEXT("SL_VTSAMPLE declaration is missing a name"), DeclLine, DeclCol);
			return;
		}
		if (!S.Expect(TEXT(';'), TEXT("after an SL_VTSAMPLE declaration")))
		{
			return;
		}
		VT.Name = FName(*Name);
		VT.Line = DeclLine;
		if (Model.VTSamples.ContainsByPredicate([&VT](const FShaderLabVTSample& E) { return E.Name == VT.Name; }))
		{
			S.Error(FString::Printf(TEXT("Duplicate SL_VTSAMPLE name '%s'"), *Name), DeclLine, DeclCol);
			return;
		}
		Model.VTSamples.Add(MoveTemp(VT));
	}

	/** SL_RVTSAMPLE(VirtualTexture="...", MaterialType=..., [UV=...]) FShaderLabRVT <Name>; — a Runtime VT read. */
	void ParseRVTSample(FScanner& S, FShaderLabModel& Model)
	{
		FString Inner;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), Inner))
		{
			return;
		}
		FShaderLabRVTSample RVT;
		bool bHasUV = false;
		for (const FString& StmtRaw : SplitTopLevel(Inner, TEXT(',')))
		{
			const FString Stmt = StmtRaw.TrimStartAndEnd();
			if (Stmt.IsEmpty()) { continue; }
			FString Key, Value;
			if (!Stmt.Split(TEXT("="), &Key, &Value))
			{
				S.Error(FString::Printf(TEXT("Malformed SL_RVTSAMPLE specifier '%s' (expected Key = Value)"), *Stmt));
				return;
			}
			Key = Key.TrimStartAndEnd();
			Value = Value.TrimStartAndEnd();
			if (Key == TEXT("VirtualTexture")) { RVT.VirtualTexture = Value.TrimQuotes(); }
			else if (Key == TEXT("MaterialType"))
			{
				const FString Token = Value.TrimQuotes();
				static const TCHAR* const Types[] = {
					TEXT("BaseColor"), TEXT("Mask4"), TEXT("BaseColor_Normal_Roughness"),
					TEXT("BaseColor_Normal_Specular"), TEXT("BaseColor_Normal_Specular_YCoCg"),
					TEXT("BaseColor_Normal_Specular_Mask_YCoCg"), TEXT("WorldHeight"), TEXT("Displacement"),
				};
				bool bOk = false;
				for (const TCHAR* A : Types) { if (Token == A) { bOk = true; break; } }
				if (!bOk)
				{
					S.Error(FString::Printf(TEXT("SL_RVTSAMPLE MaterialType '%s' is not a valid ERuntimeVirtualTextureMaterialType"), *Token));
					return;
				}
				RVT.MaterialType = Token;
			}
			else if (Key == TEXT("UV")) { if (!ParseUVSpec(S, Value, /*bAllowWorld*/ true, TEXT("SL_RVTSAMPLE"), RVT.UV)) { return; } bHasUV = true; }
			else { S.Error(FString::Printf(TEXT("SL_RVTSAMPLE has unknown specifier '%s' (use VirtualTexture / MaterialType / UV)"), *Key)); return; }
		}
		if (!bHasUV) { RVT.UV.Kind = FShaderLabUV::EKind::World; }

		S.SkipTrivia();
		const int32 DeclLine = S.Line, DeclCol = S.Column;
		FString TypeTok;
		if (!S.ReadIdentifier(TypeTok) || TypeTok != TEXT("FShaderLabRVT"))
		{
			S.Error(TEXT("SL_RVTSAMPLE must be followed by an `FShaderLabRVT <Name>;` declaration"), DeclLine, DeclCol);
			return;
		}
		FString Name;
		if (!S.ReadIdentifier(Name))
		{
			S.Error(TEXT("SL_RVTSAMPLE declaration is missing a name"), DeclLine, DeclCol);
			return;
		}
		if (!S.Expect(TEXT(';'), TEXT("after an SL_RVTSAMPLE declaration")))
		{
			return;
		}
		if (RVT.MaterialType.IsEmpty())
		{
			S.Error(FString::Printf(TEXT("SL_RVTSAMPLE '%s' requires MaterialType = <ERuntimeVirtualTextureMaterialType>"), *Name), DeclLine, DeclCol);
			return;
		}
		RVT.Name = FName(*Name);
		RVT.Line = DeclLine;
		if (Model.RVTSamples.ContainsByPredicate([&RVT](const FShaderLabRVTSample& E) { return E.Name == RVT.Name; }))
		{
			S.Error(FString::Printf(TEXT("Duplicate SL_RVTSAMPLE name '%s'"), *Name), DeclLine, DeclCol);
			return;
		}
		Model.RVTSamples.Add(MoveTemp(RVT));
	}

	/** SL_RVTOUTPUT() void <Name>(inout FShaderLabRVTOutput O){...} — write channels into a Runtime VT. */
	void ParseRVTOutput(FScanner& S, FShaderLabModel& Model)
	{
		FString SpecInner;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), SpecInner))
		{
			return;
		}
		if (!SpecInner.TrimStartAndEnd().IsEmpty())
		{
			S.Error(TEXT("SL_RVTOUTPUT takes no specifiers"));
			return;
		}
		if (Model.bHasRVTOutput)
		{
			S.Error(TEXT("A shader may declare only one SL_RVTOUTPUT block"));
			return;
		}
		S.SkipTrivia();
		const int32 DeclLine = S.Line, DeclCol = S.Column;
		FString Name, SigInner, Body;
		int32 BodyLine = 0;
		if (!ParseAnnotatedFunction(S, Name, SigInner, Body, BodyLine))
		{
			return;
		}
		TArray<FShaderLabEntryParam> Params;
		if (!ParseEntryParams(SigInner, Params) || Params.Num() < 1)
		{
			S.Error(TEXT("SL_RVTOUTPUT must take an (inout FShaderLabRVTOutput) parameter"), DeclLine, DeclCol);
			return;
		}
		if (!ValidateBodyParameters(S, Params, Body, TEXT("FMaterialPixelParameters"), /*bRequireStruct*/ true,
			TEXT("SL_RVTOUTPUT"), DeclLine, DeclCol))
		{
			return;
		}
		if (Params.Last().Type != TEXT("FShaderLabRVTOutput"))
		{
			S.Error(FString::Printf(TEXT("SL_RVTOUTPUT must take an (inout FShaderLabRVTOutput), got '%s'"), *Params.Last().Type), DeclLine, DeclCol);
			return;
		}
		Model.bHasRVTOutput = true;
		Model.RVTOutputParamName = Params.Last().Name;
		Model.RVTOutputBody = MoveTemp(Body);
		Model.RVTOutputBodyLine = BodyLine;
	}

	void ParseEntry(FScanner& S, FShaderLabModel& Model, const FString& Marker)
	{
		// SL_SURFACE(...) accepts BSDF modifier specifiers; the other entries take no args.
		FString SpecInner;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), SpecInner))
		{
			return;
		}
		if (Marker != TEXT("SL_SURFACE") && !SpecInner.TrimStartAndEnd().IsEmpty())
		{
			S.Error(FString::Printf(TEXT("%s takes no specifiers (only SL_SURFACE/SL_SLAB accept BSDF modifiers)"), *Marker));
			return;
		}
		FShaderLabBsdfModifiers EntryMods;
		if (Marker == TEXT("SL_SURFACE") && !ParseBsdfModifiers(S, SpecInner, EShaderLabBsdfType::Slab, EntryMods, *Marker))
		{
			return;
		}
		S.SkipTrivia();
		const int32 DeclLine = S.Line, DeclCol = S.Column;
		FString Name, SigInner, Body;
		int32 BodyLine = 0;
		if (!ParseAnnotatedFunction(S, Name, SigInner, Body, BodyLine))
		{
			return;
		}
		TArray<FShaderLabEntryParam> Params;
		if (!ParseEntryParams(SigInner, Params))
		{
			S.Error(FString::Printf(TEXT("%s has a malformed parameter signature"), *Marker));
			return;
		}

		// Vertex/Interpolator run at vertex frequency; Surface/PostProcess/UI at pixel frequency. An optional
		// explicit `Parameters` context parameter must match that frequency (see ValidateBodyParameters).
		const bool bVertexEntry = (Marker == TEXT("SL_VERTEX"));
		const TCHAR* ParamsType = bVertexEntry ? TEXT("FMaterialVertexParameters") : TEXT("FMaterialPixelParameters");
		if (!ValidateBodyParameters(S, Params, Body, ParamsType, /*bRequireStruct*/ true, *Marker, DeclLine, DeclCol))
		{
			return;
		}

		if (Marker == TEXT("SL_VERTEX"))
		{
			Model.VertexParams = MoveTemp(Params);
			Model.VertexBody = MoveTemp(Body);
			Model.VertexBodyLine = BodyLine;
			Model.bHasVertex = true;
			return;
		}

		if (Model.bHasSurface)
		{
			S.Error(TEXT("A shader may declare only one pixel entry (SL_SURFACE/SL_POSTPROCESS/SL_UI)"));
			return;
		}
		Model.SurfaceParams = MoveTemp(Params);
		Model.SurfaceBody = MoveTemp(Body);
		Model.SurfaceBodyLine = BodyLine;
		Model.bHasSurface = true;
		Model.SurfaceEntry = (Marker == TEXT("SL_POSTPROCESS")) ? EShaderLabEntry::PostProcess
			: (Marker == TEXT("SL_UI")) ? EShaderLabEntry::UI
			: EShaderLabEntry::Surface;
		if (Model.SurfaceEntry == EShaderLabEntry::Surface)
		{
			Model.SurfaceModifiers = MoveTemp(EntryMods);
		}
	}

	/**
	 * Parse a named BSDF block: `SL_SLAB()`/`SL_HAIR()`/... `void <Name>(inout F<Bsdf> X){...}`. BsdfType comes
	 * from the marker; ExpectedStruct is the required output-struct type name (e.g. "FShaderLabHair"). Blocks go
	 * into Model.Slabs; a single dedicated (non-Slab) block with no SL_FRONTMATERIAL is auto-rooted at end-of-parse.
	 */
	void ParseBsdfBlock(FScanner& S, FShaderLabModel& Model, EShaderLabBsdfType BsdfType, const TCHAR* Marker, const TCHAR* ExpectedStruct)
	{
		FString SpecInner;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), SpecInner)) // marker(...)
		{
			return;
		}
		FShaderLabBsdfModifiers BlockMods;
		if (!ParseBsdfModifiers(S, SpecInner, BsdfType, BlockMods, Marker))
		{
			return;
		}
		S.SkipTrivia();
		const int32 DeclLine = S.Line, DeclCol = S.Column;
		FString Name, SigInner, Body;
		int32 BodyLine = 0;
		if (!ParseAnnotatedFunction(S, Name, SigInner, Body, BodyLine))
		{
			return;
		}
		TArray<FShaderLabEntryParam> Params;
		if (!ParseEntryParams(SigInner, Params) || Params.Num() < 1)
		{
			S.Error(FString::Printf(TEXT("%s '%s' must take an (inout %s) parameter"), Marker, *Name, ExpectedStruct), DeclLine, DeclCol);
			return;
		}
		if (!ValidateBodyParameters(S, Params, Body, TEXT("FMaterialPixelParameters"), /*bRequireStruct*/ true,
			*FString::Printf(TEXT("%s '%s'"), Marker, *Name), DeclLine, DeclCol))
		{
			return;
		}
		if (Params.Last().Type != ExpectedStruct)
		{
			S.Error(FString::Printf(TEXT("%s '%s' must take an (inout %s), got '%s'"), Marker, *Name, ExpectedStruct, *Params.Last().Type), DeclLine, DeclCol);
			return;
		}
		const FName SlabName(*Name);
		if (Model.Slabs.ContainsByPredicate([&SlabName](const FShaderLabSlab& E) { return E.Name == SlabName; }))
		{
			S.Error(FString::Printf(TEXT("Duplicate slab name '%s'"), *Name), DeclLine, DeclCol);
			return;
		}
		FShaderLabSlab Slab;
		Slab.Name = SlabName;
		Slab.BsdfType = BsdfType;
		Slab.OutParamName = Params.Last().Name;
		Slab.Body = MoveTemp(Body);
		Slab.BodyLine = BodyLine;
		Slab.Modifiers = MoveTemp(BlockMods);
		Model.Slabs.Add(MoveTemp(Slab));
	}

	void ParseValue(FScanner& S, FShaderLabModel& Model)
	{
		FString Ignored;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), Ignored)) // SL_VALUE()
		{
			return;
		}
		S.SkipTrivia();
		const int32 DeclLine = S.Line, DeclCol = S.Column;
		FString Name, SigInner, Body, RetType;
		int32 BodyLine = 0;
		if (!ParseAnnotatedFunction(S, Name, SigInner, Body, BodyLine, &RetType))
		{
			return;
		}
		// Scalar (float) blocks are mix factors / material outputs; a float2 block may serve as a pre-sample UV.
		if (RetType != TEXT("float") && RetType != TEXT("float2"))
		{
			S.Error(FString::Printf(TEXT("SL_VALUE '%s' return type must be float or float2, got '%s'"), *Name, *RetType), DeclLine, DeclCol);
			return;
		}
		TArray<FShaderLabEntryParam> Params;
		if (!ParseEntryParams(SigInner, Params))
		{
			S.Error(FString::Printf(TEXT("Value '%s' has a malformed parameter signature"), *Name), DeclLine, DeclCol);
			return;
		}
		if (!ValidateBodyParameters(S, Params, Body, TEXT("FMaterialPixelParameters"), /*bRequireStruct*/ false,
			*FString::Printf(TEXT("Value '%s'"), *Name), DeclLine, DeclCol))
		{
			return;
		}
		const FName ValueName(*Name);
		if (Model.Values.ContainsByPredicate([&ValueName](const FShaderLabValue& E) { return E.Name == ValueName; }))
		{
			S.Error(FString::Printf(TEXT("Duplicate value name '%s'"), *Name), DeclLine, DeclCol);
			return;
		}
		FShaderLabValue Value;
		Value.Name = ValueName;
		Value.ReturnType = RetType;
		Value.Body = MoveTemp(Body);
		Value.BodyLine = BodyLine;
		Model.Values.Add(MoveTemp(Value));
	}

	/** True if `Type` is a legal Vertex Interpolator return type (mapped to a float1..4 interpolant). */
	bool IsInterpolatorReturnType(const FString& Type)
	{
		return Type == TEXT("float") || Type == TEXT("float2") || Type == TEXT("float3") || Type == TEXT("float4");
	}

	/**
	 * SL_INTERPOLATOR() floatN <Name>() { return <vertex-frequency HLSL>; }
	 * A value computed at vertex frequency and interpolated to the pixel shader; read via
	 * `UE_Interpolator(Name)`. Mirrors ParseValue but records the (validated) float return type.
	 */
	void ParseInterpolator(FScanner& S, FShaderLabModel& Model)
	{
		FString Ignored;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), Ignored)) // SL_INTERPOLATOR()
		{
			return;
		}
		S.SkipTrivia();
		const int32 DeclLine = S.Line, DeclCol = S.Column;

		FString RetType;
		if (!S.ReadIdentifier(RetType))
		{
			S.Error(TEXT("Expected a function declaration after SL_INTERPOLATOR"));
			return;
		}
		if (!IsInterpolatorReturnType(RetType))
		{
			S.Error(FString::Printf(TEXT("SL_INTERPOLATOR return type must be float/float2/float3/float4, got '%s'"), *RetType), DeclLine, DeclCol);
			return;
		}
		FString Name, SigInner, Body;
		int32 BodyLine = 0;
		if (!S.ReadIdentifier(Name))
		{
			S.Error(TEXT("Expected an interpolator name"));
			return;
		}
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), SigInner))
		{
			return;
		}
		if (!S.ReadBalanced(TEXT('{'), TEXT('}'), Body, &BodyLine))
		{
			return;
		}
		TArray<FShaderLabEntryParam> Params;
		if (!ParseEntryParams(SigInner, Params))
		{
			S.Error(FString::Printf(TEXT("Interpolator '%s' has a malformed parameter signature"), *Name), DeclLine, DeclCol);
			return;
		}
		if (!ValidateBodyParameters(S, Params, Body, TEXT("FMaterialVertexParameters"), /*bRequireStruct*/ false,
			*FString::Printf(TEXT("Interpolator '%s'"), *Name), DeclLine, DeclCol))
		{
			return;
		}
		const FName IName(*Name);
		if (Model.Interpolators.ContainsByPredicate([&IName](const FShaderLabInterpolator& E) { return E.Name == IName; }))
		{
			S.Error(FString::Printf(TEXT("Duplicate interpolator name '%s'"), *Name), DeclLine, DeclCol);
			return;
		}
		FShaderLabInterpolator Interp;
		Interp.Name = IName;
		Interp.ReturnType = RetType;
		Interp.Body = MoveTemp(Body);
		Interp.BodyLine = BodyLine;
		Model.Interpolators.Add(MoveTemp(Interp));
	}

	/** Capture the current physical line verbatim as a free-code chunk (non-#include preprocessor lines). */
	void CaptureLocalLine(FScanner& S, FShaderLabModel& Model)
	{
		const int32 StartLine = S.Line;
		FString Text;
		// Honor backslash line-continuations so a multi-line `#define` is captured whole.
		while (!S.IsEnd())
		{
			bool bContinued = false;
			while (!S.IsEnd() && S.Peek() != TEXT('\n'))
			{
				const TCHAR C = S.Advance();
				Text.AppendChar(C);
				bContinued = (C == TEXT('\\'));
			}
			if (bContinued && !S.IsEnd())
			{
				Text.AppendChar(S.Advance()); // consume '\n' and keep going onto the continued line
				continue;
			}
			break;
		}
		FShaderLabLocalCode LC;
		LC.Text = Text.TrimEnd();
		LC.Line = StartLine;
		Model.LocalCode.Add(MoveTemp(LC));
	}

	/**
	 * Capture one free top-level HLSL declaration verbatim (function / struct / global / prototype /
	 * typedef) as a local-code chunk. Reads the signature up to a depth-0 '{' (then the balanced body
	 * plus an optional trailing ';') or a depth-0 ';'. Comment/string/char literals are skipped so a
	 * '{'/';' inside them does not terminate early. Returns false (with an error) if unterminated.
	 */
	bool CaptureLocalDeclaration(FScanner& S, FShaderLabModel& Model)
	{
		const int32 StartLine = S.Line;
		FString Sig;
		int32 Paren = 0, Bracket = 0;
		bool bBrace = false, bSemicolon = false;

		while (!S.IsEnd())
		{
			const TCHAR C = S.Peek();
			if (C == TEXT('/') && S.Peek(1) == TEXT('/'))
			{
				while (!S.IsEnd() && S.Peek() != TEXT('\n')) { Sig.AppendChar(S.Advance()); }
				continue;
			}
			if (C == TEXT('/') && S.Peek(1) == TEXT('*'))
			{
				Sig.AppendChar(S.Advance());
				Sig.AppendChar(S.Advance());
				while (!S.IsEnd() && !(S.Peek() == TEXT('*') && S.Peek(1) == TEXT('/'))) { Sig.AppendChar(S.Advance()); }
				if (!S.IsEnd()) { Sig.AppendChar(S.Advance()); Sig.AppendChar(S.Advance()); }
				continue;
			}
			if (C == TEXT('"') || C == TEXT('\''))
			{
				const TCHAR Quote = C;
				Sig.AppendChar(S.Advance());
				while (!S.IsEnd() && S.Peek() != Quote)
				{
					const TCHAR Ch = S.Advance();
					Sig.AppendChar(Ch);
					if (Ch == TEXT('\\') && !S.IsEnd()) { Sig.AppendChar(S.Advance()); }
				}
				if (!S.IsEnd()) { Sig.AppendChar(S.Advance()); }
				continue;
			}
			if (C == TEXT('(')) { ++Paren; Sig.AppendChar(S.Advance()); continue; }
			if (C == TEXT(')')) { --Paren; Sig.AppendChar(S.Advance()); continue; }
			if (C == TEXT('[')) { ++Bracket; Sig.AppendChar(S.Advance()); continue; }
			if (C == TEXT(']')) { --Bracket; Sig.AppendChar(S.Advance()); continue; }
			if (Paren == 0 && Bracket == 0 && C == TEXT('{')) { bBrace = true; break; }
			if (Paren == 0 && Bracket == 0 && C == TEXT(';')) { Sig.AppendChar(S.Advance()); bSemicolon = true; break; }
			Sig.AppendChar(S.Advance());
		}

		FString Text = MoveTemp(Sig);
		if (bBrace)
		{
			// Position is at the '{'. Capture the balanced body verbatim and any trailing ';'.
			FString Inner;
			if (!S.ReadBalanced(TEXT('{'), TEXT('}'), Inner))
			{
				return false;
			}
			Text += TEXT("{");
			Text += Inner;
			Text += TEXT("}");
			if (S.Match(TEXT(';'))) { Text += TEXT(";"); }
		}
		else if (!bSemicolon)
		{
			S.Error(TEXT("Unterminated top-level HLSL declaration (expected '{' or ';')"), StartLine);
			return false;
		}

		FShaderLabLocalCode LC;
		LC.Text = MoveTemp(Text);
		LC.Line = StartLine;
		Model.LocalCode.Add(MoveTemp(LC));
		return true;
	}

	/** Parse a scalar mix factor: a float literal, or a name (Value block / Scalar property, resolved later). */
	bool ParseTopoFactor(FScanner& S, FShaderLabFactor& Out)
	{
		S.SkipTrivia();
		const TCHAR C = S.Peek();
		if (FChar::IsDigit(C) || C == TEXT('.') || C == TEXT('-') || C == TEXT('+'))
		{
			FString Num;
			while (!S.IsEnd())
			{
				const TCHAR P = S.Peek();
				if (FChar::IsWhitespace(P) || P == TEXT(',') || P == TEXT(')'))
				{
					break;
				}
				Num.AppendChar(S.Advance());
			}
			Out.Kind = FShaderLabFactor::EKind::Literal;
			Out.Literal = FCString::Atof(*Num);
			return true;
		}
		FString Name;
		if (!S.ReadIdentifier(Name))
		{
			S.Error(TEXT("Expected a mix factor (number, Scalar property, or Value name)"));
			return false;
		}
		Out.Kind = FShaderLabFactor::EKind::Named;
		Out.Name = FName(*Name);
		return true;
	}

	/** Recursively parse a FrontMaterial topology expression; returns the node index (INDEX_NONE on error). */
	int32 ParseTopoExpr(FScanner& S, FShaderLabModel& Model)
	{
		S.SkipTrivia();
		const int32 NodeLine = S.Line; // source line of this operator/leaf token, for composition-error mapping
		FString Name;
		if (!S.ReadIdentifier(Name))
		{
			S.Error(TEXT("Expected a slab name or topology operator"));
			return INDEX_NONE;
		}
		S.SkipTrivia();
		if (S.Peek() != TEXT('('))
		{
			// Bare identifier => slab reference (leaf).
			FShaderLabTopoNode Leaf;
			Leaf.Op = EShaderLabOp::SlabRef;
			Leaf.SlabRef = FName(*Name);
			Leaf.SourceLine = NodeLine;
			return Model.Topology.Add(Leaf);
		}

		EShaderLabOp Op = EShaderLabOp::SlabRef;
		int32 NumExprChildren = 0;
		bool bFactor = false;
		if (Name == TEXT("VerticalLayer")) { Op = EShaderLabOp::VerticalLayer; NumExprChildren = 2; bFactor = true; }
		else if (Name == TEXT("HorizontalMix")) { Op = EShaderLabOp::HorizontalMix; NumExprChildren = 2; bFactor = true; }
		else if (Name == TEXT("Add")) { Op = EShaderLabOp::Add; NumExprChildren = 2; bFactor = false; }
		else if (Name == TEXT("Weight")) { Op = EShaderLabOp::Weight; NumExprChildren = 1; bFactor = true; }
		else if (Name == TEXT("Select")) { Op = EShaderLabOp::Select; NumExprChildren = 2; bFactor = true; }
		else
		{
			S.Error(FString::Printf(TEXT("Unknown topology operator '%s'"), *Name));
			return INDEX_NONE;
		}

		if (!S.Expect(TEXT('('), TEXT("after topology operator")))
		{
			return INDEX_NONE;
		}
		FShaderLabTopoNode Node;
		Node.Op = Op;
		Node.SourceLine = NodeLine;
		Node.ChildA = ParseTopoExpr(S, Model);
		if (S.bFailed) { return INDEX_NONE; }
		if (NumExprChildren >= 2)
		{
			if (!S.Expect(TEXT(','), TEXT("between topology operands"))) { return INDEX_NONE; }
			Node.ChildB = ParseTopoExpr(S, Model);
			if (S.bFailed) { return INDEX_NONE; }
		}
		if (bFactor)
		{
			if (!S.Expect(TEXT(','), TEXT("before topology mix factor"))) { return INDEX_NONE; }
			Node.bHasFactor = true;
			if (!ParseTopoFactor(S, Node.Factor)) { return INDEX_NONE; }
		}
		S.SkipTrivia();
		if (S.Peek() == TEXT(','))
		{
			S.Error(FString::Printf(TEXT("Topology operator '%s' has too many arguments"), *Name));
			return INDEX_NONE;
		}
		if (!S.Expect(TEXT(')'), TEXT("to close topology operator"))) { return INDEX_NONE; }
		return Model.Topology.Add(Node);
	}

	void ParseFrontMaterial(FScanner& S, FShaderLabModel& Model)
	{
		// SL_FRONTMATERIAL( <topology expression> ) — parsed in place on the main scanner so topology
		// diagnostics report the real .usl line/column.
		if (!S.Expect(TEXT('('), TEXT("after SL_FRONTMATERIAL")))
		{
			return;
		}
		Model.TopologyRoot = ParseTopoExpr(S, Model);
		if (S.bFailed)
		{
			return;
		}
		S.Expect(TEXT(')'), TEXT("to close SL_FRONTMATERIAL"));
	}

	/**
	 * SL_MATERIAL() void <Name>([FMaterialPixelParameters Parameters,] inout FShaderLabMaterialOutput O){...}:
	 * the whole-material pixel-stage output block for a multi-slab shader. Parsed like a pixel entry; the fields
	 * O.<name> the body writes feed the main-material-node pins from one Custom node. Contract: at most one, and
	 * not allowed together with a single SL_SURFACE (enforced here + at end-of-parse).
	 */
	void ParseMaterialBlock(FScanner& S, FShaderLabModel& Model)
	{
		FString Ignored;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), Ignored)) // SL_MATERIAL()
		{
			return;
		}
		S.SkipTrivia();
		const int32 DeclLine = S.Line, DeclCol = S.Column;
		FString Name, SigInner, Body;
		int32 BodyLine = 0;
		if (!ParseAnnotatedFunction(S, Name, SigInner, Body, BodyLine))
		{
			return;
		}
		TArray<FShaderLabEntryParam> Params;
		if (!ParseEntryParams(SigInner, Params) || Params.Num() < 1)
		{
			S.Error(TEXT("SL_MATERIAL must take an (inout FShaderLabMaterialOutput) parameter"), DeclLine, DeclCol);
			return;
		}
		if (!ValidateBodyParameters(S, Params, Body, TEXT("FMaterialPixelParameters"), /*bRequireStruct*/ true, TEXT("SL_MATERIAL"), DeclLine, DeclCol))
		{
			return;
		}
		if (Params.Last().Type != TEXT("FShaderLabMaterialOutput"))
		{
			S.Error(FString::Printf(TEXT("SL_MATERIAL must take an (inout FShaderLabMaterialOutput), got '%s'"), *Params.Last().Type), DeclLine, DeclCol);
			return;
		}
		if (Model.bHasMaterialOutput)
		{
			S.Error(TEXT("A shader may declare only one SL_MATERIAL block"), DeclLine, DeclCol);
			return;
		}
		Model.bHasMaterialOutput = true;
		Model.MaterialOutputParams = MoveTemp(Params);
		Model.MaterialOutputParamName = Model.MaterialOutputParams.Last().Name;
		Model.MaterialOutputBody = MoveTemp(Body);
		Model.MaterialOutputBodyLine = BodyLine;
	}
}

bool FShaderLabParser::Parse(
	const FString& Source,
	const FString& SourceName,
	FShaderLabModel& OutModel,
	TArray<FShaderLabParseError>& OutErrors)
{
	OutModel = FShaderLabModel();
	OutModel.SourceFilePath = SourceName;
	// Identity + display name come from the file name (e.g. "Basic.usl" -> "Basic"); the file IS the
	// shader. Annotated-HLSL constructs are parsed flat to EOF in any order.
	OutModel.ShaderName = FPaths::GetBaseFilename(SourceName);
	// A `.uslfunc` is a reusable function library (no pixel/vertex entry, no base material); a `.usl` is a
	// renderable shader. The extension is the single source of truth for which constructs are legal.
	OutModel.bIsFunctionLibrary = FPaths::GetExtension(SourceName).Equals(TEXT("uslfunc"), ESearchCase::IgnoreCase);
	const TCHAR* const FileKind = OutModel.bIsFunctionLibrary ? TEXT("function library") : TEXT("shader");

	FScanner S(Source, OutErrors);

	// A pending `SL_IMPORT(...)` annotation must be consumed by the very next `#include "...uslfunc"`.
	bool bPendingImport = false;
	FString PendingImportNamespace;
	int32 PendingImportLine = 0;

	while (!S.bFailed)
	{
		S.SkipTrivia();
		if (S.IsEnd())
		{
			break; // End of file: all constructs parsed.
		}

		// Contract: SL_IMPORT annotates exactly the next `#include`. Anything else after it is an error.
		if (bPendingImport && S.Peek() != TEXT('#'))
		{
			S.Error(TEXT("SL_IMPORT must be immediately followed by a `#include \"...uslfunc\"` directive"));
			return false;
		}

		// Top-level preprocessor lines: `#include "..."` feeds Model.Includes (or Model.Imports for a
		// `.uslfunc` / SL_IMPORT-annotated include); every other preprocessor line (`#pragma`, `#define`,
		// `#if`, ...) is free HLSL captured verbatim into LocalCode.
		if (S.Peek() == TEXT('#'))
		{
			const TCHAR* Save = S.Ptr;
			const int32 SaveLine = S.Line, SaveCol = S.Column;
			S.Advance(); // '#'
			FString Directive;
			if (S.ReadIdentifier(Directive) && Directive == TEXT("include"))
			{
				ParseInclude(S, OutModel, bPendingImport, PendingImportNamespace, PendingImportLine);
				bPendingImport = false;
				PendingImportNamespace.Reset();
				PendingImportLine = 0;
			}
			else if (bPendingImport)
			{
				S.Error(TEXT("SL_IMPORT must be immediately followed by a `#include \"...uslfunc\"` directive"));
				return false;
			}
			else
			{
				// Rewind to the '#' and capture the whole preprocessor line as local code.
				S.Ptr = Save; S.Line = SaveLine; S.Column = SaveCol;
				CaptureLocalLine(S, OutModel);
			}
			continue;
		}

		const TCHAR* DeclSave = S.Ptr;
		const int32 DeclSaveLine = S.Line, DeclSaveCol = S.Column;
		FString Token;
		if (!S.ReadIdentifier(Token))
		{
			S.Error(FString::Printf(TEXT("Expected a ShaderLab macro or #include, found '%c'"), S.Peek()));
			return false;
		}

		// Constructs that only make sense in a renderable shader (a library has no material to render).
		auto RejectInLibrary = [&](const TCHAR* What) -> bool
		{
			if (OutModel.bIsFunctionLibrary)
			{
				S.Error(FString::Printf(TEXT("%s is not allowed in a %s"), What, FileKind), DeclSaveLine, DeclSaveCol);
				return true;
			}
			return false;
		};

		if (Token == TEXT("SL_IMPORT"))
		{
			const int32 ImportLine = DeclSaveLine;
			FString Ns;
			if (!ParseImport(S, Ns))
			{
				return false;
			}
			bPendingImport = true;
			PendingImportNamespace = MoveTemp(Ns);
			PendingImportLine = ImportLine;
		}
		else if (Token == TEXT("SL_FUNCTION"))
		{
			if (!OutModel.bIsFunctionLibrary)
			{
				S.Error(TEXT("SL_FUNCTION is only allowed in a `.uslfunc` function library"), DeclSaveLine, DeclSaveCol);
				return false;
			}
			ParseFunction(S, OutModel);
		}
		else if (Token == TEXT("SL_SETTINGS"))
		{
			if (RejectInLibrary(TEXT("SL_SETTINGS"))) { return false; }
			ParseSettings(S, OutModel);
		}
		else if (Token == TEXT("SL_PROPERTY"))
		{
			ParseProperty(S, OutModel);
		}
		else if (Token == TEXT("SL_COLLECTION"))
		{
			if (RejectInLibrary(TEXT("SL_COLLECTION"))) { return false; }
			ParseCollection(S, OutModel);
		}
		else if (Token == TEXT("SL_VTSAMPLE"))
		{
			if (RejectInLibrary(TEXT("SL_VTSAMPLE"))) { return false; }
			ParseVTSample(S, OutModel);
		}
		else if (Token == TEXT("SL_RVTSAMPLE"))
		{
			if (RejectInLibrary(TEXT("SL_RVTSAMPLE"))) { return false; }
			ParseRVTSample(S, OutModel);
		}
		else if (Token == TEXT("SL_RVTOUTPUT"))
		{
			if (RejectInLibrary(TEXT("SL_RVTOUTPUT"))) { return false; }
			ParseRVTOutput(S, OutModel);
		}
		else if (Token == TEXT("SL_SURFACE") || Token == TEXT("SL_POSTPROCESS") || Token == TEXT("SL_UI") || Token == TEXT("SL_VERTEX"))
		{
			if (RejectInLibrary(TEXT("A pixel/vertex entry"))) { return false; }
			ParseEntry(S, OutModel, Token);
		}
		else if (Token == TEXT("SL_SLAB"))
		{
			if (RejectInLibrary(TEXT("SL_SLAB"))) { return false; }
			ParseBsdfBlock(S, OutModel, EShaderLabBsdfType::Slab, TEXT("SL_SLAB"), TEXT("FShaderLabSlab"));
		}
		else if (Token == TEXT("SL_UNLIT"))
		{
			if (RejectInLibrary(TEXT("SL_UNLIT"))) { return false; }
			ParseBsdfBlock(S, OutModel, EShaderLabBsdfType::Unlit, TEXT("SL_UNLIT"), TEXT("FShaderLabUnlit"));
		}
		else if (Token == TEXT("SL_HAIR"))
		{
			if (RejectInLibrary(TEXT("SL_HAIR"))) { return false; }
			ParseBsdfBlock(S, OutModel, EShaderLabBsdfType::Hair, TEXT("SL_HAIR"), TEXT("FShaderLabHair"));
		}
		else if (Token == TEXT("SL_EYE"))
		{
			if (RejectInLibrary(TEXT("SL_EYE"))) { return false; }
			ParseBsdfBlock(S, OutModel, EShaderLabBsdfType::Eye, TEXT("SL_EYE"), TEXT("FShaderLabEye"));
		}
		else if (Token == TEXT("SL_WATER"))
		{
			if (RejectInLibrary(TEXT("SL_WATER"))) { return false; }
			ParseBsdfBlock(S, OutModel, EShaderLabBsdfType::Water, TEXT("SL_WATER"), TEXT("FShaderLabWater"));
		}
		else if (Token == TEXT("SL_CLEARCOAT"))
		{
			if (RejectInLibrary(TEXT("SL_CLEARCOAT"))) { return false; }
			ParseBsdfBlock(S, OutModel, EShaderLabBsdfType::ClearCoat, TEXT("SL_CLEARCOAT"), TEXT("FShaderLabClearCoat"));
		}
		else if (Token == TEXT("SL_TOON"))
		{
			if (RejectInLibrary(TEXT("SL_TOON"))) { return false; }
			ParseBsdfBlock(S, OutModel, EShaderLabBsdfType::Toon, TEXT("SL_TOON"), TEXT("FShaderLabToon"));
		}
		else if (Token == TEXT("SL_VOLUME"))
		{
			if (RejectInLibrary(TEXT("SL_VOLUME"))) { return false; }
			ParseBsdfBlock(S, OutModel, EShaderLabBsdfType::Volume, TEXT("SL_VOLUME"), TEXT("FShaderLabVolume"));
		}
		else if (Token == TEXT("SL_LIGHTFUNCTION"))
		{
			if (RejectInLibrary(TEXT("SL_LIGHTFUNCTION"))) { return false; }
			ParseBsdfBlock(S, OutModel, EShaderLabBsdfType::LightFunction, TEXT("SL_LIGHTFUNCTION"), TEXT("FShaderLabLightFunction"));
		}
		else if (Token == TEXT("SL_VALUE"))
		{
			if (RejectInLibrary(TEXT("SL_VALUE"))) { return false; }
			ParseValue(S, OutModel);
		}
		else if (Token == TEXT("SL_INTERPOLATOR"))
		{
			if (RejectInLibrary(TEXT("SL_INTERPOLATOR"))) { return false; }
			ParseInterpolator(S, OutModel);
		}
		else if (Token == TEXT("SL_FRONTMATERIAL"))
		{
			if (RejectInLibrary(TEXT("SL_FRONTMATERIAL"))) { return false; }
			ParseFrontMaterial(S, OutModel);
		}
		else if (Token == TEXT("SL_MATERIAL"))
		{
			if (RejectInLibrary(TEXT("SL_MATERIAL"))) { return false; }
			ParseMaterialBlock(S, OutModel);
		}
		else
		{
			// Not a ShaderLab macro: a free top-level HLSL declaration (helper function / struct /
			// global / prototype). Rewind to its first token and capture it verbatim into LocalCode;
			// the graph builder emits these at file scope in a generated .gen.ush included by every node.
			S.Ptr = DeclSave; S.Line = DeclSaveLine; S.Column = DeclSaveCol;
			if (!CaptureLocalDeclaration(S, OutModel))
			{
				return false;
			}
		}
	}

	if (S.bFailed)
	{
		return false;
	}

	if (bPendingImport)
	{
		S.Error(TEXT("SL_IMPORT at end of file has no `#include \"...uslfunc\"` to annotate"));
		return false;
	}

	// A function library has no pixel/vertex stage: skip all entry-point validation. Its Properties,
	// Functions, Includes, Imports and LocalCode are the whole payload.
	if (OutModel.bIsFunctionLibrary)
	{
		return true;
	}

	// Names must be unique across SL_PROPERTY and SL_COLLECTION — both resolve to the same in-body identifier
	// and are wired through the same PropertyNodes map, so a collision would overwrite one and double-wire.
	for (const FShaderLabCollectionParam& C : OutModel.Collections)
	{
		if (OutModel.FindProperty(C.Name))
		{
			S.Error(FString::Printf(TEXT("'%s' is declared as both an SL_PROPERTY and an SL_COLLECTION"), *C.Name.ToString()));
			return false;
		}
	}

	// Pixel stage: exactly one of { single Surface } or { named Slabs + FrontMaterial }.
	const bool bHasMultiSlab = OutModel.Slabs.Num() > 0 || OutModel.TopologyRoot != INDEX_NONE;
	if (OutModel.bHasSurface && bHasMultiSlab)
	{
		S.Error(TEXT("Use either a single SL_SURFACE(...) or SL_SLAB blocks with SL_FRONTMATERIAL, not both"));
		return false;
	}
	if (!OutModel.bHasSurface && !bHasMultiSlab)
	{
		S.Error(TEXT("Shader must declare a SL_SURFACE(...) entry point, or SL_SLAB blocks with a SL_FRONTMATERIAL expression"));
		return false;
	}

	// The SL_MATERIAL block is the multi-Slab counterpart of the single-Surface material-level fields. A single
	// SL_SURFACE already carries O.* as S.* on its own struct, so having both is redundant and ambiguous — reject
	// with guidance to use the S.* fields instead.
	if (OutModel.bHasSurface && OutModel.bHasMaterialOutput)
	{
		S.Error(TEXT("SL_MATERIAL is for multi-Slab shaders (with SL_FRONTMATERIAL). In a single SL_SURFACE, set S.Opacity / S.OpacityMask / S.Refraction / S.PixelDepthOffset / S.AmbientOcclusion / S.SurfaceThickness instead."));
		return false;
	}
	if (bHasMultiSlab)
	{
		if (OutModel.Slabs.Num() == 0)
		{
			S.Error(TEXT("SL_FRONTMATERIAL requires at least one BSDF block"));
			return false;
		}
		if (OutModel.TopologyRoot == INDEX_NONE)
		{
			// A single dedicated BSDF block (SL_UNLIT/HAIR/EYE/WATER/CLEARCOAT/TOON/VOLUME/LIGHTFUNCTION) is
			// the whole material: auto-root it. A lone SL_SLAB (BsdfType == Slab) still requires SL_FRONTMATERIAL,
			// as do multiple blocks (which need a topology expression to combine them).
			if (OutModel.Slabs.Num() == 1 && OutModel.Slabs[0].BsdfType != EShaderLabBsdfType::Slab)
			{
				FShaderLabTopoNode Leaf;
				Leaf.Op = EShaderLabOp::SlabRef;
				Leaf.SlabRef = OutModel.Slabs[0].Name;
				Leaf.SourceLine = OutModel.Slabs[0].BodyLine;
				OutModel.TopologyRoot = OutModel.Topology.Add(Leaf);
			}
			else
			{
				S.Error(TEXT("SL_SLAB blocks require a SL_FRONTMATERIAL(...) topology expression"));
				return false;
			}
		}
	}

	// Domain must match the declared pixel entry. PostProcess/UI domains use their dedicated single
	// entries; Surface/Decal use Surface or multi-slab (both Substrate paths).
	const EShaderLabDomain Domain = OutModel.Settings.Domain;
	if (Domain == EShaderLabDomain::PostProcess && !(OutModel.bHasSurface && OutModel.SurfaceEntry == EShaderLabEntry::PostProcess))
	{
		S.Error(TEXT("Domain = PostProcess requires a SL_POSTPROCESS(inout FShaderLabPostProcess) entry"));
		return false;
	}
	if (Domain == EShaderLabDomain::UI && !(OutModel.bHasSurface && OutModel.SurfaceEntry == EShaderLabEntry::UI))
	{
		S.Error(TEXT("Domain = UI requires a SL_UI(inout FShaderLabUI) entry"));
		return false;
	}
	if ((Domain == EShaderLabDomain::Surface || Domain == EShaderLabDomain::Decal) && OutModel.bHasSurface
		&& OutModel.SurfaceEntry != EShaderLabEntry::Surface)
	{
		S.Error(TEXT("Surface/Decal domains require a SL_SURFACE entry (or SL_SLAB blocks), not PostProcess/UI"));
		return false;
	}

	// Volume / LightFunction domains use their dedicated BSDF entry as the (sole) root block.
	auto HasSoleBsdf = [&OutModel](EShaderLabBsdfType Type) -> bool
	{
		return !OutModel.bHasSurface && OutModel.Slabs.Num() == 1 && OutModel.Slabs[0].BsdfType == Type;
	};
	if (Domain == EShaderLabDomain::Volume && !HasSoleBsdf(EShaderLabBsdfType::Volume))
	{
		S.Error(TEXT("Domain = Volume requires a single SL_VOLUME(inout FShaderLabVolume) entry"));
		return false;
	}
	if (Domain == EShaderLabDomain::LightFunction && !HasSoleBsdf(EShaderLabBsdfType::LightFunction))
	{
		S.Error(TEXT("Domain = LightFunction requires a single SL_LIGHTFUNCTION(inout FShaderLabLightFunction) entry"));
		return false;
	}

	return true;
}
