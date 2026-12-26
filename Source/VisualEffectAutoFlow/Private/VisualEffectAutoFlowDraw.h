#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraComponent;
class USceneCaptureComponent2D;

namespace VisualEffectAutoFlowDraw
{
	TSharedRef<FJsonObject> Measure(USceneCaptureComponent2D& View,
		const TArray<UNiagaraComponent*>& Instances, int32 Tick);
}
