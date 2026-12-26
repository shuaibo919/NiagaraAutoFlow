#pragma once

#include "VisualEffectAutoFlowToolset.h"

#include "VisualEffectAutoFlowToolset_Runtime.generated.h"

class FNiagaraSystemInstance;
class UNiagaraComponent;
class UWorld;

UENUM(BlueprintType)
enum class EVisualEffectAutoFlowWorld : uint8
{
	/** The PIE world if a play session is running, otherwise the editor world. */
	Auto,
	Editor,
	PIE,
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowInstanceInfo
{
	GENERATED_BODY()

	/** Pass to GetInstanceStats / CaptureParticleData. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ComponentPath;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString OwnerName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SystemPath;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ExecutionState;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString RequestedExecutionState;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bActive = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bPaused = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	float Age = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 TotalParticles = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bManagedByScalability = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FVector Location = FVector::ZeroVector;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowSystemAggregate
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SystemPath;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumInstances = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumActive = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 TotalParticles = 0;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowInstanceList
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString WorldName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString WorldType;

	/** Before MaxResults truncation. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumMatched = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowInstanceInfo> Instances;

	/** Covers every match regardless of MaxResults. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowSystemAggregate> BySystem;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowEmitterRuntimeStats
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString EmitterName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SimTarget;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ExecutionState;

	/** GPU counts come from the last readback and may lag a frame. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumParticles = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 TotalSpawnedParticles = 0;

	/** CPU-side memory only. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int64 BytesUsed = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FVector BoundsMin = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FVector BoundsMax = FVector::ZeroVector;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowInstanceStats
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ComponentPath;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString SystemPath;

	/** False when inactive, culled or not yet activated. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bHasInstance = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ExecutionState;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	float Age = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 TickCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bSolo = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bManagedByScalability = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 TotalParticles = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int64 TotalBytesUsed = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowEmitterRuntimeStats> Emitters;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowAttributeSample
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Name;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString TypeName;

	/** Per component, over every particle of the last captured frame. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<double> Min;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<double> Max;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<double> Mean;

	/** First particles of the last frame, components comma separated. */
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> Samples;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowEmitterCapture
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString EmitterName;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<int32> NumParticlesPerFrame;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowAttributeSample> Attributes;
};

USTRUCT(BlueprintType)
struct FVisualEffectAutoFlowParticleCapture
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString ComponentPath;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	int32 NumFramesCaptured = 0;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	float DurationSeconds = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FVisualEffectAutoFlowEmitterCapture> Emitters;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	TArray<FString> Notes;
};

UCLASS(BlueprintType)
class UVisualEffectAutoFlowAsyncParticleCapture : public UVisualEffectAutoFlowAsyncResult
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "VisualEffectAutoFlow")
	bool SetValue(const FVisualEffectAutoFlowParticleCapture& InValue)
	{
		return Complete(InValue, Value);
	}

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FVisualEffectAutoFlowParticleCapture Value;
};

/** Live Niagara data from the editor or PIE world. Counts and captures only change while the world ticks (PIE or realtime viewport). */
UCLASS(BlueprintType, Hidden)
class UVisualEffectAutoFlowToolset_Runtime : public UVisualEffectAutoFlowToolset
{
	GENERATED_BODY()

public:
	/**
	 * Lists Niagara components with execution state and particle counts, plus a per-system aggregate.
	 * @param World Which world to inspect.
	 * @param SystemFilter Case-insensitive substring of the system path; empty matches all.
	 * @param bIncludeInactive Also list components without an active simulation.
	 * @param MaxResults Maximum entries in Instances.
	 */
	UFUNCTION(Category = "Runtime")
	static FVisualEffectAutoFlowInstanceList ListActiveInstances(EVisualEffectAutoFlowWorld World, const FString& SystemFilter, bool bIncludeInactive = false, int32 MaxResults = 100);

	/**
	 * Returns per-emitter execution state, particle counts, memory and bounds of one component.
	 * @param Component ComponentPath from ListActiveInstances.
	 */
	UFUNCTION(Category = "Runtime")
	static FVisualEffectAutoFlowInstanceStats GetInstanceStats(UNiagaraComponent* Component);

	/**
	 * Captures particle attributes over the next frames (CPU and GPU) and returns per-attribute min/max/mean plus sample particles.
	 * @param Component ComponentPath from ListActiveInstances.
	 * @param NumFrames Frames to capture.
	 * @param MaxSamples Particles listed per attribute.
	 * @param Attributes Attribute names to include, e.g. Position; empty includes all.
	 */
	UFUNCTION(Category = "Runtime")
	static UVisualEffectAutoFlowAsyncParticleCapture* CaptureParticleData(UNiagaraComponent* Component, int32 NumFrames, int32 MaxSamples, const TArray<FString>& Attributes);

private:
	static UWorld* ResolveWorld(EVisualEffectAutoFlowWorld World);

	/** Only safe on the game thread between ticks. */
	static FNiagaraSystemInstance* GetSystemInstance(const UNiagaraComponent& Component);

	static int32 CountParticles(const FNiagaraSystemInstance& Instance);
};
