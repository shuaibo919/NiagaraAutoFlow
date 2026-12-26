#pragma once

#include "VisualEffectAutoFlowToolset.h"
#include "VisualEffectAutoFlowToolset_Performance.generated.h"

UCLASS(BlueprintType)
class UVisualEffectAutoFlowAsyncPerformance : public UVisualEffectAutoFlowAsyncResult
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "VisualEffectAutoFlow")
	bool SetValue(const FString& InValue)
	{
		return Complete(InValue, Value);
	}

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Value;
};

/** Measures one System across all worlds in the current editor process. */
UCLASS(BlueprintType, Hidden)
class UVisualEffectAutoFlowToolset_Performance : public UVisualEffectAutoFlowToolset
{
	GENERATED_BODY()

public:
	/** Capture 1-1800 GT/RT frames in a ticking editor. Returns JSON with P50/P95/peak and an artifact path.
	 * Optional GPU profiling requires an active GPU emitter and timestamp queries. Keep the scene running through readback.
	 * dispatchGroups reports individual dispatches and sums per observed GPU frame, without a GT join or material draws.
	 * Only unique compiled and enabled simulation stages receive a usageId. Check dispatchStatus and dispatchWindow for coverage. */
	UFUNCTION(Category = "Performance")
	static UVisualEffectAutoFlowAsyncPerformance* CaptureSystemPerformance(UNiagaraSystem* System, int32 NumFrames = 300, bool bCaptureDispatches = false);

	/** Start two distinct systems atomically on the same capture window. Key is baseline and Value is candidate. */
	static TPair<UVisualEffectAutoFlowAsyncPerformance*, UVisualEffectAutoFlowAsyncPerformance*> CapturePairedSystems(
		UNiagaraSystem* Baseline, UNiagaraSystem* Candidate, int32 NumFrames, const FString& PairId, bool bDispatches = true);

	static bool IsCapturing();

	static void StopCapture();
};
