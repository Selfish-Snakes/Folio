#include "FolioDocumentHost.h"

#include "FolioAccessibilityLibrary.h"

#include "FolioDataModel.h"
#include "FolioDocumentPath.h"
#include "FolioInsights.h"
#include "FolioInvalidation.h"
#include "FolioLocalization.h"
#include "FolioModule.h"
#include "FolioObjectModel.h"
#include "FolioPresentation.h"
#include "FolioReload.h"
#include "FolioRenderInterface.h"
#include "FolioRmlUi.h"
#include "FolioThreading.h"

#include "Async/Async.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"

#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/MeshUtilities.h>

namespace
{
	/**
	 * Every live host, and the themes that are on.
	 *
	 * A theme is per-context in RmlUi, so switching one means walking every context; and a context
	 * created afterwards has to be told too, or a document loaded after the switch comes up in the
	 * wrong theme. Keeping both here is what makes the setting global rather than per-document.
	 */
	TArray<FFolioDocumentHost*> LiveHosts;
	TSet<FName> ActiveThemes;
}

FFolioDocumentHost::FFolioDocumentHost()
{
	// A machine poked from code, or one waiting out a timer, has to bring an idle document back.
	Machines.OnWake = [this]() { MarkDirty(TEXT("state machine")); };

	Machines.OnStateChanged = [this](const std::string& Machine, const std::string& From, const std::string& To)
	{
		if (OnMachineStateChanged)
		{
			OnMachineStateChanged(UTF8_TO_TCHAR(Machine.c_str()), UTF8_TO_TCHAR(From.c_str()), UTF8_TO_TCHAR(To.c_str()));
		}
	};

	// Only states that ask with `announce:` reach here, so a state change is never read out unasked.
	Machines.OnAnnounce = [](const std::string& Text, bool)
	{
		UFolioAccessibilityLibrary::Announce(UTF8_TO_TCHAR(Text.c_str()));
	};
}

FFolioDocumentHost::~FFolioDocumentHost()
{
	Destroy();
}

bool FFolioDocumentHost::Create(const TCHAR* Label, const FIntPoint InSize)
{
	FOLIO_RML_SCOPE();

	if (Context || !FFolioModule::Get().IsRmlInitialised())
	{
		return false;
	}

	bInputSuspended = !bInputEnabled;
	Size = FIntPoint(FMath::Max(1, InSize.X), FMath::Max(1, InSize.Y));

	static int32 ContextCounter = 0;
	const Rml::String Name = Folio::ToRmlString(
		FString::Printf(TEXT("folio_%s_%d"), Label, ContextCounter++));

	Context = Rml::CreateContext(Name, Rml::Vector2i(Size.X, Size.Y));
	if (!Context)
	{
		UE_LOG(LogFolio, Error, TEXT("could not create an RmlUi context"));
		return false;
	}

	// A context created after the setting was turned on has to be told, the same as a theme.
	Folio::Presentation::ApplyToContext(Context);

	// Applied before anything loads, so a document never renders a frame in the wrong theme.
	for (const FName Theme : GetActiveThemes())
	{
		Context->ActivateTheme(Folio::ToRmlString(Theme.ToString()), true);
	}

	LiveHosts.AddUnique(this);

	InputModel.OnChanged = [this] { MarkDirty(TEXT("input device or confirm button")); };
	InputModel.Create(Context);
	return true;
}

void FFolioDocumentHost::SetTheme(const FName Theme, const bool bActive)
{
	FOLIO_RML_SCOPE();

	// A settings screen applies every option on every change, and each theme switch restyles and redraws every open document.
	if (IsThemeActive(Theme) == bActive)
	{
		return;
	}

	if (bActive)
	{
		ActiveThemes.Add(Theme);
	}
	else
	{
		ActiveThemes.Remove(Theme);
	}

	const Rml::String Name = Folio::ToRmlString(Theme.ToString());
	for (FFolioDocumentHost* Host : LiveHosts)
	{
		if (Host->Context)
		{
			Host->Context->ActivateTheme(Name, bActive);

			// A media query changing is not something RmlUi reports as a change, so without this a
			// settled document keeps the look it already had until something else disturbs it.
			Host->MarkDirty(TEXT("theme"));
		}
	}
}

bool FFolioDocumentHost::IsThemeActive(const FName Theme)
{
	return ActiveThemes.Contains(Theme);
}

const TSet<FName>& FFolioDocumentHost::GetActiveThemes()
{
	return ActiveThemes;
}

const TArray<FFolioDocumentHost*>& FFolioDocumentHost::GetLiveHosts()
{
	return LiveHosts;
}

FFolioDocumentHost* FFolioDocumentHost::FindHost(const Rml::Context* InContext)
{
	if (!InContext)
	{
		return nullptr;
	}
	for (FFolioDocumentHost* Host : LiveHosts)
	{
		if (Host->Context == InContext)
		{
			return Host;
		}
	}
	return nullptr;
}

void FFolioDocumentHost::ApplyTextScale(const float DpRatio)
{
	if (!Document)
	{
		return;
	}

	const float Scale = Folio::Presentation::GetTextScale();
	const uint32 Revision = Folio::Presentation::GetRevision();

	// The authored size, captured once per document, before anything has been written over it. Held in
	// dp rather than pixels so that a window resize - which moves the dp ratio and nothing else - does
	// not need it captured again.
	if (BaseFontSizeDp <= 0.0f)
	{
		if (!bLaidOut || DpRatio <= KINDA_SMALL_NUMBER)
		{
			return;
		}

		BaseFontSizeDp = Document->GetComputedValues().font_size() / DpRatio;
		if (BaseFontSizeDp <= 0.0f)
		{
			return;
		}
	}

	if (Revision == PresentationRevision)
	{
		return;
	}

	PresentationRevision = Revision;

	if (FMath::IsNearlyEqual(Scale, 1.0f))
	{
		// Removed rather than set back, so the stylesheet is what decides the size again. A document
		// reloaded at scale 1 should be indistinguishable from one that was never scaled.
		Document->RemoveProperty("font-size");
	}
	else
	{
		Document->SetProperty("font-size",
			Rml::String(TCHAR_TO_UTF8(*FString::Printf(TEXT("%fdp"), BaseFontSizeDp * Scale))));
	}

	MarkDirty(TEXT("text scale"));
}

void FFolioDocumentHost::Destroy()
{
	FOLIO_RML_SCOPE();

	if (!Context)
	{
		return;
	}

	PendingChanges.Reset();
	bLoadPending = false;
	bHidingDocument = false;
	bDocumentHidden = false;
	SuppressedModels.Reset();

	// A host can outlive the module. Once Rml::Shutdown has run, every context is already destroyed
	// and its name is no longer in RmlUi's map, so looking one up walks freed memory - which surfaces
	// as a crash inside robin_hood's hash table on editor close.
	if (!FFolioModule::IsAvailable() || !FFolioModule::Get().IsRmlInitialised())
	{
		// Safe with RmlUi already down: the document is observed, so this drops a null rather than
		// unregistering from a freed element.
		Behaviours.Detach();
		Machines.Detach();

		InputModel.Release();
		LiveHosts.RemoveSingle(this);
		ObjectModels.Empty();
		DataModels.Empty();
		Context = nullptr;
		Document = nullptr;
		return;
	}

	for (const auto& Model : ObjectModels)
	{
		Model->SetActive(false);
	}
	if (Document && OnDocumentClosing)
	{
		OnDocumentClosing();
	}

	Behaviours.Detach();
	Machines.Detach();

	// Closing a document is deferred until the next Update, so the context has to outlive the close.
	// Removing the context destroys everything in it outright, which is what we want.
	InputModel.Release();
	Document = nullptr;
	// Order preserved rather than swapped away: the review cursor reads the newest document first,
	// which is what puts a modal ahead of the screen behind it.
	LiveHosts.RemoveSingle(this);
	Rml::RemoveContext(Context->GetName());
	ObjectModels.Empty();
	Context = nullptr;
	DataModels.Empty();
}

void FFolioDocumentHost::SetSize(const FIntPoint InSize)
{
	FOLIO_RML_SCOPE();

	const FIntPoint Clamped(FMath::Max(1, InSize.X), FMath::Max(1, InSize.Y));
	if (Clamped == Size || !Context)
	{
		return;
	}

	Size = Clamped;
	Context->SetDimensions(Rml::Vector2i(Size.X, Size.Y));

	// A resize re-evaluates @media and every vw/vh unit, so it is a change even though nothing in the
	// document moved on its own.
	MarkDirty(TEXT("resized"));
}

void FFolioDocumentHost::SetReferencer(const UObject* InReferencer)
{
	Referencer = InReferencer;
}

TOptional<FVector2D> FFolioDocumentHost::GetElementSize(const FString& ElementId) const
{
	FOLIO_RML_SCOPE();
	if (Document && IsLaidOut())
	{
		if (Rml::Element* Element = Document->GetElementById(Folio::ToRmlString(ElementId)))
		{
			return FVector2D(Element->GetOffsetWidth(), Element->GetOffsetHeight());
		}
	}
	return {};
}

void FFolioDocumentHost::CloseDocument()
{
	if (Document)
	{
		// Before the close, not after: whatever is listening on this document has to be told while its
		// elements still exist.
		if (OnDocumentClosing)
		{
			OnDocumentClosing();
		}

		Behaviours.Detach();
		Machines.Detach();
		// Unloaded rather than closed: a replaced document goes at once, without playing its exit-animations.
		InputModel.SetDocument(nullptr);
		Context->UnloadDocument(Document);
		// Unloading is deferred to the next update; without this the old document is still alive when the
		// new one loads and both would render.
		Context->Update();
		Document = nullptr;
		SizedDocument = nullptr;
		bLaidOut = false;
	}
}

void FFolioDocumentHost::LoadDocument(const FString& RelativePath)
{
	FOLIO_RML_SCOPE();

	// Until the new one has been through an update it has no computed styles, and drawing it would
	// be a frame of RmlUi's defaults rather than the author's.
	bLaidOut = false;

	// A different document is a different stylesheet, so whatever the last one was authored at says
	// nothing about this one.
	BaseFontSizeDp = 0.0f;
	PresentationRevision = 0;

	if (!Context)
	{
		return;
	}

	if (FFolioObjectModel::IsDispatching())
	{
		DocumentPath = RelativePath;
		bLoadPending = true;
		SuspendInput();
		MarkDirty(TEXT("document pending"));
		return;
	}

	const bool bReplacing = Document && IsInputActive();
	if (bReplacing)
	{
		SuspendInput();
	}
	ON_SCOPE_EXIT
	{
		if (bReplacing)
		{
			ResumeInput();
		}
	};
	CloseDocument();
	DocumentPath = RelativePath;
	if (RelativePath.IsEmpty())
	{
		return;
	}

	// Reopening a document is what anyone does after editing its art, so this is the moment to notice
	// that a file on disk has moved on. RmlUi caches a texture by path forever otherwise, and a
	// re-baked atlas keeps rendering as it was until the editor restarts.
	if (FFolioModule::IsAvailable())
	{
		if (FFolioRenderInterface* Renderer = FFolioModule::Get().GetRenderInterface())
		{
			if (const int32 Reloaded = Renderer->ReloadChangedTextures())
			{
				UE_LOG(LogFolio, Log, TEXT("reloaded %d changed texture(s)"), Reloaded);
			}
		}
	}

	// Checked before the load rather than after it, so "the file is not there" is told apart from "the
	// file is there and did not parse". Both render nothing, and guessing which is the whole problem.
	if (!UFolioDocumentPathLibrary::DocumentExists(RelativePath))
	{
		UFolioDocumentPathLibrary::ReportMissingDocument(RelativePath, TEXT("Folio"), Referencer.Get());
		return;
	}

	if (!PrepareDataModels(RelativePath))
	{
		return;
	}

	Document = Context->LoadDocument(Folio::ToRmlString(RelativePath));
	SizedDocument = nullptr;
	if (!Document)
	{
		UE_LOG(LogFolio, Error, TEXT("could not load document '%s': it exists but did not parse"), *RelativePath);
		return;
	}

	// Before the first update, so translated text is laid out rather than reflowed a frame later. Data
	// views already exist by now - they are built as the markup is parsed - which is what lets the pass
	// recognise a bound element and leave it alone.
	Folio::Loc::ApplyToDocument(Document, RelativePath);

	if (!bDocumentHidden)
	{
		Document->Show();
	}
	InputModel.SetDocument(Document);
	Behaviours.Attach(Document);
	Machines.Attach(Document);

	if (OnDocumentLoaded)
	{
		OnDocumentLoaded(Document);
	}

	MarkDirty(TEXT("document loaded"));
	UE_LOG(LogFolio, Log, TEXT("loaded '%s'"), *RelativePath);
}

void FFolioDocumentHost::ReloadDocument()
{
	FOLIO_RML_SCOPE();

	if (!Context || DocumentPath.IsEmpty())
	{
		return;
	}

	if (FFolioObjectModel::IsDispatching())
	{
		LoadDocument(DocumentPath);
		return;
	}

	const Folio::Reload::FDocumentState State = Folio::Reload::CaptureDocumentState(Context, Document);

	// Without clearing these, an edited stylesheet reached through @import is served from cache and the
	// reload appears to do nothing at all.
	Rml::Factory::ClearStyleSheetCache();
	Rml::Factory::ClearTemplateCache();
	Rml::ReleaseTextures();
	Rml::ReleaseCompiledGeometry();

	LoadDocument(DocumentPath);
	if (!Document)
	{
		return;
	}

	// Layout has to exist before focus and scroll can be put back, and the restore itself changes both,
	// so the state lands one update later.
	Context->Update();
	Folio::Reload::RestoreDocumentState(Document, State);
	Context->Update();
}

bool FFolioDocumentHost::SetMachineInput(const FString& Machine, const FString& Input, const FString& Value)
{
	FOLIO_RML_SCOPE();

	return Machines.SetInput(Folio::ToRmlString(Machine), Folio::ToRmlString(Input), Folio::ToRmlString(Value));
}

bool FFolioDocumentHost::FireMachineTrigger(const FString& Machine, const FString& Trigger)
{
	FOLIO_RML_SCOPE();

	return Machines.Fire(Folio::ToRmlString(Machine), Folio::ToRmlString(Trigger));
}

FString FFolioDocumentHost::GetMachineState(const FString& Machine) const
{
	return UTF8_TO_TCHAR(Machines.GetState(Folio::ToRmlString(Machine)).c_str());
}

void FFolioDocumentHost::HideDocument()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FolioDocumentHost::HideDocument);

	FOLIO_RML_SCOPE();

	bDocumentHidden = true;
	if (Document)
	{
		Document->Hide();
	}
	bHidingDocument = true;
	MarkDirty(TEXT("document hidden"));
}

void FFolioDocumentHost::ShowDocument()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FolioDocumentHost::ShowDocument);

	FOLIO_RML_SCOPE();

	bHidingDocument = false;
	bDocumentHidden = false;
	if (!Document)
	{
		return;
	}

	Document->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
	MarkDirty(TEXT("document shown"));
}

void FFolioDocumentHost::ReloadMachines()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Folio_ReloadMachines);

	FOLIO_RML_SCOPE();

	Machines.Reload();
	MarkDirty(TEXT("state machines reloaded"));
}

void FFolioDocumentHost::ReloadStyleSheets()
{
	FOLIO_RML_SCOPE();

	Folio::Reload::ReloadStyleSheets(Context);
	MarkDirty(TEXT("stylesheets reloaded"));
}

void FFolioDocumentHost::SuspendInput()
{
	if (bInputSuspended)
	{
		return;
	}

	bInputSuspended = true;
	++InputGeneration;
	for (const auto& Model : ObjectModels)
	{
		Model->SetActive(false);
	}
	RawInput.CancelPointer();
	if (OnInputCancelled)
	{
		OnInputCancelled();
	}
}

void FFolioDocumentHost::ResumeInput()
{
	if (!bInputEnabled || bLoadPending || !PendingChanges.IsEmpty())
	{
		return;
	}
	bInputSuspended = false;
	for (const auto& Model : ObjectModels)
	{
		Model->SetActive(true);
	}
	if (OnInputResumed)
	{
		OnInputResumed();
	}
}

void FFolioDocumentHost::CancelInput()
{
	FOLIO_RML_SCOPE();
	if (IsInputActive())
	{
		SuspendInput();
		ResumeInput();
	}
}

void FFolioDocumentHost::SetInputActive(const bool bActive)
{
	FOLIO_RML_SCOPE();
	if (bInputEnabled == bActive)
	{
		return;
	}

	bInputEnabled = bActive;
	if (bActive)
	{
		ResumeInput();
	}
	else
	{
		SuspendInput();
	}
}

bool FFolioDocumentHost::HasObjectModel(const FString& ModelName) const
{
	return ObjectModels.ContainsByPredicate([&](const auto& Model)
	{
		return Model->GetModelName().Equals(ModelName, ESearchCase::CaseSensitive);
	});
}

bool FFolioDocumentHost::BindObjectModel(const FString& ModelName, UObject* Source,
	const bool bPollEveryFrame, const bool bControlled)
{
	FOLIO_RML_SCOPE();
	if (!Context || ModelName.IsEmpty() || ModelName == UTF8_TO_TCHAR(Folio::InputModel::Name()))
	{
		return false;
	}

	const auto Collides = [&](const FString& Name)
	{
		return Name.Equals(ModelName, ESearchCase::IgnoreCase) && !Name.Equals(ModelName, ESearchCase::CaseSensitive);
	};
	for (const auto& Model : ObjectModels)
	{
		if (Collides(Model->GetModelName()))
		{
			return false;
		}
		if (PendingChanges.IsEmpty() && Model->GetModelName().Equals(ModelName, ESearchCase::CaseSensitive)
			&& ::IsValid(Source) && Model->Matches(Source, bPollEveryFrame, bControlled))
		{
			return true;
		}
	}
	for (const FString& Name : SuppressedModels)
	{
		if (Collides(Name))
		{
			return false;
		}
	}
	for (const auto& Mock : DataModels)
	{
		if (Collides(Mock.Key))
		{
			return false;
		}
	}

	const bool bValid = ::IsValid(Source);
	if (!bValid && PendingChanges.IsEmpty() && SuppressedModels.Contains(ModelName))
	{
		return false;
	}
	const FModelChange Change{ .Name = ModelName, .Source = bValid ? Source : nullptr, .bPollEveryFrame = bPollEveryFrame, .bControlled = bControlled };
	if (FModelChange* Pending = PendingChanges.FindByPredicate([&](const auto& Item) { return Item.Name == ModelName; }))
	{
		if (Collides(Pending->Name))
		{
			return false;
		}
		*Pending = Change;
	}
	else
	{
		PendingChanges.Add(Change);
	}
	return ApplyModelChanges() && bValid;
}

void FFolioDocumentHost::UnbindObjectModel(const FString& ModelName)
{
	BindObjectModel(ModelName, nullptr, false);
}

void FFolioDocumentHost::UnbindAllObjectModels()
{
	FOLIO_RML_SCOPE();
	for (FModelChange& Pending : PendingChanges)
	{
		Pending.Source.Reset();
	}
	for (const auto& Model : ObjectModels)
	{
		const FString& Name = Model->GetModelName();
		if (!PendingChanges.ContainsByPredicate([&](const auto& Item) { return Item.Name == Name; }))
		{
			PendingChanges.Add({ .Name = Name, .Source = nullptr, .bPollEveryFrame = false });
		}
	}
	if (!PendingChanges.IsEmpty())
	{
		ApplyModelChanges();
	}
}

bool FFolioDocumentHost::ApplyModelChanges()
{
	// An action may replace or clear its own model. Retire the entire gesture immediately,
	// then wait until RmlUi has unwound its event stack before freeing any of its elements.
	SuspendInput();
	if (FFolioObjectModel::IsDispatching())
	{
		MarkDirty(TEXT("binding pending"));
		return true;
	}

	CloseDocument();
	bool bMounted = true;
	for (const FModelChange& Change : PendingChanges)
	{
		const FString& Name = Change.Name;
		const int32 Index = ObjectModels.IndexOfByPredicate([&](const auto& Model)
		{
			return Model->GetModelName().Equals(Name, ESearchCase::CaseSensitive);
		});
		if (Index != INDEX_NONE || DataModels.Contains(Name))
		{
			Context->RemoveDataModel(Folio::ToRmlString(Name));
			if (Index != INDEX_NONE)
			{
				ObjectModels.RemoveAtSwap(Index);
			}
			DataModels.Remove(Name);
		}

		if (UObject* Source = Change.Source.Get())
		{
			auto Model = MakeUnique<FFolioObjectModel>();
			if (Model->Mount(Context, Name, Source, Change.bPollEveryFrame, Change.bControlled))
			{
				Model->SetActive(false);
				ObjectModels.Add(MoveTemp(Model));
				SuppressedModels.Remove(Name);
				continue;
			}
		}
		SuppressedModels.Add(Name);
		if (!Change.Source.IsExplicitlyNull())
		{
			bMounted = false;
			if (OnModelFailed)
			{
				OnModelFailed(Name);
			}
		}
	}
	PendingChanges.Reset();
	bLoadPending = false;

	if (!DocumentPath.IsEmpty())
	{
		LoadDocument(DocumentPath);
		if (Document)
		{
			// Seed layout and hit targets before accepting the next pointer event.
			Context->Update();
		}
	}
	MarkDirty(TEXT("bindings changed"));
	ResumeInput();
	return bMounted;
}

void FFolioDocumentHost::Retire(TFunction<void()> Release)
{
	SetInputActive(false);
	OnModelFailed = nullptr;
	if (FFolioObjectModel::IsDispatching())
	{
		AsyncTask(ENamedThreads::GameThread, MoveTemp(Release));
	}
	else
	{
		Release();
	}
}

bool FFolioDocumentHost::PrepareDataModels(const FString& RelativePath)
{
	// A real name wins even in a preview. Reject case-only mismatches before a sample
	// can shadow the real object on a case-insensitive file system.
	const bool bPreview = Folio::MockDataEnabled();
	if (!bPreview && SuppressedModels.IsEmpty() && ObjectModels.IsEmpty())
	{
		return true;
	}

	FString Markup;
	if (!FFileHelper::LoadFileToString(Markup, *UFolioDocumentPathLibrary::ResolveDocumentPath(RelativePath)))
	{
		return SuppressedModels.IsEmpty();
	}

	const TArray<FString> Names = FFolioDataModel::DiscoverModelNames(Markup);
	for (const FString& Name : Names)
	{
		if (SuppressedModels.Contains(Name))
		{
			return false;
		}
		for (const auto& Model : ObjectModels)
		{
			const FString& Bound = Model->GetModelName();
			if (Bound.Equals(Name, ESearchCase::IgnoreCase) && !Bound.Equals(Name, ESearchCase::CaseSensitive))
			{
				UE_LOG(LogFolio, Warning, TEXT("'%s' declares '%s' but the model is bound as '%s'"),
					*RelativePath, *Name, *Bound);
				return false;
			}
		}
	}

#if !UE_BUILD_SHIPPING
	if (!bPreview)
	{
		return true;
	}

	const TArray<FString> EventNames = FFolioDataModel::DiscoverEventNames(Markup);
	for (const FString& ModelName : Names)
	{
		// The reserved model is mounted with the context and is not a game model, so it has no mock file
		// and nothing is missing when there isn't one.
		if (ModelName == UTF8_TO_TCHAR(Folio::InputModel::Name()) || DataModels.Contains(ModelName))
		{
			continue;
		}

		// Game code got there first, and it wins. RmlUi refuses a second model under the same name, so
		// mounting a mock here is what would make BindObjectModel fail rather than the other way round.
		if (HasObjectModel(ModelName))
		{
			continue;
		}

		const FString MockPath = FFolioDataModel::FindMockFile(ModelName);
		if (MockPath.IsEmpty())
		{
			UE_LOG(LogFolio, Warning,
				TEXT("'%s' declares data-model=\"%s\" and nothing is bound, so its bindings render as literal ")
				TEXT("{{ }}. Provide the model from game code, or put mock values in UI/mock/%s.json."),
				*RelativePath, *ModelName, *ModelName);

			// A misspelt bind is the usual cause, so put what was bound beside what was declared.
			if (!ObjectModels.IsEmpty())
			{
				TArray<FString> Bound;
				for (const TUniquePtr<FFolioObjectModel>& Bind : ObjectModels)
				{
					Bound.Add(Bind->GetModelName());
				}
				UE_LOG(LogFolio, Warning, TEXT("    bound to this document instead: %s"),
					*FString::Join(Bound, TEXT(", ")));
			}
			continue;
		}

		TUniquePtr<FFolioDataModel> Model = MakeUnique<FFolioDataModel>();
		if (Model->Mount(Context, ModelName, MockPath, EventNames))
		{
			DataModels.Add(ModelName, MoveTemp(Model));
		}
	}
#endif
	return true;
}

bool FFolioDocumentHost::IsTakingText() const
{
	FOLIO_RML_SCOPE();

	if (!Context)
	{
		return false;
	}

	const Rml::Element* Focus = Context->GetFocusElement();
	if (Focus == nullptr)
	{
		return false;
	}

	const Rml::String FocusTag = Focus->GetTagName();
	if (FocusTag == "textarea")
	{
		return true;
	}

	if (FocusTag != "input")
	{
		return false;
	}

	// The tag alone is not enough: a checkbox, radio or range slider is an input that takes no text, and
	// treating it as one blocks WASD and IJKL for as long as it has focus. RmlUi defaults a type-less
	// input to text.
	const Rml::String Type = Focus->GetAttribute<Rml::String>("type", "text");
	return Type == "text" || Type == "password";
}

void FFolioDocumentHost::MarkDirty(const TCHAR* Reason)
{
	// First reason of the frame wins, since it is the one that actually caused the update.
	if (!IsDirty())
	{
		DirtyReason = Reason;
	}

	DirtySerial.fetch_add(1);

	// Owners invalidate Slate here, which only the game thread may do. A worker update that changed
	// anything is reported to the owner by TakeRequestedUpdate instead.
	if (OnDirty && IsInGameThread())
	{
		OnDirty();
	}
}

void FFolioDocumentHost::RequestUpdate(const float DeltaSeconds, const float DpRatio, const float RenderScale)
{
	FOLIO_RML_SCOPE();

	bUpdateRequested = true;
	RequestedDelta += DeltaSeconds;
	RequestedDpRatio = DpRatio;
	RequestedRenderScale = RenderScale;
}

void FFolioDocumentHost::RunRequestedUpdate()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Folio_RunRequestedUpdate);

	if (!bUpdateRequested)
	{
		return;
	}

	bUpdateRequested = false;
	const float Delta = RequestedDelta;
	RequestedDelta = 0.0f;

	if (Update(Delta, RequestedDpRatio, RequestedRenderScale))
	{
		bRequestedUpdateRan = true;
	}
}

bool FFolioDocumentHost::TakeRequestedUpdate()
{
	FOLIO_RML_SCOPE();

	const bool bRan = bRequestedUpdateRan;
	bRequestedUpdateRan = false;
	return bRan;
}

void FFolioDocumentHost::TickDataModels()
{
	FOLIO_RML_SCOPE();

	if ((bLoadPending || !PendingChanges.IsEmpty()) && IsInGameThread())
	{
		ApplyModelChanges();
	}

	// Always, even when the rest of the frame is skipped: polling is how a source without change
	// notification is noticed at all, so skipping it would freeze exactly the bindings that have no
	// other way to report themselves.
	for (const TUniquePtr<FFolioObjectModel>& Model : ObjectModels)
	{
		if (Model->Tick())
		{
			MarkDirty(TEXT("data model"));
		}
	}
}

void FFolioDocumentHost::SetSizeToContent(const bool bInSizeToContent)
{
	FOLIO_RML_SCOPE();

	if (bInSizeToContent == bSizeToContent)
	{
		return;
	}

	bSizeToContent = bInSizeToContent;
	if (!bSizeToContent)
	{
		ContentSize = FVector2f::ZeroVector;
	}

	MarkDirty(TEXT("size to content"));
}

void FFolioDocumentHost::ApplySizeToContentStyle()
{
	if (!Document)
	{
		return;
	}

	if (bSizeToContent && SizedDocument != Document)
	{
		Document->SetProperty("position", "absolute");
		Document->SetProperty("width", "auto");
		Document->SetProperty("height", "auto");
		SizedDocument = Document;
	}
	else if (!bSizeToContent && SizedDocument == Document)
	{
		Document->RemoveProperty("position");
		Document->RemoveProperty("width");
		Document->RemoveProperty("height");
		SizedDocument = nullptr;
	}
}

bool FFolioDocumentHost::Update(const float DeltaSeconds, const float DpRatio, const float RenderScale)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Folio_Update);
	SCOPE_CYCLE_COUNTER(STAT_FolioUpdate);

	FOLIO_RML_SCOPE();

	if (!Context)
	{
		return false;
	}

	// The UI scale can settle a few frames after the first layout with the pixel size unchanged.
	if (DpRatio != AppliedDpRatio)
	{
		AppliedDpRatio = DpRatio;
		MarkDirty(TEXT("dp ratio"));
	}

	// Nothing on our side changed and RmlUi asked not to be updated yet, so the frame is skipped
	// entirely. The clock still runs, because what RmlUi asked for is a delay rather than a signal.
	if (Folio::InvalidationEnabled() && !IsDirty() && NextUpdateIn > 0.0)
	{
		NextUpdateIn -= DeltaSeconds;
		if (NextUpdateIn > 0.0)
		{
			return false;
		}
	}

	// The host's scaling expressed the way RmlUi wants it: dp units resolve against this ratio.
	Context->SetDensityIndependentPixelRatio(DpRatio);

	ApplyTextScale(DpRatio);

	// Backgrounds carry their own antialiasing because there is no multisampling to soften a rounded
	// corner. The generator works in document units, so it needs one rendered pixel expressed in them.
	//
	// One pixel of coverage is correct and is what a browser does. It is also the least that can look
	// smooth, and a shallow edge - a slanted card, a long diagonal - advances a pixel every six or
	// more, so the steps between are visible however exact the blend is. Widening the skirt trades
	// sharpness for smoothness on those, which is a taste decision rather than a correctness one.
	static const auto* CVarAntialias = IConsoleManager::Get().FindConsoleVariable(TEXT("folio.Antialias.Width"));
	const float Widen = CVarAntialias ? FMath::Max(0.0f, CVarAntialias->GetFloat()) : 1.0f;

	Rml::MeshUtilities::SetBackgroundAntialiasWidth(
		RenderScale > KINDA_SMALL_NUMBER ? Widen / RenderScale : Widen);

	const TCHAR* const Reason = IsDirty() ? DirtyReason.load() : TEXT("RmlUi asked");

	ApplySizeToContentStyle();

	// Taken after this update's own marks above and before the context runs, so only what changes
	// during the context update, or on another thread meanwhile, carries over to the next frame.
	const uint32 Seen = DirtySerial.load();

	RenderRevision.fetch_add(1, std::memory_order_acq_rel);
	Context->Update();
	Machines.Tick();
	Behaviours.UpdateScrollState();

	if (bSizeToContent && Document)
	{
		const Rml::Vector2f Extent = Document->GetAbsoluteOffset(Rml::BoxArea::Margin)
			+ Document->GetBox().GetSize(Rml::BoxArea::Margin);
		ContentSize = FVector2f(Extent.x, Extent.y);
	}

	bLaidOut = true;

	// Read after the update, not before: RmlUi resets the request to infinity as Update starts and fills
	// it in as elements ask, so before the call it says nothing about this frame.
	NextUpdateIn = Context->GetNextUpdateDelay();
	CleanSerial = Seen;

	if (Folio::InvalidationTracing())
	{
		UE_LOG(LogFolio, Display, TEXT("folio invalidation: updated because '%s', next update in %s"),
			Reason,
			FMath::IsFinite(NextUpdateIn)
				? *FString::Printf(TEXT("%.3fs"), NextUpdateIn)
				: TEXT("never, until input"));
	}

	if (bHidingDocument && (!Document || !Document->IsVisible()))
	{
		bHidingDocument = false;
		if (OnDocumentHidden)
		{
			OnDocumentHidden();
		}
	}

	return true;
}
