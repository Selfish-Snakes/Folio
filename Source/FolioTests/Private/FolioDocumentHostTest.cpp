#include "FolioHostTestSource.h"

#include "Misc/AutomationTest.h"

UE_FIELD_NOTIFICATION_IMPLEMENT_CLASS_DESCRIPTOR_OneField(UFolioHostTestSource, Score);

void UFolioHostTestSource::FFieldNotificationClassDescriptor::ForEachField(const UClass*,
	const TFunctionRef<bool(UE::FieldNotification::FFieldId)> Callback) const
{
	static_cast<void>(Callback(Score));
}

#if WITH_DEV_AUTOMATION_TESTS

#include "FolioDocumentHost.h"
#include "Misc/CoreMisc.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioHostNotificationTest, "Folio.Host.NotifiedObjectInvalidatesOnce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ServerContext | EAutomationTestFlags::EngineFilter)

bool FFolioHostNotificationTest::RunTest(const FString&)
{
	int32 Invalidations = 0;
	FFolioDocumentHost Host;
	const bool bCreated = Host.Create(TEXT("notification"), FIntPoint(320, 240));
	if (IsRunningDedicatedServer())
	{
		return TestFalse(TEXT("[Server] A dedicated server cannot open a document context"), bCreated);
	}
	if (!TestTrue(TEXT("[Setup] RmlUi opens a context even without a renderer"), bCreated))
	{
		return false;
	}

	const TStrongObjectPtr Source(NewObject<UFolioHostTestSource>());
	if (!TestTrue(TEXT("[Setup] Bind the notifying scores object"), Host.BindObjectModel(TEXT("scores"), Source.Get(), false)))
	{
		return false;
	}

	Host.OnDirty = [&Invalidations] { ++Invalidations; };
	Source->Score = 7;
	Host.TickDataModels();
	TestEqual(TEXT("[Control] Silent writes leave the view alone"), Invalidations, 0);

	Source->BroadcastFieldValueChanged(UFolioHostTestSource::FFieldNotificationClassDescriptor::Score);
	Host.TickDataModels();
	TestEqual(TEXT("[Notify] A notified change invalidates the view"), Invalidations, 1);
	Host.TickDataModels();
	TestEqual(TEXT("[Repeat] A second tick consumes no further changes"), Invalidations, 1);

	Host.Destroy();
	TestFalse(TEXT("[Teardown] The closed host releases the binding"), Host.HasObjectModel(TEXT("scores")));
	return true;
}

#endif
