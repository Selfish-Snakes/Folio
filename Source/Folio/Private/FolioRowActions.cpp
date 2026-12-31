#include "FolioRowActions.h"

#include "FolioAsyncUpdate.h"
#include "FolioCommandPolicy.h"
#include "UObject/UnrealType.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Plugin.h>
#include <RmlUi/Core/StringUtilities.h>

namespace
{
	using Rml::StringUtilities::StripWhitespace;

	bool IsRowIdentifier(const Rml::String& Name)
	{
		const auto Letter = [](const char C) { return (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z'); };
		if (Name.empty() || !Letter(Name.front())) { return false; }
		for (const char C : Name)
		{
			if (!Letter(C) && C != '_' && (C < '0' || C > '9')) { return false; }
		}
		return true;
	}

	struct FRowScope
	{
		Rml::String Alias;
		Rml::String Index;
		Rml::String List;

		bool Parse(const Rml::String& Loop)
		{
			const auto Colon = Loop.find(':');
			if (Colon == Rml::String::npos) { return false; }
			const auto Names = Loop.substr(0, Colon);
			const auto Comma = Names.find(',');
			Alias = StripWhitespace(Names.substr(0, Comma));
			Index = Comma == Rml::String::npos ? "it_index" : StripWhitespace(Names.substr(Comma + 1));
			List = StripWhitespace(Loop.substr(Colon + 1));
			return IsRowIdentifier(Alias) && IsRowIdentifier(Index) && IsRowIdentifier(List)
				&& Alias != Index && Alias != "true" && Alias != "false";
		}
	};

	// RmlUi removes data-for from each clone. Preserve its declaration and let RmlUi itself
	// resolve the alias at press time. Neither the child number nor a displayed ID is a row key.
	class FRowTemplates final : public Rml::Plugin
	{
	public:
		TMap<FString, int32> ActiveLists;

		virtual int GetEventClasses() override { return EVT_ELEMENT; }

		virtual void OnElementCreate(Rml::Element* Element) override
		{
			if (ActiveLists.IsEmpty() || !Element->HasAttribute("data-for")) { return; }
			const auto Loop = Element->GetAttribute("data-for", Rml::String());
			Element->SetAttribute("folio-row-scope", Loop);
			if (FRowScope Scope; Scope.Parse(Loop) && ActiveLists.Contains(Folio::ToFString(Scope.List)))
			{
				Element->SetAttribute("data-event-foliocapture", "FolioCapture(" + Scope.Alias + ")");
			}
		}
	};

	FRowTemplates RowTemplates;

	uint64 OccurrenceOf(const Rml::VariantList& Args)
	{
		return Args.size() == 1 && Args.front().GetType() == Rml::Variant::UINT64
			? Args.front().GetReference<uint64_t>() : 0;
	}

	bool ParseRowCall(Rml::String Call, const Rml::String& Alias, Rml::String& Method)
	{
		Call = StripWhitespace(Call);
		if (!Call.empty() && Call.back() == ';')
		{
			Call.pop_back();
			Call = StripWhitespace(Call);
		}
		const auto Open = Call.find('(');
		if (Open == Rml::String::npos || Call.back() != ')') { return false; }
		Method = StripWhitespace(Call.substr(0, Open));
		return IsRowIdentifier(Method) && StripWhitespace(Call.substr(Open + 1, Call.size() - Open - 2)) == Alias;
	}

	Rml::Element* FindRowScope(Rml::Element* Button, FRowScope& Scope)
	{
		Rml::Element* Clone = nullptr;
		for (auto* Node = Button; Node && Node->GetDataModel() == Button->GetDataModel(); Node = Node->GetParentNode())
		{
			for (const auto& [Name, Value] : Node->GetAttributes())
			{
				if (Name.starts_with("data-alias-")) { return nullptr; }
			}
			if (Node->HasAttribute("folio-row-scope"))
			{
				FRowScope Current;
				if (!Current.Parse(Node->GetAttribute("folio-row-scope", Rml::String()))) { return nullptr; }
				if (!Clone)
				{
					Clone = Node;
					Scope = MoveTemp(Current);
				}
				else if (Current.Alias == Scope.Alias || Current.Index == Scope.Alias
					|| Current.Alias == Scope.List || Current.Index == Scope.List)
				{
					return nullptr;
				}
			}
			if (Node->HasAttribute("data-model")) { break; }
		}
		return Clone;
	}
}

void FFolioRowActions::Register() { Rml::RegisterPlugin(&RowTemplates); }
void FFolioRowActions::Unregister() { Rml::UnregisterPlugin(&RowTemplates); }

TSharedPtr<FFolioRowActions> FFolioRowActions::Mount(Rml::Context* Context, Rml::DataModelConstructor& Constructor,
	FFolioObjectModel& Model)
{
	TSharedPtr<FFolioRowActions> Actions = MakeShared<FFolioRowActions>();
	const TWeakPtr<FFolioRowActions> Weak = Actions;
	TSet<FName> Bound;
	for (int32 Index = 0; Index < Model.ArrayFields.Num(); ++Index)
	{
		const auto& Field = *Model.ArrayFields[Index];
		const auto* Object = CastField<FObjectProperty>(Field.Property->Inner);
		if (!Object) { continue; }
		for (const auto& [Method, Parameters] : FFolioCommandPolicy::GetCommands(Object->PropertyClass))
		{
			if (!Parameters.IsEmpty() || FFolioCommandPolicy::Find(Model.Source->GetClass(), Method)) { continue; }
			if (!Bound.Contains(Method))
			{
				if (!Constructor.BindEventCallback(Folio::ToRmlString(Method.ToString()),
					[Weak, Method](Rml::DataModelHandle, const Rml::Event& Event, const Rml::VariantList& Args)
					{
						if (const auto Self = Weak.Pin()) { Self->Click(Method, Event, Args); }
					}))
				{
					continue;
				}
				Bound.Add(Method);
			}
			Actions->Lists.AddUnique(Index);
		}
	}
	if (Bound.IsEmpty() || !Constructor.BindEventCallback("FolioCapture",
		[Weak](Rml::DataModelHandle, const Rml::Event& Event, const Rml::VariantList& Args)
		{
			const auto Self = Weak.Pin();
			if (Self && Self->Capturing && Self->Capturing == Event.GetCurrentElement() && Event.GetType() == "foliocapture")
			{
				Self->Captured = OccurrenceOf(Args);
			}
		}))
	{
		return nullptr;
	}

	for (const int32 Index : Actions->Lists)
	{
		++RowTemplates.ActiveLists.FindOrAdd(Folio::ToFString(Model.ArrayFields[Index]->Name));
	}
	Actions->Owner = &Model;
	Actions->Variables = &Rml::Detail::DataModelConstructorAccessor::GetAllVariables(Constructor);
	Actions->Root = Context->GetRootElement()->GetObserverPtr();
	Actions->Root->AddEventListener(Rml::EventId::Mousedown, Actions.Get(), true);
	Actions->Root->AddEventListener(Rml::EventId::Focus, Actions.Get(), true);
	return Actions;
}

void FFolioRowActions::SetActive(const bool bEnabled)
{
	bActive = bEnabled;
	++Generation;
	Button.reset();
	Press = {};
}

void FFolioRowActions::Retire()
{
	if (!Owner) { return; }
	SetActive(false);
	for (const int32 Index : Lists)
	{
		const FString Name = Folio::ToFString(Owner->ArrayFields[Index]->Name);
		if (--RowTemplates.ActiveLists.FindChecked(Name) == 0) { RowTemplates.ActiveLists.Remove(Name); }
	}
	Owner = nullptr;
	if (Root)
	{
		Root->RemoveEventListener(Rml::EventId::Mousedown, this, true);
		Root->RemoveEventListener(Rml::EventId::Focus, this, true);
	}
}

void FFolioRowActions::ProcessEvent(Rml::Event& Event)
{
	const bool bFocus = Event.GetId() == Rml::EventId::Focus;
	if (!bFocus)
	{
		Button.reset();
		Press = {};
		if (Event.GetParameter("button", -1) != 0) { return; }
	}
	if (!bActive || !IsInGameThread()) { return; }
	auto* Target = Event.GetTargetElement();
	if (!Target || !Target->GetDataModel()) { return; }
	const auto& Fields = Rml::Detail::DataModelConstructorAccessor::GetAllVariables(Rml::DataModelConstructor(Target->GetDataModel()));
	if (&Fields != Variables) { return; }
	auto* Control = Target;
	while (Control && !Control->HasAttribute("data-event-click"))
	{
		Control = Control->GetParentNode();
	}
	if (!Control || Control->GetDataModel() != Target->GetDataModel()) { return; }

	FRowScope Scope;
	auto* Clone = FindRowScope(Control, Scope);
	Rml::String Method;
	if (!Clone || Fields.find(Scope.Alias) != Fields.end()
		|| !ParseRowCall(Control->GetAttribute("data-event-click", Rml::String()), Scope.Alias, Method))
	{
		return;
	}
	Captured = 0;
	{
		TGuardValue Guard(Capturing, Clone);
		Clone->DispatchEvent("foliocapture", {}, false, false);
	}
	if (!Captured) { return; }

	for (const int32 Index : Lists)
	{
		const auto& List = *Owner->ArrayFields[Index];
		if (List.Name != Scope.List) { continue; }
		const auto Position = List.Rows.IndexOfByPredicate([this](const auto& Row) { return Row->Occurrence == Captured; });
		FPress Candidate{ Index, Position, Captured, List.MirroredRevision, Generation,
			FName(*Folio::ToFString(Method), FNAME_Find), {} };
		const UObject* Row = Resolve(Candidate);
		if (!Row) { return; }
		auto Identity = FFolioCommandPolicy::GetRowIdentity(*Row);
		if (!Identity) { return; }
		Candidate.Identity = MoveTemp(*Identity);
		if (bFocus)
		{
			Selection = MoveTemp(Candidate);
			Focused = Target->GetObserverPtr();
		}
		else
		{
			Press = MoveTemp(Candidate);
			Button = Control->GetObserverPtr();
		}
		return;
	}
}

void FFolioRowActions::ReconcileFocus()
{
	if (!Focused || !Root || Root->GetFocusLeafNode() != Focused.get()) { return; }

	// A list edit elsewhere need not disturb the current selection. The press itself keeps
	// its original revision and is always cancelled on a structural notification.
	Selection.Revision = Owner->ArrayFields[Selection.List]->MirroredRevision;
	if (const UObject* Row = Resolve(Selection))
	{
		const auto Key = FFolioCommandPolicy::GetRowIdentity(*Row);
		if (Key && Key->Equals(Selection.Identity, ESearchCase::CaseSensitive)) { return; }
	}
	Focused->Blur();
	Focused.reset();
}

void FFolioRowActions::Click(const FName Method, const Rml::Event& Event, const Rml::VariantList& Arguments)
{
	if (!Button || Button.get() != Event.GetCurrentElement() || Event.GetId() != Rml::EventId::Click) { return; }
	Button.reset();
	if (Method != Press.Method || OccurrenceOf(Arguments) != Press.Occurrence) { return; }

	// The queued work owns no elements, fields or strong object references.
	Folio::Async::RunOnGameThread([Weak = AsWeak(), Action = MoveTemp(Press)]
	{
		if (const auto Self = Weak.Pin()) { Self->Deliver(Action); }
	});
}

UObject* FFolioRowActions::Resolve(const FPress& Action) const
{
	if (!Owner || !bActive || Generation != Action.Generation || !Owner->Source.IsValid()) { return nullptr; }
	const auto& List = *Owner->ArrayFields[Action.List];
	if (List.Revision.load() != Action.Revision || !List.Rows.IsValidIndex(Action.Position)) { return nullptr; }
	const auto& Row = *List.Rows[Action.Position];
	if (Row.Occurrence != Action.Occurrence) { return nullptr; }
	UObject* Object = Row.Source.Get();
	const auto* Declared = CastFieldChecked<FObjectProperty>(List.Property->Inner);
	if (!Object || Object->GetClass() != Declared->PropertyClass) { return nullptr; }
	// A plain source can change between polls. Check the real slot even if no notification fired.
	FScriptArrayHelper Live(List.Property, List.Property->ContainerPtrToValuePtr<void>(Owner->Source.Get()));
	if (!Live.IsValidIndex(Action.Position) || Declared->GetObjectPropertyValue(Live.GetRawPtr(Action.Position)) != Object)
	{
		return nullptr;
	}
	const auto* Command = FFolioCommandPolicy::Find(Object->GetClass(), Action.Method);
	return Command && Command->Parameters.IsEmpty() ? Object : nullptr;
}

void FFolioRowActions::Deliver(const FPress& Action) const
{
	UObject* Object = Resolve(Action);
	if (!Object) { return; }
	const auto Key = FFolioCommandPolicy::GetRowIdentity(*Object);
	if (Key && Key->Equals(Action.Identity, ESearchCase::CaseSensitive))
	{
		FFolioObjectModel::InvokeRow(Object, Object->FindFunction(Action.Method));
	}
}
