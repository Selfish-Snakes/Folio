#pragma once

#include "CoreMinimal.h"

/** A method selected by the owner class. Enum inputs require explicit, case-sensitive text tokens. */
struct FFolioCommandDeclaration
{
	FName Method;
	TMap<FName, TMap<FString, int64>> EnumSymbols;
};

struct FFolioCommandParameter
{
	FName Name;
	FString Type;
	TMap<FString, int64> Symbols;
};

/** Validated runtime signature, also used to export Studio schemas. */
struct FFolioCommand
{
	FName Method;
	TArray<FFolioCommandParameter> Parameters;
};

/**
 * Register on the game thread before mounting any documents. An empty declaration on a base
 * class protects the whole family from automatic command discovery and property writes.
 * Only an explicit registration on the concrete class grants permission to call a method.
 */
class FOLIO_API FFolioCommandPolicy
{
public:
	/** Invalid declarations leave the class controlled with no allowed commands. */
	static bool Register(UClass* Class, TArray<FFolioCommandDeclaration> Declarations);
	static void Unregister(UClass* Class);
	static bool IsControlled(const UClass* Class);
	static const TArray<FFolioCommand>& GetCommands(const UClass* Class);
	static const FFolioCommand* Find(const UClass* Class, FName Method);
};
