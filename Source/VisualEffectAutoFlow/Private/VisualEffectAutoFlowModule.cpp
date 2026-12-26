#include "VisualEffectAutoFlowModule.h"

#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "Modules/ModuleManager.h"
#include "VisualEffectAutoFlowBatch.h"
#include "VisualEffectAutoFlowToolset_Patches.h"
#include "VisualEffectAutoFlowToolset_Performance.h"
#include "ToolMenus.h"

DEFINE_LOG_CATEGORY(LogVisualEffectAutoFlow);

void FVisualEffectAutoFlowModule::StartupModule()
{
	FCoreDelegates::OnPreExit.AddRaw(this, &FVisualEffectAutoFlowModule::StopActiveJobs);
	VisualEffectAutoFlowBatch::RegisterWorker();
	if (!IsRunningCommandlet() && !FApp::IsUnattended())
	{
		MenuCallback = UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateStatic(&UVisualEffectAutoFlowToolset_Patches::RegisterReviewMenus));
	}
}

void FVisualEffectAutoFlowModule::ShutdownModule()
{
	VisualEffectAutoFlowBatch::UnregisterWorker();
	if (MenuCallback.IsValid())
	{
		UToolMenus::UnRegisterStartupCallback(MenuCallback);
		UToolMenus::UnregisterOwner(UVisualEffectAutoFlowToolset_Patches::StaticClass());
	}
	FCoreDelegates::OnPreExit.RemoveAll(this);
	StopActiveJobs();
}

void FVisualEffectAutoFlowModule::StopActiveJobs()
{
	UVisualEffectAutoFlowToolset_Patches::StopComparison();
	UVisualEffectAutoFlowToolset_Patches::ClearReview();
	UVisualEffectAutoFlowToolset_Performance::StopCapture();
}

IMPLEMENT_MODULE(FVisualEffectAutoFlowModule, VisualEffectAutoFlow)
