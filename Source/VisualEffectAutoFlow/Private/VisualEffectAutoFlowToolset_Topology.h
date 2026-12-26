#pragma once

#include "VisualEffectAutoFlowToolset.h"

#include "VisualEffectAutoFlowToolset_Topology.generated.h"

class UNiagaraRendererProperties;
class UNiagaraSystem;

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowSimStageInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 Index = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Name;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bEnabled = true;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString StageClass;

	/** False for CPU, disabled or uncompiled stages; the fields below are then defaults. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bHasCompiledMetaData = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString IterationSource;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString IterationDataInterface;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ExecuteBehavior;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumIterations = 1;

	/** Parameter driving NumIterations at runtime, if any. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString NumIterationsBinding;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString GpuDispatchType;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString GpuDirectDispatchElementType;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FIntVector ElementCount = FIntVector::ZeroValue;

	/** Zero means the engine default thread group size. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FIntVector GpuDispatchNumThreads = FIntVector::ZeroValue;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bWritesParticles = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bPartialParticleUpdate = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bGpuIndirectDispatch = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> InputDataInterfaces;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> OutputDestinations;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowEventHandlerInfo
{
	GENERATED_BODY()

	/** UsageIndex for ScriptUsage ParticleEventScript in the Compiled toolset. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 Index = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SourceEmitterName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SourceEventName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ExecutionMode;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 SpawnNumber = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bRandomSpawnNumber = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 MinSpawnNumber = 0;

	/** 0 = unlimited. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 MaxEventsPerFrame = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bUpdateAttributeInitialValues = false;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowMaterialUse
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Path;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString BlendMode;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bTranslucent = false;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowRendererInfo
{
	GENERATED_BODY()

	/** Same as FNiagaraExt_StackItemReference::RendererIndex. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 Index = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ClassName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bEnabled = true;

	/** As authored; user-parameter material bindings only resolve at runtime. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowMaterialUse> Materials;

	/** Sprite and mesh renderers only. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SortMode;

	/** Flipbook grid; 1x1 means no flipbook. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FVector2D SubImageSize = FVector2D(1.0, 1.0);

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 SortOrderHint = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<int32> EnabledQualityLevels;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumParticleBindings = 0;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowEmitterProfile
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString EmitterName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bEnabled = true;

	/** Stateless emitters only report the fields above. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString EmitterMode;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SimTarget;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bLocalSpace = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bDeterminism = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString AllocationMode;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 PreAllocationCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString CalculateBoundsMode;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FVector FixedBoundsMin = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FVector FixedBoundsMax = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bRequiresPersistentIDs = false;

	/** 0 uses fx.MaxNiagaraGPUParticlesSpawnPerFrame. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 MaxGPUParticlesSpawnPerFrame = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString InterpolatedSpawnMode;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<int32> EnabledQualityLevels;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumEventHandlers = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumSimulationStages = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowRendererInfo> Renderers;
};

/** Emitter structure the official toolsets do not walk: simulation stages, event handlers, typed emitter and renderer settings. */
UCLASS(BlueprintType, Hidden)
class UVisualEffectAutoFlowToolset_Topology : public UVisualEffectAutoFlowToolset
{
	GENERATED_BODY()

public:
	/**
	 * Lists simulation stages with iteration source/count, dispatch type and thread counts (compiled data from the GPU compute script).
	 * @param System The Niagara System.
	 * @param EmitterName Emitter name as shown in GetSystemSummary.
	 */
	UFUNCTION(Category = "Topology")
	static TArray<FVisualEffectAutoFlowSimStageInfo> GetSimulationStages(UNiagaraSystem* System, FName EmitterName);

	/**
	 * Lists event handlers: source emitter and event, execution mode and spawn settings.
	 * @param System The Niagara System.
	 * @param EmitterName Emitter name as shown in GetSystemSummary.
	 */
	UFUNCTION(Category = "Topology")
	static TArray<FVisualEffectAutoFlowEventHandlerInfo> GetEventHandlers(UNiagaraSystem* System, FName EmitterName);

	/**
	 * Returns typed emitter settings plus per-renderer materials, blend modes, sort mode and flipbook size.
	 * @param System The Niagara System.
	 * @param EmitterName Emitter name; None returns every emitter.
	 */
	UFUNCTION(Category = "Topology")
	static TArray<FVisualEffectAutoFlowEmitterProfile> GetEmitterProfiles(UNiagaraSystem* System, FName EmitterName);

	static FVisualEffectAutoFlowEmitterProfile BuildEmitterProfile(const UNiagaraSystem& System, int32 HandleIndex);

	static TArray<FVisualEffectAutoFlowSimStageInfo> BuildSimulationStages(const FVersionedNiagaraEmitterData& EmitterData);

private:
	static FVisualEffectAutoFlowRendererInfo BuildRendererInfo(const UNiagaraRendererProperties& Renderer, int32 Index);
};
