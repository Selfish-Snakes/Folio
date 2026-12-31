#include "FolioHostTestSource.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/World.h"
#include "FolioDocumentHost.h"
#include "FolioMarkerDocument.h"
#include "FolioModule.h"
#include "FolioWidget.h"
#include "FolioWorldDocument.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopedCVar.h"
#include "SFolioCanvas.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"

#include <type_traits>

namespace Folio::BindingTests
{
	namespace
	{
		const FString Model = TEXT("hud");

		FString TestDocument(const TCHAR* File)
		{
			FString Path = FFolioModule::Get().GetPluginRoot() / TEXT("Source/FolioTests/Private") / File;
			FPaths::MakePathRelativeTo(Path, *(FFolioModule::Get().GetContentRoot() / TEXT("")));
			return Path;
		}

		FString ScoreDocument() { return TestDocument(TEXT("Score.rml")); }

		int32 Width(FFolioDocumentHost* Host)
		{
			if (!Host)
			{
				return -1;
			}
			Host->SetSize(FIntPoint(500, 300));
			Host->TickDataModels();
			Host->Update(1.f / 60.f, 1.f, 1.f);
			const TOptional<FVector2D> Size = Host->GetElementSize(TEXT("amount"));
			return Size.IsSet() ? FMath::RoundToInt32(Size.GetValue().X) : -1;
		}

		struct FScreen
		{
			TStrongObjectPtr<UFolioWidget> View{NewObject<UFolioWidget>()};
			TSharedPtr<SWidget> Slate;

			void Mount(const FString& Path = ScoreDocument())
			{
				View->SetUpdateThread(EFolioUpdateThread::GameThread);
				View->LoadDocument(Path);
				Rebuild();
			}

			void Rebuild() { Slate = View->TakeWidget(); }

			void Release()
			{
				View->ReleaseSlateResources(true);
				Slate.Reset();
			}

			FFolioDocumentHost* Host() const
			{
				const auto Canvas = View->GetCanvas();
				return Canvas ? &Canvas->GetHost() : nullptr;
			}

			void Pointer(const bool bDown) const
			{
				if (const auto Canvas = View->GetCanvas())
				{
					const FGeometry Geometry = FGeometry::MakeRoot(FVector2D(500, 300), FSlateLayoutTransform());
					const FVector2D At(100, 120);
					TSet<FKey> Buttons;
					if (bDown)
					{
						Buttons.Add(EKeys::LeftMouseButton);
					}
					const FPointerEvent Event(0, 0, At, At, Buttons, EKeys::LeftMouseButton, 0.f, FModifierKeysState());
					if (bDown)
					{
						Canvas->OnMouseButtonDown(Geometry, Event);
					}
					else
					{
						Canvas->OnMouseButtonUp(Geometry, Event);
					}
				}
			}

			~FScreen() { Release(); }
		};

		template<typename TDocument>
		struct TComponentSurface
		{
			UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
			TStrongObjectPtr<TDocument> View{NewObject<TDocument>(World)};

			void Mount(const FString& Path = ScoreDocument()) const
			{
				View->LoadDocument(Path);
				Rebuild();
			}

			void Rebuild() const { View->RegisterComponentWithWorld(World); }
			void Release() const { View->UnregisterComponent(); }

			~TComponentSurface()
			{
				Release();
				World->DestroyWorld(false);
			}
		};

		struct FWorldPanel : TComponentSurface<UFolioWorldDocument>
		{
			FFolioDocumentHost* Host() const { return View->GetHost(); }

			void Pointer(const bool bDown) const
			{
				if (bDown)
				{
					View->MovePointer(FVector2D(0.2, 0.4));
					View->PressPointer(EKeys::LeftMouseButton);
				}
				else
				{
					View->ReleasePointer(EKeys::LeftMouseButton);
				}
			}
		};

		struct FMarker : TComponentSurface<UFolioMarkerDocument>
		{
			// The placement only exposes a host with a live camera. The public host list also covers off-screen markers.
			const TArray<FFolioDocumentHost*> Previous = FFolioDocumentHost::GetLiveHosts();

			FFolioDocumentHost* Host() const
			{
				for (FFolioDocumentHost* Candidate : FFolioDocumentHost::GetLiveHosts())
				{
					if (!Previous.Contains(Candidate))
					{
						return Candidate;
					}
				}
				return nullptr;
			}
		};

		template<typename TSurface>
		void Click(TSurface& Surface)
		{
			Surface.Pointer(true);
			Surface.Pointer(false);
		}

		template<typename TSurface>
		bool CheckReplacement(FAutomationTestBase& Test)
		{
			const TStrongObjectPtr A(NewObject<UFolioHostTestSource>());
			const TStrongObjectPtr B(NewObject<UFolioHostTestSource>());
			A->SetScore(41);
			B->SetScore(82);
			TSurface Surface;
			if (!Test.TestTrue(TEXT("[Setup] The surface accepts A without polling"), Surface.View->BindViewModel(Model, A.Get(), false)))
			{
				return false;
			}
			Surface.Mount();
			if (!Test.TestEqual(TEXT("[Setup] The document displays A's score in pixels"), Width(Surface.Host()), 41))
			{
				return false;
			}

			A->SetScore(47);
			Test.TestEqual(TEXT("[Control] A updates by notification"), Width(Surface.Host()), 47);
			Test.TestTrue(TEXT("[Replace] The mounted surface accepts B"), Surface.View->BindViewModel(Model, B.Get(), false));
			Test.TestEqual(TEXT("[Replace] B is visible before a click"), Width(Surface.Host()), 82);
			B->SetScore(93);
			Test.TestEqual(TEXT("[Notify] B updates the bar"), Width(Surface.Host()), 93);
			A->SetScore(55);
			Test.TestEqual(TEXT("[Detach] A can no longer change the bar"), Width(Surface.Host()), 93);
			if constexpr (!std::is_same_v<TSurface, FMarker>)
			{
				Click(Surface);
				Test.TestEqual(TEXT("[Click] A receives no commands"), A->Clicks, 0);
				Test.TestEqual(TEXT("[Click] B receives one command"), B->Clicks, 1);
			}
			return true;
		}

		template<typename TSurface>
		bool CheckIdentity(FAutomationTestBase& Test)
		{
			const TStrongObjectPtr A(NewObject<UFolioHostTestSource>());
			const TStrongObjectPtr B(NewObject<UFolioHostTestSource>());
			TSurface Surface;
			auto& View = *Surface.View;
			A->SetScore(41);
			if (!Test.TestTrue(TEXT("[Setup] The surface accepts A"), View.BindViewModel(Model, A.Get(), false)))
			{
				return false;
			}
			Surface.Mount();
			if (!Test.TestEqual(TEXT("[Setup] Score is visible"), Width(Surface.Host()), 41))
			{
				return false;
			}

			const uint64 Generation = Surface.Host()->GetInputGeneration();
			const int32 Before = A->TotalSubscriptions;
			Test.TestTrue(TEXT("[Repeat] A second assignment succeeds"), View.BindViewModel(Model, A.Get(), false));
			Test.TestEqual(TEXT("[Repeat] One listener remains"), A->ListenerCount(), 1);
			Test.TestEqual(TEXT("[Repeat] No listener was replaced"), A->TotalSubscriptions, Before);
			Test.TestFalse(TEXT("[Case] HUD cannot alias hud"), View.BindViewModel(TEXT("HUD"), B.Get(), false));
			Test.TestFalse(TEXT("[Case] HUD cannot clear hud"), View.UnbindViewModel(TEXT("HUD")));
			Test.TestEqual(TEXT("[Case] B has no listener"), B->ListenerCount(), 0);
			Test.TestEqual(TEXT("[Case] A remains visible"), Width(Surface.Host()), 41);
			Test.TestTrue(TEXT("[Repeat] The original input generation survived both attempts"),
				Surface.Host() && Surface.Host()->GetInputGeneration() == Generation);
			if constexpr (!std::is_same_v<TSurface, FMarker>)
			{
				Click(Surface);
				Test.TestEqual(TEXT("[Repeat] Only A receives the command once"), A->Clicks, 1);
				Test.TestEqual(TEXT("[Case] B receives no command"), B->Clicks, 0);
			}

			const TStrongObjectPtr Plain(NewObject<UFolioPolledTestSource>());
			Plain->Score = 23;
			if (!Test.TestTrue(TEXT("[Setup] Bind the plain object"), View.BindViewModel(Model, Plain.Get(), false)))
			{
				return false;
			}
			Test.TestEqual(TEXT("[Options] The initial value is seeded"), Width(Surface.Host()), 23);
			Plain->Score = 61;
			Test.TestEqual(TEXT("[Options] Silent change stays hidden with polling off"), Width(Surface.Host()), 23);
			Test.TestTrue(TEXT("[Options] Same object with polling enabled"), View.BindViewModel(Model, Plain.Get(), true));
			Test.TestEqual(TEXT("[Options] The new binding seeds the current value"), Width(Surface.Host()), 61);
			Plain->Score = 79;
			Test.TestEqual(TEXT("[Options] The new polling setting is effective"), Width(Surface.Host()), 79);
			return true;
		}

		template<typename TSurface>
		bool CheckInterruptedInput(FAutomationTestBase& Test)
		{
			const TStrongObjectPtr A(NewObject<UFolioHostTestSource>());
			const TStrongObjectPtr B(NewObject<UFolioHostTestSource>());
			A->SetScore(41);
			B->SetScore(82);
			TSurface Surface;
			auto& View = *Surface.View;
			if (!Test.TestTrue(TEXT("[Setup] The first source binds"), View.BindViewModel(Model, A.Get(), false)))
			{
				return false;
			}
			Surface.Mount();
			if (!Test.TestEqual(TEXT("[Setup] A is visible"), Width(Surface.Host()), 41))
			{
				return false;
			}

			Surface.Pointer(true);
			Test.TestTrue(TEXT("[Replace] Switch to B during press"), View.BindViewModel(Model, B.Get(), false));
			Test.TestEqual(TEXT("[Replace] B is visible on release"), Width(Surface.Host()), 82);
			Surface.Pointer(false);
			Test.TestEqual(TEXT("[Replace] A gets no click"), A->Clicks, 0);
			Test.TestEqual(TEXT("[Replace] B does not inherit A's press"), B->Clicks, 0);

			View.BindViewModel(Model, A.Get(), false);
			Test.TestEqual(TEXT("[Reassign] A is current again"), Width(Surface.Host()), 41);
			Surface.Pointer(true);
			View.BindViewModel(Model, B.Get(), false);
			View.BindViewModel(Model, A.Get(), false);
			Test.TestEqual(TEXT("[Reassign] A is visible before release"), Width(Surface.Host()), 41);
			Surface.Pointer(false);
			Test.TestEqual(TEXT("[Reassign] Returning to A does not revive its press"), A->Clicks, 0);

			View.BindViewModel(Model, B.Get(), false);
			Test.TestEqual(TEXT("[Cover] B is current before cover"), Width(Surface.Host()), 82);

			Surface.Pointer(true);
			View.SetViewModelsActive(false);
			View.SetViewModelsActive(true);
			Surface.Pointer(false);
			Test.TestEqual(TEXT("[Restore] Restoring does not complete an old press"), B->Clicks, 0);
			View.SetViewModelsActive(false);
			Click(Surface);
			Test.TestEqual(TEXT("[Cover] No command passes while covered"), B->Clicks, 0);
			View.SetViewModelsActive(true);
			Test.TestEqual(TEXT("[Restore] B remains assigned"), Width(Surface.Host()), 82);
			Click(Surface);
			Test.TestEqual(TEXT("[Fresh] A gets no command"), A->Clicks, 0);
			Test.TestEqual(TEXT("[Fresh] A complete new gesture reaches B once"), B->Clicks, 1);
			return true;
		}

		template<typename TSurface>
		bool CheckOwnership(FAutomationTestBase& Test)
		{
			TSurface Surface;
			auto& View = *Surface.View;
			const FString Other = TEXT("second");
			const TWeakObjectPtr<UFolioHostTestSource> First = NewObject<UFolioHostTestSource>();
			const TWeakObjectPtr<UFolioHostTestSource> Second = NewObject<UFolioHostTestSource>();
			First->SetScore(41);
			Second->SetScore(82);
			if (!Test.TestTrue(TEXT("[Setup] The first name accepts the source"), View.BindViewModel(Model, First.Get(), false))
				|| !Test.TestTrue(TEXT("[Setup] The same source can have another name"), View.BindViewModel(Other, First.Get(), false)))
			{
				return false;
			}
			Surface.Mount();
			if (!Test.TestEqual(TEXT("[Setup] Each name has one listener"), First->ListenerCount(), 2)
				|| !Test.TestTrue(TEXT("[Setup] Replace only the first name"), View.BindViewModel(Model, Second.Get(), false)))
			{
				return false;
			}
			Test.TestEqual(TEXT("[Shared] The other name keeps one listener"), First->ListenerCount(), 1);
			Test.TestEqual(TEXT("[Shared] The replacement has one listener"), Second->ListenerCount(), 1);
			Surface.Release();
			Test.TestEqual(TEXT("[Release] First source is detached"), First->ListenerCount(), 0);
			Test.TestEqual(TEXT("[Release] Second source is detached"), Second->ListenerCount(), 0);
			CollectGarbage(RF_NoFlags, true);
			if (!Test.TestTrue(TEXT("[Released] The shared source is retained"), First.IsValid())
				|| !Test.TestTrue(TEXT("[Released] The active replacement is retained"), Second.IsValid()))
			{
				return false;
			}

			Second->SetScore(93);
			Surface.Rebuild();
			Test.TestEqual(TEXT("[Rebuild] Seed from the live source"), Width(Surface.Host()), 93);
			Test.TestEqual(TEXT("[Rebuild] The other name still listens once"), First->ListenerCount(), 1);
			Test.TestEqual(TEXT("[Rebuild] The new name still listens once"), Second->ListenerCount(), 1);
			if constexpr (!std::is_same_v<TSurface, FMarker>)
			{
				Click(Surface);
				Test.TestEqual(TEXT("[Rebuild] Exactly one click reaches the new source"), Second->Clicks, 1);
			}
			Test.TestTrue(TEXT("[Unbind] Clear the other name"), View.UnbindViewModel(Other));
			Test.TestFalse(TEXT("[Unbind] Cannot remove a name twice"), View.UnbindViewModel(Other));
			Test.TestEqual(TEXT("[Unbind] The other source no longer listens"), First->ListenerCount(), 0);
			Test.TestEqual(TEXT("[Unbind] Removing an unrelated name leaves the bar live"), Width(Surface.Host()), 93);
			CollectGarbage(RF_NoFlags, true);
			Test.TestFalse(TEXT("[Unbind] The former shared object can be collected"), First.IsValid());
			if (!Test.TestTrue(TEXT("[Unbind] The active source remains alive"), Second.IsValid()))
			{
				return false;
			}
			Test.TestTrue(TEXT("[Unbind] Remove the active name"), View.UnbindViewModel(Model));
			Test.TestFalse(TEXT("[Unbind] The active name is already removed"), View.UnbindViewModel(Model));
			if constexpr (!std::is_same_v<TSurface, FMarker>)
			{
				Click(Surface);
				Test.TestEqual(TEXT("[Unbind] A cleared name receives no more clicks"), Second->Clicks, 1);
			}
			Test.TestEqual(TEXT("[Unbind] The active listener is gone"), Second->ListenerCount(), 0);
			Test.TestTrue(TEXT("[Reuse] Bind the same name again"), View.BindViewModel(Model, Second.Get(), false));
			Test.TestEqual(TEXT("[Reuse] The document is restored"), Width(Surface.Host()), 93);
			View.UnbindAllViewModels();
			View.UnbindAllViewModels();
			Test.TestEqual(TEXT("[Clear] No listeners survive"), Second->ListenerCount(), 0);
			CollectGarbage(RF_NoFlags, true);
			Test.TestFalse(TEXT("[Clear] The host retains no released object"), Second.IsValid());
			return true;
		}

		struct FSample
		{
			const FString Name = TEXT("score_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
			const FString Json = FFolioModule::Get().GetUiRoot() / TEXT("mock") / (Name + TEXT(".json"));
			const FString File = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / TEXT("Saved/Automation/Folio") / (Name + TEXT(".rml")));
			FString Relative;
			bool bWroteSample = false;
			bool bWroteFile = false;

			bool Create()
			{
				FString Markup;
				if (!FFileHelper::LoadFileToString(Markup, *(FFolioModule::Get().GetContentRoot() / ScoreDocument())))
				{
					return false;
				}
				Markup.ReplaceInline(TEXT("data-model=\"hud\""), *FString::Printf(TEXT("data-model=\"%s\""), *Name));
				Relative = File;
				if (!FPaths::MakePathRelativeTo(Relative, *(FFolioModule::Get().GetContentRoot() / TEXT(""))))
				{
					return false;
				}

				IFileManager& Files = IFileManager::Get();
				bWroteFile = FFileHelper::SaveStringToFile(Markup, *File, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
					&Files, FILEWRITE_NoReplaceExisting);
				bWroteSample = bWroteFile && FFileHelper::SaveStringToFile(TEXT("{\"Score\":17}"), *Json,
					FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &Files, FILEWRITE_NoReplaceExisting);
				return bWroteSample;
			}

			~FSample()
			{
				if (bWroteSample)
				{
					IFileManager::Get().Delete(*Json);
				}
				if (bWroteFile)
				{
					IFileManager::Get().Delete(*File);
				}
			}
		};

		template<typename TSurface>
		bool CheckFailure(FAutomationTestBase& Test, const FSample& Sample)
		{
			const TStrongObjectPtr A(NewObject<UFolioHostTestSource>());
			const TStrongObjectPtr B(NewObject<UFolioHostTestSource>());
			A->SetScore(41);
			B->SetScore(82);
			TSurface Surface;
			auto& View = *Surface.View;
			const FString& Name = Sample.Name;
			const FString Other = TEXT("second");
			if (!Test.TestTrue(TEXT("[Setup] Bind A"), View.BindViewModel(Name, A.Get(), false))
				|| !Test.TestTrue(TEXT("[Setup] Bind an independent source"), View.BindViewModel(Other, B.Get(), false)))
			{
				return false;
			}
			Surface.Mount(Sample.Relative);
			if (!Test.TestEqual(TEXT("[Setup] Real data takes precedence over the sample"), Width(Surface.Host()), 41))
			{
				return false;
			}

			Test.TestFalse(TEXT("[Reject] A null replacement is invalid"), View.BindViewModel(Name, nullptr, false));
			Test.TestTrue(TEXT("[Reject] Error exposed on the affected name"), View.HasViewModelError(Name));
			Test.TestFalse(TEXT("[Reject] No failure for the unrelated name"), View.HasViewModelError(Other));
			Test.TestEqual(TEXT("[Reject] No listener on the previous source"), A->ListenerCount(), 0);
			Test.TestEqual(TEXT("[Reject] Independent source remains bound"), B->ListenerCount(), 1);
			Test.TestEqual(TEXT("[Reject] No document bar can show A or the sample"), Width(Surface.Host()), -1);
			if constexpr (std::is_same_v<TSurface, FWorldPanel>)
			{
				View.FocusDocument();
				Test.TestFalse(TEXT("[Reject] A missing world document cannot take focus"), View.IsFocused());
			}
			if constexpr (!std::is_same_v<TSurface, FMarker>)
			{
				Click(Surface);
				Test.TestEqual(TEXT("[Reject] No stale command reaches A"), A->Clicks, 0);
			}
			Surface.Release();
			Surface.Rebuild();
			Test.TestTrue(TEXT("[Rebuild] The error survives temporary detachment"), View.HasViewModelError(Name));
			Test.TestEqual(TEXT("[Rebuild] The sample cannot appear on rebuild"), Width(Surface.Host()), -1);
			Test.TestEqual(TEXT("[Rebuild] The independent name returns"), B->ListenerCount(), 1);

			if (!Test.TestTrue(TEXT("[Recovery] A valid source restores the document"), View.BindViewModel(Name, B.Get(), false)))
			{
				return false;
			}
			Test.TestFalse(TEXT("[Recovery] The error clears"), View.HasViewModelError(Name));
			Test.TestEqual(TEXT("[Recovery] B replaces the blocked name"), Width(Surface.Host()), 82);
			if constexpr (!std::is_same_v<TSurface, FMarker>)
			{
				Click(Surface);
				Test.TestEqual(TEXT("[Recovery] B receives exactly one action"), B->Clicks, 1);
			}
			if constexpr (std::is_same_v<TSurface, FWorldPanel>)
			{
				View.FocusDocument();
				Test.TestTrue(TEXT("[Recovery] The restored world document can take focus"), View.IsFocused());
			}

			View.UnbindAllViewModels();
			if constexpr (std::is_same_v<TSurface, FWorldPanel>)
			{
				Test.TestFalse(TEXT("[Clear] Removing a focused document releases focus"), View.IsFocused());
				View.FocusDocument();
				Test.TestFalse(TEXT("[Clear] An empty panel cannot recapture focus"), View.IsFocused());
			}
			Surface.Release();
			Surface.Rebuild();
			Test.TestEqual(TEXT("[Pool] Explicitly cleared names stay free of sample values"), Width(Surface.Host()), -1);
			return true;
		}
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioControlledBinding, "Folio.Host.UnregisteredControlledBindingStaysRestrictedOnRebuild",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioControlledBinding::RunTest(const FString&)
{
	using namespace Folio::BindingTests;
	const TStrongObjectPtr Source(NewObject<UFolioHostTestSource>());
	Source->SetScore(41);
	FScreen Screen;
	Screen.View->BindViewModel(Model, Source.Get(), false, false);
	Screen.Mount();
	if (!TestEqual(TEXT("[Setup] The plain model renders"), Width(Screen.Host()), 41))
	{
		return false;
	}
	Click(Screen);
	TestEqual(TEXT("[Plain] Automatic command discovery works"), Source->Clicks, 1);
	Screen.View->BindViewModel(Model, Source.Get(), false, true);
	TestEqual(TEXT("[Restricted] Switching mode keeps read access"), Width(Screen.Host()), 41);
	Click(Screen);
	TestEqual(TEXT("[Restricted] No command permission by default"), Source->Clicks, 1);
	Screen.Release();
	Screen.Rebuild();
	Source->SetScore(82);
	TestEqual(TEXT("[Rebuild] Notification is still live"), Width(Screen.Host()), 82);
	Click(Screen);
	TestEqual(TEXT("[Rebuild] No fallback to plain command discovery"), Source->Clicks, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioInheritedDisplay, "Folio.Host.InheritedDisplayNeverInvokesGetter",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioInheritedDisplay::RunTest(const FString&)
{
	using namespace Folio::BindingTests;
	const TStrongObjectPtr Source(NewObject<UFolioGetterTestSource>());
	Source->SetScore(41);
	FScreen Screen;
	AddExpectedMessage(TEXT("cannot expose GetScore to markup"), ELogVerbosity::Warning,
		EAutomationExpectedMessageFlags::Contains, -1);
	if (!TestTrue(TEXT("[Setup] The notifying source binds without polling"), Screen.View->BindViewModel(Model, Source.Get(), false)))
	{
		return false;
	}
	Screen.Mount();
	TestEqual(TEXT("[Initial] The inherited property sets the width"), Width(Screen.Host()), 41);
	Source->SetScore(82);
	TestEqual(TEXT("[Change] Notification updates the width"), Width(Screen.Host()), 82);
	TestEqual(TEXT("[Display] The callable getter was never invoked"), Source->GetterCalls, 0);
	TestEqual(TEXT("[Control] A direct call still reads the score"), Source->GetScore(), 82);
	TestEqual(TEXT("[Control] The counter records the direct call"), Source->GetterCalls, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioScreenReplacement, "Folio.Host.ScreenReplacementShowsAndInvokesTheNewSource",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioScreenReplacement::RunTest(const FString&)
{
	return Folio::BindingTests::CheckReplacement<Folio::BindingTests::FScreen>(*this);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioWorldReplacement, "Folio.Host.WorldUVReplacementShowsAndInvokesTheNewSource",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioWorldReplacement::RunTest(const FString&)
{
	return Folio::BindingTests::CheckReplacement<Folio::BindingTests::FWorldPanel>(*this);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioMarkerReplacement, "Folio.Host.MarkerReplacementShowsTheNewSource",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioMarkerReplacement::RunTest(const FString&)
{
	return Folio::BindingTests::CheckReplacement<Folio::BindingTests::FMarker>(*this);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioHostIdentity, "Folio.Host.IdentityHonoursOptionsAndRejectsCaseAliases",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioHostIdentity::RunTest(const FString&)
{
	using namespace Folio::BindingTests;
	PushContext(TEXT("Screen"));
	const bool bScreen = CheckIdentity<FScreen>(*this);
	PopContext();
	PushContext(TEXT("World"));
	const bool bWorld = CheckIdentity<FWorldPanel>(*this);
	PopContext();
	PushContext(TEXT("Marker"));
	const bool bMarker = CheckIdentity<FMarker>(*this);
	PopContext();
	return bScreen && bWorld && bMarker;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioHostInterruptedInput, "Folio.Host.InterruptedPressCannotInvokeANewAssignment",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioHostInterruptedInput::RunTest(const FString&)
{
	using namespace Folio::BindingTests;
	PushContext(TEXT("Screen"));
	const bool bScreen = CheckInterruptedInput<FScreen>(*this);
	PopContext();
	PushContext(TEXT("World"));
	const bool bWorld = CheckInterruptedInput<FWorldPanel>(*this);
	PopContext();
	return bScreen && bWorld;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioHostOwnership, "Folio.Host.SharedSourcesSurviveRebuildAndExpireAfterRelease",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioHostOwnership::RunTest(const FString&)
{
	using namespace Folio::BindingTests;
	PushContext(TEXT("Screen"));
	const bool bScreen = CheckOwnership<FScreen>(*this);
	PopContext();
	PushContext(TEXT("World"));
	const bool bWorld = CheckOwnership<FWorldPanel>(*this);
	PopContext();
	PushContext(TEXT("Marker"));
	const bool bMarker = CheckOwnership<FMarker>(*this);
	PopContext();
	return bScreen && bWorld && bMarker;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioHostFailure, "Folio.Host.InvalidAssignmentsSuppressSamplesUntilRecovery",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioHostFailure::RunTest(const FString&)
{
	using namespace Folio::BindingTests;
	const FScopedCVar<bool> Mocks(TEXT("folio.MockData"), true);
	FSample Sample;
	if (!TestTrue(TEXT("[Setup] Create an isolated document and matching sample"), Sample.Create()))
	{
		return false;
	}
	{
		FScreen Preview;
		Preview.Mount(Sample.Relative);
		if (!TestEqual(TEXT("[Control] An unassigned preview displays the sample"), Width(Preview.Host()), 17))
		{
			return false;
		}
	}
	PushContext(TEXT("Screen"));
	const bool bScreen = CheckFailure<FScreen>(*this, Sample);
	PopContext();
	PushContext(TEXT("World"));
	const bool bWorld = CheckFailure<FWorldPanel>(*this, Sample);
	PopContext();
	PushContext(TEXT("Marker"));
	const bool bMarker = CheckFailure<FMarker>(*this, Sample);
	PopContext();
	return bScreen && bWorld && bMarker;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioDeferredMarkerFailure, "Folio.Host.MarkerReportsAnInvalidDeferredSource",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioDeferredMarkerFailure::RunTest(const FString&)
{
	using namespace Folio::BindingTests;
	FMarker Marker;
	auto* Source = NewObject<UFolioHostTestSource>();
	if (!TestTrue(TEXT("[Setup] The marker accepts a source before registration"), Marker.View->BindViewModel(Model, Source, false)))
	{
		return false;
	}
	Source->MarkAsGarbage();
	Marker.Mount();
	TestTrue(TEXT("[Register] An invalidated deferred assignment reports a mount failure"), Marker.View->HasViewModelError(Model));
	TestEqual(TEXT("[Register] No invalid values are displayed"), Width(Marker.Host()), -1);

	const TStrongObjectPtr Replacement(NewObject<UFolioHostTestSource>());
	Replacement->SetScore(82);
	TestTrue(TEXT("[Recovery] A valid source can be mounted"), Marker.View->BindViewModel(Model, Replacement.Get(), false));
	TestFalse(TEXT("[Recovery] Assignment clears the error"), Marker.View->HasViewModelError(Model));
	TestEqual(TEXT("[Recovery] The marker displays the new source"), Width(Marker.Host()), 82);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioScreenHeldInput, "Folio.Host.CoverAndFocusLossCancelHeldScreenInput",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioScreenHeldInput::RunTest(const FString&)
{
	using namespace Folio::BindingTests;
	const TStrongObjectPtr Source(NewObject<UFolioHostTestSource>());
	FScreen Screen;
	Source->SetScore(41);
	Screen.View->BindViewModel(Model, Source.Get(), false);
	Screen.Mount();
	if (!TestEqual(TEXT("[Setup] The screen shows its live model"), Width(Screen.Host()), 41))
	{
		return false;
	}

	const auto Canvas = Screen.View->GetCanvas();
	const FGeometry Geometry = FGeometry::MakeRoot(FVector2D(500, 300), FSlateLayoutTransform());
	const FKeyEvent Confirm(EKeys::Enter, FModifierKeysState(), 0, false, 0, 0);
	const FKeyEvent Repeat(EKeys::Enter, FModifierKeysState(), 0, true, 0, 0);
	for (const bool bCover : {true, false})
	{
		if (!TestTrue(TEXT("[Setup] Focus the confirm target"), Screen.View->FocusElement(TEXT("action")))
			|| !TestTrue(TEXT("[Setup] The focused button handles confirm"), Canvas->OnKeyDown(Geometry, Confirm).IsEventHandled()))
		{
			return false;
		}
		if (bCover)
		{
			Screen.View->SetViewModelsActive(false);
			Screen.View->SetViewModelsActive(true);
		}
		else
		{
			Canvas->OnFocusLost(FFocusEvent(EFocusCause::SetDirectly, 0));
		}
		TestTrue(TEXT("[Restore] Focus returns to the target"), Screen.View->FocusElement(TEXT("action")));
		Canvas->OnKeyDown(Geometry, Repeat);
		Canvas->OnKeyUp(Geometry, Confirm);
		TestEqual(bCover ? TEXT("[Cover] Repeat and release cannot confirm") : TEXT("[Focus] Repeat and release cannot confirm"),
			Source->Clicks, 0);
	}
	Canvas->OnKeyDown(Geometry, Confirm);
	Canvas->OnKeyUp(Geometry, Confirm);
	TestEqual(TEXT("[Fresh] A new confirmation still works"), Source->Clicks, 1);

	const auto Drag = [&](const int32 X)
	{
		const TSet<FKey> Held{EKeys::LeftMouseButton};
		Canvas->OnMouseMove(Geometry, FPointerEvent(0, 0, FVector2D(X, 120), FVector2D(X - 30, 120),
			Held, EKeys::Invalid, 0.f, FModifierKeysState()));
	};
	Screen.Pointer(true);
	Drag(130);
	const int32 BeforeCover = Source->Drags;
	TestTrue(TEXT("[Control] A pressed pointer can drag"), BeforeCover > 0);
	Screen.View->SetViewModelsActive(false);
	Drag(160);
	Screen.View->SetViewModelsActive(true);
	Drag(190);
	Screen.Pointer(false);
	TestEqual(TEXT("[Cover] A cancelled drag cannot continue after restore"), Source->Drags, BeforeCover);
	TestEqual(TEXT("[Cover] Releasing a cancelled drag cannot click"), Source->Clicks, 1);
	Click(Screen);
	TestEqual(TEXT("[Fresh] Pointer input still works"), Source->Clicks, 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioScreenCommandRebind, "Folio.Host.ReentrantReplacementKeepsTheLastAssignment",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioScreenCommandRebind::RunTest(const FString&)
{
	using namespace Folio::BindingTests;
	const TStrongObjectPtr A(NewObject<UFolioHostTestSource>());
	const TStrongObjectPtr B(NewObject<UFolioHostTestSource>());
	A->SetScore(41);
	B->SetScore(82);
	FScreen Screen;
	Screen.View->BindViewModel(Model, A.Get(), false);
	Screen.Mount();
	if (!TestEqual(TEXT("[Setup] The screen shows A"), Width(Screen.Host()), 41))
	{
		return false;
	}
	A->OnAction.BindLambda([&]
	{
		TestTrue(TEXT("[Dispatch] Accept B"), Screen.View->BindViewModel(Model, B.Get(), false));
		Screen.View->UnbindAllViewModels();
		A->Score = 55;
		TestTrue(TEXT("[Dispatch] Restore A"), Screen.View->BindViewModel(Model, A.Get(), false));
		Screen.View->LoadDocument(ScoreDocument());
	});
	Click(Screen);
	A->OnAction.Unbind();
	TestEqual(TEXT("[Dispatch] Only the current action ran"), A->Clicks, 1);
	TestEqual(TEXT("[Next tick] Seed A from the last assignment"), Width(Screen.Host()), 55);
	TestEqual(TEXT("[Next tick] A has exactly one listener"), A->ListenerCount(), 1);
	TestEqual(TEXT("[Next tick] No listener remains on B"), B->ListenerCount(), 0);
	Click(Screen);
	TestEqual(TEXT("[Fresh] The new A receives one click"), A->Clicks, 2);
	TestEqual(TEXT("[Fresh] The transient B receives nothing"), B->Clicks, 0);

	const TSharedPtr<SFolioCanvas> Retained = Screen.View->GetCanvas();
	Screen.Release();
	TestEqual(TEXT("[Release] A retained Slate object does not keep a listener"), A->ListenerCount(), 0);
	TestFalse(TEXT("[Release] The old canvas cannot receive input"), Retained->GetHost().IsInputActive());
	Screen.Rebuild();
	TestEqual(TEXT("[Rebuild] A is still assigned to the widget"), Width(Screen.Host()), 55);
	TestEqual(TEXT("[Rebuild] The new canvas has the only listener"), A->ListenerCount(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioHostClearDuringExit, "Folio.Host.BlankViewsReleaseInputAndFinishClosing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioHostClearDuringExit::RunTest(const FString&)
{
	using namespace Folio::BindingTests;
	const TStrongObjectPtr Source(NewObject<UFolioHostTestSource>());
	Source->SetScore(41);
	FScreen Screen;
	Screen.View->BindViewModel(Model, Source.Get(), false);
	Screen.Mount();
	if (!TestEqual(TEXT("[Setup] The screen is ready"), Width(Screen.Host()), 41))
	{
		return false;
	}

	int32 Closed = 0;
	Screen.Host()->OnDocumentHidden = [&Closed] { ++Closed; };
	for (const bool bClearFirst : { false, true })
	{
		if (bClearFirst)
		{
			Screen.View->UnbindAllViewModels();
		}
		Screen.View->HideDocument();
		if (!bClearFirst)
		{
			Screen.View->UnbindAllViewModels();
		}
		Width(Screen.Host());
		Screen.View->ShowDocument();
		TestFalse(TEXT("[Clear] A blank canvas cannot capture input"), Screen.View->GetCanvas()->IsInteractive());
		Screen.View->BindViewModel(Model, Source.Get(), false);
		TestEqual(TEXT("[Reuse] A valid source restores the screen"), Width(Screen.Host()), 41);
		TestTrue(TEXT("[Reuse] The document accepts input"), Screen.View->GetCanvas()->IsInteractive());
	}
	Screen.Host()->OnDocumentHidden = nullptr;
	TestEqual(TEXT("[Close] Both exits completed exactly once"), Closed, 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioHostCloseOnClick, "Folio.Host.WorldCommandCanReleaseItsOwnView",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioHostCloseOnClick::RunTest(const FString&)
{
	using namespace Folio::BindingTests;
	const TStrongObjectPtr Source(NewObject<UFolioHostTestSource>());
	Source->SetScore(41);
	const FWorldPanel Panel;
	Panel.View->BindViewModel(Model, Source.Get(), false);
	Panel.Mount();
	if (!TestEqual(TEXT("[Setup] Panel is ready"), Width(Panel.Host()), 41))
	{
		return false;
	}
	Source->OnAction.BindLambda([&Panel] { Panel.Release(); });
	Panel.Pointer(true);
	Panel.Pointer(false);
	Source->OnAction.Unbind();
	TestNull(TEXT("[Close] The component released its host"), Panel.Host());
	TestEqual(TEXT("[Close] One command completed"), Source->Clicks, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioHostVisibility, "Folio.Host.HiddenAndCollapsedControlsHaveDifferentLayout",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioHostVisibility::RunTest(const FString&)
{
	using namespace Folio::BindingTests;
	const TStrongObjectPtr Source(NewObject<UFolioHostTestSource>());
	FScreen Screen;
	Screen.View->BindViewModel(Model, Source.Get(), false);
	Screen.Mount(TestDocument(TEXT("Visibility.rml")));
	FFolioDocumentHost* Host = Screen.Host();
	if (!TestTrue(TEXT("[Setup] The visibility document loaded"), Host && Host->GetDocument()))
	{
		return false;
	}

	const auto Height = [Host]
	{
		Host->SetSize(FIntPoint(500, 300));
		Host->TickDataModels();
		Host->Update(1.f / 60.f, 1.f, 1.f);
		const auto Rows = Host->GetElementSize(TEXT("rows"));
		return Rows.IsSet() ? FMath::RoundToInt32(Rows->Y) : -1;
	};
	TestEqual(TEXT("[Hidden] The hidden control reserves space, the collapsed row releases it"), Height(), 160);
	Click(Screen);
	TestEqual(TEXT("[Hidden] No action from a hidden target"), Source->Clicks, 0);
	Source->SetScore(1);
	TestEqual(TEXT("[Shown] Both rows contribute to layout"), Height(), 200);
	Click(Screen);
	TestEqual(TEXT("[Shown] The control is clickable again"), Source->Clicks, 1);
	return true;
}

#endif
