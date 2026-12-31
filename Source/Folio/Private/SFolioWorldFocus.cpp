#include "SFolioWorldFocus.h"

#include "FolioDocumentHost.h"
#include "FolioInput.h"
#include "FolioModule.h"

#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/InputSettings.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>

namespace
{
	TSharedPtr<SFolioWorldFocus> Sink;
	FFolioDocumentHost* SinkHost = nullptr;
}

void SFolioWorldFocus::Construct(const FArguments&, FFolioDocumentHost* InHost, const bool bInNavigates)
{
	Host = InHost;
	bNavigates = bInNavigates;

	// A stick reports a position rather than an event, so the repeat needs a clock.
	SetCanTick(true);
	SetVisibility(EVisibility::Visible);
}

void SFolioWorldFocus::Attach(FFolioDocumentHost* InHost, const bool bNavigates, FSimpleDelegate InOnBack)
{
	if (!InHost || !InHost->IsInputActive() || !GEngine || !GEngine->GameViewport || !FSlateApplication::IsInitialized())
	{
		return;
	}

	// Already up for this document, but the level of focus changed: a text field taking focus inside an
	// already navigable document must not tear the sink down and put it back.
	if (SinkHost == InHost && Sink.IsValid())
	{
		Sink->bNavigates = bNavigates;
		Sink->OnBack = MoveTemp(InOnBack);
		return;
	}

	Detach(SinkHost);

	Sink = SNew(SFolioWorldFocus, InHost, bNavigates);
	Sink->OnBack = MoveTemp(InOnBack);
	SinkHost = InHost;

	GEngine->GameViewport->AddViewportWidgetContent(Sink.ToSharedRef(), TNumericLimits<int32>::Max());
	FSlateApplication::Get().SetKeyboardFocus(Sink, EFocusCause::SetDirectly);
}

void SFolioWorldFocus::Detach(const FFolioDocumentHost* InHost)
{
	if (!Sink.IsValid() || SinkHost != InHost)
	{
		return;
	}

	// A different document can take the sink directly. CancelInput calls back into Detach
	// with model delivery disabled, so releasing confirm cannot submit the old command.
	if (SinkHost->IsInputActive() && (Sink->bNavigates || !Sink->Claimed.IsEmpty() || !Sink->RawKeys.IsEmpty()))
	{
		SinkHost->CancelInput();
		return;
	}

	const auto Previous = MoveTemp(Sink);
	FFolioDocumentHost* const PreviousHost = SinkHost;
	SinkHost = nullptr;
	Previous->Host = nullptr;
	const bool bHadFocus = Previous->HasKeyboardFocus();
	Previous->Analog.Reset();
	if (!Previous->Claimed.IsEmpty() && PreviousHost->GetDocument())
	{
		PreviousHost->GetDocument()->Focus();
		for (const auto& [PhysicalKey, Held] : Previous->Claimed)
		{
			if (Held != Rml::Input::KI_UNKNOWN)
			{
				PreviousHost->GetContext()->ProcessKeyUp(Held, 0);
			}
		}
	}
	Previous->Claimed.Reset();
	Previous->RawKeys.Reset();
	if (GEngine && GEngine->GameViewport)
	{
		GEngine->GameViewport->RemoveViewportWidgetContent(Previous.ToSharedRef());
	}

	// Handed back explicitly. Removing a focused widget leaves focus nowhere, and the symptom is a game
	// that stops answering the keyboard entirely once a terminal has been used.
	if (bHadFocus && !Sink && FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().SetUserFocusToGameViewport(0, EFocusCause::SetDirectly);
	}
}

bool SFolioWorldFocus::IsActive()
{
	return Sink.IsValid() && SinkHost->IsInputActive();
}

void SFolioWorldFocus::ReclaimFocus(FSlateApplication& SlateApp, const int32 UserIndex)
{
	if (!IsActive())
	{
		return;
	}

	// The console focuses the viewport widget for itself. Taking that back leaves it open with nothing
	// able to be typed into it.
	if (Folio::IsConsoleOpen())
	{
		return;
	}

	if (SlateApp.GetUserFocusedWidget(UserIndex) == Sink)
	{
		return;
	}

	const auto Target = Sink;
	SlateApp.SetUserFocus(UserIndex, Target, EFocusCause::SetDirectly);
}

bool SFolioWorldFocus::RouteGamepadKeyDown(const FKeyEvent& KeyEvent)
{
	const auto Target = Sink;
	return Target && Target->OnKeyDown(FGeometry(), KeyEvent).IsEventHandled();
}

bool SFolioWorldFocus::RouteGamepadKeyUp(const FKeyEvent& KeyEvent)
{
	const auto Target = Sink;
	return Target && Target->OnKeyUp(FGeometry(), KeyEvent).IsEventHandled();
}

bool SFolioWorldFocus::RouteGamepadAnalog(const FAnalogInputEvent& AnalogEvent)
{
	const auto Target = Sink;
	return Target && Target->OnAnalogValueChanged(FGeometry(), AnalogEvent).IsEventHandled();
}

bool SFolioWorldFocus::IsTakingText() const
{
	return Host && Host->IsTakingText();
}

bool SFolioWorldFocus::SendNavigation(const Rml::Input::KeyIdentifier Key, const int32 Modifiers, const bool bRelease)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FolioWorldFocus::SendNavigation);

	Rml::Context* Context = Host && Host->IsInputActive() ? Host->GetContext() : nullptr;
	if (!Context)
	{
		return false;
	}

	// Down and up together. RmlUi navigates on the press, but an element left thinking a key is still
	// held misbehaves the next time the same key arrives.
	const Rml::Element* Before = Context->GetFocusElement();
	bool bConsumed = !Context->ProcessKeyDown(Key, Modifiers);
	if (!Host)
	{
		return true;
	}
	bConsumed |= Folio::WrapNavigation(*Context, Key, Before);
	if (Host && bRelease)
	{
		Context->ProcessKeyUp(Key, Modifiers);
	}
	return bConsumed;
}

bool SFolioWorldFocus::ClaimsKey(const FKey& Key) const
{
	// Two keys always escape, whatever has focus. The console is how a document that has gone wrong gets
	// closed, and Escape is how PIE gets stopped when the console cannot be opened.
	if (Key == EKeys::Escape)
	{
		return false;
	}

	if (const UInputSettings* Settings = UInputSettings::GetInputSettings())
	{
		if (Settings->ConsoleKeys.Contains(Key))
		{
			return false;
		}
	}

	// A focused text field owns the keyboard outright: a letter is a letter, not a movement key. RmlUi
	// delivers characters through ProcessTextInput rather than ProcessKeyDown, so the press itself reads
	// as unconsumed and would otherwise walk the player while a name is typed.
	if (IsTakingText())
	{
		return true;
	}

	// Otherwise only navigation, and only once the document has been focused outright. A document
	// holding focus for a text field alone must let the player walk away.
	return bNavigates && Folio::ActionForKey(Key) != EFolioNavAction::None;
}

void SFolioWorldFocus::Tick(const FGeometry&, const double, const float DeltaTime)
{
	if (!Host || !Host->IsInputActive() || IsTakingText())
	{
		return;
	}

	if (const Rml::Input::KeyIdentifier Nav = Analog.Advance(DeltaTime); Nav != Rml::Input::KI_UNKNOWN)
	{
		Host->MarkDirty(TEXT("world analog"));
		SendNavigation(Nav, 0);
	}
}

FReply SFolioWorldFocus::OnKeyDown(const FGeometry&, const FKeyEvent& KeyEvent)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FolioWorldFocus::OnKeyDown);

	// The console owns the keyboard while it is up, whoever holds focus.
	if (Folio::IsConsoleOpen())
	{
		return FReply::Unhandled();
	}

	Rml::Context* Context = Host && Host->IsInputActive() ? Host->GetContext() : nullptr;
	if (!Context)
	{
		return FReply::Unhandled();
	}

	if (KeyEvent.IsRepeat() && !Claimed.Contains(KeyEvent.GetKey()) && !RawKeys.Contains(KeyEvent.GetKey()))
	{
		return FReply::Unhandled();
	}
	Host->MarkDirty(TEXT("world key down"));
	FFolioModule::Get().SetInputDevice(Folio::DeviceForKey(KeyEvent.GetKey()));
	if (!Host)
	{
		return FReply::Handled();
	}

	if (Host->GetRawInput().Key(*Context, KeyEvent, /*bDown*/ true))
	{
		RawKeys.Add(KeyEvent.GetKey());
		return FReply::Handled();
	}

	const int32 Modifiers = Folio::ToRmlModifiers(KeyEvent.GetModifierKeys());
	const bool bClaimed = ClaimsKey(KeyEvent.GetKey());

	// The literal key first, so a text field still receives W as a letter. Only when nothing is taking
	// text does a letter get to mean a direction.
	if (const Rml::Input::KeyIdentifier Key = Folio::ToRmlKey(KeyEvent.GetKey());
		Key != Rml::Input::KI_UNKNOWN)
	{
		const bool bArrow = Key == Rml::Input::KI_UP || Key == Rml::Input::KI_DOWN
			|| Key == Rml::Input::KI_LEFT || Key == Rml::Input::KI_RIGHT;
		if (bArrow && !Folio::ArrowsNavigate() && !IsTakingText())
		{
			return FReply::Unhandled();
		}

		Claimed.Add(KeyEvent.GetKey(), Key);
		const Rml::Element* Before = Context->GetFocusElement();
		bool bConsumed = !Context->ProcessKeyDown(Key, Modifiers);
		if (!Host)
		{
			return FReply::Handled();
		}
		bConsumed |= bArrow && !IsTakingText() && Folio::WrapNavigation(*Context, Key, Before);
		if (bConsumed || bClaimed)
		{
			return FReply::Handled();
		}

		Claimed.Remove(KeyEvent.GetKey());
		return FReply::Unhandled();
	}

	if (IsTakingText() || !bNavigates)
	{
		return FReply::Unhandled();
	}

	int32 Extra = 0;
	if (const Rml::Input::KeyIdentifier Nav = Folio::ToNavigationKey(KeyEvent.GetKey(), Extra);
		Nav != Rml::Input::KI_UNKNOWN)
	{
		const bool bHeld = Folio::IsHeldNavigationKey(Nav);
		Claimed.Add(KeyEvent.GetKey(), bHeld ? Nav : Rml::Input::KI_UNKNOWN);
		const bool bConsumed = SendNavigation(Nav, Modifiers | Extra, !bHeld);
		// The pad's back that nothing in the document acted on is the game's to answer, as on the canvas.
		if (Host && Nav == Rml::Input::KI_ESCAPE && !bConsumed)
		{
			OnBack.ExecuteIfBound();
		}
		return FReply::Handled();
	}

	if (bClaimed)
	{
		Claimed.Add(KeyEvent.GetKey(), Rml::Input::KI_UNKNOWN);
		return FReply::Handled();
	}

	return FReply::Unhandled();
}

FReply SFolioWorldFocus::OnKeyUp(const FGeometry&, const FKeyEvent& KeyEvent)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FolioWorldFocus::OnKeyUp);

	if (RawKeys.Remove(KeyEvent.GetKey()) > 0)
	{
		if (Rml::Context* Context = Host && Host->IsInputActive() ? Host->GetContext() : nullptr)
		{
			Host->GetRawInput().Key(*Context, KeyEvent, /*bDown*/ false);
		}
		return FReply::Handled();
	}

	// A release is only ours if the press was. Anything else belongs to whoever took the press, and
	// swallowing it is what strands a held movement key.
	Rml::Input::KeyIdentifier Key;
	if (!Claimed.RemoveAndCopyValue(KeyEvent.GetKey(), Key))
	{
		return FReply::Unhandled();
	}

	Rml::Context* Context = Host && Host->IsInputActive() ? Host->GetContext() : nullptr;
	if (Context && Key != Rml::Input::KI_UNKNOWN)
	{
		Context->ProcessKeyUp(Key, Folio::ToRmlModifiers(KeyEvent.GetModifierKeys()));
	}

	return FReply::Handled();
}

FReply SFolioWorldFocus::OnKeyChar(const FGeometry&, const FCharacterEvent& CharacterEvent)
{
	// The console owns the keyboard while it is up, whoever holds focus.
	if (Folio::IsConsoleOpen())
	{
		return FReply::Unhandled();
	}

	Rml::Context* Context = Host && Host->IsInputActive() ? Host->GetContext() : nullptr;
	if (!Context)
	{
		return FReply::Unhandled();
	}

	if (Host->GetRawInput().Char(*Context, CharacterEvent))
	{
		return FReply::Handled();
	}

	const TCHAR Character = CharacterEvent.GetCharacter();
	if (Character < TEXT(' '))
	{
		// Control characters arrive as key events instead; passing them here would insert them into
		// text fields literally.
		return FReply::Unhandled();
	}

	Host->MarkDirty(TEXT("world text input"));
	Context->ProcessTextInput(static_cast<Rml::Character>(Character));
	return FReply::Handled();
}

FReply SFolioWorldFocus::OnAnalogValueChanged(const FGeometry&, const FAnalogInputEvent& AnalogEvent)
{
	if (Rml::Context* Context = Host && Host->IsInputActive() ? Host->GetContext() : nullptr;
		Context && Host->GetRawInput().Analog(*Context, AnalogEvent.GetKey(), AnalogEvent.GetAnalogValue()))
	{
		Analog.Reset();
		return FReply::Handled();
	}

	if (!Host || !Host->IsInputActive() || !bNavigates)
	{
		return FReply::Unhandled();
	}

	// Only recorded here. Turning a held stick into presses is Tick's job, where there is a clock.
	Analog.SetAxis(AnalogEvent.GetKey(), AnalogEvent.GetAnalogValue());

	if (FMath::Abs(AnalogEvent.GetAnalogValue()) >= Folio::FAnalogNavigator::Deadzone)
	{
		FFolioModule::Get().SetInputDevice(Folio::EInputDevice::Gamepad);
	}

	return FReply::Unhandled();
}

void SFolioWorldFocus::OnFocusLost(const FFocusEvent& FocusEvent)
{
	// Detach needs the held keys until the host has closed its delivery gate.
	if (Host)
	{
		Host->CancelInput();
	}
	SLeafWidget::OnFocusLost(FocusEvent);
}
