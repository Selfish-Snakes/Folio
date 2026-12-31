#include "FolioViewModelBindings.h"

#include "FolioDocumentHost.h"
#include "FolioModule.h"
#include "FolioCore/FolioInputState.h"

namespace
{
	bool MatchesName(const FFolioViewModelBinding& Entry, const FString& Name)
	{
		return Entry.ModelName.Equals(Name, ESearchCase::CaseSensitive);
	}

	bool MountBinding(FFolioDocumentHost& Host, FFolioViewModelBinding& Entry)
	{
		if (!IsValid(Entry.Source))
		{
			Entry.bFailed |= Entry.Source != nullptr;
			Entry.Source = nullptr;
			Host.UnbindObjectModel(Entry.ModelName);
			return false;
		}

		Entry.bFailed = !Host.BindObjectModel(Entry.ModelName, Entry.Source, Entry.bPollEveryFrame, Entry.bControlled);
		if (Entry.bFailed)
		{
			Entry.Source = nullptr;
			UE_LOG(LogFolio, Warning, TEXT("Cannot mount view model '%s'"), *Entry.ModelName);
		}
		return !Entry.bFailed;
	}
}

bool FFolioViewModelBindings::Bind(FFolioDocumentHost* Host, const FString& Name, UObject* Source, const bool bPollEveryFrame, const bool bControlled)
{
	if (Name.IsEmpty() || Name == UTF8_TO_TCHAR(Folio::InputModel::Name()))
	{
		return false;
	}

	FFolioViewModelBinding* Entry = Entries.FindByPredicate([&](const auto& Item) { return Item.ModelName == Name; });
	if (!Entry)
	{
		Entry = &Entries.AddDefaulted_GetRef();
		Entry->ModelName = Name;
	}
	else if (!MatchesName(*Entry, Name))
	{
		return false;
	}

	Entry->bFailed = !IsValid(Source);
	Entry->Source = Entry->bFailed ? nullptr : Source;
	Entry->bPollEveryFrame = bPollEveryFrame;
	Entry->bControlled = bControlled;
	return Host ? MountBinding(*Host, *Entry) : !Entry->bFailed;
}

bool FFolioViewModelBindings::Unbind(FFolioDocumentHost* Host, const FString& Name)
{
	FFolioViewModelBinding* Entry = Entries.FindByPredicate([&](const auto& Item) { return MatchesName(Item, Name); });
	if (!Entry || (!Entry->Source && !Entry->bFailed))
	{
		return false;
	}
	Entry->Source = nullptr;
	Entry->bFailed = false;
	if (Host)
	{
		Host->UnbindObjectModel(Name);
	}
	return true;
}

void FFolioViewModelBindings::Clear(FFolioDocumentHost* Host)
{
	for (FFolioViewModelBinding& Entry : Entries)
	{
		Entry.Source = nullptr;
		Entry.bFailed = false;
	}
	if (Host)
	{
		Host->UnbindAllObjectModels();
	}
}

void FFolioViewModelBindings::Attach(FFolioDocumentHost& Host, UObject* Owner)
{
	Host.OnModelFailed = [this, WeakOwner = TWeakObjectPtr(Owner)](const FString& Name)
	{
		if (WeakOwner.IsValid())
		{
			if (auto* Entry = Entries.FindByPredicate([&](const auto& Item) { return MatchesName(Item, Name); }))
			{
				Entry->bFailed = true;
				Entry->Source = nullptr;
			}
		}
	};
	Host.SetInputActive(bActive);
	for (FFolioViewModelBinding& Entry : Entries)
	{
		MountBinding(Host, Entry);
	}
}

void FFolioViewModelBindings::SetActive(FFolioDocumentHost* Host, const bool bNewActive)
{
	bActive = bNewActive;
	if (Host)
	{
		Host->SetInputActive(bActive);
	}
}

bool FFolioViewModelBindings::HasError(const FString& Name) const
{
	return Entries.ContainsByPredicate([&](const auto& Item) { return MatchesName(Item, Name) && Item.bFailed; });
}
