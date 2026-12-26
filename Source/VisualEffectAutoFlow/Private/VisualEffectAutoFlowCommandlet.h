#pragma once

#include "Commandlets/Commandlet.h"
#include "VisualEffectAutoFlowCommandlet.generated.h"

/** Export snapshots or validate one patch in an isolated process. This entry point never applies or saves assets. */
UCLASS()
class UVisualEffectAutoFlowCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	UVisualEffectAutoFlowCommandlet();
	virtual int32 Main(const FString& Params) override;
};
