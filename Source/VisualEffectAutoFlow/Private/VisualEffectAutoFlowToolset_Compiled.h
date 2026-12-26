#pragma once

#include "VisualEffectAutoFlowToolset.h"

#include "VisualEffectAutoFlowToolset_Compiled.generated.h"

class UNiagaraSystem;

/** Highest applicable state wins when aggregating the current editor target. */
UENUM()
enum class EVisualEffectAutoFlowCompileReadiness : uint8
{
	NotRequested,
	Ready,
	Unknown,
	Unsupported,
	Pending,
	Failed,
};

UENUM(BlueprintType)
enum class EVisualEffectAutoFlowSourceKind : uint8
{
	/** GpuHlsl for the GPU compute script, CpuHlsl otherwise. */
	Auto,
	CpuHlsl,
	GpuHlsl,
	VMAssembly,
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowDataInterfaceUse
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Name;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ClassName;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowScriptCompiledInfo
{
	GENERATED_BODY()

	/** Empty for system scripts; emitter spawn/update stacks are inlined into them. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString EmitterName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ScriptUsage;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 UsageIndex = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString EmitterHandleId;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString UsageId;

	/** Disabled emitters and particle VM slots inlined into a GPU script are not required. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bRequired = false;

	/** NotRequested, Ready, Unknown, Unsupported, Pending or Failed. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Readiness;

	/** Translation status only. Use Readiness to check the executable, including GPU shaders. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString CompileStatus;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bIsGPUScript = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 ByteCodeBytes = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumTempRegisters = 0;

	/** Transient: 0 until RecompileSystem runs in this editor session. Same for the *Chars fields. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 LastOpCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 CpuHlslChars = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 GpuHlslChars = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 VMAssemblyChars = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumAttributes = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> AttributesWritten;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumExternalFunctionCalls = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowDataInterfaceUse> DataInterfaces;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumSimulationStages = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> ParameterCollections;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowCompileResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SystemPath;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	float ElapsedSeconds = 0.0f;

	/** A definite compilation or structural error. Absence of errors does not establish readiness. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bHasErrors = false;

	/** True only when every required executable is ready on the current editor target. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bReady = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Readiness;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumRequiredGpuScripts = 0;

	/** Number of required GPU slots with a definitive pass/fail result. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumCheckedGpuScripts = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> Diagnostics;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowScriptCompiledInfo> Scripts;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowSourcePage
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SourceKind;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 TotalChars = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 Offset = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Text;

	/** Continue with Offset + length of Text. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bHasMore = false;

	/** Explains why Text is empty. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Hint;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowSourceMatch
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString EmitterName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ScriptUsage;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 UsageIndex = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SourceKind;

	/** Zero-based. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 Line = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString LineText;
};

UCLASS(BlueprintType)
class UVisualEffectAutoFlowAsyncCompileResult : public UVisualEffectAutoFlowAsyncResult
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "VisualEffectAutoFlow")
	bool SetValue(const FVisualEffectAutoFlowCompileResult& InValue)
	{
		return Complete(InValue, Value);
	}

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FVisualEffectAutoFlowCompileResult Value;
};

/**
 * Niagara compiled products per script: translated HLSL (CPU/GPU), VM assembly, op counts, registers, data interfaces, attribute writes.
 * HLSL, assembly and op counts are transient; call RecompileSystem once per editor session before reading them.
 * Scripts are addressed by (EmitterName, ScriptUsage, UsageIndex); EmitterName None means a system script.
 */
UCLASS(BlueprintType, Hidden)
class UVisualEffectAutoFlowToolset_Compiled : public UVisualEffectAutoFlowToolset
{
	GENERATED_BODY()

public:
	/**
	 * Force-recompiles a system and waits for VM and GPU compilation. Check bReady before using the result. Does not save the asset.
	 * @param System The Niagara System.
	 */
	UFUNCTION(Category = "Compiled")
	static UVisualEffectAutoFlowAsyncCompileResult* RecompileSystem(UNiagaraSystem* System);

	/**
	 * Lists compiled info for every compilable script, system scripts first.
	 * @param System The Niagara System.
	 * @param EmitterName Restrict to one emitter; None returns all scripts.
	 */
	UFUNCTION(Category = "Compiled")
	static TArray<FVisualEffectAutoFlowScriptCompiledInfo> GetCompiledScripts(UNiagaraSystem* System, FName EmitterName);

	/**
	 * Reads one page of a script's HLSL or VM assembly.
	 * @param System The Niagara System.
	 * @param EmitterName Owning emitter; None for system scripts.
	 * @param ScriptUsage As reported by GetCompiledScripts.
	 * @param UsageIndex As reported by GetCompiledScripts.
	 * @param SourceKind Which translation to read.
	 * @param Offset Character offset.
	 * @param MaxChars Page size; 0 uses the project default.
	 */
	UFUNCTION(Category = "Compiled")
	static FVisualEffectAutoFlowSourcePage GetScriptSource(UNiagaraSystem* System, FName EmitterName, const FString& ScriptUsage, int32 UsageIndex, EVisualEffectAutoFlowSourceKind SourceKind, int32 Offset, int32 MaxChars);

	/**
	 * Case-insensitive literal search over translated sources; use it to locate code before paging with GetScriptSource.
	 * @param System The Niagara System.
	 * @param EmitterName Restrict to one emitter; None searches every script.
	 * @param Pattern Literal text to find.
	 * @param SourceKind Which translation to search.
	 * @param MaxMatches Stop after this many matches.
	 */
	UFUNCTION(Category = "Compiled")
	static TArray<FVisualEffectAutoFlowSourceMatch> SearchScriptSource(UNiagaraSystem* System, FName EmitterName, const FString& Pattern, EVisualEffectAutoFlowSourceKind SourceKind, int32 MaxMatches = 50);

	static FVisualEffectAutoFlowScriptCompiledInfo BuildCompiledInfo(const FVisualEffectAutoFlowScriptSlot& Slot);

	/** Read-only, game thread. Does not trigger compilation or wait, and does not guarantee cross-platform compatibility. */
	static FVisualEffectAutoFlowCompileResult EvaluateCompilation(const UNiagaraSystem& System);

	/** Calls OnDone once VM and GPU compiles have settled, the system is destroyed, or the timeout elapses. */
	static void RunWhenCompileComplete(UNiagaraSystem* System, TFunction<void(UNiagaraSystem*, const FString&)>&& OnDone);

private:
	/** @return null if SourceKind does not apply to the script. */
	static const FString* GetSourceText(const FVisualEffectAutoFlowScriptSlot& Slot, EVisualEffectAutoFlowSourceKind SourceKind, EVisualEffectAutoFlowSourceKind& OutResolvedKind);
};
