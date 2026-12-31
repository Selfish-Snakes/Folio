#include "FolioCommandPolicy.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA

#include "FolioControlledInvocation.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Tests/FolioCommandTestSource.h"
#include "UObject/StrongObjectPtr.h"

#include <limits>

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioTypedCommandTest, "Folio.Commands.ValidatesBeforeInvokingAnExactClass",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioTypedCommandTest::RunTest(const FString&)
{
	using FSource = UFolioCommandTestSource;
	const TStrongObjectPtr Source(NewObject<FSource>());
	const TStrongObjectPtr Child(NewObject<UFolioCommandTestChild>());
	UClass* Class = FSource::StaticClass();
	const FName Method = GET_FUNCTION_NAME_CHECKED(FSource, Accept);
	UFunction* Action = Class->FindFunctionByName(Method);
	if (!TestNotNull(TEXT("[Setup] Reflected method"), Action))
	{
		return false;
	}
	ON_SCOPE_EXIT { FFolioCommandPolicy::Unregister(Class); };

	FFolioCommandDeclaration Declaration{ Method, {} };
	Declaration.EnumSymbols.Add(TEXT("Direction"), { {TEXT("Right"), 3}, {TEXT("Left"), 7} });
	using V = Rml::Variant;
	const Rml::VariantList Input{ V(true), V(17.0), V(0.75f), V(Rml::String("ok")), V(Rml::String("test")), V(Rml::String("Left")) };
	TestFalse(TEXT("[Missing] No implicit permission"), Folio::InvokeControlled(Source.Get(), Action, Input));
	if (!TestTrue(TEXT("[Setup] A complete registered signature"), FFolioCommandPolicy::Register(Class, {Declaration})))
	{
		return false;
	}

	TestTrue(TEXT("[Subclass] Descendants stay controlled"), FFolioCommandPolicy::IsControlled(Child->GetClass()));
	TestFalse(TEXT("[Subclass] Grants do not transfer"), Folio::InvokeControlled(Child.Get(), Action, Input));
	TestEqual(TEXT("[Subclass] No mutation"), Child->Calls, 0);
	TestFalse(TEXT("[Method] Undeclared setter"), Folio::InvokeControlled(Source.Get(),
		Class->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(FSource, SetFlag)), {}));
	TestFalse(TEXT("[Arity] Missing arguments"), Folio::InvokeControlled(Source.Get(), Action, {}));
	auto Extra = Input;
	Extra.emplace_back(3);
	TestFalse(TEXT("[Arity] Extra argument"), Folio::InvokeControlled(Source.Get(), Action, Extra));

	const auto Reject = [&](int32 Index, const auto& Value, const TCHAR* Reason)
	{
		auto Values = Input;
		Values[Index] = Value;
		TestFalse(Reason, Folio::InvokeControlled(Source.Get(), Action, Values));
	};
	Reject(0, 1, TEXT("[Type] Numeric bool"));
	Reject(0, Rml::String("true"), TEXT("[Type] Quoted bool"));
	Reject(1, Rml::String("17"), TEXT("[Type] Quoted number"));
	Reject(1, 1.5, TEXT("[Range] Fractional integer"));
	Reject(1, 2147483648.0, TEXT("[Range] Above int32"));
	Reject(1, -2147483649.0, TEXT("[Range] Below int32"));
	Reject(2, std::numeric_limits<double>::quiet_NaN(), TEXT("[Range] NaN"));
	Reject(2, std::numeric_limits<float>::infinity(), TEXT("[Range] Infinity"));
	Reject(2, std::numeric_limits<double>::max(), TEXT("[Range] Overflow"));
	Reject(3, false, TEXT("[Type] Bool as text"));
	Reject(4, Rml::String(NAME_SIZE, 'x'), TEXT("[Range] Oversized name"));
	Reject(5, 7, TEXT("[Enum] Ordinal"));
	Reject(5, Rml::String("7"), TEXT("[Enum] Quoted ordinal"));
	Reject(5, Rml::String("left"), TEXT("[Enum] Wrong case"));
	Reject(5, Rml::String("West"), TEXT("[Enum] Undeclared native name"));
	TestEqual(TEXT("[Reject] No partial calls"), Source->Calls, 0);

	TestTrue(TEXT("[Accept] Valid parameters"), Folio::InvokeControlled(Source.Get(), Action, Input));
	TestEqual(TEXT("[Accept] Once"), Source->Calls, 1);
	TestTrue(TEXT("[Accept] Bool"), Source->bLastEnabled);
	TestEqual(TEXT("[Accept] Integer"), Source->LastCount, 17);
	TestEqual(TEXT("[Accept] Float"), Source->LastScale, 0.75f);
	TestEqual(TEXT("[Accept] String"), Source->LastLabel, FString(TEXT("ok")));
	TestEqual(TEXT("[Accept] Name"), Source->LastId, FName(TEXT("test")));
	TestTrue(TEXT("[Accept] Declared symbolic enum"), Source->LastDirection == EFolioTestDirection::West);
	FFolioCommandPolicy::Unregister(Class);
	TestFalse(TEXT("[Removed] No stale permission"), Folio::InvokeControlled(Source.Get(), Action, Input));
	TestFalse(TEXT("[Declaration] A return value is not a request"),
		FFolioCommandPolicy::Register(Class, {{ GET_FUNCTION_NAME_CHECKED(FSource, Read), {} }}));
	TestTrue(TEXT("[Declaration] Invalid registration stays closed"), FFolioCommandPolicy::IsControlled(Class));
	TestTrue(TEXT("[Declaration] No accidental grants"), FFolioCommandPolicy::GetCommands(Class).IsEmpty());
	return true;
}

#endif
