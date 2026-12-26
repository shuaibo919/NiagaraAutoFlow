#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UMaterial;

namespace VisualEffectAutoFlowMaterialGraph
{
	TSharedRef<FJsonObject> Contract();
	/** Must receive a disposable, transient duplicate made by BuildGraph. */
	bool Rewrite(UMaterial& Copy, const FJsonObject& Graph, FString& Error);
}
