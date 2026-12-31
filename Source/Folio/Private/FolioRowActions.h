#pragma once

#include "FolioObjectModel.h"

/** Routes an explicit row alias to its zero-argument command. RmlUi aliases are positional,
 * so the occurrence and the presenter's own key must survive both release and deferred delivery. */
class FFolioRowActions final : public Rml::EventListener, public TSharedFromThis<FFolioRowActions>
{
public:
	static void Register();
	static void Unregister();
	static TSharedPtr<FFolioRowActions> Mount(Rml::Context* Context, Rml::DataModelConstructor& Constructor,
		FFolioObjectModel& Model);

	void SetActive(bool bEnabled);
	void ReconcileFocus();
	void Retire();
	virtual void ProcessEvent(Rml::Event& Event) override;

private:
	struct FPress
	{
		int32 List = INDEX_NONE;
		int32 Position = INDEX_NONE;
		uint64 Occurrence = 0;
		uint64 Revision = 0;
		uint64 Generation = 0;
		FName Method;
		FString Identity;
	};

	void Click(FName Method, const Rml::Event& Event, const Rml::VariantList& Arguments);
	void Deliver(const FPress& Action) const;
	UObject* Resolve(const FPress& Action) const;

	FFolioObjectModel* Owner = nullptr;
	const void* Variables = nullptr;
	Rml::ObserverPtr<Rml::Element> Root;
	Rml::ObserverPtr<Rml::Element> Button;
	Rml::ObserverPtr<Rml::Element> Focused;
	Rml::Element* Capturing = nullptr;
	uint64 Captured = 0;
	uint64 Generation = 0;
	bool bActive = true;
	TArray<int32> Lists;
	FPress Press;
	FPress Selection;
};
