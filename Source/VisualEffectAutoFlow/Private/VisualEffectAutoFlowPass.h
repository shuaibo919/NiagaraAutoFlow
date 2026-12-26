#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class USceneCaptureComponent2D;

namespace VisualEffectAutoFlowPass
{
	struct FSample;

	// One attachment per measured view. Primer, visual and coverage captures stay uninstrumented.
	TSharedRef<FSample> Capture(USceneCaptureComponent2D& Camera);

	TSharedRef<FJsonObject> Statistics(TArray<double>& Times);

	struct FSeries
	{
		void Resolve_RenderThread(const FSample& Sample, uint64 Start, uint64 End);
		void Publish(FJsonObject& Data, int32 Expected);

	private:
		TArray<double> Windows[5];
		FString Error;
	};
}
