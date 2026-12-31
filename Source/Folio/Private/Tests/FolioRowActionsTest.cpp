#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA

#include "Async/Async.h"
#include "FolioAsyncUpdate.h"
#include "FolioCommandPolicy.h"
#include "FolioObjectModel.h"
#include "FolioThreading.h"
#include "Tests/FolioTestViewModel.h"
#include "UObject/StrongObjectPtr.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

namespace
{
	struct FFolioListGesture
	{
		TStrongObjectPtr<UFolioListTestModel> List{ NewObject<UFolioListTestModel>() };
		TStrongObjectPtr<UFolioRowTestModel> First{ NewObject<UFolioRowTestModel>() };
		TStrongObjectPtr<UFolioRowTestModel> Second{ NewObject<UFolioRowTestModel>() };
		FFolioObjectModel Model;
		Rml::Context* Context = nullptr;
		Rml::ElementDocument* Document = nullptr;

		bool Open(const Rml::String& Expression = "RequestJoin(item)", const Rml::String& Loop = "item : Rows")
		{
			if (!FFolioCommandPolicy::Register(UFolioListTestModel::StaticClass(),
				{{ GET_FUNCTION_NAME_CHECKED(UFolioListTestModel, RequestSelect), {} }})
				|| !FFolioCommandPolicy::Register(UFolioRowTestModel::StaticClass(),
				{{ GET_FUNCTION_NAME_CHECKED(UFolioRowTestModel, RequestJoin), {} },
				 { GET_FUNCTION_NAME_CHECKED(UFolioRowTestModel, RequestSelect), {} }},
				[](const UObject& Row) { return FString::FromInt(CastChecked<UFolioRowTestModel>(&Row)->Score); }))
			{
				return false;
			}
			List->SetRows({ First.Get(), Second.Get(), First.Get() });
			Context = Rml::CreateContext("FolioTest.RowActions", Rml::Vector2i(320, 240));
			if (!Context || !Model.Mount(Context, TEXT("list"), List.Get(), false, true))
			{
				return false;
			}
			Document = Context->LoadDocumentFromMemory(
				"<rml><body data-model=\"list\" style=\"display:block;width:320px;height:240px;\">"
				"<div data-for=\"" + Loop + "\" style=\"display:block;height:50px;\">"
				"<button style=\"display:block;width:200px;height:45px;tab-index:auto;\" "
				"data-event-click=\"" + Expression + "\"></button></div></body></rml>");
			if (!Document) { return false; }
			Document->Show();
			Tick();
			return Button(0) && Button(1) && Button(2);
		}

		Rml::Element* Button(const int32 Position) const
		{
			const Rml::Element* Row = Document->GetChild(Position);
			return Row ? Row->GetFirstChild() : nullptr;
		}

		void Tick()
		{
			Model.Tick();
			Context->Update();
		}

		void Press(const int32 Position) const
		{
			Context->ProcessMouseMove(40, Position * 50 + 20, 0);
			Context->ProcessMouseButtonDown(0, 0);
		}

		void Release() const { Context->ProcessMouseButtonUp(0, 0); }

		void Click(const int32 Position) const
		{
			Press(Position);
			Release();
		}

		~FFolioListGesture()
		{
			if (Context) { Rml::RemoveContext(Context->GetName()); }
			FFolioCommandPolicy::Unregister(UFolioRowTestModel::StaticClass());
			FFolioCommandPolicy::Unregister(UFolioListTestModel::StaticClass());
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioListOccurrenceTest, "Folio.Rows.PointerAndKeyboardTargetLiveOccurrences",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioListOccurrenceTest::RunTest(const FString&)
{
	FFolioListGesture View;
	if (!TestTrue(TEXT("[Setup] Mount a repeated list with three buttons"), View.Open()))
	{
		return false;
	}
	View.Click(0);
	View.Click(2);
	TestEqual(TEXT("[Duplicate] Both occurrences reach their own source"), View.First->Joins, 2);
	TestEqual(TEXT("[Duplicate] The middle source received nothing"), View.Second->Joins, 0);

	View.Press(0);
	View.List->SetRows({ View.Second.Get(), View.First.Get(), View.First.Get() });
	View.Tick();
	View.Release();
	TestEqual(TEXT("[Move] A gesture does not follow a moved object"), View.First->Joins, 2);
	TestEqual(TEXT("[Move] The new occupant receives nothing"), View.Second->Joins, 0);
	View.Click(0);
	TestEqual(TEXT("[Fresh] A new gesture reaches the moved row"), View.Second->Joins, 1);

	View.Press(1);
	View.Model.SetActive(false);
	View.Model.SetActive(true);
	View.Release();
	TestEqual(TEXT("[Cover] Reactivation cannot finish a press"), View.First->Joins, 2);

	if (!TestTrue(TEXT("[Focus] Select a live row"), View.Button(1)->Focus()))
	{
		return false;
	}
	View.Context->ProcessKeyDown(Rml::Input::KI_RETURN, 0);
	View.List->SetRows({ View.First.Get(), View.Second.Get(), View.First.Get() });
	View.Tick();
	View.Context->ProcessKeyUp(Rml::Input::KI_RETURN, 0);
	TestEqual(TEXT("[Keyboard] Do not accept a replacement"), View.Second->Joins, 1);
	TestTrue(TEXT("[Keyboard] Focus cannot move to the new occupant"), View.Context->GetFocusElement() != View.Button(1));
	View.Button(1)->Focus();
	View.List->SetRows({ View.First.Get(), View.Second.Get() });
	View.Tick();
	TestTrue(TEXT("[Keyboard] Focus stays with the verified occurrence"), View.Context->GetFocusElement() == View.Button(1));
	View.Context->ProcessKeyDown(Rml::Input::KI_RETURN, 0);
	View.Context->ProcessKeyUp(Rml::Input::KI_RETURN, 0);
	TestEqual(TEXT("[Keyboard] A new confirmation runs once"), View.Second->Joins, 2);

	View.Second->SetScore(7);
	View.Tick();
	TestTrue(TEXT("[Reuse] A different domain key also retires keyboard focus"), View.Context->GetFocusElement() != View.Button(1));
	View.Press(1);
	View.List->SetRows({ View.First.Get() });
	View.Release();
	View.Tick();
	TestEqual(TEXT("[Removal] Cancel even before layout catches up"), View.Second->Joins, 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioRowSyntaxTest, "Folio.Rows.OnlyExplicitAliasesCanInvokeARow",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioRowSyntaxTest::RunTest(const FString&)
{
	for (const char* Call : { "RequestJoin(Rows[0])", "RequestJoin(item, 1)", "RequestJoin(1)",
		"RequestJoin(item); RequestJoin(item)", "RequestSelect(item)", "Missing(item)", "Confirm(item)" })
	{
		FFolioListGesture View;
		if (!TestTrue(TEXT("[Setup] Load a repeated button"), View.Open(Call))) { return false; }
		View.Click(0);
		TestEqual(FString::Printf(TEXT("[Reject] %s"), UTF8_TO_TCHAR(Call)), View.First->Joins, 0);
		TestEqual(TEXT("[Collision] No occurrence token reaches the parent's numeric method"), View.List->Score, 0);
		TestEqual(TEXT("[Forbidden] Unlisted command stayed private"), View.First->Confirmations, 0);
	}
	{
		FFolioListGesture View;
		if (!TestTrue(TEXT("[Setup] Ambiguous alias"), View.Open("RequestJoin(Score)", "Score : Rows"))) { return false; }
		View.Click(0);
		TestEqual(TEXT("[Shadow] A parent field is not a row"), View.First->Joins, 0);
	}
	FFolioListGesture View;
	if (!TestTrue(TEXT("[Setup] Valid explicit index"), View.Open("RequestJoin( item );", "item, i : Rows"))) { return false; }
	View.Click(0);
	TestEqual(TEXT("[Alias] Exactly one action"), View.First->Joins, 1);
	View.Press(0);
	View.List->Rows[0] = View.Second.Get();
	View.Release();
	TestEqual(TEXT("[Live] Even an unannounced replacement invalidates the target"), View.First->Joins, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioListDeferredTest, "Folio.Rows.RevisionCheckedAfterWorkerDispatch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioListDeferredTest::RunTest(const FString&)
{
	const auto View = MakeShared<FFolioListGesture>();
	if (!TestTrue(TEXT("[Setup] Load the repeated document"), View->Open()))
	{
		return false;
	}
	const auto Delivered = MakeShared<bool>(false);
	View->Press(0);
	Async(EAsyncExecution::Thread, [&View, Delivered]
	{
		FOLIO_RML_SCOPE();
		View->Release();
		Folio::Async::RunOnGameThread([Delivered] { *Delivered = true; });
	}).Wait();
	TestEqual(TEXT("[Worker] Pending action cannot call game code"), View->First->Joins, 0);
	View->List->SetRows({ View->Second.Get(), View->First.Get() });
	View->List->SetRows({ View->First.Get(), View->Second.Get(), View->First.Get() });
	const double Deadline = FPlatformTime::Seconds() + 5.0;
	AddCommand(new FFunctionLatentCommand([this, View, Delivered, Deadline]
	{
		if (!*Delivered && FPlatformTime::Seconds() < Deadline) { return false; }
		TestTrue(TEXT("[Queue] Deferred work was processed"), *Delivered);
		TestEqual(TEXT("[Reorder] Restoring the original order cannot revive a gesture"), View->First->Joins, 0);
		View->Tick();
		View->Click(0);
		TestEqual(TEXT("[Fresh] The next press succeeds"), View->First->Joins, 1);
		return true;
	}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioDeferredRowsTest, "Folio.Rows.QueuedActionsRequireTheOriginalOwner",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioDeferredRowsTest::RunTest(const FString&)
{
	const auto ReleaseOnWorker = [](FFolioListGesture& View)
	{
		View.Press(0);
		Async(EAsyncExecution::Thread, [&View]
		{
			FOLIO_RML_SCOPE();
			View.Release();
		}).Wait();
	};

	// Destroy the binding, then reuse the same model name, context name and row object.
	const TStrongObjectPtr<UFolioRowTestModel> Reused(NewObject<UFolioRowTestModel>());
	{
		FFolioListGesture Closed;
		Closed.First = Reused;
		if (!TestTrue(TEXT("[Setup] Load the view to be closed"), Closed.Open())) { return false; }
		ReleaseOnWorker(Closed);
	}

	const auto View = MakeShared<FFolioListGesture>();
	View->First = Reused;
	if (!TestTrue(TEXT("[Setup] Rebind the view"), View->Open())) { return false; }

	ReleaseOnWorker(*View);
	View->Model.SetActive(false);
	View->Model.SetActive(true);
	ReleaseOnWorker(*View);
	View->List->SetRows({View->Second.Get()});
	View->Tick();
	ReleaseOnWorker(*View);
	View->List->SetRows({});
	View->Tick();
	View->List->SetRows({View->First.Get(), View->Second.Get()});
	View->Tick();

	ReleaseOnWorker(*View);
	View->First->SetScore(7);
	// A second independent action must succeed, proving that worker clicks really dispatch.
	View->Press(1);
	const auto Delivered = MakeShared<bool>(false);
	Async(EAsyncExecution::Thread, [&View, Delivered]
	{
		FOLIO_RML_SCOPE();
		View->Release();
		Folio::Async::RunOnGameThread([Delivered] { *Delivered = true; });
	}).Wait();
	TestEqual(TEXT("[Worker] No synchronous calls"), View->Second->Joins, 0);
	const double Deadline = FPlatformTime::Seconds() + 5.0;
	AddCommand(new FFunctionLatentCommand([this, View, Delivered, Deadline]
	{
		if (!*Delivered && FPlatformTime::Seconds() < Deadline) { return false; }
		TestTrue(TEXT("[Queue] Deferred work was processed"), *Delivered);
		TestEqual(TEXT("[Stale] Closed, covered, replaced or retargeted commands are discarded"), View->First->Joins, 0);
		TestEqual(TEXT("[Queue] Only the fresh worker click runs"), View->Second->Joins, 1);
		return true;
	}));
	return true;
}

#endif
