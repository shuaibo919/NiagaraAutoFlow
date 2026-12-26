#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UWorld;

namespace VisualEffectAutoFlowMotion
{
	// Keep one track for the full A/B/background replay. Its lifetime owns the temporary actor pose.
	struct FTrack;
	TSharedPtr<FTrack> Start(UWorld& World, const FJsonObject& Config, FJsonObject& Evidence, FString& Error);
	bool Apply(FTrack& Track, int32 Frame, FString& Error);
}
