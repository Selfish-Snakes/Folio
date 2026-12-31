#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA

#include "FolioObjectModel.h"
#include "FolioTestViewModel.h"
#include "Misc/ScopeExit.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioRowObservationTest, "Folio.ViewModel.Rows.RefreshOnlyNotifiedAddresses",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioRowObservationTest::RunTest(const FString&)
{
	const TStrongObjectPtr List(NewObject<UFolioListTestModel>());
	const TStrongObjectPtr A(NewObject<UFolioRowTestModel>());
	const TStrongObjectPtr B(NewObject<UFolioRowTestModel>());
	List->SetRows({A.Get(), B.Get(), A.Get()});
	List->SetMoreRows({A.Get()});
	int32 ScoreReads = 0;
	FFolioObjectModel Model;
	const Rml::String Name = "FolioTest.RowFields";
	Rml::Context* Context = Rml::CreateContext(Name, {320, 240});
	ON_SCOPE_EXIT { Rml::RemoveContext(Name); };
	if (!TestTrue(TEXT("[Setup] Mount without polling"), Model.Mount(Context, TEXT("list"), List.Get(), false)))
	{
		return false;
	}
	Context->GetDataModel("list").RegisterTransformFunc("watch_score", [&](const Rml::VariantList& Values)
	{
		++ScoreReads;
		return Values.front();
	});
	auto* Document = Context->LoadDocumentFromMemory(
		"<rml><body data-model=\"list\">"
		"<div data-for=\"entry : Rows\" data-attr-id=\"'line' + it_index\" data-class-ready=\"entry.Ready\" "
		"data-attr-title=\"entry.Score | watch_score\"><span/></div>"
		"<div data-for=\"entry : MoreRows\" data-attr-id=\"'extra' + it_index\" data-class-ready=\"entry.Ready\"><span/></div>"
		"</body></rml>");
	if (!TestNotNull(TEXT("[Setup] Load both lists"), Document))
	{
		return false;
	}
	Document->Show();
	Context->Update();
	auto* First = Document->GetElementById("line0");
	auto* Middle = Document->GetElementById("line1");
	auto* Last = Document->GetElementById("line2");
	auto* Extra = Document->GetElementById("extra0");
	if (!TestTrue(TEXT("[Setup] Each occurrence has a view"), First && Middle && Last && Extra && ScoreReads >= 3))
	{
		return false;
	}
	const auto Original = First->GetObserverPtr();
	TestEqual(TEXT("[Share] One listener per field across both lists"), A->ListenerCount(), 3);
	TestEqual(TEXT("[Share] Other rows subscribe independently"), B->ListenerCount(), 3);
	ScoreReads = 0;
	B->SetScoreSilently(55);
	TestFalse(TEXT("[Idle] No polling"), Model.Tick());
	A->SetReady(true);
	TestTrue(TEXT("[Ready] No parent notification needed"), Model.Tick());
	Context->Update();
	if (!TestTrue(TEXT("[Ready] The same row view survives"), Original.get() == Document->GetElementById("line0") && Original))
	{
		return false;
	}
	TestTrue(TEXT("[Ready] Every occurrence updates"), First->IsClassSet("ready") && Last->IsClassSet("ready") && Extra->IsClassSet("ready"));
	TestFalse(TEXT("[Ready] No other row changes"), Middle->IsClassSet("ready"));
	TestEqual(TEXT("[Ready] Score bindings were not evaluated"), ScoreReads, 0);
	A->SetScore(12);
	A->SetScore(19);
	TestTrue(TEXT("[Score] A second field wakes the document"), Model.Tick());
	Context->Update();
	TestEqual(TEXT("[Score] Only the two affected expressions ran"), ScoreReads, 2);
	TestEqual(TEXT("[Score] First duplicate"), First->GetAttribute("title", -1), 19);
	TestEqual(TEXT("[Score] Second duplicate"), Last->GetAttribute("title", -1), 19);
	TestEqual(TEXT("[Score] No silent value leaked"), Middle->GetAttribute("title", -1), 0);
	TestFalse(TEXT("[Idle] A notification is consumed once"), Model.Tick());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioRowMembershipTest, "Folio.ViewModel.Rows.ReconcileIdentityAndReleaseListeners",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioRowMembershipTest::RunTest(const FString&)
{
	const TStrongObjectPtr List(NewObject<UFolioListTestModel>());
	TStrongObjectPtr A(NewObject<UFolioRowTestModel>());
	const TStrongObjectPtr B(NewObject<UFolioRowTestModel>());
	const TStrongObjectPtr Replacement(NewObject<UFolioRowTestModel>());
	List->SetRows({A.Get(), B.Get(), A.Get()});
	const Rml::String Name = "FolioTest.RowMembership";
	Rml::Context* Context = Rml::CreateContext(Name, {320, 240});
	ON_SCOPE_EXIT { Rml::RemoveContext(Name); };
	{
		FFolioObjectModel Model;
		if (!TestTrue(TEXT("[Setup] Mount the list"), Model.Mount(Context, TEXT("list"), List.Get(), false)))
		{
			return false;
		}
		List->SetRows({B.Get(), A.Get()});
		TestTrue(TEXT("[Remove] The list shrank"), Model.Tick());
		TestEqual(TEXT("[Remove] The surviving duplicate stays subscribed"), A->ListenerCount(), 3);
		List->SetRows({A.Get(), B.Get()});
		Model.Tick();
		TestEqual(TEXT("[Move] No subscription churn"), A->Subscriptions, 3);
		List->SetMoreRows({A.Get()});
		List->SetRows({Replacement.Get(), B.Get()});
		Model.Tick();
		TestEqual(TEXT("[Replace] An identical-looking replacement subscribes"), Replacement->ListenerCount(), 3);
		TestEqual(TEXT("[Replace] Another list retains the old occupant"), A->Subscriptions, 3);
		List->SetMoreRows({});
		Model.Tick();
		TestEqual(TEXT("[Remove] Last occurrence detaches"), A->ListenerCount(), 0);
		A->SetReady(true);
		TestFalse(TEXT("[Remove] Retired rows cannot dirty the document"), Model.Tick());
		const TWeakObjectPtr<UFolioRowTestModel> Removed(A.Get());
		A.Reset();
		CollectGarbage(RF_NoFlags);
		TestFalse(TEXT("[Remove] A retired row is collectible"), Removed.IsValid());
		Replacement->SetReady(true);
		TestTrue(TEXT("[Replace] The replacement updates independently"), Model.Tick());
		List->SetRows({nullptr, B.Get()});
		TestTrue(TEXT("[Null] Clear the old mirror"), Model.Tick());
		TestEqual(TEXT("[Null] Detach the missing row"), Replacement->ListenerCount(), 0);
		List->SetRows({});
		Model.Tick();
		TestEqual(TEXT("[Clear] No listeners left"), B->ListenerCount(), 0);
		Context->RemoveDataModel("list");
	}
	List->SetRows({B.Get(), B.Get()});
	for (int32 Cycle = 0; Cycle < 3; ++Cycle)
	{
		{
			FFolioObjectModel Model;
			TestTrue(TEXT("[Reuse] Mount"), Model.Mount(Context, TEXT("list"), List.Get(), false));
			TestEqual(TEXT("[Reuse] One set of listeners"), B->ListenerCount(), 3);
			Context->RemoveDataModel("list");
		}
		TestEqual(TEXT("[Close] Every listener removed"), B->ListenerCount(), 0);
	}
	return true;
}

#endif
