#pragma once

#include "VisualEffectAutoFlowToolset.h"
#include "VisualEffectAutoFlowToolset_Performance.h"
#include "VisualEffectAutoFlowToolset_Patches.generated.h"

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowPreview
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ReviewId;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SourcePath;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString CandidatePath;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString CandidateFile;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ParentReviewId;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString PatchFile;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ReportFile;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Summary;
};

UCLASS(BlueprintType)
class UVisualEffectAutoFlowAsyncPreview : public UVisualEffectAutoFlowAsyncResult
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "VisualEffectAutoFlow")
	bool SetValue(const FVisualEffectAutoFlowPreview& InValue)
	{
		return Complete(InValue, Value);
	}

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FVisualEffectAutoFlowPreview Value;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowPatchListResult
{
	GENERATED_BODY()
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString PatchJson;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ChangesJson;
};

/** Preview approved Niagara optimizations in isolated copies. Only the manual editor menu can apply an edit to the original. */
UCLASS(BlueprintType, Hidden)
class UVisualEffectAutoFlowToolset_Patches : public UVisualEffectAutoFlowToolset
{
	GENERATED_BODY()

public:
	/** Returns JSON containing the baseline, policy and exact targets. Only allowed entries can be used. */
	UFUNCTION(Category = "Patches")
	static FString DescribePatchTargets(UNiagaraSystem* System);

	/** Read-only audit of available translated HLSL and Custom HLSL graphs, including non-editable modules. Estimates are source counts, not timings. */
	UFUNCTION(Category = "Patches")
	static FString AnalyzeSystemHlsl(UNiagaraSystem* System, bool bIncludeCustomSource = false);

	/** Estimate arithmetic, sampling, branches, loops and hotspots for arbitrary HLSL. Optionally compare with the original body before submitting a proposal. */
	UFUNCTION(Category = "Patches")
	static FString AnalyzeHlsl(const FString& Hlsl, const FString& Baseline = TEXT(""));

	/** List enabled module calls and policy. Pass one targetId to read its full Custom HLSL, typed pins and analysis. Suggestions are optional. */
	UFUNCTION(Category = "Patches")
	static FString GetHlslOptimizationTargets(UNiagaraSystem* System, const FString& TargetId = TEXT(""));

	/** Build and dry-run one local HLSL patch. Leave OptimizedHlsl empty for the suggested rewrite, or supply a complete new body and explain the change. Never modifies the shared module. */
	UFUNCTION(Category = "Patches")
	static UVisualEffectAutoFlowAsyncPreview* OptimizeModuleHlsl(UNiagaraSystem* System, const FString& TargetId, const FString& OptimizedHlsl = TEXT(""), const FString& Reason = TEXT(""));

	/** Design your own algorithm for the selected module call. Supply the complete replacement body, optimization rationale and visual risks to inspect. Can change bounded loops, read sampling and branches. Dry-run a private scratch copy only. */
	UFUNCTION(Category = "Patches")
	static UVisualEffectAutoFlowAsyncPreview* ProposeHlslAlgorithm(UNiagaraSystem* System, const FString& TargetId, const FString& Hlsl, const FString& Reason, const FString& AcceptanceCheck);

	/** Compare a self-contained GPU particle effect or a Grid2D fluid candidate. Requires timestamp queries and no other active previews. */
	UFUNCTION(Category = "Patches")
	static UVisualEffectAutoFlowAsyncPerformance* CompareGpuStagePreview(UNiagaraSystem* System, const FString& ReviewId, int32 NumFrames = 120);

	/** Reopen a saved review and compare its isolated CPU or GPU simulation.
	 * Runs matched timing and three visual checks. Use 300-600 frames for screening. Never applies the patch. */
	UFUNCTION(Category = "Patches")
	static UVisualEffectAutoFlowAsyncPerformance* EvaluateCandidate(UNiagaraSystem* System, const FString& ReviewId, int32 NumFrames = 300);

	/** Read the latest measured comparison for a saved candidate, checking the original baseline and dependencies. */
	UFUNCTION(Category = "Patches")
	static FString GetCandidateEvaluation(UNiagaraSystem* System, const FString& ReviewId);

	/** Edit one schema 1 draft. Pass empty PatchJson to start. Action is Validate, Append, Replace, MoveBefore or Remove. MoveBefore takes the next step ID in OperationJson, empty for end. Remove reports transitive invalidations. No edits are applied. */
	UFUNCTION(Category = "Patches")
	static FVisualEffectAutoFlowPatchListResult EditPatchList(UNiagaraSystem* System, const FString& PatchJson, const FString& Action, const FString& StepId = TEXT(""), const FString& OperationJson = TEXT(""));

	/** List completed review IDs for the given System. No package is loaded. */
	UFUNCTION(Category = "Patches")
	static FString ListPatchCandidates(UNiagaraSystem* System);

	/** Read the exact bound patch for a completed review without modifying it. */
	UFUNCTION(Category = "Patches")
	static FString GetCandidatePatch(UNiagaraSystem* System, const FString& ReviewId);

	/** Branch a completed review by editing one step and dry-running the remaining list from the recorded baseline. Use Validate for an unchanged replay. */
	UFUNCTION(Category = "Patches")
	static UVisualEffectAutoFlowAsyncPreview* ReviseCandidate(UNiagaraSystem* System, const FString& ReviewId, const FString& Action, const FString& StepId = TEXT(""), const FString& OperationJson = TEXT(""));

	/** Isolate, compile and validate a schema 1 patch. Save only a private review artifact in Saved after success. */
	UFUNCTION(Category = "Patches")
	static UVisualEffectAutoFlowAsyncPreview* DryRunPatch(UNiagaraSystem* System, const FString& PatchJson);

	static void RegisterReviewMenus();
	static void OpenStoredReview(const FString& ReviewId);
	static void EvaluateFromPanel(const FString& ReviewId);
	static bool IsPreviewBusy();
	static void ReviseFromPanel(const FString& ReviewId, const FString& Action, const FString& StepId, const FString& OperationJson);
	static void StopComparison();
	static bool IsComparing();
	static UNiagaraSystem* FindReviewedCandidate(UNiagaraSystem* Source, const FString& ReviewId, FString& ReportPath, FString* Receipt = nullptr);
	static void ClearReview();
};
