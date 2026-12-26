#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraComponent;
class UNiagaraSystem;
class USceneCaptureComponent2D;

namespace VisualEffectAutoFlowRaster
{
	// Work only on private systems, after the final timed view. The simulation buffers do not advance.
	TSharedRef<FJsonObject> Measure(USceneCaptureComponent2D& View, UNiagaraSystem& PrivateSystem,
		const TArray<UNiagaraComponent*>& Instances, const FString& Directory, const FString& Side, int32 Tick);
}
