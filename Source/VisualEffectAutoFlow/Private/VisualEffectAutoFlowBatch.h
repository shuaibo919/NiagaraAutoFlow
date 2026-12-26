#pragma once

#include "CoreMinimal.h"

namespace VisualEffectAutoFlowBatch
{
	/** Synchronous commands do not require an editor ticker. */
	int32 Commandlet(const FString& Params);

	/** Dedicated unattended editor process for paired frame measurements. */
	void RegisterWorker();
	void UnregisterWorker();
}
