#pragma once

#include "VisualEffectAutoFlowToolset.h"
#include "NiagaraCommon.h"
#include "VisualEffectAutoFlowToolset_Authoring.generated.h"

class UNiagaraScript;

// Keep UHT independent of the optional NiagaraEditor authoring extension.
USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowModulePin
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Authoring")
	FString Name;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Authoring")
	FString Type = TEXT("float");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Authoring")
	FString Variable;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Authoring")
	FString DefaultValue;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Authoring")
	FString Description;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowModuleDefinition
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Authoring")
	TArray<FVisualEffectAutoFlowModulePin> Inputs;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Authoring")
	TArray<FVisualEffectAutoFlowModulePin> Outputs;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Authoring")
	FString Hlsl;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Authoring")
	TArray<ENiagaraScriptUsage> AllowedUsages;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Authoring")
	FString Description;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowAuthoringResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Authoring")
	TObjectPtr<UNiagaraScript> Script = nullptr;

	UPROPERTY(BlueprintReadOnly, Category = "Authoring")
	FVisualEffectAutoFlowModuleDefinition Definition;

	/** Restore with UpdateModuleScriptDefinition when undoing an accepted update. */
	UPROPERTY(BlueprintReadOnly, Category = "Authoring")
	FVisualEffectAutoFlowModuleDefinition PreviousDefinition;

	/** A context system containing this module was compiled to completion. */
	UPROPERTY(BlueprintReadOnly, Category = "Authoring")
	bool bValidated = false;

	/** True only when context validation passed, including GPU shaders when present. */
	UPROPERTY(BlueprintReadOnly, Category = "Authoring")
	bool bCompileSucceeded = false;

	UPROPERTY(BlueprintReadOnly, Category = "Authoring")
	bool bRolledBack = false;

	UPROPERTY(BlueprintReadOnly, Category = "Authoring")
	bool bRollbackCompileSucceeded = false;

	UPROPERTY(BlueprintReadOnly, Category = "Authoring")
	bool bSaved = false;

	UPROPERTY(BlueprintReadOnly, Category = "Authoring")
	int32 GPUComputeScriptsChecked = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Authoring")
	TArray<FString> Diagnostics;
};

UCLASS(BlueprintType)
class UVisualEffectAutoFlowAsyncAuthoringResult : public UVisualEffectAutoFlowAsyncResult
{
	GENERATED_BODY()
public:
	UFUNCTION(BlueprintCallable, Category = "VisualEffectAutoFlow")
	bool SetValue(const FVisualEffectAutoFlowAuthoringResult& InValue)
	{
		return Complete(InValue, Value);
	}

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FVisualEffectAutoFlowAuthoringResult Value;
};

/** Author reusable single-node Custom HLSL module assets. Creation/update alone is not compilation validation. */
UCLASS(BlueprintType, Hidden)
class UVisualEffectAutoFlowToolset_Authoring : public UVisualEffectAutoFlowToolset
{
	GENERATED_BODY()
public:
	/** Create a new unsaved module asset. Never overwrites an existing package. Add it with official AddModule, then ValidateModuleScript. */
	UFUNCTION(Category = "Authoring")
	static FVisualEffectAutoFlowAuthoringResult CreateModuleScriptFromHlsl(const FString& AssetName, const FString& AssetPath, const FVisualEffectAutoFlowModuleDefinition& Definition);

	/** Read a managed module definition. Refuses graphs changed outside the authoring bridge. */
	UFUNCTION(Category = "Authoring")
	static FVisualEffectAutoFlowModuleDefinition GetModuleScriptDefinition(UNiagaraScript* Script);

	/** Update a managed module. An optional context must already reference it. Failed context validation restores the previous definition by default. Save requires successful context validation. */
	UFUNCTION(Category = "Authoring")
	static UVisualEffectAutoFlowAsyncAuthoringResult* UpdateModuleScriptDefinition(UNiagaraScript* Script, const FVisualEffectAutoFlowModuleDefinition& Definition, UNiagaraSystem* ValidationSystem = nullptr, bool bRollbackOnFailure = true, bool bSaveOnSuccess = false);

	/** Force-compile a system that actually contains this module, including GPU shaders. Optional save writes the module only after validation passes. */
	UFUNCTION(Category = "Authoring")
	static UVisualEffectAutoFlowAsyncAuthoringResult* ValidateModuleScript(UNiagaraScript* Script, UNiagaraSystem* ValidationSystem, bool bSaveOnSuccess = false);
};
