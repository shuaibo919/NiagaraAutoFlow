#pragma once

#include "VisualEffectAutoFlowToolset.h"

#include "VisualEffectAutoFlowToolset_Scalability.generated.h"

class UNiagaraEffectType;
class UNiagaraSystem;
struct FNiagaraEmitterScalabilitySettings;
struct FNiagaraSystemScalabilitySettings;

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowQualityLevels
{
	GENERATED_BODY()

	/** Indexed by quality level, 0 = lowest. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> Names;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 CurrentQualityLevel = 0;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowSystemScalabilityValues
{
	GENERATED_BODY()

	/** Quality levels this entry applies to; empty for resolved results. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<int32> QualityLevels;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bCullByDistance = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	float MaxDistance = 0.0f;

	/** Cap shared by every system of the effect type. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bCullMaxInstanceCount = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 MaxInstances = 0;

	/** Cap per system asset. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bCullPerSystemMaxInstanceCount = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 MaxSystemInstances = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bCullWhenNotRendered = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bCullByViewFrustum = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	float MaxTimeWithoutRender = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	float MaxTimeOutsideViewFrustum = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString CullProxyMode;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bCullByGlobalBudget = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	float MaxGlobalBudgetUsage = 0.0f;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowEmitterScalabilityValues
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<int32> QualityLevels;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bScaleSpawnCount = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	float SpawnCountScale = 1.0f;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowEffectTypeInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Path;

	/** SpawnOnly is cheapest, Continuous most expensive. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString UpdateFrequency;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString CullReaction;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bAllowCullingForLocalPlayers = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SignificanceHandler;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowSystemScalabilityValues> SystemSettings;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowEmitterScalabilityValues> EmitterSettings;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowEmitterEffectiveScalability
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString EmitterName;

	/** False if gated off at this quality level (costs nothing there). */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bEnabledAtQuality = true;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bScaleSpawnCount = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	float SpawnCountScale = 1.0f;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bSpawnScaleFromOverride = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<int32> EnabledRenderers;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowEffectiveScalability
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SystemPath;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 QualityLevel = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString QualityLevelName;

	/** Empty means no culling or significance handling at all. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString EffectTypePath;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString UpdateFrequency;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString CullReaction;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bSystemEnabledAtQuality = true;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bSystemOverrideApplied = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FVisualEffectAutoFlowSystemScalabilityValues System;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowEmitterEffectiveScalability> Emitters;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> Limitations;
};

/** Niagara scalability: effect type settings and the values that actually apply at a quality level after all overrides merge. */
UCLASS(BlueprintType, Hidden)
class UVisualEffectAutoFlowToolset_Scalability : public UVisualEffectAutoFlowToolset
{
	GENERATED_BODY()

public:
	/** Returns the effect quality level names and the editor's current level. */
	UFUNCTION(Category = "Scalability")
	static FVisualEffectAutoFlowQualityLevels GetQualityLevels();

	/**
	 * Describes an effect type: update frequency, cull reaction, significance handler and every per-quality system/emitter entry.
	 * @param EffectType The effect type asset.
	 */
	UFUNCTION(Category = "Scalability")
	static FVisualEffectAutoFlowEffectTypeInfo GetEffectTypeInfo(UNiagaraEffectType* EffectType);

	/**
	 * Resolves culling, instance caps, budget scaling, per-emitter spawn scale and emitter/renderer gating at one quality level.
	 * @param System The Niagara System.
	 * @param QualityLevel Effect quality level; negative uses the current level.
	 */
	UFUNCTION(Category = "Scalability")
	static FVisualEffectAutoFlowEffectiveScalability GetEffectiveScalability(UNiagaraSystem* System, int32 QualityLevel = -1);

	static FVisualEffectAutoFlowEffectiveScalability ResolveEffectiveScalability(UNiagaraSystem& System, int32 QualityLevel);

private:
	static FVisualEffectAutoFlowSystemScalabilityValues ToValues(const FNiagaraSystemScalabilitySettings& Settings);
	static FVisualEffectAutoFlowEmitterScalabilityValues ToValues(const FNiagaraEmitterScalabilitySettings& Settings);
};
