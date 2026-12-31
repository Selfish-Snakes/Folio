#pragma once

#include "FolioRmlUi.h"

namespace Folio
{
	/** Called on the game thread after the binder has checked that its activation is still current. */
	bool InvokeControlled(UObject* Object, UFunction* Function, const Rml::VariantList& Arguments);
}
