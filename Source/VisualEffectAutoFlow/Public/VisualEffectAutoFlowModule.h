#pragma once

#include "Logging/LogMacros.h"
#include "Delegates/Delegate.h"
#include "Modules/ModuleInterface.h"

DECLARE_LOG_CATEGORY_EXTERN(LogVisualEffectAutoFlow, Log, All);

/** Commandlet discovery uses the default module phase. Menus are only installed for interactive editors. */
class FVisualEffectAutoFlowModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

private:
	void StopActiveJobs();
	FDelegateHandle MenuCallback;
};
