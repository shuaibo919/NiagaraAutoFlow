#include "VisualEffectAutoFlowHlslRules.h"

namespace VisualEffectAutoFlowHlslRules
{
	static bool Reject(FString& Error, const TCHAR* Why)
	{
		Error = Why;
		return false;
	}

	static bool IsName(TCHAR C)
	{
		return C == '_' || (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z');
	}

	// Keep original offsets so a rewrite leaves unrelated formatting and comments intact.
	struct FTokens
	{
		TArray<FString> Words;
		TArray<int32> Starts;
		TArray<int32> Mate;

		bool Lex(const FString& Body, FString& Error)
		{
			const int32 N = Body.Len();
			if (N < 1 || N > 262144 || Body.Contains(TEXT("\\")))
			{
				return Reject(Error, TEXT("Expected 1..262144 characters without line escapes."));
			}
			TArray<int32> Opens;
			for (int32 I = 0; I < N;)
			{
				const int32 Start = I;
				const TCHAR C = Body[I++];
				const TCHAR Next = I < N ? Body[I] : 0;
				if (FChar::IsWhitespace(C)) { continue; }
				if (C == '/' && Next == '/')
				{
					while (I < N && Body[I] != '\n' && Body[I] != '\r') { ++I; }
					continue;
				}
				if (C == '/' && Next == '*')
				{
					++I;
					while (I + 1 < N && !(Body[I] == '*' && Body[I + 1] == '/')) { ++I; }
					if (I + 1 >= N) { return Reject(Error, TEXT("Unterminated HLSL comment.")); }
					I += 2;
					continue;
				}
				if (IsName(C) || FChar::IsDigit(C))
				{
					while (I < N && (IsName(Body[I]) || FChar::IsDigit(Body[I]))) { ++I; }
				}
				else if (!C || !FCString::Strchr(TEXT("()[]{};.,?:+-*/%=!~<>^&|"), C))
				{
					return Reject(Error, TEXT("Preprocessor directives, strings and unsupported HLSL tokens are prohibited."));
				}
				else if ((Next == '=' && FCString::Strchr(TEXT("+-*/%=!<>^&|"), C))
					|| (C == Next && FCString::Strchr(TEXT("+-&|<>"), C)))
				{
					++I;
					if ((C == '<' || C == '>') && C == Next && I < N && Body[I] == '=') { ++I; }
				}
				const int32 Index = Words.Add(Body.Mid(Start, I - Start));
				Starts.Add(Start);
				Mate.Add(INDEX_NONE);
				if (C == '(' || C == '[' || C == '{')
				{
					if (Opens.Num() >= 64) { return Reject(Error, TEXT("HLSL nesting exceeds the supported depth.")); }
					Opens.Add(Index);
				}
				else if (C == ')' || C == ']' || C == '}')
				{
					const TCHAR Open = C == ')' ? '(' : C == ']' ? '[' : '{';
					if (Opens.IsEmpty() || Words[Opens.Last()][0] != Open) { return Reject(Error, TEXT("Unmatched HLSL delimiter.")); }
					Mate[Index] = Opens.Pop();
					Mate[Mate[Index]] = Index;
				}
			}
			return (!Words.IsEmpty() && Opens.IsEmpty()) || Reject(Error, TEXT("Empty or unbalanced HLSL body."));
		}

		// Delimit tokens explicitly so operator or identifier boundaries cannot disappear.
		FString Range(int32 First, int32 Last) const
		{
			FString Result;
			for (int32 I = First; I <= Last; ++I) { Result += Words[I]; Result += TEXT(" "); }
			return Result;
		}

		static bool IsMathCall(const FString& Word)
		{
			static const TSet<FString> Calls = {
				TEXT("float"), TEXT("float2"), TEXT("float3"), TEXT("float4"), TEXT("float4x4"), TEXT("bool"),
				TEXT("int"), TEXT("int2"), TEXT("int3"), TEXT("int4"), TEXT("uint"), TEXT("abs"), TEXT("all"),
				TEXT("any"), TEXT("acos"), TEXT("asin"), TEXT("atan"), TEXT("atan2"), TEXT("ceil"), TEXT("clamp"),
				TEXT("cos"), TEXT("cross"), TEXT("distance"), TEXT("dot"), TEXT("exp"), TEXT("exp2"), TEXT("floor"),
				TEXT("fmod"), TEXT("frac"), TEXT("length"), TEXT("lerp"), TEXT("log"), TEXT("log2"), TEXT("max"),
				TEXT("min"), TEXT("mul"), TEXT("normalize"), TEXT("pow"), TEXT("rcp"), TEXT("reflect"), TEXT("round"),
				TEXT("rsqrt"), TEXT("saturate"), TEXT("sign"), TEXT("sin"), TEXT("smoothstep"), TEXT("sqrt"),
				TEXT("step"), TEXT("tan"), TEXT("trunc")
			};
			return Calls.Contains(Word);
		}

		bool Signature(TArray<FString>& Out, FString& Error) const
		{
			static const TSet<FString> Forbidden = {
				TEXT("while"), TEXT("do"), TEXT("switch"), TEXT("break"), TEXT("continue"), TEXT("return"),
				TEXT("discard"), TEXT("goto"), TEXT("static"), TEXT("extern"), TEXT("struct"), TEXT("class"),
				TEXT("groupshared"), TEXT("globallycoherent"), TEXT("cbuffer"), TEXT("tbuffer"), TEXT("register"),
				TEXT("namespace"), TEXT("typedef"), TEXT("asm"), TEXT("void")
			};
			const TArray<FString>& W = Words;
			TSet<FString> Counters;
			int32 ForEnd = INDEX_NONE;
			for (int32 I = 0; I < W.Num(); ++I)
			{
				const FString& Word = W[I];
				if (Word == TEXT("{") || Word == TEXT("}") || Word == TEXT("else")) { Out.Add(Word); }
				if (I > ForEnd && (Word == TEXT("++") || Word == TEXT("--") ||
					(Counters.Contains(Word) && I + 1 < W.Num() && W[I + 1].EndsWith(TEXT("="))
						&& W[I + 1] != TEXT("==") && W[I + 1] != TEXT("!=") && W[I + 1] != TEXT("<=") && W[I + 1] != TEXT(">="))))
				{
					return Reject(Error, TEXT("Increment or loop-counter modification outside a for header."));
				}
				if (!IsName(Word[0])) { continue; }
				if (Forbidden.Contains(Word) || (Word.EndsWith(TEXT("Buffer")) && Word != TEXT("GBuffer")) || Word.StartsWith(TEXT("Texture")) || Word.StartsWith(TEXT("RWTexture"))
					|| Word.StartsWith(TEXT("Sampler")) || Word.StartsWith(TEXT("Interlocked")) || Word.Contains(TEXT("MemoryBarrier")))
				{
					return Reject(Error, TEXT("Unsupported control flow, resource or side effect in HLSL."));
				}
				if (I + 1 >= W.Num()) { continue; }
				if (W[I + 1] == TEXT(".") && (Word == TEXT("Particles") || Word == TEXT("Emitter")
					|| Word == TEXT("System") || Word == TEXT("Engine") || Word == TEXT("User")))
				{
					return Reject(Error, TEXT("Use declared pins instead of accessing external namespaces."));
				}
				const bool bFor = Word == TEXT("for");
				if (bFor || Word == TEXT("if"))
				{
					if (W[I + 1] != TEXT("(")) { return Reject(Error, TEXT("Malformed HLSL control header.")); }
					const int32 End = Mate[I + 1];
					int32 Start = I;
					if (I > 0 && W[I - 1] == TEXT("]")) { Start = Mate[I - 1]; }
					if (bFor)
					{
						if (I <= ForEnd || End <= I + 4 || W[I + 2] != TEXT("int") || !IsName(W[I + 3][0]))
						{
							return Reject(Error, TEXT("Only existing integer for-loops are supported."));
						}
						Counters.Add(W[I + 3]);
						ForEnd = End;
					}
					Out.Add(Range(Start, End));
				}
				else if (W[I + 1] == TEXT("("))
				{
					if (I > 0 && W[I - 1] == TEXT("."))
					{
						// Only ordinary Receiver.Method(...); statements. Record arguments too.
						const int32 End = Mate[I + 1];
						if (I < 2 || !IsName(W[I - 2][0]) || End + 1 >= W.Num() || W[End + 1] != TEXT(";")
							|| (I >= 3 && W[I - 3] != TEXT(";") && W[I - 3] != TEXT(")") && W[I - 3] != TEXT("{") && W[I - 3] != TEXT("}")))
						{
							return Reject(Error, TEXT("Unsupported data-interface call context."));
						}
						Out.Add((I >= 3 && W[I - 3] == TEXT(")") ? TEXT("controlled ") : TEXT("call ")) + Range(I - 2, End));
					}
					else if (!IsMathCall(Word))
					{
						return Reject(Error, TEXT("Only known math intrinsics and existing data-interface calls are supported."));
					}
				}
			}
			return true;
		}
	};

	bool TokenKey(const FString& Hlsl, FString& Out, FString& Error)
	{
		FTokens Tokens;
		if (!Tokens.Lex(Hlsl, Error)) { return false; }
		Out = Tokens.Range(0, Tokens.Words.Num() - 1);
		return true;
	}

	bool Validate(const FString& Before, const FString& After, FString& Error)
	{
		Error.Reset();
		FTokens Old, New;
		TArray<FString> OldSignature, NewSignature;
		if (!Old.Lex(Before, Error) || !New.Lex(After, Error) || !Old.Signature(OldSignature, Error) || !New.Signature(NewSignature, Error))
		{
			return false;
		}
		if (Old.Words == New.Words) { return Reject(Error, TEXT("No HLSL token changed.")); }
		return OldSignature == NewSignature || Reject(Error, TEXT("Control headers, scopes and ordered data-interface calls with arguments must match."));
	}


	namespace Algorithm
	{
		static bool IsNumericType(const FString& Word)
		{
			for (const TCHAR* Type : { TEXT("float"), TEXT("half"), TEXT("int"), TEXT("uint"), TEXT("bool"), TEXT("double"),
				TEXT("min16float"), TEXT("min16int"), TEXT("min16uint") })
			{
				if (!Word.StartsWith(Type, ESearchCase::CaseSensitive)) { continue; }
				const int32 N = FCString::Strlen(Type);
				if (Word.Len() == N) { return true; }
				if (Word[N] < '1' || Word[N] > '4') { return false; }
				return Word.Len() == N + 1 || (Word.Len() == N + 3 && Word[N + 1] == 'x' && Word[N + 2] >= '1' && Word[N + 2] <= '4');
			}
			return false;
		}

		static bool IsIntrinsic(const FString& Word)
		{
			static const TSet<FString> Extra = {
				TEXT("mad"), TEXT("fma"), TEXT("asint"), TEXT("asfloat"), TEXT("asuint"), TEXT("asdouble"),
				TEXT("countbits"), TEXT("firstbithigh"), TEXT("firstbitlow"), TEXT("reversebits"),
				TEXT("cosh"), TEXT("sinh"), TEXT("tanh"), TEXT("log10"), TEXT("ldexp"), TEXT("degrees"), TEXT("radians"),
				TEXT("isfinite"), TEXT("isinf"), TEXT("isnan"), TEXT("determinant"), TEXT("transpose"), TEXT("refract"),
				TEXT("faceforward"), TEXT("f16tof32"), TEXT("f32tof16"), TEXT("sincos"), TEXT("frexp"), TEXT("modf"),
				TEXT("select"), TEXT("and"), TEXT("or"), TEXT("sign"), TEXT("dst"), TEXT("lit")
			};
			return FTokens::IsMathCall(Word) || Extra.Contains(Word) || IsNumericType(Word);
		}

		// Unknown DI methods are effects, even if they already occur in the input.
		static bool IsRead(const FString& Method)
		{
			for (const TCHAR* Prefix : { TEXT("Get"), TEXT("Read"), TEXT("Sample"), TEXT("Gather"), TEXT("Load"),
				TEXT("IsValid"), TEXT("ExecutionIndexTo"), TEXT("GridIndexTo"), TEXT("UnitTo"), TEXT("SimulationTo") })
			{
				if (Method.StartsWith(Prefix, ESearchCase::CaseSensitive) && !Method.Contains(TEXT("Write"))
					&& !Method.Contains(TEXT("Set")) && !Method.Contains(TEXT("Increment")) && !Method.Contains(TEXT("Consume")))
				{
					return true;
				}
			}
			return false;
		}

		static bool Literal(const FString& Token, int64& Number)
		{
			const int32 Digits = Token.Len() - (Token.EndsWith(TEXT("u")) ? 1 : 0);
			if (Digits < 1 || Digits > 10 || (Digits > 1 && Token[0] == '0')) { return false; }
			Number = 0;
			for (int32 I = 0; I < Digits; ++I)
			{
				if (Token[I] < '0' || Token[I] > '9') { return false; }
				Number = Number * 10 + (Token[I] - '0');
			}
			return Number <= MAX_int32;
		}

		static bool TripCount(const TArray<FString>& W, int32 I, int32 Close, int64& Trips)
		{
			// for (int i = 0; i < N; ++i), also uint, <=, i++, i += step.
			int64 Start, Limit, Step = 1;
			if ((Close != I + 13 && Close != I + 14) || (W[I + 2] != TEXT("int") && W[I + 2] != TEXT("uint"))
				|| !IsName(W[I + 3][0]) || W[I + 4] != TEXT("=") || !Literal(W[I + 5], Start) || W[I + 6] != TEXT(";")
				|| W[I + 7] != W[I + 3] || (W[I + 8] != TEXT("<") && W[I + 8] != TEXT("<="))
				|| !Literal(W[I + 9], Limit) || W[I + 10] != TEXT(";")) { return false; }
			if (Close == I + 14)
			{
				if (W[I + 11] != W[I + 3] || W[I + 12] != TEXT("+=") || !Literal(W[I + 13], Step) || !Step) { return false; }
			}
			else if (!((W[I + 11] == W[I + 3] && W[I + 12] == TEXT("++"))
				|| (W[I + 11] == TEXT("++") && W[I + 12] == W[I + 3]))) { return false; }
			const int64 Span = Limit + (W[I + 8] == TEXT("<=") ? 1 : 0) - Start;
			Trips = (Span + Step - 1) / Step;
			return Span > 0 && Trips <= 4096 && Start + Trips * Step <= MAX_int32;
		}

		// A statement can be another unbraced loop or an if with a dangling else.
		static int32 StatementEnd(const FTokens& Code, int32 I, int32 Depth = 0)
		{
			const auto& W = Code.Words;
			while (W.IsValidIndex(I) && W[I] == TEXT("[")) { I = Code.Mate[I] + 1; }
			if (!W.IsValidIndex(I) || Depth >= 64) { return INDEX_NONE; }
			if (W[I] == TEXT("{")) { return Code.Mate[I]; }
			if (W[I] == TEXT("if") || W[I] == TEXT("for") || W[I] == TEXT("switch"))
			{
				if (!W.IsValidIndex(I + 1) || W[I + 1] != TEXT("(")) { return INDEX_NONE; }
				const int32 Last = StatementEnd(Code, Code.Mate[I + 1] + 1, Depth + 1);
				if (W[I] == TEXT("if") && Last >= 0 && W.IsValidIndex(Last + 1) && W[Last + 1] == TEXT("else"))
				{
					return StatementEnd(Code, Last + 2, Depth + 1);
				}
				return Last;
			}
			for (; I < W.Num(); ++I)
			{
				if (W[I] == TEXT(";")) { return I; }
				if (W[I] == TEXT("}")) { break; }
				if (W[I] == TEXT("(") || W[I] == TEXT("[") || W[I] == TEXT("{")) { I = Code.Mate[I]; }
			}
			return INDEX_NONE;
		}

		struct FControl
		{
			int32 First, Close, Last;
			int32 ElseAt = INDEX_NONE;
			FString Counter = {};
			int64 Weight = 1;
		};

		struct FContract
		{
			TSet<FString> Calls;
			TSet<FString> Outputs;
			TArray<FString> Effects;
		};

		static bool IsMutation(const FString& Word)
		{
			return Word == TEXT("++") || Word == TEXT("--") || (Word.EndsWith(TEXT("="))
				&& Word != TEXT("==") && Word != TEXT("!=") && Word != TEXT("<=") && Word != TEXT(">="));
		}

		// Resolve the root of a simple lvalue, including a[index].xy.
		static int32 Root(const FTokens& Code, int32 Last)
		{
			const auto& W = Code.Words;
			while (Last >= 0)
			{
				if (W[Last] == TEXT("]")) { Last = Code.Mate[Last] - 1; }
				else if (Last >= 2 && W[Last - 1] == TEXT(".")) { Last -= 2; }
				else { return IsName(W[Last][0]) ? Last : INDEX_NONE; }
			}
			return INDEX_NONE;
		}

		static bool Check(const FTokens& Code, const FContract* Original, FContract& Out, FString& Error)
		{
			static const TSet<FString> Forbidden = {
				TEXT("while"), TEXT("do"), TEXT("return"), TEXT("goto"), TEXT("discard"), TEXT("static"), TEXT("extern"),
				TEXT("struct"), TEXT("class"), TEXT("groupshared"), TEXT("globallycoherent"), TEXT("cbuffer"), TEXT("tbuffer"),
				TEXT("register"), TEXT("namespace"), TEXT("typedef"), TEXT("asm"), TEXT("void"), TEXT("Buffer"),
				TEXT("ResourceDescriptorHeap"), TEXT("SamplerDescriptorHeap"), TEXT("inout"), TEXT("out")
			};
			const auto& W = Code.Words;
			TArray<FControl> Stack;
			TSet<FString> Locals;
			int64 Total = 0;
			auto IsCounter = [&Stack](const FString& Name)
			{
				return Stack.ContainsByPredicate([&Name](const FControl& Scope) { return Scope.Counter == Name; });
			};
			for (int32 I = 0; I < W.Num(); ++I)
			{
				while (!Stack.IsEmpty() && I > Stack.Last().Last) { Stack.Pop(); }
				const FString& Word = W[I];
				const FString* Next = W.IsValidIndex(I + 1) ? &W[I + 1] : nullptr;
				if (IsMutation(Word))
				{
					int32 Target = Root(Code, I - 1);
					if ((Word == TEXT("++") || Word == TEXT("--")) && Target < 0 && Next && IsName((*Next)[0])) { Target = I + 1; }
					if (Target < 0 || IsCounter(W[Target])) { return Reject(Error, TEXT("Unsupported assignment or mutation of a for counter.")); }
					if (!Locals.Contains(W[Target]))
					{
						if (Original && !Original->Outputs.Contains(W[Target])) { return Reject(Error, TEXT("New write outside local variables or existing output pins.")); }
						Out.Outputs.Add(W[Target]);
					}
					continue;
				}
				if (!IsName(Word[0])) { continue; }
				if (Forbidden.Contains(Word) || Word.StartsWith(TEXT("RW")) || Word.StartsWith(TEXT("Sampler"))
					|| Word.StartsWith(TEXT("Texture")) || Word.StartsWith(TEXT("Interlocked")) || Word.StartsWith(TEXT("Atomic"))
					|| Word.Contains(TEXT("Barrier")) || (Word.EndsWith(TEXT("Buffer")) && Word != TEXT("GBuffer")))
				{
					return Reject(Error, TEXT("Unsupported control flow, resource, atomic or barrier in HLSL."));
				}
				if (!Next) { continue; }
				if (*Next == TEXT(".") && (Word == TEXT("Particles") || Word == TEXT("Emitter") || Word == TEXT("Engine")
					|| Word == TEXT("User") || Word == TEXT("System") || Word == TEXT("Context")))
				{
					return Reject(Error, TEXT("Use declared pins instead of external namespaces."));
				}
				if (IsNumericType(Word) && IsName((*Next)[0]))
				{
					// Include declarations such as float3 p, n, tangent; skip initializer commas.
					Locals.Add(*Next);
					for (int32 J = I + 2; J + 1 < W.Num() && W[J] != TEXT(";"); ++J)
					{
						if (W[J] == TEXT("(") || W[J] == TEXT("[") || W[J] == TEXT("{")) { J = Code.Mate[J]; }
						else if (W[J] == TEXT(",") && IsName(W[J + 1][0])) { Locals.Add(W[J + 1]); }
					}
				}
				if (Word == TEXT("for") || Word == TEXT("if") || Word == TEXT("switch"))
				{
					if (*Next != TEXT("(") || Stack.Num() >= 64) { return Reject(Error, TEXT("Invalid or overly nested control flow.")); }
					const int32 Close = Code.Mate[I + 1];
					FControl Scope{ I, Close, StatementEnd(Code, Close + 1) };
					if (Word == TEXT("if") && Scope.Last >= 0 && W.IsValidIndex(Scope.Last + 1) && W[Scope.Last + 1] == TEXT("else"))
					{
						Scope.ElseAt = Scope.Last + 1;
						Scope.Last = StatementEnd(Code, Scope.ElseAt + 1);
					}
					if (Scope.Last < 0) { return Reject(Error, TEXT("Missing or malformed control body.")); }
					Scope.Weight = Stack.IsEmpty() ? 1 : Stack.Last().Weight;
					const bool bLoop = Word == TEXT("for");
					if (bLoop && Original)
					{
						int64 Trips = 0;
						if (!TripCount(W, I, Close, Trips) || IsCounter(W[I + 3]))
						{
							return Reject(Error, TEXT("Use distinct int/uint for counters, decimal literals, < or <= and ++ or += positive step, 1..4096 iterations."));
						}
						Scope.Counter = W[I + 3];
						Scope.Weight *= Trips;
						Total += Scope.Weight;
						if (Total > 65536) { return Reject(Error, TEXT("Total expanded for iterations exceed 65536.")); }
						I = Close; // The entire header matched the grammar. No expressions remain to inspect.
					}
					Stack.Add(MoveTemp(Scope));
					continue;
				}
				if (*Next != TEXT("(")) { continue; }
				const bool bMethod = I > 0 && W[I - 1] == TEXT(".");
				if (!bMethod && !IsIntrinsic(Word)) { return Reject(Error, TEXT("Unknown function or side effect. Use numeric HLSL intrinsics.")); }
				const int32 Close = Code.Mate[I + 1];
				if (bMethod)
				{
					if (I < 2 || !IsName(W[I - 2][0]) || (I >= 3 && W[I - 3] == TEXT(".")))
					{
						return Reject(Error, TEXT("Use a direct Receiver.Method DI call."));
					}
					const FString Method = Code.Range(I - 2, I);
					if (Original && !Original->Calls.Contains(Method)) { return Reject(Error, TEXT("New data-interface receiver or method.")); }
					Out.Calls.Add(Method);
					if (!IsRead(Word))
					{
						if (!W.IsValidIndex(Close + 1) || W[Close + 1] != TEXT(";")) { return Reject(Error, TEXT("Expected a standalone DI write.")); }
						FString Effect;
						for (const FControl& Scope : Stack)
						{
							Effect += Code.Range(Scope.First, W[Scope.First] == TEXT("switch") ? Scope.Last : Scope.Close);
							if (Scope.ElseAt >= 0 && I > Scope.ElseAt) { Effect += TEXT("else "); }
						}
						Out.Effects.Add(Effect + Code.Range(I - 2, Close));
					}
				}

				// A bare counter may be an out/inout argument. Permit known input slots;
				// an expression such as i + 0 or F[i] cannot write back to the counter.
				if (Original && !Stack.IsEmpty() && (bMethod || Word == TEXT("sincos") || Word == TEXT("modf") || Word == TEXT("frexp") || Word == TEXT("asuint")))
				{
					int32 Start = I + 2, Arg = 0;
					for (int32 J = Start; J <= Close; ++J)
					{
						if (W[J] == TEXT("(") || W[J] == TEXT("[") || W[J] == TEXT("{")) { J = Code.Mate[J]; continue; }
						if (J < Close && W[J] != TEXT(",")) { continue; }
						const bool bInput = (Arg == 0 && (!bMethod || Word == TEXT("GetVertex") || Word == TEXT("GetSkinnedVertexDataWS") || Word == TEXT("SampleLevel") || Word == TEXT("Sample")))
							|| (Arg == 2 && (Word == TEXT("GetPreviousValueAtIndex") || Word == TEXT("GetValueAtIndex") || Word == TEXT("SetValueAtIndex")));
						int32 Last = J - 1;
						while (Start < Last && W[Start] == TEXT("(") && Code.Mate[Start] == Last) { ++Start; --Last; }
						const int32 Target = Root(Code, Last);
						if (!bInput && Target == Start && IsCounter(W[Target])) { return Reject(Error, TEXT("Possible out argument would mutate a loop counter. Pass a local copy.")); }
						++Arg;
						Start = J + 1;
					}
				}
			}
			return true;
		}
	}

	bool ValidateAlgorithm(const FString& Before, const FString& After, FString& Error)
	{
		Error.Reset();
		FTokens Old, New;
		Algorithm::FContract Original, Candidate;
		if (!Old.Lex(Before, Error) || !New.Lex(After, Error)) { return false; }
		if (Old.Words == New.Words) { return Reject(Error, TEXT("No HLSL token changed.")); }
		if (!Algorithm::Check(Old, nullptr, Original, Error) || !Algorithm::Check(New, &Original, Candidate, Error)) { return false; }
		for (const FString& Output : Original.Outputs)
		{
			if (!Candidate.Outputs.Contains(Output)) { return Reject(Error, TEXT("Keep assignments to all original output pins.")); }
		}
		return Original.Effects == Candidate.Effects || Reject(Error, TEXT("Keep ordered DI writes with their arguments and enclosing control flow."));
	}

	bool ValidateInserted(const FString& Body, const TSet<FString>& Outputs, FString& Error)
	{
		FTokens Code;
		Algorithm::FContract Contract, Result;
		Contract.Outputs = Outputs;
		if (!Code.Lex(Body, Error) || !Algorithm::Check(Code, &Contract, Result, Error)) { return false; }
		for (const FString& Name : Outputs)
		{
			if (!Result.Outputs.Contains(Name)) { return Reject(Error, *(TEXT("Missing module output assignment: ") + Name)); }
		}
		return Result.Effects.IsEmpty() || Reject(Error, TEXT("Inserted particle modules cannot write to data interfaces."));
	}

	bool ValidateMaterial(const FString& Body, FString& Error)
	{
		FTokens Code;
		Algorithm::FContract Inputs, Result;
		Inputs.Outputs.Add(TEXT("OutColor"));
		if (Body.Len() > 32768 || !Code.Lex(Body, Error) || !Algorithm::Check(Code, &Inputs, Result, Error)) { return false; }
		for (const FString& Word : Code.Words)
		{
			if (Word == TEXT("Parameters") || Word == TEXT("View") || Word == TEXT("ResolvedView") || Word == TEXT("Primitive")
				|| Word.StartsWith(TEXT("MaterialCollection")) || Word.StartsWith(TEXT("SceneTextures")))
			{
				return Reject(Error, TEXT("Use UV and ParticleColor instead of external shader state."));
			}
		}
		return Result.Outputs.Contains(TEXT("OutColor")) || Reject(Error, TEXT("Write a float4 to OutColor."));
	}

	static int32 FindPattern(const TArray<FString>& Words, const TCHAR* Pattern, int32 Start = 0)
	{
		TArray<FString> Tokens;
		FString(Pattern).ParseIntoArrayWS(Tokens);
		for (int32 I = Start; I + Tokens.Num() <= Words.Num(); ++I)
		{
			int32 J = 0;
			while (J < Tokens.Num() && Words[I + J] == Tokens[J]) { ++J; }
			if (J == Tokens.Num()) { return I; }
		}
		return INDEX_NONE;
	}

	static bool ReduceVertexModulo(const FString& Body, const FTokens& Code, FString& Result)
	{
		const TArray<FString>& W = Code.Words;
		if (W.Contains(TEXT("nafVertexDivisor")) || W.Contains(TEXT("nafVertexAdvance")) || W.Contains(TEXT("nafVertexIndex"))) { return false; }

		// Restrict the induction proof to the two known project kernels, with the
		// original first statement and an invariant vertex count obtained from the DI.
		const int32 MeshCount = FindPattern(W, TEXT("int vertexCount ; Mesh . GetVertexCount ( vertexCount ) ;"));
		const bool bMesh = MeshCount != INDEX_NONE;
		const int32 Count = bMesh ? MeshCount : FindPattern(W, TEXT("int vertexCount ; Skin . GetVertexCount ( vertexCount ) ;"));
		if (Count == INDEX_NONE) { return false; }
		const int32 Loop = FindPattern(W, bMesh
			? TEXT("[ loop ] for ( int sampleIndex = 0 ; sampleIndex < 192 ; sampleIndex ++ ) {")
			: TEXT("[ loop ] for ( int i = 0 ; i < 192 ; i ++ ) {"), Count);
		if (Loop <= 0 || W[Loop - 1] != TEXT(";")) { return false; }
		const int32 Open = W.IndexOfByKey(TEXT("{"));
		if (Open != Loop + 17) { return false; }
		const int32 End = Code.Mate[Open];
		const int32 First = FindPattern(W, bMesh
			? TEXT("int vertex = ( sampleIndex * 7919 ) % max ( vertexCount , 1 ) ;")
			: TEXT("int vertex = ( i * 7919 ) % max ( vertexCount , 1 ) ;"), Open + 1);
		if (First != Open + 1) { return false; }
		const int32 Read = FindPattern(W, bMesh
			? TEXT("Mesh . GetVertex ( vertex ,")
			: TEXT("Skin . GetSkinnedVertexDataWS ( vertex ,"), First);
		if (Read == INDEX_NONE || Read >= End) { return false; }
		const FString& Counter = W[Loop + 6];
		for (int32 I = Count + 10; I < End; ++I)
		{
			if (I >= Loop && I < First + 16) { continue; }
			if (W[I] == Counter || (W[I] == TEXT("vertexCount") && W[I + 1] != TEXT(">"))) { return false; }
		}

		// At iteration k, index == k*7919 mod divisor. The sum is < 2*divisor
		// and <= 192*7919 = 1,520,448 even for INT_MAX, so one subtraction suffices.
		const FString Newline = Body.Contains(TEXT("\r\n")) ? TEXT("\r\n") : TEXT("\n");
		const FString Indent = bMesh ? TEXT("    ") : TEXT(" ");
		Result = Body.Left(Code.Starts[Loop]);
		Result += TEXT("int nafVertexDivisor = max(vertexCount, 1);") + Newline;
		Result += TEXT("int nafVertexAdvance = 7919 % nafVertexDivisor;") + Newline;
		Result += TEXT("int nafVertexIndex = 0;") + Newline;
		Result += Body.Mid(Code.Starts[Loop], Code.Starts[First] - Code.Starts[Loop]);
		Result += TEXT("int vertex = nafVertexIndex;") + Newline + Indent;
		Result += TEXT("nafVertexIndex += nafVertexAdvance;") + Newline + Indent;
		Result += TEXT("nafVertexIndex -= (nafVertexIndex >= nafVertexDivisor) ? nafVertexDivisor : 0;");
		Result += Body.Mid(Code.Starts[First + 15] + 1);
		return true;
	}

	// Cache only repeated sin/cos of the same declared scalar in one top-level
	// initializer. Never reuse values across statements where the angle can change.
	static bool ReuseTrig(const FString& Body, const FTokens& Code, FString& Result)
	{
		const TArray<FString>& W = Code.Words;
		if (W.Contains(TEXT("nafSin")) || W.Contains(TEXT("nafCos"))) { return false; }
		TSet<FString> Scalars;
		for (int32 I = 0; I + 3 < W.Num(); ++I)
		{
			if (W[I] == TEXT("{") || W[I] == TEXT("for") || W[I] == TEXT("if")) { break; }
			if ((I > 0 && W[I - 1] != TEXT(";")) || W[I + 2] != TEXT("=") || !IsName(W[I + 1][0])) { continue; }
			if (W[I] != TEXT("float") && W[I] != TEXT("float2") && W[I] != TEXT("float3") && W[I] != TEXT("float4")) { continue; }

			FString Angle;
			TArray<int32> Calls;
			int32 NumSin = 0;
			bool bPure = true;
			int32 End = I + 3;
			for (; End < W.Num() && W[End] != TEXT(";"); ++End)
			{
				const FString& Token = W[End];
				if (Token == TEXT("{")) { return false; }
				if (Token.EndsWith(TEXT("=")) || Token == TEXT("++") || Token == TEXT("--")
					|| Token == TEXT("?") || Token == TEXT("&&") || Token == TEXT("||")) { bPure = false; }
				const bool bSin = Token == TEXT("sin");
				if ((bSin || Token == TEXT("cos")) && End + 3 < W.Num() && W[End + 1] == TEXT("(")
					&& Scalars.Contains(W[End + 2]) && W[End + 3] == TEXT(")"))
				{
					if (Angle.IsEmpty()) { Angle = W[End + 2]; }
					if (W[End + 2] != Angle) { continue; }
					Calls.Add(End);
					NumSin += bSin ? 1 : 0;
				}
			}
			if (End >= W.Num()) { return false; }
			const bool bSinRepeated = NumSin >= 2;
			const bool bCosRepeated = Calls.Num() - NumSin >= 2;
			if (bPure && (bSinRepeated || bCosRepeated))
			{
				const FString Newline = Body.Contains(TEXT("\r\n")) ? TEXT("\r\n") : TEXT("\n");
				Result = Body.Left(Code.Starts[I]);
				if (bSinRepeated) { Result += TEXT("float nafSin = sin(") + Angle + TEXT(");") + Newline; }
				if (bCosRepeated) { Result += TEXT("float nafCos = cos(") + Angle + TEXT(");") + Newline; }
				int32 Cursor = Code.Starts[I];
				for (const int32 Call : Calls)
				{
					const bool bSin = W[Call] == TEXT("sin");
					if (!(bSin ? bSinRepeated : bCosRepeated)) { continue; }
					Result += Body.Mid(Cursor, Code.Starts[Call] - Cursor);
					Result += bSin ? TEXT("nafSin") : TEXT("nafCos");
					Cursor = Code.Starts[Call + 3] + 1;
				}
				Result += Body.Mid(Cursor);
				return true;
			}
			if (W[I] == TEXT("float")) { Scalars.Add(W[I + 1]); }
			I = End;
		}
		return false;
	}

	bool Suggest(const FString& Body, FString& Replacement, FString& Reason)
	{
		Replacement.Reset();
		Reason.Reset();
		FTokens Code;
		if (!Code.Lex(Body, Reason)) { return false; }
		const bool bModulo = ReduceVertexModulo(Body, Code, Replacement);
		if (!bModulo && !ReuseTrig(Body, Code, Replacement))
		{
			return Reject(Reason, TEXT("No supported local HLSL rewrite matched."));
		}
		if (!Validate(Body, Replacement, Reason))
		{
			Replacement.Reset();
			return false;
		}
		Reason = bModulo
			? TEXT("Move the dynamic remainder out of 192 vertex samples. Preserve the index sequence and every data-interface call.")
			: TEXT("Reuse repeated scalar sin/cos results within one initializer. Check compiled output for existing compiler reuse.");
		return true;
	}
}
