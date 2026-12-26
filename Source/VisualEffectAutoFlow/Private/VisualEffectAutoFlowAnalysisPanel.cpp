#include "VisualEffectAutoFlowAnalysisPanel.h"

#include "AssetRegistry/AssetData.h"
#include "ContentBrowserModule.h"
#include "Dom/JsonObject.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "IContentBrowserSingleton.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "VisualEffectAutoFlowStatic.h"
#include "VisualEffectAutoFlowToolset_Audit.h"
#include "NiagaraSystem.h"
#include "PropertyCustomizationHelpers.h"
#include "Styling/CoreStyle.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

namespace VisualEffectAutoFlowAnalysisPanel
{
	using FEntry = TSharedPtr<FJsonObject>;
	using FArray = TArray<TSharedPtr<FJsonValue>>;

	static FString Label(const FEntry& Item, const TCHAR* Key)
	{
		FString Value;
		if (Item) { Item->TryGetStringField(Key, Value); }
		return Value;
	}

	static FEntry Child(const FEntry& Item, const TCHAR* Key)
	{
		const FEntry* Value = nullptr;
		return Item && Item->TryGetObjectField(Key, Value) ? *Value : FEntry();
	}

	static const FArray& Entries(const FEntry& Item, const TCHAR* Key)
	{
		static const FArray Empty;
		const FArray* Values = nullptr;
		return Item && Item->TryGetArrayField(Key, Values) ? *Values : Empty;
	}

	static FString Number(const FEntry& Item, const TCHAR* Key)
	{
		double Value;
		return Item && Item->HasTypedField<EJson::Number>(Key) && Item->TryGetNumberField(Key, Value)
			? FText::AsNumber(Value).ToString() : FString(TEXT("未知"));
	}

	static TSharedRef<STextBlock> TextLine(const FString& Value, bool bHeading = false)
	{
		auto Text = SNew(STextBlock).Text(FText::FromString(Value)).AutoWrapText(true)
			.WrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping);
		if (bHeading) { Text->SetFont(FCoreStyle::GetDefaultFontStyle(TEXT("Bold"), 10)); }
		return Text;
	}

	static TSharedRef<SWidget> Metrics(const FEntry& Analysis)
	{
		const auto Raw = Child(Analysis, TEXT("staticCounts"));
		const auto Expanded = Child(Analysis, TEXT("expandedCounts"));
		const auto Grid = SNew(SGridPanel).FillColumn(0, 0.48f).FillColumn(1, 0.23f).FillColumn(2, 0.29f);
		int32 Row = 0;
		auto Add = [&](const TCHAR* Title, const TCHAR* Key)
		{
			Grid->AddSlot(0, Row).Padding(3) [ TextLine(Title, !Key) ];
			Grid->AddSlot(1, Row).Padding(3) [ TextLine(Key ? Number(Raw, Key) : FString(TEXT("源码计数")), !Key) ];
			Grid->AddSlot(2, Row).Padding(3) [ TextLine(Key ? Number(Expanded, Key) : FString(TEXT("按循环展开")), !Key) ];
			++Row;
		};
		Add(TEXT("运算类型"), nullptr);
		Add(TEXT("算术与内建运算（ALU 估算）"), TEXT("alu"));
		Add(TEXT("特殊数学函数"), TEXT("specialMath"));
		Add(TEXT("除法"), TEXT("divides"));
		Add(TEXT("取模"), TEXT("modulo"));
		Add(TEXT("纹理采样"), TEXT("textureSamples"));
		Add(TEXT("读取（Load）"), TEXT("loads"));
		Add(TEXT("写入（Store）"), TEXT("stores"));
		Add(TEXT("数据接口调用"), TEXT("diCalls"));
		Add(TEXT("分支"), TEXT("branches"));
		return Grid;
	}

	static TSharedRef<SWidget> SourceDetail(const FEntry& Source)
	{
		const auto View = SNew(SScrollBox);
		auto Line = [&](const FString& Text, bool bHeading = false)
		{
			if (!Text.IsEmpty()) { View->AddSlot().Padding(0, bHeading ? 9 : 2, 0, 3) [ TextLine(Text, bHeading) ]; }
		};
		Line(Label(Source, TEXT("name")), true);
		Line(Label(Source, TEXT("note")));
		const auto Analysis = Child(Source, TEXT("analysis"));
		if (!Analysis || Label(Analysis, TEXT("status")) == TEXT("Unavailable"))
		{
			Line(TEXT("缺少可分析的 HLSL。若编译缓存未保留源码，可在编译完成后重新分析。"));
		}
		else
		{
			Line(FString::Printf(TEXT("%s 行    ·    %s 个循环    ·    最大嵌套 %s 层    ·    次数未知 %s 个"),
				*Number(Analysis, TEXT("lines")), *Number(Analysis, TEXT("loopCount")),
				*Number(Analysis, TEXT("maxLoopDepth")), *Number(Analysis, TEXT("unknownLoopCount"))));
			View->AddSlot().Padding(0, 6) [ Metrics(Analysis) ];
			Line(TEXT("各项可能重叠。循环展开仅估算源码工作量，无法据此推断机器指令数或 GPU 耗时。"));
		}
		for (const auto& Note : Entries(Analysis, TEXT("notes")))
		{
			if (Note->Type == EJson::String) { Line(Note->AsString()); }
		}
		for (const bool bLoop : {false, true})
		{
			const auto& Spots = Entries(Analysis, bLoop ? TEXT("loops") : TEXT("hotspots"));
			if (Spots.IsEmpty()) { continue; }
			Line(bLoop ? TEXT("循环范围与次数") : TEXT("潜在热点"), true);
			int32 Count = 0;
			for (const auto& Value : Spots)
			{
				if (++Count > 24) { Line(TEXT("其余条目请查看 JSON 报告。")); break; }
				const auto& Spot = Value->AsObject();
				const FString Site = TEXT("L") + Number(Spot, TEXT("line"));
				const FString Detail = bLoop
					? Site + TEXT("–") + Number(Spot, TEXT("endLine")) + TEXT("    循环次数 ") + Number(Spot, TEXT("iterations"))
					: Site + TEXT("    ") + Label(Spot, TEXT("kind")) + TEXT("    ") + Label(Spot, TEXT("symbol"));
				Line(Detail + TEXT("    ·    含外层循环 × ") + Number(Spot, TEXT("weight")));
				Line(Label(Spot, TEXT("source")));
			}
		}
		return View;
	}

	static TSharedRef<SWidget> AuditDetail(const FEntry& Audit)
	{
		const auto View = SNew(SScrollBox);
		const auto& Findings = Entries(Audit, TEXT("findings"));
		View->AddSlot().Padding(0, 8) [ TextLine(FString::Printf(TEXT("高 %s    ·    中 %s    ·    低 %s    ·    提示 %s"),
			*Number(Audit, TEXT("numHigh")), *Number(Audit, TEXT("numMedium")), *Number(Audit, TEXT("numLow")), *Number(Audit, TEXT("numInfo"))), true) ];
		if (Findings.IsEmpty())
		{
			View->AddSlot() [ TextLine(Audit ? TEXT("没有命中静态审计规则。") : TEXT("暂无规则审计结果。")) ];
		}
		for (const auto& Value : Findings)
		{
			const auto& Item = Value->AsObject();
			const FString Emitter = Label(Item, TEXT("emitterName"));
			FString Location = Emitter.IsEmpty() ? FString(TEXT("System")) : Emitter;
			int32 Renderer = -1;
			if (Item->TryGetNumberField(TEXT("rendererIndex"), Renderer) && Renderer >= 0)
			{
				Location += FString::Printf(TEXT(" / Renderer %d"), Renderer);
			}
			View->AddSlot().Padding(0, 10, 0, 4)
			[ TextLine(Label(Item, TEXT("ruleId")) + TEXT("    ·    ") + Label(Item, TEXT("severity")) + TEXT("    ·    ") + Location, true) ];
			View->AddSlot() [ TextLine(Label(Item, TEXT("message"))) ];
			const FString Suggestion = Label(Item, TEXT("suggestion"));
			if (!Suggestion.IsEmpty()) { View->AddSlot().Padding(0, 3) [ TextLine(TEXT("建议    ") + Suggestion) ]; }
		}
		return View;
	}

	class SAnalysisPanel final : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SAnalysisPanel) {}
		SLATE_END_ARGS()

		void Construct(const FArguments&)
		{
			ChildSlot.Padding(14)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
					[
						SNew(SObjectPropertyEntryBox).AllowedClass(UNiagaraSystem::StaticClass())
						.AllowCreate(false).DisplayThumbnail(false)
						.ObjectPath(this, &SAnalysisPanel::GetPath).OnObjectChanged(this, &SAnalysisPanel::Choose)
					]
					+ SHorizontalBox::Slot().AutoWidth().Padding(8, 0)
					[
						SNew(SButton).ContentPadding(FMargin(12, 5)).Text(FText::FromString(TEXT("静态分析")))
						.IsEnabled_Lambda([this] { return !SystemPath.IsEmpty() && !bRunning; })
						.OnClicked(this, &SAnalysisPanel::Run)
					]
					+ SHorizontalBox::Slot().AutoWidth()
					[
						SNew(SButton).ContentPadding(FMargin(12, 5)).Text(FText::FromString(TEXT("定位 JSON 报告")))
						.IsEnabled_Lambda([this] { return !ReportFile.IsEmpty(); }).OnClicked(this, &SAnalysisPanel::Locate)
					]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 10)
				[ SAssignNew(StatusText, STextBlock).AutoWrapText(true).WrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping) ]
				+ SVerticalBox::Slot().FillHeight(1)
				[
					SNew(SSplitter)
					+ SSplitter::Slot().Value(0.34f)
					[
						SAssignNew(List, SListView<FEntry>).ListItemsSource(&Rows).SelectionMode(ESelectionMode::Single)
						.ClearSelectionOnClick(false).OnGenerateRow(this, &SAnalysisPanel::MakeRow)
						.OnSelectionChanged(this, &SAnalysisPanel::Select)
					]
					+ SSplitter::Slot().Value(0.66f)
					[ SAssignNew(Details, SBox).Padding(12, 0, 0, 0) ]
				]
			];
			Choose(FAssetData());
			UseBrowserSelection();
		}

		void UseBrowserSelection()
		{
			TArray<FAssetData> Assets;
			FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser")).Get().GetSelectedAssets(Assets);
			if (Assets.Num() == 1 && Assets[0].AssetClassPath == UNiagaraSystem::StaticClass()->GetClassPathName())
			{
				Choose(Assets[0]);
			}
		}

	private:
		FString GetPath() const { return SystemPath; }
		void Choose(const FAssetData& Asset)
		{
			const FString Path = Asset.IsValid() ? Asset.GetSoftObjectPath().ToString() : FString();
			if (!Path.IsEmpty() && Path == SystemPath) { return; }
			SystemPath = Path;
			ClearResults();
		}

		void ClearResults()
		{
			ReportFile.Reset();
			List->ClearSelection();
			Rows.Reset();
			List->RequestListRefresh();
			StatusText->SetText(FText::FromString(TEXT("选择 Niagara System 后运行静态分析，无需生成候选或执行 A/B。")));
			Details->SetContent(TextLine(TEXT("分析结果包括项目规则命中项和可获取的 HLSL 源码估算。")));
		}

		FReply Run()
		{
			TGuardValue<bool> Guard(bRunning, true);
			ClearResults();
			const FString Requested = SystemPath;
			TStrongObjectPtr<UNiagaraSystem> Target(LoadObject<UNiagaraSystem>(nullptr, *Requested));
			FString Error;
			FEntry Report;
			if (Target.IsValid()) { Report = VisualEffectAutoFlowStatic::Run(Target.Get(), Error); }
			if (SystemPath != Requested) { return FReply::Handled(); }
			if (!Report)
			{
				StatusText->SetText(FText::FromString(Error.IsEmpty() ? TEXT("无法分析所选资产，请检查加载状态。") : Error));
				return FReply::Handled();
			}
			ReportFile = Label(Report, TEXT("reportFile"));
			FEntry Audit = Child(Report, TEXT("audit"));
			if (!Audit) { Audit = MakeShared<FJsonObject>(); }
			Rows.Add(Audit);
			for (const auto& Value : Entries(Report, TEXT("sources"))) { Rows.Add(Value->AsObject()); }
			StatusText->SetText(FText::FromString(FString::Printf(TEXT("编译状态 %s    ·    %d 份源码记录    ·    %s"),
				*Label(Report, TEXT("readiness")), Rows.Num() - 1,
				Rows.Num() > 1 ? TEXT("同一逻辑可能同时出现于模块和翻译结果中，请分开评估。") : TEXT("未取得可分析的源码，请检查编译状态。"))));
			List->RequestListRefresh();
			List->SetSelection(Rows[0]);
			List->ScrollToTop();
			return FReply::Handled();
		}

		FReply Locate()
		{
			if (IFileManager::Get().FileExists(*ReportFile)) { FPlatformProcess::ExploreFolder(*FPaths::ConvertRelativePathToFull(ReportFile)); }
			else { StatusText->SetText(FText::FromString(TEXT("报告文件已不存在，请重新分析。"))); }
			return FReply::Handled();
		}

		TSharedRef<ITableRow> MakeRow(FEntry Item, const TSharedRef<STableViewBase>& OwnerTable)
		{
			const bool bAudit = !Rows.IsEmpty() && Rows[0] == Item;
			FString Heading, Sub;
			if (bAudit)
			{
				Heading = TEXT("项目规则审计");
				Sub = FString::Printf(TEXT("%d 条规则    ·    %d 个发现"), UVisualEffectAutoFlowToolset_Audit::GetAuditRules().Num(), Entries(Item, TEXT("findings")).Num());
			}
			else
			{
				Heading = Label(Item, TEXT("name"));
				const FString Kind = Label(Item, TEXT("kind"));
				const FString State = Label(Child(Item, TEXT("analysis")), TEXT("status"));
				Sub = Kind + TEXT("    ·    ") + (State == TEXT("Complete") ? TEXT("已分析") : State == TEXT("Partial") ? TEXT("部分估算") : TEXT("暂无源码"));
			}
			return SNew(STableRow<FEntry>, OwnerTable).Padding(FMargin(8, 7))
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()
				[ SNew(STextBlock).Text(FText::FromString(Heading)).ToolTipText(FText::FromString(Heading))
					.Font(FCoreStyle::GetDefaultFontStyle(TEXT("Bold"), 10)).OverflowPolicy(ETextOverflowPolicy::Ellipsis) ]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 3, 0, 0)
				[ SNew(STextBlock).Text(FText::FromString(Sub)).ColorAndOpacity(FSlateColor::UseSubduedForeground()) ]
			];
		}

		void Select(FEntry Item, ESelectInfo::Type)
		{
			if (Item && !Rows.IsEmpty()) { Details->SetContent(Item == Rows[0] ? AuditDetail(Item) : SourceDetail(Item)); }
		}

		FString SystemPath, ReportFile;
		bool bRunning = false;
		TArray<FEntry> Rows;
		TSharedPtr<STextBlock> StatusText;
		TSharedPtr<SListView<FEntry>> List;
		TSharedPtr<SBox> Details;
	};

	void Open()
	{
		static TWeakPtr<SWindow> LastWindow;
		static TWeakPtr<SAnalysisPanel> LastPanel;
		if (const auto Existing = LastWindow.Pin())
		{
			if (const auto Panel = LastPanel.Pin()) { Panel->UseBrowserSelection(); }
			Existing->BringToFront(true);
			return;
		}
		const auto Panel = SNew(SAnalysisPanel);
		const auto Window = SNew(SWindow).Title(FText::FromString(TEXT("Visual Effect AutoFlow · 静态分析")))
			.ClientSize(FVector2D(1040, 690)).MinWidth(760).MinHeight(450) [ Panel ];
		LastWindow = Window;
		LastPanel = Panel;
		FSlateApplication::Get().AddWindow(Window);
	}
}
