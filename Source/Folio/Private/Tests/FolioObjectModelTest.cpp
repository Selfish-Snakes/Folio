#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA

#include "FolioAsyncUpdate.h"
#include "FolioCommandPolicy.h"
#include "FolioModule.h"
#include "FolioObjectModel.h"
#include "FolioTestViewModel.h"
#include "FolioThreading.h"

#include "Async/Async.h"
#include "UObject/StrongObjectPtr.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

namespace
{
	/**
	 * A context to mount a model into, removed however the test leaves.
	 *
	 * RmlUi keeps contexts in a global registry, so one left behind by a failing test is still there
	 * for the next one and the second mount of the same model name fails for no visible reason.
	 */
	struct FScopedContext
	{
		explicit FScopedContext(const Rml::String& InName)
			: Name(InName)
			, Context(Rml::CreateContext(InName, Rml::Vector2i(320, 240)))
		{
		}

		~FScopedContext()
		{
			if (Context)
			{
				Rml::RemoveContext(Name);
			}
		}

		Rml::String Name;
		Rml::Context* Context = nullptr;
	};

	struct FScopedRangePolicy
	{
		const bool bRegistered = FFolioCommandPolicy::Register(UFolioRangeTestModel::StaticClass(),
			{{ GET_FUNCTION_NAME_CHECKED(UFolioRangeTestModel, RequestLevel), {} }});

		~FScopedRangePolicy() { FFolioCommandPolicy::Unregister(UFolioRangeTestModel::StaticClass()); }
	};

	struct FModelClick
	{
		FFolioObjectModel Model;
		FScopedContext Scope{"FolioTest.ModelClick"};
		Rml::Element* Button = nullptr;

		bool Open(UFolioTestViewModel* Source, const Rml::String& Expression = "Score = 7; Confirm()", bool bControlled = false)
		{
			if (!Model.Mount(Scope.Context, TEXT("profile"), Source, false, bControlled))
			{
				return false;
			}
			Rml::ElementDocument* Document = Scope.Context->LoadDocumentFromMemory(
				"<rml><body data-model=\"profile\"><button id=\"apply\" data-event-click=\"" + Expression + "\">Apply</button></body></rml>");
			if (!Document)
			{
				return false;
			}
			Document->Show();
			Scope.Context->Update();
			Button = Document->GetElementById("apply");
			return Button != nullptr;
		}

		// The sentinel follows the real RmlUi event in Folio's queue. The test can retire the
		// binding before Slate drains it without assuming a worker finishes within one frame.
		TSharedRef<bool> QueueClick()
		{
			const TSharedRef<bool> Drained = MakeShared<bool>(false);
			Async(EAsyncExecution::Thread, [this, Drained]
			{
				FOLIO_RML_SCOPE();
				Button->Click();
				Folio::Async::RunOnGameThread([Drained] { *Drained = true; });
			}).Wait();
			return Drained;
		}
	};

	FFunctionLatentCommand* AfterModelQueue(FAutomationTestBase& Test, TSharedRef<bool> Drained, TFunction<void()> Verify)
	{
		const double Deadline = FPlatformTime::Seconds() + 5.0;
		return new FFunctionLatentCommand([&Test, Drained, Verify = MoveTemp(Verify), Deadline]
		{
			if (!*Drained && FPlatformTime::Seconds() < Deadline)
			{
				return false;
			}
			if (Test.TestTrue(TEXT("Slate drained the deferred event queue"), *Drained))
			{
				Verify();
			}
			return true;
		});
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioControlledRangeTest, "Folio.ViewModel.ControlledRangeRestoresAuthoritativeValue",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioControlledRangeTest::RunTest(const FString&)
{
	const FScopedRangePolicy Policy;
	if (!TestTrue(TEXT("[Setup] Register the range request"), Policy.bRegistered))
	{
		return false;
	}
	const TStrongObjectPtr Source(NewObject<UFolioRangeTestModel>());
	Source->SetScore(20);
	FFolioObjectModel Model;
	FScopedContext Scope("FolioTest.Range");
	if (!TestTrue(TEXT("[Setup] Mount without polling"), Model.Mount(Scope.Context, TEXT("profile"), Source.Get(), false)))
	{
		return false;
	}
	Rml::ElementDocument* Document = Scope.Context->LoadDocumentFromMemory(
		"<rml><body data-model=\"profile\"><input id=\"level\" type=\"range\" min=\"0\" max=\"100\" step=\"1\" "
		"data-attr-value=\"Score\" data-event-change=\"RequestLevel(ev.value)\"/>"
		"<input id=\"fine\" type=\"range\" min=\"0\" max=\"1\" step=\"0.1\" "
		"data-attr-value=\"FineLevel\" data-event-change=\"RequestLevel(ev.value)\"/>"
		"<input id=\"invalid\" type=\"range\" min=\"0\" max=\"1\" step=\"0.1\" "
		"data-attr-value=\"FineLevel\" data-event-change=\"RequestLevel('bad')\"/></body></rml>");
	if (!TestNotNull(TEXT("[Setup] Load the slider"), Document))
	{
		return false;
	}
	Document->Show();
	Scope.Context->Update();
	Rml::Element* Level = Document->GetElementById("level");
	if (!TestTrue(TEXT("[Setup] Focus the slider"), Level && Level->Focus()))
	{
		return false;
	}
	const auto Key = [&](Rml::Input::KeyIdentifier Id)
	{
		Scope.Context->ProcessKeyDown(Id, 0);
		Scope.Context->ProcessKeyUp(Id, 0);
	};
	const auto Presented = [&]
	{
		Model.Tick();
		Scope.Context->Update();
		return Level->GetAttribute("value", -1.f);
	};
	TestEqual(TEXT("[Load] The initial value is visible"), Presented(), 20.f);
	TestEqual(TEXT("[Load] No edit during load"), Source->Requests.Num(), 0);
	Source->SetScore(30);
	TestEqual(TEXT("[Owner] The displayed value follows a notification"), Presented(), 30.f);
	TestEqual(TEXT("[Owner] No edit during refresh"), Source->Requests.Num(), 0);

	Source->OnRequest = [&](float Proposed) { Source->SetScore(FMath::RoundToInt(Proposed)); };
	Key(Rml::Input::KI_RIGHT);
	TestEqual(TEXT("[Accept] Show the accepted value"), Presented(), 31.f);
	TestEqual(TEXT("[Accept] One edit"), Source->Requests.Num(), 1);
	Source->OnRequest = [&](float) { Source->SetScore(25); };
	Key(Rml::Input::KI_RIGHT);
	TestEqual(TEXT("[Clamp] Show the adjusted value"), Presented(), 25.f);
	TestEqual(TEXT("[Clamp] No feedback from the adjustment"), Source->Requests.Num(), 2);

	Source->OnRequest = nullptr;
	Key(Rml::Input::KI_RIGHT);
	TestEqual(TEXT("[Reject] Restore without a notification"), Presented(), 25.f);
	Key(Rml::Input::KI_RIGHT);
	TestEqual(TEXT("[Retry] Restore without losing focus"), Presented(), 25.f);
	TestTrue(TEXT("[Retry] Both edits request exactly the same change"),
		Source->Requests == TArray<float>{31.f, 32.f, 26.f, 26.f});
	TestTrue(TEXT("[Retry] The same input retains focus"), Scope.Context->GetFocusElement() == Level);
	TestFalse(TEXT("[Idle] The restoration has settled"), Model.Tick());

	Key(Rml::Input::KI_RIGHT);
	Key(Rml::Input::KI_LEFT);
	TestEqual(TEXT("[Reverse] Keep both genuine edits before a refresh"), Source->Requests.Num(), 6);
	TestEqual(TEXT("[Reverse] Return to the authoritative value"), Presented(), 25.f);

	Rml::Element* Fine = Document->GetElementById("fine");
	Rml::Element* Invalid = Document->GetElementById("invalid");
	if (!TestTrue(TEXT("[Fraction] Focus the fractional slider"), Fine && Invalid && Fine->Focus()))
	{
		return false;
	}
	Key(Rml::Input::KI_LEFT);
	Presented();
	if (!TestEqual(TEXT("[Fraction] One edit, with no request on restoration"), Source->Requests.Num(), 7))
	{
		return false;
	}
	TestEqual(TEXT("[Fraction] The requested value retains its fraction"), Source->Requests.Last(), 0.8f);
	TestEqual(TEXT("[Fraction] Restore the fractional value"), Fine->GetAttribute("value", -1.f), 0.9f);
	TestTrue(TEXT("[Invalid] Focus the malformed control"), Invalid->Focus());
	Key(Rml::Input::KI_LEFT);
	TestEqual(TEXT("[Invalid] An actual edit happened"), Invalid->GetAttribute("value", -1.f), 0.8f);
	Presented();
	TestEqual(TEXT("[Invalid] Restore even on failed argument validation"), Invalid->GetAttribute("value", -1.f), 0.9f);
	TestEqual(TEXT("[Invalid] No callback"), Source->Requests.Num(), 7);

	TestTrue(TEXT("[Close] Return to the original input"), Level->Focus());
	Source->OnRequest = [&](float)
	{
		TestTrue(TEXT("[Close] The host can detect reentrant delivery"), FFolioObjectModel::IsDispatching());
		Model.SetActive(false);
		Document->Close();
	};
	Key(Rml::Input::KI_RIGHT);
	Source->OnRequest = nullptr;
	Model.Tick();
	Scope.Context->Update();
	Key(Rml::Input::KI_RIGHT);
	TestEqual(TEXT("[Close] The last request closed the document exactly once"), Source->Requests.Num(), 8);
	TestEqual(TEXT("[Close] No document left"), Scope.Context->GetNumDocuments(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioDeniedRangeTest, "Folio.ViewModel.ControlledRangeRestoresDeniedSubclassEdit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioDeniedRangeTest::RunTest(const FString&)
{
	const FScopedRangePolicy Policy;
	const TStrongObjectPtr Child(NewObject<UFolioUnregisteredRangeTestModel>());
	const TStrongObjectPtr Other(NewObject<UFolioRangeTestModel>());
	Child->SetScore(20);
	Other->SetScore(60);
	FFolioObjectModel ChildModel;
	FFolioObjectModel OtherModel;
	FScopedContext Scope("FolioTest.DeniedRange");
	if (!TestTrue(TEXT("[Setup] Mount two models with the same field"), Policy.bRegistered
		&& ChildModel.Mount(Scope.Context, TEXT("child"), Child.Get(), false)
		&& OtherModel.Mount(Scope.Context, TEXT("other"), Other.Get(), false)))
	{
		return false;
	}
	AddExpectedMessage(TEXT("Failed to execute event callback"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	Rml::ElementDocument* Document = Scope.Context->LoadDocumentFromMemory(
		"<rml><body><div data-model=\"child\"><input id=\"level\" type=\"range\" data-attr-value=\"Score\" "
		"data-event-change=\"RequestLevel(ev.value)\"/></div><div data-model=\"other\">{{ Score }}</div></body></rml>");
	if (!TestNotNull(TEXT("[Setup] Load the controls"), Document))
	{
		return false;
	}
	Document->Show();
	Scope.Context->Update();
	Rml::Element* Level = Document->GetElementById("level");
	if (!TestTrue(TEXT("[Setup] Focus the restricted slider"), Level && Level->Focus()))
	{
		return false;
	}
	Scope.Context->ProcessKeyDown(Rml::Input::KI_RIGHT, 0);
	Scope.Context->ProcessKeyUp(Rml::Input::KI_RIGHT, 0);
	TestEqual(TEXT("[Edit] The thumb moved"), Level->GetAttribute("value", -1.f), 21.f);
	TestTrue(TEXT("[Deny] Neither model receives a request"), Child->Requests.IsEmpty() && Other->Requests.IsEmpty());
	TestFalse(TEXT("[Isolation] The other model stays clean"), OtherModel.Tick());
	TestTrue(TEXT("[Restore] The edited field wakes the document"), ChildModel.Tick());
	Scope.Context->Update();
	TestEqual(TEXT("[Restore] Roll back even though no method was bound"), Level->GetAttribute("value", -1.f), 20.f);
	TestTrue(TEXT("[Restore] Keep the same input focused"), Scope.Context->GetFocusElement() == Level);
	TestFalse(TEXT("[Idle] Restoration did not feed back"), ChildModel.Tick());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioControlledAdmissionTest, "Folio.ViewModel.ControlledBindingsDenyImplicitAccess",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioControlledAdmissionTest::RunTest(const FString&)
{
	const FScopedRangePolicy Policy;
	if (!TestTrue(TEXT("[Setup] Register the range request"), Policy.bRegistered))
	{
		return false;
	}
	const TStrongObjectPtr Unlisted(NewObject<UFolioTestViewModel>());
	const TStrongObjectPtr Child(NewObject<UFolioUnregisteredRangeTestModel>());
	const TStrongObjectPtr Source(NewObject<UFolioRangeTestModel>());
	AddExpectedMessage(TEXT("Failed to execute event callback"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessage(TEXT("Could not assign to variable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	const auto TryClick = [&](UFolioTestViewModel* Object, const char* Expression, bool bExplicit)
	{
		FModelClick View;
		if (!TestTrue(TEXT("[Setup] Mount the button"), View.Open(Object, Expression, bExplicit)))
		{
			return;
		}
		TestTrue(TEXT("[Policy] The mount is controlled"), View.Model.Matches(Object, false, true));
		TestEqual(TEXT("[Identity] Registration also protects implicit mounts"),
			View.Model.Matches(Object, false, false), Object != Unlisted.Get());
		View.Button->Click();
	};
	TryClick(Unlisted.Get(), "Confirm()", true);
	TryClick(Unlisted.Get(), "Score = 7", true);
	TestEqual(TEXT("[Missing] No commands"), Unlisted->Confirmations, 0);
	TestEqual(TEXT("[Missing] No writes"), Unlisted->Score, 0);
	TryClick(Child.Get(), "RequestLevel(8)", false);
	TryClick(Child.Get(), "Score = 9", false);
	TestTrue(TEXT("[Child] No inherited commands"), Child->Requests.IsEmpty());
	TestEqual(TEXT("[Child] No writes"), Child->Score, 0);
	TryClick(Source.Get(), "Confirm()", false);
	TryClick(Source.Get(), "Score = 10", false);
	TryClick(Source.Get(), "RequestLevel('bad')", false);
	TryClick(Source.Get(), "RequestLevel(12.5)", false);
	TestEqual(TEXT("[Registered] No undeclared commands"), Source->Confirmations, 0);
	TestEqual(TEXT("[Registered] No raw writes"), Source->Score, 0);
	TestTrue(TEXT("[Registered] Only the typed request runs"), Source->Requests == TArray<float>{12.5f});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioControlledDeliveryTest, "Folio.ViewModel.ControlledActionsStayRetiredAfterRebinding",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioControlledDeliveryTest::RunTest(const FString&)
{
	const auto Policy = MakeShared<FScopedRangePolicy>();
	const TStrongObjectPtr First(NewObject<UFolioRangeTestModel>());
	const TStrongObjectPtr Second(NewObject<UFolioRangeTestModel>());
	const Rml::String Edit = "RequestLevel(7.5); Score = 7";
	AddExpectedMessage(TEXT("Could not assign to variable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	TSharedPtr<FModelClick> View = MakeShared<FModelClick>();
	if (!TestTrue(TEXT("[Setup] The controlled binding mounts"), Policy->bRegistered && View->Open(First.Get(), Edit)))
	{
		return false;
	}
	const auto Drained = View->QueueClick();
	View.Reset();
	{
		FModelClick Replacement;
		if (!TestTrue(TEXT("[Replace] Mount another source"), Replacement.Open(Second.Get(), Edit)))
		{
			return false;
		}
	}
	View = MakeShared<FModelClick>();
	if (!TestTrue(TEXT("[Restore] Rebind the first source"), View->Open(First.Get(), Edit)))
	{
		return false;
	}
	AddCommand(AfterModelQueue(*this, Drained, [this, Policy, View, First, Second]
	{
		TestTrue(TEXT("[Restore] The permission still exists"), Policy->bRegistered);
		TestTrue(TEXT("[Restore] The retired request reached neither source"), First->Requests.IsEmpty() && Second->Requests.IsEmpty());
		TestTrue(TEXT("[Restore] The retired write reached neither source"), First->Score == 0 && Second->Score == 0);
		View->Button->Click();
		TestTrue(TEXT("[Fresh] A fresh request succeeds"), First->Requests == TArray<float>{7.5f});
		TestEqual(TEXT("[Fresh] The following raw write still fails"), First->Score, 0);
	}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioNotifiedModelTest, "Folio.ViewModel.Notification",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioNotifiedModelTest::RunTest(const FString&)
{
	if (!FFolioModule::IsAvailable() || !FFolioModule::Get().IsRmlInitialised())
	{
		AddError(TEXT("RmlUi is not initialised, so no data model can be created."));
		return false;
	}

	FScopedContext Scope("FolioTest.Notification");
	if (!TestNotNull(TEXT("context"), Scope.Context))
	{
		return false;
	}

	TStrongObjectPtr<UFolioTestViewModel> Model(NewObject<UFolioTestViewModel>());

	FFolioObjectModel Bridge;
	if (!TestTrue(TEXT("mount"), Bridge.Mount(Scope.Context, TEXT("test"), Model.Get(), false)))
	{
		return false;
	}

	TestFalse(TEXT("a model nothing has touched reports no change"), Bridge.Tick());

	// The path under test. Polling is off, so nothing but the subscription can make this true.
	Model->SetScore(7);
	TestTrue(TEXT("a broadcast reaches the model"), Bridge.Tick());
	TestFalse(TEXT("and is consumed by the tick that saw it"), Bridge.Tick());

	Model->SetPlayerName(TEXT("Ripley"));
	TestTrue(TEXT("every bound field is subscribed, not only the first"), Bridge.Tick());

	// Writing the same value again broadcasts nothing, and a broadcast whose value did not move must
	// not report a change either - a document that redraws on every unchanged notification is the
	// bug this half of the check exists for.
	Model->SetScore(7);
	TestFalse(TEXT("an unchanged value is not a change"), Bridge.Tick());

	Model->BroadcastFieldValueChanged(UFolioTestViewModel::FFieldNotificationClassDescriptor::Score);
	TestFalse(TEXT("a broadcast with no value behind it is not a change"), Bridge.Tick());

	// A source that does not announce itself is invisible without polling. This is the distinction
	// that makes bPollEveryFrame worth having, so it is worth asserting rather than assuming.
	Model->SetScoreSilently(9);
	TestFalse(TEXT("a silent write is not seen without polling"), Bridge.Tick());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioPolledModelTest, "Folio.ViewModel.Polling",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioPolledModelTest::RunTest(const FString&)
{
	if (!FFolioModule::IsAvailable() || !FFolioModule::Get().IsRmlInitialised())
	{
		AddError(TEXT("RmlUi is not initialised, so no data model can be created."));
		return false;
	}

	FScopedContext Scope("FolioTest.Polling");
	if (!TestNotNull(TEXT("context"), Scope.Context))
	{
		return false;
	}

	TStrongObjectPtr<UFolioTestPlainModel> Plain(NewObject<UFolioTestPlainModel>());

	FFolioObjectModel Bridge;
	if (!TestTrue(TEXT("mount"), Bridge.Mount(Scope.Context, TEXT("plain"), Plain.Get(), true)))
	{
		return false;
	}

	// The sweep runs once at mount, so the first tick is already settled.
	TestFalse(TEXT("a settled model reports no change"), Bridge.Tick());

	Plain->Score = 9;
	TestTrue(TEXT("polling sees a write that announced nothing"), Bridge.Tick());
	TestFalse(TEXT("and settles again"), Bridge.Tick());

	Plain->PlayerName = TEXT("Ripley");
	TestTrue(TEXT("the sweep covers every field, not only the first"), Bridge.Tick());

	// Polling is a fallback, not an addition: a source that reports its own changes is never swept,
	// whatever the caller asked for. Otherwise every view model would pay for both.
	TStrongObjectPtr<UFolioTestViewModel> Notifying(NewObject<UFolioTestViewModel>());

	FFolioObjectModel Second;
	if (!TestTrue(TEXT("mount"), Second.Mount(Scope.Context, TEXT("notifying"), Notifying.Get(), true)))
	{
		return false;
	}

	Notifying->SetScoreSilently(9);
	TestFalse(TEXT("a notifying source is not polled even when asked"), Second.Tick());

	Notifying->SetScore(11);
	TestTrue(TEXT("and still reports what it announces"), Second.Tick());

	/*
	 * An FText binds as what it says rather than as how it was declared.
	 *
	 * Read through ExportTextItem - which is how everything that is not a number is read - a text
	 * carrying a namespace and a key exports as the whole NSLOCTEXT("ns", "key", "source")
	 * expression, and a document rendered that instead of the words. Two texts with the same
	 * contents under different keys are the same string to a reader, so nothing changed.
	 */
	Plain->Title = NSLOCTEXT("FolioTest", "Ready_A", "Ready");
	TestTrue(TEXT("a localised string is a change"), Bridge.Tick());

	Plain->Title = NSLOCTEXT("FolioTest", "Ready_B", "Ready");
	TestFalse(TEXT("an FText binds as its text, not as its declaration"), Bridge.Tick());

	Plain->Title = NSLOCTEXT("FolioTest", "Ready_B", "Steady");
	TestTrue(TEXT("and changing what it says is a change"), Bridge.Tick());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioArrayModelTest, "Folio.ViewModel.Arrays",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioArrayModelTest::RunTest(const FString&)
{
	if (!FFolioModule::IsAvailable() || !FFolioModule::Get().IsRmlInitialised())
	{
		AddError(TEXT("RmlUi is not initialised, so no data model can be created."));
		return false;
	}

	FScopedContext Scope("FolioTest.Arrays");
	if (!TestNotNull(TEXT("context"), Scope.Context))
	{
		return false;
	}

	TStrongObjectPtr<UFolioTestPlainModel> Plain(NewObject<UFolioTestPlainModel>());
	Plain->Party.Add({ TEXT("Ripley"), 1.0f });

	// A map alongside the arrays, because the mount has to keep binding the rest rather than give up
	// on a source that holds one.
	Plain->Unbindable.Add(TEXT("mode"), 2);

	FFolioObjectModel Bridge;
	if (!TestTrue(TEXT("mount"), Bridge.Mount(Scope.Context, TEXT("party"), Plain.Get(), true)))
	{
		return false;
	}

	TestFalse(TEXT("a settled model reports no change"), Bridge.Tick());

	// Length, which is what makes data-for rebuild rather than reuse rows against stale values.
	Plain->Party.Add({ TEXT("Hicks"), 0.5f });
	TestTrue(TEXT("an appended element is a change"), Bridge.Tick());
	TestFalse(TEXT("and settles"), Bridge.Tick());

	// A value inside an element, with the length unchanged. Mirroring per element is the only reason
	// this is visible at all.
	Plain->Party[1].Health = 0.25f;
	TestTrue(TEXT("a member of an element is a change"), Bridge.Tick());
	TestFalse(TEXT("and settles"), Bridge.Tick());

	Plain->Party[1].Health = 0.25f;
	TestFalse(TEXT("writing the same value is not a change"), Bridge.Tick());

	Plain->Party.RemoveAt(0);
	TestTrue(TEXT("a removed element is a change"), Bridge.Tick());

	// A shortened array leaves the removed rows' mirrors behind if they are not dropped, and the
	// following element then reads the value of the one that used to be after it.
	Plain->Party.Empty();
	TestTrue(TEXT("emptying is a change"), Bridge.Tick());
	TestFalse(TEXT("and an empty array settles"), Bridge.Tick());

	// An array of scalars has no members to address, and binds as the values themselves.
	Plain->Tags.Add(TEXT("payload"));
	TestTrue(TEXT("an array of strings is bound too"), Bridge.Tick());

	Plain->Tags[0] = TEXT("koth");
	TestTrue(TEXT("and its elements are mirrored"), Bridge.Tick());
	TestFalse(TEXT("and settle"), Bridge.Tick());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioNestedRowTest, "Folio.ViewModel.NestedRows",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioNestedRowTest::RunTest(const FString&)
{
	if (!FFolioModule::IsAvailable() || !FFolioModule::Get().IsRmlInitialised())
	{
		AddError(TEXT("RmlUi is not initialised, so no data model can be created."));
		return false;
	}

	FScopedContext Scope("FolioTest.NestedRows");
	if (!TestNotNull(TEXT("context"), Scope.Context))
	{
		return false;
	}

	TStrongObjectPtr<UFolioTestPlainModel> Plain(NewObject<UFolioTestPlainModel>());
	Plain->Party.Add({ TEXT("Ripley"), 1.0f, { TEXT("LMB") } });

	FFolioObjectModel Bridge;
	if (!TestTrue(TEXT("mount"), Bridge.Mount(Scope.Context, TEXT("party"), Plain.Get(), true)))
	{
		return false;
	}

	Rml::ElementDocument* Document = Scope.Context->LoadDocumentFromMemory(
		"<rml><body data-model=\"party\"><div data-for=\"p : Party\"><span class=\"cap\">{{ p.Glyph.Cap }}</span></div></body></rml>");
	if (!TestNotNull(TEXT("document"), Document))
	{
		return false;
	}

	const auto CapText = [&Scope, Document]()
	{
		Scope.Context->Update();
		Rml::ElementList Caps;
		Document->GetElementsByClassName(Caps, "cap");
		return Caps.empty() ? FString() : FString(Caps[0]->GetInnerRML().c_str());
	};

	TestEqual(TEXT("a struct inside a row is reachable by member"), CapText(), TEXT("LMB"));

	Plain->Party[0].Glyph.Cap = TEXT("RT");
	TestTrue(TEXT("a member of a nested struct is a change"), Bridge.Tick());
	TestEqual(TEXT("and reaches the document"), CapText(), TEXT("RT"));

	Document->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioNestedListTest, "Folio.ViewModel.NestedLists",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioNestedListTest::RunTest(const FString&)
{
	if (!FFolioModule::IsAvailable() || !FFolioModule::Get().IsRmlInitialised())
	{
		AddError(TEXT("RmlUi is not initialised, so no data model can be created."));
		return false;
	}

	FScopedContext Scope("FolioTest.NestedLists");
	if (!TestNotNull(TEXT("context"), Scope.Context))
	{
		return false;
	}

	TStrongObjectPtr<UFolioTestPlainModel> Plain(NewObject<UFolioTestPlainModel>());
	FFolioTestRow& Ripley = Plain->Party.AddDefaulted_GetRef();
	Ripley.Name = TEXT("Ripley");
	Ripley.Slots = { { TEXT("A") }, { TEXT("B") } };
	Ripley.Tags = { TEXT("x") };
	FFolioTestRow& Hicks = Plain->Party.AddDefaulted_GetRef();
	Hicks.Name = TEXT("Hicks");
	Hicks.Slots = { { TEXT("C") } };

	FFolioObjectModel Bridge;
	if (!TestTrue(TEXT("mount"), Bridge.Mount(Scope.Context, TEXT("party"), Plain.Get(), true)))
	{
		return false;
	}

	Rml::ElementDocument* Document = Scope.Context->LoadDocumentFromMemory(
		"<rml><body data-model=\"party\">"
		"<div data-for=\"p : Party\"><span class=\"count\">{{ p.Slots.size }}</span>"
		"<span class=\"slot\" data-for=\"s : p.Slots\">{{ p.Name }}:{{ s.Cap }}</span>"
		"<span class=\"tag\" data-for=\"t : p.Tags\">{{ t }}</span></div>"
		"</body></rml>");
	if (!TestNotNull(TEXT("document"), Document))
	{
		return false;
	}

	const auto Texts = [&Scope, Document](const char* Class)
	{
		Scope.Context->Update();
		Rml::ElementList Found;
		Document->GetElementsByClassName(Found, Class);
		TArray<FString> Out;
		for (Rml::Element* Element : Found)
		{
			// data-for keeps its template in the tree, hidden and empty.
			const FString Text = UTF8_TO_TCHAR(Element->GetInnerRML().c_str());
			if (!Text.IsEmpty())
			{
				Out.Add(Text);
			}
		}
		return FString::Join(Out, TEXT(" "));
	};

	TestEqual(TEXT("a list inside a row is iterated, each row its own"), Texts("slot"), TEXT("Ripley:A Ripley:B Hicks:C"));
	TestEqual(TEXT("a list of scalars inside a row reads as its elements"), Texts("tag"), TEXT("x"));
	TestEqual(TEXT("and its length is readable"), Texts("count"), TEXT("2 1"));

	Plain->Party[1].Slots.Add({ TEXT("D") });
	TestTrue(TEXT("a list inside a row growing is a change"), Bridge.Tick());
	TestEqual(TEXT("and the new element reaches the document"), Texts("slot"), TEXT("Ripley:A Ripley:B Hicks:C Hicks:D"));

	Plain->Party[0].Slots.Reset();
	TestTrue(TEXT("emptying it is a change"), Bridge.Tick());
	TestEqual(TEXT("and its elements leave"), Texts("slot"), TEXT("Hicks:C Hicks:D"));

	Document->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioModelLifetimeTest, "Folio.ViewModel.Lifetime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioModelLifetimeTest::RunTest(const FString&)
{
	if (!FFolioModule::IsAvailable() || !FFolioModule::Get().IsRmlInitialised())
	{
		AddError(TEXT("RmlUi is not initialised, so no data model can be created."));
		return false;
	}

	FScopedContext Scope("FolioTest.Lifetime");
	if (!TestNotNull(TEXT("context"), Scope.Context))
	{
		return false;
	}

	TStrongObjectPtr<UFolioTestViewModel> Model(NewObject<UFolioTestViewModel>());

	{
		FFolioObjectModel Bridge;
		if (!TestTrue(TEXT("mount"), Bridge.Mount(Scope.Context, TEXT("test"), Model.Get(), false)))
		{
			return false;
		}
	}

	// The subscription outliving the model would call a lambda holding a dangling `this`. It is the
	// failure this whole path is most likely to produce and the one least likely to be noticed, since
	// the freed memory usually still reads as something plausible.
	Model->SetScore(11);
	TestEqual(TEXT("the source is still writable after its model is gone"), Model->Score, 11);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioRetiredDeliveryTest, "Folio.ViewModel.RetiredActionsStayCancelledAfterRebinding",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioRetiredDeliveryTest::RunTest(const FString&)
{
	if (!TestTrue(TEXT("RmlUi is ready"), FFolioModule::Get().IsRmlInitialised()))
	{
		return false;
	}

	TStrongObjectPtr<UFolioTestViewModel> First(NewObject<UFolioTestViewModel>());
	TStrongObjectPtr<UFolioTestViewModel> Second(NewObject<UFolioTestViewModel>());
	TSharedPtr<FModelClick> View = MakeShared<FModelClick>();
	if (!TestTrue(TEXT("initial binding"), View->Open(First.Get())))
	{
		return false;
	}
	const TSharedRef<bool> Drained = View->QueueClick();
	TestEqual(TEXT("No property is changed on the worker"), First->Score, 0);
	TestEqual(TEXT("No command runs on the worker"), First->Confirmations, 0);

	View.Reset();
	TestEqual(TEXT("Retiring releases every field subscription"), First->ListenerCount(), 0);
	{
		FModelClick Replacement;
		if (!TestTrue(TEXT("replacement binding"), Replacement.Open(Second.Get())))
		{
			return false;
		}
	}
	View = MakeShared<FModelClick>();
	if (!TestTrue(TEXT("rebound to the original object"), View->Open(First.Get())))
	{
		return false;
	}

	AddCommand(AfterModelQueue(*this, Drained, [this, View, First, Second]
	{
		TestEqual(TEXT("The old write stays cancelled"), First->Score, 0);
		TestEqual(TEXT("The old command stays cancelled"), First->Confirmations, 0);
		TestEqual(TEXT("The replacement receives no write"), Second->Score, 0);
		TestEqual(TEXT("The replacement receives no command"), Second->Confirmations, 0);
		View->Button->Click();
		TestEqual(TEXT("A fresh write is synchronous"), First->Score, 7);
		TestEqual(TEXT("A fresh command arrives once"), First->Confirmations, 1);
		TestTrue(TEXT("Synchronous game code sees the active dispatch"), First->bConfirmedDuringDispatch);
		TestFalse(TEXT("The dispatch ends when the event returns"), FFolioObjectModel::IsDispatching());
	}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioCoveredDeliveryTest, "Folio.ViewModel.CoverCancelsActionsAndKeepsNotifications",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioCoveredDeliveryTest::RunTest(const FString&)
{
	if (!TestTrue(TEXT("RmlUi is ready"), FFolioModule::Get().IsRmlInitialised()))
	{
		return false;
	}

	const auto View = MakeShared<FModelClick>();
	TStrongObjectPtr<UFolioTestViewModel> Source(NewObject<UFolioTestViewModel>());
	if (!TestTrue(TEXT("binding"), View->Open(Source.Get())))
	{
		return false;
	}
	TestTrue(TEXT("An identical assignment matches"), View->Model.Matches(Source.Get(), false));
	TestFalse(TEXT("A different polling request changes identity"), View->Model.Matches(Source.Get(), true));
	const TSharedRef<bool> BeforeCover = View->QueueClick();
	View->Model.SetActive(false);
	View->Button->Click();
	View->Model.SetActive(false);
	View->QueueClick();
	TestEqual(TEXT("A covered command is ignored"), Source->Confirmations, 0);
	TestEqual(TEXT("A covered write is ignored"), Source->Score, 0);
	Source->SetScore(3);
	TestTrue(TEXT("Notifications continue under cover"), View->Model.Tick());
	View->Model.SetActive(true);

	AddCommand(AfterModelQueue(*this, BeforeCover, [this, View, Source]
	{
		TestEqual(TEXT("The old write did not replace the new score"), Source->Score, 3);
		TestEqual(TEXT("The old command was cancelled"), Source->Confirmations, 0);
		const TSharedRef<bool> Fresh = View->QueueClick();
		TestEqual(TEXT("The fresh write waits for the game thread"), Source->Score, 3);
		TestEqual(TEXT("The fresh command waits for the game thread"), Source->Confirmations, 0);
		View->Model.SetActive(true);
		AddCommand(AfterModelQueue(*this, Fresh, [this, View, Source]
		{
			TestEqual(TEXT("A new write arrives"), Source->Score, 7);
			TestTrue(TEXT("The deferred write wakes the document"), View->Model.Tick());
			TestEqual(TEXT("A new command arrives once"), Source->Confirmations, 1);
			TestFalse(TEXT("A deferred command runs outside the event stack"), Source->bConfirmedDuringDispatch);
		}));
	}));
	return true;
}

#endif
