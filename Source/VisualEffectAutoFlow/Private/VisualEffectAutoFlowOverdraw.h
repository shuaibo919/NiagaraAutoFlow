#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraComponent;
class USceneCaptureComponent2D;

namespace VisualEffectAutoFlowOverdraw
{
	// Synchronous readback. Call outside the timing window with only the measured side visible.
	TSharedRef<FJsonObject> Measure(USceneCaptureComponent2D& Capture, const TArray<UNiagaraComponent*>& Components);
}
