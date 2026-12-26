#pragma once

#include "VisualEffectAutoFlowToolset.h"

#include "VisualEffectAutoFlowToolset_Audit.generated.h"

class UNiagaraSystem;

UENUM(BlueprintType)
enum class EVisualEffectAutoFlowSeverity : uint8
{
	Info,
	Low,
	Medium,
	High,
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowAuditRule
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString RuleId;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	EVisualEffectAutoFlowSeverity Severity = EVisualEffectAutoFlowSeverity::Info;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Description;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowAuditFinding
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString RuleId;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	EVisualEffectAutoFlowSeverity Severity = EVisualEffectAutoFlowSeverity::Info;

	/** Empty for system-level findings. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString EmitterName;

	/** -1 unless the finding targets a renderer. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 RendererIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Message;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Suggestion;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowAuditReport
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SystemPath;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumHigh = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumMedium = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumLow = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumInfo = 0;

	/** Highest severity first. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowAuditFinding> Findings;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowAuditSummary
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SystemPath;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumHigh = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumMedium = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumLow = 0;

	/** Rule ids of High and Medium findings; details are in the report file. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> TopRuleIds;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowBatchAuditResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString PackagePath;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumAssetsFound = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumAudited = 0;

	/** Assets beyond MaxAssets. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumSkipped = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> FailedToLoad;

	/** Absolute path of the JSON file with every full report. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ReportFile;

	/** Systems with findings, worst first. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowAuditSummary> Systems;
};

USTRUCT()
struct FVisualEffectAutoFlowAuditReportFile
{
	GENERATED_BODY()

	UPROPERTY()
	FString PackagePath;

	UPROPERTY()
	FString CreatedUtc;

	UPROPERTY()
	TArray<FVisualEffectAutoFlowAuditRule> Rules;

	UPROPERTY()
	TArray<FVisualEffectAutoFlowAuditReport> Reports;
};

UCLASS(BlueprintType)
class UVisualEffectAutoFlowAsyncBatchAuditResult : public UVisualEffectAutoFlowAsyncResult
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "VisualEffectAutoFlow")
	bool SetValue(const FVisualEffectAutoFlowBatchAuditResult& InValue)
	{
		return Complete(InValue, Value);
	}

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FVisualEffectAutoFlowBatchAuditResult Value;
};

/**
 * Rule-based static audit of Niagara Systems (GPU/CPU path, bounds, overdraw, scalability, payload, attribute flow, compile state).
 * Thresholds live in Project Settings > Plugins > Visual Effect AutoFlow. Re-audit after edits.
 */
UCLASS(BlueprintType, Hidden)
class UVisualEffectAutoFlowToolset_Audit : public UVisualEffectAutoFlowToolset
{
	GENERATED_BODY()

public:
	/** Lists every audit rule with its id, severity and description. */
	UFUNCTION(Category = "Audit")
	static TArray<FVisualEffectAutoFlowAuditRule> GetAuditRules();

	/**
	 * Audits one Niagara System against every rule.
	 * @param System The Niagara System.
	 * @param MinSeverity Drop findings below this severity.
	 */
	UFUNCTION(Category = "Audit")
	static FVisualEffectAutoFlowAuditReport AuditSystem(UNiagaraSystem* System, EVisualEffectAutoFlowSeverity MinSeverity = EVisualEffectAutoFlowSeverity::Info);

	/**
	 * Audits every Niagara System under a content path across editor ticks; writes full reports to JSON and returns a summary.
	 * @param PackagePath Content path such as /Game/FX.
	 * @param bRecursive Include sub-folders.
	 * @param MaxAssets Audit at most this many systems (alphabetical).
	 * @param MinSeverity Drop findings below this severity.
	 */
	UFUNCTION(Category = "Audit")
	static UVisualEffectAutoFlowAsyncBatchAuditResult* AuditAssets(const FString& PackagePath, bool bRecursive = true, int32 MaxAssets = 500, EVisualEffectAutoFlowSeverity MinSeverity = EVisualEffectAutoFlowSeverity::Low);

	static FVisualEffectAutoFlowAuditReport RunAudit(UNiagaraSystem& System, EVisualEffectAutoFlowSeverity MinSeverity);

private:
	static FString WriteReportFile(const FVisualEffectAutoFlowAuditReportFile& File);
};
