#pragma once

#include "VisualEffectAutoFlowToolset.h"

#include "VisualEffectAutoFlowToolset_Attributes.generated.h"

class UNiagaraSystem;

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowAttributeInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Name;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString TypeName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 FloatComponents = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 Int32Components = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 HalfComponents = 0;

	/** Bytes per particle. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 Bytes = 0;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowAttributeSet
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString EmitterName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SimTarget;

	/** False until the system has been compiled. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bCompiledDataValid = false;

	/** When false the layout may contain dead attributes. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bTrimAttributes = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bRequiresPersistentIDs = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowAttributeInfo> Attributes;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 TotalFloatComponents = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 TotalInt32Components = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 TotalHalfComponents = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 BytesPerParticle = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString AllocationMode;

	/** 0 under AutomaticEstimate. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 PreAllocationCount = 0;

	/** BytesPerParticle * PreAllocationCount * 2 (double buffered). */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int64 EstimatedBytesAtPreAllocation = 0;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowAttributeFlowEntry
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Name;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString TypeName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bInDataSet = false;

	/** Script usages that explicitly write the attribute. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> WrittenBy;

	/** "<RendererClass>[<Index>]". */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> BoundByRenderers;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowAttributeFlow
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString EmitterName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowAttributeFlowEntry> Attributes;

	/** Removal candidates unless another module reads them. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> WrittenButNotRendered;

	/** The renderer silently falls back to its default value. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> RenderedButMissing;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> Notes;
};

/** Niagara particle attribute set: compiled per-particle layout, payload size and the write -> render flow of each attribute. */
UCLASS(BlueprintType, Hidden)
class UVisualEffectAutoFlowToolset_Attributes : public UVisualEffectAutoFlowToolset
{
	GENERATED_BODY()

public:
	/**
	 * Returns an emitter's compiled particle layout: attribute types, component counts, bytes per particle and a memory estimate.
	 * @param System The Niagara System.
	 * @param EmitterName Emitter name as shown in GetSystemSummary.
	 */
	UFUNCTION(Category = "Attributes")
	static FVisualEffectAutoFlowAttributeSet GetParticleAttributeSet(UNiagaraSystem* System, FName EmitterName);

	/**
	 * Cross-references script writes and renderer bindings per attribute. Script reads are not tracked; confirm with SearchScriptSource before removing a write.
	 * @param System The Niagara System.
	 * @param EmitterName Emitter name as shown in GetSystemSummary.
	 */
	UFUNCTION(Category = "Attributes")
	static FVisualEffectAutoFlowAttributeFlow GetAttributeFlow(UNiagaraSystem* System, FName EmitterName);

	static FVisualEffectAutoFlowAttributeSet BuildAttributeSet(const UNiagaraSystem& System, int32 HandleIndex);

	static FVisualEffectAutoFlowAttributeFlow BuildAttributeFlow(const UNiagaraSystem& System, int32 HandleIndex);
};
