#pragma once

#include "CoreMinimal.h"

class FJsonObject;

namespace VisualEffectAutoFlowHlslAnalysis
{
	/** Read-only source estimates. An unknown loop multiplier produces null for each affected expanded metric. */
	TSharedRef<FJsonObject> Analyze(const FString& Hlsl);
}
