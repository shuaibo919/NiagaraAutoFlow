#include "VisualEffectAutoFlowCascadeArtist.h"

#include "DesktopPlatformModule.h"
#include "Editor.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "IDesktopPlatform.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Particles/ParticleSystem.h"
#include "Styling/CoreStyle.h"
#include "VisualEffectAutoFlowCascade.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowToolset_Patches.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

namespace VisualEffectAutoFlowCascadeArtist
{
	struct FEntry
	{
		VisualEffectAutoFlowCascade::FReview Review;
		FDateTime Created;
	};
	using FItem = TSharedPtr<FEntry>;

	static FText Title()
	{
		return FText::FromString(TEXT("Visual Effect AutoFlow · Cascade 候选评审"));
	}

	static FReply Notice(const FString& Message)
	{
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Message), Title());
		return FReply::Handled();
	}

	static FString StatusLabel(const FString& Status)
	{
		if (Status == TEXT("Approved")) { return TEXT("已批准"); }
		if (Status == TEXT("Rejected")) { return TEXT("已拒绝"); }
		return TEXT("待评审");
	}

	static TSharedRef<STextBlock> Paragraph(const FString& Content)
	{
		return SNew(STextBlock).Text(FText::FromString(Content)).AutoWrapText(true)
			.WrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping);
	}

	static bool Idle()
	{
		return GEditor && !GEditor->PlayWorld && !UVisualEffectAutoFlowToolset_Patches::IsPreviewBusy()
			&& !UVisualEffectAutoFlowToolset_Patches::IsComparing();
	}

	static TSharedRef<SButton> Action(const TCHAR* Label, FOnClicked Handler)
	{
		return SNew(SButton).Text(FText::FromString(Label)).ContentPadding(FMargin(10, 4))
			.IsEnabled_Lambda([] { return Idle(); }).OnClicked(Handler);
	}

	static FReply Preview(FItem Item, bool bCandidate)
	{
		FString Error;
		return VisualEffectAutoFlowCascade::OpenPreview(Item->Review, bCandidate, Error) ? FReply::Handled() : Notice(Error);
	}

	static FReply Locate(FItem Item)
	{
		const FString& Path = Item->Review.PublishedAsset;
		if (GEditor && Path.StartsWith(TEXT("/Game/VisualEffectAutoFlow/Approved/")) && FPackageName::IsValidObjectPath(Path))
		{
			auto* Asset = LoadObject<UParticleSystem>(nullptr, *Path);
			if (Asset && Asset->GetPathName() == Path)
			{
				GEditor->SyncBrowserToObjects(TArray<UObject*>{Asset});
				return FReply::Handled();
			}
		}
		return Notice(TEXT("无法定位已批准的资产，请检查是否已移动或删除。\n") + Path);
	}

	class SCascadeBrowser final : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SCascadeBrowser) {}
		SLATE_END_ARGS()

		void Construct(const FArguments&)
		{
			ChildSlot.Padding(12)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 10)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
					[ Paragraph(TEXT("VFX Artist 验收    ·    退出 PIE 并结束其他评测后可预览或提交决定。批准后生成独立资产，原资产与引用保持不变。")) ]
					+ SHorizontalBox::Slot().AutoWidth()
					[ SNew(SButton).Text(FText::FromString(TEXT("选择 patch.json…"))).OnClicked(this, &SCascadeBrowser::ChoosePatch) ]
					+ SHorizontalBox::Slot().AutoWidth().Padding(8, 0)
					[ SNew(SButton).Text(FText::FromString(TEXT("刷新列表"))).OnClicked(this, &SCascadeBrowser::Reload) ]
				]
				+ SVerticalBox::Slot().FillHeight(1)
				[
					SNew(SSplitter)
					+ SSplitter::Slot().Value(0.32f)
					[
						SAssignNew(List, SListView<FItem>)
						.ListItemsSource(&Items).SelectionMode(ESelectionMode::Single).ClearSelectionOnClick(false)
						.OnGenerateRow(this, &SCascadeBrowser::Row).OnSelectionChanged(this, &SCascadeBrowser::Select)
					]
					+ SSplitter::Slot().Value(0.68f)
					[ SAssignNew(Details, SBox).Padding(10, 0, 0, 0) ]
				]
			];
			Reload();
		}

		FReply Reload()
		{
			const auto Selected = List->GetSelectedItems();
			const FString Id = Selected.IsEmpty() ? FString() : Selected[0]->Review.Id;
			List->ClearSelection();
			Items.Reset();
			const FString Root = VisualEffectAutoFlowReports::ReportRoot() / TEXT("Reviews");
			TArray<FString> Folders;
			IFileManager::Get().FindFiles(Folders, *(Root / TEXT("*")), false, true);
			FItem Focus;
			for (const FString& Folder : Folders)
			{
				const FString File = Root / Folder / TEXT("patch.json");
				// Niagara candidates share this directory and have their own index.
				if (IFileManager::Get().FileExists(*(Root / Folder / TEXT("index.json")))) { continue; }
				const FItem Item = MakeShared<FEntry>();
				FString Error;
				if (!VisualEffectAutoFlowCascade::LoadReview(File, Item->Review, Error)) { continue; }
				Item->Created = IFileManager::Get().GetTimeStamp(*File);
				Items.Add(Item);
				if (Item->Review.Id == Id) { Focus = Item; }
			}
			Items.Sort([](const FItem& A, const FItem& B)
			{
				const bool bAPending = A->Review.Status == TEXT("Pending");
				const bool bBPending = B->Review.Status == TEXT("Pending");
				return bAPending != bBPending ? bAPending : A->Created > B->Created;
			});
			List->RequestListRefresh();
			if (Items.IsEmpty())
			{
				Details->SetContent(Paragraph(TEXT("暂无可读取的 Cascade 候选。用 generate 或 run 生成候选后刷新列表。\n") + Root));
			}
			else
			{
				if (!Focus) { Focus = Items[0]; }
				List->SetSelection(Focus);
				List->RequestScrollIntoView(Focus);
			}
			return FReply::Handled();
		}

	private:
		FReply ChoosePatch()
		{
			auto* Desktop = FDesktopPlatformModule::Get();
			TArray<FString> Files;
			if (!Desktop || !Desktop->OpenFileDialog(nullptr, TEXT("Review Cascade candidate"),
				VisualEffectAutoFlowReports::ReportRoot() / TEXT("Reviews"), FString(),
				TEXT("Cascade patch (patch.json)|*.json"), EFileDialogFlags::None, Files) || Files.IsEmpty())
			{
				return FReply::Handled();
			}
			VisualEffectAutoFlowCascade::FReview Review;
			FString Error;
			if (!VisualEffectAutoFlowCascade::LoadReview(Files[0], Review, Error)) { return Notice(Error); }
			Reload();
			for (const auto& Item : Items)
			{
				if (Item->Review.Id == Review.Id && Item->Review.Fingerprint == Review.Fingerprint)
				{
					List->SetSelection(Item);
					List->RequestScrollIntoView(Item);
					return FReply::Handled();
				}
			}
			return Notice(TEXT("未找到匹配的评审记录，请检查评审目录和补丁。"));
		}

		TSharedRef<ITableRow> Row(FItem Item, const TSharedRef<STableViewBase>& OwnerTable)
		{
			const auto& Review = Item->Review;
			return SNew(STableRow<FItem>, OwnerTable).Padding(FMargin(8, 6))
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle(TEXT("Bold"), 10))
					.Text(FText::FromString(FPackageName::ObjectPathToObjectName(Review.System)))
					.ToolTipText(FText::FromString(Review.System)).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
				[ SNew(STextBlock).Text(FText::FromString(Review.Proposal)).OverflowPolicy(ETextOverflowPolicy::Ellipsis) ]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(STextBlock).Text(FText::FromString(StatusLabel(Review.Status) + TEXT("    ·    ")
						+ Item->Created.ToString(TEXT("%Y-%m-%d %H:%M UTC")))).ColorAndOpacity(FSlateColor::UseSubduedForeground())
				]
			];
		}

		void Select(FItem Item, ESelectInfo::Type)
		{
			if (!Item) { return; }
			const auto& Review = Item->Review;
			const auto Body = SNew(SScrollBox);
			Details->SetContent(Body);
			auto Add = [&Body](const FString& Heading, const FString& Text)
			{
				Body->AddSlot().Padding(0, 6, 0, 2)
				[ SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle(TEXT("Bold"), 10)).Text(FText::FromString(Heading)) ];
				Body->AddSlot().Padding(0, 0, 0, 6) [ Paragraph(Text) ];
			};
			Add(StatusLabel(Review.Status) + TEXT("    ·    ") + Review.Proposal, Review.System + TEXT("\n") + Review.Id);
			Body->AddSlot().Padding(0, 4)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth()
				[ Action(TEXT("预览原版 A"), FOnClicked::CreateStatic(&Preview, Item, false)) ]
				+ SHorizontalBox::Slot().AutoWidth().Padding(8, 0)
				[ Action(TEXT("预览候选 B"), FOnClicked::CreateStatic(&Preview, Item, true)) ]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SButton).Text(FText::FromString(TEXT("评审目录"))).ContentPadding(FMargin(10, 4))
					.OnClicked_Lambda([Item]()
					{
						FPlatformProcess::ExploreFolder(*FPaths::GetPath(Item->Review.PatchFile));
						return FReply::Handled();
					})
				]
			];
			Add(TEXT("验收要点"), Review.Check + TEXT("\n预览使用临时副本。随机生成、运动和材质可能造成逐帧差异，请对照整体密度、节奏与 LOD 切换。"));
			Add(TEXT("优化依据"), Review.Reason);
			Add(TEXT("修改步骤"), Review.Operations);
			Add(TEXT("A/B 实测    ·    仅 CPU 模拟，未覆盖 GPU 渲染"), Review.Measurement.IsEmpty() ? FString(TEXT("暂无实测数据")) : Review.Measurement);
			if (Review.Status == TEXT("Pending"))
			{
				const FString Key = Review.Id + Review.Fingerprint;
				Body->AddSlot().Padding(0, 8)
				[
					SNew(SBox).MinDesiredHeight(60)
					[
						SNew(SMultiLineEditableTextBox).HintText(FText::FromString(TEXT("评审意见（可选）")))
						.AutoWrapText(true).Text(Drafts.FindRef(Key))
						.OnTextChanged(this, &SCascadeBrowser::EditNote, Key)
					]
				];
				Body->AddSlot().Padding(0, 4)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth()
					[ Action(TEXT("批准并发布独立资产…"), FOnClicked::CreateSP(this, &SCascadeBrowser::Commit, Item, true)) ]
					+ SHorizontalBox::Slot().AutoWidth().Padding(8, 0)
					[ Action(TEXT("拒绝…"), FOnClicked::CreateSP(this, &SCascadeBrowser::Commit, Item, false)) ]
				];
			}
			else
			{
				Add(TEXT("评审人    ·    ") + Review.Artist, Review.Note.IsEmpty() ? FString(TEXT("未填写意见")) : Review.Note);
				if (Review.Status == TEXT("Approved"))
				{
					Add(TEXT("已发布的独立资产"), Review.PublishedAsset);
					Body->AddSlot().HAlign(HAlign_Left)
					[ Action(TEXT("在内容浏览器中定位"), FOnClicked::CreateStatic(&Locate, Item)) ];
				}
			}
		}

		void EditNote(const FText& Text, FString Key) { Drafts.Add(Key, Text); }

		FReply Commit(FItem Item, bool bApprove)
		{
			const auto& Review = Item->Review;
			const FString Prompt = Review.System + TEXT("\n") + Review.Proposal + TEXT("\n") + Review.Id
				+ (bApprove ? TEXT("\n\n确认已验收表现，批准并保存独立资产？\n仅发布上述补丁，不包含预览中的手动修改。原资产与引用保持不变。")
					: TEXT("\n\n确认拒绝此候选？将保留评审记录，不发布资产。"));
			if (FMessageDialog::Open(EAppMsgType::YesNo, EAppReturnType::No, FText::FromString(Prompt), Title()) != EAppReturnType::Yes)
			{
				return FReply::Handled();
			}
			const FString Key = Review.Id + Review.Fingerprint;
			FString Published, Error;
			if (!VisualEffectAutoFlowCascade::Decide(Review, bApprove, Drafts.FindRef(Key).ToString(), Published, Error))
			{
				return Notice(Error);
			}
			Drafts.Remove(Key);
			Reload();
			return bApprove ? Notice(TEXT("已发布独立资产。\n") + Published) : FReply::Handled();
		}

		TArray<FItem> Items;
		TSharedPtr<SListView<FItem>> List;
		TSharedPtr<SBox> Details;
		TMap<FString, FText> Drafts;
	};

	void Open()
	{
		static TWeakPtr<SWindow> LastWindow;
		static TWeakPtr<SCascadeBrowser> LastBrowser;
		if (const auto Existing = LastWindow.Pin())
		{
			if (const auto Browser = LastBrowser.Pin()) { Browser->Reload(); }
			Existing->BringToFront(true);
			return;
		}
		const auto Browser = SNew(SCascadeBrowser);
		const auto Window = SNew(SWindow).Title(Title()).ClientSize(FVector2D(1000, 650)).MinWidth(760).MinHeight(400) [ Browser ];
		LastBrowser = Browser;
		LastWindow = Window;
		FSlateApplication::Get().AddWindow(Window);
	}
}
